---
date: 2026-12-16
slug: rocket-plumes-fx
issue: issue_20261216_183909
branch: qa/20261216/rocket-plumes-fx
areas:
  - launches
  - orbital-fx
  - plumes
---

# Rocket plumes FX: pressure-responsive cones, Mach diamonds, pad diverter, acoustic ripples & point-skirt vent

- Extended the full-res post-TAA hardware-depth-tested `orbital_fx` pass (`SatelliteSimOrbitalFx.cpp`, `shaders/include/orbital_fx.glsl`, `shaders/orbital_fx.vert/.frag`) with two new modes alongside Mode 0 (Starship orbital vent) and Mode 1 (Kessler collision shards):
  - **Mode 2 (`GpuOrbitalPlume`, 128 B, up to 16 stages within 50 km):** 32-step origin-shifted analytical rocket plume cones driven by `pAtm = exp(-altM / 7200)` — sea-level collimated Mach shock diamonds, high-altitude under-expanded barrel shock + Mach discs, and vacuum Prandtl-Meyer expansion cones with 3/6-fold multi-nozzle interference filaments, propellant-tinted by `vh.soot` (methalox vs kerolox), purely additive and exposure-normalized. Also fixed `intersectTruncatedCone`'s `A > 0` apex nappe test (`>= 0.0` instead of `>= zApex`) so looking straight up into engine nozzles from inside the cone never clips a dark circle.
  - **Mode 3 (`kPlumeParticlesPerStage = 968`):** GPU-procedural shear-layer/skirt transition wisps & sparks (512), pad-proximity twin flame-diverter jets along `+/- padDir`, 360° deluge steam rollout, and ballistic sparks (448), plus 8 expanding 3D hemispherical acoustic shockwave shells (`c_s = 340 m/s`, dual-crest N-wave limb profile clipped strictly above ground).
- **Starship orbital vent (Mode 0):** Switched to pure additive blending (`alpha = 0`, removing the black circle hole over the blue volumetric fan), moved the origin to a 0.18 m point relief port on Starship's aft skirt rim (`upperFrame * (0, 4.42, 0.25)`), shifted the volumetric tail clip plane 24 m aft, and switched `launchFillVisuals` + `engineLightAdd` from float32 `obsECI` (~0.5 m ULP at 6.72e6 m) to double-precision `followObsEcef` matching `recordMeshScene` (eliminating ~10 px jitter at 7273 m/s).
- **Nozzle clip feather (`cloud_march.comp`):** Added a 2-line quadratic feather `cf = smoothstep(0.0, 0.75, (pl.w - tc * dn) / max(sgt, 8.0)); tau *= cf * cf;` inside the `sSmSide` branch (zero extra registers) to remove the razor-sharp infinite cut plane in side-on ascent/vacuum views.
- **Twilight engine-light adaptation (`engineLightsFlush`):** Attenuated the non-physical night lift itself instead of `mix(1, adapt, 1 - dayness)`, fixing a ~15x twilight blowout spike on pad liftoff.
