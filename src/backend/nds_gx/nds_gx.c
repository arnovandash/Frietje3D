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
#include "nds_gx_regs.h"

#define GX_MAX_TEXTURES 16
#define TEX_VRAM_BYTES (128 * 1024) // VRAM A
#define PAL_VRAM_BYTES (64 * 1024)  // VRAM E
#define CACHE_LINE 32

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
} gx_texture;

static struct {
    const f3dm_mesh *meshes; // tables in the permanent arena, as on disk
    const f3dm_part *parts;
    f3dm_material *materials; // colours can change at run time
    const uint8_t *lists;     // in the staging arena
    int mesh_count;
    int material_count;
    gx_texture textures[GX_MAX_TEXTURES];
    int texture_count;
    uint32_t tex_vram_used;
    uint32_t pal_vram_used;
    uint32_t light_vector;
    uint32_t light_color;
    uint32_t clear_color;
    uint32_t swap_param;
    uint32_t viewport;      // last viewport command word
    fx32 projection[16];    // last projection set, restored by end_screen
    fx32 view[12];
    f3d_frustum frustum;    // of that projection
    bool matrix_pushed;
    f3d_frame_stats stats;
} gx;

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

static void copy16(volatile uint16_t *dst, const uint8_t *src, uint32_t bytes)
{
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

    gx.light_vector = 0x200u << 10; // straight down until set
    gx.light_color = 0x7FFF;
}

int f3d_backend_load_texture(const uint8_t *f3dt, uint32_t size)
{
    f3dt_header h;
    if (size < sizeof(h))
        return -1;
    memcpy(&h, f3dt, sizeof(h));
    if (memcmp(h.magic, "F3DT", 4) != 0 || h.version != 1 || h.file_size > size)
        return -1;
    if (h.format < 2 || h.format > 4) // paletted 4, 16 and 256 colour only
        return -1;
    if (h.tex_offset + h.tex_bytes > h.file_size ||
        h.pal_offset + h.pal_colors * 2u > h.file_size)
        return -1;

    // Palette bases are in 16-byte units (8 for the 4-colour format).
    uint32_t pal_shift = h.format == 2 ? 3 : 4;
    uint32_t tex_at = (gx.tex_vram_used + 7) & ~7u;
    uint32_t pal_at = (gx.pal_vram_used + 15) & ~15u;
    if (gx.texture_count >= GX_MAX_TEXTURES || tex_at + h.tex_bytes > TEX_VRAM_BYTES ||
        pal_at + h.pal_colors * 2u > PAL_VRAM_BYTES)
        return -1;

    // The banks are only writable by the CPU while mapped as plain LCD memory.
    vramSetBankA(VRAM_A_LCD);
    vramSetBankE(VRAM_E_LCD);
    copy16((volatile uint16_t *)VRAM_A + tex_at / 2, f3dt + h.tex_offset, h.tex_bytes);
    copy16((volatile uint16_t *)VRAM_E + pal_at / 2, f3dt + h.pal_offset, h.pal_colors * 2u);
    vramSetBankA(VRAM_A_TEXTURE);
    vramSetBankE(VRAM_E_TEX_PALETTE);

    gx_texture *t = &gx.textures[gx.texture_count];
    t->teximage_param = (tex_at >> 3) | ((uint32_t)h.s_size << 20) |
                        ((uint32_t)h.t_size << 23) | ((uint32_t)h.format << 26);
    t->pltt_base = pal_at >> pal_shift;
    gx.tex_vram_used = tex_at + h.tex_bytes;
    gx.pal_vram_used = pal_at + h.pal_colors * 2u;
    return gx.texture_count++;
}

int f3d_backend_load_meshes(const uint8_t *f3dm, uint32_t size, f3d_arena *perm,
                            f3d_arena *staging)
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
    return 0;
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

ITCM_CODE static void load_projection(const fx32 projection[16])
{
    GX_CMD(GXCMD_MTX_MODE) = GX_MTX_PROJECTION;
    for (int i = 0; i < 16; i++)
        GX_CMD(GXCMD_MTX_LOAD_4x4) = (uint32_t)projection[i];
    GX_CMD(GXCMD_MTX_MODE) = GX_MTX_POSITION_VECTOR;
}

void f3d_backend_set_projection(const fx32 projection[16])
{
    gx_flush_pending();
    memcpy(gx.projection, projection, sizeof(gx.projection));
    f3d_frustum_from_projection(&gx.frustum, projection);
    load_projection(projection);
}

ITCM_CODE void f3d_backend_begin_frame(const fx32 projection[16], const fx32 view[12])
{
    gx.stats = (f3d_frame_stats){ 0 };
    gx.matrix_pushed = false;
    memcpy(gx.projection, projection, sizeof(gx.projection));
    f3d_frustum_from_projection(&gx.frustum, projection);
    memcpy(gx.view, view, sizeof(gx.view));

    GX_CMD(GXCMD_MTX_MODE) = GX_MTX_PROJECTION;
    for (int i = 0; i < 16; i++)
        GX_CMD(GXCMD_MTX_LOAD_4x4) = (uint32_t)projection[i];

    GX_CMD(GXCMD_MTX_MODE) = GX_MTX_POSITION_VECTOR;
    for (int i = 0; i < 12; i++)
        GX_CMD(GXCMD_MTX_LOAD_4x3) = (uint32_t)view[i];

    // The hardware rotates the light by the current vector matrix when it
    // is set, so setting it right after the view load keeps it world-fixed.
    GX_CMD(GXCMD_LIGHT_VECTOR) = gx.light_vector;
    GX_CMD(GXCMD_LIGHT_COLOR) = gx.light_color;
}

static bool outside_view(const f3dm_mesh *m, const fx32 *model)
{
    f3d_vec3 centre = m->centre;
    fx32 radius = m->radius;
    if (model != NULL) {
        centre = f3d_mat43_point(model, centre);
        radius = f3d_mat43_radius(model, radius);
    }
    centre = f3d_mat43_point(gx.view, centre); // the view is rigid
    return f3d_frustum_sphere_outside(&gx.frustum, centre, radius);
}

// `texture` replaces the texture of every material, unless it is NULL.
ITCM_CODE static void draw_mesh(int mesh, const int *texture, const fx32 *model)
{
    if (mesh < 0 || mesh >= gx.mesh_count)
        return;
    const f3dm_mesh *m = &gx.meshes[mesh];
    if (outside_view(m, model)) {
        gx.stats.culled++;
        return;
    }

    gx_flush_pending();
    if (model != NULL) {
        GX_CMD(GXCMD_MTX_PUSH) = 0;
        for (int i = 0; i < 12; i++)
            GX_CMD(GXCMD_MTX_MULT_4x3) = (uint32_t)model[i];
        gx.matrix_pushed = true;
    }

    const f3dm_part *part = &gx.parts[m->first_part];
    for (int i = 0; i < m->part_count; i++, part++) {
        const f3dm_material *mat = &gx.materials[part->material];
        int slot = texture != NULL ? *texture : mat->texture;
        // Wait for any previous part's DMA3 before writing GXFIFO registers.
        gx_wait_dma();
        GX_CMD(GXCMD_DIF_AMB) = mat->dif_amb;
        GX_CMD(GXCMD_SPE_EMI) = mat->spe_emi;
        GX_CMD(GXCMD_POLYGON_ATTR) = mat->polygon_attr;
        if (slot >= 0 && slot < gx.texture_count) {
            GX_CMD(GXCMD_TEXIMAGE_PARAM) = gx.textures[slot].teximage_param;
            GX_CMD(GXCMD_PLTT_BASE) = gx.textures[slot].pltt_base;
        } else {
            GX_CMD(GXCMD_TEXIMAGE_PARAM) = 0; // texture state is sticky
        }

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

ITCM_CODE void f3d_backend_draw_mesh(int mesh, const fx32 *model)
{
    draw_mesh(mesh, NULL, model);
}

ITCM_CODE void f3d_backend_draw_mesh_textured(int mesh, int texture, const fx32 *model)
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
    GX_CMD(GXCMD_TEXIMAGE_PARAM) = 0;
    GX_CMD(GXCMD_POLYGON_ATTR) = SCREEN_POLY_ATTR;
}

void f3d_backend_screen_rect(int x, int y, int w, int h, uint16_t color)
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

void f3d_backend_screen_line(int x0, int y0, int x1, int y1, uint16_t color)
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

void f3d_backend_end_screen(void)
{
    load_projection(gx.projection);
    for (int i = 0; i < 12; i++)
        GX_CMD(GXCMD_MTX_LOAD_4x3) = (uint32_t)gx.view[i];
    GX_CMD(GXCMD_VIEWPORT) = gx.viewport;
}

ITCM_CODE void f3d_backend_end_frame(void)
{
    gx_flush_pending();
    // Let the geometry engine drain so the RAM counters are final.
    gx_wait_idle();
    uint32_t count = REG_F3D_RAM_COUNT;
    gx.stats.hw_polys = count & 0xFFF;
    gx.stats.hw_verts = (count >> 16) & 0x1FFF;
    GX_CMD(GXCMD_SWAP_BUFFERS) = gx.swap_param; // takes effect at the next VBlank
}

const f3d_frame_stats *f3d_backend_stats(void)
{
    return &gx.stats;
}

#endif // F3D_TARGET_NDS
