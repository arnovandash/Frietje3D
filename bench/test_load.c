// Loading tests: scene change, texture slot table, load errors, free VRAM
// blocks and meshes rewritten at run time. Each prints load.* lines; the
// spheres pack and the checker texture are loaded again at the end.
#include <string.h>

#include "bench.h"
#include "f3d_camera.h"

#include "checker_f3dt.h"
#include "mapped_f3dm.h"
#include "spheres_f3dm.h"

static uint8_t arena_memory[1024] __attribute__((aligned(32)));
static f3d_arena arena;

static void frame(void)
{
    static fx32 projection[16];
    static const fx32 view[12] = { FX_ONE, 0, 0, 0, FX_ONE, 0, 0, 0, FX_ONE, 0, 0, 0 };
    f3d_perspective(F3D_DEG(60), FX(256.0 / 192.0), FX(0.5), FX(64.0), projection);
    f3d_backend_begin_frame(projection, view);
}

// Scene change: free everything while a texture is on screen; the memory comes
// back only once the frames that drew it are done.
static bool test_scene(void)
{
    f3d_backend_free_all_textures();
    int chk = f3d_backend_load_texture(checker_f3dt, checker_f3dt_size);
    frame();
    f3d_backend_draw_mesh_textured(3, chk, NULL);
    f3d_backend_end_frame();
    f3d_backend_unload_meshes();
    f3d_backend_free_all_textures();
    bool held = !f3d_backend_vram_empty();
    int frames = 0;
    while (!f3d_backend_vram_empty() && frames < 6) {
        frame();
        f3d_backend_end_frame();
        frames++;
    }
    bool ok = chk >= 0 && held && f3d_backend_vram_empty() && frames <= 3;
    put_text("load.scene", ok ? "ok" : "fail");
    return ok;
}

// Slot table: the pack names textures 0 and 1, loaded here into other slots.
static bool test_slots(void)
{
    int pad = f3d_backend_load_texture(checker_f3dt, checker_f3dt_size); // takes the first slot
    int a = f3d_backend_load_texture(checker_f3dt, checker_f3dt_size);
    int b = f3d_backend_load_texture(checker_f3dt, checker_f3dt_size);
    int16_t short_map[1] = { (int16_t)b };
    int16_t bad_map[2] = { (int16_t)b, 999 };
    f3d_arena_init(&arena, arena_memory, sizeof(arena_memory));
    bool refused = f3d_backend_load_meshes_mapped(mapped_f3dm, mapped_f3dm_size, &arena, NULL,
                                                  short_map, 1) < 0 &&
                   f3d_backend_load_meshes_mapped(mapped_f3dm, mapped_f3dm_size, &arena, NULL,
                                                  bad_map, 2) < 0;
    f3d_arena_init(&arena, arena_memory, sizeof(arena_memory));
    int16_t map[2] = { (int16_t)b, (int16_t)a };
    bool loaded = f3d_backend_load_meshes_mapped(mapped_f3dm, mapped_f3dm_size, &arena, NULL,
                                                 map, 2) >= 0;
    int seen_a = 0, seen_b = 0, seen_none = 0;
    for (int i = 0; i < 3; i++) {
        int t = f3d_backend_material_texture(i);
        seen_a += t == a;
        seen_b += t == b;
        seen_none += t == -1;
    }
    bool ok = pad >= 0 && a > pad && b > a && refused && loaded && seen_a == 1 && seen_b == 1 &&
              seen_none == 1 && f3d_backend_material_texture(3) == -1;
    put_text("load.slots", ok ? "ok" : "fail");
    f3d_backend_unload_meshes();
    f3d_backend_clear_textures();
    return ok;
}

void test_loading(void)
{
    bool scene = test_scene();
    bool slots = test_slots();

    // Back to the state the other tests expect.
    f3d_backend_unload_meshes();
    f3d_backend_clear_textures();
    f3d_arena_init(&arena, arena_memory, sizeof(arena_memory));
    bool back = f3d_backend_load_texture(checker_f3dt, checker_f3dt_size) == 0 &&
                f3d_backend_load_meshes(spheres_f3dm, spheres_f3dm_size, &arena, NULL) == 0;
    put_text("load.restore", back ? "ok" : "fail");
    summary("Loading: %s", scene && slots && back ? "ok" : "FAIL");
}
