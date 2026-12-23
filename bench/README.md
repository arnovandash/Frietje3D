# Hardware benchmark

One ROM that measures, on a real DS, what an emulator cannot: melonDS does not model the CPU caches, and it never reports unfinished lines. It uses the engine's own code, so it can be run again after an engine change.

## Run it on a DS

1. Build `frietje3d-bench.nds` with `make docker-bench` (or `make bench` with BlocksDS installed).
2. Copy it to the SD card and start it. The touch screen names the test that is running. The whole run takes well under a minute in melonDS; a slow card takes longer.
3. The results appear on the touch screen, Left and Right turn the pages. They are also in `/f3d_bench/bench_01.txt` on the card (the number goes up each run).

The file is written after every test. If the ROM hangs, the last line on the screen names the test it hung in. If the screen says `NOT SAVED`, photograph all pages.

It writes only to `/f3d_bench` on the card, where it makes a 1 MB file and deletes it again. It overwrites the contents of a Slot-2 memory pak, not of a GBA cartridge.

Results from three real consoles, and what they mean for the engine, are in [RESULTS.md](RESULTS.md).

## Compare

```
python3 bench/run_melonds.py ~/work/nintendo_ds/melonds-ipc/shims/frietje3d    # writes build/bench_melonds.txt
python3 bench/compare.py bench/results/melonds.txt bench_01.txt
```

The shim runs the emulator on its own copy of the `frietje3d` SD card and copies nothing back unless asked. To keep the card log as well: `NDS_EMU_COLLECT="f3d_bench/*.txt" NDS_EMU_OUT=DIR`. With `MELONDS_CACHE_MODEL=1` the emulator charges cache misses, within about 15 % of a DS Lite (see Atlas `Labs/NDS/test-bench.md`).

`results/melonds.txt` is the plain melonDS run of the `bench_08` ROM (2026-12-23, through the shim).

## Results

| Lines | Meaning |
|---|---|
| `pose.*`, `cull.*`, `portal.*` | One object's rotation maths, its bounding-sphere test, and a prototype of live portal clipping. `itcm` is the engine's code in fast RAM, `arm` and `thumb` the same code in main RAM |
| `*.warm`, `*.coldI`, `*.coldID` | Caches filled, code cache emptied first, both caches emptied first |
| `div*`, `sqrt*`, `length*` | Divides and roots: `hw` is the DS's own unit, `sw` the compiler's routine |
| `rd.*`, `cp.*` | Memory speed. `burst` reads blocks, `word` is one word from each new cache line, `cp.X.Y` copies from main RAM to X with method Y |
| `feed.*` | A 96 KB display list sent by the CPU and by DMA, until it is sent and until the geometry engine is done (`idle`) |
| `lap.*` | CPU speed left while DMA feeds the geometry engine, in % of normal: `tcm` uses no cache or main RAM, `cached` data in the cache, `miss` a new cache line each time, `engine` the engine's maths, `ramcode` Thumb code in main RAM. `*.feed` is how long the list took meanwhile |
| `small`, `medium`, `large` | Whole frames: 48, 16 and 6 spheres of 24, 96 and 240 polygons. `wait` waits for each DMA as the engine used to, `overlap` is the engine as it is, `culled` the same objects behind the camera |
| `box.*` | Cost per object of the hardware box test and of the engine's sphere test |
| `lim.*` | Most polygons in a frame without a drop, per primitive, and the polygons and vertices the hardware then holds (`hwp`, `hwv`). `quadclip` quads all cross the screen edge |
| `fill.*` | Full-screen layers until a line is not finished in time (`fail`), until the line buffer first runs low (`tight`), and the lines in hand with 4 layers (46 is full) |
| `col.*` | Flat polygons inside the screen, across its left edge and through the near plane. `ok`, or the part of the pixels with a wrong colour and that colour. `white-` is (31, 30, 30), the workaround |
| `sd.*` | Card speed: sequential, random 4 and 16 KB reads (mean, 95th percentile, worst), and with a lookup table for the file (`fast`) |
| `slot2.*` | Memory expansion pak |
