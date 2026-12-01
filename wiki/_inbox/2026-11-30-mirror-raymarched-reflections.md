# 2026-11-30: Sharp Mirror Raymarched Reflections (Atmosphere, Clouds, Stars, Beams, Plumes, City Lights, Milky Way)

## Summary
Upgraded sharp satellite mirror reflections (`SKY_REFL` + new deferred compute pass `shaders/cloud_refl.comp`) from legacy 2D flat-cloud / single-scatter reflections to real bounced-ray reflections with full main-view parity for atmosphere, Cloud v2, nighttime city lights, Milky Way, stars, Reflect Orbital beams, and rocket plumes/jellyfish bells (satellite-in-mirror reflections intentionally deferred). Also brought procedural Low-tier nighttime city lights to Planetarium (`SKY_LITE`) within its SPIR-V budget.

## Key Changes
- **Deferred execution (`recordDeferredReflections` in `src/simulations/SatelliteSim.cpp`):** Sharp mirror reflections are queued during `recordMeshScene()` and executed right after `recordCloudsV2()`, so both `cloud_refl.comp` and `sat_sky_refl.frag` consume the current frame's Cloud v2 state, Sun/MS LUT, beam light volume (`cv2BvLightTex` / `cv2BvGround`), and `kDustBuf` rocket plumes.
- **Tier 1 (`shaders/sat_sky.frag`, `SKY_REFL`):**
  - Enabled ozone absorption (`atmOzoneTau`), multiple scattering (`cv2SkyPsiAt`), and hemispherical twilight terrain sky ambient via offset-declared `CloudsV2Refl` (`beam` @ 688, `amb.w` @ 1760) and `CV2FlashRefl` (`cv2BvGround` @ 27824752, `cv2BvHdr` @ 28349040).
  - Added Reflect Orbital beam ground-spot illumination (`bvGroundLightRefl` + `groundBeamsBuf` fallback) by transforming `hitPt` from satellite ENU to main observer ENU via `cloud.envMainObsDir.xyz` + `cloud.mwStar2.z` (`mainObsEyeH`).
  - Enabled world-locked procedural nighttime city lights (`cityLayout` / `cityLightPattern` / `cityLightFar`) in both `SKY_REFL` and Planetarium `SKY_LITE` (`205 KB / 225 KB` SPIR-V budget).
  - Enabled full Milky Way look pipeline (`mwTex.a`, `mwZoomDetail`, `mwLook`, `cloud.exposureScale`) with `cloud.mwStar2.y = satAdaptMag` adaptation threshold + contrast loss and widened `20°–60°` reflected-Sun glare suppression.
  - Verified crisp adapted reflected stars via `envStars` + per-frame `uploadStarEnvHeader`.
- **Tier 2 (`shaders/cloud_refl.comp`, `src/simulations/SatelliteSimCloudsV2.cpp`):**
  - Lean dedicated `cloudReflDescLayout` (2 storage images, 10 sampled images, 6 SSBOs, 2 UBOs — well under MoltenVK/Vulkan floor).
  - Runs 2×2 masked quads (`reflGbuf.w == slotId`) for pixel-sharp mirror silhouettes at 4× speed.
  - **Clouds:** 18-step 3D volumetric Cloud v2 march for low-altitude craft (`< 80..220 km`), transitioning smoothly into the noise-free analytic orbital multi-layer cloud field (`cv2FarColumn` + 6-layer mid/high with `tau`-weighted altitude `hU`, `horizS`-referenced sunset terminator incidence so high anvils stay lit past the sea-level terminator, and `bvLightTex` beam-lit clouds) for orbital mirrors and oblique limb paths (`45..110 km`).
  - **Reflect Orbital beam shafts:** 16-step cloud-shadowed box march through `bvLightTex` plane 0 (using bounced-ray `phaseR`/`phaseM` toward `dS`) + closed-form 15.5–60 km upper-air columns from `beamLights`.
  - **Rocket plumes & twilight jellyfish bells:** Cooperative workgroup bounced-ray cone culling over `kDustBuf` (360° view-independent, runs even when bounced rays miss Earth's cloud shell for 100–400 km space plumes), closed-form Gaussian integrals with nozzle cut planes, `plumeMieTex` ice optics, self-shadowing, Earth/cloud shadows, engine point lights, and front/behind-cloud compositing.

## Verification
- `python tools/check_cloud_params.py`: OK (168 fields).
- `python tools/doc_budget.py`: 15,129 / 32,768 bytes.
- `SKY_LITE` SPIR-V: 205 KB / 225 KB.
- Harness (`harness_runs/verify_sbp2`, `verify_sbp5`, 1920×1009 Release):
  - `issue_20261124_000411` Anchorage beaming mirror: **15.08 ms** GPU (66+ FPS), silky-smooth moonlit clouds + blazing blue-white beam shaft & ground spot.
  - `issue_20261130_213532` Shot 1 (mirror filling 85% of screen, 524 active beams + live twilight rocket plume): **25.12 ms** GPU (down from 34.5 ms original), sunset clouds + city lights + two beam shafts & ground spots.
  - `issue_20261130_213532` Shot 3 + orbited mirror views: electric-blue twilight rocket jellyfish bell + shock rays reflected cleanly above Earth's limb, zero Milky Way glare beside reflected Sun, crisp pinpoint reflected stars on dark-side mirror views.
