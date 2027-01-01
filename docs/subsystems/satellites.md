# Satellite types and geometry models

Attitude groups, SatModel geometry / materials / lobes, earthshine, occlusion, the mesh renderer + env probes, benchmarks, SatModelTool, station models.

Part of the subsystem notes (`docs/subsystems/`, map in `AGENTS.md` §4). Moved verbatim from
`CLAUDE.md` on 2026-11-03. Do not read this file whole: `python tools/outline.py docs/subsystems/satellites.md`
lists its sections and topics with line numbers. New notes go next to the section they belong to.

## Subsystem: Satellite Types

Each `SatelliteType` composes two surfaces + a diffuse floor:
- `primary` (`SurfaceSpec`) — always active
- `secondary` (`SurfaceSpec`) — optional; `weight=0` disables
- `diffuse` — constant Lambertian floor (always visible)
- `mirrorFrac` — fraction of primary that is near-perfect mirror; adds ultra-narrow spike on top of Phong lobe (MIRROR_BOOST=300×)

`SurfaceSpec`: `{AttitudeMode, specExp, weight, group, normal}` — oriented EITHER by a legacy
`AttitudeMode` (`group < 0`) OR mounted on a rigid attitude group (`group` + body-frame `normal`).

### Rigid attitude groups (lighting overhaul Phase 2, 2026-09-23)

Orientation is **data**, not an enum switch. A type has 1-2 `AttitudeGroup`s
(`kMaxAttitudeGroups`); each is a **two-vector law** — body `primaryAxis` points exactly at
`primaryTarget`, body `secondaryAxis` as close as possible at `secondaryTarget` (TRIAD, the STK/GMAT
align/constrain scheme) — plus an optional **1-DOF joint** about a body axis: `Track` (gimbal),
`EdgeOn` (knife-edge roll), `FixedAngle`, `FlareMitigationTilt` (the global slider). Targets
(`AttTarget`): nadir, zenith, sun, anti-sun, velocity, anti-velocity, orbit normal and its anti,
`SunReflectNadir`, `SunReflectGroundSite` (the TargetedReflector lock-window machinery, unchanged —
it now just produces `siteIdeal` for whichever group targets it). The `Tumble` law uses the
per-satellite tumble axis/rate/phase. All closed-form in sim time, so reversibility is intact.

- **Legacy modes are converted, not special-cased.** `resolveAttitude()` (`SatelliteSim.cpp`, top of
  file) runs for every type in `initConstellation()` and maps each legacy mode through
  `legacyAttitudeGroup()`'s table; the GPU only ever sees groups. The mapping reproduces every old
  `computeNormal()` result — verified numerically over 20k random geometries per mode: exact for
  all but the two joint modes (~1e-15). `Perpendicular` has no fixed-body equivalent in general
  (it depended on the primary's normal), becomes +Y of the primary's group, and is exact where it
  matters: every shipped/custom roster uses it only with weight 0, where it contributes nothing.
- **GPU form** (`GpuAttGroup`, `sat_orbit.comp` `groupNormal()`): every body vector is stored in the
  group's TRIAD coordinates (computed once per type on the CPU, in double —
  `attTriadCoords()`), so the shader builds only the world triad from the two target directions.
  Groups are read straight from the SSBO by index — never through a local copy of the array,
  which a dynamic index would spill.
- **Authoring**: `constellations.json` types may carry `"attitude_groups"` and surfaces
  `{"group": name|index, "normal": [x,y,z]}` (schema updated). Every launch writes
  `satellite_types_resolved.json` to the user data folder — each loaded type in explicit form,
  pasteable back and rendering identically. `data/custom/constellations_attitude_example.json`
  has a legacy Gen2, its explicit twin, and a gimbaled-wing V2 Mini the old enum could not express.
- Only the two-surface photometric model reads these normals until Phase 3 (primitives/materials).

### Geometry models (lighting overhaul Phase 3a, 2026-09-23 — `.plans/SAT_LIGHTING_PHASE3.md`)

A type may be `{"name", "model": "<id>"}` in `constellations.json`, loading
`<exe>/satellite_models/<id>.json` (source: `data/satellite_models/`, copied by the build and
packaged by `PackageRelease.cmake`). All model code is `src/simulations/SatModel.h/.cpp`, which
also now owns the attitude types (`AttTarget`/`AttLaw`/`JointMode`/`AttitudeGroup`/`GpuAttGroup`).

- **Kinematic tree.** Groups are a tree: a ROOT has the two-vector law; a CHILD has
  `"parent"` + `"hinge": {position, axis}` (in the parent's body frame) and is always the parent's
  frame rotated about the hinge by its joint. Parents precede children; `kMaxAttitudeGroups` = 4.
  **Per-component pivots (Phase 4f):** a component of a CHILD group may set `"pivot"` (relative
  to the group hinge, like `position`); the joint then turns it about the parallel axis through
  hinge + pivot. That is one joint at one angle on several axes, like the ISS's four beta gimbals
  in a single group. Normals, and so every lobe and magnitude, are unchanged. A posed *position*
  gains `satPivotOffset()` = (R_parent − R_group)·pivot, and every position consumer adds it:
  occlusion samples/occluders on the CPU and in `sat_orbit.comp` (`pivotOffset`; the pivot rides in
  `GpuSatOccluder`'s pad slots), the reference ray-casts, OBJ export, and the mesh renderer
  (`MeshComponents` binding 7, `instPivotOffset`). Any child group, including one with children of its
  own: the offset involves only the component's group and its parent (the ISS's Zvezda arrays pivot
  on the SARJ group, which carries the beta group).
  **Joint limit from the limb (2026-12-07):** a Track/EdgeOn joint's `"limit_ref": "limb"` makes its clamp
  `limit_deg` + acos(R / r) at the satellite's own radius (`AttitudeGroup::jointLimitFromLimb`; GPU
  `AttGroup.jointLimitLimb` in the old pad slot, `orb.R_sat`; CPU `AttGeometry::radiusM`, which every orbit-driven
  caller sets — 0 falls back to a 560 km orbit, `kAttDefaultRadiusM`, for the illustrative/tool poses only). It is
  Starlink's "arrays edge-on to the Earth's limb" at any altitude. GPU/CPU parity measured 2026-12-07 on clamped
  690-970 km Starminds in twilight: |dmag| < 5e-5.
  **Array power** (`satArrayPowerFrac`, SatPhotometry): the first group tracking the Sun is the array; its tracked
  vector carried down the chain below it (clamp, flare tilt) dotted with the Sun, times the shadow factor. The Info
  window's ORBIT "Power" row shows it for model types ("% of Sun-facing"); `SatModelTool --pass` writes `array_power`.
  **One-axis arrays and yaw (2026-12-10, issue_20261210_183750):** an array tracking about the cross-track hinge (+Y)
  of a bus yawed along the velocity (`secondary` +X -> `velocity`) follows only the Sun's in-plane component: its best
  is cos(beta). Orbit-average share over the sunlit arc (`SatModelTool --pass`, uniform planes, Mar 20 / Jun 21 /
  Dec 21 2036): 59 / 70 / 70% in the 86-89 deg shells (a dawn-dusk plane 2-6%), 74-82% at 50-55 deg. Yaw steering
  is `secondary` +X -> `sun` (TRIAD puts +X on the Sun's horizontal direction, so the hinge is square to the Sun):
  100% at every beta, the nadir face unchanged. Its singular moment is orbit noon in a plane with beta near 0: the bus
  turns 180 deg about nadir at a peak rate of (orbit rate) / tan(beta) — 0.03 deg/s at beta 64, 0.6 at 5, 6.3 at 0.5
  deg (1160 km), a flip within seconds below ~0.1 deg; there is no rate cap (the law is closed-form in time). Flown by
  Qianfan (since 2026-12-10), Starlink V1.5 and the Starmind models. Still yawed along the velocity, power as above:
  Guowang, OneWeb, Iridium (published: no yaw steering, its flares depend on it), the stations and GEO buses;
  Starlink V2 Mini / V3 read 49-54% (their 22 deg joint limit too; benchmark-fitted, not changed). Amazon Leo's panel turns
  about the vertical (published): 76-84%, 71% at beta 0.
  All vectors in a tree use the ROOT's triad coordinates; on the GPU `typeFrames()` builds up to 4
  world frames parents-first into fixed registers (`pickFrame` selects — no dynamically indexed
  local array). `evalGroupPoses()` is the CPU mirror (hand-kept in step with `groupFrame()`).
- **Geometry → lobes.** Components (`plane`/`box`/`cylinder`/`cone`/`sphere`, `position` relative
  to the group's hinge, `rotation_quat` or `rotation_deg` intrinsic XYZ) with materials (presets in
  `satMaterialPresets()` — estimates until 3c — or model-local, optionally extending a preset) are
  tessellated once, then merged into facet lobes: identical (group, material, normal) faces merge
  exactly; beyond `kSatLobeBudget` (48) same-group lobes merge agglomeratively with the lost normal
  spread folded into α². Curved facets carry an intrinsic spread ((Δφ)²/12, Ω/2π) so a faceted
  cylinder glints as a band, not N mirrors.
- **Profile and fin primitives (2026-10-19, rocket models).** `"type": "profile"` is a body of revolution about
  local Z from a meridian polyline `"profile": [[z, r], ...]` (ogive noses, domes, fairings, bells; listed bottom to
  top along the OUTSIDE so the normals point out); recentred at load so it spans ±height/2 about `position`
  (`radius` / `radiusTop` = the end radii, which engineGeomOf reads as an engine's exit). Options: `"caps"` (flat end
  discs, default off), `"arc_material"` + `"arc_deg": [start, end]` (a second material over an azimuth range from
  local +X toward +Y — Starship's heat shield; the boundaries are inserted into the tessellation), `"inner_material"`
  (the inside drawn too, render mesh only: an open bell). Photometry: 32 azimuths × the polyline's bands; the render
  mesh ~0.3-m facets (12 to 2× the base count), smooth normals except at creases > 35°. Its occluder is the EXACT
  cone frustum through its end radii (occluder kind 5 = `kOccluderFrustum`, in SatModel.cpp, sat_orbit.comp,
  sat_mesh.frag and SatModelTool's GPU-form mirror) — inscribed in an ogive, so a flap on a nose is not shadowed by a
  bounding cylinder. Keep neighbouring meridian segments > 0.5° apart in slope (or equal): the exact lobe merge
  joins normals within 0.5° and the selftest's exact-bake gate (1e-3 mag) fails. `"type": "fin"`: a tapered,
  swept, thick fin (`root_chord`, `tip_chord`, `span` along local +X, `sweep` = the tip leading edge's offset aft of
  the root's, `thickness` / `tip_thickness` along local Y, `bevel` = the share of the chord over which each edge
  thins to a knife edge); root chord on the local Z axis centred at the origin, leading edge toward +Z;
  `back_material` paints the faces toward local -Y (a flap's tiled windward side). Occluder: its bounding box.
- **Reflectance** (`modelFlux()` in `sat_orbit.comp`): per lobe Lambert + GGX/Schlick/Smith (or
  Beckmann, per material: `"distribution": "beckmann"`, `GpuSatLobe::distribution`); the
  Sun's disc is a SOURCE TERM folded into every lobe (2026-10-21, `sunDiscA2` / GLSL `sunA2`, constants in
  SatModel.h): a fixed disc maps onto half vectors as an ellipse 1/(s·h) wider across the plane of incidence, so the
  lobe takes an anisotropic α² pair in the frame (p, q = s × o, h), α_p² = α_m² + S·w, α_q² = α_m² + (S/c²)·w
  (S = `kSunAlpha`² = 0.00208², the limb-darkened disc centre; w blends to the disc's variance for broad lobes).
  Against a brute-force limb-darkened-disc convolution: peak within 0.006 (GGX) / 0.036 (Beckmann) mag to 75 deg of
  incidence, a round reflected beam. Until then one isotropic `SUN_ALPHA` = 0.0023: 1/cos θ too bright at oblique
  incidence (-0.95 mag at 70 deg) and cos θ too narrow across the plane of incidence (the Iridium flare validation).
  **Ultra-sharp Beckmann mirrors (`a2Mat < kMirrorSunDiscMaxA2` = 2.5e-6, α < 0.00158; 2026-12-07):** when lit by
  the Sun (`sunDisc`), `lobeIntensity()` / `sat_photometry_common.glsl` `lobeSpecular()` / `sat_mesh.frag` `specCos()`
  evaluate the limb-darkened solar disc (`kSunAngularRadiusRad` = 0.004654 rad, u = 0.6) convolved with the mirror's
  narrow Gaussian slope width `w = 2 α` (Abramowitz-Stegun `erfc` gate, reciprocal `min(ns, no)` cosine factor) instead
  of folding `kSunAlpha` into a microfacet NDF — eliminating the GGX 1/θ⁴ tail (which held a 55 m reflector at ~mag −5
  fifty km outside its beam) and Beckmann's wide Gaussian skirt past the limb. The `"mirror"` preset is Beckmann
  (`alpha 0.0005`, `F0 0.90`); `iridium_block1.json` keeps `"distribution": "ggx"` explicitly for its Ron Lee 1997 fit,
  and `reflect_orbital.json` adds `diffuse_albedo 0.008` (realistic ~0.8% VDA film / seam scatter, ~mag +0.4 overhead
  to +2.1 at 30 deg outside the beam).
  Callers: `satLobeIntensitySun()` (a lobe's own α²) for sunlight, `satLobeIntensity()` (α² with an isotropic source
  folded in) for the Earth; never add kSunAlpha² by hand. No `mirrorBoost`/`crossSection`/`specExp` hacks.
  **A material's haze** (2026-10-21, JSON `"haze": {"fraction", "roughness"}`, `SatMaterial::hazeFraction`): a share
  of the specular reflectance in a second, broader lobe — a silvered film's core and wings (Iridium). bakeSatLobes
  emits a hazy facet group as TWO lobes with the same normal / area / samples: the core (specular area × (1 − f),
  all the diffuse) and the haze (specular area × f, nothing else) — splitting the AREA keeps Schlick exact; a hazy
  lobe counts twice against the budget. The brute-force references use `satMaterialIntensitySun()` /
  `satMaterialEarthIntensity()`; the mesh renderer packs the haze into `GpuSatMeshMaterial`'s beckmann / pattern
  high halves (`specCosMat`).
  **A material's Minnaert diffuse** (2026-10-22, JSON `"minnaert": k` in [0.2, 1], `SatMaterial::minnaertK`, 1 = Lambert):
  the diffuse intensity ρ(k+1)/(2π)·A·(cos i·cos e)^k (`minnaertDiffuse`, SatModel.cpp; `lobeDiffuse` in sat_orbit.comp;
  `minnaertFac` in sat_mesh.frag on the Sun, the Moon, the local lights and the earthshine / probe irradiance). Under the
  broad earthshine source the face's irradiance En is one source at cos i = En / E. k travels as a 7-bit code (1 − k)·127
  (`satMinnaertCode`, snapped at load so the lobes and the brute-force references agree): GpuSatLobe::distribution bits
  1-7 (bit 0 alone is Beckmann now: `satLobeBeckmann` and the shader test `& 1u`), GpuSatMeshMaterial::beckmann bits 1-7.
  Every material without the key is bit-identical to before. The 2020 Starlink models use k 0.65 on the nadir face.
  **Earthshine** is the vector irradiance of the visible cap of a Lambertian Earth (albedo 0.3)
  whose every ground point carries its OWN Sun cosine (`earthshineExact()`, `SatPhotometry.cpp`:
  the ring integral is closed-form, one numerical integral over the cap radius), applied as a source
  of that irradiance tilted from nadir toward the Sun (the lit crescent is off to that side), with
  Earth's angular size folded into α. It is tabulated once — `earthshineLut()`, 64 cap half-angles ×
  128 Sun-zenith cosines of (ln E, tilt) — and both `sat_orbit.comp` (`earthshineAt()`) and the CPU
  evaluator (`earthshineLookup()`) read that same table, so parity holds (table vs exact: p95 0.004
  mag). **Until 2026-09-23 it was `0.3·(R/d)²·litFraction`**, which treats every lit point as if the
  Sun were overhead: 17× too bright with the Sun on the sub-satellite horizon and 60-15,000× at the
  95-110° zenith angles every twilight observation is made at. That bug was carrying the benchmark:
  nadir faces (a black visor underside, white antennas) were lit mostly by it. Legacy types keep
  their own `(1−R/d)/2 · illumFrac` term, deliberately, so they don't change. Output is a real apparent
  magnitude mapped into effectFlare through the existing anchor: `flare = K_FLUX·I/r²·brightnessScale`,
  `K_FLUX` = 9.979e10 (0.008 ↔ mag 6).
  **Earthshine is a broad source (2026-09-24, `SatEarthLight` in `SatModel.h`).** The single tilted
  direction above is exact only for a face that sees the whole cap; a face edge-on to it got nothing,
  though the cap really gives it ~30% of a nadir plate's irradiance at 550 km (the black, Earth-lit
  sides the user reported). Diffuse and transmitted light now use the irradiance of the whole cap on
  the face's plane: an order-4 SH fit of the cap's irradiance function (11 terms — symmetric about
  the Sun-nadir plane, and the cosine kernel has no l = 3), from the same closed-form ring integrals
  (`earthshineExact(..., sh)`), floored at the exact vector value: `E(n) = max(SH(n), E·(n·dir)₊)`.
  Specular keeps the tilted source. Tabulated with the vector table as ratios to E
  (`earthshineShLut()`, `earthShA/B/C` in `sat_orbit.comp`, `GpuEarthshineLut`); CPU
  `satLobeEarthIntensity()` / `evalSatLobesEarthPosed()`, GPU `lobeEarthIntensity()`; the mesh
  renderer reads the same fit per instance (`GpuMeshInstance::earthX/Z/ShA-C`, `instEarthDiffuse()`).
  Order 2 was tried first: 6-8% of E worst case (a twilight crescent on the limb is a sharp source);
  order 4 is ≤ 2.9% (`--selftest` gate 5%). `SatPhotResult::intensityEarth` is now ABSOLUTE (already
  × the irradiance). Benchmarks moved ≤ 0.05 mag.
- **Demonstrator models (2026-11-30, `tools/make_demo_models.py` -> `demo_*.json`, the `demo` roster set).** Six
  bare shapes, each showing one term: `demo_mirror` (one 10 m flat mirror, dark back, on a nadir-pointing bus with
  +X toward the Sun; its normal 35 deg from nadir toward the Sun, so with the Sun on the horizontal the reflection
  leaves 20 deg past nadir on the night side: a mirror t from nadir reflects along 2t - psi, psi = the Sun's angle
  from nadir), `demo_mirror_down` (the same plate held at `sun_reflect_nadir`: straight down; flares only, a beam
  needs a `sun_reflect_ground_site` target), `demo_radiator` (a Lambert white plate with +X exactly at the Sun and
  its normal as near nadir as that allows: no direct sunlight, earthshine alone), `demo_two_lobe` (two mirrors
  whose reflections leave 15 deg ahead of and behind `demo_mirror`'s: two ground points ~350 km apart along the
  track; a ring of them flashes at two fixed places in an observer's sky, since the Earth turns ~22 km in the 48 s
  between one satellite's two points and the beam is 5 km wide), `demo_sphere_matte` and
  `demo_sphere_mirror` (5 m spheres). Their dark bus is `render_only`. All pass `--selftest`.
  - **The spheres against the closed form** (`tools/benchmarks/demo_sphere_check.py` on a `--dump-json`): the
    matte sphere is within 0.008 mag of (2/(3 pi)) rho r^2 (sin phi + (pi - phi) cos phi) to 120 deg of phase,
    0.013 to 140, 0.028 to 160; the polished one within 0.09 mag of F r^2 / 4 to 120 deg (mean bias 0.025, sd 0.03),
    0.16 at 120-140. They take `"subdivisions": 3` (1280 facets; a sphere's default stays 2 = 320) and are never
    merged (budget 2048 for `demo_sphere*`).
  - **A faceted mirror sphere glints facet by facet**: a curved facet's intrinsic spread (alpha^2 = Omega / 2 pi)
    makes each lobe ~0.4 of the facet spacing wide at any subdivision, +-1 mag from one view to the next with the
    `mirror` preset. The demo sphere is polished metal instead (roughness 0.1, wider than its facets' 5.7 deg
    spacing). Cylinders share the mapping ((d phi)^2 / 12): not changed, every curved model's bake would move.
  - **F0 = 0 is no specular at all** (`lobeIntensity`, `sat_orbit.comp` `lobeIntensity`, `sat_mesh.frag`): Schlick's
    form rises to 1 at grazing incidence whatever F0 is, which gave a "Lambert" material a forward-scatter sheen
    (the matte sphere read 0.17 mag over the closed form at 130 deg of phase, 0.7 at 150). No shipped material has
    F0 = 0; every preset is 0.04 or more and unchanged.
- **Validation + shape check.** At load every model is compared against a brute-force per-triangle
  evaluation (logged p95/max |Δmag| over configurations within 5 mag of its median brightness), and
  its rest/sunlit poses are written to `<user data>/satellite_models_debug/<id>_{rest,sunlit}.obj`
  (+ `.mtl`, OBJ Y-up, zenith up). **`SatModelTool`** (`tools/sat_model_tool/`, EXCLUDE_FROM_ALL:
  `cmake --build build --target SatModelTool`) runs the same pipeline from the command line and
  prints the lobe table — the authoring loop, no app launch needed.
- **CPU photometric evaluator** (`SatPhotometry.h/.cpp`, benchmarking milestone M1 — plan and
  results log live on the "Satellite Brightness Benchmarking" design page). `evalSatPhotometry()`
  is the double-precision mirror of `processSatellite()` → `modelFlux()` for one satellite at one
  instant: orbit (`satOrbitStateAt`, same closed form as `satEciAt`), attitude (`evalGroupPoses`),
  posed lobes (`evalSatLobesPosed`), shadow cones, earthshine → physical magnitude, 1000-km
  magnitude, phase and off-specular angles, dominant lobe. It is what SatBench, the photometry
  readout and exports measure with — **keep it in step with `sat_orbit.comp`** like
  `evalGroupPoses`. `sunDirEciAt()`/`observerEciAt()` are the ONE copy of those formulas —
  `updatePositions()` calls them — and `SatelliteSim.cpp` static_asserts its orbital constants
  against `satphot::`. Ground-site (TargetedReflector) types take their `siteIdeal` from
  **`satGroundSiteIdeal()`** (SatPhotometry, 2026-09-24): the double-precision mirror of
  `sat_orbit.comp`'s ground-site block - lock window with the per-satellite hash offset, `pairScore`
  in the shader's integer hash and float, night-side + elevation eligibility, the nearest-site
  fallback, the rate-limited ease. It needs the targets and settings (`SatGroundSiteAim`, built by
  `SatelliteSim::groundSiteAim()` from the same floats as `reflectorTargetsECEFBuf`) and the
  satellite's roster index, which seeds its site preference. Traces carry all of it in their header
  (`ground_*` keys), so a replay needs no target file; the tool's self-tests use 60 fixed synthetic
  sites and check the settled beam lands on its site (< 0.01 deg). Every CPU consumer uses it: parity
  readout, traces, bulk export, the scene meshes and the tracked viewer - until then a mirror mesh
  was posed facing straight down. Legacy two-surface types aren't modelled (tuned display units, not
  a magnitude).
  `SatModelTool --selftest N` is its gate: known-value checks (Sun declination at the 2020
  solstice/equinox, orbit radius/velocity/inclination, zero off-specular/phase in constructed
  geometry, magnitude conventions) + posed lobes vs posed per-triangle brute force (must agree to
  < 1e-3 mag; configurations fainter than mag 20 are ignored as float noise).
  **The Earth rotation angle is GMST** (`earthRotationAngle()` = 280.46061837° + 360.98564736629°/day
  since J2000, the IAU 1982 linear part; 2026-10-03), so sim time is real UTC to ~1 s. Until then it
  was `kOmegaEarth·t` alone: self-consistent, but every place saw its sky ~5.3 h off real UTC. **Every
  ECI <-> ECEF rotation goes through that one function** (pc.gmst, gmstNow, the observer, the weather
  bake's Earth-fixed Sun, the harness) — never write `kOmegaEarth * t` again. `SatelliteSim::kGmstShiftS`
  (18901 s) added to an old time gives the old view; the start time and the cloud map's default phase
  moved by it, so the intro is unchanged.
- **Benchmark data** (`data/benchmarks/*.json`, format `sat-light-sim-benchmark/1`, loader
  `SatBenchmark.h/.cpp`, milestone M3): one published photometry dataset per file — citation,
  the paper's printed statistics each with a section/table `locator`, the `sampling` spec (shell,
  period, observer sites, stated and unstated constraints, censoring rule), individual
  `observations` when published (rows are arrays named by `columns`), and a `transcription` note.
  Kinds: `distribution`, `differential` (`references.test`/`baseline`). **A file is only trusted
  once `SatModelTool --benchmark <file>` reproduces its published values from its own rows** —
  `mallama2021_visorsat.json` (430 passes, App. A) reproduces n, the 7 censored rows, mean 7.218,
  median, σ and both phase fits (curves within 0.005 mag). `mallama2020a_original.json` is
  summary-only (that paper publishes no per-pass data); `visorsat_vs_original.json` is the 1.29 mag
  occlusion test. Summary-only files added 2026-09-24 for the parity models (Mallama et al.):
  `mallama2023_v2mini` (7.87, mitigated), `mallama2025_dtc` (6.47, held out - passes untuned),
  `mallama2020b_oneweb` (7.18), `mallama2026_amazon_leo` (6.81, operational mode at 630 km),
  `mallama2025_starlink_v15` and `mallama2025_guowang` (Table 1 of arXiv:2507.00107, whose text export
  shifts the count column one row - realigned by hand). Where a paper omits observers, split or
  period the file says so and assumes them. **`"gated": false`** (Guowang: orbit-raising satellites of
  unpublished hardware, model 1.6 mag faint) reports a miss without failing the run or the gate - a
  known residual, logged in `KNOWN_RESIDUALS.md`, not a way to hide a regression. **`"ungated_metrics":
  ["phase_curve_rms"]`** (2026-10-22, VisorSat) is the narrow form: that metric's miss prints `known` and the rest of the
  file stays gated.
  **Sampling windows** (`sampling.constraints` `sun_altitude_deg` [min, max] / `min_elevation_deg`, and the same two keys
  on a site, which override the file's for that site's draws) are MEASURED from the observers' own data and say how in
  the file's note: the 2020 Starlink files' visual sites Sun −24..−10°, elevation ≥ 30° (≥ 15° censored 40% of the
  visual samples where the table has 2.4% not seen); MMT Sun −24..−11° (−33..−11° for V1.0), ≥ 45° (the sampler's
  median elevation then matches MMT's 56°). Until 2026-10-22 every file but BlueWalker 3 sampled the runner's assumed
  −18..−6° / ≥ 20°, and the M8 Starlink calibration was fitted to that: ~1 mag too bright at MMT's real geometry.
  Not copied next to the exe yet — only the tools read them.
- **SatBench runner** (`SatBench.h/.cpp` + `tools/sat_model_tool/bench_run.cpp`, milestone M5):
  `SatModelTool --run-benchmark <file> [--samples N] [--seed S] [--sensitivity] [--report-dir D]`
  simulates a paper's campaign with the benchmark's model (`satellite.model`): site weighted by its
  share of the observations (drawn ONCE per sample and kept through the rejected time / satellite draws, since
  2026-10-22, so each site's share of the samples is its weight), a time in the period with the Sun in the twilight window, then a
  random shell satellite above the elevation limit and fully sunlit, evaluated by
  `evalSatPhotometry()`, censored by the paper's rule at visual sites. Unstated assumptions (Sun
  window -18..-6 deg, min elevation 20 deg, period-start fallback) are `BenchRunConfig` fields
  echoed into the report; `--sensitivity` reruns under alternatives. Deterministic: mt19937_64 +
  bit-cast uniforms (never the implementation-defined std distributions) — same seed, identical
  report bar `run_utc`, on any platform. Reports (`sat-light-sim-benchrun/1`, gitignored
  `benchmark_runs/`) carry the git commit + dirty flag, FNV-1a hashes of the model and benchmark
  files, every sample, and the comparison rows (mean/median pass within 0.3 mag; sd, phase slope,
  and the **phase-matched mean** — samples reweighted to the observed phase histogram, since the
  observers' geometry selection is unpublished — are informational). Plots:
  `tools/benchmarks/plot_benchrun.py <report.json>`. Differential files run both references. A sun-synchronous
  shell (2026-11-30): `sampling.shell.ltan_h` [6, 18] puts each drawn satellite's node at the Sun's right ascension
  + (LTAN - 12) h (+- `ltan_spread_deg`), the LTAN picked from the node draw itself (no extra random number: other
  benchmarks' samples are unchanged). Uniform nodes over a 97-100 deg shell are NOT the dawn-dusk geometry (Starmind's
  old m1000 3.60 was that). Prediction runs (no observations): `tools/benchmarks/starmind_predict.py`.
- **Starmind attitude benchmark (2026-12-07).** Brightness-mitigated array laws compared on identical orbits: a
  scratch roster set flying each variant on the Starmind SSO and 30 deg entries (~500k each, 22 entries, ~11M
  satellites in one launch), Satellite Light Statistics Night + Solstice sweeps at Rubin (Cerro Pachon), physical V,
  mag <= 6, el >= 10 deg, Kessler off; power = orbit-average `array_power` over each shell's orbits through 2037
  (`SatModelTool --pass`). Starmind-hours per night (mean of equinox / Jun 21 / Dec 21), twilight -6..-18 | dark < -18,
  power as a share of tracking:

  | law | SSO twi / dark | SSO power | 30 deg twi / dark | 30 deg power |
  |---|---|---|---|---|
  | as filed (aluminium, tracking) | 34,699 / 24,087 | 100% | 26,845 / 25,929 | 100% |
  | mitigated, tracking | 18,129 / 2,798 | 100% | 18,397 / 7,923 | 100% |
  | within 22 deg of flat (the old 30 deg variant) | 8,371 / 3,286 | 38% | 5,374 / 9,887 | 64% |
  | limb, `limit_ref` limb, -1 deg | 7,018 / 90 | 44% | 3,354 / 962 | 68% |
  | floor 0 / 10 / 20 deg | 14,648 / 1,162; 11,911 / 647; **9,467 / 286** | 99 / 97 / **92%** | 12,810 / 2,027 (20) | 95% (20) |
  | floor 30 / 45 deg | 7,419 / 78; 5,120 / 36 | 85 / 70% | 8,506 / 512 (35); **3,799 / 227 (45)** | 89 / **84%** |
  | floor 45 + `osr_radiator` radiators | | | 186 / 8 | 84% |

  The 22 deg clamp is worse in darkness than tracking: with the Sun between 22 deg and the limb dip (26-30 deg at
  686-1002 km) below a satellite's horizon, it still lights the satellite, and the clamped array's BACK faces it (mag
  3-4 overhead). Hiding the cells (within the dip of zenith) and keeping the back dark (within 90 deg of the Sun) are
  both met only edge-on to the limb; the floor keeps tracking past it instead. With the floor, the 30 deg shells'
  twilight count is the white radiators' earthshine (OSR radiators: 20x fewer); the SSO's is the front-lit cells.
  The film matters in darkness: SSO floor 20 with the nadir face painted black instead, 16,097 / 9,740. A flare-
  mitigation tilt on top of a clamp turns the back toward the Sun again (flat 22 + 20 deg tilt: dark 9,887 -> 28,649).
  Main roster at Rubin, mean Starmind count brighter than mag 6 above 10 deg in full darkness, as filed -> mitigated:
  equinox 4,201 -> 43, Jun 21 8,341 -> 236, Dec 21 3,449 -> 30 (twilight 29,275 -> 4,661; 49,881 -> 14,237; 15,438 ->
  2,811). Scripts: the session's scratch `make_bench2.py` / `analyze.py` / `power.py` (not kept); the method is above.
- **The mitigated bus is pitched 4 deg (2026-12-10, issue_20261210_184407).** With a nadir-locked bus the film's
  mirror direction reaches the ground only while the Sun is just above the satellite's limb, but the Beckmann lobe
  (alpha 0.03) reaches observers low toward the Sun: the reporter's 30 deg-shell Starmind at 692 km, Sun 0.51 deg
  above the solid limb, mirror direction 0.51 deg clear of the limb, observer 1.98 deg off it (half-vector 1.03 deg,
  0.70 of the lobe peak): I_sun 1,662, mag -3.07 above the atmosphere, -1.99 apparent, -5.57 for its formation of 10
  (350 m apart = 0.009 deg at 2,207 km: one point). Brighter than apparent mag 0 for 37 s (single) / 53 s
  (formation), never brighter than -2. `make_starmind_mitigated.py` pitches the bus `BUS_PITCH_DEG` about Y (bus
  primary axis `(sin p, 0, cos p)`: the film leans away from the Sun's side) and shrinks the array gimbal limit by the
  same angle (45 -> 41, SSO 70 -> 66 from the bus's zenith), so the arrays' pose and power are unchanged (orbit
  average 100% on both shells). The mirror direction moves 2p clear of the limb. Pitch vs the reporter's instant,
  apparent single / formation: 1 deg -0.87 / -3.4; 2 deg +0.95 / -1.6 (30 s brighter than 0); 3 deg +3.51 / +0.9;
  4 deg +6.80 / +4.3 (in app: 6.77, parity dmag -1.7e-5). Rubin, main roster only (launches off), Starmind-hours
  per night brighter than mag 0 at el >= 0, Jun 21 dark: 529 -> 0 (other nights 0 -> 0); brighter than mag -2: 47 ->
  0; brighter than 2.5 (a formation of 10 brighter than 0): 1,458 -> 0. Brighter than 6 above 10 deg, Jun 21 dark
  1,815 -> 1,006, twilight +0.04 to +3%. With launches on, what is left brighter than 0 comes from launch records
  (the open book below 500 km, retirees): dark mean of the three nights 195 -> 4.
  Not modelled: the limb air the Sun's ray crosses (tangent height 27 km here) would dim such a flash ~1 mag and
  redden it (ozone tau 0.7-1.2, Rayleigh 0.14, refraction flattening 0.8; disc-averaged transmission ~0.38); `litFactor`
  is a hard-sphere penumbra for every satellite, so adding it is its own change. Every number in this note is the
  gen-2 film's (0.90 reflectance, Beckmann alpha 0.03, fitted to the V2 Mini's 2023 mean); the mitigated models carry
  the V3-calibrated film since 2026-12-11, under which 4 deg no longer clears the lobe (next note).
- **Live bus pitch, baked 12 deg (2026-12-13, issue_20261213_013924).** `photometry.starmind_bus_pitch_deg`
  (Settings > Photometry, 0-40, default 12) is the mitigated Starmind's bus pitch while the app runs. The model files
  are baked at `BUS_PITCH_DEG` (12 since this date, the user's interim choice; 4 before) and
  `SatelliteSim::applyStarmindBusPitch` (top of recordCompute) turns the two `spacex_ai_sat_mitigated_*` types' roots by
  the difference: `AttitudeGroup::rootTurnDeg` -> `GpuAttGroup::rootTurnRad` (the struct's old pad), applied in
  `groupFrame` (sat_orbit.comp) and `evalGroupPoses` right after the attitude law, before any joint and in the open
  book too. The root's primary axis is (sin p, 0, cos p) with the secondary on +X, so B(p + d)^T B(p) is a turn of d
  about the triad's second axis: the turned craft IS the craft baked at p + d, and the baked lobes and occlusion
  (triad coordinates) stay valid. No re-bake, no roster rebuild, the Kessler world hash is unchanged
  (suns_fury_439c6f9a1f13a280 before and after). The array gimbal's limit (90 - floor - pitch) gives the same
  difference back, so the cells' floor above the horizontal, and the power, do not move. satTypeBuf is a mirrored
  buffer: the patched records are marked with `ctx.mirrorDirty` (without it the GPU keeps the old pitch while the CPU
  moves: parity dmag up to 1.3). Measured (issue shot, Tucson, Sun -15.7 deg, tilt 14.66): GPU - CPU dmag of a
  selected Starmind at pitch 4 / 12 / 20 / 30 / 40 = -0.005 / 0.0003 / 0.0005 / 2e-5 / -4e-5 (30 deg shell) and
  0.07 / 0.06 / 0.0008 / 1e-5 / -3e-6 (SSO; 0.06 is that satellite's gap with no turn). Satellites above 20 deg
  brighter than mag 6 at that instant, SSO + 30 deg shells: 11,368 + 3,467 (pitch 4), 4,095 + 217 (12), 3,002 + 2
  (20), 2,986 + 26 (30), 3,271 + 63 (40). SatModelTool's ladders read the model files, so they describe the baked
  pitch; a trace CSV exported at another pitch replays at the baked one.
- **The flare-mitigation tilt is clamped per model (2026-12-13).** A `flare_mitigation_tilt` joint honours
  `limit_deg` (shader `min(tilt, jointLimitRad)`, CPU the same; 180 = no clamp, every other model). The mitigated
  Starminds carry 40 (SSO) and 15 (30 deg shells) = 90 - floor - the highest shell's limb dip: past that the array
  BACK faces the Sun while the satellite is lit over a dark observer (unclamped, tilt 30 on the 30 deg shells read
  medians 3.7-3.8, the design as filed). Ladder at pitch 12 (5,000 sightings per shell, `qa/waves/20261213/
  evidence/c09`): median V at tilt 0 / 10 / 15 / 20 / 30 / 40 = 6.85 / 6.94 / 6.97 / 6.99 / 7.00 / 6.93 (SSO 575),
  7.07 / 7.12 / 7.16 / 7.16 / 7.15 / 7.07 (SSO 725), 7.42 / 7.46 / 7.47 / 7.47 / 7.43 / 7.31 (SSO 985); 30 deg shells
  tilt 0 / 10 / 15 = 6.85 / 6.88 / 6.88, 6.85 / 6.94 / 6.93, 7.24 / 7.31 / 7.28. Share over the IAU limit 51-63% at
  every tilt. The tilt removes the cell face as the brightest surface (22% of the over-limit sightings at SSO 575 with
  no tilt, 13% at 15, none from 20) and nothing else; the film is still 48-74% of them. Power while the Sun is above
  the floor: cos(tilt). Every earlier benchmark in this file ran at tilt 0 and pitch 4.
- **The mitigated Starminds fly a 15 deg flare-mitigation tilt of their own (2026-12-13, the user's choice).** A
  `flare_mitigation_tilt` joint's `angle_deg` is the model's own tilt: the joint turns
  min(max(setting, angle_deg), limit_deg) (`attFlareTiltRad` in SatModel.h; sat_orbit.comp `groupFrame` reads
  `jointAngleRad`, which the record already carried). `tools/make_starmind_mitigated.py` writes `TILT_DEG` = 15 into
  both variants, so the global setting (`photometry.flare_mitigation_tilt_deg`, default 0) describes the design as
  filed and only acts on the mitigated one above 15 (SSO, up to 40; the 30 deg shells' limit is 15, so there it does
  nothing). Why 15: the 30 deg shells' limit, where the yearly medians stop improving (the ladder above), power
  cos 15 = 96.6% while the Sun is above the floor. SatBench runs with the setting at 0, so every benchmark of the
  mitigated models now includes the tilt: the shipped models reproduce the ladder's tilt-15 rows to the digit
  (medians 6.97 / 7.16 / 7.47 SSO 575 / 725 / 985, 6.88 / 6.93 / 7.28 30 deg 559 / 702 / 962; over the limit
  52-62%; `qa/waves/20261213/evidence/c09/baked_tilt_check.py`). In the app (issue shot, Tucson, Sun -15.7 deg,
  pitch 12): setting 0 / 14.66 / 15 give the same sky, 3,961 SSO + 217 30-deg-shell Starminds above 20 deg brighter
  than mag 6 (7,036 + 339 with no tilt at all), setting 30: 1,121 + 217; GPU - CPU dmag 0.0003 (30 deg shell) and
  0.064 (SSO, that satellite's gap at any tilt). The Kessler world hash does not move (suns_fury_439c6f9a1f13a280).
  The power readout of a selected satellite (info panel, viewer) shows the tilt flown, not the setting.
- **Starlink V3 calibration (2026-12-11).** `data/benchmarks/mallama2026_starlink_v3.json` carries the 118 appendix
  rows of Mallama, Cole, McNaught & Harrington 2026 (arXiv:2612.15623: the first Starship-launched batch, 345 km,
  30.5 deg, mitigation mode confirmed by SpaceX) WITH each row's geometry: UTC, the satellite's elevation / azimuth /
  height, the Sun's elevation / azimuth. So the model is evaluated AT each observation, not over a simulated campaign:
  `tools/benchmarks/v3_replay.py` (the file's site, the satellite on the line of sight at its height above WGS84, the
  velocity of the 30.5 deg circular orbit that matches the motion to the next row of the same satellite, `SatModelTool
  --pass`; the model's magnitude ABOVE the atmosphere, since the observers compared with nearby stars). The rows
  reproduce the paper's 5.44 / 5.11 (n 69) / 6.42 and its Figure 5 phase polynomial to 0.016 mag; McNaught's site is
  fitted to the printed Sun rows (rms 0.03 deg), Harrington's is his 2023 Table 1 one (0.33 deg, whole-degree rows).
  `starlink_v3.json` has the paper's dimensions (credit SpaceX: chassis 6.4 x 2.7 m, arrays 2 x 20.2 x 6.36 m, 274 m2;
  until then 7.5 x 3.0 and 2 x 28 x 4.2 from press reports) and the **`dielectric_mirror_v3` preset** on its nadir
  face: GGX alpha 0.10, F0 0.90, diffuse 0.003. Residual, model - observed: mean +0.06 over the 118 rows (McNaught
  -0.13, rms 0.41; Harrington +1.07); without Harrington's flaring pass of 2026-10-19 00:45 (sat 100876: 4.3-4.7 at
  10-16 deg, 2.7-3.0 mag above the model) mean -0.01, rms 0.48, 4-fold cross-validated by pass 0.49, against a stated
  single-measurement accuracy of 0.4 (video) / 0.2 (visual). With the gen-2 preset (Beckmann 0.03) and the same
  dimensions: +1.92, rms 2.14 (the shipped model before: +1.68, 2.02). The Gaussian lobe sends nothing 30-70 deg off
  the mirror direction, where every observer stood; the arrays (edge-on to the limb, their backs dark) add nothing;
  what was left was the film's 0.3% diffuse floor and one painted bus side.
  - **One parameter.** Coordinate search on the rms over the same rows: GGX alpha alone 0.100; alpha + film diffuse
    (0.0996, 0.0025); alpha + bus-paint albedo (0.099, 0.051); alpha + array-back transmission (0.0985, 0): every
    second term returns to its default. A GGX core of 0.03 with a haze lobe fits as well (fraction 0.28 at alpha
    0.20, rms 0.489) and no better. Beckmann at any alpha <= 0.2, or a Beckmann haze, changes nothing (no tail).
    Alternatives that close the mean with a worse rms: array-back diffuse transmission 0.0044 alone (0.63), film
    diffuse 0.06 (0.71), the arrays as 8 strips with 6 deg of tilt scatter (sd 1.19: on / off with the Sun's
    depression). Gimbal limit 18.4 (the limb dip at 345 km) vs 22.5 deg: 0.1 mag. Arrays flat (limit 0): 3.3 mag
    too BRIGHT (their backs sunlit), so the measured satellites do keep the Sun off the array backs.
  - **What it misses: the shape.** By phase the rows read 6.04 (0-20 deg), 6.91 (60-80), 6.09 (120-140) at 1000 km;
    the model 6.62, 6.62, 6.52. Group residuals: +0.35 at phase < 40 (observer on the Sun's side), -0.36 at 40-100
    (high elevation), +0.73 Harrington (evening, 8-22 deg up, looking along the arrays). A `--run-benchmark` campaign
    over the shell (Sun -22..-8.9, every azimuth and heading) reads mean 6.756 vs 6.424 and a flat phase curve (rms
    0.48): the file lists `mean_m1000` and `phase_curve_rms` under `ungated_metrics`; the median (6.691 vs 6.435)
    stays gated. The replay is the calibration measure.
  - **An effective nadir face, V3 only.** On the V2 family the same lobe reads V2 Mini 6.40 (measured 7.87 in 2023,
    7.22 Jul-Dec 2024, 7.35 "current" in the V3 paper) and DTC 5.66 (6.47); the array-leak alternative 7.11 / 6.22;
    GGX 0.03 with nothing else 7.49 / 6.21 (and the V3 +1.45). The paper: V3 is 0.93 mag brighter than V2,
    "approximately the ratio of surface areas" (2.4; the nadir faces alone 1.56 = 0.48 mag), and SpaceX "is improving
    surface coatings for several components". So the V2 family keeps `dielectric_mirror_gen2`, and WHICH surface
    carries the V3's light is not settled by 118 rows: the film lobe is the description that fits them best.
  - **Starmind** (`make_starmind_mitigated.py` `NADIR_FILM` = `dielectric_mirror_v3`; `ladder2.py`, 5000 sightings a
    shell and step, 2036, Sun <= -6, el >= 20, SSO 575 / 725 / 985 km then 30 deg 559 / 702 / 962 km). Median V, share
    brighter than the IAU limit (7.05 / 7.30 / 7.63 / 7.02 / 7.26 / 7.61):

    | variant | median V | over the limit | in darkness |
    |---|---|---|---|
    | as filed | 3.42 3.88 4.61 3.34 3.33 3.69 | 100% | 100% |
    | mitigated (shipped: V3 film, floor, pitch 4) | 5.80 6.17 6.64 6.19 6.25 6.71 | 82 82 81 77 82 80% | 78-89% |
    | ... with the gen-2 film (shipped until 2026-12-11) | 8.54 8.63 8.66 8.88 9.00 9.42 | 26 29 32 21 21 13% | 1-4% |
    | ... gen-2 film + array backs leaking 0.44% (the other attribution) | 4.05 4.46 5.04 4.73 5.13 5.82 | 97-99% | 99-100% |
    | shipped + `osr_radiator` radiators | 5.85 6.36 6.94 6.27 6.32 6.77 | 70 68 66 72 77 77% | 78-89% |
    | shipped, SSO floor 30 / 45 deg | 5.89 6.23 6.69 / 6.02 6.28 6.70 | 80-81% / 80% | 85-89% |
    | shipped, pitch 8 / 12 / 20 deg | 6.3-7.0 / 6.9-7.4 / 7.7-8.1 | 66-72 / 54-63 / 32-45% | 71-85 / 55-69 / 19-40% |
    | shipped, pitch 30 deg (>= the limb dip) | 8.83 8.86 8.93 8.65 8.99 9.33 | 26 27 28 28 28 26% | 4-10% |
    | pitch 30 + OSR radiators | 10.94 10.46 10.10 9.69 9.83 9.83 | 17 16 15 24 25 22% | 4-10% |

    The nadir film is the dominant surface in 66-86% of the shipped variant's sightings over the limit; the floors
    and the radiators therefore move little. The film is sunlit only while the Sun is further below the satellite's
    horizontal than the bus pitch, so a pitch of the limb dip (23.2-30.0 deg at 559-985 km) shades it: what is left
    is the cell face, the black bus ends (30 deg shells) and the radiators, i.e. the old best case. Mean apparent V
    above 30 deg (the Mallama test): shipped 5.14-6.32, pitch 30: 8.65-9.77.
    In the app (Rubin, 2036 roster, deployment era off, Satellite Light Statistics night sweeps, V <= 6 above 10 deg,
    other constellations subtracted), mean Starminds as filed -> mitigated: Jun 20-21 darkness 8,650 -> 4,510 (103
    with the gen-2 film), twilight 50,244 -> 22,700 (14,920); Mar 20-21 4,191 -> 1,998 (2), 29,210 -> 8,222 (4,147);
    Rubin trails per 30-s exposure in June darkness 17.0 -> 9.7 (0.5). Brighter than mag 0 at el >= 0 on the June
    night: 18 Starmind-hours in darkness, peak -0.2 (529 before the bus pitch, 0 with the gen-2 film).
    Model-free check, the paper's area scaling: the V3's 0.0545 m2/sr at 1000 km over 274 m2, applied to the AI1's
    952 m2 of film, array and radiator, is mag 5.1 at 1000 km: 3.9 overhead at 575 km, 5.0 at 985.
  - The Kessler world hash covers a type's mesh area: the V3's new dimensions moved it (860a1d0f -> 439c6f9a) and
    the shipped prebake was rebaked in the same change (kessler.md, "Cache and the shipped prebake").
  Scripts and run outputs: `benchmark_runs/starmind_v3cal_20261211/` (gitignored): `fitlib.py` / `fit5.py` (the fit and
  its cross-validation), `explore*.py` (alternatives, V2-family cross-checks), `ladder2.py`, `app_*.satcmd`.
- **Provenance** (`sources` block in a model file, milestone M4): entries `{subject | subjects[],
  status: sourced|derived|estimate|calibrated, value, source}` — `SatModel::sources`, checked by
  `unexplainedModelParts()`. Every group, component and model-local material must be covered;
  `SatModelTool` prints the counts, every non-sourced entry, and any UNEXPLAINED part. A benchmark
  reference model is only accepted with zero unexplained parts. `calibrated` (M8) = fitted to a
  benchmark; its `source` names the benchmark, the metric and which checks stay held out.
- **Phase-curve benchmark + calibration (milestone M8, 2026-09-23).** Distribution reports now carry
  `phase_curve` (model vs observed mean m1000 per 10° phase bin) and the gated `phase_curve_rms`
  (bins with ≥ 10 observations, weighted by count, tolerance 0.3 mag) — the per-pass data's shape,
  not just its mean. `SatModelTool --set [<model>/]<material>.<field>=<value>` overrides a material
  after loading (echoed into the report), and `tools/benchmarks/scan_overrides.py` runs the
  VisorSat, V1.0 and differential benchmarks per override set and tabulates them. Findings, in
  order: (1) the earthshine bug above; (2) with it fixed, GGX beats Beckmann for the polished base
  (Beckmann made 70-110° 0.3-0.5 mag too faint, even though the base's α came from the
  Beckmann↔Phong equivalence); (3) two fitted values — `solar_cell` diffuse albedo 0.06 → 0.02
  (low-phase bins, where the array face dominates) and the VisorSat visor's size at Cole's fixed 23°
  cutoff (inset 0.55 m, gap 0.233 m; curve RMS 0.42 → 0.13). Results (5000 samples, seed 1):
  VisorSat phase-matched mean 7.220 vs 7.218, curve RMS 0.13, mean 6.97 vs 7.22; V1.0 (HELD OUT —
  its antennas are an untouched estimate) 5.926 vs 5.93; differential 1.04 vs 1.29. Remaining: the
  110-120° bin is 0.37 too bright (25 obs); model scatter 0.72 vs 0.85 observed (fixed attitude).
  **Superseded 2026-10-22 (MMT replay refit, scratchpad `starlink_refit`; KNOWN_RESIDUALS.md):** the M8 fit was made under
  SatBench's assumed Sun −18..−6° window; at MMT's real geometry both models read ~1 mag too bright against 94 MMT tracks
  (`SatModelTool --pass`). Refit jointly on 42 tracks (39 held out): `bus_metal` Beckmann α 0.08 (F0 0.9, diffuse 0.11),
  `antenna_white` 0.31, `visor_black` 0.019, visor inset 0.39 m, Minnaert k 0.65 on those diffuse terms (Mallama 2020a's
  own regression: 0.578 ± 0.084). Held-out MMT medians −0.02 (V1.0) / +0.21 (VisorSat), Sun-altitude trend −0.29 →
  −0.07 (V1.0) / −0.36 → −0.22 (VisorSat) mag per 10°. At the measured windows VisorSat 7.428 (+0.21), V1.0 5.904,
  differential 1.52; VisorSat's curve RMS 0.35 is `ungated_metrics` (the table's bin means carry bright-attitude passes).
  The flare-facet population (115 polished facets) was tested and not shipped.
- **Validation report (2026-10-29, wiki `accuracy/validation.md`, `tools/benchmarks/accuracy_report/`).** The evidence
  in figures: `mmt_replay.py` re-runs the 94 MMT tracks with the CURRENT models (inputs from the refit study's scratch:
  `rows.pkl`, `fitset.pkl`, the pass specs; reproduces the logged medians exactly) and finds flares (1-s medians > 0.4
  mag over a sigma-clipped quadratic baseline): 24 in 22 tracks, 0.4-2.0 mag, the model's excess there 0.00-0.02 mag —
  the models make no Starlink flares (they need ~1e-5..1e-4 m² x F of near-perfect mirror; no published geometry).
  `figures.py` draws the page's figures from it, the gate's reports, an Iridium `--dump-json`, the BlueWalker 3
  replay and a harness parity run, printing every number the page quotes. Re-run both after a model change that moves
  a benchmark.
- **Selection panel (buildSelectedSatPanel) + the icon atlas (2026-09-24 UI pass).** The floating
  panel that tracks the selected satellite carries its name, its type and the magnitude readout, then
  one row of **icon-only** action buttons, all drawn by the single helper `buildSelActionButton`
  (which is also what the out-of-view chip uses): **Info** (pixel--info.png — a serif italic "i")
  opens the info window, **Go to** (pixel--eye.png) starts follow mode, **Trace pass**
  (pixel--trace.png) plots the pass, and **Track** (pixel--track.png, a sight reticle) locks the
  CAMERA onto it and re-aims every frame as it crosses the sky. Track is aim-only and moves nothing
  else: `updateTrack()` aims through `aimCameraAzEl` (so `obsFacing` stays the authority, and every
  look input — mouse deltas, the cinematic drift, the gamepad stick — is zeroed for the frame rather
  than left to fight it), while the observer stays where it is (WASD still walks) and the wheel's
  `fovYDeg` zoom is untouched, so the player can pull back and watch. The reticule answers the lock by
  tightening its corner brackets (radius 7 instead of 10) and adding four cardinal bars
  (`SelReticuleTick`: length 7, width 2, gap 3). Released by `select none`, `select planet`, any
  explicit aim (`camera az=`/`el=`, the harness's `camera look`/`camera track`, a scripted camera key)
  and by `startFollow`; `observer lat=`/`lon=` never releases it (the aim re-solves from the new spot).
  Unlike Info / Go to, Track needs no geometry model — any selected satellite can be tracked.
  **Each button's tooltip is its NAME, never a sentence** — the
  same rule the info window's title-bar Select / Go to icons follow — and the `on` state is the accent
  colour (the eye lights while following, the "i" while the info window is showing that satellite,
  the reticle while tracking).
  `kSelIconBtnMin` = 24 px targets, the info window's title-bar icon size; a planet selection gets no
  button row, and the Info / Go to buttons need the type to have a geometry model. Only the satellite
  ACTIONS are icon-only — the info window's CAMERA / RENDER / OBSERVER / CHECK rows are still text
  buttons. The orbit
  rows the panel used to list — altitude, inclination, RAAN, period, the flare-mitigation power readout —
  moved to the info window, as `viewerOrbitLine` under the image; the range/phase line moved to that
  window's OBSERVER box. **The GPU-parity Δmag line is gone from the UI entirely** (it was a
  development instrument in a panel the player reads): `updateSelectedPhotometry` still computes the
  check at the dispatch's own inputs and still logs a mismatch (throttled to 120 frames), it just has
  no readout line — so `selPhotLine` is one line now (`kSelPhotLines` = 1). Icons are packed into one
  atlas by `UIRenderer::loadIcons` in the order listed in `buildUI`'s lazy-load block
  (`assets/icons/ui/*.png`, index constants at the top of `SatelliteSimUI.cpp`); add a path there and
  bump the count when adding an icon.
- **Magnitude trace + CSV (milestone M9, 2026-09-23).** "Trace pass" in the selected-satellite panel
  (or its out-of-view corner chip — both are the icon-only `buildTraceButton`, pixel--trace.png, whose
  tooltip is just "Trace pass", since
  2026-09-24; see *Selection panel*
  above) runs the
  CPU evaluator over the selection's current pass — or its next one, within two orbits — at
  `kTraceSamples` = 400 points (`computeSelectedTrace()`), and
  plots it in its own window: apparent magnitude after extinction, above-atmosphere magnitude,
  phase angle on a second axis, whole-magnitude / phase / sim-clock tick labels (floating Clay text
  placed from the plot's last laid-out size), a moving "now" marker, and two rows of stat tiles (2026-10-03,
  `uiStatTile`): PASS — peak magnitude, its time, the pass length, max elevation (`tracePeakMag` etc., set by
  `computeSelectedTrace`) — and NOW — the clock, magnitude, elevation and phase evaluated per frame with the
  trace's own inputs (so the magnitude sits on the curve). The legend and both axis titles share one line; the
  toolbar is Retrace / Live / Export CSV (kit buttons; Retrace's tooltip carries one retrace's cost) and the
  export result. A status line (amber) says why there is no pass, or that the observer moved with Live off.
  **The window opens default 520x460 (min 340 tall) in the bottom-left, just above the time controls, so it
  coexists with the 3D view window in the top-right corner**; the title names the satellite as the selection
  panel does ("<constellation> #<n>"). **Live** (default on) retraces at up to `kTraceLiveHz` = 10 while the
  window is open, only when `traceStale()` says the result would change (observer moved, selection
  changed, pass over, extinction/tilt/occlusion changed). Tick
  labels are thinned to what fits the plot's pixel size (grid lines stay at every whole magnitude).
  When a satellite can't be traced (legacy type, ground-site aim, no pass
  within two orbits) the window says why instead of plotting. The plot is `UIPlot`, a Clay custom
  element that `UIRenderer::pushPlot()` draws as thickness-wide axis-aligned quads (no line
  pipeline). "Export CSV" writes `<user data>/traces/trace_<model>_<sat>_<sim time>.csv`, format
  `sat-light-sim-trace/1` (`SatTrace.h/.cpp`, shared with the tool): a header carrying every input
  (model id + file hash, lobe budget — `SatelliteType::lobeBudget`, roster-size dependent — occlusion,
  the orbit elements as `orbitElemsOf()` bakes them, observer, flare tilt, extinction k) and rows in
  the design page's export convention. `SatModelTool --replay-trace <csv> [--models-dir D]`
  re-evaluates every row and compares the written fields as strings (the M9 gate); `--selftest`
  runs a write/read/replay round trip per model. Occlusion in a trace is exact (no flux floor).
  **The selection panel's and corner chip's mouse-capture rects come from their real laid-out bounds**
  (`captureLaidOut()`, `Clay_GetElementData`), not size estimates: a click on the Trace button outside
  the estimate fell through to satellite picking, which deselected before the button ran — which is
  why low, faint satellites (shown as the wider out-of-view chip) could not be traced at first.
  **`APP_GIT_COMMIT` is stamped at CMake configure time** — reconfigure before a hand-off build, or
  traces and settings titles carry an old commit.
  - **A ground-site mirror's turn is refined (2026-12-11, issue_20261211_182627).** A Reflect mirror turning
    between targets (or to / from its stow) sweeps its reflected Sun across the ground; an observer it crosses
    sees a flash of a fraction of a second (the reported one: Cestas -> Francisco Pizarro, over Cantabria,
    mag -13.99, 0.58 s brighter than -5, 0.27 s brighter than -13; the Sun's 0.53 deg image, ~11 km across at
    1226 km, moving ~0.9 deg/s). The 400-row grid (one row per ~1.8 s) stepped over it: PASS peak 2.44, the row
    0.39 s before the flash 2.47, while NOW (per frame) said -13.99. `refineSatTraceTurns()` (SatTrace.cpp)
    walks every lock window of the pass, scans its turn (`slewS` from `satGroundSiteIdeal`, which now also
    returns the window's start, turn length, previous target and start aim; `satGroundSiteIdealInWindow` re-aims
    inside a window without the two target searches) at 0.25 deg of reflected ray per step, golden-sections
    each close approach of the ray to the observer and, within 4 deg, adds 39 rows about it (offsets 0-4 deg
    of ray, dense across the Sun's image). Rows are then sorted by time and the plot's x is by time. Cost: the
    Reflect retrace 3.6-4.0 -> 4.5-5.9 ms; any other type adds nothing (its CSV is byte-identical). The CSV's
    `# ground_target:` lines carry the target's demand weight as an optional 5th number (format still
    `sat-light-sim-trace/1`; without it the weight is 1, as before). `SatModelTool --sweep-trace <csv>
    [--sweep-step 0.01] [--sweep-above -5]` re-evaluates a trace every step over its span and FAILs when the
    trace's peak is > 0.3 mag fainter than the sweep's. Not refined: a narrow lobe crossed by the ordinary
    orbital motion (Starmind's nadir film, alpha 0.03, whose flare lasts seconds, so the grid mostly catches it).
    The Lobe explorer's Pass trail (15-s points of the observer's body-frame direction) cannot show such a flash:
    each point is in its own moment's body frame, and the turn is a jump of the frame between two points.
- **Bulk export (milestone M10, 2026-09-23).** Settings → Photometry → "BULK EXPORT": source (the
  selected satellite or a whole constellation), window (next 24 h / 7 days from the sim time),
  cadence (10/30/60 s). A worker thread (`startBulkExport()`, over snapshots of the type's lobes /
  occlusion and every source satellite's `orbitElemsOf()`) runs `runBulkExport()` (SatBench.cpp):
  every instant at the cadence with the Sun in SatBench's twilight window and the satellite ≥ 20°
  and fully sunlit — time-uniform sampling of visible satellites, which is what SatBench's random
  draws sample — evaluated by `benchEvalSample()`, **the same function SatBench's own draws now use**.
  Written to `<user data>/exports/samples_<source>_<sim time>.csv` by `writeBenchSamplesCsv()`, format
  `sat-light-sim-samples/1` — the one schema: every `--run-benchmark` distribution run also writes its
  samples there (`<report>.samples.csv`, header carrying the run's statistics).
  `SatModelTool --summarize-samples <csv>` reads either and, for a SatBench file, checks it
  reproduces the run's n/mean/median/sd (the M10 gate). `pass` numbers consecutive runs of visible
  instants per satellite; `satellite` is the roster index (-1 for SatBench's random draws).
  `photometryUnsupportedReason()` is the shared "why not" (legacy type; ground-site aim with no
  targets loaded).
- **Accuracy gate (milestone M11, 2026-09-23).** `cmake --build <dir> [--config Release] --target
  accuracy-gate` builds SatModelTool and runs `cmake/AccuracyGate.cmake` — **the only list** of
  checks: every `data/satellite_models/*.json` through `--selftest 400`, every `data/benchmarks/*.json`
  through `--benchmark` (transcription) and `--run-benchmark --samples 5000 --seed 1` (the logged
  configuration). Any non-zero exit fails the target. CI's Linux job runs it (`linux-accuracy-gate`
  build preset) between Build and Package, so a PR to main that moves a benchmark out of tolerance
  fails. ~40 s (23 models, 9 benchmarks, 2026-09-24). Verified identical on MSVC (Windows) and GCC 13 (Linux): the sampling is bit-for-bit
  deterministic and every reported metric matches to the printed precision. Adding a benchmark file
  or a model adds it to the gate automatically. **Accepted inaccuracies** (narrow margins, residual
  phase bins, fitted/estimated values, approximation errors) are logged in
  `data/benchmarks/KNOWN_RESIDUALS.md` — update it when a change moves one. The gate is deliberately
  NOT tightened to chase VisorSat (this is not a model optimizer); M11 runs in CI only on PRs/pushes to
  main, which are reserved for major releases.
- **Mesh renderer + model viewer (Phase 4b, 2026-09-23 — `.plans/SAT_RENDERER_PHASE4.md`).**
  `SatMeshRenderer` (`SatMeshRenderer.h/.cpp`) owns every model's render mesh in one vertex/index
  buffer, plus their materials and occluders. `buildSatRenderMesh()` (`SatMesh.h/.cpp`) is a
  separate tessellation from the photometric one: finer, smooth normals on revolved/sphere
  primitives, UVs in metres, and the same rest pose and body frame, so `evalGroupPoses()` poses it
  and `buildSatOcclusion()`'s occluders line up. `SatelliteType::model` keeps the loaded `SatModel`
  for it. Shaders: `sat_mesh.vert/.frag`, `sat_mesh_bg.*`, `include/sat_mesh_common.glsl`
  (descriptor mirror of `GpuMeshFrame`/`GpuMeshInstance`/`GpuSatMeshMaterial`/`GpuSatMeshOccluder`),
  and `include/earth_env.glsl`.
  - **Units: "π × radiance per unit solar irradiance"**, terrain's convention (a sunlit white
    Lambertian face = albedo × cos). The BRDF is the photometry's GGX/Beckmann · Schlick · Smith
    with the Sun's disc term (`sunA2`) and a material's haze (`specCosMat`), so a render's pixel sum reproduces the
    lobe model.
  - **Lighting:** the sun × litFactor, shadowed per pixel by the model's own primitives (the
    photometry's rule: a primitive never shadows its own surface); earthshine diffuse from the whole
    lit cap (`SatEarthLight`, per instance on the CPU) — or, with an environment probe, the probe's
    SH irradiance; moonlight at `moonGain` (terrain's scale).
  - **Environment probes = the full renderer's reflections and ambient (2026-09-24,
    `SatEnvProbes.h/.cpp`).** `sat_sky.frag` compiled with `-DSKY_ENV` (`sat_sky_env.frag.spv`)
    renders the sky from a SATELLITE's position (`pc.obsECEFDir` = its direction, w = its altitude):
    everything screen-space is cut (half-res cloud / depth / mesh targets, the sky-glow bins, ocean
    glints, beam ground spots), the flat cloud layers draw at full weight, the aurora gets a 16-step
    march of its own (`envAurora`), the sun disc and lens flare are left out, the Milky Way and
    zodiacal bases are turned from the main observer's ENU frame (`CloudParams::envMainObsDir`), and
    the output is pre-exposure HDR. **The post-tonemap terms (Milky Way, zodiacal light, stars) follow
    the VIEWER's rules (2026-09-25):** they are divided back by the exposure of the view that shows the
    result and gated by that view's sun glare — the main view's (`skyExposure()`, `skyGlareEased`) for
    scene probes, the model viewer's (`viewerExposureNow`, `viewerGlareEased`) for slot 0 and its
    background — carried in `pc.sunDirENU.w` = floor(exposure·100) + glare (the env fragment rebuilds
    sin(elevation) from `.z`; `envSkyPC(..., viewExposure, glareVis)`), and the Milky Way's
    sun-proximity dimming now applies in them too. They used the probe position's exposure and no
    glare, so a mirror showed the full Milky Way beside a Sun that had dimmed it everywhere else.
    **Stars** (2026-09-25): SKY_ENV draws the catalogue itself (`envStars`) — the main view's stars
    are point sprites no probe or mirror ever saw. `createStarEnvBuffer` bins it on a 6×32² ECI cube
    grid (skyDescSet binding 24; each star listed in every cell its widest PSF reaches, so a lookup
    reads one cell); each star is the point model's display flux (`point_style.glsl`, the header is
    rewritten by `uploadPointStyle`) as a Gaussian of the main view's sigma in THIS render's pixels,
    carrying its on-screen energy — sharp in the viewer and in mirrors, averaged away in a probe texel.
    A probe is
    six faces of that around one position (`faceCamToWorld`, checked against Vulkan's cube-face
    rule at init), a box mip chain, and an order-2 SH irradiance (`env_probe_sh.comp`, 1024
    Fibonacci directions, read from the 16² level). Face size per slot: the viewer's slot 0 is 512²
    (0.18°/texel, re-rendered ONE FACE PER FRAME, all six only for a new satellite — two a frame while
    it is > 20 km from where the cube was made; at 5 min/s "all six past 20 km" meant every frame),
    the scene's one shared slot 128² (256² until 2026-12-08: 128² read as pixelated in mirrors, which now take
    the sharp reflection pass instead). `sat_mesh.frag` takes the texel size and
    last useful mip from the bound cube (`textureSize`/`textureQueryLevels`), reflects the probe (a
    mip whose texel spans ~2α) and
    takes its SH as diffuse light; the photometric earthshine still feeds the bloom normalisation.
    Each probe is its own cube image and descriptor set (pipeline set 1, bound per draw — no
    cube-array feature). Slot 0 is the model viewer's; scene instances share slots 1-7. **A probe
    belongs to the satellite it was made for and follows it** (`EnvProbeSlot::owner`, 2026-09-25): the
    owner keeps it however far it drifts; another instance shares the nearest probe within max(20 km, 2%
    of altitude) (and adopts one nobody claimed this frame — instances come largest first), else takes
    the least recently used slot. `kEnvRendersPerFrame` (1) re-renders per frame, new probes first, then
    the most drifted (> max(2 km, 0.2% alt), two faces at a time), then any older than 3 s. Until its own
    probe exists an instance BORROWS the nearest rendered one within 1000 km
    (`nearestRenderedProbe`); only with none does it fall back to `earth_env.glsl` + the photometric
    earthshine. Probes used to be keyed by position alone: at 5 min/s a satellite outran the reuse
    radius every frame, took a fresh slot, and every instance but the one rendered that frame dropped
    to the differently lit fallback — the ambient light of every mesh flickered. Off under Potato, the
    mesh knockout, or Settings → Photometry "Full-renderer reflections" (`envReflections`,
    `photometry.full_renderer_reflections`). In the browser a probe waits until its two shaders are compiled
    (`SatEnvProbes::compiled`), and runs in Planetarium too while that stands in for a full mode (`webHold.active`).
    **From near the ground (2026-10-20, the Info 3D view of a rocket on its pad / at 1 km at night was a flat
    yellow-beige):** SKY_ENV draws no procedural city, so its ground took the 5-km night map's light at full strength
    (the main view's pattern averages 0.12 of it close up); it now takes the pattern's close-up MEAN by its own pixel
    footprint (`envPixAngle` = |dFdy(dir)|: `skyLodScreenH` is the main view's). From orbit the footprint is past the
    ramp: unchanged. And the data in the MAIN observer's frame is off in SKY_ENV (`tdExactNear`: the exact DEM texel,
    the coast patches, the launch pads' grading): it described another place from another viewpoint.
  - **Sharp mirror reflections (2026-09-25, `sharpReflections`, Photometry "Sharp mirror reflections",
    `photometry.sharp_mirror_reflections`).** A probe texel is 0.35° (0.18° in the viewer): a Reflect
    mirror filling the screen magnified each over dozens of pixels. For the mirror-smooth pixels
    (sharp share = 1 − smoothstep(0.004, 0.02, α): the `mirror` preset fully, an OSR radiator ~3/4) of
    up to `kMaxSharpReflInstances` (4) instances — those whose type `hasSharp`, largest rectangle on
    screen first — `sat_mesh.frag`'s scene variant writes a reflection G-buffer instead of a probe
    lookup (a 3rd scene attachment, RGBA32UI: octahedral direction, weight = Fresnel × tint × share ×
    fade, slot + 1; flag `GpuMeshInstance::earthShC.y`). `SatMeshRenderer::recordReflections` then
    draws `sat_sky.frag -DSKY_ENV -DSKY_REFL` (`sat_sky_refl.frag.spv`) once per instance inside its
    screen rectangle, from the instance's position (its slot + 1 in `pc.aspect`, which an env fragment
    never reads; skyDescSet binding 25 = the G-buffer), into an RGBA16F target, and
    `mesh_deferred_light.comp` adds that to the sample's light, rescaling the photometric share (a
    reflection is not in the model the bloom is normalised by). The bounce G-buffer is written by
    `mesh_refl_gbuf.comp.spv`; all three targets exist at full size only once a `hasSharp` model is drawn. Exact for a flat mirror at any zoom;
    costs a sky render of the mirror's area. The viewer still reflects its 512² probe (MSAA pass).
    **Tier 1 + Tier 2 atmosphere, clouds, stars, Reflect beams, and rocket plume reflections (2026-11-30):**
    sharp reflections are queued by `recordMeshScene()` (`pendingReflPcs` / `pendingReflRects` /
    `pendingCloudReflPcs`) and executed in `recordDeferredReflections()` right *after* `recordCloudsV2()` so
    both passes see the current frame's freshly baked Cloud v2 state, Sun/MS LUT, beam light volume
    (`cv2BvLightTex` / `cv2BvGround`), and `kDustBuf` rocket plumes. **Tier 1** enables `skyMsOn` inside
    `SKY_REFL` via offset-declared `CloudsV2Refl` (`beam` at offset 688, `amb.w` at offset 1760 in binding 31,
    `static_assert`ed) and `CV2FlashRefl` (`cv2SkyPsi` / `cv2GroundSky` / `cv2BvGround` at offset 27824752 /
    `cv2BvHdr` at offset 28349040 in binding 30), restoring ozone absorption (`atmOzoneTau`), multiple
    scattering (`cv2SkyPsiAt`), hemispherical twilight terrain sky ambient, and Reflect-Orbital beam ground
    spots (`bvGroundLightRefl` + `groundBeamsBuf` fallback, transforming `hitPt` into main observer ENU via
    `cloud.envMainObsDir.xyz` and `cloud.mwStar2.z = mainObsEyeH`) without touching `SKY_LITE`'s SPIR-V
    budget (205 KB / 225 KB). **Tier 2** (`shaders/cloud_refl.comp`, dedicated lean `cloudReflDescLayout`:
    2 storage images, 10 sampled images, 6 SSBOs, 2 UBOs) dispatches only over sharp-mirror screen rectangles
    (`reflGbuf.w == slotId`), tracing each bounced ray from the satellite's position in the main camera's
    ENU frame (`satRelObs` = `ecefToEnu * (satEcef - obsEcef)`) so `cv2Pos`, `cv2.anchor*`, storm towers,
    cyclones, `bvSites`/`bvLightTex`, and `kDustBuf` align 1:1 with the main view. Per 2×2 masked mirror quad
    (keeping silhouettes pixel-sharp at 4× speed):
    (1) **Clouds:** low-altitude craft (`satH < 80..220 km`) march 18 volumetric Cloud v2 steps (2-tap Sun
    light march on `sigma > 2e-4` + `cv2StvT`, `cv2SunLutTex` ozone sunlight, delta-Eddington MS,
    hemispherical sky ambient, ground bounce, night Moon/city upwelling, and Reflect-Orbital beam-lit clouds
    via `bvLightTex`); orbital satellites (`satH > 80..220 km`) and oblique limb paths (`totLen > 45..110 km`)
    transition smoothly to the noise-free analytic orbital multi-layer cloud field (`cv2FarColumn` + 6-layer
    mid/high with `tau`-weighted altitude `hU`, `horizS`-referenced sunset terminator incidence `muK` so high
    anvils glow orange past the sea-level terminator, and `bvLightTex` beam-lit clouds) — eliminating 2×2
    stratus step-skipping aliasing while dropping fullscreen mirror cost.
    (2026-12-01: Part B's light is `shaders/include/cv2_far_lit.glsl`, shared with the view's far layer, so a mirror's
    orbital clouds and the view's are the same image; the set gained binding 24, the droplets' Mie table. clouds.md
    "The far layer lit by the march's terms".)
    (2) **Reflect-Orbital volumetric beam shafts:** cloud-shadowed 16-step box march through `bvLightTex`
    plane 0 (`w.y` with bounced-ray `phaseR`/`phaseM` toward `dS`) plus closed-form 15.5–60 km upper-air
    columns from CPU-clustered `beamLights`.
    (3) **Rocket plumes, twilight jellyfish bells, flames, engine lights, wildfire smoke & Kessler dust:**
    cooperative workgroup bounced-ray cone culling over `kDustBuf` (360° view-independent, works even behind
    the main camera and on rays that miss Earth's cloud shell for 100–400 km space plumes), closed-form
    Gaussian integrals with nozzle cut planes, `plumeMieTex` ice optics (`plumeReffUm`/`plumeMiePhase`),
    self-shadowing, Earth/cloud shadows, engine point lights, and front/behind-cloud depth compositing.
    Results pack radiance (RGB half), transmittance (half), exact float32 mean cloud/plume distance (m), and
    `slotId` into `SatMeshRenderer::reflCloud` (`RGBA32UI`, `skyDescSet` binding 34). `SKY_REFL` unpacks
    binding 34 into `cloudA`/`cloudB` (exact `airFront` aerial perspective), skips legacy 2D `evalCloudLayer`
    (`li < 2`), draws adapted reflected stars (`envStars` via per-frame `uploadStarEnvHeader` with
    `satAdaptMag` + `starHdr1.x = pixAng`), world-locked procedural nighttime city lights, and the app's
    Milky Way look pipeline (`mwTex.a`, `mwZoomDetail`, `mwLook`, `cloud.exposureScale`, `cloud.mwStar2.y =
    satAdaptMag` threshold + contrast loss, widened `20°–60°` reflected-Sun glare suppression). Zero temporal
    history (zero ghosting on pitching mirrors); measured 15.08 ms total GPU on the Anchorage beaming mirror
    view (`issue_20261124_000411`) and 25.12 ms even when a mirror fills 85% of a 1920×1009 frame with 524
    active beams + live twilight rocket plume (`issue_20261130_213532` Shot 1, down from 34.5 ms), 0.00 ms
    when no sharp mirror is visible.
    A phone draws the reflections from its own sky's table instead, in short pieces (`sat_sky_phone.frag -DPHONE_REFL`, `phoneReflSmall`): `web/MOBILE.md` "A sharp mirror's picture".
  - **Fallback reflections:** the reflected ray goes into `earthEnv()`, the Potato sky's analytic
    atmosphere, textured ground and flat cloud deck, rewritten in ECEF from any origin and scaled by
    `kEnvToScene` into pre-exposure units. The sun disc is not in it; the GGX sun lobe is the glint.
  - **The satellite window + the popped-out 3D view** (split + sections, 2026-09-24). Always a REAL
    satellite where it is now: the selection panel's **Info** chip (it was "View model"; the window
    leads with the orbit, brightness and observer readouts, so it reads as an info pane) opens
    `infoChrome`; "VIEW" on a constellation row picks that constellation's satellite highest in the
    observer's sky (`pickViewerSatellite`), SELECTS it (`selectSatellite`) and opens BOTH windows
    (`openModelViewer(..., popOut = true)`), so the viewer never shows an unreferenced satellite and a
    station is one click to find.
    - **Info window** (`buildInfoWindow`, default 470 wide and tall down to the bottom-right HUD panel (up to
      1000), min 380x560, at the right edge): the title is
      the satellite's name as the selection panel gives it ("<constellation> #<n>"), amber while it is the
      selection, plus the **Select / Go to title-bar icons**
      (`buildViewTitleIcons`; both satellite windows carry them, each with its own hover pair, and
      `buildResizableWindow` skips the title drag when the click is on one — `viewTitleIconsHovered`).
      A **fixed 4:3 render band** sits at the top with the
      **view chips** floating over it (`buildViewChips`, anchored to the image element with
      `attachTo = ELEMENT_WITH_ID` so a resize cannot slide them off), a row of four **stat tiles**
      (MAGNITUDE as seen, ELEVATION, RANGE, PHASE; a phrase shortens to Dark / Below), then **ACTIONS**, never
      collapsed or scrolled (2026-10-19): Trace pass, Go to (Leave while following), Track (each selects the
      viewed satellite first), and **Explode** — ONE row of four equal (grow) buttons since 2026-10-20 (the user: "line
      up the explode button"; it sat alone on a second row; `uiDangerButton` gained `grow` and uiButton's padding)
      (`uiDangerButton`, `Pal::btnDanger*`; ONE click since 2026-10-19 — the
      user: no confirm click; the ASAT strike button is gone, see "Player breakups"). It calls `infoExplodeSelected(kind)` — THE
      call site of a player breakup from this window (today `kesslerBreakupFromUi`; its `kUiMsg` goes to the
      toast). Then the scrollable collapsible **sections** — the Clouds tab's form (`infoSection`, `+`/`-`
      headers, because the font atlas is ASCII-only), every body a label / value grid (`uiKV`), indexed by
      `InfoSect`: STATUS (`infoStatusValue`, formatted each frame: object, constellation, satellite type, status
      operational / dead / launch / debris; for a transient — a rocket, the ship's entry, a re-entry — its
      `transientLabel()`, altitude, speed, the time row from `transientTimeRow`: long durations as d/h/m, a visiting spacecraft by phase - "Since separation", "Docked / Berthed since <UTC> (n days)", "Since undocking / unberthing", "Since entry interface"; it read "Since separation 10086696 s" docked, 2026-10-21), BRIGHTNESS (`viewerPhotValue[6]` with
      `kViewerPhotLabels`), SKY POSITION (`viewerObsValue[4]`), ORBIT (`viewerOrbitValue[5]`; hidden for a
      transient) **open by default**; then MODEL (TECHNICAL) (`viewerSatValue[4]`: type, model id, size, mesh
      triangles and parts), 3D VIEW (camera / light / pose, spin, shadows, reflections, detail, glare, markers,
      Reset view) and PHOTOMETRY CHECK (`viewerCheckValue[3]` + Run check), collapsed. The first cut (2026-09-24 ..
      10-19) opened on SATELLITE (model id, triangles) and hid BRIGHTNESS, SKY POSITION and a BREAKUP section
      below the 3D view's settings: the user found Explode by chance ("how much is hiding in here?").
      `infoSectionOpen[]` is session state, like the Clouds sections'. **MISSION** (`kInfoMission`, the enum's last value
      but drawn right after STATUS, open; 2026-10-20) appears for anything with a launch timeline (see "Mission
      milestones" under *Launches*). The band does not scroll with the
      sections: it is re-drawn each frame from the same crop.
    - **The chips** (`buildViewChip`: the icon alone, tooltip = its name, on a translucent scrim so a
      white icon survives bright clouds) are the 3D VIEW's own controls, four of them: **Spin**
      (the free camera's idle rotation — a plain toggle now, so clicking it while lit stops it and
      "nothing lit" simply means the free camera; taking Observer clears the free camera so Spin reads
      off while it is active), **Observer** (the view from the ground observer's direction, which is
      what makes a ground flare's specular show on the model), **Studio** (LIGHTING, deliberately its
      own group: spin + live light is a legitimate combination) and **Maximize/Restore**. Select and Go
      to are NOT chips: they act on the subject rather than the view, so they live in the title bars.
    - **Pop-out** (`buildViewPopoutWindow`, winId 3, default 900x640 left of the info window, resizable):
      the same render, one chip row, nothing else. **One offscreen target serves both** — sized to
      whichever view is larger (`updateViewerView`) — and each view samples a centred sub-rect of its own
      aspect via `UIImage::u0..v1`, so a 4:3 band and a wide pop-out both show the frame unstretched
      (`viewerUvMini` / `viewerUvPop`). The small view keeps running while popped out.
    - **`updateViewerView` is the shared prologue** (called from buildUI before either window): it sizes
      the target and the background probe, registers the image, handles drag-to-orbit / scroll-to-zoom
      for EITHER view (hit-tested on the two image elements' last-frame boxes and gated on the chips'
      hover flags, or a chip click would also grab the camera), reads the photometric check back and
      refreshes the readouts at 10 Hz — all from the CPU evaluator on the VIEWED satellite.
      `recordModelViewer` runs when either window is open (it used to need the viewer open), so the
      photometric check still works with only the info window up. Both windows register mouse-capture
      rects, and the auto-grow-to-fit-column hack is gone — the sections scroll instead.
    - **The observer is wherever the player is: the camera while following** (2026-10-28, issue 20261028_223234;
      `readoutObsEcef()` / `readoutObsEci(t)`). Go to MOVES the observer (followObsEcef, which updatePositions already
      took as the eye); only the last ground position is remembered (`followSavedObsDir` / `followSavedHeight`: Exit's
      and Return's flight home, settings.json). The selection panel's "Mag", the Info
      window's SKY POSITION / BRIGHTNESS, the "you" marker and Observer preset, `pickViewerSatellite` all use it (the panel takes the dispatch's own eye, `parityPending.obsECI`, so the evaluation
      and the GPU see one observer). Until then they used the parked ground position (a "ghost" observer): a
      satellite 34 m from the camera read "Mag: below your horizon". The trace already used the camera's Earth-fixed
      place (obsDir / obsEyeRadiusM). `showYouMarker` hides the marker when the camera is within four model radii
      (the line's clip degenerates with the camera as its endpoint). A ground-site mirror still shows a solid orange
      line to its site.
    - **Markers are drawn OVER the mesh (2026-09-25, `sat_mesh_marker.frag`, `viewerMarkerPipe`):** a
      fullscreen pass after the model, depth-tested, no depth write. Each line pixel takes the line's own
      depth there (z/w is affine in screen space), so the model hides the part behind it and the part in
      front shows; the dots take depth 0 (always visible, unless the Earth hides them). Segments are
      clipped to w ≥ 1e-3 and |x|,|y| ≤ 1.5w in clip space before the divide — the first cut clipped
      only at w = 1e-4, and a line passing near or behind the camera projected to millions of pixels
      and flickered as the camera orbited close. "You" / "Target" labels: `recordModelViewer` projects
      the dots (`viewerMarkerLabels`), `buildViewerMarkerLabels` floats UI text beside them through the
      view's crop.
    - **Glare on the viewer's glints (2026-09-26, `viewerGlare`, RENDER "Glare", default on).** The main
      view's glare, drawn on the glints that make the flare the ground observer sees
      (`SatMeshRenderer::recordViewerGlare`, right after `recordViewer`): a half-res sun-only render from
      the viewer camera (`sat_mesh.frag` **mode 3** = the check's shading, writing the SPECULAR sunlight
      as L·d²), `viewer_glare_find.comp` (per texel effectFlare = L·d²·Ω/π × `viewerFlarePerI`, then
      glare_find.comp's 5×5 maxima), and `glare_mesh.vert/.frag` additive onto the resolved image.
      `viewerFlarePerI` (`updateViewerObserverInfo`) = K_FLUX·brightnessScale/r²·10^(−0.4·ext), the
      observer's, so at the Observer preset the glints carry their share of the ground flare, and the
      threshold is the main view's (glare from about mag 0.3). Live light + a tracked satellite only.
      Only reflections glare: the first cut gated on L > 2 (the most a diffuse face reaches), and a
      Sun-facing rough-glass array (L ≈ 1) never glared. Its glints carry the viewer camera's own range
      (`ViewerGlare::rangeM` = `viewerDist`), so they take the full proximity glare size (2026-09-26,
      above) — the viewer resolves a model from metres away. Harness: `viewer aim=observer|sun glare=`,
      `glints_last_frame`; `tools/harness/scripts/viewer_glare.satcmd`.
    - **Exposure = the sky's rule at the satellite** (`skyExposure()`'s curve on the Sun's elevation in
      its local sky, 2026-09-25): it was the day value whenever the satellite was lit, but a lit
      satellite over twilight is under the NIGHT exposure in the main view — the viewer read ~5x darker,
      as if it had no earthshine.
    Position, velocity and attitude come from
    `satOrbitStateAt` + `evalGroupPoses` in ECEF. With Live light its background is the SKY_ENV
    renderer at the viewer's own camera (`SatEnvProbes::recordViewerBg`, an HDR target
    `sat_mesh_bg.frag` samples and tonemaps) and its reflections come from probe slot 0; Studio light
    keeps `earth_env`. Markers: the observer (cyan dot + a dashed line from the satellite) and, for a
    ground-site mirror, its current site (orange). Camera presets: Free / From you (on the line to
    the observer: the side it shows you) / Toward you (behind it, 12° above the line, your marker
    beneath it). It follows the selection only when the selection CHANGES (`viewerLastSelected`).
  - **Diffuse transmission (Phase 4f)**, `SatMaterial::transmission` / `transmission_color`
    (presets `solar_cell_flex`, `solar_array_flex_back`: ISS-style arrays on a Kapton blanket).
    Light on the far side of a face leaves this side diffusely: `T/π·diffArea·(−n·s)₊(n·o)₊`. That
    term is in every lobe evaluator (CPU `lobeIntensity`, GPU `lobeIntensity`,
    `GpuSatLobe::transmission`, the brute-force references) and in `sat_mesh.frag`, for the sun and
    earthshine. The renderer tints it amber and, with the cell pattern, sends it only through the
    gaps between cells (`Surface::transM`, mean 1). A translucent lobe's occluder mask takes
    same-group occluders on BOTH sides (it is lit from behind). The first cut used the front-only
    mask, which was the ISS's largest occlusion error: its iROSAs shade the light the legacy
    blankets pass through (self-test p95 0.26 → 0.17).
  - **Render-only parts and open lattices (2026-09-24).** A component with `"render_only": true` is
    drawn and nothing else: no facets, lobes, occluder or `sources` entry — greebles cost only render
    triangles. `loadSatModel` moves them after every photometric component, so occluder i is still
    component i. **Their light seeds no bloom and no glare (2026-10-06):** the component buffer's w carries
    +100 for a render-only part (`instCompRenderOnly`, sat_mesh_common.glsl) and `sat_mesh.frag` writes it
    a photometric share of 0. The bloom/glare seed is normalised by the MODEL's intensity, which has no
    greebles in it, so a sunlit aluminium fitting on a Starmind satellite (model intensity toward the
    camera ~0, its arrays seen from behind) seeded white bloom discs ~250 px wide (user snapshot,
    profile_log 2026-10-06 index 2). A material's `"coverage"` (0..1, the `truss` preset: 0.3, pitch `"truss_pitch"`)
    makes an open lattice: facets count coverage × area, a closed primitive adds its inner faces at
    coverage·(1 − coverage), and the part never shadows (`satComponentOccludes`; its occluder is
    kept with `SatOccluder::blocks = false`, kind 0xFF in the renderer). `sat_mesh.frag` cuts the
    members out (`latticeCover`: bay grid + alternating diagonals, member width solved on the CPU for
    the same area fraction), kept per pixel against a threshold, so sub-pixel members at a distance
    become the right fraction of pixels with the far side's inner faces behind them. In the main view with the sky
    TAA on the threshold is interleaved gradient noise stepped by the golden ratio each frame (`frame.marker0` =
    phase, TAA on; the scene frame's marker0 is otherwise unused), so the TAA averages a sub-pixel truss to its mean
    coverage (2026-10-20: with a fixed per-pixel hash a catch tower from ~1 km and a booster's grid fins were a fixed
    speckle that swam as the view moved); the viewer (MSAA) and TAA off keep the fixed hash. Quad UVs now
    start at a face corner, so bays and cell modules start at an edge.
  - **Procedural surface detail** (`SatMaterial::pattern`, JSON `"pattern"`: none / solar_cells / mli
    / panel_seams / truss / hex_tiles; -1 = from the preset — `solar_cell` → cells, `mli_foil` → crinkle).
    `hex_tiles` (2026-10-19, Starship's heat shield): 0.31-m hexagons, 6-mm off-white felt gaps (x6 albedo), each tile
    ±25% in shade with 1.5% paler grey replacement tiles (1.6x, grey 0.5: darker than the felt so their gap
    outline shows; at 2.5x in the felt's grey they read as missing tiles, issue 20261027_184725), ~0.6° of normal jitter; fades to the plain material below ~3 px a
    tile. Visual only and
    **photometrically neutral**: each pattern scales albedo by a factor with area mean 1, leaves the
    specular alone, and is an exact box filter (`lineCover`/`gridCover`) so it keeps
    its mean at any distance. Each pattern has structure you can see with the whole model in frame:
    0.4 m array modules with gaps and a 0.25° tilt per module; MLI quilting seams and 12 cm crinkle.
    The first cut drew only cm-scale detail that faded out below a pixel, so it was invisible at
    normal framing. The viewer's "Detail" button toggles it.
  - **Photometric check** ("Check" in the viewer): a sun-only, single-sampled R32F render from the
    current direction at 60 model radii (`sat_mesh.frag` check mode writes L·d²), read back next frame
    and integrated as Σ L·d²·Ω/π, which is radiant intensity per unit irradiance. It is compared with
    `evalSatLobesPosed()` for the same pose, sun and direction, both as magnitude at 1000 km. With
    shadows on, the two differ by the occlusion sampling error (KNOWN_RESIDUALS); off, the difference
    is render tessellation plus smooth normals versus baked lobes. **Never give a `UIImage` element its own `backgroundColor`:** Clay emits CUSTOM
    before the element's own RECTANGLE, so the background covers the image. That was the first
    cut's all-black viewer. Put the backing colour on a parent.
    `recordModelViewer()` (end of `recordCompute`) places the model at its constellation's altitude
    above the observer and renders it offscreen: MSAA 4x, resolved into a swapchain-format image.
    That image is shown through **`UIImage`**, a Clay custom element (`UIRenderer::registerImage` /
    `updateImage`; each image gets its own descriptor set, drawn as a mode-2 quad). Lighting is
    Studio (sun at 35°) or Live (the sim's sun, including Earth's shadow); pose is Sunlit or Rest.
- **Lobe explorer (2026-12-01, `SatLobeMap.h/.cpp` + `SatelliteSimLobeExplorer.cpp`, `.plans/LOBE_EXPLORER_PLAN.md`
  phase 1).** A window (winId 14, `lexChrome`; Info window ACTIONS "Lobes", harness `lobex`) for the selected model
  satellite: its brightness map beside its lobe list. It follows the selection.
  - **The map is in the satellite's root body frame** (group 0's posed frame): the bus's faces stay put while the Sun,
    the Earth and the observer move over it. Equirectangular, 360 x 180 cells, row 0 at the top; latitude toward
    body -Z (zenith for a nadir-pointing bus), longitude 0 = +X in the centre, +Y to the right. It depends on the
    Sun's body direction, the posed lobe normals, the lobe weights (unfolding, build date, area scale), the Earth's
    shadow and the earthshine light, never on the observer, so it is recomputed only when one of those moves (Sun or
    a normal > 0.05 deg, litFactor > 1e-3, earthshine E > 0.5%) on a worker thread (`std::async`, rows split over up
    to 8 threads), at most 10 times a second.
  - **One copy of the geometry:** `satPhotGeometry()` (SatPhotometry) is the first half of `evalSatPhotometry()`
    (orbit, viewing geometry, Earth shadow, earthshine light, posed groups, unfold, build date), split out for the
    map; `evalSatPhotometry` calls it. Each lobe is evaluated with `satLobeIntensitySun` x litFactor and
    `satLobeEarthIntensity`, as `evalSatLobesPosed` / `evalSatLobesEarthPosed`, so the map at the observer's
    direction equals the selection panel's magnitude (`lobex` reports `parity.diff`, ~1e-15 mag).
  - **Part occlusion (window-local "Occlusion", first value = the global setting):** the readouts at You and the
    pointer use `satLobeVisibility` itself (exactly as `evalSatPhotometry`: the Sun needs both rays, earthshine the
    observer ray); the grid uses `satPoseOcclusion` / `satLobeVisibilityPosed` (SatModel), the same samples, masks,
    pivots and ray tests posed once per map with each sample's Sun ray tested once (`lobex` checks it against
    `satLobeVisibility` lobe by lobe: `occ.posed_vs_exact_max` = 0). Visibility is computed on a grid whose cell
    (1-30 deg) keeps the ray tests near 2.5e8 and interpolated onto the 1-degree light grid: 1 deg for the box, a
    Starlink (30-47 ms a map), 9 deg for the ISS at 256 lobes (308 ms). "Shadowing" colours what it removes (0-2
    mag). Measured 2026-12-01: the V2 Mini seen from below goes from mag 6.57 to 9.22 with occlusion, the black
    bus face under the mirror film (lobe [+Z] black_paint) supplying 91% of the light without it.
  - **Colour:** by lobe (each cell's lobe shares x a palette colour, value = log brightness on the magnitude scale,
    a dark line where the brightest lobe changes; a hovered or pinned lobe shows its own light alone) or magnitude
    (heat scale). The scale is fixed (-4 to 12 at 1000 km) or fitted to the brightest cell (Auto range).
  - **Overlays** (UITextBlock quads over the image): 30-degree grid and body axes, the Sun, each lit lobe's mirror
    direction (shown when its peak is >= 1e-3 of the map's brightest cell), the observer ("You"), the Earth's disc
    (the directions toward the Earth, angular radius asin(R/r) about nadir) stippled where the ground under it is in
    darkness (Sun below -6 deg there, `satLobeMapGroundDark`), and the pass ("Pass": the observer's body-frame
    direction every 15 s over +-8 min while above their horizon, each point in that moment's own frame).
  - **The 3D view is the viewer's render** (the Info window's 5:3 crop, `viewerImageMini`): the explorer keeps the
    viewer alive and pointed at its satellite (`openModelViewer(..., openWindow = false)`: it does not open the Info
    window), starts it from the observer's side, and a map click turns its free camera to look from that direction.
    "Lobe colours" (`frame.tint`, GpuMeshFrame 704 B): sat_mesh.frag gives each pixel of the viewed satellite
    (instance 0) the lobe of its component whose rest-pose normal is nearest its own (`vRestNormal`, binding 11
    `MeshLobeTint`: per component a header, then (normal, lobe) entries from `satLobeInfo`'s re-bake), shaded by
    the view angle; a pinned / hovered lobe stays coloured and the rest go grey. Per pixel rather than
    `gl_PrimitiveID`, which needs the geometryShader feature (MoltenVK lacks it). The Info window's view shows the
    tint too while it is on.
  - **Lobe list:** `satLobeLabels()` (SatLobeMap) names each lobe: the majority material by area, the two largest
    components, " (haze)" on a hazy material's second lobe, then which way it faces now ([+X] or its map lon, lat). It
    re-bakes the model once per type, because a type whose bake came from the bake cache has its lobes but not their
    triangles (the bake is deterministic, so the lobes match; a count mismatch leaves the names out). Each row also
    has area, albedo, F0, roughness and the lobe's share at the observer (or at the map pointer).
  - `demo_box_wings` (`tools/make_demo_models.py`, the `demo` roster set's "Demo: boxes with wings") is its teaching
    case: a 3 x 2 x 1 m box (six face lobes) with two Sun-tracking wings on one hinge (cells and backs: two lobes).
- **Meshes in the main view (Phase 4c/4d) + follow mode (4e).** Any model satellite whose mesh
  spans 1.5-3 px or more on screen is drawn by `SatMeshRenderer`'s **scene pass**, with no selection
  needed. It is recorded in `recordMeshScene()` just before `scene_depth.comp`.
  - **Deferred 4x MSAA pipeline (2026-12-08, issue_20261208_185855 "Aliasing on models").** The scene's meshes are
    not part of the sky pass's image. They are drawn, lit and resolved at the swapchain's resolution at every preset
    and render scale, and never pass through the sky TAA (the report: Starmind at 740 km under a 0.80 orbit render
    scale, panels and trusses shimmering; the TAA reprojects a static world and has no history for a model that
    moves against it). Four steps, all in `SatMeshRenderer`:
    - **G-buffer** (`recordScene`, `sat_mesh.frag -DMESH_GBUF_PASS` = `sat_mesh_gbuf.frag.spv`, packing in
      `include/mesh_gbuf.glsl`): 4x MSAA, three RGBA8 + D32F reverse-Z (0 = no mesh; 64 B/px), drawn only inside the
      meshes' screen rectangle. One draw a mesh, no depth pre-pass: the pass does no lighting, so overdraw is cheap.
      An **open lattice is fractional sample coverage**: `keep * 4` of the four samples are kept (the mask rotated by
      a per-pixel hash) and the rest of the coverage rides in `g2`'s 5 spare bits as an opacity (solid / translucent
      materials reuse those same 5 bits for `transM`, removing the old 4th R8 attachment). The golden-ratio stepped
      threshold that the sky TAA averaged is not used in this pass.
    - **Lighting + resolve** (`recordLighting`, `mesh_deferred_light.comp`, BRDF in `include/sat_mesh_light.glsl`):
      runs after the clouds and the sharp reflections. It lights each distinct sample of a pixel, tonemaps PER SAMPLE
      with the sky's display transform (white balance, AgX / legacy curve, dark-sky toe lift: an edge resolved
      before the tonemap aliases at every bright panel), and writes three targets at the swap extent: display
      (RGBA16F, premultiplied), HDR (RGBA32F pre-exposure: the mesh bloom's and `glare_find.comp`'s source) and true
      distance (R32F, 0 = none: never a half-float). It also repeats the Sun's veiling glare and lens flare
      (`include/lens_flare.glsl`) for the pixels a mesh covers.
      A phone's variant (`-DMESH_WINDOW` -> `MESH_QUAD`) has a `main()` of its own: 2 x 2 pixels a thread, each distinct surface
      once, in bands (web/MOBILE.md, "The models' light"). The desktop's variants compile to the same SPIR-V as without it:
      keep it so (compare the .spv after an edit), and change a lighting rule in `shade()`, which both share.
    - **Composite** (`mesh_composite.frag`, main pass, ONE / ONE_MINUS_SRC_ALPHA) over the upscaled background. With
      Sky TAA on, `taa_depth_restore.frag` restores solid terrain/ocean/Moon depth first (`mode 0`), then
      `mesh_composite.frag` runs (so half-res opaque-cloud depth never hard-clips a mesh — clouds veil smoothly via
      `volT`/`volA`), then `skyTaaRestoreCloudPipeline` restores opaque-cloud depth (`mode 1`, `LESS`) for stars and
      points behind clouds (`sky_taa.comp` flags opaque-cloud-only pixels via `outDepth.g`'s sign bit, 0 extra VRAM).
    - **Sharp reflections**: `mesh_refl_gbuf.comp.spv` (the lighting shader with `-DMESH_REFL_GBUF`: the same sample
      decode and reflection rule) writes the bounced rays; the result is added in the lighting pass. On Low/Medium
      (`renderScaleNow < 0.75`), mirror targets (`sceneReflG`, `reflCloud`, `reflRad`) run at half-res (`reflDiv = 2`,
      1/4 VRAM, ~2.9x faster `sharp_refl`: 7.77 -> 2.71 ms on Low) with slot-aware 2x2 bilinear filtering in
      `mesh_deferred_light.comp`.
    - **Planetarium (`SKY_LITE`) fast reflections**: `DeferredParams::misc.y = 1` skips per-pixel reflection occluder
      ray loops and uses lightweight analytic `fastEarthEnv()` instead of the 16-step `earthEnv()` fallback (ISS
      close-up `mesh_scene` 2.89 -> 0.99 ms, total GPU 5.52 -> 3.59 ms).
    `scene_depth.comp` holds no mesh (the sky marches behind one as if it were not there); `sat_sky.frag` reads the
    mesh distance only at the Sun's place on screen (a hull in front of the Sun's disc).
    INVARIANT: the Sun's veil (glare lobes + corona) and its lens flare (glow, rays, ghosts) are scaled by the SHARE
    of the Sun's drawn disc seen past the surfaces in front, computed by one function in both passes and in EVERY sky
    variant: `sunDiscSeen` in `sat_sky.frag` and in `mesh_deferred_light.comp`, over the same 16 taps
    (`include/sun_disc_taps.glsl`, a sunflower spiral over the disc: equal areas, so an edge sliding across the disc
    changes the share in 1/16 steps). A tap is hidden by a mesh when ANY of its pixel's four samples is covered (the
    sky reads the distance target != 0; the mesh pass `meshAtPx`, the four G-buffer samples) or by the scene depth's
    surface (the veil: only one nearer than the sea-level sphere, off-screen taps skipped; the flare: any surface,
    taps clamped to the screen, as its centre test did). The cloud in front stays the veil's 5 taps / the flare's
    centre. Issue_20261208_232321: (1) the sky TAA's pure-sky tiles (`-DSKY_ONLY`) compiled the flare's mesh test
    out, so with the Sun behind a Starmind panel those tiles drew the flare's glow and rays while the limb's tiles and
    the mesh pass did not: a black rectangle on the 32-px tile grid (sky (80,70,58) against (4,6,23) inside it); (2)
    the flare was then gated by ONE centre tap, so a disc grazing a panel's edge switched the whole-screen glow on and
    off. With the share, a half-covered disc draws ~80% of the glow (the reporter's trail, frames 55-63: 10.9-12.4 of
    a 13.9 full level, steps <= 8% a frame, against 5.4 <-> 14.6 before), and across the panel's edge the mesh and
    the sky beside it differ by <= 3 levels. Cost (RTX 3070 Ti, 1920x1009, the reporter's view, interleaved x3): the
    sky bucket 1.58 -> 1.60 ms; SKY_LITE +3,520 B (212,312 -> 215,832). The flare's 16 taps run on every pixel (the
    flare is drawn on all of them), the veil's within 34 deg of the Sun; the addresses are the same for every pixel.
    Measuring a crossing: `path play` of a report's trail moves a FREE observer, whose `obsDir` is a float vec3: at
    970 km it lands in ~0.4 m steps, so a model 132 m away jumps 16-32 px between frames and the share with it. Ride
    with `follow sat= offset=` (double) for a smooth crossing.
    - **The air in front of a mesh comes from the sky's own aerial-perspective volume** (`airFront`, `sky_ap.glsl`,
      deferred set 1 binding 19; `setDeferredAp` hands over this frame's `skyAp` / `frox`), read exactly as
      `sat_sky.frag` reads it in front of terrain. INVARIANT: it is not a share of the background's in-scatter. The
      first version scaled the background by (1 - T) / (1 - T_whole); the near air is lit by the full Sun and the
      horizon's is not, so that read 2-3x low and a pad 1.5-12 km away was 20-40 levels too dark. Mesh pixel mean
      colour against the pre-rework build (Starship on its pad, day): 1.5 km (107,124,153) vs (105,122,152), 4 km
      (111,130,159) vs the same, 12 km (140,156,182) vs (139,155,181); the share estimate gave (93,107,128),
      (92,107,125), (118,129,142). Where the volume does not run (SKY_LITE, the camera above 1000 km, the knockout)
      the analytic columns' share is the fallback.
    - **The cloud / plume in front of a mesh comes from the cloud march's opacity profile** (`cloudFrontShare`,
      `cv2Profile[]`, set 1 binding 18; `lensB.zw` = the cloud grid, 0 = no profile). The cloud targets hold the
      whole column; the share nearer than the mesh is read from the profile's first contact / half opacity / last
      contact depths, bilinear over the four cloud texels. A texel with no profile (exhaust, smoke, the fog layer:
      the profile is the cloud's own) uses the light-weighted distance +-15% as a stand-in, cloud_march.comp's own
      convention: fog thinner than that spread, and a texel mixing plume and cloud, are approximate.
    - **The bloom / glint source is attenuated** (FINDINGS #4): the HDR target is multiplied by the cloud
      transmittance in front and zeroed behind terrain (scene depth nearer than the mesh), so a model behind a cloud
      or a ridge no longer blooms through it. The air's extinction is not applied (bloom scale and glare norm are
      normalised on the sprite's light).
    - **Procedural line patterns** (cell gaps, seams, truss members) are filtered with a tent two footprints wide:
      under MSAA a one-pixel box left sub-pixel lines stepping from row to row as they moved.
    - **Mirror targets are allocated on demand** (`ensureSceneTarget(..., wantReflDiv)`, `reflDivisor()`): the bounce
      G-buffer, cloud and radiance targets (40 B/px at 1x, 10 B/px at half-res on Low/Medium) are 1x1 until a
      `hasSharp` model is drawn, then stay (resizing between half-res and full-res on preset changes).
    Memory at the swap extent: G-buffer 4x(12 + 4) = 64 B/px, display 8, HDR 16, distance 4 (total 92 B/px; shadow
    maps prefer D16_UNORM = 8 MB vs 16 MB for 4x 1024^2). Measured (RTX 3070 Ti, 1920x1009, the user's settings, GPU
    frame ms before -> after): Starmind at 740 km 16.3 -> 15.6, ISS at 70 m 17.3 -> 14.2 (Planetarium 5.5 -> 3.6),
    Reflect mirror 27.0 -> 22.2 (Low 18.9 -> 14.0), Starship launch 18.6 -> 17.5 (Low 7.4); the `mesh_scene` bucket
    0.25-1.75 ms. Sky TAA pipeline 255 registers before and after. Buckets: `env_probes`, `mesh_scene`, `sharp_refl`
    (perf.md).
  - **Choice (4d):** `sat_orbit.comp` writes each model satellite's on-screen diameter into the
    pre-photometry record (`GpuSatVisible::meshPx`, from `GpuSatType::meshRadius` and
    `GpuSatTypeHeader::meshPixelAngle`; the latter is 0 when meshes are off). `sat_flare.comp`
    lists every one past the CPU's nomination size (`GpuMeshKeepList::nominatePx`) into
    `GpuSatListHeader::meshCand[kMaxMeshCandidates = 1024]` (satellite, meshPx, final effectFlare,
    sprite size). The CPU sorts last frame's list by size and draws the largest
    `kMaxMeshInstances` (256): one frame of lag in *which* satellites, none in *where*. **The fade-in
    size adapts (`meshFadePx`, 2026-09-25):** eased toward the size of the 80%-of-the-cap'th largest (up
    in ~0.15 s, down in ~1 s) but never below the cap'th, so no more than the cap ever fade in and none
    is cut off part-way through its fade; the nomination size is 0.8× it, and it rises by 30% while the
    atomic counter says the list overflowed. Until then the first 64 appended were drawn — in
    atomic-append (random) order: in the AI ring ~250 satellites are mesh-sized at once, so which got a
    mesh changed every frame and neighbours flickered 50/50 between mesh and sprite. **The listing comes
    before the point's visibility cull** (`belowVis` in `sat_flare.comp`): a model past `nominatePx` is
    listed whatever its point flux, and only its sprite record stays invisible. Before 2026-12-09 the cull
    returned first, so a backlit Starmind 110 m from a followed cluster mate (dark side to the eye, the Sun
    behind it) left the draw list on every frame its flux dipped under `visThresh`: at 10x near sunset from
    orbit, 30-40% of frames, and its silhouette stopped hiding the Sun (wave 20261208 c04; the followed
    satellite itself is CPU-listed and was never affected). The instances are
    evaluated in parallel (`parallelFor`, SatelliteSim.cpp: `evalSatPhotometry` + `evalGroupPoses` per
    instance, a few µs each).
  - **Fades are decided on the CPU, this frame, in double** (mesh fades in over meshFadePx-2× it, 1.5-3
    px by default; the sprite fades out over meshFadePx-6.7× it, so the magnitude flare stays with the
    satellite while it resolves).
    The CPU hands the sprite weights to `sat_flare.comp` through `MeshKeepBuf` (descSet binding 12,
    `GpuMeshKeepList`). The first cut let the GPU fade a sprite the frame it nominated it, while the
    mesh came a frame later: a visible "flare, nothing, flare" gap. A kept sprite is drawn at 98% of
    its range so its own mesh doesn't depth-hide it.
  - **Picking:** meshed satellites are hit on their model's bounding circle (`meshDrawn`), ahead of
    sprites, since they have no sprite left to click.
  - **Followed satellite:** always drawn by the CPU, even in Earth's shadow where the GPU never lists
    it.
  - **Reverse-Z:** the scene projection is infinite reverse-Z (depth = 2 cm / distance, GREATER,
    clear 0), so meshes from 1 cm to 1000 km keep precision.
  - **Energy-matched bloom:** each instance's `bloomScale` is the bloom seed its sprite would have
    put down (flare_source: b(effectFlare) × 0.3926·s² over its point disc) per unit of rendered
    flux (Σ L·Ω·r²/π = I), times the share the sprite has given up (`spriteGone`), so sprite
    bloom plus mesh bloom stays constant. `mesh_bloom.frag` sums L·bloomScale per flare texel, reading the instance
    from the colour target's alpha (slot + 1). A flare keeps its full glow across the hand-off, and
    on a large model the glow sits on the glint. The first cut (1 texel per block over 2× white) was
    far too weak.
  - **Model glare (2026-11-12, issue 20261112_195153, `photometry.model_glare` 1.0, slider slot 620):** the
    energy-matched seed is a sprite's few texels of glow, so spread over a model hundreds of pixels wide it vanished
    (a Reflect mirror holding the Sun, mag -28.7 at 2 km, drew as a white quad on black). `mesh_bloom.frag` now
    seeds each texel with max(that, the sprite's own log response b = clamp(log2(x / 2) / 2, 0, 4) on the pixel's
    DISPLAYED value x = luminance × `skyExposure()`, averaged over the texel): a model glows like a sprite of its
    own size and surface brightness. The satellite adaptation (up to 8 mag, raised by that same mirror) dims the
    sprite's seed but not the mesh's pixels, which is why the old path gave ~0. A pixel at or under 2× white (dark,
    shadowed or Earth-shadowed models) adds nothing (A/B diff 0). The shot: halo to 1% of white 3 px -> 73 px (18%
    of the mirror's diagonal). Model glare 0 = the old image exactly; GPU A/B at the shot within noise (9.09 / 8.98
    / 9.23 ms, A / B / A). The mirror's STARBURST is the sprite's (the dominant-lobe glare keep, glare.vert), sized
    by "Glare size" x the proximity gain: under the reporter's `glare_near_range_km` 1.0 (default 21.86) it is ~85 px
    and sits inside the 240 px white mirror; at the default it reaches well past it. A first try that widened the
    mesh-glint-list glare by the glint's measured extent (glare_find.comp) changed nothing here, because this glare
    is not in that list; it was reverted.
  - **Targets:** see "Deferred 4x MSAA pipeline" above (display RGBA16F, HDR RGBA32F, R32F true distance,
    swap extent, GENERAL layout, cleared inside the meshes' rectangle).
  - **Lights behind a model (issue_20261221_000356, `include/mesh_hide.glsl` `behindMesh`).** The shared scene depth has no
    meshes, so a draw that tests its points against it alone shows them through every hull. Satellites and stars go by the
    main pass's depth attachment, which has the meshes' depth (`recordComposite`). What does not reads the R32F distance
    itself, binding 13 of the point list's set (`descSet`, written by `writeMeshSceneDescriptors`): the ground lights
    (record field -1: city lights, fires, a pad's or ship's lamps, at 0.95 of their distance, or a tower would hide the lamps
    mounted on it) in `sat_point.frag`, `flare_source.frag`, `glare.vert` and `glare_cluster.comp`,
    and every image in water (`water_points.frag`, at the water's distance). Only a positive distance hides, half the pixel or
    more: the pixels that write a mesh's depth, so the edge is the satellites' and nothing beside the hull goes dark. No flag
    says whether there is a model: the image is 1x1 zero until the first one, and `recordLighting` clears the last one's
    place. A satellite's own bloom and glare are not tested (its model stands before its centre), so another model does not hide them.
    `drawRoadCars` has no depth test and is drawn before `recordComposite` on every path.
  - **The Sun's shadow maps (2026-12-08, `photometry.mesh_shadow_maps`, Settings -> Photometry "Model shadow maps",
    default on; `SatMeshRenderer::recordShadowMaps`, `mesh_shadow.vert/.frag`, `shadowMapSun` in
    mesh_deferred_light.comp).** Up to `kMaxShadowHeroes` (4) hero instances a frame take the Sun's direct light
    through a directional shadow map instead of the analytic rays: one layer each of a 1024^2 D16_UNORM (fallback
    D32F) array (deferred
    set 1 binding 16, a comparison sampler; `MeshDeferred::shadowVP[4]` / `shadowInfo[4]`;
    `GpuMeshInstance::trans[3].w` = layer + 1, 0 = none). Heroes are chosen in `recordMeshScene`: the followed and
    the selected craft always, then the largest on screen, at least 24 px across (`kMeshShadowMinPx`), last frame's
    heroes scoring 25% higher. The frustum is a tight orthographic box round the hero's bounding sphere looking down
    the Sun's direction, its texel grid ANCHORED TO THE HERO'S BODY (centred on the sphere, turned with the body's
    axes), so the shadow does not swim as the camera or the craft moves; close in, the layer covers only the part in
    view (the width over a power of two, on the same grid), and a hero small on screen uses fewer texels (128-1024).
    Every component is drawn, render-only parts and open lattices (by their mean cover through a 3x3 ordered
    threshold) included, and so is a neighbour whose sphere reaches into the hero's column (at most 16 instances a
    layer): a rocket and its tower, a docked Dragon and the station shadow each other, which the analytic rays
    (each model's own occluder primitives) never did. A model wholly inside a hero's column samples that hero's
    layer instead of taking one. The filter is a fixed 3x3 grid of bilinear taps one texel apart: it averages the
    period-3 lattice threshold exactly, and there is no per-pixel rotation (the meshes have no temporal filter to
    hide it). The analytic rays remain for light through translucent parts, pixels outside their layer's window,
    instances without a layer, every ray that is not the Sun's, and with the setting off.
    Measured (RTX 3070 Ti, 1920x1009, off / on interleaved): `mesh_scene` ISS close-up 1.86 / 1.64 ms, the issue's
    Starmind view 0.53 / 0.59, Starship launch 0.25 / 0.30; GPU frame within noise. Under 16 small camera steps on
    the ISS the shadow-affected pixels change 0.87 (analytic) / 0.64 (maps) levels a frame. Known limits: with the
    whole station in one layer a texel is 11 cm, so an edge is 4-5 px wide at 70 m where the analytic one is sharp;
    a docked vehicle's shadows come at the station's texel; a box truss the light crosses twice shades by one face's
    cover, not 1 - (1 - c)^2. Harness: `state` -> `satellites.mesh_shadow_layers`, `mesh_shadow_draws`.
    The mesh vertex and index buffers are in DEVICE-LOCAL memory (same date): in host-visible memory one draw of the
    32k-triangle Starship stack cost ~0.5 ms whatever the shader (the pad's `mesh_scene` 0.8 -> 0.2 ms).
  - **Shadow-ray acceleration (2026-10-20, `SatMeshRenderer::writeShadowAccel`, sat_mesh.frag `shadowBlocked`):** the
    per-pixel shadow rays (sun, transmission, reflection) looped over EVERY occluder of the model, composing each
    one's group rotation, pivot and stow state from the instance on the way (`rayBlocked`): the ISS filling a
    1920x1009 view cost 59-69 ms of mesh pass (user issue 20261019_225545 shot 3: 85 ms GPU at 12 m). Now, once per
    instance per frame, the CPU poses the blocking occluders in world space (centre + bounding sphere, axes, half
    extents; lattices and stowed parts left out) and bins their shadows on a 16x16 grid on the plane across the
    Sun: a sun ray tests only its cell's occluders (64-bit masks: `kAccelMaxOcc` = `kMaxOccluders`), and every ray
    rejects by sphere before the exact test. Same tests, same image (A/B max 3 levels = frame noise). Slots: 0
    viewer, 1 check, 2.. the 64 scene instances largest on screen (radius / distance); the rest, and knockout bit
    8388608 `mesh_shadow_accel_disabled`, keep the old loop. Mesh set binding 10 (`MeshShadowAccel`, uvec4s;
    layout at `writeShadowAccel`), `GpuMeshInstance::earthShC.w` = slot + 1. The reflection ray's facing test runs
    before its shadow test (half the old cost on its own). Measured (RTX 3070 Ti, 1920x1009, mesh bucket = the
    `scene_depth` timestamp): report pose 68.9 -> 1.1 ms, ISS 50 m 58.5 -> 0.9, 200 m 6.3 -> 0.4, 1 km 0.6 -> 0.3,
    Sun-side 60 m 63.9 -> 1.6, Tiangong 40 m 5.9 -> 0.3, Orbital Reef 60 m 3.9 -> 0.3; the info window's viewer on the
    ISS 27 -> 1.4. Render-only parts (greebles) never had occluders, so the cost no longer grows with the part
    count beyond the vertex work. `harness_runs/hp/` (`before`, `ab*`, `moving` .satcmd).
  - **Consumers** of the lighting pass's targets: `mesh_composite.frag` (display, main pass);
    `mesh_bloom.frag`, drawn inside the flare-source pass (HDR: over-white radiance x the sky's exposure seeds
    the bloom) and `glare_find.comp` (HDR); `sat_sky.frag` (distance, bindings 22/23 through `imageLoad`, only
    at the Sun's place on screen: the pass is one below the 16 sampled-image floor). `scene_depth.comp` does
    not read them: clouds and beams do not stop at a mesh, the lighting pass sorts the mesh against them.
  - **Hand-off:** `SatFlarePC::meshSatIdx/meshSpriteKeep` (the old pad3/pad4) fade that satellite
    out of every sprite-side effect (point, bloom, sky-glow bins, ocean glint) as the mesh fades in.
  - **Positions** are CPU double (`evalSatPhotometry` for litFactor/earthshine, `evalGroupPoses`),
    camera-relative. The camera rotation is ENU(obsDir) × `SkyCamera`, the same basis the sky uses.
    Not drawn under Potato (`sat_sky_minimal.frag` has no composite) or knockout bit 2097152.
  - **Meshes on Planetarium (2026-11-21, issue_20261121_160405: "3D models are a necessary include to this mode").**
    Since 2026-12-23 Planetarium draws them exactly as Low does, probes, sharp reflections, pads and all
    (render-pipeline.md "Planetarium is Low without the clouds"). What follows describes SKY_LITE, which a Custom
    preset with bit 524288 still draws.
    `kNoMeshBits` is the `sat_meshes` knockout and Potato (262144); Planetarium's SKY_LITE (524288) draws the scene
    pass like a full tier: the same candidates and fades, the sprite hand-off, shadow rays, local lights, bloom and
    glare seeds, the fold into the scene depth, picking, follow mode, and the resolved-point factor of sat_flare.comp
    (a model 1-3 px wide reads at its surface brightness; `GpuSatTypeHeader::meshPixelAngle` is no longer 0 there).
    `recordMeshScene` already recorded its pass on every tier (it clears the targets the frame reads), so the tier
    gains no pass or barrier. (Since 2026-12-08 the composite is the deferred pipeline's on every tier, and
    SKY_LITE's air in front of a mesh is the analytic columns' share; the rest of this paragraph describes the
    in-sky composite it replaced.) In `sat_sky_lite` the composite was the full shader's: `meshHit` makes the mesh the
    pixel's surface (the atmosphere march stops at it, discs and the ground hide behind it, `gl_FragDepth` carries
    it), its radiance is added through the air in front, and a nearer mesh wins over the plume / dust composite;
    the mesh texel is the fragment's own (`ivec2(gl_FragCoord.xy)`: SKY_LITE only ever draws at render scale 1).
    What Planetarium leaves out:
    - **environment probes and sharp reflections** (`kNoEnvBits` = `kNoMeshBits` | 524288, `envActive()`): each is a
      render of the FULL sky shader from the satellite (SKY_ENV / SKY_REFL), which the tier exists not to run. A
      model takes the Sun, the Moon, the local lights and the analytic Earth of `earth_env.glsl`: the lighting a
      full tier shows with "Environment reflections" off, or in the frames before a probe is made. A mirror shows
      no sky or Earth image, only its Sun glint;
    - **the launch pads' structures** (`launchMeshJobs`): SKY_LITE draws neither the pad's ground pattern nor the
      relief, so a tower at its pad's real height would hang over the flat day map (Jiuquan ~1 km up). Rockets,
      like their points and plumes before, fly from the real height;
    - **the Sun's veil over a backlit model** (sat_sky.frag `veilGate`, 2026-10-21) and the **lattice dither**
      (`marker0`: no sky TAA on the tier, so a sub-pixel truss is a fixed coverage threshold).
    SPIR-V: render-pipeline.md "Weak-Hardware Sky Tiers" (229,584 of 230,400 B: the composite is paid for by
    `MARCH_OUT`). Harness: `state` -> `satellites.meshes_drawn`.
    Cost (RTX 3070 Ti, 1600x900, uncapped, `qa/waves/20261121/evidence/c05/numbers.md`; `sat_meshes` knocked out
    against not, interleaved in one app): with no model on screen
    (shot 6's view from 1,024 km, 405k points) 4.32 against 4.40 ms of GPU frame over 6 pairs: nothing listed, nothing
    drawn, no cost (the composite's one `imageLoad` a pixel: the sky bucket 0.60 -> 0.61 ms against the build before
    it); following the ISS from 62 m (the station across the frame, 4 models drawn) 3.82 against 3.55 ms over 7 pairs,
    +0.28 ms: the scene pass's bucket 0.08 -> 0.91 ms, the sky's 1.08 -> 0.95 (the pixels the station covers stop their
    atmosphere march). For scale, Medium at that view: the scene pass's bucket 0.56 -> 1.37 ms and the sky's 2.98 ->
    4.67 ms with the models drawn (its probes and sharp reflections are sky renders). Not measured on an integrated
    GPU, where a station filling the frame (sat_mesh.frag's shadow rays on every covered pixel) is the case to check.
  - **Steady while the camera rides with a model** (issue_20261121_154126 "jitter on models, especially
    trusses"): the meshes are outside the sky TAA since 2026-12-08, so there is no per-pixel mesh marker in the
    sky's alpha (0.90625 is free) and no stepped lattice threshold in the scene; a truss is fixed sample
    coverage ("Deferred 4x MSAA pipeline"). `GpuMeshInstance::trans[2].w` (the instance moves more than 0.25 px
    a frame against the static world) is still written by `evalInstance`; only the forward shader reads it.
  - **A point close to the camera takes the CPU's vector** (2026-11-21, issue_20261121_160405): orbits.md,
    "Close-range positions". The followed satellite and the nearest 128 within 20 km are placed in double, so a point
    no longer jumps round its mesh (or, where no mesh is drawn: Potato, a type with no model, round the place it is).
  - **Follow mode:** "Follow" beside "Trace pass". `followObsEcef` (double) =
    satellite + `followOffset` in its along/cross/radial frame. `obsDir`/`obsHeightOffset` are
    derived from it (the sky shaders read `max(ground, obsHeightOffset)` as altitude, so it is set
    to the altitude above sea level), and `updatePositions()` uses `followRadiusM`. WASD/Q-E move
    the offset (speed ∝ distance); RMB look unlocks the aim lock. Settings persist the ground
    observer, not the orbit. The panel's **Track** is the aim-only sibling: it leaves `followObsEcef`
    alone (the observer keeps walking); starting or leaving Go to releases it, and during a ride it aims at a
    selection other than the ridden object (ui.md "The selection's keys").
    The frame's along-track axis is the inertial VELOCITY (`velEci`), not `SatOrbitState::velocity`, which for a
    rocket is its body axis and flips through the vertical at a flip or a turn to retrograde.
  - **Stay here** (2026-10-19, `stopFollowHere`; the follow HUD's "Stay here", key G = `KB_FOLLOW_STAY` "Leave Go To
    Here", harness `follow stay`): leaves Go to WITHOUT flying home: the observer becomes a free observer at the
    camera's place (direction, altitude above sea level, facing, elevation, FOV kept; Earth-fixed from then on, so
    with time paused the satellite stays put beside you, and it flies off when time runs). The parked ground
    observer is dropped; WASD / Q-E then work as for any observer at altitude. Settings save it like any observer:
    lat / lon only (the observer's height has never been persisted: a relaunch lands on the ground below). "Exit"
    still flies home. Measured: ISS followed and left paused, the ISS stays within 0.4 px of the screen centre (the
    float `obsDir`), the altitude within 2 m.
  - **Floor, Return, Go to -> Go to (2026-10-20, issues 20261019_223321 / _223437 / _223726):**
    - **The camera never goes underground** (`followFloorM`, end of `updateFollow`): floor = max(the CPU DEM at the
      camera, the GPU ground under last frame's eye `terrainFrameMapped[1]` eased 0.2 s as `followGpuFloorM`, only
      within 20 km of it, 0 = the sea) + 3 m. A camera under it is pushed out radially and, while riding, the offset is
      rewritten from the result (it slides on the ground). The report: a Starship stack at T+73 s with the offset
      -20 km along / -18 km radial, the camera 3.9 km under Louisiana.
    - **A flight in the object's frame** (`followFlightRel`, `followFlightRelA/B`, TNR): the direction slerps
      (opposite sides go over the radial axis) and the distance changes geometrically. Used by (a) `startFollow` from
      another follow (`fromFollow`): the start is the camera NOW (`followObsEcef - followLastP` + the old object at this
      frame's time, `followTargetEcef`; `followObsEcef` alone is an update behind: ~120 m at 1x, km in warp) and B is
      A's direction at the follow distance; it was the observer's line-of-sight flight, whose start distance along that
      line clamped at 1 m whenever the camera was on the far side, so the camera dove through the new satellite
      (train members 120 m apart). Falls back to the arc / line when the Earth is in the way (> 50 km). (b) **Return**.
    - **Return** (`followReturn`, HUD "Return", `KB_FOLLOW_RETURN` H "Go To: Return", harness `follow return`):
      following, fly to the default offset (-4r, 0, 1.5r); on the way home, turn back. Not following: follow the LAST
      object again (`followRemember` in startFollow / stopFollow / stopFollowHere: index + launch owner/member + pool
      generation, or the transient continued to now by `transientContinue`); a "Go to <name> again" chip
      (`FollowAgainBtn`) shows 30 s after leaving. `state` -> `observer.follow_last`, `observer.follow.camera_asl_m /
      dist_to_target_m / flight_rel`.
  - **Selecting by name, not by brightness (2026-10-20, issue 20261019_224758).** Picking in the sky is the GPU's
    visible list (above the horizon, effectFlare past the point style's limit: `sat_flare.comp` writes zero records
    for the rest, which no click can find) — that stays. Everything NAMED goes by index or key: `selectSatellite(idx)`
    never needed the list (roster, train members, retirees, pool pieces; the panel shows the off-screen chip), but
    rockets are transients listed only by the code that draws them (within 4000 km, or already selected), so Missions'
    rocket Select was greyed "Not drawn from here". Now `launchRocketTransient(key, t)` builds the stack / upper stage /
    ship from the launch model, `launchSelectRocketOf` uses it when the list lacks the rocket, and `selTransientUpdate`
    keeps a selected rocket the list misses (transientContinue places it) instead of dropping it after 2 s. Missions
    Ongoing rows: Select always, plus Go to on rockets, trains (nearest member) and retirees (`missionsOngoingAct`,
    harness `missions ongoing <row> [go=1]`).
  - **Follow ends gracefully** (`followCheckTarget` before `updateFollow`, `followTransientUpdate` after the frame's
    transient list): a followed object that ends hands over to what continues it, the camera easing across the jump
    (`followHandD`, ECEF, decays with a 0.6-s time constant) — a raising train member to its roster slot at
    arrival, a retiree / a roster satellite / a debris piece that re-enters to its fireball (kinds 3 / 5, while the
    follow rides a coasting copy for a few seconds until the list has it); a destroyed one, a reused debris slot
    (`followPoolGen`) or a fireball that burns out ends in place (`stopFollowHere` with a toast). `isFollowing(i)`
    is the one "is this followed" test (the selected transient and the followed one are one object in two slots).
  - **The camera holds its offset and aim through a mission (2026-10-21, user: "camera resets when mission objectives
    occur"; harness `follow log on|off`, docs/HARNESS.md).** (1) A transient's frame heading (rocket, ship, capsule,
    fireball) is LAST frame's carried to this point (parallel transport in the local horizontal), turned toward the
    inertial velocity's heading at <= max(1.5 deg per sim s, 20 deg per real s); a velocity that reverses (a
    booster's boostback, a stage slowing to its catch) keeps the side (`Tv = -Tv`); a jump in time (dt_sim > 3x the
    warp's step + 2 s) takes the velocity's heading again (`followBasisSimT`). Roster satellites and launch records
    keep the plain velocity frame. (2) `transientPosAt` (a handover's "from") carries the predecessor on from its last
    state at that state's own time when its model refuses the time (rocketPos past tStageGone, shipEntry past 480 s):
    returning its frame-old `pos` made the eased jump one frame of motion (1.28 km at 10x at the entry interface,
    190 m at the descent). (3) At a handover the view stays put in the object's frame and the camera glides across
    `followHandD`: the view used to be turned at once onto the new object (`followHandViewA/B`, now unused) and back
    as the jump eased out — 6.2 deg at Crew Dragon's separation from 68 m, 21.7 deg at the ship's entry.
    (4) **The default offset goes BEHIND the motion** (2026-10-21, `followDefaultSideOffset` / `followDefaultSideRelB`):
    the carried heading keeps its side through a reversal, so after a boostback "along" points against the ground
    motion and Return's / Go to's (-4r, 0, 1.5r) landed IN FRONT of the booster. The next updateFollow after the default
    is set flips its along sign so it sits behind the motion over the ground (> 30 m/s), else behind a rocket's engine
    end (its nose's horizontal part). An explicit offset (harness `follow offset=` / `toward=`, a cinematic key) clears
    the flag. Measured (Starship booster, T+171 -> T+231 at 10x): held offset +150 m along the motion (in front),
    Return -150 m, a fresh Go to -150 m. `state` -> `observer.follow.cam_along_motion_m` (< 0 = behind),
    `default_side_dot`.
  - **Reflections in the scene** come from ONE shared environment probe (2026-12-08; `SatEnvProbes` slot 1, 128^2,
    `renderScheduledEnvProbes`). It is anchored at the hero (the followed craft, else the first instance) and
    every instance within 1000 km of it reads it; the shader's eight-cube array aliases the other slots to it
    (`liveSlot`, `kLiveProbes` = 2: the viewer's 512^2 slot 0 and this one). All six faces render when it is new
    or sim time jumps more than max(30 min, 10 wall seconds of warp); otherwise a refresh of ONE face a frame
    starts when the anchor has drifted max(20 km, 2% of its altitude) or the observer's Sun elevation moved 1 deg,
    and the position counts as updated after the sixth face. It replaced seven 256^2 scene probes (two faces a
    frame each, -25 MB): image difference against them mean 0.02-0.11 levels (Starmind, ISS, mirror views), the
    `env_probes` bucket 0.00-0.01 ms. Rough surfaces step, not slide, as a face refreshes. A sharp mirror does not
    read the probe ("Sharp mirror reflections").
- A model that fails to load logs why and falls back to the type's legacy fields. Examples:
  `starlink_v2_mini.json`, `hubble.json`, `iss.json` (the first parity model: 50 components; station
  root, TRRJ radiators edge-on, SARJ alpha, one beta group with four mast pivots; 8 legacy Kapton
  wings of two blankets each plus the six iROSAs installed by 2023; 514 exact lobes; the integrated
  truss is the `truss` lattice at coverage 0.5, 2.3 m bays, so it no longer shadows as a solid box), `tiangong.json`
  (T of three modules; the labs' two-axis wings as alpha about the labs' axis + beta with two
  pivots), `starship_depot.json` (9 x 60 m body of revolution in the `stainless_steel` preset with a
  body-mounted solar band), `spacex_ai_sat.json` (Starmind AI1, rebuilt twice 2026-09-24 to the project
  owner's reading of the AI1 spec sheet: nadir-pointing, a flat 10 x 3 x 0.6 m "door" bus that stacks
  PEZ-style with its 3 x 0.6 m end toward the Sun, two 10 m-long white radiators standing up and hanging
  down from its flat faces (30 m top to bottom since 2026-11-30, edge-on to the Sun), and two 75 m-span wings of
  three strips (631 m2: 333 W/m2 for SpaceX's revised 210 kW; 70 m / 20 m / 582 m2 until 2026-11-30, the July 2026
  sheet), each on ONE truss to a gimbal at its root, tracking the Sun about the span axis (then the
  flare-mitigation tilt, toward zenith, about +Y); 10 lobes, flown by a million; trusses, gimbals,
  spars and terminals are render-only; 3000 kg, the filing's, in Kessler since 2026-11-30, was 2500). Its two
  **brightness-mitigated variants** (`spacex_ai_sat_mitigated_sso.json`, `_30.json`, GENERATED from it by
  `tools/make_starmind_mitigated.py` — rerun after editing the base; `--check`) are what
  `photometry.brightness_mitigation` flies (constellations.json `type_mitigated`; SatelliteSim::applyConstMitigation
  rebuilds the roster on a change): the bus black, the gen-2 dielectric film AS its nadir face (since 2026-12-07 the
  bus is built of single-sided panels: a film plane 1 cm over a painted box face left a face only part occlusion hid,
  which the Satellite Light Statistics pass does not run — its grazing glint was most of the "mitigated" count in
  full darkness), a dark array backsheet (10 lobes). Attitude (2026-12-07 benchmark, below): the arrays track the Sun
  with a FLOOR — the cell face never points less than 20 deg (SSO) / 45 deg (30 deg shells) above the satellite's
  horizon (gimbal `limit_deg` 70 / 45). Speculative: SpaceX has stated no mitigation), `reflect_orbital.json` (Reflect Orbital's published quad sail since 2026-11-04 — see "Reflect Orbital quad sail" below;
  until then a 55 m square membrane mirror; on `sun_reflect_ground_site`; its beams take
  the mirror's area and F0 from the lobes along the site-aimed axis — `bakeModelType` writes them into
  the legacy `crossSectionM2`/`mirrorFrac` the beam code reads, which a model type had left at 10 m²
  and 0, so no Reflect beam was drawn from the roster's move to the model until 2026-09-24),
  the Starlinks `starlink_v1_5` (gen-1 dielectric mirror film, a translucent 'lampshade' backsheet
  whose transmission is fitted to the Post-VisorSat phase function), `starlink_v2_mini` (rebuilt
  2026-09-24 to SpaceX's published mitigations: gen-2 film on the nadir face, black paint, opaque
  backsheet, arrays tracking the Sun but held within 90 - rho of zenith so their plane never dips
  below the Earth's limb), `starlink_v2_mini_dtc` (+ a 25 m2 nadir phased array) and `starlink_v3`,
  then `oneweb`, `amazon_leo`, `guowang`, seven commercial stations (`haven1`, `haven2`,
  `axiom_station`, `orbital_reef`, `ross`, `bharatiya_station`, `starlab` - low confidence, render-level
  sizes; since the 2026-10-20 art pass GENERATED by `tools/make_station_models.py`, see "Station models" below)
  and `debris_fragment` (tumbling) - the parity models; sources and estimates in each file,
  magnitudes in `KNOWN_RESIDUALS.md`. Presets added for them: `stainless_steel`,
  `dielectric_mirror_gen1/_gen2` (Beckmann: GGX's tail made the film forward-scatter grazing sunlight),
  `array_backsheet_dark` - and the M4 benchmark references `starlink_v1_0.json`
  (Mallama 2020a period: shark-fin, array edge-on to the Sun) and `starlink_visorsat.json`
  (Mallama 2021 period: array fixed 24 deg from vertical away from the Sun, radio-transparent
  visor sheet under the antennas) — both sourced from Cole 2021 (arXiv:2107.06026) and
  McDowell's size table; roster: the primary `data/constellations.json` (the working set). The visor's
  real shape is unpublished (derived from Cole's 23 deg full-shade constraint), and the visor only
  dims anything through occlusion — so the VisorSat differential needs Phase 3b.
- **Station models (art pass 2026-10-20, issue 20261019_225545, `tools/make_station_models.py`).** The seven
  future stations are written by the generator (edit it, never the JSON); it also appends render-only `gb_*`
  detail to the hand-made `iss.json` / `tiangong.json` (re-running replaces the old `gb_*` parts and their
  material source entry, so it is idempotent). Layouts from the operators' concept art and published figures
  (cited per model): Haven-1 (cone-nosed 10.1 m hull, aft wings on yokes, a docked Dragon), Haven-2 (a 7 m core
  standing nadir-zenith, four 16 m modules docked radially in a horizontal cross, a wing pair per module, four
  radiator fins on the core), Axiom (11 m modules with a curved body-mounted array over the zenith half: a
  profile `arc_material`, PPTM with ISS-style Kapton wings, edge-on radiators, the glass Earth Observatory), Orbital
  Reef (7 x 28 m core, two LIFE inflatables off its sides, an aft truss of four 10 x 13 m wings, forward
  radiators), ROS (the Dec 2025 plan: Nauka + UUM + NEM + ShM + base module + two target modules), BAS (BAS-01/02/05
  in line, 03/04 on BAS-05's side ports, all 3.8 m) and Starlab (8 m domed metal habitat, four wings in a 45-deg
  cross on the service module, each turning about its own long axis: two diagonal-axis groups). Rules it keeps:
  (1) **every wing turns about its OWN long axis** (`arrays_y` / `arrays_x` / diagonal groups, per-component
  pivots on the axis), and a render-only yoke / mast joins it to its module (the old models' wings floated);
  (2) **photometric hulls are split into one profile per meridian segment** (`Station.hull`): a whole domed
  profile's occluder is the frustum through its two END radii (a cone for a LIFE habitat) and the occlusion
  self-test failed (Orbital Reef p95 0.30 vs the 0.25 gate); (3) detail (ports, rings, dishes, windows, RCS
  pods, bands, arms, visiting Dragon / Soyuz / Shenzhou / Tianzhou) is render-only and kept to a few dozen parts.
  Render-mesh triangles before -> after: ISS 5304 -> 8296 (+48 parts: SAW masts and blanket boxes, PMA-2 + Dragon,
  Soyuz, Progress, Canadarm2, ELCs, AMS, Ku dish, cupola glass, bands), Tiangong 2920 -> 4864 (wing masts, Shenzhou,
  Tianzhou, arm, radiators), Haven-1 200 -> 1996, Haven-2 584 -> 4880, Axiom 968 -> 4080, Orbital Reef 584 ->
  5804, ROS 584 -> 5292, BAS 584 -> 2392, Starlab 392 -> 4216. m1000 in KNOWN_RESIDUALS.md.
  **Module by module (2026-10-21):** a component's `"since": "YYYY-MM-DD"` (and a docking port's) is the date its
  module arrives; with the deployment era on a part is not there before it — not drawn (`sat_mesh.vert` collapses it to
  one point outside the clip volume, `instCompAbsent`: the component buffer's [5c + 4].w = its build-date code
  `satSinceCode`, the instance's `trans[0].w` = today's, `SatelliteSim::meshBuildCode`; 0 = every part), casting no
  shadow (`rayBlocked`, the shadow accel) and carrying no light in the photometry: lobes never merge across dates
  (`bakeSatLobes`: the date is in the exact-merge and budget-merge keys) and a lobe's code rides in
  `GpuSatLobe::distribution` bits 8-31 (bits 0-7 the GGX / Beckmann flag: `satLobeBeckmann`), its share
  `satLobePresence` on the CPU (`evalSatLobesPosed(..., buildDays)`, `SatOrbitElems::buildByDate` set by
  `rosterElemsOf` with the era on) and `lobeBuilt` in sat_orbit.comp against `GpuSatTypeHeader::buildDays` (the
  header is 128 B now; 1e9 = every part). Crew flights dock only at ports there at docking (`buildCrew`). Dates
  (`Station.since()` in the generator; `patch(..., dates)` for the hand-made Tiangong): Tiangong Tianhe 2021-04-29,
  Wentian 2022-07-24, Mengtian 2022-10-31 (real); Axiom PPTM 2027-06, Hab-1 2028-03, Airlock 2029-01, Hab-2 2029-09,
  RMF 2030-06; Haven-2 the forward module 2028-06, the core 2029-06, a spoke a year to 2032-03; ROS the core (Nauka +
  UUM + NEM) 2028-09, ShM 2029-06, the base module 2031-06, the target modules 2033-03 / 09; BAS-01 2028-12, -02
  2031-06, -05 2032-06, -03 2033-12, -04 2035-06; Orbital Reef the core 2030-06, LIFE 2031-03, the science module
  2031-09, LIFE 2032-06 (later dates the scenario's). The ISS, Haven-1 and Starlab (one launch) have none. Exact lobes
  grow where modules no longer merge (Tiangong 396 -> 438); selftests pass. NOT done: the dated parts' OCCLUDERS still
  block in the photometry's opt-in part occlusion (CPU and GPU alike, so parity holds); the mesh glint-share loop
  (`glintShare`) counts absent lobes; module launches are not flown (another agent was turning crew spacecraft into
  visiting vehicles: a module launch with a "module docked" milestone is the open item).
  **(2026-10-20, crew vehicles)** The visiting CREW vehicles are no longer greebles (the sim flies and docks real ones:
  Launches > "Crew spacecraft"); the generator writes each station's `docking_ports` instead (`dock()`, `port(...,
  dock=True)`; the ISS gained PMA-3 on Harmony's zenith port). Since 2026-10-21 the cargo ships are flown too: the
  ISS's Progress, ROS's Progress and Tiangong's Tianzhou greebles are replaced by `"use": "cargo"` ports (Zvezda aft,
  ROS's aft port, Tianhe aft; `dock(..., use=)`, `port(..., use=)`). Photometric parts unchanged.
- **Radiators turn continuously (2026-10-20, issue 20261020_214656: "advance time here, the radiators totally
  flip").** The ISS's TRRJ radiators (and Axiom's, Orbital Reef's) were `edge_on` joints: "the smaller of the two
  solutions pi apart", which swaps solutions wherever the two are equal — twice an orbit the whole radiator group
  jumped ~179 degrees (harness `joints`: 178.7 deg between 20-s samples, 20 s after the report's shot). Joint mode
  `edge_on_continuous` (`JointMode::EdgeOnContinuous`, sat_orbit.comp `JOINT_EDGE_ON_CONT` = 5, SatModel.cpp
  `evalGroupPoses`) always takes theta = atan2(-a, b): (axis x vector) turned toward the target, +-pi being the same
  pose, so the joint turns once per orbit (1.3 deg per 20 s). `edge_on` keeps its old meaning (the legacy KnifeEdge
  Starlinks rely on its clamp). Every station joint over three orbits: `scripts/station_joints.satcmd` (all <= 2.3 deg
  per 20 s except Haven-2's / BAS's `arrays_x` track joints, 7 deg, where the Sun passes near that axis — a fast
  turn, not a flip). The photometric lobes are unchanged (a joint mode changes only the pose).
- **Starcloud-3** (2026-12-31; `tools/make_starcloud_model.py` -> `starcloud3.json`, `--check`): ONE rigid group, a flat
  plate 6 x 220 m. Filed (response of 2026-09-16): the footprint, two 5.0 x 107.0 m silicon blankets of 535 kg, edge-on
  to the velocity, 2,000 kg (its debris logs). Said by the company: 200 kW, a flat body "about six by six" m, 50 a
  Starship two to a layer, which only a ~6.0 x 2.7 m body allows. Chosen by the user: OSR radiators as 1 m strips beside
  the blankets (coplanar), the span vertical. The strips are on opposite edges of the two wings, so that sunlight does
  not turn the satellite about its span, the one axis gravity leaves free. Radiator area 214 m2 (what is left of the
  footprint) against ~227 m2 needed for 200 kW at 60 C. **Open:** the filed area-to-mass ratio (0.651 m2/kg) is twice a
  flat plate's; radiators across the arrays would explain it. No Sun tracking (none is filed). The Sun side is
  `anti_orbit_normal`, right for a 06:00 node only. **From the ground** (35 N, December, Sun at -9 deg): magnitude 1.8 at
  best at dusk (east, 22 deg up) and 1.3 before dawn (west, 34 deg up), 2.5 km apart, so the rings read as five unbroken
  arcs. The brightness is the cells' diffuse reflection off ~1,070 m2, an assumed material: no filed figure exists.
  `tools/harness/scripts/starcloud_sky.satcmd`; it must look AT the ring (dusk east, dawn west), not at the Sun's side.
- **Reflect Orbital quad sail (2026-11-04, the published deployed configuration; `tools/make_reflector_model.py`
  writes `reflect_orbital.json`).** An 18 x 18 m square of four triangular aluminised-film quadrants (`"type":
  "polygon"`, below) on two crossed telescoping booms along the diagonals (body X and Y, 26 m tip to tip, three
  sections of 60 / 48 / 36 mm radius each side, 0.12 m behind the film), a 0.4 m deployer hub and a 2.44 m bus behind
  it. Each quadrant has a scalloped outer edge (0.9 m sag) and boom edges (0.25 m), 0.15 m clear of the booms and cut
  back to 1.3 m from the centre: 256.4 m2 of film (the 55 m plate it replaced: 3025 m2, so the satellite and its beams
  are 2.68 mag fainter). **The quadrants are coplanar by default** (`--cant-deg 0`): the scallops are the edge-tension
  design that keeps each quadrant flat, and the analysis below shows any cant past ~0.13 deg darkens the aim point.
  Coplanar quadrants share one exact lobe (identical group / material / normal), so the photometry is a single
  256.4 m2 mirror lobe; the beam code's `crossSectionM2` is that lobe's area. Generator knobs: `--side`,
  `--cant-deg` (each quadrant turned about its hub edge, outer corners toward +Z: a shallow concave dish whose four
  normals lean toward the centre axis), `--outer-sag`, `--boom-sag`, `--gap`.
  **How the quad sail shapes the beam** (`tools/reflector_quad_analysis.py`: each film patch reflects the
  limb-darkened Sun, u 0.6, blurred by the film's GGX alpha 0.0005; 500 km, normal incidence):

  | case | film m2 | peak mW/m2 (lx, x full Moon) | mag at peak | mag at the aim point | half-peak diameter |
  |---|---|---|---|---|---|
  | flat 18 m square | 324 | 28.4 (2.65 lx, 10.6x) | -15.04 | -15.04 | 4.2 km |
  | 4 coplanar quadrants (the model) | 256.4 | 22.5 (2.10 lx, 8.4x) | -14.79 | -14.79 | 4.2 km |
  | cant 0.10 deg | 256.4 | 16.1 | -14.42 | -14.42 | 4.3 km |
  | cant 0.25 deg | 256.4 | 5.6 | -13.28 | -9.16 | 4 spots |
  | cant 0.50 deg | 256.4 | 5.6 | -13.28 | -5.69 | 4 spots |
  | cant 1.00 deg | 256.4 | 5.6 | -13.28 | -2.57 | 4 spots |
  | billow 2 cm (each quadrant a concave paraboloid) | 256.4 | 5.0 | -13.15 | -13.15 | 8.1 km |
  | billow 5 cm | 256.4 | 0.85 | -11.23 | -11.23 | 21.4 km |

  The Sun's disc sets the spot: 9.3 mrad, 4.65 km across at 500 km; diffraction (lambda / D = 3e-8 rad, 1.5 cm) and
  the outline (18 m) are invisible in it, so the scalloped edges matter only through the area they remove (-0.25 mag
  against a full square). Coplanar quadrants are therefore exactly one mirror of their summed area: one lobe, one
  spot, the same pass curve 0.25 mag fainter than a full 18 m square. A cant of theta turns each quadrant's beam by
  2 theta, so the spot splits into four sub-spots 2 theta R from the aim point along the diagonals (quadrant
  bisectors), each with a quarter of the light: their limb-darkened discs still overlap the aim point below
  2 theta = 4.65 mrad (theta < 0.13 deg; at 0.10 deg the aim point loses 0.37 mag and the spot widens to 4.3 km),
  separate from each other past theta = 0.19 deg, and leave the aim point dark beyond (0.25 deg: -9.2 at the aim
  point, four -13.3 spots 4.4 km out; 0.5 deg: 8.7 km; 1 deg: 17.5 km). The sub-spot offset and the spot size both
  scale with range, so the split (and the aim point's loss) is the same at every elevation of a pass; only
  A cos(i) / R^2 changes: a pass over the aim point (Sun 15 deg down) runs -14.5 overhead to -12.5 at 15 deg
  elevation for the coplanar sail. Billow is worse than cant for the same film slope: a 2 cm sag over a quadrant
  spreads slopes over ~7 mrad and the light over an 8 km spot (-1.64 mag at the centre). **The app cannot show a
  cant today**: the exact bake makes four quadrant lobes, but they are the closest normals in the model, so the 48-lobe
  budget merges them first into ONE lobe with the spread folded into alpha (0.5 deg: alpha 0.0087 — one broadened
  lobe, ~3 mag fainter at the centre, where the physics gives a dark centre and four -13.3 spots), and the beam's
  ground spot (`crossSectionM2`, one spot at the aim) has no sub-spots either. A canted default would need both to
  learn sub-lobes first; the coplanar default needs neither.
  In the app (`tools/harness/scripts/reflector_quad.satcmd`, Topaz 2036-11-22 02:30, the observer on the site): a
  mirror serving it reads -10.97 at 1602 km and cos i 0.291 (`state` selection.photometry, one 256.4 m2 lobe, alpha
  0.0005); the analysis's spot centre at that range and incidence gives -10.92. The same mirror as the old 55 m plate
  read -13.64 (2.67 mag brighter, the area ratio's 2.68): from the site the lit ground and sky are ~2.5x darker in the
  capture (mean luminance 131 -> 52 at 0 EV, auto exposure off) and the spot seen from 12 km away is barely visible.
  **The polygon primitive** (`PrimitiveKind::Polygon`, JSON `"vertices": [[x, y], ...]` in local XY, front +Z,
  counter-clockwise from +Z and star-shaped about the vertex mean — checked at load; `back_material`,
  `single_sided`): fanned from the vertex mean in both the photometry (`tessellateSatModel`) and the render mesh
  (`buildSatRenderMesh`, uv = local XY). A membrane never occludes: its occluder entry is a non-blocking plane over its
  bounding box (occluder i stays component i) and `satComponentOccludes()` is false, so the brute-force reference and
  the GPU agree. **Deployment**: the booms stow toward the hub along their axes (plane stow, scale 0.06) and the film
  with the new RADIAL stow (`"stow": {"mode": "radial", "axis": [0, 0, 1], "scale": 0.08}`, launches.md "Unfolding
  after release"), both over the whole window, so the quadrant corners ride the boom tips out; 10 min after release,
  over 15 min (estimates).
  **What a viewer beside the beam sees** (2026-12-28, issue_20261220_234506: mag 0.59 at 495 km, 26.5 deg off the
  beam): the film's wide 0.8 % scatter gives 54 % of that light and the aluminium BOOMS 44 %. The booms stand 0.12 m
  behind the film but in the open slits between the quadrants (0.15 m clear each side, up to 0.40 m where the edges
  bow), as in the published figure, so they are really seen from the front: with the film's exact outline as an
  occluder 99 % of their light passes at 0-50 deg from the normal, 82 % at 70, 24 % at 80, and the report's view goes
  from 0.585 to 0.622 only. The film as an occluder is not in the app. Full occlusion between the parts, film
  included, dims mirrors brighter than mag 6 by a median 0.14 (p90 0.46, 220 site-aimed views), but the baked
  octahedral masks cannot hold a slit edge 0.12 m away: selftest p95 0.41 mag at 64 x 64 (gate 0.12), 0.21-0.28 with
  128 x 128 tables split at the film's plane. Black booms (the figure draws them black; the render, metallic) would
  read 1.15 in that view and leave that occlusion a median 0.01. **The film's back is matte black** (`film_back`:
  `black_paint`, albedo 0.04), an estimate: a black back radiates the film's heat and keeps the unlit side dark. A
  site-aimed mirror never turns its back to the Sun (an idle one stands edge-on to it), so the back shows by Earth
  light: seen from behind the satellite is a median 0.41 mag fainter than with the aluminium back, at most 0.86; the
  front, the beam and `crossSectionM2` do not change. Keep its preset `black_paint`: `array_backsheet_dark` counts as
  solar array (`debrisArrayShare`), which is in the Kessler world hash.
  **Wrinkles make a haze, not the wide scatter.** NASA's sail films (NTRS 20150021404 Table 2, 20170001488 slide 6;
  cone angles taken as half-angles) fit a Gaussian of 4.8 deg per axis in the reflected ray holding 0.47 of the light
  for flat film (haze roughness 0.059), and 5.3 deg holding all of it for a wrinkled, creased sample (0.065). As a
  `haze` on `mirror_film` that is mag -8 to -4 within 10 deg of the beam at 1000 km, where the model today gives 1.3,
  and nothing past ~22 deg. A haze also takes its share out of the beam (-0.7 mag at the centre for flat film), but
  the ground spot would not follow: `crossSectionM2` sums the core and haze lobes. The default has no haze.
- **Occlusion between parts (Phase 3b / benchmarking M7).**
  `buildSatOcclusion()` makes one occluder per component (plane, box, capped cylinder — a cone uses
  its larger radius, conservative — sphere; `kMaxOccluders` 64, a 64-bit mask per lobe) and
  `kDefaultLobeSamples` = 16 area-weighted sample points per COMPONENT of each lobe, up to
  `kMaxLobeSamples` = 64 per lobe (weighted k-means within each component over 16 sub-triangle
  centroids per source triangle, more on triangles over 32 m²; `bakeSatLobes(..., &lobeTris)`
  supplies the triangles). Until the ISS a lobe got 16 in all: its 16 array blankets share one lobe
  and got ~1 sample each, so any partial shadow on a blanket was all or nothing. A lobe's intensity is scaled by
  the weighted fraction of samples whose rays toward the light AND the observer both leave the
  satellite (earthshine: observer ray only), tested against every occluder posed at the live joint
  angles. Two rules keep it exact and cheap: **a primitive never occludes its own surface** (all
  are convex or flat — and without this a faceted cylinder's samples sit just inside the smooth
  cylinder and shadow themselves: Hubble read 3 mag too dim), and a same-group occluder counts only
  if part of it lies in front of the lobe (either side, for a translucent one; `occluderMask`, fixed
  at bake time). `--selftest` checks it against a ray-cast reference (25 points per triangle, one per
  ~0.5 m² on large ones, each component culled by its bounding sphere): p95 at 16 samples 0.14 on
  VisorSat (the visor's 8.5 cm gap), 0.17 on the ISS, 0.07 on V2 Mini, ≤ 0.02 elsewhere.
  **Coincident surfaces break the float GPU form:** two modules whose end caps touch, or a panel
  flush against a box, put samples exactly on a shadow edge, and float and double disagree there
  (the ISS read 0.54% of lobe evaluations different until its parts got 0.3-0.4 m berthing gaps).
  **GPU cost scales with lobes × samples on ONE thread per satellite**, so with occlusion on a
  station is far more expensive than a Starlink (the ISS: ~2300 samples at 48 lobes, more at the
  app's 256). Not measured yet. SatBench uses
  it by default (`--no-occlusion` = the M6 baseline).
  **GPU (2026-09-23; Tier 1–3 real-time overhaul 2026-12-02):** `packSatOcclusionGpu()` converts it to
  `GpuSatOccluder` (80 B) + `GpuSatLobeSample` (32 B, point pre-nudged 1e-4 m, progressively ordered
  farthest-first from the heaviest sample) + `GpuSatLobeOccMeta` (16 B per lobe) + packed `16/32/64`-bit
  rigid-cluster octahedral bitmasks (`maskWords`, adaptive `32x32 -> 64x64 -> 128x128` for tight gaps like
  VisorSat's 8.5 cm visor; skipped on CPU-only `rocket_`/`pad_`/`ship_` models and cached in
  `model_bake_cache.bin`, now v5). The adaptive step picks a resolution from a p95 error over 128 random
  directions; those directions come from `portableUnitDir` (raw `std::mt19937` output only), because
  `std::normal_distribution` / `uniform_real_distribution` differ between libstdc++ and MSVC and made Linux bake
  different tables than Windows (v1.2.3: VisorSat failed the Linux accuracy gate's oct-mask check, p95 0.124 vs
  0.12, while Windows passed). The gate's oct-mask self-test draws portably for the same reason; both platforms
  now bake identical tables and report identical numbers (VisorSat p95 0.0996). Same-group and `FixedAngle`-child occluders sharing a rigid cluster (and the
  same per-component `pivot`, so articulating multi-pivot groups like the ISS's beta gimbals stay live) bake
  into the octahedral bitmask (hemispherical for opaque lobes, full-sphere for translucent lobes) evaluated
  with a C0-continuous 4-corner bilinear filter (`sum_k w_k p_{O,k} p_{S,k}`); only articulating cross-group
  occluders stay live.
  **Pipeline:** Occlusion moved out of `sat_orbit.comp` (freeing bindings 9/10 for `satOccListBuf` /
  `satOccJobBuf`, keeping `sat_orbit.comp` at the 12-SSBO Vulkan limit floor and cutting ~30 ms off the 10M
  unoccluded orbit dispatch via lower register pressure). `sat_orbit.comp` pre-culls candidates against a
  conservative CPU-computed sky-suppression / `limitMag` / `skyGate` floor (`GpuSatTypeHeader::occSkyFactor`,
  `occlusionFluxFloor`) and `atmExtinctionMag` (always queueing `occSelectedSatIdx` for exact GPU parity),
  packing `GpuSatOccJob` (128 B, frames `F0..F3` as unit quaternions) into two indirect queues executed in
  place on `satVisibleBuf` before `sat_flare.comp`:
  - `sat_occlusion_heavy.comp` (1 workgroup = 64 threads per satellite; models with heavy live cross-group
    work like stations and Starmind): threads `0..occCount-1` pose all `<= 64` occluders + pivots into shared
    memory once (~11.4 KB total), resolve pure rigid-cluster lobes inline on 1 thread via their octahedral
    bitmask, and flatten remaining cross-group samples across all 64 lanes with local bounding-sphere reject.
  - `sat_occlusion_light.comp` (1 thread per satellite; rigid-baked and lightweight mass-constellation models
    like VisorSat, V1.0, V2 Mini, OneWeb, Reflect Orbital): evaluates baked octahedral bitmasks in O(1) with
    zero rays for rigid models, and uses an inverted occluder-outer loop (hoisted pose, bounding-sphere reject,
    2-stage 4-sample LOD for dim non-selected dots `>= mag 4.5`) for the 1–2 remaining cross-group occluders.
  Shared BRDF/earthshine/quaternion/octahedral code lives in `shaders/include/sat_photometry_common.glsl`.
  `--selftest` verifies both `selfTestOcclusionGpuForm` (0.000% differ) and `selfTestOcclusionMasks`
  (48/48 models pass `p95 <= 0.12`, `p50 <= 0.01` mag against exact CPU occlusion; all 10 published benchmarks
  pass `accuracy-gate`). **Measured (RTX 3070 Ti, Medium, 2026-12-02):** main roster w/ stations `orbit`
  **61.40 → 2.06 ms** (+0.63 ms over 1.43 ms off; GPU 72.67 → 12.06 ms); 10M stress (`bench_10m`) night
  `orbit` **116.99 → 47.21 ms** (+1.71 ms over 45.50 ms off), twilight **127.59 → 47.64 ms** (+1.26 ms over
  46.38 ms off); selected GPU-vs-CPU parity `|dmag| <= 5e-5` mag. Setting `satPartOcclusion` (`photometry.sat_part_occlusion`,
  knockout bit `1048576`) remains opt-in until the user decides whether to flip the default. Still to do:
  calibration + reference models (3c), an inertial-pointing law (Hubble's attitude is an anti-sun stand-in).

### AttitudeMode values (legacy — converted to groups at load)
| Mode | surfN | Use case |
|------|-------|----------|
| `NadirPointing` | satNadir | Antenna/array face toward Earth (Starlink) |
| `SunTracking` | sunDirECI | Solar panels track sun (LEO Broadband, ISS) |
| `Tumbling` | spinning around random body axis | Debris, uncontrolled objects |
| `Perpendicular` | cross(surfN0, satNadir) | Secondary only — derived from primary normal |
| `AntiNadir` | -satNadir | Radiators facing deep space; brighter near horizon |
| `FlatMirror45` | normalize(sunDir + satNadir) | Flat mirror reflecting sunlight straight down |
| `TargetedReflector` | normalize(sunDir + toTarget) | Mirror aimed at nearest valid night-side ground target |
| `KnifeEdge` | roll around velHat; clamped ±80° | Starlink post-2020 roll-angle policy (Mallama 2023) |
| `SunPerp` | normalize(cross(sunDirECI, satNadir)) | Thermal radiator edge-on to sun; irr=0 always (correct thermal design — never receives direct sunlight). Visual contribution via diffuse. Used for AI1 datacenter radiators. |

`velHat` is computed in `sat_orbit.comp` from the orbital trig already in scope: `{-sinU·cosR - cosU·cosI·sinR, -sinU·sinR + cosU·cosI·cosR, cosU·sinI}` — already unit length for circular orbits.

### Satellite type catalogue (typeIdx)
| Idx | Name | Area (m²) | Primary attitude | Secondary | mirrorFrac |
|-----|------|-----------|-----------------|-----------|------------|
| 0 | Starlink | 10 | NadirPointing, spec=18 | — | 0.05 |
| 1 | LEO Broadband | 5 | SunTracking, spec=18 | — | 0.02 |
| 2 | GEO Comsat | 50 | SunTracking, spec=3 | AntiNadir, w=0.10 | 0.10 |
| 3 | ISS | 250 | SunTracking, spec=12 | AntiNadir, w=0.35 | 0.05 |
| 4 | SpaceX AI Sats | 600 | SunTracking, spec=25 | SunPerp, w=0.18 (radiators) | 0.01 |
| 5 | Reflect Mirror | 2376 | TargetedReflector, spec=200 | — | 0.97 |
| 6 | Debris | 1 | Tumbling, spec=6 | — | 0.03 |
| 7 | Starlink KE | 10 | KnifeEdge, spec=18 | — | 0.05 |

`crossSection = sqrt(crossSectionM2 / 10.0)` — so 10 m² → 1.0, 2376 m² → ~15.4.

### Satellite type data source
**`data/constellations.json` is the v1.1 roster ported to geometry models (2026-09-24)**: every v1.1
constellation with its v1.1 orbit and count (ISS and Tiangong at their current orbits) flying a model
type, ~1.38M satellites, plus Hubble and the 2020 V1.0 / VisorSat benchmark shells. **Constellations ship
enabled** - the user wants to see them (even the 1M AI disk). The disabled legacy-lighting Gen2 comparison
shell and its two-surface type were removed 2026-10-19 (the user: "should be removed"); a legacy Gen2 still
lives in `data/custom/constellations_attitude_example.json`. The v1.1 legacy roster is preserved as
`data/custom/constellations_v1_1_default.json`. The build copies `data/constellations.json` over the exe-dir copy whenever the
exe relinks — which is why hand-pasted rosters there kept "reverting": edit the file in `data/`.

**Settings > Constellations (2026-10-20, `buildSettingsConstellationsTab`)** lists the roster GROUPED by category,
folded at first (`constGroupOpen_`; persisted since 2026-10-21 with the open member list and its search, settings.json
`constellations_ui` {groups_open, list_open, list_filter}): a group header has ON / HLT for every entry in it (MIX when
some are on) and the group's satellite count; an entry row has ON / HLT and its action — Select / Go to for a
one-satellite entry (a station), LIST for a List entry (its members: a search field over name / operator /
purpose, pages of 25 sorted west to east, Select / Go to each; destroyed members greyed), else VIEW (3D view of
its satellite highest in the sky). Formatted strings live in `constUiText_` (a per-build deque: Clay keeps the
pointers). Ids: `ConstGrpName:<g>`, `ConstGrpOn:<g>`, `ConstGrpHlt:<g>`, `ConstBtn:<ci>`, `ConstListBtn:<ci>`,
`ConstListFind:<ci>`, `ConstMemSel:<sat>`, `ConstMemGo:<sat>`, `ConstSel:<ci>`, `ConstGo:<ci>` (harness `ui click`).

Types and constellations are loaded from `constellations.json` next to the exe. If the file is missing or malformed, `loadHardcoded()` provides the catalogue above as a fallback. The JSON schema is in `constellations.schema.json`.

### Adding a new satellite type
1. Add to `satTypes` in `constellations.json` (or `loadHardcoded()` as fallback) — either a legacy
   `attitude` per surface, or `attitude_groups` + surface `group`/`normal` for anything the legacy
   modes can't express (see "Rigid attitude groups" above)
2. No GPU struct changes needed; all fields map to existing `GpuSatType` members
3. Reference the new typeIdx in a constellation entry

### Mitigation Lab (`Missions → Mitigation Lab`, 2026-12-13)

`src/simulations/SatelliteSimMitigationLab.cpp` (`buildMitigationLabTab()`, `mitigationLabJson()`) adds a 5th tab
(`msTab == 4`, `MsTab:4`) to the Missions window pairing **SpaceX Starmind** and **Reflect Orbital** in an interactive
engineering workbench:

- **Speculative framing:** Both tabs open with an explicit banner stating the hardware designs are speculative models
  from filings/renderings rather than flown telemetry.
- **Two fixed, unstretched, annotated views (`MitLabDiagram` + `MitLabViewer`):** Left card draws a live vector
  profile diagram (`UILines` + `UITextBlock` at `zIndex 11/12` above Missions' `zIndex 10`) showing curved Earth limb,
  Sun ray, tilted bus/mirror film, live specular glint clearance, solar wing tilt & horizon floor (`20°` SSO / `45°` 30°),
  or Reflect Orbital's `Min Elev` cutoff cone and bisecting `55 m` mirror sail. Right card embeds `SatMeshRenderer`'s
  3D render via an exact aspect-matched UV crop (`mitLabViewerImg`, zero stretch) locked to selectable fixed engineering
  angles (`3/4`, `Side`, `Nadir` — no auto-spin, still drag-to-orbit), with `Lobe Map` and `Go To` / `Watch Lit Site`.
- **Layout (2026-12-28):** the drawing and captions of both views are floating elements, which ignore the list's scroll clip
  unless they carry `.clipTo = CLAY_CLIP_TO_ATTACHED_PARENT`; without it they are drawn over the tabs and the sky. Hit tests made
  from element boxes (`labSlider`'s track, `MitLabViewer`'s drag) also ask `overMsList()`, as a box goes on past the list's edge.
  What does not fit on one row wraps (`rowW`: presets and readouts to 2 x 2, the actions under the angle buttons, the window's
  clock under the tabs), decided from fixed labels and samples, never from a live number: a changing count must not move a row.
- **Live GPU visibility (`satStatsLiveConst`):** `SatelliteSimSatStats.cpp` exposes per-constellation sky counts
  (`>= 20°` elevation: `< 6` naked-eye, `< 7` IAU limit, `< 0` glints, sunlit, peak V, median V) directly from
  `satStats_->liveSlot` without running a separate GPU pass.
- **Independent SSO X-Ring & 30° Starmind profiles:** `applyStarmindBusPitch()` (`SatelliteSim.cpp`) drives
  `spacex_ai_sat_mitigated_sso` and `spacex_ai_sat_mitigated_30` independently in `satTypeBuf` (zero roster rebuild,
  Kessler untouched) from `starmindBusPitchDeg` / `starmindBusPitch30Deg` (`0–40°`) and
  `starmindArrayTiltSsoDeg` (`0–40°`) / `starmindArrayTilt30Deg` (`0–15°`), persisted in `settings.json` (`photometry`).
  Scans all `t.groups` for `JointMode::FlareMitigationTilt` to compute per-shell cosine power efficiency over `630.5 m²`
  solar cells (`257.4 kW` peak/sat → `~256.6 GW` across the ~997k fleet). Four fleet presets (`Unmitigated`,
  `Balanced (Default)`, `Aggressive Dark`, `Max Tilt (40 deg)`) plus an explicit `Editing: SSO X-Ring | Editing: 30 deg Shells`
  profile switcher and `Sync Both` action.
- **Reflect Orbital model & presets:** Combines the global reflector census (`rsMirrors`, `rsLit`, `rsRows`) with local
  beaming stats (`refBeamActive`, `refSpotActive`) and the `55 m` (`2,819.3 m²`) sail's `~2.54 MW` mean reflected
  optical power per actively beaming mirror (`1361 × 2819.3 × 0.85 × 0.78`). Four physical presets
  (`Baseline (Default)`, `High-Yield Grazing`, `Low-Impact Cutoff`, `Slow Sail Slew`) and live sliders control
  `reflectorMinElevDeg`, `reflectorLockWindowS`, and `mirrorMaxRateDegPerSec` (never modifying the shader calibration
  scalar `beamGain`, whose default is `0.009f`).
- **Matte black booms (`photometry.reflect_matte_booms`, 2026-12-28, default off):** one switch for every Reflect mirror
  (`MitRefBooms:2` here, `ConstMatteBooms:<g>` in Settings > Constellations, which the settings search finds). Off =
  aluminium, the design as drawn. `applyReflectBoomFinish()` compares it every frame and patches in place, as the bus pitch
  does: the type's model gets its `boom` material from the `black_paint` preset (`satModelMatteBooms`), the lobes are baked
  again at the same budget, and only their reflectance is written (type, `satLobeBuf`, the mesh renderer's materials by
  `setTypeMaterials`). Geometry, lobe count and order, occlusion samples, `crossSectionM2` / `mirrorFrac` (the beam and its
  spot) and the Kessler world's inputs stay, so no roster rebuild and no prebake miss. The filed model and lobes are kept in
  `modelAsFiled` / `lobesAsFiled` and put back when it is switched off. It is not a `type_mitigated` variant because
  `constMitigation` is ONE switch for every entry that has one: a Reflect variant would have followed Starmind's, and that
  swap rebuilds the whole roster (selection and follow lost). Traces and bulk exports made with it say `matte_booms: 1`, and
  `SatModelTool` replays them with it. No preset of the lab sets it.
  Measured (issue_20261220_234506's view, 26.5 deg off the beam): 0.586 off, 1.147 on, GPU = CPU within 3e-5 mag; in the
  beam -16.467 both ways. A click costs about 1 ms in its frame (Starmind's switch, a roster rebuild: 0.7-0.8 s).

---
