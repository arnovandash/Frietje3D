#include "f3d_space.h"

void f3d_basis_identity(f3d_basis *b)
{
    for (int i = 0; i < 9; i++)
        b->m[i] = 0;
    b->m[0] = b->m[4] = b->m[8] = FX_ONE;
}

// Replace rows (p, q) with (c*p + s*q, c*q - s*p).
static void rotate_rows(fx32 *p, fx32 *q, fx32 c, fx32 s)
{
    for (int i = 0; i < 3; i++) {
        fx32 a = p[i], b = q[i];
        p[i] = fx_mul(c, a) + fx_mul(s, b);
        q[i] = fx_mul(c, b) - fx_mul(s, a);
    }
}

void f3d_basis_rotate(f3d_basis *b, int32_t pitch, int32_t yaw, int32_t roll)
{
    fx32 *x = &b->m[0], *y = &b->m[3], *z = &b->m[6];
    if (pitch != 0) {
        f3d_angle a = (f3d_angle)pitch;
        rotate_rows(y, z, fx_cos(a), fx_sin(a)); // Y' = cY + sZ, Z' = cZ - sY
    }
    if (yaw != 0) {
        f3d_angle a = (f3d_angle)yaw;
        rotate_rows(z, x, fx_cos(a), fx_sin(a)); // Z' = cZ + sX, X' = cX - sZ
    }
    if (roll != 0) {
        f3d_angle a = (f3d_angle)roll;
        rotate_rows(x, y, fx_cos(a), fx_sin(a)); // X' = cX + sY, Y' = cY - sX
    }
}

F3D_HOT_CODE F3D_ARM_CODE static uint32_t isqrt32(uint32_t n)
{
    uint32_t root = 0, bit = 1u << 30;
    while (bit > n)
        bit >>= 2;
    while (bit != 0) {
        if (n >= root + bit) {
            n -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return root;
}

F3D_HOT_CODE F3D_ARM_CODE static uint32_t isqrt64(uint64_t n)
{
    uint64_t root = 0, bit = (uint64_t)1 << 62;
    while (bit > n)
        bit >>= 2;
    while (bit != 0) {
        if (n >= root + bit) {
            n -= root + bit;
            root = (root >> 1) + bit;
        } else {
            root >>= 1;
        }
        bit >>= 2;
    }
    return (uint32_t)root;
}

// Scale a row to unit length. Returns 0 when it is too short to normalise.
F3D_HOT_CODE F3D_ARM_CODE static int normalize_row(fx32 *r)
{
    uint64_t sq = (uint64_t)((int64_t)r[0] * r[0] + (int64_t)r[1] * r[1] + (int64_t)r[2] * r[2]);
    uint32_t len = sq <= 0xFFFFFFFFull ? isqrt32((uint32_t)sq) : isqrt64(sq);
    if (len == 0)
        return 0;
    if (len <= 0x7FFFFFFFu && (uint32_t)(r[0] + 0x7FFFF) <= 0xFFFFEu &&
        (uint32_t)(r[1] + 0x7FFFF) <= 0xFFFFEu && (uint32_t)(r[2] + 0x7FFFF) <= 0xFFFFEu) {
        int32_t slen = (int32_t)len;
        for (int i = 0; i < 3; i++)
            r[i] = (fx32)((r[i] * FX_ONE) / slen);
    } else {
        for (int i = 0; i < 3; i++)
            r[i] = (fx32)(((int64_t)r[i] * FX_ONE) / (int64_t)len);
    }
    return 1;
}

F3D_HOT_CODE F3D_ARM_CODE static void cross_row(fx32 *out, const fx32 *a, const fx32 *b)
{
    out[0] = (fx32)(((int64_t)a[1] * b[2] - (int64_t)a[2] * b[1]) >> FX_SHIFT);
    out[1] = (fx32)(((int64_t)a[2] * b[0] - (int64_t)a[0] * b[2]) >> FX_SHIFT);
    out[2] = (fx32)(((int64_t)a[0] * b[1] - (int64_t)a[1] * b[0]) >> FX_SHIFT);
}

F3D_HOT_CODE F3D_ARM_CODE void f3d_basis_orthonormalize(f3d_basis *b)
{
    fx32 *x = &b->m[0], *y = &b->m[3], *z = &b->m[6];
    if (!normalize_row(z)) {
        f3d_basis_identity(b);
        return;
    }
    // X = Y x Z, Y = Z x X: right handed, and both come out perpendicular.
    cross_row(x, y, z);
    if (!normalize_row(x)) {
        f3d_basis_identity(b);
        return;
    }
    cross_row(y, z, x);
    normalize_row(y);
}

F3D_HOT_CODE F3D_ARM_CODE void f3d_basis_lerp(f3d_basis *out, const f3d_basis *a, const f3d_basis *b,
                                            fx32 t)
{
    for (int i = 0; i < 9; i++)
        out->m[i] = a->m[i] + (fx32)(((int64_t)(b->m[i] - a->m[i]) * t) >> FX_SHIFT);
}

void f3d_camera6_move(f3d_camera6 *c, int32_t right, int32_t up, int32_t forward)
{
    const fx32 *m = c->basis.m;
    int64_t dx = (int64_t)right * m[0] + (int64_t)up * m[3] - (int64_t)forward * m[6];
    int64_t dy = (int64_t)right * m[1] + (int64_t)up * m[4] - (int64_t)forward * m[7];
    int64_t dz = (int64_t)right * m[2] + (int64_t)up * m[5] - (int64_t)forward * m[8];
    c->pos.x += (int32_t)(dx >> FX_SHIFT);
    c->pos.y += (int32_t)(dy >> FX_SHIFT);
    c->pos.z += (int32_t)(dz >> FX_SHIFT);
}

void f3d_camera6_view(const f3d_camera6 *c, fx32 out[12])
{
    // World -> view is the transpose of the basis (columns are the axes).
    for (int row = 0; row < 3; row++)
        for (int col = 0; col < 3; col++)
            out[row * 3 + col] = c->basis.m[col * 3 + row];
    out[9] = out[10] = out[11] = 0;
}

f3d_vec3 f3d_space_relative(const f3d_ipos *obj, const f3d_ipos *origin, int shift)
{
    // Unsigned subtraction wraps, so the difference is right whenever it fits.
    int32_t d[3] = {
        (int32_t)((uint32_t)obj->x - (uint32_t)origin->x),
        (int32_t)((uint32_t)obj->y - (uint32_t)origin->y),
        (int32_t)((uint32_t)obj->z - (uint32_t)origin->z),
    };
    for (int i = 0; i < 3; i++)
        d[i] = shift >= 0 ? (int32_t)((uint32_t)d[i] << shift) : d[i] >> -shift;
    return (f3d_vec3){ d[0], d[1], d[2] };
}

F3D_HOT_CODE F3D_ARM_CODE void f3d_mat43_from_basis(fx32 out[12], const f3d_basis *b,
                                                  f3d_vec3 translation)
{
    for (int i = 0; i < 9; i++)
        out[i] = b->m[i];
    out[9] = translation.x;
    out[10] = translation.y;
    out[11] = translation.z;
}
