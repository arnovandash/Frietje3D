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

// Directional light 0. `dir` is the world-space direction the light
// travels in (unit length), colour is BGR555.
void f3d_backend_set_light(f3d_vec3 dir, uint16_t color);

void f3d_backend_begin_frame(const fx32 projection[16], const fx32 view[12]);

// Draw one mesh. `model` is a 4x3 model matrix, or NULL for identity.
void f3d_backend_draw_mesh(int mesh, const fx32 *model);

// Finish the frame and queue the buffer swap for the next VBlank.
void f3d_backend_end_frame(void);

const f3d_frame_stats *f3d_backend_stats(void);

#endif // F3D_BACKEND_H
