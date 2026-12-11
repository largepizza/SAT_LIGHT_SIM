---
pages: [modding/satellite-models.md]
code: [tools/make_starmind_mitigated.py, data/satellite_models/spacex_ai_sat_mitigated_30.json, data/satellite_models/spacex_ai_sat_mitigated_sso.json]
---
## Now
The brightness-mitigated Starmind variants fly the bus pitched 4 deg about its Y axis (`BUS_PITCH_DEG` in
`tools/make_starmind_mitigated.py`; bus primary axis `(sin 4, 0, cos 4)`), the nadir dielectric film leaning away
from the Sun's side, so the film's mirror direction stays 8 deg clear of the Earth's limb (SpaceX 2022: "orient the
flat satellite nadir surface so that the specular peak never intersects Earth"). The array gimbal limit shrinks by
the same 4 deg (30 deg shells 41, SSO 66 from the bus's zenith): the arrays point and produce power exactly as before.
The reported flash goes from apparent mag -1.99 (formation of 10: -5.57) to +6.8; Rubin, on-station Starmind-hours
brighter than mag 0 on the June solstice night, full darkness: 529 -> 0. Pitch vs the flash: 2 deg leaves formations
at -1.6, 3 deg at +0.9. The model file's `sources` block carries the new `bus` entry.

## History
Until 2026-12-10 (issue_20261210_184407) the mitigated bus was exactly nadir-locked: with the Sun just above the
satellite's limb, observers low toward the Sun saw the film's lobe tail, mag -3.1 above the atmosphere for a single
satellite.
