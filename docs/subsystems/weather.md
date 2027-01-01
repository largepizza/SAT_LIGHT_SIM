# Weather objects, lightning, weather evolution

Storm objects (towers, shields, squall lines, MCSs, cyclones, tornadoes, surge), biome map + wildfires, haboobs, the Weather window, lightning + thunder, weather-cube evolution.

Part of the subsystem notes (`docs/subsystems/`, map in `AGENTS.md` §4). Moved verbatim from
`CLAUDE.md` on 2026-11-03. Do not read this file whole: `python tools/outline.py docs/subsystems/weather.md`
lists its sections and topics with line numbers. New notes go next to the section they belong to.

## Storm objects, wildfires, haboobs and the Weather window (from "Subsystem: Clouds v2")

- **Storm OBJECTS (2026-10-22/23, branch `weather`, `.plans/WEATHER_EVENTS_PLAN.md`):** the towers are no longer a
  lattice over the map's Cb regions (continent-sized alleys of anvils) but storms spawned by `wx::Catalog`
  (`Weather.h/.cpp`): hashed per (equal-area cell, 30-min bin) at a flash-density climatology (`StormClimatology`,
  analytic until the LIS/OTD table is baked) x the map's moisture, x5 per flash at sea; kinds air-mass / multicell /
  supercell with their whole lifecycle fixed at birth, so every storm is a pure function of sim time (warp, reverse,
  bookmarks). They live in the MAP frame (cv2Drift) and ride with it. Each frame `updateStorms` (SatelliteSimWeather.cpp)
  uploads the towers alive (`GpuStormTower` = `CV2Tower`, 48 B; strength = the lifecycle, a weaker tower is SHORTER)
  and an open-addressed hash of 256-per-face cube bins (each tower listed in every bin its reach touches — only those, since
  2026-10-27: `clouds_v2.storm_index_tight`, see "Weather perf pass" under GPU Performance Profiling) into
  `stormBuf` (device-local host-visible; with frames in flight device-local and mirrored, its device copy zeroed by a
  `vkCmdFillBuffer` at creation: the boot's weather-cube bake reads it before the first mirror flush, and VRAM left by an
  earlier process once looped that bake past the 8-s TDR, 2026-11-17): march binding 26, beam occlusion 10, lightning, cdc. `cv2ColumnSigma` loops
  over its point's bin; lightning flashes only from them. Settings `clouds_v2.storm_objects / storm_frequency /
  storm_life` (Weather tab "Storm objects"); harness `storms`, `storms go`, `state` -> `weather`; `tools/weather_tool`.
  **How many storms, and what they cost (2026-11-22, wave c23).** `storm_frequency` 0.18 (the default) keeps 177 storms
  alive worldwide and 18.6 flashes a second (`weather state` -> `world_flashes.per_s`, 2036-07-10 05:30 UTC); 0.30 gives
  268 and 28.8; 0.45 gives 403 and 42.8, the world's rate (44-46 a second, ~2000 thunderstorms at once). The cost grows
  with the count, almost all of it in the cloud bucket: live GPU at 1920x1009, defaults, 2 interleaved reps a side, from
  0.18 to 0.30 / 0.45: on the ground under a supercell region 39.99 -> 40.78 / 42.06 ms, at 10 km 30.45 -> 31.09 /
  31.41, at 540 km over New Guinea at 14:30 local 49.94 -> 51.25 / 53.23 (+0.6-1.3 and +1.0-3.3 ms). Over the +0.5 ms
  budget everywhere, so the default stays 0.18 (sheet: `qa/waves/20261122/evidence/c23/storm_frequency_sheet.png`).
  **A storm brings its own cloud into the weather cube** (2026-10-23, issue 20261022_233857: a supercell in near-clear
  map air rained from nothing under its anvil; from above, anvils on bare ground). `cloud_v2_weather.comp`
  `stormStamp` (binding 4 = `stormBuf`): within each tower's ENVELOPE (`cv2StormEnvRadius` = reach + max(40 km, 0.8
  reach)) a broken cumulus field thickening toward the tower (congestus within "Storm cumulus reach"), a stratiform
  raining deck under the anvil's forward flank (type ~0.15: the low layer thickens it), rain there, and a clear moat;
  "Storm cloud field" `storm_field` 1 / "Storm clear moat" `storm_moat` 1 (slots 323-324).
  **The moat** (2026-11-10, issue_20261110_185127 "Storm moats", worktree storms): a ring from the edge of the storm's
  cumulus (Rf = 1.15 Rc + max("Storm cumulus reach", 0.5 Rc)) out "Storm moat width" `storm_moat_width_km` (12),
  its outer edge feathered over "Storm moat feathering" `storm_moat_feather` (0.6) of the width (>= 1.5 km), round
  the share "Storm moat frequency" `storm_moat_frequency` (0.5) of the storms (the DOMINANT tower's seed hashed:
  role > 0.9, so one draw per storm; slots 568-570), x "Storm clear moat". Such a tower's reach (`SatelliteSimWeather.cpp`,
  the GPU tower's c.x; not a cyclone's) covers the ring, or the march's walk stopped at the old reach and every width
  looked the same. (Gating the moat on a spreading anvil, anvilK x "Cb flare" > 1.02-1.15, removed it from every storm of
  the report: tried and dropped.) The same ring in two places: the bake lowers
  the low field's coverage over it, and the march's mid layer gives way over it (`cv2StormGeom`'s `storm`, which
  `cv2Field` cuts the mid layer by). The bake's push constants are full (128 bytes): width, feathering and frequency
  ride packed in the high parts of `storm.y`, `storm.w`, `storm2.y` (`SatelliteSim::weatherEvoPC`). The RINGS of the
  report were not this moat (it was 0): the mid layer gave way out to 0.6-1.0 of each tower's whole reach (its anvil's,
  ~50-80 km), and from orbit at a low Sun every storm stood in a dark annulus of the low field's shadowed cumulus where
  the orange mid deck had been cut (knockout: `mid_amount` 0 removes the rings with the deck; `storm_field` 0 and
  `cb_cumulus_reach_km` 0 leave them). The mid layer now gives way only over the towers (1.15 Rc), and past them only
  where a storm has a moat.
  Invariants: (1) the bake reads a SECOND index (envelope bins + its own tower copy, `kStormEnv*`, declared only under
  `CV2_STORM_ENV`) that the march never reads: listing towers to their envelope in the march's index would multiply
  the column search. Built only on a frame the bake runs (`buildStormEnvIndex`, ~1-2 ms; every frame it cost +2 ms).
  (2) The low cloud reads the cube through the FLOW (`cv2FlowDisp`, up to hundreds of km), so the envelope copy's axis
  is the tower's FLOWED position (a double CPU replica of cv2FlowDisp: keep it in step), or the field lands beside the
  storm. (3) The cube re-bakes a face at most 45 s behind with storms stamped, and every face after a jump of > 15 min.
  The rain core under a dominant tower is its body (it was an ellipse 2.5x longer downwind, under the anvil, where
  there is no cloud below). Cost: within noise at 1 h/s (bake), 128 registers.
  **Drawn through the cumulus field (2026-11-04, `clouds_v2.storm_unified` 1; clouds.md "Storms through the cumulus
  field"):** the towers and the shield's plate are a margin `cv2StormGeom` hands the low layer, carved by its billow lobes
  and erosion; everything below (catalog, strengths, heightCap, spread, shield age, rain core, lightning, the weather
  stamp) feeds that geometry unchanged. The shield's thin outer veil stays cv2AnvilSigmaP's, as thin ice.
  **Anvil SHIELDS (2026-10-23, issues 20261023_002905 / _001522):** every storm has one (`wx::Shield`, `Catalog::shieldsAt`;
  `CV2Shield` 64 B + its own index of 128-per-face bins (64 until 2026-10-27; the count is `cv2ShieldHead.y`; the bake's
  envelope copy keeps 64), `cv2ShieldAt`, between the tower list and the env block of
  `stormBuf`): a capsule from 0.3 rA upwind of the anvil-reaching towers' heads (strength-weighted) to L downwind (L grows
  at 0.6 x the storm's `upperWind` to 45 / 90 / 160 km by kind), radius rA (the head) growing to 1.15 rA + 0.25 L. Its
  strength rises over the "Anvil formation time" after a tower first passes 0.42 (`TowerSpec::anvOn`, precomputed at
  birth) and LINGERS `Storm::linger` (70-240 min by kind at the default "Anvil decay time", drawn after the towers' Rng
  draws so every storm's towers stayed as they were) after the last falls below it, drifting at 0.8 x upperWind, thinning (thick x 0.4, density x 0.5) and fraying (`age01`): orphan
  anvils turning into cirrus. `Storm::life` includes the linger (`kMaxLifeS` 8 h); the spawn rate is calibrated on the
  towers' life alone, so storm counts are unchanged. `cv2AnvilSigmaP` reads the shields instead of the map's cumulonimbus
  typing when storm objects are on (`cv2ShieldsOn`: `cv2ShieldHead.y`): fed by the map, shields stood over regions with no
  tower ("stranded anvils"). Its outline is frayed by the cluster fBm (x6-7.5: that field only spreads +-0.06) and the
  storm lobes at 1x and 3x, the factor floored at 0.8 so the outline never passes the 1.6 radii the shield is binned to (the
  capsule's clean profile drew white pills from orbit), and `presA` is 0 at its 0.05 cutoff (it kept 2% there: at Anvils 8
  a view along the edge drew a hard arc). The user's anvil tune is the default (Anvils 8, thickness 3.7 km, hang 0.87 km,
  puffiness 0.45, lift 230 m, head lobes 0.12, lobes 0.37, waist 0.89, overshoot 0.14 km, storm erosion 0.24).
  **Storms billowy, not pitted (2026-11-08, the user: intense weather "extremely spikey and eroded ... more intensive storms
  are more billowy and continuous"):** "Storm cumulus fine lobes" 0.5 -> 0, "Storm bubbles" 1 -> 0.5, "Storm erosion"
  (share of the erosion kept on deep convection) 0.24 -> 0.04: the towers' surface is the storm-scale lobes' big billows
  instead of a pitted crust of cumulus-scale lobes, bubbles and erosion (ITCZ report 184711; 0.57 ms faster there). Tried
  first: the storm share's profile round the towers (stormProx into sK: smooth vertical slabs, the coarse cells extruded)
  and more cumulus top headroom near storms (no visible change).
  **Hurricanes as one storm mass (2026-11-08, branch `weather-salvage`; weather-v2's "removal of the top layer and insistence
  on just modifying the noise", which the user found "tremendously better"):** the CDO is no plate shield
  (`Catalog::cycloneShieldsAt` emits only the cirrus deck). The plate and everything only it read were RETIRED the same day
  (the user: "we do not need to maintain things like the old plate"): the CDO swirl texture in cv2ShieldAtR (a shape-volume
  read), the top smoothing in cv2FieldLow, the swirl ridges on its margin, "Hurricane top smoothing / streaks / density"
  (slots 522-524, ciHu.zw, ciHu2.x now 0) and the brief "Hurricane CDO plate" (547). Every view of the baseline 0.9-2.6 ms
  faster (code size; the march stays at 255 registers), report 172424 shot 2 -8 ms (harness_runs/salv_after3 vs _after2). (1) The bake types the
  CDO 0.95 (cloud_v2_weather.comp, its own share: gCycDeck carries "Storm cloud field", which at the user's 0.65 left the type
  at ~0.7). (2) Where the type passes congestus the low field draws ONE storm mass (`sK`, "Storm mass" `storm_mass` 1 =
  cv2.column.y, slot 548; ported from weather-v2's continuous storms): tops to 0.8 of the span from the tower noise (cluster
  Perlin at 1/16 and 1/4 period + coarse cells), shoulders 0.15-0.28, strong cores to the top (capS), no cumulus headroom,
  cells a mip coarser, lobes x (1 + 2 sK); the far column takes full cover and strength. Erosion stays the storm's (v2's
  full cumulus erosion read "spiky and eroded"). (3) Its top is an ice SHEET in the high layer (cv2HighSigma, v2's anvil
  sheet): just under the tropopause, 400 m + "Anvil thickness", lumpy below and above, dense (0.012), lit as cloud
  (gCv2AnvK off f.thin); its share is ANALYTIC from the cyclone list (`cv2CdoShare`: out to 0.7-1.1 CDO radii warped by
  the regime noise and the cluster Perlin, open at 0.9-1.5 eye radii, x intensity) -- read from the map's type it was a
  blocky slab with no eye. GPU: report 172424 shot 2 37.6 ms, from 350 km 47.2 (plate: ~39 / 49). March 255 registers.
  **The CDO filled, its eyewall and its sheet's edge (2026-11-08, issue_20261108_173906):** (1) THE MASS REACHES ITS TOP.
  With the Cb columns on, cv2LowA's storm-target block (`if (colOn)`) capped every Cb-typed region at the cumulus top
  (~4 km) away from a tower and at "Storm cumulus top" (7 km at the reporter's settings) within reach of one, AFTER the
  storm share had set the tropopause, and the early out `stormProx <= 0 && q.h > hTypB` (the CPU's anvil3.zw bound, which
  has no storm mass in it) clipped it at ~5 km: the CDO's interior was flat mesas at 4-7 km under an empty 7 km to the
  sheet. Now the storm share re-takes its own top after that block, and near a cyclone's CDO (1.6 CDO radii + 50 km of
  `cv2Cyclones[i].a`, looked up only for samples above the bound) the bound is the Cb top + 4 km. The mass's towers
  now reach their cap, 0.8 +- 0.1 of the span (the 16-km cluster octave and the coarse cells, met by a smooth min; a hard
  0.8 drew one flat plain under the sheet), ~11-14 km: the report's shot 2 eye (12 km) is inside cloud, from 8 km too.
  (2) THE EYEWALL is the storm mass, not the 18 tower objects: within 0.5-1.2 radii of maximum wind of the eye's edge
  (`eyw`, x the eye's grown share `smoothstep(0.2, 0.6, eyeR / 0.45 rmw)`, x "Hurricane eyewall" hurricane.y, slot 557) the
  span rises 4 km and every cell is a tower (cellsC + 1.5 eyw: the tower noise saturates); the eye is cut in 3D as a
  STADIUM through covT (1 unit of coverage per 2.5 km inside it), radius 0.85 eyeR at the base to 1.2 at the top, x (1 +-
  0.22) of the cell and cluster noise plus a height wave (`sin(h / 1.7 km + 40 ce.a)`): fluted, bulging walls, stretched
  cumulus, sloping out as the real eye does. The sheet's hole opens over 1.1-1.6 eyeR so the wall's top stands inside it.
  The ring's tower objects (`Weather.cpp cycloneTowersAt`, role 1) fade out of the march's copy by the same share
  (`SatelliteSimWeather.cpp`, the GPU strength x (1 - k), unlisted at k >= 0.98); the bake's envelope copy keeps them,
  so their rain, stamp and lightning stay. Their columns stood in the wall as separate cylinders with flat heads.
  What is left of a ring tower in the march is drawn to 0.8 of the Cb's height (`kCycWallCap`, the march copy's
  `cv2TowerHeightCap` in c.w; 2026-11-15, issue_20261115_154546 "Hurricane eyewall cloud poofs"). This puts its top ~3 km
  under the CDO's lid, with no flared head and no overshoot swell (cv2StormGeom's `full` is 0 at hK 0.8). Fading the strength
  alone did not lower the tower, because the height saturates at strength 0.6. At a partial share (the reporter's eyewall 0.56
  x storm mass 0.62 = k 0.34) the ring's heads reached the lid and swelled through the plate: four bright 20-40-km mounds
  round the eye from 69 km (debug view 7: red, the low/storm layer, over the blue CDO). Measured at the shot (settled,
  1920x1009): the mounds are gone. Outside them, at matched EV (auto-exposure moved -0.37 EV with the bright mounds gone),
  the frame changes by mean |d| 1.70 (their long low-Sun shadows on the plate), against a 0.15 noise floor. GPU total is
  27.2 -> 24.6 ms. The eyewall seen from inside the eye at 6 km changes by |d| 1.2. The bake's copy is unchanged.
  (3) THE SHEET'S EDGE AND SWIRL ("Hurricane sheet swirl" hurricane.x, slot 556; `cv2CdoShare`): on the bake's own main
  arms (same phase as stormStampFinish) the outline reaches out along each crest (u x 0.75, to ~1.45 CDO radii) and is
  notched between them (x 1.3); its outer ~40% frays into 3n + 1 streaks wound tighter (lr / 0.6 tanP), their phase moved
  by the outline's noise (breaks); the top rises and falls 140 m along a 12-band spiral (lr / 0.45) with the noise in its
  phase (`gCv2CdoRip`). From orbit the CDO is a spiral with arms and frays, no longer a round disc.
  **The low field's ramp, its smoothing and the eye's bowl (2026-11-10, hurrshape; issues 20261109_184510 "Hurricane low
  clouds", 20261109_184650 "Odd cloud shapes in hurricane eye", 20261105_232743 shot 2; the user: "turn down erosion on hurricane
  cumulus clouds; make the lower part fuller and smoother, rising towards the eye wall, where it meets the upper disk").**
  Attribution at 184510 (11.9 km, ~3 RMW out under the CDO): the canyons and fluted columns were the storm mass's tops from
  its 2D tower noise (shoulders 0.15-0.28 of the span, towers to 0.8): every column a cell outline extruded, with clear air
  from ~4-8 km up to the sheet; "Storm erosion" (0.04 there), "Storm puffiness" / "tower height" / "fullness" and the
  cumulus lobes did not change it, "Storm mass" 0 left a flat low deck under an empty gap. Now (cv2LowA, "THE HURRICANE'S
  RAMP", one pass through the cyclone list shared with the eyewall): (1) hR = 1 from the eyewall to one RMW past the eye's
  edge, 0 at 0.9 CDO radii; the mass's top T is the ramp 0.35 -> 0.97 of the span (sqrt(hR)) with the tower noise kept
  above it at 1 - "Hurricane smoothing", and the coverage closes (+smoothstep(0, 0.4, hR)): one deep cloud rising to the
  sheet's base at the eyewall ("Hurricane fill" `clouds_v2.hurricane_fill` 1, hurricane.z, slot 600). (2) Within 1.3 CDO
  radii (hW) "Hurricane smoothing" (`clouds_v2.hurricane_smoothing` 0.7, hurricane.w, slot 601) takes the lobes x (1 - 0.6
  k), the erosion x (1 - 0.8 k) and the shallow cut-through x (1 - k): the outer bands' cumulus are calmer too; outside a
  cyclone's reach nothing changes (a fair-weather view on/off differs 1.24 levels mean, its own repeat 1.41). (3) THE EYE
  AS A BOWL: the bake clears the map in 2D only over 0.45-0.8 eye radii (was 0.7-1.15: the wall was that 2D edge
  extruded, the "slabs"); the low field clears any cloud inside the eye radius through covT (1 unit per 1.5 km, gentle
  +-12% noise, whatever "Hurricane eyewall"), and the wall is the mass's top capped by hE = smoothstep(0.7, 1.5 eye radii):
  ~0.16 of the span at the eye's edge rising to the full top, a stadium. The old cut (radius 0.85-1.2 eyeR with height,
  +-0.22 from saturated noise and a 1.7-km height wave) drew terraced shelves and vertical slabs. Measured (RTX 3070 Ti,
  1920x1009, interleaved base/new march + cdc SPVs, 3 reps, 255 registers both): 184510 shot 1 GPU 29.5 -> 18.9 ms (cloud
  march 22.3 -> 11.0: the filled column goes opaque in a few steps), 184801 (the eye from above) 56.8 -> 46.0 (47.7 ->
  37.7), 172424 shot 7 (orbit) 37.8 -> 37.4. High-pass energy of the low cloud (|I - blur3|, lower 2/3 of the frame) at
  184510 shots 1 / 2: -42% / -57%. From inside the CDO below ~13 km a camera is now inside cloud (a real CDO is).
  **THE EYE'S FLOOR (2026-11-11, hurrlook; issue_20261111_165853 "Parameter to control hurricane eye clearness").** The
  covT cut clears the low field's coverage inside the eye radius, but a ~600 m floor deck stays across the eye whatever
  the coverage (covT at 1/50 per m instead of 1/1500 left it, capping the mass's top at 0 left it; a `return false` at
  eyeM < 0 cleared it). "Hurricane eye cloud" (`clouds_v2.hurricane_eye_cloud` 1, `hurrlook.x`, slot 608) gates that
  return in cv2LowA cell by cell (0.5 + 0.5 x the clamped cell + cluster noise nE uses > 1.15 x - 0.075): 1 never
  returns (the base exactly), 0.5 drops the floor over the weaker half, 0 clears the eye; the stadium wall (outside
  the eye radius) is untouched. 165853 shot 1 (1600x900, r = 150 px round the eye): mean luminance 175 / 156 / 91,
  cloud share (not sea-blue) 0.999 / 0.886 / 0.195 at 1 / 0.5 / 0; at 1 the A/B against the base SPV differs 1.3
  levels mean, under the base-vs-base 1.6-5.8. Under the eye (165715) the floor deck opens to the eyewall and the CDO's
  inner edge at 0. March 128 registers, binary 696320 -> 700800 B.
  **The cyclone flow map (2026-11-10, flowmaps; issue_20261109_184801 "Hurricane rotation", 20261106_172424 shot 7, 20261105_232743
  shots 1 and 3; `clouds_v2.glsl cv2CycFlowAt`, `cloud_v2_resolve.comp`, `SatelliteSimWeather.cpp`):** the cloud TEXTURE round a
  tropical cyclone turns about its centre and rides with the storm, while the weather cube's stamp (the bands, the deck, the
  eye: the storm's envelope, quasi-stationary in its frame) stays put and the texture streams through it, as the cloud
  elements of a real rainband stream along the band. `cv2Field` evaluates the displacement ONCE per sample and folds it into
  `q.rSeaE` / `q.seaProjE` (undrifted), so every layer's noise read (cells, cluster, shape, storm and detail volumes, the mid
  layer's, the sheet's lumps) takes it with no state of its own: held as a global across the layers, with the loop inlined
  at five read sites, the march compiled to 255 registers (+13-23 ms); folded into q it is 128, as the base (binary +7 KB,
  spill +16 B). (1) The rate: a modified Rankine vortex, vmax / rmw x "Hurricane rotation" (`clouds_v2.hurricane_rotation`,
  0.6, slot 560) inside the radius of maximum wind, x (r / rmw)^-1.5 outside, to 0 over the outer half of the bands' reach;
  cyclonic (counter-clockwise in the north). (2) A rotation by rate x time winds up without bound, so it is a flow map like
  the cirrus fibres' (`cv2CirrusFlow`): two phases half a window apart, each a rotation by the rate x its own age, renewed
  in turn; the window = "Hurricane flow winding" (`hurricane_flow_turns`, 0.25 turn, slot 561) over the rate at the RMW,
  clamped 5 min .. 2 h, its clock integrated per cyclone on the CPU (`cycFlowPhase`, `CV2Cyclone.e.x`: the record grew a
  fifth row, 80 B) and the renewal staggered by a smooth field of (angle, ln r) in the storm's frame so no ring or disc
  renews at once. Within the blend (`hurricane_flow_blend`, 0.12 of the window each side, slot 562) the phases are DITHERED
  per ray (the pixel-and-frame hash `cv2ShapeUseB` uses) and the resolve's history averages the rays into the cross-fade: a
  density blend costs a second field evaluation at every sample in the band, and a blend of the two ANGLES turns the
  texture backward through every renewal; and the winding per window is small and the blend narrow because two phases
  half a window apart are two copies of the texture turned by half the winding -- dithered together, a double exposure:
  at 0.75 turn / 0.2 a sector of the CDO's top was smeared along arcs in every settled view (the first cut). The occupancy clipmap's bake picks the phase per bake POINT (`CV2_FLOW_POINT_DITHER`)
  so a cell covers both; the other bakes take the dominant phase. (3) The STORM LOCK: the noise frame drifts with the map
  (`clouds.drift_rate`) and the storm follows its own track through it, so the clouds slid through every storm at ~25 m/s
  (232743 shot 3); within the reach the texture is dragged with the centre (`e.zw`: Rz(drift) x its track velocity + the
  drift under it, east / north at the centre), as far as the fade band's shear stays under ~0.5 (`lockK`), plus a jitter per
  renewal (<= 0.12 CDO radii) so a stationary storm does not show the same unwound clouds every window. (4) The resolve
  reprojects the rate's and the lock's motion for the cyclone the eye is deepest in (`cv2.flowA` / `flowB` / `flowC`,
  `fillCloudsV2Params`): the point that shows this cloud now showed it turned back and shifted back last frame. (5) The
  sheet's ripple turns with the content (`cv2CdoShare` recomputes the turn locally: a few flops on sheet samples, not a
  register the march pays for), and its lumps (`lmp`, now read before the sheet block) raise and lower the top by 400 m x
  their value so the turn shows from above, where the thick sheet's density does not; the lumps' period follows the CDO's
  radius (x0.7 .. 1.6 over 100 .. 400 km) with a second read at a third of it (232743 shot 1 "repetitive, size is not a
  factor"). (6) Two causes of "the arms teleport" that were not the rotation: the bake read the arms' ragged texture
  (`tex`) at the map direction, so the storm moved through it at ~25 m/s and every outline was re-cut by unrelated 5-40 km
  cells (now read at the centre + the offset: it travels with the storm); and with "Hurricane main arms" at 0 (auto) the
  count followed the moment's vmax, and `floor(arms + 0.15)` stepping as a storm weakened re-placed every arm-cirrus
  capsule and band tower in one frame (at 827 km, 1 h/s: arm-sized patches switching at the same sim minutes with the
  rotation off, the clipmap off and the cube's rect bake off) -- the auto count now follows the storm's PEAK wind. Perf
  (RTX 3070 Ti, 1920x1080, A B interleaved in one app alone on the GPU, 3 reps of 60 frames, no pre-waits; the first
  A/B on a shared GPU read +0.5-0.7 ms and was wrong): cloud march +4.6 and +4.1 ms over the eye from 46 km (184801,
  47.6 -> 52.3, 47.2 -> 51.2), +2.8 and +9.9 ms over the CDO from 61 km (232743 shot 1; the base itself moved 58.3 -> 62.7
  between the runs: the post-reload regime), +0.8 and +1.1 ms with no cyclone in view (125245 from 650 km); 128 registers on
  every reload. OVER the wave's +0.5 ms budget: the per-sample loop (a cross, a length, three sines, sin / cos, the hash)
  runs at every field sample inside a reach, and in a hurricane view that is every sample; "Hurricane rotation" 0 returns
  it to the base's cost (the loop's first test). A cheaper form (the stagger without atan / log, inversesqrt for the
  profile, the lock share on the CPU) did not move the number: the remaining cost is the loop's existence per sample. The
  next step would be one evaluation per ray or per coarse step (the displacement varies over ~10 km), not per sample.
  The artifacts gate (`artifacts.py`, hurr_eye / hurr_orbit / hurr_top, 1x / 1m / 5m; the after run under the 2-second
  settle cap, so its lag reference is not converged): the eye view's lag16 6.9 -> 10.8 % (1x), 9.7 -> 11.6 (1m), 9.5 ->
  11.3 (5m) and grain 1.0 -> 1.2 (the eyewall turns 25 deg a frame at 5 min/s, which the sparse-block history cannot
  hide); the orbit view's lag16 0.75 -> 0.56 (1m), 1.7 -> 0.95 (5m); the top view's lag16 0.9 -> 0.02 (1x). The 827-km
  1 h/s change curve: spikes at 5.9 / 4.8 / 5.3 x the median on the base (frames 18, 78, 212) -> one at 3.5 x (frame 78).
  Measured turn (250 km straight down, 5 min/s, polar cross-correlation at 1.1-1.6 RMW): 5-8 deg counter-clockwise per
  5 min (the rate predicts ~16; the history smears the rest); at 4-6 RMW the sheet is featureless under a noon Sun, so
  nothing can be tracked there. **Round 2 (the same day):** the march computes the displacement ONCE at its main sample
  (`CV2_CYC_EXTERNAL`, as `CV2_ORO_EXTERNAL`) and the light march's samples of that step reuse it (it varies over ~10 km;
  the light steps are within a few km): the loop ran in every inlined cv2Field, 12 light samples per main sample. The CPU
  counts the cyclones whose reach meets the view's cap (`flowP.w`; the eye's horizon + 6 deg): none, and the march does
  one uniform test per sample. THE TIME-LAPSE FADE: past ~2 deg of turn a frame at the RMW (1 h/s gives ~10; 5 min/s 0.8)
  the rate fades to 0 over 2-8 deg, smoothed over ~10 frames (`cv2FlowFadeS`): a turn the frame rate cannot resolve is
  not shown, the storm lock stays; the resolve's window keeps the unfaded rate so its lock share matches the upload's.
  A ray runs the loop only when a vortex's reach comes near its shell segment (`cycNear`, the two ends' map directions
  against the reach + the segment's span), and the displacement is evaluated at every main step of the march (not held for 1 km of the ray: see "Held for 1 km" below). SUPERCELLS: each
  supercell's dominant tower is appended to the cyclone records as a MESOCYCLONE (`cv2CycHead.y` counts both; the
  hurricane consumers read `.x`): the same vortex on a 2-3 km RMW at 20-35 m/s (~a turn in 6-10 min), reach 5 RMW, no
  storm lock, the nearest to the eye in the records left; the wall cloud and the base turn under the updraft. Its centre
  is the tornado's place (`stormMeso`; "One place for swirl and tornado" below), and it winds up and down with the trunk there.
  ROUND-2 NUMBERS (A B interleaved alone on the GPU, 3 x 60 frames, no pre-waits): no vortex in reach ~0 (650 km orbit
  with a cyclone inside the view's cap 28.06 -> 28.03 ms; a storm-free ground view 14.38 -> 14.34); the tornado view of
  issue_20261108_173628 (a supercell 5 km off) 28.30 -> 29.10 (+0.8); the hurricane views are unchanged by all of it --
  eye from 46 km +3.4 then +3.8 ms, CDO from 61 km +4.3 then +6.0 (its base drifts 58-67 ms between runs) -- so the
  per-sample loop was never their cost; what is left is the field reading two textures a quarter turn apart in
  neighbouring rays (the per-ray dither) -- NOT that either: at the eye view, base 46.5, the per-ray dither 49.7, the
  dominant phase alone 50.5, a 16-px-tile dither 49.5 ms (3 x 60 frames each, 128 registers). The ~+3 ms is the
  displaced reads themselves (every layer's noise read at a position turned about the eye); unexplained beyond that:
  the base and the flow variant differ only in cv2CycFlowAt's body and the displacement it returns. The gate twice on the same exe and settle cap (rotation 0 as
  the base; hurr_eye): lag16 12.2 -> 10.9 % (1x), 12.7 -> 14.0 (1m), 11.8 -> 12.2 (5m), grain equal (0.97 / 0.94 / 0.87).
  The supercell's 1x sequence (3 captures 1 s apart at 173628) shows no measurable turn from that vantage: the funnel is
  5 km off and the wall cloud is not in the frame; ~1 deg of turn at the RMW in 2 s. **Round 3 (2026-11-11, on the
  merged tree 6d4f2d6):** (1) a tree rebuilt after the wave's merges died silently at pipeline creation (after "terrain
  clipmap: supported") twice, even with a 900 s boot timeout: the 238 MB `pipeline_cache.bin` of the pre-merge tree;
  deleted, it boots (the UBO mirror was fine). (2) THE REGISTER CLIFF: on the merged tree the march is at 255 registers
  (hurrshape-a saw it too; every cluster measured 128 alone). One-feature-out variants: the flow map out 255, rain-lit off
  255, grain's stride out 255, storms' `stormIn` out 255, CV2_CYC_EXTERNAL off 255, optics' ice halos out 254, hurrshape's
  fill block out 255; pairs: flow + optics 253, flow + fill 255, flow + storms + grain 255; ALL THREE of flow + fill + ice
  halos out: 128. A sum of three features, no single tipping one. The flow map's own trims did not move it: its
  displacement cleared before the light march (as `gCv2Oro`) 255, that plus the 1-km refresh dropped 254 -- so the clear
  is not kept (the light samples keep the displaced field), and the way back to 128 needs the fill block and the ice
  halos to shed as well (the orchestrator's call across clusters). In the 255 regime the eye view's cloud march is 69 ms (37.7 at 128 per the orchestrator), so the
  cliff is worth ~30 ms: more than every feature it holds. (3) Re-baselined rotation A/B on 6d4f2d6 (by setting, 0 vs 0.6,
  interleaved 3 x 60, no pre-waits, in the 255 regime): eye from 46 km 69.2 -> 71.1 ms (+1.8), CDO from 61 km 82.1 -> 86.4
  (+4.3), the tornado view 23.0 -> 24.6 (+1.6). (4) The tornado funnel already turns (the tornado work: `seedK` carries a
  spin phase, the funnel ~35 m/s at its radius, the wall cloud a turn in ~5 min, debris slower, `cloud_march.comp`
  `tornadoCyl`); round 3 integrates that phase per frame and per part with the time-lapse fade (`tornadoSpin`,
  past 4-12 deg of turn a frame; at 1 min/s the funnel turned 14-69 deg a frame). Measured at 1x, 1.5 km south of the
  funnel of issue_20261108_173628 (r 98 m): the funnel's texture advances +2 px per 0.5 s across it, three captures in a
  row (corr 0.99) -- consistent, slow at that range; the wall cloud from 4 km: 0.01 % of pixels change in 2 s (a turn in
  5 min is 2.4 deg: not visible). **Round 4 (branch `qa/20261110/regdiet` on 11e9478, the register diet):** the cheap
  lever first: `shaders reload wg=32x16` (512 threads a group) caps a thread at 128 registers with the SAME SPIR-V, so
  the two regimes were measured on one build (interleaved, 3 x 60 frames, no pre-waits, alone): registers 255 -> 128,
  spill 1808 -> 2176 B; cloud march at 400 km over the Pacific 28.6 -> 31.0 ms, cumulus from 1.5 km 12.0 -> 17.3, a 4-km
  field 9.7 -> 13.5 -- SLOWER by 2.4-5.3 ms at every ordinary view -- and 69.2 -> 59.7 (-9.5) over the eye from 46 km. So
  the merged march's 255 regime is not the 30-ms loss it looked like: a forced 128 spills more than the wider register
  file costs, except where the eye view's heaviest rays run; the orchestrator's 37.7 ms at the eye on a natural 128 (hurrshape
  alone) against 69.2 here is the merged features' own cost (fill, ice halos, the rotation) plus ~10 ms of regime. The
  workgroup cap is therefore not shipped (`cv2MarchWg` stays 16x16); a natural 128 needs the code diet (the ice halos once
  per ray, the fill ramp without new live state, the displacement not live across the light march) -- not done in this
  round. THE PIPELINE CACHE (`VulkanContext.cpp`): it held every build's pipelines and was discarded only past 256 MB, so
  after the wave's merges it stood at 238 MB of stale entries and the app died silently at pipeline creation with it
  loaded; it is now keyed to a hash of every shipped `shaders/*.spv` (`pipeline_cache.key`, written on save) and starts
  over when any shader changes (one slow launch: "Pipeline cache: starting over (the shaders changed)"), cap 160 MB; a
  fresh cache after a full boot is 11-14 MB. Not shipped: a general flow of all cloud noise on `wfWind` (weather-v2's
  `cv2NoiseDispAt`): it needs the wind evaluated per sample in the march and per pixel in the resolve, and the lattice
  seams it showed from orbit (e453372); the storm lock covers the user's case (storms vs the drift).
  **Held for 1 km** (2026-11-11, qa blocks; issue_20261111_165715 "Pixelated and seamy clouds in hurricanes"): the march
  evaluates the displacement at EVERY main step of a ray near a vortex (`cloud_v2_march.comp`, the `tCycD` block; the light
  march's samples of the step still reuse it). It was held for 1 km of the ray on the theory that it varies over ~10 km,
  but the differential turn (r^-1.5) shears it: its gradient is ~2.5 x the turn (rad) + the lock's |T| / reach, so near
  the RMW it moves by kilometres per kilometre of ray. The held value drew another place's clouds (a stippled, smeared
  hurricane wall), and the occupancy clipmap, baked with each point's OWN displacement, then skipped that cloud at its
  cells' faces: rectangular blocks with vertical and horizontal edges. Measured at the report's shot 1 (RTX 3070 Ti,
  1920x1009, the reporter's settings, `-DCV2_EVAL_COUNT`): the clipmap's miss counter read 1.47M of 12.9M skipped steps
  against the HELD displacement and 53 against the point's own (the clipmap was conservative all along; with the flow
  off, 16 misses); image vs the same frame with `cdc_skip 0` 20.0 levels mean -> 8.1 (the rest is S2's light moments: 9.9
  with the flow off too). Knockouts that did NOT remove the blocks: the bake's per-cell cyclone gates and the 15% bracket
  skip of b54a3d7 (cdc variants: 2.1 / 2.3 levels from base, the A-A floor), the bake's per-point phase dither (the
  dominant phase in both: misses unchanged). Perf (interleaved A B, 3 x 60 frames, alone): cloud march at the hurricane
  shot 28.1 -> 23.4 ms (the cells now skip what the march does not draw), the tornado view of 171428 15.4 -> 15.6 (within
  +-0.3), orbit (170803, 496 km) 32.8 -> 33.1 (+-1.0); 255 registers both. An adaptive hold (refresh past 100 / 300 m of
  displacement error) measured the same and was not kept.
  **Anvils carried by the organised systems (2026-11-08, branch `weather-salvage`, `.plans/WEATHER_SALVAGE_PLAN.md`; the
  user: "spawn big anvils and force the objects to stick around. Do not spawn too many anvils near one another. Let anvils
  live for hours"):** (1) A single cell spreads a shield only as a supercell (`wx::Settings::singleAnvils`, "Single-storm
  anvils" `clouds_v2.storm_single_anvils` 1; 0 none, 2 every kind as before; slot 544): every air-mass and multicell storm
  that reached the lid had its own, lingering for hours, ~930 shields worldwide at the user's settings (Plains, July 21Z),
  now ~115 (34 systems + the supercells); the grey, speckled lingering discs from orbit are gone. (2) ONE envelope per
  storm (`Catalog::shieldsAt`): it forms once from the first tower at the lid over min("Anvil formation time", 0.7 x the
  span its towers feed it, >= 10 min), holds while any feeds it and lingers from the last one's fall. Each tower ran its
  own ramp before (a multicell's next tower restarted the spread) and at the user's 240-min formation time no shield
  passed ~0.1 before its linger began. A supercell's shield now forms over ~75 min, holds ~2 h at 1, and is ~0.7 three
  hours on. (3) Squall lines / MCSs are SPACED: one per 6-degree line cell and bin, none for "Storm complex spacing"
  (`storm_complex_gap` 2 bins = 6 h, slot 545) after one (the earlier bins' Poisson draws recomputed: pure in time), placed
  in the middle 60% of the cell; their rate takes "Storm complexes" alone (not "Storm frequency", which thins single
  cells), and over tropical seas they are more often MCS cloud clusters (+0.35 share) than lines. (4) The plate is
  continuous: its lobes only bulge (`lobeRef = -sg.deck`) and "Anvil lid / underside lobes" apply over the whole plate.
  Both were x "Anvil fibres" (plK): at the user's 0.47 half the lobes cut down into a ~700-m plate (a holed, grey sheet
  from 30 km) and half the lid kept the polished 0.4 of the storm lobes (bulges whose shadows mottled it). Lid lobes
  default 0.1 (0.25 still mottles from 80 km at low Sun). (5) An orphan plate recedes as it ages (presence x 1 -
  smoothstep(0.15, 0.6, age)); the thin veil (cv2AnvilSigmaP) lingers.
  **Anvil formation and decay times (2026-11-03, issue 20261030_210137 "anvils pop in and out" at 5 min/s):** two
  settings, "Anvil formation time (min)" `clouds_v2.storm_anvil_form_min` 60 and "Anvil decay time (min)"
  `storm_anvil_decay_min` 70 (Weather tab, Storm objects, slots 450-451; `wx::Settings::anvilFormS` / `anvilLingerS`).
  Formation = how long the single-cell kinds' shield takes to reach full strength from `anvOn` (its radius maturing over
  max(45 min, it)); decay = an air-mass storm's shortest linger (each storm draws 1-2x it, multicells x 45/35,
  supercells x 60/35, capped by `kMaxLifeS`; both are in `stormEnvHash`, so a change rebuilds the catalog). Line
  systems keep their own hours-long ramps. Rise and decay are the RAMP g (0.6 + 0.4 g), not a smoothstep: the drawn
  presence is smoothstep(0.05, 0.6, strength) (`cv2AnvilSigmaP`), so a smoothstep strength put the visible change into
  a quarter of the ramp; this one is ~linear through 0.05..0.6 (10 -> 90% presence over 0.385 of it). The TOWER's
  flared head and the anvil plate under it (`cv2ColumnSigma`'s `near`) were the bigger pop: they switch on with `full`
  (strength 0.42 -> 0.6, ~3 sim min of a tower's growth), so the plate stood in one or two frames at 5 min/s whatever the
  shield did. Each tower carries `wx::Tower::flareAge` (s since it passed `wx::kFlareOn` 0.42, from its cycle's peak and
  growS) and `updateStorms` turns it into a SPREAD on the same ramp over the formation time: anvilK goes from 1 / flare
  (no flare) to its value, and the spread rides in the GPU tower's c.z (anvilK + 8 x round((1 - spread) x 1000): a fully
  spread tower's c.z is its plain anvilK; `cv2TowerAnvilK` / `cv2TowerSpread`, cv2_storms.glsl), which scales `near`. A
  young Cb stands as a flat-topped column at the lid and spreads from there. Tower strength, life, lightning and
  `mature_in_min` are unchanged (3612 near-row pairs over 5 h: identical); a storm's `left_min` grows by its longer linger.
  Measured at the report's view (-2.50, 134.26, 10.4 km, 2036-12-25 03:14-08:14 UTC, 1-min paused steps, the 8 nearest
  shields, harness `weather state` -> `shields`): shield presence 10 -> 90% 3.8 min (old 15 min / 35 min smoothstep) ->
  21.7 min (median of 7, min 20.5); 90 -> 10% 14.8 (min 9.5) -> 43 min (min 32.5); the largest 5-min change of a
  shield's presence 95% -> 22% of its peak. Constants alone (45 / 70, smoothstep) gave 11.0 / 26.5 min and 42%, and left
  the plate's pop in the frame as it was (the band above the horizon 4% -> 38% cloud in 2 min, minutes 17-19); with the
  spread it is 4% -> 11% (the flat top) and the anvil spreads after it. At 2x (120 / 140): strength 10 -> 90% 41.7 -> 80.1 min,
  90 -> 10% 79.9 -> 141.5 min; presence 58.4 / 94.8 min (the longer rise overlaps the decay's start more). The march: 128
  registers both, +256 B binary, GPU 18.58 vs 19.08 ms (4 reps, within noise).
  **Tower growth time (2026-11-03, same issue, after a verifier's check):** with the anvil eased, the column itself
  still popped at the report's moment: the drawn height is smoothstep(0.02, 0.6, strength) (`cv2ColumnSigma` hK) and the
  storm cumulus round it smoothstep(0.05, 0.3, strength), and a tower's strength crosses those bands in ~3 / ~2 sim min
  of its 15-25-min growth, so at 5 min/s the mound, the column and its cliff-sided flat top stood in one or two frames.
  `wx::Tower::heightCap` = 1 - (1 - age / T)^3 over the "Tower growth time (min)" T (`clouds_v2.storm_tower_rise_min` 30,
  slot 452, 0 = off; `Settings::towerRiseS`; cyclone towers 1), packed into the GPU tower's c.w with driftK (driftK + 4 x
  round((1 - cap) x 1000), `cv2TowerDriftK` / `cv2TowerHeightCap`), caps hK (the column and `full`), the storm cumulus
  (`prox`, by cap^2: the cubic rises fast early), the mid layer's rise over the storm (`storm`, cap^2) and the weather
  stamp's cloud field round it (`s1`, cap^2). The head
  flares when the capped height passes 0.8 (`kFullAt` = 1 - 0.2^(1/3) of T): `flareAge` and the shield's `anvOn` start
  at the later of that and the strength's 0.42. Strength itself, the rain core, lightning (CPU and the GPU pass's
  `a.w`) and `mature_in_min` are unchanged (576 near-row pairs, rise 0 vs 30: identical). Measured at the report's view
  (03:14-04:00 UTC, 1-min paused steps, the column-top height over the cumulus in the frame, `top.py`): 10 -> 90% under
  1 min (T 0, the old behaviour) -> ~5 min (T 30; the visible part is the column's last climb over the 12-km storm
  cumulus) -> ~12+ min (T 60); the storm cumulus plateau first shows over the horizon at ~03:29 at ~7 km and climbs to the column's flat top at the
  lid by ~03:38-03:41, instead of nothing at 03:30 and a cliff-sided flat top at 03:32. March: 128 registers both, +256 B
  binary; GPU at the shot within noise (interleaved, 3 clean reps: new - old -1.9, -1.8, -0.1 ms on a shared GPU). Not changed: a tower that grows round a 10-km eye (06:45-06:50 in that sweep) can
  leave the eye inside cloud; at 06:49:58 with T 0 boxy, texel-stepped walls persist after a 340-frame settle (real,
  only with the eye at a tower's wall; not seen at 06:36-07:00 every 4 min with T 30 or 0).
  **Squall lines and MCSs (2026-10-23):** `StormKind::SquallLine` / `Mcs`, spawned by their own pass (`buildLineBin`: 3-h
  bins looking back `kLineMaxLifeS` 22 h, 6-degree cells, the flash climatology's monthly mean x `lineSystemFactor`
  (warm-season mid-latitude continents, the Sahel / monsoon band, tropical oceans) x an evening peak over land; mean
  `targetLineActive` 160 worldwide at moisture 1, ~15 at the reports' dates; "Storm complexes (x)" `storm_complexes`, slot
  325). A line of 3-16 REGENERATING tower slots (`TowerSpec::period`, `towerCycleAt`: a new cell every 45-75 min while the
  system's envelope [sysOn, sysOff] allows, each its own seed and a shift along the line) across the motion (9-17 m/s;
  an MCS's slower arc with cells straggling behind), the middle forming first and the ends dying first; squall lines
  180-520 km long. Their shield is a capsule along the line behind it (45% of the trail), radius 0.55 trail + the tower
  radius. The weather bake (`stormStamp`, from the shields' flowed copy `cv2EnvShields` and their env index) stamps the
  TRAILING STRATIFORM region (deck + rain, the weaker transition zone 12-55 km behind), a SHELF-cloud band 1-22 km ahead
  (stratiform type: low and smooth-based) and clear air 25-90 km ahead — all measured from the spine moved forward by
  the line's BOW (2026-10-23: `Shield::bowM`, packed into the GPU shield's c.w as 2 x whole km over the rain share; the
  middle towers stand up to ~90 km ahead of a straight spine, which put the band, the clear air and the trailing rain tens of
  km behind them, the shelf band inside the trailing rain), and no rain falls ahead of the line (`gRainFree`). Tried and
  dropped: a 3D shelf as tiered plume Gaussians along the gust front (invisible at the overcast's base height, ~150
  Gaussians). Not yet: a real shelf / arcus volume, bow echoes'
  rear-inflow notch, MCS remnant vortices. Harness `storms list [kind=] [n=]`, `storms go storm=<id> | kind=squall|mcs|super
  [day=1]` (day: the Sun > 20 deg there), `state` -> `weather.shields / line_systems / cpu_ms_split`.
  **Tropical cyclones (v1, 2026-10-23):** `wx::Cyclone`, not Storm records: one per (basin, season year, index), built and
  cached per season (`Impl::buildSeason`, six basins in `kBasins`: genesis box, seasonal peak / spread, mean count ~82 a
  year in all; "Tropical cyclones (x)" `storm_cyclones`, slot 326). A track is integrated HOURLY at genesis in the
  EARTH-FIXED frame (the cloud map drifts east everywhere; a cyclone tracks west in the trades) along a ROUTE (2026-10-23:
  `kRoutes*` in Weather.cpp, 3-5 climatological track families per basin — Cape Verde recurvers, Caribbean -> Mexico, Gulf
  coast, Florida / East Coast; East Pacific out to sea, up the Baja coast, into Sinaloa, toward Hawaii; typhoons into the
  Philippines / China or recurving to Japan; Bay of Bengal; Southern Hemisphere west then poleward), picked weighted by
  nearness to genesis, followed by pure pursuit 500 km ahead keeping 35-75% of its starting lateral offset, two slow heading
  waves (+-3-9 deg, 1.5-6.5 days), a 4-deg wobble, 10% stall a day or two; 4.5-7 m/s in the trades, 8-14 past its recurve
  latitude. Genesis is redrawn off land (its own Rng stream: other storms' draws unchanged); the Eastern Pacific's potential
  falls westward of 122 W; a remnant ends 48 h inland. Harness `storms season ... track=1` (6-hourly [lat, lon, vmax, land]); vmax relaxes toward a per-storm potential (22-82
  m/s, median ~35) x a cold-water fade at the basin's latitude, collapsing over land (`Env::land`, tau 9 h). Named from
  the basin's WMO list in order of reaching 17.5 m/s (2036's Atlantic / Eastern Pacific lists = 2024's rotation with the
  2025 retirements replaced; the others a slice run on sequentially). `cyclonesAt` gives each one's state now (map frame
  from the inverse of `mapToEarth`; category, pressure from Atkinson-Holliday, radius of maximum wind contracting with
  intensity, eye 0.45 rmw past 33 m/s, CDO 120-300 km, bands to 350-800 km). Drawn as: an eyewall of 18 regenerating
  towers at the rmw (12 drew its rain as separate cores on the radar) turning cyclonically (a quarter of `Cyclone::turn`, the
  hourly integral of vmax / rmw: rate x age jumped as the storm strengthened) + 6 inner-rainband towers on the bake's band crests (`cycloneTowersAt`, heads blown outward; they do not flare, the CDO is the anvil: `updateStorms` gives Tropical towers anvilK 1/flare, driftK 0.25, so their reach drops from ~60 to ~28 km — cloud bucket at Medium 12 km in the eye 15.2 -> 12.5 ms, sea level 8.0 -> 6.5);
  the CDO as a shield with an eye (`CV2Shield.d.w` < 0 = -eye radius, `cv2ShieldAt`); and in the weather bake
  (`CV2Cyclone` x 8 in `stormBuf`, at the flowed centre: `stormFlowedDir`, the one CPU replica of `cv2FlowDisp`) main
  log-spiral arms trailing the rotation — `CycloneState::arms` of them (d.w: 2 for a tropical storm, up to ~5 at Category 5,
  crossfaded only over the last 15% before the next whole count: half-and-half mixes interfered into rings), pitch 30 -> 22
  deg with intensity (CPU `tanPitch`), turning by `bandRot` = 0.04 x turn — attached to the CDO, typed convective, their
  coverage near solid at the core (at 0.45 a weak storm's arms drew as scattered cumulus) fading to 0.5 outward (wisps),
  THIN (2026-10-23, the user: "pudgy": an arm covers the share of its period where cos > 2 thr - 1; thr 0.8 -> 0.93
  outward, ~23% -> 15%, was 0.32-0.72, ~44%), pinching along the arm, feathered by fine parallel streaks at the edge, edges
  ragged by the map read at a permuted direction; + three finer arms (22 deg), breaking up outward (13-20 deg detached arms read as nested rings); the bake also
  reads the MAP through a static differential rotation about each cyclone (`cycloneSwirl`: cyclonic, 0.6-1.5 rad near the
  CDO, none past the outer bands), so the map's own cloud near a storm trails round it in spirals, the CDO deck,
  eyewall rain and the eye cleared outright (the moat at x4). Its wind drives the surface wind (`surfaceWindAt`: rising to
  the rmw, (rmw / r)^0.6 beyond, 20 deg inflow, x0.7 at the eye's height, calm eye) and so the rain, snow and ambience
  (the open-sea surf `sea_open` louder, fizzier and quicker with `surface_wind`), and the SEA (2026-10-23: the two nearest
  in CloudParams `seaCycA/B`, 11040 -> 11104, `weatherFillSeaParams`; `oceanSeaState` takes max(its state, (U / 9 m/s)^1.3,
  at most 5) on the same profile: whitecapped seas, surf on a landfall coast). OUTFLOW cirrus: a second, weak (0.25), aged
  (0.85) shield per cyclone to max(1.6 CDO, 0.6 outer) — the orphan-anvil look; at 0.4 it drew grey blotches between the arms.
  ARM CIRRUS (2026-10-23, the user: "wispier"): per arm a chain of 4 thin, aged (0.9) capsule shields along its crest (the
  bake's spiral), 0.75 CDO .. 0.95 outer, a quarter of the arms' spacing wide, strength 0.32 falling 55% outward: frayed ice
  veils feathering the bands. Up to ~22 shields a cyclone, so a bin entry's count is 6 bits (`y >> 6`, `& 63`, every
  storm index; kShieldMaxPerBin 31; the march stays at 128 registers).
  **SHAPE (2026-11-03, issue 20261030_205220, `wx::CycloneShape`, Settings > Weather > Storm objects, slots 455-461,
  `clouds_v2.storm_cyc_*`):** "Hurricane main arms" (`arms`, default 2, 0 = by intensity as before; most satellite images
  show two major bands), "arm tightness" (x the pitch's cotangent), "arm speed" (bandRot = 0.04 x speed x turn) — all
  three applied to `stormCyclonesNow` by `wx::applyCycloneShape` before `cycloneTowersAt`, so the band towers, the bake
  and the deck agree; the bake reads the pitch from `CV2Cyclone.d.z` = over land + 2 x round(1000 tan pitch). "minor
  swirls" (`pc.storm2.z`): 2n + 1 finer bands wound at 0.8 the pitch, broken by their own gaps (were 3 at a fixed 22 deg).
  An arm is as wide in angle whatever the count (b^p, p = (4 / n)^2: the thresholds were tuned at ~4 arms; 2 drew fat
  ribbons). ARM GAPS: an arm narrows to nothing along its own length (a wave in ln r with the arm's own phase, its crest
  index mod n — periodic across atan's cut — raising the threshold). They were a multiplier `brk` of (ln r, theta) waves
  whose zero lines cross every arm at an angle: arms cut off square — the report's "chopped in rectangular ways"
  (shot 2 with `brk` = 1: every blunt arm end gone); `brk` and `pinch` also took 1.3 / 2.1 / 1.7 x theta, not whole
  multiples, so atan's cut drew a straight radial seam across the arms: every angle term is now a whole multiple of
  theta (arm indices mod n). An arm's core is smoothstep(thr, thr + 0.06, b): with the old min(thr + 0.06, 0.995) a
  threshold lifted past ~0.94 (a gap) put edge0 > edge1, which NVIDIA evaluates inverted — the whole space between the
  arms filled on one side of the gap's edge, a straight-edged wedge. "deck spiral" (0.8): the CDO's low deck (`inner`, the deck floor) reaches out along the
  arms and recedes between them (r x (1 - 0.8 k (bA - 0.5)) x (1 - (0.4 k)^2)^-0.75, `pc.storm2.w`: the last factor
  keeps the wound deck's mean area the round one's — 17% more overcast, raining deck cost ~1 ms), and the CDO shield's
  outer part is notched between them (`cv2CycSpiral` mode 0). THE CIRRUS DECK replaces the outflow disc + 4 x n
  arm-cirrus capsules (chords of ~40 deg of the spiral, each thinning to 0.3 at its far end: a polygon of bars stepping
  in brightness): one disc per cyclone (max(r1 / 1.1, outflow reach), its eye hole r0 / 1.6) on which `cv2CycSpiral`
  mode 1 draws the arms' cirrus on the low arms' own spirals, the minor swirls, and between them the outflow cirrus
  ("outflow cirrus" x strength and reach) in 3n + 2 thin streaks curving ANTICYCLONICALLY ("outflow streaks", contrast).
  REVIEW (2026-11-03, the wave verifier): (1) the deck's outflow streaks were gathered to 2x on their crests and the
  disc, ~700 km, was frayed like an anvil's edge (6-7.5 x the cluster noise): its thin sheet drew the noise's contours
  as flat grey patches with hard edges between the arms. The streaks now only thin the sheet (o x mix(1, st, m)), and
  the deck takes the shield's radial fade inside `cv2CycSpiral` while `cv2ShieldAt` hands the caller u / 10 for it
  (no fray). (2) The CDO read as a featureless disc inside ~0.8 of its radius (2-arm share 0.002-0.03): the moat
  between an arm and the CDO is NARROW and runs in to about half its radius, as feeder bands wrap in on GOES / Himawari
  visible imagery (the core stays uniform): the low deck's radius x (1 + 0.7 k) over bA < 0.35 and x (1 - 0.25 k) over
  bA > 0.5 (mean area 1.00 at k 0.8), the CDO shield thinned to 1 - min(1.15 k, 0.95) from u 0.3-0.6 over arm < 0.45.
  Shot 2, 2-arm share at 90 / 110 / 140 px: 0.004 / 0.011 / 0.030 -> 0.034 / 0.040 / 0.068, phase +111 -> +176 ->
  -167 -> -94 (170 px) deg; 50-70 px (the core) unchanged at 0.003.
  The spiral rides in the shield (`Shield::spiral`): c.w < 0 a packed code -(1 + mode + 2k + 32o + 512m + 8192a +
  131072 ro), d.xyz
  hemi x arms / 1 / tan pitch / phase; `cv2ShieldAt` applies it once a sample, to the strongest shield only (x <= 1: the
  strongest-first early out stays exact). `clouds_v2.storm_cyc_spiral false` (no UI) = the old deck, the A/B. Shot 2
  azimuthal luminance round the eye (harness_runs/c03 azprof.py): the dominant harmonic is h2 at every radius 120-280 px,
  its phase drifting -169 -> +36 deg outward (a log spiral); before, inside the CDO h2 was 0.010-0.019 of the mean
  (now 0.041-0.134) and outside the peak harmonic was h5 with no steady phase. Perf (RTX 3070 Ti, 1600x900, the
  report's settings, ABAB x 4, p50 GPU): shot 1 26.15 -> 25.68 ms, shot 2 19.14 -> 18.94; march 128 registers, binary
  382592 -> 389376 B. The cirrus deck's outflow ends at ~1.25 of its reach (packed `ro`): over the whole disc it kept
  cv2AnvilSigmaP's texture reads alive between the arms (+3 ms at shot 1).
  **THE OUTFLOW CANOPY (2026-11-11, hurrlook; issue_20261111_170803 "Hurricane cirrus").** From 496 km at dusk the outer
  bands were crossed by evenly spaced concentric rings with the sea between them. Knockouts on the reporter's settings
  (harness_live of the hurrlook worktree): the CDO sheet's frays, swirl ripple, spiral outline and ripple turn, the flow
  map ("Hurricane rotation" 0), the step size (max 250 m, growth 0.003), the occupancy clipmap (`cdc_skip` 0) and the high
  layer (`high_amount` 0) all left them; the deck's minor swirls `mi` alone drew them (3n bands, smoothstep(0.7, 0.95) of
  a cos wound 1.4x tighter than the arms: ~15 deg, three sharp tight spirals = nested rings). The deck no longer draws
  minor swirls ("Hurricane minor swirls" shapes the low cloud only); its outflow is a CANOPY: the outflow sheet (o, to
  ro) thinned by two whole-count waves of streaks (6n + 11 and 10n + 19) along an anticyclonic spiral theta - 0.55 ln r
  (~60 deg off the tangent: nearly radial, as GOES / Himawari visible frames of mature hurricanes show the outflow),
  each bent by a slow angular wave (fibres, not a comb), "outflow streaks" (m) their contrast rising toward the edge;
  the edge notched INWARD by two angular waves with the streaks reaching furthest, so it still ends by 1.3 ro and the
  sampler's early out holds. Perf (RTX 3070 Ti, 1600x900, base / new march + cdc interleaved, 128 registers both):
  cloud march 170803 21.03 -> 21.01 (3 reps) and 22.08 -> 21.88 (6 reps, +-2 ms run noise), 165853 25.9 -> 25.7
  (median of 4), 165715 20.3 -> 19.5 (median of 4).
  **THE CDO'S TOP (2026-11-05, the user: "a nice smooth but textured swirl, right now it is a bumpy mess"; ref
  qa/waves/20261105/refs/hurricane_iss.png).** The CDO shield's plate went through cv2FieldLow's storm lobes and billow
  erosion like any anvil (the grey dimpled sheet with dark erosion pits seen from 30-160 km) and at the anvil's ice it
  was translucent: a grey sheet over the darker deck below, beside the white eyewall heads. Now, when the strongest
  shield under a sample is a cyclone's CDO (d.w < 0, not the cirrus deck), `cv2ShieldAtR` reads the SWIRL TEXTURE into
  `gCv2CycT` (-1e9 = none): the shape volume's Perlin in log-polar coordinates about the eye (x = turns x 8 + the arms'
  phase, so it turns with them; y = 6 ln r + 8 turns: a ~12 deg inward spiral; whole periods, seam-free), ridged
  (1 - 2 smoothstep(0, 1.2, |sd|), faded from LOD 3-6, the LOD +1 because a grazing view looks across the ridges: at +0
  they drew moire spokes behind the eye) + 0.15 x the billow channel (at 0.4 its cells drew scales), calmed within ~4 eye
  radii (the eye's rim is a plate edge too: a fingerprint of rings); streaks ~r / 25 apart, ~5x as long as wide. Its
  footprint is `gCv2FpM`, set by cv2Field with the reset. cv2Field adds RIDGES to the storm margin where the plate is the
  margin (deck > 0.6): sg.m += "Hurricane top streaks" (`clouds_v2.storm_cyc_top_streaks_m` 90 m, ciHu.w) x (1 + 10
  sg.cap: toward the plate's outline, which frays into streaks along the swirl instead of a lid's step) x max(T + 0.3, 0).
  Never negative: the plate's margin is the distance to its lid OR its underside, so an offset thickens or thins it, and
  a thin plate thinned into holes; at 160 m the ridges seen obliquely from 30 km were dark scales. It multiplies the
  plate's ice by 1 + ("Hurricane top density" `storm_cyc_top_density` 3, ciHu2.x - 1) x deck. cv2FieldLow removes
  "Hurricane top smoothing" (`storm_cyc_top_smooth` 0.85, ciHu.z) x wS of the storm surface's lobes (lobeKL, lobeB), 0.94
  of that of its erosion and all its billow, over the plate and the eyewall heads alike. Register cliff: the texture fetch
  in cv2FieldLow, or the relief added to its c.m0 there, put the march at 248-250 registers (128 without); the fetch in
  the shield walk and the relief on sg.m in cv2Field keep it at 128. Not in SKY_LITE (CV2_CYC_TEX). Cost (interleaved A/B in one app, the old march SPV
  against the new, 3+3 reps, GPU shared with three other agents so absolute numbers are contended; cloud_march bucket,
  ms, A-vs-A floor in brackets; qa/waves/20261105/evidence/cirrus-hurr/perf_ab.txt): Yun-yeung from 160 km 82.3 [79.7]
  -> 28.5, from 30 km 50.0 [47.9] -> 28.5, from the ISS (400 km oblique) 27.6 [28.1] -> 25.4: the plate's lobes and
  erosion were most of a hurricane's march cost (their lobe bound kept every sample near the sheet fetching). 128
  registers.
  THE PLATEAU (2026-11-05, storm-above): the "whiter, flat-topped plateau" beside Yun-yeung's eye from 30 km was not the
  eyewall heads: it stayed with the towers knocked out, the heads' hang, the near-head lid smoothing, the CDO
  smoothing, the veil, the mid and high layers, the low field above 7 km and the ambient / bounce terms; with the
  plate knocked out a flower-shaped low cloud mass stood under it. The plate was TRANSLUCENT ("Hurricane top density"
  3; the setting was also clamped at 6), so the white low mass showed through it beside the dark sea. Default 12, range
  1-20 (`clouds_v2.storm_cyc_top_density`): from 160 km the white patches round the eye are gone, from 30 km the
  plateau is a faint step. The domes' black blots were the march's shell top cutting them flat (clouds.md, "Storms from
  above"). Still open: the spiral bands outside the CDO are the low cloud's popcorn, not cirrus-topped (the arm cirrus
  deck is thin); the eye is a clean cylinder, not a stadium sloping outward.
  **STORM SURGE** (2026-10-23, terrain_detail.glsl `tdSurgeAt`, terrain.glsl `waterAdjustHeightSurge`, CPU
  `weatherFillSeaParams` + mirror `surgeAtDir`; UBO `surgeA/B[2]` + `surgeInfo` appended, 11104 -> 11184): per seaCyc
  cyclone a peak rise at the coast from the wind of the last ~6 h (max(vmax, 0.85 vmax 3 h ago, 0.7 vmax 6 h ago): 1.2 m
  at 33 m/s, 3.3 at 50, 6.4 at 70, at most 9; x (rmw / 40 km)^0.3; x "Storm surge" `clouds_v2.storm_surge` 0-2, default 1,
  no UI row yet) x a field in the storm's frame in rmw units: across the track a Gaussian about 1 rmw on the right of the
  motion (left in the south: `surgeB` = hemi x motion x up), sigma 1.8 outward / 0.9 inward; along it sigma 4 ahead /
  2.5 behind (Nadine 2036 at 29.4 N 90.3 W: 0.3 m 12 h before the peak, 1.6 at 8 h, 4.3 at landfall, 0.9 8 h after) x
  the shelf (the DEM's mip-5 mean: flat = 1, high land 0.45). Only the SEA rises (`level == 0`: the sea and sea-level
  water): it takes the rise, tapered to 0 from 0.45 to 0.95 of the water map's reach offshore (the open ocean is drawn as
  before), and its shore moves inland by rise / the plain's slope (that mean / 40 km, 0.25-20 m/km), at most 0.7 of the
  water map's reach (~14 km), only through the DEM's lowest land class (30-60 m: the 8-bit DEM cannot tell 2 m from
  30 m). `tdDemAt` (so the march, both depth passes, the observer's ground) and `shoreSignedDist` (surf, beaches: none on
  a flood line) take the moved shore; the coves follow it. The sea at the surge's level is a lake hit for the march; a
  ray that steps over it re-intersects the sphere at that level (`waterLevelM`). Over flooded land the waves are
  depth-limited and the water muddy (`gSeaFlood`, fading out ~8 km offshore). Gated by `surgeInfo.x` (uniform) then
  each storm's reach (10 rmw); not in SKY_LITE / SKY_ENV (Planetarium's SPIR-V +200 B: the UBO's declaration). Cost
  (Medium, 1600x900, RTX 3070 Ti): 8 km over the flood scene depth +0.2 ms, total within noise; at the flooded coast the
  sky pass 0.7 ms CHEAPER (water instead of land shading); far from a cyclone 0. Harness `state` -> `weather.surge_m` (at
  the eye: the field x the shelf from a 9-point DEM mean) and `weather.surge` {field_m, shelf, peak_m, flood_reach_m,
  shore_dist_m, dem_m, flooded}; scripts in `harness_runs/surge/` (untracked). Not yet: no bathymetry (the shelf is the
  land's flatness), the flood drains with the storm field (no water left behind), no drawdown on the left side, no
  Bangladesh-scale delta check, sea-level lakes behind levees (Pontchartrain) flood as sea.
  Harness `storms cyclones`, `storms season basin=<0-5> year=`, `storms go cyclone=<name|id|strongest>`. Not yet:
  extratropical transition's look, the eyewall's lightning share.
  **Tornadoes and waterspouts (2026-10-23, `SatelliteSim::tornadoOf` / `weatherFillTornadoes`, SatelliteSimWeather.cpp):**
  fixed by their storm's id: ~35% of supercells put one down for 5-25 min of their mature phase (between `anvOn` + 20 min
  and `anvOff` - 10 min), ~12% of strong single / multicell storms over the sea a waterspout (4-14 min); on the rear
  flank's rain-free base, ~a tower radius behind and across the shear from the tower's axis (inside 0.6 of it the rain
  core hid it). NOT in the cloud field: drawn as plume Gaussians in the dust list after the launches' (`col.w` = 2 +
  albedo, cloud_march.comp composites them with the Earth-fixed billow field below ~10 km): a funnel of 10 dense, narrow
  Gaussians (peak tau 40 at sigma rr / 2.6, so the edge, tau ~1, sits at the radius rr: at tau 3.5 and sigma rr it was a
  soft cone) widening 2.2-3x to the base, lowering over its first ~90 s and roping out (thinner, bent) over its last
  third, a faint wall cloud and a debris cloud (spray at sea). Lit by the sky (~0.06 of the plumes' clear-sky unit) and a
  little Sun: it stands under the storm's base. **It hangs from the DRAWN cloud base and is lit through the storm's column**
  (2026-10-23, issue 20261023_223907 "tornado tops do not connect to clouds ... do not abide by lighting"): it hung from the
  Cb TYPE's base (`cv2Types[4].alt.x` above the CPU ground), hundreds of metres under the cloud drawn there, and was lit as
  under a clear sky (a white funnel under a dark grey base). `weatherFillTornadoes` asks cloud_v2_lightning.comp for up to
  four columns (the nearest funnels: Earth-fixed directions in `cv2SunProf[8..19]`, written by the HOST); threads 2-5 find
  the first height from the ground where the field (rain and thin ice left out) passes 1e-3 /m (24 x 250 m, 5 bisections)
  and the optical depth above it (12 steps to the shell top), packed into `cv2RainMisc` (uvec4: base m ASL | tau x 64 << 16;
  0xFFFF none); the host reads them the next frame, eases them per storm over 0.4 s (`tornadoProbes`), runs the funnel 250 m
  INTO that base (the cloud in front hides the join) with the wall cloud 60 m under it, and lights it as the march lights
  that base: x lightK = (Td + 0.35 (0.3 + 0.7 Td)) / 1.35, Td = 1 / (1 + 0.11 tau), its sky hue kept by Td (grey under a
  storm). No probe (clouds v2 off, from orbit): the type's base. ~40 field evaluations per probed funnel on one thread of the
  lightning pass; GPU within noise. Harness `state` -> `weather.tornado_list` (base_agl_m, base_probed, tau_above, light_k).
  **It is opaque** (2026-10-24, the user: "Tornados are transparent. We can see a lot through them"): the plume composite gives
  back 0.85 x albedo x (1 - exp(-tau)) of the BACKGROUND (the sky light a plume scatters, for plumes without their own), and
  a tornado carries its own (the iso term x lightK): 38% of whatever stood behind the funnel showed through its core, under a
  storm base far more than its own light. Tornado Gaussians (seedK >= 256) now add no albedo to that give-back (`Ls`,
  cloud_march.comp), keep 0.3 of their optical depth in the billows' troughs (0.05 punched holes), the debris cloud is 6
  across (spray 3; was 2 / 1.2) and the wall cloud 8 across, sigma 700 m (300 at sea), 200 m thick (was 1 / 1500 m / 160 m:
  translucent and ~9 km wide). Background blocked in the funnel's core (1 - on / off, linear, 1600x900): 0.40-0.41 -> 0.67-0.77
  median, 0.84 p90 (the rest is its own dark-grey light); composite 128 registers, cloud_march within noise. Open: the
  plume's front / behind blend keys on the cloud's MEAN distance, so mist near the eye (the report's view, 125 m under the
  base) still veils a funnel the mean puts behind it; the opacity median (`tCloudOcclude`) instead drew the wall cloud as a
  dark mushroom in front of the base (tried, dropped). The wall cloud's edges where the base's distance crosses it are hard.
  Harness `storms tornado draw=0|1` hides / shows the funnels (an A/B of what shows through them).
  **The air in front of a funnel** (2026-11-11, qa tornado; issues 20261111_171327, 20261111_171428). From ~1 km AGL
  near a funnel (0.18-4.5 km) the view drew dark rectangles with vertical sides and flat tops along the horizon, a
  rectangular notch in the funnel above the horizon line and a hard dark line under the storm. None of it was the cloud
  field (the clipmap, the flow map, the storm index's bin cap, the base cells, sparse / full-res all knocked out with the
  rectangles unchanged; `storms tornado draw=0` removed every one): it was the sky pass's AIR SPLIT, the distance up to which
  `sat_sky.frag` adds the air in front of the composite x its opacity (cloud_march.comp's alpha, `tAirM`). Through an
  opaque funnel / debris / wall cloud it was set at the cloud's mean distance, tens of km out, so the horizon air was drawn
  through the plume in every texel where the plumes did not count as "in front of the cloud": where the cloud's first
  contact (a rain wisp, a base lobe) lay inside the plume, where a wildfire's glow reached part of the funnel's Gaussians
  (they then lost the air-pull share, `pAirK`, and the funnel had a vertical seam), and on long grazing rays whose plume
  distance (light- or optical-depth-weighted) sat on a wall cloud's chord tens of km out. The edges of those texel sets
  are the near rain shafts' and lobes' outlines: the rectangles. Now (`cloud_march.comp` "PLUMES THAT ARE NOT SMOKE",
  `cloud_v2_combine.comp` DA.a -1.25): a tornado's Gaussians always carry the air split; the plumes' distance for it is a
  soft minimum of their closest approaches (`plNearT`, -L ln(sum tau e^(-t/L) / sum tau), L 3 km), their front / back
  shares weighted by optical depth, not light; and the split is two layers -- the plumes (opacity 1 - e^-tau) and the
  cloud's mass (its half-opacity point), each seen through the nearer one -- between the plumes' near distance and the
  cloud's (mean -> half point as the plumes thicken). The full-res combine takes that texel's alpha as it is. The cloud's
  light is dimmed by the plumes in front of the depth it comes from (the profile now carries the luminance-weighted LIGHT
  CENTROID, 12-bit depth codes; cloud_v2_march.comp `ldA`), not by opacity segments. Smoke keeps its own split. Measured
  (RTX 3070 Ti, 1920x1009, the reporters' settings, interleaved x3): GPU 24.81 -> 24.67 ms (171327 shot 1), 21.81 -> 21.78
  (171428 shot 1), 23.82 -> 23.85 (shot 2); march 128 registers, composite 128. With the tornado hidden the four shots
  differ by 0.3-0.9 levels mean (< 0.5% of pixels past 8, the settle noise). Left: from inside the plume (171428 shot 1)
  the frame is near black (the plume is opaque); a stipple of a few dark dots where the wall cloud's edge meets far broken
  cloud (171428 shot 2); the half-res stair on the funnel's silhouette just above the horizon.
  **Its roar** (layer `tornado_roar`, synth wind: low brown rumble 130-360 Hz, broad, fast churning gusts and flutter, debris
  hiss close; driver `tornado` = sum over the funnels within ~200 km of sqrt(width / 150 m) x lifecycle / (1 + (d / 2 km)^2),
  d to the nearest point of the funnel; heard below ~3-6 km AGL). Offline (`audio record ... solo=tornado_roar`): -36 dBFS
  RMS 1 km away (the whole ambience -35), -39 at 3 km, -48 at 12 km. It SPINS (2026-10-23): seedK >= 256 marks a tornado Gaussian whose
  seed carries a spin phase (3840ths of a turn: the funnel ~35 m/s at its radius, debris 0.7 x, wall cloud a turn in ~5 min,
  cyclonic), and cloud_march.comp reads the low billow field in LOG-POLAR coordinates about its centre turned by it
  (`tornadoCyl`: radius cells would draw the wall cloud as rings). The plume composite blends in front of / behind the cloud
  over +-(15% + 150 m) of distance (a hard switch cut a cloud-shaped hole round the funnel top). Placed at one of TWO
  places on the rear flank (2026-11-08, issue 20261108_173628 "Where's the tornado here?"; `tornadoOf` -> `mapDir` /
  `mapDirIn`; the direction -0.65 shear + 0.7 across is 0.955 long): OUTER, 1.1 x the mature tower's own radius Rc
  (0.7-1.3 x "Cb tower radius" by size; ~1.05 Rc), past the rain core (to 0.9 Rc) -- the rain-free base when the map's
  low deck reaches past the tower there; INNER, 0.8 x (~0.76 Rc), under the tower's own base just inside its edge, where
  the rain core has faded to ~5%. weatherFillTornadoes probes both columns (the four probe columns hold two tornadoes'
  pairs; with more, a window of four rotates a frame at a time) and draws the funnel at the outer place while a storm base
  stands over it, else at the inner one (`TornadoProbe::choice`, kept while its base holds; a move fades the funnel in
  again). The outer place alone stood PAST the drawn tower's base (its body fades out by ~0.85-0.9 Rc, its base rising
  there): over clear air the probe gate below hid the funnel while the Storms tab listed it on the ground. Probed at the
  report's storm (Argentina, Rc 21 km with the reporter's 20-km tower radius): 1.1 no base; 0.9 a base 2.65 km up; 0.75 /
  0.6 / 0.45 / 0.3 a base 1.0-1.15 km up, tau above 900-1000; captured, the funnel shows at 0.8 and is veiled by the rain
  core at 0.7 and in. At another (2036-11-25 off Brisbane) the outer place had a base 1.1 km up and a clearly drawn
  funnel, while at 0.8 it was lost in the rain (light_k 0.09 under tau ~1000, against rain): neither place alone works for
  every storm. The Watch views, `storms tornado` and the featured search frame the OUTER place (an inner funnel stands
  ~0.3 Rc nearer the tower: in frame from their distances). `state` -> `weather.tornado_list[]` also carries `placement`
  (outer / inner), `tower_km` (the drawn place from the dominant tower's axis), `rc_km`, `found` (the drawn place's last
  probe found a base), `found_outer`, `found_inner`. Cost (contended RTX 3070 Ti, 1600x900, the report's view, `storms
  tornado draw=1|0` interleaved x3): cloud_march within noise (funnel in frame +0.0-0.15 ms, out of frame +-0.2 ms; the
  A-vs-A spread 0.1-0.8 ms); the second probe column per tornado costs ~40 field evaluations on an idle thread of the
  lightning pass. The bake clears a
  rear-flank rain-free base (centred 1.1 Rc, cleared within 0.35 Rc: it covers both places) and suppresses the map's rain inside every storm envelope (x 0.05: "Rain" 3 saturated what was left).
  Only within ~250 km, by day. Harness `storms tornado [spout=1]
  [dist_km=] [alt=] [el=] [az_from=]`: the next daylit one among the storms alive over the next 12 h, time set into it,
  the observer on its inflow side; `state` -> `weather.tornadoes`. Known: a neighbouring storm's forward flank can still
  rain over the view (harness_runs/wx4: 2036-11-22 14:00); the cloud field inside a hurricane does not swirl (its noise is
  map-fixed; the flow is one global curl field).
  **Still transparent close up (2026-10-26, issue 20261026_191508)** — two causes: (1) cloud_march.comp's "a Gaussian the
  EYE is inside thins to 10%" (meant for a rocket's exhaust beside a followed stage) took the funnel's wide base and debris
  Gaussians within ~1 km: tornado Gaussians (ib.w >= 1024) are exempt; (2) the unified composite dimmed a plume's light by
  the cloud opacity at its depth SEGMENT's middle, and in rain a segment runs from a few hundred m to tens of km: a
  plume's light is now corrected to the opacity in front of its own closest approach, and the cloud light of its
  segment is dimmed only behind it (`sU`, the plumes' tau-weighted share of the segment's cloud in front of them; it
  was half their optical depth for all of it). Composite at 128 registers. **Terrain gate:** a supercell's tornado
  needs ground under 1000 m with under 400 m of relief within ~20 km at its touchdown (`tornadoOf`, CPU DEM; it touched
  down in the Nepal mid-hills); waterspouts unchanged.
  **A tornado needs a storm base over it (2026-10-27, issue 20261027_212628 "Tornado formation under absolutely zero
  cloud cover", a supercell 16 km off over the Argentine plains, the funnel standing in clear sky).** The probe
  (cloud_v2_lightning.comp threads 2-5) had found NO cloud in the column (0xFFFF, `base_probed` false) and the funnel hung
  from the Cb type's base anyway. Now the funnel, wall cloud, debris and roar are x `TornadoNow::present` (eased per
  storm over ~0.25 s in `TornadoProbe`), 1 only while the LAST probe found a base within 3.5 km of the ground with a
  tau >= 3 of cloud above it (`kTornadoMaxBaseAglM`, `kTornadoMinTauAbove`, weatherFillTornadoes); never probed (clouds
  v2 / the lightning pass off): none. Over that storm's spot the column held rain (from the anvil, 16 km from the tower
  with the user's 15-km "Cb tower radius") and the anvil above 6 km, no low cloud; a coverage floor at the stamp's
  rear-flank rain-free base (cloud_v2_weather.comp) was tried and changed nothing there (reverted). Three other
  tornadoes found by `storms tornado` (2037-01-16 .. 19) have bases 1.0-2.4 km up (tau above 530-1020) and draw as
  before. Harness `state` -> `weather.tornado_list[].present`.
  **One place for swirl and tornado (2026-12-30, issue_20261230_134647, issue_20261230_134804: "nowhere near the funnel swirl",
  "eats a huge chunk out of the main cloud above it", "Tornados float").** `SatelliteSim::stormMeso` gives the place under a
  supercell's updraft; everything that belongs there asks it: the mesocyclone's flow map (`updateStorms`, `stormSwirls_`), the
  funnel, wall cloud and debris (`tornadoOf`), the rain kept off it (`rainOffTrunk` in `stormCellRain`, the reach and the bins),
  and the weather bake's rain-free patch (the vortex records after the cyclones'). The funnel used to stand 7.5 km from the
  CATALOG tower's axis while the drawn cell had drifted 2.5 m/s x its age downwind: 20.6 and 20.9 km apart in the reports.
  With recorded storms (storm_model 1 to 3) the place is under ONE TRUNK of the cluster's recording a supercell plays, from a
  table (`kMulti250`, SatelliteSimStormVol.cpp: minute, x, y): from minute ~45 that recording is two trunks and its axis, where
  the swirl stood, is clear air 7-9 km wide: the reported "chunk" is that gap, not a hole made by the swirl. The southern trunk is
  the only one with a base over the whole time (minutes 10-86; within 1 km of the path at most 1.65 km of the column is clear, at
  minutes 42-55 and 70-73; the lowest 1.35 km is 47-100 % cloud); the path moves at most 374 m a recorded minute, ~5 m/s. A rebaked
  or new recording needs a new table (without one the place is the cell's axis). A tornado keeps one cell for its whole life and is
  moved in time until minutes 16-80 of a cell hold it. No swirl outside minutes 10-86 of a cell. Where the congestus storms' map
  draws the cell (storm_model 2, and 3's storms that do not stand alone), its tower is moved to the place. storm_model 0: the funnel
  keeps its two places, the swirl stands between them (0.95 Rc). A waterspout: the upwind edge of its cell's trunk.
  The foot stands on the DRAWN ground: the streamed tile's height (`terrainStreamHeightM`), the DEM only while no tile is there
  (847 m against 498 m drawn at 32.3 S 67.5 W: the whole tornado stood 349 m too high); the step when a tile comes is eased over
  ~1 s. The procedural detail (tens of metres) is not in it. A recorded storm's tornado is drawn whichever of its cells live (it
  needed the first). `state` -> `weather.tornado_list[]`: `swirl_km`, `ground_m`, `cell`.
  **Two hard edges beside it (2026-12-30).** (1) A recorded storm's lobes hang below its column's own base, where `CV2Field.hf` is 0;
  rain with hf <= 0 is rain ALONE to the march (`CV2_RAIN_LIT`: no light march), so the body there went dark wherever the rain core was
  over 0, cut off along the core's circle. `cv2FieldLow` keeps hf at 1e-3 at least where a storm's body stands. (2) The storm's measured
  depth toward the Sun (`cv2StormDiffuse`) travels in the forward peak's slot of the light list; within 5 deg of the Sun both are
  needed: there it takes the third order's place (-(1 + depth)), which the shading makes again from the first two. Without it the
  storm's light stepped at the cone's edge, a disc round the Sun.
- **Biome map + wildfires (2026-10-23, reworked 2026-10-24 from issue 20261023_225322 and again the same day from the
  user's QA; `Biome.h/.cpp`, `Wildfire.h/.cpp`, `SatelliteSimWildfire.cpp`, `shaders/wildfire_ground.comp`,
  `shaders/include/smoke.glsl`; plan `.plans/WEATHER_HAZARDS_PLAN.md`).** `wx::BiomeMap`
  (2048 x 1024 equirect, built at load in ~17 ms on 12 threads from the day map's 3x3 colour, latitude, the CPU DEM and
  the ocean mask): water, ice, tundra, boreal / temperate / tropical forest, grassland, savanna, shrubland, desert, + FUEL,
  DUST and URBAN bytes; `seasonalDryness(lat, doy)` (extratropical summer, tropical dry season: north peak ~day 15, south
  ~220). **URBAN** = the night map's lights (`earthNightCpu`, ~18-km box means of sRGB luminance, the brightest of nine
  reads over the texel and its edges; smoothstep 20 -> 34, the land's blue base ~14): `burnableAt` = fuel x (1 - urban),
  and no fire starts or runs where it is 0 (the user: "they seem to generate over cities"). Harness `biome [<lat> <lon>]
  [export=<png>]`. Kansas reads shrubland (the day map's tan prairie). **Fires** are a pure function of sim time: hashed
  per (1-degree cell, 1-day bin), rate 0.045 x burnable x dryness^2 x cos(lat) x "Wildfires (x)", ignited mostly in the
  local afternoon, log-normal life (median 2.5 d x size, 0.4-30 d), a burnt ellipse growing along the spread direction
  (`fireStateAt`: activity = growth x decay x a diurnal cycle peaking ~15:30 local; head / back / half width; plume top
  0.8-3 km, x2.6 for the rare pyroCb). Measured on 2036-08-12: 418 burning worldwide before the urban mask, 340 after
  (the lit farmland of India, China and Europe lost most); `fires world=1` -> `world_front_on_lights`: of ~3600 burning
  front samples, 1 on a texel of luminance >= 30 and 0 >= 60 (were 74 / 34 with the first, looser mask). The sim caches
  the fires born round the eye (`firesBorn`, per day bin; rescan on a move > 15% of the reach) and each frame
  (`weatherFillWildfires(out, n, pixFull)`, after the haboobs in the dust fill) draws, nearest first, within 600 km (to
  3000 km from orbit; faded over the reach's last 20%).
  - **The wind** (`wx::windAt(dir, h, t)`, m/s east / north): a pure function of place, height and time, coherent in
    space (neighbouring fires' smoke agrees): a zonal climatology (trades, westerlies growing with height, polar
    easterlies) + the CURL of three sets of travelling waves on the sphere (synoptic ~3000 km / days, mesoscale ~400 km
    / hours, small ~30 km / an hour: the wiggle), slower and backed ~25 deg near the ground (friction), turning with
    height by a slowly varying thermal-wind angle (up to ~+-35 deg by 3 km). A fire spreads along the field's 10-m wind
    a third into its life (`Fire::windAz`, the burnt ellipse's fixed axis: it does not turn); its SMOKE follows the
    field. It replaced a per-fire hashed direction (trades or westerlies +-75 deg) with a slow wander that ROTATED the
    burnt ellipse — the user's "wind seems random, in only one direction".
  - **The front is an ARC** (`fireFrontHeat(f, s, a, t, bio)`, 2026-10-24; the user: "fire generates as rings, at best
    they should be arcs with scattered flames here and there"): the burnt ellipse with FINGERS (`fireFrontAt` =
    the ellipse's point x `fireFrontRadiusK`, a radial perturbation ~10-24%) burns all round only while young; its
    ACTIVE ARC narrows over 1-14 h to a half angle of the ellipse's parameter of 50-80 deg (the head and the upper flanks of
    an ellipse ~3x as long as wide), turned off the axis by a slowly varying skew (one flank runs harder), x 0.25-1 toward
    the head; broken into RUNS of flame and gaps by a coarse noise (18-32 cells round, re-drawn over 1.5 h) thresholded
    so ~40% of the head and more of the flanks are out, NOTHING burning in a gap (the old pattern floored every gap and
    the back at 10-12%: summed round the perimeter it drew a closed ring); a finer variation (120 cells, 0.6 h); a few
    isolated flare-ups off the arc (fewer as it ages); x the biome map's burnable at the front's point (the front stops
    at a lake, a town, bare ground). Behind the arc the ground is BURNT (below).
  - **The front's points** (kFireBuf, `kessler_fireballs.comp` appends them; drawn like the city sprites): on a NESTED
    hierarchy round the perimeter (finest 2^14; 64 base segments subdivided by their nearest range), each point's level
    from its OWN range so they stay 3.5 px apart on screen near, 2 px from afar (50-300 km: a front then reads as a line
    of light, not beads), x `fireLodScale` (widened past 3500 a frame, relaxed slowly); the next level's points fade in
    carrying half their parents' light (energy kept, no pops). Per point: the flame (on the active arc, jittered across
    the front by the flaming zone's depth), a burning-out zone just behind a burning stretch (45%, a few hundred metres
    deep by the spread rate x 0.25-2.75 h, red, fading with the time since the front passed), the burn scar's sparse
    SMOULDERING spots (6%, anywhere toward the centre, dimmer inward; not a second ring), spot fires ahead of the head
    (8%, over burnable ground). **Brightness**: PHYSICAL (luminous intensity per metre of front = flame luminance 2e4
    cd/m^2 x (flame height x cos + flaming-zone depth x sin of the view's elevation) x heat x activity, x the stretch of
    front it stands for, / r^2, extinction -> a magnitude -> effectFlare, / (1 + 30 x the Sun at the fire) by day), then
    `fireShoulder` = 0.9 (1 - exp(-(x / 1e4)^0.45)): a big head 5 km off at night ~0.8, from LEO ~0.4 (about mag 2.3),
    the faint back and embers from orbit ~0.06. A flare of 0.5 is the point style's white peak (pointRefMag 1.5), so no
    point swells past a star's core. Until 2026-10-24 it approached 8 (16x that white, each point a swollen disc; a big
    head from LEO ~5.5): the user's "way too bright, overwhelming even from space". Flicker ~1 / sqrt of the front a
    point stands for (0.07-0.55). **A light on the ground is dimmed by T, not T^2** (`sat_point.frag`: city lights and
    fire points, `fragManualDepth`): the dust haze over a dry-season savanna (T ~0.3 along a grazing path 100 km long)
    squared hid every front past ~50 km.
  - **On the drawn ground** (`wildfire_ground.comp`, `recordWildfireGround`, right after the dust fill and before the
    cloud composite and the points): the CPU places points and flames over the DEM it has (the full DEM at the ignition +
    the 18-km copy's change across the fire); the ground drawn is the DEM + the procedural detail, tens to hundreds of
    metres off in rough country, so close up most points sat UNDER the drawn surface and the depth test hid them (the
    user: "they disappear when you are close": from a 600-m hill 5 km off none showed). Each point (a NEGATIVE range =
    the CPU's mark; its height over the ground rides in its direction's length, 1 + h / 1000 m: the flame half its
    height up, embers 1-1.5 m) and each flame Gaussian (its height in `ib.w`: emissive Gaussians read no ib.w) is moved
    onto `terrainHeightDetailed` at the march's own LOD (`tdGeomLodM` of its range) and its direction / range / view cone
    rewritten. One 64-thread dispatch over ~2000 points: GPU within noise. Without the snap pass (it failed, or terrain
    detail is off) kessler_fireballs.comp takes |range| and the normalised direction.
  - **Burn scars** (`sat_sky.frag` `fireScarAt`, UBO `fireInfo / fireC / fireU / fireV / fireAux / fireK`, 11184 ->
    12224 B, `weatherFillFireParams` from last frame's `firesNow`): the nearest 8 fires' burnt ellipses with the same
    fingers (64 radial factors a fire, packed in bytes) in the q frame: the day map goes to charcoal (0.028) with
    grey-white ash patches (~110 m) and unburnt islands (~300 m), averaged to their means past 60-400 m a pixel, never on
    lit land (the night map's lights there); faded over the last 15% of the fire's life (the scar ends with the fire:
    not yet a scar that lasts months). Not in SKY_LITE / SKY_ENV. From orbit by day a fire is a dark scar with the smoke
    leaving its active edge; at night the points carry it.
  - **Smoke from the whole active front** (2026-10-24; the user: "smoke trails only generate from singular points, and
    not the full fire circle / arc"): the front's heat (48 samples x their length) is cut into S sections of equal heat
    starting at the arc's coldest point (5 within 150 km, 3 within 500, 2 within 1200, else 1); each section is a SOURCE
    at its heat-weighted centre, 120 m + 0.4 x the flaming depth downwind, as wide as the section (1.2 x its rms extent /
    sqrt S), carrying its share of the fire's smoke and rising to its own layer (`fireInjectionHeightM` x (0.7 + 0.3
    sqrt(share x S)), 0.55-1.1: a weaker section injects lower); 20% of the strongest source's goes to the low layer (0.4
    x, near fires). Each source is a chain of PARCELS rising (`fireSmokeRiseM`, the updraft `fireUpdraftMps` 5-19 m/s)
    toward their layer, drawn from 0.12 of the rise time on (the hot gas right over the flames is clear: started at the
    ground, the first Gaussian's tails hid the flames from the side); a stretch's mass = the source rate (`tau0` 2.5-8 x
    the head front's width) x its share x the fire's activity WHEN it was emitted. Plus one flat, MASS-CONSERVING **pall**
    per fire (the smoke older than the streaks, ~4-day removal, 20-350 km: ~0.01-0.05 from above each). Up to 384
    Gaussians a frame (~60 a near fire). A contiguous
    range of the dust list (with the haboobs), its bounds in the list header's word 1 (bits 8-17 first, 18-27 count; bits
    0-7 the engine lights' count: every reader masks `& 255`).
  - **The smoke follows TRAJECTORIES** (2026-10-26, issue 20261026_204239: at 5 min/s "smoke kind of just wavers around
    randomly and sometimes just changes direction entirely ... changing wind direction at the fire's source should have
    no effect on smoke farther down the trail"). The streak was re-walked from the fire every frame with each stretch's
    wind taken at the time that stretch's AGE ago: every knot sat on the walk through the source's NEWEST wind, so a
    turn of the wind at the fire swung the whole trail as one body, and the pall was put at the trail's end + its wind
    now x up to 18 h (hundreds of km a swing). Now each parcel has a fixed EMISSION time on a nested grid (spacing d x
    2^l for the ages in band l, m knots a band: d = 60 s and m = 2 for a near fire's main source, 120 s / 1 for its
    others and mid-range fires, 240 / 480 s far; a parcel not on the next band's grid moves to its neighbours' mean over
    its band's last 35% and drops out where it coincides: no pop), leaves from the fire as it was then (the sections,
    injection height, activity and smoke production at that moment: `SmokeEmit`, cached) and is advected by
    `wx::fireSmokeAdvect` (Euler: windAt at ITS OWN position, height and time) on a fixed schedule of ages
    (`fireSmokeStepS`: 0.15 x the age, 20-900 s), cached as `SmokeTraj` (positions at the schedule's ages, interpolated)
    and only extended: a trajectory is a pure function of its emission time (time reversal reads the cache, a jump
    integrates from the emission). Only the head segment (the column's last ~1 min) rides on the wind now. The sections
    are labelled by their bearing round the burnt ellipse's centre from the spread axis (by the cut's start, which
    jumps, a parcel's source index named another stretch of the front at another emission: the streak zig-zagged), and
    an emission cut into fewer sections shares them out by rank. The trail's length is fixed per fire ((3 + 9 size) x
    0.8 h, 2-14 h; it followed the activity and stretched every knot as the day went on), its last segments fade over
    0.8-1 of it. The pall is the mass-weighted mean (sin^2 over [tauMax, tauMax + 36 h]) of parcels on a 4-h grid, each
    carried 2-50 h by the winds it met, its width from their spread. `wx::fireSmokeAt` (harness `fires go view=under`,
    `fires look what=plume`) integrates the same trajectory. Cost: the parcels' extension is a few windAt a frame
    (`fires` -> `smoke_traj_steps_frame`); after a jump ~80 steps a parcel, in parallel on the storm catalog's pool; the
    cache (`smoke_trajectories`, `smoke_emissions`: ~100-400 near four fires) drops entries unused for 600 frames.
  - **Stable sources, pieces shared by what is on screen** (2026-10-27, issue 20261027_212509 "Smoke trails": from 43 km
    over Thailand at 1 h/s, "ultra stretched particles", a star of needles below the fire). (1) The low layer (si 5) and
    the pall (si 6) left from the emission's STRONGEST section (`mainSrc`); on a weeks-old fire (front 126 km, five
    sections of nearly equal heat) that flipped between emissions minutes apart, so the low layer's knots jumped ~25 km
    across the fire (a segment 106-346 s old was 23 km long, ~300 m thick): needles crossing in a star, a new star every
    frame. They now go with the MIDDLE-rank section (`S / 2`: ranks are labelled by bearing, so the same stretch of front
    at every emission), and so does the "main" streak (the fine knot grid, its 0.8 mass with a low layer, `lastXY`). The
    heat-weighted centre was tried: on a long curved front it lies in the burnt area (one round puff). (2) The trail
    pieces are planned in two passes (`SegPlan`): pass 0 measures every segment (in view, pieces wanted: <= 2.2 x its
    width apart, >= 6 px on screen), then the budget (cap less one per pall) goes to every segment IN VIEW (nearest fires
    first), up to a quarter of the rest to segments off screen (their shadow, `smokeSunTransmit`), and the pieces by a
    water fill (the largest count M, <= `kSmokeMaxPieces` 32, whose extra pieces fit). The old share (cap - n - every
    segment left, at most 12) went to 0 whenever the fires in reach had more segments than the cap: every segment one
    Gaussian of sigma 0.5 x its length. `clouds_v2.wildfire_smoke_alloc` 0 (no UI) = the old share (A/B); harness `fires`
    -> `smoke_segments_drawn / _single / smoke_piece_gaussians / smoke_segments_off_view_dropped / _in_view_lost`.
  - **The curtain** (2026-10-28, issue 20261028_192133 "Smoke effects still spawn oversized oval particles": a bright round
    dot led every streak, and the ovals stretched as the trail turned). Each streak Gaussian is built from the smoke's own
    COVARIANCE (`emitCov`): its share of the trail's length along the Catmull-Rom tangent + the section's extent along the
    section's principal axis (`SmokeEmit::ax / extL / extW`, from the heat-weighted points' 2x2 covariance; sigma 1.7 x
    its rms so neighbouring sections join into one curtain along the front) + a round spread + the thickness. It was a
    frame on the segment (width always ACROSS it, `sB0` = 1.2 x the section rms / sqrt S: km-wide ovals that swung with
    every turn, and the head drawn at 0.3 x its length: the young column seen from above as a dense round dot). A
    segment's Gaussians stand on NESTED NODES in u = fixed emission times between its two knots (they age together: u
    does not slide), level s = nodes j / 2^s (0 = the midpoint alone), the next level's nodes fading in with the mass shared
    (the pieces were len / m apart and re-cut at every integer m: a jump). Pass 0's `want` is the node count (2^(s+1)+1).
    `clouds_v2.wildfire_smoke_curtain` 0 (no UI) = the old pieces (A/B). Videos at 1 min/s and 1 h/s from the report:
    harness_runs/fs/sm2 (worktree, untracked). Isolate the smoke from the ground with `clouds_v2.wildfire_scars false`
    (no UI): the report's "blue speckled oval" is the burn scar under the haze.
  - **No smoke Gaussian larger than the curvature of what it stands for** (2026-10-29, issue 20261029_084627 "Haze during
    eclipse": from 11.7 km at the 2037 totality the whole sky was bright white haze streaked toward a vanishing point; from
    79 km a 22-day fire's front was a white arc with straight tangent tails). Three earlier rounds patched sizes; the root
    was single Gaussians far larger than the curve of the shape they represent. Measured with harness `fires` ->
    `smoke_gaussians` (every smoke Gaussian as the GPU gets it: principal sigmas, range, height, the eye's Mahalanobis
    distance, the optical depth through the centre).
    - **Curved Earth** (cloud_march.comp `smokeCurvedInt`): a pall is one flat tangent-plane Gaussian up to 400 x 290 km;
      500 km from its centre that plane is ~20 km above the ground, so near an aircraft the "pall" hung over the eye
      (tau 11 along the view). The density is now evaluated in CURVED coordinates (height above the sphere through the
      centre, tangent-plane offset) by 8-point Gauss-Legendre over the exact intervals where the ray is inside both the
      shell (4.5 marginal vertical sigma; two intervals for a ray that dips through it) and the horizontal footprint (the
      exact horizontal marginal), then carried on as a Gaussian along the ray at the integral's mean. Only where the flat
      form is wrong: Gaussians whose drop over 3 horizontal sigma passes 0.15 of their thickness, and then rays within
      1-2x the sheet's tilt across its footprint (3 sigma_h / R) of grazing, or an eye between the flat and the curved
      sheet; blended (no seam). The per-Gaussian part (marginal vertical sigma, tilt, the eye's weight) is computed on the
      CPU in double (`writeSmokeSide`, dust buffer after the engine lights, `kDustSideSlots`, five vec4 to a slot) and
      packed into shared memory per tile by `cullDustForTile` (`sSmSide`): read per pixel it cost ~0.6 ms. It replaced the
      per-ray "move the flat Gaussian down by the drop" patch (faded out with the eye near the sheet, one crossing only).
      **Register cliff:** the curved branch must leave q, sq and o as the FLAT values and accumulate no second moment:
      any of those held live took the composite from 128 to 249 registers (probes in harness_runs/ecl).
    - **Billows along the path**: their contrast falls as 1 / sqrt(path through the Gaussian / 1.5 x its smallest
      sigma) (the noise read at the closest approach slid tens of km per pixel along a grazing path: the streaks).
    - **Front sections are chains**: `sources` samples the front at 192 points (was 48), each counting its own stretch of
      front (ds^2 / 12 along the tangent), and keeps each section as 4 sub-pieces of equal heat (`SmokeEmit::subOff /
      subW / subC`). The curtain draws a section as 1, 2 or 4 groups along the real front (level from its length over 3 x
      the smoke's round spread and over 12 px, cross-faded), each with 1.7 x its own rms along the front from its 2x2
      COVARIANCE, interpolated between knots as a matrix (no axis to flip or spin). It was one straight Gaussian of 1.7 x
      the section's rms: 50-60 km bars tangent to a curved front. The groups SHARE a segment's pieces with its nodes
      (`want = max(nodes, groups)`): as nodes x groups the plan filled the budget (+25% Gaussians, ~3 ms over a big fire).
    - **Pixel floors at the NEAREST range** (emit / emitCov / the pall's thickness): a pall centred 528 km off but reaching
      the eye was thickened 0.9 -> 3.3 km for its centre's pixels.
    - **Eclipse**: plumes and smoke take the Moon's shadow on their sunlight and its sky light on their sky share, per
      pixel (eclipse.glsl, uniform gate): at totality the smoke stood full-sunlit white.
    - Measured (RTX 3070 Ti, 1920x1009, HEAD vs fix in alternating runs): the report's shots 3.5 / 5.4 -> 3.7 / 5.5 ms,
      over a big fire from 26 km (issue 20261028_192133) 21.9 -> 22.3, beside a fire on the ground 6.0 -> 6.4-6.9 (the
      curved pall where it is needed). Composite 128 registers, no validation messages.
  - **Smoke light**: GREY (2026-10-26, issues 20261026_204045 / _204239 "it appears so beige") — fresh (0.62 grey)
    albedo 0.45 (black carbon) to aged / pall (0.75, 0.76, 0.78) 0.6, the sky's light on it BLUE (0.66, 0.82, 1.08: it
    was a brown-grey (0.80, 0.79, 0.76)), x "Smoke tint" (-1 blue-grey .. +1 brown) and "Smoke brightness"; its scattered
    light is as spectral as its extinction (smoke.glsl `smokeScatterColor`: (1 - e^(-tau sp)) / (1 - e^(-tau)), luminance
    1: a thin veil blue-grey from the side, a thick column grey), replacing the reddening of the light leaving it (0.15 x
    its view depth) that, with the warm tints, made every plume beige. Brown-orange now only where the light crossed
    smoke or air toward a low Sun. The Sun's colour at each Gaussian's centre (`atmExtinctionMag` along its path, the rocket
    plumes' k), and in `cloud_march.comp` the Earth's shadow PER PIXEL for smoke (a 350-km pall lit as at its fire glowed
    over the night side: "glow is stupidly intense", and at dusk "smoke looks super bright"). Composited SPECTRALLY
    (`kSmokeSpec`, Angstrom ~1.6: the Sun seen through it dimmed and red, no sky light given back); the light inside
    reddened by its own path to the Sun (0.6 x, capped 1) — the haboob walls keep their stronger 1 / 3 and their exit
    reddening 0.5 / 1.2 (the first cut's orange-brown smoke). The Angstrom exponent is x "Smoke spectral" (`kSmokeSpec`^s,
    CloudV2Params `gnd.y`, also in `smokeSunTransmit`; 1 = fresh smoke's ~1.6,
    default 0.6: at 1 every cloud seen through a plume turned tan). **Far clouds behind smoke** (issue 20261026_204045:
    "they pock through the smoke layer", light-blue shapes): the air split's pull toward the smoke (cloud_march.comp,
    cloud_v2_combine.comp) used the smoke's light-weighted distance, for a pall often PAST the cloud (the split moved
    farther, the bright horizon air in front of the cloud added undimmed), and split linearly in distance, where the
    horizon air saturates within ~50 km. Now the smoke distance is at most 0.6 of the cloud's, and the split is solved in
    air-brightness space (`smokeAirSplitM`, cloud_occlusion.glsl: air to the smoke + the cloud's share x the air from
    there). Still not spectral (the air between smoke and cloud is not reddened by it). **The air's brightness is the ray's own
    air** (2026-10-27, issue 20261027_182936 "Orange weirdness from orbit"): 1 - e^(-0.2 c(t)), c = the molecular column
    from the eye along THIS ray (`atmColumn`, inverted by bisection; 0.2 c = t / 40 km for a level ray at sea level, the form it
    replaced). With 1 - e^(-t / 40 km) from orbit both ends had saturated (the split clamped at 552 km): every cloud past it
    seen through a trace of smoke (pTau > 1e-3) lost the limb's blue haze in front of it, a hard-edged orange-yellow patch the
    shape of the pall's reach, whatever its optical depth (wildfire_smoke 0.1, spectral 0, brightness 0 all kept it). The
    combine pass takes the camera now (`CloudMarchPC` as push constants). **The sheet's curvature drop fades out with the eye
    in the pall** (within 4 -> 2 vertical sigma of the curved sheet): from 1.1 km inside a 1-km-thick pall a ray along the
    horizon has its flat closest approach ~200 km out, the drop there put its smoke past the horizon's clouds (dustSegW), and
    the bright cloud band showed through as a white line along the horizon (same issue, shot 3). Open: a pall from one big fire
    is tau ~0.4 from above here (the comment at its emit says 0.01-0.05). Billows per Gaussian, a
    second octave at ~4x for smoke. `sat_sky.frag` (`smokeSunTransmit`) dims and reddens the Sun on land and sea under
    it (the first 96 Gaussians; skipped where the Sun is down: it cost ~1 ms from orbit at night).
  - **Smoke behind a cloud takes its own air** (2026-11-08, issues 20261108_171841 "Black line on horizon" and
    20261108_172203 "Render artifacts within rain", inland NSW / QLD, a pall at the horizon). The sky pass has ONE air
    split per pixel; with a cloud on the ray the composite put the smoke at its share IN FRONT of the cloud (pFrontT)
    and, with none in front (gBB ~ 1), skipped the smoke entirely: a pall 200-300 km out behind a thin high veil
    (45-80 km out, seen from 14 km) or behind a rain curtain (a few hundred m out) took the veil's / the rain's split
    and drew dark grey for the air it lacked: a line along the horizon, and the half-res "blocks" in the rain (gone on
    leaving the curtain: no cloud on the ray, the smoke's own distance). Knock-outs: `clouds_v2.wildfire_rate 0`, the
    composite's plume block off, or the sky's split at infinity removed both; the far layer, cirrus, fog, sky TAA, the
    march budget, the Sun volume, every term of the cloud's light did not. Now (`cloud_march.comp`, end of the plume
    block): `dustCloudsCS` also returns `tBack`, the light-weighted distance of the plumes past the cloud's first contact
    (all less those in front: two more sums in its loop took the composite from 128 to 249 registers); the segment
    loop sums the plumes' visible opacity in front of / past that contact; their distances merge in air-brightness space
    (`smokeAirSplitM`, which now takes either order), and the final split weighs the smoke as ALL the composite's
    opacity but the cloud's (1 - A - gBB (1 - T_cloud)). Also with no opacity profile on this frame's ray but a resolved
    cloud nearer than the smoke (rain's sparse rays). DA.a carries the merged distance FLAGGED (the half float's lowest
    mantissa bit, `cloudAlphaFlag`) and `cloud_v2_combine.comp` then splits two-sided with the same weights. The
    brightness is now the air's own optical depth, 0.108 per molecular column (Rayleigh, 550 nm) + 0.0138 per aerosol
    column: t / 40 km for a level ray at sea level as before, half the old 0.2-per-molecular-column above the haze
    (from 14 km the old form put the merged split ~100 km short: a 5-8 level line left). Reporter's views (luminance
    levels): 171841 the line's dip below both sides 26-42 -> <= 4 (no wildfire at all: <= 3); 172203 shot 1 horizon
    band std 8.7 -> 2.8 (no wildfire: 2.7), shot 2 band px > 15 below the median 298 -> 0. Composite 128 registers;
    GPU within contended noise of HEAD with the march unchanged (interleaved, RTX 3070 Ti shared with two other apps).
    Seen changing elsewhere: a pall seen from high above (issue 20261027_004019) +1.4 levels hazier (the slower brightness).
  - **The dust list's share-out** (2026-11-17, issue_20261117_195951 "Smoke trails or bust": smoke "popping in and out"
    between near-identical views from 2-4 km and 150-370 km near the start vantage, a Starship launch in sight). The
    launches fill the list first (launchFillVisuals), then tornadoes, haboobs and the smoke, then the flames. The smoke's
    room was the list's first 1024 - 512 entries with the flame band (an absolute index); since the plumes' coverage
    budget (2026-11-16, launches.md) their room reaches ~730 entries, and the smoke's range was then EMPTY: the report's
    shots 4 / 5 measured plume_room 724 / 629, `fires` -> smoke_range [0, 0], 14 / 54 segments in view lost; shot 7
    79 Gaussians with 20 lost, shot 8 (10 s later, the plumes' eased room lower) 151 with none lost. Now: the smoke may
    reach the list's end less a floor kept for the flames (`kWildfireFlameFloor` 256 with the band, 96 without; the
    flames take what is left, up to 512), and the smoke reports its demand (`smokeDemandLast`: the segments in view with
    the pieces they want, a quarter of those off screen, the palls in the list, the 80 at the flames; <= 576), which
    with the tornadoes', haboobs' and the flames' floor is `weatherDustWant` (eased down 3% a frame): the launches leave
    that much free next frame (at least 256, never below their 384). `clouds_v2.wildfire_dust_share` 0 (no UI) = the old
    split (A/B). Harness `fires` -> `smoke_demand`, `weather_dust_want`, `smoke_segments_in_view_lost`.
  - **The smoke layer** (2026-11-17, same issue: "a greyer effect with more broad diffusion in a layer (see launch site
    noct cloud implementation). This layer needs to make sunsets redder, and be a visible haze on the horizon"). What
    goes to it: (1) the pall (the smoke older than the streaks), no longer a Gaussian in the list: each fire's pall (its
    mass, centre, axes, mid height `ground + zP`, thickness 0.35 H + 400 m) spread a further
    `clouds_v2.wildfire_smoke_layer_spread_km` (60, no UI; the mass kept); (2) the TRAIL as it ages: a segment's mass
    moves from its Gaussians to the layer over 0.5-1.5 h of age (`kSmokeLayerHandS` 1 h, smoothstep), spread by its age
    (25 km x sqrt(h), at most the spread above). The fresh column stays particles; the 2-14 h chain of puffs downwind is
    the haze now (and no longer takes the list: the report's views 105-399 -> 26-215 smoke Gaussians). Its optical depth is
    x 3 the streaks' cross-section (`kSmokeLayerOpticalK`: secondary organic aerosol adds ~1.5-2x the primary mass within
    hours, aged smoke's mass extinction ~4.5 against fresh ~3 m^2/g; at x 1 the report fire's haze peaked at a column of
    ~0.15, invisible from the ground). All of it is summed into a 128 x 128 map of the layer's column (tau at 550 nm),
    column-weighted mid height and thickness (the mixture's spread; two half floats a texel: 8-bit heights of 40 m
    stepped the horizon band) in the EYE's tangent plane (gnomonic: a point at ENU P maps to R P.xy / P.z; half-size =
    the farthest piece + 3.5 sigma, 300-4000 km; no piece narrower than 2 texels, its mass kept), rebuilt each frame
    (SatelliteSimSmokeLayer.cpp smokeLayerBuild; a mirrored storage buffer). `shaders/smoke_layer.comp` runs after the noctilucent pass on the cloud composite's
    targets, over the ray inside the shell from sea level to the layer's top (the highest texel's mid + 3 sigma), cut
    at the surface (scene depth, sea-level sphere, else 2000 km):
    - Steps on a FIXED GRID from the ray's entry (25 km; L / 16 past 400 km of ray), the last one ending at the pixel's
      depth, so neighbouring pixels share their steps; the vertical Gaussian integrated EXACTLY over each step (erf
      between its end heights: a grazing ray through a 2-km layer gets its deep horizon band with a handful of steps).
    - Spectral extinction at the PHYSICAL Angstrom exponent (smokeSpecK of "Smoke spectral" / 0.6: ~1.6 at the
      default, where the streaks keep 0.6 x it so the clouds behind them do not turn tan): the Sun, its glare
      (sat_sky.frag reads the composite's spectral transmittance at the Sun's place, hueC) and the sunset redden.
    - Light: a spectral albedo 0.9 x (1.033, 1, 0.956) (aged smoke absorbs blue: brown carbon), once a scattering, x
      (the Sun through the air, as the noctilucent layer's, and through the layer along the Sun's own ray: 4 steps to
      where it leaves the layer's top, at most 600 km, the vertical profile exact over each; it was the column above
      read at one point toward the Sun x a slab's slant, which near the terminator jumped hundreds of km with the Sun's
      height; x HG g 0.6, + two octaves of multiple scattering:
      half the energy, a quarter of the depth, half the asymmetry, one more albedo each, x 1 - e^-(the local column) so
      a thin haze has none; + the Sun's light the smoke above has scattered down, x 0.5; + the clear sky's light, 0.18
      of the Sun's, through the smoke above, e^-(1.7 x its column)) x "Smoke brightness", x the air's transmittance
      from the eye. The light from above was a fixed grey-blue sky share (0.35 x 0.5 of the Sun's, no smoke in its
      way): at the report's sunset, with the direct Sun gone through the haze, it was most of the layer's light and
      turned the whole view mauve. A step's light is taken at the mean height of the smoke between its end heights (a
      truncated normal's), not the step's middle.
    - Composite, the ray split at the texel's cloud distance tC (|a|, never past the surface): the smoke in front of
      it in front of the clouds' light, the smoke past it behind their transmittance: B' = B Tf + Lf + A Tf Lb,
      A' = A Tf Tb (continuous: with no cloud, A = 1 and B = 0, the two halves are one ray). It was in front or behind
      by the eye's height alone and cut at an opaque cloud: a translucent cloud edge took the whole ray's haze in
      front of it, a dark halo round every cloud from 4 km (report shot 3).
    - The sky pass's air split moves from the texel's distance toward the haze's light-weighted distance by the
      haze's share of the opacity (lySplitM: smokeAirSplitM's, 22 halvings): the air beyond the haze is dimmed by it.
      ONE rule for every texel, so it is continuous in the opacity: opaque texels keep their sign (cloud_march stores
      its own merged split there too), emissive-flagged ones their flag. A texel without a cloud carries -60000 km;
      solved toward there with 14 halvings (a 3.7-km grid) the split over the ground ran past 100 km except on rings
      where the grid landed short: the dark ARCS across shot 3's ground (debugview cloudairsplit). The far end is now
      the surface. cloud_march flags (cloudAlphaIsEmit) a texel with no cloud whose distance is the plumes' / the
      emissive light's, and clears the flag where its march found any cloud, however thin, at the same merged
      distance; the flag's edge is the clouds' half-res mask, wider than anything visible. Branching on it (the flagged
      texels split toward the surface) put the split ~30 km out beside ~3 km inside the mask, where the eye sat in the
      young smoke (opacity ~0.8, 1.6 km off): a dark tan skirt round every cloud ending in a staircase (round-2 review,
      shots 5/7/8; the step of (layer) - (no layer pass) across the mask's edge, p50 30 -> 3-6 levels, p95 ~45 -> 8-12,
      the sky elsewhere 11-20). Skipping them instead left a hard-edged tan diamond round the fire from 153 km
      (report shot 2): the flames' distance kept while the haze dimmed the air past it.
      The haze past the cloud counts toward the split's distance and the haze's opacity only as SEEN: each step's
      weight behind tC x the cloud's transmittance x the haze's in front (aS = 1 - Tf (1 - aB (1 - Tb)), = 1 - Tf Tb
      with no cloud, so a clear texel is unchanged). Counted whole, an opaque cloud's split went to the haze hidden
      behind it, and that ray ends at the sea below the horizon (~110 km from 1 km up) but at the layer's top above it
      (hundreds of km): the split, and the air the sky pass puts in front of the cloud, jumped at the horizon, a
      hard-edged pale band across every cloud over the horizon (issue_20261118_210334, "clipping on clouds"). Measured
      at that shot (1920x1009, held exposure): the step across the horizon row (3 rows below - 3 above, 128-px column
      bands) over the cloud -14 to -24 levels -> -1.5 to +4.0, the layer off -1.3 to +4.9 there (the cloud's own); the
      clear sea's bands unchanged (within 0.5). Cloud texels with haze behind them read a little darker than before
      (less air in front): the 2026-11-17 report's shots 2 / 3 / 5 mean +0.4-0.9 levels past the A-vs-A floor, p99 6-12;
      the clear sky, the horizon band and the Sun identical. Pass cost unchanged (3 interleaved reps, GPU total 16.70 /
      16.65 / 16.65 ms base / fixed / base again).
    The layer's pieces (the 12 heaviest) also go to the dust buffer's tail (after the side slots, `kSmokeShadowSlots`
    32: slot 0's c.x the count) as Gaussians NOT in the drawn list, which sat_sky.frag smokeSunTransmit adds to the
    ground's Sun: the direct beam at the physical Angstrom exponent + what the haze took out of it x the albedo
    (0.93 / 0.90 / 0.86) x a two-stream diffuse transmission 1 / (1 + 0.3 tau), tau the geometric mean of the vertical
    and the slant column. The direct beam alone took a low Sun out of every field under a column of ~0.5 (fields near
    black at the report's dusk). The streaks and the smoke at the flames are lit by the same Sun through the layer
    (sunLightAt x smokeLayerSunTransmitCpu, SmokeLayerCpu.h: last frame's map on the CPU, the same direct + octaves +
    scattered-down light), and their sky light under it is the haze's (the Sun's colour through it) by 1 - e^-(2 x the
    column above): with the direct beam and the blue sky alone the dimmed column read lavender.
    `clouds_v2.wildfire_smoke_layer` (1, no UI) x its optical depth; 0 = no layer: the aged trail and the palls are
    Gaussians again, lit as before (no layer in their light, the blue sky's), the ground's Sun shaded by the list only,
    exactly the smoke of before. It does NOT undo the dust list's share-out (`wildfire_dust_share` 0 does: both 0 =
    the old build). Harness `fires` -> `smoke_layer` (pieces, max_tau, top_m, half_km, build_ms, `eye`: the column over
    the eye, the part above it, its mid height and sigma, the Sun's transmittance to the eye);
    `shaders reload smoke_layer=<spv>`. Off on Potato.
    - **No wildfire smoke on Planetarium or Potato** (2026-11-21, issue_20261121_160405 shot 8 "Wildfire smoke should
      not exist in this mode": from 229 km the smoke layer's composite over the flat Planetarium ground was a grey
      haze with an orange-brown wedge and a straight edge). `SatelliteSim::wildfireSmokeDrawn()` = not `lightSkyOn()`:
      `weatherFillWildfires` sees "Smoke" and the layer's gain as 0 there (locals shadowing the members, which keep
      the user's values), so no streak plans, no smoke at the flames, no palls: the dust list holds no smoke, the
      layer's map is empty (`smoke_layer.on` false) and `recordSmokeLayer` returns before its barrier and dispatch
      (it did so on Potato only). The fire points, flames, embers and their light are built as before (none reads the
      smoke; the points' Sun takes no layer). At the report's view: the frame against the same view with "Smoke" 0,
      mean |difference| 2.38 levels before, 0.23 after; `fires` -> 116 smoke
      Gaussians and a layer of max tau 1.01 before, 0 and off after; Medium at the same view still
      draws the smoke.
    - Measured (RTX 3070 Ti, 1920x1009, the report's shots 1 / 3 / 5, one live app, 3 interleaved reps of 90 frames,
      GPU total ms, old = `wildfire_dust_share 0` + `wildfire_smoke_layer 0`, run twice; the build of 2026-11-18): shot
      1 (370 km) 37.4 / 37.2 -> 36.6 (noise); shot 3 (4 km, inside the old trail) 33.0 / 33.3 -> 29.3 (the trail's ~130
      Gaussians are the layer now); shot 5 (2 km beside the fire) 30.1 / 30.2 -> 34.1, where the old draw had NO smoke
      (the bug); the share-out alone with the old trail Gaussians was 34.9 there. The sky pass +0.2-0.8 ms at shot 5
      (ground shading by the layer's 12 heaviest pieces; all 31 cost ~+0.6 more). CPU +0.1-0.4 ms (the map 0.1-0.3
      ms). The layer over the eye at the report's views: column 0.36 at shot 3 (0.13 above the eye, 4 km up), 0.35
      at shot 4 (0.31 above), 0.17 at shots 5-8 (all of it above, 2.1-2.4 km up); the map's largest 0.53; the Sun
      2.4-4.8 deg up, its light at the eye through the layer (direct + scattered on) 0.45-0.75. harness_runs/smoke_ab,
      harness_runs/qa-smoke-a2 (worktree, untracked).
    - Along the reporter's last seconds (shots 4 and 8, `path goto` 0-10 s then `path play`): 0 segments in view lost
      at every pose; with the old split the smoke range was empty after shot 4's path and 27-41 segments were lost
      along shot 8's. Moving vs settled along shot 8's path (tstab's measure, 5 frames): mean 1.65 levels with the
      layer, 1.81 without (floor 0.53); p99 22 against 11 and 1.4% of pixels past 16 levels against 0.1%, at the
      clouds' edges at the top of the frame (the layer's split follows the clouds' unsettled distance there). Time
      warp over the fire from 153 km at 60x / 300x: the smoke drawn throughout (0 lost), no patches; at 3600x the
      Sun sets and the haze goes dark with the sky.
  - **The flame band** (2026-10-27, issue 20261027_212337 "Flame particles": "the sprites seem to disappear when up close
    and are just dots"; `clouds_v2.wildfire_flame_band` 1, no UI, 0 = the old tongues below). Two causes: the close-up
    flames, their share of the points and the glow were gated on the range to the IGNITION point (a fire burning for
    three weeks had its front ~100 km from it: 44 m over that front, 125 km from its ignition, no flame at all; now
    `nearKm`, the nearest of 64 front samples), and the tongues stood >= 40 px apart by the range to the fire's centre,
    each its true size (sub-pixel from a few km, missed by the half-res composite). Now tongues stand `kFlamePx` (9 px)
    apart on screen at the level their own range asks (64 base segments, nearest first, each walked down to 2^16 round;
    levels cross-fade as the points'), budget 256 (smoke's cap is the dust list less that), `flameLodScale` widening the
    spacing when it binds. A tongue the eye resolves (`res` = smoothstep(2, 6) of its height in px) keeps its shape and
    gets two LICKS (narrow, taller, swaying and flickering on their own phases); an unresolved one is its stretch of
    front (a ribbon segment 0.35 x the spacing along it, >= 0.9 px tall) carrying the stretch's flames' light (60% of
    its area at the flame's radiance): no brighter than the flames. Radiance / the on-screen overlap where the front
    runs along the view (flames are near opaque; additive tongues there were a glowing tube). The points keep half
    their flame light within the band's range (their glare / bloom). Measured (RTX 3070 Ti, 1600x900): +0.7-1.4 ms GPU
    500 m from the front. Harness `fires` -> `flame_band`, `flames_wanted`, `flame_lod_scale`,
    `flame_band_top_range_ds_sA_sV_res_K_lv_rad`. Open: the near end of a front running at the eye is still a bright
    glow; the licks are Gaussians, not textured flame.
  - **The front close up, reworked** (2026-10-28, issue 20261028_191813 "Fire effects": "Fountains of Bellagio. Rhythmic
    pillars always spawning in pairs ... more fluttering shape, maybe embers ... the flame front needs to be less of a line";
    and "panning disappearance").
    - **The panning bug**: the front's points and flames were placed over the full DEM at the IGNITION point + the
      18-km copy's change across the fire; 47 km from the ignition that put the front by the eye ~130 m above the drawn
      ground (harness `fires` -> `flame_band_nearest`: el +68 deg at 86 m). The GPU snap moved them down, but the CPU view
      cull had tested the raised place, so looking down at the front beside you every flame and point there was culled.
      Now `groundAbsAt`: the 18-km copy at the point itself, shifted near the eye (3 -> 25 km) to the GPU's ground under
      the eye; the culls allow 25-30 m for what the snap still moves.
    - **A ragged band, not a line**: `wx::fireFrontWiggleM` (four octaves along the arc from the BACK, ~35 m .. 2 km,
      re-drawn over 20 min .. 8 h) moves the edge for the points, the flames and the near smoke (`edgeOf`); each tongue
      stands at a hashed depth into the flaming zone, a third get a smaller flame burning out behind, spot flames ahead
      of the head (8%).
    - **Clusters, not paired licks**: a resolved tongue is 1-4 flames at hashed places along it, each a body + a tip
      leaning downwind and swaying, its height pulsing with smooth value noise in t at the puffing frequency of its
      width (~1.5 / sqrt(D) Hz), the bigger ones shedding a rising, fading puff. **That frequency is a constant**
      (`FlameCand::hhRef`: the tongue's size at full activity and heat 1). Every phase is `t x fP` with t ~1.2e9 s
      since J2000, so a frequency that follows anything that drifts with t (the heat, the activity) moves the phase by
      `t x dfP/dt`. With fP from the live `hh0` (2026-11-15, issue 20261115_133156) a relative drift of 4e-8 per ms
      was ~25 cycles per ms, and every frame drew a new random height, sway, flicker and puff (frame-to-frame
      |d| 8.2 on the shot's fire, 87% of the power above 4 Hz; now 0.47, 3%, mean brightness unchanged). Any new
      `t x rate` animation here must take its rate from hashes and constants only. Budget 512 (smoke n + 576): two passes
      (`FlameCand`), the nearest tongues take the most flames that still leave every farther one a single flame;
      `flameLodScale` widens the spacing only when even that overflows (`flameNearScale`, the floor 1.4 x the flame
      height, only once that saturates). `kFlamePx` 12. Unresolved ribbons overlap (0.45 x the spacing).
    - **Embers**: kFireBuf points from resolved tongues within 2.5 km (1-4 a tongue, `emberCap` 900 past the points):
      born on a hashed 2.5-7 s cycle, rising on an exponentially slowing updraft, drifting with the 10-m wind, swirling,
      cooling yellow -> red. Their height rides in the direction's length like the points' (the snap).
    - **Smoke at the flames** (`nearSmokeLast`, reserve 80 Gaussians in the smoke's range, fires whose front is within
      8 km): columns ~55 px / 8 flame heights apart, two dark (albedo 0.14-0.26) puffs a column on 10-25 s cycles rising
      a few m/s, widening and fading below the streaks. Not ground-snapped.
    - Measured (RTX 3070 Ti, 1920x1009, the report's place at night 50 m up, FOV 90): GPU 37.25 vs 36.90 ms with the new
      flames + near smoke off (`clouds_v2.wildfire_debug` 9), CPU (the fill, `launches` bucket) 2.04 vs 1.17 ms.
      Harness `fires` -> `embers`, `near_smoke`, `flame_near_scale`, `flame_max_sub`, `flame_band_nearest`,
      `points_nearest_m`; `clouds_v2.wildfire_debug` bits 1 no flames, 2 no points, 4 no smoke, 8 no near smoke, 16 no
      embers, 32 no pall, 64 no front sections across the curtain (one piece at each section's centre) (no UI). Captures
      harness_runs/fs/fn1 (worktree).
  - **Flames close up** (the old tongues, `wildfire_flame_band` 0; within 40 km, faded 25-40 km): emissive Gaussians (dust list `col.w` 1, AFTER the smoke's range
    so `smokeSunTransmit` does not take them for smoke) standing on the active arc, tongues 0.66 x the flame height tall
    and 0.35 x it + 0.05 x their spacing wide (were 0.3 x the spacing: neighbours merged into one band), spaced >= 40 px,
    radiance the flame's pi L / E_sun (~0.5 of a white sunlit surface) x heat^1.5 CAPPED in displayed light at 0.6 (x
    1 / `skyExposure()`: at the night exposure the physical value was a white blob), flickering; at most 96 a frame.
  - **The glow** (the nearest 6 fires at night, within 120 km, faded from 40): up to three engine lights a fire at the
    heat-weighted thirds of the active arc, 30 m + half the flame height up, intensity = the front's summed light (24
    samples) x 0.004, at most 3 suns m^2 a fire (a Falcon 9's flame is ~8, a Super Heavy's ~50), r0 >= 250 m. It was
    0.06 of it at the head (~2000 suns m^2 for a big fire: x the night's ~2600x lift it lit the haze and the ground
    orange over a whole view from 5-100 km: "light is overwhelming"). Now it lights the smoke column's base and the
    ground round the fire, a few km.
  - Settings `clouds_v2.wildfire_rate` (default 0 = OFF since 2026-12-01, issue_20261201_201332: the smoke costs up to
    ~30 ms of cloud march and cuts dark blocky holes in the clouds until the plume rework; renamed from `wildfires` so
    every saved 1.0 reads as off once) / `wildfire_smoke` (x optical depth) / `wildfire_light`, and (2026-10-26) the smoke's
    look: `wildfire_smoke_brightness` 1 (0-5, x its scattered light), `wildfire_smoke_tint` 0 (-1 blue-grey .. +1 brown),
    `wildfire_smoke_spread` 1 (0.25-4, x the plumes' and the pall's width, same mass), `wildfire_smoke_spectral` 0.6 (0-2, x
    the Angstrom exponent ~1.6: 0.6 = ~1, aged smoke's; 0 = grey) (Weather window > Controls > WILDFIRES). Harness `fires` also
    gives `smoke_*` (those settings, the cache sizes) and `smoke_segments_si_a0_a1_len_sb_sc_sigma_tau_z` (every drawn
    segment: 10 x fire index + source, 5 = low layer, 9 = the pall). Harness
    `fires [world=1]` (points, flames, lights, point_lod_scale, point_peak_flare / point_flare_sum, glow_suns_m2,
    smoke_sources, ground_snap; per fire flame height, ground, wind at 10 m / 3 km; the nearest's smoke knots; world=1:
    `world_ignition_on_lights` / `world_front_on_lights`), `fires go [k] [view=side|under|orbit] [local_h=] [dist_km=]
    [back_km=8] [alt=] [pyro=1] [age_h=]` (side: across the SMOKE's wind, back_km upwind of the head; under: below the
    smoke age_h old, `wx::fireSmokeAt`), `fires look [k] [what=head|plume] [age_h=]` (aim at the k-th nearest; run a frame
    after a `fires go`). Views: `harness_runs/fr/views.satcmd` (untracked; captures in screenshots/rework_20261024/fires).
    Cost (RTX 3070 Ti, Medium, 1600x900, 2036-08-12's biggest fire, Madagascar savanna; on vs off interleaved in one run,
    `harness_runs/fr/perf.satcmd`): 600 m from the head at night GPU 12.9 vs 10.4-11.4 ms (+1.5-2.5: the sky pass's
    smoke and scar, cloud_march +0.7-1.1, points +0.24), CPU (the launches bucket, where the fill runs) 1.8 vs 0.27 ms (since perf4-cpu 2026-10-24 the front's 64 base segments are built in parallel on the storm catalog's thread pool, each into its own list, appended in order and cut at the budget — the same points in the same order: `fire.front` 1.7 -> 0.7 ms, the fill 1.95 -> 0.95 ms; a rescan of the fires near a new place, `firesBornRows` over row bands, ~4 -> <1 ms on the landing frame);
    5 km off, 600 m up GPU 8.0-8.2 vs 6.7 (+1.4), CPU 0.81 vs 0.26; from 400 km by day GPU 6.0 vs 5.9, CPU 0.64 vs 0.22.
    cloud_march and the composite at 128 registers. Displayed luminance (mean / p99.9 of the frame, 0-255) before -> after
    at night: 600 m 42 / 101 -> 16 / 130 (the glowing haze gone, the front visible), on the ground 9 km off 30 / 216 ->
    13 / 39, 5 km off 600 m up 33 / 197 -> 13 / 46, 20 km 22 / 127 -> 13 / 43; orbit and day views within 1-3%.
    Not yet: burn scars that outlast the fire, pyrocumulus caps, smoke in the far cloud layer / weather bake, a Fires
    list in the Weather window, fire ambience, fires in a snowy boreal November (the dryness curve leaves ~6% of the
    summer rate at 60 N in late November: the issue's Siberian fires), the smoke's shape by day (a column that bends over
    into a flat layer within a few km; no towering convective column).
- **Haboobs (2026-10-23, reworked 2026-10-24 as CLOUD; `SatelliteSimHaboob.cpp`, `clouds_v2.glsl` `cv2DustWallSigma`,
  `cv2_storms.glsl` `cv2DustWallAt`).** A storm's gust front lifting dust: `haboobFrontOf` makes the front from the storm's
  towers (map frame -> Earth-fixed by the drift phase): line systems along their line of towers, dG ahead (5 km + 14 km x
  smoothstep(0.5 h, 3 h) of the storm's age), curving back round both ends; multicells / supercells a semicircle round the
  dominant tower. **"Ahead" is the storm's motion OVER THE GROUND** (its map-frame motion plus the map's drift): ahead of the
  map-frame motion alone, a storm moving against the drift ran its wall AWAY from a viewer put "ahead" of it (~15 m/s in
  the Gobi tests). Where the biome map's DUST x the front's strength x "Haboobs (x)" (`clouds_v2.haboobs` 1) passes 0.08:
  - **The wall is cloud in the clouds v2 field** (the user: "I really just want the cumulus clouds but beige"). Each frame
    `weatherFillDustGrid` (after `updateStorms`) rasterises the fronts into a 512 x 512 grid in the storm buffer
    (`kDustHeadOffset`, between the cyclones and the envelope index; cells 400 m near the ground, + 0.6% of the eye's
    altitude, to 6 km), on the tangent plane at the observer's sea-level point: per cell the wall's strength e (bits 0-15;
    nothing 1.5 km ahead of the front, full 1 km behind it, the pall behind at half, gone 26 km back; x a smooth noise of
    the distance along the front, 3.5-km knots: a row of HEADS of different sizes, not a slab), its top (bits 16-27, 2 m
    units: 0.9-2.9 km x the heads' noise, 0.4 of it over the pall) and the CLEAR AIR ahead (28-31: from 2.5 km behind the
    foot to ~12 km ahead). Each front point stamps a strip (+-1.2 of its spacing, max-combined), in 16 row bands on worker
    threads; rebuilt when sim time moves 2 s or the eye a quarter cell (the grid's offset from the eye is passed, so a
    stale grid stays in place). `cv2DustWallSigma` is the low layer's 3D margin, m = e + 1.6 lobes - g(z): g least at the
    NOSE (0.35 of the top: the head runs ahead of its foot), the lobes the cumulus shape volume at a 4-km period read at an
    anchor that MOVES WITH THE WALL (the nearest wall's motion over the ground, integrated, + a 2 m/s rise: the billows
    churn up the face); 0.016 /m at the core (visibility ~200 m: from inside, a brown-out). The march lights it as cloud
    (light march, the Sun transmittance volume: the anvil shades it), and tints it: its share of a sample rides as a
    NEGATIVE `CV2Field.soft` (a member more risks the register cliff; every `soft` reader takes max(soft, 0)), and the
    sample's light x `kCv2DustTint` (0.95, 0.70, 0.45), the sky light x its square (scattered many times in a thick wall).
    In the clear air ahead the low cloud and rain go (x (1 - smoothstep(0, 0.8, z)): OUTRIGHT where it is clear; x 0.05 left
    a thin milky veil over the whole view that every ray marched and lit, 7 ms of cloud march at the haboob Watch with the
    user's settings, perf pass 4): the line's shelf band is stamped 1-22 km ahead of its towers whatever the outflow's lead,
    and it and the weather map's rain hid the wall from every Go to. Debug view 7's red includes the dust. **The march
    without the haboob code** (perf pass 4): its presence alone, never run, cost the march 0.5-1.2 ms in every view, so the
    march (and pass B) is built twice, specialization constant 3 `kCv2DustOn` (clouds_v2.glsl under `CV2_DUST_SPEC`), and
    the host binds the dust-free pair while the grid's head holds no wall (`dustGpuOn`, weatherFillDustGrid). Other shaders
    that call cv2Field keep the code (the lightning pass's variant measured nothing). Beyond the grid (from orbit) the plume Gaussians below still draw, faded in over its outer 15%.
  - **The plume Gaussians** (the first cut, now the far field and `clouds_v2.haboob_field` false — "Haboobs as cloud",
    Weather window > Controls): wall, head and pall Gaussians, 1.5-3 km tall, in the aerosol range of the dust list
    (`aerosolFirst`, spectral extinction, no sky light given back), the Earth-fixed billow field (`isWall`). Up close they
    read as 4-20 km flat slabs with an Earth-fixed noise the wall slid through at the storm's speed.
  - **Measured** (RTX 3070 Ti, 1600x900, interleaved in one app): march 128 registers (binary 341 -> 351 KB). Medium, a
    Mongolian MCS from the ground 9 km ahead: cloud march 9.3-9.6 ms; the wall's own cost (it drawn as nothing) 0.1-0.4;
    without the clear air (the rain and shelf left in front of it) 5.2-5.4 — revealing the storm behind costs the other
    ~4 ms. The Gobi card view: 12.1 vs 5.8 haboobs off (High, the rain-only first cut: 30.5 vs 19.4). CPU: the grid
    1.3-1.9 ms a rebuild (every frame in time warp, every 2 s at 1x).
  - Harness `haboob [aloft=1]` = the Weather window's Haboob card (its search on the scout catalog, then its Go to; the old
    search on the MAIN catalog, kept for `kind=` / `k=`, evicted the renderer's bins and stood a fixed 28 km from the
    storm's centre); `fires` -> `dust_grid` {on, walls, cells, cell_m, ms, nearest_wall_km (e > 0.3), e_max}. Scripts
    `harness_runs/hb/` (untracked; `final.satcmd`). Not yet: the wall from orbit is still the Gaussians; the regional dust
    haze (`cv2FogDust`) and the walls are separate; the Sun-lit test for a Go to knows the storm's anvil, not the weather
    map's own overcast.
  **Arcs that fade (2026-10-26, issue 20261026_192211: "when they are done, they just disappear ... pretty huge and
  continuous, I'd expect just an arc front"):** `haboobFrontOf` weights each tower by its strength (smoothstep 0.03-0.4;
  a hard 0.25 cut took the wall with it), scallops a line's front (furthest ahead at each tower, 0.55 of that between
  two), leaves dusty only ~half of it (a 60 / 22-km value noise across the storm's motion, a storm-fixed coordinate) and
  lets the outflow OUTLIVE its towers: the towers of 15 / 30 / 45 min ago (`towersAt`, carried with the storm) sustain
  the current ones' strength, decaying to 0 over 45 min, and stand in alone when the storm has none left (a storm stays
  a candidate while it lives: `stormOrganisedNow`). Mixing lagged towers in as extra sources made a zigzag front (tried).
  **Lower walls, further ahead, the storm left whole (2026-10-26, issue 20261026_204749, 18.1 S 17.3 E: "hyper eroded,
  cavities carved out", "giant chunk missing out of squall line", "does it span all the way up to the cloud base?").**
  The cavities were the CLEAR AIR: it removed all low cloud below 1.35 x the tallest head (~5 km AGL with heads to
  3.4 km) from 2.5 km behind the front to 12 km ahead, and with the front only 5-19 km (cells 3-10) ahead of the towers
  that strip ran through the line's own storm cumulus (it reaches 31 km past a tower's edge): a 5-km tunnel under the
  storm (shot 5; with `clouds_v2.haboobs 0` the cloud is there; debug view 7 shows it is the low layer). Now: walls
  0.5-1.8 km a head (`m.H0` (700 + 500 k) x 0.75-1.25; the far-field Gaussians' H 0.7-1.9 km) — a real haboob is ~1-2 km,
  rarely ~3, under a dry-desert Cb base 2.5-4 km up — so the clear air is a BASE LIFT to ~3 km AGL (its edge lumps
  1200 m x the coarse lobes, was 2400), and it reaches back over the pall to 8 km behind the front (the wall's top was
  inside cloud there); the front leads a line by 8 + 22 km x the age ramp (~30 km mature, in the line's subsidence
  ahead of the shelf band) and a cell by 4 + 11 km. Harness `haboob aloft=1` stands 2 km up (2.5 was now inside the
  cloud above the walls). **The clipmap is rebuilt when the dust field changes** (`cv2CdcDustKeyUsed`: dust on / off,
  gain, form): cells baked empty under the clear air kept skipping the cloud after the march swapped to the dust-free
  specialisation, never expiring with time paused (rectangles of missing cloud, popping in as cells expired — the
  likely "lighting snaps near haboobs" of 20261026_191842, whose trail did not show a snap on or off afterwards). The
  shot-6 "eroded top layer" is the ANVIL shields (`clouds_v2.anvil 0` removes it; storm erosion, the mid and high
  layers do not), and its pop-in after a turn is the resolve converging that thin, frayed ice: Sun volume, clipmap,
  S2 light and the faint-sample skip off each leave the convergence unchanged (harness_runs/hb26, untracked).
- **The Weather window (2026-10-23, `SatelliteSimWeatherWindow.cpp`, `shaders/weather_radar.comp`; the weather-cloud
  button beside Missions on the right HUD panel (`TimeWeatherBtn`, `pixel--weather.png` from `tools/make_icons.py`), key N
  `KB_WEATHER`, window id 12, `wxChrome`; harness `ui open weather [tab=radar|storms|controls]`, `weather ...`).** Missions-
  like, for the storm objects. **Opens on Storms** (2026-10-28, issue 20261028_222628), drawn first: Storms, Radar, Cyclones,
  Controls (`wxTab` keeps its values: 0 radar, 1 storms (default), 2 controls, 3 cyclones; not persisted). **Radar**: a local precipitation radar centred on the observer (azimuthal equidistant, north
  up, radius 50 / 150 / 400 km, 256 x 256 cells), NWS reflectivity colours (rain green .. yellow .. red .. magenta, snow
  blues and mixed pinks by the rain particles' air temperature 500 m over each cell's ground), range rings, you, storm
  markers (strongest tower of each storm; the label's number is its place in the Storms list; click = its row with Go to /
  Watch), tornadoes on the ground (2026-11-08, issue 20261108_173628: a red down-pointing triangle with its point on the
  funnel, from `tornadoOf` for each storm marked on the map; waterspouts only over water; harness `weather radar` ->
  `radar.tornadoes_on_map`, `radar.tornado_marks` [{storm, lat, lon}]), the low cloud's cover faintly, and a Loop over the frames taken while it was open (one per 5 min of sim time,
  10 kept; a move or a range change starts it again). **The rain is the renderer's**: the pass binds the cloud march's
  descriptor set (set 0, so it sees exactly the weather cube, flow, drift, morphology and `stormBuf` the march does; set 1
  = its host-visible output) and calls `cv2Field` at 120 m over `cv2Ground` in every cell, like the lightning pass's rain
  map at the eye: the map's precipitation through cv2FieldLow's flowed lookup and the storms' rain cores (`gCv2RainCore`,
  set by cv2ColumnSigma inside cv2Field). Its unit is the rain's extinction / (0.0012 x "Rain" `cv2.rain.x`), so ~1 = the
  map's heavy rain, ~2 under a dominant tower's core; dBZ = 23 + 16 log10(60 rr^1.5) (Marshall-Palmer on the particles'
  rate). A sample HIGHER over the ground (the lightning pass takes one 600 m below an in-cloud eye) was tried and drew rain
  the ground never gets; at 250 m the rain floor thickening toward a low base (`kCv2RainIntoM`) saturated whole tropical
  regions at 50 dBZ. Dispatched only while the radar is shown, after `recordCloudsV2` (not on Potato: no cloud pass), at
  most 4 times a second and only when the time, the place (> a quarter cell) or the range changed; read back the next
  frame it finishes (`weatherRadarReadback`, gated on `completedFrame()`) and coloured on the CPU into an R8G8B8A8_SRGB image uploaded like
  the Kessler tracker's globe (`weatherRadarRecordUpload`; the UI's 5th external image slot of 6). Agreement, checked by
  standing at radar cells (`tools/harness/radar_agree.py`: the radar's 4 centre cells x "Rain" vs `state` ->
  `clouds_v2.rain.rate_eye`): at 10 points round a supercell from 120 m, 0 / 0, 1 / 1 (both saturated), 0.69 / 0.61, 0.67 / 0.60, 0.33 / 0.23, 0.12 / 0.16, 0.05 / 0.02; the rest is the radar's 0.8-km box and footprint-averaged shaft against the eye's 80 m). Cost (RTX 3070 Ti, 1600x900): 0.09-0.11 ms GPU a dispatch; the read back + raster 1.8-2.8 ms on the frame after one (<= 4 a second); `build_ui` +0.11 ms averaged with the radar running at 1x; closed, nothing. **Storms**: near you (1200 km, nearest first, up to 12) and the strongest worldwide
  (organised only unless "Include single cells"), from `wx::Catalog::stormsAt` (rows copied: its pointers die on the next
  call; at most twice a second): kind (an unknown `StormKind` is "Storm"; every loop goes to `towerCount`), stage from
  the strongest tower's lifecycle (forming / growing / mature / decaying), age, time left, distance / bearing, strength,
  flashes a minute ESTIMATED as the lightning pass makes them (`weatherStormState`: the towers' rate x the kind's factor
  x smoothstep(0.35, 0.75, strength) of each dominant tower, + the regions' rate x the kind's share x 1.9 measured cells
  of deep cloud a tower x smoothstep(0.2, 0.6, strength) of every tower; "Lightning rates and kinds" under Lightning;
  harness `weather state` -> each row's `flashes_towers` / `flashes_region` and `world_flashes`, the catalog's total). Go to = the harness `storms go`'s placement (1.5 km ASL, 50 km upwind of its strongest tower against the
  anvil's shear, looking at it 8 deg up); Watch = its mature moment (dominant tower grown + 30 min, before it decays) at
  1x, then Go to ("Replay" once it is past). **Controls**: storm objects, frequency, lifetime, cloud field, moat, both
  lightning rates (own rows: the settings' slider rows are tied to the settings window) + "All weather settings".
  **Storm milestones (2026-10-23):** a Storms-tab row shows a supercell's tornado (touchdown in / on the ground / ago, from
  `tornadoOf`) and when a line system's convective line reaches the observer where they stand (`weatherLinePassage`: the
  observer's distance ahead of the line less the towers' bow, through zero within the line's length; 5-min steps over its
  convective life, bisected), as text (the row's buttons Tornado / Passage are gone: see ONE BUTTON below; `weatherWatchTornado`
  and `weatherWatchPassage` remain for the harness). Harness
  `weather tornado|passage [k] [list=world]` (no k: the first listed storm with one ahead); `weather state` rows carry
  `tornado_in_min`, `tornado_min`, `passage_in_min`.
  **ONE BUTTON, Watch (2026-10-24; the user: "people want to just see the event and thats it"; "1 minute before touchdown
  type event calls ... confuse playtesters into teleporting to a place with nothing going on (yet)"; they could not tell
  Go to from Watch, nor the other actions):** every card, NEAR YOU row, radar selection, cyclone row, season row and
  milestone in the Weather window has exactly one button, Watch, which sets the clock so the event is ALREADY happening
  (never before it starts; forward to it when it is still to come), 1x, unpaused, and puts it in frame; the toast says
  what you are looking at. Tornado / waterspout (`weatherWatchTornadoOf` mode 0): the funnel on the ground now if it is,
  else 30% into its life, from the ground ~4.5 km off (40 m up, 7 deg), then moved out of the rain by the radar probe
  (`weatherTornadoFixTick`: rings 4-8.5 km). A storm (`weatherWatchStormNow`, the supercell / line cards, NEAR YOU,
  the radar's selection, harness `weather watch`): its tornado if one is on the ground now, else the storm at its mature
  moment (`tMature`, forward only), from the ground (300 m up) 35 km (lines 30 km) upwind of its strongest tower, 10 deg
  up, then the radar probe at 150 km (rings 25-46 km, `WxTornFix::rangeIdx`). Hurricane: the strongest now from orbit
  (Orbit framing). Haboob: 6 km ahead of the wall's dustiest front-lit stretch on the ground (was 9 km). Wildfire: beside
  the column. Cyclone rows: from orbit now; season rows (a click on the row shows its track): now if alive, else at its
  peak; milestones: that moment, a LANDFALL at it from just off the coast (was 2 h before; the offshore step goes toward
  where it came from). The other views stay in the harness (`weather event <kind> act=1..3`, `weather go`, `weather
  tornado|passage`, `storms ...`). Not judged: whether 35 km frames every storm well (a long squall line overflows the view).
  **Featured events (2026-10-23, `SatelliteSimWeatherFeatured.cpp`; the user: "anytime a new storm appears the window's
  extents change ... reserved spots, like the twilight one in the Missions tab; always a tornado, haboob ready to go to;
  cool events over storms near you"):** the Storms tab opens with EVENTS, one fixed-height card per kind, always in this
  order: Tornado (the next touchdown anywhere, 24 h ahead, ranked daylight 8 + over land 4 + a drier region 2 (the
  map's cover < 0.45 round it) + outside the deep tropics 1, then the earliest — the first cut stood in a downpour over
  Lake Victoria), Hurricane (the strongest cyclone now; its text names the next one peaking at Category 3+, any basin), Haboob (the next line system
  at full strength by day whose LEADING EDGE (9 points along the line, dG ahead as haboobFrontOf) is mostly over the
  biome map's dust (>= 6 at >= 0.3, mean >= 0.4), 48 h ahead — the centre's dust alone picked storms whose front ran over
  farmland, and no wall was drawn; inland (150 km from the sea: the coast's fog); ranked by its light: the Sun on the
  side it advances toward, clear of the anvil (`haboobSunOnFace`) and 18 deg up 2, the Sun 25-60 deg up 1; placed by
  `haboobStrongestPoint`: the front's dustiest, best front-lit stretch at that moment, looking at it — they stood a fixed distance from the storm's centre, 40-80 km from the wall actually drawn), Supercell and Squall line (the strongest alive now, mature and daylit preferred), Waterspout (as the tornado, at sea), Wildfire (the biggest fire burning now, by size x
  activity: 4 km beside its front across the smoke's wind and 1.5 km upwind, 150 m up, on the side with the Sun behind you by day). **Tornado views leave the rain by radar** (2026-10-24, `weatherTornadoFixTick`): ten frames after the jump (the weather cube re-baked) one radar dispatch at 50 km (`wxRadarProbe`, read into `wxProbeFrame`, not shown) scores 48 spots round the funnel (12 bearings x 4.5-12 km) by the rain there x 1.5 + along the line of sight, and moves the eye to the driest (log: `weather: tornado view moved out of the rain`); a CPU estimate from towers and shields stood in full rain (the map's rain and the envelope decks are only on the GPU). Each card is an icon, three unwrapped lines clipped at its edge and one Watch
  button (disabled when there is nothing), so nothing moves as storms come and go; NEAR YOU below is 4 STICKY slots
  of organised storms (a storm keeps its slot while it is near; air-mass cells only when nothing organised is near), the
  rows fixed-height too. **Never search ahead on the main catalog:** `stormsAt(t)` evicts every bin outside [t - 9 h,
  t + 2 h], i.e. the bins the renderer needs this frame. The forward search runs on a SECOND catalog (`wxScout`, the main
  one's Env / Settings / climatology, copied where it is configured in updateStorms; reconfigured on a new
  `stormEnvKey`), 30-min steps, ON A WORKER while the window is open (2026-10-24, `wxScanJob` / `weatherScanStep`: a job
  takes a copy of the search's state, runs steps for up to 0.4 s or until done, and the main thread takes its result;
  only that job touches the scout, so a reconfigure waits for it; on the main thread with a 2.5-ms budget a single step
  was up to ~12 ms — the scout's new bins after a jump — and the harness `weather events` waits on it,
  `weatherFeaturedFinish`); it restarts (cancelling a running job, its result dropped) when sim time goes back before
  its start, moves 12 h on, or a found event is over. A storm born after step k cannot touch down before step k's
  time, so a daylit tornado found before the step reached ends that slot's search. The fires come from `firesWorld` on a
  worker (std::async; cleanup waits for it: biomeMap is destroyed before the future). Storm icons (`tools/make_icons.py`
  `storm-*`, icon indices 23-30): tornado, hurricane, haboob, supercell, squall, waterspout, fire, cell. Harness `weather
  events` (the search run to its end), `weather event <tornado|hurricane|haboob|supercell|line|waterspout|wildfire>
  [act=0-3]`, `weather state` -> `events`, `near_slots`.
  **Named storms (2026-10-23, `SatelliteSimWeatherCyclones.cpp`; the Cyclones tab, `wxTab` 3, drawn third):** the
  tropical cyclones as copies of `wx::Cyclone` (`wxCycActive` from `stormCyclonesNow`, `wxCycSeason` = one basin's
  systems from `cycloneSeason` for last / this / next year within ~200 days of now, `wxCycNext` = the next genesis per
  basin; copies because the catalog's seasons can be rebuilt under a pointer; refreshed every 2 s, after an hour's jump or
  a new `stormEnvKey`, only while the window is open). A TRACK MAP: an equirect land / sea raster (512 x 256, the UI's
  6th external image; `kMaxExternalImages` is 8 now), the selected storm's track box (2:1, >= 40 deg) or the world,
  re-rastered only when the box changes (~2-3 ms), with every active track and the selected one as overlay dots in the
  NHC Saffir-Simpson colours (bright so far, faint ahead: the whole track is known) and the centres as rings (click
  selects). The radar draws the active tracks in range the same way and each centre with its name (the eyewall towers
  are no storm markers); the eyewall ring, bands and eye come out of cv2Field on their own. Rows: category in the basin's
  term (`cycloneCategoryName`), vmax (m/s, kt), pressure (the catalog's Atkinson-Holliday), motion, formed when, over
  land, distance; Watch (from orbit: over the eye at 1.6 x its outer radius, 0.7-2.5 Mm, looking down). `weatherGoToCyclone`
  keeps the other framings for the harness / featured acts (0 near: 60 km behind its motion at 1.5 km, as `storms go
  cyclone=`; 2 Eye: 2.5 km up at the centre; 3 Landfall: its next (else first) landfall, standing just OFF the coast there
  — stepped out until open sea, 20 m up — looking at it).
  MILESTONES (`weatherCycloneMilestones`, from the hourly vmax / overLand): genesis, named (17.5 m/s), hurricane / typhoon
  / cyclone strength (33), rapid intensification's onset (+15.4 m/s in 24 h), Category 3 (50), peak, every landfall
  (`overLand` 0 -> 1), dissipation; each milestone's Watch jumps the clock there at 1x with the camera over the storm from orbit (a
  landfall: AT it, from just off the coast looking at it). Squall lines / MCSs are listed in the Storms tab with
  their kind names; their stage is the regenerating envelope's (`sysOn` / `sysOff`), each slot's strength from
  `towerCycleAt`. Cost: closed nothing; open on the Cyclones tab `build_ui` +0.17 ms (layout of the rows), the map raster
  only on a box change.

## Storm volumes (`clouds_v2.storm_model` 1, 2026-12-29; `cv2_stormvol.glsl`, `SatelliteSimStormVol.cpp`, `tools/storm_bake`)

A storm's shape is a RECORDING: a simulated (or computed) storm baked to key frames of a signed margin (metres to the cloud's
surface, positive inside) and the motion between them. `storm_model` 0 draws the towers' and shields' own formula shapes
("Storm OBJECTS" above; clouds.md "Storms through the cumulus field"). Without a library file, on a phone and under Lite the
old model draws whatever the setting says (`stormSpecWanted` / `stormModelNow`). The browser has the recordings without their finest level
(web/README.md, "Recorded storms").

- **Library**: `assets/storms/storms.slib` (gitignored, generated; in git as `data/storms/storms.slib.part*`, joined at configure time by `cmake/JoinStorms.cmake` where the whole one is missing; after a new bake that is to ship run `python tools/storm_bake/split.py`; `SATLIGHTSIM_STORM_LIBRARY` overrides the path).
  `bake.py bake <storm dir> --out x.stm` (exchange format in the folder's storm.json + qc / qi / qr / u / v / w `.f16`), then
  `bake.py pack a.stm b.stm --out assets/storms/storms.slib`; `info` prints sizes, `check` the error between keys, `synth` a test storm.
  A frame: margin 192 x 192 x 96 R8 (curve m / (|m| + 600), -1000..+1000 m), motion 48 x 48 x 52 RGBA8 (+-32 m/s: 24 slices of the
  SHAPE's motion, 24 of the AIR's with a = how thin and icy, 4 of top and base maps), each at three levels; delta + zlib (`deflate`: runs alone are
  12 % shorter than the usual search; `pack --far 4` also rounds the codes beyond 360 m from the surface, 8 % more). Each frame has
  its own box, so a young tower has 40-m voxels and an old anvil 130-170 m. shear250 (one ordinary cell, 119 min): 97 keys, 43 MB,
  7 min to bake; multi250 (153 min): 128 keys, 67 MB, 12 min. `pack` also writes each frame's trunk (`low`: middle and radius of the cloud
  up to 2 km over the base) and the vigour that follows from it; the file's `rlow` holds the low anvil too (up to 65 km) and is only a bound.
- **What the baker leaves out**: detached low bits and the skin of cloud a cold pool draws along the condensation level (`kept`: what an
  updraft feeds stays, as a young storm's small towers do); the app's cumulus field stands there. That choice is made piece by piece and
  flips when two pieces touch, so `kept_share` carries it over minutes (error between keys 30 s either side in the lowest 1.5 km: 284 m
  before, 31 m after). `close_low` closes the gaps between a coarse simulation's separate legs near the base (`--close`, 2.5 km, none
  6.5 km up, and not at all until the storm is 5 km deep: young turrets on one base are separate clouds). It grows and shrinks on a level
  widened past the box: without that the shrinking has nothing to start from there, and a slab stands to the box's side (a straight cut).
  What the growing does not reach keeps its own distance: read off the shrinking it is `-r`, and `r` runs out with height, so clear air all
  over the box read as "300 m from the cloud". The billows cut +-300 m, and a young storm stood in a flat-topped box of glass (ordinary
  storm, minute 20: 27 % of the box; 1 to 7 % until minute 60). `clear_air` holds every margin outside to the true distance, one voxel
  of grace; `pack` applies it to files baked before. The flow between two keys had been fitted to the same margins, which jumped 700 m
  where the closing began, so it tore the small towers for 2 to 6 keys (two keys 400-690 m apart half way, 17-29 m fitted again):
  `bake.py refit <a.stm> --out <b.stm>` fits those intervals again from the repaired margins, in 3 minutes where a bake takes 20.
- **Endings and walls**: `--end TRUNK VEIL` ends a recording that stops early (minutes: the trunk dissolves from below, the anvil thins);
  `--rim M` thins an anvil that ran into the simulation's walls; `--fine DIR` takes the surface from a finer run of the same storm.
  `bake.py sides` finds straight sides: cloud in the outermost cells of a key's box, or a flat wall square to it (1 km high, 3 km and 8
  voxels wide, within 40 m of a plane), and lifted air (more than 900 m from the surface, less than 500 m by its margin). `bake` ends with
  it, `pack` starts and ends with it; exit 1. `bake.py check <storm folder> <file> [--name] [--until MIN]` asks the simulation itself, every
  key: air 1200 m and more from any cloud of the source that is inside the cloud here, or within 300 m of it (over 0.2 % of the box: exit
  1). It finds the storm's place in the source by its outline, so it needs nothing from the bake.
- **Key spacing**: 60 s until 5 min after the last updraft over 5 m/s, then 180 s; `--dt-grow 90` for the big groups and the second ordinary storm, for the file's size (cell250_dense, rms at the surface between keys: 30 s
  17 m, 60 s 48 m, 90 s 66 m, 120 s 104 m). The shape is moved by a motion FITTED to the two margins, never by the air's: a turret's cap
  climbs at half its air's speed. `CV2_VOL_STILL` (a define) blends the two margins in place, one read a cell cheaper.
- **Atlas**: 960 x 960 x 192 R8 + 240 x 240 x 104 RGBA8, about 200 MB, 50 cells: every frame's quarter level always resident (64 a cell), 16
  cells for half levels, the rest full. A worker thread reads and unpacks; at most 12 MB and 1.5 ms are copied a frame. A cell's level
  follows the pixels a voxel covers. The SHAPE is a function of the sim time alone; the LEVEL depends on what has arrived. While an export
  accumulates (`cv2HqHistWeight` > 0) `stormVolWait` blocks until all wanted volumes are there, and the frame's own copy is
  skipped, because both use the same staging buffer.
- **Cells** (`wx::Catalog::cellsAt`, `cycloneCellsAt`): a storm is one cell or several of different age, chosen by its seed
  (recording, mirror, stretch, age, turned to the shear); the lines and complexes are chains of cells. They fill the tower
  list, so the lightning, the weather bake and the orbit skip follow. `Storm::cellTail` lengthens a storm for its last cells; the
  calibration of the storm count does not see it.
  In lines every third main cell plays the multicell recording.
  A cell replays: when one is over, the next grows upwind of it, until the catalog storm's own life is nearly over (at "storm life" 5 a
  storm lasts hours; one recording is two). A multicell storm plays the multicell recording whole. So does a
  supercell: the library holds no recording of class `supercell` (the two there were, super250 and superwide250, start as smooth arms leaning
  45 degrees in the shear and end as one bare body; 250 m cells and shear from the ground up). One packed again is played at once. Lines use the ordinary recording.
- **Shader**: `cv2StormGeom` -> `cv2VolWalk` gives the strongest cell's margin, two-sided (`p - v s` in key A, `p + v (1 - s)` in key
  B), cells joined by a 900-m smooth union. `cv2FieldLow` joins it with the cumulus margin before lobes, erosion and light, so there is
  one surface and one light. The march gets model 2 by specialization constant 4.
- **Billows** (`cv2VolSkinAt`): the recording holds what is over ~500 m; under it, lobes of 1000 / 500 / 250 m move the margin (so along the
  surface's normal) by 150-300 m, more on rising air and the upwind flank, few on thin ice. The noise rides the AIR's motion in two
  copies of 120 s each, half a life apart and faded out where they restart: over 240 s the shear of a rising flank drew it into strands. Old ice
  has fibres instead, a fan from upwind of the trunk: a faint relief that only stands out, so it never cuts through a thin sheet.
  Thin ice keeps two thirds of its lobes on the rim and underside of the anvil and 15 % on its top: with 15 % everywhere the rim was porcelain.
  The FORMULA shield (lines, cyclones) has fibres that cut: only at its outline (`sg.cap` 0.5 .. 0.95) do they nearly open it
  (`cv2AnvilFibre`'s `open`); over the plate, from below, they were dark slits.
- **Old ice as a sheet** (`clouds_v2.storm_ice` 1, 2026-12-29; issue_20261106_171931: "smooth lobes"). The softness marks thin ice in air at
  rest, and outflow a few minutes old is that already: the arms of a 38-minute storm lost their billows and had nothing in their place.
  `bake.py age <storm folder> --out <dir>` carries "minutes since this air last rose faster than 4 m/s" along the simulation's wind (an hour a
  storm, no need to repeat it); `bake.py ice <storm folder> <a.stm> --age <dir> --out <b.stm>` multiplies the mark by smoothstep(5, 20 min) of
  that age, + 1 min per km from the nearest updraught (seconds; then `pack`). Same bytes. In the shader (`CV2_STORM_ICE`: bit 16 of
  specialization constant 4, `stormU.x` 3 in the other shaders) the mark thins the column from below by up to 45 % of its depth (`cut`), its
  density toward the underside and where the column is thin (`fade`), and tears the rim by its fibres (`rim`): the recordings' anvils are wedges
  several km thick, real ones 0.5-1.5 km far out. The billows stand taller and lower over ~5 km and their creases are shallow: the light steps
  read no billows, so a deep hollow filled with shadow, a grey dent. The fine fibres are as fine up and down (~1.1 km a tile) as sideways: drawn
  tall, they hung as pleats on a deep anvil's lee side. The sheet stands on the column's base, so with the setting on the skin reads the next
  key's OWN map and its age, crude light steps too: the file's guess of the next key's base on this key's box is off by 20-30 m at the median and
  up to 800 m, and the underside jumped at every key (0.14 % of the pixels over 12 levels in one frame; 0.05 % now, 0.06 % with the setting off).
  The look of before needs both the setting at 0 and a library packed without `ice`: at 0 alone the arms keep the file's younger mark.
- **Fewer reads**: the walk reads the nearer key first and the other one only within 950 m of the surface; the light pass's steps past its
  second read no billows (`CV2_VOL_CRUDE`).
- **Bins** (`updateStorms`, `stormCellArea`, `KeepCell`): a cell is listed only in the bins that its cloud's box, its trunk with the cumulus
  round it, or its rain touches. Its anvil stands downwind of its axis, so the disc round the axis held up to four times that area.
  From orbit over lines of storms 1709 entries for 2557; march -0.1 to -0.2 ms, the same picture (`storm_index_tight` 0 / 1 in one app).
- **Flash rate** (`wx::Tower::flash`, `CV2Cell.n.w`): "Lightning rate: Cb towers" and the kinds' factors are per catalog TOWER. A line has three
  times as many recorded cells as towers and a cluster one, so a storm's cells share what its towers would make at that moment
  (Sum smoothstep(0.35, 0.75, strength) over the towers / over the cells, at most 4). Without it a line or MCS flashed 5 to 10 times as often as with
  `storm_model` 0 (320 a minute for 28), all storms in reach 994 a minute for 327; now 416-422 for 336. Flashes are not free: with one lit
  the glow pass (inside `satellite_star_draw`) takes 0.3-0.8 ms, and at the many flashes of the old rate the walk took 0.8 ms more.
- **What the cells cost from orbit** (report 20261109_184851 shot 5, limiter off, so that both models keep the GPU busy): cloud march +1.0 ms, wall
  frame 14.9 -> 16.7. It goes with the number of cells over a place (with at most three a bin: -1.5 ms, but other shapes), not with
  texture reads: half-size levels, no motion between keys, one key instead of two, no billows, and earlier rejection each gave
  under 0.1 ms there. A compact table for the first test (one vector a cell) was SLOWER by 0.4-0.8 ms. The same holds for the light pass at a near flank (2.5 ms for 0.6).
- **Measure it with the limiter off** (`display.fps_cap_mode` 0): under V-Sync the old storms finish inside a refresh and the new ones do not, so
  frames overlap and `orbit_compute`, `scene_depth` and the total read 0.1-0.4 ms (the total about 0.3) too high for work that is the same.
- **Paused time**: which storms are drawn from recordings depends on where the eye is (`CellRules::farM`), so `updateStorms` makes the list
  again when the eye has moved 50 km with the time standing still. The clipmap holds the storms as they were when it was baked: a
  storm that comes into sight grown, or whose volume arrives in finer voxels at the same moment, sets `stormVolMoved_`, and the clipmap is
  off until 24 frames after the last such change, then starts a new epoch (`fillCloudsV2Params`).
- **Hurricanes** (`cv2HighSigma`): the shield swells by up to 500 m over each tower under it (`gCv2VolLift`), and is not cut away round a
  tower as a cirrus sheet is. A cyclone's cells carry a negative `CV2Cell.a.w` (the shader reads its size, the sign says "tropical",
  `gCv2VolCap`); their height is measured from the recording's highest top, not its tropopause (a recording that never overshot ended
  under the shield), and stands 8 to 16 % over the local tropopause (`cycloneCellsAt`), 0.3-1.5 km out of the shield.
  A recorded cell under the shield is its trunk and a domed cap (`kCv2VolCapR`, `kCv2VolCapM` in `cv2VolWalk`): its own anvil is wider than the
  recording's box and stood round the eye as plates with straight edges. The shield is whole over a tower from half its share on.
- **Hurricanes from orbit** (`cloud_v2_far.comp`, `CV2_FAR_SHEET`): the far layer samples the cirrus band (12-13 km) and did not read the
  cyclones, so with either storm model a hurricane from 400 km up was its low cells alone: white grain, a hard edge, a ragged eye. It now
  asks `cv2HighSigma` where the sheet stands and samples there, clears the low cells in the eye, lights the sheet as deep cloud (as thin
  ice it was a grey-blue lid) with the convection under it as one body, and draws the OUTFLOW past the rim: streaks that trail openly, to
  2 CDO radii (`cv2CdoShare`, the far layer alone). `gCv2FlowNear` skips all of it where no cyclone reaches. +1.2 ms with a hurricane in
  view, +0.5 ms elsewhere in orbit.
- **The hand-over at 200-400 km** (`CV2_FAR_KEEP`): the march thins ordinary cloud by the far layer's share. A hurricane (its sheet, the
  mass under it, `gCv2HurrMass`, and its towers) it draws whole or not at all, ray by ray: 20 optical depths thinned by 0.95 are still
  opaque, and stood in the sheet's shadow as a dark hole round the eye at 300-390 km.
- **The base** (`cv2VolSpan`): a storm stands on the condensation level of the country it is in, `cv2BaseShift`'s for a convective cloud,
  once for the whole storm (sea and day on the CPU, `CV2Cell.l.w`; how dry the country is from the map at the storm's axis, `z.z`):
  sample by sample it would step at a coast, and on the cumulonimbus type's fixed base the cumulus field's own cut it flat 1.7 km up.
  The cumulus round it (`stormProx` squared: out to a trunk radius + the smaller of the cumulus reach and 2.5 radii) take that base, cover
  toward 0.45 and up to 0.3 of the type's depth more. With 0.7 and 0.5 they closed into one smooth hill round the storm.
- **Rain** (`cv2LowA`): the core is the recording's own (place, radius, strength; it trails behind on its way down), handed over as a
  broad profile that the streaks cut; it thins toward the ground and has no outline of its own. A shaft that is uniform inside and
  soft over a fraction of its radius is optically thick, so it drew as a white box. Its diffuse light is half a cloud's (`msBright` 0.3).
- **Sliders**: tower radius, cumulus reach and cumulus top are capped to 6, 12 and 4.5 km here (the cumulus' reach also to three trunk radii); anvil sliders only shape the plates of
  lines and cyclones. Harness: `state` -> storms.`volumes` (model, frames, wanted, missing, slots in use).

## Congestus storms (`clouds_v2.storm_model` 2, 2026-12-30; `cloud_v2_stormmap.comp`, `cv2_stormmap.glsl`, `SatelliteSimStormMap.cpp`)

Every storm (single cells, lines, complexes, the cloud map's own cumulonimbus, the cells under a hurricane's shield) is ONE surface of
growing cumulus towers, made by a formula. The recordings (`storm_model` 1) stay available; Settings > Weather > Storm objects > "Storm type" chooses (Recorded 1, Mixed 3, Towers 2, Simple 0). Why: recorded storms overlap in a line, are
read once for each storm at every sample (45 ms at issue 195724, 84 ms at 195144), repeat, and light oddly where two meet.

- **The storm map**: six nested levels round the eye, 512 x 512 columns x 64 heights of 240 m each, 150 m a voxel in the finest (half width
  38 km) and doubling (1229 km). R8 margin on the recordings' curve m / (|m| + 600), height counted from the storm's base; RGBA16 per
  column: top, base, rain core, nearness of a large tower's foot. 115 MB, made when model 2 or 3 is first asked for. It has bindings of its own, 37 and 38 (13 and 14 in the beams' march), beside the recordings' 35 and 36
  (`stormVolInfo(0..3)`, `writeStormVolDescriptors`). Level placement: the last six records, `cv2Cells[kCgLevelAt..]` (.o centre and half width, .e axis
  and slot); every tower's record keeps `n.x` = its cloud (below), `r` + `n.y` = where its rain falls, how hard and its radius, and `n.w` = its flash rate's factor for the lightning pass.
- **The march reads it once per sample** (`cv2CongWalk`, called by `cv2StormGeom`; two reads, four where two levels blend): no loop over
  storms. Specialization constant 4: 3 (`CV2_STORM_C`; `CV2_STORM_V` holds too), the uniform `stormU.x`: 4. The margin goes through
  `cv2FieldLow` like a recorded storm's, but the lobes, the erosion and the detail are the cumulus' own. Three things made the towers'
  sides smooth walls, each checked in the app: (1) the stored top was the surface's, so beside a tower the read was skipped and every bulge
  ended at the columns' edge, a straight wall with pleats: the top is stored where the lobes' reach (`kCgReach`, 1200 m) ends; (2) "Cumulus
  core" keeps a cumulus' lobes from cutting deep, which bared the smooth surface under them: off for these storms; (3) only the 0.2-0.8 km
  lobes were read: the 1.3-5 km ones are added (`bigL` 0.7: one more fetch). The folds of the
  shaded flank follow `storm_flank_folds` (user: 0) as in model 1. Forced on, they let twice the light in through the face the eye looks at
  (`CV2_FACE_SKY` 1.5 for 0.75), which an underside seen at a slant takes as well: pale bases. They also take the shade stage from 128 to 240
  registers with this map (2026-12-30: folds 0 and 1 in one app), probably what a view with no storm paid for: +0.63 ms GPU with the folds forced
  on, +0.05 ms (3 pairs: 0.13, 0.13, -0.11) without. Report 195724 from 2 km beside its place, 2560x1369: 50.4 -> 22.8 ms GPU, the cloud
  pass 41.0 -> 15.1. **Open:** by day the underside of a tower is pale (displayed luminance ~160; the recorded storms 94-122; at sunset it
  is dark, 15), whatever the folds; and in rain a soft-edged wedge stands that is gone with `ground_overcast 0` (`cv2VtUpCell`). Both are the light through
  cloud over the sample's own top (`sDn`): a map cell half under a tower was read as thin cloud, which passes the most diffuse sunlight. For
  this map's samples and its rain it goes by share of cover (`kCgDeckT`): the wedge is gone, a base falls from ~162 to ~120, but is still lit
  blue by the sky light from the ground side (30 % of it reached any base, `ambLow`). That share now goes by how open the sky is round the
  sample: mean diffuse light of the overcast map (`cv2VtAt4`) at four points 2.2 km out, `kCgGap`; 0.3 in the open, `kCgLow` (0.04) under a wide
  storm, its colour greyer; a little Sun through the tower (`kCgSunK`) lets thin parts be lighter. Only near the base (`kCgWall`, 400-1100 m)
  and with the Sun over ~6 degrees, so flanks and sunset keep their light. Overhead 103 -> 81, rain at 191228/1 131 -> 97 (model 1: 106).
  The base folds are 260 m for 70 (`baseAmp`, the wet cumulus base has 450), their ceilings darker than their rims (`kCgFold`). Cost, with a
  thinner rain that was dropped: -0.6 / -0.8 ms near storms, -0.1 without one; 128 registers. Tried and dropped: more Sun through the tower
  (/ (1 + 0.11 tau)): pale, ~150; relief 160 m: hardly seen; rain thin between its strongest parts and dense in them: a darker curtain at
  191228/1, but holes in it with a hard edge, and the veil with the rainbow of 195724 was gone. **Still open:** the base stays bluer than
  grey (blue minus red ~36 near, ~48 with the air before it, model 1 the same ~48), smooth over kilometres; folds against a sunlit part show angular outlines (shaft16).
- **The storms are model 1's** (`stormCellsOn`): the same cells at the same places with the same updraft strength
  (`Catalog::cellsAt`, the recordings' timetable), so rain, lightning and forecast do not change with the model; no cell depends on
  the eye (model 1 thins a line's in-between cells out from 700 km). The catalog's own towers (model 0) do not serve: at issue
  195724 the nearest had strength 0.26 at 39 km, which builds no large tower at all; the cells make about 50 within 60 km.
  A cell's `body` is its cloud: it grows with the recording's and sinks over the recording's last half, long after the
  updraft has stopped (19 of the 24 nearest cells there had none left). Cloud follows `body`, rain and flashes the updraft.
- **Flashes** (`cloud_v2_lightning.comp` `cv2FlashTower`): the cells say how often, as in model 1; the map says where. A flash takes the nearest
  tower (margin over 0 at 0.42 of the cumulonimbus' height, ~6 km) within 9 km of its cell, 5 km for a storm region's, 20 places on a
  spiral; none there, no flash. Tested at one drawn place, as for the recordings, 2 to 3 of 10 of the cells' flashes fell into the lanes between
  the towers, and 3 of 4 of the regions': no anvil stands here, and few columns reach the 0.55 of the height asked there (that test is
  model 1's alone now). Measured before (2026-12-30): 0.61 flashes a second for 1.21 at 191228/1, 0.55 for 1.74 at 195724/1.
  `tools/storm_bench/congestus/flashes.py` counts both models from the same cells without the app: model 2 over model 1 0.50-0.53 before, 0.93-1.13
  now (three places, four boxes of 60 km each; `kCgFlashK` 0.9 as model 1 too loses flashes that find no cloud). The heavy rain's flashes are not touched.
  Measured in the app after it (`lightning stats` at 10x, 327-565 flashes a run, the same sim time for both): model 2 over model 1 0.58 at
  195724/1 and 0.72 at 191228/1. Within 10 km of a storm cell 0.86 and 1.15; the rest is model 1's flashes 10 to 60 km out, in the ice shields
  the congestus storms do not have. Do not raise `kCgFlashK` for it: that puts the shields' flashes into the towers.
- **Rain falls where model 1's falls**: `stormCellRain` gives the recording's rain core (place, radius, strength) for both models; the map's
  column takes the strongest core over it. Taken from the lattice's own trunks, rain fell up to kilometres from where the forecast had
  it. (The map's own storm regions have no cell: they rain with their strength.) No rain falls from a column without cloud.
- **Low cloud between the towers only where a cell rains** (0.06 of the span, ragged, gone at the edge of the rain), and the two small
  sizes of tower stand in groups (`cgGroup`) with clear lanes between. A layer under the whole storm covered 91-97 % of a line at 1 km,
  the small towers another ~35 % each: from below one even ceiling. `tools/storm_bench/congestus/cover.cpp` bakes the map on the CPU for the cells that
  `cells.cpp` lists (the app's own list 24 of 24; tops correlate 0.9999 with `storms map`). Share of cloud within 9 km of a live
  cell at 1 / 2 / 4 / 8 km, issue 195724: 97 / 77 / 32 / 13 % before, 61 / 49 / 31 / 13 % now, recorded storms 7 / 8 / 29 / 61 % (their anvils).
- **The cumulus round a storm** (`stormProx`, up to 45 % cover and 0.3 of the span tall) rise only within 1.2 km of a large tower's foot (the
  column's fourth number), as they do round a recorded trunk; by the strength they filled every gap.
- **Undersides**: the base has the natural cumulus base's waves (~100 m), and the lobes carve almost nothing in the lowest few hundred
  metres (`aBase` 0.04, `aRamp` 1000 m). The low mass is thinner than the ~900 m a lobe can carve: carved to its base, the seams
  between the lumps let the sky through, bright veins on a pale blue underside.
- **No carving deeper than ~700 m** (cv2FieldLow, the line before "Cumulus core"): a neck between two towers' lumps was cut through, a hole in the tower. That floor carries the
  cumulus lobes (0.45 of them): smooth, it bared a piece of the envelope wherever a cut reached it, a white lens or a smooth dome beside a tower.
- **Heights and widths** (`cgLattice`, large towers; issue_20261230_140141). Height is 0.62-1 of the span; a tower thinner than height / 3.8
  (`kCgWide`) grows wider by 3/4 of the difference, and none is taller than about 4.8 radii (`kCgAspect`, soft). The small and middle ones keep
  their size: the user wants them so. A crown with its bulges comes in softly under `kCgCrown` 13.2 km over the base, or 300 m under the span,
  times 0.86-1 for each tower: the map ends 14.9 km up, and a head that reached the end was cut to a flat coin. One hard limit put every tall
  tower of a storm at one height. The foot is 1.2 radii wide, the head 0.42, the shoulders 0.45-0.8.
- **No tower goes out in one frame.** Two things end a tower: its own clock, and the storm's strength `a` over the size's threshold. Dropped at
  `a` = 0.02 it still had 0.6 of its width: towers of up to 5.4 km came or went in one step (offline, one hour in 10 s steps). A large tower
  fades with sqrt(a / 3) (the strength over the threshold, linear) between 0 and 0.12, so it stands in full from `a` = 0.05 and is gone at 0; the
  smaller sizes between 0.08 and 0.19. The largest change is 480 m in 10 s, a tower sinking at its own end. A fade from 0.16 down shrank the lone
  towers of weak storms to 10-40 %. Every radius also loses up to 700 m (`gone`), so the last of it is thinner than nothing.
- **High cloud round old storms** (`cv2OutflowAt`, cv2_storms.glsl): the shield capsules of storms that are not drawn as recordings go to the
  shaders behind the real shields with `a.w` = -1 - strength; the walks over the shields stop there. Where they lie wisps come on top of the
  map's own cirrus: bundles of fibres (the bundle noise over 0.45-0.58), between them the layer is the map's own to the last term. A thin veil
  (0.0003 a metre) turned into fibres (0.002) over the whole outflow made a pale sheet over the sea. The clusters are asked last: only inside the
  layer's own 500-1600 m and where the regime's noise lets a wisp stand; the capsules are sent strongest first and the walk stops once full. Cost over a cluster of 100-130
  towers (report 140141 shot 8, 2560x1369, 3 pairs against the old towers): GPU total +0.47 ms, march +0.70; asked for every sample +0.96, +1.05.
  The towers' own shape costs nothing measurable. Nothing in a hurricane, whose ice is its own.
- **The crown is not lit as a base**: `wallK` (cloud_v2_march.comp) measures the height over the base from the sample's share of the column, which
  fails in the column's top 5 %; there the share itself decides. Without it a dark line ran round the tallest towers at ~14 km.
- **Lumps**: 1.3-5 km (`bigL`) + 1-2.5 km (`CV2_CG_LUMP`), the cumulus' small lobes at weight only on the crowns and edges of those
  (`CV2_CG_FINE`) and near the top of their column (`f.hf`), so not down a steep wall; everywhere at one weight they covered a sunlit flank in even crumbs.
- **Strength** (`cgStrength`): a sum of soft hills, one for each cell of the storm index, saturated; + the map's cumulonimbus under a full
  cover ("Storms from the cloud map"). A sum has no strongest storm to pick, so nothing jumps or creases. It packs and raises the towers.
- **Towers** (`cgLattice`): three sizes on a jittered lattice in SPACE (cells of 7.6, 4.6, 2.6 km; the points within half a cell of the sphere
  count), so there is no map projection, seam or row. A large tower's trunk is thinner than the pile of its turrets: they make the outline. Each point holds one tower after another on its own clock (about 50, 28 and 17 min).
  Large ones carry eight shoulders that step down outward and 24 turrets that swell and sink on clocks of their own; the smaller sizes
  are kept broader than tall (a lone small tower read as a pillar on the base). What starts or ends does so inside the low mass, from
  nothing: no height moves by more than 8 m in 0.2 s (offline copy of the lattice).
- **Clocks**: every period is a whole share of a day, phase = day x K + s x K / 86400: exact in 32-bit floats at any date.
- **One surface**: a soft maximum as log2 of a sum of exp2 (190 m; at 130 a gap between a trunk and its turrets went through). The order of a sum does not matter; with the polynomial maximum the
  picture depended on which thread wrote its tower first.
- **Making it**: one level at a time into the spare slot, 8 rows of 64 tiles a frame (`storm_map_rows`), then swapped in; all six in one frame
  after a step of more than 20 s, a change of settings, a jump of the eye, and once more 14 frames later (the weather cube follows a jump a
  face at a time). Still when paused. Its cost by itself: `storm_map_rows` 0 against 8.
- **The storm index lists up to 63 cells a bin here** (6 bits in the table, 31 for the recordings, whose every cell is read per sample). A
  bin is ~39 km. With 31, 1153 entries were dropped at issue 194728: a bin's weakest cells are left out in that bin alone, so the strength
  steps at the bin's straight border and the towers beyond it are lower or missing.
- **Under a hurricane's ice sheet** (2026-12-30, issue_20261230_143204): the sheet does not swell over the map's towers (`gCv2VolLift` is the
  recordings' alone). `prox` here is 1 over a whole tower foot and 0 about 1.2 km from it, so each tower raised a flat round disk of up to 500 m,
  and a Sun at 1.2 degrees drew its rim white and its shadow 24 km long. The towers' greatest height is lower there by up to 1.3 km
  (`cgLidDrop`: full to 1.1 CDO radii, gone at 1.5; none without "Storm mass"), so that lobes and tops stay under the sheet, whose underside is ~330 m under
  the tropopause.
- **A hurricane's towers at a low Sun** (2026-12-31, issue_20261230_143204; cloud_v2_march.comp, before `cv2StormPack`): their share of the storm's own
  sunlight (`cv2StormDiffuse`) goes by `gCv2HurrMass`, wholly below a Sun of 6 deg, not at all from 20 deg. That light knows ~25 km toward the Sun, and at 1.2 deg the sheet
  is 200 km of cloud beyond that: through thin places of the sheet every tower's top shone as a golden scrap (types 2 and 3) or a white disc (type 1).
  Clipping the towers at 11 or 13 km does not help: the tops seen are lower. The Sun volume's depth does not either (it ends at tau 7). What is left are small, faint
  golden ripples of the sheet itself, there without any tower. The Sun's height is the eye's: taken at the sample the walk went from 128 to 210 registers.
- **No anvils**: shields are kept for hurricanes only. Base: `cv2BaseShift`'s rules for the cumulonimbus type, per column.
- `storms map level=0..5` (harness): the level's tops on 128 x 128 squares and the cells it was made from; `state` ->
  weather.volumes.map.levels: voxels with cloud, highest top, strongest input, the most shapes one tile asked for (440 fit).
- Settings: `storm_turret_pace`, `storm_turret_size`, `storm_map_regions` (slider ids 662-664). `state` -> storms.volumes.`map`.

## Mixed storms (`clouds_v2.storm_model` 3, 2026-12-30; `Weather.cpp` `standsAlone`, `clouds_v2_layers.glsl` `cv2StormGeom`)

A storm that stands alone is one recording with its ice shield (model 1's picture); lines, complexes, the cloud map's storm regions and the cells
under a hurricane are congestus towers (model 2's). At most one recording is read at any sample.

- **The kind is the catalog's, for life** (`Catalog::standsAlone`, `Tower::lone`): recordable, and no older recordable storm, older line or
  cyclone whose cloud would meet its own at any time of the life they share. The older storm wins, so no storm's kind changes when another is
  born. Nothing of the eye, the distance, the time scale or loading enters. `Settings::loneLookS` lets the catalog look far enough back.
  Of 135-240 single storms standing at a time 65-78 % are recordings; the weak ones and those beside an older storm are towers.
- **One recording per storm**: a cluster's follow-up cells, and an air-mass storm's further towers, stay congestus towers until the running
  recording has ended (`kLoneSlow` 1.08 bounds how much slower than its nominal pace a recording may run). A recorded cell's direction is turned by the storm's seed, up to 45 degrees
  (`loneTurn`; `standsAlone` tests the turned cloud): three recordings serve 100-160 storms, and one wind turns all of a region alike.
- **Shader** (`CV2_STORM_X`, specialization 4 = 4; `stormU.x` 5, 6 with the recorded ice): `cv2VolWalk` over the recorded cells, which come first in
  the tower list (`cv2StormHead.w` = how many), then `cv2CongWalk`; a smooth union (`cv2VolSMax`, 900 m) where they meet. `gCv2CgK` = 1 in the
  towers, 0 in the recording, a blend over 800 m of margin between: `CV2_CG_SEL(towers', recording's)` picks each constant of the detail and the light.
  The sample's seven storm bits carry 4 bits of storm share and 3 of `gCv2CgK`. The map's compute pass leaves out the recorded cells and
  builds no tower of the cloud map inside a recorded storm's box.
- **A weak single storm is a moderate tower**: an air-mass cell's cloud (`body`) counts 0.8 beside the recorded ones.
- **The first switch to model 3** compiles its cloud pipelines: up to ~130 s on a machine that builds something at the same time; later switches 1-2 s.
- **Memory**: the recordings' atlas is made at start in every model, the map adds 115 MB, so the mix costs what model 2 does. With less than 180 MB of
  the card's budget left, or if the map cannot be made, model 1 draws; without the recordings model 2 does.
- glslang turns `!CV2_STORM_X` and `||` between these macros into spec-constant operations that spirv-opt rejects ("has not been defined"): compare the number.
- `storms lone [km=2000]` (harness): the recorded storms near the eye with recording, age, mirror and turn, and the pairs that look alike.

## Lightning, thunder and weather evolution (from "Subsystem: Clouds v2")

- **Lightning + thunder (rebuilt 2026-10-05; `cloud_v2_lightning.comp`, `SatelliteSimLightning.cpp`,
  `lightning.vert/.frag`, `include/lightning_draw.glsl`):** WHICH flashes happen is the GPU's: one workgroup walks two
  lattices around the observer out to the cloud tops' horizon — the Cb TOWERS (dominant, anvil-reaching: "Lightning
  (flashes/min/tower)" `lightning_rate`) and STORM REGIONS round the storm objects ("Lightning rate: storms (/min per
  20 km)" `lightning_storm_rate_per_area` 1.0, slot 267, `cv2.lightning2.x`; how often and what kind: "Lightning rates
  and kinds" below) —
  so whole storms flash, not only their towers. The regions are a FIXED 64 x 64 equal-angle lattice on all six cube
  faces (~156 km, the same at any eye altitude: the first cut's cells grew with altitude, so descending with time
  paused reshuffled every flash); each draws candidates at the full rate at random points and keeps each with the
  storm's activity there (thinning: only live candidates read the weather). **Every live flash probes its column**
  (16 `cv2Field` samples, ground to tropopause + 1.5 km, cloud without rain or the thin high layer > 4e-4/m) and takes
  the DRAWN cloud's base and top; none, or under 1.5 km deep, and it does not flash — the Cb type's heights put
  flashes in clear air above the capped cumulus away from towers (user snap 1). Measured: snap 1 (9.9 km) 27 flashes
  a minute out to ~360 km; snap 2 (609 km) ~10/s over the visible disc. **The regions' storm mask** (2026-11-22, c19
  orbitperf, issue_20261122_213341): a candidate flashes only where `cv2StormBin` lists a tower (else its activity is 0),
  and the storm bins (256 a face side) nest 4 x 4 in a region on the same cube faces and angles, so workgroup 0 first scans
  the bin table once (`sRegMask`, a bit a region, each listed bin marking its region and the regions a bin away) and the
  region loop skips an unmarked region before drawing its candidates (face-border regions are always walked: a point on
  a face edge may round onto the next face). The flash list is the same (6 paused moments at 3780 and 1517 km: the same
  flashes, every field equal). Why: at the default rate a region draws ~3.4 candidates a slot pair, each reading the
  flow, the weather map and the table, and from high orbit the reach is the whole visible cap (~7000 regions at
  3780 km, ~28 a thread in series): the pass ("lightning" pass timer) was 8.4-8.5 ms there, 4.9 with the mask (RTX 3070
  Ti, 1920x1009, interleaved, 3 reps); with the lattice off 0.6. What is left there (~4 ms) is the live candidates'
  16-sample column probes, one thread each.
  **Lattice 2: lightning in HEAVY RAIN, no storm object (2026-11-23, wave c31, the user: "more lightning" without the
  storms' cost; pre-marked ZONES since wave c32).** The same 64 x 64 regions draw a second set of candidates outside the
  storms ("Lightning rate: heavy rain (/min per 20 km)", `clouds_v2.lightning_rain_rate`, slot 630, `cv2.storms2.y`),
  only inside the **lightning zones** and at the rate per ZONE area: kind 0 (an ordinary storm's cloud-to-ground
  share), dropped inside any listed tower's reach (`cv2StormBin`: the storm's own sources own its rain), up to 128
  tries a slot (the storm regions' 48). **The zone map** (`cv2RainZone`, one uint per storm bin, 6 x 256 x 256, ~39 km,
  4 x 4 bins a region; `cv2RainZoneReg`, each region's 16-bit mask of its zone bins; appended to the flash buffer and
  declared by the lightning pass alone, `CV2_RAIN_ZONES`, so the march's SPIR-V is unchanged) is built by the lightning
  dispatch's last 96 workgroups (`kCv2RzG`, after the cloud over the ground's 4), a 16th of the globe a frame (16
  regions x their 16 bins a workgroup, the whole map in 16 frames): a bin inside the reach is probed at up to 4 points
  (2 x 2) where the map's B at logical mip 2 is over 0.08, and holds the first column that passes **the deep gate**
  (`cv2RainZoneProbe`), packed: the run's cloud base and top (64-m units) and the map's rain; a bin outside the reach,
  or with no passing column, holds 0 (also every bin while the rate is 0). The flash workgroup marks a region walked
  (`sRainMask`) when its mask is non-zero; a candidate picks one of the region's zone bins (`bitCount` of the mask x the
  region's area / 16 is its share of the rate), a point in it, and reads ONE field sample in its own column half way up
  the bin's run (cloud or rain there, else no flash); the flash takes the bin's base and top. **The deep gate is the
  rain column's**: the storm regions' test (one run of CLOUD at least 1.5 km deep, top over 0.55 of the Cb height)
  passed 0 of ~33 live candidates over the rain of the 3780-km view, and of ~1000 candidates in map rain (four 3780-km
  caps) 30 held a run of cloud alone over 1 km deep: the field draws the map's rain as a ~1-km deck with its rain under
  it, mostly under 2-3 km. So the run counts cloud AND rain (cf.sigma x (1 - thin)), at least 2 km deep, with cloud in
  it and its top over 0.25 of the Cb height (~3-4 km), and the flash's base is the run's lowest CLOUD sample, not its
  rain (one sample at that top height first: most columns stop there). Clear air, a shallow deck, a mid-level layer
  alone do not flash. **Why zones** (wave c32): c31 drew candidates over all the map's rain (kept with clamp((B -
  0.08) / 0.22)) and probed each one's column; nearly all failed, ~0.37 ms per unit of rate from 3780 km over the
  Andes, so doubling the globe's flashes would have cost 3-16 ms. Probing ~39-km bins once per 16 frames and drawing
  only where a column passed moves the probe out of the per-candidate path. **Counts** (flashes on the list at 15 paused
  moments, c31's five 3780-km caps 50N 30W, 5N 90E, 40S 150E, 20N 100W, 21S 70W, 2036-11-25 23:40 UTC + 29-s steps):
  storms alone 119; + rain at rate 5 260, 10 388, 20 694 (c31's per-candidate source: +374 at rate 20). With time
  running (10x, ~340 sim s over the same caps, `lightning stats`): 2395 -> 5067 flashes at **4.5, the default** (x 2.1).
  Where they land (rate 4.5): the added flashes are 20 S - 10 S (194 -> 2165: the Peruvian Andes and coast, 15-10 S
  75-70 W) and 10 N - 30 N (100 -> 739: the E Pacific near 25-30 N 150 W, Mexico); 5N 90E's monsoon gains a few at the
  paused moments, 50 N none (its decks stay low). Within 400 km of 12 S 74 W: 0 flashes in 145 sim s at rate 0, 2127
  (875 / min) at 4.5, many of them over the radar's SNOW (blue) on the altiplano: the gate does not know the
  precipitation type. **Cost** (the "lightning" pass, `state` clouds_v2.pass_ms_raw.lightning, RTX 3070 Ti, paused,
  interleaved, 3 reps): 3780 km over the Andes cap, c31's shader 1.57 ms at rate 0 / 2.02 at rate 2; this one 1.47 at
  rate 0, 1.76 at 4.5, 1.75 at 10, 1.99 at 20 (+0.3-0.5); on the ground in the Andes rain 0.35-0.38 at either rate
  (noise). The whole GPU frame there gains 0.6-1.1 ms at 4.5 (18.5 -> 19.3 mean; satellite_star_draw +0.3, orbit
  compute +0.15: the cost of drawing twice the flashes, not of the zones); worst frames of 120 29.3 / 24.1 vs 30.8 /
  29.4 ms (no hitch: every frame builds the same 16th). The Weather window's world estimate does not include this
  source: the zone map covers only the reach of the eye, not the globe. **Rain only** (2026-11-23, the user): a bin
  whose air 500 m over the ground is under 2.5 C, the Weather window radar's own climate rule for its snow / mixed
  colours (latitude, season from the Sun's declination, lapse 6.5 C/km; `cv2RainZoneProbe`'s first test, before any
  field read), holds no zone. Within 400 km of 12 S 74 W at 4.5: 2127 -> 1131 flashes in the same 145 sim s, the
  altiplano's snow bare, the rain side unchanged. With time running the globe went x 1.74 at 4.5, so **the default is
  6.0** (2319 -> 4583, x 1.98); the lightning pass over the Andes at 3780 km 1.45 -> 1.72 ms (rate 0 -> 6, 2 reps),
  the GPU frame +0.26 / +0.41. Deterministic in sim time (`cv2FlashIntensity`: a 50-ms stepped leader, then
  1-4 return strokes ~35 ms over a continuing current; in-cloud flashes 2-6 softer pulses). Record (`CV2Flash`, 96 B,
  `kCv2FlashMax` 128): origin, ground point, KIND (0 in cloud, 1 cloud-to-ground: "Cloud-to-ground share", 2 red sprite, 3
  spider lightning just under the base), seed, age, the cloud's base/top, strength, duration; and the origin and the
  strike point once more EARTH-FIXED (`e`, `f`: a unit direction + an altitude, computed from the flash's hashes
  alone, the same bits whoever looks; the first two are floats about the Earth's centre in the observer's frame, 0.5 m
  steps that differ from place to place). Ground strokes leave the cloud's flank and land 1.5-9 km aside (slanted), on
  the DEM (`cv2StrikeGround`, ~4 km footprint; it was the weather cube's ground, smoothed over ~20 km: strokes ended
  hundreds of metres over a valley or inside a hillside).
  **Lightning rates and kinds (2026-11-22, the user's lightning-rate request, a follow-up to issue_20261121_163317;
  `cloud_v2_lightning.comp` `kCv2KindRate` / `kCv2KindCg` / `kCv2KindArea`, `SatelliteSim::lightningKindRate` /
  `lightningKindArea`).** A storm flashes as often as a real storm of its KIND. (1) **Towers.** "Lightning rate: Cb
  towers" (`lightning_rate`, 3.0, slider 0-30) is the flashes a minute of an ORDINARY cell's full-strength dominant
  tower; a dominant tower flashes at that x smoothstep(0.35, 0.75, strength) x its storm's kind: air-mass 1, multicell
  2, supercell 12, squall line and MCS 3 (per tower: a line has 3-16), a tropical cyclone's towers 0.35; up to 8 flashes
  a 2-s slot (240 a minute from one tower; it was 3). The kind reaches the pass in the tower's own record: its reach
  (`c.x`) is rounded UP to a multiple of 8 m and the kind (`wx::StormKind`, 0..5) added (`updateStorms`), so `int(c.x) &
  7` is the kind and the reach is at most 13 m longer; the cloud shaders read `c.x` as the reach it is (no shared
  include is touched: cloud_v2_march.comp's SPIR-V is byte-identical). (2) **Storm regions.** "Lightning rate: storms"
  (`lightning_storm_rate_per_area`, 1.0, slider 0-10) is the flashes a minute per 20 x 20 km of a storm's deep cloud
  away from its dominant towers (flanking towers, the thick anvil near the core, a line's cells between its towers), kept with the
  kind's share (air-mass 0.15, multicell 0.3, supercell / squall line / MCS 1, tropical 0.3). A candidate's storm is
  the storm OBJECT: the strongest tower whose reach holds it (smoothstep(0.2, 0.6, strength) x a taper from 0.3 to 1 of
  the reach) x the map's cover there, and it flashes only in ONE run of drawn cloud at least 1.5 km deep whose top is
  over 0.55 of the cumulonimbus' height (the mixed-phase heights: not the storm's congestus field, not a cumulus under an
  anvil with clear air between). Until this date the candidate's strength was the weather MAP's: smoothstep(0.55, 0.8,
  type) x cover x (0.3 + 0.7 rain); since the storm objects (2026-10-23) the map's type stops at congestus (0.62, a
  storm's stamp 0.55-0.72) and its rain is cleared inside a storm's envelope, so the product was ~0.03 and **no
  region flashed at all**: measured 0 flashes in 1.0-1.5 sim min at rate 5 (ten times the default) round a supercell,
  a multicell, a squall line and an MCS. The slider did nothing for a month, and every flash stood within ~10 km of a
  dominant tower's axis. (3) **Cloud-to-ground share.** "Cloud-to-ground share" (`lightning_cg_share`, slot 629, 0-1,
  default 0.30, `cv2.misc2.y`, which was a constant 1 no shader read) is the share of an ordinary storm's flashes that
  reach the ground, x 0.4 in a supercell (12%); of the rest, as before, 4 in 7 crawl under the base (spider) and 3 in 7
  stay in the cloud. It was 0.3 x smoothstep(0.3, 0.6, strength), the same number for a tower above strength 0.6.
  **Sources.** Flash rates: the most likely peak of Florida's many small storms is 1-10 a minute and no severe storm
  peaked under 60 (Williams et al. 1999, total lightning by LDAR; severe peaks to over 500); the fifth power of the
  cloud top's height (Williams 1985; Price and Rind 1992: F = 3.44e-5 H^4.9 a minute over land, 2.7 at 10 km, 14 at 14
  km, 49 at 18 km); mesoscale convective complexes sustain over 1000 GROUND flashes an hour (Goodman and MacGorman 1986,
  as cited; not read in the original). The world: 44 +- 5 flashes a second (Christian et al. 2003, OTD), 46 (Cecil et al.
  2014, LIS / OTD). The share to ground: IC : CG 2.64-2.94 over the contiguous United States (25-27% to ground), s.d.
  1.1-1.3, from ~1 over the Rockies and the Appalachians to 8-9 over the central and upper Great Plains (11%), with
  little evidence of a trend with latitude and the storm's type and organisation named as the likelier cause (Boccippio
  et al. 2001): so no latitude term here, and the supercell's factor. A ground flash: 3-5 return strokes typically,
  ~60 ms apart (Rakov and Uman 2003; Shindo and Uman 1989: 65 ms), ~250 ms from first to last, a continuing current
  over 40 ms in 30-50% of them: `cv2FlashIntensity`'s 1-4 strokes over 0.25-0.85 s are in that range and are not changed.
  **Measured (2026-11-22; RTX 3070 Ti, 1600x900; five storms at 2036-07-10 05:30 UTC, night; `lightning stats` over
  2.5-9 sim min at 10x, each flash counted once and given to the storm whose tower stands nearest; the f365069e
  lightning SPV at 1.1 / 0.53 -> this one at 3.0 / 1.0 / 0.30; qa/waves/20261122/evidence/c14/rates.txt).** Flashes a
  minute (to ground): air-mass cell (9 N, strength 0.63-0.85) 1.0 (0.3) -> 3.3 (0.9, 27%); multicell (34 N, 2 towers)
  1.8 (0.3) -> 13.1 (4.5, 33-35%); supercell (35 N) 1.2 (0.2) -> 37.6 (5.5, 15%); squall line (25 N, 12 towers) 3.8
  (1.5) -> 40.8 (14.9, 37%); MCS (27.5 N, 4 towers) 2.6 (1.1) -> 22.9 (7.1, 31%). The towers alone at rate 3: 3.7 /
  10.6 / 31.5 / 27.9 / 16.9; the regions alone per unit of their rate: 0.17 / 1.2 / 3.8 / 22.3 / 6.5 (~1.9 cells of
  deep cloud a tower). The Weather window's estimate against these: 3.0 / 12.0 / 40.1 / 43.6 / 22.3, within 10%. The
  whole catalog (`weather state` -> `world_flashes`, ~180 storms alive, ~100 flashing): 18.6 flashes a second at that
  moment (2.0 before), against the world's 44-46: the catalog holds a tenth of the world's ~2000 storms, weighted to
  the organised kinds, so physical rates per storm do not reach the world's total. Budgets (the squall line's view,
  76.7 flashes a minute in reach): the list's high-water mark 6 of 128; the cost, the thunder mix and the hitch check
  at these rates are NOT measured. **What a viewer sees of the ground strokes (`lightning goto` + a capture with and
  without the channel; a stroke is SEEN at >= 200 px over 12 levels brighter, 32 or 64 where rain at the eye
  flickers).** The supercell from 20 km (1 km outside its rain's edge: the rain at the eye is 1.0 at 13-14 km from the
  tower, 0.56 / 0.32 / 0.12 / 0.05 / 0.001 at 15-19 km, 0 at 20): before, 1 ground stroke in 5.3 min, 66 px drawn; now
  12 in 2.5 min, 1 seen (0.4 a minute), 11 faint (4-77 px), though 11 of the 12 have 84-352 px of their descent inside
  the frame. The multicell from 12 km: 0 of 1 -> 0 of 12 (7 faint, 4 hidden). From under either base, in the rain 5 km
  from the tower: 0 seen before and now. A ground stroke is lit 0.46-0.54 s (28-33 frames at 60 fps) above 5% of its
  peak. So the rates are physical and the strokes are generated, but **rain hides them**: a tower's strokes start
  within ~10 km of its axis and land 1.5-9 km aside, inside a rain footprint ~19 km in radius. Tried and NOT kept (same
  views, 12 strokes each): strike points heading away from the tower's axis, and strike points preferring ground where
  the rain is thin within 21.6 km: 1 of 12 seen at the supercell and 0 of 12 at the multicell with either. Open: a
  hand-placed stroke 3, 5, 8 and 12 km in front of that eye draws 79 / 46 / 25 / 43 px (over 32 levels), at 3 km only
  in the horizon's rows; whether 1-2 km of light rain (rate 0.05-0.12) should take the whole channel in the cloud
  composite (`cloudPointVisibilityAt`) is not established. Harness: `lightning stats`, `lightning goto`
  (docs/HARNESS.md); the scripts and rows in qa/waves/20261122/evidence/c14/.
  **The strike map (2026-11-22, wave c16, the user's "better tools for checking their spawn distribution";
  `SatelliteSim::strikeNote` in SatelliteSimLightning.cpp, the radar overlay in SatelliteSimWeatherWindow.cpp).** Every
  flash the list shows is marked ONCE (by id, when its tree is first built; `strikeSeen_` keeps a tree built twice to
  one mark) in a CPU ring `strikeRing_` of 4096 marks, always on (no GPU work, no readback beyond the list the bolts
  already read): the strike point of a ground stroke, the origin of any other flash, Earth-fixed at the flash's start
  and in the weather map's frame. The radar draws the last 5 minutes of sim time (`kStrikeShowS`), Earth-fixed (a
  storm drifts away from its old strikes, as on a real strike map), alpha 1 -> 0.25 with age: a yellow cross for a
  ground stroke, a 2-px blue dot for the rest; the line "lightning, last 5 min: ground N / in cloud M" under the
  toggles, the "Strikes" toggle (`wxShowStrikes`, not persisted, on). Not on the loop's past frames. Coverage: the
  list holds what the lightning pass walks (out to the cloud tops' horizon, clouds v2 on, not from far orbit), so the
  map holds the flashes in reach; a flash is on the list ~0.6 s of sim time or more, so at 10x (0.2-0.3 s a frame)
  every flash is caught and at 60x and above the short ones fall between frames (the flashes stay deterministic in
  sim time: the list only samples them). Harness: `lightning map` (counts by kind, by distance from the nearest tower,
  by the radar's dBZ under each point; `clear=1` for a variant run over the same sim time). **What it showed
  (2036-07-10 05:30 UTC, c14's outside views, 10x for 30 s wall = 1.8-2.6 sim min (the frame rate, not 10x, set the
  sim time); qa/waves/20261122/evidence/c16/):** the supercell 92 flashes (36 a minute: 13 ground, 42 in cloud, 37
  spider), the ground strokes 0-5 / 5-10 / 10-20 / 20-40 km from the tower's axis 3 / 4 / 5 / 1, under >= 45 dBZ 10
  of 13, 30-45 dBZ 2, no rain 1 (8% on light or no rain); the squall line (150 km) 57 flashes, 21 ground: 15 under
  >= 45 dBZ, 6 under 30-45, none dry; the MCS 58, 15 ground: 9 / 6, none dry; the Amazon at night (deep cumulus rain
  bands of 30-40 dBZ out to 400 km, no storm object near): 0 flashes in 2.9 sim min. **Anvil ground strokes** (the
  same date; `kCv2KindAnvilCg`): a share of a dominant tower's ground strokes (air-mass 0.15, multicell 0.25,
  supercell 0.45, squall line / MCS 0.4) start in its ANVIL downshear (the tower's shear bearing `b.w` +- 26 deg,
  0.25-0.6 of its reach out, at least 6 km), the column there probed as a storm region's with the anvil plate counted
  as cloud (`cf.thin` is the anvil's share there: without that, and with the 1.5-km depth test, nearly every one fell
  back) and a plate of one ~1-km sample deep enough; none, and the stroke comes from the tower as before, so the
  rates, the kinds and every other flash are unchanged (the same ids, the same records). The forward flank under a
  storm's anvil RAINS in this model (`stormStamp`'s stratiform deck), so these strokes land in 30-45 dBZ instead of
  the core's 60-66, not in the dry. Measured over the same sim time (`lightning map clear=1`, the before / after SPVs in one app): the supercell's ground strokes under >= 45 dBZ 10 of 13 -> 8 of 14, on light or no rain 1 -> 3 (8% -> 21%), 20-40 km from the tower 1 -> 4; the squall line's 15 of 21 -> 12 of 21 (none dry before or after); the MCS's 9 of 15 -> 7 of 15. The lightning pass 1.44 -> 1.43 ms (squall line, 3 reps a side; the frame 41.2 +- 0.7 -> 41.6 +- 0.3 ms, noise from other agents' builds), the cloud march's SPIR-V untouched. From c14's outside view of the supercell (20 km upwind, NW) the strokes seen (>= 200 px over 12 levels) stay 2 of 12 in 2.5 min: the anvil lies on the far side of the storm from there, and the one stroke that moved draws 70 -> 14 px. Tried first and dropped: 0.3-0.8 of the reach with the anvil's thin share excluded and the 1.5-km depth test (almost every anvil stroke fell back: no change at all). The open question stays c14's: strokes 3-12 km in front of an eye draw 25-79 px.
  **The channel (rebuilt 2026-11-21, issue_20261121_163317; LightningBolt.cpp / .h, namespace `bolt`).** HOW a flash
  looks is the host's: `updateLightningBolts` reads the previous frame's list (only a list the pass wrote last frame:
  `cv2LightningObsDirValid`, one-shot) and builds each new flash's CHANNEL once (`buildBoltTree` -> `bolt::build`), **a
  pure function of the flash's own record**: seed, id, kind, the cloud's base and top and the strike point in the
  flash's Earth-fixed frame (from `e` / `f`). Nothing about the observer enters it, so the same flash is the same tree
  from every viewpoint and in every run (`lightning` -> `trees[].hash`; the report's spider: one hash and one set of
  Earth-fixed vertices, 0.000 m apart, from 1.1, 23, 33 and 298 km, rebuilt at each). It is built at FULL detail (pieces
  of 5-20 m, <= ~9,000 vertices) as paths of midpoint displacement whose vertices carry the subdivision LEVEL that made
  them, every random number drawn from a counter keyed by (path, vertex): no shared stream, so one decision cannot
  shift another. **Level of detail is a choice of vertices to draw**, per path and per frame (`boltDrawSegs`: the level
  whose pieces are ~2.5 px at the path's own distance from the eye), never another shape. Before, the tree was built for the distance and the field of view its
  ORIGIN was first seen at (pieces of 3 px there, from one random stream) and cached: another place, zoom or session
  gave another tree for the same flash, and the reporter's spider, first seen with its origin 23 km off, drew an arm
  passing ~1 km from the eye in straight pieces of ~140 m. **The channel is fitted to the DRAWN ground**
  (`bolt_ground.comp`, `bolt::fitTerrain`; the CPU has no such ground: its DEM copy is 18 km a texel): the host sends
  each new tree's vertices once (their places from the observer's sea-level point), the pass answers each with its
  height over the DEM + the procedural detail at full detail, and two frames later a ground stroke's descent is scaled
  so its last vertex is ON the ground, lifted over a ridge in its way, a branch that reaches the ground ends there,
  the streamers are rooted on it, and a sheet rides over the relief with 120 m of clearance. The fit is repeated
  (twice more at most) while it moves a kept vertex more than 1 m: the tree's z is the origin's up, not the up where the
  vertex is, so a vertex moved far in z has slid across the ground it was measured on (a stroke the harness places 2 km
  off the ground ended 3 m off it after one fit). "On the ground" is 5 cm over it (the ground is measured in the
  observer's frame, float noise of a centimetre or two). Measured (`lightning check`: the fitted vertices measured
  again; 207 harness ground strokes at 10 places, the Alps, the Himalaya, the Andes, the Rockies, Tibet, Norway's
  fjords, Kansas, the Sahara, Hawaii, Big Sur, each placed on the EYE's ground so the fit has up to 1,990 m to make
  up): no vertex below the ground (least height over it 0.039 m), last vertices 0.048-0.050 m over it. The tree
  stands where the flash STARTED: the flash rides the weather map, which drifts ~40 m/s at the equator, so the
  record's place is turned back by the drift since (`cloudDriftRate` x age) and is the same whether the host first
  sees the flash at its start or arrives in the middle of it (0.8-1.1 m over a flash's life; it was 19 m per 0.45 s).
  The record's 32 more bytes move every later member of the flash buffer: the offsets sat_sky.frag's SKY_LITE variant
  hard-codes (`CV2FlashLite`: cv2SkyPsi 27,607,344, cv2GroundSky 27,623,728) moved with it (SatelliteSim.h asserts them). A sheet's paths wander sideways,
  hardly up and down (`across`' vz 0.22): thrown freely, a 30-km arm's midpoint went kilometres up or down, the
  report's bolt that "clips into terrain and passes through". Trees are cached by id while the flash lives (a tree
  built again is the same tree; one thunder source a flash) and each frame the flashes' frames + state
  (`GpuBoltFlash`: revealed arc — the leader working down, a spider spreading at 150 km/s — the branches' share, which
  fades ~0.12 s after the first stroke, 4 cloud-glow emitters) and this frame's pieces (`GpuBoltSeg`, 32 B, up to
  128k) are uploaded. The thunder reads `BoltTree::segs`, the channel in ~30-m pieces, the same from anywhere (it read
  the draw's pieces: their number followed the distance the flash was first seen from). `BoltTool`
  (tools/bolt_tool: `stats`, `dump`, sheet.py) runs the generator without the app.
  **Shapes (2026-11-21, the same issue: "not a lot of tendrils or tree like structures").** A path's roughness follows
  its pieces' scale (`roughAt`: the long sweeps 0.15 of a piece's length, the stepped leader's 30-400 m steps 0.24, the
  last metres soft), so a channel turns at several scales. A ground stroke: the in-cloud wander, the exit and the long
  slanted descent; the branches its stepped leader left are placed stratified along the descent (4-13 x sqrt("Lightning
  tendrils", `lightning_tendrils`, slot 268): one in each equal part, jittered, so no bolt is bare), leave it DOWNWARD
  (between the channel's trend and the vertical, turned 14-48 deg off that), run up to 3 km but end in the air (at most
  0.82 of the height they start at; the terrain fit ends one on the ground only where relief meets it), fork again
  (order 2) and carry fine tendrils (order 3), tapering to 30% and dimmer by order; a couple more inside the cloud;
  upward streamers at the strike point. Spider lightning is a crawling, forking sheet: 3-6 arms that shed shorter side
  branches and FORK at their ends into two (sometimes three) arms 0.5-0.9 as long, down to ~400 m (a river delta seen
  from below); an in-cloud flash is a channel between two charge layers 1.2-4.5 km apart with such a sheet in each. A
  sprite's 20-45 forking tendrils and rising streamers as before. Until then (the rules of 2026-10-05) branches were
  drawn per metre of parent from the top with one vertex budget: bushy clumps near the cloud and a bare lower channel,
  and a sheet was 3-6 unforked arms with a web round the origin. Measured (`BoltTool stats`, 300 seeds a kind; the
  harness sheet of 4 seeds x 3 kinds at 6 and 25 km, harness_runs/c08): ground strokes carry 9.1 side branches on
  average (min 4; the sheet's 7-11), sheets 20-27 (min 4); the longest run of a main channel within 2% of a straight
  line is 0.4% of the channel (max 0.9%; 31-49 m of ~10 km on the sheet); vertices 6,700 a ground stroke, 8,600-8,900 a
  sheet (budget 9,000); drawn pieces at the sheet's views, before -> after: ground strokes 10.4-12.0k -> 2.4-6.2k,
  sheets 1.7-11.7k -> 2.0-6.9k; the report's spider 8,656 pieces from 1.1 km, 2,044 from 23 km, 352 from 298 km.
  Drawn in the main pass AFTER the sky TAA at full resolution, SCREEN-blended (src + dst(1 - src):
  exactly the sky tonemap 1 - exp(-x) of the summed light, so overlaps saturate instead of clipping): channels as
  antialiased capsules at their TRUE luminous width (3 m main, 1.2 / 0.6 / 0.35 m; sprites 120-380 m) — thinner than a
  pixel they are a pixel wide with their energy kept, never fatter — plus a halo (light scattered by rain and air: 70 m
  main, 22 m branches), hidden by the cloud composite in front (`cloudPointVisibilityAt`; rain shafts included), faded by
  the air COLUMN between eye and point (`boltAir`: a flat haze length left ~5% from orbit); then the cloud lit by
  the flashes in ONE full-screen pass looping over the emitters, per texel of the half-res composite: through the cloud
  around each emitter (2026-11-21: its optical-depth volume, the cloud's phase and the slab's diffuse field; clouds.md
  "Lightning as LIGHT"), so a flash behind thick cloud does not light its near side and a flash inside a cloud shows
  where the cloud toward it is thin; an emitter without a volume (the 17th nearest and beyond) keeps the glow by
  distance alone (`boltGlow`: a ~4-km diffusion core floored at ~3.5 km and a faint 15-km tail, windowed to 45 km),
  which was every flash's light until then: an unoccluded brightening within a radius. The lightning pass's thread 1 adds the flashes' light to the rain at the eye (`cv2RainAmb`): drops
  light up in a close strike.
  **The colour of a stroke (2026-11-22, follow-up to issue_20261121_163317; `lightning_draw.glsl` `BoltColour`,
  `SatelliteSim::boltColourFill`, lightning.vert / .frag mode 0).** A stroke is drawn in the colours a photograph
  shows, by where each part of its light comes from. (1) The CORE is the return stroke's plasma (~30,000 K: singly
  ionised nitrogen's lines at 399.5-568 nm over a continuum, H-alpha), hue (0.68, 0.62, 1.0). It is white only where
  the frame clips: `boltTonemap` works per channel, so a near trunk goes to white and a thin or far piece keeps its hue.
  (2) The CORONA SHEATH, the cold glow of the charge the leader left (N2 second positive, N2+ first negative 391 / 428
  nm): a Gaussian 6 m wide (x 0.7 per branch order, never under 0.75 px) hugging the channel, violet (0.55, 0.18, 1.0),
  taking 5% of a main channel's light, x 2.2 per branch order (11 / 24 / 53%) and 60% of a stepped leader's: branches
  and leaders are purple, the trunk white. (3) The SCATTERED GLOW replaces the Gaussian halo. Each piece adds the
  integral along itself of 1 / distance^2 (`glowK`: L / D^2 from afar, pi / D beside a long piece), which summed over a
  channel's pieces is pi / D, the irradiance round a line of emitters, from the sheath's radius out to the old halo's
  quad edge (2.5 x the halo's width: the same quads, the same fill), where it is taken to 0. It carries the old halo's
  energy piece by piece (the Gaussian's integral over the capsule, pi h^2 + L h sqrt(pi)): the brightness model is
  the halo's. In clear air it is indigo (0.30, 0.13, 1.0: Rayleigh's lambda^-4 leaves the violet lines); where rain or
  cloud stands in front of the stroke (the share of its light the composite takes, `cloudPointVisibilityAt`: per
  pixel, no march) it goes to the stroke's own colour (0.74, 0.72, 1.0) with twice the energy and a core three times
  wider. (4) THE AIR takes the blue first: `boltAir`'s grey transmittance to the powers (0.58, 0.99, 2.0) per channel
  (Rayleigh at 680 / 550 / 440 nm, 5.8 / 13.5 / 33.1 x 10^-6 /m, + a grey 5 x 10^-6 /m of aerosol, over the grey 1.9 x
  10^-5 /m), on the channel and on the flash-lit cloud. (5) The flash's light on the cloud (mode 1) is (0.68, 0.64,
  1.0) where it was (0.80, 0.86, 1.0). **Every hue is given the luminance of the colour of 2026-11-21 it replaces**
  (core and sheath: (0.90, 0.93, 1.0); glow: (0.66, 0.70, 1.0); cloud: (0.80, 0.86, 1.0)) and is mixed from that
  colour by ONE gain, "Lightning glow colour" (`clouds_v2.lightning_colour`, slot 628, 0-2, default 1): 0 is the look
  of 2026-11-21 (its constants; the sheath, the glow and the reddening are 0), 1 the above, past 1 the hues go on
  along the same line (more saturated at the same luminance), the sheath's share and the reddening grow, and the glow
  stays (it has replaced the halo by 1). The hues, shares and radii are live in the harness (`lightning color`), not
  settings; they reach the shaders in a uniform block of their own (binding 12 of the lightning set). Sprites keep
  their red-violet ramp and mode 2 (the engine lights) reads none of it. Planetarium and Potato draw no strokes (no
  lightning pass without the volumetric march). Not modelled: the pinker channel of a stroke in heavy rain (H-alpha;
  the wet share is per pixel, the core's colour per piece), and the glow's reach is the old halo's quad (70 / 22 / 8 m
  x 2.5), short of a real one's.
  Measured (RTX 3070 Ti, 1600x900, a clear night at 32 N 106 W, ground stroke seed 21 held at its first stroke, the
  37293e99 exe -> gain 1; qa/waves/20261122/evidence/c11): 5 km off, the trunk's centre clips (255 on every channel
  in every row) and the ring 2-6 core widths out goes from (220, 222, 235), saturation 0.07, red < green, to (174,
  144, 218), saturation 0.34, red > green; branch pixels' saturation 0.09 -> 0.27 against the trunk centre's 0.00; the
  blue / red of the unclipped glow is 1.57 at 5 km, 1.27 at 15 km and 0.96 at 45 km (1.18-1.19 at all three before);
  the mean luminance of the stroke's box is 97.5% / 99.2% / 105% of the old at 5 / 15 / 45 km, the flash-lit cloud's
  (the report's shot 3, a flash in the near flank) 99.8%. Gain 0 is the 37293e99 frame: mean difference 0.000 / 0.13
  / 0.13 levels at the three distances, 0.40 on shot 3's lit cloud, 0.40 / 0.45 under the storm in rain (shot 1's
  place, a stroke 0.7 and 8 km off); two runs of this exe differ by 0.000 / 0.13 / 0.11, 0.32, and under the storm by
  as much or by 23-25 levels: the lit cloud base at shot 1's replay comes up at one of two levels from run to run, on
  the 37293e99 exe too (two of five runs at the lower one). A sprite at gain 1: 0.006-0.011 levels from the old (two
  runs of one exe: 0.008). Cost, gain 0 / 1 interleaved in one app, 4 reps a side, three sessions: one stroke held
  18.05 +- 0.11 -> 18.01 +- 0.23, 18.04 +- 0.14 -> 18.06 +- 0.08 and 17.89 +- 0.15 -> 17.95 +- 0.05 ms (mean +0.01);
  six bolts 17.92 +- 0.07 -> 17.95 +- 0.26, 18.01 +- 0.20 -> 18.10 +- 0.09 and 17.87 +- 0.03 -> 17.86 +- 0.08 (mean
  +0.04); the main pass's bucket 0.61 -> 0.61 and 1.02 -> 1.02: nothing outside the reps' spread. Not timed: this
  build at gain 0 against the 37293e99 exe (two exes cannot interleave; a fragment costs two square roots, an
  exponential and two divisions more at any gain). cloud_v2_march.comp and what it includes are not touched (the same
  SPIR-V bytes).
  **What hides a ground stroke near a storm (2026-11-22, wave c23; harness `lightning color knock=`).** A channel piece is
  hidden by the depth attachment (terrain, sea, meshes, and an opaque cloud's distance) and by the cloud composite in
  front of it (`cloudPointVisibilityAt`: 0 behind an opaque texel's distance, the composite's transmittance behind a
  translucent one's). The composite's alpha for an opaque ray is the air split (cloud_march.comp `occKm` = `tAirM`), not the
  march's half-transmittance distance (`tHalf`, the resolved depth's y), but for cloud and rain near the eye the two agree
  within a few per cent (read along strokes at 3 and 6 km: 0.26-1.77 x the range either way), so the test is against the
  right place. Strokes placed by hand at 3 / 6 / 12 km at 1920x1009: in clear air the whole channel is drawn (44,000 /
  14,700 / 3,200 px over 32 levels at 3 / 6 / 12 km, the frame's top down to the ground; the rows under the strike
  point are the halo's quad behind the terrain). Five km from a supercell (2036-07-10 05:30 UTC, 35.127 N 89.539 W, az
  120), outside its rain at the eye, the composite is opaque 0.8-2 km out along every ray up to the base (transmittance
  at the end 0.004-0.01: the forward flank's rain curtain and the storm's cloud), so strokes 3-12 km out are hidden
  (52-61 / 24 / 23 px); with both the depth test and the composite knocked out they draw 2,700 / 3,100 / 10,800 px. Under
  the storm in rain (35.062 N 89.397 W, radar `centre_rain` 4: extinction 4 x 0.0012 / m = 4.8 / km, Marshall-Palmer
  ~57 mm/h) the composite is opaque 30-90 m from the eye (transmittance 0.003): 4.8 / km over 3 km is an optical depth
  of 14, so nothing is drawn of any stroke and that is the rain. The flash's own light on the cloud behind a stroke
  also lifts the frame to 235-252 of 255 (glow 0.088), so a channel in front of it can add 13-37 levels at most.
  Scripts and the readout's decoder: `qa/waves/20261122/evidence/c23/scripts/` (`mk_strokes.py`, `px.py`, `decode8.py`).
  **No hold, no rain floor (2026-12-19, issue_20261219_190406).** A stroke is drawn only while its flash is lit, with
  the list's own age and intensity, at what the cloud composite lets through (`vis`), rain included: heavy rain hides a
  trunk 18 km off and at 60x and above most strokes fall between frames. Two exceptions of 2026-11-24
  (issue_20261124_192804) are gone at the user's request: a 0.35 floor for a channel seen through rain alone (too visible),
  and a 0.3-s hold of every flash above 30x (the held channel stood still while the clouds moved past it).
  **Lightning on the ground (2026-11-25, same issue, wave e3; the user: "try cheap lightning lighting on the ground
  first").** lightning.frag mode 1 (the flashes' light, drawn only while a flash is up: nothing with none) adds the
  engine lights' unshadowed ground term to the ground and the sea the pixel shows: one place per pixel from the
  half-res scene depth's ground texels (bilinear, only where they are the majority: the sky's pixels and the cloud
  light's edge cut stay the cloud's), albedo 0.15, the local up as the normal, behind the composite's transmittance
  (`cloudTargetB.g`) and the air (`boltAir`), x the flash's intensity now (`F.o.w`: the ground flickers with the return
  strokes and the continuing current). A ground stroke's trunk is a straight line
  source from where it leaves the cloud (`F.e[1]`) to its strike point (`BoltFlash.b.yzw`: the trunk's last vertex,
  fitted to the drawn ground), `boltLineE` the closed-form integral of n.(X - P) / |X - P|^3 along it (core 30 m),
  0.1 suns x m^2 per metre (`boltGroundTune.lineI`): ~6e-5 Suns (~7 lux) 1 km from a 2.3-km trunk, ~1.8e-6 (about a
  full Moon) at 5 km. An in-cloud flash (or spider) is a point on the base under its origin, 20 suns x m^2 (`pointI`,
  core 300 m). Lifted at night as the engine lights and the moonlight are (x moonGain / 2e-6: the night exposure is
  not physical), x "Lightning glow" / its default 0.088. Rain: e^-(0.35 / km x the storm's strength x the distance to
  the source) (`rainPerKm`; the strength rides in `m.w`'s fraction x 0.4, the light volumes' codes its integer part):
  a proxy, the flash record carries no rain field. Not shadowed: no elevation map is bound in this pass, so a slope
  behind a ridge is lit as if open (it shows only within ~2-3 km of a stroke; 6 km out the light is ~1/40 of a full
  Moon), and slopes take the flat local up (no terrain normal), so the lit ground reads as a smooth pool. No wet-ground
  sheen (the sky pass has no rain-wet ground). UBO: `bc.cloud.a` the line's intensity (0 = off), `bc.halo.a` the
  point's, `bc.air.w` the rain per metre. Measured (1600x900, 3070 Ti): a stroke spawned 1.5 km out at shot 2's place
  (2037-08-21, night) lifts the ground in view by 29 levels on average (max 89, 51% of the frame), from 600 m up by
  37 (69%); shot 2's own stroke at 18 km lights a strip too small to see at the report's 8.5-deg field. Cost at shot 2
  with its two flashes up (3 interleaved reps, the `satellite_star_draw` bucket that holds the lightning draw): 1.591
  -> 1.617 ms (+0.03); with no flash 0.267 vs 0.269 (the pass is not drawn). The cloud march is untouched. Harness:
  `lightning ground [level=] [line=] [point=] [rain=]`. The proper version (shadowed, rain-aware) would be a
  light-volume box per close ground stroke, like the beams' (~0.2 ms a bake, the beams' 4 boxes).
  **Thunder is streamed from sound shells (2026-10-10, `addThunderSource` / `thunderStep`,
  SatelliteSimAmbience.cpp):** each flash's channel is kept as a source (pieces in Earth-fixed axes, up to 96 flashes, 150 s);
  its front travels at 343 m/s in sim time, and a playhead per source (2026-11-21, sound.md "Thunder is played by a
  playhead per flash") plays the pieces by their path difference behind the nearest piece once the front has reached
  the listener: level = 270 x sqrt(length x weight / r^2 per second) per flash, with mean distance and pan, pushed to
  one of the synth's 8 voices (`pushEvent`, [voice, level, km, pan]; pink + brown noise, cutoff 5000 / (1 + km / 1.5)
  Hz, crackle within 4 km, a shared ~2-s rumble). The delay is capped at 3 s unless the Sound tab's "Distant sounds
  arrive within 3 s" is off, and 0.15 s with "Sounds arrive instantly" (the default since 2026-11-24). A channel within 8 km also sends its STRIKE once, as the roll starts: a snap, a
  crackle and a boom shaped by the distance, and a loud roll is scaled by its own peak instead of being clamped (2026-11-21,
  sound.md "A close strike has a snap, a crackle and a boom"). So it follows the listener (toward a storm: sooner, compressed at most 3x; outrun: when
  the front catches up; paused: nothing, and it goes on at release; a > 5 km or > 20 s jump: silent) and time warp. Driver `thunder` (arriving within ~2 s, sounding, or within 4 s after) gates the layer, so it
  is listed only when there is thunder. It replaced an envelope precomputed at the flash for the listener's position
  then (`queueThunder`), whose brown noise under a 100-360 Hz cutoff was sub-bass only and whose layer was always
  "playing" (user: "displays as playing, but I don't really hear it"; at that snapshot the nearest flash was 27 km off).
  `audio record` advances the shells on its own clock (`thunderRecordTick`). Harness: `lightning` (flashes with kind / segments, `trees` with hash / fit / level-of-detail
  counts, thunder queue), `lightning check` / `lightning rebuild` (the terrain fit measured again; the trees dropped and
  built again where the eye is), `lightning spawn kind=cg|ic|spider|sprite dist_km= az= [seed=] [base_m=] [top_m=] [ground_km=]`
  (heights above the eye's ground; injected flashes run the same channels, glow and thunder), scripts in
  harness_runs/lightning (spawn2: a clear desert night; t5: orbit + aircraft at 5 N 90 W). Cost: six bolts held at
  their first stroke (6-10 km, 1600x900) 0.11 ms of the main pass for 21.7k pieces (0.12 ms for 50.4k before 2026-11-21). It REPLACED (2026-09-29 .. 10-04) `lightningCS` / `spriteCS` in cloud_march.comp: a 14-vertex channel
  with fixed branches and the glow, per pixel inside the half-res composite (smeared by the sky TAA, a 3-m minimum
  width = pudgy), and only dominant towers flashed (a map-typed storm without anvil towers had none: user snapshot 43).
- **Weather evolution (2026-09-29, decision A):** the weather cube is re-baked as sim time moves
  (`SatelliteSim::recordWeatherEvolution`, one face per frame with all its mips, once it lags by ~300 m of
  wind drift or the settings change; the bake's pipeline and per-mip sets are kept, `cv2Wx*`). **In time warp all six
  faces are baked together** (2026-10-23, issue 20261023_224032 "Weather system updates choppy", 1 h/s from 3300 km): once
  six frames of sim time pass the face's `due` (45 s with storms stamped), or every face is stale, one dispatch with z = 6
  bakes the whole cube at ONE sim time every frame. One face a frame left each face up to six frames (~13 min at 1 h/s)
  behind, every face at its own moment: the storms' stamped cloud stepped face by face; and past a 15-min step
  updateStorms makes every face stale each frame and the worst-first pick took face 0 every time, freezing the other five
  until the warp stopped. GPU within noise at 1 h/s from orbit (29.95 vs 29.88 ms). `clouds_v2.weather_one_face` (no UI)
  restores the old schedule (A/B); harness `state` -> `weather.cube` (rebakes, all_six_bakes, face_lag_s, tick_s, and
  since 2026-10-25 the bake's own GPU timestamps: bake_ms, bake_faces, bake_ms_per_face; since 2026-10-27 rect_bake,
  rect_bakes, env_job_ms). **In time warp a face in view bakes its fine levels only over the rectangle the eye can see**
  (2026-10-27, `weatherViewRect`; GPU Performance Profiling "Weather perf pass 2").
  **A bake that read another moment's storm index is done once more (2026-12-30, issue_20261229_194728).** The index is a worker's
  job; still running 1 ms into the frame's end (`env_late`) the frame's bake reads the one before, an empty one after the start. The
  clock running, the next tick repairs it; paused there was none, and the first view of a report kept its low clouds in shreds until
  time ran. `recordScreenshotCopy` compares the bake with the index on the GPU (`stormEnvGpuIs`: under 30 s apart and the same counts of
  towers, shields and cyclones; the time alone is not enough: on the first frame the catalog has no storms yet, and its empty index
  carries the same moment); `recordWeatherEvolution` then bakes all six faces when this moment's index is there, paused or after a jump, and does not build the index again, so there is no second late one. If the bake fell on the frame that uploads
  an older job's index (`stormEnvHoldFrame`, none is built then) it starts the job itself. Not for the plain ticks of a running clock, nor on phones,
  which have their own repeat. One bake, ~9 ms of GPU, once per late jump.
  **Resolution and tick (2026-10-25, the user: overlooking a hurricane from space, "the square cells update and move in a
  blocky manner", clouds jumping):**
  - **2048 faces, ~5 km** (`kCv2WeatherFace`, 9 mips): the finest level matches the 8K source map. Every OTHER read names
    the LOGICAL mip of the 1024 cube it was written against, `CV2_WX_LOD(l)` = l + 1 (clouds_v2.glsl; also the march's two
    mip-2 reads, the radar, sat_sky.frag's flat layers at +1, `cv2WeatherBilinear` and the ground shadow's `gCv2WxLod`),
    so only `cv2WeatherSmooth`'s fine read (the low cloud's placement) gained resolution; types, rain, ground, the far
    field's fraction and every coarse lookup keep their scale. The bake's push constants: `srcLod` = the mip (a 2048
    texel is a source texel), `remap.w` = the logical mip (levels 0 and 1 untouched, the coarser ones true mean coverage),
    `pad` = 2 at level 0 (the convective-variance ring at the radius it was tuned at). **Level 0 computes the COVERAGE and
    the PRECIPITATION** (the map's 2x2 taps through both advected copies, the storm stamp, growth, the afternoon term with
    a ~40-km read for its local mean; the precipitation from that coverage, the variance ring read only where the cloud is
    deep enough to rain) and takes type and ground from level 1 (`wxLevel1`, bake binding 5, a sampled 2D-array view of
    mip 1 in GENERAL: levels 1..8 are dispatched first, a barrier, then 0; `recordWeatherBakeDispatches`). The full
    computation at 2048 was 1.85 ms a face; the precipitation from level 1 (upsampled) rained over every texel the 10-km
    field touched: +4.5 ms of march in the matrix's storm cell (11.2 -> 15.5 ms), type and ground from it cost nothing.
  - **The storm stamp is averaged over the texel where a cyclone reaches** (`stormStampTowers` once at the centre, the
    cyclone part `stormStampFinish` at 3 x 3 points: a hurricane's arms, filaments and eye edge are a few km sharp, and
    point-sampled at the texel centre they switched whole texels on and off as the storm moved ~45 m/s through the map's
    frame — the drift plus its track). The towers' and lines' fields are smooth over tens of km: supersampling them over
    the tropics' storm envelopes cost ~1 ms a 2048 face.
  - **Tick**: with storms stamped a face is due once "Weather cube tick (s)" behind (`clouds_v2.weather_tick_s` 10, no UI;
    was a fixed 45 s: every re-bake stepped a hurricane's arms ~2 km). 10 s is <= ~0.5 km of a hurricane's motion, a tenth
    of a texel. Faces out of view (the cap the eye sees, acos(R / (R + h)), + 54.7 deg of a face's half-width + 6 deg) are
    due at a quarter of the rate. **Continuous visible-rect updates** (2026-12-07, issue_20261207_124735 "Cloud steps"):
    whenever `cv2WxRectBake` is on and the observer's visible cap fits in small face rectangles (`weatherViewRect`, e.g.
    ~8-15% of one face from the ground), all non-empty visible rectangles bake together at a much finer cadence `rectDue`
    (`0.15 s` of sim time when total visible rect share <= 0.25, ramping linearly up to `due` over share `0.25..1.0`),
    both inside and outside fast time warp. At `10x` and faster on the ground every frame updates the visible weather cap
    (~0.32 ms on RTX 3070 Ti for ~15% face area across 2 faces, zero visible lag in both forward and reverse time;
    `cv2WxRectT` tracks each face's last rect/full write time so `fabs(t - cv2WxRectT[f])` works in reverse time too, and
    harness `state` -> `weather.cube.rect_lag_s` reports it); at `1x` it runs once every ~9 frames (~0.036 ms/frame
    amortized, sub-LSB of 8-bit coverage). Background full faces and outside-rect areas still update at `4 x due` (in
    `kCv2WxSlices` (4) row slices outside fast time warp, so there are no full-face frame-time spikes). From orbit where
    `weatherViewRect` does not apply or `totalRectShare` approaches 1, `due` keeps the original `10 s` / quota cadence.
    With time held (paused, `wait settle`) every face is re-baked when the storms uploaded change (`cv2WxStormSig`: tower /
    shield / cyclone counts): a cube baked on a jump's frame before the catalog had that moment's storms kept a hurricane
    without its arms until time ran.
  - Measured (RTX 3070 Ti, 1600x900, the user's settings, Hurricane Sara from 950 km): march 16.13 vs 16.22 ms (1024),
    128 registers; bake ~0.7-1.3 ms a face (level 0 ~0.4 + stamp, level 1 ~0.27, coarser ~0.2); 1x: a 0.13-0.3 ms slice
    on ~5% of frames; 1 min/s: slices, ~0.4 ms a frame; 5 min/s: 2 faces a frame (~2.6 ms); 1 h/s: 4 faces (~5 ms, was
    all six at 1024 ~4.2 ms); GEO: 6. Frame-to-frame change at 10x (p99.9 of a capture pair's difference): the re-bake
    spikes (11-15 levels every 45 s) gone (3-4 uniform, the rest lightning); 5 min/s median 32 -> 21. Tried: a cubic
    B-spline read of the cube (`-DCV2_WX_BSPLINE`, four bilinear fetches: smooth outlines, +0.3 ms, but it thins the
    narrow arms at 10 km; left as a compile-time option). The bake A/Bs in one app: harness `shaders reload weather=<spv>`.
  The bake
  (`cloud_v2_weather.comp`) reads the map through TWO copies advected by a slow curl wind (`evoWind`,
  ~4000 km, turning over a day), each over its own window P offset by P/2 and weighted sin^2 of its phase
  (0 at its reset): the flow-map double-phase trick, so the map moves locally and never drifts from itself
  (displacement <= wind x P); and its coverage grows and decays under a smooth field (`evoGrowth`, ~1500 km,
  10-30 h), so the types it classifies — storms included — strengthen and weaken. Everything downstream
  (towers, anvils, lightning) follows. Settings: "Weather evolution wind (m/s)" `evo_wind_mps` 8 (0 =
  the static map, exactly as before), "Weather growth / decay" `evo_growth` 0.12, "Weather evolution
  window (h)" `evo_window_h` 3 (slots 182-184). Cost: a face bake is ~0.1 ms (not measurable at 1 h/s).
  With it on, a snapshot's moment shows the map moved up to ~86 km and re-shaded: an older snapshot frames
  a slightly different storm. The rigid drift (`cloudDriftPhase`) is unchanged and on top.
  **Afternoon land convection** (`evo2`, "Afternoon land convection" `evo_diurnal` 0.6, slot 185): the
  bake raises coverage (+0.2) and pushes the type toward congestus / Cb (+0.3) over land where the Sun of
  THREE HOURS AGO stood high (the ground heats through the afternoon; `weatherEvoPC` turns the sim's
  Sun back 45 deg and into the map frame) and the map has cloud nearby (its moisture proxy): continental
  afternoon storms, dying back after dark — the one-moment map carries no diurnal cycle of its own.
  **The flat stand-ins read the same cube**: the sky set's binding 7 is the weather cube (a `samplerCube`
  written by `writeCloudsV2ConsumerDescriptors`), not the 8K equirect map, so `sat_sky.frag`'s flat layers
  (the mirrors' and env probes' clouds, SKY_LITE) and Potato's deck show the evolving map the volumetric
  clouds are built from (the Earth-fixed direction turned by the layer's drift into the cube's frame, one
  mip coarser than the equirect's). The mesh shaders' `earth_env.glsl` fallback keeps the 2D map.
