// Host test for the SDK-free core. Built and run by `make host-test`.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "camera.h"
#include "f3d_space.h"

static int failures;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            failures++;                                                \
        }                                                              \
    } while (0)

static int near(fx32 a, fx32 b, fx32 tol)
{
    return abs(a - b) <= tol;
}

static fx32 dot3(const fx32 *m, int col_a, int col_b)
{
    return fx_mul(m[col_a], m[col_b]) + fx_mul(m[3 + col_a], m[3 + col_b]) +
           fx_mul(m[6 + col_a], m[6 + col_b]);
}

int main(void)
{
    // fx32
    CHECK(FX(1.0) == FX_ONE && FX(-0.5) == -FX_HALF);
    CHECK(fx_mul(FX(1.5), FX(2.0)) == FX(3.0));
    CHECK(fx_mul(FX(-1.5), FX(2.0)) == FX(-3.0));
    CHECK(fx_div(FX(3.0), FX(2.0)) == FX(1.5));
    CHECK(fx_sin(0) == 0 && fx_cos(0) == FX_ONE);
    CHECK(fx_sin(0x4000) == FX_ONE && fx_cos(0x8000) == -FX_ONE);
    CHECK(fx_sin(0xC000) == -FX_ONE && near(fx_cos(0x4000), 0, 1));
    for (unsigned a = 0; a < 65536; a += 64) {
        fx32 s = fx_sin(a), c = fx_cos(a);
        CHECK(near(fx_mul(s, s) + fx_mul(c, c), FX_ONE, 4));
    }

    // arena
    static uint8_t memory[256 + 1];
    f3d_arena arena;
    f3d_arena_init(&arena, memory + 1, 256); // deliberately misaligned base
    void *p = f3d_arena_alloc(&arena, 10, 32);
    CHECK(p != NULL && ((uintptr_t)p & 31) == 0);
    void *q = f3d_arena_alloc(&arena, 4, 4);
    CHECK(q != NULL && ((uintptr_t)q & 3) == 0 && (uint8_t *)q >= (uint8_t *)p + 10);
    uint32_t mark = f3d_arena_mark(&arena);
    CHECK(f3d_arena_alloc(&arena, 1000, 4) == NULL && arena.overflows == 1);
    CHECK(arena.used == mark);
    CHECK(f3d_arena_alloc(&arena, 64, 4) != NULL);
    f3d_arena_release(&arena, mark);
    CHECK(arena.used == mark && arena.peak >= mark + 64);
    f3d_arena_reset(&arena);
    CHECK(arena.used == 0 && arena.peak >= mark + 64);

    // camera: basis is orthonormal and the target lands on the view axis
    f3d_orbit_camera cam = { { FX(0.5), FX(0.75), FX(-1.0) }, FX(6.0), 0x1234, 0x0C00 };
    for (int step = 0; step < 64; step++) {
        fx32 v[12];
        f3d_camera_orbit(&cam, 1111, 333);
        CHECK(cam.pitch >= F3D_PITCH_MIN && cam.pitch <= F3D_PITCH_MAX);
        f3d_camera_view_matrix(&cam, v);
        for (int a = 0; a < 3; a++)
            for (int b = 0; b < 3; b++)
                CHECK(near(dot3(v, a, b), a == b ? FX_ONE : 0, 8));
        fx32 t[3];
        for (int c = 0; c < 3; c++)
            t[c] = fx_mul(cam.target.x, v[c]) + fx_mul(cam.target.y, v[3 + c]) +
                   fx_mul(cam.target.z, v[6 + c]) + v[9 + c];
        CHECK(near(t[0], 0, 16) && near(t[1], 0, 16) && near(t[2], -cam.distance, 16));
    }

    // projection: 90 degree fov, a point on the near plane maps to z = -w
    fx32 proj[16];
    f3d_perspective(0x4000, FX(4.0 / 3.0), FX(0.5), FX(32.0), proj);
    CHECK(near(proj[5], FX_ONE, 8) && near(proj[0], FX(0.75), 8));
    fx32 zc = fx_mul(FX(-0.5), proj[10]) + proj[14];
    fx32 wc = fx_mul(FX(-0.5), proj[11]);
    CHECK(near(zc, -wc, 8));

    // model matrix: pure Y rotation by 90 degrees sends +X to -Z
    fx32 m[12];
    f3d_mat43_rotate_xy(m, 0, 0x4000, (f3d_vec3){ FX(1.0), FX(2.0), FX(3.0) });
    CHECK(near(m[0], 0, 1) && m[2] == -FX_ONE && m[4] == FX_ONE);
    CHECK(m[9] == FX(1.0) && m[10] == FX(2.0) && m[11] == FX(3.0));

    // 6-DOF basis: stays orthonormal, lerp ends, view maps ahead to -Z
    f3d_basis bs;
    f3d_basis_identity(&bs);
    for (int i = 0; i < 2000; i++) {
        f3d_basis_rotate(&bs, 777 + i % 13, -1234, 555);
        if (i % 16 == 15)
            f3d_basis_orthonormalize(&bs);
    }
    f3d_basis_orthonormalize(&bs);
    for (int a = 0; a < 3; a++)
        for (int c = 0; c < 3; c++)
            CHECK(near(fx_mul(bs.m[a * 3] , bs.m[c * 3]) + fx_mul(bs.m[a * 3 + 1], bs.m[c * 3 + 1]) +
                           fx_mul(bs.m[a * 3 + 2], bs.m[c * 3 + 2]),
                       a == c ? FX_ONE : 0, 6));
    f3d_basis b0, b1, bl;
    f3d_basis_identity(&b0);
    b1 = bs;
    f3d_basis_lerp(&bl, &b0, &b1, 0);
    CHECK(memcmp(&bl, &b0, sizeof bl) == 0);
    f3d_basis_lerp(&bl, &b0, &b1, FX_ONE);
    CHECK(memcmp(&bl, &b1, sizeof bl) == 0);
    f3d_basis_lerp(&bl, &b0, &b1, FX_HALF);
    CHECK(near(bl.m[0], (b0.m[0] + b1.m[0]) / 2, 1));

    f3d_camera6 c6 = { { 0, 0, 0 }, bs };
    fx32 v6[12];
    f3d_camera6_view(&c6, v6);
    // the world direction the camera looks along (-Z row) maps to view -Z
    fx32 fwd[3] = { -bs.m[6], -bs.m[7], -bs.m[8] }, r[3];
    for (int c = 0; c < 3; c++)
        r[c] = fx_mul(fwd[0], v6[c]) + fx_mul(fwd[1], v6[3 + c]) + fx_mul(fwd[2], v6[6 + c]);
    CHECK(near(r[0], 0, 8) && near(r[1], 0, 8) && near(r[2], -FX_ONE, 8));
    // identity camera: layout equals the existing view matrix convention
    f3d_camera6 id6 = { { 0, 0, 0 }, b0 };
    f3d_camera6_view(&id6, v6);
    CHECK(v6[0] == FX_ONE && v6[4] == FX_ONE && v6[8] == FX_ONE && v6[1] == 0 && v6[9] == 0);
    // a quarter yaw: nose turns to -X
    f3d_basis_identity(&c6.basis);
    f3d_basis_rotate(&c6.basis, 0, 0x4000, 0);
    f3d_camera6_move(&c6, 0, 0, 1000);
    CHECK(near(c6.pos.x, -1000, 2) && near(c6.pos.z, 0, 2));

    // floating origin: exact near +/-2^30
    f3d_ipos fo = { 1 << 30, -(1 << 30), (1 << 30) - 7 };
    f3d_ipos fp = { (1 << 30) + 5, -(1 << 30) - 9, (1 << 30) + 1 };
    f3d_vec3 rel = f3d_space_relative(&fp, &fo, 12);
    CHECK(rel.x == 5 * 4096 && rel.y == -9 * 4096 && rel.z == 8 * 4096);
    rel = f3d_space_relative(&fp, &fo, -1);
    CHECK(rel.x == 2 && rel.y == -5 && rel.z == 4);
    f3d_ipos hi = { INT32_MAX, INT32_MIN, 0 }, lo = { INT32_MAX - 3, INT32_MIN + 2, 0 };
    rel = f3d_space_relative(&hi, &lo, 0);
    CHECK(rel.x == 3 && rel.y == -2 && rel.z == 0);

    // mat43_from_basis: basis rows then translation
    fx32 mb[12];
    f3d_mat43_from_basis(mb, &bs, (f3d_vec3){ 1, 2, 3 });
    CHECK(memcmp(mb, bs.m, sizeof bs.m) == 0 && mb[9] == 1 && mb[10] == 2 && mb[11] == 3);

    printf(failures ? "core tests: %d FAILED\n" : "core tests: OK\n", failures);
    return failures ? 1 : 0;
}
