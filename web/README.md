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
Like the desktop's `run.py` it names each command that failed and exits 1 (`--may-fail`: named, but the run passes), also when the
app left no summary; `gpu_run.py` passes that code on, and `live.js` exits 1 for a failed command of its batch.
`web/fonts/ui.ttf` is Selawik (SIL Open Font License), which has Segoe UI's character widths.

## Publish

```bash
python web/tools/pack.py web/build dist   # a static site: files deflated, in parts of at most 20 MB, checksums in their addresses
node web/tools/serve.js dist              # try it
```

456 MB in 847 files (v1.4.0, 2027-01-01; itch.io's limit is 500 MB; the recorded storms are 19.5 of them, the browser's own Sun's Fury 0.3 where the desktop's took 44), 35 MB of them the phones' maps (`phone/`, `phone.astc/`: `tools/phone_maps.py`, MOBILE.md). `files.py`
leaves out what the browser never opens (`UNUSED`: the original of a map that is there ready for the graphics card), 75 MB, and
`pack.py` the maps' full `.jpg` forms (31 MB: a WebGPU device has BC or ASTC textures) and the phones' BC forms (17 MB). That needs the ASTC set, made only where
`pip install astc-encoder-py archspec` was run for the Python that runs `build.py`; without it `pack.py` stops (a `phone.astc/` from an earlier build will do while the maps are the same). The satellite models' bake (`model_bake_cache.bin`, 80 MB, 16 s of a first start) is copied into the build folder by hand from beside a desktop build's exe; `pack.py` stops without it.

**One pack is both the computer's and the phone's version**: `page/diag.js` sees a phone by its finger and its screen and starts the phone's interface
(`?phone=0|1` overrules it). On itch.io also tick **Mobile friendly** (embed settings): without it a phone's visitor is warned that the game
may not work. Android's Chrome runs it; a browser without WebGPU or promise integration (`WebAssembly.Suspending`) gets a line that says so.
The browser's Sun's Fury is a prebake of its own (`data/kessler_web`, `tools/make_kessler_prebake.py --web`): `pack.py` stops without it.

**itch.io** (limits: 500 MB unpacked, 1,000 files, 200 MB a file; `pack.py` says how the pack stands against them): `pack.py
web/build dist --zip` writes `dist.zip`, uploaded as an HTML project with **SharedArrayBuffer support** ticked (Embed options >
Frame options): it sends the two headers below. `ITCH=1 node web/tools/serve.js dist` serves the pack the way itch.io does (a
frame of another site, below a folder, its headers); the same variable works for `run.js` and `gpu_run.py`, with `--phone` too (`phone.js` disguises
the frame as well: Chrome runs it as a page of its own, which otherwise starts as a computer's; its page screenshots come out cropped, the frame does not learn the phone's pixel density). The files are
deflated without gzip's header because itch.io announces whatever begins like gzip as gzip: the browser would unpack it, and
the page once more.

The host must send `Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp`: `_headers` in
the folder says so to Cloudflare Pages and Netlify. All but `again.html`, which must go without them (web/MOBILE.md: it ends the old page's process). Where neither works (GitHub Pages) the page installs a service worker
that adds them and loads itself once more (`page/isolate.js`; `BARE=1` with `serve.js` tries it). https is needed either way.
A visitor downloads only the files the app opens.

## Keeping up with the desktop

```bash
python web/tools/check.py                 # after any change under shaders/ or a new Vulkan call; also --desktop <shader dir>
```

A minute and a half from scratch, seconds when few shaders changed; no Emscripten, C++ build or graphics card. It converts every shader and variant,
counts the bindings of each stage, looks for Vulkan calls and image formats `web/vkwgpu` does not have, compiles all shaders in a
headless Chrome and compares the buffer layouts with a desktop build's. It does not run the app. The desktop build does not call it.

A desktop change reaches the browser with the next `build.py` and `pack.py`, C++, GLSL, settings and data files alike. What needs a hand:

- **A shader edited where the converter edits it**: `HOIST` and `PATCH` in `tools/build_shaders.py` name text, and the conversion
  stops with `web hoist no longer matches`. `barrier()` after an early return is the usual reason for a new `HOIST` entry.
- **A new Vulkan call, image format or storage format** (`vkwgpu/`, `STORED`), **a buffer or sampler too many** (`SHARES_SAMPLER`, `joinBuffers`).
- **A new or changed pipeline**: `page/warm.json`, renewed from a traced run (`tools/warm_list.py`, "Pipelines" below). Without it the
  frame that first uses the pipeline waits for its compile.
- **A large new file**: the pack is close to itch.io's 500 MB. `tools/files.py` (`UNUSED`) and `pack.py` say what is left out. A file
  that is generated and not in git (`assets/storms/storms.slib`) has to be in the tree that is built.
- **A file read in pieces on a worker**: every read of an open file is a call to the page's thread. Read it whole, or ship its head apart (`.head`).

## Test

| Tool | Use |
|---|---|
| `tools/live.js <out> "cmds"` or `-f file` | Harness batches against a `--live` run. `web reload a.frag b.comp` in a batch takes these converted shaders from the server again. At seconds a frame `wait N` stops after 2 s of real time: `wait N maxs=0` runs N frames. |
| `run.js --free`, then `tools/input.js <out> "move x y; click x y; key Tab; shot a"` | The app as a visitor sees it, with real mouse and keyboard events. |
| `run.js --phone [WxH@density]` (with `--free` or `--live`), then `tools/input.js <out> "tap x y; drag x0 y0 x1 y1; pinch cx cy d0 d1; rotate 90; tilt 0 90 0"` | The app as a phone's Chrome opens it: screen, fingers, turning, attitude sensor (`tools/phone.js`; the list of finger actions heads `input.js`). The graphics card and the memory limits stay the PC's. |
| `tools/compare.py <web captures> <desktop captures> a=b ... -o sheet.png` | Web and desktop side by side, with the mean difference. Match `moon.sky_exposure` of the two states first: `set clouds_v2.auto_exposure 0`, `set clouds_v2.exposure_ev X`. |
| `tools/check.py` | Everything that can be checked without a build: "Keeping up with the desktop" above. |
| `web/build/test_files/<name>/` | Files for test runs only (`pack.py` leaves them out), made by hand: with a desktop issue report's `report.json` in it, `report load "test_files/issue_<id>" shot=1` sets its view. |
| `tools/check_layouts.py <web shaders> <desktop shaders>` | Every buffer member's offset, type and stride against the desktop's SPIR-V. `sat_orbit`'s `beamGlowDome` is the one intended difference. |
| `tools/film.js <out> <seconds> [step] "<actions>"` | Films a visit (pictures by time) and clicks, types, takes shots and evaluates at given seconds; started beside `gpu_run.py --free`. |
| `tools/gpu_run.py <script> --out <dir>` | A run on the real graphics card. It waits its turn in the desktop harness's launch queue and holds it while the browser is open. `--timers` gives `perf` GPU times per pass. |
| `tools/fold_shaders.py web/build <folder>`, then `run.js --build <folder> --textures 23` | The terrain clipmap on the software adapter: its sky shader takes 21 textures, five more than fit (the streets do not). |
| `tools/inline_size.py web/build/shaders/<name>.spv [--top N] [--of f]` | How large a shader is once every function is written out where it is called, and what makes it so. See "Build time" below. |
| `tools/pipe_time.js <shaders> <names> --out <dir>` | The time the browser takes to build each pipeline alone, and Dawn's HLSL for it. On the real card: `gpu_run.py --tool pipe_time.js`. |
| `tools/draw_check.js <shaders> <name>` | One pixel drawn with one shader on the software adapter: finds the shader that takes the graphics process down. |
| `run.js --cpu 4` (also with `gpu_run.py`) | The page's thread 4 times slower (DevTools), the workers and the graphics card at their speed: a phone's core for frames and the start (MOBILE.md, "Frames and the start"). |
| `run.js --sound --probe --q "block=phone"` (`&busy=20`), then `tools/sound_gaps.py <out> [from] [to]` | Records what reaches the speakers while the page's thread is held as a phone's frames hold it (`sound_probe.js`; `busy`: workers that take every core), and counts the gaps. `--env SATLIGHTSIM_WEB_SOUND=old` is miniaudio's device, `=disk` the new way with files read while they play. The browser itself is muted. |
| `run.js --memlog [--memdetail s] --q "phone=1&nobc=1"` | What the page, the program and the graphics hold, by name, as a phone starts it (MOBILE.md, "Memory"). |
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
  map's sampler (`SHARES_SAMPLER` in `build_shaders.py`); the runtime checks that the app gave them the same settings.
- **No storage in some formats**: the GLSL's format is kept where WebGPU has it (`fix_formats`); an RG16F storage image is
  held as RGBA16F.
- **R8 and RGBA16 storage images** (the storm map): R8 with the device feature `texture-formats-tier1`, which the software adapter does not have
  (Towers and Mixed draw recorded storms there); RGBA16 is held as RGBA16F.
- **`vkCmdDispatchBase`**: the base goes into the draw numbers' block, for shaders the converter lists (`DISPATCH_BASE`, record `//!base`).
- **A global handed to an `out` parameter** goes through a local (`private_arguments`): WGSL tells the two kinds of pointer apart.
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
  Kessler log waits until the Fury is 60 days away; its first bytes are a file of their own (`.head`, `files.py`).
  The soundtrack's analysis is shipped (`web/music_analysis`: copies of the app's `user_data/music_analysis/*.json` with
  the track's CRC-32 as `track_crc`), so that no track is fetched before it plays.
- **Recorded storms** (`assets/storms/storms.slib`, 109 MB; docs/subsystems/weather.md, "Storm volumes"): `tools/storm_library.py` ships them without
  their finest level (19.5 MB; cells of about 260 m instead of 130 for a storm of middling size, under the same fine billows: storms nearer than some 170 km have softer outlines than on the desktop, at 900 lines) and
  their list apart (`.head`, opened at start). The rest is fetched when the first recorded storm is near: never in Planetarium, on a phone or
  with Storm type Towers. The atlas on the graphics card is half the desktop's, 100 MB.
- **Storm types**: the default's cloud shaders are in the third round of `warm.json`; Towers, Mixed and Simple have rounds of their own (5 to 8), compiled when the type is
  picked. The type before it is drawn until they are there (`webStormHold`: about 13 s, frames of 16 to 22 ms meanwhile); the clouds' first picture is
  the default type's. The new type's picture is settled some 5 s later, as on the desktop.
- **Sound** (`src/WebSound.h`, `vkwgpu/sound.cpp`, `page/sound.js`): a thread mixes it ahead (100 ms, a phone 200; more where that runs dry) into
  a ring in the program's memory, and an AudioWorklet, the browser's own audio thread, plays that. miniaudio's device was a ScriptProcessorNode,
  whose callback runs on the page's thread and holds 43 ms: every longer frame was a gap. The files are read whole into memory by a worker before
  they play, because each read of an open file is a call to the page's thread. A hidden page fades out and stops, and goes on from there. Numbers:
  docs/subsystems/sound.md, "In a browser". Not used: miniaudio's own worklet mode (`-sAUDIO_WORKLET -sWASM_WORKERS`) mixes on the audio thread
  itself, 128 frames at a time, where one lock or a slow synth is a gap.
- **Files for the visitor** (screenshots, photo and table exports): `page/exports.js` watches the app's folders for them,
  hands each over as a download once it is complete (a folder as one .zip) and removes it.
- **Video export**: `vkwgpu/video.cpp` stands in for ffmpeg and `page/video.js` does the work: the browser's own encoders
  (WebCodecs, H.264 with AAC or else Opus) and an MP4 writer.
- **Keys**: all go to the app, except reload (F5, Ctrl+R) and the developer tools (Ctrl+Shift+I/J).
- 32-bit float textures on a device without `float32-filterable` (phones): the shader reads their texels and does the
  sampler's work (readFloat32ByHand, resources.cpp), for the names in kFloat32Textures. On every device a texture missing
  from that list is named in the log. Photo mode's are not in it yet (they go through functions that take a texture). Test
  with `run.js --q "phone=1&hide=float32-filterable"`: without this every frame is refused and the canvas shows old ones.
- **Storage buffers with fields past 64 KB**: Qualcomm's driver (Galaxy S22) keeps 16 bits of a field's position, so a
  satellite type at byte 458,944 was read at byte 192. Its surface count came out as a billion, the loop over it never
  ended and the device was lost after 2 s. The page checks for this at start (`readsFarFields`, page/boot.js); where it
  happens such a buffer is read as one flat array (`tools/far_fields.py`: 42 shaders carry the changes behind their
  text). Test with `--q "far=1"`.
- **Textures past the device's 2D limit**: stored at half size.
- **Block members at fixed offsets** (`layout(offset = N)`): padding is added in the converted GLSL (`fix_offset`).
- **The window**: the canvas fills the page at native pixels, and one GLFW screen coordinate is one pixel
  (`vkwgpu/window.cpp`, linked with `--wrap`).
- **Objects freed on worker threads**: the browser's are the main thread's, so the next submit frees them (`runLater`).
  A buffer is made at its first use, which is on the main thread; nothing else may be made on a worker.
- **Mapped memory**: a CPU copy, compared and sent before each submit; what shaders write into it is read back after.
- **Pipelines** are compiled ahead of the app from `page/warm.json`: rounds of lines `name milliseconds state`, longest
  first (1 Potato's, which every mode uses; 2 what Planetarium adds: the big sky, the terrain, the models, photo mode; 3 the
  clouds and the weather; 4 what something else stands in for until it is there; 5 to 8 the storm types that are not the default). `vkwWarm(rounds, most)` adds rounds, a bit
  each. The first two start with the device, before the app has read its settings (`startEarly`), or the first alone where the
  last visit ended in Potato. A pipeline the app then creates takes the finished one
  (`takeSpare`, `vkwgpu/resources.cpp`); one the list does not name is built at its first use, and the page says so.
  `tools/warm_list.py <traced run> [--write]` checks the list against a run (`first use: <name>`) and renews it: run it after a
  tour whenever a shader or a pipeline's state changes. It names the constants where the app makes several
  (`cloud_v2_walk.comp[2=0,4=18]`).
- **Half as many compiles at once as the machine has threads** (`vkwPrewarm`, `boot.js`; `?prewarm=N`, 0: at first use, a
  software adapter's default). More take turns on the same memory: on 8 cores / 16 threads the first visit's wait was 26.2 s
  with 5, 22.6 with 6, 22.5 with 7, 22.6 with 8, 23.1 with 9 and 41.7 s with 14 (2026-12-23).
- **What a second visit finds** (Chrome 159, measured from its cache files and read in its source). Every pipeline is stored
  twice: the compiled shader, and the driver's own form of it about three times larger. Low and the rest are 19 MB, and
  Chrome loads 6 MB of them at the start of a visit, for all sites together: newest first, each pushing out what came
  before it, so **the oldest 6 MB stay**: the first round and the satellite models as a rule (5.9 MB), while the rest is compiled
  again on every visit. An entry above 768 KB is not stored at all. A changed shader leaves
  its old form in the way until the browser clears it: measure with an empty `Default/DawnWebGPUCache` in the test profile.
  So the time to the first compile matters more than the cache: four compute shaders start with the device
  (`startEarly`), and building Low's three largest alone (to have them stored first) was tried and cost 7 s a visit.
- **The sky's tile shaders** (only sky, sea, land) are the mixed one with parts cut away; it draws their tiles until they are
  built (`standIn`, `vkwgpu/resources.cpp`).
- **One wait, at the start** (user, 2026-12-22): the loading screen stays, with one bar, until the rounds of the chosen mode are
  compiled (`SatelliteSim::bootWait`), and nothing the session can ask for (lighter presets, storms, photo mode, close-ups)
  waits after it. The compiles run while the menu is on screen (`prepareBootChooser`: the likely answer's rounds; a new visitor's
  is Planetarium, as the browser does not say how strong the graphics card is). With an empty browser cache, on an RTX 3070 Ti and
  an i9-11900K (2026-12-23), from the start of init: Potato 8.3 s, Planetarium 17.8, Low 24.1 (about 10 s more when the
  graphics driver has not compiled any of it before: it keeps a cache of its own), of which the time spent in the menu is taken
  off. On 2026-12-31 the same machine took 40 to 46 s for Low, and 33.5 s with the build of 2026-12-28: the sky, the sunlight in clouds and
  the flashes have grown by 7, 31 and 25 %. **Planetarium waits for the big sky too since it is Low without the clouds** (docs/subsystems/render-pipeline.md; the
  desktop's own cloudless sky, `kOwnCloudlessSky`, would be a second big one to compile): the sky
  and photo mode's sensor sky, 18 s and 17 s side by side, are its whole wait.
- **A heavier mode picked later** (`webHoldMode`): the one before it stays until the last shader is there (Planetarium for a mode
  with clouds if its shaders are there, else Potato), with a note that counts down. On a device good for the heavier one they
  have been compiling behind the app, a few at a time. Not in a harness run, unless `--env SATLIGHTSIM_WEB_HOLD=1`
  (with `SATLIGHTSIM_BOOT_CHOOSER=pick=N` for the start menu's answer: 0 full, 1 Planetarium, 2 Potato).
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
- **Close-ups before everything is there**: the satellite shaders are in Planetarium's round of
  `page/warm.json`, the environment probes start as soon as theirs are there (`SatEnvProbes::compiled`), and once there
  is a picture the page's note is a small box over it, not a black page.

### Build time

The big sky (`sat_sky_taa_clip.frag`, 75,000 operations once every function is written out at each call) decides the first visit's
wait: 17.8 s alone, of it Chrome's translator 0.8, Microsoft's DXC 9.5, the driver 7.3 (2026-12-23). How to see that:
`tools/pipe_time.js <dir> <names> [--jobs N] [--trace f.json --tracefor s]` through `gpu_run.py` (Chrome's `gpu.dawn` trace
events; `--out` writes the HLSL, which `dxc.exe` beside Chrome's own `dxcompiler.dll` compiles offline with `-ftime-report`; the
SDK's older DXC spends its time elsewhere).

- **Every loop needs a counter Tint can prove finite** (`finite_loops`, `build_shaders.py`). WebGPU promises that no shader hangs, so Chrome
  adds a 64-bit countdown to each turn of a loop it cannot see the end of: all 1,931 loops here, as Slang writes them. DXC spent
  15 of the sky's 19 s analysing those countdowns, and the card ran them in every march. Finite is: a 32-bit counter declared in
  the loop's header, stepped by one, against a constant. A limit known only at run time gets the constant 1048576 beside it.
- **Fewer copies of a function help little**: a fifth of the operations less took 2% off, `tdSurfAt` once instead of
  three times nothing measurable. A single slow function was not found either: DXC's loop passes grow with loops x size.
- Split a pass of several jobs into a pipeline each: they compile side by side.
- The driver keeps what it has compiled: time a changed shader, or change a constant in it.

What `slangc` (2026.1) gets wrong, put right by `post()` in `build_shaders.py`:

- **Negated vector sums**: `-(a + b)` comes out as `(vec3<f32>(0) - a + b)`. `negations()` gives the operand its
  parentheses back (259 places in 28 shaders; the sky turned green and split into arcs without them). Other operators
  were tested (43 expressions) and are right.
