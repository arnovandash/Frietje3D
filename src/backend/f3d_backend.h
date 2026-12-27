// Frietje3D render backend interface.
//
// Exactly one backend is compiled in, selected by the F3D_TARGET_* define
// from the Makefile. The functions below are plain external symbols that
// the chosen backend defines, so every call is a direct call: there are no
// function-pointer tables and no runtime dispatch.
//
//   F3D_TARGET_NDS  src/backend/nds_gx   DS hardware geometry engine
//   F3D_TARGET_GBA  src/backend/gba_sw   software rasteriser (planned)
#ifndef F3D_BACKEND_H
#define F3D_BACKEND_H

#include <stdbool.h>

#include "f3d_arena.h"
#include "f3d_camera.h"

#if !defined(F3D_TARGET_NDS) && !defined(F3D_TARGET_GBA)
#error "No backend selected: define F3D_TARGET_NDS or F3D_TARGET_GBA"
#endif

typedef struct {
    uint32_t meshes;    // meshes submitted
    uint32_t culled;    // meshes skipped, bounds outside the view
    uint32_t polys;     // polygons submitted, from the baked mesh table
    uint32_t verts;     // vertices submitted
    uint32_t dl_words;  // display-list words handed to the hardware
    uint32_t hw_polys;  // polygons the hardware kept after clip and cull
    uint32_t hw_verts;
} f3d_frame_stats;

// Frames in which a scene was too heavy for the hardware, since start-up. The
// hardware reports a frame's trouble while or after it is shown, and
// begin_frame collects it, so a count goes up one or two frames later.
typedef struct {
    uint32_t polys_dropped; // polygon or vertex memory was full
    uint32_t lines_late;    // a line was not drawn in time. Real hardware only
} f3d_gx_errors;

// VRAM bank bitmasks for f3d_backend_set_vram_banks().
#define F3D_VRAM_A (1u << 0)
#define F3D_VRAM_B (1u << 1)
#define F3D_VRAM_C (1u << 2)
#define F3D_VRAM_D (1u << 3)
#define F3D_VRAM_E (1u << 0)
#define F3D_VRAM_F (1u << 1)
#define F3D_VRAM_G (1u << 2)

typedef struct {
    uint32_t pending;       // textures queued and not yet finished
    uint32_t completed;     // queued textures that have finished uploading
    uint32_t late_uploads;  // service_uploads calls made outside the safe scanline window
    uint32_t tex_vram_used; // bytes currently allocated across enabled texture banks
    uint32_t pal_vram_used; // bytes currently allocated across enabled palette banks
    uint32_t pal_dedup_hits; // textures that reused a resident palette
    uint32_t tex_largest_free; // largest free block in one texture bank: the biggest
                               // texture that still fits (4x4 textures: banks A and C only)
    uint32_t pal_largest_free; // largest free block in one palette bank
} f3d_tex_stats;

// Texture slots. A town can need more than 128: build the engine and the game
// with -DF3D_MAX_TEXTURES=256 (both, the same value). Each slot costs about
// 90 bytes of main RAM (texture, palette and reclaim tables).
#ifndef F3D_MAX_TEXTURES
#define F3D_MAX_TEXTURES 128
#endif

// Why a texture did not load. Every failure is negative, so `slot < 0` still
// means "not loaded".
enum {
    F3D_LOAD_INVALID = -1,     // not a valid texture (or a bad descriptor)
    F3D_LOAD_NO_SLOT = -2,     // every texture slot is in use
    F3D_LOAD_NO_VRAM = -3,     // no texture bank has a free block that large (see
                               // tex_largest_free), or a 4x4 texture without bank B
    F3D_LOAD_NO_PALETTE = -4,  // palette memory or the palette table is full
    F3D_LOAD_QUEUE_FULL = -5,  // queue_texture only: the upload queue is full
};

typedef struct {
    uint16_t clear_color;   // BGR555
    bool clear_transparent; // clear alpha 0, so 2D layers behind BG0 show
    bool w_buffer;          // depth from W instead of Z (swap-buffers bit 1)
    bool skip_hw_counts;    // end_frame does not wait for the geometry engine, and
                            // hw_polys and hw_verts stay 0
    bool blend;             // see-through polygons (alpha 1 to 30) mix with what is
                            // behind them (DISP3DCNT bit 3). Off: they are drawn solid
} f3d_render_config;

// Answer of f3d_backend_near_limits.
typedef enum {
    F3D_NEAR_UNKNOWN = -1, // no counts: skip_hw_counts is set, or no frame has ended
    F3D_NEAR_NO = 0,
    F3D_NEAR_YES = 1,
} f3d_near;

typedef enum {
    F3D_FOG_LINEAR = 0,
    F3D_FOG_EXP = 1,
} f3d_fog_curve;

typedef struct {
    bool enable;
    uint16_t color;      // BGR555
    uint8_t alpha;       // 0..31 (0 = transparent clear, 31 = opaque)
    uint8_t shift;       // 0..15 (depth step = 0x400 >> shift)
    uint16_t offset;     // 0..0x7FFF (15-bit Z/W start depth)
    uint8_t max_density; // 0..127 (0 defaults to 127)
    f3d_fog_curve curve;
} f3d_fog_config;

// Bring up the 3D pipeline: power, display mode, depth buffer, viewport.
void f3d_backend_init(void);

// Descriptor for f3d_backend_load_texture_raw (zero .f3dt header/scratch copy).
typedef struct {
    const uint8_t *texels;
    const uint8_t *idx;      // 4x4 palette index data (format == 5 only), else NULL
    const uint16_t *palette; // BGR555 palette, or NULL if pal_colors == 0
    uint32_t tex_bytes;
    uint16_t pal_colors;
    uint16_t width;          // power of two in 8..1024
    uint16_t height;         // power of two in 8..1024
    uint8_t format;          // 2=PAL4, 3=PAL16, 4=PAL256, 5=COMP4X4
    uint8_t flags;           // bit 0=REPEAT_S, bit 1=REPEAT_T, bit 2=COLOR0_TRANSPARENT
} f3d_raw_texture;

// Upload a baked .f3dt texture and its palette to video memory.
// Returns a texture slot (>= 0), or a negative F3D_LOAD_* code saying why not.
int f3d_backend_load_texture(const uint8_t *f3dt, uint32_t size);

// Upload a texture directly from raw pixel/index/palette pointers without a .f3dt wrapper.
int f3d_backend_load_texture_raw(const f3d_raw_texture *desc);

// Free all textures, clear the upload queue and palette cache, and reset VRAM pools
// while keeping the current bank selection from f3d_backend_set_vram_banks().
void f3d_backend_clear_textures(void);

// Free every texture and queued upload, as free_texture does: what the last
// frames drew is reclaimed by a later begin_frame, so nothing on screen is
// overwritten. (clear_textures reclaims at once and is for when nothing is
// being shown.)
void f3d_backend_free_all_textures(void);

// True when no upload is queued, no freed texture waits to be reclaimed and no
// texture or palette memory is in use: the next scene starts with empty VRAM.
// Needs up to three begin_frame / end_frame pairs after free_all_textures.
bool f3d_backend_vram_empty(void);

// Update a loaded texture's palette in VRAM (detaching safely if shared via dedup).
bool f3d_backend_update_palette(int slot, const uint16_t *palette, uint16_t pal_colors);

// Update a loaded texture's palette in-place in VRAM even if shared via dedup
// (updating all textures referencing that palette in O(1) without extra VRAM).
// Fails if pal_colors * 2 does not match the resident palette byte size.
bool f3d_backend_update_palette_shared(int slot, const uint16_t *palette, uint16_t pal_colors);

// Configure which VRAM banks the texture manager may use (defaults after init:
// F3D_VRAM_A for textures, F3D_VRAM_E for palettes). Resets texture pools.
// Note: configure 3D texture banks before initializing a sub-screen console
// (use Bank H for the console so Bank C can serve as a 3D texture slot).
void f3d_backend_set_vram_banks(uint8_t tex_banks, uint8_t pal_banks);

// Release a texture slot and return its VRAM blocks to the pools.
// If the texture was drawn in the last frame, VRAM reclaim is deferred to a
// subsequent begin_frame() once GX has finished rasterizing it.
void f3d_backend_free_texture(int slot);

// Reserve a texture slot and VRAM blocks for `f3dt` and queue its data for
// incremental scanline-safe upload. While pending, meshes using this slot draw
// untextured with `placeholder_color` (BGR555). `f3dt` must stay valid until
// f3d_backend_texture_ready(slot) returns true. Returns slot >= 0, or a
// negative F3D_LOAD_* code.
int f3d_backend_queue_texture(const uint8_t *f3dt, uint32_t size, uint16_t placeholder_color);

// Raw-pointer counterpart to f3d_backend_queue_texture (zero .f3dt wrapper).
// `desc->texels`, `desc->idx`, and `desc->palette` must stay valid until ready.
int f3d_backend_queue_texture_raw(const f3d_raw_texture *desc, uint16_t placeholder_color);

// True if `slot` is loaded and ready for textured rendering.
bool f3d_backend_texture_ready(int slot);

// Copy up to `max_bytes` (0 = no byte cap, window-limited only) of pending
// texture uploads while VCOUNT is in the safe window [192, 206).
// Returns bytes copied in this call.
uint32_t f3d_backend_service_uploads(uint32_t max_bytes);

f3d_tex_stats f3d_backend_tex_stats(void);

// Bind a loaded texture slot directly to GX (`TEXIMAGE_PARAM` + `PLTT_BASE`).
// Returns true if `slot` was valid and ready; otherwise binds untextured (0)
// and returns false.
bool f3d_backend_bind_texture(int slot);

// Register a baked .f3dm mesh pack. The mesh, part and material tables go
// into `perm`, the display lists are copied into `staging`, ready for DMA.
// If `staging` is NULL, the pack must be 4-byte aligned, resident in RAM and
// cache-clean (e.g. const .rodata): mesh/part tables and display lists are
// used in place without copying, and only the mutable material table goes
// into `perm`.
// Returns the index of the first mesh, or -1 on error. Mesh N of the pack is
// then drawn as (first + N). One pack can be loaded, so material numbers are
// the ones the baker gave out.
int f3d_backend_load_meshes(const uint8_t *f3dm, uint32_t size, f3d_arena *perm,
                            f3d_arena *staging);

// load_meshes, but the pack's texture numbers are looked up in `slot_of`:
// a material that names texture N uses slot slot_of[N] (-1: untextured).
// Load the pack's textures first, in any order and next to other textures,
// and pass the slots they got. A texture number at or past `map_count`, or a
// slot out of range, fails the load with -1. Nothing is looked up at draw time.
int f3d_backend_load_meshes_mapped(const uint8_t *f3dm, uint32_t size, f3d_arena *perm,
                                   f3d_arena *staging, const int16_t *slot_of, uint32_t map_count);

// The texture slot a material of the loaded pack uses, or -1 (untextured, or
// no such material).
int f3d_backend_material_texture(int material);

// Forget the loaded mesh pack, so that another one can be loaded. Waits for the
// display list DMA; meshes already submitted stay in the frame. The pack's
// tables and lists live in the caller's arenas: reset those after this call.
// draw_mesh does nothing until the next load_meshes.
void f3d_backend_unload_meshes(void);

// Meshes built at run time (terrain, for example). Load a pack whose meshes
// and parts are placeholders, with room in its display lists, then rewrite
// lists, parts and meshes between frames (after end_frame, before the next
// draw). Nothing changes when drawing. With `staging` NULL the pack itself is
// written to, so it must be in RAM that may be written.
//
// The display list memory of the loaded pack (the staging copy, or the pack
// itself with staging NULL), and its size in bytes. NULL when none is loaded.
uint8_t *f3d_backend_mesh_lists(uint32_t *bytes);

// Point a part at `words` words of display list at byte `list` of that memory,
// drawn with `material`. Write the list first: this flushes it from the data
// cache for the DMA. False (nothing changed) if anything is out of range; the
// same rules as the loader: `list` 4-byte aligned, at least one word. To hide a
// part, give its mesh fewer parts.
bool f3d_backend_set_part(int part, uint32_t list, uint32_t words, int material);

typedef struct {
    f3d_vec3 centre;     // bounding sphere, model space: every vertex must be inside,
    fx32 radius;         // or the mesh is culled while still in view
    uint16_t first_part; // parts of the pack, as set_part numbers them
    uint16_t part_count; // 0 draws nothing
    uint16_t polys;      // for f3d_backend_stats only
    uint16_t verts;
} f3d_mesh_desc;

// Replace a mesh's parts and bounding sphere. False if out of range.
bool f3d_backend_set_mesh(int mesh, const f3d_mesh_desc *desc);

// Change the colours (BGR555) of a material, for every mesh that uses it,
// from the next draw on. Unlit materials show `diffuse`. Out of range
// materials are ignored.
void f3d_backend_set_material_color(int material, uint16_t diffuse, uint16_t ambient);

// Directional light 0. `dir` is the world-space direction the light
// travels in (unit length), colour is BGR555.
void f3d_backend_set_light(f3d_vec3 dir, uint16_t color);

void f3d_backend_begin_frame(const fx32 projection[16], const fx32 view[12]);

// Draw one mesh, unless its bounding sphere is outside the view. `model` is
// a 4x3 model matrix (rotation, scale, translation), or NULL for identity.
void f3d_backend_draw_mesh(int mesh, const fx32 *model);

// Finish the frame and queue the buffer swap for the next VBlank.
void f3d_backend_end_frame(void);

// Defaults after init: Z buffer, opaque dark blue clear. Callable any time
// after init; the clear takes effect for the next frame, the depth mode for
// the next swap.
void f3d_backend_configure(const f3d_render_config *config);

// Configure hardware distance fog (only affects polygons baked with POLY_FOG).
// Passing NULL or enable=false disables fog.
void f3d_backend_set_fog(const f3d_fog_config *config);

// Pixels, top-left origin. Stays until changed.
void f3d_backend_set_viewport(int x, int y, int width, int height);

// Replace the projection mid-frame; the geometry engine returns to
// position+vector mode.
void f3d_backend_set_projection(const fx32 projection[16]);

// Like draw_mesh, but uses `texture` instead of the materials' baked slots.
void f3d_backend_draw_mesh_textured(int mesh, int texture, const fx32 *model);

// Like draw_mesh, but the mesh is also scaled by `depth_scale` around the
// camera, after the view. The picture stays the same and only the depth
// changes, which settles flicker between surfaces that lie on each other
// (road paint, shadows, posters). Below FX_ONE comes nearer, above goes
// farther: with the W buffer, FX_ONE - FX_ONE / 64 brings a layer 1/64 of its
// distance nearer. Lighting is unchanged. FX_ONE is a plain draw_mesh.
void f3d_backend_draw_mesh_depth(int mesh, const fx32 *model, fx32 depth_scale);

// Flat-coloured screen-space primitives (stars, particles). Pixels of the
// 256x192 screen, y down, no lighting, depth `w` (larger = further, meant
// for the W buffer; below about 4095.0). begin/end save and restore the 3D
// projection and view. begin_screen resets the viewport to the full screen,
// end_screen restores the viewport set before.
void f3d_backend_begin_screen(fx32 w);
void f3d_backend_screen_rect(int x, int y, int w, int h, uint16_t color);
void f3d_backend_screen_line(int x0, int y0, int x1, int y1, uint16_t color); // 1 px, one polygon
void f3d_backend_end_screen(void);

const f3d_frame_stats *f3d_backend_stats(void);
f3d_gx_errors f3d_backend_errors(void);

// Whether the last frame that ended kept more than `max_polys` polygons or
// more than `max_verts` vertices, so a game can draw less before the hardware
// drops parts (f3d_backend_errors counts frames that already lost some). The
// hardware holds 2,048 polygons and 6,144 vertices, but a DS stops at about
// 1,700 quad-strip polygons or 1,536 separate quads, so leave room. Two calls
// with a lower and a higher pair give a margin that does not flicker.
// F3D_NEAR_UNKNOWN with skip_hw_counts, which leaves the counts at 0.
f3d_near f3d_backend_near_limits(uint32_t max_polys, uint32_t max_verts);

#endif // F3D_BACKEND_H
