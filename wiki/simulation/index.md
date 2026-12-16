# Simulation

This section describes the physical model behind SAT LIGHT SIM: where things are, how they are oriented,
how bright they are and how much of that light reaches an observer. It is written for a reader who wants
to check the physics. How the results are drawn on screen is in [Rendering](../rendering/index.md); how
well the brightness model matches published measurements is in [Accuracy](../accuracy/index.md).

## What is simulated and what is approximated

The simulator answers one question for up to about ten million satellites, every frame: *how bright
does each satellite look from here, right now?* Everything else (beams, glare, sound) hangs off that
answer.

| Quantity | Model | Main approximation |
|---|---|---|
| Time | Seconds since J2000, real UTC through GMST | UT1 = UTC = TT; no leap seconds, no nutation |
| Earth | Sphere, \( R = 6371 \) km, rotating at the GMST rate | No oblateness in geometry; J2 only drives sun-synchronous precession |
| Orbits | Circular, two-body, fixed radius | No drag, no eccentricity, no perturbations besides the SSO node drift |
| Constellation phasing | Walker planes, filed shell tables, random shells, terminator-aligned disks, named GEO satellites | Phases are synthetic (seeded random), not real catalogue elements, except the GEO slots |
| Attitude | Rigid groups with closed-form pointing laws and 1-DOF joints | No attitude noise or control error |
| Reflectance | Facet lobes: Lambert + GGX or Beckmann microfacet, Schlick Fresnel, Smith shadowing | Merged facets beyond a lobe budget; material values partly estimated |
| Earthshine | Exact irradiance from the lit cap of a Lambertian Earth, albedo 0.3 | Uniform albedo, no clouds or ocean glint |
| Self-shadowing | Prebaked 2D rigid and 1-DOF sliced octahedral visibility bitmasks plus live ray tests in post-cull GPU passes (default on for Starmind; Off / Starmind / All) | Up to 64 sample points per lobe |
| Earth's shadow | Umbra/penumbra cones from the Sun's and Earth's real sizes | Smoothstep across the penumbra, no refraction into the umbra |
| Atmosphere (point sources) | Two-component Chapman extinction, Rayleigh reddening along the sightline, shared star/satellite twilight and Schaefer/Garstang sky-brightness gate, Walker's-law skyglow and beam-glow domes | Fixed scale heights, no weather in the extinction |
| Sun | Astronomical Almanac low-precision series, about 0.01 deg | Mean equinox of date |
| Moon | Meeus chapter 47 main terms, about 0.05 deg | Truncated series |
| Planets | JPL approximate Keplerian elements, Schlyter magnitudes | No light time, no Saturn rings in the magnitude |
| Stars | HYG v4.1 catalogue, 61 816 stars to V = 8.5 | True J2000 positions, no precession or proper motion |
| Comets | Heliocentric conics by a universal-variable Kepler solver; 3D dust and ion tail particles | One scripted Great Comet plus hashed minor comets, not a real catalogue |
| Launches | Per-program cadences refreshing every plane once per design life; trains raised in closed form | Synthetic schedule, not a manifest |
| Rockets | Closed-form booster and upper-stage tracks, deorbit, entry, recovery | No guidance or 3-D aerodynamics |
| Debris (Kessler scenario) | NASA Standard Breakup Model, cube-method collision rates, drag lifetimes, closed-form ballistic re-entry trajectories (perigee \( \le 120 \) km crossing 100 km), and Clohessy-Wiltshire breakup dust clouds, orbital bands and rings (to 30 days) | Non-ballistic orbits do not decay until re-entry; small-small collisions omitted |

The model stops at the top of the atmosphere for brightness: a magnitude computed by the photometric
model is the **above-atmosphere** (exo-atmospheric) apparent V magnitude. Extinction, sky brightness and
light pollution are then applied separately, see [Seeing a satellite from the ground](visibility.md).

## The CPU and the GPU

Two implementations of the same model exist, on purpose.

```mermaid
flowchart LR
  T[sim time, double] --> C1[CPU: updatePositions<br/>Sun, Moon, planets, observer, frames]
  T --> P[push constants<br/>deltaT hi+lo, GMST, window phase]
  C1 --> P
  P --> G1[sat_orbit.comp<br/>every satellite: orbit, attitude,<br/>reflectance, shadow, beams]
  G1 --> GO[sat_occlusion_heavy / light<br/>post-cull self-shadowing]
  GO --> G2[sat_flare.comp<br/>visible list only: sky, extinction,<br/>reddening, pollution, point size]
  T --> E[evalSatPhotometry<br/>CPU double, one satellite]
  E -. parity check .-> G2
```

- **The GPU (float32)** evaluates every satellite every frame. `shaders/sat_orbit.comp` computes the
  orbit, attitude, unoccluded reflectance and Earth shadow of each satellite and appends those above the
  horizon to a compact list. When self-shadowing is active, `shaders/sat_occlusion_heavy.comp` and
  `shaders/sat_occlusion_light.comp` refine visible candidates in place before `shaders/sat_flare.comp`
  applies everything that depends on the observer's sky. Read-only compiled variants of `sat_orbit.comp`
  also power the global reflector-site census (`-DSAT_CENSUS`) and the Satellite Light Statistics panel
  (`-DSAT_STATS`).
- **The CPU (float64)** owns everything that is computed once per frame (the Sun, the Moon, the planets,
  the observer's frame) and is the reference for anything that must be *measured*: the selected
  satellite's magnitude readout, pass traces, bulk exports and the SatBench campaigns in
  [Accuracy](../accuracy/index.md). `evalSatPhotometry()` in `src/simulations/SatPhotometry.cpp` is a
  hand-kept double-precision mirror of the GPU chain.

Every frame the selected satellite is evaluated by both, with the CPU using exactly the inputs the GPU
dispatch used. A difference above 0.02 mag is logged. See
[Satellite photometry](photometry.md#the-cpu-evaluator-and-the-gpu-parity-check).

!!! warning "Invariant"
    The CPU and GPU copies are hand-mirrored: `satOrbitStateAt()` / `satEciAt()`,
    `evalGroupPoses()` / `groupFrame()`, `evalSatPhotometry()` / `modelFlux()`,
    `satGroundSiteIdeal()` / the ground-site block of `processSatellite()`, and
    `atmExtinctionMag()` in C++ and GLSL. A change to one without the other shows up as a parity
    mismatch, or worse, as benchmarks that stop describing what is drawn.

## Reversibility: state is a function of sim time

Every quantity in the satellite pipeline is a **pure function of the current sim time** (and of the
satellite's index). There is no integrated state: no velocity is stepped, no attitude is accumulated, no
"current target" is remembered from frame to frame. Consequences:

- Playing time backwards to an instant gives exactly the picture that playing forwards to it gives.
- Jumping by a year costs the same as advancing one frame.
- A screenshot, a benchmark sample and a trace row can each be reproduced from a timestamp alone.

This shapes several designs that would otherwise be simpler with state. The clearest example is the
mirror satellites: they choose a target per fixed time window and ease between aims in closed form,
rather than slewing step by step (see [Reflectors and beams](reflectors.md)). Launches and rocket flights
are built the same way: a launch's lift-off, its train's climb and the retirement of the satellites it
replaces are all solved from sim time (see [Launches](launches.md) and [Rockets](rockets.md)).

The [Kessler scenario](kessler.md) is the one place with a genuine history, because a collision depends on
everything that collided before it. It keeps that history as an **append-only event log** with born and
death seconds, computed ahead of sim time in the background and drawn as a function of the current second.
Playing back before an event simply stops drawing its debris, so the reversibility above still holds. A
player's breakup is an event like any other: computed at once by rewinding the world to the start of its
6-hour step, and undone by playing back before it.

A few things outside the satellite pipeline are deliberately eased over wall-clock time and are therefore
not reversible: the brightness of clustered beam lights on clouds, the solar trackers on the ground,
the dark-sky fade of the Milky Way and the Sun-glare gate. They are display smoothing, never inputs to a
magnitude.

## Precision strategy

Float32 has 24 bits of mantissa: about 0.4 m at Earth's radius, and much worse for products like an
orbital phase after a week. The rules that keep the simulation accurate:

1. **Time is split** into whole days and seconds within the day, both on the CPU, so it never loses
   precision however far it runs.
2. **The GPU sees small numbers.** Orbits are rebaked weekly so the elapsed time the shader multiplies is
   under seven days, and the phase product is formed in two-float arithmetic. See
   [Orbits](orbits.md#the-orbital-phase-in-two-float-arithmetic).
3. **Large-magnitude geometry is camera-relative.** Meshes, follow mode and terrain detail are placed
   in double on the CPU and handed to shaders relative to the eye or to an anchored lattice. See
   [Time and reference frames](time-and-frames.md#precision).

## Pages in this section

| Page | Covers |
|---|---|
| [Time and reference frames](time-and-frames.md) | sim time, J2000, the default start and the story's calendar, GMST, ECI/ECEF/ENU, the observer's eye, precision |
| [Orbits and constellations](orbits.md) | circular orbits, Walker/Shells/RandomShell/Disk/List, roster sets, orbit lines, SSO, the GPU orbit pass and rebake, launch and debris records, error budget |
| [Demonstrators](demonstrators.md) | the seven minimal demonstrator models, closed-form sphere checks, and sun-synchronous terminator bands |
| [Attitude](attitude.md) | rigid attitude groups, pointing laws, joints, kinematic trees, legacy modes |
| [Satellite photometry](photometry.md) | facet lobes, BRDF, earthshine, self-occlusion, magnitudes, CPU evaluator |
| [Seeing a satellite from the ground](visibility.md) | Earth shadow, extinction, sky brightness, light pollution, point drawing |
| [Reflectors and beams](reflectors.md) | targeted mirrors, lock windows, beams, cloud occlusion, ground spots |
| [Sun, Moon and planets](sun-moon-planets.md) | ephemerides, eclipses, planets, the star catalogue |
| [Comets](comets.md) | comet orbits, the Great Comet's calendar, brightness, dust and ion tails, compositing |
| [Photo mode: the telescope and camera model](photo-mode.md) | units in electrons, the instrument table, the sensor's noise, exposures and tracking, the light reaching a frame, the sky's colour, the meter, the display stretch |
| [Launches](launches.md) | the launch schedule, planes and batches, trains, retirees, the deployment era, stacks and fairings, launch sites |
| [Rockets](rockets.md) | booster and upper-stage flight, staging, deorbit, ship entry, tower catches, booster recovery, mission milestones |
| [Crew flights](crew-flights.md) | crew rotations, visiting vehicles, the stations they serve |
| [Kessler syndrome](kessler.md) | The Sun's Fury storm, the collision cascade, debris, dust clouds, re-entry fireballs, player breakups |
| [Weather and storms](weather.md) | the storm catalog: thunderstorms, squall lines and MCSs, anvil shields, tornadoes, the wind fields |
| [Tropical cyclones](tropical-cyclones.md) | basins, tracks, intensity, names, the cyclone's structure, storm surge |
| [Wildfires](wildfires.md) | the biome map, fire ignition and spread, the burning front, smoke trajectories |
| [Haboobs](haboobs.md) | gust-front dust walls raised by storms over dry land |

## Where in the code

| File | What |
|---|---|
| `src/simulations/SatPhotometry.h/.cpp` | time and frame helpers, Sun and Moon, orbit state, earthshine, extinction, the CPU evaluator |
| `src/simulations/SatModel.h/.cpp` | attitude groups, geometry models, lobe baking, occlusion |
| `src/simulations/SatelliteSim.cpp` | `updatePositions()`, `buildOrbits()`, `uploadSatOrbits()`, stars and planets |
| `shaders/sat_orbit.comp` | per-satellite orbit, attitude, reflectance, Earth shadow, beams (plus `-DSAT_CENSUS` and `-DSAT_STATS` variants) |
| `shaders/sat_occlusion_heavy.comp`, `shaders/sat_occlusion_light.comp`, `shaders/include/sat_photometry_common.glsl` | post-cull GPU satellite self-shadowing and shared BRDF/occlusion primitives |
| `shaders/sat_flare.comp` | per-visible-satellite sky effects, Rayleigh reddening, and point size |
| `shaders/include/atmosphere.glsl` | extinction along a line of sight |
| `shaders/include/point_style.glsl` | magnitude to point-spread function |
| `src/simulations/Launches.h/.cpp`, `SatelliteSimLaunches.cpp` | launch schedule, rocket tracks, trains, retirees |
| `src/simulations/Kessler.h/.cpp`, `SatelliteSimKessler.cpp` | the Kessler world, breakups, collision engine, debris drawing |
| `src/simulations/Weather.h/.cpp`, `SatelliteSimWeather*.cpp` | the storm catalog and tropical cyclones |
| `src/simulations/Biome.h/.cpp`, `Wildfire.h/.cpp`, `SatelliteSimWildfire.cpp`, `SatelliteSimHaboob.cpp` | the biome map, wildfires, haboobs |
