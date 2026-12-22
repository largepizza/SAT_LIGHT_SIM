# Sat Light Sim in the browser

The same C++ and GLSL as the desktop app, compiled to WebAssembly and WGSL. Nothing in `src/` is forked: `web/` holds a
Vulkan subset written on WebGPU, a shader converter and a page. Works in Chrome and Edge on a desktop (WebGPU,
WebAssembly promise integration, shared memory).

## Build and run

Needs the Emscripten SDK (`EMSDK` = its folder), the Vulkan SDK (`VULKAN_SDK`: headers and `slangc`), Python 3, Node 22+,
Ninja, and one configured desktop build tree (its downloaded dependencies are reused when present).

```bash
python web/tools/build.py                 # shaders, C++, file list -> web/build
node web/tools/serve.js                   # http://127.0.0.1:8080/
node web/tools/run.js -c "wait 1; capture a ui=on; quit" --out out/   # headless, harness commands (docs/HARNESS.md)
node web/tools/run.js --live --out out/   # stays open for: node web/tools/live.js out/ "capture b; state s"
```

`run.js` uses Chrome's software adapter unless given `--gpu`: slow (about two minutes of shader compilation at the start)
but it never touches the graphics card. `--trace 1` logs pipelines and frames, `--trace 2` times every pass. The run
stops when Chrome's graphics process passes `--mem` MB (9000): the software adapter needs over 30 GB for
`cloud_v2_march.comp`, so test Low there with `knockout +volumetric_cloud_march`.
`web/fonts/ui.ttf` is Selawik (SIL Open Font License), which has Segoe UI's character widths.

## Publish

```bash
python web/tools/pack.py web/build dist   # a static site: files gzipped, in parts of at most 20 MB, checksums in their addresses
node web/tools/serve.js dist              # try it
```

The host must send `Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp`: `_headers` in
the folder says so to Cloudflare Pages and Netlify. Where neither works (GitHub Pages) the page installs a service worker
that adds them and loads itself once more (`page/isolate.js`; `BARE=1` with `serve.js` tries it). https is needed either way.
A visitor downloads only the files the app opens.

## Test

| Tool | Use |
|---|---|
| `tools/live.js <out> "cmds"` or `-f file` | Harness batches against a `--live` run. `web reload a.frag b.comp` in a batch takes these converted shaders from the server again. At seconds a frame `wait N` stops after 2 s of real time: `wait N maxs=0` runs N frames. |
| `run.js --free`, then `tools/input.js <out> "move x y; click x y; key Tab; shot a"` | The app as a visitor sees it, with real mouse and keyboard events. |
| `tools/compare.py <web captures> <desktop captures> a=b ... -o sheet.png` | Web and desktop side by side, with the mean difference. Match `moon.sky_exposure` of the two states first: `set clouds_v2.auto_exposure 0`, `set clouds_v2.exposure_ev X`. |
| `tools/check_layouts.py <web shaders> <desktop shaders>` | Every buffer member's offset, type and stride against the desktop's SPIR-V. `sat_orbit`'s `beamGlowDome` is the one intended difference. |
| `tools/film.js <out> <seconds> [step] "<actions>"` | Films a visit (pictures by time) and clicks, types, takes shots and evaluates at given seconds; started beside `gpu_run.py --free`. |
| `tools/gpu_run.py <script> --out <dir>` | A run on the real graphics card. It waits its turn in the desktop harness's launch queue and holds it while the browser is open. `--timers` gives `perf` GPU times per pass. |
| `tools/fold_shaders.py web/build <folder>`, then `run.js --build <folder> --textures 19` | The terrain clipmap on the software adapter: its sky shader takes 18-19 textures, three more than fit. |
| `tools/inline_size.py web/build/shaders/<name>.spv [--top N] [--of f]` | How large a shader is once every function is written out where it is called, and what makes it so. See "Build time" below. |
| `tools/pipe_time.js <shaders> <names> --out <dir>` | The time the browser takes to build each pipeline alone, and Dawn's HLSL for it. On the real card: `gpu_run.py --tool pipe_time.js`. |
| `tools/draw_check.js <shaders> <name>` | One pixel drawn with one shader on the software adapter: finds the shader that takes the graphics process down. |
| `tools/bake_noise.py` | The three noise volumes, computed on the CPU. The software adapter would need an hour for them, so `run.js` leaves them blank without this. |

## How it works

| Part | What it does |
|---|---|
| `vkwgpu/` | The Vulkan entry points the app calls, on `webgpu.h`. Command buffers are lists, replayed into WebGPU passes at `vkQueueSubmit`. |
| `include/vk_mem_alloc.h` | The few VMA calls the app makes. |
| `tools/build_shaders.py` | GLSL to WGSL with `slangc`, plus the edits below. The output keeps the `.spv` name and starts with `//!` records: the bindings, colour outputs and name the runtime needs. |
| `tools/check_shaders.js` | Compiles every converted shader in headless Chrome and prints its errors. |
| `page/` | `boot.js` gets the device and starts the app; `files.js` lists every runtime file at start and fetches each when it is first opened. |

One thing the desktop app does not have yet: **real elevation, streamed** from public tiles round the viewer
(`docs/subsystems/terrain.md`, "Streamed elevation"). `web_tile_request` in `vkwgpu/platform.cpp` fetches them.

The app's thread is the browser's main thread. Its blocking loop is kept: a wait (next frame, fence, thread, file)
suspends the WebAssembly stack and lets the page run (`vkwgpu/platform.cpp`). Only `main()`'s own stack can do that: an
event handler that runs meanwhile spins at a lock and never calls the real futex wait, which throws on this thread and
would unwind the app. Whether `main()` is suspended is counted on its own stack, not in JavaScript.

What WebGPU lacks, and what stands in for it:

- **Push constants**: 256-byte slots of a uniform ring, group 3 binding 0. Binding 1 holds the viewport and draw numbers.
- **Points larger than a pixel**: six-vertex quads; an indirect draw's counts are converted first.
- **Combined samplers**: the sampler is a second binding, at texture binding + 200.
- **Images both read and written** (other than r32): the shader reads a copy, at binding + 400, refreshed before a
  dispatch when the image has changed.
- **A texture sampled and written by one dispatch** (`cloud_v2_sunlut.comp` reads the layers its last pass wrote): the
  shader reads a copy made just before the dispatch.
- **Indirect arguments in a buffer the dispatch writes**: copied aside first.
- **10 storage buffers a stage**: `sat_orbit.comp` has 12; one is bound as a uniform buffer and one shares another's buffer
  (`PATCH` in `build_shaders.py`, `joinBuffers` in `vkwgpu/resources.cpp`).
- **16 textures a stage**: the app's own fallback for such devices (no terrain clipmap); `mesh_deferred_light.comp` binds
  the two reflection probes that exist, not eight.
- **16 samplers a stage**, also where there are 48 textures: the day, night, water and Milky Way maps use the elevation
  map's sampler (`SHARED_SAMPLER` in `build_shaders.py`); the runtime checks that the app gave them the same settings.
- **No storage in some formats**: the GLSL's format is kept where WebGPU has it (`fix_formats`); an RG16F storage image is
  held as RGBA16F.
- **Depth written by a pass without a depth image** (`sat_sky_taa.frag` in its stencil passes): the output is renamed to an
  unused colour one.
- **GPU timers**: only with Chrome's developer features (test browsers): `perf` reads 0 elsewhere.
- **Settings**: a tab closes without telling the app, so changed settings are saved every 4 s and the browser's storage
  every 5 s and on `pagehide`. The app's crash mark (`session.lock`) goes after ten seconds of frames, and at the next
  start if the last visit left the page itself (`left` in localStorage, the only store that is written in time).
- **The app's end** (a harness `quit`, an exception): the page gets the exit code and nothing is torn down.
- **Files** are fetched when the app opens them, and those it opens while it starts (`page/first.json`, written by
  `tools/first_files.py`) side by side from the beginning: one at a time, each would wait for its own round trip. A file
  over 1 MB leaves memory a minute after it was closed; the browser's cache has it for the next time.
- **What a first visit fetches** is what the app opens (`fetched.txt` of a test run lists it, 196 MB in Planetarium). The
  Kessler log (44 MB) waits until the Fury is 60 days away; its first bytes are a file of their own (`.head`, `files.py`).
  The soundtrack's analysis is shipped (`web/music_analysis`: copies of the app's `user_data/music_analysis/*.json` with
  the track's CRC-32 as `track_crc`), so that no track is fetched before it plays.
- **Files for the visitor** (screenshots, photo and table exports): `page/exports.js` watches the app's folders for them,
  hands each over as a download once it is complete (a folder as one .zip) and removes it.
- **Video export**: `vkwgpu/video.cpp` stands in for ffmpeg and `page/video.js` does the work: the browser's own encoders
  (WebCodecs, H.264 with AAC or else Opus) and an MP4 writer.
- **Keys**: all go to the app, except reload (F5, Ctrl+R) and the developer tools (Ctrl+Shift+I/J).
- **Textures past the device's 2D limit**: stored at half size.
- **Block members at fixed offsets** (`layout(offset = N)`): padding is added in the converted GLSL (`fix_offset`).
- **The window**: the canvas fills the page at native pixels, and one GLFW screen coordinate is one pixel
  (`vkwgpu/window.cpp`, linked with `--wrap`).
- **Objects freed on worker threads**: the browser's are the main thread's, so the next submit frees them (`runLater`).
  A buffer is made at its first use, which is on the main thread; nothing else may be made on a worker.
- **Mapped memory**: a CPU copy, compared and sent before each submit; what shaders write into it is read back after.
- **Pipelines** queue when the app creates them and compile six at a time in the background (`startQueued`,
  `vkwgpu/resources.cpp`), in the order of `page/warm.json`: Planetarium's, Low's first frame, then the satellite models and
  what later views use, longest first in each; a pipeline it does not name is built at its first use. Those
  a submit needs go first, and the page says how many are left.
  `?prewarm=N` sets how many at a time, 0 only when used (a software adapter's default: it has no idle cores). A traced
  run logs `first use: <name>` for each, with its specialization constants; `tools/warm_list.py` checks `warm.json`
  against that. It names the set of constants where the app makes several (`cloud_v2_walk.comp[2=0,4=1]`).
- **What a second visit finds** (Chrome 159, measured from its cache files and read in its source). Every pipeline is stored
  twice: the compiled shader, and the driver's own form of it about three times larger. Low and the rest are 19 MB, and
  Chrome loads 6 MB of them at the start of a visit, for all sites together: newest first, each pushing out what came
  before it, so **the oldest 6 MB stay**: Planetarium and the satellite models as a rule (5.9 MB), while Low is compiled
  again on every visit, with Planetarium standing in. An entry above 768 KB is not stored at all. A changed shader leaves
  its old form in the way until the browser clears it: measure with an empty `Default/DawnWebGPUCache` in the test profile.
  So the time to the first compile matters more than the cache: four compute shaders start with the device
  (`startEarly`), and building Low's three largest alone (to have them stored first) was tried and cost 7 s a visit.
- **The sky's tile shaders** (only sky, sea, land) are the mixed one with parts cut away; it draws their tiles until they are
  built (`standIn`, `vkwgpu/resources.cpp`).
- **A full mode on a first visit**: Planetarium stands in, with a line saying how far the browser is, until the first two
  rounds of `warm.json` are there (`webHoldFullGraphics`, after the UI and before anything draws). Not in a harness run, unless `--env SATLIGHTSIM_WEB_HOLD=1`.
  Measured on an RTX 3070 Ti with an empty cache (960x540, 2026-12-22): Low draws 46 s after it is picked, 45 s of that the
  mixed sky shader; the click itself stops the picture for 0.26 s, and Planetarium runs at 60 frames a second meanwhile.
  The clouds must find every shader they use there: the one-shader march, which only a frame without the staged march's
  buffer runs, was asked for after the wait and cost 20 s more (72.7 s after the page opened to the last compile, 50.8 s since
  that buffer is made before the first cloud frame, `cv2EnsureRayBuffer`).
- **Threads**: 36 workers start with the page, and the app sees at most 8 cores (`page/files.js`), so its bursts of
  threads fit. One that ends is kept for the next (`vkwgpu/threads.cpp`): only the page's own thread can start a worker,
  between frames. So `thread_local` data does not start afresh. A shared lock is a mutex in this C++ library: no lock per
  item in a loop that runs on several threads.
- **Environment variables**: `?env=NAME=value,...` (`run.js --env`).
- **Esc** closes windows and leaves the mouse look, but never ends the page (`src/App.cpp`).
- **The captured mouse** (`vkwgpu/window.cpp`, `Module.vkwLock`): a browser gives the mouse only to a page that was just
  clicked or typed in, and takes it back on Esc. The app asks for it once, when its mouse look starts, which after a long load
  is refused. While what it wants and has differ, the page keeps the mouse's movement from the app, says "Click to look
  around", and asks again at the next click (which the app does not see) or key. Esc puts the app in its menu mode
  (`webMouseLost`, `SatelliteSimFps.cpp`).
- **Close-ups while Planetarium stands in**: the satellite shaders come right after the longest of Low's in
  `page/warm.json`, the environment probes start as soon as theirs are there (`SatEnvProbes::compiled`), and once there
  is a picture the page's note is a small box over it, not a black page.

### Build time

A Direct3D 12 driver took minutes to build Low's shaders the first time (the browser keeps them afterwards). The time
follows the shader's size once every function is written out at each call, about 2 ms per operation with six
at a time (RTX 3070 Ti), so one more call of a large function (`cv2Field`: 11,000) costs seconds. Most of it is Microsoft's
DXC, which Chrome runs at full optimisation (value numbering is half of `cloud_refl.comp`'s 14 s of processor time),
and the measured machine was three times slower than an idle one.
Call it in one place, in a loop; split a pass of several jobs into a pipeline each.

What `slangc` (2026.1) gets wrong, put right by `post()` in `build_shaders.py`:

- **Negated vector sums**: `-(a + b)` comes out as `(vec3<f32>(0) - a + b)`. `negations()` gives the operand its
  parentheses back (259 places in 28 shaders; the sky turned green and split into arcs without them). Other operators
  were tested (43 expressions) and are right.
