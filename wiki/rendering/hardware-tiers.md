# Weak-hardware tiers

How SAT LIGHT SIM scales down to old and integrated GPUs: why the full sky shader cannot run there, the two
small stand-in skies (Potato's and SKY_LITE) and what each drops, the build's size guard on them, the light tiers
Planetarium and Lite, how the graphics
presets select them (including the first-run choice and the step down after a crash), render scale
and its temporal upscaler, the automatic render scale, and the Vulkan limits the app needs compared with what
the specification guarantees. Player-facing preset advice is on
[Graphics settings](../using/graphics-settings.md).

## Why the full sky shader is too big

`shaders/sat_sky.frag` is about 6200 lines and compiles to one very large fragment function. The reference
weak machine is a 2015 MacBook Pro (AMD Radeon R9 M370X, GCN 1.0) running macOS 12 through MoltenVK, where
the full shader alone measured about 490 ms per frame: the whole frame.

The cause is the shader's **compiled size**, not any one feature:

- The register allocation is sized for the shader's largest path, whether or not that path runs. Peak register
  pressure collapses the number of wavefronts in flight, and with them the GPU's ability to hide texture-fetch
  latency.
- A knockout bit or a quality slider skips **execution**, not **code**, so no setting of the full shader fixes
  it.
- Particular terms are disproportionately expensive on that hardware: the Milky Way's equirect projection
  (`atan2` and `asin`) plus its panorama fetch, per-step noise in the atmosphere loop, and wide blur kernels.

The answer is to compile **smaller shaders**: a separate minimal shader, and a `SKY_LITE` variant of the full
one with whole blocks removed by the preprocessor.

## The two small skies

Both stand-ins bind through the same pipeline layout (`skyBgPipeLayout`) and descriptor set (`skyDescSet`) as
the full shader, each declaring only the bindings it reads, and both write the same unified depth. They are
selected in `recordDraw()` by a `debugDisableMask` bit, as pipeline swaps rather than in-shader branches:

| Tier | Bit | Pipeline | Shader |
|---|---|---|---|
| **Potato** | 262144 | `skyBgMinimalPipeline` | `shaders/sat_sky_minimal.frag`, its own file, about 260 lines |
| **SKY_LITE** | 524288 | `skyBgLitePipeline` | `sat_sky.frag` compiled with `-DSKY_LITE` → `sat_sky_lite.frag.spv` |

Bit 262144 wins if both are set. A log line in `satlight_log.txt` reports `MINIMAL`, `LITE (SKY_LITE)` or
`FULL sat_sky.frag` whenever the choice changes. On a light tier the full sky pipelines are not built at startup;
they are created the first time a full tier is selected, so a weak machine never compiles them just to start.

### Potato (`sat_sky_minimal.frag`)

A different renderer with the full sky's colours. It marches nothing:

- **One table holds the colours.** `potato_sky.comp` runs the full sky's own air (single and multiple scattering, ozone, city glow,
  airglow), exposure, white balance and tone curve for a 64 × 198 RGBA16F picture (`include/potato_sky.glsl` has its rows): the sky, the air in front of the
  ground, the sea, the light on the ground and the light of the cloud deck. It is baked again only when the Sun, the place or a
  setting has moved by a step that shows (`recordPotatoTable()`), and costs about 1 ms on an RTX 3070 Ti when it is. The minimal shader
  reads it once or twice a pixel. Over 512 clear views the mean colour difference from the full sky (CIE76) is 0.7 in the sky and 6.6 on the ground.
- **A smooth terminator.** The air's light in front of the ground falls by a factor of thousands within a few degrees at the
  day-night line, finer than the table's columns. The table holds it divided by the light of a column of air at the local Sun's
  height, and each pixel multiplies its own back, so the line is smooth from any height.
- **The eye's height** is the DEM at the observer, or sea level where the water map says water
  (`minimalEyeHeight()`), raised to the observer's height offset. It does not use the full shader's
  `observerEffHeight()`, whose lake levels and shore banking this flat Earth does not need, and it does not read
  the depth pass's ground (Potato skips that pass).
- **Ground**: the day map and the night map lit by the table, behind the table's air. Close to the ground it shows the day map's coarse
  colours, without materials, streets or relief. It binds and reads no city detail textures, and draws no procedural city
  lights or city light sprites (the sprites take their eye height from the depth pass).
- **Events and simulations**: Potato draws all event point sources every frame (rockets, re-entry fireballs, meteor
  heads, comet heads, Moon-base glints, supernova), comets with their tails, conjunctions, occultations, launches,
  re-entries, Starmind, and the full Kessler cascade ("The Sun's Fury", the May 2041 solar storm). It skips rocket
  plumes, wildfire smoke (`wildfireSmokeDrawn()` false; fire fronts, flames, embers, and light still draw), meteor
  streaks, and eclipses (neither the Moon over the Sun nor Earth's shadow on the Moon).
- **Clouds**: one flat deck that stands where the other modes have their low cloud (same map, drift, flow and cells), thin at its edges. It is
  lit like their distant cloud: a forward glow towards a low Sun, and the Moon by night. There is no middle or high cloud.
- **Ocean**: a read of the table, one noise tap for the slope and a sun glint.
- **Moon**: a textured disc. **Sun**: disc, corona and a lens flare. **Airglow**: in the table, with the full sky's patterns and heights.
- **Not drawn**: the Milky Way, volumetric clouds, aurora, real ocean waves, satellite meshes.

!!! warning "Invariant: the table is a copy kept in step by hand"
    `airMarch` in `potato_sky.comp` follows `sky_ap.comp`, its `finish()` the tonemap block of `sat_sky.frag`, and the deck's
    cover `cv2FarColumn`. Change them together. A new input of the bake also needs its line in the key of `recordPotatoTable()`, or the
    table goes stale.

The same table serves the phone's small sky shader ([The phone's picture](phone.md)).

The Milky Way does not fit this tier: a textured panorama drops the reference machine to about 2 FPS, and a
trig-free procedural band looks poor. The discrete star catalogue (point sprites) covers the night sky instead.

Potato also skips the half-resolution composite pass (`cloud_march.comp`): the minimal shader does not read it,
and every layer it would draw is knocked out. Its two targets are cleared once to "no cloud" (transmittance 1,
the no-cloud occlusion marker), because the point draws still read them for cloud occlusion.

### SKY_LITE

The full shader with everything that gives the ground relief or procedural detail removed by `#ifdef SKY_LITE`: no terrain
march, close-up ground, city plans, sea reflections, Milky Way, zodiacal light, satellite sky glow, cloud layers, aurora or noisy
airglow. It keeps the physical atmosphere with its tone curve, the day and night maps, and the green and sodium airglow in
closed form. Rocket plumes, wildfire smoke and environment probes are off with it. **No preset selects it.** It runs for a
Custom preset whose mask holds bit 524288, and as the cheap background under a photo's scene render.

### What the build enforces

A feature reaches a light tier through its compiled size, not only through what executes, so a runtime knockout
or an `if (false)` is not enough to keep it out: the call is still compiled into the variant. A new feature must
be `#ifndef SKY_LITE` in `sat_sky.frag`, left out of `sat_sky_minimal.frag`, and its CPU work skipped for those
presets. `cmake/CheckSpvSize.cmake` runs after each of the two compiles and fails the build (deleting the
`.spv`, so the next build checks again) when a variant passes its SPIR-V budget:

| Variant | Budget (`CMakeLists.txt`) |
|---|---|
| `sat_sky_lite.frag.spv` (SKY_LITE) | `SKY_LITE_MAX_BYTES`, 225 KB (230 400 B) |
| `sat_sky_minimal.frag.spv` (Potato) | `SKY_MINIMAL_MAX_BYTES`, 46 KB (47 104 B) |

Raise a budget only with a measurement on the target hardware. Compute shaders must also keep shared memory under
Metal's 32 KB threadgroup ceiling (`cloud_v2_resolve.comp` uses 28 416 B).

## Planetarium: Low without the clouds

Planetarium takes Low's row of the preset table and knocks out the cloud marches (32768, 16384), the clouds' shadow (256) and
what the clouds block of the beams (512), with cloud coverage 0. Everything else Low draws is there: streamed terrain,
imagery and [real streets](streamed-ground.md), waves, the aurora, the Milky Way, reflector beams and environment reflections on
satellites, at a 50% render scale with the sky TAA. Going from Planetarium to Low adds only the clouds and what belongs to
them: weather, launch plumes and wildfire smoke (`cloudlessOn()`, `launchPlumesDrawn()`, `wildfireSmokeDrawn()`).

- **Its own sky pipelines.** The full sky shader is compiled once more with `SKY_NO_CLOUDS` (`skyNoClouds()`,
  `display.sky_cloudless`, on, `settings.json` only), which leaves out the clouds' code. That saves 3-15% of the GPU frame.
- **Beams as quads.** Without the cloud march's light volume the mirror beams are drawn as quads that reach the ground.
- **The clouds' pipelines are not built** when the program starts on a tier without them (`cloudsDeferred`). The first switch
  to Low builds them in about 0.14 s from a warm cache.

GPU time in ms on an RTX 3070 Ti at 1600 × 900:

| View | Planetarium | Low |
|---|---|---|
| Alps by day | 3.23 | 4.78 |
| Los Angeles at night | 3.58 | 6.22 |
| orbit at 420 km by day | 2.95 | 7.02 |
| a lake at dusk | 3.87 | 6.28 |
| New York by day | 3.07 | 4.67 |

The CPU's part is 0.4-0.9 ms, against 2.2-5.8 ms on Low.

## Lite: Planetarium with the phone's clouds

Lite exists where the ground is streamed, on Windows and in the browser (`kHasLite`): its small sky reads the streamed
ground, and its clouds are drawn into that sky. Elsewhere the presets go from Planetarium to Low, and what would choose Lite chooses Low.

Lite is Planetarium's row plus the clouds, storms, rain, rocket plumes and mirror beams made for phones, drawn by their own
small passes and the phone's sky shader (`setLite()`, [The phone's picture](phone.md)). At 1600 × 900 on an RTX 3070 Ti it takes
1.1 ms on the ground and 3.1 ms at 400 km, where Low takes 5.3 and 5.9 ms. It is what "Full graphics" on the startup screen gives a
machine whose recommendation is a light tier (`recommendedFullPreset()`).

## Clouds, weather and events on the light tiers

Planetarium and Potato knock out the volumetric march (bit 32768), and with it nothing of the volumetric clouds runs:
`recordCloudsV2()` records only the weather cube's evolution. There is no march, resolve, or far cloud layer,
and no lightning pass, so no flashes, rain particles, thunder, or rain sound
(see [Weather](clouds/weather.md#with-the-volumetric-clouds-off)).

Planetarium and Potato expose only views they can draw:

- The Weather window displays a short notice instead of its tabs and runs nothing; its HUD button and Settings tab
  are dimmed, and Settings > Clouds (on Planetarium) and Settings > Launches carry notes explaining what is off.
- Watches and bookmark Go buttons whose target requires disabled visuals are disabled with the reason in their
  tooltip: Rainbow, Beam-lit Snow, and Typhoon bookmarks (volumetric clouds); the twilight-launch Watch (plumes); and on
  Potato also the Solar Storm bookmark, ordinary geomagnetic storm Watches and "Watch the aurora" (aurora), and solar
  and lunar eclipse Watches and bookmarks (no Moon over Sun or Earth shadow on Moon).
- **The Sun's Fury** (the May 2041 solar storm and Kessler cascade) runs identically on every preset—same prebake,
  collisions, debris, and re-entries, with zero reset on preset switches—and its Watch and "The Sun's Fury"
  bookmark stay enabled on every tier.
- **Photo mode's scene render and Live View** draw the landscape, clouds and sky through the full sky shader's
  sensor variant, which the two small skies do not have: on Potato `photoSceneBegin()` refuses with that reason and Live
  View stays off ([Photo mode](photo-mode.md)). Planetarium has both, without clouds.

## Presets

`applyGraphicsPreset()` (`src/simulations/SatelliteSimUI.cpp`) sets a knockout mask, the render scale and the
quality sliders. From the bottom up (Lite has Planetarium's column, with the phone's clouds and sky):

| | Potato | Planetarium | Low | Medium | High | Ultra |
|---|---|---|---|---|---|---|
| sky shader | Potato (262144) | full, compiled without clouds | full | full | full | full |
| render scale | 1.0 | 0.5 | 0.5 | 0.67 | 1.0 (0.8 in orbit) | 1.0 (0.8 in orbit) |
| volumetric clouds | off | off | on | on | on | on |
| aurora, red airglow, Reflect beams, ocean reflection | off | on | on | on | on | on |
| fog and dust, cloud shadow | off | off | on | on | on | on |
| terrain relief, streamed ground, real streets | no | yes | yes | yes | yes | yes |
| procedural terrain detail, shadows, materials, textures | no | yes | yes | yes | yes | yes |
| terrain raster mode (`terrain_raster`) | — | 4 (un-lifted true surface) | 4 (un-lifted true surface) | 5 (refined true surface) | 5 (refined true surface) | 1 (conservative seed + full march) |
| terrain fade end (km) | 100 | 400 | 400 | 600 | 900 | 3600 |
| land mirrored in water | no | no | no | yes | yes | yes |
| procedural city lights | no | yes | yes | yes | yes | yes |
| city light sprites | no | yes | yes | yes | yes | yes |
| satellite meshes | no | yes | yes | yes | yes | yes |
| sky TAA | off | on, upscaling | on, upscaling | on, upscaling | on (upscaling in orbit) | on (upscaling in orbit) |
| cloud march rate | (no march) | (no march) | adaptive, sparse when still; 4 × 4 orbit block | adaptive, sparse when still; 4 × 4 orbit block | full rate; 4 × 4 orbit block | full rate; 4 × 4 orbit block |
| cloud budgets (iters / light / growth) | — | — | 180 / 4 / 0.024 | 300 / 6 / 0.015 | 430 / 7 / 0.014 | 640 / 8 / 0.008 |
| clouds follow render scale | on | on | on | on | off (on in orbit) | off (on in orbit) |
| atmosphere view samples (min / max) | 6 / 20 | 6 / 96 | 6 / 96 | 6 / 96 | 6.5 / 160 | 16 / 256 |

High is the compiled-in defaults, the tuned look, at render scale 1.0: the volumetric clouds are marched at full
rate below 30 km and sized to the window (above 30 km, orbit render scale reduces the frame to 80% with clouds
following). The lighter presets turn on the cloud march's adaptive rate and its sparse grid when the view is still
(see [Temporal resolve](clouds/temporal.md)) and let the cloud and depth passes follow the render scale. Low
additionally enables fast paths across the cloud march (`cv2DeepLightT` 0.30, `cv2OpacityStopT` 0.06, direct
god-ray reads without the froxel pass), disables the cloud density clipmap (`cv2CdcSkip = 0`, saving 96 MB of VRAM),
halves `lightning` sub-rays/sub-columns, and staggers `sat_orbit` to alternating frames during still 1 × live
playback. Ultra keeps the cloud density clipmap and Sun shadow volume active across all time rates and clock jumps.
Changing the render scale or "Clouds follow render scale" by hand makes the preset Custom, since a named preset
re-derives them on every load.

Across the full presets, four backend optimizations cut per-frame work with no visual loss: pure dry-land tiles
dispatch the `TERRAIN_ONLY` sky-shader variant (`-DSKY_TERRAIN_ONLY`), compiling out the ocean block; `sky_ap.comp`
culls the limb band against the camera frustum; `cloud_v2_froxel.comp` is skipped when `sky_ap` + `sky_ap_limb` cover
the screen (< 1000 km) or above 60 km; and `sat_orbit` / `sat_flare` / `city_sprites` reuse cached GPU buffers when
paused and non-camera inputs are unchanged. Above 30 km (`full_rate_above_km`), the volumetric clouds march 1 ray per
4 × 4 block (`clouds_v2.sparse_block_orbit` 4) and keep the block while moving (`clouds_v2.sparse_block_orbit_moving` 1)
under the turn/jump/zoom gate (`clouds_v2.orbit_gate`). Near satellites (within 20 km, nearest 128 plus the ridden
satellite) are evaluated in double precision on the CPU so points and 3D models agree to sub-millimetre precision
and hold steady at any render scale (the [meshes](satellite-meshes.md#rendering-the-scene-meshes) are drawn at the
window's resolution with 4 × MSAA, outside the sky's render scale and temporal filter).

Low is Medium's look at half resolution: every effect on, with lighter march budgets, at render scale 0.5.
Potato is the only tier that switches off more than clouds. Its knockout mask holds terrain relief (1), ocean reflection (8),
red airglow (16), aurora (32), beams (128), cloud shadow (256), beam cloud block (512), the scene depth pass (1024), fog and
dust (2048), the beam ray loop (8192), the cirrus and volumetric cloud marches (16384, 32768), the sky-glow loop (65536) and
its own sky shader (262144), with cloud coverage 0.

Atmosphere scattering (bit 2) stays on even on Potato: on the reference machine it costs a few
milliseconds, and without it there is no sky gradient at all.

**Render scale stays 1.0 on Potato.** Below 1 the background takes an extra offscreen render
pass and a `vkCmdBlitImage` every frame. On MoltenVK each is another command-encoder boundary, which costs more
than the pixels it saves. The render-scale prepass therefore has no SKY_LITE or minimal variant, and the sky TAA is off with
both small skies (`skyTaaWanted()` excludes them).

**First run.** With no settings file, `recommendedPresetForDevice()` picks the preset from the Vulkan device:

| Device | Preset |
|---|---|
| MoltenVK on a non-Apple GPU (a Mac of the 2015 era: GCN 1.0 or Intel) | Potato |
| a discrete GPU with at most about 2 GB of device-local memory (2.25 GiB) | Planetarium |
| a discrete GPU with at least 5.5 GiB of device-local memory | High |
| any other discrete GPU | Medium |
| an integrated GPU, a CPU or a virtual device (Apple silicon included) | Planetarium |

The reference machine's R9 M370X is a discrete 2 GB part, which is why MoltenVK is tested first. The choice and
its reason are logged. The startup graphics chooser, when it is shown, offers Full graphics, Planetarium and
Potato with this recommendation marked. First-run hints (`src/simulations/SatelliteSimHints.cpp`, persisted via
`display.tutorial_done`) are the teaching path; when the opening ends on Planetarium or Potato (or after a startup
chooser pick or crash recovery leaving a light preset), a top-centre `GraphicsAutoNotice` banner holds for 20 s once
a session noting that clouds are off and suggesting Low under Settings > Display > Preset if the machine runs
smoothly.

**After an unclean exit.** A `session.lock` file in the user data folder is created at startup and removed on a
clean exit. If it is still there at the next launch, the previous session crashed or was killed, and the preset
steps down one tier (`crashRecoveryPreset()`): any full tier to Planetarium, Planetarium or Potato to Potato. A
short notice says so. When the startup chooser is shown, it pre-selects the next lighter mode instead.

## Render scale

"Render scale" (Display tab, 50-100%) shrinks the background: the sky, terrain and sea pass and, with "Clouds
follow render scale" on, the volumetric clouds and the terrain depth pass. Satellites, stars, planets, city
light sprites, satellite meshes (with 4 × MSAA) and the UI always render at full resolution.

- **The half-resolution compute passes follow it.** The scene depth (and its quarter-resolution seed), the cloud
  march targets and the clouds' screen images are sized by `computeHalfExtent()`: half of the **scaled** extent,
  so at 50% they march a quarter of the pixels they do at 100%. `recreateComputeScaledTargets()` rebuilds them
  when the extent changes and **blits the clouds' temporal history into the new size**, so a scale step does not
  restart the clouds from one noisy frame. The cloud march still filters its noise at the 100% pixel size
  (`cv2.motion.w` is the march pixel over the 100% pixel), so the cloud texture is kept, only softer. With
  "Clouds follow render scale" off these passes stay at half the window.
- **The sky TAA becomes a temporal upscaler.** With the full sky shader and "Temporal anti-aliasing" on,
  `sat_sky.frag -DSKY_TAA` renders into the top-left scaled part of its full-size input images (a dynamic
  viewport, so a scale change recreates nothing), jittered over 16 Halton (2, 3) phases in input pixels (8 at
  100%). `sky_taa.comp` builds this frame's estimate at each **output** pixel as a Gaussian (sigma 0.6 output
  pixels when still, widened to an input-pixel-width kernel in motion so upscaled views follow immediately without
  lagging or ghosting) of the 3 × 3 input samples at their jittered positions, and scales its blend weight by the
  nearest sample's Gaussian weight, so over the 16 phases every output pixel converges to its own value. The sky pass
  chooses its detail level for the output pixel (`CloudParams::skyLodScreenH`), so terrain textures and city
  patterns keep most of their full-resolution detail. It costs about 1 ms more than a plain stretch. See
  [Sky TAA](atmosphere-and-sky.md#sky-taa).
- **Orbit render scale.** Above 30 km eye altitude (turning off below 25 km), "Lower render scale in orbit"
  (`display.orbit_render_scale_on`, on by default) renders at `min(Render scale, Orbit render scale)` (default 80%;
  100% disables it) with clouds following that scale. Automatic render scale overrides it as a ceiling when enabled,
  and it is inactive on Potato, Planetarium, Lite, and HQ photo captures.
- **Without the TAA** (switched off, or on SKY_LITE and Potato) the background is rendered small and stretched to
  the window with `vkCmdBlitImage` (`recordPrePass()`).

Measured on an RTX 3070 Ti: at 1920 × 1009, Potato takes 1–3 ms GPU; at 1600 × 900 Planetarium takes 3.0–3.9 ms, Low takes 4.2–6.7 ms across ground, city, ocean, and orbit views, Medium 7.5–8.9 ms,
High 11.1–17.4 ms, and Ultra (Alps) 21.2 ms.

### Automatic render scale

"Automatic render scale" (`updateDynamicResolution()`, off by default) keeps the GPU frame under 90% of the
target frame rate's frame time; the CPU's share comes on top. It models the frame as 30% fixed cost plus 70%
that scales with the square of the render scale. When the smoothed GPU frame runs over budget it steps down as
far as the model says in one go (to a 5% step, no lower than "Lowest render scale"), then waits 0.75 s. It
steps up one 5% step at a time, at least 1.5 s apart, and only when the step is predicted to stay under 85% of
the budget, so it settles instead of oscillating. It pauses while an HQ photo is being rendered.

A moving view costs more than a still one (the cloud march leaves its sparse grid for full rate), so the scale
drops while the camera moves, and the temporal upscaler recovers the detail only once the view is still: a lower
scale reads softer in motion than in a still frame.

### Settings

| UI label (Display tab) | `settings.json` key | Default |
|---|---|---|
| Render scale | `display.render_scale` | 1.0 (the preset sets it) |
| Lower render scale in orbit | `display.orbit_render_scale_on` | on |
| Orbit render scale | `display.orbit_render_scale` | 0.8 (80%) |
| Automatic render scale | `display.dynamic_resolution` | off |
| Target frame rate | `display.dynamic_target_fps` | 60 |
| Lowest render scale | `display.dynamic_min_scale` | 0.5 |
| Clouds follow render scale | `display.clouds_follow_render_scale` | off (the preset sets it) |
| Temporal anti-aliasing | `display.sky_taa` | on |

## The hardware floor

Several of the app's needs sit above the Vulkan specification's **guaranteed minimum**.
`VulkanContext::logDeviceLimits()` logs the relevant limits at every launch and throws a named error when one is
short, so a report from a machine nobody has access to is answerable from its log.

| Limit | Guaranteed minimum | The app needs | Why |
|---|---|---|---|
| `maxPushConstantsSize` | 128 | **128** | the main push-constant blocks are exactly 128 bytes (checked in `pickPhysicalDevice()`) |
| `maxImageDimension2D` | 4096 | **14999** | the DEM is 14999 × 7500; GCN 1.0 and Metal allow 16384, so there is little headroom |
| `maxImageDimension3D` | 256 | **1024** | `aurora_noise.comp` bakes a 1024 × 16 × 256 volume |
| `maxComputeWorkGroupInvocations` | 128 | **256** | `local_size 16 × 16` in the cloud, scene-depth and blur passes |
| `maxComputeSharedMemorySize` | 16 KB | 28 416 B (checked) | `cloud_v2_resolve.comp` ring and box records (under Metal's 32 KB threadgroup ceiling) |
| `maxPerStageDescriptorSampledImages` / `Samplers` | 16 | **16** (base) / **23** (terrain clipmap) | `sat_sky.frag` base binds 16; the variants with the terrain clipmap add 7: its two images, the 3D `sky_ap` LUT, the pictures of the ground and the streets' three (`SatelliteSimTerrainClip.cpp`) |
| `maxPerStageDescriptorStorageBuffers` | 4 | **12** | `sat_orbit.comp`'s set (binding 11 is the Kessler buffer) |
| `maxPerStageDescriptorStorageImages` | 4 | **8** | `cv2MarchDescLayout` binds 8 (sparse/full march colour & depth, far layer, Sun/sky table bake target, beam volume, beam shafts); `sat_sky.frag` binds 4 (5 with `tdRasterT` in clipmap variants) |
| `pointSizeRange[1]` | 64 (with `largePoints`) | up to 1024 | glare sprites clamp to it, so they are smaller on hardware with a low limit |

!!! warning "Invariant: descriptor and shared-memory floors"
    The base `sat_sky.frag` set is at the Vulkan floor of 16 sampled images and 4 storage images; the variants
    with the terrain clipmap gate on `>= 23` samplers and sampled images, and the raster on `>= 5` storage images (`SatelliteSimTerrainClip.cpp`),
    falling back to procedural terrain and per-pixel atmosphere below that. The clouds v2 march set
    (`cv2MarchDescLayout`) binds 8 storage images (at MoltenVK's ceiling), and compute shared memory must remain
    below Metal's 32 KB threadgroup limit. New textures in the base sky shader must merge into an existing binding.

The storage-buffer limit is the realistic one to hit under MoltenVK, which maps storage buffers, uniform
buffers and vertex buffers into Metal's 31 per-stage buffer slots.

### The 128-byte push constant rule

Old AMD integrated parts report exactly the guaranteed 128 bytes of push-constant space. `SatDrawPC`,
`PointDrawPC`, `CloudMarchPC`, `SatOrbitPC`, `SatFlarePC`, `SkyTaaPC` and `GlarePC` each `static_assert` to exactly
128 bytes; smaller blocks (`FlareSourcePC`, 112 bytes) assert their own sizes.

!!! warning "Invariant"
    No push-constant block may grow past 128 bytes. When one needs another field, move per-frame-uniform data
    into the `CloudParams` UBO (its "push-constant relief" block) or another UBO, and keep the gate in
    `pickPhysicalDevice()` equal to 128. Raising that number would reject exactly the hardware the limit exists
    for. Fields that differ **between draws** within a frame (the point draws' `noTwinkle` and
    `manualTerrainTest`) are the only ones that must stay in a push constant.

### Device features

Two features the app uses are near-universal but not guaranteed: `largePoints` (point sprites larger than one
pixel) and `shaderStorageImageExtendedFormats` (RGBA8 storage images). They are checked before
`vkCreateDevice`, which would otherwise fail with `VK_ERROR_FEATURE_NOT_PRESENT` and no indication of which
feature is missing.

**Linear blit filtering** is a per-format optional feature. `VulkanContext::bestBlitFilter()` picks LINEAR or
NEAREST per format for both mipmap generation and the render-scale upscale; the upscale exists for weak
hardware, the least safe place to assume the feature. The sky TAA path additionally needs the swapchain to
support transfer-destination use (`swapTransferDstSupported`) and is skipped without it, falling back to the
plain stretch below 100%.

### VRAM

Video memory is the one limit not checked at startup. The shipped textures need roughly 500 MB of GPU memory
before mipmaps (8K day, night, cloud and Milky Way maps, plus the 14999 × 7500 DEM at about 112 MB on its own).
Nothing streams or downsamples them, against 2 GB on the reference machine. The per-satellite buffers are sized to
the loaded roster, about 100 bytes per satellite: on the order of 150 MB for the default roster of about
1.5 million satellites.

What the app can use is the operating system's **budget** for the process, not the card's size, and the budget
shrinks as other applications take memory: an 8 GB RTX 3070 Ti offers about 7.4 GB with the machine idle and
3.7 to 3.9 GB beside a video editor, a browser and a game launcher. An image created at the budget is placed in
system memory, and every pass that reads it slows several-fold. Three things keep that from sticking: the
frame-size targets are rebuilt once usage is clear of the budget, the driver pages allocations back by priority
where the device supports pageable video memory, and photo mode (the largest optional consumer, about 790 MB of
exposure layers plus a 256 MB sensor target for a 4096 × 4096 window) allocates on use, frees when its window
closes, and marks its images low priority. The mechanisms and the `vram` readout are in
[GPU conventions](../development/gpu-conventions.md#video-memory-budget).

## Where in the code

- `shaders/sat_sky_minimal.frag`; the `SKY_LITE` blocks in `shaders/sat_sky.frag`; `CMakeLists.txt` (the
  `SKY_LITE` compile and the SPIR-V budgets); `cmake/CheckSpvSize.cmake`.
- `src/simulations/SatelliteSimUI.cpp`: `applyGraphicsPreset()`, `recommendedPresetForDevice()`,
  `seedGraphicsPresetFromDevice()`, `crashRecoveryPreset()`, `buildGraphicsAutoNotice()`, the Display tab's render-scale rows.
- `src/simulations/SatelliteSimBootChooser.cpp`, `SatelliteSimHints.cpp`, `SatelliteSimWeatherWindow.cpp`,
  `SatelliteSimBookmarks.cpp`, `SatelliteSimSkyEvents.cpp`: startup chooser, first-run hints, light-tier gating.
- `src/simulations/SatelliteSim.cpp`, `SatelliteSimTerrainClip.cpp`, `SatelliteSimTerrainRaster.cpp`,
  `SatelliteSimCloudsV2.cpp`: the crash sentinel in `init()`, the sky pipeline choice in `recordDraw()`,
  `skyTaaWanted()`, `skyTaaInExtent()`, `recordPrePass()`, `recordSkyTaa()`, `computeHalfExtent()`,
  `recreateComputeScaledTargets()`, `updateDynamicResolution()`, clipmap/raster support gating, orbit sparse block.
- `shaders/sky_taa.comp`, `shaders/sat_orbit.comp`: TAA resolve, upscaling, near-satellite double-precision override.
- `src/VulkanContext.cpp`: `pickPhysicalDevice()`, `logDeviceLimits()`, the feature check, `bestBlitFilter()`.
- `src/simulations/SatelliteSim.h`: the push-constant structs and their `static_assert`s.
