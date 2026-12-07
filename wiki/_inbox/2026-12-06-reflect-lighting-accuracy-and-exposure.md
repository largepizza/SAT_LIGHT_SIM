---
pages: [simulation/reflectors.md, rendering/clouds/march.md, rendering/sky.md]
code:
  - shaders/include/beam_vol_warp.glsl
  - shaders/include/beam_vol.glsl
  - shaders/cloud_v2_beamvol.comp
  - shaders/cloud_v2_march.comp
  - shaders/cloud_refl.comp
  - shaders/sat_sky.frag
  - src/simulations/SatelliteSim.h
  - src/simulations/SatelliteSim.cpp
  - src/simulations/SatelliteSimCloudsV2.cpp
---
## Now
Reflect-Orbital beam display compression (`bvSiteScale(E_site) = (1 + 0.65 / (E_site + 0.0010)) / 280`, matching `bvDisplayE(E, gain)`) is applied once per site against its unshadowed total irradiance (`bvSites[s].az.w`) inside `cloud_v2_beamvol.comp` (`kMode 2` GATHER and `kMode 3` upper-air shafts) and `cloud_refl.comp`, so cloud shadows (`exp(-od)`) and `bvDisk` edges remain strictly linear across clouds, terrain, sea, and shafts, and `15.5-60 km` upper-air columns match in-box shafts seamlessly.

Cloud beam near-shadow handoff uses `kBvNearM = 600 m` (~2 z-cells) with 3 individually jittered steps (`100/200/300 m`, `detailAmt` on step 0, ice shadow `0.8`), backed by `bvLightTex.y` (`Efull` -> `odVolNear`) so `skipL` (faint) and `deepL` (`T < 0.1`) samples never drop to `od = 0` on cloud undersides, `D` is weighted by shadowed irradiance, thin-ice double delta-scaling is removed, and `beamFinish` adds subtle beam-lit Rayleigh air fill + ground bounce proportional to `Efull`.

`SatelliteSim::readExposureMeter()` enables stop-down auto-exposure (`autoExposureEV <= 0`) at night when an active beam volume site is within 200-350 km (`cv2BeamNearWeight`), resolving cloud-top detail under AgX at high-mirror sites while keeping dark night views at `0 EV`. `updateStars()` folds raw `beamGlowDome` skyglow (directional + near-site isotropic scatter over 12 km) into the Schaefer/Garstang NELM sky gate (`gridLim`, shared with `sat_flare.comp`) and `starNelmZenith`, while `sat_sky.frag` (Milky Way) and `updatePlanets()` apply matching isotropic near-site beam attenuation. Below-horizon sites past the 60 km shaft horizon are culled from the 4 beam-volume slots, ocean pixels under beam boxes add Beckmann wave glitter, and uncovered `GroundBeamsBuf` spots shade terrain albedo and slope normals.

## History
Follow-up to the 2026-12-06 Reflect Orbital audit resolving `issue_20261206_150644` (splotchy/bright cloud undersides) and `issue_20261206_205648` (clipped pure-white clouds, night stars through daytime-blue beam sky, flat cloud-bottom multi-scattering). Verified in `harness_runs/verify_reflect_optA` against baseline `harness_runs/audit_reflect`: Fairbanks s1 clipped `4.8% -> 0.000%` (`auto_ev -1.121`, `p99 251.1 -> 236.0`, cloud lobes resolved, stars attenuated); Fairbanks s2 `mean 111.6 -> 67.8`; Garissa s1 `mean 74.1 -> 24.9` (`p50 56.4 -> 11.9`, `p99 217.3`, dark undersides with bright rims); Garissa s2 `mean 51.4 -> 16.6` (`p50 23.0 -> 4.2`). `spirv-val` clean, `check_cloud_params.py` OK, Planetarium 209/225 KB.
