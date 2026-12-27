// Frietje3D Milestone 1 benchmark.
//
// Top screen: baked reference grid and a rotating lit cube, seen from an
// orbit camera driven by the D-pad or a touch drag.
// Bottom screen: text telemetry HUD.
// Fixed 30 Hz timestep (one tick per two VBlanks). All state advances per
// tick from the inputs alone, so a given input sequence always produces
// the same frames.
#include <stdio.h>

#include <nds.h>

#include "arena.h"
#include "camera.h"
#include "f3d_backend.h"
#include "telemetry.h"

#include "bench_f3dm.h"
#include "checker_f3dt.h"

#define VBLANKS_PER_TICK 2

#define PERM_ARENA_BYTES (256 * 1024)
#define STAGING_ARENA_BYTES (1024 * 1024)
#define FRAME_ARENA_BYTES (16 * 1024)

#define DPAD_YAW_STEP 0x0100   // binary angle per tick, about 42 degrees/s
#define DPAD_PITCH_STEP 0x00C0
#define TOUCH_ANGLE_PER_PIXEL 0x0080 // a full-width drag is half a turn
#define CUBE_SPIN_STEP 0x0180

enum { MESH_GRID, MESH_CUBE };

static uint8_t perm_memory[PERM_ARENA_BYTES] F3D_ALIGNED(32);
static uint8_t staging_memory[STAGING_ARENA_BYTES] F3D_ALIGNED(32);
static uint8_t frame_memory[FRAME_ARENA_BYTES] F3D_ALIGNED(32);

static f3d_arena perm_arena, staging_arena, frame_arena;

f3d_telemetry_block f3d_telemetry = {
    .magic = F3D_TELEMETRY_MAGIC,
    .version = F3D_TELEMETRY_VERSION,
};

static volatile uint32_t vblank_count;

static void on_vblank(void)
{
    vblank_count++;
}

// Debug character port understood by no$gba and melonDS. On hardware the
// address is unmapped, so the writes do nothing.
static void log_line(const char *text)
{
    volatile uint8_t *port = (volatile uint8_t *)0x04FFFA1C;
    while (*text)
        *port = (uint8_t)*text++;
    *port = '\n';
}

static int angle_degrees(int32_t angle)
{
    return (int)((angle * 360) / 65536);
}

static void fatal(const char *what)
{
    char line[64];
    snprintf(line, sizeof(line), "F3D|fatal|%s", what);
    log_line(line);
    printf("\x1b[10;1HFATAL: %s", what);
    for (;;)
        swiWaitForVBlank();
}

static void hud_init(void)
{
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    consoleInit(NULL, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false, true);
    printf("\x1b[1;1HFRIETJE3D  M1 benchmark");
    printf("\x1b[2;1H------------------------------");
    printf("\x1b[19;1HD-pad or touch drag: orbit");
}

static void hud_draw(const f3d_telemetry_block *t)
{
    printf("\x1b[4;1Hframe  %8lu  vbl %8lu", (unsigned long)t->frame, (unsigned long)t->vblanks);
    printf("\x1b[6;1Hyaw    %4d deg   (0x%04lX)", angle_degrees((int32_t)t->yaw),
           (unsigned long)t->yaw);
    printf("\x1b[7;1Hpitch  %4d deg   (0x%04lX)", angle_degrees(t->pitch),
           (unsigned long)(t->pitch & 0xFFFF));
    printf("\x1b[9;1Hpolys  %4lu sent  %4lu drawn", (unsigned long)t->polys_submitted,
           (unsigned long)t->gx_polys);
    printf("\x1b[10;1Hverts  %4lu sent  %4lu drawn", (unsigned long)t->verts_submitted,
           (unsigned long)t->gx_verts);
    printf("\x1b[11;1Hlist   %4lu words by DMA", (unsigned long)t->dl_words);
    printf("\x1b[13;1Hperm   %7lu / %7lu B", (unsigned long)t->perm_used,
           (unsigned long)t->perm_capacity);
    printf("\x1b[14;1Hstage  %7lu / %7lu B", (unsigned long)t->staging_used,
           (unsigned long)t->staging_capacity);
    printf("\x1b[15;1Hframe  %7lu / %7lu B", (unsigned long)t->frame_peak,
           (unsigned long)t->frame_capacity);
    printf("\x1b[16;1Hoverflow %lu  overrun %lu  ", (unsigned long)t->arena_overflows,
           (unsigned long)t->overruns);
    printf("\x1b[17;1H%s %lu  %s %lu  ", t->polys_dropped ? "POLY FULL" : "poly full",
           (unsigned long)t->polys_dropped, t->lines_late ? "LINE LATE" : "line late",
           (unsigned long)t->lines_late);
}

int main(void)
{
    f3d_arena_init(&perm_arena, perm_memory, sizeof(perm_memory));
    f3d_arena_init(&staging_arena, staging_memory, sizeof(staging_memory));
    f3d_arena_init(&frame_arena, frame_memory, sizeof(frame_memory));

    f3d_backend_init();
    hud_init();
    irqSet(IRQ_VBLANK, on_vblank);
    irqEnable(IRQ_VBLANK);

    if (f3d_backend_load_texture(checker_f3dt, checker_f3dt_size) < 0)
        fatal("texture");
    int first_mesh = f3d_backend_load_meshes(bench_f3dm, bench_f3dm_size, &perm_arena,
                                             &staging_arena);
    if (first_mesh < 0)
        fatal("meshes");

    // Scene change check: give everything back, then load the same scene again.
    // Nothing has been shown yet, so the VRAM is free at once.
    f3d_backend_unload_meshes();
    f3d_backend_free_all_textures();
    if (!f3d_backend_vram_empty())
        fatal("vram not empty");
    f3d_arena_reset(&perm_arena);
    f3d_arena_reset(&staging_arena);
    if (f3d_backend_load_texture(checker_f3dt, checker_f3dt_size) < 0)
        fatal("texture reload");
    first_mesh = f3d_backend_load_meshes(bench_f3dm, bench_f3dm_size, &perm_arena,
                                         &staging_arena);
    if (first_mesh < 0)
        fatal("meshes reload");
    f3d_backend_set_light((f3d_vec3){ FX(-0.5), FX(-0.77), FX(-0.4) }, RGB15(31, 31, 31));

    // The projection never changes, so it lives in the permanent arena.
    fx32 *projection = f3d_arena_alloc(&perm_arena, 16 * sizeof(fx32), 4);
    if (projection == NULL)
        fatal("arena");
    f3d_perspective(F3D_DEG(60), FX(256.0 / 192.0), FX(0.5), FX(32.0), projection);

    f3d_orbit_camera camera = {
        .target = { 0, FX(0.75), 0 },
        .distance = FX(6.0),
        .yaw = 0x1000,
        .pitch = 0x1000,
    };
    f3d_angle cube_angle = 0;
    touchPosition last_touch = { 0 };
    bool was_touching = false;

    f3d_telemetry_block *t = &f3d_telemetry;
    t->perm_capacity = perm_arena.capacity;
    t->staging_capacity = staging_arena.capacity;
    t->frame_capacity = frame_arena.capacity;

    char line[96];
    snprintf(line, sizeof(line), "F3D|boot|version=1|perm=%lu|staging=%lu|hz=30",
             (unsigned long)perm_arena.used, (unsigned long)staging_arena.used);
    log_line(line);

    uint32_t next_tick = vblank_count;
    uint32_t frame = 0;

    for (;;) {
        // Fixed timestep: every tick owns a two-VBlank slot.
        while ((int32_t)(vblank_count - next_tick) < 0)
            swiWaitForVBlank();
        if (vblank_count - next_tick >= VBLANKS_PER_TICK) {
            t->overruns++;
            next_tick = vblank_count;
        }
        next_tick += VBLANKS_PER_TICK;

        f3d_arena_reset(&frame_arena);

        // Input
        scanKeys();
        uint32_t held = keysHeld();
        int32_t dyaw = 0, dpitch = 0;
        if (held & KEY_RIGHT)
            dyaw += DPAD_YAW_STEP;
        if (held & KEY_LEFT)
            dyaw -= DPAD_YAW_STEP;
        if (held & KEY_UP)
            dpitch += DPAD_PITCH_STEP;
        if (held & KEY_DOWN)
            dpitch -= DPAD_PITCH_STEP;
        if (held & KEY_TOUCH) {
            touchPosition touch;
            touchRead(&touch);
            if (was_touching) {
                dyaw -= (touch.px - last_touch.px) * TOUCH_ANGLE_PER_PIXEL;
                dpitch += (touch.py - last_touch.py) * TOUCH_ANGLE_PER_PIXEL;
            }
            last_touch = touch;
            was_touching = true;
        } else {
            was_touching = false;
        }

        // Update
        f3d_camera_orbit(&camera, dyaw, dpitch);
        cube_angle += CUBE_SPIN_STEP;

        // Render. Per-frame matrices come from the scratch arena.
        fx32 *view = f3d_arena_alloc(&frame_arena, 12 * sizeof(fx32), 4);
        fx32 *model = f3d_arena_alloc(&frame_arena, 12 * sizeof(fx32), 4);
        if (view != NULL && model != NULL) {
            f3d_camera_view_matrix(&camera, view);
            f3d_mat43_rotate_xy(model, cube_angle >> 1, cube_angle,
                                (f3d_vec3){ 0, FX(1.25), 0 });
            f3d_backend_begin_frame(projection, view);
            f3d_backend_draw_mesh(first_mesh + MESH_GRID, NULL);
            f3d_backend_draw_mesh(first_mesh + MESH_CUBE, model);
            f3d_backend_end_frame();
        }

        // Telemetry
        const f3d_frame_stats *stats = f3d_backend_stats();
        frame++;
        t->frame = frame;
        t->vblanks = vblank_count;
        t->yaw = camera.yaw;
        t->pitch = camera.pitch;
        t->cube_angle = cube_angle;
        t->polys_submitted = stats->polys;
        t->verts_submitted = stats->verts;
        t->gx_polys = stats->hw_polys;
        t->gx_verts = stats->hw_verts;
        t->dl_words = stats->dl_words;
        t->perm_used = perm_arena.used;
        t->staging_used = staging_arena.used;
        t->frame_peak = frame_arena.peak;
        t->arena_overflows = perm_arena.overflows + staging_arena.overflows +
                             frame_arena.overflows;
        t->keys = held;
        f3d_gx_errors errors = f3d_backend_errors();
        t->polys_dropped = errors.polys_dropped;
        t->lines_late = errors.lines_late;

        hud_draw(t);

        if (frame % 30 == 0) {
            snprintf(line, sizeof(line),
                     "F3D|frame|n=%lu|yaw=%lu|pitch=%ld|polys=%lu|verts=%lu|overruns=%lu",
                     (unsigned long)frame, (unsigned long)t->yaw, (long)t->pitch,
                     (unsigned long)t->polys_submitted, (unsigned long)t->verts_submitted,
                     (unsigned long)t->overruns);
            log_line(line);
        }
    }
}
