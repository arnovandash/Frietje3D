# Frietje3D

A small 3D engine for the Nintendo DS, written in C11 on BlocksDS. This is Milestone 1: the core, the DS hardware backend, an offline asset baker and a benchmark ROM with an automated smoke test.

## Layout

| Path | What |
|---|---|
| `src/core/` | SDK-free core: `fx32` 20.12 fixed point, sine LUT (DTCM), orbit camera, arena allocator, telemetry block |
| `src/backend/f3d_backend.h` | Backend interface, bound at compile time (`F3D_TARGET_NDS`), no vtables |
| `src/backend/nds_gx/` | DS geometry engine backend: pipeline init, texture upload, display lists sent by DMA 3 to the GXFIFO |
| `src/app/main.c` | Benchmark: grid and rotating lit cube on top, telemetry HUD on the bottom, fixed 30 Hz tick |
| `tools/f3d_bake/f3d_bake.py` | Bakes `bench.f3dm` (GX display lists), `checker.f3dt` (texture and palette) and the sine table |
| `tests/test_core.c` | Host test for the core |
| `tests/verify_ipc.py` | Smoke test through the melonDS agent IPC |

## Build

```
make            # needs BlocksDS (BLOCKSDS, WONDERFUL_TOOLCHAIN), names any missing path
make docker     # bakes on the host, compiles in skylyrac/blocksds:slim-latest
make host-test  # core tests with the host compiler
```

The result is `frietje3d.nds`. The core is compiled as strict `-std=c11`. The backend and app use `-std=gnu11`, because the libnds headers need GNU extensions.

## Controls

D-pad or a touch drag orbits the camera.

## Smoke test

Needs a melonDS build with the [melonds-ipc](https://github.com/arnovandash/melonds-ipc) patch and the software renderer.

```
python3 tests/verify_ipc.py                      # against a running melonDS with the ROM loaded
python3 tests/verify_ipc.py --launch /path/to/melonDS
```

It resets, pauses, steps 60 frames, saves `build/verify/baseline.png`, holds a D-pad button for 30 frames, saves `moved.png`, then checks that the top screen changed, that the telemetry block in main RAM (`f3d_telemetry`) advanced exactly as the 30 Hz timestep predicts, that the ARM9 registers are sane and that a touch drag turns the camera. Exit status: 0 pass, 1 a check failed, 2 could not run.

Structured log lines (`F3D|boot|...`, `F3D|frame|...`) go to the debug character port `0x04FFFA1C`, which melonDS prints on stdout.
