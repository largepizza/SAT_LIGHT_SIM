---
date: 2026-12-13
topic: Mitigation Lab tab in Missions for SpaceX Starmind and Reflect Orbital (P3)
area: satellites
---

# Mitigation Lab (`Missions → Mitigation Lab`)

## What changed

1. **New Mitigation Lab tab (`src/simulations/SatelliteSimMitigationLab.cpp`, `SatelliteSimMissions.cpp`, `ui_text_en.inc`)**
   - Added 5th tab (`msTab == 4`, `MsTab:4`) in the Missions window with a segmented switcher between **SpaceX Starmind** and **Reflect Orbital**.
   - Opens with an explicit speculative-model banner for each constellation so players understand the designs and defaults are engineering models rather than flown hardware telemetry.
   - Embeds an interactive 3D spacecraft preview (`MitLabViewer`) directly above a 4-tile live metric strip by enabling `recordModelViewer()` (`SatelliteSim.cpp`) and `updateViewerView()` (`SatelliteSimUI.cpp`) when `msChrome.open && msTab == 4` (reuses `viewerImageMini` with zero extra VRAM, supports drag-orbit, scroll-zoom, shell/mirror pickers, `Lobe Map`, and `Go To` / `Watch Lit Site`).

2. **Live GPU sky visibility helper (`SatelliteSimSatStats.cpp`)**
   - Added `SatStatsConstLive` and `SatelliteSim::satStatsLiveConst()` reading per-constellation sky counts (`>= 20°` elevation: `< 6`, `< 7`, `< 0` glints, sunlit, peak V, median V) directly from `satStats_->liveSlot`.

3. **Starmind presets, power-cost math, and live controls**
   - Scans every `attitude_groups` entry in `t.groups` for `JointMode::FlareMitigationTilt` (which lives on nested group 2 `array_tilt`, not `primary.group`) to compute effective tilt per shell and exact cosine power efficiency over `630.5 m²` solar cells (`257.4 kW`/sat at `1361 W/m² × 30%` PV → `~256.6 GW` across the ~997k fleet).
   - Presets: `Unmitigated`, `Balanced (Default)` (`12°` bus pitch + `15°` built-in tilt), `Aggressive Dark` (`22°` pitch + `30°` SSO / `15°` 30° tilt), `Max Tilt (40 deg)` (`30°` pitch + `40°` SSO / `15°` 30° tilt). Live sliders/toggles stay synced with Settings (`constMitigation`, `starmindBusPitchDeg`, `flareMitigationTiltDeg`, SSO/30° enables).

4. **Reflect Orbital presets, global census telemetry, and live controls**
   - Combines global census (`rsMirrors`, `rsLit`, `rsRows`) with local sky counts (`satStatsLiveConst`, `refBeamActive`, `refSpotActive`) and the `55 m` (`2,819.3 m²`) sail's `~2.54 MW` mean reflected optical power per actively beaming mirror.
   - Presets: `Baseline (Default)` (`20°` min elev, `45 s` lock, `0.75°/s` slew), `High-Yield Grazing` (`10°`, `90 s`, `1.50°/s`), `Low-Impact Cutoff` (`40°`, `30 s`, `0.75°/s`), `Slow Sail Slew` (`20°`, `60 s`, `0.25°/s`). Does not touch the shader visual calibration scalar `beamGain` (`0.009f`).

5. **Harness support (`SatelliteSimHarness.cpp`, `docs/HARNESS.md`)**
   - Added `missions tab mitigation` (`lab` / `starmind`), `missions mitigation [focus=starmind|reflect] [open=1]`, and `ui open missions tab=mitigation`.

## Verification

- Release build (`SAT_LIGHT_SIM_V_1_2_7.exe`): clean.
- Harness run (`p3_mitigation_verify.satcmd`, Tucson pre-dawn `2036-06-21T10:30:00Z`, 26 commands, 0 errors):
  - **Starmind Unmitigated:** `37,722` naked-eye (`<6`), `38,839` IAU (`<7`), `100.0%` power (`256.6 GW`, `0 GW` lost).
  - **Starmind Balanced (Default):** `4,171` naked-eye (`-89%`), `11,529` IAU (`<7`), `96.6%` power (`247.9 GW`, `-8.7 GW` lost).
  - **Starmind Aggressive Dark:** `29` naked-eye (`-99.92%`), `2,369` IAU (`<7`), `91.6%` power (`235.0 GW`, `-21.6 GW` lost).
  - **Reflect Orbital Baseline (`20°` min elev):** `992` beaming globally (`19.8%` of `5,000`) onto `25` sites (`2,524 MW`), `157` overhead (`<6`), `2` glints (`<0`), `Peak V -0.0`, `339` local beams.
  - **Reflect Orbital Low-Impact Cutoff (`40°` min elev):** `375` beaming globally onto `23` sites (`954 MW`, `-62%` duty cycle).
