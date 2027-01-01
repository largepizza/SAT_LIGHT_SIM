# Graphics settings

How to trade picture quality for frame rate: the graphics presets and exactly what each one turns down, the
render scale and the automatic render scale, temporal anti-aliasing (which doubles as an upscaler), the frame
limiter, the window and interface options, and the handful of advanced sliders that matter most. How the effects themselves work is in
[Rendering](../rendering/index.md); how to measure costs precisely is on [Profiling](../development/profiling.md).

## Presets

Settings → **Display** → *Graphics* → *Preset* has seven buttons: **Potato**, **Planetarium**, **Lite**, **Low**,
**Medium**, **High** and **Ultra**. A preset sets the render scale, switches whole effects off, and sets the
quality sliders of the advanced tabs. One more state, **Custom**, has no button: the row reads *Preset (custom)*
when you have changed any slider on an advanced tab by hand, and means "keep what is set".

The preset a launch starts on is chosen on the loading screen, before anything heavy loads (next section).

### Choosing a graphics mode at startup

Before textures, satellite models and shaders load, the loading screen offers three modes: **Full graphics**,
**Planetarium** (no clouds) and, on a smaller line below, **Potato (very old hardware)**. It also names the GPU.
Pick a mode with the mouse, the arrow keys (or Tab, or the number keys) and Enter, or the d-pad and **A**, then
**Start**. The screen never continues on its own; closing the window there quits.

| Mode | Preset it starts on |
|---|---|
| Full graphics | The saved preset when it is already a full tier (Lite and up, or a Custom set that draws the full sky). Otherwise the device's recommendation: High on a discrete GPU with about 6 GB of memory or more, Medium on a smaller one, Lite on hardware recommended a lighter mode |
| Planetarium | Planetarium |
| Potato (very old hardware) | Potato |

Which mode is pre-selected:

- **First run:** the device's recommendation, also marked *Recommended for this computer*. A discrete GPU with
  more than about 2 GB of memory gets Full graphics (High from about 6 GB, 5.5 GiB of device memory, otherwise
  Medium); a smaller discrete GPU, integrated graphics, or a software or virtual device gets Planetarium; a
  non-Apple GPU running through MoltenVK on macOS gets Potato. The recommendation comes from the device type and
  memory size only, never from a list of GPU names. The same rule seeds the preset when the question is switched
  off and there is no `settings.json` yet.
- **Later launches:** the mode of the preset saved last time.
- **After a session that did not close cleanly:** one tier lighter than that, with a note saying so. The screen
  appears in this case even when the question is switched off.

On Potato the full sky shader is not compiled at startup, and on Planetarium the clouds' shaders are not. They are built the
first time something needs them, which causes a short pause then.

**Safety net.** After loading, the program times the first frames (after about 2 s of warm-up). If their median
is over 250 ms (over 10 frames, or over at least 3 once those add up to 5 s), it drops one tier once (a full
preset to Planetarium, Planetarium to Potato) and shows a notice. This catches a machine that the chosen mode
would otherwise freeze.

When the question is switched off and the launch is clean, the saved preset is used as is. In that case, if the
intro plays to the end, its frame-time measurement may then move the preset one step (see
[Getting started](getting-started.md#the-first-launch)); a mode picked on the startup screen is never second-guessed
that way.

| Setting | `settings.json` key | Default |
|---|---|---|
| Ask for graphics mode on startup (Display tab, *Startup*; also the screen's **Ask on every startup** box) | `display.ask_graphics_mode` | on |

### What each tier turns off

Lite is Planetarium with the phone version's clouds, so it has no column of its own.

| Effect | Potato | Planetarium | Low | Medium | High | Ultra |
|---|---|---|---|---|---|---|
| Sky shader | minimal | full, without clouds | full | full | full | full |
| Volumetric clouds | off (one flat deck) | off (no clouds) | on | on | on | on |
| Terrain relief, streamed ground, real streets | off | on | on | on | on | on |
| Procedural terrain detail, shadows, materials, close-up textures | off | on | on | on | on | on |
| Sea reflections | off | on | on | on | on | on |
| Land and city lights mirrored in water | off | off | off | on | on | on |
| Night city detail texture | off (night map only) | on | on | on | on | on |
| Aurora | off | on | on | on | on | on |
| Red airglow | off | on | on | on | on | on |
| Satellite meshes | off (points only) | on | on | on | on | on |
| Rocket plumes | off (points, model, flame and light only) | off (points, model, flame and light only) | on | on | on | on |
| Mirror beam spots | off | on | on | on | on | on |
| Beam pointing rays | off | on | on | on | on | on |
| Cloud shadows on the ground | off | off | on | on | on | on |
| Fog, dust and ice fog | off | off | on | on | on | on |
| Shared scene depth (terrain occlusion for clouds and beams) | off | on | on | on | on | on |
| Temporal anti-aliasing / upscaling | off | on | on | on | on | on |
| Cloud march rate | (no clouds) | (no clouds) | adaptive while moving, sparse when still | adaptive while moving, sparse when still | every pixel every frame | every pixel every frame |
| Full-resolution clouds | (no clouds) | (no clouds) | off (half-res) | on | on | on |
| Clouds follow render scale | on | on | on | on | off | off |
| Render scale | 100% | 50% | 50% | 67% | 100% | 100% |

- **Potato** draws the sky with a separate, much smaller shader that looks its colours up in a small table made with the
  full sky's own light, exposure and tone: the sky, haze and light have the other modes' colours. The ground is the day and night
  Earth maps, coarse close up, under one flat cloud deck that stands where the other modes have their low cloud. Satellites stay as point
  sources (no 3D meshes), and there is no Milky Way, volumetric clouds, aurora, rocket plumes or real waves. Event
  point sources (rockets, re-entry fireballs, meteor heads, comet heads, Moon-base glints and the supernova) still
  draw. It exists for very weak or translated GPUs (old integrated graphics, MoltenVK on a 2015 Mac) where the full sky
  shader is too large to run well.
- **Planetarium** is Low without the clouds: real terrain with satellite pictures, cities on their real streets, waves, the
  aurora, the Milky Way, mirror beams and 3D models with their reflections, at a 50% render scale with the temporal upscaler. It
  has no volumetric clouds and nothing that comes with them: no weather (its Clouds and Weather settings tabs are dimmed), no
  rocket plumes and no wildfire smoke. The Sun's Fury dust clouds draw. It is the starting tier on integrated GPUs.
- **Lite** (Windows and the browser; Linux and macOS have no such button) adds simplified clouds, thunderstorms, rain, rocket plumes and mirror light to Planetarium, the ones made for the phone
  version, at about a quarter of Low's frame time on the ground. Fog, the weather radar and most weather settings need Low or higher.
- **Low** keeps every effect on at a 50% render scale with reduced cloud and terrain budgets: the volumetric clouds run
  at half resolution and follow the lower render scale, and the temporal upscaler reconstructs the full frame.
- **Medium** turns nothing off; it runs full-resolution clouds with smaller cloud and atmosphere budgets than High and
  a 67% render scale.
- **High** is the program's built-in defaults: the tuned look, at full resolution, with the clouds marched in full
  every frame. It is what a discrete GPU with about 6 GB or more starts on.
- **Ultra** raises every budget to its slider's ceiling, reaches much farther for terrain and clouds, and keeps
  time-lapse light shafts and Sun-volume shadows active at any time speed. It is meant for screenshots and films.

The preset changes what is drawn, never what is simulated. The Sun's Fury and the Kessler cascade run identically on
every tier and can be switched between presets mid-cascade without restarting anything. On Planetarium and Potato,
Watches and bookmark Go buttons that would land on nothing visible are disabled with the reason in the tooltip (for
example rainbows, storms and typhoons without volumetric clouds, twilight-launch plumes without plumes, and on Potato the
aurora and solar or lunar eclipses); Watches for comets, conjunctions, occultations,
Moon-base glints, meteor heads, the supernova, launches, re-entries, Starmind and The Sun's Fury stay available.

As a guide, on an RTX 3070 Ti at 1920 × 1009, typical GPU frame times are 1 to 3 ms on Potato, 3 to 4 ms on
Planetarium, 4 to 12 ms on Low, 5 to 19 ms on Medium and 8 to 29 ms on High.

### The quality values a preset sets

| Slider (tab) | `settings.json` key | Potato | Planetarium | Low | Medium | High | Ultra |
|---|---|---|---|---|---|---|---|
| March budget (Clouds) | `clouds_v2.max_iters` | 160 | 180 | 180 | 300 | 430 | 640 |
| Light steps (Clouds) | `clouds_v2.light_steps` | 3 | 4 | 4 | 6 | 7 | 8 |
| Step growth (Clouds) | `clouds_v2.step_growth` | 0.025 | 0.024 | 0.024 | 0.015 | 0.014 | 0.008 |
| Full-resolution clouds (Clouds) | `clouds_v2.full_res` | 0 | 0 | 0 | 1 | 1 | 1 |
| Adaptive rate while moving (Clouds) | `clouds_v2.adaptive_rate` | 1 | 1 | 1 | 1 | 0 | 0 |
| Sparse when still (Clouds) | `clouds_v2.sparse_when_still` | 1 | 1 | 1 | 1 | 0 | 0 |
| Clouds follow render scale (Display) | `display.clouds_follow_render_scale` | on | on | on | on | off | off |
| View samples (min) (Sky → Scattering) | `clouds.view_samples_min` | 6 | 6 | 6 | 6 | 6.5 | 16 |
| View samples (max) (Sky → Scattering) | `clouds.view_samples_max` | 20 | 96 | 96 | 96 | 160 | 256 |
| Light samples (Sky → Scattering) | `clouds.light_samples` | 2 | 2 | 2 | 2 | 2.4 | 4 |
| God-ray froxels (0/1) (Weather) | `clouds_v2.godray_froxels` | 1 | 0 | 0 | 1 | 1 | 1 |
| God ray reads (near, 8 = full) (Weather) | `clouds_v2.godray_reads` | 4 | 2 | 2 | 4 | 4 | 4 |
| Sea octaves / Detail octaves (Terrain → Ocean) | `clouds.ocean_sea_octaves` / `ocean_detail_octaves` | 3 / 5 | 3 / 5 | 3 / 5 | 3 / 5 | 3 / 5 | 3 / 5 |
| Refl samples (Terrain → Ocean) | `clouds.ocean_refl_samples` | 3 | 6 | 6 | 6 | 6 | 6 |
| Terrain fade start (m) (Terrain) | `clouds.terrain_dist_fade_start_m` | 50 000 | 50 000 | 50 000 | 50 000 | 50 000 | 900 000 |
| Terrain fade end (m) (Terrain) | `clouds.terrain_dist_fade_end_m` | 100 000 | 400 000 | 400 000 | 600 000 | 900 000 | 3 600 000 |
| Terrain detail, shadows, materials, close-up textures (Terrain) | `clouds.terrain_*_strength` | 0 | 1 | 1 | 1 | 1 | 1 |
| Land reflections (Terrain → Ocean) | `clouds.ocean_land_reflection` | 1 (not drawn) | 0 | 0 | 1 | 1 | 1 |
| Time-lapse light shafts / Sun volume cut-off | `clouds_v2.cdc_max_rate` / `sun_volume_max_step_s` | 4 / 1 | 4 / 1 | 4 / 1 | 4 / 1 | 4 / 1 | 10^6 / 10^6 |

The sea's wave octaves stay at full quality on every tier: they are cheap and the sea looks wrong without them.

!!! note "A named preset is re-applied at every launch"
    When the saved preset is anything but Custom, its values are applied again on the next start. Every value the
    preset table owns therefore switches the preset to Custom when you change it by hand: any advanced slider, the
    **Render scale** and **Clouds follow render scale**. So a hand-picked value always survives a restart.

## Render scale

**Render scale** (Display tab, 50% to 100% in 5% steps; key `display.render_scale`) renders the background at a
reduced resolution: the sky, terrain and sea, and, with **Clouds follow render scale** on, the volumetric clouds
and the terrain depth pass as well. Those two always run at half of the background's resolution, so at 50% they
march a quarter of the pixels they march at 100%. The clouds' noise detail is still filtered for the full
resolution pixel, so their texture is kept, only softer.

Satellites, stars, planets, city light sprites, satellite meshes and the interface always render at full
resolution, so the points stay sharp. Satellite, station and rocket models also get 4x anti-aliasing at every
preset and render scale, and never pass through the temporal anti-aliasing, so panels and trusses stay steady
while you ride with a satellite.

With temporal anti-aliasing on (the default), a reduced render scale is **upscaled over time** (next section),
so 50% keeps most of the detail of 100%. With temporal anti-aliasing off, the background is simply stretched to
the window, and terrain edges hide satellites and stars less exactly.

**Clouds follow render scale** (`display.clouds_follow_render_scale`; on for Potato to Medium, off for High and
Ultra) can be turned off to keep the clouds and the depth pass at half the window's resolution whatever the render
scale; they then cost the same at every scale.

### Automatic render scale

**Automatic render scale** (Display tab, off by default) changes the render scale by itself to hold a frame rate.
It lowers the scale in 5% steps when the GPU frame runs over 90% of the target frame time, and raises it one step
at a time when there is clearly room, never below **Lowest render scale**. A step does not restart the clouds:
their history is resampled to the new size.

Moving costs more than standing still, so the scale tends to drop while you move. Temporal upscaling recovers
the lost detail only when the view is still, so at a lower scale the picture looks softer in motion.

| Setting | `settings.json` key | Default |
|---|---|---|
| Render scale | `display.render_scale` | 100% (or the preset's) |
| Clouds follow render scale | `display.clouds_follow_render_scale` | off (the preset's) |
| Automatic render scale | `display.dynamic_resolution` | off |
| Target frame rate | `display.dynamic_target_fps` | 60 (30 to 144) |
| Lowest render scale | `display.dynamic_min_scale` | 50% |

## Temporal anti-aliasing

**Temporal anti-aliasing** (Display tab, key `display.sky_taa`, on by default) jitters the background a fraction
of a pixel each frame and blends the result with the previous frames, reprojected for camera and observer motion.
It smooths mountain silhouettes, terrain detail, the sea and city lights, and the edges of the clouds. It costs
about 1 ms at 1600 × 900.

Below 100% render scale it becomes a **temporal upscaler**: the background is rendered at the reduced resolution
with a jitter that cycles through 16 sub-pixel positions, and each full-resolution frame is rebuilt from the
current samples and the reprojected history. Terrain textures and patterns are filtered for the full-resolution
pixel, so the upscaled image keeps far more detail than a plain stretch. It costs about 1 ms more than the
stretch.

While the camera is completely still and time is paused or runs at 1x, the full history is kept, so
lights smaller than a pixel (far city lights, glints on the sea) average out instead of blinking. In motion the
history is limited to what the current frame supports, and at a reduced render scale the temporal upscaler weighs the
current frame's nearest sample across an input pixel so motion follows at once without lagging.

It needs the full sky shader, so it is off on Potato.

| Setting (Display tab, advanced) | `settings.json` key | Default |
|---|---|---|
| Temporal anti-aliasing | `display.sky_taa` | on |
| TAA new frame (still) | `display.sky_taa_weight` | 0.42 |
| TAA new frame (moving) | `display.sky_taa_weight_moving` | 0.49 |

The two weights are the share of each new frame in the blend (range 0.02 to 1); their sliders appear on the Display
tab when **Show advanced settings** is on.

## Frame limiter, window and interface

| Setting (Display tab) | `settings.json` key | Choices | Default |
|---|---|---|---|
| Frame limiter | `display.fps_cap_mode` | Off (uncapped, tearing allowed), 30, 60, 120, V-Sync | V-Sync |
| Window mode | (not saved) | Windowed, Fullscreen (F11 toggles) | Windowed (maximised) |
| Text scale | `display.ui_scale` | 0.75 to 4 | 1.5 |
| Scale with window | `display.ui_auto_scale` | on, off | on |
| Units | `display.unit_system` | Metric, Imperial | Metric |
| Altitude gauge | `display.alt_mode_msl` | MSL, AGL | MSL |
| UI theme | `display.ui_theme` | Classic, Navy, Night red, Midnight (`classic`, `navy`, `night`, `midnight`) | Midnight |
| Window opacity | `display.window_opacity` | 60% to 100% | 100% |

With V-Sync, a frame that misses the display's refresh waits for the next one, so on a 60 Hz display a GPU frame
just over 16.7 ms shows as 30 frames per second. If the frame rate halves suddenly, lowering the cost slightly
often doubles it back; the automatic render scale is built for exactly this.

**Text scale and Scale with window.** The interface is drawn at *Text scale* × the monitor's display scaling (Windows'
100/125/150/200%, read per frame from the window's monitor; 1 on macOS) × a window-height factor while *Scale with
window* is on: `clamp(logical_height / 1000, 0.7, 1)`, where `logical_height` is window pixel height divided by
display scaling. A 4K screen at 150% lays out like a 1440p screen at 100%, at 1.5× the pixels; a 720-logical-pixel
window draws at 72%. The automatic factor never takes text below 12 px. Turn **Scale with window** off to keep
*Text scale* × display scaling fixed at every window height.

No window is ever larger than the screen: window sizes and minimums are capped at the screen less a small margin,
and a window that a resolution change left partly off screen is moved back. Windows open at their 1080p size
where it fits, else at a share of the screen (the Missions window at most 42% by 70%, docked right; Issue reports
60% by 72%; Bookmarks 55% by 66%; Cinematics 45% wide; the Info window a third of the width, at least 350 px).
Below about 1024 px of width the right HUD panel drops its FPS and version label rather than reach the left one.

**UI theme** colours the interface only, never the sky. Midnight is near-black, mostly opaque panels with a red
accent; Classic is the same accent and text on lighter, more translucent panels; Navy has blue-black panels and an
azure accent. **Night red** keeps the whole interface dim red, icons, thumbnails and the 3D views included, so
looking at the screen does not spoil dark adaptation outdoors. The theme also applies to the startup graphics
screen.

**Window opacity** is the windows' background. At 100% a window over another hides it completely; lower values let
what is behind show through.

**Settings search and advanced tabs.** A search box at the top of the Settings tab strip filters rows across every
tab in real time (showing matching results under their tab link and section heading). **Show advanced settings** at
the top of the Display tab reveals the advanced tabs (**Clouds**, **Weather**, **Terrain**, **Performance**) and extra
sliders; while hidden, search still counts matches inside them (*"N more in the advanced tabs"*) with a button to
reveal them.

### Dev mode: unbounded values

With **Show advanced settings** on, the Display tab's *Settings* section has **Dev mode: unbounded values**
(`display.dev_unbounded_values`, default off). With it on, a number typed into a slider's value box on the advanced
tabs, the Photometry tab or the Sound tab's advanced rows is applied as typed, instead of being held to the
slider's range. An out-of-range value shows in amber; **-** and **+** step it without snapping it back, and dragging
the slider returns it to the range. Nothing guarantees that the renderer handles such a value well.

It does not cover the Display tab's own steppers (render scale and the like), the volumes or the Cinematics fields.
A few keys are also held to their range when `settings.json` is loaded (the cloud history weights, god rays, the
haze near clouds, the far sea's wave settings, the aurora's manual Kp, the temporal anti-aliasing weights): typed
past it, they keep the value for the session and are clamped again at the next launch.

## The sliders that cost the most

When a preset is close but not quite right, these are the sliders worth adjusting first. Each is on an advanced
tab (turn on *Show advanced settings* in Display) or inside a fold on **Sky** / **Terrain**.

| Slider | Tab | Effect |
|---|---|---|
| March budget | Clouds | Steps per cloud ray. Lower is cheaper; too low and distant clouds along the horizon thin out |
| Light steps | Clouds | Steps toward the Sun from each cloud sample. The main per-sample cost; below about 4 storm tops shimmer |
| Step growth | Clouds | How fast the cloud steps lengthen with distance. Larger is cheaper and coarser far away |
| Full rate above (km) | Clouds | Above this altitude every cloud pixel is recomputed every frame (sharper from orbit, costlier; when quiet above this altitude, the orbit sparse block takes 1 in 9 rays) |
| Adaptive rate while moving (0/1), Sparse when still (0/1) | Clouds | Below *Full rate above*, march only a quarter of the cloud pixels each frame while still, and only the screen tiles with visible cloud parallax at full rate while moving. Off on High and Ultra, on below: turning both on is the largest single saving in cloudy views, at the cost of grain while the history fills in |
| Light march (m) | Clouds | How far each cloud sample looks toward the Sun for its shadow; longer is costlier |
| Accumulation (samples, 0 = off) | Clouds | How many frames a cloud pixel averages; higher cleans up a still view faster after it changes. Free |
| Sun shadow cell (m) | Weather | The cell size of the clouds' shadow volume near you (the shadows on the clouds, the ground and the air). Smaller is sharper and costs a little more |
| God ray reads (near, 8 = full) | Weather | How many times each sky step within 30 km reads the cloud and terrain shadows for the god rays. 4 saves 0.5 to 1 ms with a slightly grainier result in motion |
| View samples (min / max) | Sky (Scattering) | Samples along each sky ray |
| Terrain detail, Terrain shadows | Terrain | The procedural relief on top of the elevation map and its sun shadows: several milliseconds on the ground in mountains, little from aircraft height, nothing from orbit |
| Terrain fade start / end (m) | Terrain | How far the detailed terrain march reaches |
| Fog amount, Dust amount | Weather | Fog and dust have their own small march |
| Lightning rate: storms, Lightning rate: Cb towers, Lightning rate: heavy rain | Weather | All three at 0 turn lightning off |

Some photometry options are expensive at the scale of a million satellites:

- **Part occlusion** (Photometry, *Satellite models*): parts of a modelled satellite shadow and hide each other.
  The default applies it to Starmind only; *All* applies it to every modelled satellite, and with millions of
  satellites that costs roughly ten times the orbit computation.
- **Full-renderer reflections** and **Sharp mirror reflections** (Photometry, *Satellite models*): what satellite
  meshes reflect. They only cost anything when satellites are drawn as meshes.
- **Model shadow maps** (Photometry, `photometry.mesh_shadow_maps`, on): the Sun's shadows on the four largest
  models in view, and on the one you follow or have selected, come from shadow maps, so trusses cast shadows and
  neighbours shadow each other. They cost about the same as the built-in shadows they replace.

### Aerial perspective volume

The sky's light along each view ray (sunlit and shadowed air, the god rays, haze near clouds, city glow, airglow and
a solar eclipse's shadow) is computed once for every tile of a 320 × 180 grid over the screen (6 × 6 pixels at
1920 × 1080) and stored at 48 depths along the tile's ray; every pixel reads it at its own distance. A second limb
volume (320 × 96 × 48, `clouds_v2.sky_ap_limb`, default 1) covers the horizon and orbital limb band. The volume pass
costs 0.3 to 0.7 ms on an RTX 3070 Ti, far less than computing the same light for every pixel, and it is closer to
the exact result than the per-pixel computation at its default step count. Within the horizon/limb band where light
changes quickly across a tile, the sky pass blends in per-pixel integration outside the limb volume's coverage. The
volume is not used above 1000 km, on Potato, or in an HQ photo.

| Setting (Sky tab, *Scattering*) | `settings.json` key | Default |
|---|---|---|
| Aerial perspective volume (0/1) | `clouds_v2.sky_ap` | 1 (0 = per pixel everywhere) |
| Aerial perspective horizon band (deg) | `clouds_v2.sky_ap_band_deg` | 2 |

## Performance tips

- **Start from the preset**, then adjust. Pick the highest preset that holds your target frame rate in the views
  you care about; the cost depends a lot on where you are. If you are close, the automatic render scale fills the
  gap.
- **Storms and thick cloud are the most expensive views**, especially near the ground looking at the horizon.
  Clear skies and views from orbit are cheap.
- **Mountains on the ground** are the most expensive terrain views.
- **The ground is fetched from the internet** on every tier but Potato, and kept on disk. Without a connection, or with **Real
  elevation**, **Satellite imagery** and **Real streets** at 0 (Terrain tab), the built-in maps are drawn
  ([Streamed ground](../rendering/streamed-ground.md)).
- **Cities at night** cost more in wide views with **Fine city lights** up (Terrain tab, *Night lights*). **Street lamps in rows**
  and **Cars at night** switch on the Display tab.
- **Orbital mirrors** (Reflect Orbital) concentrate many beams over a few sites at night; those views cost more
  near the sites.
- **Turning off constellations** in the Constellations tab removes their satellites from the GPU work.
- **Measure**: Settings → **Performance** (an advanced tab) shows the GPU and CPU cost of each pass, smoothed over
  a few dozen frames. *Save snapshot* (also F9) records the numbers with the location, so a slow view can be
  reported exactly.

## Where in the code

- `src/simulations/SatelliteSimUI.cpp`: `applyGraphicsPreset()` (the preset table),
  `recommendedPresetForDevice()`, `seedGraphicsPresetFromDevice()`, `buildSettingsDisplayTab()`,
  `numberField()` (the dev-mode unbounded values).
- `src/simulations/UIPalette.h`: the UI themes (`UI_PALETTE`, `applyUiTheme()`).
- `src/App.cpp`: `runBootChooser()` and `buildBootChooserUI()` (the startup screen and its input).
- `src/simulations/SatelliteSimBootChooser.cpp`: `prepareBootChooser()` (what is offered and pre-selected),
  `applyBootChoice()`, `ensureFullSkyPipelines()` (the deferred full sky shader), `updateBootSafetyNet()`.
- `src/simulations/SatelliteSim.cpp`: the post-intro adjustment in `finishIntro()`, `skyTaaWanted()`,
  `updateDynamicResolution()`, `computeHalfExtent()` and `recreateComputeScaledTargets()` (the clouds following
  the render scale).
- `shaders/sky_taa.comp`: the temporal resolve and upscaler.
- `shaders/sky_ap.comp`, `shaders/include/sky_ap.glsl`: the aerial perspective volume.
- `src/simulations/SatelliteSim.h`: `GraphicsPreset`, `FpsCapMode`.
- The weak-hardware sky shaders are described on [Weak-hardware tiers](../rendering/hardware-tiers.md).
