// Loading tests: scene change, texture slot table, load errors, free VRAM
// blocks and meshes rewritten at run time. Each prints load.* lines; the
// spheres pack and the checker texture are loaded again at the end.
#include <string.h>

#include "bench.h"
#include "f3d_camera.h"

#include "checker_f3dt.h"
#include "mapped_f3dm.h"
#include "spheres_f3dm.h"
#include "tex4x4_f3dt.h"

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

static uint8_t tiny_texels[64] __attribute__((aligned(4))); // 8x8, 256 colours
static uint16_t tiny_palette[256];

static int load_tiny(uint8_t format, uint16_t colours, bool queue)
{
    f3d_raw_texture d = { .texels = tiny_texels, .palette = tiny_palette,
                          .tex_bytes = format == 4 ? 64u : 16u, .pal_colors = colours,
                          .width = 8, .height = 8, .format = format };
    return queue ? f3d_backend_queue_texture_raw(&d, 0) : f3d_backend_load_texture_raw(&d);
}

// Every reason a texture can fail to load has its own code, and the largest
// free block shows when free memory lies in pieces.
static bool test_errors(void)
{
    f3d_backend_clear_textures();
    f3d_backend_set_vram_banks(F3D_VRAM_A, F3D_VRAM_E);
    bool invalid = f3d_backend_load_texture(checker_f3dt, 4) == F3D_LOAD_INVALID;
    bool no_b = f3d_backend_load_texture(tex4x4_f3dt, tex4x4_f3dt_size) == F3D_LOAD_NO_VRAM;
    f3d_raw_texture huge = { .texels = tiny_texels, .palette = tiny_palette,
                             .tex_bytes = 1024u * 1024u, .pal_colors = 256, .width = 1024,
                             .height = 1024, .format = 4 };
    bool no_vram = f3d_backend_load_texture_raw(&huge) == F3D_LOAD_NO_VRAM;

    // Pieces: three textures, the middle one freed.
    f3d_tex_stats empty = f3d_backend_tex_stats();
    int a = f3d_backend_load_texture(checker_f3dt, checker_f3dt_size);
    int b = f3d_backend_load_texture(checker_f3dt, checker_f3dt_size);
    int c = f3d_backend_load_texture(checker_f3dt, checker_f3dt_size);
    f3d_tex_stats three = f3d_backend_tex_stats();
    f3d_backend_free_texture(b);
    f3d_tex_stats holed = f3d_backend_tex_stats();
    uint32_t free_bytes = 128u * 1024u - holed.tex_vram_used;
    bool largest = empty.tex_largest_free == 128u * 1024u &&
                   three.tex_largest_free == 128u * 1024u - three.tex_vram_used &&
                   holed.tex_largest_free == three.tex_largest_free &&
                   free_bytes > holed.tex_largest_free && empty.pal_largest_free > 0 && a >= 0 &&
                   c >= 0;
    f3d_backend_clear_textures();

    int slot = 0, last = 0;
    for (int i = 0; i <= 128 && slot >= 0; i++)
        slot = last = load_tiny(2, 4, false);
    bool no_slot = last == F3D_LOAD_NO_SLOT;
    f3d_backend_clear_textures();

    for (int i = 0; i <= 64 && slot != F3D_LOAD_QUEUE_FULL; i++)
        slot = load_tiny(2, 4, true);
    bool queue_full = slot == F3D_LOAD_QUEUE_FULL;
    f3d_backend_clear_textures();

    // Bank F holds 16 KB: 32 different 256-colour palettes.
    f3d_backend_set_vram_banks(F3D_VRAM_A, F3D_VRAM_F);
    slot = 0;
    int loaded = 0;
    for (int i = 0; i < 40 && slot >= 0; i++) {
        tiny_palette[0] = (uint16_t)i;
        slot = load_tiny(4, 256, false);
        loaded += slot >= 0;
    }
    bool no_palette = slot == F3D_LOAD_NO_PALETTE && loaded == 32;
    f3d_backend_set_vram_banks(F3D_VRAM_A, F3D_VRAM_E);

    bool ok = invalid && no_b && no_vram && largest && no_slot && queue_full && no_palette;
    put_text("load.errors", ok ? "ok" : "fail");
    put_text("load.largest", largest ? "ok" : "fail");
    if (!ok)
        summary("errors: inv %d noB %d vram %d slot %d queue %d pal %d (%d)", invalid, no_b,
                no_vram, no_slot, queue_full, no_palette, loaded);
    return ok;
}

void test_loading(void)
{
    bool scene = test_scene();
    bool slots = test_slots();
    bool errors = test_errors();

    // Back to the state the other tests expect.
    f3d_backend_unload_meshes();
    f3d_backend_clear_textures();
    f3d_arena_init(&arena, arena_memory, sizeof(arena_memory));
    bool back = f3d_backend_load_texture(checker_f3dt, checker_f3dt_size) == 0 &&
                f3d_backend_load_meshes(spheres_f3dm, spheres_f3dm_size, &arena, NULL) == 0;
    put_text("load.restore", back ? "ok" : "fail");
    summary("Loading: %s", scene && slots && errors && back ? "ok" : "FAIL");
}
