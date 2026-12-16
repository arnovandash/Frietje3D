// Camera and transform helpers.
//
// Matrices use the DS GX convention: row vectors (v' = v * M), stored row
// by row. A 4x3 matrix is 12 words: three rotation rows, then translation.
// That is the exact layout MTX_LOAD_4x3 / MTX_MULT_4x3 expect, so a matrix
// built here goes to the hardware without conversion.
#ifndef F3D_CAMERA_H
#define F3D_CAMERA_H

#include "fx32.h"

typedef struct {
    fx32 x, y, z;
} f3d_vec3;

typedef struct {
    f3d_vec3 target;   // point the camera orbits around
    fx32 distance;     // eye to target
    f3d_angle yaw;     // around the world Y axis
    int16_t pitch;     // elevation above the horizon, binary angle
} f3d_orbit_camera;

#define F3D_PITCH_MIN ((int16_t)-0x0800) // about -11 degrees
#define F3D_PITCH_MAX ((int16_t)0x3800)  // about +79 degrees

// Add to yaw (wraps) and pitch (clamped so the camera never flips).
void f3d_camera_orbit(f3d_orbit_camera *cam, int32_t dyaw, int32_t dpitch);

// World -> view matrix, 4x3. The basis comes straight from the sine
// table, so there is no normalisation and no divide.
void f3d_camera_view_matrix(const f3d_orbit_camera *cam, fx32 out[12]);

// Perspective projection, 4x4. fovy is the full vertical field of view,
// aspect is width / height.
void f3d_perspective(f3d_angle fovy, fx32 aspect, fx32 z_near, fx32 z_far, fx32 out[16]);

// Model matrix: rotate around X by ax, then around Y by ay, then translate.
void f3d_mat43_rotate_xy(fx32 out[12], f3d_angle ax, f3d_angle ay, f3d_vec3 translation);

#endif // F3D_CAMERA_H
