// Host test for the SDK-free core. Built and run by `make host-test`.
#include <stdio.h>
#include <stdlib.h>

#include "arena.h"
#include "camera.h"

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

    printf(failures ? "core tests: %d FAILED\n" : "core tests: OK\n", failures);
    return failures ? 1 : 0;
}
