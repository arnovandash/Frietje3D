// 6-DOF orientation and floating-origin space helpers.
//
// Orientation is a 3x3 basis of 20.12 rows: the images of local X, Y and Z
// (1.0 == 4096). A camera looks along -Z of its basis, like the GX view
// space. Positions are plain 32-bit integers in a caller-defined unit, so a
// far-away object keeps full precision: subtract the origin in integers
// first, then convert the small difference to fx32.
#ifndef F3D_SPACE_H
#define F3D_SPACE_H

#include "camera.h"

typedef struct {
    int32_t x, y, z; // world position, caller-defined unit
} f3d_ipos;

typedef struct {
    fx32 m[9]; // rows: images of local X, Y, Z
} f3d_basis;

typedef struct {
    f3d_ipos pos;
    f3d_basis basis; // looks along -Z of the basis
} f3d_camera6;

void f3d_basis_identity(f3d_basis *b);

// Rotate about the basis' own axes, in the order pitch, yaw, roll. Binary
// angles (65536 = a full turn). Positive pitch tilts the nose (-Z) up
// toward +Y, positive yaw turns it toward -X, positive roll turns local +X
// toward local +Y. Call f3d_basis_orthonormalize now and then to remove
// fixed-point drift.
void f3d_basis_rotate(f3d_basis *b, int32_t pitch, int32_t yaw, int32_t roll);

// Gram-Schmidt: keeps Z, rebuilds X and Y. Uses an integer square root.
void f3d_basis_orthonormalize(f3d_basis *b);

// Per-component linear blend, t in 0..4096. Not normalised.
void f3d_basis_lerp(f3d_basis *out, const f3d_basis *a, const f3d_basis *b, fx32 t);

// Move along the camera's right, up and forward (-Z) axes, in position units.
void f3d_camera6_move(f3d_camera6 *c, int32_t right, int32_t up, int32_t forward);

// World -> view 4x3 (same row layout as f3d_camera_view_matrix). Rotation
// only, the translation is zero: pair it with f3d_space_relative.
void f3d_camera6_view(const f3d_camera6 *c, fx32 out[12]);

// Floating origin: obj - origin, computed in integers (wraparound safe),
// then shifted to fx32 (shift > 0 = left, < 0 = right).
f3d_vec3 f3d_space_relative(const f3d_ipos *obj, const f3d_ipos *origin, int shift);

// Model matrix 4x3: the basis rows, then the translation.
void f3d_mat43_from_basis(fx32 out[12], const f3d_basis *b, f3d_vec3 translation);

#endif // F3D_SPACE_H
