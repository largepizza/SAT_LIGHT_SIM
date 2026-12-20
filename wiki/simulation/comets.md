# Comets

Comet orbits, magnitude and phase curves, 3D dust and ion tail particles, zoom-dependent tail detail, and
sky compositing. Ephemerides for the Sun, Moon, planets, and stars live on
[Sun, Moon and planets](sun-moon-planets.md); HUD discovery and framing live on
[Sky events](../using/sky-events.md).

## Orbits and catalogue

Comets move on heliocentric conics—parabolas, hyperbolas, and long ellipses alike—in the planets' J2000
mean-ecliptic frame (`Comets.cpp`). Each comet is stored by its perihelion state and propagated as a pure
function of sim time \( t \) using a universal-variable Kepler solver (`comet::propagate()`,
`comet::stateAt()`), so time warp, reverse play, and bookmarks reproduce the exact same trajectory. From
the observer's heliocentric position (`cometObserverHelio()`, Earth-Moon barycentre plus the observer's ECI
offset), close approaches show real topocentric parallax (about 1 deg at 560 000 km).

`comet::catalogNear()` populates the active window around sim time from two sources:

- **The Great Comet of 2041** (`C/2041 C1`, `makeGreat()`): a scripted retrograde Kreutz-like sungrazer <!-- history-ok -->
  (\( q = 0.0062\ \text{AU} \), 1.33 solar radii; \( i = 142^\circ \)), solved by `tools/comet_design.py`
  against the sim's Earth orbit. Its calendar is described below.
- **Minor comets**: roughly 6 comets per perihelion year deterministically hashed from `(year, index)`
  (`comet::minorCometsOfYear()`): 60% long-period (\( q = 0.35\text{–}2.75\ \text{AU} \),
  \( H = 4.5\text{–}11 \)) and 40% Jupiter-family (\( q = 0.9\text{–}2.3\ \text{AU} \),
  \( e = 0.3\text{–}0.65 \), \( H = 8\text{–}13 \)), designated by the half-month of perihelion, like
  `C/2041 D1 (ATLAS)`.

### The Great Comet's calendar

The comet's two fixed moments carry the story, and both are tied to other events:

| Moment (UTC) | Event |
|---|---|
| 2041-03-10 00:54 <!-- history-ok --> | inbound, the comet crosses Mars's orbit (1.5237 AU) |
| 2041-04-30 11:52 <!-- history-ok --> | the Great African Eclipse (greatest eclipse): the comet is 9.5 h from perihelion, 1.65 deg (11.6 solar radii) from the Sun at mag -7.9 |
| 2041-04-30 21:26 <!-- history-ok --> | perihelion |
| 2041-05-29 02:30 <!-- history-ok --> | closest approach to the Earth, 560 000 km, over the northern hemisphere; the [meteor storm](../rendering/meteors.md) peaks |
| 2041-05-29 03:00 <!-- history-ok --> | the Sun's Fury: the coronal mass ejection of the [Kessler scenario](kessler.md) arrives |

After perihelion the comet climbs away from the Sun as a morning object for four weeks, seen at a phase angle
near 140 deg where the forward-scattering surge brightens it. At the Earth pass, just outside the Moon's orbit
and a day before new Moon, it sweeps about 90 deg of sky in hours at mag about -6, with a coma 15 to 20 deg
across and a tail spanning the sky; it then fades over a month.

The solver fixes the Earth pass (a point 560 000 km beside the Earth at a chosen moment on the outbound leg),
and the fall from perihelion to the Earth's distance takes about 28.2 days, so perihelion cannot be placed
independently: with the pass set half an hour before the CME, perihelion lands on the evening of the eclipse
rather than on its minute. To move the comet, edit the encounter in `tools/comet_design.py`, run it (it mirrors
the sim's Earth elements and checks the closest approach by brute force) and paste the printed elements into
`makeGreat()`; the meteor storm's peak time (`kStormPeakT` in `Meteors.cpp`) follows the same encounter time.

## Brightness and head

Apparent total coma magnitude (`comet::magnitude()`) follows

\[
m = H + 5\log_{10}\Delta + 2.5\,n\log_{10} r_\text{eff} + \Delta m_\text{phase}(\alpha), \qquad r_\text{eff} = \sqrt{r^2 + r_\text{sat}^2},
\]

where \( r \) and \( \Delta \) are heliocentric and observer distances in AU, \( r_\text{sat} = 0.04\ \text{AU} \)
saturates sungrazer brightening close to the Sun, and the phase term applies Marcus's compound
Henyey-Greenstein (**Halley-Marcus**) forward-scattering surge scaled by the comet's dust-to-gas ratio
(`comet::dustPhase()`).

The inner ~1 arcmin head (`kPsfRad = 2.9e-4` rad) is appended to `kFireBuf` (`cometsFillHeads()`), so it
passes through the point-source, bloom, glare, and daytime-suppression pipeline alongside stars and
satellites (see [Points, bloom and glare](../rendering/points-bloom-glare.md)).

## Tail particles and physics

Up to `kMaxTails = 3` brightest active comets receive 3D particle tails in `comet::buildParticles()`,
sharing a 180 000-grain GPU buffer (`132 000` slots for the brightest comet, `24 000` each for the next
two; ~50 000 grains for the Great Comet).

```mermaid
flowchart LR
    A["Worker thread: comet::buildParticles()"] --> B["GpuGrain buffer (64 B/grain)"]
    B --> C["Vertex Taylor step to frame t"]
    C --> D["comet_splat: 6-level RGBA16F atlas"]
    C --> E["comet_field: RGBA32F field + RGBA16F grad"]
    D --> F["comet_composite: Haser coma + detail + dark sky"]
    E --> F
```

### Dust grains

Dust grains leave the nucleus on a fixed absolute grid of emission times \( t_e \) uniform in
\( u = \operatorname{asinh}((t_e - t_\text{peri}) / \tau_0) \) with \( \tau_0 = 0.05 \) days,
\( \Delta u = 0.01 \), and \( \tau_\text{max} = 45 \) days—dense around perihelion and coarse far from it,
with 8 to 96 grains per slot (`grainsMin * cosh(u)^0.33`). Each grain samples:

- A radiation-pressure ratio \( \beta \in [0.002, 0.95] \) stratified in \( \ln\beta \) and weighted in
  cross-section by \( \beta^{0.5}\exp(-(\beta/0.55)^2) \).
- A sunward-biased ejection velocity (~80% into the sunward hemisphere, speed
  \( 0.5\ \text{km/s} \cdot \sqrt{\beta} \cdot r^{-0.5} \)).

The universal-variable Kepler solver propagates each grain under reduced solar gravity
\( \mu_\odot(1 - \beta) \). Syndynes, synchrones, a sungrazer's hooked perihelion synchrone, and the
anti-tail when Earth crosses the Great Comet's orbital plane all emerge from the orbital mechanics without
special-cased geometry. Sampled range boundaries (highest \( \beta \) and oldest emission) fade smoothly
to avoid sharp cut-offs.

### Ion parcels

Ion parcels are emitted on a combined time and unwrapped true-anomaly grid
\( w = t / 0.01\ \text{d} + \nu / 0.02\ \text{rad} \), with 12 parcels per slot up to 2.5 days old,
keeping streamers continuous even as the radial vector swings rapidly through perihelion. Each parcel is
picked up at the nucleus and accelerated radially by the solar wind up to ~250 km/s over ~3.6 hours across
five streamers (`0.008` of head distance wide) with frozen-in plasma kinks and emission-time brightness
modulation (`0.25–1.75x` knots and gaps ~0.3 days apart, mean 1). Parcel brightness scales with gas
production \( r_\text{eff}^{-(n-2)} \) and solar fluorescence at the parcel's current position. The ion
colour is deep CO+ indigo, linear `(0.16, 0.26, 0.72)` (with minor H2O+ contribution), contrasting with
the dust tail's warm white `(1.05, 0.98, 0.86)`.

### Worker builds and GPU Taylor step

Each build is a pure function of its quantized build time on a power-of-two grid (~0.003 of the nucleus's
dynamical time, from 4 s near sungrazer perihelion to 2.3 h far out). Builds run on a worker thread so
fast time warps never stall the main thread (about 15–20 ms on a worker), or synchronously on the frame
after a jump or when `comets.particles_sync` is enabled. Each `GpuGrain` (64 bytes, mirrored in
`shaders/include/comet_frame.glsl`) stores its state relative to the build-time nucleus anchor; the GPU
carries each particle to the frame's exact time with a second-order Taylor step under solar acceleration at
its own heliocentric position.

## Splatting, zoom detail, and compositing

1. **6-level splat atlas (`comet_splat.vert`, `comet_splat.frag`)**: Particles splat as Gaussians of their
   own spread into a half-resolution `RGBA16F` 6-level mip atlas (`comets.splat_scale`, default `0.5`).
   Particles wider than the 22-pixel quad cap (`kSplatCapPx`) draw into a coarser atlas level instead of
   culling or clamping into bright discs, preserving close-approach tails at any zoom. Dust radiance uses
   `weight * dustPhase(scatterDeg) / (r^2 * Delta^2)` at each grain's own scattering angle; ions are
   unphased.
2. **Zoom detail field (`comet_field.frag`)**: Each dust grain packs its local `(dP/dt_e, dP/d ln beta)`
   screen Jacobian in `GpuGrain.d`. At a quarter of splat resolution, `comet_field.frag` splats light-weighted
   emission time and `ln beta` into an `RGBA32F` field target alongside an `RGBA16F` screen-gradient
   magnitude target (minimum Gaussian width `comets.field_floor_px`, default `0.5` field px). Once
   features span 4–10 screen pixels and local spread is well below the pattern period, `comet_composite.frag`
   modulates dust brightness (mean 1, never removing more light than the colour atlas holds) with synchronic
   bands in emission time (1.7 days down to 9 minutes), oblique fragmentation striae
   (\( t_e + 0.7\ln\beta \) in older dust), and syndyne size filaments (`comets.tail_detail`, default `1`).
3. **Analytic coma and composite (`comet_composite.frag`)**: Drawn after the sky at infinity (behind
   terrain, the Moon, and opaque clouds), the composite adds a smooth analytic Haser coma
   \( (1/\rho)\exp(-\rho/\rho_s) \) fading cleanly over 5–12 scale lengths (white core shifting outward to
   `0.3 * gasShare` C2 green), applies scalar line-of-sight extinction (no differential reddening), gates
   against the sky's surface brightness (`darksky.glsl`: city glow, twilight, daylight aureole, and Moon),
   applies cloud occlusion and exposure gain, and compresses highlights via a hue-preserving shoulder on the
   brightest channel:

\[
f(x) = K\left(1 - \left(1 + \frac{x}{K\,p}\right)^{-p}\right), \qquad K = 0.92,\ \ p = 0.5,
\]

scaled by `f(m) / m` so hue survives arbitrarily high surface brightness. Comets' heads and comae are
occluded only below the Earth's limb as seen from the eye's altitude, then refracted through `refractEnu()`.

### In daylight and in a solar eclipse

By day the head is dimmed by the sky's brightness, as a satellite's point is, and the tails are not built at
all (from inside the atmosphere, with the Sun more than about 6 deg up). What dims a comet is the light on the
sky, not the Sun being above the horizon, so in a solar eclipse every daylight term is scaled by the share of
sunlight still reaching the sky at the observer
(`cometEclipseSun`, from `moonEclipseSkyObs`, floored at \( 3 \times 10^{-4} \); about 0.05 at totality, when
the sky is lit only from outside the umbra): the head's day suppression, the gate that builds the tails (they
are built once the share is under 0.25) and the composite's twilight, daylight and Sun-glare terms
(`cometSkyMag()` in `comet_composite.frag`). At the Great African Eclipse the Great Comet therefore stands
beside the black disc with its tail. The share of the Sun's *disc* still visible is the wrong measure here: at
totality it is zero, which would remove the head's day suppression altogether and bloom it to twice the Moon's
width in the eclipse's exposure.

### In photo mode

[Photo mode](photo-mode.md) and its Live View account for light in electrons rather than display values, so a
comet enters them twice. The head (the inner coma) is one of the sensor's point sources: `CometSource` converts
its point magnitude to electrons per second in each band of the instrument, with a solar-like colour
(\( B - V = 0.72 \)). The tails and the outer coma are drawn into the sensor's scene target by the same
`comet_composite.frag` in a physical mode (`cometsRecordPhotoDraw()`): the composite's radiance is converted to
the sensor's surface-brightness unit and added linearly, with extinction and the Earth's limb but without the
eye's dark-sky gate and highlight shoulder, since the exposure and the sensor's own sky background decide what
shows. Live View re-projects the same splat atlas into its own frame. The GPU side is on
[Photo mode rendering](../rendering/photo-mode.md).

!!! warning "Invariant"
    `GpuGrain` must remain 64 bytes (`static_assert` in `src/simulations/Comets.h`) and `GpuCometFrame`
    must remain 512 bytes (`static_assert` in `src/simulations/SatelliteSimComets.cpp`), matching their
    GLSL layouts in `shaders/include/comet_frame.glsl`.

## Inertial lock and Sky events

In the Sky events window (or harness `inertial`), **Lock view to the stars** holds camera orientation fixed
in ECI—and holds the observer's eye fixed above 100 km so the Earth rotates beneath—making long comet
exposures and perihelion passes easy to follow. **Occult the Sun** (available while locked) masks the
Sun's disc, glare, and bloom like a coronagraph and exposes space darkness; above the atmosphere, stars and
comets are not gated by the twilight sky.

The brightest active or upcoming comet within a year appears as a `Comet` entry in
[Sky events](../using/sky-events.md), whose Watch places the observer at a dark site framing both head and
tail. Selecting a comet shows its name, magnitude, heliocentric and geocentric distances, tail length, coma
size, and perihelion time.

## Settings

| UI label / location | `settings.json` key | Default |
|---|---|---|
| Comets (Sky tab > Comets) | `comets.enabled` | `true` |
| Minor comets (Sky tab > Comets) | `comets.minor` | `true` |
| Comet tails (Sky tab > Comets) | `comets.tails` | `true` |
| Tail brightness (x physical) | `comets.tail_gain` | `1` |
| Tail display gain (x) | `comets.display_gain` | `1` |
| Dust tail zoom detail (no UI) | `comets.tail_detail` | `1` |
| Detail field floor (field px, no UI) | `comets.field_floor_px` | `0.5` |
| Splat target scale (no UI) | `comets.splat_scale` | `0.5` |
| Synchronous particle builds (no UI) | `comets.particles_sync` | `false` |
| Tail detail debug view (no UI) | `comets.tail_debug` | `0` |

## Where in the code

| File | Role |
|---|---|
| `src/simulations/Comets.h`, `src/simulations/Comets.cpp` | Conic propagator, Halley-Marcus phase, catalogue, `buildParticles()` |
| `src/simulations/SatelliteSimComets.cpp` | Observer geometry, `cometsUpdate()`, worker builds, `cometsFillHeads()`, `cometsRecordSplat()`, `cometsRecordDraw()` |
| `src/simulations/SatelliteSimInertial.cpp` | Inertial star lock and coronagraph occulter |
| `shaders/include/comet_frame.glsl` | `GpuCometFrame` and `GpuGrain` shared UBO/SSBO structs |
| `shaders/comet_splat.vert`, `shaders/comet_splat.frag` | GPU Taylor advection and 6-level Gaussian splatting |
| `shaders/comet_field.frag` | Quarter-res dust `(te, ln beta)` field and screen-gradient splat |
| `shaders/comet_composite.vert`, `shaders/comet_composite.frag` | Detail modulation, Haser coma, extinction, dark-sky gate, and shoulder |
| `src/simulations/SatelliteSimPhotoSources.cpp` | `CometSource`: comet heads as photo-mode point sources |
| `tools/comet_design.py` | Orbit solver for the Great Comet against the sim's Earth |
