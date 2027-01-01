# Rendering

This section describes how SAT LIGHT SIM forms an image: what each pass computes, how passes hand data to each
other, and the conventions they share. It is written for a graphics programmer. This page is the map: the
frame graph, the resolutions, and the shared conventions (frames, depth, units, exposure). The pages below it
cover each subsystem in depth.

## The image in one paragraph

The background is drawn by one large fragment shader, `shaders/sat_sky.frag`. For each pixel it traces the
view ray against the terrain (seeded by a lower-resolution depth pass), integrates single scattering through
the atmosphere up to the first surface, shades that surface, and composites the clouds over it. The clouds come
from a separate half-resolution compute pipeline that ray-marches a procedural density field and accumulates
it over time. Satellites close enough to resolve are meshes, lit in a deferred pipeline of their own and blended
over the background. Point sources (satellites, stars, planets, far city lights) are drawn over that as
additive sprites, depth-tested against it. A quarter-resolution bloom and full-resolution glare sprites go on
top, then the UI. [Photo mode](photo-mode.md) is a second image formed beside this one: a simulated sensor that
collects electrons over an exposure, shown in a viewfinder under the UI.

## The frame graph

Each frame is one command buffer recorded by `App::drawFrame()` (`src/App.cpp`), and the order of the passes in
it is fixed. Two frames are in flight: the CPU records a frame while the GPU still works on the one before, and
the GPU runs them one after another ([GPU conventions](../development/gpu-conventions.md#frames-in-flight)).

```mermaid
flowchart TD
  subgraph RC["SatelliteSim::recordCompute()"]
    MS["mesh scene pass<br/>(G-buffer, shadow maps, env probes) — full res"]
    TRR["terrain_raster (below 30 km) — sky res"]
    SDQ["scene_depth.comp quarter pass<br/>(above 30 km / raster off) — 1/4 res"]
    SDH["scene_depth.comp half pass<br/>terrain + mesh distance — 1/2 res"]
    ORB["sat_orbit.comp<br/>orbit, attitude, reflectance, beams"]
    BSM["beam_self_march.comp<br/>cloud occlusion per beam"]
    PH["photo exposure passes<br/>(only while the sensor exposes)"]
    CV2["recordCloudsV2()<br/>weather, far layer, lightning,<br/>march, resolve, sky_ap — 1/2 res / 3D LUT"]
    CM["cloud_march.comp + nlc_shell /<br/>smoke_layer / plume_shell"]
    ML["sharp reflections, then<br/>mesh_deferred_light.comp (lighting + resolve)"]
    STC["sky_tile_classify.comp<br/>(32x32 TAA stencil buckets)"]
    FL["sat_flare.comp (indirect)<br/>photometry of the visible list"]
    CS["city_sprites.comp<br/>far city lights appended"]
    FS["flare-source render pass — 1/4 res"]
    GF["glare_find.comp (meshes drawn only)"]
    GS["glare sprites — full res"]
    FB["flare_blur.comp x4 — 1/4 res"]
    MV["model viewer (optional)"]
    MS --> TRR --> SDQ --> SDH --> ORB --> BSM --> PH --> CV2 --> CM --> ML --> STC --> FL --> CS --> FS --> GF --> GS --> FB --> MV
  end
  subgraph PP["recordPrePass()"]
    PSC["photo scene render / Live View<br/>(only while photo mode asks)"]
    TAA["sky TAA: S8 stencil stamp +<br/>4-bucket sat_sky.frag, sky_taa.comp, blit"]
    LOW["or render scale &lt; 1:<br/>small sky target, blit"]
    PSC --> TAA
  end
  subgraph MP["main render pass (scene, then load pass for UI)"]
    BG["sat_sky.frag (or TAA depth restore)"]
    MC["mesh composite, orbital effects, comets"]
    PT["satellite points, stars, planet points &amp; discs,<br/>orbit lines"]
    BL["bloom + glare composite"]
    TC["lightning, rain particles"]
    EM["recordPreUiCopy(): seeing warp, clean copies,<br/>recordExposureMeter() (central 60%)"]
    PV["recordPostPreUiDraw(): photo viewfinder"]
    UI["renderPassLoad: UI"]
    BG --> MC --> PT --> BL --> TC --> EM --> PV --> UI
  end
  RC --> PP --> MP --> SC["recordScreenshotCopy()<br/>screenshots (HQ photo meter)"]
```

### Compute and offscreen work

| # | Pass | Writes | Resolution | Notes |
|---|---|---|---|---|
| 1 | `recordMeshScene()` → `SatMeshRenderer::recordScene()` | the mesh G-buffer (4× MSAA), true distance R32F, reflection G-buffer RGBA32UI, shadow maps | full | no lighting here; environment probe faces are rendered here too. The sharp mirror reflections (`recordDeferredReflections()`) and the lighting and resolve (`mesh_deferred_light.comp`) are recorded after the cloud passes (after row 8). See [Satellite meshes](satellite-meshes.md). |
| 2 | `recordTerrainRaster()` (`terrain_raster.vert/.frag`) | `seedDepthTex` R32F | sky | below 30 km eye height; rasterizes a polar grid around the observer as a conservative seed for half-res and full-res terrain marches. See [Terrain](terrain.md). |
| 3 | `scene_depth.comp`, quarter pass | `sceneDepthQImg` R32F, `terrainFrameBuf` (the eye's ground height) | ¼ | runs above 30 km or when the terrain raster is off |
| 4 | `scene_depth.comp`, half pass | `sceneDepthImg` R32F | ½ | seeded by the raster or quarter pass; takes the minimum with the mesh distance and encodes surface material in `.g`. See [Terrain](terrain.md). |
| 5 | `sat_orbit.comp` | compact visible list, beam list, beam glow dome | one thread per satellite | orbit, attitude, reflectance; appends visible satellites. Reuses cached buffers when paused and unchanged (staggered on alternating frames on Low at 1×). |
| 6 | `beam_self_march.comp` | per-beam cloud block altitude and opacity | one thread per beam | see [Reflectors and beams](../simulation/reflectors.md) |
| | `recordPhoto()` | the photo sensor's float32 target, in electrons | the sensor window | only while a photo exposure runs: stars, satellites, sky and image layers accumulate onto the sensor, outside the eye's image. See [Photo mode](photo-mode.md). |
| 7 | `recordCloudsV2()` | resolved clouds (½), far cloud layer (full), `skyApImg` 3D LUT | ½ / full / 160×154×96 | includes weather, Sun LUT, lightning, `sky_ap.comp` (skipping `cloud_v2_froxel.comp` below 1000 km when the volume covers god rays); see [Temporal resolve and the far layer](clouds/temporal.md). |
| 8 | `cloud_march.comp` + shell passes | `cloudMarchTargetA/B` RGBA16F | ½ (or full combine) | composites clouds, ground shadow, aurora, red airglow, lightning, rain drops and plume bricks; followed by `nlc_shell.comp`, `smoke_layer.comp` and `plume_shell.comp` |
| 9 | `sky_tile_classify.comp` | tile stencil commands + lists | 32×32 tiles | classifies screen tiles from `sceneDepthImg` into `SKY_ONLY`, `OCEAN_ONLY`, `TERRAIN_ONLY` and `MIXED_FULL` for Sky TAA |
| 10 | `sat_flare.comp` (indirect) | the finished visible list | per visible satellite | photometry: sky dimming, extinction, light pollution, sprite size, mesh hand-off |
| 11 | `city_sprites.comp` | appends to the visible list | 7 lattice levels | far city lights as point sources |
| 12 | flare-source render pass | `flareSourceImg` RGBA16F | ¼ | bloom seeds of the sprites, the Sun and the meshes |
| 13 | `glare_find.comp` | glint list | ¼ | only in frames that drew meshes |
| 14 | glare sprites (`glare.vert/.frag`, then the mesh glints) | `glareAccumImg` RGBA16F | full | the sharp rays, summed in float for the composite |
| 15 | `flare_blur.comp` ×4 | `flareSourceImg` | ¼ | narrow and wide Gaussians |
| 16 | `recordModelViewer()` | the viewer's target | window size | only with the satellite info window or 3D view open |

Photo mode adds two more offscreen renders at the head of `recordPrePass()`, both idle unless it asks for them:
the **scene render** (`sat_sky.frag -DSKY_SENSOR`, the landscape, clouds and sky as linear radiance into a
float32 target) and the **Live View** (the sensor's field rendered every frame for the viewfinder: its own scene
image, then its stars and satellites as points that read that image to hide behind terrain and cloud).

### Background, main pass and after

- **Sky TAA path** (default at render scale 1): `recordPrePass()` renders `sat_sky.frag -DSKY_TAA` offscreen
  with a sub-pixel jitter, resolves it against its history in `sky_taa.comp` and blits the result into the
  swapchain image. When the aerial-perspective + limb volume covers the screen (below 1000 km), a vertex-only
  stencil pass (`sky_tile.vert`) stamps the `SKY_ONLY`, `OCEAN_ONLY` and `TERRAIN_ONLY` tiles into an 8-bit
  stencil attachment (leaving `MIXED_FULL` from the stencil clear), and each non-empty bucket draws one
  fullscreen triangle with `VK_COMPARE_OP_EQUAL` and `-DSKY_AP_ONLY` (compiling out the per-pixel atmosphere
  raymarch loop). The main pass opens by restoring the depth (`taa_depth_restore.frag`).
- **Render scale below 1** (without TAA, or on light tiers): the sky renders into a smaller target and is blitted
  up into the swapchain.
- **Otherwise**: `sat_sky.frag` is the first draw of the main pass.
- **Main pass draw order**: background (or depth restore) → the satellite meshes' composite → the **orbital
  micro-effects** (`orbital_fx.vert/.frag`: a venting upper stage's cone and the glittering shards of a nearby
  collision, full resolution, tested against the hardware depth; see
  [Launch visuals](launch-visuals.md) and [The Sun's Fury](../simulation/kessler.md)) →
  [comet tails and comae](../simulation/comets.md) → satellite points → stars → planet points and
  [resolved planet discs](../simulation/sun-moon-planets.md) → orbit lines and reference circles → the bloom
  composite, which also adds the glare sprites' sum → lightning channels and post-TAA flash cloud light
  (`lightning.frag`) → rain/snow particles.
- **Before the UI** (`recordPreUiCopy()`): when anything needs the frame without the UI, the scene pass ends
  here. The optional screen-space atmospheric seeing warp (`turb_warp.frag`) runs, clean copies are taken (a
  video without the UI, the harness's settle probe), and with auto exposure active `recordExposureMeter()` blits
  the central 60 % of the image to 64 × 36, so UI panels cannot skew the meter. The UI then draws in
  `renderPassLoad`.
- **Photo mode's viewfinder** (`recordPostPreUiDraw()`): the stretched sensor image, letterboxed and opaque, is
  drawn after that copy and under the UI. The meter, the warp and a clean video therefore never see it, while
  the UI's panels sit on top of it and a screenshot without the UI still shows it.
- **After the pass**: `recordScreenshotCopy()` copies a pending screenshot (and runs `recordExposureMeter()` on
  HQ photos, which draw no UI).

Details of each of these are on [Atmosphere and sky](atmosphere-and-sky.md).

### GPU timestamp buckets

Settings → Performance → "GPU FRAME (ms)" reads a timestamp query pool of 14 slots
(`VulkanContext::kTimestampCount`). Each bucket is the time between two slots, so a bucket contains whatever
was recorded between them; three sub-interval buckets are split out of two of the others so the list still sums
to the total:

| Bucket | Contains |
|---|---|
| Scene depth | the terrain raster and both scene-depth passes |
| Env probes, Mesh scene | the environment probe faces; the mesh G-buffer pass plus the deferred lighting and resolve |
| Orbit compute | `sat_orbit.comp`, `beam_self_march.comp`, the photo exposure passes |
| Cloud march | all of `recordCloudsV2()` and `cloud_march.comp` |
| Sharp reflections | the meshes' mirror reflections |
| Flare compute | `sat_flare.comp`, city sprites, bloom source and blur, glare find and sprites, model viewer |
| Sky background draw | the sky shader only |
| Satellite + star draw | the mesh composite, orbital effects, comets, the point draws and the bloom composite **and**, on the TAA or render-scale path, the resolve and blit (that slot is written before them) |
| UI overlay | the pre-UI copy and meter, the photo viewfinder, the UI |

Measuring and the knockout bits are covered in [Profiling](../development/profiling.md).

## Resolutions

Everything except the sky's own render target follows the **swap extent**. Render scale shrinks only the sky
pass.

| Size | Images |
|---|---|
| full | swapchain and depth, mesh scene targets, far cloud layer, sky TAA colour, depth and histories, the glare sprites' sum (`glareAccumImg`) |
| its own | the photo sensor's target and layers: the instrument's sensor window, up to 4096 × 4096, independent of the window size |
| sky | `seedDepthTex` R32F (terrain raster seed) |
| ½ = ⌈W/2⌉ | `sceneDepthImg`, every clouds screen image, `cloudMarchTargetA/B` |
| ¼ = ⌈W/4⌉ | `sceneDepthQImg`, `flareSourceImg`, its scratch image |
| fixed | `skyApImg` (`160 × 154 × 96` 3D RGBA16F aerial-perspective + limb LUT) |

!!! warning "Invariant"
    `sceneDepthImg` and the half-resolution cloud targets have **identical dimensions**: half the swap
    extent, independent of render scale. The cloud passes read the depth 1:1 with `texelFetch` at their own
    invocation ID, and the sky pass's joint-bilateral upsample indexes both with the same texel coordinates.
    Sizing one of them differently breaks both without any error.

A consequence: at render scale below 1 the depth and cloud passes do not shrink, so their relative cost
rises. At 50 % the depth pass marches terrain at the same pixel count as the sky pass itself.

## Shared conventions

### Coordinate frames

- **Observer ENU.** Most shaders work in the observer's east-north-up frame with the Earth's centre at the
  origin, so the eye sits at `(0, 0, R_EARTH + h_eye + 2 m)` (`observerPos()` in `shaders/include/terrain.glsl`).
  The ENU basis in ECEF is rebuilt per shader from `obsECEFDir`.
- **ECEF** is used for anything fixed to the Earth: textures, the DEM, procedural lattices.
- **The drifted cloud frame.** The weather map rotates about the Earth's axis by a phase that is a pure
  function of sim time; every cloud read happens in that frame. See [The cloud field](clouds/field.md).
- **The eye height** is the detailed ground under the observer (`terrainFrameBuf`, written by
  `scene_depth.comp`), the same value in every pass that produces or consumes a distance.

How sim time maps to the Earth's rotation and the sky is on
[Time and reference frames](../simulation/time-and-frames.md).

### Precision rules

!!! warning "Invariant: no absolute ECEF position in float"
    A float position on the Earth's surface resolves about 0.5 m, and noise read at such coordinates swims and
    stretches. Every procedural lattice (terrain detail, erosion, cloud noise, city layouts, sea waves, rain)
    is **anchored at the observer**: the CPU computes, in double, the observer's sea-level point as an integer
    lattice cell plus a fraction, and the shader adds only a local offset. Lattice periods are powers of two,
    or divide the anchor cell, so nothing jumps when the observer crosses a cell.

- **Cancellation-free geometry.** `raySphere()` forms \( c = (|o| - r)(|o| + r) \) instead of
  \( |o|^2 - r^2 \); altitude above the sphere is computed from an observer-relative offset.
- **Never read a displacement, or anything multiplied up by a large factor, from an 8-bit
  hardware-filtered texture.** Hardware bilinear filtering uses 8-bit sub-texel weights, so the result moves
  in steps. Such fields are analytic or filtered by hand in float.

!!! warning "Invariant: never store a distance in a half-float"
    The RGBA16F maximum is 65 504. Distances live in R32F images, or in an RGBA16F channel only as
    **kilometres** (the cloud occlusion alpha). A near-horizon cloud distance in metres overflows to infinity.

### Two depth representations

| | Where | Encoding | Written by | Read by |
|---|---|---|---|---|
| **Shared scene depth** | `sceneDepthImg`, ½ res R32F | linear metres along the view ray to the first terrain, sea or mesh surface; `kNoSurfaceT` = 1e30 for sky | `scene_depth.comp` | every cloud ray (clamps to it), beam march, `cloud_march.comp`, the sky pass (seeds its own march, joint-bilateral weights), flare sources, manual point tests |
| **Unified hardware depth** | the main pass's depth attachment (D32) | \( d = \log_2(t / 1\,\text{cm}) / \log_2(10^9\,\text{m} / 1\,\text{cm}) \), clamped to 0.99999; compare LESS; cleared to 1 | `sat_sky.frag` (`gl_FragDepth`) or the TAA depth restore, then the mesh composite | the hardware depth test of the orbital effects, points, stars and planets |

The log encoding (`sceneDepthFromDistance()` in `shaders/include/depth.glsl`) spans 1 cm to \(10^9\) m and
resolves about \(1.5 \times 10^{-6}\) of the distance anywhere in a D32 float attachment, so a mesh in follow
mode and the Earth's limb from orbit share one buffer.

The sky pass writes, in priority order: its full-resolution terrain hit, else the sea or far-land hit, else
the distance of an opaque cloud; else, on the Moon's disc, the Moon's distance. The mesh composite then writes
a mesh's distance where the mesh covers half the pixel or more. Satellite sprites test at their own range, stars and planets at `kDepthFar` (just in front of the
cleared 1.0). No point pipeline writes depth. So one rule holds everywhere:

> A surface hides a point only if it is nearer than the point.

A satellite in front of the Earth seen from orbit stays visible; one behind a mountain does not; a star is
hidden by everything, including the Moon.

The mesh renderer uses its own **infinite reverse-Z** depth internally (depth = 2 cm / distance, compare
GREATER); it hands its result to everyone else as an R32F true distance.

### Radiance units

- **Sky, clouds and surfaces** are physical-style radiance with `SUN_INTENSITY` = 1, before exposure.
  Surfaces use the terrain convention, **π × radiance per unit solar irradiance**: a sunlit white Lambertian
  face reads albedo × cos. Satellite meshes use the same units, which is what lets them sit in the sky pass's
  composite unchanged.
- **Display-space terms** (the Milky Way, zodiacal light, the Moon's glow, the Sun's disc and glare, the lens
  flare) are added after the tonemap, multiplied by the global exposure scale.
- **Point sources** carry **effectFlare** units: 0.008 is magnitude 6. The shared point-spread model maps an
  apparent magnitude to a drawn Gaussian. See [Points, bloom and glare](points-bloom-glare.md).

### Exposure and tonemap

Exposure is decided once and applied at the end of `sat_sky.frag`:

\[
E = \operatorname{mix}(20,\ 1.8,\ \text{dayness}^{0.4}) \cdot 2^{\,\text{EV}_\text{user} + \text{EV}_\text{auto}},
\qquad \text{dayness} = \operatorname{clamp}\!\left(\frac{\sin(\text{Sun elevation}) + 0.2}{1.2}\right)
\]

The tonemap defaults to AgX (with an exponential-to-long-shoulder curve as the alternative). The auto-exposure
offset comes from metering the pre-UI frame (`recordExposureMeter()`): daytime stop-down, night stop-down near
active Reflect beam sites, gentle upward dark-adaptation in dark scenes, and an orbit spot meter on the lit Earth.
The global exposure term \(2^{\text{EV}}\) also shifts the point sources' reference magnitudes and scales the Milky
Way, so everything on screen agrees. Full detail: [Atmosphere and sky](atmosphere-and-sky.md#exposure).

### Memory and startup

- **VulkanMemoryAllocator (VMA)**: all GPU buffers and images in `VulkanContext` (`src/VmaImpl.cpp`) sub-allocate
  through VMA with `VK_EXT_memory_budget` when supported.
- **Pre-mipped BC7/BC4 textures**: `TexBakeTool` (`src/BcTexFormat.h`) bakes seven static textures (Earth day,
  night, clouds, city day/night detail, terrain materials, planet maps) into `.slbc` files with embedded CPU
  previews; `VulkanContext::loadSlbcTexture()` falls back to `.jpg`/`.rgba8` if BC compression is unsupported.
- **Lazy targets and pipelines**: volumetric cloud pipelines/volumes (`ensureCloudsV2Full()`), beam light
  volumes (`ensureCv2BeamVol()`), dust march pipelines, 3D noise lobe variants, `SatMeshRenderer` scene targets,
  `turbFrameImg`, `skyApImg` (`ensureSkyAp()`) and everything photo mode owns allocate on first use, keeping
  light tiers lean. The Sky TAA stencil-bucket pipelines are built during the load where the first frame would
  need them, and again by `recordSkyTaa()` after anything that drops them.
- **The video-memory budget** moves with the other applications on the machine, and an image created at the
  budget lands in system memory; what the app does about it is on
  [GPU conventions](../development/gpu-conventions.md#video-memory-budget).
- **Parallel pipeline creation and model cache**: compute pipelines compile in batches
  (`makeComputePipelinesBatch()`), and baked satellite models load from `model_bake_cache.bin`.

### How the subsystems meet

| Producer | Consumer | Through |
|---|---|---|
| terrain (`scene_depth.comp`) | clouds | `sceneDepthImg`: every cloud ray ends at the surface |
| meshes | depth, clouds, beams, sky | the mesh distance is min'd into `sceneDepthImg`; the lit, resolved meshes are blended over the background in the main pass, and the sky pass reads the mesh distance only to hide the Sun's glare behind a mesh |
| clouds | terrain and sea | `cloudMarchTargetB.a`: sun transmittance from the surface point (the ground shadow) |
| clouds | sky composite | `cloudMarchTargetA`: cloud light + a signed-km distance; `B.rgb`: transmittance |
| clouds | points | `cloudPointVisibilityAt()`: per-texel distance and transmittance against the point's range |
| clouds | Sun disc, lens flare, Sun bloom | `cloud.sunCloudT`: the eye's eased transmittance toward the Sun |
| `sat_orbit.comp` | clouds, sky | Reflect beams: per-beam occlusion, cloud light, shafts, ground spots |
| `sat_flare.comp` | sky | the 64-bin sky-glow histogram and the ocean-glint list |
| atmosphere | clouds | the cloud march takes no airlight of its own; the sky pass adds the air in front of each cloud |

## Shader headers

Shared code lives in `shaders/include/` and is compiled with `glslc -I`. Every shader depends on every header,
so editing one rebuilds all shaders.

| Header | Holds |
|---|---|
| `common.glsl` | constants (`R_EARTH`, `R_ATMOS`, scattering coefficients and scale heights, `SUN_INTENSITY`, `kNoSurfaceT`), `raySphere()`, phase functions |
| `cloud_params.glsl` | the `CloudParams` UBO: every per-frame uniform the sky and cloud passes share |
| `depth.glsl` | the unified log depth |
| `atmosphere.glsl` | line-of-sight extinction (Chapman columns) |
| `darksky.glsl` | the dark-sky visibility model for the Milky Way and zodiacal light |
| `eclipse.glsl` | the Moon's shadow per point |
| `point_style.glsl` | the shared point-spread model |
| `glare.glsl` | the glare sprite profile and its push constants |
| `glint_list.glsl` | the mesh glint list |
| `cloud_occlusion.glsl` | how a point source is hidden by cloud |
| `terrain.glsl`, `terrain_detail.glsl`, `terrain_clip.glsl` | the DEM, the height function, clipmap and the terrain march |
| `clouds_v2.glsl`, `clouds_v2_params.glsl`, `clouds_v2_samplers.glsl`, `clouds_v2_low.glsl`, `clouds_v2_layers.glsl` | the cloud field, parameters, sampler bindings, weather helpers and multi-layer evaluation |
| `cloud_lightning.glsl`, `beam_cloud_lights.glsl`, `reflect_beam.glsl` | lightning, god rays, multiple scattering and Reflect beam optics |
| `sky_ap.glsl`, `sky_atmos.glsl` | the 3D aerial-perspective + limb LUT and shared atmosphere step/shadow helpers |
| `sat_mesh_common.glsl`, `earth_env.glsl` | the mesh renderer's buffers and its analytic Earth fallback |
| `orbital_fx.glsl` | the orbital micro-effects' buffer of vents and collisions |
| `sensor_psf.glsl`, `sensor_sun_flare.glsl`, `sensor_image_sample.glsl` | photo mode: the telescope's point-spread function on the sensor, the Sun's flare, sampling an image layer |

!!! warning "Invariant"
    `GpuCloudParams` in `src/simulations/SatelliteSim.h` is a hand-maintained mirror of `cloud_params.glsl`.
    A field appended in different positions in the two files keeps the total size, so it compiles and every
    later field silently reads its neighbour. Run `python tools/check_cloud_params.py` after touching either.
    See [GPU conventions](../development/gpu-conventions.md).

`sat_sky.frag` is compiled across plain, clipmap (`-DTD_CLIPMAP -DSKY_AP_TEX`), `SKY_TAA`, stencil-bucket
(`SKY_ONLY`, `OCEAN_ONLY`, `TERRAIN_ONLY`, `MIXED_FULL` with `-DSKY_AP_ONLY`), `SKY_LITE`, `SKY_ENV`,
`SKY_ENV SKY_REFL` and `SKY_SENSOR` (photo mode's scene as linear radiance, plain and clipmap) variants,
alongside the separate Potato shader `sat_sky_minimal.frag`. Shader builds run a
targeted `spirv-opt` pass that eliminates dead code and simplifies CFG/SSA while omitting exhaustive function
inlining. The variants are described on [Atmosphere and sky](atmosphere-and-sky.md#shader-variants) and
[Weak-hardware tiers](hardware-tiers.md).

## Reading the rest of this section

| Page | Covers |
|---|---|
| [Atmosphere and sky](atmosphere-and-sky.md) | `sat_sky.frag` as compositor: scattering, the cloud composite, Sun, stars, Milky Way, exposure, tonemap, sky TAA |
| [The Sun as an object](refraction.md) | refraction, mirages and turbulence near the horizon, the Sun's disc and glare |
| [Clouds](clouds/field.md) | the density field, the march, the temporal resolve and far layer, weather |
| [Storms in the cloud field](clouds/storms.md) | the storm types (recorded, towers, mixed, simple), anvil shields, cyclones and tornadoes |
| [Terrain](terrain.md) | the height function, the terrain march and its seed pyramid, land shading |
| [Streamed ground](streamed-ground.md) | real elevation, satellite pictures and streets fetched near the eye, and what is corrected in them |
| [The sea](sea.md) | waves, sea state, shore, reflections |
| [Reflections in water](water-reflections.md) | the night sky, land, lights and satellites mirrored in calm and rough water |
| [Cities, farms and solar parks](cities.md) | procedural ground detail and night lights |
| [Aurora and airglow](aurora-airglow.md) | emissive upper-atmosphere layers |
| [Moon and eclipses](moon-and-eclipses.md) | the Moon's disc and both kinds of eclipse |
| [Meteors](meteors.md) | meteor showers, fireballs, bolides and persistent trains |
| [Noctilucent clouds](noctilucent-clouds.md) | the mesospheric ice clouds at about 83 km, fed by background water vapour and rocket exhaust |
| [Points, bloom and glare](points-bloom-glare.md) | point sprites, the shared PSF, bloom, glare |
| [Satellite meshes](satellite-meshes.md) | the mesh renderer, environment probes, mirror reflections, the model viewer |
| [Launch visuals](launch-visuals.md) | rocket plumes and flames, engine light on clouds and ground, pad smoke, pad and ship meshes and lights |
| [Photo mode: the GPU side](photo-mode.md) | the float32 electron target, point and streak splats, the scene render in physical units, the Sun's disc and flare, Live View, the viewfinder, the cost in time and video memory |
| [Telescope PSF](telescope-psf.md) | the image a point of light makes after the instrument's pupil, the atmosphere and the pixels, and how the sensor draws it |
| [Deep star catalogue](deep-star-catalogue.md) | the Gaia star tiles, the statistical faint-star fill, and the deep-sky objects drawn as physical emission |
| [Nebula emission layers](nebula-layers.md) | calibrated emission-line images of the bright nebulae and how an exposure puts them on the sensor |
| [Weak-hardware tiers](hardware-tiers.md) | Potato, Planetarium and Lite, the Vulkan limits the app needs |
| [The phone's picture](phone.md) | the small sky, cloud, storm, plume and beam passes of the phone version and the Lite preset, and how its work is cut into short pieces |

## Where in the code

- `src/App.cpp`: `App::drawFrame()`, the frame skeleton.
- `src/VmaImpl.cpp`, `src/BcTexFormat.h`: VMA allocator integration and `.slbc` BC7/BC4 texture container.
- `src/simulations/SatelliteSim.cpp`: `recordCompute()`, `recordPrePass()`, `recordDraw()`,
  `recordExposureMeter()`, `recordScreenshotCopy()`, `recordMeshScene()`.
- `src/simulations/SatelliteSimCloudsV2.cpp`: `recordCloudsV2()`, `ensureSkyAp()`.
- `src/simulations/SatelliteSimSkyTiles.cpp`: `createSkyTileResources()`, stencil-masked Sky TAA buckets.
- `src/simulations/SatelliteSimTerrainRaster.cpp`: `recordTerrainRaster()`.
- `src/simulations/SatelliteSimPlumeShell.cpp`: `recordPlumeShell()`.
- `src/simulations/SatelliteSimOrbitalFx.cpp`, `shaders/orbital_fx.vert/.frag`: `recordOrbitalFx()`.
- `src/simulations/SatelliteSimPhoto*.cpp`: `recordPhoto()`, `recordPhotoScene()`, `recordPhotoLive()`,
  `recordPhotoView()`; `SatelliteSim::recordPostPreUiDraw()` in `SatelliteSim.cpp`.
- `src/simulations/SatelliteSimVideo.cpp`: `recordPreUiCopy()`.
- `src/VulkanContext.h`: the timestamp slot table.
- `shaders/include/depth.glsl`, `shaders/include/common.glsl`: the shared conventions.
