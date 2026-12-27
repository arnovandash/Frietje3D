// Builds another copy of the engine's hot maths under a name prefix, to see
// what its placement in ITCM is worth. Define HOT_PREFIX, and HOT_THUMB for
// Thumb code, then include this file once.
#include "f3d_types.h"

#undef F3D_HOT_CODE
#define F3D_HOT_CODE // main RAM
#ifdef HOT_THUMB
#undef F3D_ARM_CODE
#define F3D_ARM_CODE
#endif

#define HOT_CAT2(a, b) a##b
#define HOT_CAT(a, b) HOT_CAT2(a, b)
#define HOT(name) HOT_CAT(HOT_PREFIX, name)

#define f3d_isqrt32 HOT(isqrt32)
#define f3d_length_up HOT(length_up)
#define f3d_frustum_model_outside HOT(frustum_model_outside)
#define f3d_frustum_model_outside_scaled HOT(frustum_model_outside_scaled)
#define f3d_frustum_from_projection HOT(frustum_from_projection)
#define f3d_frustum_sphere_outside HOT(frustum_sphere_outside)
#define f3d_mat43_point HOT(mat43_point)
#define f3d_mat43_radius HOT(mat43_radius)
#define f3d_basis_identity HOT(basis_identity)
#define f3d_basis_rotate HOT(basis_rotate)
#define f3d_basis_orthonormalize HOT(basis_orthonormalize)
#define f3d_basis_lerp HOT(basis_lerp)
#define f3d_camera6_move HOT(camera6_move)
#define f3d_camera6_view HOT(camera6_view)
#define f3d_space_relative HOT(space_relative)
#define f3d_mat43_from_basis HOT(mat43_from_basis)
#define portal_clip HOT(portal_clip)

#include "../src/core/f3d_frustum.c"
#include "../src/core/f3d_space.c"
#include "portal.c"
