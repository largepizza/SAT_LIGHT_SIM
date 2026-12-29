# storm_bench
Judges the SHAPE and EVOLUTION of a thunderstorm without the app: reads a storm volume over time, renders its life as one contact sheet
(from the ground, from 10 km, from orbit), measures it, and makes films. CPU only, six threads at below-normal priority, no dependencies beyond a C++20 compiler
with AVX2 (Python with Pillow for the sheets, ffmpeg for films).

```bash
cmake -B build -S . && cmake --build build --config Release
python bench.py all  <storm> --refs <folder of photographs>     # sheet.png, numbers.txt, metrics.json in <storm>_bench
python bench.py film <storm> --view g                           # film_g.mp4 (g ground, a 10 km, o orbit)
python bench.py compare DIR DIR --out x.png                     # several sheets one under the other
build/Release/storm_bench gen blob|today|thermals|hybrid --out <storm> [...]
```
A sheet of 10 times takes under a minute for 17 M cells on a free machine; compilers running at normal priority starve it (several minutes).

**Storm format**: a folder with `storm.json` {name, source, nx, ny, nz, dx_m, dz_m, nt, dt_s, t0_s, ground_z_m, fields} and one raw little-endian
float16 file per field and frame, `qc_0000.f16`, x fastest, then y, then z. qc cloud water, qi ice, qr rain in kg/m3; u v w in m/s (optional). Display extinction: 150 qc + 41 qi +
1.5 qr per metre. x points downwind (the anvil's way).

**Light** (render.cpp): optical depth to the Sun by a sweep through the grid, single scattering with two lobes + a diffusion-like multiple-scattering term
(1 + k tau)^-0.9, skylight and ground light through nine more sweeps at half resolution. It shows lobes, bases and shadows believably; it is not the app's light.

**Numbers** (metrics.cpp, `summarise` in bench.py; bands in bands.json, from the wave's storms/refs/NUMBERS.md): heights, widths, widening with height, anvil radius and
speed, outline dimension by box counting (side and top), relief spectrum of the visible side (rms depth in octaves of 0.4-12.8 km) and its slope, the texture's vertical
speed by patch correlation of successive depth maps (needs frames <= 240 s apart; must not be positive in decay), cloud that appears out of reach of every earlier
cloud, and jumps of top and mass between frames.

**Generators**: `today` = the app's 2026-12 model in the user's settings (the shape functions of cv2StormGeom and the lifecycle of Weather.cpp; the cumulus round it is approximated);
`thermals` = the formula candidate; `hybrid` = a coarse simulation with procedural detail carried by its motion (`--noise mix --lobe 1000 --amp 0.7
--period 240 --calm 0.2 --patch 0.8` is the recommended recipe; `--crop`, `--ztop`, `--up`, `--from --to --step` keep it small); `keyed` = a storm rebuilt from every K-th frame
(`--every K --mode margin|motion|fade|motionfade`).

**Comparing two storms**: `storm_bench diff A B [--every K]` prints mask overlap, outline and side-view error (cloud under 2e-3 per metre is ignored, so rain and haze swamp the last two
in old storms). `python unpack_slib.py storms.slib <out> --source <storm>` plays a baked library back into this format and compares it with its simulation; copy the library
first if someone may be baking, it is re-read for every key.

**More**: `film` also writes `slit_<v>.png` (one picture column over time: rising lobes are slanted lines, sliding noise is level bands) and `strip_<v>.png`; `numbers` ends with the
tests of NUMBERS.md section 12. `STORM_BENCH_EXE` picks the exe. `render --extent cx,cy,half,top` (metres from the volume's corner) fixes the camera, needed whenever two storms are compared.
