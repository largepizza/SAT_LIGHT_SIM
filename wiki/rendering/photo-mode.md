# Photo mode: the GPU side

How photo mode puts light on a simulated sensor: the float32 electron target, the point and streak splats, the
scene render in physical units and how it enters an exposure, the Sun's disc and flare, Live View, where the
photo view is drawn in the frame, and what all of it costs in time and video memory.

The physical model (electrons, instruments, sensor noise, the light account, the meter's rules, the display
stretch) is in [Photo mode: the physical model](../simulation/photo-mode.md). The player's guide is
[Photo mode](../using/photo-mode.md). The point-spread function, the deep star tiles and the nebula layers have
their own pages: [Telescope PSF](telescope-psf.md), [Deep star catalogue](deep-star-catalogue.md),
[Nebula layers](nebula-layers.md).

## The shape of it

Photo mode is a second, scene-referred output beside the eye's frame. Nothing in it passes through the eye's
display path (no eye point-spread function, no day or Moon suppression, no exposure mix, no tonemap): the
target holds **electrons per pixel per band**, and only the viewfinder shader is display-referred.

```mermaid
flowchart LR
  subgraph Points
    CPU[Stars, planets, comet heads,<br/>city lights: CPU, double] --> Q[Instance queue<br/>32 B per segment]
    ORB[sat_orbit.comp -DSAT_SENSOR] --> RB[Readback, pairing] --> Q
  end
  subgraph Scene
    SKY[sat_sky.frag -DSKY_SENSOR<br/>radiance in u] --> CPUIMG[CPU copy, + Sun flare]
    CPUIMG --> LAY[Image layers<br/>e-/s per target pixel]
  end
  Q --> SPLAT[sensor_splat or sensor_accum.comp]
  LAY --> ADD[sensor_image]
  SPLAT --> T[(Sensor target<br/>RGBA32F electrons)]
  ADD --> T
  T --> VIEW[sensor_view.frag<br/>viewfinder]
  T --> READ[Readback: camera, FITS]
```

There are two ways to see through the instrument:

| | Exposure | Live View |
|---|---|---|
| What it is | an integration over sub-steps into the sensor target | a preview redrawn every frame |
| Scene | its own render with the camera and gains taken over for 48 frames | drawn inside the eye's frame, from the eye's cloud images |
| Points | every catalogue source, with the instrument's PSF | the eye's star catalogue, planets, comet heads, satellites, as Gaussians |
| Resolution | up to 4096 px on the long side | up to 960 px on the long side |
| Sim time | stands still (stepped) or runs (live accumulation) | runs |

**It costs nothing until used.** `SatelliteSim::photo_` (`PhotoState`) is made by the first `sensor` harness
command or the first opening of the photo mode window, and its GPU objects by `PhotoState::ensureGpu()` on the
first `sensor use`, exposure or Live View frame. Until then every hook below returns at its first line.

### Where it sits in the frame

| Hook | Called from | What it records |
|---|---|---|
| `recordPhoto()` | `recordCompute()`, after the satellite statistics pass | the satellite sensor dispatches, then `PhotoState::draw()`: background grid, splats, image-layer adds into the target |
| `recordPhotoLiveSatSnap()` | `recordCompute()`, before `sat_flare.comp` | Live View's copy of the visible-satellite buffer |
| `recordPhotoScene()` | `recordPrePass()` | the scene render's frame, while one runs |
| `recordPhotoLive()` | `recordPrePass()`, after it | Live View's scene, meter blit and points |
| `recordPhotoView()` | `recordPostPreUiDraw()` | the viewfinder, into the swapchain pass |
| `photoPoll()`, `photoScenePoll()`, `photoLivePoll()` | the frame's update, outside command recording | finishing exposures, planning scene renders, reading the Live View meter |

`Simulation::recordPostPreUiDraw()` is called by `App` inside the swapchain render pass, after the pre-UI copy
of the frame and before the UI is recorded. The viewfinder therefore sits under the UI, appears in clean
screenshots, and is never seen by anything that reads the pre-UI copy: the eye's exposure meter, the turbulence
warp, the eye-hold copy and clean video.

## The sensor target

The target is one `VK_FORMAT_R32G32B32A32_SFLOAT` image (`kSensorFormat`), one band in R for a mono sensor or
three in R, G, B. It is at most 4096 px on its long side (`kMaxSide`): a *window* is a crop at native scale, a
*binned* target is the whole sensor at the smallest binning that fits. A 4096 x 4096 target is 256 MB. The image
stays in `VK_IMAGE_LAYOUT_GENERAL`, written by the exposure's passes and sampled by the viewfinder in the same
frame through explicit barriers. Pixel coordinates are continuous, (0, 0) at the top-left corner of the top-left
pixel, +y down, centres at +0.5; the projection is on the physical model page.

!!! warning "Invariant"
    The target, the scene image and every image layer are float32, never half-float. A dark sky is of the
    order of \(10^{-2}\) electrons per pixel per second and \(4\times10^{-9}\) u, and an exposure sums thousands
    of sub-steps; a half float's smallest step is \(6\times10^{-8}\).

### Accumulating: blend or compute

An exposure only ever adds. Additive blending on a float32 colour attachment is optional in Vulkan, so
`PhotoState::checkFormat()` asks the device once and logs the answer.

- **With blending** the target is a colour attachment. `draw()` opens its render pass (load, additive
  `ONE, ONE`) and draws the background grid, then one instanced draw of the frame's splats, then the image-layer
  quads.
- **Without it** (`PhotoState::gpuCompute`) the target is a storage image and `sensor_accum.comp` gathers per
  pixel. The CPU bins the frame's instances into 32 px tiles (`binTiles()`, a capsule test per tile, at most
  \(2^{21}\) tile references a frame, the rest wait a frame), and one dispatch evaluates the same swept PSF and
  the same two-triangle background interpolation for each pixel, then `imageLoad` + `imageStore`. One invocation
  owns one pixel, so nothing races. Image layers are added by `sensor_image.comp`.

Both paths include one GLSL body, `shaders/include/sensor_psf.glsl`, and agree to \(2.4\times10^{-6}\) per pixel.
`sensor set accum=compute` forces the compute path on a device that can blend, which is how it is tested. With
neither feature photo mode refuses with a message.

At most 262,144 instances (`kInstCap`) are drawn per frame; the rest stay queued, so a long exposure with
millions of segments drains over tens of frames rather than stalling one.

## Points and streaks

There is one primitive: the PSF swept along the segment from a source's sensor position at the start of a time
interval to its position at the end. An instance is 32 bytes (`GpuSensorInst`): both ends in target pixels, the
electrons per band over the segment, and a tier code. A star that does not move is the zero-length case.

`sensor_splat.vert` expands the instance to a quad covering the segment plus the PSF's reach; `sensor_splat.frag`
calls `psfSplat()` for the pixel. The segment is \(n\) stamps of the PSF, each depositing \(1/n\) of the
instance's electrons (the midpoint rule), so the flux is exact at any speed and only the ripple along the trail
depends on \(n\). A stamp is the PSF *integrated over the pixel's square*, so a source far smaller than a pixel
still deposits all of its light; for the Gaussian model that is a product of error-function differences, spaced
at most \(1.25\sqrt{\sigma^2 + 1/12}\) px apart, with the step along the trail's major axis a whole fraction of a
pixel (`psfStamps()`).

The tier code selects how the PSF is evaluated: a positive value is a Gaussian of that sigma, negative values
select the pupil PSF's core kernel, its whole kernel, or its analytic far wings. The sweep's spacing rule, the
tiers, their thresholds and the smooth wing are described in [Telescope PSF](telescope-psf.md).

Stars, planets, comet heads, test sources and city lights are projected on the CPU in double precision and
pushed through `PhotoState::pushInst()` (see [Exposure performance](#exposure-performance)).

### Satellites

Satellites are too many for the CPU. `sat_orbit_sensor.comp.spv` is a fourth compile of `shaders/sat_orbit.comp`
(`-DSAT_STATS -DSAT_SENSOR`). It reads the orbit buffers read-only, as the statistics pass does, and has its own
set: a parameter slot per sub-step boundary (16 slots, `kSensorSlots`), the sensor's axes in ECI with a cull
cone, and an output buffer of 16 counters and 16 x 65,536 records of 32 bytes (33.5 MB on the device, plus one
host readback copy per frame in flight).

There is one dispatch per sub-step boundary. Every lit satellite inside the cull cone appends
`{satIdx, xi, eta, flare, omega, range, constellation, sin el}`: its tangent-plane position on the sensor and its
**physical** flux (the reflectance model times atmospheric extinction, no eye term and no gain). The CPU reads the
buffer back, sorts each slot by satellite and pairs a satellite at boundary \(j\) with itself at \(j+1\) into one
segment carrying the mean of the two fluxes times the sub-step (0.5 s by default). Both ends come from the orbit
math at their own times.

The cull cone is the field plus what 2 deg/s crosses in a sub-step, so a streak entering mid-step has both ends.
Past 65,536 satellites in the cone at one boundary the rest are dropped and counted (`sensor sats` ->
`overflow`); a 14 mm lens in twilight holds about 37,000. The direction is float32 in the shader, so a streak's
absolute place is good to about 0.75 arcsec. A satellite lit at one boundary only loses that half step.

### The sky background grid

`sensor_bg.vert` / `.frag` draw the star model's sky brightness as interpolated triangles over a 32 x 20 cell
grid (`kBgGx`, `kBgGy`), in electrons for the batch's time, with \(\cos^3\) of the field angle (a flat sensor's
pixel subtends less sky off axis). The grid is drawn only when the rendered scene is not in the exposure. With
the scene in, the same model is inside the render, behind the clouds, and the grid would count the sky twice.

## Image layers

Smooth light enters the target as **image layers**: float32 textures in electrons per second per target pixel,
added times a number of seconds. `PhotoState::layerCreate()` uploads a planar raster over a rectangle of the
target (`R32_SFLOAT` for one band, else RGBA32F), `layerAdd()` queues one add with a whole-pixel shift, and
`layerAddRect()` adds a sub-rectangle anywhere. The add is a quad in the target's render pass
(`sensor_image.vert` / `.frag`, `texelFetch`, nothing filtered) or `sensor_image.comp` on the compute path. The
viewfinder, the statistics and the exported frame all read the same target, so they agree.

A **scaled layer** (`layerCreateScaled()`) holds a smooth raster at nodes \(s\) target pixels apart and blends
the four nodes around each pixel (`shaders/include/sensor_image_sample.glsl`). `layerScaledSum()` sums the same
weights on the CPU, so the electrons a provider reports are exactly what the add deposits. The H-alpha underlay
and the PSF's smooth wing use scaled layers, so neither builds and uploads a target-sized image per exposure.
Uploads go through staging buffers copied by the frame's own commands, so creating and adding a layer is safe
inside command recording. At most 1024 layers exist at once.

## The scene render

The extended scene (air and twilight, clouds, terrain, sea, city lights on the ground, aurora, Moon-lit
surfaces, the sky's background, the zodiacal light) is rendered as **linear radiance** at the sensor's pointing
and field by a compile variant of the sky shader: `sat_sky.frag -DSKY_SENSOR` (`sat_sky_sensor.frag.spv`, and
`sat_sky_sensor_clip.frag.spv` with the terrain clipmap). Every other variant of the sky shader is byte-identical
with and without the sensor's code.

### The unit

The scene's unit is **u**, the radiance of a white diffuser under the Sun above the air:
\( 1\,\text{u} = E_\odot / \pi = 1.075\ \text{mag/arcsec}^2\ (V) \approx 4.0\times10^{4}\ \text{cd/m}^2 \), so a
22.0 mag/arcsec² sky is \(4.27\times10^{-9}\) u. The conversion to electrons is on the
[physical model](../simulation/photo-mode.md) page. The sky pass's own air is in \(4\pi L / E_\odot\) (its phase
functions have a mean of 1), so the variant takes the air's in-scatter times 1/4 into u; a white diffuser (the
terrain's albedo times a cosine) is in u as it stands.

### The tap

The variant taps the sky shader's `color` right after the half-resolution cloud composite, before the eye's
Milky Way and zodiacal blocks, exposure, white balance and tonemap, and returns early. The eye's night cannot
simply be scaled: with the eye's gains a moonless dark zenith reads 62,000 times the physical sky, because
every night source carries its own look gain. So the render swaps the gains (below) and the tap adds what the
eye draws as a look.

`pc.sunDirENU.w` carries the flags in its integer part and the pre-gain in its fraction:

| Flag | Meaning |
|---|---|
| 1 | the eye's gains (a radiance probe of the eye's own linear value; never a physical render) |
| 2 | no model background |
| 4 | no Milky Way panorama |
| 8 | no zodiacal light |
| 16 | the airglow is rendered, at half the natural zenith sky, and the background gives that half up |
| 32 | march the air in fine steps (the frames that are read back) |
| 64 | Live View: draw inside the eye's frame (see [Live View](#live-view)) |

The output's alpha is the surface's distance in metres where the ray ends on terrain or sea, otherwise minus the
clouds' transmittance: -1 is clear sky, 0 is opaque cloud. Alpha is never interpolated between the two codes;
samplers take the nearest texel's. A surface's distance also carries the transmittance of the cloud and fog in
front of it, quantised to 0..63 in the float's 6 lowest mantissa bits (8 parts in a million of the distance, 8 m at
1000 km); every other reader takes the alpha as the distance, unchanged.

!!! warning "Invariant"
    The scene target stays float32 and its alpha is read exactly. Filtering or averaging a surface pixel's alpha
    mixes the transmittance bits into nonsense (`sceneSurfaceCloudT()` in `SatelliteSimPhotoSceneHook.cpp` decodes
    them).

### The pre-gain G

The cloud targets are half-float (smallest step \(6\times10^{-8}\), ceiling 65,504). A \(4\times10^{-9}\) u night
would be zero in them, and twilight at \(10^{-6}\) to \(10^{-8}\) u would land in the subnormals and draw green
and magenta contours across the sky. The physical gain set is therefore uploaded times a pre-gain \(G\) and the
tap divides by \(G\):

\[ G = 10^{\,0.5\,(-h_\odot - 2)} \ \text{clamped to}\ 1 \ldots 10^{6}, \]

with \(h_\odot\) the Sun's elevation in degrees, quantised to quarter decades (the shader's packing). \(G\) is 1
down to Sun -2 degrees, \(10^4\) at -10 and \(10^6\) from -14 down. The Sun's light carries \(G\) too: the
Sun / sky table (`cloud_v2_sunlut.comp`) is baked times \(G/4\) (`photoSceneLutGain()`, in
`cloud.cityGlowTint.w`), which takes the clouds, the march's fog and dust, the far cloud layer, the sea's cloud
reflections and the terrain's sky light into u with the air. The table is baked again when \(G\) changes, as a
render starts and as it ends. No cloud below 15 km is Sun-lit past -4 degrees, so the brightest pre-gained value
stays far under the half float's ceiling.

### The physical gain set

`photoSceneApplyGains()` writes over the eye's values in the frame's `CloudParams` just before the upload:

| Uniform | Physical value | The eye's |
|---|---|---|
| `moonGain` | \(2.5\times10^{-6}\,G\) (full Moon over Sun illuminance) | 0.013 |
| `terrainErosion.z` (night-sky light on surfaces) | 0.003 of the full Moon's | 0.2 |
| `terrainErosion.w` (terrain sky light) | 8 | a look slider |
| `auroraGain` | 0.1 x \(4.27\times10^{-8}/0.02\) x \(G\), the eye's Moon dimming divided out | a look gain |
| `airglowGain` | 0 (the background model holds it), or half the natural zenith with flag 16 | a look gain |
| `ambientGain` (the eye's city light on clouds, fog, dust, rain) | 0 | a look gain |
| `sensorSkyTint[1].w` (the march's city light on clouds) | `kSensorCityU` x \(G\) = \(1.25\times10^{-5}\,G\) u per night-map unit | unused |
| `sensorSkyTint[0].w` | 2: the marker other shaders test (`> 1.5`) for "this is the physical set" | 0 |
| `cityGlowTint.w` (Sun / sky table pre-gain) | \(G/4\) | 1 |
| twilight ramp of the sky model | off (twilight is the rendered scatter) | on |
| `whiteBalance`, TAA jitter, orbit grade | 0 | on |
| `cv2.beam.x`, `cv2.beam.z` (beam shafts, beam light on cloud) | 1 and \(G/4\) (`photoSceneBeamGain()`) | sliders |

`sensorSkyTint[0..3].rgb` hold the colour of each background term in the instrument's bands; the colour model is
on the [physical model](../simulation/photo-mode.md) page.

!!! warning "Invariant"
    A sensor-only change goes in the `SKY_SENSOR` variant or in the gain set, never in a shared shader body.
    `shaders/cloud_v2_march.comp` has no sensor variant, so everything it draws for the sensor is reached
    through its uniforms alone, and the eye's SPIR-V must stay byte-identical.

### Taking the frame

The sky pass reads screen-space inputs sized by the swapchain: the scene depth, the terrain clipmap lookups, the
half-resolution cloud targets and their history. A render therefore borrows the whole frame rather than running
beside it. `photoSceneBegin()` aims the camera at the request's boresight and roll with a field of view that
covers the sensor's field at the window's aspect, pauses sim time, turns sky TAA off, sets the render scale to
1, marches every cloud pixel every frame, restarts the clouds' temporal history (it holds radiance at the eye's
gains), and holds the eye's auto exposure and the ground camera's auto-level (left on, a rolled render loses its
roll over the settle frames). `recordPhotoScene()` then draws the variant into an RGBA32F image at the
swapchain's extent each frame, with the eye's own descriptor sets. After the settle frames (48 by default,
`PhotoState::sceneSettleFrames`) the image is read back and `photoSceneFinish()` restores everything.

The last two frames (`kPhotoSceneFineFrames`) set flag 32: the air is marched with at least 64 to 512 view
samples and the aerial-perspective volume is bypassed, so every pixel runs the loop. At the eye's step a
twilight sky, whose in-scatter changes tenfold over one step's height, shows contours of constant elevation that
the eye's TAA hides and a photo's stretch lifts into bands. The render refuses to start while an HQ photo or a
cinematic owns the frame, under Potato's sky and `SKY_LITE` (they have no sensor variant), and before the
full sky pipelines are built.

!!! warning "Invariant"
    `recordPhotoScene()` draws only at render scale 1, and two controllers set the scale every frame.
    `refreshRenderScaleNow()` ignores the orbit render-scale cap while `photoSceneBusy()` (the latch itself is
    kept, so the eye returns to the cap afterwards), and `updateDynamicResolution()` stands still. A render
    under either would never draw a frame, and the exposure would fall back to the flat model: sky in every
    direction, no ground, horizon or limb.

The eye's own picture during those frames is drawn with the sensor's camera and gains. The viewfinder covers
it; when the viewfinder is a panel, `PhotoState::sceneHoldEye` holds a copy of the eye's last frame (taken
before the UI) on screen for the render's duration.

### What the render computes in physical units

Where the eye's term is a device for the look, the render has a term of its own:

- **The sky's background.** For sky rays the tap adds the model the stars are gated by, term by term in u and
  each in its own colour: the natural sky (22.0 mag/arcsec²), the city dome, the Moon's scatter, and the beams'
  sky glow when no beam light volume is active. It is added behind the clouds' transmittance.
- **Clouds and the ground's sky light** come from the Sun / sky table baked times \(G/4\). The ground is
  Lambert's in the variant (the eye's direct term is a capped 1.5 x cosine, a look).
- **The fog and dust layer is extinction, not cloud.** With cloud cover at 0 the render's transmittance is still
  0.99 from a mountain top and 0.92 to 0.95 over a desert city. It dims what comes from one direction (stars,
  the Milky Way, the zodiacal light). The model background is *not* dimmed by it: haze of albedo near 1 under a
  near-uniform night sky scatters back what it takes out, so the tap multiplies the background by
  `min(T x exp(kSensorHazeTau / slant), 1)`, `kSensorHazeTau` = 0.10, the slant floored at 0.05.
- **The fog and dust take no sky light by night.** In the march, the layer's sky-light term is multiplied by
  \(1 - \text{nightF}\) when the physical marker is set; nightF reaches 1 with the Sun about 5.7 degrees below
  the haze's horizon. The background is already added behind the haze undimmed, so lighting the haze from the
  sky as well would count that light twice. By day and in twilight the haze keeps its sky light.
- **City light on clouds is computed inside the cloud march.** With the marker set, each march sample takes the
  night map's B-spline at mip 3, less the map's land / ocean base and a floor of 0.0005, times
  `sensorSkyTint[1].w` times 0.6, in the local lamp colour, with the cloud's own base-to-top shading and the air
  in front of the sample. The far cloud layer (`shaders/include/cv2_far_lit.glsl`) takes the flat form, 0.6 from
  below and 0.25 from above. A flat share added after the composite would have neither the cloud's thin edges
  nor the air's extinction, and draws hard-edged bright bands over a distant city.
- **City ground.** A sensor resolves a lamp where the eye's pattern draws a glow: lamp heads are 0.25 m and
  glitter sources 0.1 m with no halo, normalised so the footprint's light does not move. Far city lights are
  point sources (`SatelliteSimPhotoCity.cpp`); while the render runs for such an exposure the ground hands its
  glitter past the sprites' start footprint to the points, so no light is counted twice. Each point is multiplied
  by the transmittance of the cloud and fog in front of it, the mean over the 3 × 3 render pixels round it
  (`sceneGroundVisible()`, decoded from the surface alpha above), and a light under 2 % is not drawn
  (`sensor state` -> `city.behind_cloud` counts them), so a thick deck hides the city and gaps in it keep theirs.
  See [Cities](cities.md).
- **The Moon's disc is radiance:** the eye's disc times `kSensorMoonFlux / (kSensorMoonEyeMean x kMoonAngR²)`
  times \(G\), so its mean radiance times its solid angle is the moonlight the gain set puts on the ground.
- **Reflector beams and site light carry no display scale.** In the eye's frames a
  [reflector](../simulation/reflectors.md) site's light is compressed for display (`bvSiteScale()` in
  `shaders/include/beam_vol_warp.glsl`). With the marker set, `cloud_v2_beamvol.comp` bakes the beam light
  volume at a scale of 1 (physical irradiance in Suns), the shafts and beam-lit cloud are drawn at \(G/4\), the
  ground's Lambert term is scaled by 4 into \(G\,\text{u}\), and the ground spots of sites beyond the volume's
  boxes use the physical irradiance too. For the two frames after the gain set changes hands the volume gathers
  every block instead of half, so no block is a frame behind the scale its ground header names.
- **Comets.** `shaders/comet_composite.frag` has a physical mode (`pc.screen.w` > 0.5): comae and tails are
  added into the scene target in u through `kCometUPerLum`, RGB only, with alpha untouched so the occlusion code
  survives. The head is a point source. See [Comets](../simulation/comets.md).

`tools/harness/sensor_scene_gate.py` checks the rendered zenith against the star model's sky to 0.2 mag in four
cases, the cloud levels over a city and a dark site, the nadir city mean, and the Moon disc's flux.

## The scene in an exposure

With the scene on (`PhotoState::wantScene`, the default), an exposure waits for its render before any batch is
drawn. `photoScenePoll()` plans the render from the exposure's times, begins it, waits the settle frames, copies
the image and its camera to the CPU, and then each batch calls `sceneAddBatch()` after the point providers.

- **Aim.** The render is aimed at the mean of what the target sees over the exposure (a 7 x 5 grid of target
  points at five instants), rolled to the sensor's up at mid-exposure, with a field that holds all of those
  points plus 3 %. An off-axis window, a tracked exposure's drift and a rolled field are all covered.
- **Resampling.** The target is filled by direction, not by a scale and crop: a target pixel's ECI direction
  goes through the sensor's axes to ENU, through the render's view matrix to a render pixel, bilinearly, times
  the band's electrons per u and \(\cos^3\) of the field angle. The result is uploaded as image layers.
- **One render or two.** The ground's part (air, clouds, terrain, sea, city lights, aurora, the model
  background) is fixed to the observer's frame; the sky's part (the Milky Way and the zodiacal light) to the
  inertial frame. While the two drift apart by less than 24 target pixels (`kSceneSplitPx`) at the target's
  centre over the exposure, one render holds both. Past that a second render without the sky's part is made:
  the difference of the two, divided by the clouds' transmittance, is the light fixed to the sky.
- **Static and moving parts.** A part that moves under 0.5 px anywhere is one raster added once times the
  exposure (the ground under a fixed mount, the sky under equatorial tracking). A moving part is rastered at up
  to 8 key instants (`kSceneMaxKeys`) and added per batch as whole-pixel stamps along the path of the target's
  centre; one part's stamps may write at most \(1.2\times10^9\) target pixels per exposure.
- **Occlusion.** `PhotoState::sceneTransmit()` reads the render's alpha at a source's direction: 0 where the
  ray ends on terrain or sea, the clouds' transmittance elsewhere, 1 outside the render. A moving star's path is
  cut where it meets a ridge; static sources and deep-sky rasters ask once at mid-exposure; satellites per
  segment.
- **Reuse.** A stepped exposure does not move the clock, so its scene is the scene at its start. A sequence's
  later subs take the first sub's render again while it is under 120 s of sim time old (`sceneMaxAgeS`) and
  still covers them.

A render that cannot start or never draws falls back to the flat background grid for that exposure and says so
(`sensor state` -> `scene.status`). The clouds' history is restarted on both sides of a render, so neither the
exposure nor the eye inherits radiance at the other's gains.

### Reflections in water

Satellites, stars and planets, and city lights are drawn a second time where the water mirrors them
(`SatelliteSimPhotoMirror.cpp`). The mirror point and the light it returns are those of
[Reflections in water](water-reflections.md); only the sharing out differs, because a sensor adds up light.

- **Where the water is.** The scene render marks its water pixels in the 12 lowest bits of the alpha's mantissa: the clouds'
  transmittance (6 bits), a water bit, and the slope variance (5 bits); a further 6 bits carry the angle of the skyline, 0 to
  0.8 rad. `scanWater` takes medians of them over the frame.
- **Instances.** Each source becomes, per sub-step, N Gaussian instances, one per wave facet, that together hold its
  reflected flux exactly. Calm water gives a tight column, a rough sea a broad one, and a long exposure a streak.
- **Which sources.** Satellites to V 7 (`sat_orbit_sensor.comp` writes a second record marked `0x80000000`), stars and planets
  to V 5.5. About 3 000 city lights (`kMirrorKeep`) are chosen by chance in proportion to their light and weighted to the total.
- **Control.** `sensor set mirror=0|1` (default 1); `sensor state` reports `scene.mirror`.

Live View does not draw them, and one slope value stands for the whole frame.

**Limits.** The render is at the window's resolution (2 to 5 target pixels per render pixel on the wide presets
in a 1280 x 720 window), so a ridge line is the render's edge bilinearly enlarged; smooth light takes one
instant per exposure; below about half a degree of field a cloud shows the march's dither grain.

## The Sun's disc and the instrument's flare

The tap returns before the eye's Sun disc and lens flare, so the variant draws its own disc in u: limb-darkened
(coefficient 0.6), centre \(1.25 / r_\odot^2\) and mean \(1 / r_\odot^2\) with \(r_\odot\) the true angular
radius, so the whole disc is \(\pi\) u sr above the air and its centre is about \(5.9\times10^4\) u. It is drawn
through the air along the pixel's own ray, only on rays that end in the sky, not on the Moon's disc (an
eclipse), and behind the clouds' transmittance, fading out between 0.10 and 0.02. A disc smaller than a pixel is
drawn one pixel wide at its flux. Exposures, the exposure meter's render and Live View all read this one disc.

On top of it each instrument adds its **flare**, and every term is a share of the disc's own light, not a look
gain. One model, `shaders/include/sensor_sun_flare.glsl`, is written in the subset that GLSL and C++ with glm
share and is compiled twice: into Live View's fragment shader and into `SatelliteSimPhotoSunFlare.cpp`. Its
parameters are one 128-byte block (`SunFlarePC`) built by `PhotoState::sunFlareSetup()` from the instrument:

| Term | Model | Numbers |
|---|---|---|
| Edge diffraction | a straight edge of length \(L\) in a pupil of area \(A\) sends \(L\lambda / (4\pi^2 A\,\theta^2)\) per radian into each of two arms; a round edge of perimeter \(P\) sends \(P\lambda / (4\pi^3 A\,\theta^3)\) per steradian | a lens's iris gives 2 x blades arms for an odd blade count, blades for an even one (`landscape` 18, `widefield` 8); wide open the barrel is the stop and the light is an even halo |
| Scatter | a Harvey-Shack wing, plus a flat veil for a lens | lens 0.3 % wing (shoulder 1 degree) + 0.2 % veil; mirrors 1 %, shoulder 2 arcmin, no veil |
| Ghosts | refracting lenses only: six, each the product of two coated reflections | \(0.6\) to \(2.0\times10^{-5}\) of the light each, on the line through the image centre |
| Hood | all of the light while any of the disc is in the instrument's frame | none once the limb is 1.4 half fields out (`kOffFrameReach`) |

Each arm is as wide as the Sun's own disc, so a reflector's spider spikes on the Sun are broad bands a few per
cent of its halo, and a stopped-down lens's arms are the sunstar. The iris belongs to the camera body, so the
sunstar keeps its angle in the picture when the camera rolls; vanes and struts turn with the roll.

The flare's energy is **measured from the disc the render drew**: the sum over the disc of (radiance - 8 u) times
the pixel's solid angle, per band (`kSunFlareFloorU`; a sunlit cloud beside the Sun is about 1 u). Whatever
hides or reddens the disc therefore dims and colours the flare by the same factor, and a hidden Sun has none.
In Live View it is one fullscreen triangle after the background, additive into the live image: the vertex shader
(`sensor_sun_flare.vert`) measures the energy from the scene image in at most 12 x 12 taps and passes it flat,
and the fragment shader reads no texture. In an exposure `sunFlareAddScene()` adds it to the render's CPU copy
before the raster, and takes it out and makes it again when a reused render meets a new stop, roll or instrument
(`sunFlareKey()`).

**Solar filter.** A filter of density \(d\) (none, 3.8 or 5) multiplies the collecting area by \(10^{-d}\)
(`Instrument::lightAreaM2()`), so the scene, the points, the sky and the flare all lose the same share.

**What a telescope resolves on the disc.** `sensorPhotosphere()` starts from the eye's sunspot groups (`sunspotFactor`)
and adds ragged outlines, penumbral threads 1.2 arcsec wide and granulation in cells of 1.4 arcsec that turn over in
about ten minutes. Each scale fades out before it is under two pixels, so a wide view is the eye's Sun and nothing
aliases. The disc goes through the same refraction as the Moon's.

**Eclipses.** In a pixel both limbs cross, the photosphere that shows is \(\max(c_\odot - c_\text{Moon}, 0)\) of the two
coverages. Their product would leave a beaded ring through the whole of totality. During an eclipse the flare near the
Sun is summed over the disc's lit parts, so a crescent's glare sits on the crescent.

The **corona** is drawn in radiance. Its electron part is Baumbach's profile with the simulation's streamers and coronal
mass ejections, and its dust part is the inner end of the zodiacal light: \(1.3\times10^{-6}\) of the disc's centre at 1.1
solar radii. No rule switches it on; the sky's own light decides whether it shows. Beside the Sun the sky of totality
measures about 11.4 mag/arcsec², as real totalities do. The eye's picture uses a brighter one, because the eye's exposure
adapts to it. The Moon's disc hides the photosphere, the corona and comets alike.

At f/8 on the 14 mm lens the flare is about 2 % of the Sun's light inside the frame (0.9 % at f/1.8, 3.5 % at
f/16). The flare is at the scene render's resolution, and its light is not taken out of the disc.

## Live View

Live View is the viewfinder at frame rate (`photo.live_view`, the **Live** button, `sensor live on|off`). It
does not take the frame: no camera hijack, no time pause, no restart of the clouds' history, no CPU readback of
satellites. The price is that it draws *inside the eye's frame*, whose cloud images, light volumes and
reflection passes are in the eye's gains and the eye's camera, and must convert them.

### The frame

`PhotoState::liveRecord()` renders two RGBA32F images of at most 960 px on the long side (`kLiveMaxSide`), in
this order:

1. **Scene.** The scene render's own pipeline (dynamic viewport) with flag 64 and \(G = 1\) draws the variant
   into the scene image (`Live::sceneImg`): radiance in u, alpha as above. Comets are added in the same pass.
2. **Background.** `sensor_live_bg.frag` converts it into `liveImg`: \( e = u \cdot e_{\text{per u}} \cdot
   \cos^3 + \text{dark} \), in electrons per *target* pixel over the shutter time. The Sun's flare follows.
3. **Meter.** `liveImg` is blitted to a 32 x 24 image and copied to a host-mapped buffer per frame slot (12 KB,
   no stall). `livePoll()` reads the slot whose frame has finished.
4. **Points.** A second render pass over `liveImg` (load, additive) draws the stars, planets, comet heads and
   satellites.

`liveImg` holds electrons per target pixel: the factor `areaScaleInv` (live pixels over target pixels) conserves
a point's electrons across the resolution change. It is not a dimming; Venus still saturates the preview.

!!! warning "Invariant"
    The scene image is moved between its two uses with explicit image barriers: into the attachment layout only
    after the previous frame's vertex and fragment reads, and out to shader-read with
    `COLOR_ATTACHMENT_OUTPUT -> VERTEX_SHADER | FRAGMENT_SHADER`. The star and satellite **vertex** shaders
    fetch its alpha, and a render pass's implicit external dependencies order nothing against a vertex-stage
    read: without the barriers the fetches can read the cleared image and cull every point while the background
    (a later fragment read) looks right. The dependencies cannot go in the render pass itself, which shares
    pipelines with the scene render's pass. The clear alpha is -1 (clear sky), so a texel the pass never writes
    cannot hide a source.

!!! warning "Invariant"
    The points are drawn after the meter's blit. The meter is 768 sparse samples, each one small tap of its
    cell; a point that happens to sit on a tap would move the reading by stops. The exposure meter's render
    holds no points either, so the two read the same thing. The meter's rules are on the
    [physical model](../simulation/photo-mode.md) page.

### Points

- **Stars** are the eye view's catalogue uploaded once per instrument and filter as direction and electron rate
  (`LiveStarGpu`, 32 bytes), scaled in the shader by exposure time and the current aperture's area, so a stop
  change needs no re-upload. The buffer ends in 64 persistently mapped slots (`kLiveDynMax`) rewritten each
  frame with the planets and active comet heads.
- **Satellites** are drawn with no CPU involvement. `liveRecordSatSnap()` copies the eye's visible-satellite
  buffer, before `sat_flare.comp` touches it, into a snapshot, and copies the visible count into the
  `instanceCount` of an indirect draw. `sensor_live_sat.vert` projects each satellite at the frame's time and at
  the end of the shutter from the orbit buffer, so the streak is the orbit's, with extinction applied.
- Both vertex shaders fetch the scene image's alpha at the segment's midpoint: a positive alpha (a surface) or 0
  (opaque cloud) culls the source, otherwise minus alpha is its transmittance.
- `sensor_live_point.frag` is a flux-conserving swept Gaussian integrated over the pixel's square. Live View
  does not use the pupil PSF. Streaks cover at most 1 s, whatever the shutter; a fixed tripod's star trails come
  from rotating the sensor's axes about the Earth's axis over that time.

### Converting the eye's frame to physical light

With flag 64 the variant reprojects each ray into the eye's camera (`GpuCloudParams::eyeCamX/Y/Z`, the eye's
basis and tangent half-fields) to read the eye's cloud targets; a ray outside the eye's view reads clear sky.
It skips the terms that exist only at the eye's gains or the eye's screen (the airglow's look gain, the
aerial-perspective and froxel volumes, the depth-aware cloud upsample), uses the physical Moon and night-sky
light on terrain, and takes the terrain's sky light times 1/4.

**Clouds: conversion by shares.** The cloud targets hold one colour per pixel in the eye's gains: daylight
(4 x physical), moonlight (about 5000 x) and the night sky's light (about \(3\times10^5\) x) *summed*, and their
conversions differ by three to five orders of magnitude. `liveCloudShares()` computes, in closed form from the
same numbers the march lights a sample by, how the eye's light on a cloud at a point divides:

\[
E_\text{day} = 0.5\,k_\text{sky}\,a\,\bar L_\text{sky}(h, h_\odot), \qquad
E_\text{moon} = g\,\bigl(m\,n\,(1.5\,r + 0.03\,\mu) + 0.2\,L_\text{aurora}\bigr), \qquad
E_\text{sky} = 0.2\,g\,s
\]

where \(\bar L_\text{sky}\) is the Sun / sky table's cosine-weighted sky at the point's height and Sun
elevation, \(a\) the clouds' ambient gain (`cv2.amb.y`), \(g\) the eye's Moon gain times the clouds' Moon
key-light gain (`cloud.moonGain` x `cv2.misc.y`), \(m\) the Moon's brightness, \(n\) the march's night ramp,
\(r\) the Moon's rise ramp, \(\mu\) its elevation sine and \(s\) the eye's "Night sky light"
(`terrainErosion.z`). \(k_\text{sky}\) is the cloud's sky light over the table's cosine-weighted mean: 1.3 to
Sun -6 degrees at the point and 2.6 from -10 degrees, fitted to exposures. Then

\[
\text{scale} = \operatorname{mix}\!\left(\frac{2.5\times10^{-6}}{\text{moonGain}}\cdot
\frac{E_\text{moon} + 0.003 \cdot 0.2\,g}{E_\text{moon} + E_\text{sky}},\ \ 0.25,\ \
\frac{E_\text{day}}{E_\text{day} + E_\text{moon} + E_\text{sky}}\right).
\]

The day share takes the day conversion (1/4); the rest takes the Moon's conversion, weighted so that moonlight
converts at 1 and the night sky's light at its physical 0.003 over the eye's value. There is no setting.

- **The point on the ray** where the shares are evaluated is the far cloud layer's distance; else the 6 km
  shell's entry; from inside the shell its exit or the ground, whichever is nearer; and for a ray from above
  that misses the shell, its lowest point. It is an analytic distance, never the cloud targets' filtered signed
  alpha, whose zero crossings would flip the conversion along cloud contours.
- **Glow behind a cloud keeps the night conversion.** The same targets carry the red airglow band and the
  aurora at the eye's night gains. With the Sun under the point's horizon the day share is given only to the
  cloud's part of the ray, \( o / (o + (1-o)\cdot 0.5\,f_\text{sky}) \), with \(o\) the targets' opacity and
  \(f_\text{sky}\) the night sky's share; without it the red band behind thin cloud is a pink veil in twilight.
- **Rays above 20 km meet no cloud.** A ray whose lowest point is above the weather's top carries only that
  glow, so it takes the night conversion whole, and from orbit the sky above the limb is dark, as in the
  exposure. The band is described in [Aurora and airglow](aurora-airglow.md).
- **Reflector light has its display scale divided out.** The ground and the sea read the physical irradiance
  back from the light volume (`bvGroundLight()`'s physical output, the stored light over the scale in the ground
  header). For the cloud targets the share that is beam light is estimated per ray from the beam list (the 256
  strongest beams in range): the beams whose cylinder the ray crosses in the air, their display irradiance
  against the eye's night light on a cloud, weighted by how much cloud the ray holds. That share takes
  \(0.25\,E_\text{phys} / (E_\text{disp}\cdot\texttt{cv2.beam.z})\); the rest keeps the night conversion. That factor is
  16 to 40 times the night's, so nothing else may take it. In clear air the share is held to the light the crossed beams
  put there (`liveBeamAir`), a cloud takes it only where the ray is inside the beam at the cloud, and only beams of the
  sites in the light volume count.
- **The red airglow is taken out.** The cloud targets carry the eye's red airglow band, and Live View adds the night sky's
  background, which already holds it. `liveRedAirglow()` removes the band before the conversion. It is the twin of
  `airglowRedMarchCS()` in `cloud_march.comp`; the two must stay in step.
- **The sea reflection** reads the eye's reflection pass (`cloud_v2_searefl.comp`) and the scene depth through
  the eye's camera, and converts the reflected cloud light by the same shares at the point where the mirrored
  ray leaves the 6 km shell. The clear reflected sky is times 1/4, as the sky's own in-scatter. See
  [The sea](sea.md).
- **The background** uses the pollution-only sky magnitude (`darkSkyPollutionMagPhys()`), because the eye's
  gain set still has its twilight ramp on and twilight would otherwise be counted twice.

Across twilight (Sun -2 to -12 degrees) Live View's clouds are within 0.4 EV of the finished exposure's,
relative to the ground or sea in the same frame; Live View as a whole reads about 0.5 EV under the exposure's
as-shot display. Limits of one colour per ray: a cloud's Moon-lit and shaded
sides share one split, the city's light on a cloud takes the night conversion, and twilight clouds keep the
eye's colour, a little less red than the exposure's. A rocket's exhaust trail has no conversion of its own, and in
twilight Live View draws it several times too bright.

Beam shafts in a physical render use the real density of the upper air (`atmRayScatK()` in `cloud_v2_beamvol.comp`); the
eye's shafts use an exponential atmosphere, which holds up to 2.2 times too much air at 40 km.

### Display and auto exposure

`liveViewOverride()` points the viewfinder at `liveImg`, shown as shot for a camera body and with an asinh
stretch from the meter's rates for an astronomy camera. `sensor_view.frag` adds per-frame shot and read noise on
the GPU, scaled by the inverse square root of the pixel area it covers.

With auto exposure on, `livePoll()` steps the stop, ISO and shutter at most every 240 ms
(`kLiveAutoIntervalMs`), on rates smoothed by an exponential average (weight 0.35 on the new reading, reset on
a fourfold jump), and only when the error passes a 0.28 EV deadband (`kLiveEvDeadband`). A camera body keeps a
nominal 1/30 s shutter: by day it stops down toward f/8 and shortens the shutter, at night it opens the lens,
raises ISO to 25,600 and then lengthens the shutter to at most 1/4 s. An astronomy camera has only the shutter,
capped at 1 s.

## The viewfinder shader

`sensor_view.vert` / `.frag` draw one fullscreen triangle, black outside the letterboxed sensor rectangle. Inside
it each band is \( v = (e - \text{black}) / (\text{white} - \text{black}) \), then the asinh stretch or the
as-shot sRGB transfer. The box is the whole frame or the photo window's panel.

When the image is larger than its box, each screen pixel takes 4 x 4 bilinear taps over its footprint. A plain
mean would erase a 1 px satellite streak in a 6000 px frame shown in a small panel, so the mean is blended
toward the brightest tap by up to 0.45, gated by the footprint's asymmetry:

\[ \text{asym} = \frac{L_\text{peak} - \bar L}{\max(\bar L - L_\text{min},\,10^{-12})}, \qquad
   w = 0.45 \cdot d \cdot \operatorname{smoothstep}(2, 3, \text{asym}), \]

with \(d\) ramping from 0 at 1:1 to 1 at 3:1 downsampling. A streak crossing the footprint (4 of 16 taps) has an
asymmetry of 3 and a star (1 of 16) of 15, while flat sky, smooth cloud edges and symmetric noise sit near 1 and
are untouched. At 1:1 the shader fetches the texel.

## VRAM

On Windows a device-local image created while the process is at its video-memory budget is placed in system
memory and stays there. Photo mode's images are large, and its scene render rebuilds the eye's frame-size
targets twice (render scale 1, then back), so its memory is kept small and low-priority:

| Allocation | Size | Made | Released |
|---|---|---|---|
| Sensor target | up to 256 MB (4096², RGBA32F) | first `sensor use` or exposure | closing the photo window with nothing running |
| Image layers | up to hundreds of MB (about 790 MB for a 4096² window with the scene on) | by providers during an exposure | when the exposure finishes (`photoPoll()` -> `layersReset()`) |
| Scene render target | swapchain extent x 16 B (31 MB at 1920 x 1009) | first scene render | closing the window (the pipeline is kept: its first build takes seconds) |
| Satellite records | 33.5 MB + readback copies | first exposure | shutdown |
| Live View images | two of at most 960 px (under 15 MB each), a 32 x 24 meter image | first Live View frame | closing the window (`livePark()`) |
| Live View satellite snapshot | 32 B per active satellite | first Live View frame | closing the window |
| Camera display image, eye-hold copy of the frame | by use | on demand | closing the window |

- **Closing the photo window gives the memory back.** With no exposure, sequence or render running,
  `PhotoState::parkGpu()` reads the finished frame back into host memory and frees the rest; the next open makes
  the images again and copies the parked electrons back into the new target.
- **Photo images have a low residency priority** (`kPhotoVramPriority` = 0.25 against the default 0.5, set
  through `VulkanContext::setAllocationPriority()`). Where the device offers
  `VK_EXT_pageable_device_local_memory` and `VK_EXT_memory_priority`, both are enabled at device creation, and
  over the budget the driver pages photo mode's images out before the eye's and moves the eye's back once there
  is room. `SATLIGHT_NO_PAGEABLE_VRAM=1` turns it off.
- **The eye's frame-size targets are re-placed after pressure.** A rebuild within 512 MB of the budget
  (`VK_EXT_memory_budget`) is flagged, and every 30 frames a flagged rebuild is redone once usage is 768 MB
  clear of the budget. The harness command `vram` reports usage, budget and the rebuild count.

Measured on an RTX 3070 Ti with a 135 mm 4096² window and a 10 x 20 s sequence: usage 2340 MB before opening,
2717 MB after the sequence, 2372 MB after closing. With these rules the eye's frame after a sequence costs what
it did before photo mode opened (13.5 ms against 13.3 ms); the first few seconds are slower while memory pages
back.

## Cost

All on an RTX 3070 Ti, Release.

| What | Cost |
|---|---|
| Photo mode never opened | nothing: no state, no GPU objects |
| Scene render, per frame | 16 to 18 ms at 1280 x 720 (22 ms along a cloud deck); the two fine frames 66 ms against 40 ms at 1920 x 1009 |
| Scene render, whole | 0.8 to 0.9 s for 48 frames, 15 to 20 ms to read back; two renders 1.6 to 1.9 s |
| Scene rasters and uploads | 20 to 85 ms per exposure for one part; 365 ms with a tracked sky part |
| Live View | 3.6 to 5.5 ms of GPU time per frame, no CPU readback |
| Sun flare, Live View | inside the frame-to-frame spread |

## Exposure performance

An exposure's wall time is the scene render plus the CPU's source lists plus the queue draining at 262,144
instances a frame. The design keeps the instance count proportional to what is on the sensor, not to the number
of sub-steps:

- **Static sources are drawn once.** A source whose pixel agrees within 0.05 px at the exposure's start, middle
  and end is one splat carrying rate times the whole exposure. Under equatorial tracking that is every star.
- **Moving sources are drawn by their whole path.** The path is halved at sub-step boundaries until each piece
  is straight and uniform to 0.05 px (`skyPathTolPx`) and its transmission is flat enough; each piece is one
  swept segment. A fixed 14 mm lens needs 1.1 million instances at 30 s and 4.75 million at 600 s, where one
  segment per batch would need 4.35 and 87 million. The rules are in
  [Deep star catalogue](deep-star-catalogue.md).
- **Smooth layers are held at the resolution they need** (scaled layers), **scene parts that do not move are
  added once**, and a sequence reuses its render.

Measured on the `landscape` camera (3000 x 2000 binned, fixed mount, scene and satellites on): a 30 s exposure
takes 2.7 to 3.3 s (scene render 0.8 s, sky raster 0.56 s, star query 0.47 s, nebulae 0.25 to 0.35 s, emit
0.2 s), and a 600 s exposure 14 to 16 s. A `widefield` 10 s exposure at the zenith is 0.90 s with the scene and
0.012 s without: the scene render is the floor.

## Settings

Photo mode's settings live in the `photo` block of `settings.json` and in the photo mode window, not in the
Settings window. The ones that select what the GPU side draws:

| UI label | `settings.json` key | Default |
|---|---|---|
| Landscape and sky scene | `photo.scene` | on |
| Milky Way glow | `photo.scene_milky_way` | on |
| Zodiacal light | `photo.scene_zodiacal` | on |
| Hide sources behind terrain and cloud | `photo.scene_occlude` | on |
| Live | `photo.live_view` | off |

Harness-only switches (not saved): `sensor set accum=compute`, `sensor set sunflare=0|1`,
`sensor set city=0|1`, `sensor set scenesplit=auto|0|1`, `sensor sky path=0|1`, and the standalone render
command `sensorscene`. See [The harness](../development/harness.md).

## Where in the code

| File | What |
|---|---|
| `src/simulations/SatelliteSimPhoto.h` | `PhotoState`, the GPU structs (`GpuSensorInst`, `GpuSensorRec`, `SensorViewPC`, `SunFlarePC`), `kSensorFormat`, `kMaxSide`, `kInstCap`, `kPhotoVramPriority` |
| `src/simulations/SatelliteSimPhoto.cpp` | the drivers: `begin()`, `recordPhoto()`, tracking, control methods |
| `src/simulations/SatelliteSimPhotoDraw.cpp` | `checkFormat()`, `ensureGpu()`, `draw()`, `binTiles()`, `parkGpu()`, `recordPhotoView()`, the eye-hold copy |
| `src/simulations/SatelliteSimPhotoSources.cpp` | the point providers, `pushInst()`, the satellite dispatch and pairing |
| `src/simulations/SatelliteSimPhotoSky.cpp` | image layers (`layerCreate()`, `layerCreateScaled()`), whole-path drawing (`emitPaths()`) |
| `src/simulations/SatelliteSimPhotoScene.cpp` | the scene render: `photoSceneBegin()`, `photoSceneApplyGains()`, `photoSceneLutGain()`, `photoSceneBeamGain()`, `recordPhotoScene()`, `photoSceneFinish()` |
| `src/simulations/SatelliteSimPhotoMirror.cpp` | reflections in water: `scanWater`, the mirrored instances of satellites, stars, planets and city lights |
| `src/simulations/SatelliteSimPhotoSceneHook.cpp` | the scene in an exposure: `scenePoll()`, `sceneAddBatch()`, `sceneTransmit()` |
| `src/simulations/SatelliteSimPhotoCity.cpp` | far city lights as point sources |
| `src/simulations/SatelliteSimPhotoSunFlare.cpp` | `sunFlareSetup()`, `sunFlareAddScene()` |
| `src/simulations/SatelliteSimPhotoLive.cpp` | Live View: `liveRecordSatSnap()`, `liveRecord()`, `livePoll()`, `liveViewOverride()` |
| `src/simulations/SatelliteSimPhotoVideo.cpp`, `.h` | the video export: the run, its stack and the encoder's worker, `recordPhotoVideo()` |
| `src/simulations/SatelliteSim.cpp` | `recordPostPreUiDraw()`, `refreshRenderScaleNow()`, the frame-size target re-placement |
| `shaders/sensor_splat.vert`, `.frag`, `shaders/sensor_accum.comp`, `shaders/include/sensor_psf.glsl` | points and streaks, both accumulation paths |
| `shaders/sensor_bg.vert`, `.frag` | the background grid |
| `shaders/sensor_image.vert`, `.frag`, `.comp`, `shaders/include/sensor_image_sample.glsl` | image-layer adds |
| `shaders/sat_sky.frag` (`SKY_SENSOR` blocks, `liveCloudShares()`) | the scene variant and Live View's conversion |
| `shaders/sat_orbit.comp` (`SAT_SENSOR`) | satellites on the sensor |
| `shaders/cloud_v2_march.comp`, `shaders/include/cv2_far_lit.glsl` | city light on clouds and the haze's sky light under the physical marker |
| `shaders/cloud_v2_beamvol.comp`, `shaders/include/beam_vol_warp.glsl` | the beam light volume with and without the display scale |
| `shaders/comet_composite.frag` | comets in u |
| `shaders/sensor_sun_flare.vert`, `.frag`, `shaders/include/sensor_sun_flare.glsl` | the Sun's flare |
| `shaders/sensor_live_bg.frag`, `sensor_live_star.vert`, `sensor_live_sat.vert`, `sensor_live_point.frag` | Live View's passes |
| `shaders/sensor_view.vert`, `.frag` | the viewfinder |
| `tools/harness/sensor_gate.py`, `sensor_scene_gate.py`, `sensor_psf_gate.py` | the gates |
