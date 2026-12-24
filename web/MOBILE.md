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

## Memory

A phone's browser gives a page no error when it uses too much: the tab is gone, with a grey face. The S22 (8 GB) took the
page away at about 3.1 GB of its own account (graphics 1,550, program 1,070, files and JavaScript 530 MB), in the step where
the program's memory jumped by 700 MB. So the peak counts, and the start is where it is.

**What a start holds**, MB. "Page" is the page process's working set in Chrome on Windows, "program" the wasm memory (it never
shrinks: only its peak counts), "graphics" the runtime's own account of textures and buffers. None of it is a phone's
number: Android shares and counts differently.

| | page, peak | program | files + JavaScript, peak | graphics | account: peak, later |
|---|---|---|---|---|---|
| **Software adapter, 990x2145: no streamed terrain** (too few textures) | | | | | |
| Potato, before, no BC | 3,230 | 2,047 | 1,330 | 1,680 | 5,030, 4,400 |
| Planetarium, before, no BC | 3,215 | 2,047 | 1,500 | 1,665 | 4,910, 4,080 |
| Planetarium, before, BC | 2,718 | 1,688 | 1,440 | 1,346 | 4,040, 3,090 |
| Potato, phone | 1,415 | 895 | 330 | 797 | 1,810, 1,750 |
| Planetarium, phone, BC | 1,418 | 895 | 440 | 787 | 1,780, 1,740 |
| Planetarium, phone, ASTC instead | 1,449 | 927 | 380 | 788 | 1,810, 1,760 |
| Planetarium, phone, neither (.jpg) | 1,424 | 995 | 390 | 866 | 1,930, 1,920 |
| **A real card, 1080x2126, streamed terrain and streets, a tour of six places** | | | | | |
| Planetarium, before, BC | (not read) | 1,724 | 1,130 | 2,006 | 4,850, 4,110 |
| Planetarium, phone, BC, at the first view | 1,192 | 903 | 290 | 1,027 | 2,020 |
| the same, after the tour, with models seen | 1,705 | 1,032 | 680 | 1,340 | 2,630, 2,500 |
| the same, 10 s after the last model | 1,180 | 1,032 | 40 | 1,145 | 2,210 |

"Account" = program + files + JavaScript + graphics, the sum the phone's own log gives. Aimed at was 1.2 GB
settled and 1.6 at the peak; it is not reached: 2.0 to 2.6 with the streamed terrain. The old build died at 3.1 by the same account.

**What makes it so** (a change that undoes one of these is felt on a phone only):

- `Sat.phone` (`page/diag.js`) is known before the program starts; `phone::active()` reads it. 192 MB of wasm memory at the
  start instead of 768, 14 workers instead of 36, 4 threads a burst instead of 8, 2 pipelines compiled at a time.
- **The phone's own maps** (`tools/phone_maps.py`, part of `build.py`; nothing committed): `phone/` lies over the app's files on a
  phone, one mip level smaller (elevation 7,500 wide: the streamed tiles have the detail); `phone.astc/` over that on a device
  without BC textures. The ASTC set needs `pip install astc-encoder-py archspec`. Streamed pictures of the ground are packed
  while running, BC7 or ASTC 4x4 (`SatelliteSimGroundImagery.cpp`: `giBc7`, `astcBlock`). The S22 has BC.
- **Reserving is using** in wasm: no memory is only address space. A `reserve()` for the worst case is a leak here (Kessler's
  5 million pieces were 560 MB). `satOrbits`, the pool and the staging buffers grow by what is asked for.
- **A table the shaders read is not kept on the CPU** (occlusion masks: file, map, types, shadow copy were four of them).
- **Uploads go in pieces**: 4 MB in the app (`VulkanContext::uploadBuffer`), 8 MB in `vkwgpu` (`putBuffer`, `putTexture`), and a
  wait for the card every 16 MB, or the graphics process holds a second copy of everything at once.
- Files: three at a time, 32 MB in flight, dropped from memory a second after they are closed.
- The roster and Kessler's world are made once, not twice (`applyConstMitigation` before `buildOrbits`).
- Models at their full-resolution targets (4x MSAA, 200 MB at 1080x2126): made when the first model is in view, given back
  after 10 s without one (`meshIdleS`). A reflector 1.5 pixels wide in the sky counts as one.
- `sat_occlusion_heavy.comp` is not built on a phone: the S22's driver fails on it. Its types take the ordinary shader.
- The launches' first 4,888 batches are built behind the running app, the most urgent first, not during loading.
- The noise volumes are 96^3, the clouds' weather cube 512: a cloud mode chosen on a phone is coarser. Not tested on one.

What is left, largest first (graphics, MB): models' targets 201 while one is in view, terrain clipmap 132, screen-sized images ~130,
satellites' orbits 85, streamed heights 63, pictures 48, visible list 51, model buffers 48, streets 43, roads 41, masks 37.
In the program: orbits 151, launches 57, Kessler's roster 53. The next lever is the canvas: at 2/3 of the phone's pixels the
screen-sized images are 45% (~180 MB less with a model in view), at the price of sharpness.

**Switches in the address** (each works on a desktop): `phone=0|1`, `nobc=1`, `hide=feature,feature`, `limits=name:number,...`,
`heap=MB`, `workers=N`, `prewarm=N`, `maps=0` (the app's own maps), `diag=0|1`. `run.js --memlog --q "phone=1&nobc=1"` measures.

## When a start fails: the notes

`page/diag.js` writes each step as it begins to localStorage (step, seconds, memory, the shaders being built, the device and its limits).
If the last visit neither got through nor was left, the next one shows where it stopped before it loads anything, with **Copy
details**, **Start** and **Safe start** (Potato, one session). `?diag=1` always shows the last visit's notes, `?diag=0` never.
Nothing is sent. Tested by crashing a tab (DevTools `Page.crash`) in Chrome on Windows. In
a frame of another site (itch.io) the browser may refuse the copy: the text is then selected, for its own Copy.

## Trying it on a phone

On a cable, with USB debugging on: `node web/tools/serve.js`, `adb reverse tcp:8080 tcp:8080`, then `http://127.0.0.1:8080/` in the phone's
Chrome. The server listens to this computer only; an address after the port makes it listen on a network, where a phone would
refuse WebGPU without https. `chrome://inspect` on the computer shows the phone's console. A site online: README.md, "Publish".
