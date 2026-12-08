# Reflectors and beams

Mirror satellites that reflect sunlight onto chosen places on the night side (the Reflect Orbital
concept): how ground targets are loaded, how each satellite picks a target and aims at it without any
stored state, the beam each one sends down, the per-site light volume and cloud occlusion, where beams
land, the global Reflectors census tab, and how solar parks under the beams respond. How the beams are
drawn (clouds, shafts, ground spots, ocean glitter) is on
[Cloud marching](../rendering/clouds/march.md),
[Weather, rain, lightning, fog](../rendering/clouds/weather.md), and
[Cities, farms and solar parks](../rendering/cities.md); the target file format is on
[Reflector targets](../modding/reflector-targets.md).

## Fleet and mirror design

Reflect Orbital flies 5 000 quad-sail mirrors in 5 sun-synchronous X-ring shells across 600–625 km
altitude (2 planes per shell at the 18:00 dusk and 06:00 dawn nodes, ±18 deg golden-ratio node spread,
±50 m station-kept altitude jitter; see [Orbits](orbits.md#the-reflect-orbital-roster)). Mirrors launch
25 per Starship via a `pez` stack (`data/launches.json`, see [Launches](launches.md)).

Each mirror is a 55 m square quad sail (2 819.3 m² of vapor-deposited aluminium film on 38.7 m half-booms)
using the ultra-sharp Beckmann `"mirror"` preset (\( F_0 = 0.90 \), roughness \( \alpha = 0.0005 \)) with
`0.008` diffuse film/seam scatter (`data/satellite_models/reflect_orbital.json`). During
[The Sun's Fury](kessler.md), 95% of ground-site-aiming mirrors lose attitude control
(`kFuryMirrorLossP = 0.95`) and tumble without emitting beams (see
[Attitude](attitude.md#the-tumble-law)).

## Ground targets

Targets are read once at start from `reflector_targets.json` next to the executable (source:
`data/reflector_targets.json`). Each has a latitude, longitude, a name, an optional `capacity_mw` and a
`kind`:

| Kind | Meaning | Shipped |
|---|---|---|
| `solar` | a photovoltaic park; drawn on the terrain, its trackers follow the beams at night | 59 |
| `agriculture` | a farm-belt point (Iowa Corn Belt) | 1 |
| `daylight` | a high-latitude town given extra light | 7 |
| `none` | no purpose (the observer-spawn pin) | 1 |

The `"Mississippi Delta Farmland (agrivoltaics, representative)"` target (33.5 N, 90.7 W, `"area_km2": 6`)
is `solar` so the opening scene's busiest beam site (~55 km east of the player's starting view) lands on
a drawn solar park. A file without `kind` has it inferred from the name and capacity. Up to 201 targets
are held (`kNumReflectorTargets`, a buffer capacity). If the file is missing, unreadable or empty, random
targets are generated instead, with one fixed at the observer's default spawn point.

For each target the CPU stores its unit ECEF direction and a **ground radius** (Earth radius plus the
3×3 maximum of the coarse CPU elevation model plus a 75 m margin, biasing aim slightly above ground) in
the first half of `reflectorTargetsECEFBuf`, and its demand weight `demandW` in the second half (offset
201): utility solar parks weighted by effective capacity/area \( 1 + 0.55\log_2(1 + \text{effMW}/500) \),
agriculture `0.90`, polar daylight towns `0.75`, and the spawn pin `0.50`.

## Choosing a target: deterministic lock windows

A mirror satellite must pick one target among those it can serve, keep it long enough to be useful, and
move to another when it cannot serve it any more. The choice must also be a pure function of sim time, so
that time reversal and jumps give the same picture (see
[Reversibility](index.md#reversibility-state-is-a-function-of-sim-time)). The design: **fixed sim-time
windows** of length \( W \) (the "Target lock window", default 45 s). Within a window a satellite's target
is constant, and it is decided from the geometry at the window's **start**.

### Per-satellite phase

If every satellite's windows began at the same instants, the whole fleet would retarget at once, a
synchronised wave of motion. Each satellite \( i \) therefore offsets its windows by a hash of its index:

\[
f_i = \operatorname{fract}\!\left(\frac{t}{W} + \frac{h(i)}{2^{32}}\right),
\]

which is exactly the window fraction of the shifted time \( t + W h(i)/2^{32} \). The CPU computes
\( \operatorname{fract}(t/W) \) in double and the shader adds the offset, so no per-satellite state is
needed. \( h \) is a 32-bit integer mixing hash (`hashU()`).

### The window's start instant, exactly

The window began \( \delta = -f_i W \) seconds ago. The shader evaluates the satellite's position and the
Earth's rotation there by shifting its inputs:

\[
\Delta t_\text{start} = \Delta t + \delta, \qquad \theta_\text{start} = \theta_\text{now} + \omega_\oplus\,\delta.
\]

This is exact rather than approximate: in this model both the orbital phase and GMST are linear in time,
so evaluating at a shifted time is the same as having computed them for that instant. The only
approximation is that the Sun's direction is held constant over a window; it moves about
0.001 deg in 90 s. (Numerically, the shader evaluates these window-start positions with a plain float
phase product, good to a few hundred metres along-track, rather than the two-float product of
[the main orbit](orbits.md#the-orbital-phase-in-two-float-arithmetic); that matters only for a target
sitting exactly at the elevation threshold.)

### Eligibility and the winner

At an evaluation instant (`findWinner()`), every loaded target \( k \) is tested:

1. **Sun depression:** at least 1 deg below the target's horizon,
   \( \hat{\mathbf{g}}_k\cdot\hat{\mathbf{s}} < -0.01745 \), with \( \hat{\mathbf{g}}_k \) the target's ECI
   direction at that instant.
2. **Elevation:** the satellite stands at least \( e_\text{min} \) above the target's horizon,
   \( \hat{\mathbf{g}}_k\cdot\widehat{(\mathbf{r}_\text{sat} - \mathbf{g}_k)} \ge \sin e_\text{min} \)
   ("Min beam elevation", default 20 deg).

Among the eligible targets the satellite takes the one with the highest score:

\[
\text{score}(i, k) = \frac{\cos i \cdot \sin e \cdot e^{-0.134\,\text{am}}}{\max(\text{slantMm}^2,\ 0.01)}
\cdot w_\text{dusk} \cdot w_\text{demand} \cdot \operatorname{mix}(0.55,\ 1.0,\ \text{pairScore}(i, k)),
\]

where \( i \) is the mirror incidence angle, \( e \) the beam elevation at the site, \( \text{am} \) the
Rozenberg airmass, \( w_\text{dusk} \in [0.35, 1.0] \) a smooth preference for dusk/dawn sites near the
terminator, \( w_\text{demand} \) the target's demand weight, and
\( \text{pairScore}(i, k) = h(i \cdot 2654435769 \oplus h(k)) / 2^{32} \) an all-integer hash of the
(satellite, target) pair (`hashU()`). Because `pairScore` is fixed for a given satellite and target while
the physical yield keeps beams efficient, satellites hold steady locks on nearby, well-angled sites without
chasing grazing-incidence horizon targets or synchronised jumps. Integer arithmetic keeps the score exact
for any index; the CPU mirror in `SatPhotometry.cpp` reproduces the GPU's evaluation so ties break
identically.

When no target is eligible, the mirror parks **edge-on to the Sun** (`idleStowIdeal()`) rather than
pre-aiming at a night site, and emits no beam.

## Aiming: a rate-limited ease in closed form

The mirror normal that sends sunlight from the satellite at \( \mathbf{r} \) to a ground point
\( \mathbf{g} \) bisects the Sun and the target directions:

\[
\hat{\mathbf{n}}(\mathbf{g}) = \widehat{\hat{\mathbf{s}} + \widehat{\mathbf{g} - \mathbf{r}}}.
\]

Within each window the mirror eases from where it was aimed when the window began toward the live ideal,
at no more than a maximum angular rate \( \dot\theta_\text{max} \) ("Mirror max slew rate", default
0.75 deg/s, UI range 0.001 to 3.0 deg/s):

- **Start aim** \( \hat{\mathbf{n}}_0 \): the ideal toward the **previous** window's winner (or
  `idleStowIdeal()` if none), evaluated at this window's start. One window of look-back, itself a pure
  function of time.
- **Destination at start** \( \hat{\mathbf{n}}_1 \): the ideal toward this window's winner (or
  `idleStowIdeal()`) at the same instant. The angle \( \Delta = \angle(\hat{\mathbf{n}}_0, \hat{\mathbf{n}}_1) \)
  is fixed for the window.
- **Duration** \( \tau = \operatorname{clamp}(\Delta / \dot\theta_\text{max},\ 0.001\,\text{s},\ W) \).
- **Aim now**: \( \hat{\mathbf{n}} = \widehat{\operatorname{mix}\big(\hat{\mathbf{n}}_0,\ \hat{\mathbf{n}}_\text{live},\ \operatorname{smoothstep}(0, \tau, f_i W)\big)} \),
  where \( \hat{\mathbf{n}}_\text{live} \) is the ideal toward this window's winner (or `idleStowIdeal()`)
  at its **current** position.

When the winner does not change (the common case), \( \Delta = 0 \) and the mirror simply tracks its
target for the whole window. A swing is capped at one window, so it can never run into the next
window's independently computed ease. The angle left between the eased and the live aim is reported per
beam as `aimErrorRad`; while it is non-zero the beam is still slewing and does not land on its site.

The attitude law `sun_reflect_ground_site` (see [Attitude](attitude.md#targets)) consumes this aim, so a
geometry model can mount its mirror on any group; legacy `TargetedReflector` types use it as their
primary surface. `satGroundSiteIdeal()` (`src/simulations/SatPhotometry.cpp`) is the double-precision CPU
mirror used by the selection readout, traces and the mesh renderer.

## The beam

Every mirror satellite with an eligible target and a lit mirror appends a beam to `reflectBeamsBuf`
(capacity 2048, `BEAM_MAX_ACTIVE`), recording the satellite and target positions relative to the
observer, the mirror's current reflected direction \( \hat{\mathbf{d}} =
\operatorname{reflect}(-\hat{\mathbf{s}}, \hat{\mathbf{n}}) \), the target index and the quantities below.

### Power

The power the mirror sends down, in the beam's own units:

\[
P = S\, A\, F_0\, (\hat{\mathbf{n}}\cdot\hat{\mathbf{s}})_+\, g\, \ell,
\]

with \( S = 1361 \) W m⁻² the solar constant, \( A \) the mirror area, \( F_0 \) its reflectance,
\( g \) the "Beam gain" setting and \( \ell \) the satellite's **Earth-shadow factor**: the same soft
umbra/penumbra cone (`litFactor`) that dims the satellite's own brightness, 1 in sunlight and 0 in the
umbra. For a geometry model, \( A \) and \( F_0 \) are the total area and area-weighted Fresnel reflectance
of the lobes facing along the site-aimed axis; a model with no such face emits no beams.

A mirror beams only while it is sunlit. In the penumbra its beam dims with \( \ell \); in the umbra
\( P = 0 \), so no beam is appended and no ground spot, cloud light, shaft or beam sound comes from it,
even when the mirror still faces the Sun's direction and its target is eligible. Dawn-dusk mirror orbits
are almost always sunlit; mirrors on other orbits go dark as they pass into the Earth's shadow.

### Footprint, air attenuation, and display brightness

The dominant spreading of a reflected beam is not diffraction (about \( 10^{-8} \) rad for a 55 m
mirror) but the size of the Sun: even a perfectly flat mirror reflects a cone of the Sun's angular
radius. The spot on the ground is therefore an image of the solar disk, of radius

\[
R_\text{spot} = r_m + L\,\tan\theta_\odot, \qquad r_m = \sqrt{A/\pi}, \quad \theta_\odot = 0.004654\ \text{rad},
\]

with \( L \) the slant range from mirror to target and \( \theta_\odot \) the Sun's angular radius
(0.2666 deg). Its **mean irradiance** is the reflected power spread over the disk:

\[
\bar{E} = \frac{A\,F_0\,(\hat{\mathbf{n}}\cdot\hat{\mathbf{s}})_+}{\pi R_\text{spot}^2}\ \ \text{(in Suns)}.
\]

A 55 m square mirror at 600–625 km altitude produces a ~5.6–5.9 km nadir spot (stretching by
\( 1/\sin e \) at lower elevations) with about \( 6 \times 10^{-5} \) Suns (~32× full Moon) per mirror;
a site served by 100–600+ mirrors at once receives the sum. Inside the solar-disc footprint, the mirror
itself shines at ~mag \( -15 \) to \( -16.8 \) via the sharp Beckmann solar-disc convolution, dropping
past the limb to ~mag \( +0.4 \) to \( +2.1 \) sunlit spacecraft outside the beam (see
[Photometry](photometry.md#the-suns-disc-as-a-source)).

- **Radial profile (`bvDisk()` / `beamDisk()`):** an energy-conserving limb-darkened solar disk softened
  across \( 0.68\text{–}1.12\,R_\text{spot} \) (centre peak \( 1.40\times \) the mean).
- **Clear-air extinction & Rayleigh reddening (`beam_vol_warp.glsl`):** `bvAirTransmit()` attenuates
  incoming beam irradiance per cell using Rozenberg spherical-Earth airmass against Rayleigh and aerosol
  optical depths, and `bvAirTint()` applies luminance-normalized Rayleigh reddening so low-elevation
  shafts, clouds, terrain, and sea warm smoothly toward amber without changing zenith colour (matching
  `atmRayleighTint()` on satellite flares; see [Visibility](visibility.md#rayleigh-reddening)).
- **Display compression & auto-exposure:** summed physical irradiance \( E \) (in Suns) passes through
  `bvDisplayE(E, gain)` (`(gain / 280) * (E + 0.65 * E / (E + 0.0010))`), applied once per site against
  its unshadowed total (`bvSiteScale(E_site)`) inside `cloud_v2_beamvol.comp` and `cloud_refl.comp` so
  cloud shadows \( \exp(-\text{od}) \) and `bvDisk` edges remain linear while lifting a single 55 m mirror
  clearly above moonlight and softly compressing hundreds of converged mirrors below noon daylight.
  `SatelliteSim::readExposureMeter()` engages stop-down auto-exposure at night when an active beam volume
  site lies within 200–350 km (`cv2BeamNearWeight`), plus gentle upward dark-adaptation (`+1.5 EV`) in
  very dark twilight or airglow scenes, controlled via **Auto exposure** (`Auto target` default `0.40`) in
  the bottom-right View popup.
- **Beam-glow dome (`beamGlowDome`):** per-beam tropospheric skyglow accumulates in 16 azimuth sectors and
  feeds into the shared star/satellite sky gate and atmospheric visibility; see
  [Visibility](visibility.md#beams).

The same irradiance lights what is in the beam's air: cloud, rain and snow shafts (with the bow opposite the
satellites in rain and ice optics around them in snow), and the rain and snow particles around an observer
standing in a beam, for which the CPU sums the beams' irradiance at the eye. See
[Weather: rain shafts](../rendering/clouds/weather.md#rain-shafts) and
[Precipitation at the eye](../rendering/clouds/weather.md#light).

## Beam light volume and cloud occlusion

When `clouds_v2.beam_volume` is enabled (default `1`), converged beam lighting is baked once per frame into
per-site light volumes (`shaders/cloud_v2_beamvol.comp`, `shaders/include/beam_vol.glsl`) and a
screen-space shaft volume:

- **Four site boxes with hysteresis:** up to 4 active sites receive a ±200 km box (−2.5 to 15.5 km
  altitude, 281 m levels) with `asinh`-warped horizontal columns (0.58 km wide at the site to ~10 km at
  the walls). Below-horizon sites past the 60 km shaft horizon are culled. Active sites are scored by
  summed irradiance / \( (1 + (\text{distance}/150\ \text{km})^2) \): a holder keeps its box while in the
  best 8 unless an unslotted top-4 site outscores it by 1.25×, guaranteeing the site under the eye gets a
  box without frame-to-frame slot thrashing.
- **Per-beam cloud and terrain shadows:** every converged beam on a boxed site casts 20×20 shadow rays
  along its own direction through the box's density bake (terrain mountains shadow low beams against the
  elevation map). Clouds read the volume once per sample (using the delta-Eddington `cv2DiffuseField`
  multiple-scattering model with a 600 m 3-step near-shadow handoff `kBvNearM` and subtle Rayleigh air fill
  plus ground bounce) and take three short reads up the beams for anisotropic cloud lobes. Because a site is
  served by 100–200+ mirrors spread across the sky, combined shadows are naturally soft while single-beam
  shadows remain sharp.
- **Shaft volume (`320 x 180 x 64`):** `cloud_v2_beamvol.comp` (`kMode 3`) integrates scattered light
  toward the eye to each log-spaced slice's **far** end (RGB) and records the slice's centroid fraction in
  alpha for power-law reconstruction (`bvShaftAt()`), stepping up to 16 times per slice inside boxes and
  continuing seamlessly across 15.5–60 km upper-air columns (narrowing as \( 1/f_\text{cone}^2 \)). It
  outputs true 3D site distance `tShaft` so `cloud_v2_resolve.comp` reprojects distant columns smoothly.
- **Ground, sea, and per-beam march:** boxed sites light terrain albedo/slope normals and ocean Beckmann
  wave glitter directly from the volume. Alongside the volume, `beam_self_march.comp` marches each beam's
  actual reflected ray through `cv2Field` (up to 96 steps of ~200 m) to record per-beam transmittance
  \( T = \prod_j e^{-\sigma_j \Delta s} \) and block altitude into `reflectBeamsBuf` for CPU readback,
  solar-park tracker aiming, and uncovered/distant `GroundBeamsBuf` spots.

## Where the beam lands

The CPU reads the beam list back each frame and builds the ground spots. A beam lands where its reflected
ray meets the sphere of its **target's own ground radius** (minus the 75 m margin, never below sea
level), not the sea-level sphere: a beam arriving at 20 deg on a site 1.7 km up would otherwise land about
5 km beyond it. Uncovered spots in `sat_sky.frag` (`GroundBeamsBuf`) project perpendicular to the beam ray
for true \( 1/\sin e \) ground ellipses. A spot's weight is

\[
w = P \cdot f_\text{range} \cdot f_\text{elev} \cdot T,
\]

where \( f_\text{range} \) fades the spot out between 900 and 1100 km from the observer to the site
("Beam max range", default 1100 km, faded over the last 200 km) and \( f_\text{elev} \) fades it below
5 deg of beam elevation. The 256 strongest spots (ranked by \( P \), a quantity that changes smoothly)
are kept.

The list is one frame old when read, so the CPU rebases it rigidly: positions move with both the
observer frame's rotation and the eye's own displacement over the frame; directions with the rotation
only.

## The Reflectors tab (Missions window)

The Missions window's fourth tab, **Reflectors** (`src/simulations/SatelliteSimReflectorSites.cpp`;
harness `missions reflectors`, `missions tab reflectors`), lists every site on Earth currently receiving
Reflect Orbital beams, sorted busiest-first. Each row shows the site kind (`SOLAR` / `FARMLAND` /
`POLAR TOWN`), name, sunlit mirror count, mean beam arrival azimuth and elevation, and local Sun
elevation, with a **Watch** button that places the observer at 1× time 15 km from the site, side-on to its
mean beam, looking 1.5 km above it.

The global counts come from a GPU census (`sat_orbit.comp` compiled a second time with `-DSAT_CENSUS`),
which runs `findWinner()` for every live mirror globally while the tab is open (or queried via the harness)
with negligible GPU cost.

## Solar parks under the beams

For the 8 nearest `solar` targets within 2500 km of the observer, the CPU lays out a PV park:

| Property | Value |
|---|---|
| area | `area_km2`, else 2.2 ha per MW of `capacity_mw` (at least 1 km²) |
| mount | single-axis north-south trackers in the Americas, India and Australia; fixed tilt elsewhere (`"mount"` overrides) |
| tracker rows | 5.8 m pitch, 2.4 m panels |
| fixed rows | 8 m pitch, 4 m tables, tilted toward the equator by 0.8 × latitude (10 to 35 deg) |

**Trackers turn toward the light.** About their north-south axis, a tracker faces the Sun while it is
more than about 1.7 deg up at the site; otherwise the strongest beam landing within the park; otherwise it
stows flat. The angle is clamped to \( \pm 55 \) deg and eased with an 8 s time constant, so a beam swap
turns the rows rather than snapping them. (This easing is over wall-clock time and is not reversible.)
Each beam's glint off the panels, seen from other directions, is drawn by the terrain shader; see
[Cities, farms and solar parks](../rendering/cities.md).

## Settings

| UI label (Beams / View tab) | `settings.json` key | Default |
|---|---|---|
| Target lock window (s) | `clouds.reflector_lock_window_s` | 45 |
| Mirror max slew rate (deg/s) | `clouds.mirror_max_rate_deg_per_sec` | 0.75 |
| Min beam elevation (deg) | `clouds.reflector_min_elev_deg` | 20 |
| Beam gain | `clouds.beam_gain` | 0.0088 |
| Beam max range (m) | `clouds.beam_max_range_m` | 1 100 000 |
| (no UI) beam light volume | `clouds_v2.beam_volume` | 1 |
| (no UI) solar parks drawn | `clouds.solar_arrays` | on |

## Where in the code

| File | Function / symbol |
|---|---|
| `src/simulations/SatelliteSim.cpp` | `loadReflectorTargets()`, `computeReflectorTargetElevationRadius()`, `fillSolarSites()`, `readExposureMeter()`, beam readback and volume slot assignment in `recordCompute()` |
| `src/simulations/SatelliteSimReflectorSites.cpp` | Missions > Reflectors tab (`missions reflectors`) |
| `shaders/sat_orbit.comp` | `hashU()`, `pairScore()`, `findWinner()`, `idleStowIdeal()`, `idealTowards()`, ground-site & `-DSAT_CENSUS` passes |
| `src/simulations/SatPhotometry.cpp` | `satGroundSiteIdeal()`, `findWinner()`, `idleStowIdeal()` (CPU mirror) |
| `shaders/cloud_v2_beamvol.comp`, `shaders/include/beam_vol.glsl`, `shaders/include/beam_vol_warp.glsl` | 4-site beam light volume, 20×20 cloud/terrain shadows, 320×180×64 shafts, `bvDisk()`, `bvAirTransmit()`, `bvAirTint()`, `bvDisplayE()` |
| `shaders/beam_self_march.comp` | per-beam cloud transmittance for `reflectBeamsBuf` |
| `shaders/include/reflect_beam.glsl` | `ReflectBeam`, `BEAM_MAX_ACTIVE` |
| `data/reflector_targets.json` | the shipped target list |
