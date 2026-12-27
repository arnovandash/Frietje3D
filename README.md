# Frietje3D

A small 3D engine for the Nintendo DS, written in C11 on BlocksDS. This is Milestone 1: the core, the DS hardware backend, an offline asset baker and a benchmark ROM with an automated smoke test.

**Used in:** [Elite: The New Kind for Nintendo DS](https://github.com/arnovandash/elite-newkind-ds), a complete game ported to the engine as its first proof of concept.

## Layout

| Path | What |
|---|---|
| `src/core/` | SDK-free core: `fx32` 20.12 fixed point, sine LUT (DTCM), orbit camera, arena allocator, telemetry block |
| `src/core/f3d_space.*` | 6-DOF basis (rotate, orthonormalize, lerp), `f3d_camera6`, floating-origin `f3d_space_relative`, integer only |
| `src/core/f3d_frustum.*` | View frustum from a projection matrix, bounding-sphere test |
| `src/backend/f3d_backend.h` | Backend interface, bound at compile time (`F3D_TARGET_NDS`), no vtables |
| `src/backend/nds_gx/` | DS geometry engine backend: pipeline init, texture upload, display lists sent by DMA 3 to the GXFIFO |
| `src/app/main.c` | Benchmark: grid and rotating lit cube on top, telemetry HUD on the bottom, fixed 30 Hz tick |
| `tools/f3d_bake/f3d_bake.py` | Bakes `bench.f3dm` (GX display lists), `checker.f3dt` (texture and palette) and the sine table |
| `bench/` | Hardware benchmark ROM, with [results from real consoles](bench/RESULTS.md) |
| `tests/test_core.c` | Host test for the core |
| `tests/verify_ipc.py` | Smoke test through the melonDS agent IPC |

## Build

```
make            # needs BlocksDS (BLOCKSDS, WONDERFUL_TOOLCHAIN), names any missing path
make docker     # bakes on the host, compiles in skylyrac/blocksds:slim-latest
make docker-lib # builds build/libfrietje3d_nds.a (engine only)
make host-test  # core tests with the host compiler
make docker-bench  # hardware benchmark, frietje3d-bench.nds
```

The result is `frietje3d.nds`. The core is compiled as strict `-std=c11`. The backend and app use `-std=gnu11`, because the libnds headers need GNU extensions.

## Render config and screen space

`f3d_backend_configure` sets the clear colour, a transparent clear (alpha 0, polygon ID 0), the W buffer, and `skip_hw_counts` (lets `end_frame` return without waiting for the geometry engine). `f3d_backend_set_fog` configures hardware distance fog (`F3D_FOG_LINEAR` / `F3D_FOG_EXP`) for materials with `POLY_FOG`. Its `offset` and `shift` are raw depth steps; with the W buffer, `f3d_fog_w_range(start, end, &offset, &shift, &real_end)` (`src/core/f3d_fog.h`) works them out from distances in world units (8 depth units per unit, 32 fog steps of a power-of-two size, so the end is rounded and `real_end` says where fog is full). `f3d_backend_set_viewport` takes top-left pixels. `begin_screen(w)` / `screen_rect` / `screen_line` / `end_screen` draw flat 2D primitives in 256x192 pixels at constant depth `w` (use the W buffer, `w` below 4095.0); `end_screen` restores the last projection and view.

Texture slots: 128 by default, more with the build setting `F3D_MAX_TEXTURES` (`make F3D_MAX_TEXTURES=256`; a game that builds the engine itself passes `-DF3D_MAX_TEXTURES=256` to the engine and its own code alike; about 90 bytes of RAM per slot). Upload queue: 64. `f3d_backend_set_vram_banks` selects texture banks (A–D, default A; B holds 4×4 palette indices) and palette banks (E–G, default E): call them before initializing a sub-screen console (use Bank H for the console). Supports 4/16/256-colour and 4×4 compressed (`format 5`) textures via `.f3dt` (`f3d_backend_load_texture`) or raw pointers (`f3d_backend_load_texture_raw`), `.f3dt` flags (`TEX_REPEAT_S`, `TEX_REPEAT_T`, `TEX_COLOR0_TRANSPARENT`), ref-counted palette deduplication, `f3d_backend_update_palette` / `f3d_backend_update_palette_shared`, `f3d_backend_free_texture` (1-frame deferred VRAM reclaim), `f3d_backend_clear_textures`, `f3d_backend_free_all_textures` with `f3d_backend_vram_empty` (scene change), `f3d_backend_unload_meshes`, `f3d_backend_bind_texture`, and a scanline-safe (`VCOUNT` 192–205) resumable upload queue (`f3d_backend_queue_texture`, `f3d_backend_queue_texture_raw`, `f3d_backend_service_uploads`, `f3d_backend_texture_ready`, `f3d_backend_tex_stats`) that renders pending slots with a flat placeholder colour.

Load failures say why: `F3D_LOAD_INVALID` (-1), `F3D_LOAD_NO_SLOT`, `F3D_LOAD_NO_VRAM` (also a 4x4 texture without bank B), `F3D_LOAD_NO_PALETTE` and `F3D_LOAD_QUEUE_FULL`. All are negative, so `slot < 0` still means "not loaded". `f3d_tex_stats` has `tex_largest_free` and `pal_largest_free`: free memory can lie in pieces, and the largest block is the biggest texture that still fits. The default banks (A and E) are small for a real place: call `f3d_backend_set_vram_banks` right after init.

## Meshes, materials and culling

A `.f3dm` pack (version 2, layout in `tools/f3d_bake/f3d_bake.py`) holds meshes, parts and materials. A mesh is a list of parts, and each part is one display list drawn with one material: colours, polygon attributes and a texture slot. Equal materials are stored once for the whole pack.

- **Changing colours:** give a material a name in the baker, look up its number with `material_index`, and call `f3d_backend_set_material_color` at run time. Every mesh that uses it changes.
- **Texture slots:** a material names a texture by number. `f3d_backend_load_meshes` takes that number as the slot, so the pack's textures must be loaded first and in order. `f3d_backend_load_meshes_mapped(..., slot_of, count)` looks each number up in a table instead, so textures can be loaded in any order, next to others; `f3d_backend_material_texture` tells which slot a material uses.
- **Meshes built at run time:** load a pack with placeholder meshes and room in its display lists, then between frames write lists into `f3d_backend_mesh_lists`, point parts at them with `f3d_backend_set_part` (checks the range and flushes the cache for the DMA) and give meshes new parts and bounding spheres with `f3d_backend_set_mesh`. This replaces writing into the loaded pack's tables directly, which depends on the file format. Nothing changes when drawing.
- **Changing scenes:** stop drawing, `f3d_backend_unload_meshes`, `f3d_backend_free_all_textures`, then draw frames until `f3d_backend_vram_empty` (at most three), reset the arenas that held the pack and load the next. `f3d_backend_clear_textures` reclaims video memory at once, also what the picture on screen still reads: use it only while nothing is shown.
- **Culling:** each mesh has a baked bounding sphere. `f3d_backend_draw_mesh` (and `f3d_backend_draw_mesh_depth`) skips meshes that are fully outside the view. `f3d_backend_stats` counts them in `culled`. Model matrices may rotate, scale and move, but not shear.

## Optional features (off by default)

Added for the Gran Turismo 2 port, which had built them around the engine. Off, they leave the picture and the speed unchanged (bench before and after within 2 %, the normal draw path compiles to the same instructions).

- **See-through drawing:** `f3d_render_config.blend = true` sets the blend bit in `DISP3DCNT`, so polygons with alpha 1 to 30 mix with what is behind them. Off, they are drawn solid. `f3d_backend_configure` writes the bit without touching the two error flags, and `f3d_backend_set_fog` keeps it. Games that set `GL_BLEND` themselves after `configure` keep working.
- **Depth nudge per mesh:** `f3d_backend_draw_mesh_depth(mesh, model, scale)` scales the mesh around the camera, after the view. The picture stays the same and only the depth changes, which settles flicker between surfaces that lie on each other. With the W buffer, `FX_ONE - FX_ONE / 64` brings a layer 1/64 of its distance nearer and `FX_ONE + FX_ONE / 32` moves it 1/32 farther. GT2 uses 1/64 per road paint layer (1/512 for a car's own layers), 1/32 farther for objects and 1/16 nearer for shadows and cars. The bounding sphere is tested after the same scale, and lighting does not change (normals use the unscaled matrices). The hardware multiplies the view, with only its translation scaled, by the scaled model, so only the model's entries are rounded: scaling the whole view would round its rotation anew for each scale, an error that grows with distance (1.6 cm between two layers at 50 m in GT2). `scale == FX_ONE` is a plain `draw_mesh`.
- **Nearly full check:** `f3d_backend_near_limits(max_polys, max_verts)` says whether the last frame that ended kept more than that many polygons or vertices (`F3D_NEAR_YES` / `F3D_NEAR_NO`), so a game can draw less before the hardware drops parts. It answers `F3D_NEAR_UNKNOWN` with `skip_hw_counts`, which leaves the counts at 0. Choose the thresholds yourself: a DS stops at about 1,700 quad-strip polygons or 1,536 separate quads. Ask with a higher and a lower pair for a margin that does not flicker. GT2 shortens its road above 1,750 polygons or 5,400 vertices and lengthens it below 1,600 and 4,900.

## Notes from the Gran Turismo 2 port

- When polygon memory is full, the DS drops what was sent last. Draw the most important things first.
- The DS cannot add or subtract colours. Use see-through white for glow and smoke, and see-through black for shadows.
- Overlapping see-through polygons only add up if they have different polygon IDs. Alpha 0 means wireframe, not invisible.
- Real DS Lite against melonDS with its cache model (`MELONDS_CACHE_MODEL=1`), same GT2 replay ROM: 15.3 against 14.0 ms per step on average, 18.7 against 17.2 at worst, so the DS is about 9 % slower.

## Good to know when making meshes

Learned in the Daggerfall port. None of these needs an engine change.

- **Handedness:** the engine is right-handed: x to the right, y up, the camera looks down -z. Data from a left-handed source (Daggerfall Unity's `(x, -y, z)`, for example) comes out mirrored, and a mirrored world can look right for weeks. Check a new converter with something that is not symmetric: writing, the direction of textures, a known map.
- **Front or back of a quad:** the DS decides it from the quad's first three corners. A bent quad (a ground quad over a ridge) can be dropped whole and leave a hole in one-sided geometry. Keep quads flat, split bent ones into triangles, or draw that geometry from both sides (`POLY_BACK` as well), which costs little. Seen in melonDS, not yet confirmed on a DS.
- **Cracks between meshes:** two meshes that share an edge can leave gaps of single pixels, because each is transformed by its own matrix. Let the edge vertices reach a few millimetres past the shared edge, along the slope of their own quad: reaching out level opens a slit of its own on a slope.
- **A sky without polygons:** clear with alpha 0 (`clear_transparent`) and change the 2D backdrop colour (`BG_PALETTE[0]`) per line in an HBlank handler: a graded sky that costs no polygons.

## Limits measured on a real DS

melonDS is more generous than the hardware. Stay inside these, even if a scene looks right in the emulator:

- At most 1,700 polygons per frame when drawn as quad strips, 1,536 as separate quads, 2,047 as triangles
- Fewer than 9 full-screen layers of overdraw
- Hot maths in ITCM, and no cache misses while DMA feeds the geometry engine

The measurements are in [bench/RESULTS.md](bench/RESULTS.md).

### What going over a limit looks like

| | Dropped polygons | Unfinished lines |
|---|---|---|
| Cause | The frame's polygon or vertex memory is full (2,048 polygons, 6,144 vertices) | Too many polygons overlap on the same screen lines. The DS draws each line just before it is shown, with only a small buffer of finished lines |
| On screen | Parts of models are missing, usually whatever was drawn last | Glitchy horizontal strips |
| Flag in `DISP3DCNT` (`0x04000060`) | Bit 13 | Bit 12 |
| In melonDS | Drops polygons and sets the flag, but allows 2,048 quad-strip polygons where a DS stops at about 1,700 | Never happens |

Both flags stay set until a 1 is written to them. To check a frame, read the register and write the same value back, as `gx_errors()` in [bench/main.c](bench/main.c) does. The line check only means something on a real DS.

`f3d_backend_errors()` reads and clears both flags each frame, counting frames with dropped polygons and late lines. The benchmark app displays them as `poly full` and `line late` in the HUD and reports them in telemetry v2 (`polys_dropped`, `lines_late`).

## Controls

D-pad or a touch drag orbits the camera.

## Smoke test

Runs on the shared bench emulator from [melonds-ipc](https://github.com/arnovandash/melonds-ipc). Start it only through the Frietje3D shim, which gives every run its own copy of the `frietje3d` SD card, settings and socket; never start `melonDS.app` directly.

```
python3 tests/verify_ipc.py --launch ~/work/nintendo_ds/melonds-ipc/shims/frietje3d --socket /tmp/f3d_verify_$$.sock
```

It resets, pauses, steps 60 frames, saves `build/verify/baseline.png`, holds a D-pad button for 30 frames, saves `moved.png`, then checks that the top screen changed, that the telemetry block in main RAM (`f3d_telemetry`) advanced exactly as the 30 Hz timestep predicts, that the ARM9 registers are sane and that a touch drag turns the camera. Exit status: 0 pass, 1 a check failed, 2 could not run.

Structured log lines (`F3D|boot|...`, `F3D|frame|...`) go to the debug character port `0x04FFFA1C`, which melonDS prints on stdout.
