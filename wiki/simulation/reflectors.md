# Reflectors and beams

Mirror satellites that reflect sunlight onto chosen places on the night side (the Reflect Orbital
concept): how ground targets are loaded, how each satellite picks a target and aims at it without any
stored state, how an idle mirror parks, the beam each one sends down, its physical and display
brightness, the per-site light volume and cloud occlusion, where beams land, the global Reflectors census
tab, and how solar parks under the beams respond. How the beams are
drawn (clouds, shafts, ground spots, ocean glitter) is on
[Cloud marching](../rendering/clouds/march.md),
[Weather, rain, lightning, fog](../rendering/clouds/weather.md), and
[Cities, farms and solar parks](../rendering/cities.md); the target file format is on
[Reflector targets](../modding/reflector-targets.md).

## Fleet and mirror design

Reflect Orbital flies 50 000 quad-sail mirrors in three sun-synchronous bands near the terminator: 20 000 at 600 to
650 km, 15 000 at 880 to 900 km and 15 000 at 1245 to 1270 km (see [Orbits](orbits.md#the-reflect-orbital-roster) for what
of this is published and what is assumed). The roster set **5k mirrors**, and the browser and phone builds, fly only the
first 5 000, at 600 to 625 km. Mirrors launch 25 per Starship via a `pez` stack (`data/launches.json`, see
[Launches](launches.md)).

Each mirror is a 55 m square quad sail (2 819.3 m² of vapor-deposited aluminium film on 38.7 m half-booms)
using the ultra-sharp Beckmann `"mirror"` preset (\( F_0 = 0.90 \), roughness \( \alpha = 0.0005 \)) with
`0.008` diffuse film/seam scatter (`data/satellite_models/reflect_orbital.json`). The film's back is matte black; see
[Satellite meshes](../rendering/satellite-meshes.md#a-reflect-orbital-mirror-beside-its-beam). During
[The Sun's Fury](kessler.md), 95% of ground-site-aiming mirrors lose attitude control
(`kFuryMirrorLossP = 0.95`) and tumble without emitting beams (see
[Attitude](attitude.md#dead-satellites)).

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

When no target is eligible, the mirror parks in its idle stow rather than pre-aiming at a night site, and
emits no beam.

### The idle stow

An idle mirror parks **knife-edge to both the Sun and the Earth** (`idleStowIdeal()`). Its normal is

\[
\hat{\mathbf{n}}_\text{stow} = \widehat{\hat{\mathbf{s}} \times \hat{\mathbf{d}}}, \qquad \hat{\mathbf{d}} = -\hat{\mathbf{r}}\ \text{(nadir)},
\]

so the film's plane contains both the Sun line and the local vertical. Two things follow:

- **No sunlight is reflected anywhere.** The film is edge-on to the Sun.
- **No ground observer sees the Earth in the film.** The normal is horizontal. A ray from any ground point
  reaches the satellite climbing (by at least the 24 deg dip of the horizon at 600 km), and a mirror with a
  horizontal normal sends it on still climbing, to the sky.

What an idle mirror still shows is its sunlit booms and bus, about magnitude 4 to 6 overhead.

The rule is undefined when the Sun is on the nadir line (over the subsolar point, or behind the Earth).
There the mirror turns about the Sun line, never toward it; the code falls back to
\( \hat{\mathbf{s}} \times \hat{\mathbf{z}} \). Dawn-dusk orbits stay far from that geometry: at 600 to 625 km and
±18 deg of node spread they never come within 54 deg of it, and the stow direction turns at 0.076 deg/s at most.

Other ways to park a 2 819 m² mirror are worse for the sky. Idle mirror-hours brighter than magnitude 3
above 10 deg of elevation, summed over 5 000 mirrors at 600 to 625 km on three nights through the year (near an
equinox and both solstices) at two sites:

| Stow | Twilight | Dark | Why |
|---|---|---|---|
| knife-edge to Sun and Earth (this one) | 0 | 0 | |
| edge-on to the Sun, film facing down | 386 | 18 | the sunlit Earth is mirrored in the film: magnitude 0 to 2 at dusk |
| facing the Sun | 407 | 43 | for part of each orbit the film still faces the sunlit Earth; it also takes the full sunlight pressure, about 0.024 N |
| edge-on to the airflow, tilted 10 to 15 deg toward the zenith | 252 | 27 | reflects the Sun safely to space, but the film's 0.8% diffuse scatter of direct sunlight is magnitude 1 to 2 |

The knife-edge stow has costs a real operator would weigh, which the simulation does not model. In a
dawn-dusk orbit its normal lies near the velocity, so the sail faces the airflow (orbit-mean
\( |\hat{\mathbf{n}}\cdot\hat{\mathbf{v}}| \) 0.94, about 0.026 N of drag at 600 km at mean solar activity),
and the mean slew from tracking a site to the stow is 95 deg.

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
(capacity 8192, `BEAM_MAX_ACTIVE`; 2048 in the browser), recording the satellite and target positions relative to the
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
\( 1/\sin e \) at lower elevations) with about \( 5.7 \times 10^{-5} \) Suns (about 23 full Moons) per
mirror. From a higher band the same light covers more ground: an 8.4 km spot at half the irradiance from 900 km, a
12 km spot at a quarter from 1270 km. A site served by hundreds of mirrors at once receives the sum. Inside the solar-disc footprint, the mirror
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
- **Auto-exposure:** `SatelliteSim::readExposureMeter()` engages stop-down auto-exposure at night when an
  active beam volume site lies within 200–350 km (`cv2BeamNearWeight`), plus gentle upward dark-adaptation
  (`+1.5 EV`) in very dark twilight or airglow scenes, controlled via **Auto exposure** (`Auto target`
  default `0.40`) in the bottom-right View popup.
- **Beam-glow dome (`beamGlowDome`):** per-beam tropospheric skyglow accumulates in 16 azimuth sectors and
  feeds into the shared star/satellite sky gate and atmospheric visibility; see
  [Visibility](visibility.md#beams). Nothing draws the dome itself, so while the beam light volume (below)
  holds a site, the sky brightness that gates the Milky Way, the zodiacal light and the faint stars takes
  only the dome's isotropic glow near a lit site, not its directional sectors
  ([Atmosphere and sky](../rendering/atmosphere-and-sky.md#milky-way)).

The same irradiance lights what is in the beam's air: cloud, rain and snow shafts (with the bow opposite the
satellites in rain and ice optics around them in snow), and the rain and snow particles around an observer
standing in a beam, for which the CPU sums the beams' irradiance at the eye. See
[Weather: rain shafts](../rendering/clouds/weather.md#rain-shafts) and
[Precipitation at the eye](../rendering/clouds/weather.md#light).

### Two scales: physical and display

A site's light exists in two scales.

**Physical**: irradiance in Suns, as above. One mirror overhead is \( 5.7 \times 10^{-5} \) Suns; 84
mirrors on one site are \( 1.7 \times 10^{-3} \) Suns, about 200 lux.

**Display**: what the eye view draws. The eye view's night is not rendered at physical ratios: its
moonlight is drawn at the "Moon gain" setting (0.013 display Suns for a full Moon of
\( 2.5 \times 10^{-6} \) Suns), about 5 000 times the physical ratio. Beam light drawn at its physical
value beside that moonlight would be invisible, and
drawn at moonlight's ratio it would be far above noon. The display mapping is a power law through the
eye's own Moon, plus the physical term so that the mapping never falls below the light itself:

\[
D(E) = E + 0.013 \left(\frac{E}{2.5 \times 10^{-6}}\right)^{0.25} = E + 0.3269\,E^{0.25}
\]

in display Suns at the default "Beam light on cloud" of 280; `bvDisplayE(E, gain)` is
\( (\text{gain}/280)\,D(E) \). A beam with the full Moon's irradiance is drawn exactly as moonlight, and
ten times the light is \( 10^{0.25} = 1.78 \) times brighter on screen. The mapping is monotonic at every
mirror count:

| On the site | Physical (Suns) | Display (display Suns) | Against moonlight |
|---|---|---|---|
| 1 mirror | \( 5.7 \times 10^{-5} \) | 0.028 | 2.2× |
| 5 mirrors | \( 2.7 \times 10^{-4} \) | 0.042 | 3.2× |
| 16 mirrors | \( 7.4 \times 10^{-4} \) | 0.055 | 4.2× |
| 84 mirrors | \( 1.7 \times 10^{-3} \) | 0.068 | 5.2× |

At the night exposure (×20), 84 mirrors land at 0.76 of the level noon reaches. A curve with a knee
instead of a power law (a saturating term added to \( E \)) puts a handful of mirrors above noon and stops
growing past about 17 mirrors, so a busy site and a very busy one look the same.

**Below one full Moon the mapping rolls off to 0.** A pure power law's display-to-physical ratio grows
without bound as the light goes to zero, so a faint or dying beam would be boosted tens of thousands of times
and a fading ghost would glow at half moonlight. The shader's form carries a knee at the full Moon's
irradiance, `kBvEyeKnee` \( = 2.5 \times 10^{-6} \) Suns:

\[
D(E) = E + 0.3269\,E\,(E + 2.5 \times 10^{-6})^{-0.75}
\]

Above a few full Moons this is the power law (at 1 to 84 mirrors within 0.1 to 3.2 percent of it, the table
above); below the knee it is linear in \( E \), so it reaches 0 with the light, with a finite ratio (at most
about 5 200 times the physical light, the full Moon's boost). It is monotonic at every count.

The mapping is applied **once per site**, as a factor on the site's summed, unshadowed irradiance:
`bvSiteScale(E_site)` \( = (1 + 0.3269\,(E_\text{site} + 2.5 \times 10^{-6})^{-0.75}) / 280 \), the ratio of
display to physical light for that site. Every cell, cloud sample, ground point and shaft of the site is multiplied by the same
factor, so cloud shadows \( \exp(-\tau) \) and the spot's `bvDisk` edge stay linear. The CPU's
`bvSiteScaleCpu()` is the same expression, used for the ground spots of sites without a box and for the
beam light on rain at the eye.

!!! warning "Invariant"
    `bvSiteScale()` in `shaders/include/beam_vol_warp.glsl` and `bvSiteScaleCpu()` in
    `src/simulations/SatelliteSim.h` must stay the same expression, and the scale must be applied to a
    site's unshadowed total, never to a cell's irradiance after shadows or the disk profile. Otherwise a
    site changes brightness when it gains or loses a box, or its shadows lose contrast.

**Photo mode reads the physical scale.** An exposure bakes the light volume without the display factor.
Live View, which is drawn inside the eye's frame, divides it out again: on the ground through the scale
stored in the volume's ground header, and on clouds and shafts through a per-ray estimate of the beam
light's share from the beam list. On the ground and the shafts its meter agrees with the exposure's own
to 0.1 EV; the exposure meter's scene render leaves satellites out, so with the mirrors themselves in the
frame Live View reads higher. Summed over a spot, the ground's light in the physical render is within 3%
of the beams' power. See [Photo mode rendering](../rendering/photo-mode.md).

## Beam light volume and cloud occlusion

When `clouds_v2.beam_volume` is enabled (default `1`), converged beam lighting is baked once per frame into
per-site light volumes (`shaders/cloud_v2_beamvol.comp`, `shaders/include/beam_vol.glsl`) and a
screen-space shaft volume:

- **Four site boxes:** up to 4 active sites receive a ±200 km box (−2.5 to 15.5 km altitude, 281 m
  levels) with `asinh`-warped horizontal columns (0.58 km wide at the site to ~10 km at the walls). Which
  sites hold a box, and how a box changes hands, is [below](#which-sites-get-a-box). A site without a box
  keeps its ground spot and its upper-air shaft, and has no light in the air below 15.5 km. That shaft is drawn
  from the site's beams merged into tracked cluster lights, from 15.5 km up, feathered in over 15.5 to 21.5 km
  (`smoothstep`) so it has no hard floating bottom edge.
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
  A boxed site's upper-air columns are tested in the site's own box frame, after a conservative 900 km bounding
  sphere round the site culls the view rays that cannot meet any of them; a tile whose ray meets no box and no
  column is cleared at once. In the bake, a block with no beam near it writes zeros and returns, and a shadow
  ray stops reading the cloud and terrain once its optical depth passes 16.
- **Ground, sea, and per-beam march:** boxed sites light terrain albedo/slope normals and ocean Beckmann
  wave glitter directly from the volume. Alongside the volume, `beam_self_march.comp` marches each beam's
  actual reflected ray through `cv2Field` (up to 96 steps of ~200 m) to record per-beam transmittance
  \( T = \prod_j e^{-\sigma_j \Delta s} \) and block altitude into `reflectBeamsBuf` for CPU readback,
  solar-park tracker aiming, and uncovered/distant `GroundBeamsBuf` spots.

### Sites with hundreds of mirrors

With 50 000 mirrors, 3600 to 4400 beams stand above one horizon and the busiest sites have several hundred each. Three
lists have room for fewer, and each is shared so that no site loses light:

- **The light volume** takes 512 beams in all and at most 256 a site (`kBvMaxBeams`, `kBvSiteBeams`). `fairShare()`
  splits the places among the boxed sites. A site with more beams than places is drawn with a fixed subset of its
  mirrors, chosen by a hash of the satellite, each scaled so the subset carries the light of all.
- **The ground spots** share their 256 places among the sites in the same way.
- **The drawn beam lines.** Past 640 beams a fixed share of the mirrors draws them, each brighter by what is left out
  (`beamLineShare()` in `cloud_march.comp`).

Because the subset follows the satellite's identity, it does not flicker as beams come and go. At or below the limits
every beam is drawn. Standing at a lit site in the three bands takes 19.6 ms of GPU time a frame (RTX 3070 Ti,
1600×900), against 11.8 ms with 5 000 mirrors.

!!! warning "Invariant"
    `BEAM_MAX_ACTIVE` in `shaders/include/reflect_beam.glsl` must equal `kMaxActiveBeams` in
    `src/simulations/SatelliteSim.h`, and `kBvSiteBeams` must equal `kBvListMax` in `cloud_v2_beamvol.comp`. The browser
    build patches the first pair to 2048 (`web/tools/build_shaders.py`).

### Which sites get a box

Each frame the CPU ranks every site that has a lit beam and lies within the observer's geometric horizon
distance plus 1 000 km:

\[
\text{rank} = \frac{\sum_i E_i}{1 + (d / 150\ \text{km})^2} \cdot 1000^{\,1 - \operatorname{smoothstep}(50\ \text{km},\ 100\ \text{km},\ d)},
\]

with \( E_i \) each beam's irradiance in Suns and \( d \) the eye's distance to the site. The second factor
is 1000 inside 50 km and 1 from 100 km on, eased in the exponent so that no site sits on a cliff it could
flicker across. Its purpose: **the site the eye is at holds a box while it has one lit beam**. One low beam
of \( 5 \times 10^{-6} \) Suns at the eye outranks 80 mirrors 150 km away. Without it, a site two
kilometres from the eye whose beams thin out during a handover of its mirrors loses its box to a busy site
hundreds of kilometres away, and with the box all of its light in the air. From 100 km on, and from orbit,
the ranking is by light and distance alone.

Slots are sticky:

- A site keeps its box while it is among the best 8.
- One of the best 4 without a box claims the box of the weakest holder outside the best 4, when it
  outranks that holder by 1.25×. Once the claim is made it stands while the claimant is ahead at all, so a
  pair near 1.25× does not hover.
- A holder with no lit beam left frees its box at once.

**A box changes hands as a fade.** The holder's share of its light falls to zero over 1 s (a smoothstep of
frame time), the box is then baked whole for the new site, and the new site's share rises over 0.5 s. The
share multiplies each beam's irradiance in the box, and the bake is linear in it, so the light in the air,
on cloud and on the ground follow together. The ground does not go dark: the fading site's ground spots
(below) take over the ground's share as the box gives it up. If the claim lapses mid-fade, the holder
fades back in. The site's display factor is computed from its whole sum throughout, so a site is equally
bright with and without a box.

While a site holds a box the shaft pass masks its cluster lights (`bvSiteAt()`): the box draws that light.
When the box closes (its holder has no lit beam left, or its fade reaches zero) and on a jump of the eye,
the site's leftover clusters are retired at once, together with any copy already sent to the cloud-light
list. Otherwise clusters that no beam feeds any more, still decaying, would unmask all together as the box
closes, as detached puffs of light floating at 15.5 km.

A jump of the eye (more than 20 km in one frame: a bookmark, an issue report's view, the first frame) is a
cut: fades end at once on that frame and the 8 after it, since the beam list is a readback two frames old.

The ranking does not know where the camera looks. A site more than 100 km from the eye can lose its box to
a busier one while it is in view; it does so with the fade. A site's upper-air shaft above 15.5 km is not
part of the fade.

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
5 deg of beam elevation. The list holds 256 spots, shared among the sites
([above](#sites-with-hundreds-of-mirrors)).

A boxed site's ground is lit from its box. A site without a box draws its ground spots from this list, at
the physical irradiance: each beam's \( A F_0 \cos i / (\pi R_\text{spot}^2) \), times the clear-air
transmittance, the cloud transmittance \( T \), the sine of the beam's elevation and the disk profile. The
eye view multiplies it by the site's display factor, the same one a box would use; photo mode's exposures
read it as it is.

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
| Target lock window (s) | `clouds.reflector_lock_window_s` | 60 |
| Mirror max slew rate (deg/s) | `clouds.mirror_max_rate_deg_per_sec` | 0.25 |
| Min beam elevation (deg) | `clouds.reflector_min_elev_deg` | 20 |
| Beam gain | `clouds.beam_gain` | 0.009 |
| Beam max range (m) | `clouds.beam_max_range_m` | 1 100 000 |
| Beam light on cloud | `clouds_v2.beam_light` | 280 |
| Moon gain | `clouds.moon_gain` | 0.013 |
| Matte black booms (all Reflect mirrors) (Constellations tab, Mitigation Lab) | `photometry.reflect_matte_booms` | off |
| (no UI) beam light volume | `clouds_v2.beam_volume` | 1 |
| (no UI) solar parks drawn | `clouds.solar_arrays` | on |

The Mitigation Lab tab of the Missions window sets the lock window, the slew rate and the minimum
elevation together through presets; see [Missions](../using/missions.md). It never changes the beam gain.

## Where in the code

| File | Function / symbol |
|---|---|
| `src/simulations/SatelliteSim.cpp` | `loadReflectorTargets()`, `computeReflectorTargetElevationRadius()`, `fillSolarSites()`, `readExposureMeter()`, `fairShare()`, beam readback and volume slot assignment in `recordCompute()` |
| `src/simulations/SatelliteSimReflectorSites.cpp` | Missions > Reflectors tab (`missions reflectors`) |
| `shaders/sat_orbit.comp` | `hashU()`, `pairScore()`, `findWinner()`, `idleStowIdeal()`, `idealTowards()`, ground-site & `-DSAT_CENSUS` passes |
| `src/simulations/SatPhotometry.cpp` | `satGroundSiteIdeal()`, `findWinner()`, `idleStowIdeal()` (CPU mirror) |
| `shaders/cloud_v2_beamvol.comp`, `shaders/include/beam_vol.glsl`, `shaders/include/beam_vol_warp.glsl` | 4-site beam light volume, 20×20 cloud/terrain shadows, 320×180×64 shafts, `bvDisk()`, `bvAirTransmit()`, `bvAirTint()`, `bvDisplayE()`, `bvSiteScale()` |
| `src/simulations/SatelliteSim.h` | `bvSiteScaleCpu()`, `kBvSites` |
| `shaders/beam_self_march.comp` | per-beam cloud transmittance for `reflectBeamsBuf` |
| `shaders/include/reflect_beam.glsl` | `ReflectBeam`, `BEAM_MAX_ACTIVE` |
| `data/reflector_targets.json` | the shipped target list |
