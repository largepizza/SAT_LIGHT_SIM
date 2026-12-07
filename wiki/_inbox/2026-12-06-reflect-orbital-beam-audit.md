---
pages: [simulation/reflectors.md, simulation/orbits.md, rendering/clouds/march.md]
code:
  - shaders/sat_orbit.comp
  - shaders/sat_flare.comp
  - src/simulations/SatPhotometry.h
  - src/simulations/SatPhotometry.cpp
  - shaders/include/beam_vol_warp.glsl
  - shaders/include/beam_vol.glsl
  - shaders/cloud_v2_beamvol.comp
  - shaders/cloud_v2_march.comp
  - shaders/cloud_refl.comp
  - shaders/sat_sky.frag
  - src/simulations/SatelliteSim.cpp
  - src/simulations/SatelliteSim.h
  - src/simulations/SatelliteSimCloudsV2.cpp
  - src/simulations/SatelliteSimUI.cpp
  - src/simulations/SatModel.cpp
  - data/constellations.json
---
## Now
Reflect Orbital flies 5,000 quad-sail mirrors (55 m square, 2,819.3 m², 90% vapor-deposited aluminum `mirror` preset `f0 = 0.90`) in 600–625 km dawn–dusk sun-synchronous shells with `raan_spread_deg: 18.0` (`data/constellations.json`, spanning ~2 h post-sunset / pre-sunrise while staying within the ~24° sunlit terminator bound), producing ~5.6–5.9 km nadir beam footprints (Sun half-angle `0.2665°`).

Each beam's incoming clear-air extinction is computed per cell in `cloud_v2_beamvol.comp` (`bvAirTransmit`, Rozenberg spherical-Earth airmass against `common.glsl`'s Rayleigh + aerosol optical depths), upper-air shafts above 15.5 km narrow along the ~612 km cone (`1 / fCone²`), and luminance-normalized Rayleigh reddening (`bvAirTint`) warms low-elevation shafts, cloud lighting, terrain, and sea without changing zenith color. The radial beam profile (`bvDisk` / `beamDisk`) is an energy-conserving limb-darkened solar disk softened across `0.68..1.12 R` (center peak `1.40×` mean), and uncovered ground spots in `sat_sky.frag` project perpendicular to the beam ray for true `1 / sin(elev)` ground ellipses.

Summed physical beam irradiance `E` (in Suns) passes through `bvDisplayE(E, gain)` (`beam_vol_warp.glsl`: `(gain/280) * (E + 0.90 * E / (E + 0.0012))`, with shaft ratio `bvDisplayScale(E)`), lifting a single 55 m mirror (~6e-5 Suns, ~32× full Moon) clearly above `moonGain` (0.013) while softly compressing 100–600+ converged mirrors below noon daylight (1.0). The 16-sector `beamGlowDome` accumulates raw per-beam skyglow via fixed-point `atomicAdd` (`×4096`) in `sat_orbit.comp` (`kBeamDomeScale = 5e-5`, `kBeamDomeRangeM = 80 km`), Reinhard-compressed by consumers (`sat_flare.comp`, `sat_sky.frag`, CPU readback) so converged mirrors sum physically.

Deterministic target selection (`findWinner`, mirrored between `sat_orbit.comp` and `SatPhotometry.cpp`) requires Sun depression `>= 1°` (`dot(tDir, sunDirECI) < -0.01745`) and scores eligible candidates above `reflectorMinElevDeg` (default `20°`, `clouds.reflector_min_elev_deg`) by `cos(i) * sin(elev) * exp(-0.134 * am) / slantMm² * duskW * demandW * mix(0.55, 1.0, pairScore)`. `demandW` (packed in the second half of `reflectorTargetsECEFBuf`, offset 201) weights utility solar parks by capacity/area (`1 + 0.55 * log2(1 + effMW / 500)`) above agriculture (`0.90`), polar daylight towns (`0.75`), and the spawn pin (`0.50`). Idle mirrors with no eligible site park edge-on to the Sun (`idleStowIdeal`) rather than pre-aiming at a night site. Defaults: `reflectorLockWindowS = 45 s` (`clouds.reflector_lock_window_s`), `mirrorMaxRateDegPerSec = 0.75 °/s` (`clouds.mirror_max_rate_deg_per_sec`, UI slider range `0.001..3.0 °/s`).

## History
Audited in two rounds against Reflect Orbital's FCC filing (`SAT-LOA-20250701-00129`), Everyday Astronaut's factory visit with CEO Ben Nowack (`youtu.be/TsjE6C8BlRw`), and Kocifaj, Bakos & Kundracik (2026, *ApJL*, `arXiv:2608.06433`). Replaced the 490–510 km / 10° RAAN shells, 95% mirror `f0`, unattenuated pure-white incoming beams, linear `280×` display multiplier, `atomicMax` `beamGlowDome`, peaked `1.885×` soft-dome disk, circular uncovered ground spots, pure-hash `findWinner`, `90 s` lock window, `0.001 °/s` slew cap, and nearest-site idle pre-aim (`nearFallbackIndex`).

Verified with `SatModelTool` + `accuracy-gate` (48 models, 10 benchmarks PASS), `check_cloud_params.py` (168 fields OK), SPIR-V budgets (Planetarium 208/225 KB, Potato 28/46 KB), and clean harness A/B (`20261206_113054` baseline vs `20261206_120124` final): at Mississippi Delta (site 32) converged beams rose 55 → 76 with delivered `E_sum` nearly doubling 0.00142 → 0.00275 Suns (+94%) while 10 km horizontal reach tightened 153.7 → 39.1 km; orbit-view GPU time improved 17.66 → 17.52 ms (`cloud_march` 5.14 → 5.12 ms, `orbit_compute` 6.86 → 6.76 ms, `sky` 4.35 → 4.30 ms, `beam_cloud_block` 0.0088 → 0.0039 ms), and look-up view improved 16.02 → 11.88 ms (-4.14 ms).
