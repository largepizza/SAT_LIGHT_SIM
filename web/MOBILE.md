# Sat Light Sim on a phone

The browser build (README.md) with a phone's screen, fingers and memory. Branch `mobile-port`. First device: a Galaxy S22
(Android, Chrome).

## What it has to be (the owner, 2026-12-24)

- **Planetarium with its streamed terrain**, not a flat Earth: people compare the satellites with their own cities and with
  landmarks they know. Never fall back to the flat SKY_LITE sky without saying so.
- **Free flight and orbit**, with a complete set of touch controls, and looking around by turning the phone (gyroscope).
- **Menus that tuck away**: the sky has the screen; selecting and handling a satellite works with a thumb.
- Points of light as visible as on a desktop monitor.
- Portrait and landscape (a page cannot turn an iPhone's screen).

## Who fills in what

`src/Phone.h` is the contract. The desktop build with `SATLIGHTSIM_PHONE=2.75` in the environment and a window of
`2145x990` or `990x2145` is a phone-sized stand-in. Desktop behaviour without phone mode does not change.

## What a real phone said

Galaxy S22 (SM-S901U, Adreno 7xx, Chrome 159), 2026-12-24, the build before this branch (107f0b34), log
`E:/mobiletmp/phone/S22_run1_potato_old_build.log` on the owner's PC:

- BC textures are supported; `float32-filterable` is not. 48 textures and 16 storage buffers a stage, 2D 16384.
- Every pipeline of Potato's and Planetarium's rounds compiled in ~25 s (the big sky shader 25.4 s), except
  `sat_occlusion_heavy.comp`: `VK_ERROR_UNKNOWN`. It needs a stand-in or a smaller form.
- The tab is killed ("Aw, Snap!"), in Potato, three runs of three. Few pipelines or many makes no difference.
- With every step sent at once (`S22_run3_probe.log`): it dies among the satellite models with GPU textures 1321 MB, buffers
  231 MB, wasm 1067 MB and 526 MB of files in JavaScript, about 3.1 GB. On a PC the wasm heap goes from 1067 to 1752 MB just after.
  No sky was drawn.

The same phone with `mobile/boot`'s memory work (ee898a95), log `E:/mobiletmp/phone/S22_run4_boot_build.log`:

- **The tab stays alive**: 100 s of Planetarium, then 80 s of Potato. Graphics 1,377 MB (Planetarium) / 1,186 MB (Potato), program
  1,032 MB, JavaScript about 40-100 MB.
- **It drew no sky at all.** Every real frame was refused (`[Invalid CommandBuffer]`): the S22 has no `float32-filterable`, and
  the layer declares every sampled texture as filterable, R32F / RG32F / RGBA32F ones too. The page prints each distinct error
  once, so one line in the log means every frame. On the canvas the swapchain's last three loading frames ("Pipelines",
  "Satellite meshes", "Starting") went round, faster and faster as the frame rate rose. The frame times in that log are of refused
  frames and say nothing about the speed.
- **It reproduces on a PC**: `hide=float32-filterable` in the page's address (`run.js --q "phone=1&hide=float32-filterable"`):
  black captures. **Every phone test has to run with it.** The fix is on `mobile/boot`.
- From picking Planetarium to the first frame: 60 s (constellations 10 s, satellite meshes to "Starting" 27 s with no sign of
  life, of which the launches' prewarm 12.7 s on one thread; the first frame's five shaders 11 s).
- `graphics: recommended preset ...` is logged on every frame (`seedGraphicsPresetFromDevice`, by way of `recommendedFullPreset` /
  `deviceRecommendedBootMode`): find the caller in the interface and cache it.
- "Tried to spawn a new thread, but the thread pool is exhausted", at the first frame.
