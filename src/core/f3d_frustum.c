#include "f3d_frustum.h"

// Slack for the truncation in the matrix products, here and in the hardware.
#define SPHERE_SLACK 8

// One result bit per step, four ARM instructions each, so the loop is unrolled.
#define ROOT_STEP(n)                                                                          \
    if (v >= (root + (1u << (n))) << (n)) {                                                   \
        v -= (root + (1u << (n))) << (n);                                                     \
        root |= 2u << (n);                                                                    \
    }

F3D_HOT_CODE F3D_ARM_CODE uint32_t f3d_isqrt32(uint32_t v)
{
    uint32_t root = 0; // twice the root found so far
    ROOT_STEP(15) ROOT_STEP(14) ROOT_STEP(13) ROOT_STEP(12)
    ROOT_STEP(11) ROOT_STEP(10) ROOT_STEP(9) ROOT_STEP(8)
    ROOT_STEP(7) ROOT_STEP(6) ROOT_STEP(5) ROOT_STEP(4)
    ROOT_STEP(3) ROOT_STEP(2) ROOT_STEP(1) ROOT_STEP(0)
    return root >> 1;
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
    uint32_t r = f3d_isqrt32(sum);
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
    }
    f->has_lengths = false;
    // Everything that mixes x with y or shifts them sideways is zero.
    const fx32 *m = projection;
    f->simple = (m[1] | m[2] | m[3] | m[4] | m[6] | m[7] | m[12] | m[13] | m[15]) == 0;
}

F3D_HOT_CODE F3D_ARM_CODE __attribute__((noinline)) static void find_lengths(f3d_frustum *f)
{
    f3d_plane *p = f->plane;
    for (int i = 0; i < 6; i++) {
        const fx32 *n = p[i].n;
        if ((n[0] | n[1]) == 0 && n[2] != INT32_MIN)
            p[i].len = (fx32)magnitude(n[2]); // near and far
        else if ((i & 1) && p[i].n[2] == p[i - 1].n[2] && f->simple)
            p[i].len = p[i - 1].len; // the mirror image of its partner
        else
            p[i].len = f3d_length_up(n[0], n[1], n[2]);
    }
    f->has_lengths = true;
}

// Outside when distance + radius is negative, both scaled by the length of the
// plane's normal. One multiply and add per term, then a look at the sign.
static inline __attribute__((always_inline)) bool sphere_outside(f3d_frustum *f, f3d_vec3 c,
                                                                 fx32 radius)
{
    if (!f->has_lengths)
        find_lengths(f);
    const f3d_plane *p = f->plane;
#define TERM(a, b) ((int64_t)(a) * (b))
    if (f->simple) {
        // The zero terms left out. Near first: behind the camera is the most
        // common way to be outside.
        return TERM(p[4].n[2], c.z) + TERM(p[4].len, radius) + TERM(p[4].d, FX_ONE) < 0 ||
               TERM(p[0].n[0], c.x) + TERM(p[0].n[2], c.z) + TERM(p[0].len, radius) < 0 ||
               TERM(p[1].n[0], c.x) + TERM(p[1].n[2], c.z) + TERM(p[1].len, radius) < 0 ||
               TERM(p[2].n[1], c.y) + TERM(p[2].n[2], c.z) + TERM(p[2].len, radius) < 0 ||
               TERM(p[3].n[1], c.y) + TERM(p[3].n[2], c.z) + TERM(p[3].len, radius) < 0 ||
               TERM(p[5].n[2], c.z) + TERM(p[5].len, radius) + TERM(p[5].d, FX_ONE) < 0;
    }
    for (int i = 0; i < 6; i++, p++)
        if (TERM(p->n[0], c.x) + TERM(p->n[1], c.y) + TERM(p->n[2], c.z) +
                TERM(p->len, radius) + TERM(p->d, FX_ONE) < 0)
            return true;
    return false;
#undef TERM
}

static inline __attribute__((always_inline)) f3d_vec3 point(const fx32 *m, f3d_vec3 p)
{
    fx32 out[3];
    for (int k = 0; k < 3; k++)
        out[k] = (fx32)(((int64_t)p.x * m[k] + (int64_t)p.y * m[3 + k] +
                         (int64_t)p.z * m[6 + k]) >> FX_SHIFT) + m[9 + k];
    return (f3d_vec3){ out[0], out[1], out[2] };
}

F3D_HOT_CODE F3D_ARM_CODE bool f3d_frustum_sphere_outside(f3d_frustum *f, f3d_vec3 centre, fx32 radius)
{
    return sphere_outside(f, centre, radius);
}

F3D_HOT_CODE F3D_ARM_CODE f3d_vec3 f3d_mat43_point(const fx32 m[12], f3d_vec3 p)
{
    return point(m, p);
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

F3D_HOT_CODE F3D_ARM_CODE bool f3d_frustum_model_outside(f3d_frustum *f, const fx32 *model,
                                                         const fx32 *view, const f3d_vec3 *centre,
                                                         fx32 radius)
{
    f3d_vec3 c = *centre;
    if (model != NULL) {
        c = point(model, c);
        radius = f3d_mat43_radius(model, radius);
    }
    if (view != NULL)
        c = point(view, c);
    return sphere_outside(f, c, radius);
}

F3D_HOT_CODE F3D_ARM_CODE bool f3d_frustum_model_outside_scaled(f3d_frustum *f, const fx32 *model,
                                                                const fx32 *view,
                                                                const f3d_vec3 *centre,
                                                                fx32 radius, fx32 scale)
{
    f3d_vec3 c = *centre;
    if (model != NULL) {
        c = point(model, c);
        radius = f3d_mat43_radius(model, radius);
    }
    if (view != NULL)
        c = point(view, c);
    c.x = fx_mul(c.x, scale);
    c.y = fx_mul(c.y, scale);
    c.z = fx_mul(c.z, scale);
    // The products round down, so one unit covers the centre's rounding too.
    return sphere_outside(f, c, fx_mul(radius, scale) + 1);
}
