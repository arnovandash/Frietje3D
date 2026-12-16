// Geometry engine tests: feeding it, overlap, real scenes, box test, limits,
// fill rate and the clipped-colour bug.
#include <string.h>

#include "backend/nds_gx/nds_gx_regs.h"
#include "bench.h"
#include "f3d_frustum.h"
#include "f3d_space.h"

#include "checker_f3dt.h"
#include "spheres_f3dm.h"
#include "tex4x4_f3dt.h"

#define ATTR(alpha, id) (0xC0u | 1u << 13 | (uint32_t)(alpha) << 16 | (uint32_t)(id) << 24)
#define CHECKER_TEXIMAGE (3u << 26 | 2u << 20 | 2u << 23 | 3u << 16) // slot 0, repeating
#define GXCMD_TEXCOORD 0x22
#define GXCMD_BOX_TEST 0x70

enum { PRIM_TRI, PRIM_QUAD, PRIM_TRI_STRIP, PRIM_QUAD_STRIP };

static const fx32 identity[12] = { FX_ONE, 0, 0, 0, FX_ONE, 0, 0, 0, FX_ONE, 0, 0, 0 };
static fx32 projection[16];

static void begin(void)
{
    f3d_perspective(F3D_DEG(60), FX(256.0 / 192.0), FX(0.5), FX(64.0), projection);
    f3d_backend_begin_frame(projection, identity);
}

static inline void wait_dma(void)
{
    while (REG_F3D_DMA3CNT & F3D_DMA_ENABLE)
        ;
}

static inline void wait_idle(void)
{
    while (REG_F3D_GXSTAT & GXSTAT_BUSY)
        ;
}

static inline void pixel(int x, int y) // vertex in begin_screen space
{
    GX_CMD(GXCMD_VTX_16) = (uint32_t)(y * 16) << 16 | ((uint32_t)(x * 16) & 0xFFFF);
    GX_CMD(GXCMD_VTX_16) = 0;
}

// ------------------------------------------------------------------- feed

#define LIST_QUADS 1200
static uint32_t list_words;

// Colour, texture coordinate and position per vertex, like a textured world.
static void build_list(void)
{
    uint32_t *w = (uint32_t *)scratch;
    *w++ = GXCMD_BEGIN_VTXS;
    *w++ = PRIM_QUAD;
    for (int q = 0; q < LIST_QUADS; q++) {
        int x = (q % 60) * 4, y = (q / 60) * 9;
        for (int v = 0; v < 4; v++) {
            int vx = x + ((v == 1 || v == 2) ? 4 : 0), vy = y + (v >= 2 ? 8 : 0);
            *w++ = GXCMD_COLOR | GXCMD_TEXCOORD << 8 | GXCMD_VTX_16 << 16;
            *w++ = (uint32_t)(q * 37) & 0x7FFF;
            *w++ = (uint32_t)(vx * 16) | (uint32_t)(vy * 16) << 16;
            *w++ = (uint32_t)(vy * 16) << 16 | (uint32_t)(vx * 16);
            *w++ = 0;
        }
    }
    list_words = (uint32_t)(w - (uint32_t *)scratch);
    DC_FlushRange(scratch, list_words * 4);
}

static void start_list_dma(void)
{
    REG_F3D_DMA3SAD = (uint32_t)scratch;
    REG_F3D_DMA3DAD = REG_F3D_GXFIFO_ADDR;
    REG_F3D_DMA3CNT = F3D_DMA_ENABLE | F3D_DMA_START_GXFIFO | F3D_DMA_32BIT | F3D_DMA_DST_FIXED |
                      list_words;
}

static void list_begin(void)
{
    begin();
    f3d_backend_begin_screen(FX(100));
    GX_CMD(GXCMD_TEXIMAGE_PARAM) = CHECKER_TEXIMAGE;
    GX_CMD(GXCMD_PLTT_BASE) = 0;
    wait_idle();
}

static void list_end(void)
{
    f3d_backend_end_screen();
    f3d_backend_end_frame();
    wait_vblanks(1);
}

ITCM_CODE static void feed_by_cpu(void)
{
    const uint32_t *w = (const uint32_t *)scratch;
    volatile uint32_t *fifo = (volatile uint32_t *)REG_F3D_GXFIFO_ADDR;
    for (uint32_t n = list_words; n != 0; n--)
        *fifo = *w++;
}

// Calls of `work` finished while the list went out, and how long that took.
ITCM_CODE static uint32_t work_during_dma(bench_fn work, uint32_t *ticks)
{
    uint32_t n = 0, t = now();
    start_list_dma();
    do {
        work();
        n++;
    } while ((REG_F3D_DMA3CNT & F3D_DMA_ENABLE) && now() - t < BUS_HZ);
    *ticks = now() - t;
    return n;
}

ITCM_CODE static uint32_t work_alone(bench_fn work, uint32_t ticks)
{
    uint32_t n = 0, t = now();
    do {
        work();
        n++;
    } while (!(REG_F3D_DMA3CNT & F3D_DMA_ENABLE) && now() - t < ticks);
    return n;
}

void test_feed(void)
{
    build_list();
    put_int("feed.bytes", (int32_t)list_words * 4, "B");

    list_begin();
    DC_FlushAll();
    uint32_t t = now();
    feed_by_cpu();
    uint32_t cpu = now() - t;
    wait_idle();
    put_us("feed.cpu", cpu, 1);
    put_us("feed.cpu.idle", now() - t, 1);
    list_end();

    list_begin();
    t = now();
    start_list_dma();
    wait_dma();
    uint32_t dma = now() - t;
    wait_idle();
    put_us("feed.dma", dma, 1);
    put_us("feed.dma.idle", now() - t, 1);
    list_end();

    static const struct {
        const char *id;
        const bench_fn *work;
    } kernels[] = {
        { "lap.tcm", &work_tcm },       { "lap.cached", &work_cached },
        { "lap.miss", &work_miss },     { "lap.engine", &work_engine },
        { "lap.ramcode", &work_ram_code },
    };
    work_init();
    uint32_t engine_pct = 0;
    for (unsigned i = 0; i < sizeof(kernels) / sizeof(kernels[0]); i++) {
        bench_fn work = *kernels[i].work;
        uint32_t busy = 0, slowest = 0, alone = 0;
        for (int pass = 0; pass < 4; pass++) {
            uint32_t ticks;
            list_begin();
            work();
            busy += work_during_dma(work, &ticks);
            if (ticks > slowest)
                slowest = ticks;
            list_end();
            alone += work_alone(work, ticks);
        }
        char id[24];
        put_pct(kernels[i].id, busy, alone); // CPU speed left during the DMA
        sprintf(id, "%s.feed", kernels[i].id);
        put_us(id, slowest, 1); // the work can slow the feed down too
        if (kernels[i].work == &work_engine)
            engine_pct = alone ? busy * 100 / alone : 0;
    }
    summary("CPU speed during DMA: %lu%%", (unsigned long)engine_pct);
}

// ----------------------------------------------------------------- scenes

#define SCENE_FRAMES 16
#define MAX_OBJECTS 48

static f3d_basis pose_a[MAX_OBJECTS], pose_b[MAX_OBJECTS];

typedef struct {
    uint32_t draw, drain, hw_polys, errors;
} scene_time;

// `count` spheres on a wall in front of the camera, or behind it. The work
// per object is what Elite does.
ITCM_CODE static scene_time draw_scene(int mesh, int count, bool overlap, bool behind)
{
    scene_time r = { 0 };
    gx_errors();
    f3d_gx_errors before = f3d_backend_errors(); // begin_frame clears the flags
    for (int frame = 0; frame < SCENE_FRAMES; frame++) {
        uint32_t t = now();
        begin();
        for (int i = 0; i < count; i++) {
            f3d_basis b;
            fx32 model[12];
            f3d_basis_lerp(&b, &pose_a[i], &pose_b[i], frame * (FX_ONE / SCENE_FRAMES));
            f3d_basis_orthonormalize(&b);
            f3d_vec3 at = { FX(-6.0) + (i & 7) * FX(1.7), FX(-4.5) + (i >> 3) * FX(1.8),
                            behind ? FX(12.0) : FX(-12.0) };
            f3d_mat43_from_basis(model, &b, at);
            f3d_backend_draw_mesh(mesh, model);
            if (!overlap)
                wait_dma();
        }
        r.draw += now() - t;
        f3d_backend_end_frame();
        r.drain += now() - t;
        r.hw_polys = f3d_backend_stats()->hw_polys;
        wait_vblanks(1);
    }
    wait_vblanks(1);
    r.errors = gx_errors();
    f3d_gx_errors after = f3d_backend_errors();
    if (after.polys_dropped != before.polys_dropped)
        r.errors |= GX_OVERFLOW;
    if (after.lines_late != before.lines_late)
        r.errors |= GX_UNDERFLOW;
    return r;
}

void test_scenes(void)
{
    static const struct {
        const char *name;
        int mesh, count;
    } scenes[] = { { "small", 0, 48 }, { "medium", 1, 16 }, { "large", 2, 6 } };

    for (int i = 0; i < MAX_OBJECTS; i++) {
        f3d_basis_identity(&pose_a[i]);
        f3d_basis_rotate(&pose_a[i], i * 900, i * 1700, 0);
        pose_b[i] = pose_a[i];
        f3d_basis_rotate(&pose_b[i], 0x0400, 0x0600, 0);
    }
    uint32_t with = 0, without = 0;
    char id[24];
    for (int s = 0; s < 3; s++) {
        int count = scenes[s].count;
        scene_time a = draw_scene(scenes[s].mesh, count, false, false);
        scene_time b = draw_scene(scenes[s].mesh, count, true, false);
        scene_time c = draw_scene(scenes[s].mesh, count, true, true);
        sprintf(id, "%s.wait", scenes[s].name);
        put_us(id, a.drain, SCENE_FRAMES);
        sprintf(id, "%s.overlap", scenes[s].name);
        put_us(id, b.drain, SCENE_FRAMES);
        sprintf(id, "%s.overlap.cpu", scenes[s].name);
        put_us(id, b.draw, SCENE_FRAMES);
        sprintf(id, "%s.culled", scenes[s].name);
        put_us(id, c.drain, SCENE_FRAMES);
        sprintf(id, "%s.hwpolys", scenes[s].name);
        put_int(id, (int32_t)b.hw_polys, "");
        sprintf(id, "%s.errors", scenes[s].name);
        put_text(id, (b.errors & GX_OVERFLOW)    ? "overflow"
                     : (b.errors & GX_UNDERFLOW) ? "underflow"
                                                 : "none");
        with += b.drain;
        without += a.drain;
    }
    int32_t saved = without ? (int32_t)(((int64_t)without - with) * 100 / without) : 0;
    put_int("overlap.saves", saved, "%");
    summary("DMA overlap saves %ld%%", (long)saved);
}

// --------------------------------------------------------------- box test

#define BOXES 64

ITCM_CODE static int box_hardware(const f3d_vec3 *at)
{
    int seen = 0;
    for (int i = 0; i < BOXES; i++) {
        fx32 m[12] = { FX_ONE, 0, 0, 0, FX_ONE, 0, 0, 0, FX_ONE, at[i].x, at[i].y, at[i].z };
        GX_CMD(GXCMD_MTX_PUSH) = 0;
        for (int k = 0; k < 12; k++)
            GX_CMD(GXCMD_MTX_MULT_4x3) = (uint32_t)m[k];
        // Corner -0.7, size 1.4 on each axis.
        uint32_t corner = (uint32_t)FX(-0.7) & 0xFFFF, size = FX(1.4);
        GX_CMD(GXCMD_BOX_TEST) = corner | corner << 16;
        GX_CMD(GXCMD_BOX_TEST) = corner | size << 16;
        GX_CMD(GXCMD_BOX_TEST) = size | size << 16;
        GX_CMD(GXCMD_MTX_POP) = 1;
        while (REG_F3D_GXSTAT & (1u | GXSTAT_BUSY))
            ;
        seen += (REG_F3D_GXSTAT >> 1) & 1;
    }
    return seen;
}

ITCM_CODE static int box_sphere(f3d_frustum *f, const f3d_vec3 *at)
{
    int seen = 0;
    for (int i = 0; i < BOXES; i++) {
        fx32 m[12] = { FX_ONE, 0, 0, 0, FX_ONE, 0, 0, 0, FX_ONE, at[i].x, at[i].y, at[i].z };
        f3d_vec3 c = f3d_mat43_point(m, (f3d_vec3){ 0, 0, 0 });
        fx32 r = f3d_mat43_radius(m, FX(1.2125)); // around the same box
        seen += !f3d_frustum_sphere_outside(f, f3d_mat43_point(identity, c), r);
    }
    return seen;
}

void test_boxtest(void)
{
    static f3d_vec3 at[BOXES];
    for (int i = 0; i < BOXES; i++) // every other box is well outside
        at[i] = (f3d_vec3){ (i & 1) ? FX(20.0) : FX(-1.5) + (i & 6) * FX(0.5), 0,
                            FX(-6.0) - (i >> 3) * FX_ONE };
    begin();
    // The test follows the polygon format: keep one-dot and far polygons.
    GX_CMD(GXCMD_POLYGON_ATTR) = ATTR(31, 0) | 1u << 12;
    GX_CMD(GXCMD_BEGIN_VTXS) = PRIM_TRI;
    wait_idle();
    uint32_t t = now();
    int hw = box_hardware(at);
    t = now() - t;
    put_us("box.hardware", t, BOXES);
    put_int("box.hw.seen", hw, "of 64");

    f3d_frustum f;
    f3d_frustum_from_projection(&f, projection);
    box_sphere(&f, at);
    uint32_t s = now();
    int sw = box_sphere(&f, at);
    s = now() - s;
    put_us("box.sphere", s, BOXES);
    put_int("box.sphere.seen", sw, "of 64");
    f3d_backend_end_frame();
    wait_vblanks(1);
    summary("Cull: sphere %luus, hw box %luus", (unsigned long)(ticks_to_us(s) / BOXES),
            (unsigned long)(ticks_to_us(t) / BOXES));
}

// ----------------------------------------------------------------- limits

enum { LIM_TRI, LIM_QUAD, LIM_TRI_STRIP, LIM_QUAD_STRIP, LIM_QUAD_CLIPPED, LIM_KINDS };
#define STRIP 16 // polygons per strip

// Send `count` small polygons. They tile the screen, 4 pixels each way.
static uint32_t send_polys(int kind, int count, uint32_t *hw_polys, uint32_t *hw_verts)
{
    gx_errors();
    begin();
    f3d_backend_begin_screen(FX(100));
    GX_CMD(GXCMD_POLYGON_ATTR) = ATTR(31, 0);
    if (kind == LIM_TRI || kind == LIM_QUAD)
        GX_CMD(GXCMD_BEGIN_VTXS) = kind == LIM_TRI ? PRIM_TRI : PRIM_QUAD;
    for (int i = 0; i < count; i++) {
        int s = i % STRIP, strip = i / STRIP;
        int x = (strip % 60) * 4, y = (s + (strip / 60) * STRIP) * 4;
        if (kind == LIM_QUAD_CLIPPED) {
            x = -2; // every one crosses the left edge
            y = (s + (strip % 3) * STRIP) * 4;
        }
        GX_CMD(GXCMD_COLOR) = (uint32_t)(i * 61) & 0x7BDE;
        if (kind == LIM_TRI) {
            pixel(x, y);
            pixel(x, y + 4);
            pixel(x + 4, y);
        } else if (kind == LIM_QUAD) {
            pixel(x, y);
            pixel(x, y + 4);
            pixel(x + 4, y + 4);
            pixel(x + 4, y);
        } else if (kind == LIM_TRI_STRIP) {
            if (s == 0) {
                GX_CMD(GXCMD_BEGIN_VTXS) = PRIM_TRI_STRIP;
                pixel(x, y);
                pixel(x + 4, y);
            }
            pixel((s & 1) ? x + 4 : x, y + 4);
        } else {
            if (s == 0) {
                GX_CMD(GXCMD_BEGIN_VTXS) = PRIM_QUAD_STRIP;
                pixel(x, y);
                pixel(x + 4, y);
            }
            pixel(x, y + 4);
            pixel(x + 4, y + 4);
        }
    }
    f3d_backend_end_screen();
    f3d_backend_end_frame();
    *hw_polys = f3d_backend_stats()->hw_polys;
    *hw_verts = f3d_backend_stats()->hw_verts;
    wait_vblanks(2);
    return gx_errors();
}

void test_limits(void)
{
    static const char *const name[LIM_KINDS] = { "lim.tri", "lim.quad", "lim.tristrip",
                                                 "lim.quadstrip", "lim.quadclip" };
    char id[24];
    for (int kind = 0; kind < LIM_KINDS; kind++) {
        uint32_t polys, verts;
        int good = 0, bad = 2304;
        while (bad - good > 1) {
            int mid = (good + bad) / 2;
            if (send_polys(kind, mid, &polys, &verts) & GX_OVERFLOW)
                bad = mid;
            else
                good = mid;
        }
        bool over = (send_polys(kind, good, &polys, &verts) & GX_OVERFLOW) != 0;
        put_int(name[kind], good, over ? "unstable" : "");
        sprintf(id, "%s.hwp", name[kind]);
        put_int(id, (int32_t)polys, "");
        sprintf(id, "%s.hwv", name[kind]);
        put_int(id, (int32_t)verts, "");
        if (kind == LIM_QUAD_STRIP)
            summary("Real quad limit: %d a frame", good);
    }
}

// ------------------------------------------------------------------- fill

enum { FILL_FLAT, FILL_TEXTURED, FILL_BLENDED, FILL_KINDS };

static void send_layers(int kind, int layers)
{
    begin();
    for (int i = 0; i < layers; i++) { // back to front, so every pixel is drawn
        f3d_backend_begin_screen(FX(200) - i * FX_ONE);
        GX_CMD(GXCMD_POLYGON_ATTR) = kind == FILL_BLENDED ? ATTR(12, 1 + (i & 31)) : ATTR(31, 0);
        if (kind == FILL_TEXTURED) {
            GX_CMD(GXCMD_TEXIMAGE_PARAM) = CHECKER_TEXIMAGE;
            GX_CMD(GXCMD_PLTT_BASE) = 0;
        }
        GX_CMD(GXCMD_COLOR) = (uint32_t)(31 - i % 24) | (uint32_t)(i % 31) << 5 | 12u << 10;
        GX_CMD(GXCMD_BEGIN_VTXS) = PRIM_QUAD;
        GX_CMD(GXCMD_TEXCOORD) = 0;
        pixel(0, 0);
        GX_CMD(GXCMD_TEXCOORD) = (192u * 16) << 16;
        pixel(0, 192);
        GX_CMD(GXCMD_TEXCOORD) = (192u * 16) << 16 | 256u * 16;
        pixel(256, 192);
        GX_CMD(GXCMD_TEXCOORD) = 256u * 16;
        pixel(256, 0);
        f3d_backend_end_screen();
    }
    f3d_backend_end_frame();
}

void test_fill(void)
{
    static const char *const name[FILL_KINDS] = { "fill.flat", "fill.textured", "fill.blended" };
    char id[24];
    for (int kind = 0; kind < FILL_KINDS; kind++) {
        int tight = 0, fail = 0;
        uint32_t lead_at_4 = 0;
        for (int layers = 1; layers <= 40 && fail == 0; layers++) {
            send_layers(kind, layers);
            wait_vblanks(2); // shown, and drawn once more from the same list
            gx_errors();
            wait_vblanks(2);
            uint32_t lead = GFX_RDLINES_COUNT & 63;
            if (layers == 4)
                lead_at_4 = lead;
            if (lead < 46 && tight == 0)
                tight = layers;
            if (gx_errors() & GX_UNDERFLOW)
                fail = layers;
        }
        sprintf(id, "%s.fail", name[kind]);
        if (fail)
            put_int(id, fail, "layers");
        else
            put_text(id, "none to 40");
        sprintf(id, "%s.tight", name[kind]);
        put_int(id, tight, "layers");
        sprintf(id, "%s.lead4", name[kind]);
        put_int(id, (int32_t)lead_at_4, "lines");
        if (kind == FILL_TEXTURED) {
            if (fail)
                summary("Fill limit: %d full layers", fail);
            else
                summary("Fill limit: over 40 layers");
        }
    }
}

// ----------------------------------------------------------- clip colours

enum { CLIP_NONE, CLIP_LEFT, CLIP_NEAR, CLIP_KINDS };

// Pixels of one flat polygon that came out in another colour.
static int wrong_pixels(int clip, uint16_t colour, int *drawn, uint16_t *seen)
{
    begin();
    GX_CMD(GXCMD_TEXIMAGE_PARAM) = 0;
    if (clip == CLIP_NEAR) { // a floor that runs under and behind the camera
        GX_CMD(GXCMD_POLYGON_ATTR) = ATTR(31, 0);
        GX_CMD(GXCMD_COLOR) = colour;
        GX_CMD(GXCMD_BEGIN_VTXS) = PRIM_QUAD;
        static const fx32 floor_at[4][2] = { { FX(-1.0), FX(2.0) },
                                             { FX(1.0), FX(2.0) },
                                             { FX(1.0), FX(-7.0) },
                                             { FX(-1.0), FX(-7.0) } };
        for (int i = 0; i < 4; i++) {
            GX_CMD(GXCMD_VTX_16) = ((uint32_t)floor_at[i][0] & 0xFFFF) | (uint32_t)FX(-0.25) << 16;
            GX_CMD(GXCMD_VTX_16) = (uint32_t)floor_at[i][1] & 0xFFFF;
        }
    } else {
        int x0 = clip == CLIP_LEFT ? -60 : 40;
        f3d_backend_begin_screen(FX(100));
        GX_CMD(GXCMD_POLYGON_ATTR) = ATTR(31, 0);
        GX_CMD(GXCMD_COLOR) = colour;
        GX_CMD(GXCMD_BEGIN_VTXS) = PRIM_QUAD;
        pixel(x0, 30);
        pixel(x0 + 10, 150);
        pixel(160, 140);
        pixel(150, 40);
        f3d_backend_end_screen();
    }
    f3d_backend_end_frame();
    wait_vblanks(2);

    REG_DISPCAPCNT = DCAP_ENABLE | DCAP_MODE(DCAP_MODE_A) | DCAP_SRC_A(DCAP_SRC_A_3DONLY) |
                     DCAP_SIZE(DCAP_SIZE_256x192) | DCAP_BANK(DCAP_BANK_VRAM_D) | DCAP_A(16);
    uint32_t t = now();
    while ((REG_DISPCAPCNT & DCAP_ENABLE) && now() - t < BUS_HZ / 4)
        ;
    int wrong = 0;
    *drawn = 0;
    *seen = 0;
    for (int i = 0; i < 256 * 192; i++) {
        uint16_t p = VRAM_D[i];
        if (!(p & 0x8000)) // background
            continue;
        ++*drawn;
        if ((p & 0x7FFF) != colour) {
            wrong++;
            *seen = p & 0x7FFF;
        }
    }
    return wrong;
}

void test_colour(void)
{
    static const struct {
        const char *name;
        uint16_t colour;
    } colours[] = {
        { "white", RGB15(31, 31, 31) },  { "white-", RGB15(31, 30, 30) },
        { "grey30", RGB15(30, 30, 30) }, { "orange", RGB15(31, 20, 2) },
        { "green", RGB15(2, 31, 2) },
    };
    static const char *const clips[CLIP_KINDS] = { "in", "left", "near" };
    vramSetBankD(VRAM_D_LCD);
    uint16_t control = REG_F3D_DISP3DCNT & 0x0FFF;
    REG_F3D_DISP3DCNT = control & ~D3D_ANTIALIAS; // edges would be blended
    int bad_white = 0, bad_safe = 0;
    for (unsigned c = 0; c < sizeof(colours) / sizeof(colours[0]); c++) {
        for (int k = 0; k < CLIP_KINDS; k++) {
            int drawn;
            uint16_t seen;
            int wrong = wrong_pixels(k, colours[c].colour, &drawn, &seen);
            char id[24], text[24];
            sprintf(id, "col.%s.%s", colours[c].name, clips[k]);
            if (drawn == 0)
                sprintf(text, "nothing");
            else if (wrong == 0)
                sprintf(text, "ok");
            else
                sprintf(text, "%d%% %d,%d,%d", (wrong * 100 + drawn - 1) / drawn, seen & 31,
                         (seen >> 5) & 31, (seen >> 10) & 31);
            put_text(id, text);
            if (k != CLIP_NONE && c == 0)
                bad_white += wrong;
            if (k != CLIP_NONE && c == 1)
                bad_safe += wrong;
        }
    }
    REG_F3D_DISP3DCNT = control;
    summary("Clipped white: %s%s", bad_white ? "turns red" : "correct",
            bad_white ? (bad_safe ? ", fix fails" : ", fix works") : "");
}

// ---------------------------------------------------------------- textures

static void capture_quad(int slot)
{
    vramSetBankD(VRAM_D_LCD);
    begin();
    f3d_backend_draw_mesh_textured(3, slot, NULL);
    f3d_backend_end_frame();
    wait_vblanks(2);
    REG_DISPCAPCNT = DCAP_ENABLE | DCAP_MODE(DCAP_MODE_A) | DCAP_SRC_A(DCAP_SRC_A_3DONLY) |
                     DCAP_SIZE(DCAP_SIZE_256x192) | DCAP_BANK(DCAP_BANK_VRAM_D) | DCAP_A(16);
    uint32_t t = now();
    while ((REG_DISPCAPCNT & DCAP_ENABLE) && now() - t < BUS_HZ / 4)
        ;
}

void test_textures(void)
{
    uint16_t control = REG_F3D_DISP3DCNT & 0x0FFF;
    REG_F3D_DISP3DCNT = control & ~D3D_ANTIALIAS;

    // 1. Queue 4x4 texture with red placeholder and verify placeholder renders.
    f3d_backend_set_vram_banks(F3D_VRAM_A | F3D_VRAM_B | F3D_VRAM_C, F3D_VRAM_E | F3D_VRAM_F);
    int slot = f3d_backend_queue_texture(tex4x4_f3dt, tex4x4_f3dt_size, RGB15(31, 0, 0));
    bool queued_ok = slot >= 0 && !f3d_backend_texture_ready(slot) &&
                     f3d_backend_tex_stats().pending == 1;

    capture_quad(slot);
    int ph_drawn = 0, ph_wrong = 0;
    for (int y = 64; y < 128; y++) {
        for (int x = 96; x < 160; x++) {
            uint16_t p = VRAM_D[y * 256 + x];
            if (!(p & 0x8000))
                continue;
            ph_drawn++;
            int r = p & 31, g = (p >> 5) & 31, b = (p >> 10) & 31;
            if (r < 28 || g > 2 || b > 2)
                ph_wrong++;
        }
    }
    if (!queued_ok || ph_drawn == 0)
        put_text("tex.placeholder", "fail");
    else if (ph_wrong > 0)
        put_int("tex.placeholder", ph_wrong, "wrong");
    else
        put_text("tex.placeholder", "ok");

    // 2. Calling service_uploads outside [192, 206) must do 0 bytes and count late.
    while (REG_F3D_VCOUNT < 40 || REG_F3D_VCOUNT >= 160)
        ;
    uint32_t early_bytes = f3d_backend_service_uploads(0);
    uint32_t late_before = f3d_backend_tex_stats().late_uploads;
    put_text("tex.window", (early_bytes == 0 && late_before == 1) ? "ok" : "fail");

    // 3. Resumable upload across VBlanks (1024 B cap per VBlank).
    int vbl = 0;
    while (!f3d_backend_texture_ready(slot) && vbl < 40) {
        swiWaitForVBlank();
        f3d_backend_service_uploads(1024);
        vbl++;
    }
    f3d_tex_stats st = f3d_backend_tex_stats();
    bool queue_ok = f3d_backend_texture_ready(slot) && vbl >= 2 && st.pending == 0 &&
                    st.completed == 1 && st.late_uploads == 1;
    put_text("tex.queue", queue_ok ? "ok" : "fail");
    put_int("tex.queue.vbl", vbl, "vbl");

    // 4. Render with the uploaded 4x4 texture: green/cyan texels, no red left.
    capture_quad(slot);
    int tx_drawn = 0, tx_good = 0, tx_red = 0;
    for (int y = 64; y < 128; y++) {
        for (int x = 96; x < 160; x++) {
            uint16_t p = VRAM_D[y * 256 + x];
            if (!(p & 0x8000))
                continue;
            tx_drawn++;
            int r = p & 31, g = (p >> 5) & 31;
            if (g >= 20 && r <= 6)
                tx_good++;
            if (r >= 24 && g <= 4)
                tx_red++;
        }
    }
    put_text("tex.4x4.draw", (tx_drawn > 0 && tx_good == tx_drawn && tx_red == 0) ? "ok" : "fail");

    // 5. Multi-bank spill (>128 KB across A+C+B, paletted in D) + free_texture.
    f3d_backend_set_vram_banks(F3D_VRAM_A | F3D_VRAM_B | F3D_VRAM_C | F3D_VRAM_D,
                               F3D_VRAM_E | F3D_VRAM_F | F3D_VRAM_G);
    int slots[36];
    int loaded = 0;
    for (int i = 0; i < 35; i++) {
        slots[i] = f3d_backend_load_texture(tex4x4_f3dt, tex4x4_f3dt_size);
        if (slots[i] >= 0)
            loaded++;
    }
    slots[35] = f3d_backend_load_texture(checker_f3dt, checker_f3dt_size);
    if (slots[35] >= 0)
        loaded++;
    f3d_tex_stats mid = f3d_backend_tex_stats();
    uint32_t peak_tex = mid.tex_vram_used;
    bool dedup_ok = mid.pal_dedup_hits == 34 && mid.pal_vram_used == 40;
    for (int i = 0; i < 36; i++)
        f3d_backend_free_texture(slots[i]);
    f3d_tex_stats after_free = f3d_backend_tex_stats();
    put_text("tex.multibank", (loaded == 36 && peak_tex > 128u * 1024u) ? "ok" : "fail");
    put_text("tex.pal.dedup", dedup_ok ? "ok" : "fail");
    put_text("tex.free",
             (after_free.tex_vram_used == 0 && after_free.pal_vram_used == 0) ? "ok" : "fail");

    // Restore default banks and test 1-frame deferred VRAM reclaim.
    f3d_backend_set_vram_banks(F3D_VRAM_A, F3D_VRAM_E);
    int chk = f3d_backend_load_texture(checker_f3dt, checker_f3dt_size);
    begin();
    f3d_backend_draw_mesh_textured(3, chk, NULL);
    f3d_backend_end_frame();
    f3d_backend_free_texture(chk);
    bool deferred_ok = f3d_backend_tex_stats().tex_vram_used > 0;
    for (int i = 0; i < 2; i++) {
        begin();
        f3d_backend_end_frame();
    }
    f3d_tex_stats after_reclaim = f3d_backend_tex_stats();
    bool reclaim_ok = deferred_ok && after_reclaim.tex_vram_used == 0 &&
                      after_reclaim.pal_vram_used == 0;
    put_text("tex.reclaim", reclaim_ok ? "ok" : "fail");
    f3d_backend_load_texture(checker_f3dt, checker_f3dt_size);
    REG_F3D_DISP3DCNT = control;

    bool all_ok = queued_ok && ph_drawn > 0 && ph_wrong == 0 && early_bytes == 0 &&
                  late_before == 1 && queue_ok && tx_drawn > 0 && tx_good == tx_drawn &&
                  tx_red == 0 && loaded == 36 && peak_tex > 128u * 1024u && dedup_ok &&
                  reclaim_ok && after_free.tex_vram_used == 0 && after_free.pal_vram_used == 0;
    summary("Textures: %s (%d vbl, %lu KB)", all_ok ? "ok" : "FAIL", vbl,
            (unsigned long)(peak_tex / 1024u));
}
