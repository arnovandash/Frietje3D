# Real DS results

Measured on 2026-12-16 with engine commit `5d0ef98`, on three Nintendo DS consoles in DS mode, from an R4 SDHC Dual-Core flashcard (DLDI driver "Acekard AK2"). Raw files are in [`results/`](results/).

| File | Run |
|---|---|
| `bench_01.txt` | Console 1, no memory pak |
| `bench_02.txt` | Console 1, 8 MB memory pak |
| `bench_03.txt` | Console 2, 8 MB memory pak |
| `bench_04.txt` | Console 3, 8 MB memory pak |
| `bench_05.txt` | Console 1, 8 MB memory pak — optimisation pass 1 (`opt2`) |
| `bench_06.txt` | Console 1, 8 MB memory pak — texture manager & 4×4 hardware test (`tex1`) |
| `bench_07.txt` | Console 1, 8 MB memory pak — palette deduplication hardware test (`tex2`) |
| `melonds.txt` | Emulator baseline |

Apart from the SD card lines, the four console runs agree closely, so one console is enough for future runs.

## What it means for the engine

| Question | Real DS | melonDS | Rule |
|---|---|---|---|
| CPU speed left while DMA feeds the geometry engine | 64 % (engine maths), 53 % (TCM only), 38 % (cached data), 4 % (cache misses) | 0 to 2 % | Overlap work with DMA. Keep it in ITCM and avoid cache misses |
| Whole-frame gain from that overlap | 7 % | 3 % | Real, but small. The geometry engine is the limit in these scenes |
| Sending a 96 KB display list | DMA 1.49 ms, CPU 6.99 ms | 1.48 / 5.73 ms | Always DMA |
| One object's rotation maths | ITCM 26 us warm, 32 us cold. ARM in main RAM 26 us warm, 48 us cold. Thumb 35 / 55 us | No difference between warm and cold | ITCM pays off when the cache is cold. Use ARM, not Thumb, for hot maths |
| Culling one object | Sphere test 7.8 us, hardware box test 11.7 us | 6.8 / 12.8 us | Keep the sphere test |
| Copy main RAM to VRAM | DMA 42 MB/s, CPU 22 MB/s | 42 / 37 MB/s | DMA |
| Copy main RAM to main RAM | CPU 20 MB/s, DMA 7.4 MB/s | 71 / 7.4 MB/s | CPU |
| 64-bit divide | Hardware unit 1.9 us, compiler 9.4 us (20.7 us cold) | 1.8 / 7.9 us | Hardware unit |
| 32-bit divide | Hardware 1.4 us, compiler 1.5 us (8.0 us cold) | 1.3 / 1.7 us | Hardware unit, mainly for the cold case |

## Optimisation pass 1 (`opt2`, 2026-12-16)

Compared `bench_05.txt` (`opt2`) against `bench_02.txt` (`5d0ef98-dirty`) on Console 1:

| Metric | Before (`bench_02`) | After (`bench_05`) | Change |
|---|---:|---:|---|
| `pose.itcm.warm` | 26.11 us | 10.65 us | 2.45× faster |
| `pose.itcm.coldI` | 32.04 us | 10.65 us | 3.01× faster (matches warm) |
| `pose.itcm.coldID` | 35.23 us | 13.87 us | 2.54× faster |
| `cull.itcm.warm` | 8.17 us | 7.39 us | -10 % |
| `box.sphere` | 7.75 us | 7.24 us | -7 % |
| `length.itcm.warm` | 3.96 us | 2.80 us | -29 % |
| `small.wait` (48 small objects) | 2618.91 us | 1609.32 us | -39 % |
| `small.overlap` (48 small objects) | 2389.37 us | 1357.69 us | -43 % |
| `small.culled` (48 culled) | 1729.90 us | 847.36 us | -51 % |
| `medium.culled` | 646.00 us | 340.60 us | -47 % |
| `large.culled` | 308.67 us | 188.49 us | -39 % |
| `medium.overlap` / `large.overlap` | 1516.56 / 1383.54 us | 1485.45 / 1354.41 us | -2 % (GX-bound, not CPU-bound) |

All scenes reported `errors: none` and all clipped-colour checks passed (`ok`).

In `bench_06.txt` (`tex1`) and `bench_07.txt` (`tex2`), all texture/VRAM hardware checks passed on Console 1 (`tex.placeholder`, `tex.window`, `tex.queue` over 7 VBlanks, `tex.4x4.draw`, `tex.multibank` spill > 128 KB, `tex.pal.dedup`, and `tex.free`), with zero frame-time regression (`small.overlap` 1335.27 us).

## Hardware limits

| Limit | Real DS | melonDS |
|---|---|---|
| Triangles, triangle strips | 2,047 polygons | 2,048 |
| Separate quads | 1,536 (6,144 vertex limit) | 1,536 |
| **Quad strips** | **1,706** (3,626 vertices) | 2,048 |

The 1,706 quad-strip ceiling is explained by the 40 KB (40,960 B) polygon list: 20 B per triangle, 24 B per quad, +4 B per clipped polygon (`40,960 / 24 = 1,706`).
| **Full-screen layers before a line is late** | **9 are safe, 10 fail**. The line buffer first runs low at 9 | No limit up to 40 |

- The layer limit is the same for flat, textured and blended polygons.
- A scene that fits in melonDS can still lose polygons or lines on a DS. Budget at most 1,700 quad-strip polygons and fewer than 9 layers of overdraw.
- The clipped-colour bug did not appear: every tested colour stayed correct at the screen edge and at the near plane. The (31, 30, 30) white workaround is not needed for these cases.

## Memory pak and SD card

| | Real DS |
|---|---|
| Memory pak, read / write | 10.2 / 8.1 MB/s (main RAM reads at 42.8 MB/s) |
| Memory pak by DMA, to main RAM / VRAM | 9.5 / 9.6 MB/s |
| SD, sequential read | 1.1 to 2.1 MB/s |
| SD, write | 0.4 MB/s |
| SD, random 4 KB read | 3.0 ms mean, 3.4 ms worst |
| SD, random 16 KB read | 8.9 ms mean, 9.2 ms worst |
| SD, random 4 KB with a lookup table | 2.8 ms mean |

- Use the memory pak as an asset cache. It is about 5 times faster than this card, and 4 times slower than main RAM.
- A 4 KB read takes about a fifth of a 60 Hz frame, so load ahead and in small pieces.
- Run 1 read the card more slowly in large blocks (1.1 against 2.1 MB/s). The cause is unknown.
- Only one cart and one 4 GB card, formatted with 4 KB clusters, were tested.

## A whole game

A timing build of [Elite: The New Kind](https://github.com/arnovandash/elite-newkind-ds) v0.2.0 ran on one of the consoles. In flight with 1 to 3 objects it used about 6 ms of each 67 ms game step for logic, panels and four 3D frames. No unfinished lines were recorded. A busy fight has not been measured on a DS.

## Not measured

- The DSi, and other flashcards
- Textured scenes limited by texture memory bandwidth, apart from the fill test
- Colours other than the five in the `col.*` tests
