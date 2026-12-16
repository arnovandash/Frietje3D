#include "camera.h"

void f3d_camera_orbit(f3d_orbit_camera *cam, int32_t dyaw, int32_t dpitch)
{
    int32_t pitch = cam->pitch + dpitch;
    if (pitch < F3D_PITCH_MIN)
        pitch = F3D_PITCH_MIN;
    if (pitch > F3D_PITCH_MAX)
        pitch = F3D_PITCH_MAX;
    cam->pitch = (int16_t)pitch;
    cam->yaw = (f3d_angle)(cam->yaw + dyaw);
}

F3D_HOT_CODE F3D_ARM_CODE void f3d_camera_view_matrix(const f3d_orbit_camera *cam, fx32 out[12])
{
    fx32 sy = fx_sin(cam->yaw), cy = fx_cos(cam->yaw);
    fx32 sp = fx_sin((f3d_angle)cam->pitch), cp = fx_cos((f3d_angle)cam->pitch);

    // Orthonormal camera basis in world space.
    //   b: from the target back to the eye (the camera looks along -b)
    //   s: to the camera's right
    //   u: up, equal to b x s
    f3d_vec3 b = { fx_mul(cp, sy), sp, fx_mul(cp, cy) };
    f3d_vec3 s = { cy, 0, -sy };
    f3d_vec3 u = { -fx_mul(sp, sy), cp, -fx_mul(sp, cy) };

    f3d_vec3 eye = {
        cam->target.x + fx_mul(cam->distance, b.x),
        cam->target.y + fx_mul(cam->distance, b.y),
        cam->target.z + fx_mul(cam->distance, b.z),
    };

    out[0] = s.x; out[1] = u.x;  out[2] = b.x;
    out[3] = s.y; out[4] = u.y;  out[5] = b.y;
    out[6] = s.z; out[7] = u.z;  out[8] = b.z;
    out[9] = -(fx_mul(s.x, eye.x) + fx_mul(s.y, eye.y) + fx_mul(s.z, eye.z));
    out[10] = -(fx_mul(u.x, eye.x) + fx_mul(u.y, eye.y) + fx_mul(u.z, eye.z));
    out[11] = -(fx_mul(b.x, eye.x) + fx_mul(b.y, eye.y) + fx_mul(b.z, eye.z));
}

void f3d_perspective(f3d_angle fovy, fx32 aspect, fx32 z_near, fx32 z_far, fx32 out[16])
{
    f3d_angle half = fovy >> 1;
    fx32 f = fx_div(fx_cos(half), fx_sin(half)); // cot(fovy / 2)
    fx32 depth = z_near - z_far;

    for (int i = 0; i < 16; i++)
        out[i] = 0;
    out[0] = fx_div(f, aspect);
    out[5] = f;
    out[10] = fx_div(z_far + z_near, depth);
    out[11] = -FX_ONE;
    out[14] = fx_div(2 * fx_mul(z_far, z_near), depth);
}

F3D_HOT_CODE F3D_ARM_CODE void f3d_mat43_rotate_xy(fx32 out[12], f3d_angle ax, f3d_angle ay,
                                                   f3d_vec3 translation)
{
    fx32 s1 = fx_sin(ax), c1 = fx_cos(ax);
    fx32 s2 = fx_sin(ay), c2 = fx_cos(ay);

    // Each row is the image of one basis vector under Ry(ay) * Rx(ax).
    out[0] = c2;             out[1] = 0;   out[2] = -s2;
    out[3] = fx_mul(s1, s2); out[4] = c1;  out[5] = fx_mul(s1, c2);
    out[6] = fx_mul(c1, s2); out[7] = -s1; out[8] = fx_mul(c1, c2);
    out[9] = translation.x;
    out[10] = translation.y;
    out[11] = translation.z;
}
