// What cached and uncached code costs, divides, and memory speed.
#include <string.h>

#include "bench.h"
#include "f3d_frustum.h"
#include "f3d_space.h"
#include "portal.h"

// The engine's own functions live in ITCM. hot_ram_*.c hold the same code in
// main RAM, once as ARM and once as Thumb.
#define DECLARE(p)                                                                            \
    bool p##frustum_sphere_outside(f3d_frustum *f, f3d_vec3 centre, fx32 radius);             \
    f3d_vec3 p##mat43_point(const fx32 m[12], f3d_vec3 v);                                    \
    fx32 p##mat43_radius(const fx32 m[12], fx32 radius);                                      \
    void p##basis_orthonormalize(f3d_basis *b);                                               \
    void p##basis_lerp(f3d_basis *out, const f3d_basis *a, const f3d_basis *b, fx32 t);       \
    void p##mat43_from_basis(fx32 out[12], const f3d_basis *b, f3d_vec3 t);                   \
    bool p##portal_clip(const fx32 view[12], const f3d_vec3 corner[4], portal_rect *window);
DECLARE(ram_arm_)
DECLARE(ram_thumb_)

static f3d_frustum frustum;
static fx32 view[12], model[12];
static f3d_basis basis_a, basis_b;
static f3d_vec3 corners[4] = {
    { FX(-1.0), FX(-1.0), FX(-1.0) },
    { FX(1.0), FX(-1.0), FX(1.0) },
    { FX(1.0), FX(1.0), FX(1.0) },
    { FX(-1.0), FX(1.0), FX(-1.0) },
};
static volatile int32_t sink;

// One object as Elite draws it: interpolate and clean up its rotation, build
// the matrix, test its bounding sphere.
#define KERNELS(tag, p)                                                                       \
    ITCM_CODE static void cull_##tag(void)                                                    \
    {                                                                                         \
        f3d_vec3 c = p##mat43_point(model, (f3d_vec3){ 0, 0, 0 });                            \
        fx32 r = p##mat43_radius(model, FX_ONE);                                              \
        sink = p##frustum_sphere_outside(&frustum, p##mat43_point(view, c), r);               \
    }                                                                                         \
    ITCM_CODE static void pose_##tag(void)                                                    \
    {                                                                                         \
        f3d_basis b;                                                                          \
        p##basis_lerp(&b, &basis_a, &basis_b, FX(0.25));                                      \
        p##basis_orthonormalize(&b);                                                          \
        p##mat43_from_basis(model, &b, (f3d_vec3){ FX(0.5), 0, FX(-5.0) });                   \
    }                                                                                         \
    ITCM_CODE static void portal_##tag(void)                                                  \
    {                                                                                         \
        portal_rect r = { 0, 0, 256, 192 };                                                   \
        sink = p##portal_clip(view, corners, &r) ? r.x1 - r.x0 : -1;                          \
    }

#define itcm_portal_clip portal_clip
#define itcm_mat43_point f3d_mat43_point
#define itcm_mat43_radius f3d_mat43_radius
#define itcm_frustum_sphere_outside f3d_frustum_sphere_outside
#define itcm_basis_lerp f3d_basis_lerp
#define itcm_basis_orthonormalize f3d_basis_orthonormalize
#define itcm_mat43_from_basis f3d_mat43_from_basis
KERNELS(itcm, itcm_)
KERNELS(arm, ram_arm_)
KERNELS(thumb, ram_thumb_)

ITCM_CODE static void nothing(void) {}

static volatile int32_t num32 = 123456789, den32 = 4321;
static volatile int64_t num64 = 123456789012ll;

ITCM_CODE static void div32_hw(void) { sink = div32(num32, den32); }
ITCM_CODE static void div32_sw(void) { sink = num32 / den32; }
ITCM_CODE static void div64_hw(void) { sink = div64(num64, den32); }
ITCM_CODE static void div64_sw(void) { sink = (int32_t)(num64 / den32); }
ITCM_CODE static void sqrt_hw(void) { sink = (int32_t)sqrt32((uint32_t)num32); }
ITCM_CODE static void sqrt_sw(void) { sink = f3d_length_up(num32, 0, 0); }

enum { WARM = 0, COLD_CODE = 1, COLD_ALL = 3 };
static uint32_t call_overhead;

// Total ticks of `calls` calls, with interrupts off. The harness runs from
// ITCM and its variables sit in DTCM, so only `fn` sees the cold caches.
ITCM_CODE static uint32_t time_calls(bench_fn fn, int calls, int mode)
{
    uint32_t total = 0;
    int ime = enterCriticalSection();
    fn(); // warms the caches
    for (int i = 0; i < calls; i++) {
        if (mode & 2)
            DC_FlushAll();
        if (mode & 1)
            IC_InvalidateAll();
        uint32_t t = now();
        fn();
        total += now() - t;
    }
    leaveCriticalSection(ime);
    return total;
}

#define CALLS 64

static uint32_t time_one(const char *name, const char *suffix, bench_fn fn, int mode)
{
    char id[24];
    strlcpy(id, name, sizeof(id));
    strlcat(id, suffix, sizeof(id));
    uint32_t t = time_calls(fn, CALLS, mode);
    t = t > call_overhead ? t - call_overhead : 0;
    put_us(id, t, CALLS);
    return t;
}

static void time_three(const char *name, bench_fn fn, uint32_t out[3])
{
    out[0] = time_one(name, ".warm", fn, WARM);
    out[1] = time_one(name, ".coldI", fn, COLD_CODE);
    out[2] = time_one(name, ".coldID", fn, COLD_ALL);
}

static void setup(void)
{
    fx32 projection[16];
    f3d_perspective(F3D_DEG(60), FX(256.0 / 192.0), FX(0.5), FX(32.0), projection);
    f3d_frustum_from_projection(&frustum, projection);
    f3d_orbit_camera cam = { { 0, 0, 0 }, FX(4.0), 0x1000, 0x0800 };
    f3d_camera_view_matrix(&cam, view);
    f3d_basis_identity(&basis_a);
    f3d_basis_identity(&basis_b);
    f3d_basis_rotate(&basis_a, 0x0800, 0x1200, 0x0300);
    f3d_basis_rotate(&basis_b, 0x0900, 0x1500, 0x0500);
    pose_itcm();
}

void test_cpu(void)
{
    uint32_t itcm[3], ram[3], t[3];
    setup();
    call_overhead = time_calls(nothing, CALLS, WARM);

    time_three("pose.itcm", pose_itcm, itcm);
    time_three("pose.arm", pose_arm, t);
    time_three("pose.thumb", pose_thumb, ram);
    summary("Maths, uncached: ITCM %lu us,", (unsigned long)(ticks_to_us(itcm[2]) / CALLS));
    summary("  RAM %lu us, Thumb %lu us", (unsigned long)(ticks_to_us(t[2]) / CALLS),
            (unsigned long)(ticks_to_us(ram[2]) / CALLS));
    time_three("cull.itcm", cull_itcm, t);
    time_three("cull.arm", cull_arm, t);
    time_three("cull.thumb", cull_thumb, t);
    time_three("portal.itcm", portal_itcm, t);
    time_three("portal.arm", portal_arm, t);
    time_three("portal.thumb", portal_thumb, t);

    time_one("div32.hw", ".warm", div32_hw, WARM);
    time_one("div32.sw", ".warm", div32_sw, WARM);
    time_one("div32.sw", ".coldI", div32_sw, COLD_CODE);
    time_one("div64.hw", ".warm", div64_hw, WARM);
    time_one("div64.sw", ".warm", div64_sw, WARM);
    time_one("div64.sw", ".coldI", div64_sw, COLD_CODE);
    time_one("sqrt32.hw", ".warm", sqrt_hw, WARM);
    time_one("length.itcm", ".warm", sqrt_sw, WARM);
}

// ----------------------------------------------- kernels for the DMA test

static uint32_t walk;
static f3d_basis tcm_a DTCM_DATA, tcm_b DTCM_DATA;

ITCM_CODE static void kernel_tcm(void) // touches neither cache nor bus
{
    f3d_basis b;
    f3d_basis_lerp(&b, &tcm_a, &tcm_b, FX(0.25));
    f3d_basis_orthonormalize(&b);
}

ITCM_CODE static void kernel_cached(void) // 1 KB that stays in the data cache
{
    const uint32_t *p = (const uint32_t *)scratch2;
    uint32_t sum = 0;
    for (int i = 0; i < 256; i += 4)
        sum += p[i] + p[i + 1] + p[i + 2] + p[i + 3];
    sink = (int32_t)sum;
}

ITCM_CODE static void kernel_miss(void) // one new cache line
{
    sink = *(volatile int32_t *)(scratch2 + walk);
    walk = (walk + 32) & (sizeof(scratch2) - 1);
}

ITCM_CODE static void kernel_engine(void)
{
    pose_itcm();
    cull_itcm();
}

const bench_fn work_tcm = kernel_tcm, work_cached = kernel_cached, work_miss = kernel_miss,
               work_engine = kernel_engine, work_ram_code = pose_thumb;

void work_init(void)
{
    setup();
    tcm_a = basis_a;
    tcm_b = basis_b;
}

// ----------------------------------------------------------------- memory

// Whole 32-byte blocks with eight-register bursts, in ARM state.
ITCM_CODE __attribute__((noinline, target("arm"))) static void read_burst(const void *src,
                                                                         uint32_t bytes)
{
    asm volatile("1: ldmia %0!, {r3-r8, r12, lr}\n"
                 "   subs %1, %1, #32\n"
                 "   bne 1b\n"
                 : "+r"(src), "+r"(bytes)
                 :
                 : "r3", "r4", "r5", "r6", "r7", "r8", "r12", "lr", "cc", "memory");
}

ITCM_CODE __attribute__((noinline, target("arm"))) static void copy_burst(void *dst,
                                                                         const void *src,
                                                                         uint32_t bytes)
{
    asm volatile("1: ldmia %1!, {r3-r8, r12, lr}\n"
                 "   subs %2, %2, #32\n"
                 "   stmia %0!, {r3-r8, r12, lr}\n"
                 "   bne 1b\n"
                 : "+r"(dst), "+r"(src), "+r"(bytes)
                 :
                 : "r3", "r4", "r5", "r6", "r7", "r8", "r12", "lr", "cc", "memory");
}

ITCM_CODE __attribute__((noinline)) static uint32_t read_lines(const volatile uint32_t *p,
                                                               int lines)
{
    uint32_t sum = 0;
    for (int i = 0; i < lines; i++, p += 8)
        sum += *p;
    return sum;
}

#define TIMED(ticks, code)                                                                    \
    uint32_t ticks;                                                                           \
    do {                                                                                      \
        int ime_ = enterCriticalSection();                                                    \
        uint32_t t_ = now();                                                                  \
        code;                                                                                 \
        ticks = now() - t_;                                                                   \
        leaveCriticalSection(ime_);                                                           \
    } while (0)

#define BLOCK (64 * 1024)

static void dma_copy32(void *dst, const void *src, uint32_t bytes)
{
    DMA_SRC(3) = (uint32_t)src;
    DMA_DEST(3) = (uint32_t)dst;
    DMA_CR(3) = DMA_ENABLE | DMA_32_BIT | DMA_START_NOW | (bytes / 4);
    while (DMA_CR(3) & DMA_BUSY)
        ;
}

static void memory_set(const char *place, void *mem, uint32_t bytes)
{
    char id[24];
    DC_FlushAll();
    TIMED(rd, read_burst(mem, bytes));
    sprintf(id, "rd.%s.burst", place);
    put_rate(id, bytes, rd);
    DC_FlushAll();
    TIMED(ln, sink = (int32_t)read_lines(mem, (int)(bytes / 32)));
    sprintf(id, "rd.%s.word", place);
    put_us(id, ln, bytes / 32);
}

static void copy_set(const char *place, void *dst, const void *src, uint32_t bytes)
{
    char id[24];
    DC_FlushAll();
    TIMED(a, memcpy(dst, src, bytes); DC_FlushRange(dst, bytes));
    sprintf(id, "cp.%s.memcpy", place);
    put_rate(id, bytes, a);
    DC_FlushAll();
    TIMED(b, copy_burst(dst, src, bytes); DC_FlushRange(dst, bytes));
    sprintf(id, "cp.%s.burst", place);
    put_rate(id, bytes, b);
    DC_FlushAll();
    TIMED(c, dma_copy32(dst, src, bytes));
    sprintf(id, "cp.%s.dma", place);
    put_rate(id, bytes, c);
}

void test_memory(void)
{
    uint8_t dtcm_block[1024] F3D_ALIGNED(32) = { 0 }; // the stack is in DTCM
    for (int i = 0; i < SCRATCH_BYTES / 4; i++)
        ((uint32_t *)scratch)[i] = (uint32_t)i * 2654435761u;

    vramSetBankC(VRAM_C_LCD);
    memory_set("main", scratch, BLOCK);
    memory_set("dtcm", dtcm_block, sizeof(dtcm_block));
    memory_set("vram", VRAM_C, BLOCK);
    copy_set("main", scratch2, scratch, BLOCK);
    copy_set("vram", VRAM_C, scratch, BLOCK);
    put_text("cp.vram.check", memcmp(VRAM_C, scratch, BLOCK) == 0 ? "ok" : "WRONG");
}

void test_slot2(void)
{
    if (!peripheralSlot2Init(SLOT2_PERIPHERAL_EXTRAM)) {
        put_text("slot2", "none");
        summary("Slot-2 RAM: none found");
        return;
    }
    peripheralSlot2Open(SLOT2_PERIPHERAL_EXTRAM);
    uint8_t *ram = (uint8_t *)peripheralSlot2RamStart();
    uint32_t size = peripheralSlot2RamSize();
    put_text("slot2", peripheralSlot2GetName());
    put_int("slot2.size", (int32_t)(size / 1024), "KB");
    if (ram == NULL || size < BLOCK)
        return;

    DC_FlushAll();
    TIMED(wr, copy_burst(ram, scratch, BLOCK); DC_FlushRange(ram, BLOCK));
    DC_FlushAll();
    put_text("slot2.check", memcmp(ram, scratch, BLOCK) == 0 ? "ok" : "WRONG");
    put_rate("slot2.write", BLOCK, wr);
    memory_set("slot2", ram, BLOCK);
    DC_FlushAll();
    TIMED(dm, dma_copy32(scratch2, ram, BLOCK));
    DC_InvalidateRange(scratch2, BLOCK);
    put_text("slot2.dma.check", memcmp(scratch2, scratch, BLOCK) == 0 ? "ok" : "WRONG");
    put_rate("slot2.to.main.dma", BLOCK, dm);
    DC_FlushAll();
    TIMED(dv, dma_copy32(VRAM_C, ram, BLOCK));
    put_rate("slot2.to.vram.dma", BLOCK, dv);
    summary("Slot-2 to main RAM: %lu KB/s",
            (unsigned long)((uint64_t)BLOCK * BUS_HZ / 1024 / (dm ? dm : 1)));
    peripheralSlot2Close();
}
