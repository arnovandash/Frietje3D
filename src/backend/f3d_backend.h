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

#include "arena.h"
#include "camera.h"

#if !defined(F3D_TARGET_NDS) && !defined(F3D_TARGET_GBA)
#error "No backend selected: define F3D_TARGET_NDS or F3D_TARGET_GBA"
#endif

#define F3D_MESH_FLAG_LIT 0x0001

typedef struct {
    uint32_t polys;     // polygons submitted, from the baked mesh table
    uint32_t verts;     // vertices submitted
    uint32_t dl_words;  // display-list words handed to the hardware
    uint32_t hw_polys;  // polygons the hardware kept after clip and cull
    uint32_t hw_verts;
} f3d_frame_stats;

typedef struct {
    uint16_t clear_color;   // BGR555
    bool clear_transparent; // clear alpha 0, so 2D layers behind BG0 show
    bool w_buffer;          // depth from W instead of Z (swap-buffers bit 1)
} f3d_render_config;

// Bring up the 3D pipeline: power, display mode, depth buffer, viewport.
void f3d_backend_init(void);

// Upload a baked .f3dt texture and its palette to video memory.
// Returns a texture slot (>= 0), or -1 if the data is invalid or does not fit.
int f3d_backend_load_texture(const uint8_t *f3dt, uint32_t size);

// Register a baked .f3dm mesh pack. The mesh table goes into `perm`, the
// display lists are copied into `staging` (cache-line aligned, ready for
// DMA). Returns the index of the first mesh, or -1 on error. Mesh N of the
// pack is then drawn as (first + N).
int f3d_backend_load_meshes(const uint8_t *f3dm, uint32_t size, f3d_arena *perm,
                            f3d_arena *staging);

// Overwrite one word of a loaded mesh's display list, for example the colour
// of an animated material. `word` is the index the baker reported. Call it
// between draws. Out of range arguments are ignored.
void f3d_backend_patch_mesh(int mesh, uint32_t word, uint32_t value);

// Directional light 0. `dir` is the world-space direction the light
// travels in (unit length), colour is BGR555.
void f3d_backend_set_light(f3d_vec3 dir, uint16_t color);

void f3d_backend_begin_frame(const fx32 projection[16], const fx32 view[12]);

// Draw one mesh. `model` is a 4x3 model matrix, or NULL for identity.
void f3d_backend_draw_mesh(int mesh, const fx32 *model);

// Finish the frame and queue the buffer swap for the next VBlank.
void f3d_backend_end_frame(void);

// Defaults after init: Z buffer, opaque dark blue clear. Callable any time
// after init; the clear takes effect for the next frame, the depth mode for
// the next swap.
void f3d_backend_configure(const f3d_render_config *config);

// Pixels, top-left origin. Stays until changed.
void f3d_backend_set_viewport(int x, int y, int width, int height);

// Replace the projection mid-frame; the geometry engine returns to
// position+vector mode.
void f3d_backend_set_projection(const fx32 projection[16]);

// Like draw_mesh, but uses `texture` instead of the mesh's baked slot.
void f3d_backend_draw_mesh_textured(int mesh, int texture, const fx32 *model);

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

#endif // F3D_BACKEND_H
