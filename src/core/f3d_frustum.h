// View frustum and bounding-sphere culling.
//
// The planes are raw sums of projection matrix columns (the same -w..w test
// the hardware clips with), not normalised. Each plane keeps the length of
// its normal instead and the radius is scaled by it, so there is no divide
// and no rounding of the normals. Lengths round up: a sphere near a plane is
// kept, never dropped by mistake.
#ifndef F3D_FRUSTUM_H
#define F3D_FRUSTUM_H

#include <stdbool.h>

#include "camera.h"

typedef struct {
    fx32 n[3], d; // inside when n . p + d >= 0, p in view space
    fx32 len;     // |n| rounded up, filled in by the first test
} f3d_plane;

typedef struct {
    f3d_plane plane[6]; // left, right, bottom, top, near, far
    bool simple;        // plain perspective, also off-centre or scaled: shorter test
    bool has_lengths;
} f3d_frustum;

// Integer square root, rounded down. Does not use the hardware unit, so it is
// safe in an interrupt handler.
uint32_t f3d_isqrt32(uint32_t v);

// |(x, y, z)|, rounded up (at most about 0.02 % too long).
fx32 f3d_length_up(fx32 x, fx32 y, fx32 z);

// Row-vector projection matrix, as passed to f3d_backend_begin_frame.
void f3d_frustum_from_projection(f3d_frustum *f, const fx32 projection[16]);

// True when the sphere is entirely outside one plane. Centre in view space.
// The first test fills in the plane lengths, hence the writable frustum.
bool f3d_frustum_sphere_outside(f3d_frustum *f, f3d_vec3 centre, fx32 radius);

// The whole test for one mesh: a model space sphere, moved by `model` (NULL for
// identity) and `view` (rigid, NULL for identity). Same answer as the separate
// calls, with fewer of them.
bool f3d_frustum_model_outside(f3d_frustum *f, const fx32 *model, const fx32 *view,
                               const f3d_vec3 *centre, fx32 radius);

// The same, for a mesh that is then scaled by `scale` (above 0) around the
// camera, as f3d_backend_draw_mesh_depth draws it: centre and radius grow with
// the scale after the view.
bool f3d_frustum_model_outside_scaled(f3d_frustum *f, const fx32 *model, const fx32 *view,
                                      const f3d_vec3 *centre, fx32 radius, fx32 scale);

// Point times 4x3 matrix.
f3d_vec3 f3d_mat43_point(const fx32 m[12], f3d_vec3 p);

// Radius of a sphere after a 4x3 matrix, rounded up. It grows with the longest
// matrix row, which covers rotation and scale per axis, but not shear.
fx32 f3d_mat43_radius(const fx32 m[12], fx32 radius);

#endif // F3D_FRUSTUM_H
