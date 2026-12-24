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

## The picture

- **Points of light** are drawn in the eye's pixels. A phone's pixel is ~0.63 arcmin at 30 cm, a monitor's ~1.5 at 60 cm:
  `SatelliteSim::pxScale()` = `phone::density()` / 1.2 in steps of 0.05 (2.3 on an S22), automatic, or set in
  Settings > Photometry ("Point scale (0 = by screen)", `photometry.point_screen_scale`, 0 = automatic). It scales the points' sigmas, the bloom's
  and glare's buffers, the planets' discs, the water's streaks and the orbit lines (quads: WebGPU's lines are 1 px). Peaks
  stay, so a magnitude has its look and its light per solid angle of sight: 54 stars at 2.3 against 1, median ratio
  1.02. Anything new that is a size in pixels takes `pxScale()`.
- **City sprites** would cover the city 2.3^2 times over: 1/2.3 of them stand, each at 1/2.3 of its light
  (`city_sprites.comp`). Los Angeles' ground is then 9% brighter than at scale 1 (57% without).
- **The background** renders at `display.render_scale` (0.4 in Planetarium's row, 0.25 - 0.5 automatic) into images of 65%
  of the screen (`skyTaaOutWanted`: 1.5 / 2.3), where the temporal resolve works, and is stretched to the screen; points, glare and the interface have every
  pixel. A step of the scale moves a viewport: nothing is made again.
- **Automatic resolution** (`updatePhoneResolution`): the median GPU time of 24 frames against 80% of the frame at 30 fps.
  Without GPU timers the browser's is the time from a submit to its end, less what waited before it (`vkw_gpu_ms`). A
  step up that has to be taken back doubles the wait before the next try. At the lowest scale and still over: the satellites'
  positions every second frame.
- **Field of view**: the setting is the SHORTER side's. A turn of the phone keeps the focal length in pixels, so nothing
  changes size; upright, the long side shows more. Every view that sets `camera.fovYDeg` goes through `viewFov()`.
- **Shaders without the clouds** (`-DSKY_NO_CLOUDS`, `skyNoClouds()`): the big sky, the half-size composite. The same picture (block means
  within the noise of two captures of one shader, eight views), 5-22% less sky time on an RTX 3070 Ti; compiling
  takes as long (17-33 s against 19-35 on one PC under load, 3 of each). New cloud code in `sat_sky.frag` or
  `cloud_march.comp` goes inside `#ifndef SKY_NO_CLOUDS`; what is drawn without clouds must not. In the browser a phone has
  one sky shader for every tile (`skyTilesEnabled`): `boot.js` renames `warm.json`'s and `first.json`'s lines.
- **Heat**: 30 fps by the display's own frames (`vkw_frame_interval`), 20 after 8 s untouched at real time, 10 paused, none
  while the page is hidden. The haze volume is kept up to 7 frames while eye, view and Sun stand still.
