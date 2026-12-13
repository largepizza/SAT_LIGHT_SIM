---
pages: [simulation/attitude.md, modding/satellite-models.md, modding/constellations.md]
code: [src/simulations/SatModel.h, src/simulations/SatModel.cpp, shaders/sat_orbit.comp, tools/make_starmind_mitigated.py, data/satellite_models/spacex_ai_sat_mitigated_sso.json, data/satellite_models/spacex_ai_sat_mitigated_30.json, data/constellations.schema.json]
---
## Now
A `flare_mitigation_tilt` joint reads three numbers: the global setting (Settings > Photometry, "Flare mitigation
tilt", `photometry.flare_mitigation_tilt_deg`, default 0), the joint's own `angle_deg` (the tilt the design flies by
itself, default 0) and its `limit_deg` (default 180, no clamp). The joint turns
min(max(setting, `angle_deg`), `limit_deg`).

The brightness-mitigated Starminds carry `angle_deg` 15 on their array group: with the setting at 0 the design as
filed flies untilted and the mitigated design flies 15 degrees. The setting acts on the mitigated design only above
15 degrees, up to 40 on the sun-synchronous variant; on the 30 degree shells the limit is 15, so it does nothing.
The power readout of a selected satellite shows the tilt it flies.

Numbers (mitigated Starmind as shipped: pitch 12, tilt 15, V3-calibrated film, 5,000 sightings per shell,
Sun <= -6 deg, satellite >= 20 deg up):
- median V 6.97 / 7.16 / 7.47 (SSO 575 / 725 / 985 km), 6.88 / 6.93 / 7.28 (30 deg 559 / 702 / 962 km);
- share brighter than the IAU limit: 52-62 %;
- array power while the Sun is above the floor: cos 15 = 96.6 % of the untilted array's.

## History
- 2026-12-13: the mitigated Starminds had no tilt of their own (medians 6.85-7.42 at pitch 12); the tilt came only
  from the global setting, which also tilted the design as filed.
