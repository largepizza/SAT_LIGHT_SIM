---
pages: [simulation/attitude.md, modding/satellite-models.md]
code: [src/simulations/SatModel.h, src/simulations/SatModel.cpp, src/simulations/SatelliteSim.cpp, shaders/sat_orbit.comp, tools/make_starmind_mitigated.py, data/satellite_models/spacex_ai_sat_mitigated_sso.json, data/satellite_models/spacex_ai_sat_mitigated_30.json, docs/subsystems/satellites.md]
---
## Now
The brightness-mitigated Starmind flies with its bus pitched 12 degrees: the nadir mirror film leans away from the
Sun's side, so it is sunlit only while the Sun is more than 12 degrees below the satellite's horizontal. The pitch is
a live setting (`photometry.starmind_bus_pitch_deg`, Settings > Photometry, 0-40 degrees). Changing it turns the
whole craft about its pitch axis at once; the arrays keep their floor above the horizontal (20 degrees in the
sun-synchronous planes, 45 in the 30 degree shells), so their power does not change.

The global flare-mitigation tilt is added on top of the arrays' floor and is clamped per model: 40 degrees on the
sun-synchronous variant, 15 on the 30 degree shells. Past those the array backs would face the Sun.

Numbers (mitigated Starmind, V3-calibrated film, 5,000 sightings per shell, Sun <= -6 deg, satellite >= 20 deg up):
- median V at pitch 12, no tilt: 6.85 / 7.07 / 7.42 (SSO 575 / 725 / 985 km), 6.85 / 6.85 / 7.24 (30 deg 559 / 702 / 962 km);
- share brighter than the IAU limit: 54-63 %;
- a tilt of 15 degrees adds 0.03-0.12 mag to the medians and costs 3.4 % of power while the Sun is above the floor.

## History
- 2026-12-13: the pitch was 4 degrees and fixed in the model files (medians 5.8-6.7, 77-82 % over the limit). The
  tilt was unclamped: at 30 degrees it lit the array backs on the 30 degree shells (medians 3.7-3.8).
