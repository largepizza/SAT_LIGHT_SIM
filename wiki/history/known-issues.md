# Known issues

Open problems, suspected bugs and places where the documentation sources disagree with the code. Each item
carries the date it was recorded and the page it affects. This is a maintained list, not an archive:

- A wiki pass that finds an item resolved **deletes it here** and adds a dated entry to
  [Design notes](design-notes.md) saying how it was resolved.
- An item marked *verified* was checked against the code on the date given; *recorded open* means it was
  written down as open in the working notes (`CLAUDE.md`) or the October 2026 documentation pass and has not
  been re-checked since.
- Accepted photometric error is not listed here; it lives in `data/benchmarks/KNOWN_RESIDUALS.md` and on
  [Results and known residuals](../accuracy/results.md).

## Suspected bugs

Found while reading the code for the October 2026 documentation pass (`docs/rendering/FINDINGS.md`); the ones
fixed since are in [Design notes](design-notes.md).

| Issue | Affects | Status |
|---|---|---|
| The cloud shell top (about 15.2 km, from the type table) includes neither the towers' overshoot (+0.8 km) nor the terrain lift of low tops, so an overshooting dome or lifted top can be clipped by `cv2ShellSegments`. Not observed at runtime. | [The cloud field](../rendering/clouds/field.md) | formula verified 2026-10-03 |
| Beam light on thin (ice) samples applies the delta-scaling factor `1 - 0.45 thin` twice in `beamFinish`; the key light applies it once. | [Weather, rain, lightning, fog](../rendering/clouds/weather.md) | verified 2026-10-03 |
| Mesh bloom and mesh glints (`mesh_bloom.frag`, `glare_mesh.frag`) are not occlusion-tested (deliberately, per the header), while sprite bloom and glare are. A mesh hidden by terrain or opaque cloud still seeds bloom and glints. | [Satellite meshes](../rendering/satellite-meshes.md) | verified 2026-10-03 |
| Stars test cloud with the filtered cloud alpha, not the per-texel `cloudPointVisibilityAt` that satellites, flare sources and glare use; at cloud outlines the filtered alpha mixes a distance with the no-cloud sentinel. | [Points, bloom and glare](../rendering/points-bloom-glare.md) | verified 2026-10-03 |
| Esc while a key binding is listening for input quits the app: `App::cbKey` closes the window on Esc before the sim can cancel the rebind (`capturesKeyboard()` does not cover rebind listening). | [Controls](../using/controls.md) | verified 2026-10-03 |
| A named graphics preset is re-applied at every launch, overwriting a changed render scale and the four terrain-detail strengths (changing render scale does not switch the preset to Custom). | [Graphics settings](../using/graphics-settings.md) | verified 2026-10-03 |
| HQ photos and HQ cinematic exports set `full_rate_above_km` 0 and `sparse_when_still` 0, but with `adaptive_rate` on (the default) `fillCloudsV2Params()` turns full rate into adaptive whenever history is valid and the eye is still. No tile votes, so the photo is the sparse grid converged through history. | [Temporal resolve](../rendering/clouds/temporal.md) | verified 2026-10-03 |
| `cloud_v2_weather.comp` reads `earthSpecTex.r` as a 0/1 ocean fraction, but the binding is the signed-distance water map (0.5 at the shore), so the bake's ocean term (type classification, afternoon convection) is approximate at coasts. | [The cloud field](../rendering/clouds/field.md) | verified 2026-10-03 |
| `satEciAt()` at lock-window start instants uses the plain float phase product, not `orbitPhase()`: a few hundred metres of position error in target selection. | [Reflectors and beams](../simulation/reflectors.md) | verified 2026-10-03 |
| `beam_self_march.comp` traces beams to the sea-level sphere while ground spots land on the target's own radius. | [Reflectors and beams](../simulation/reflectors.md) | verified 2026-10-03 |
| Only RandomShell assigns tumble axis, rate and phase: a `tumble`-law type flown in a Walker or Disk shell never spins. | [Attitude](../simulation/attitude.md) | verified 2026-10-03 |
| File-level loader errors (bad or missing `constellations.json` or `reflector_targets.json`, unknown shell type, attitude or target kind) go to stderr only, not `satlight_log.txt`, so Windows modders may never see them. | [Modding](../modding/index.md) | verified 2026-10-03 |

- **2026-10-21** — "Arc systems" defaults to 2 while its slider runs 0-1. `auroraArcWeight()` clamps it to 1, but the storm coverage threshold in `auroraCoverage()` (both copies, sat_sky.frag and cloud_march.comp) mixes by it unclamped, giving -0.1 at the default instead of the -0.35 the design describes. Possibly intended (the tuned look); worth confirming.
- **2026-10-21** — The Photometry slider table defines "Glare cluster merge", "Resolved satellites", "Satellite adaptation" and "Merge formations" (slots 35-38), but none of the Photometry tab's groups lists those slots (`kGroups` in `buildSettingsPhotometryTab`, SatelliteSimUI.cpp: BLOOM AND GLARE stops at 34, and `ids[10]` is full), so the four sliders are never drawn. They are reachable only through settings.json (`photometry.glare_cluster_merge`, `sat_resolved`, `sat_adaptation`, `formation_merge`). The wiki documents them as settings.json-only.
- **2026-10-21** — Esc cancelling a key rebind also quits the program: App's Esc handler does not check `capturesKeyboard()` for a listening binding.

## Rendering: open visual problems

### Clouds

| Issue | Affects | Recorded |
|---|---|---|
| Fine contour ripples ("wood grain") on smooth storm domes and tower surfaces, most visible with low lobe strength. Not the march steps, the anvil, the mid or high layers, or the light march. | [The cloud march](../rendering/clouds/march.md) | 2026-09-28 (pass 14), again 2026-09-29 (pass 18) |
| Dome tips seen from above show pits and rings; a thin anvil (under 1.5 km) streaks horizontally at grazing views. | [The cloud field](../rendering/clouds/field.md) | 2026-09-28 (pass 15) |
| Concentric rings looking down from inside the anvil (not the sun-colour cache). | [The cloud march](../rendering/clouds/march.md) | 2026-09-28 (pass 16) |
| Storm cost: overlooking storms the cloud march was 30-85 ms at full rate before the perf sprint; after it the user's 68 ms view measured 22.5 ms. The worst frames still spike to 18-22 ms of cloud march against a ~12 ms mean. | [The cloud march](../rendering/clouds/march.md) | 2026-09-29, 2026-10-02 (review 22) |
| Floating anvil fragments far from any tower. | [The cloud field](../rendering/clouds/field.md) | 2026-09-29 (pass 17) |
| The mid layer's base, seen from just below it, draws a dark grazing band across storms behind it. | [The cloud field](../rendering/clouds/field.md) | 2026-09-29 (pass 18) |
| The dominant tower's walls are near-vertical up close. | [The cloud field](../rendering/clouds/field.md) | 2026-09-29 (review 4) |
| Cumulonimbus heads shimmer at a grazing Sun: long light steps land in the lit skin under the top or above it (two settles of one view differ by 7.4 levels at 4 light steps). | [The cloud march](../rendering/clouds/march.md) | 2026-09-30 (review 16) |
| Specks along cumulus edges seen from inside cirrus (9 km at 62 N): low cloud glimpsed through gaps at the high layer's edges. Reduced about 40%, not gone. | [Temporal resolve](../rendering/clouds/temporal.md) | 2026-09-30 (reviews 9-10) |
| From 20 000 km the limb shows alternating half-res columns in cloud. Not the far-field reads, the march settings, the TAA or the rate. | [Temporal resolve and the far layer](../rendering/clouds/temporal.md) | 2026-10-01 (review 18) |
| The high layer's regime is still Perlin noise, not the imagery morphology, and the morphology is not wind-aligned (streets follow the cube face). | [The cloud field](../rendering/clouds/field.md) | 2026-10-01 (review 17) |
| Cloud fractal statistics from orbit fall short of MODIS (perimeter dimension ~1.4 vs 1.47-1.73, fewer holes): the missing 1-5 km structure is below the half-res pixel. | [The cloud field](../rendering/clouds/field.md) | 2026-10-01 (review 17) |
| The far cloud layer has no Cb towers, no map-fed anvil shield, no ground shadows and no rain, and does not reproduce the march's scattered small puffs at ~2000 km. | [Temporal resolve and the far layer](../rendering/clouds/temporal.md) | 2026-10-01 (review 18) |
| A pale blocky band where a far cloud's half-res silhouette hides the dust behind it at night, and a thin dark stair-stepped line along distant cloud edges in a still view. | [Weather, rain, lightning, fog](../rendering/clouds/weather.md) | 2026-10-01 (review 20) |
| A dark line where an overcast's far underside meets the sea horizon (not the sea shading). | [The sea](../rendering/sea.md) | 2026-10-01 (review 21) |
| Descending through a deck shows history lag (tstab `fall` 3.8 vs `rise` 1.8) and a band from the sky TAA as the eye's height changes. | [Temporal resolve](../rendering/clouds/temporal.md) | 2026-10-02 (review 22) |
| Fog and dust are not in the light march, the ground shadow or beam occlusion; wind-driven dust storms need a wind field. | [Weather, rain, lightning, fog](../rendering/clouds/weather.md) | 2026-09-29 |
| The cloud volume still marches the rain within the drop particles' reach (optical depth ~0.02-0.05), a slight double count. | [Weather, rain, lightning, fog](../rendering/clouds/weather.md) | 2026-10-04 |
| God rays are experimental and off by default; the effect is subtle and unjudged. Real shafts would need a dedicated jittered sub-march. | [Weather, rain, lightning, fog](../rendering/clouds/weather.md) | 2026-09-29 |
| A harness `knockout +fog_layer` changed nothing visible in one test, which was not understood. | [Automation harness](../development/harness.md) | 2026-10-01 (review 21) |

### Terrain, cities, sea

| Issue | Affects | Recorded |
|---|---|---|
| The ground within ~20 m is soft (it would need real texture maps everywhere); terrain shapes are value noise; the built-in DEM, drawn where no streamed tiles reach, is 2.67 km per texel and 8-bit (the Everest region is a smooth plateau there). | [Terrain](../rendering/terrain.md) | 2026-09-25 |
| Erosion stripes crowd into fringes where the steering slope flips (crests, valley floors); visible in the erosion debug view, mostly hidden in the render. | [Terrain](../rendering/terrain.md) | 2026-09-25 |
| SKY_LITE and the environment probes draw the plain DEM without procedural detail. | [Weak-hardware tiers](../rendering/hardware-tiers.md) | 2026-09-25 |
| `beam_self_march.comp` uses the CPU's observer height and the mesh shaders the DEM-only `observerEffHeight`; both are off by at most the detail height. | [Terrain](../rendering/terrain.md) | 2026-09-25 |
| The three concentrating-solar targets (Ivanpah, Noor Ouarzazate, Cerro Dominador) are drawn as PV parks. | [Cities, farms and solar parks](../rendering/cities.md) | 2026-10-02 |
| Reflect beam sky shafts still end at sea level (`R_EARTH`), while the ground spots end on the target's own ground. | [Reflectors and beams](../simulation/reflectors.md) | 2026-10-02 |

### Sky, Moon, points

| Issue | Affects | Recorded |
|---|---|---|
| The Sun and Moon are of date while stars, the Milky Way and planets are J2000, about 0.5 deg of precession apart in 2037. | [Sun, Moon and planets](../simulation/sun-moon-planets.md) | 2026-10-03 |
| Environment probes use the main observer's Moon position, so the Moon's face in reflections is approximate. | [Moon and eclipses](../rendering/moon-and-eclipses.md) | 2026-10-03 |
| Bloom and corona exist for satellites and the Sun only, not stars and planets. | [Points, bloom and glare](../rendering/points-bloom-glare.md) | 2026-09-23 |
| Aurora: a storm seen from orbit is a filled ring of concentric bands; the curtain noise's azimuth is Earth-fixed while the oval is Sun-fixed; no dawn-side omega bands or pulsating aurora; the dipole axis is fixed (no IGRF). | [Aurora and airglow](../rendering/aurora-airglow.md) | 2026-10-03 |
| Saturn's ring brightness is omitted from its magnitude; the Moon's near-disc sky halo is not modelled; star day suppression uses an older formula than satellites'. | [Sun, Moon and planets](../simulation/sun-moon-planets.md) | 2026-07-30 |

- **2026-10-10** — Sun shadow cascade: blockers 5-15 km sunward of a sample fall in its one-knot bias; above a ~15 deg Sun it catches little of an anvil's shadow on the cloud under it; nothing beyond its range.
- **2026-10-11** — The mid layer's shadow still has an edge at a grazing Sun at "Mid layer shadow" 0.3; cirrus bundles from orbit still read as wavy bands; "Small cumulus" at 0.15 visibly fills gaps in near views.
- **2026-10-13** — Sunset grain on moving clouds from the light march's far steps is not fixed; reading them at a 2 km footprint erased large clouds' far shadows (coarse reads do not conserve cumulus optical depth). Needs an unbiased estimator.
- **2026-10-13** — After the cumulus shape pass: a tower's flared head and the map-fed anvil are still smooth; full-coverage stratus seen edge-on is a slab; near clouds have nothing finer than the detail volume's 24 m cells; a finer moire remains on anvil heads under cirrus at 12 light steps.
- **2026-10-20** — Engine light on clouds has no cloud-surface orientation, no in-cloud diffusion for a light inside a cloud, no terrain shadowing, and mesh local lights cast no shadows; the lit cloud's outline can show half-res texels where the light is strong.

## Simulation and accuracy

| Issue | Affects | Recorded |
|---|---|---|
| No inertial-pointing attitude law; Hubble's attitude is an anti-sun stand-in. | [Attitude](../simulation/attitude.md) | 2026-09-23 |
| The GPU cost of part occlusion on stations (thousands of samples on one thread) has not been measured. | [Satellite photometry](../simulation/photometry.md) | 2026-09-23 |
| VRAM on 2 GB parts is untested: shipped textures take about 500 MB before mips and nothing streams or downsamples them. | [Weak-hardware tiers](../rendering/hardware-tiers.md) | 2026-09-22 |
| Rain ambience is not loudness-calibrated against the -24 LUFS convention. | [Ambience](../sound/ambience.md) | 2026-09-28 |

## Dead and vestigial code

Recorded in the October 2026 pass; the first three re-checked 2026-10-03 and still present.

- `gCv2NoFar` is set by the ground shadow in `cloud_march.comp` and read nowhere.
- `kShadowBlurSpread` in `sat_sky.frag` is declared and unused.
- `anchorCol` is uploaded and unused (the tower lattice is a fixed cube map).
- `prevResDepthTex` (march binding 16) is declared in `cloud_v2_march.comp` and read only by the tiles pass.
- `SatFlarePC::meshSatIdx` / `meshSpriteKeep` are pushed as -1 / 1 and unused; `MAG_REF` in `sat_flare.comp` is
  unused.
- The `envelope` mode of `terrainMarchDetailed` has no caller.
- Timestamp slot 2 ("Beam cloud block (retired)") measures two buffer fills.
- Several `GpuCloudParams` fields are unread since the v1 clouds were deleted (marchSteps, lightSteps, hgG,
  shadowMaxDistM, maxRenderDistM and others); some have been reused under new names. `cityLightBlurLod` joined
  them on 2026-10-06 (written as 0, read nowhere; its cloud slider slot 62 is free).
- The Reflect beams' light pillars (ice plates over the lit ground spots, in snow) are not modelled (2026-10-06).

- **2026-10-21** — `cloud_v2_march.comp` still writes debug view 10 (god-ray share) from `godT`, which is now always 1; the runtime test exists only to keep the march at 128 registers. "God ray range" (`clouds_v2.godray_range_km`) is still persisted and packed into `lightVol.y`, but nothing reads it.
- **2026-10-21** — `uiDangerButton()`'s `armed` parameter (the second click of a two-click danger button) has no caller passing true since Explode became a single click; the armed fill colour is now used only for the button's border.

## Documentation drift

Places where a documentation source disagrees with the code. Wiki pages follow the code; these list what the
sources still get wrong, so they can be corrected. Later passes append here.

### `CLAUDE.md` (recorded 2026-10-03)

| Section | Says | Code |
|---|---|---|
| GPU Performance Profiling | SatelliteSim writes slots 1-3 in `recordCompute`, 4 in `recordDraw` | slots 1-5 in `recordCompute`, 6 in the prepass or `recordDraw` |
| Unified scene depth | satellite points write their own range | points test at their range; no point pipeline writes depth |
| GpuSatVisible layout | fourth field is a pad | it is `meshPx`, which becomes `glareFlare` after `sat_flare.comp` |
| Occlusion: one shared depth buffer | terrain and ocean only | the half-res pass also takes the mesh distance; the quarter pass does not |
| Cloud Shadows | `cloudGroundShadow`, 12 steps | `cloudGroundShadowV2`, 20-60 + 12 steps on the v2 field |
| Cloud-light tile culling | in `cloud_march.comp`, feeding `beamCloudLighting()` | in `include/beam_cloud_lights.glsl`, called from `cloud_v2_march.comp` |
| The sea is not terrain | gate is `terrainH0 <= 0`; land cannot read 0 | gate is the water mark; land at 0 m stays terrain |
| Terrain current state | Blinn-Phong ocean glint | Beckmann glint; Phong survives only on wet paddies |
| Weak-hardware: shadow blur | 3x3 at spread 1.7 | [1 2 1] tent at one texel |
| Clouds v2 "Passes" | resolve weight 0.1 rising to 0.35 | 0.05 still (capped 0.15, scaled by altitude), 0.4 moving |
| Clouds v2 pass 16 | cirrus gives way over storms | only with the map-fed anvil shield on (default off) |
| Clouds v2 lightning | eye Sun transmittance by a 24-step march | 32 quadratic steps to 400 km |
| Clouds v2, weather cube | mip 0 has 5 km texels | about 12 km at a face centre, 5-6 km at corners |
| Clouds v2 sub-texel jitter | off in fast flight | off whenever the eye moves more than 1 m a frame |
| Clouds v2 beam shafts | integrated inside the march | a closed-form per-ray pass after the march loop |
| Terrain v2 P1 | night sky light 0.25 of the full Moon | default 0.2 |

### Shader comments (recorded 2026-10-03)

Stale header and inline comments listed in `docs/rendering/FINDINGS.md`: `cloud_march.comp`'s header describes
the v1 march; `cloud_v2_march.comp` says IGN jitter (it is blue noise) and describes `TerrainFrame.w` as the rain
rate; `cloud_v2_far.comp` says "only the low layer"; `terrain_detail.glsl` gives three erosion octaves (two),
an envelope depth pass and bisection (regula falsi); `terrain.glsl` says lake heights are "forced to 0";
`star_point.vert` and parts of `sat_sky.frag` call `moonDirENU.w` the illuminated fraction; `clouds_v2.glsl`
quotes lobe sizes for a 7 km shape period (now 1900 m).

### Found while writing the wiki (recorded 2026-10-03)

Every page follows the code. These are the sources it disagreed with.

| Source | Says | Code |
|---|---|---|
| `CLAUDE.md` photometry table | brightness 1.0, day suppression 500, mirror boost 300, moon suppression 4, pollution gain 1 | 0.93, 570, 1000, 6.6, 25 (vis threshold 0.0001, highlight 0.014) |
| `CLAUDE.md` glare | near gain 3, near range 400 km | 8.0, 21.86 km |
| `CLAUDE.md` clouds v2 | `lightning_rate` 3; fog amount/depth/density 0.6 / 250 / 0.012; `kBeamDiskCut` 1.1 | 0.53; 0.26 / 200 / 0.0013; 1.15. "Base roughness" defaults to 0 |
| `CLAUDE.md` city lights | early LOD and sprite defaults | sprite gain 4, ground 1, start 18 m/px, twinkle 4; LOD 27 / 380 / 1300 / 2000 m/px; street share 0 / 0.13; roads 2 |
| `CLAUDE.md` orbits | Walker: random phase per plane | random `u0` per satellite, no Walker-delta phasing |
| `CLAUDE.md`, schema, modding doc | KnifeEdge roll clamped to ±80°; the table omits `SunTrackingTilted` | ±10° (`legacyAttitudeGroup()`) |
| `CLAUDE.md` controls | KB enum has 8 entries; Move Fine is held; WASD boost ×10 / fine ×0.1 | 20 entries; Move Fine toggles; WASD ×6.25 (cap 0.5 rad/s) / ×1/16 (×10 / ×0.1 is Q/E); WASD is not rebindable |
| `CLAUDE.md` push constants | every struct is exactly 128 B | six are 128; `GlarePC`, `FlareSourcePC` and others are smaller (the rule is at most 128) |
| `CLAUDE.md` hardware floor | sky uses 2 storage images; ~5.2 KB shared memory | 4 (bindings 22, 23, 25, 29: the floor, unchecked by `logDeviceLimits()`); the check requires 6 KB |
| `CLAUDE.md` profiling | App writes timestamp slots 5 and 6 | 7 and 8 |
| `CLAUDE.md` slider arrays | resize four arrays per new slot | all four are sized by `kCloudSliderSlots` |
| `CLAUDE.md` sound | rain driver from `terrainFrame.w` | the rain map's centre cells in the flash buffer |
| `CLAUDE.md` Moon | the phase law feeds satellite dimming | `sat_flare.comp` uses its own linear lit fraction |
| `CLAUDE.md` "one eye" | CPU and shaders share one eye | the CPU ground is a ~18.5 km/px DEM copy; the GPU uses the full DEM plus detail (hundreds of metres apart in mountains) |
| `CLAUDE.md` SKY_LITE list | includes the aurora surface glow | that term no longer exists; zodiacal light, terrain sun shadows and the Milky Way's sea reflection are also cut |
| `CLAUDE.md` sky | ozone in the sky march | no ozone in the sky march (only cloud sun paths and the eclipse sky light) |
| `CLAUDE.md` / presets | sky TAA at render scale 1 (reads as the default) | Low and Medium use 0.70 / 0.85, so they never get TAA |
| `CLAUDE.md` terrain | "Terrain fade start (m)" | persisted and uploaded, read by no shader; "fade end" skips the march outright |
| `KNOWN_RESIDUALS.md` | Sun hour angle ~5.25 h off (no GMST at J2000); Reflect mirror 2376 m²; V2 Mini export "unmitigated" (5.81) | GMST included; 55 × 55 m = 3025 m²; the model is the mitigated one |
| `KNOWN_RESIDUALS.md`, model files | Guowang 5.82, Amazon Leo sd 0.94; V1.5 backsheet "Held out: nothing" | 5.80, 0.918; `mallama2025_starlink_v15` exists |
| `CLAUDE.md` provenance | reference models need zero unexplained parts | not enforced by code (SatModelTool prints and passes); `hubble.json` has no sources block |
| `CLAUDE.md` VisorSat | phase-matched mean 7.220 | 7.260 |
| `docs/CONSTELLATION_MODDING.md` | user data in `%APPDATA%\SatLightSim` first; mesh cap 4096; resolved types written field by field | exe folder when writable, OS folder as fallback; 256; model types written as name/model/base_color |
| schema | 1-2 attitude groups per type | the loader accepts up to 4 |
| `README.md` | Visual Studio 2022 required | CI builds with Ninja + any MSVC |
| `docs/HARNESS.md` | dated host-freeze paragraph, review numbers | history; the wiki's harness page leaves them out |

### Code comments and unused fields (recorded 2026-10-03)

- Ocean comments say: a Blinn-Phong exp-300 glint, foam = sun + 0.9 × sky reflection, waves read `pad1`/`pad2`, `kSeaChoppy` "4→2", an 8-step secant, shoaling ~200 m, 0.76 m per float step. The code has Beckmann + Smith, a diffuser, `oceanState.xy`, 3, 5 coarse + 6 secant steps, 150 m, 0.5 m. "Ocean MW refl" is on the Atmosphere tab.
- `cloud_params.glsl` calls `cityLod2.zw` unused (`.z` is the sea wave range fade). The `city_sprites.comp` push-constant comment says 48 B (it is 64), and its coloured-sign branch is unreachable. `GpuSolarSite` `params.x/.z` are written and never read. `SatelliteSim.h` names the key `terrain.solar_arrays` (it is `clouds.solar_arrays`). Three twinkle-rate comments disagree.
- `auroraGlowAt()` is never called; `aurora_ground_gain` and `auroraCloudGain` are uploaded and never read; `cloud_march.comp` mentions `auroraOvalMaskLocal` / `auroraSheetsAdd`, which don't exist.
- Knockout bit 64 (`cloud_self_shadow_cone`) is read by no shader.
- The `GpuSatLobe` comment says 48 B (it is 64). The RandomShell tumble comment says 0-1 Hz (the code scales by 0.001: up to ~0.0063 rad/s). The Potato enum comment says render scale 0.5 (it is 1.0). `MusicAnalysis.h` says the cache key is size + write time (it is size + a content hash).
- `star_catalog.h` comment names are wrong for several stars ("Bellatrix" on Canopus, "Capella" on Betelgeuse), from `tools/parse_bsc.py`'s `STAR_NAMES` table. Only the comments are affected.
- Unread JSON fields: `constellations.json` `"version"` and `reflector_targets.json` `"tech"`; `observer_spawn` is only logged.


### Recorded 2026-10-21 (wiki pass)

- **2026-10-21** — The Weather tab's slider label "Cb columns (0 = old cores)" is stale: the low layer's deep cores were deleted on 2026-10-13, and 0 now turns the tower layer off (a storm is tall congestus). `cv2_layer_map.glsl`'s comment says the CPU re-anchors past ~2000 km; the code re-anchors past 1500 km.
- **2026-10-21** — Inbox notes disagree on train deploy intervals (8 s, 12 s, 2 s, 45 s). The code is authoritative: launches.json values (Starship 45 s, fairing vehicles 30 s, stacks' own values) raised by buildBatch so members stay >= 30 m apart (Falcon 9 dispenser ~67 s, Gen1 100 s, Guowang 75 s, Qianfan ~86 s).
- **2026-10-21** — The `_comment` in data/launches.json and the `Program` comment in src/simulations/Launches.h still say crew programs draw only the rocket and its upper stage (no capsule rendezvous); crew spacecraft have flown as their own objects since 2026-10-20.
- **2026-10-21** — The cities page claimed the procedural city ran in SKY_LITE (Planetarium) with a +2.4 ms cost there; the code compiles the whole procedural city out of SKY_LITE. The terrain page said the city lights were blurred toward the map under cloud, which the code no longer does. Both corrected.
- **2026-10-21** — The audio defaults are master 0.4, music 0.7, ambience 0.7 (AudioSystem.h); the sound pages said 0.8 / 0.6 / 0.8.
- **2026-10-21** — `CLAUDE.md` still gives the SKY_LITE SPIR-V as ~199 KB; with the closed-form airglow it measures ~212 KB (budget 225 KB). The hardware-tiers page gives ~20 FPS for SKY_LITE on the reference MacBook where `CLAUDE.md` says ~55 FPS; not reconciled.
- **2026-10-21** — A comment in `src/simulations/SatelliteSimUI.cpp` says visiting spacecraft read "Re-entry" / "Glowing for"; the code gives "Spacecraft" and the phase labels. The hitch note said `hitch_check.py` runs four scenarios by default; it runs A, C and D, and B only on request with `--settings`.

## Recorded 2026-10-27 (wiki pass)

Open problems and documentation drift found while folding the notes of 2026-10-21 to 2026-10-27 into the pages.

- **2026-10-23** — The thunderstorm climatology table (`assets/textures/storm_climatology.bin`) is not shipped; the analytic model is used everywhere.
- **2026-10-23** — Cyclones: no extratropical transition look; the eyewall has no lightning share of its own; the cloud field inside a hurricane does not swirl beyond the weather bake's map swirl (the noise is map-fixed).
- **2026-10-23** — Storm surge: no bathymetry (the shelf is the land's flatness); the flood drains with the storm field (no water left behind); no drawdown on the left side; no check against a Bangladesh-scale delta; sea-level lakes behind levees (Pontchartrain) flood as sea; no UI row in Settings (Weather window Controls only).
- **2026-10-23** — Squall lines: no real shelf / arcus volume; bow echoes' rear-inflow notch and MCS remnant vortices not modelled. A neighbouring storm's forward flank can still rain over a tornado view.
- **2026-10-24** — Wildfires not yet: burn scars that outlast the fire, pyrocumulus caps, smoke in the far cloud layer or the weather bake, a Fires list in the Weather window, fire ambience, the smoke's shape by day as a towering convective column.
- **2026-10-24** — Tornado: the plume's front/behind blend keys on the cloud's mean distance, so mist near the eye can veil a funnel the mean puts behind it; the wall cloud's edges where the base's distance crosses it are hard.
- **2026-10-27** — Tornadoes in heavy rain (rain_amount 3) can be wholly hidden from the Watch (e.g. 23.3 S 33.3 E, 2036-11-23 14:05: rain rate ~1 on every side to 9 km).
- **2026-10-27** — Doc drift: `Weather.h` comments say a squall line has 4-16 towers over 100-350 km; the code makes 3-16 towers over 180-520 km. CLAUDE.md says anvils linger 35-240 min; the code is 35-70 / 45-90 / 60-120 min for air-mass / multicell / supercell and 1.5-3 h for line systems (≈35-180 min). CLAUDE.md says ~82 cyclones a year; the basin table sums to 81.
- **2026-10-27** — The surface wind at the eye (`surfaceWindAt`, rain/snow/surf) and the free-atmosphere wind field `wx::windAt` (fire smoke, fire spread) are independent fields: the smoke can drift one way while the rain at the eye leans another.
- **2026-10-26** — The "eroded top layer" some storms show is the anvil shields; its pop-in after a camera turn is the resolve converging thin frayed ice and did not change with the Sun volume, clipmap, S2 light or faint-sample skip off. Unresolved.
- **2026-10-27** — Doc drift: `cv2_storms.glsl` comments the table entry as `(list start << 4) | count`; the code packs and unpacks `<< 5` / `>> 5` (5-bit count).
- **2026-10-27** — Doc drift: `SatelliteSimWeather.cpp`'s header still says "Single frame in flight"; the storm buffer is a frames-in-flight mirror.
- **2026-10-27** — Doc drift: `cloud_v2_froxel.comp`'s header still calls the froxels an experiment and describes the deleted cascade / shaft rings; the "God rays" slider's comments and `cloud_v2_lightning.comp`'s header (Cb tower lattice) are also stale.
- **2026-10-27** — "Cb fill", "Cb spacing (km)" and "Cb sparsity" are still Weather-tab sliders and settings keys, but nothing reads them: the storm objects replaced the tower lattice and `cv2CbRole()` in `clouds_v2.glsl` is dead code (UBO `column.y`, `column3.w`, `anvil2.z` unread).
- **2026-10-27** — "Weather evolution window (h)" defaults to 0.01 h (`cv2EvoWindowH`), below its slider's 0.1 minimum.
- **2026-10-27** — Code-comment drift: `SatelliteSim.h` says "Near cirrus stride: 1 = off (the look)" and that the far-layer coverage bias "is 0" while the defaults are 4 and −0.1; `cv2_cdc.glsl` still calls the clipmap an EXPERIMENT on "the layer shadow map's plane"; the `lightVol` UBO comment names the deleted `cloud_v2_lightvol.comp`; debug view 10 (the old godray share) can no longer show anything (`godT` is always 1).
- **2026-10-27** — `wiki/rendering/clouds/march.md` (~800 lines) and `field.md` (~750) exceed the 600-line guideline; a natural split is a separate "cloud lighting" page (key light, Sun transmittance volume, ground map, scattering, sky light).
- **2026-10-24** — "Near cirrus stride" ships on (4): a dense cloud starting inside a stride is entered up to ~2 steps late; its effect in motion has not been judged.
- **2026-10-22** — The Sun transmittance volume's eye-centred 128-ray levels cannot resolve a far shadow's edge: shadows ~100 km or more away are soft, as in the structures it replaced.
- **2026-10-22** — With full-resolution clouds the lightning pass's engine-light ground term still gathers the half-res depth with the cloud grid's weights.
- **2026-10-26** — The clouds' opacity profile is written before the fog / dust march, so plumes are not composited through fog and dust by depth.
- **2026-10-27** — `rendering/atmosphere-and-sky.md` is ~694 lines and `rendering/terrain.md` ~690, past the style guide's ~600. Natural splits outside this group's pages: the Sky TAA + resolution scaling sections into their own page; "Launch sites on the ground" in terrain.md into launch-visuals.md.
- **2026-10-27** — The sea glint note says a sparkle carries "up to 50×" the cell's mean; the code (`glint *= 0.4 + 0.6 / q`, q ≥ 0.02) gives at most ~30×. The page states the code's value.
- **2026-10-27** — The single-scattering sky model still uses the midpoint-sampled `optDepth()` for the Sun's path; under a grazing path it under-counts the dense air (the root of an older class of twilight bands).
- **2026-10-26** — Not yet: satellites and the Moon are not refracted; the sea's own Sun direction is the true Sun, not the refracted one.
- **2026-10-27** — The Sun's rotation axis (corona and sunspots) is the ecliptic pole, 7° off the real one.
- **2026-10-27** — "Terrain fade start (m)" (`terrain_dist_fade_start_m`) is still persisted but unread (the terrain page keeps its "Unverified" note).
- **2026-10-22** — VisorSat's phase-curve RMS (0.349) fails its 0.3 tolerance and is reported as `known`: the Mallama 2021 table's bin means carry bright-attitude passes, and the table and MMT's own held-out tracks disagree by ~0.4 mag at the fitted geometry.
- **2026-10-22** — A Sun-altitude trend remains in the 2020 Starlink MMT replays after the Minnaert refit: VisorSat −0.22 (fitted) / −0.20 (held out) mag per 10°.
- **2026-10-22** — The app's bulk export samples SatBench's default window (Sun −18..−6°, ≥ 20°), not the benchmarks' measured ones: the calibrated V1.0 reads 6.47 there against the paper's 5.93, so an export is not comparable to the benchmark.
- **2026-10-22** — Simulated scatter is far below observed (VisorSat sd 0.44 vs 0.85; V1.0 0.21 vs 0.67): one nominal attitude at the measured, narrow geometry; there is no attitude-noise model.
- **2026-10-21** — `iridium_block1.json`'s occlusion self-test p95 is 0.239, close to the 0.25 gate.
- **2026-10-21** — Iridium flare centres are about 1 mag fainter than Heavens-Above's predictions (whose −9 at ~830 km exceeds what a 1.62 m² flat mirror can make); the predictors' attitude frame differs from the model's TRIAD by up to 0.08°, moving a flare's peak 0.3–0.5 s.
- **2026-10-21** — BlueWalker 3 replay: within ~30 km tangent height of the Sun's ray the satellite is 1–3 mag fainter than modelled (the Earth shadow is geometric, with no atmospheric dimming of grazing sunlight).
- **2026-10-27** — Doc drift: `data/benchmarks/KNOWN_RESIDUALS.md`'s "Simulation frame and precision" still says the sim's Earth rotation omits GMST at J2000; per CLAUDE.md it has been GMST since 2026-10-03. Its header still says "as of commit e61f67f".
- **2026-10-27** — Mesh glints still clamp the glare response at 4 (`shaders/include/glare_mesh_vert.glsl`) while satellite sprites clamp at 8 (`glare.vert`); the wiki states both.
- **2026-10-24** — A breakup's recorded place was measured about 8100 km from its pieces for one engine collision before the collision-place change; the change carries both objects to the event time, but no recheck of that specific case is recorded (harness `kessler poscheck` exists for it).
- **2026-10-26** — Far launch-record points still carry the round-robin record error under time warp (up to about a kilometre at 5 min/s); only meshed members are rewritten every frame.
- **2026-10-27** — Doc drift: the header comments of `src/simulations/SatelliteSimWeatherWindow.cpp` (Storms tab with "Go to" / "Watch", nearest-first lists) and `SatelliteSimWeatherCyclones.cpp` (Skip / Go to / Watch on milestones) describe the window before the one-button Watch; the Missions header still says a launch Watch lands 8 s after lift-off and that Watch tracks; the tutorial's TUT_MISSIONS card text says "the camera on the rocket" (true, but not tracked). `weatherWatchTornadoOf`'s comment says "~4.5 km off" while the code uses 3.5 km (waterspout 3 km).
- **2026-10-27** — The aerial-perspective note places its sliders in "Clouds > Rebuild experiments"; the code puts the Rebuild experiments section on the Weather tab.
- **2026-10-27** — `kHelp` (the harness's `help`) does not list `storms`, `fires`, `biome` or `refraction`, and its `shaders reload` line omits `resolve=`, `lightning=` and `weather=`; `docs/HARNESS.md` has no rows for `storms`, `fires`, `biome` or `refraction` either.
- **2026-10-27** — SatModelTool's usage message omits `--dump-json`, `--pass` and `--pass-out`.
- **2026-10-27** — The comment block above the timestamp members in `src/VulkanContext.h` still says "Single frame in flight"; the queries are per frame slot and resolved two frames later.
- **2026-10-27** — The settings key `clouds_v2.sun_volume` is still read (a diagnostic, no UI: 0 lights clouds by the light march alone), although the 2026-10-22 note says the Sun transmittance volume has no switch.
- **2026-10-24** — `hitch_check.py` fails at 1 h/s and faster in scenarios A, C and D (p99 above 50 ms); the slow frames are the GPU (`app.wait_fence` 45-70 ms), before and after the Watch-landing CPU work.
- **2026-10-27** — In storm views the remaining cost is the storms' own cloud (a hurricane eyewall's towers ~6.7 ms from 12 km, the central dense overcast and anvils 3-4 ms, the cirrus band an eye at 12 km sits in), the Maritime cluster's shield loop (~1.8 ms, set by the longest bin of a ray group), and in time warp the weather bake's one full face a frame (~1.35 ms, on faces nothing on screen reads) and the cloud march without the clipmap (+2-4 ms at 5 min/s and 1 h/s).

## Recorded 2026-12-07 (wiki pass)

Open problems, limitations, and note/code drift surfaced while folding the 2026-10-27 to 2026-12-07 inbox into the wiki.

- **2026-12-07** — Wildfires are off by default (clouds_v2.wildfire_rate = 0) because the smoke particle-to-cloud-layer path costs up to ~30 ms of cloud march and cuts blocky dark holes in clouds until the plume rework.
- **2026-12-07** — When enabled (`clouds_v2.wildfire_rate > 0`), wildfire smoke cuts dark blocky holes in the cloud deck and adds ~8 ms to the cloud march at 1600x900 (wildfires are off by default pending a plume rework).
- **2026-12-07** — Skyglow model residuals from local lighting ordinances (Flagstaff reads ~1.1 mag too bright) and the 5-km smear of the 8K night map.
- **2026-12-07** — Cloud passes run 20-25% slower in unexplained phases (~200-900 frames after report load, shader reload, or cloud setting change); dense/overcast/storm 850 km views (27-31 ms) and fast 850 km flight (36-37 ms) still exceed 25 ms at 1920x1009 on RTX 3070 Ti.
- **2026-12-07** — Holding the first sky row in the limb AP volume removes the -160-level dark limb line but leaves a +4-level step at the 111 km limb view.
- **2026-12-07** — Skyglow model residuals: local lighting codes are not modelled (Flagstaff reads ~1.1 mag/arcsec^2 too bright), the 8K night map has ~5 km smear, and the sky pass's rendered orange city glow remains a separate model.
- **2026-12-07** — Antarctica's ice-fog mask uses 1 - smoothstep(-80, -72, lat) to cover ice shelves whose DEM reads 0 m like sea; without a true sea-ice or shelf mask, open Southern Ocean water is only attenuated by the regional noise field rather than excluded outright.
- **2026-12-07** — Lightning air-glow quads extend only to the 175 m halo width around a main channel, and the pinker channel tint of strokes in heavy rain is not modelled.
- **2026-12-07** — The Weather window's world flash-rate estimate excludes the heavy-rain lightning zone source (lightning_rain_rate) because the zone map covers only the observer's reach.
- **2026-12-07** — Near a tornado (~1 km above ground, inside or near its debris and wall-cloud plume), the plume composite's front/behind split against the cloud opacity profile draws dark rectangles along the horizon and a rectangular notch in the funnel (issues 20261111_171327, 20261111_171428).
- **2026-12-07** — The merged cloud_v2_march.comp shader sits on a fragile register cliff steered by CV2_REG_GUARD; natural restructures without the guard compile to 255 registers (+2.5-3 ms at orbit).
- **2026-12-07** — With the Sun within ~2 deg of the horizon, the Sun transmittance volume's height-spaced knots (~19 km along the ray at 1 deg) let an orange glow leak through storm tower bases seen against the Sun onto deck tops in their shadow.
- **2026-12-07** — Sun transmittance volume grazing-angle storm leak: with the Sun within ~2 deg of the horizon, height-indexed knots span ~19 km at 1 deg elevation, letting an orange glow leak through a storm tower base and onto sunlit deck tops in its shadow even with time held.
- **2026-12-07** — Cloud march 255-register regime: the merged volumetric cloud march compiles to 255 registers (~+2.5-3 ms in orbit vs 128-register builds), and tested halo/hurricane approximations still compile to 255.
- **2026-12-07** — Correction note on issue_20261025_190008: its resolution text attributed concentric rings at 30 km over the Coral Sea to far-sea ripple octave banding, but measurements show they come from the known open cloud anvil contour-ring issue.
- **2026-12-07** — Skyglow model leaves residual calibration offsets from municipal lighting codes (Flagstaff reads 1.1 mag too bright) and the night map's 5-km smear.
- **2026-12-07** — Satellite-in-mirror reflections in `SKY_REFL` remain deferred and are not drawn.
- **2026-12-07** — Wildfires and wildfire smoke are disabled by default (clouds_v2.wildfire_rate = 0) pending the plume rework because active fires add ~8 ms to the cloud march and smoke cuts dark blocky holes in the cloud deck.
- **2026-12-07** — Cloud passes can run 20-25% slower in transient ~200-900 frame phases after a report load, shaders reload, or cloud setting change; dense/overcast/storm fields from 850 km (27-31 ms) and fast flight at 850 km (36-37 ms) remain above the 25 ms High-preset target.
- **2026-12-07** — Natural 128-register compilation for the merged cloud_v2_march.comp remains open without the CV2_REG_GUARD compiler-steering branch.
- **2026-12-07** — Concentric bands seen from 30 km over the Coral Sea are cloud march-step contour rings from a thin flat high deck viewed at grazing angles (pass 16 anvil-ring family), not far-sea ripple distance-octave banding (`2026-10-31-sea-bands-are-not-the-ripple.md`).
- **2026-12-07** — Sun transmittance volume grazing limit: with the Sun within ~2° of the horizon, height-spaced knots (~340 m / sin(elevation) ≈ 19 km at 1°) can leak orange light under a storm tower seen against the Sun (`2026-11-21-sun-volume-time-lapse.md`).
- **2026-12-07** — God-ray froxel volume clamps samples at the sea-level sphere (`cloud_v2_froxel.comp`), eliminating sea rings, but elevated terrain hills can still place a slice's far sample inside land (`2026-11-24-froxel-sea-clamp.md`).
- **2026-12-07** — Cyclone / hurricane block and plume-edge artifacts logged in the 2026-11-11 pass (`2026-11-11-blocks.md`, `2026-11-11-plumes.md`, `2026-11-11-tornado.md`): tornado watch visibility in dense rain and coarse flow-map block edges remain open refinement targets.


## Recorded 2026-12-09 (wiki pass)

- **2026-12-09** — The far cloud layer's darker half is bluer than the march draws it: on the tropical deck of issue 20261208_232440 the top-50% R/B is 0.89 against the march's 0.97, though the brightest tops now match.
- **2026-12-09** — Sun shadow-map limits on models: with the whole ISS in one 1024² layer a texel is ~11 cm, so a shadow edge is 4-5 px wide at 70 m where the ray-traced one is sharp; a docked vehicle's shadows come at the station's texel; a box truss the light crosses twice shades by one face's cover, not 1 - (1 - c)².
- **2026-12-09** — The cloud in front of a model uses the cloud march's opacity profile; where a texel has none (exhaust, smoke, fog) the light-weighted distance ±15% stands in, so fog thinner than that spread, and a texel mixing plume and cloud, are approximate.
- **2026-12-09** — `GpuMeshInstance::trans[2].w` (the instance's motion against the static world) is still written by `evalInstance` but read only by the forward shader paths; the deferred scene pipeline has no use for it.


## Recorded 2026-12-16 (wiki pass)

- **2026-12-10** — The yaw-steered attitude law has no rate cap: near orbit noon at small beta the bus turns about nadir at (orbit rate) / tan(beta), 6.3 deg/s at beta 0.5 deg and 1160 km.
- **2026-12-11** — The Starlink V3 fit is a level, not a shape: the rows read 6.04 / 6.91 / 6.09 at phase 0-20 / 60-80 / 120-140 deg and the model 6.62 / 6.62 / 6.52, and which surface carries the V3's light is not settled (the same lobe reads the V2 family 0.8-0.95 mag too bright; an array-back leak of 0.44% closes the mean with a worse rms). The mitigated Starmind's prediction inherits that uncertainty: 2-3 mag between the two film presets.
- **2026-12-12** — The naked-eye limit in twilight is still fainter than observers report away from the fitted point: 3.53 against 2.85 at Sun -6 deg (Schaefer's cones near their absolute threshold) and 7.09 against 5.48 at -15 deg (the model's keen eye against the observers' own night limit of about 6.0).
- **2026-12-12** — The reported 5-sigma limiting magnitude is about 0.18 mag optimistic: test stars at the limit read a matched-filter S/N of 4.2 in the exported FITS (the dust layer's extinction and the sub-pixel phase are not in the estimate). [Photo mode](../simulation/photo-mode.md)
- **2026-12-12** — Photo mode's scene render is at the window's resolution (2 to 5 target pixels per render pixel on the wide presets in a 1280 x 720 window), so ridge lines are bilinearly enlarged; a tiled render is described in `docs/subsystems/photo-mode.md` and not built. Below about half a degree of field a cloud shows the march's dither grain. [Photo mode: the GPU side](../rendering/photo-mode.md)
- **2026-12-12** — M42's inner 3 arcmin is not photometric in any line: in the 97 arcsec box on theta1 Ori C the layers hold 1.29, 2.9 and 8.9 times MUSE's H-alpha, [OIII] and [SII]. Star light left by the survey explains part; the rest is open until a second measured H-alpha surface brightness of the Huygens region settles it. Clipped cores (M42, M27, M17, M97, the SHASSA fields near 9.5 kR) are lower limits. [Nebula emission layers](../rendering/nebula-layers.md)
- **2026-12-12** — Nine H-alpha nebula fields lie where the underlay is WHAM's 1 degree beam and keep a soft edge of 10 - 90 R (Flaming Star, Crescent, Heart, Bubble, North America, California, IC 1396, Jellyfish, Cave); every layer's edge still shows as a change of texture at a hard stretch; Carina's SHASSA cut holds an unpatched CCD bleed trail of p Carinae (about 30 arcmin, up to 4700 R). [Nebula emission layers](../rendering/nebula-layers.md)
- **2026-12-12** — Nebula light gets no PSF, is not counted in the exposure's noise limit, takes one extinction value per layer, and with the underlay on every exposure rasters the whole frame (0.5 - 0.8 s on a 4096 x 4096 target). [Nebula emission layers](../rendering/nebula-layers.md)
- **2026-12-12** — Pupil PSF on the sensor: a faint star's wing is at 4-px resolution (soft spikes), the smooth wing lands only at the end of an exposure so a live viewfinder shows faint stars without it, a Bahtinov mask's outer orders stop at the wide box, and the PSF is the on-axis one over the whole field. [Telescope PSF](../rendering/telescope-psf.md)
- **2026-12-12** — The star catalogue ends at G 21 (the 1 m and Rubin presets' 5-sigma limit passes it), the fill knows nothing below a 0.9 degree tile, and smooth deep-sky light gets the PSF's core kernel only. [Deep star catalogue](../rendering/deep-star-catalogue.md)
- **2026-12-13** — The mitigated Starmind's bus pitch of 12 deg is an interim choice: 52-62% of its sightings are still brighter than the IAU limit, and only a pitch near the limb dip (about 30 deg) takes the film out of sunlight (26-28%).
- **2026-12-13** — A daylight frame's clear sky to near ground ratio is 0.167 where a real desert day gives about 0.23 to 0.28; the cause is shared with the eye view (the day map read as an albedo of 0.36 where a real one is 0.2 to 0.25, and the aerosol at an eighth of a clear day's). [Photo mode](../simulation/photo-mode.md)
- **2026-12-14** — The plume shell's four band-1 sub-pieces (needed for a dark straight-edged region seen from inside the 92-240 km band) cost +0.9-1.3 ms of the pass's 1.6-2.4 ms; reducing that is open.
- **2026-12-16** — Beam light volume: a site more than 100 km from the eye that the camera looks at gets no preference and can still lose its box (with the fade); a site's upper-air shaft above 15.5 km still switches in one frame; an abrupt change of a boxed site's own light can leave a faint trapezoid in the cloud targets for a few frames.
- **2026-12-16** — The eye's natural night-sky veil is not lit onto the ground, and the red airglow band keeps its line colour unless `photometry.eye_photo_colours` is on.
- **2026-12-16** — The eye's Milky Way is still 0.44 mag brighter than Gaia's star counts at the galactic centre (the level map's 3 deg smoothing holds it); the band's luminance was not re-baked from the star counts.
- **2026-12-16** — `hitch_check.py` scenario D (day 32 of the debris cascade) still fails at 1 year/s: p99 / max 158.2 / 252.7 ms against 75 / 100 (169.9 / 270.2 before the 2026-12-16 hitch work, which did not touch it). The cost is the Kessler mirror: its cost per record is unchanged, and the cascade holds 2.06 million records at day 65 where the worlds of late November held 0.60 million (the row passed then). Numbers in `docs/subsystems/perf.md`, "Hitch pass 5".
- **2026-12-16** — `UIRenderer::kMaxExternalImages` is 8 and nine call sites register an image lazily (3D view, Bookmarks atlas, Issue reports atlas, story event banner, Kessler tracker's globe, Lobe Explorer, Space Weather, Weather radar, cyclone-track map); `registerImage()` returns 0 once the slots are taken, so the ninth window opened in a session gets no image. Found while checking the UI page against the code; not measured in the app.
- **2026-12-16** — Live View's 768-sample meter cannot follow a frame whose light sits in thin features (the Earth's limb, the glitter path under the Sun): a faster pan still moves the reading 0.07 EV between frames at issue 20261215_203855 shot 1. An area-mean meter (cap each pixel, then average) is the open fix. [Photo mode](../simulation/photo-mode.md)
- **2026-12-16** — Live View as a whole reads about 0.5 EV under the finished exposure's as-shot display, on every surface; measured and left. Its clouds also keep the eye's colour in twilight, a little less red than the exposure's, and the city's light on a cloud takes the night conversion. [Photo mode: the GPU side](../rendering/photo-mode.md)
- **2026-12-16** — Pages over the style guide's 600 lines after this pass: `rendering/clouds/march.md` (1007), `rendering/atmosphere-and-sky.md` (966; Sky TAA and resolution scaling are the candidates to split off), `simulation/kessler.md` (787), `rendering/clouds/temporal.md` (699), `modding/constellations.md` (680), `rendering/launch-visuals.md` (664), `rendering/photo-mode.md` (660), `modding/satellite-models.md` (637), `using/features.md` (628; pictures, videos and cinematics could be their own page), `simulation/orbits.md` (613).
- **2026-12-16** — [Kessler syndrome](../simulation/kessler.md): the replay timings, memory and frame costs under "Measured behaviour" are carried from earlier bakes. `docs/subsystems/kessler.md` and `docs/subsystems/sky-events.md` still carry the 2037 figures (the storm's radiant RA 322, Dec -17.5).
- **2026-12-16** — [Meteor showers](../rendering/meteors.md) does not state the 2041 storm's radiant or entry speed: they come from `radiantEciAtTime()` / `speedKmsAtTime()` and need a harness readout (the 2037 storm's values no longer apply).
- **2026-12-16** — [The cloud march](../rendering/clouds/march.md): "the register cliff" says the guard keeps the march at 128 registers where recent entries of `docs/subsystems/clouds.md` record 255 (needs a `shaders reload` to settle); the light steps are called "equal" while the code multiplies by `kLightRatio` (not checked). [Temporal resolve](../rendering/clouds/temporal.md): the cinematic HQ export does not set the photo state, so which march rate it gets on the full-res grid was not traced.
- **2026-12-16** — [Orbits](../simulation/orbits.md): the array-floor comparison table was measured with the gen-2 mirror film on an un-pitched bus (the page says so) and the close-pair table on rings 2 km in radius; neither has been re-measured with the calibrated film, the 12 deg pitch or the 1.5 km rings.
- **2026-12-16** — Accuracy pages: `accuracy/satbench.md`'s trace section lacks the turn-refinement rows and the target's demand weight; `accuracy/validation.md` is pinned to commit `2d059d0`, before the Starlink V3 calibration (its V3 section says so). `deployment.midpoint` of `data/launches.json` is described on [Launches](../simulation/launches.md) but not on `modding/index.md`.
- **2026-12-16** — Not verified in this pass: the tab of the Twilight slider rows in [visibility](../simulation/visibility.md)'s settings table and its "Beams" subsection; "about 1.38 million satellites" on `using/getting-started.md`; photo mode's measured timings, VRAM figures and gate results (taken from the notes and `docs/subsystems/photo-mode.md`, no gate was run).
- **2026-12-16** — Drift outside the wiki, found while checking pages against the code: `docs/HARNESS.md` says the `sensor nebula` underlay nodes are a quarter face pixel apart (`kUnderlayNodeFrac` is 1/12) and names the Mitigation Lab's result key `mitigation_lab` (the code writes `mitigation`); `tools/photo/STAR_TILES_FORMAT.md`, the docstring of `tools/make_deep_star_catalog.py` and `tools/sky_tool/main.cpp` say the star tiles are not committed (`assets/stars/deep/*.bin` are tracked); `make_nebula_layer.py`'s docstring says six SHASSA objects (five are built); `docs/subsystems/photo-mode.md` still says seven presets and that the Sun's disc is not drawn; a comment in the orbital-effects code gives the vent cone as 0..1400 m (`kNearConeLenM` is 1800); `uiKitBufs_[160][96]` in `SatelliteSim.h` looks unused; `launches.vent_rim_lod` has no effect on the vent (`shellK` is 0 for vent Gaussians); `AGENTS.md` lists `photo-mode.md` at 16 KB (it is 306 KB).

## Recorded 2026-12-20 (wiki pass)

- **2026-12-16** — Behind lift-off smoke, a far cloud's top edge shows a jagged half-res staircase (a separate mechanism from the engine-light dashes; unchanged with the engine light's cloud term off). A thin bright rim also shows at the lift-off smoke's lower edge in sea haze about 20 s after a night lift-off (`docs/subsystems/launches.md`). [Launch visuals](../rendering/launch-visuals.md)
- **2026-12-20** — The near-field plume cone and particles (`orbital_fx` modes 2 and 3, `recordOrbitalFx`) are not gated by `launchPlumesDrawn()`, so they draw on Potato and Planetarium too; not checked whether that is intended. [Hardware tiers](../rendering/hardware-tiers.md)
- **2026-12-20** — Code-comment drift found in this pass: `shaders/orbital_fx.vert` still mentions "mode 3 acoustic" and "shapeKind 2=acousticShell" (the shells are gone; mode 3 is 800 particles a stage: 512 shear / skirt, 160 diverter flame, 128 sparks); the comment on `cv2SkyApBandDeg` in `SatelliteSim.h` says the band is at least 1.5 tiles where the code holds 3.5.
- **2026-12-20** — [The cloud march](../rendering/clouds/march.md) "Slot allocation" gives the beam box rank as summed irradiance / (1 + (d/150 km)²) and omits the near-site factor 1000^(1 − smoothstep(50, 100 km, d)) that [Reflectors and beams](../simulation/reflectors.md) documents. [Atmosphere and sky](../rendering/atmosphere-and-sky.md): "In the horizon band, the per-pixel loop stops ..." applies only where the per-pixel loop runs (limb volume off, or above 1000 km).
- **2026-12-20** — `data/instruments.json` and `data/dso_catalog.json` ship next to the exe but are not in [Modding](../modding/index.md)'s file table.

## Recorded 2026-12-31 (wiki pass)

- **2026-12-31** — The phone version's open faults: scattered small cumuli are missing or clumped and a deck's inside is paler than the desktop's; a cloud hides a light beam in front of it; notches of a few pixels come and go at a storm's top edge seen flat from about 75 km; a storm's sunlit side seen from beside it is grey with white outlines. The cause of the S22's rare two-second stops is not known. [The phone's picture](../rendering/phone.md)
- **2026-12-31** — The browser version on itch.io stands in a frame of itch.io's page, so a reload or restart there does not free the old page's memory; only a fresh tab does. The phone version is measured on one phone, a Galaxy S22 with Chrome. [The browser build](../development/web.md)
- **2026-12-31** — The exact seconds of the Sun's Fury's first collision, 10% and 50% windows are not measured on the shipped prebake `suns_fury_6bb1aa81d13975e1.pak`. The dates in `docs/subsystems/kessler.md`, `docs/subsystems/sky-events.md`, `event_windows.satcmd`, `event_banners.satcmd` and `kessler_collision_closeup.satcmd` (2041-05-29 03:01:15, 2041-08-14 00:08:35, 2041-10-01 00:04:32) belong to the pack before it, `suns_fury_0ffa6f34664e54f3.pak`, baked without Starcloud and the 45 000 added mirrors. By the bake's own counts the new 10% falls between day 45 and day 100 and the 50% between day 100 and day 163. [Kessler syndrome](../simulation/kessler.md)
- **2026-12-31** — False towers and pits in the elevation tiles stay when a tile's edge cuts them. A real wall steeper than the test's limit would be taken down with them; none has been seen. [Streamed ground](../rendering/streamed-ground.md)
- **2026-12-31** — Inland ground in Greenland and Iceland stands some tens of metres too high, because its heights are over the ellipsoid. The clouds' shadowing by terrain and the weather cube read the built-in elevation, not the streamed one. [Streamed ground](../rendering/streamed-ground.md)
- **2026-12-31** — Narrow city waters that the built-in water map does not know (Victoria Harbour, the Bosporus) are drawn as ground. [Cities](../rendering/cities.md)
- **2026-12-31** — "Fine city lights" costs about 1 ms more in wide night views from orbit. [Cities](../rendering/cities.md)
- **2026-12-31** — Live View in photo mode shows no points mirrored in water; the finished exposure does, with one wave slope for the whole frame. [Photo mode: the GPU side](../rendering/photo-mode.md#reflections-in-water)
- **2026-12-31** — Live View draws a rocket's exhaust trail in twilight several times too bright: 4.7 times the exposure in one case 1200 km away. The trail is part of the eye's cloud image and has no conversion of its own. [Photo mode: the GPU side](../rendering/photo-mode.md#converting-the-eyes-frame-to-physical-light)
- **2026-12-31** — Open in photo mode's eclipses: the Moon's earthlit face is about twice as bright as measured ones, and clouds in totality were not checked in a cloudy scene. [Photo mode: the GPU side](../rendering/photo-mode.md)
- **2026-12-31** — A pale outline stays round dark clouds in front of blue sky: one distance per half-resolution texel serves both. [Resolve and far layer](../rendering/clouds/temporal.md#the-resolved-depth-and-air-split)
- **2026-12-31** — With the Sun just below the horizon the sea under a deck is lit too strongly, and some storm flanks turn a false red. [The cloud march](../rendering/clouds/march.md)
- **2026-12-31** — Recorded storms: some broad sunlit faces of old anvils are smooth, and the library holds only three recordings (no supercell of its own). Towers: undersides look bluish and pale, and the type has no anvils. [Storm types](../rendering/clouds/storms.md#storm-types)
- **2026-12-31** — Faint contours stand beside some edges of flash-lit cloud. [Weather, rain, lightning, fog](../rendering/clouds/weather.md#lightning)
- **2026-12-31** — Haze by place is off because thin clouds in heavy haze get light rims, and its amounts are about half the measured ones in Delhi, in Moscow and in the smoke Augusts of Montana and Idaho. AERONET's terms ask that the sites' investigators be told of a use of their data; nobody has been contacted. [Atmosphere and sky](../rendering/atmosphere-and-sky.md#media-and-the-suns-path)
- **2026-12-31** — The Weather window's Controls tab still has the rows "Haboobs (x)" and "Haboobs as cloud", which do nothing since haboobs were retired, and the cloud march still carries their code behind specialization constant 3.
