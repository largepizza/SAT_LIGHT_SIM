---
date: 2026-12-16
slug: reflect-pillar-blobs
issue: issue_20261216_181409
areas: [orbits, sky-bodies, clouds]
---
# Reflect Orbital black night-sky pillar, post-pass floating blobs, and beam-volume bake cleanup

1. **Night-sky veil black trapezoid (`shaders/sat_sky.frag`, `SKY_NIGHT_VEIL`)**: `vBg` added directional `mwBeamR` (`beamSkyRatio(dir, obsEffH)`), which reads the 16-sector `beamGlowDome[16]` azimuth array even though city skyglow (`skyglowInfo.x`) and twilight are zenith-only. Looking toward a distant active reflector site collapsed `vK` inside one 22.5-degree azimuth wedge, carving a dark converging trapezoid through the natural night sky veil. Replaced `+ mwBeamR` in `vBg` with isotropic zenith beam brightness `(1 - smoothstep(10000, 25000, obsEffH)) * cloud.mwStar2.w * (4 * 39.810717)` (`0` in `SKY_ENV`), matching `SatelliteSim::starSky_` (`LbeamZen`). Dark-sky Milky Way gating (`mwSkyBgMag`) is unchanged.
2. **Dying beams / post-pass detached floating blue blobs (`shaders/include/beam_vol_warp.glsl`, `src/simulations/SatelliteSim.h`, `src/simulations/SatelliteSim.cpp`, `shaders/cloud_v2_beamvol.comp`)**:
   - `bvDisplayE` / `bvSiteScale` / `bvSiteScaleCpu` replaced the `max(E, 1e-7)` clamp (which gave faint/dying beams a 58,133x display boost) with a smooth full-Moon knee `kBvEyeKnee = 2.5e-6` Suns: `D(E) = E + 0.3269 * E * (E + 2.5e-6)^-0.75`. Scale caps smoothly at 5,200x and fades linearly to 0; 1..84 mirrors stay within 0.1-3.2% and Live View parity remains `-0.07 EV` (`issue_20261215_194909` Shot 3).
   - When a boxed site's last on-site beam goes out (`rk < 0`) or a slot finishes fading out (`bvSlotFade <= 0`) or the eye jumps >20 km, stale `trackedClusters` for that site are retired (and matching already-emitted `cloudLights.entries[]` zeroed) so dead decaying clusters that had been masked by `bvSiteAt()` cannot unmask all at once as detached 15.5-km puffs when the box closes.
   - Unboxed upper-air shafts (`kMode 3`, lines 270-313) apply a smooth bottom feather `smoothstep(kBvZ1, kBvZ1 + 6000.0, hM)` across 15.5-21.5 km.
3. **Beam-volume GPU cost (`shaders/cloud_v2_beamvol.comp`)**: `kMode 3` now tests boxed upper-air cylinders directly in each site's orthonormal box frame with a conservative 900-km bounding-sphere cull, hoists `bvSiteScale`, and fast-clears tiles missing all boxes/columns; `kMode 1` skips texture/terrain fetches past `od >= 16`; `kMode 2` early-outs empty `n == 0` blocks. Settled `sun_horizon` dropped `1.63 -> 1.45 ms` (4 sites, 196 beams) and `0.98 -> 0.79 ms` (3 sites, 41 beams) at 1920x1009 on RTX 3070 Ti; verified `CV2_FWD_LINE=1` (`d02`) adds `0.00 ms` on night `full_res` clouds.
