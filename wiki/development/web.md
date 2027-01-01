# The browser build

The browser version is the desktop program compiled for the web: the same C++ through Emscripten to WebAssembly, and the
same GLSL converted to WGSL. Nothing in `src/` is forked and there is no second renderer. This page explains the three
pieces that make that work, what WebGPU lacks and what stands in for it, how the page loads, and how to build, test and
publish it. Playing it is on [In a browser and on a phone](../using/browser.md), the phone's own way of drawing on
[The phone's picture](../rendering/phone.md). The working reference, with every test tool, is `web/README.md` and, for phones,
`web/MOBILE.md`.

```mermaid
flowchart LR
  A["src/*.cpp"] -->|Emscripten| W["satlightsim.wasm"]
  S["shaders/*.glsl"] -->|"slangc + edits<br/>web/tools/build_shaders.py"| G["WGSL"]
  W -->|Vulkan calls| V["web/vkwgpu<br/>a Vulkan subset on WebGPU"]
  G --> V
  P["web/page/boot.js<br/>device, files, pipelines"] --> W
  V --> B["the browser's WebGPU"]
```

| Part | What it does |
|---|---|
| `web/vkwgpu/` | the Vulkan entry points the app calls, written on `webgpu.h`. A command buffer is a list, replayed into WebGPU passes at `vkQueueSubmit` |
| `web/include/vk_mem_alloc.h` | the few VMA calls the app makes |
| `web/tools/build_shaders.py` | GLSL to WGSL with `slangc`, plus named edits. An output keeps its `.spv` name and begins with `//!` records: the bindings and outputs the runtime needs |
| `web/page/` | `boot.js` gets the device and starts the app, `files.js` fetches runtime files when the app opens them, `diag.js` recognises a phone and keeps the notes of a failed start |

## Building and running

It needs the Emscripten SDK (`EMSDK`), the Vulkan SDK (`VULKAN_SDK`: headers and `slangc`), Python 3, Node 22 or newer and Ninja.

```bash
python web/tools/build.py                 # shaders, C++, file list -> web/build
node web/tools/serve.js                   # http://127.0.0.1:8080/
node web/tools/run.js -c "wait 1; capture a ui=on; quit" --out out/   # headless, harness commands
python web/tools/gpu_run.py <script> --out <dir>                      # the same on the real graphics card
```

The [harness commands](harness.md) are the desktop's. `run.js` uses Chrome's software adapter unless told otherwise; `gpu_run.py`
waits its turn in the same machine-wide launch queue as the desktop harness. `run.js --phone 360x780@2.75` opens the page as a
phone's Chrome does, with real touch events, screen turns and tilts from `web/tools/input.js`; the graphics card and the memory
limits stay the PC's. On the desktop, `SATLIGHTSIM_PHONE=2.75` in the environment turns the phone mode on in the ordinary build, with the
mouse as one finger.

## What WebGPU lacks

| Vulkan | In the browser |
|---|---|
| push constants | 256-byte slots of a uniform ring, group 3 |
| points larger than a pixel | six-vertex quads; an indirect draw's counts are converted first |
| combined samplers | the sampler is a second binding, at the texture's + 200 |
| images read and written by one shader | it reads a copy, refreshed before the dispatch when the image has changed |
| 12 storage buffers in a stage | WebGPU gives 10: one is bound as a uniform buffer and one shares another's |
| a 32-bit float texture with a linear sampler | on a device without `float32-filterable` (most phones) the shader reads the texels and does the sampler's work |
| fields past 64 KB of a storage buffer | Qualcomm's driver keeps 16 bits of a field's position. The page tests for this at start, and where it happens such buffers are read as one flat array |
| mapped memory | a CPU copy, compared and sent before each submit |
| ffmpeg or Media Foundation | `web/vkwgpu/video.cpp` and `page/video.js`: the browser's own H.264 encoder and an MP4 writer |
| files written next to the exe | `page/exports.js` hands each finished file over as a download |

The WebGPU feature `texture-formats-tier1` is needed for the recorded storm types (Towers, Mixed).

!!! warning "Invariant: every loop needs a limit the compiler can see"
    WebGPU promises that no shader hangs, so Chrome adds a 64-bit countdown to every loop whose end it cannot prove. That doubles the
    compile time of the largest shaders and runs in every march. `finite_loops` in `build_shaders.py` therefore gives each loop a
    counter against a constant, with a constant of 1048576 beside a limit known only at run time.

`slangc` writes a negated vector sum `-(a + b)` without its parentheses; the converter puts them back. A new construct that
looks right in GLSL and wrong in the browser is worth checking in the WGSL first.

## Threads and waiting

The app's thread is the browser's main thread, and its blocking loop is kept: a wait (next frame, fence, worker, file)
suspends the WebAssembly stack through promise integration and lets the page run. Only `main()`'s own stack can suspend. The page
starts 36 workers (22 on a phone), because only the main thread can create one, between frames; a finished worker is kept
for the next thread, so `thread_local` data does not start afresh.

**A read of an open file is a call to the page's thread.** Code that reads a file in pieces on a worker waits a frame for
each piece: read it whole, or ship its head as a file of its own (`.head`).

**Sound does not depend on frames.** A thread mixes 100 ms ahead (200 on a phone, more after it ran dry) into a ring in
shared memory, and an AudioWorklet on the browser's audio thread plays it (`src/WebSound.h`, `web/vkwgpu/sound.cpp`,
`web/page/sound.js`). Sound files lie whole in memory before they play. A hidden page fades out, stops, and goes on from there.

## Loading: one wait

Compiling the shaders is most of a first visit. `web/page/warm.json` lists every pipeline in rounds, longest first: Potato's,
which every mode uses; what Planetarium adds; the clouds and the weather; stand-ins; and one round for each storm type that is not
the default. The first rounds start with the device, before the app has read its settings, and go on behind the start menu. The loading
screen stays until the chosen mode's rounds are there, and nothing the session asks for later waits again.

- Half as many pipelines compile at once as the machine has threads (two on a phone). More take turns on the same memory and are slower.
- A heavier mode, or another storm type, picked later compiles behind the picture that is there, and takes over when its last shader is ready.
- Chrome keeps only the first 6 MB of compiled shaders of a visit for the next one. That covers Planetarium's first round and the
  satellite models; the rest compiles again each time.

!!! warning "Invariant: a new pipeline needs its line in warm.json"
    A pipeline that no round names, or whose state has changed, is built at its first use and holds that frame, for up to several
    seconds. `python web/tools/warm_list.py <traced run> --write` renews the list. A phone's own shaders are listed in `boot.js`.

## Memory

A page has 4 GB of address space, and WebAssembly memory never shrinks, so peaks count. In the browser the debris
cascade therefore ends 60 days after the CME, a photo's longest side is 3200 pixels, debris snapshots are not written to the visitor's storage, and the
Kessler log is fetched only when the storm is 60 days away.

A browser compiles a WebAssembly function again, optimised, after a few calls, and needs memory in proportion to its
size for that. The very large functions that seldom run (harness commands, settings and state as JSON) are therefore cut into
pieces and compiled for size.

A phone's browser ends a tab that uses too much without an error: a Galaxy S22 with 8 GB does so at about 3 GB. A
phone is recognised before the program starts (`page/diag.js`; `?phone=0|1` overrides it), and starts with less:

- its own maps, one mip level smaller, in ASTC 4 x 4 (`web/tools/phone_maps.py`), with the app's BC files for a phone that has only those;
- 192 MB of program memory at the start instead of 768, and four threads for a burst instead of eight;
- the largest block (the satellites' orbits, 150 MB) set aside before the maps are decoded, and no whole copies of a map while it loads;
- buffers that start small and grow, and tables that only a PC's effects read left out;
- shader modules let go once their pipelines exist (they are kept in the browser's graphics process otherwise, 185 MB on a first visit).

!!! warning "Invariant: reserving is using"
    There is no memory that is only address space in WebAssembly. A `reserve()` for the worst case is a leak there, and
    `v = {}` keeps a vector's memory: use `freeMemory(v)`.

## Lost graphics and failed starts

WebGPU can lose its device: the browser takes it from a page in the background, or a driver ends a job that ran for about two seconds.
The page then starts itself again over `again.html`, which does next to nothing until somebody looks and the server answers, and comes back to
the same place, time, speed and mode. It does this once, and again only after 60 s of good running; otherwise it shows **Start again**.
Each step of a start is written to the browser's storage as it begins, so a visit after a dead tab can name the step.

`again.html` must be served **without** the two headers below. A page without them may not share a process with one that has them, so the
browser ends the old process and its memory. Inside another site's frame (itch.io) this does not work, and only a fresh tab starts clean.

On a phone a flight recorder (`web/vkwgpu/flight.h`) keeps the passes of the last submits and logs every slow one, so that a
lost device names its pass.

## Checking a desktop change

```bash
python web/tools/check.py      # after any change under shaders/, or a new Vulkan call
```

It converts every shader and variant, counts the bindings of each stage, looks for Vulkan calls and image formats the layer does not
have, compiles all shaders in a headless Chrome and compares buffer layouts with a desktop build's. It takes about a minute and a half from
scratch and needs neither Emscripten nor a graphics card. Most desktop changes reach the browser with the next build. What needs a hand:

- a shader edited where the converter edits it (`HOIST`, `PATCH` in `build_shaders.py`): the conversion stops and says so;
- a new Vulkan call, image format or storage format, or a stage with a buffer or sampler too many;
- a new pipeline (`warm.json`), a large new file (the pack is near itch.io's limit);
- a new look in a cloud or sky include that the phone shares: `SatelliteSim::kNewLook` gives such a setting its default of 0 on a phone.

## Publishing

```bash
python web/tools/pack.py web/build dist         # a static site, files deflated and named by checksum
python web/tools/pack.py web/build dist --zip   # also dist.zip, for itch.io
```

The pack holds both versions: one page that recognises a phone by itself, the full maps and the phones' own. It is just under
itch.io's 500 MB. Upload `dist.zip` as an HTML project with **SharedArrayBuffer support** ticked.
The host must send `Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp` for every page but `again.html`.
The pack's `_headers` file asks that of Cloudflare Pages and Netlify; on a host without such a file (GitHub Pages) a service worker,
`page/isolate.js`, adds them after one reload. The page also needs https.

Two inputs are not in git and have to be in the tree that is built: the satellite models' bake (`model_bake_cache.bin`, copied from beside a desktop
build's executable; `pack.py` stops without it) and the recorded storms (`assets/storms/storms.slib`, which
`web/tools/storm_library.py` ships without their finest level, 19.5 MB instead of 109). The phones' ASTC maps need `pip install astc-encoder-py archspec`.

## Where in the code

- `web/vkwgpu/`: `commands.cpp` (command lists, submits), `resources.cpp` (images, buffers, pipelines), `platform.cpp` (waits,
  tiles), `threads.cpp`, `window.cpp` (canvas, captured mouse), `touch.cpp`, `sound.cpp`, `video.cpp`.
- `web/tools/`: `build.py`, `build_shaders.py`, `check.py`, `pack.py`, `files.py` (what ships), `warm_list.py`, `phone_maps.py`.
- `src/simulations/SatelliteSimBootChooser.cpp`: `bootWait()`, `webHoldMode()`, `phoneFullTick()`.
- `src/Phone.h`, `src/PhoneInput.h`, `src/WebSound.h`: what the app and the page share.
