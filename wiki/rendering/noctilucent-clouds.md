# Noctilucent clouds

How polar mesospheric (noctilucent) clouds form physically from background water vapour and rocket upper-stage exhaust
at ~83 km altitude, and how the shell shader renders their bands, billows, and fine ice fibres. Rocket plumes and
launch traffic belong to [Launches and rockets](../simulation/launches.md) and [Launch visuals](launch-visuals.md).

## Physical model

`Nlc.h` and `SatelliteSimNLC.cpp` model ice at the summer mesopause (`kShellH` = 83 km, pressure `kPAir` = 0.55 Pa,
air density `kRhoAir` = 1.15×10⁻⁵ kg/m³, mixing column `kAirColumn` = 0.12 kg/m² above ~78 km) wherever the local
temperature falls below the frost point of water vapour (Murphy & Koop 2005, `pIce()` / `frostPointK()`):

- **Water vapour.** A 5 ppmv natural background (`kBgPpmv`) plus exhaust water deposited by rocket upper stages burning
  through 80-115 km (`launchWaterDeposits()`, propellant water share `waterShare()`: 0.95 for hydrolox, 0.44 for clean
  methalox, 0.30 for kerolox/solids; ~60 t for a Starship). Deposits from the last 9 days (`kWindowS`) drift toward the
  summer pole at up to 35 m/s (`kMeridMps`), spread by eddy diffusion (`kDiffK` = 4×10⁵ m²/s), and decay by
  Lyman-alpha photolysis with a 3-day lifetime (`kLifeS`).
- **Temperature.** A latitudinal and seasonal climatology (`tClimK()`: ~140 K at the summer pole, ~169 K at 41° N in
  summer, ~190 K at the equator, ~208 K at the winter pole) plus migrating diurnal (~12 K) and semidiurnal (~5 K) tides
  (`tideK()`), modulated in the shader by gravity-wave temperature perturbations (`kGwRmsK` = 8 K rms).

## Global map and GPU pass

Whenever sim time advances by 60 s (`nlcUpdate()`), a worker thread builds a 512×256 equirectangular global field
(`vapour ppmv`, `mean T`, `frost point`, packed as half-floats in a mirrored storage buffer `NlcBuf`).

**The deposits.** A map needs every launch of the last 9 days as a water deposit (`launchWaterDeposits()`): the
exhaust water of the upper stage's burn and the booster's ascent between 80 and 115 km, placed at the
water-weighted centroid of the track. A deposit is a pure function of its launch, so it is cached by launch; a
launch the launch cache does not hold is built for its deposit and not kept. Where those builds run depends on the
time rate:

| Time rate | Missing launches are built | Cost |
|---|---|---|
| 1× to 1 hour/s | in place on the main thread, at most 4 a map (the few new launches of a simulated minute) | about 0.15 ms each |
| above 1 hour/s, and after a jump in time of more than an hour | on a worker thread, in parallel; `launchWaterDeposits()` returns false until they are in | none on the frame |

While the worker runs, the map's build keeps the time it was asked for (`nlcPendT`) and starts when the deposits
arrive, a few frames later. The map is the same either way. Built on the main thread at 1 year/s, where every
9-day window is new, the deposits would cost 135 to 180 ms of a frame per map. The price of the worker is lag: while
time runs at 1 year/s the map on screen is 97 to 116 days behind the clock (16 to 19 frames, about 0.4 s). It is
the map of the clock's own time again once the clock stops.

**The pass.** `nlc_shell.comp`
runs after the cloud composite (`cloud_march.comp` + full-res combine) on the composite targets `targetA` / `targetB`
so clouds and terrain naturally occlude the shell from below while the shell lies over them from above:

\[
\text{above layer: } B' = B\,T_n + L_n, \qquad
\text{below layer: } B' = B + A\,L_n, \qquad
A' = A\,T_n
\]

- **Ray crossings and limb averaging.** Crossings of the 83-km shell (`nlcCrossing()`) integrate the excess water
  vapour freeze-dried from 3 km of air (`kCollectM` = 3000 m) into a ~2.5 km layer (natural layer ~95 g/km² ice water
  content, vertical optical depth ~3×10⁻⁵ at 550 nm). Grazing limb rays span up to ~250 km and average up to 8 samples
  along the crossing (~15 km spacing), keeping the limb smooth and bright while staying faint from directly above.
- **Particle optics.** Ice is distributed as a broad lognormal (\(\sigma = 1.4\), 100 particles/cm³, geometric radius
  clamped to 15-100 nm and summed in units of 100 nm to avoid float32 underflow) evaluated with 3-point Gauss-Hermite
  quadrature over the plume ice Mie table (`plumeMieTex`), producing blue forward scattering and whiter side/back
  scattering.
- **Fibrous structure.** `nlcStructure()` evaluates the clouds' baked Perlin volume (`shapeTex`) in a domain-warped
  transverse chart (whose singularities sit on the equator at 0° and 180° longitude where no mesospheric ice forms,
  preventing polar pinching): ~50 km gravity-wave bands, ~8 km Kelvin-Helmholtz billows, and ~1.6 km fibres
  (`launches.nlc_fibres`, default 1), acting both as temperature waves and column corrugations.

NLC rendering adds ~0 ms from the ground and ~0.1 ms from orbit. High-altitude launch trails (72-106 km, 2-10 min old)
also flatten to ~1.2 km depth.

## Settings and harness

| Key | Default | Effect |
|---|---|---|
| `launches.nlc` | true | enables noctilucent cloud simulation and rendering |
| `launches.nlc_fibres` | 1 | strength of bands, billows, and fine fibres (0-2; 0 = smooth layer) |

Harness `state` → `nlc` reports season, cached deposit count, vapour peak, and ice probability (`ice_chance`,
`ice_chance_day`) at launch sites and downwind high-latitude stations. The frame profile times the CPU side under
the scopes `nlc.update` and `nlc.deposits` ([Profiling](../development/profiling.md)).

## Where in the code

| File | What |
|---|---|
| `src/simulations/Nlc.h` | frost point, climatology, tides, deposit transport, `waterShare()`, `iceChance()` |
| `src/simulations/SatelliteSimNLC.cpp` | `nlcUpdate()` (the deposits, the pending build), worker `buildField()`, `nlcStateJson()`, pass dispatch |
| `src/simulations/SatelliteSimLaunches.cpp` | `launchWaterDeposits()`: each launch's deposit, built in place or on the worker |
| `shaders/nlc_shell.comp` | `nlcStructure()`, `nlcCrossing()`, Mie quadrature, cloud-composite blend |
| `tools/nlc_model.py` | offline model verification script |
