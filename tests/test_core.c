// Host test for the SDK-free core. Built and run by `make host-test`.
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arena.h"
#include "camera.h"
#include "f3d_fog.h"
#include "f3d_frustum.h"
#include "f3d_space.h"
#include "f3d_vram_alloc.h"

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

static int32_t rnd(int32_t limit) // -limit..limit, repeatable
{
    static uint32_t s = 1;
    s = s * 1664525u + 1013904223u;
    return (int32_t)((int64_t)(s >> 1) * (2 * (int64_t)limit + 1) >> 31) - limit;
}

// Reference: signed distance of a view-space sphere to plane i, in floating
// point. Below -1 LSB of radius slack the sphere is outside.
static double plane_gap(const fx32 *p, int i, f3d_vec3 c, double radius)
{
    double n[4], s = (i & 1) ? -1.0 : 1.0;
    for (int k = 0; k < 4; k++)
        n[k] = p[4 * k + 3] + s * p[4 * k + i / 2];
    double len = sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    return n[0] * c.x + n[1] * c.y + n[2] * c.z + n[3] * 4096.0 + radius * len;
}

static void test_frustum(const fx32 *p, fx32 range, fx32 max_radius)
{
    f3d_frustum f;
    f3d_frustum_from_projection(&f, p);
    CHECK(f.simple);
    f3d_frustum full = f;
    full.simple = false;
    int outside = 0, missed = 0, wrong = 0;
    for (int n = 0; n < 20000; n++) {
        f3d_vec3 c = { rnd(range), rnd(range), rnd(range) };
        fx32 r = abs(rnd(max_radius));
        double gap = 1e300, loose = 1e300;
        for (int i = 0; i < 6; i++) {
            gap = fmin(gap, plane_gap(p, i, c, r));
            loose = fmin(loose, plane_gap(p, i, c, r * 1.001 + 2));
        }
        bool culled = f3d_frustum_sphere_outside(&f, c, r);
        CHECK(f3d_frustum_sphere_outside(&full, c, r) == culled); // the short test agrees
        outside += culled;
        wrong += culled && gap >= 0;       // would drop something visible
        missed += !culled && loose < 0;    // clearly outside, but drawn
    }
    CHECK(wrong == 0 && missed == 0);
    CHECK(outside > 1000 && outside < 19999);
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

    // length: never short, at most 0.02 % + 1 long
    CHECK(f3d_length_up(0, 0, 0) == 0 && f3d_length_up(-3, 4, 0) == 5);
    CHECK(f3d_length_up(INT32_MIN, INT32_MIN, 0) == INT32_MAX);
    for (int n = 0; n < 20000; n++) {
        int32_t lim = INT32_MAX >> (n % 30) >> 1;
        fx32 x = rnd(lim), y = rnd(lim), z = rnd(lim);
        double exact = sqrt((double)x * x + (double)y * y + (double)z * z);
        double got = f3d_length_up(x, y, z);
        CHECK(got >= exact && got <= exact * 1.0002 + 1);
    }

    // integer root: exact at and around every square
    for (uint32_t n = 1; n < 65536; n++)
        CHECK(f3d_isqrt32(n * n) == n && f3d_isqrt32(n * n - 1) == n - 1);
    CHECK(f3d_isqrt32(0) == 0 && f3d_isqrt32(UINT32_MAX) == 65535);

    // clean-up of blended rotations: unit rows, and Z right to 0.9 of a unit by
    // the series near unit length, to 2 by root and divide (both round down)
    for (int n = 0; n < 20000; n++) {
        f3d_basis a, b, mix;
        f3d_basis_identity(&a);
        f3d_basis_rotate(&a, rnd(32767), rnd(32767), rnd(32767));
        b = a;
        int32_t turn = n & 1 ? 2000 : 12000;
        f3d_basis_rotate(&b, rnd(turn), rnd(turn), rnd(turn));
        f3d_basis_lerp(&mix, &a, &b, abs(rnd(FX_ONE)));
        double z[3] = { mix.m[6], mix.m[7], mix.m[8] };
        double len = sqrt(z[0] * z[0] + z[1] * z[1] + z[2] * z[2]);
        f3d_basis_orthonormalize(&mix);
        for (int k = 0; k < 3; k++)
            CHECK(fabs(mix.m[6 + k] - z[k] * 4096 / len) <= (fabs(len - 4096) < 120 ? 0.9 : 2.0));
        for (int r = 0; r < 9; r += 3) {
            double sq = (double)mix.m[r] * mix.m[r] + (double)mix.m[r + 1] * mix.m[r + 1] +
                        (double)mix.m[r + 2] * mix.m[r + 2];
            CHECK(fabs(sqrt(sq) - 4096) <= 2.0);
        }
    }

    // frustum: the 60 degree bench camera, and one without a far plane whose
    // matrix is scaled up, as Elite uses for planets
    f3d_perspective(F3D_DEG(60), FX(256.0 / 192.0), FX(0.5), FX(32.0), proj);
    test_frustum(proj, FX(40.0), FX(6.0));
    fx32 wide[16] = { [0] = FX(2.0), [5] = FX(2.667), [9] = FX(-0.448), [10] = -FX_ONE,
                      [11] = -FX_ONE, [14] = FX(-0.2) };
    test_frustum(wide, FX(4000.0), FX(300.0));
    for (int i = 0; i < 16; i++)
        wide[i] *= 72;
    test_frustum(wide, FX(4000.0), FX(300.0));
    f3d_frustum open;
    f3d_frustum_from_projection(&open, wide);
    CHECK(!f3d_frustum_sphere_outside(&open, (f3d_vec3){ 0, 0, FX(-500000.0) }, 1));
    CHECK(f3d_frustum_sphere_outside(&open, (f3d_vec3){ 0, 0, FX(5.0) }, FX(4.0)));

    // the one-call mesh test gives the answer of the separate calls
    f3d_perspective(F3D_DEG(60), FX(256.0 / 192.0), FX(0.5), FX(32.0), proj);
    f3d_frustum_from_projection(&open, proj);
    int dropped = 0;
    for (int n = 0; n < 5000; n++) {
        fx32 vw[12];
        f3d_camera_orbit(&cam, rnd(30000), rnd(3000));
        f3d_camera_view_matrix(&cam, vw);
        f3d_mat43_rotate_xy(mb, rnd(32767), rnd(32767),
                            (f3d_vec3){ rnd(FX(20.0)), rnd(FX(20.0)), rnd(FX(20.0)) });
        f3d_vec3 c = { rnd(FX(2.0)), rnd(FX(2.0)), rnd(FX(2.0)) }, w = f3d_mat43_point(mb, c);
        fx32 r = f3d_mat43_radius(mb, FX(1.5));
        bool out = f3d_frustum_sphere_outside(&open, f3d_mat43_point(vw, w), r);
        CHECK(f3d_frustum_model_outside(&open, mb, vw, &c, FX(1.5)) == out);
        CHECK(f3d_frustum_model_outside(&open, mb, NULL, &c, FX(1.5)) ==
              f3d_frustum_sphere_outside(&open, w, r));
        CHECK(f3d_frustum_model_outside(&open, NULL, vw, &c, FX(1.5)) ==
              f3d_frustum_sphere_outside(&open, f3d_mat43_point(vw, c), FX(1.5)));
        // scale 1.0 gives the plain answer, except where the extra unit of
        // radius touches a plane
        if (f3d_frustum_model_outside_scaled(&open, mb, vw, &c, FX(1.5), FX_ONE) != out)
            CHECK(!f3d_frustum_sphere_outside(&open, f3d_mat43_point(vw, w), r + 1));
        // a scaled mesh is never culled while a point of it is in view: test
        // the centre and the six points of the sphere on the axes
        fx32 s = FX(0.9) + abs(rnd(FX(0.2)));
        if (f3d_frustum_model_outside_scaled(&open, mb, vw, &c, FX(1.5), s)) {
            f3d_vec3 cv = f3d_mat43_point(vw, w);
            fx32 rr = fx_mul(FX(1.5), s) - 2;
            static const int axis[7][3] = { { 0, 0, 0 },  { 1, 0, 0 }, { -1, 0, 0 }, { 0, 1, 0 },
                                            { 0, -1, 0 }, { 0, 0, 1 }, { 0, 0, -1 } };
            for (int a = 0; a < 7; a++) {
                f3d_vec3 q = { fx_mul(cv.x, s) + axis[a][0] * rr, fx_mul(cv.y, s) + axis[a][1] * rr,
                               fx_mul(cv.z, s) + axis[a][2] * rr };
                CHECK(f3d_frustum_sphere_outside(&open, q, 0));
            }
        }
        dropped += out;
    }
    CHECK(dropped > 500 && dropped < 4500);

    // sphere transform: every point of the sphere stays inside
    for (int n = 0; n < 500; n++) {
        f3d_basis_rotate(&bs, rnd(9000), rnd(9000), rnd(9000));
        f3d_basis_orthonormalize(&bs);
        f3d_mat43_from_basis(mb, &bs, (f3d_vec3){ rnd(FX(900.0)), rnd(FX(900.0)), rnd(FX(900.0)) });
        fx32 scale = n & 1 ? FX_ONE : FX(0.5) + abs(rnd(FX(2.0)));
        for (int i = 0; i < 9; i++)
            mb[i] = fx_mul(mb[i], scale);
        f3d_vec3 c = { rnd(FX(3.0)), rnd(FX(3.0)), rnd(FX(3.0)) };
        fx32 r = FX(4.0), grown = f3d_mat43_radius(mb, r);
        f3d_vec3 moved = f3d_mat43_point(mb, c);
        if (scale > FX(1.02))
            CHECK(near(grown, fx_mul(r, scale), 24));
        else
            CHECK(grown <= FX(4.09));
        for (int k = 0; k < 6; k++) {
            double v[3] = { c.x, c.y, c.z }, d2 = 0;
            v[k / 2] += (k & 1) ? -r : r;
            double to[3] = { moved.x, moved.y, moved.z };
            for (int a = 0; a < 3; a++) {
                double q = (v[0] * mb[a] + v[1] * mb[3 + a] + v[2] * mb[6 + a]) / 4096 + mb[9 + a];
                d2 += (q - to[a]) * (q - to[a]);
            }
            CHECK(sqrt(d2) <= grown);
        }
    }

    // Fog distances for the W buffer: Daggerfall's 25 to 57 units is offset 200, shift 7
    {
        uint16_t off = 0;
        uint8_t sh = 0;
        fx32 real = 0;
        CHECK(f3d_fog_w_range(FX(25.0), FX(57.0), &off, &sh, &real) && off == 200 && sh == 7 &&
              real == FX(57.0));
        CHECK(f3d_fog_w_range(FX(25.0), FX(60.0), &off, &sh, &real) && sh == 7 && real == FX(57.0));
        CHECK(f3d_fog_w_range(FX(25.0), FX(75.0), &off, &sh, &real) && sh == 6 && real == FX(89.0));
        CHECK(f3d_fog_w_range(0, FX(0.01), &off, &sh, &real) && off == 0 && sh == 10);
        CHECK(f3d_fog_w_range(0, FX(4000.0), &off, &sh, &real) && sh == 0);
        CHECK(!f3d_fog_w_range(FX(10.0), FX(10.0), &off, &sh, &real));
        CHECK(!f3d_fog_w_range(FX(-1.0), FX(10.0), &off, &sh, &real));
        CHECK(!f3d_fog_w_range(FX(4096.0), FX(5000.0), &off, &sh, &real));
        // Every result lies within a factor 1.5 of the asked span, on both sides
        for (int i = 1; i < 400; i++) {
            fx32 want = FX(0.25) * i;
            CHECK(f3d_fog_w_range(FX(5.0), FX(5.0) + want, &off, &sh, &real));
            fx32 got = real - FX(5.0);
            if (sh > 0 && sh < 10)
                CHECK(2 * got <= 3 * want && 3 * got >= 2 * want);
        }
    }

    // VRAM block allocator: alignment, split, coalescing, exhaustion, reuse
    {
        f3d_vram_pool vp;
        f3d_vram_pool_init(&vp, 0x1000, 1024);
        CHECK(f3d_vram_pool_used(&vp) == 0);
        CHECK(f3d_vram_pool_free_bytes(&vp) == 1024);
        CHECK(f3d_vram_pool_largest_free(&vp) == 1024);

        uint32_t a = 0, b = 0, c = 0, d = 0;
        CHECK(f3d_vram_pool_alloc(&vp, 128, 16, &a) && a == 0x1000);
        CHECK(f3d_vram_pool_alloc(&vp, 200, 64, &b) && b == 0x1080); // 128 -> 0x1080 already 64B aligned
        CHECK(f3d_vram_pool_alloc(&vp, 100, 256, &c) && c == 0x1200); // pads 0x1148..0x1200
        CHECK(f3d_vram_pool_used(&vp) == 428);

        // Allocate inside the alignment pad left before c
        CHECK(f3d_vram_pool_alloc(&vp, 64, 16, &d) && d == 0x1150);
        // Free: 0x1148..0x1150 (8), 0x1190..0x1200 (112), 0x1264..0x1400 (412)
        CHECK(f3d_vram_pool_free_bytes(&vp) == 1024 - 428 - 64);
        CHECK(f3d_vram_pool_largest_free(&vp) == 0x1400 - 0x1264);
        // Free b then d -> left+right coalesce with pad, then free c -> full tail merge
        CHECK(f3d_vram_pool_free(&vp, b, 200));
        CHECK(f3d_vram_pool_free(&vp, d, 64));
        CHECK(f3d_vram_pool_free(&vp, c, 100));
        CHECK(f3d_vram_pool_free(&vp, a, 128));
        CHECK(f3d_vram_pool_used(&vp) == 0);
        CHECK(vp.span_count == 1 && vp.free_spans[0].offset == 0x1000 && vp.free_spans[0].size == 1024);

        // Exhaustion and invalid frees
        CHECK(f3d_vram_pool_alloc(&vp, 1024, 8, &a) && a == 0x1000);
        CHECK(!f3d_vram_pool_alloc(&vp, 8, 8, &b));
        CHECK(f3d_vram_pool_largest_free(&vp) == 0);
        CHECK(!f3d_vram_pool_free(&vp, 0x0FF0, 16));
        CHECK(f3d_vram_pool_free(&vp, 0x1000, 1024));
        CHECK(!f3d_vram_pool_free(&vp, 0x1000, 16)); // double free
    }

    printf(failures ? "core tests: %d FAILED\n" : "core tests: OK\n", failures);
    return failures ? 1 : 0;
}
