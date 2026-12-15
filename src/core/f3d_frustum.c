#include "f3d_frustum.h"

// Slack for the truncation in the matrix products, here and in the hardware.
#define SPHERE_SLACK 8

F3D_HOT_CODE F3D_ARM_CODE static uint32_t isqrt32(uint32_t v)
{
    uint32_t r = 0;
    for (uint32_t bit = 1u << 30; bit != 0; bit >>= 2) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
    }
    return r;
}

static inline uint32_t magnitude(fx32 v)
{
    return v < 0 ? 0u - (uint32_t)v : (uint32_t)v;
}

F3D_HOT_CODE F3D_ARM_CODE fx32 f3d_length_up(fx32 x, fx32 y, fx32 z)
{
    uint32_t a = magnitude(x), b = magnitude(y), c = magnitude(z);
    uint32_t all = a | b | c;
    if (all == 0)
        return 0;

    // Scale to 15 bits so the sum of squares fits in 32, rounding up.
    int shift = 17 - __builtin_clz(all);
    if (shift < 0)
        shift = 0;
    uint32_t up = (1u << shift) - 1;
    a = (a + up) >> shift;
    b = (b + up) >> shift;
    c = (c + up) >> shift;
    uint32_t sum = a * a + b * b + c * c;
    uint32_t r = isqrt32(sum);
    if (r * r < sum)
        r++;
    uint64_t len = (uint64_t)r << shift;
    return len > INT32_MAX ? INT32_MAX : (fx32)len;
}

F3D_HOT_CODE F3D_ARM_CODE void f3d_frustum_from_projection(f3d_frustum *f, const fx32 projection[16])
{
    // clip = v * M, inside means -w <= x, y, z <= w.
    for (int i = 0; i < 6; i++) {
        const fx32 *axis = projection + i / 2;
        const fx32 *w = projection + 3;
        f3d_plane *p = &f->plane[i];
        for (int k = 0; k < 3; k++)
            p->n[k] = (i & 1) ? w[4 * k] - axis[4 * k] : w[4 * k] + axis[4 * k];
        p->d = (i & 1) ? w[12] - axis[12] : w[12] + axis[12];
        p->len = 0;
    }
}

F3D_HOT_CODE F3D_ARM_CODE bool f3d_frustum_sphere_outside(f3d_frustum *f, f3d_vec3 centre, fx32 radius)
{
    for (int i = 0; i < 6; i++) {
        f3d_plane *p = &f->plane[i];
        int64_t dist = (int64_t)p->n[0] * centre.x + (int64_t)p->n[1] * centre.y +
                       (int64_t)p->n[2] * centre.z + (int64_t)p->d * FX_ONE;
        if (dist >= 0)
            continue; // the centre is inside
        if (p->len == 0)
            p->len = f3d_length_up(p->n[0], p->n[1], p->n[2]);
        if (dist < -(int64_t)p->len * radius)
            return true;
    }
    return false;
}

F3D_HOT_CODE F3D_ARM_CODE f3d_vec3 f3d_mat43_point(const fx32 m[12], f3d_vec3 p)
{
    fx32 out[3];
    for (int k = 0; k < 3; k++)
        out[k] = (fx32)(((int64_t)p.x * m[k] + (int64_t)p.y * m[3 + k] +
                         (int64_t)p.z * m[6 + k]) >> FX_SHIFT) + m[9 + k];
    return (f3d_vec3){ out[0], out[1], out[2] };
}

F3D_HOT_CODE F3D_ARM_CODE fx32 f3d_mat43_radius(const fx32 m[12], fx32 radius)
{
    // Nearly every matrix is a pure rotation. Its rows may be a little longer
    // than 1.0 by rounding: up to 1 % is covered by growing the radius 1/64.
    int64_t longest = 0;
    for (int k = 0; k < 9; k += 3) {
        int64_t sum = (int64_t)m[k] * m[k] + (int64_t)m[k + 1] * m[k + 1] +
                      (int64_t)m[k + 2] * m[k + 2];
        if (sum > longest)
            longest = sum;
    }
    if (longest <= FX_ONE * FX_ONE / 50 * 51)
        return radius + (radius >> 6) + SPHERE_SLACK;

    fx32 scale = 0;
    for (int k = 0; k < 9; k += 3) {
        fx32 len = f3d_length_up(m[k], m[k + 1], m[k + 2]);
        if (len > scale)
            scale = len;
    }
    return fx_mul(radius, scale) + SPHERE_SLACK;
}
