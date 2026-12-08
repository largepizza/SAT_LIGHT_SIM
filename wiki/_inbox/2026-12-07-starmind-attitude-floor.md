---
pages: [modding/satellite-models.md, modding/constellations.md, accuracy/results.md, development/harness.md, development/ui.md]
code: [tools/make_starmind_mitigated.py, src/simulations/SatModel.cpp, shaders/sat_orbit.comp, src/simulations/SatPhotometry.cpp, src/simulations/SatelliteSimSatStats.cpp, tools/sat_model_tool/pass_eval.cpp]
---
## Now
The brightness-mitigated Starmind variants (Settings > Constellations, "Brightness mitigation (speculative)",
`photometry.brightness_mitigation`) fly a FLOOR attitude: the arrays track the Sun until the cell face would point
less than 20 deg (sun-synchronous) / 45 deg (30 deg shells) above the satellite's local horizontal, then hold
(gimbal `limit_deg` 70 / 45, bus nadir-locked). Their bus is single-sided panels whose nadir face IS the gen-2 film.
A Track/EdgeOn joint may set `"limit_ref": "limb"`: the clamp becomes `limit_deg` + acos(R / r) at the satellite's own
radius (Starlink's "edge-on to the Earth's limb" at any altitude). The Info window's ORBIT > Power row shows a model's
Sun-tracking array output as "% of Sun-facing" (`satArrayPowerFrac`); `SatModelTool --pass` writes `array_power`.
Satellite Light Statistics exports are named `..._m<mag>_e<elev>_<phys|sky>.csv/.json`; the pass has no part
occlusion, so a face hidden only by occlusion (a coating plane over a painted box face) is counted.

## History
2026-12-07 attitude benchmark at Rubin (equinox + both solstice nights, mag <= 6, el >= 10, ~11M satellites in one
scratch roster set): the old 30 deg rule "within 22 deg of flat" was WORSE in full darkness than plain tracking
(9,887 vs 7,923 Starmind-hours per night) at 64% power: on the 686-1002 km shells the limb dips 26-30 deg, so when
the Sun is 22-30 deg below the satellite's horizon the clamped array's back is sunlit (mag 3-4). Floor 45 deg: 227 in
darkness, 3,799 in twilight (was 5,374) at 84% power; SSO floor 20 deg: 286 in darkness (tracking 2,798) at 92%.
Full table in docs/subsystems/satellites.md "Starmind attitude benchmark". Main roster, mean count in full darkness
as filed -> mitigated: equinox 4,201 -> 43, Jun 21 8,341 -> 236, Dec 21 3,449 -> 30. Predictions
(starmind_predict.py) mitigated SSO 565 km 7.79 / 8.40, 985 km 7.25 / 8.62, 30 deg 8.38 / 8.69 (were 7.04 / 8.04,
6.49 / 7.92, 7.97 / 7.97). The first benchmark rounds were wrong: the film was a plane 1 cm over a painted face that
only part occlusion hid, and the stats pass counted that paint's grazing glint as the whole dark-sky count.
