# Tools

Everything in `tools/` besides the harness drivers: the offline C++ tools, the scripts that bake assets and
generate satellite, rocket, pad and station models, the photo-mode library tools and their reference readers,
the consistency checkers, the analysis scripts and the video toolkit. The harness and its image, motion, audio and benchmark tools are on [Automation harness](harness.md).

Python tools that need third-party packages use one of two virtual environments: `tools/harness/.venv`
(Pillow, numpy, soundfile, scipy; `tools/harness/requirements.txt`) and `tools/perf_analysis/.venv` (pandas,
matplotlib; `tools/perf_analysis/requirements.txt`). Scripts without dependencies run with any Python 3. The
photo-mode checks keep two more under the gitignored `build/`: `build/photo_venv` (astropy, numpy) and
`build/dso_venv` (numpy, scipy, Pillow); the install lines are at the top of the scripts that need them.

## C++ tools

Standalone C++ tools are excluded from the default build (`EXCLUDE_FROM_ALL`); build them by name.

### SatModelTool

```bash
cmake --build build --target SatModelTool
build/Debug/SatModelTool.exe data/satellite_models/hubble.json [--out <dir>] [--budget <lobes>]
```

The satellite model workbench. It compiles the app's own `SatModel`, `SatPhotometry`, `SatBenchmark`,
`SatBench` and `SatTrace` sources with no Vulkan and no window, so it runs exactly the pipeline the app runs at
startup: load, tessellate, bake facet lobes, check them against a brute-force per-triangle evaluation, and write
rest and sunlit OBJ poses. It prints each model's lobe table and its provenance summary (every part's source
status, and any unexplained part).

| Mode | What it does |
|---|---|
| `<model.json> ...` | bake, validate, export OBJ, print the lobe table and provenance |
| `--selftest <N>` | the photometric evaluator's checks: known-value geometry (Sun declination at a solstice and equinox, orbit radius and velocity), earthshine, atmospheric extinction against a brute-force integral, then per model N posed configurations comparing the lobe path with brute force, occlusion against a ray-cast reference, the packed GPU form of occlusion, and trace and export round trips |
| `--shadow-study <N>` | how much self-shadowing dims the model: over N random lit configurations, the median, p90, p99 and maximum dimming in magnitudes and the share dimmed by more than 0.1 and 0.5 mag |
| `--benchmark <file.json>` | check a benchmark file's transcription: its observations must reproduce the statistics the paper printed |
| `--run-benchmark <file.json> [--samples N] [--seed S] [--sensitivity] [--report-dir D] [--no-occlusion]` | SatBench: simulate the paper's observing campaign with the benchmark's model and compare |
| `--set [<model>/]<material>.<field>=<value>` | override a material after loading (echoed into reports) |
| `--summarize-samples <csv>` | statistics of a samples CSV (a SatBench run's, or the app's bulk export); checks a run's own statistics are reproduced |
| `--replay-trace <csv> [--models-dir D]` | re-evaluate an exported magnitude trace from the inputs in its header and check every row matches |
| `--sweep-trace <csv> [--sweep-step 0.01] [--sweep-above -5]` | re-evaluate an exported trace every `--sweep-step` seconds over its span and fail when the trace's peak is more than 0.3 mag fainter than the sweep's (a flare the trace's rows stepped over); lists the intervals brighter than `--sweep-above`. Repeatable. The harness's `trace sweep=` does the same on the live selection ([Automation harness](harness.md#satellites-and-selection)) |
| `--pass <spec.json> [--pass-out <out.json>]` | evaluate a satellite along a given track of states (for example a TLE propagated with SGP4) sample by sample, with occlusion and extinction; how real passes are replayed against observations (repeatable without `--pass-out`); each sample also carries `array_power`, the Sun-tracking array's output as a share of Sun-facing (`satArrayPowerFrac()`) |
| `--dump-json <out.json>` | the model's triangles, its lobes at several budget levels, lobe-against-brute-force validation samples and brightness spheres, for visualisation; `MODEL` in the path is replaced by the model id |
| `--flare-tilt <deg>` | the flare-mitigation tilt the attitude law applies |

The `accuracy-gate` build target runs `--selftest`, `--benchmark` and `--run-benchmark` over every model and
benchmark file; CI runs it on every pull request. See [SatBench and the accuracy gate](../accuracy/satbench.md)
and [Model provenance](../accuracy/provenance.md). The full ISS self-test and the whole gate are slow; for a
change no benchmark depends on, they need not be run locally.

Related scripts: `tools/benchmarks/plot_benchrun.py <report.json>` plots a SatBench report (simulated against
observed magnitude histograms, magnitude against phase angle); `tools/benchmarks/scan_overrides.py` runs the
benchmarks under several `--set` override sets and tabulates the results.

### SoundTool

```bash
cmake --build build --target SoundTool
build/Debug/SoundTool.exe --analyze assets/sound/music/gravity_wave.mp3 [--out <dir>]
build/Debug/SoundTool.exe --render pad --out pad.wav --seconds 12 voices=0/0,1/2,6/8,9/0
```

The ambience workbench, with no window, Vulkan or audio device. `--analyze` runs the soundtrack analysis (key,
tuning curve, pitch set, chords) and writes the same JSON the app caches. `--render` renders one synth voice to
a 16-bit stereo WAV with constant, ramped or keyframed parameters. See [Ambience](../sound/ambience.md#soundtool)
and [Music and tonality](../sound/music.md#soundtrack-analysis).

### UploadStress

```bash
cmake --build build --config Release --target UploadStress
build/Release/UploadStress.exe [--set dem|launch] [--device cycle|once] [--gap S] [--minutes M] [--decode-only]
```

A standalone stress test of the app's texture upload path: the launch textures decoded once with the same
`stb_image` calls, then uploaded in a loop exactly as the app does (staging buffer, image with a full mip chain,
copy and mipmap blits in one command buffer, submit and wait), by default with a fresh Vulkan instance and
device per cycle. Each step appends an fsynced line to a log, so an interrupted run names the cycle and step it
reached. Run it from the repository root.

### BoltTool

```bash
cmake --build build --config Release --target BoltTool
build/Release/BoltTool.exe stats [n=200]
build/Release/BoltTool.exe dump kind=cg|ic|spider|sprite seed=7 [tendrils=1.23] [fit=<relief m>]
```

Runs the lightning channel generator (`src/simulations/LightningBolt.cpp`) without the app. `stats` reports
branch counts, vertex counts, straightness and determinism across each flash kind; `dump` writes one channel's
pieces as JSON to stdout (`fit=` exercises terrain fitting against synthetic relief and reports minimum
clearance). `tools/bolt_tool/sheet.py` renders dumps into a contact sheet. See
[Weather: lightning](../rendering/clouds/weather.md#lightning).

### TexBakeTool

```bash
cmake --build build --config Release --target TexBakeTool
build/Release/TexBakeTool.exe [--force] [--assets assets/textures]
```

Multithreaded offline BC7/BC4 texture baker (`bc7enc_rdo`, `src/BcTexFormat.h`). Converts seven static textures
(`8k_earth_daymap`, `8k_earth_nightmap`, `8k_earth_clouds`, `city_day_detail`, `city_night_detail`,
`terrain_materials`, `planet_maps`) into pre-mipped `.bc7` and `.bc4` (`.slbc`) files with optional embedded CPU
downsampled previews. Lossless data maps (`earth_elevation`, `earth_water_*`, `moon_maps`, `milky_way`) stay
uncompressed. See [Code architecture](architecture.md#memory-textures-and-lazy-resources).

### The photo-mode library tools

`src/photo/` is the CPU half of photo mode, with no Vulkan in it
([Code architecture](architecture.md#photo-mode)). Four tools run it without the app, each built by name
(`cmake --build build --config Release --target <Tool>`) and each paired with a Python script that checks it from
the outside against an independent reference:

| Tool | Runs | Modes | Outside check |
|---|---|---|---|
| `PhotoTool` | the sensor library: the FITS writer, the gnomonic WCS, the sensor's noise model, stacking ([Photo mode: the physical model](../simulation/photo-mode.md)) | `selftest`; `demo <folder>` (example FITS files, a truth sidecar and a manifest of what each file must hold); `bench` (timings at real frame sizes) | `tools/photo/check_photo_tool.py` runs the self-test, runs `demo` twice (the two must be byte-identical) and opens the files in astropy (`build/photo_venv`) |
| `PsfTool` | the pupil point-spread function, `photo::buildPsf()` ([Telescope PSF](../rendering/telescope-psf.md)) | `selftest`; `render out=<prefix> [key=value ...]` (a log-stretched PNG, raw float32 and JSON of one PSF) | `tools/photo/psf_reference.py [--tool <PsfTool.exe>]` recomputes the PSF in numpy (its own pupil mask, FFT and seeing convolution) and against the Bessel closed form of an obstructed aperture |
| `SkyTool` | the deep star tiles, the faint-star fill and the deep-sky object models ([Deep star catalogue](../rendering/deep-star-catalogue.md)) | `selftest <deep-dir> [dso_catalog.json]`, `time`, `cone`, `fill`, `field` (every star of a rectangle to a limit at an epoch), `dso-render`, `dso-stars`, `dso-list` | `tools/photo/check_sky_libs.py --deep <deep-dir> [--only tiles,fill,borders,dso]` against the Python reference readers: the same stars exactly, the object images within tolerance, and the fill's density across tile borders against Poisson |
| `NebulaTool` | the emission-nebula layer loader ([Nebula layers](../rendering/nebula-layers.md)) | `list <folder>`, `render-one`, `composite`, `time` | `tools/photo/check_nebula_loader.py` compares its dumps pixel by pixel with `tools/photo/nebula_layers.py` (`build/dso_venv`) |

`<deep-dir>` is a folder holding `star_tiles_g12.bin` and `star_counts.bin`: `assets/stars/deep`, or the builder's
`build/star_cache/deep`. The Python references (`tools/photo/star_tiles.py`, `star_fill.py`, `healpix.py`,
`dso_render.py`, `nebula_layers.py`) are the definition each C++ reader is held to;
`tools/photo/STAR_TILES_FORMAT.md` specifies the two star files.

## Asset bakers

Generated assets are produced by scripts and committed. Edit the script's declarations, not the output, and
rebuild afterwards so the runtime-file sync copies the result next to the executable.

| Script | Builds | From | Notes |
|---|---|---|---|
| `tools/make_icons.py [name ...]` | `assets/icons/ui/pixel--<name>.png` | shape lists in the script | no dependencies; prints 48 px and 16 px previews ([UI](ui.md#icons)) |
| `tools/make_ambience.py [name ...] [--audition]` | the ambience FLAC loops and one-shots, `CREDITS.txt` | CC0 Freesound recordings declared in the script, cached in `build/ambience_cache/` | numpy, soundfile ([Ambience](../sound/ambience.md#samples)) |
| `tools/make_raw_textures.py` | `earth_elevation_0.r8`, `earth_elevation_1.r8`, `8k_earth_specular_map.r8` | the source PNGs | byte-exact raw single-channel maps the app reads without PNG decoding ([Building](building.md#raw-textures)) |
| `tools/make_water_map.py` | `earth_water_sdf.r8` (signed distance to the shore), `earth_water_level.r8` (the level of the nearest water body) | the water mask, the DEM, Natural Earth 10 m land and lakes | scipy; re-run after editing the mask or the DEM ([Terrain](../rendering/terrain.md)) |
| `tools/make_city_roads.py` | `assets/textures/city_roads.bin` | Natural Earth 10 m roads, cached in `build/city_cache/` | a lat/lon cell list of road segments for the procedural city lights ([Cities](../rendering/cities.md)) |
| `tools/make_terrain_materials.py [--size 1024]` | `assets/textures/terrain_materials.rgba8` | CC0 ambientCG texture sets, cached in `build/terrain_material_cache/` | two layers per material: albedo ratio and height; normal, roughness and occlusion |
| `tools/make_cloud_morph.py [--size 1024] [--preview out.png]` | `assets/textures/cloud_morph.rgba8` | four public-domain MODIS scenes (NASA GIBS), one per channel | the cloud morphology texture ([The cloud field](../rendering/clouds/field.md)); `make_cloud_morph_procedural.py` is a procedural alternative |
| `tools/parse_bsc.py` | C++ initialisers for `src/simulations/star_catalog.h` | the Yale Bright Star Catalogue (BSC5) from CDS | stars to the script's magnitude limit, brightest first, with B-V colour; the compiled-in fallback when `star_catalog.bin` is missing |
| `tools/make_star_catalog.py` | `assets/stars/star_catalog.bin` (`SLSC`, 61 816 stars, 48-byte records) | the HYG database v4.1 (CC BY-SA 4.0), cached in `build/star_cache/` | the eye view's star catalogue, brightest first, with proper names. It adds pmra x 8.75 yr x (1 / cos dec - 1) to HYG's right ascensions, which HYG leaves short for fast stars away from the equator, so the positions are true J2000 (Epsilon Indi within 0.03 arcsec of Gaia DR3) |
| `tools/make_deep_star_catalog.py [--limit 12] [--counts] [--region ...]` | `star_tiles_g12.bin` (`SLST`: 3 088 011 stars in 49 152 HEALPix level-6 tiles, 16 bytes each, 50.8 MB) and, with `--counts`, `star_counts.bin` (`SLSN`: Gaia's source count and colour per tile per half magnitude, G 8 to 21, 7.7 MB), written to `build/star_cache/deep/` and shipped in `assets/stars/deep/` | Gaia DR3 through the ESA archive's TAP service (`tools/photo/gaia_tap.py`: many small `source_id`-range queries under the anonymous limits), merged with HYG at the bright end | photo mode's star catalogue. `tools/photo/check_star_tiles.py` runs its acceptance checks (a cone query against brute force, quantisation, named stars, fill determinism). The count table has the globular clusters' own stars taken out (`--keep-globulars` leaves them in) ([Deep star catalogue](../rendering/deep-star-catalogue.md)) |
| `tools/make_dso_catalog.py` | `data/dso_catalog.json` (3358 objects: galaxies, globular and open clusters, planetary and diffuse nebulae as profile models) | OpenNGC, Harris's globular cluster catalogue and the Dias open-cluster catalogue, cached in `build/dso_cache/` | deep-sky objects as physical emission whose integral is the catalogue magnitude. `tools/photo/dso_check.py` is its gate (10 objects against their magnitudes and surface brightnesses), `tools/photo/dso_render.py` the reference renderer |
| `tools/photo/make_nebula_layer.py [--only <id> ...] [--download-only] [--no-download]` | `assets/dso/nebulae/` (`manifest.json`, one 16-bit logarithmic PNG per object per line with a 4 x 4 binned overview, the all-sky H-alpha underlay) | `data/dso_nebula_layers.json`; the Northern Sky Narrowband Survey, SHASSA and Finkbeiner's H-alpha composite, cached in `build/dso_cache/layers/` | 26 calibrated emission layers in Rayleighs (`build/dso_venv`). `tools/photo/check_nebula_layers.py` is the gate (round trip, WCS against Gaia stars, H-alpha flux against independent values); `nebula_contact_sheet.py` shows what ships ([Nebula layers](../rendering/nebula-layers.md)) |
| `tools/make_milky_way.py [--gaia-level] [--preview out.png]` | `assets/textures/milky_way_glow.r16f` (the panorama's denoised glow), or with `--gaia-level` `assets/textures/milky_way_gaia.bin` (`SLMG`, a 180 x 90 ratio map, 65 KB) | the ESO Milky Way panorama; `assets/stars/deep/star_counts.bin` | the level map is Gaia's starlight over the panorama's glow, both smoothed over 3 degrees and 1 outside the band; the app multiplies the texture by it at load, so the band's brightness from region to region is Gaia's ([Atmosphere and sky](../rendering/atmosphere-and-sky.md)). numpy, Pillow |
| `tools/make_mie_lut.py [--check]` | `assets/textures/cloud_mie.rgba16f` | the Lorenz-Mie series (BHMIE) for water droplets | a phase table for cloud droplets: 2048 angles by 12 effective radii from 4 to 30 um, a gamma size distribution integrated over 400-700 nm against sunlight into linear sRGB, with a second set of rows holding only the optical structure (corona, cloudbow, glory). numpy, Pillow for the preview; `--check` prints the asymmetry parameter and the bow and glory positions ([The cloud march](../rendering/clouds/march.md)) |
| `tools/make_moon_maps.py [--width 2048] [--preview out.png]` | `assets/textures/moon_maps.rgba16f` | the NASA SVS CGI Moon Kit: the LROC WAC colour mosaic and LOLA `ldem_16` elevation, cached in `build/moon_cache/` | an RGBA16F equirectangular mip chain in selenographic longitude and latitude: RGB albedo, A the height in km. numpy, Pillow ([Moon and eclipses](../rendering/moon-and-eclipses.md)) |
| `tools/make_storm_climatology.py --hrmc <nc> --lrdc <nc>` | `assets/textures/storm_climatology.bin` | the NASA LIS/OTD gridded lightning climatology (local copies; the download needs a free Earthdata login) | monthly and diurnal flash density for the storm catalog; without the file the catalog uses its analytic model. numpy, h5py ([Weather](../simulation/weather.md)) |
| `tools/make_pad_coasts.py` | `data/launch_coasts.json` | Natural Earth 10 m land and lakes (the same cache as the water map) | a small signed-distance grid of the coastline around each group of coastal launch sites, with every pad's graded disc forced to land, and each patch's ground colour. Needs numpy and pyshp. Re-run after editing the sites in `data/launches.json` ([Terrain](../rendering/terrain.md)) |
| `tools/make_launch_corridors.py` | `data/launch_corridors.json` | The `RANGES` table in the script (each site and its azimuth limits), GeoNames places and the land mask through `tools/range_safety.py`, and the app's own ascent, entry and descent laws | Starship's launch and landing corridors with their expected-casualty proxy ([Launches](../simulation/launches.md#starship-the-days-manifest)); about a minute; needs numpy. Re-run after moving a site (in `RANGES` too) or changing the ascent |
| `tools/make_kessler_prebake.py [--days 1100] [--exe ...]` | `data/kessler/suns_fury_<hash>.pak` (copied to `<exe dir>/kessler_prebake/`) | the app run through the harness at built-in defaults (`kessler wait days=<N> maxs=0`, `kessler savecache`) | bakes the Sun's Fury event log (1100+ days past the CME, ~31.3M events in ~45 MB using Rice-coded grid hits and pair collisions); ~20-40 min per run. Re-run whenever a change moves the world hash, checked by harness `kessler prebake [require=1]` and `kessler fingerprint` ([The Sun's Fury](../simulation/kessler.md)) |
| `tools/make_cities.py <geonames_dir> data/cities.tsv` | `data/cities.tsv` | GeoNames `cities15000.zip`, `countryInfo.txt` and `admin1CodesASCII.txt` (CC BY 4.0) | 25 680 populated places of at least 20 000 people (1.1 MB) with ASCII-folded country and region names, used by the HUD's Look up field and nearest-place label ([Features](../using/features.md)) |

## Model generators

Most models in `data/satellite_models/` that are not hand-made satellites are written by Python scripts (standard
library only, except where noted). Edit the script, never its JSON output: the next run overwrites it. Each script's
header describes its body frame and where its dimensions come from; each model's `sources` block cites them. Detail
parts are `render_only`, so they cost render triangles but no photometric lobes. After regenerating, rebuild so the
runtime-file sync copies the models next to the executable, and run the model through
[SatModelTool](#satmodeltool) (the accuracy gate loads and validates the rocket, pad and ship models with the
satellites). The model format is on [Satellite models](../modding/satellite-models.md).

| Script | Writes | Notes |
|---|---|---|
| `tools/make_rocket_models.py [--check]` | `rocket_<vehicle>_{stack,booster,upper,upper_bare,upper_empty,fairing}.json`, `rocket_dispenser_<name>.json` | the launch vehicles: bodies and bells as profiles, fins and flaps as fins; the origin at the aft end of the body, where the sim's track point is. It also measures each payload model stowed, derives the stack numbers (pitch, offset, member centre, column radius), checks that a program's stack fits every fairing it flies in (and Starship's payload bay), and writes the dispensers. `--check` fails when `data/launches.json` disagrees with what it derived |
| `tools/make_crew_models.py` | `rocket_capsule_<kind>[_cm\|_chute].json` | crew and cargo spacecraft (in orbit, the descent module, under parachutes); the origin at the docking port's contact point |
| `tools/make_pad_models.py` | `pad_{starship,falcon,generic}.json` | the launch pads' tall parts (towers, mounts, masts, tanks); +Z up, +X the pad's heading, the origin at the pad's centre on its graded ground |
| `tools/make_ship_models.py` | `ship_droneship.json`, `ship_jacklyn.json` | the booster landing ships; the origin at the landing target's centre on the waterline. The deck height it prints must equal the vehicle's `deck_m` in `data/launches.json` |
| `tools/make_station_models.py` | `haven1`, `haven2`, `axiom_station`, `orbital_reef`, `ross`, `bharatiya_station`, `starlab`; render-only `gb_*` detail appended to the hand-made `iss.json` and `tiangong.json` | re-running replaces the earlier `gb_*` parts, so it is idempotent. Stamps parts with the date their module arrives (`since`) |
| `tools/make_debris_models.py` | `debris_{panel,radiator,chunk}_{s,m,l}.json` | the debris kit the Sun's Fury draws large fragments with |
| `tools/make_geo_models.py`, `tools/make_geo_belt.py` | the geostationary satellite classes; `data/geo_satellites.json` (the GEO belt's members) | generic stand-ins per class, and a curated list of real geostationary satellites |

Raw files written by these scripts start with a small magic header (`SLR8`, `SLRD`, `SLTA`) followed by
little-endian dimensions, so the app reads them without an image decoder.

## Checkers

| Script | Checks |
|---|---|
| `tools/check_cloud_params.py` | the C++ `GpuCloudParams` and the GLSL `CloudParams` block have the same fields in the same order; exit 1 on a mismatch. Run after touching either ([GPU conventions](gpu-conventions.md#the-cloudparams-uniform-block)) |
| `tools/doc_budget.py` | the always-loaded `CLAUDE.md` and `AGENTS.md` stay under 32 KB together and every file in `docs/subsystems/` appears in `AGENTS.md`'s subsystem map; exit 1 on failure |
| `tools/settings_defaults_diff.py [settings.json]` | every key in a settings file whose value differs from its compiled-in default, by parsing `applySettingsJson()` for the member behind each key ([Controls and settings](controls-and-settings.md#defaults)) |
| `tools/wiki/check.py [--lint]` | the wiki's strict build, history-leak lint and inbox report ([Working on this wiki](wiki.md)) |

## Agent and harness helpers

The repository's agent-facing reference lives in `docs/subsystems/` (one file per subsystem, mapped in `AGENTS.md`).
These helpers inspect large source/doc files, read harness results without dumping them whole, and test shader
variants:

| Script | What |
|---|---|
| `tools/outline.py <file> [-g regex] [--deep]` | prints a Markdown, C++, GLSL or Python file's section headings or functions with line ranges |
| `tools/harness/res.py [run\|live\|<name part>]` | reads harness `results.jsonl` compactly: one line per command, `-g` dotted paths with fnmatch keys, `--keys` result shapes, `--perf` / `--ab` tables grouping `perf name=<view>_<variant>_r<k>` repetitions, and `--base` for deltas against another run |
| `tools/harness/hdoc.py <cmd>` | looks up command rows and sections in `docs/HARNESS.md` |
| `tools/harness/shader_variant.py <slot> --tag t -s "OLD=>NEW"` | compiles a text-substituted shader variant with the build's own `glslc` flags (each substitution must match once across the shader and its headers; an unmodified variant is byte-identical to the build's SPIR-V) and prints its `shaders reload` command |

Harness commands also enforce per-command wall-clock stall budgets (`maxs=`, `limit cmd=`, with `maxs=0` disabling
the cap for intentionally long bakes such as `make_kessler_prebake.py`); see [Automation harness](harness.md).

## Analysis

| Script | What |
|---|---|
| `tools/perf_analysis/analyze_profile.py [profile_log.jsonl]` | reads perf snapshots and knockout sweeps: GPU cost by resolution and per megapixel, a matched-altitude resolution ratio, knockout costs, correlations with scene variables, plots under `analysis_output/`, and a ranked table per sweep ([Profiling](profiling.md#perf-snapshots-and-analyze_profilepy)) |
| `tools/perf_analysis/live_perf_table.py <outbox.json\|results.jsonl> [baseline]` | tabulates harness `perf name=` results, optionally against a baseline (`tools/harness/res.py --perf --base` covers the same comparison directly) |
| `tools/cloud_ms_reference.py [--quick] [--png out.png]` | a path-traced reference for the clouds' multiple scattering: renders small cloud blobs lit from several sides and prints, per blob, the correlation and mean level of the march's multiple-scattering models against it (numpy, scipy, Pillow) |
| `tools/cloud_micro_reference.py [--quick] [--d 20] [--gain 1.8] [--below] [--contrast] [--png out.png]` | path-traced reference for the cloud march's droplet phase model (Jendersie & d'Eon 2023 HG + Draine fit to Lorenz-Mie for 5-50 um droplets) on blobs and flat decks (`slab`): prints correlation and mean brightness against the reference; `--below` places the eye straight under the cloud to measure cloud-base brightness, and `--contrast` measures sunlit vs shaded halves (numpy, scipy, Pillow; [The cloud march](../rendering/clouds/march.md)) |
| `tools/cloud_stats.py image.png [...] [--km-per-px] [--crop] [--mask]` | cloud-field statistics for comparing renders from space with satellite imagery: cover, perimeter-area fractal dimension, object-size exponent, the mask's spectral slope, holes per 1000 km² (numpy, scipy, Pillow) |
| `tools/photo/mw_colour.py [--bmin 0 --bmax 20] [--table]` | the colour of the Gaia starlight photo mode draws as the Milky Way, as a daylight-balanced colour lens shows it (R : G : B and the B-V of one star of that light), for a band of galactic latitude or as the 12 longitudes x 4 latitudes table the eye's Milky Way is coloured with (numpy; [Atmosphere and sky](../rendering/atmosphere-and-sky.md)) |
| `tools/photo/mw_light_check.py .` | the diffuse Milky Way light photo mode builds from `star_counts.bin`, per direction, and a star-by-star check of the count table's colour against the real G < 12 stars of a tile, without the app (numpy; [Photo mode: the physical model](../simulation/photo-mode.md)) |
| `tools/run_latest.py [--no-gate] [-- app args]` | starts the newest `build/Release` executable interactively (a person's normal launch, the shared `user_data/` settings), through the harness's launch gate, and records its exit |
| `tools/make_capture_bundle.sh` | macOS: wraps the built executable in a minimal `.app` that declares `MetalCaptureEnabled`, so MoltenVK's auto-capture or Xcode can capture a GPU frame for occupancy analysis (reading the trace needs full Xcode) |

## The video toolkit (vidkit)

`tools/video/` builds technical explainer videos from three parts: Manim scenes drawn from data the app's own tools
export (`SatModelTool --dump-json`, `--pass`, benchmark reports), engine clips recorded through the harness, and an
ffmpeg edit (clips normalised to one size and frame rate, captions, crossfades, music). Each video is a folder under
`tools/video/projects/` (`project.json`: size, frame rate, data steps, clips, the timeline; `scenes.py`; the clips'
harness scripts); `projects/sat_lighting` is the satellite lighting-model video and `projects/_template` the starting
point. Everything generated goes to the gitignored `tools/video/out/`.

```powershell
powershell -ExecutionPolicy Bypass -File tools\video\setup.ps1    # once: a Python 3.10-3.12 venv, MiKTeX, ffmpeg
cd tools\video
.venv\Scripts\python -m vidkit data     sat_lighting            # data steps, skipping up-to-date outputs
.venv\Scripts\python -m vidkit render   sat_lighting [Scene]    # Manim at preview quality
.venv\Scripts\python -m vidkit clips    sat_lighting            # record the harness clips (launches the app)
.venv\Scripts\python -m vidkit all      sat_lighting --quality final
```

`tools/video/README.md` documents the project format and the library. A clip that needs extra satellites can set
`SATLIGHTSIM_EXTRA_CONSTELLATIONS=<file>`: the app appends that JSON file's `satellite_types` and `constellations` to
the roster at load.

## Where in the code

| Path | What |
|---|---|
| `tools/sat_model_tool/main.cpp`, `bench_run.cpp`, `pass_eval.cpp`, `dump_json.cpp` | SatModelTool |
| `tools/sound_tool/main.cpp` | SoundTool |
| `tools/upload_stress/main.cpp` | UploadStress |
| `tools/bolt_tool/main.cpp`, `tools/bolt_tool/sheet.py` | BoltTool and contact-sheet renderer |
| `tools/tex_bake_tool/main.cpp`, `src/BcTexFormat.h` | TexBakeTool |
| `tools/photo_tool/main.cpp`, `tools/psf_tool/main.cpp`, `tools/sky_tool/main.cpp`, `tools/nebula_tool/main.cpp` | PhotoTool, PsfTool, SkyTool, NebulaTool (over `src/photo/`) |
| `tools/photo/` | the photo-mode reference readers, builders' helpers, checks and gates |
| `tools/*.py` | bakers, model generators, reference tracers, `outline.py` and checkers |
| `tools/harness/res.py`, `hdoc.py`, `shader_variant.py` | harness result reader, doc lookup and shader-variant builder |
| `tools/benchmarks/`, `tools/perf_analysis/` | analysis scripts |
| `cmake/AccuracyGate.cmake` | the accuracy gate's list of checks |
| `tools/video/vidkit/`, `tools/video/projects/` | the video toolkit and its projects |
