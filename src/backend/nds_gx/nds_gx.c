// Frietje3D backend for the Nintendo DS hardware geometry engine.
//
// Meshes arrive as pre-baked packed GX command lists (see f3d_bake.py) and
// go to the GXFIFO by DMA. The CPU touches matrices and a few material
// registers per part, never individual vertices.
#if defined(F3D_TARGET_NDS)

#include <string.h>

#include <nds.h>

#include "f3d_backend.h"
#include "f3d_frustum.h"
#include "f3d_vram_alloc.h"
#include "nds_gx_regs.h"

#define GX_MAX_TEXTURES F3D_MAX_TEXTURES
#define GX_UPLOAD_QUEUE_CAP 64
#define GX_UPLOAD_CHUNK_BYTES 2048
#define CACHE_LINE 32

#define TEX_FMT_PAL4 2
#define TEX_FMT_PAL16 3
#define TEX_FMT_PAL256 4
#define TEX_FMT_COMP4X4 5

enum { TEX_BANK_A = 0, TEX_BANK_C = 1, TEX_BANK_D = 2, TEX_BANK_COUNT = 3 };
enum { PAL_BANK_E = 0, PAL_BANK_F = 1, PAL_BANK_G = 2, PAL_BANK_COUNT = 3 };

// On-disk layouts, kept in sync with tools/f3d_bake/f3d_bake.py. The .f3dm
// tables follow the header in this order: meshes, parts, materials.
#define F3DM_VERSION 2

typedef struct {
    char magic[4];
    uint16_t version;
    uint16_t mesh_count;
    uint32_t file_size;
    uint16_t part_count;
    uint16_t material_count;
    uint32_t lists_offset; // display lists, up to the end of the file
} f3dm_header;

typedef struct {
    f3d_vec3 centre; // bounding sphere, model space
    fx32 radius;
    uint16_t first_part;
    uint16_t part_count;
    uint16_t polys;
    uint16_t verts;
} f3dm_mesh;

typedef struct {
    uint32_t list; // byte offset into the display lists
    uint32_t words;
    uint16_t material;
    uint16_t reserved;
} f3dm_part;

typedef struct {
    uint32_t dif_amb; // command parameters, sent as they are
    uint32_t spe_emi;
    uint32_t polygon_attr;
    int16_t texture; // slot, -1 for untextured
    uint16_t reserved;
} f3dm_material;

typedef struct {
    char magic[4];
    uint16_t version;
    uint8_t format;
    uint8_t flags;
    uint16_t width;
    uint16_t height;
    uint32_t tex_offset;
    uint32_t tex_bytes;
    uint32_t pal_offset;
    uint16_t pal_colors;
    uint8_t s_size;
    uint8_t t_size;
    uint32_t file_size;
} f3dt_header;

_Static_assert(sizeof(f3dm_header) == 20, "f3dm header layout");
_Static_assert(sizeof(f3dm_mesh) == 24, "f3dm mesh layout");
_Static_assert(sizeof(f3dm_part) == 12, "f3dm part layout");
_Static_assert(sizeof(f3dm_material) == 16, "f3dm material layout");
_Static_assert(sizeof(f3dt_header) == 32, "f3dt header layout");

typedef struct {
    uint32_t teximage_param;
    uint32_t pltt_base;
    uint32_t tex_offset;
    uint32_t tex_bytes;
    uint32_t pal_offset;
    uint32_t pal_bytes;
    uint32_t last_used_frame;
    int8_t tex_bank;
    int8_t pal_bank;
    int16_t pal_entry;
    uint16_t placeholder_color;
    bool in_use;
    bool ready;
    bool drawn;
} gx_texture;

typedef struct {
    uint32_t tex_offset;
    uint32_t tex_bytes;
    uint32_t reclaim_at;
    int8_t tex_bank;
    int16_t pal_entry;
} gx_retired_vram;

typedef struct {
    uint64_t hash_a;
    uint64_t hash_b;
    uint32_t pal_offset;
    uint32_t pal_bytes;
    int8_t pal_bank;
    uint16_t ref_count;
    bool ready;
} gx_palette;

typedef struct {
    const uint8_t *tex_src;
    const uint8_t *idx_src;
    const uint8_t *pal_src;
    uint32_t tex_bytes;
    uint32_t idx_bytes;
    uint32_t pal_bytes;
    uint32_t tex_done;
    uint32_t idx_done;
    uint32_t pal_done;
    uint32_t idx_bank_off;
    int16_t slot;
} gx_upload_job;

// Material registers as last written. They keep their value from one list to
// the next, so equal ones are not sent again.
typedef struct {
    uint32_t dif_amb, spe_emi, polygon_attr;
    int texture; // slot, -1 for untextured
    bool valid;  // false after anything else wrote to them
} gx_material_state;

static gx_texture gx_textures[GX_MAX_TEXTURES]; // only read when the texture changes
static gx_palette gx_palettes[GX_MAX_TEXTURES];
static gx_retired_vram gx_retired[GX_MAX_TEXTURES];
static gx_upload_job gx_upload_queue[GX_UPLOAD_QUEUE_CAP];
static f3d_vram_pool gx_tex_pools[TEX_BANK_COUNT];
static f3d_vram_pool gx_pal_pools[PAL_BANK_COUNT];

// Sizes of the loaded pack, for set_part and set_mesh only (not read when drawing).
static struct {
    uint32_t part_count;
    uint32_t list_bytes;
} gx_pack;

// In DTCM: the CPU works on this while DMA keeps main RAM busy, and a cache
// miss then costs up to 25 times more (bench: lap.miss).
static struct {
    const f3dm_mesh *meshes; // tables in the permanent arena, as on disk
    const f3dm_part *parts;
    f3dm_material *materials; // colours can change at run time
    const uint8_t *lists;     // in the staging arena
    int mesh_count;
    int material_count;
    uint8_t tex_banks;
    uint8_t pal_banks;
    uint32_t upload_head;
    uint32_t upload_count;
    uint32_t uploads_completed;
    uint32_t late_uploads;
    uint32_t pal_dedup_hits;
    uint32_t frame_seq;
    uint32_t retired_count;
    uint32_t light_vector;
    uint32_t light_color;
    uint32_t clear_color;
    uint32_t swap_param;
    uint32_t viewport;      // last viewport command word
    fx32 projection[16];    // last projection set, restored by end_screen
    fx32 view[12];
    f3d_frustum frustum;    // of that projection
    gx_material_state material;
    bool view_is_identity;
    bool matrix_pushed;
    bool hw_counts;         // read the hardware's counters at the end of a frame
    bool last_counted;      // the last frame that ended was counted
    uint16_t last_hw_polys; // its counts, kept past the next begin_frame
    uint16_t last_hw_verts;
    bool error_flags_seen;  // the first read only clears what start-up left
    f3d_frame_stats stats;
    f3d_gx_errors errors;
} gx DTCM_BSS;

static inline void gx_wait_idle(void)
{
    while (REG_F3D_GXSTAT & GXSTAT_BUSY)
        ;
}

static inline void gx_wait_dma(void)
{
    while (REG_F3D_DMA3CNT & F3D_DMA_ENABLE)
        ;
}

static inline void gx_flush_pending(void)
{
    gx_wait_dma();
    if (gx.matrix_pushed) {
        GX_CMD(GXCMD_MTX_POP) = 1;
        gx.matrix_pushed = false;
    }
}

// Parameter blocks go out in bursts of six or eight words. The FIFO address is
// mirrored over 16 words, so a store multiple feeds it in order. A block
// follows its command word, also written to the FIFO port.
static inline __attribute__((always_inline, target("arm"))) void gx_send12(const fx32 *src)
{
    asm volatile("ldmia %[src]!, {r4-r9}\n"
                 "stmia %[fifo], {r4-r9}\n"
                 "ldmia %[src]!, {r4-r9}\n"
                 "stmia %[fifo], {r4-r9}"
                 : [src] "+r"(src)
                 : [fifo] "r"(REG_F3D_GXFIFO_ADDR), "m"(*(const fx32 (*)[12])src)
                 : "r4", "r5", "r6", "r7", "r8", "r9");
}

static inline __attribute__((always_inline, target("arm"))) void gx_send16(const fx32 *src)
{
    asm volatile("ldmia %[src]!, {r4-r10, r12}\n"
                 "stmia %[fifo], {r4-r10, r12}\n"
                 "ldmia %[src]!, {r4-r10, r12}\n"
                 "stmia %[fifo], {r4-r10, r12}"
                 : [src] "+r"(src)
                 : [fifo] "r"(REG_F3D_GXFIFO_ADDR), "m"(*(const fx32 (*)[16])src)
                 : "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r12");
}

// The drop and late-line flags stay set until written back.
static inline void gx_collect_errors(void)
{
    uint16_t control = REG_F3D_DISP3DCNT;
    if ((control & (D3D_ACK_UNDERFLOW | D3D_ACK_OVERFLOW)) != 0) {
        REG_F3D_DISP3DCNT = control;
        if (gx.error_flags_seen) {
            gx.errors.polys_dropped += (control & D3D_ACK_OVERFLOW) != 0;
            gx.errors.lines_late += (control & D3D_ACK_UNDERFLOW) != 0;
        }
    }
    gx.error_flags_seen = true;
}

// Video memory takes no byte writes. DMA is twice as fast as the CPU here, but
// it only moves whole words and cannot see the TCMs.
static void copy_to_vram(volatile uint16_t *dst, const uint8_t *src, uint32_t bytes)
{
    uintptr_t from = (uintptr_t)src;
    if (((from | (uintptr_t)dst | bytes) & 3) == 0 && bytes != 0 && from >= 0x02000000 &&
        from + bytes <= 0x02FF0000) {
        gx_wait_dma();
        DC_FlushRange(src, bytes);
        REG_F3D_DMA3SAD = (uint32_t)from;
        REG_F3D_DMA3DAD = (uint32_t)dst;
        REG_F3D_DMA3CNT = F3D_DMA_ENABLE | F3D_DMA_32BIT | (bytes / 4);
        gx_wait_dma();
        return;
    }
    for (uint32_t i = 0; i + 1 < bytes; i += 2)
        *dst++ = (uint16_t)(src[i] | (src[i + 1] << 8));
}

void f3d_backend_init(void)
{
    REG_F3D_POWCNT1 = POW_LCD | POW_2D_A | POW_2D_B | POW_3D_RENDER | POW_3D_GEOMETRY |
                      POW_MAIN_ON_TOP;
    REG_F3D_DISPCNT = DISPCNT_MODE_NORMAL | DISPCNT_BG0_ON | DISPCNT_BG0_IS_3D;

    gx_wait_idle();
    REG_F3D_GXSTAT = GXSTAT_STACK_ERROR_ACK; // also resets the projection stack
    GX_CMD(GXCMD_MTX_MODE) = GX_MTX_POSITION_VECTOR;
    GX_CMD(GXCMD_MTX_POP) = GXSTAT_STACK_LEVEL(REG_F3D_GXSTAT);

    REG_F3D_DISP3DCNT = D3D_TEXTURE | D3D_ANTIALIAS | D3D_ACK_UNDERFLOW | D3D_ACK_OVERFLOW;
    gx.clear_color = RGB15(2, 3, 7) | (31u << 16); // opaque dark blue
    REG_F3D_CLEAR_COLOR = gx.clear_color;
    REG_F3D_CLEAR_DEPTH = 0x7FFF;                        // far plane
    gx.viewport = 0 | (0 << 8) | (255u << 16) | (191u << 24);
    GX_CMD(GXCMD_VIEWPORT) = gx.viewport;
    gx.swap_param = 0;

    for (uint32_t mode = GX_MTX_PROJECTION; mode <= GX_MTX_TEXTURE; mode++) {
        if (mode == GX_MTX_POSITION)
            continue; // covered by the position+vector mode
        GX_CMD(GXCMD_MTX_MODE) = mode;
        GX_CMD(GXCMD_MTX_IDENTITY) = 0;
    }

    gx.hw_counts = true;
    gx.light_vector = 0x200u << 10; // straight down until set
    gx.light_color = 0x7FFF;
    f3d_backend_set_vram_banks(F3D_VRAM_A, F3D_VRAM_E);
}

static const uint32_t tex_bank_base[TEX_BANK_COUNT] = { 0x00000u, 0x40000u, 0x60000u };
static const uint8_t tex_bank_bit[TEX_BANK_COUNT] = { F3D_VRAM_A, F3D_VRAM_C, F3D_VRAM_D };
static const uint32_t pal_bank_base[PAL_BANK_COUNT] = { 0x00000u, 0x10000u, 0x14000u };
static const uint32_t pal_bank_cap[PAL_BANK_COUNT] = { 64u * 1024u, 16u * 1024u, 16u * 1024u };
static const uint8_t pal_bank_bit[PAL_BANK_COUNT] = { F3D_VRAM_E, F3D_VRAM_F, F3D_VRAM_G };

static void set_tex_bank_lcd(int bank, bool lcd)
{
    if (bank == TEX_BANK_A)
        vramSetBankA(lcd ? VRAM_A_LCD : VRAM_A_TEXTURE_SLOT0);
    else if (bank == TEX_BANK_C)
        vramSetBankC(lcd ? VRAM_C_LCD : VRAM_C_TEXTURE_SLOT2);
    else if (bank == TEX_BANK_D)
        vramSetBankD(lcd ? VRAM_D_LCD : VRAM_D_TEXTURE_SLOT3);
}

static void set_pal_bank_lcd(int bank, bool lcd)
{
    if (bank == PAL_BANK_E)
        vramSetBankE(lcd ? VRAM_E_LCD : VRAM_E_TEX_PALETTE);
    else if (bank == PAL_BANK_F)
        vramSetBankF(lcd ? VRAM_F_LCD : VRAM_F_TEX_PALETTE_SLOT4);
    else if (bank == PAL_BANK_G)
        vramSetBankG(lcd ? VRAM_G_LCD : VRAM_G_TEX_PALETTE_SLOT5);
}

static volatile uint16_t *tex_bank_ptr(int bank)
{
    if (bank == TEX_BANK_A)
        return (volatile uint16_t *)VRAM_A;
    if (bank == TEX_BANK_C)
        return (volatile uint16_t *)VRAM_C;
    return (volatile uint16_t *)VRAM_D;
}

static volatile uint16_t *pal_bank_ptr(int bank)
{
    if (bank == PAL_BANK_E)
        return (volatile uint16_t *)VRAM_E;
    if (bank == PAL_BANK_F)
        return (volatile uint16_t *)VRAM_F;
    return (volatile uint16_t *)VRAM_G;
}

static void copy_tex_chunk(int bank, uint32_t bank_off, const uint8_t *src, uint32_t bytes)
{
    set_tex_bank_lcd(bank, true);
    copy_to_vram(tex_bank_ptr(bank) + bank_off / 2, src, bytes);
    set_tex_bank_lcd(bank, false);
}

static void copy_idx_chunk(uint32_t bank_off, const uint8_t *src, uint32_t bytes)
{
    vramSetBankB(VRAM_B_LCD);
    copy_to_vram((volatile uint16_t *)VRAM_B + bank_off / 2, src, bytes);
    vramSetBankB(VRAM_B_TEXTURE_SLOT1);
}

static void copy_pal_chunk(int bank, uint32_t bank_off, const uint8_t *src, uint32_t bytes)
{
    set_pal_bank_lcd(bank, true);
    copy_to_vram(pal_bank_ptr(bank) + bank_off / 2, src, bytes);
    set_pal_bank_lcd(bank, false);
}

void f3d_backend_set_vram_banks(uint8_t tex_banks, uint8_t pal_banks)
{
    gx.tex_banks = tex_banks;
    gx.pal_banks = pal_banks;
    gx.upload_head = 0;
    gx.upload_count = 0;
    gx.pal_dedup_hits = 0;
    gx.retired_count = 0;
    gx.material.valid = false;
    memset(gx_textures, 0, sizeof(gx_textures));
    memset(gx_palettes, 0, sizeof(gx_palettes));

    for (int i = 0; i < TEX_BANK_COUNT; i++) {
        uint32_t cap = (tex_banks & tex_bank_bit[i]) ? (128u * 1024u) : 0u;
        f3d_vram_pool_init(&gx_tex_pools[i], tex_bank_base[i], cap);
        if (cap > 0)
            set_tex_bank_lcd(i, false);
    }
    if (tex_banks & F3D_VRAM_B)
        vramSetBankB(VRAM_B_TEXTURE_SLOT1);
    for (int i = 0; i < PAL_BANK_COUNT; i++) {
        uint32_t cap = (pal_banks & pal_bank_bit[i]) ? pal_bank_cap[i] : 0u;
        f3d_vram_pool_init(&gx_pal_pools[i], pal_bank_base[i], cap);
        if (cap > 0)
            set_pal_bank_lcd(i, false);
    }
}

static void hash_palette(const uint8_t *data, uint32_t len, uint64_t *ha, uint64_t *hb)
{
    uint64_t a = 14695981039346656037ULL;
    uint64_t b = 5381ULL;
    for (uint32_t i = 0; i < len; i++) {
        a = (a ^ data[i]) * 1099511628211ULL;
        b = ((b << 5) + b) ^ (uint64_t)(data[i] + i);
    }
    *ha = a;
    *hb = b;
}

static int reserve_texture_parts(uint8_t format, uint8_t flags, uint8_t s_size, uint8_t t_size,
                                 uint32_t tex_bytes, const uint8_t *pal_src, uint32_t pal_bytes)
{
    int slot = -1;
    for (int i = 0; i < GX_MAX_TEXTURES; i++) {
        if (!gx_textures[i].in_use) {
            slot = i;
            break;
        }
    }
    if (slot < 0)
        return F3D_LOAD_NO_SLOT;

    // 4x4 texels must sit in Bank A or C so Bank B mirrors their palette indices.
    // Paletted textures prefer Bank D first to leave A & C free for 4x4.
    static const int8_t order_4x4[2] = { TEX_BANK_A, TEX_BANK_C };
    static const int8_t order_pal[3] = { TEX_BANK_D, TEX_BANK_A, TEX_BANK_C };
    const int8_t *tex_order = (format == TEX_FMT_COMP4X4) ? order_4x4 : order_pal;
    int tex_tries = (format == TEX_FMT_COMP4X4) ? 2 : 3;

    int8_t tex_bank = -1;
    uint32_t tex_at = 0;
    for (int i = 0; i < tex_tries; i++) {
        int8_t b = tex_order[i];
        if (f3d_vram_pool_alloc(&gx_tex_pools[b], tex_bytes, 8u, &tex_at)) {
            tex_bank = b;
            break;
        }
    }
    if (tex_bank < 0)
        return F3D_LOAD_NO_VRAM;

    int8_t pal_bank = -1;
    int16_t pal_entry = -1;
    uint32_t pal_at = 0;
    uint32_t own_pal_bytes = 0;
    if (pal_bytes > 0) {
        uint32_t pal_align = (format == TEX_FMT_PAL4) ? 8u : 16u;
        uint64_t ha = 0, hb = 0;
        hash_palette(pal_src, pal_bytes, &ha, &hb);
        for (int16_t i = 0; i < GX_MAX_TEXTURES; i++) {
            gx_palette *e = &gx_palettes[i];
            if (e->ref_count > 0 && e->ready && e->pal_bytes == pal_bytes && e->hash_a == ha &&
                e->hash_b == hb && (e->pal_offset & (pal_align - 1u)) == 0) {
                e->ref_count++;
                gx.pal_dedup_hits++;
                pal_entry = i;
                pal_bank = e->pal_bank;
                pal_at = e->pal_offset;
                break;
            }
        }
        if (pal_entry < 0) {
            for (int16_t i = 0; i < GX_MAX_TEXTURES; i++) {
                if (gx_palettes[i].ref_count == 0) {
                    pal_entry = i;
                    break;
                }
            }
            if (pal_entry >= 0) {
                for (int8_t b = 0; b < PAL_BANK_COUNT; b++) {
                    if (f3d_vram_pool_alloc(&gx_pal_pools[b], pal_bytes, pal_align, &pal_at)) {
                        pal_bank = b;
                        break;
                    }
                }
            }
            if (pal_bank < 0) {
                f3d_vram_pool_free(&gx_tex_pools[tex_bank], tex_at, tex_bytes);
                return F3D_LOAD_NO_PALETTE;
            }
            gx_palettes[pal_entry] = (gx_palette){
                .hash_a = ha,
                .hash_b = hb,
                .pal_offset = pal_at,
                .pal_bytes = pal_bytes,
                .pal_bank = pal_bank,
                .ref_count = 1,
                .ready = false,
            };
            own_pal_bytes = pal_bytes;
        }
    }

    uint32_t pal_shift = (format == TEX_FMT_PAL4) ? 3u : 4u;
    gx_texture *t = &gx_textures[slot];
    t->teximage_param = (tex_at >> 3) | ((uint32_t)(flags & 0x03u) << 16) |
                        ((uint32_t)s_size << 20) | ((uint32_t)t_size << 23) |
                        ((uint32_t)format << 26) | ((uint32_t)((flags >> 2) & 1u) << 29);
    t->pltt_base = pal_at >> pal_shift;
    t->tex_offset = tex_at;
    t->tex_bytes = tex_bytes;
    t->pal_offset = pal_at;
    t->pal_bytes = own_pal_bytes;
    t->tex_bank = tex_bank;
    t->pal_bank = pal_bank;
    t->pal_entry = pal_entry;
    t->placeholder_color = 0;
    t->in_use = true;
    t->ready = false;
    return slot;
}

static int reserve_texture(const uint8_t *f3dt, uint32_t size, f3dt_header *out_h,
                           uint32_t *out_idx_off, uint32_t *out_idx_bytes)
{
    f3dt_header h;
    if (f3dt == NULL || size < sizeof(h))
        return -1;
    memcpy(&h, f3dt, sizeof(h));
    if (memcmp(h.magic, "F3DT", 4) != 0 || h.version != 1 || h.file_size > size)
        return -1;
    if (h.format < TEX_FMT_PAL4 || h.format > TEX_FMT_COMP4X4)
        return -1;
    if (h.tex_offset > h.file_size || h.tex_bytes > h.file_size - h.tex_offset)
        return -1;

    uint32_t idx_off = 0, idx_bytes = 0;
    if (h.format == TEX_FMT_COMP4X4) {
        if ((h.tex_bytes & 3u) != 0)
            return F3D_LOAD_INVALID;
        if ((gx.tex_banks & F3D_VRAM_B) == 0)
            return F3D_LOAD_NO_VRAM;
        idx_bytes = h.tex_bytes / 2u;
        uint32_t padded_tex = (h.tex_bytes + 3u) & ~3u;
        if (padded_tex > h.file_size - h.tex_offset)
            return -1;
        idx_off = h.tex_offset + padded_tex;
        if (idx_bytes > h.file_size - idx_off)
            return -1;
    }
    uint32_t pal_bytes = (uint32_t)h.pal_colors * 2u;
    if (h.pal_offset > h.file_size || pal_bytes > h.file_size - h.pal_offset)
        return -1;

    int slot = reserve_texture_parts(h.format, h.flags, h.s_size, h.t_size, h.tex_bytes,
                                     f3dt + h.pal_offset, pal_bytes);
    if (slot < 0)
        return slot;

    *out_h = h;
    *out_idx_off = idx_off;
    *out_idx_bytes = idx_bytes;
    return slot;
}

static uint32_t calc_idx_bank_off(const gx_texture *t)
{
    uint32_t local = t->tex_offset - tex_bank_base[t->tex_bank];
    return (t->tex_bank == TEX_BANK_C ? 0x10000u : 0u) + (local >> 1);
}

int f3d_backend_load_texture(const uint8_t *f3dt, uint32_t size)
{
    f3dt_header h;
    uint32_t idx_off = 0, idx_bytes = 0;
    int slot = reserve_texture(f3dt, size, &h, &idx_off, &idx_bytes);
    if (slot < 0)
        return slot;

    gx_texture *t = &gx_textures[slot];
    copy_tex_chunk(t->tex_bank, t->tex_offset - tex_bank_base[t->tex_bank], f3dt + h.tex_offset,
                   t->tex_bytes);
    if (idx_bytes > 0)
        copy_idx_chunk(calc_idx_bank_off(t), f3dt + idx_off, idx_bytes);
    if (t->pal_bytes > 0) {
        copy_pal_chunk(t->pal_bank, t->pal_offset - pal_bank_base[t->pal_bank],
                       f3dt + h.pal_offset, t->pal_bytes);
        gx_palettes[t->pal_entry].ready = true;
    }
    t->ready = true;
    return slot;
}

static int gx_dim_code(uint16_t px)
{
    for (int code = 0; code <= 7; code++) {
        if (px == (uint16_t)(8u << code))
            return code;
    }
    return -1;
}

static bool validate_raw_texture(const f3d_raw_texture *desc, int *s_code, int *t_code,
                                 uint32_t *pal_bytes)
{
    if (desc == NULL || desc->texels == NULL || desc->tex_bytes == 0)
        return false;
    if (desc->format < TEX_FMT_PAL4 || desc->format > TEX_FMT_COMP4X4)
        return false;
    *s_code = gx_dim_code(desc->width);
    *t_code = gx_dim_code(desc->height);
    if (*s_code < 0 || *t_code < 0)
        return false;
    if (desc->format == TEX_FMT_COMP4X4 &&
        ((gx.tex_banks & F3D_VRAM_B) == 0 || desc->idx == NULL || (desc->tex_bytes & 3u) != 0))
        return false;
    *pal_bytes = (uint32_t)desc->pal_colors * 2u;
    if (*pal_bytes > 0 && desc->palette == NULL)
        return false;
    return true;
}

int f3d_backend_load_texture_raw(const f3d_raw_texture *desc)
{
    int s_code = 0, t_code = 0;
    uint32_t pal_bytes = 0;
    if (!validate_raw_texture(desc, &s_code, &t_code, &pal_bytes))
        return -1;

    int slot = reserve_texture_parts(desc->format, desc->flags, (uint8_t)s_code, (uint8_t)t_code,
                                     desc->tex_bytes, (const uint8_t *)desc->palette, pal_bytes);
    if (slot < 0)
        return slot;

    gx_texture *t = &gx_textures[slot];
    copy_tex_chunk(t->tex_bank, t->tex_offset - tex_bank_base[t->tex_bank], desc->texels,
                   t->tex_bytes);
    if (desc->format == TEX_FMT_COMP4X4)
        copy_idx_chunk(calc_idx_bank_off(t), desc->idx, t->tex_bytes / 2u);
    if (t->pal_bytes > 0) {
        copy_pal_chunk(t->pal_bank, t->pal_offset - pal_bank_base[t->pal_bank],
                       (const uint8_t *)desc->palette, t->pal_bytes);
        gx_palettes[t->pal_entry].ready = true;
    }
    t->ready = true;
    return slot;
}

void f3d_backend_clear_textures(void)
{
    f3d_backend_set_vram_banks(gx.tex_banks, gx.pal_banks);
}

static void release_texture_vram(int8_t tex_bank, uint32_t tex_offset, uint32_t tex_bytes,
                                 int16_t pal_entry);

static bool update_palette_entry(int16_t pal_entry, const uint16_t *palette, uint32_t pal_bytes)
{
    if (pal_entry < 0)
        return false;
    gx_palette *e = &gx_palettes[pal_entry];
    if (e->ref_count == 0 || !e->ready || e->pal_bytes != pal_bytes)
        return false;
    uint64_t ha = 0, hb = 0;
    hash_palette((const uint8_t *)palette, pal_bytes, &ha, &hb);
    copy_pal_chunk(e->pal_bank, e->pal_offset - pal_bank_base[e->pal_bank],
                   (const uint8_t *)palette, pal_bytes);
    e->hash_a = ha;
    e->hash_b = hb;
    return true;
}

bool f3d_backend_update_palette_shared(int slot, const uint16_t *palette, uint16_t pal_colors)
{
    if (slot < 0 || slot >= GX_MAX_TEXTURES || palette == NULL || pal_colors == 0)
        return false;
    gx_texture *t = &gx_textures[slot];
    if (!t->in_use || !t->ready)
        return false;
    return update_palette_entry(t->pal_entry, palette, (uint32_t)pal_colors * 2u);
}

bool f3d_backend_update_palette(int slot, const uint16_t *palette, uint16_t pal_colors)
{
    if (slot < 0 || slot >= GX_MAX_TEXTURES || palette == NULL || pal_colors == 0)
        return false;
    gx_texture *t = &gx_textures[slot];
    if (!t->in_use || !t->ready)
        return false;

    uint32_t pal_bytes = (uint32_t)pal_colors * 2u;
    if (t->pal_entry >= 0 && gx_palettes[t->pal_entry].ref_count == 1 &&
        update_palette_entry(t->pal_entry, palette, pal_bytes))
        return true;

    uint32_t format = (t->teximage_param >> 26) & 7u;
    uint32_t pal_align = (format == TEX_FMT_PAL4) ? 8u : 16u;
    uint32_t pal_shift = (format == TEX_FMT_PAL4) ? 3u : 4u;
    uint64_t ha = 0, hb = 0;
    hash_palette((const uint8_t *)palette, pal_bytes, &ha, &hb);

    int16_t new_entry = -1;
    int8_t new_bank = -1;
    uint32_t new_at = 0;
    for (int16_t i = 0; i < GX_MAX_TEXTURES; i++) {
        if (gx_palettes[i].ref_count == 0) {
            new_entry = i;
            break;
        }
    }
    if (new_entry < 0)
        return false;
    for (int8_t b = 0; b < PAL_BANK_COUNT; b++) {
        if (f3d_vram_pool_alloc(&gx_pal_pools[b], pal_bytes, pal_align, &new_at)) {
            new_bank = b;
            break;
        }
    }
    if (new_bank < 0)
        return false;

    copy_pal_chunk(new_bank, new_at - pal_bank_base[new_bank], (const uint8_t *)palette, pal_bytes);
    gx_palettes[new_entry] = (gx_palette){
        .hash_a = ha,
        .hash_b = hb,
        .pal_offset = new_at,
        .pal_bytes = pal_bytes,
        .pal_bank = new_bank,
        .ref_count = 1,
        .ready = true,
    };

    int16_t old_entry = t->pal_entry;
    if (old_entry >= 0) {
        uint32_t reclaim_at = t->last_used_frame + 2u;
        if (t->drawn && (int32_t)(gx.frame_seq - reclaim_at) < 0 &&
            gx.retired_count < GX_MAX_TEXTURES) {
            gx_retired[gx.retired_count++] = (gx_retired_vram){
                .tex_offset = 0,
                .tex_bytes = 0,
                .reclaim_at = reclaim_at,
                .tex_bank = -1,
                .pal_entry = old_entry,
            };
        } else {
            release_texture_vram(-1, 0, 0, old_entry);
        }
    }

    t->pltt_base = new_at >> pal_shift;
    t->pal_offset = new_at;
    t->pal_bytes = pal_bytes;
    t->pal_bank = new_bank;
    t->pal_entry = new_entry;
    if (gx.material.texture == slot)
        gx.material.valid = false;
    return true;
}

static void release_texture_vram(int8_t tex_bank, uint32_t tex_offset, uint32_t tex_bytes,
                                 int16_t pal_entry)
{
    if (tex_bank >= 0 && tex_bytes > 0)
        f3d_vram_pool_free(&gx_tex_pools[tex_bank], tex_offset, tex_bytes);
    if (pal_entry >= 0) {
        gx_palette *e = &gx_palettes[pal_entry];
        if (e->ref_count > 0 && --e->ref_count == 0) {
            if (e->pal_bank >= 0 && e->pal_bytes > 0)
                f3d_vram_pool_free(&gx_pal_pools[e->pal_bank], e->pal_offset, e->pal_bytes);
            memset(e, 0, sizeof(*e));
        }
    }
}

static void reclaim_retired_vram(void)
{
    uint32_t kept = 0;
    for (uint32_t i = 0; i < gx.retired_count; i++) {
        gx_retired_vram *r = &gx_retired[i];
        if ((int32_t)(gx.frame_seq - r->reclaim_at) >= 0) {
            release_texture_vram(r->tex_bank, r->tex_offset, r->tex_bytes, r->pal_entry);
        } else {
            gx_retired[kept++] = *r;
        }
    }
    gx.retired_count = kept;
}

void f3d_backend_free_texture(int slot)
{
    if (slot < 0 || slot >= GX_MAX_TEXTURES || !gx_textures[slot].in_use)
        return;

    // Remove any pending upload job for this slot while preserving FIFO order.
    if (gx.upload_count > 0) {
        uint32_t kept = 0;
        gx_upload_job tmp[GX_UPLOAD_QUEUE_CAP];
        for (uint32_t i = 0; i < gx.upload_count; i++) {
            uint32_t idx = (gx.upload_head + i) % GX_UPLOAD_QUEUE_CAP;
            if (gx_upload_queue[idx].slot != slot)
                tmp[kept++] = gx_upload_queue[idx];
        }
        for (uint32_t i = 0; i < kept; i++)
            gx_upload_queue[i] = tmp[i];
        gx.upload_head = 0;
        gx.upload_count = kept;
    }

    gx_texture *t = &gx_textures[slot];
    uint32_t reclaim_at = t->last_used_frame + 2u;
    if (t->drawn && (int32_t)(gx.frame_seq - reclaim_at) < 0 &&
        gx.retired_count < GX_MAX_TEXTURES) {
        gx_retired[gx.retired_count++] = (gx_retired_vram){
            .tex_offset = t->tex_offset,
            .tex_bytes = t->tex_bytes,
            .reclaim_at = reclaim_at,
            .tex_bank = t->tex_bank,
            .pal_entry = t->pal_entry,
        };
    } else {
        release_texture_vram(t->tex_bank, t->tex_offset, t->tex_bytes, t->pal_entry);
    }
    memset(t, 0, sizeof(*t));
    if (gx.material.texture == slot)
        gx.material.valid = false;
}

void f3d_backend_free_all_textures(void)
{
    for (int i = 0; i < GX_MAX_TEXTURES; i++)
        f3d_backend_free_texture(i);
}

bool f3d_backend_vram_empty(void)
{
    f3d_tex_stats s = f3d_backend_tex_stats();
    return s.pending == 0 && gx.retired_count == 0 && s.tex_vram_used == 0 && s.pal_vram_used == 0;
}

static int push_upload_job(int slot, uint16_t placeholder_color, const uint8_t *tex_src,
                           const uint8_t *idx_src, const uint8_t *pal_src, uint32_t idx_bytes)
{
    gx_texture *t = &gx_textures[slot];
    t->placeholder_color = placeholder_color & 0x7FFFu;

    uint32_t tail = (gx.upload_head + gx.upload_count) % GX_UPLOAD_QUEUE_CAP;
    gx_upload_queue[tail] = (gx_upload_job){
        .tex_src = tex_src,
        .idx_src = idx_bytes > 0 ? idx_src : NULL,
        .pal_src = t->pal_bytes > 0 ? pal_src : NULL,
        .tex_bytes = t->tex_bytes,
        .idx_bytes = idx_bytes,
        .pal_bytes = t->pal_bytes,
        .tex_done = 0,
        .idx_done = 0,
        .pal_done = 0,
        .idx_bank_off = idx_bytes > 0 ? calc_idx_bank_off(t) : 0,
        .slot = (int16_t)slot,
    };
    gx.upload_count++;
    return slot;
}

int f3d_backend_queue_texture(const uint8_t *f3dt, uint32_t size, uint16_t placeholder_color)
{
    if (gx.upload_count >= GX_UPLOAD_QUEUE_CAP)
        return F3D_LOAD_QUEUE_FULL;
    f3dt_header h;
    uint32_t idx_off = 0, idx_bytes = 0;
    int slot = reserve_texture(f3dt, size, &h, &idx_off, &idx_bytes);
    if (slot < 0)
        return slot;
    return push_upload_job(slot, placeholder_color, f3dt + h.tex_offset, f3dt + idx_off,
                           f3dt + h.pal_offset, idx_bytes);
}

int f3d_backend_queue_texture_raw(const f3d_raw_texture *desc, uint16_t placeholder_color)
{
    if (gx.upload_count >= GX_UPLOAD_QUEUE_CAP)
        return F3D_LOAD_QUEUE_FULL;
    int s_code = 0, t_code = 0;
    uint32_t pal_bytes = 0;
    if (!validate_raw_texture(desc, &s_code, &t_code, &pal_bytes))
        return -1;

    int slot = reserve_texture_parts(desc->format, desc->flags, (uint8_t)s_code, (uint8_t)t_code,
                                     desc->tex_bytes, (const uint8_t *)desc->palette, pal_bytes);
    if (slot < 0)
        return slot;
    uint32_t idx_bytes = (desc->format == TEX_FMT_COMP4X4) ? (desc->tex_bytes / 2u) : 0u;
    return push_upload_job(slot, placeholder_color, desc->texels, desc->idx,
                           (const uint8_t *)desc->palette, idx_bytes);
}

bool f3d_backend_texture_ready(int slot)
{
    if (slot < 0 || slot >= GX_MAX_TEXTURES)
        return false;
    return gx_textures[slot].in_use && gx_textures[slot].ready;
}

static inline bool in_safe_upload_window(void)
{
    uint16_t v = REG_F3D_VCOUNT;
    return v >= 192 && v < 206;
}

uint32_t f3d_backend_service_uploads(uint32_t max_bytes)
{
    if (gx.upload_count == 0)
        return 0;
    if (!in_safe_upload_window()) {
        gx.late_uploads++;
        return 0;
    }

    uint32_t total = 0;
    while (gx.upload_count > 0 && in_safe_upload_window()) {
        if (max_bytes > 0 && total >= max_bytes)
            break;
        gx_upload_job *job = &gx_upload_queue[gx.upload_head];
        gx_texture *t = &gx_textures[job->slot];

        uint32_t budget = GX_UPLOAD_CHUNK_BYTES;
        if (max_bytes > 0 && max_bytes - total < budget)
            budget = max_bytes - total;

        if (job->tex_done < job->tex_bytes) {
            uint32_t n = job->tex_bytes - job->tex_done;
            if (n > budget)
                n = budget;
            uint32_t bank_off = (t->tex_offset - tex_bank_base[t->tex_bank]) + job->tex_done;
            copy_tex_chunk(t->tex_bank, bank_off, job->tex_src + job->tex_done, n);
            job->tex_done += n;
            total += n;
        } else if (job->idx_done < job->idx_bytes) {
            uint32_t n = job->idx_bytes - job->idx_done;
            if (n > budget)
                n = budget;
            copy_idx_chunk(job->idx_bank_off + job->idx_done, job->idx_src + job->idx_done, n);
            job->idx_done += n;
            total += n;
        } else if (job->pal_done < job->pal_bytes) {
            uint32_t n = job->pal_bytes - job->pal_done;
            if (n > budget)
                n = budget;
            uint32_t bank_off = (t->pal_offset - pal_bank_base[t->pal_bank]) + job->pal_done;
            copy_pal_chunk(t->pal_bank, bank_off, job->pal_src + job->pal_done, n);
            job->pal_done += n;
            total += n;
        }

        if (job->tex_done >= job->tex_bytes && job->idx_done >= job->idx_bytes &&
            job->pal_done >= job->pal_bytes) {
            if (t->pal_entry >= 0 && t->pal_bytes > 0)
                gx_palettes[t->pal_entry].ready = true;
            t->ready = true;
            gx.upload_head = (gx.upload_head + 1) % GX_UPLOAD_QUEUE_CAP;
            gx.upload_count--;
            gx.uploads_completed++;
        }
    }
    return total;
}

f3d_tex_stats f3d_backend_tex_stats(void)
{
    uint32_t tex_used = 0, pal_used = 0, tex_big = 0, pal_big = 0;
    for (int i = 0; i < TEX_BANK_COUNT; i++) {
        tex_used += f3d_vram_pool_used(&gx_tex_pools[i]);
        uint32_t big = f3d_vram_pool_largest_free(&gx_tex_pools[i]);
        tex_big = big > tex_big ? big : tex_big;
    }
    for (int i = 0; i < PAL_BANK_COUNT; i++) {
        pal_used += f3d_vram_pool_used(&gx_pal_pools[i]);
        uint32_t big = f3d_vram_pool_largest_free(&gx_pal_pools[i]);
        pal_big = big > pal_big ? big : pal_big;
    }
    return (f3d_tex_stats){
        .pending = gx.upload_count,
        .completed = gx.uploads_completed,
        .late_uploads = gx.late_uploads,
        .tex_vram_used = tex_used,
        .pal_vram_used = pal_used,
        .pal_dedup_hits = gx.pal_dedup_hits,
        .tex_largest_free = tex_big,
        .pal_largest_free = pal_big,
    };
}

int f3d_backend_load_meshes(const uint8_t *f3dm, uint32_t size, f3d_arena *perm,
                            f3d_arena *staging)
{
    return f3d_backend_load_meshes_mapped(f3dm, size, perm, staging, NULL, 0);
}

int f3d_backend_load_meshes_mapped(const uint8_t *f3dm, uint32_t size, f3d_arena *perm,
                                   f3d_arena *staging, const int16_t *slot_of, uint32_t map_count)
{
    f3dm_header h;
    if (gx.meshes != NULL || size < sizeof(h)) // one pack for now
        return -1;
    memcpy(&h, f3dm, sizeof(h));
    uint32_t mesh_bytes = h.mesh_count * sizeof(f3dm_mesh);
    uint32_t part_bytes = h.part_count * sizeof(f3dm_part);
    uint32_t mat_bytes = h.material_count * sizeof(f3dm_material);
    uint32_t table_bytes = mesh_bytes + part_bytes + mat_bytes;
    if (memcmp(h.magic, "F3DM", 4) != 0 || h.version != F3DM_VERSION || h.file_size > size ||
        h.lists_offset != sizeof(h) + table_bytes || h.lists_offset >= h.file_size)
        return -1;
    if (staging == NULL && ((uintptr_t)f3dm & 3u) != 0)
        return -1;

    const f3dm_mesh *meshes;
    const f3dm_part *parts;
    f3dm_material *materials;
    if (staging == NULL) {
        meshes = (const f3dm_mesh *)(f3dm + sizeof(h));
        parts = (const f3dm_part *)(f3dm + sizeof(h) + mesh_bytes);
        uint8_t *mat_buf = f3d_arena_alloc(perm, mat_bytes, 4);
        if (mat_buf == NULL)
            return -1;
        memcpy(mat_buf, f3dm + sizeof(h) + mesh_bytes + part_bytes, mat_bytes);
        materials = (f3dm_material *)mat_buf;
    } else {
        uint8_t *tables = f3d_arena_alloc(perm, table_bytes, 4);
        if (tables == NULL)
            return -1;
        memcpy(tables, f3dm + sizeof(h), table_bytes);
        meshes = (const f3dm_mesh *)tables;
        parts = (const f3dm_part *)(tables + mesh_bytes);
        materials = (f3dm_material *)(tables + mesh_bytes + part_bytes);
    }

    // Pack texture numbers become the slots the caller loaded them into.
    if (slot_of != NULL) {
        for (int i = 0; i < h.material_count; i++) {
            int t = materials[i].texture;
            if (t < 0)
                continue;
            if ((uint32_t)t >= map_count || slot_of[t] < -1 || slot_of[t] >= GX_MAX_TEXTURES)
                return -1;
            materials[i].texture = slot_of[t];
        }
    }

    uint32_t list_bytes = h.file_size - h.lists_offset;
    for (int i = 0; i < h.mesh_count; i++)
        if (meshes[i].first_part + meshes[i].part_count > h.part_count)
            return -1;
    for (int i = 0; i < h.part_count; i++) {
        const f3dm_part *p = &parts[i];
        if (p->material >= h.material_count || p->words == 0 || p->words > F3D_DMA_WORD_MASK ||
            (p->list & 3) != 0 || p->list > list_bytes || p->words * 4 > list_bytes - p->list)
            return -1;
    }

    const uint8_t *lists;
    if (staging == NULL) {
        lists = f3dm + h.lists_offset;
    } else {
        // Whole cache lines, so flushing never touches a neighbour.
        uint32_t padded = (list_bytes + CACHE_LINE - 1) & ~(uint32_t)(CACHE_LINE - 1);
        uint8_t *dst = f3d_arena_alloc(staging, padded, CACHE_LINE);
        if (dst == NULL)
            return -1;
        memcpy(dst, f3dm + h.lists_offset, list_bytes);
        // DMA reads physical memory, so push the copy out of the data cache.
        DC_FlushRange(dst, padded);
        lists = dst;
    }

    gx.meshes = meshes;
    gx.parts = parts;
    gx.materials = materials;
    gx.lists = lists;
    gx.mesh_count = h.mesh_count;
    gx.material_count = h.material_count;
    gx_pack.part_count = h.part_count;
    gx_pack.list_bytes = list_bytes;
    return 0;
}

void f3d_backend_unload_meshes(void)
{
    gx_flush_pending(); // the DMA reads the lists we are about to give back
    gx.meshes = NULL;
    gx.parts = NULL;
    gx.materials = NULL;
    gx.lists = NULL;
    gx.mesh_count = 0;
    gx.material_count = 0;
    gx.material.valid = false;
    gx_pack.part_count = 0;
    gx_pack.list_bytes = 0;
}

uint8_t *f3d_backend_mesh_lists(uint32_t *bytes)
{
    if (bytes != NULL)
        *bytes = gx.lists != NULL ? gx_pack.list_bytes : 0;
    return (uint8_t *)gx.lists;
}

bool f3d_backend_set_part(int part, uint32_t list, uint32_t words, int material)
{
    if (gx.lists == NULL || part < 0 || (uint32_t)part >= gx_pack.part_count || material < 0 ||
        material >= gx.material_count || words == 0 || words > F3D_DMA_WORD_MASK ||
        (list & 3) != 0 || list > gx_pack.list_bytes || words * 4 > gx_pack.list_bytes - list)
        return false;
    gx_flush_pending(); // the DMA may still read the old list
    // DMA reads memory, not the cache: push the new list out of it.
    DC_FlushRange(gx.lists + list, words * 4);
    f3dm_part *p = (f3dm_part *)&gx.parts[part];
    p->list = list;
    p->words = words;
    p->material = (uint16_t)material;
    gx.material.valid = false;
    return true;
}

bool f3d_backend_set_mesh(int mesh, const f3d_mesh_desc *desc)
{
    if (gx.meshes == NULL || desc == NULL || mesh < 0 || mesh >= gx.mesh_count ||
        desc->radius < 0 || (uint32_t)desc->first_part + desc->part_count > gx_pack.part_count)
        return false;
    f3dm_mesh *m = (f3dm_mesh *)&gx.meshes[mesh];
    *m = (f3dm_mesh){ .centre = desc->centre, .radius = desc->radius,
                      .first_part = desc->first_part, .part_count = desc->part_count,
                      .polys = desc->polys, .verts = desc->verts };
    return true;
}

int f3d_backend_material_texture(int material)
{
    if (material < 0 || material >= gx.material_count)
        return -1;
    return gx.materials[material].texture;
}

void f3d_backend_set_material_color(int material, uint16_t diffuse, uint16_t ambient)
{
    if (material < 0 || material >= gx.material_count)
        return;
    uint32_t *p = &gx.materials[material].dif_amb;
    // Bit 15 (diffuse is also the vertex colour) belongs to the material.
    *p = (*p & 0x8000u) | (diffuse & 0x7FFFu) | (uint32_t)(ambient & 0x7FFF) << 16;
}

static uint32_t pack_dir10(fx32 v)
{
    int32_t x = v >> 3; // 20.12 -> 1.0.9
    if (x > 511)
        x = 511;
    if (x < -512)
        x = -512;
    return (uint32_t)x & 0x3FF;
}

void f3d_backend_set_light(f3d_vec3 dir, uint16_t color)
{
    gx.light_vector = pack_dir10(dir.x) | (pack_dir10(dir.y) << 10) | (pack_dir10(dir.z) << 20);
    gx.light_color = color & 0x7FFF; // light 0 in bits 30-31
}

void f3d_backend_configure(const f3d_render_config *config)
{
    // Clear colour: BGR555, alpha 0 or 31, polygon ID 0 (bits 24-29), no fog.
    gx.clear_color = (config->clear_color & 0x7FFFu) | (config->clear_transparent ? 0u : 31u << 16);
    REG_F3D_CLEAR_COLOR = gx.clear_color;
    gx.swap_param = config->w_buffer ? 2u : 0u; // bit 1: W buffering
    gx.hw_counts = !config->skip_hw_counts;
    if (!gx.hw_counts)
        gx.last_counted = false;
    // Writing 1 clears an error flag, so leave them 0 for begin_frame to collect.
    uint16_t ctrl = REG_F3D_DISP3DCNT & (uint16_t)~(D3D_ACK_UNDERFLOW | D3D_ACK_OVERFLOW | D3D_BLEND);
    REG_F3D_DISP3DCNT = ctrl | (config->blend ? D3D_BLEND : 0u);
}

void f3d_backend_set_fog(const f3d_fog_config *config)
{
    uint16_t ctrl = REG_F3D_DISP3DCNT & (uint16_t)~(D3D_ACK_UNDERFLOW | D3D_ACK_OVERFLOW |
                                                    D3D_FOG_ENABLE | D3D_FOG_SHIFT_MASK);
    if (config == NULL || !config->enable) {
        REG_F3D_DISP3DCNT = ctrl;
        return;
    }

    uint32_t alpha = (uint32_t)(config->alpha & 0x1Fu);
    REG_F3D_FOG_COLOR = (config->color & 0x7FFFu) | (alpha << 16);
    REG_F3D_FOG_OFFSET = config->offset & 0x7FFFu;

    uint32_t max_d = (config->max_density == 0 || config->max_density > 127u)
                         ? 127u
                         : config->max_density;
    for (int w = 0; w < 8; w++) {
        uint32_t packed = 0;
        for (int k = 0; k < 4; k++) {
            uint32_t i = (uint32_t)(w * 4 + k);
            uint32_t d = (config->curve == F3D_FOG_EXP)
                             ? (max_d * i * i) / (31u * 31u)
                             : (max_d * i) / 31u;
            packed |= (d & 0x7Fu) << (k * 8);
        }
        REG_F3D_FOG_TABLE[w] = packed;
    }
    REG_F3D_DISP3DCNT = ctrl | D3D_FOG_ENABLE | D3D_FOG_SHIFT(config->shift);
}

void f3d_backend_set_viewport(int x, int y, int width, int height)
{
    gx_flush_pending();
    // The hardware origin is bottom left: flip y around the 192 line screen.
    uint32_t x1 = (uint32_t)x & 0xFF, x2 = (uint32_t)(x + width - 1) & 0xFF;
    uint32_t y1 = (uint32_t)(191 - (y + height - 1)) & 0xFF, y2 = (uint32_t)(191 - y) & 0xFF;
    gx.viewport = x1 | (y1 << 8) | (x2 << 16) | (y2 << 24);
    GX_CMD(GXCMD_VIEWPORT) = gx.viewport;
}

// Not inlined: its bursts need ARM state, and GCC would put it in Thumb callers.
ITCM_CODE F3D_ARM_CODE __attribute__((noinline)) static void load_projection(const fx32 projection[16])
{
    GX_CMD(GXCMD_MTX_MODE) = GX_MTX_PROJECTION;
    GX_FIFO = GXCMD_MTX_LOAD_4x4;
    gx_send16(projection);
    GX_CMD(GXCMD_MTX_MODE) = GX_MTX_POSITION_VECTOR;
}

// Keep a copy for end_screen, and the planes for culling. The planes and the
// lengths they have collected stay when the projection is the same again.
ITCM_CODE F3D_ARM_CODE static void store_projection(const fx32 projection[16])
{
    fx32 changed = 0;
    for (int i = 0; i < 16; i++) {
        changed |= gx.projection[i] ^ projection[i];
        gx.projection[i] = projection[i];
    }
    if (changed)
        f3d_frustum_from_projection(&gx.frustum, projection);
}

void f3d_backend_set_projection(const fx32 projection[16])
{
    store_projection(projection);
    gx_flush_pending();
    load_projection(projection);
}

ITCM_CODE F3D_ARM_CODE void f3d_backend_begin_frame(const fx32 projection[16], const fx32 view[12])
{
    gx.frame_seq++;
    if (gx.retired_count > 0)
        reclaim_retired_vram();
    gx.stats = (f3d_frame_stats){ 0 };
    gx.matrix_pushed = false;
    gx.material.valid = false;
    gx_collect_errors();
    store_projection(projection);
    fx32 off = 0; // collects every difference from the identity
    for (int i = 0; i < 12; i++) {
        gx.view[i] = view[i];
        off |= view[i] ^ (i == 0 || i == 4 || i == 8 ? FX_ONE : 0);
    }
    gx.view_is_identity = off == 0;

    load_projection(projection);
    GX_FIFO = GXCMD_MTX_LOAD_4x3;
    gx_send12(view);

    // The hardware rotates the light by the current vector matrix when it
    // is set, so setting it right after the view load keeps it world-fixed.
    GX_CMD(GXCMD_LIGHT_VECTOR) = gx.light_vector;
    GX_CMD(GXCMD_LIGHT_COLOR) = gx.light_color;
}

// Write the registers that differ from the last list's. DMA must be idle.
static inline __attribute__((always_inline)) void send_material(const f3dm_material *mat, int slot)
{
    gx_material_state *last = &gx.material;
    bool all = !last->valid;
    // With bit 15 this also sets the vertex colour, which a list may have
    // changed since.
    if (all || mat->dif_amb != last->dif_amb || (mat->dif_amb & 0x8000))
        GX_CMD(GXCMD_DIF_AMB) = last->dif_amb = mat->dif_amb;
    if (all || mat->spe_emi != last->spe_emi)
        GX_CMD(GXCMD_SPE_EMI) = last->spe_emi = mat->spe_emi;
    if (all || mat->polygon_attr != last->polygon_attr)
        GX_CMD(GXCMD_POLYGON_ATTR) = last->polygon_attr = mat->polygon_attr;
    if (slot < 0 || slot >= GX_MAX_TEXTURES || !gx_textures[slot].in_use)
        slot = -1;
    if (slot >= 0 && !gx_textures[slot].ready) {
        // Draw flat placeholder colour until the texture finishes streaming.
        uint16_t c = gx_textures[slot].placeholder_color;
        uint16_t amb = (uint16_t)(((c & 0x1Fu) >> 1) | ((((c >> 5) & 0x1Fu) >> 1) << 5) |
                                  ((((c >> 10) & 0x1Fu) >> 1) << 10));
        GX_CMD(GXCMD_DIF_AMB) = (uint32_t)c | ((uint32_t)amb << 16) | (mat->dif_amb & 0x8000u);
        last->dif_amb = 0xFFFFFFFFu;
        if (all || last->texture != -2) {
            last->texture = -2;
            GX_CMD(GXCMD_TEXIMAGE_PARAM) = 0;
        }
    } else if (all || slot != last->texture) {
        last->texture = slot;
        if (slot >= 0) {
            gx_textures[slot].drawn = true;
            gx_textures[slot].last_used_frame = gx.frame_seq;
            GX_CMD(GXCMD_TEXIMAGE_PARAM) = gx_textures[slot].teximage_param;
            GX_CMD(GXCMD_PLTT_BASE) = gx_textures[slot].pltt_base;
        } else {
            GX_CMD(GXCMD_TEXIMAGE_PARAM) = 0;
        }
    }
    last->valid = true;
}

bool f3d_backend_bind_texture(int slot)
{
    gx_flush_pending();
    if (slot >= 0 && slot < GX_MAX_TEXTURES && gx_textures[slot].in_use && gx_textures[slot].ready) {
        gx_textures[slot].drawn = true;
        gx_textures[slot].last_used_frame = gx.frame_seq;
        GX_CMD(GXCMD_TEXIMAGE_PARAM) = gx_textures[slot].teximage_param;
        GX_CMD(GXCMD_PLTT_BASE) = gx_textures[slot].pltt_base;
        gx.material.texture = slot;
        gx.material.valid = true;
        return true;
    }
    GX_CMD(GXCMD_TEXIMAGE_PARAM) = 0;
    gx.material.texture = -1;
    gx.material.valid = true;
    return false;
}

// Send a mesh's parts, once its matrix is in place. `texture` replaces the
// texture of every material, unless it is NULL.
static inline __attribute__((always_inline)) void send_parts(const f3dm_mesh *m, const int *texture)
{
    const f3dm_part *part = &gx.parts[m->first_part];
    for (int i = 0; i < m->part_count; i++, part++) {
        const f3dm_material *mat = &gx.materials[part->material];
        int slot = texture != NULL ? *texture : mat->texture;
        // Wait for any previous part's DMA3 before writing GXFIFO registers.
        gx_wait_dma();
        send_material(mat, slot < 0 ? -1 : slot);

        // Hand the baked list to DMA 3. It feeds the FIFO in bursts whenever
        // the FIFO drops below half full, and the bit clears when it is done.
        REG_F3D_DMA3SAD = (uint32_t)(gx.lists + part->list);
        REG_F3D_DMA3DAD = REG_F3D_GXFIFO_ADDR;
        REG_F3D_DMA3CNT = F3D_DMA_ENABLE | F3D_DMA_START_GXFIFO | F3D_DMA_32BIT |
                          F3D_DMA_DST_FIXED | part->words;
        gx.stats.dl_words += part->words;
    }

    gx.stats.meshes++;
    gx.stats.polys += m->polys;
    gx.stats.verts += m->verts;
}

ITCM_CODE F3D_ARM_CODE static void draw_mesh(int mesh, const int *texture, const fx32 *model)
{
    if (mesh < 0 || mesh >= gx.mesh_count)
        return;
    const f3dm_mesh *m = &gx.meshes[mesh];
    if (f3d_frustum_model_outside(&gx.frustum, model, gx.view_is_identity ? NULL : gx.view,
                                  &m->centre, m->radius)) {
        gx.stats.culled++;
        return;
    }

    gx_flush_pending();
    if (model != NULL) {
        GX_FIFO = GXCMD_MTX_PUSH | GXCMD_MTX_MULT_4x3 << 8; // packed pair
        gx_send12(model);
        gx.matrix_pushed = true;
    }
    send_parts(m, texture);
}

// The position matrix becomes depth_scale * view * model. In position-only
// mode a load leaves the vector matrix alone, so normals still see view *
// model and lighting does not change. Push and pop act on both stacks.
ITCM_CODE F3D_ARM_CODE void f3d_backend_draw_mesh_depth(int mesh, const fx32 *model, fx32 depth_scale)
{
    if (depth_scale == FX_ONE) {
        draw_mesh(mesh, NULL, model);
        return;
    }
    if (mesh < 0 || mesh >= gx.mesh_count)
        return;
    const f3dm_mesh *m = &gx.meshes[mesh];
    if (f3d_frustum_model_outside_scaled(&gx.frustum, model, gx.view_is_identity ? NULL : gx.view,
                                         &m->centre, m->radius, depth_scale)) {
        gx.stats.culled++;
        return;
    }

    // Scaling around the camera is s * (model, then view). The hardware does the
    // product: load the view with only its translation scaled, then multiply by
    // the scaled model. That rounds the model's entries, as a game scaling its
    // own camera-relative model does. Scaling the whole view instead rounds its
    // 4.12 rotation anew for each scale, and that error grows with distance
    // (1.6 cm between two layers at 50 m in GT2).
    fx32 near_view[12], near_model[12];
    memcpy(near_view, gx.view, sizeof(near_view));
    for (int i = 9; i < 12; i++)
        near_view[i] = fx_mul(gx.view[i], depth_scale);
    if (model != NULL)
        for (int i = 0; i < 12; i++)
            near_model[i] = fx_mul(model[i], depth_scale);
    gx_flush_pending();
    GX_CMD(GXCMD_MTX_MODE) = GX_MTX_POSITION_VECTOR; // normals: model and view, unscaled
    if (model != NULL) {
        GX_FIFO = GXCMD_MTX_PUSH | GXCMD_MTX_MULT_4x3 << 8; // packed pair
        gx_send12(model);
    } else {
        GX_CMD(GXCMD_MTX_PUSH) = 0;
    }
    GX_CMD(GXCMD_MTX_MODE) = GX_MTX_POSITION;        // positions: scaled
    GX_FIFO = GXCMD_MTX_LOAD_4x3;
    gx_send12(near_view);
    if (model != NULL) {
        GX_FIFO = GXCMD_MTX_MULT_4x3;
        gx_send12(near_model);
    } else {
        GX_FIFO = GXCMD_MTX_SCALE;
        GX_FIFO = (uint32_t)depth_scale;
        GX_FIFO = (uint32_t)depth_scale;
        GX_FIFO = (uint32_t)depth_scale;
    }
    GX_CMD(GXCMD_MTX_MODE) = GX_MTX_POSITION_VECTOR;
    gx.matrix_pushed = true;
    send_parts(m, NULL);
}

ITCM_CODE F3D_ARM_CODE void f3d_backend_draw_mesh(int mesh, const fx32 *model)
{
    draw_mesh(mesh, NULL, model);
}

ITCM_CODE F3D_ARM_CODE void f3d_backend_draw_mesh_textured(int mesh, int texture, const fx32 *model)
{
    draw_mesh(mesh, &texture, model);
}

// --- screen-space primitives ---
//
// The projection has a constant W = w, so clip X/Y map linearly onto the
// 256x192 viewport and the W-buffer depth is exactly w. Vertices are sent as
// raw 4.12 values of pixel * 16 (1/256 units), which keeps the whole screen
// (and some margin, +-2048 px) inside the v16 range; the matrix scales it
// back up. Viewport maps X in [-W, W] to 0..255 and Y in [-W, W] to the
// bottom..top, hence the sign flip on Y.
//   X = w * (2 * u) - w   with u = px / 256 (4.12 value)
//   Y = w - (8/3) * w * v with v = py / 256
#define SCREEN_POLY_ATTR (0xC0u | (31u << 16)) // front and back, opaque, no lights, id 0
#define SCREEN_W_MAX 0x00FFFFFF               // W buffer is 24 bit

static inline uint32_t screen_vtx_xy(int x, int y)
{
    return ((uint32_t)(y * 16) << 16) | ((uint32_t)(x * 16) & 0xFFFF);
}

void f3d_backend_begin_screen(fx32 w)
{
    gx_flush_pending();
    if (w < FX_ONE)
        w = FX_ONE;
    if (w > SCREEN_W_MAX)
        w = SCREEN_W_MAX;

    fx32 m[16] = { 0 };
    m[0] = 2 * w;
    m[5] = -(w * 8) / 3; // w < 2^24, so w * 8 stays inside 32 bits
    m[12] = -w;
    m[13] = w;
    m[15] = w;
    load_projection(m);
    GX_CMD(GXCMD_MTX_IDENTITY) = 0;
    GX_CMD(GXCMD_VIEWPORT) = 0 | (0 << 8) | (255u << 16) | (191u << 24);

    // Polygon attributes are latched at BEGIN_VTXS and the texture state is
    // sticky, so set both explicitly.
    gx.material.valid = false;
    GX_CMD(GXCMD_TEXIMAGE_PARAM) = 0;
    GX_CMD(GXCMD_POLYGON_ATTR) = SCREEN_POLY_ATTR;
}

ITCM_CODE F3D_ARM_CODE void f3d_backend_screen_rect(int x, int y, int w, int h, uint16_t color)
{
    GX_CMD(GXCMD_COLOR) = color & 0x7FFF;
    GX_CMD(GXCMD_BEGIN_VTXS) = 1; // quads
    GX_CMD(GXCMD_VTX_16) = screen_vtx_xy(x, y);
    GX_CMD(GXCMD_VTX_16) = 0;
    GX_CMD(GXCMD_VTX_16) = screen_vtx_xy(x + w, y);
    GX_CMD(GXCMD_VTX_16) = 0;
    GX_CMD(GXCMD_VTX_16) = screen_vtx_xy(x + w, y + h);
    GX_CMD(GXCMD_VTX_16) = 0;
    GX_CMD(GXCMD_VTX_16) = screen_vtx_xy(x, y + h);
    GX_CMD(GXCMD_VTX_16) = 0;
    gx.stats.polys += 1;
    gx.stats.verts += 4;
}

ITCM_CODE F3D_ARM_CODE void f3d_backend_screen_line(int x0, int y0, int x1, int y1, uint16_t color)
{
    // A degenerate triangle (a, b, b) is drawn by the hardware as a 1 px line.
    GX_CMD(GXCMD_COLOR) = color & 0x7FFF;
    GX_CMD(GXCMD_BEGIN_VTXS) = 0; // triangles
    GX_CMD(GXCMD_VTX_16) = screen_vtx_xy(x0, y0);
    GX_CMD(GXCMD_VTX_16) = 0;
    GX_CMD(GXCMD_VTX_16) = screen_vtx_xy(x1, y1);
    GX_CMD(GXCMD_VTX_16) = 0;
    GX_CMD(GXCMD_VTX_16) = screen_vtx_xy(x1, y1);
    GX_CMD(GXCMD_VTX_16) = 0;
    gx.stats.polys += 1;
    gx.stats.verts += 3;
}

F3D_ARM_CODE void f3d_backend_end_screen(void)
{
    gx.material.valid = false; // callers may set registers of their own
    load_projection(gx.projection);
    GX_FIFO = GXCMD_MTX_LOAD_4x3;
    gx_send12(gx.view);
    GX_CMD(GXCMD_VIEWPORT) = gx.viewport;
}

ITCM_CODE void f3d_backend_end_frame(void)
{
    gx_flush_pending();
    if (gx.hw_counts) {
        // Let the geometry engine drain so the RAM counters are final.
        gx_wait_idle();
        uint32_t count = REG_F3D_RAM_COUNT;
        gx.stats.hw_polys = count & 0xFFF;
        gx.stats.hw_verts = (count >> 16) & 0x1FFF;
        gx.last_hw_polys = (uint16_t)gx.stats.hw_polys;
        gx.last_hw_verts = (uint16_t)gx.stats.hw_verts;
        gx.last_counted = true;
    }
    GX_CMD(GXCMD_SWAP_BUFFERS) = gx.swap_param; // takes effect at the next VBlank
}

const f3d_frame_stats *f3d_backend_stats(void)
{
    return &gx.stats;
}

f3d_gx_errors f3d_backend_errors(void)
{
    return gx.errors;
}

f3d_near f3d_backend_near_limits(uint32_t max_polys, uint32_t max_verts)
{
    if (!gx.last_counted)
        return F3D_NEAR_UNKNOWN;
    return gx.last_hw_polys > max_polys || gx.last_hw_verts > max_verts ? F3D_NEAR_YES
                                                                         : F3D_NEAR_NO;
}

#endif // F3D_TARGET_NDS
