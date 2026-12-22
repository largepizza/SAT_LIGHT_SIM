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
but it never touches the graphics card. `--trace 1` logs pipelines and frames, `--trace 2` times every pass.
A server must send `Cross-Origin-Opener-Policy: same-origin` and `Cross-Origin-Embedder-Policy: require-corp`.

`web/fonts/ui.ttf` must be a font that may be redistributed. Without it the local server lends this machine's UI font,
which must not be published.

## How it works

| Part | What it does |
|---|---|
| `vkwgpu/` | The Vulkan entry points the app calls, on `webgpu.h`. Command buffers are lists, replayed into WebGPU passes at `vkQueueSubmit`. |
| `include/vk_mem_alloc.h` | The few VMA calls the app makes. |
| `tools/build_shaders.py` | GLSL to WGSL with `slangc`, plus the edits below. The output keeps the `.spv` name and starts with `//!` records: the bindings, colour outputs and name the runtime needs. |
| `tools/check_shaders.js` | Compiles every converted shader in headless Chrome and prints its errors. |
| `page/` | `boot.js` gets the device and starts the app; `files.js` lists every runtime file at start and fetches each when it is first opened. |

The app's thread is the browser's main thread. Its blocking loop is kept: a wait (next frame, fence, thread, file)
suspends the WebAssembly stack and lets the page run (`vkwgpu/platform.cpp`).

What WebGPU lacks, and what stands in for it:

- **Push constants**: 256-byte slots of a uniform ring, group 3 binding 0. Binding 1 holds the viewport and draw numbers.
- **Points larger than a pixel**: six-vertex quads; an indirect draw's counts are converted first.
- **Combined samplers**: the sampler is a second binding, at texture binding + 200.
- **Images both read and written** (other than r32): the shader reads a copy, at binding + 400, refreshed before a
  dispatch when the image has changed.
- **A texture sampled and written by one dispatch**: the sampled half gets a stand-in (such shaders use only one of the two).
- **Indirect arguments in a buffer the dispatch writes**: copied aside first.
- **10 storage buffers a stage**: `sat_orbit.comp` has 12; one is bound as a uniform buffer and one shares another's buffer
  (`PATCH` in `build_shaders.py`, `joinBuffers` in `vkwgpu/resources.cpp`).
- **16 textures a stage**: the app's own fallback for such devices (no terrain clipmap); `mesh_deferred_light.comp` binds
  the two reflection probes that exist, not eight.
- **Textures past the device's 2D limit**: stored at half size.
- **Mapped memory**: a CPU copy, compared and sent before each submit; what shaders write into it is read back after.
- **Pipelines** are created when first used, all those of one submit in parallel.
