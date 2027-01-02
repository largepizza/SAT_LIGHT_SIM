# Orbits, the GPU orbital pipeline, reflectors and beams

Constellation distributions, the sat_orbit / sat_flare dispatches and buffer layouts, push constants, TargetedReflector targeting, Reflect-Orbital beams and their cloud occlusion.

Part of the subsystem notes (`docs/subsystems/`, map in `AGENTS.md` §4). Moved verbatim from
`CLAUDE.md` on 2026-11-03. Do not read this file whole: `python tools/outline.py docs/subsystems/orbits.md`
lists its sections and topics with line numbers. New notes go next to the section they belong to.

## Subsystem: Orbital Mechanics / Constellations

### Orbit distributions
- **Walker** — `numPlanes × perPlane` satellites, evenly spaced RAAN, random phase per plane
- **RandomShell** — random RAAN, random incl in [0, c.incl], jittered altitude, random tumble axis
- **Disk** — concentric rings in a single orbital plane (incl + raan). `alignTerminator=true` derives incl/raan from sunDirECI at J2000 epoch and precesses RAAN at SSO rate (kSSOPrecRate = 2π/year)
- **Shells** (2026-10-06) — a filed shell table in ONE roster entry (`groups`: alt range, incl range or
  `sun_synchronous`, shells, planes per shell, satellites per plane; `ShellGroup`). Non-SSO groups are Walker
  shells (each shell's planes staggered); SSO groups take each shell's J2 inclination and spread their planes
  from the dusk node (LTAN 18:00), so 2 planes per shell = the 18:00 + 06:00 **X-ring** crossing at the
  equator. One entry rather than one per group (a roster entry is one Show / Highlight bit; see List below for the
  limit, now 256). `ltan_h` (default 18) moves the first plane's node: Starcloud's single planes use 6.
  - **Starcloud** (2026-12-31, FCC DA 26-1400; the last entry, so nothing before it moves): five groups of ONE plane
    and 17,600 satellites at 620 / 660 / 710 / 740 / 830 km (the May 2026 supplement's nominal altitudes), node 06:00
    (application narrative: "nominal 06:00 crossing time"; the September response: "dawn-dusk", and willing to turn it
    round), evenly spaced: 2.50-2.57 km, +-2% scatter (`cluster_phase_jitter`; the filing says "approximately
    equally"). `computeSSOInclination` lands inside every filed inclination range. The 710 and 740 km rings lie in
    Starmind's 707-744 km band, whose 18:00 planes run the other way.
- **List** (2026-10-20, issue 20261020_190331 "GEO Satellites") — named MEMBERS, each its own satellite
  (`ConstMember`: name, operator, class, purpose, its own type), inline `members` or a `members_file` next to the
  exe; a member's type is its `type`, else `class_types[class]`, else the entry's. A member with `lon_deg` (no
  `alt_km`) is GEOSTATIONARY: buildOrbits puts it at the radius whose float mean motion is the Earth's rotation
  rate and solves its J2000 phase so that at the build's sim time it is over its slot (u0 = lon + ERA(t) - raan -
  n t; inclination 0.02-0.08 deg hashed unless given, node hashed); collocated members are spread +-0.06 deg in
  their box. Drift < 0.01 deg a year (harness `state` -> `selection.member.lon_now_deg`: GOES-19 -75.200 /
  -75.199 / -75.196 over a year). No J2, no station keeping — nothing else moves a roster record. The roster's
  **GEO belt** is one List entry, APPENDED last (so no earlier entry's random stream, `defIndex` or Kessler
  history moves): 398 real satellites from `data/geo_satellites.json` (written by `tools/make_geo_belt.py`: name,
  operator, slot, class, purpose; approximate mid-2020s slots, see its header), flying four generic models
  (`tools/make_geo_models.py`: `geo_comsat_large` 205, `geo_comsat_medium` 168 incl. "small", `geo_weather` 20,
  `geo_spinner` 5) baked at the 48-lobe budget (`geo_` prefix: ~200 are above any observer's horizon every
  night; 112 exact lobes cost ~0.3 ms of orbit dispatch on the ground). `satLabel()` / the selection panel /
  the info window show a member's own name (`rosterMemberName()`; a one-satellite entry, a station, shows its
  entry's name, no "#0"), with operator, mission and slot (`rosterMember()`). Harness `select const "GEO belt"
  n=<k>`; `state` -> `selection.member`.
- **Show / Highlight bits** (2026-10-20): `GpuSatTypeHeader::constEnabled[8]` / `constHighlight[8]` (bit c & 31 of
  word c >> 5; 256 constellations, the width of a record's constIdx byte: `kMaxConstellationBits`), read in
  `sat_orbit.comp` by `CONST_BIT`. They replaced `SatOrbitPC`'s two 32-bit masks (now `padMask0/1`): every entry
  past the 32nd — and every Kessler / launch record carrying one (constIdx & 31 wrapped onto another entry) — read
  another entry's bit.
- **Clusters** (`cluster_size`; Walker, Disk, Shells): each plane's satellites fly in formation clusters,
  evenly spaced. 1 = off (Walker keeps random phases). `cluster_shape` "line": `cluster_spacing_km` apart along
  track; "ring" (2026-10-06 rework): a PASSIVE formation — every member takes the cluster CENTRE's circular
  orbit (raan/incl/u0/altM; R_sat and meanMot are the centre's) plus the bounded, drift-free Clohessy-Wiltshire
  (Hill) relative orbit about it, in the centre's radial / along-track / cross-track frame, theta = u + delta:
  x = a cos theta, y = -2a sin theta, z = k x (a = rho/2, rho = `cluster_radius_km`; k from
  `cluster_relative_orbit`: circular sqrt 3 = a circle of radius rho tilted 60 deg out of the orbit plane about
  the along-track axis, every member rho from the centre — the default; projected_circular 2; in_plane 0 = the
  2:1 ellipse). Members are evenly spaced in delta from a per-cluster start. A member below the centre runs ahead,
  one above falls behind, and the formation turns once per orbit (the user's "ring rotating on axis"). Stored as
  `SatOrbit::formation/formP/formQ/formK` (P = a cos delta, Q = a sin delta, so x = P cos u - Q sin u and
  y = -2 (P sin u + Q cos u): no trig per satellite), baked into GpuSatOrbit's tumble slots with
  `kGpuFormationBit` in constIdx (see the layout below); `formationOffset()` in sat_orbit.comp, mirrored in
  `satOrbitStateAt()` (elems `formation/formP/formQ/formK`, traces `orbit_formation[_pqk]`). The centre's phase
  keeps `orbitPhase`'s exact two-float product; the offset is added after it. Velocity (attitude) stays the
  centre's (the relative speed is ~n rho < 1 m/s). The first cut (until 2026-10-06) was a rigid polygon held
  together by giving each member its centre's mean motion at its own radius ("magic").
- **Starmind** (SpaceX orbital data centers) follows the 29 May 2026 letter to the FCC, Table 1
  (SAT-LOA-20260108-00016; transcribed in github.com/sdross0/orbital-datacenter-brightness ASSUMPTIONS.md
  rev. 2): SSO 565-585 km (10 shells), 707-744 (22), 967-1002 (22), 2 planes each; 30 deg at 550-568 km
  (10 shells, 26-32 deg), 686-718 (25), 946-978 (25), 30 planes x 333 (SSO per plane: 4,999 / 5,565 / 5,770). The
  rows are per-group MAXIMA summing to 1,198,120 against a 1,000,000 cap, so `per_plane` (SATELLITES, not clusters:
  a plane of n flies ceil(n / cluster_size) clusters) is scaled by 1e6 / 1,198,120 and rounded to whole clusters of
  10, largest remainder first while the total stays under the cap: SSO 4,180 / 4,650 / 4,820, 30 deg 280 / 280 / 270
  (996,780 satellites in 99,678 clusters; the 30 deg rows' 277.9 cannot all round up, the lower shell got the extra
  cluster). **FCC grant (DA 26-1273, 2026-11-25)**: 1,000,000 granted in part; nothing above 600 km
  may operate until SpaceX files a final debris plan (only the 550-585 km groups are deployable), milestones 50% by
  2038 and all by 2040 — the deployment era (launches.json) follows it since 2026-12-10: first launch 2027-08,
  complete 2040-11-25 (launches.md "The deployment era"); it ran to 2036-09 before. The grant lists 97.2 deg for 707-744 km, which is NOT sun-synchronous there
  (98.2-98.4): the sim keeps `computeSSOInclination` per shell (97.64 deg at 565 km, 99.48 at 1002 km, the grant's
  97.7 / 99.4). LTAN 06:00 / 18:00 and the +-30 deg node tolerance are from sdross0's transcription (rev. 5,
  unchanged since rev. 2), not visible in the FCC documents. Rings of 10 (2026-12-02; 8 before, the user's reading
  of SpaceX's visualization): SpaceX (M. Nicolls, Teslarati 2026-10-06, Spaceflight Now 2026-11-26) says "10-ish
  satellites connected with 10 terabits or so of bandwidth" in "close formation" and "we need to figure out
  proximity ops"; no spacing, shape, relative orbit or box is published. Circular relative orbits of rho = 1.5 km
  (`cluster_radius_km`, the user's reading of SpaceX's 2026-11 visualization, 2026-12-10: 3 km across, neighbours
  927 m apart; 0.35 km = 700 m across before, where a cluster was about one point). One Starship carries one ring: 10 AI1s stowed are 21.63 m
  of the 22.04 m bay (`make_rocket_models.py --check`, capacity exactly 10). **The 750 m
  figure has no SpaceX source**: the only published design is Google's Project Suncatcher (81 satellites, 1 km
  radius, HCW free-fall orbits, neighbours breathing 100-200 m). A ring held rigid in shape and orientation (as
  many online visualizations draw it) needs continuous thrust; the passive relative orbit turns once an orbit. It was 2 km in the first cut, where each cluster RESOLVED into
  a small ring of points from the ground ("stars drawn as hollow rings"); at 350 m a cluster is about one point
  at a normal FOV. **Per-cluster jitter** (Shells only, `cluster_alt_jitter_km` 0.05, `cluster_phase_jitter`
  0.01 of the gap between clusters (~100 km), `cluster_raan_jitter_deg` 0.03, `cluster_incl_jitter_deg` 0.006;
  deterministic hash of (entry, cluster), not rand(); a fifth of the 0.25 / 0.05 / 0.15 / 0.03 it was until
  2026-12-10, the user: SpaceX shows "a much more organized arrangement") only roughens the even
  strings of clusters along each plane. **`walker_phasing` F** (Shells only, 1 in the roster, 2026-12-10): each plane
  of a shell starts F / planes of one cluster gap ahead of the plane before it, so a shell's planes fly as one
  regular lattice (the shell's first plane keeps its hashed start); omitted = every plane at a hashed phase, the
  look before. **A scattered cluster keeps its shell's period** (`SatOrbit::periodAltM`,
  2026-11-30): the altitude scatter moves its radius, not its mean motion, as a station-kept slot does. With its own
  period a 250 m offset drifts 2.4 km along track per orbit (35 km a day), and the phase is counted from J2000
  (u = u0 + n t), so by 2036 (~11 laps of drift) the even spacing was random: one 565 km plane's 434 cluster gaps
  ran 0.04-488 km with 26 under 5 km (designed 52-143). Kessler, launches and the CPU photometry all read the
  stored meanMot, so they follow. Filed RAAN tolerance +-30 deg: modelled
  per plane via `raan_spread_deg` (10 in the roster; `raan_spread` even = golden-ratio sequence | random). It
  replaced a single 1M-satellite dawn-dusk Disk (575-1925 km, 2000 rings). **Why the spread matters:** with
  tight nodes every shell of a node family shares ONE plane, and shells 1.6-1.8 km apart with 2-km rings
  interpenetrate, sliding through each other at their different rates — 13,000 pairs of satellites from
  different clusters within 1 km at any instant (scratch rebuild of the same orbits, KD-tree, 12 instants); +-10
  even: 26; +-30 even: 12 (random +-30: 25, it clumps); the 30 deg shells (stagger only): 30.

### ConstellationConfig field order
```cpp
// Walker:
{ name, altM, incl, numPlanes, perPlane, typeIdx, enabled, OrbitDistribution::Walker }

// Disk (extra trailing fields):
{ name, altM, incl, numPlanes, perPlane, typeIdx, enabled, OrbitDistribution::Disk,
  altJitterM, raan, alignTerminator, numRings, ringSpacingM }
```
- `perPlane` is **never** ignored — total = `numPlanes × perPlane` for all distributions
- `incl` is ignored when `alignTerminator=true`

### Adding a new constellation
1. Add a `ConstellationConfig` entry to `constellations.json` (or `loadHardcoded()`) — APPEND it: an entry inserted
   mid-roster moves every later entry's `defIndex` (cluster jitter), the Kessler history and the launches' planes
   (bump the Kessler `kCacheVersion` when the roster changes)
2. Give it a `"category"` (Settings > Constellations groups by it: Broadband, Stations, Orbital data centers,
   Reflectors, GEO, Science, Benchmarks, Debris; any other name makes a new group; absent = `constCategoryOf()`
   infers one from the name). Rows are hover-keyed through `uiHov_`, so there is no per-entry hover state to size
3. `MAX_SATELLITES = 10,000,000` — cap is generous; only relevant for very large test configs

### Roster sets (2026-11-30)

A **set** is another roster a player switches to at runtime: `data/constellation_sets/<id>.json` (copied to
`<exe dir>/constellation_sets/`; the same schema as `constellations.json` plus `label`, `note`, `order`). Shipped:
`demo` (Demonstrators: 5,040 satellites, see satellites.md "Demonstrator models"), `mirror_disk` (2,000,000
single-lobe mirrors on a dawn-dusk disk, 500-2000 km) and `bench_10m` (10,000,000 geometry-model satellites in four
shells). One set is flown at a time: Settings > Constellations > Roster, harness `roster set <id>|main`.

- **Only the active set is in `constellations`.** The others' entries are definitions (`constellationDefs`,
  `ConstellationConfig::set`): no orbit records, no GPU buffers, nothing per frame. A hidden entry (Show off) is not
  free: `sat_orbit.comp` still reads its 64-byte record before discarding it, so a 10M set kept in the roster and
  hidden costs most of the orbit pass. That is why sets swap instead of joining the roster (and `MAX_SATELLITES` is
  10M in total).
- **`rosterSet()` is one `rebuildRoster()`** (SatelliteSim.cpp): measured 87 ms to `demo`, 0.41 s to `mirror_disk`,
  2.7 s to `bench_10m`, 0.89 s back to the main 1.38M (RTX 3070 Ti box, harness `roster set` -> `rebuild_ms`). Each
  entry's Show / Highlight / Orbit state is kept across switches and saved for every set (settings.json
  `constellations`). The active set is not saved: the app starts in the main roster.
- **The main roster is bit-identical after a round trip**, at any sim time, which the Kessler prebake needs
  (`kessler prebake require=1` passes after `roster set demo; roster set main`). What that took: a set's types are
  appended AFTER every type the main roster, the debris kit and the rockets make (`firstSetType_`), so no type
  index moves; its entries join `constellationDefs` after the first build, so no random stream or `defIndex`
  moves; geostationary members' phases are solved at the first build's sim time on every build
  (`orbitGeoAnchorT_`: the slot is time-invariant, the float it rounds to is not); the "Collision debris"
  pseudo-constellation is in every set (`everySet`) and `kDebrisConst` is found again at each rebuild (it was left
  stale by `roster remove`).
- **Kessler:** the world's hash skips a set type no roster object flies (`worldHash(w, baseTypes)`), so set files
  do not move the main roster's hash. A set other than the main one has no prebake by design: it is computed live
  (a player's Explode works as in the main roster), logs no stale-prebake warning and writes no cache
  (`kesslerWorldSet_`; its files would push the main roster's out of the three the cache folder keeps). Each
  restart logs `kessler: world <hash> (settings^era, era, +types, roster, pool)`: which part moved when a prebake
  goes stale.
- **Lobe budgets:** a set type is baked for the most satellites any one set flies of it; a main type keeps the
  budget it has without set files. A set that flies a main roster's MODEL at another scale declares its own type
  (`bench_10m`: "Bench: Starlink V1.0", 2.5M at the 48-lobe budget, beside the main roster's 256-lobe shell); the
  model bake cache is keyed by model and budget for that.
- `rosterAdd` takes up to `kMaxConstellationBits` (256) entries (it stopped at 32, the old mask width, with 30
  shipped).
- A Disk with `align_terminator` takes `ltan_h` (the node's local time; 18 = dusk, 6 = dawn): the demo set's two
  sun-synchronous bands are two entries so each has its own toggles and line colour.

- **A set on top of the real sky** (2026-12-31): `"base": "main"` flies the main roster's entries as well, less the ones
  named in `"replaces"` (`RosterSetInfo::keepsMain`). Its Kessler world is computed live like any other set's.

### Reflect Orbital at 50,000 (2026-12-31, the default roster)

**What is known.** The company's site states counts only: 2 satellites (2026), 36 or 38 (2027), 1k+ (2028), 5k+ (2030),
50k+ (2035). It has published no altitudes, planes or local times, and has not filed for the constellation. The one
licensed orbit is the demonstrator's (FCC DA 26-1101: 625 +- 25 km). ESO's study (arXiv 2604.09427) says the
architecture is not public and takes three Walker shells at 600-650 km, 55 deg, as an arbitrary choice. Timpe (arXiv
2612.16208) designs sun-synchronous planes grouped about the terminator: 2 h of light after dusk on every night needs
>= 1,045 km (the Earth's shadow), 1 h is possible from 500 km; a higher mirror's spot is larger and fainter.
- **The roster** (the user's choice of three bands over one at 600-650 km): 20,000 at 600-650 km, 15,000 at 880-900,
  15,000 at 1,245-1,270, node spreads 18 / 22 / 28 deg (each a few degrees inside its sunlit limit). The bands and the
  split are OUR assumption. Four entries: "Reflect Orbital" is the first 5,000 (600-625 km), as it was, so its launches,
  its Show state and every random draw after it stay; "Reflect Orbital Low / Middle / High Band" (15,000 each) stand
  after Starcloud, at the end. `isReflectOrbital(name)` = any of them (the Mitigation Lab's switch and sky counts).
- **The browser and the phone fly the same 50,000** (2027-01-01; before, 5,000, as their list held 2,048 beams). The list is the
  desktop's 8,192 there too: `BEAMS` in `web/tools/build_shaders.py` places the beam-glow dome behind it (one buffer, for want of a
  binding) and the conversion stops if `BEAM_MAX_ACTIVE` moves without it. Their Sun's Fury stays a prebake of its own, as it ends 60
  days after the storm. **The lines over the eye** (`beamLineCrowd`, 2027-01-01): in a
  cloudless sky (Planetarium everywhere, phones) or with the shafts off nothing adapts to the sum of the beams' lines; 100 at a site made a
  blue day sky, 1,258 a white one. Past 120 over the eye their sum grows by the power 0.15 only. A phone draws at most 400 lines
  (`beam_lines.glsl` `lineShare`, as `beamLineShare`'s 640): 2.5 -> 0.5 ms of a 3070 Ti at Topaz. `"desktop_only"` (an entry `web/tools/files.py` leaves out of the browser's roster) is used by none today.
- **The launches**: program "Reflect Orbital growth", 2030-01 to 2035-12, `manifest_last`; "Reflect Orbital" leaves the
  bands to it with `"exclude"` (launches.md). Set `reflect_5k` = the real sky with the first 5,000 only, to compare.
- **What 50,000 broke, and what holds now.** (1) `kMaxActiveBeams` 2048 -> 8192 (2,763 / 3,600-4,430
  beams above one horizon). (2) The light volume's 512 places went to the first
  site in the list: now `fairShare()` splits them, 256 a site at most (`kBvSiteBeams` == `kBvListMax`), a site with more
  keeps a stable subset (hash of the satellite) scaled to the light of all. (3) The 256 ground spots the same way
  (`gbShare`). (4) Beam lines (`cloud_march.comp` `beamLineShare`): past 640 beams a stable share of the mirrors draws
  them, brighter by what is left out. Inside the beams every 16 x 16 tile overflowed its 384 places and every texel
  scanned the whole list. At or below the caps nothing changes.
- **Measured** (3070 Ti, 1600x900, the user's settings, 2040-10-02T02:12Z, standing at Topaz): GPU 11.8 ms at 5,000;
  one band 40 -> 18 ms, three bands 49 -> 19.6 ms with (4). 40 km off: 10.0 / 13.8 / 14.9 ms. Remote (46.8 N): 8.2 /
  9.3 / 9.0 ms. All satellites of mag <= 2 above the remote site, Sun -11 to -13 deg: 5-9 / 96-112 / 73-104; mag <= 4:
  84-111 / 479-557 / 927-1,044. The schedule: 273 of 274 launches of four listed spans (2031, 2034, 2040-12) are
  the ones of before the bands, one of Starcloud's moved. The white sheet the glares made inside the beams: photometry.md, "The crowd".

### Orbit lines (2026-11-30, `SatelliteSimOrbitLines.cpp`, `orbit_line.vert` / `.frag`)

A ring per orbital plane of every constellation whose **Orbit** toggle is on (the ORB pill, `"orbit_lines"` in the
roster file, harness `orbits "<name>" on`), and two reference circles, the **terminator** (the great circle whose
plane faces the Sun) and the **equator** (`orbit_lines` in settings.json: `terminator`, `equator`,
`reference_alt_km`, `width_px`, `opacity`).

- **The rings are the planes `buildOrbits()` placed** (`ConstellationConfig::rings`, pushed in each distribution's
  plane loop; a List entry: one per distinct plane; a RandomShell: none), so a line cannot disagree with its
  satellites. A sun-synchronous ring's node advances in the vertex shader by `kSSOPrecRate x (t - anchor)`, the
  satellites' own formula.
- **Drawing:** one instanced line strip (361 vertices per ring, 32 bytes per instance in a slotted vertex buffer
  rewritten each frame, 8192 rings at most), in the main pass after the planets. A real perspective divide, so the
  clipper cuts a ring passing behind the camera. No hardware depth test: the fragment shader compares the pixel's
  true distance with `sceneDepthTex` and the opaque-cloud distance (the star set's bindings 4 and 2), valid at
  every render scale and with the sky TAA. Wide lines where the device has them (`VulkanContext::wideLinesSupported`,
  width scaled with the target's height); 1 px elsewhere. Nothing is written or drawn while no line is on.
- **The off-terminator angle** (`orbitOffTerminatorDeg`: 90 - |beta|, the angle between the plane and the
  terminator plane) is shown beside a sun-synchronous entry's name while its lines are on, reported by `orbits
  state`, and `orbits next "<name>" align|extreme` moves the clock to its next minimum / maximum
  (`orbitNextTerminatorTurn`: a 6-hour grid over 400 days, golden-section refined).
- **What it shows** (the sim's model, 565 km, 97.64 deg, 2036): the 18:00 band is nearest the terminator on 1 March
  (3.0 deg, the equation of time's residue) and 11 October, farthest on 20 June (31.1 deg); the 06:00 band nearest
  on 9 April (0.4 deg) and 3 September, farthest on 22 December (31.1 deg). A plane more than 23.3 deg off (90 deg
  minus the Earth's angular radius, 66.7 deg) crosses the Earth's shadow: 3 May to 9 August for the dusk band,
  4 November to 7 February for the dawn band. The two bands are tilted 7.6 deg from the pole on opposite sides, so
  they take the Sun's 23.4 deg seasonal swing in turn.

### Current constellation roster (9 total, hardcoded fallback)
| Name | Sats | Alt (km) | Incl | Dist | TypeIdx |
|------|------|----------|------|------|---------|
| Starlink Gen1 | 4,392 | 550 | 53° | Walker | 0 |
| Starlink Gen2 | 30,480 | 525 | 53.2° | Walker | 7 (KnifeEdge) |
| OneWeb | 648 | 1,200 | 87.9° | Walker | 1 |
| Amazon LEO | 7,742 | 630 | 51.9° | Walker | 1 |
| Guowang | 13,920 | 508 | 85° | Walker | 1 |
| ISS | 1 | 408 | 51.6° | Walker | 3 |
| SpaceX AI Sat | 20,000 | 575–1,925 | SSO | Disk+terminator, 10 rings | 4 |
| Reflect Orbital | 1,000 | 500 | SSO | Disk+terminator, 10 rings | 5 |
| Space Junk | 3,000 | ~1,000 | random 0–180° | RandomShell | 6 |

CPU `updatePositions()` is now **O(1)** — it only updates sun/moon/obsECI/eci2enu and uploads `reflectorTargetsBuf`. All orbital mechanics run on GPU via `sat_orbit.comp`.

### SSO precession model (alignTerminator=true)
Inclination from J2 formula: `cos(i) = -kSSOPrecRate / (1.5 × n × kJ2 × (Re/a)²)`
RAAN anchored at **sim-start** on the **mean Sun** (2026-11-30; `orbitAnchorDuskRaan`, buildOrbits): `raan_start = L(t_start) + 90°`, L = 280.46° + 0.9856474°/day × d, `sunDirEciAt()`'s mean longitude. GPU formula: `liveRaan = raan_start + kSSOPrecRate × (simTime − t_start)`; L advances at the same 0.98565°/day, so the plane holds its mean local time at every date. Until 2026-11-30 the anchor was the TRUE Sun's right ascension (`atan2(sunDirECI.x, -sunDirECI.y)`): the planes' local time was off by the start date's equation of time (up to 16 min, 4° of node) for the whole session — a sun-synchronous orbit follows the mean Sun, and the true Sun wanders about it by the equation of time over the year (which the planes now show). Anchoring at sim-start (not J2000) avoids the ~3° obliquity-driven phase error of extrapolating 36 years with a constant rate. Known, negligible: the J2 term uses the mean radius 6371 km (equatorial 6378.137: +0.02° of inclination) and the rate is 2π / 365.25 d (tropical year 365.2422 d: 0.08° a decade). Solar-gravity inclination drift is not modelled (near zero at LTAN 06:00 / 18:00, Jordan et al. 1993). The 30° Shells keep fixed nodes (real ones regress 5.3-6.5°/day): harmless for evenly spread planes.

---

## Subsystem: GPU Orbital Pipeline

All per-satellite orbital mechanics, attitude and reflectance computation runs on the GPU. The CPU only manages the small reflector targets buffer and triggers a rebake when needed.

**Lighting overhaul Phase 1 (2026-09-22, `.plans/SAT_LIGHTING_PLAN.md`).** At millions of
satellites the per-satellite cost was memory traffic, not math: ~304 B/satellite/frame (112 B orbit
read + an 80 B `GpuSatInput` written by `sat_orbit.comp` only to be read straight back by
`sat_flare.comp` + 32 B visible). Now 128 B (culled) to 160 B (lit: 64 B orbit + 32 B visible
write + 32 B read + 32 B in-place rewrite): the per-type fields moved out of every orbit record
into `satTypeBuf` (orbit 112 → 64 B), the reflectance model moved into `sat_orbit.comp`, and
`GpuSatInput` was deleted. `sat_flare.comp` is still a separate dispatch **on purpose**: its
photometry reads `beamGlowDome`, which `sat_orbit.comp` builds by `atomicMax` across every
TargetedReflector satellite, so it isn't complete until that whole dispatch is. Merging the two
would need a one-frame-stale (double-buffered) dome.

**Phase 1b — compact visible list (2026-09-23).** Measured at 9.88M satellites on an RTX 3070 Ti
after Phase 1: `sat_orbit` 1.7 ms (≈90% of the card's 608 GB/s — at the memory wall), but
`sat_flare` 1.27 ms + the satellite draws 0.7 ms were spent almost entirely on the ~90% of
satellites below the horizon. Now `sat_orbit.comp` **appends** only surviving satellites to a
compact list (`satVisibleBuf` records + `satVisibleIdxBuf` slot→satellite index), aggregated per
workgroup through shared memory (one global `atomicAdd` per 64 satellites — no subgroup ops, so
nothing to check on MoltenVK). It also maintains the indirect args in `satListBuf`
(`GpuSatListHeader`) by `atomicMax` on each workgroup's append end — slots are contiguous from 0,
so the largest end *is* the count, no separate args pass. `sat_flare.comp` is
`vkCmdDispatchIndirect`, and the satellite point and flare-source draws are
`vkCmdDrawIndirect`, all scaling with the visible count.
Invariants:
- **Slot order is nondeterministic** (atomic append). Fine only because every satellite point
  pipeline blends additively (`ONE`/`ONE`, no depth write). Never key anything per-satellite off
  `gl_VertexIndex` in those shaders — it is a list slot, not a satellite.
- **`satVisibleBuf` is no longer indexed by satellite.** Selection tracking goes through
  `SatFlarePC::selectedSatIdx` → `sat_flare.comp` writes that satellite's final record into
  `GpuSatListHeader::selected`; the whole 80-byte header is copied into `pickedVisibleBuf` every
  frame (it also carries the real `visibleCount` — the snapshot's `visible_count` was a placeholder
  equal to the roster size until this). Picking copies back only `count` entries + their indices.
- **The sun's flare-source point is its own `vkCmdDraw(1 vertex, firstInstance 1)`**;
  `flare_source.vert` tells it apart by `gl_InstanceIndex`, since the satellite count is GPU-side.
- The header is reset each frame with `vkCmdUpdateBuffer` before `sat_orbit`; the post-orbit
  barrier includes `INDIRECT_COMMAND_READ` at `DRAW_INDIRECT`, which also covers the later draws.

### Two-dispatch pattern (recordCompute)
```
header → satTypeBuf       → CPU memcpy of GpuSatTypeHeader (brightnessScale, mirrorBoost)
vkCmdUpdateBuffer(satListBuf) → reset list header {0, dispatch 0,1,1, draw 0,1,0,0}; barrier →compute
sat_orbit.comp dispatch   → reads satOrbitBuf + satTypeBuf + reflectorTargetsECEFBuf; APPENDS
                            visible satellites to satVisibleBuf/satVisibleIdxBuf, args to satListBuf
                            (+ beams, beamGlowDome)
barrier (3 buffers)       → SHADER_WRITE → SHADER_READ|WRITE (+INDIRECT_COMMAND_READ on satListBuf),
                            compute → compute|DRAW_INDIRECT
vkCmdFillBuffer(glowBuf)  → zeros the glow histogram for this frame
barrier glowBuf           → TRANSFER_WRITE → SHADER_READ|SHADER_WRITE, transfer→compute
sat_flare.comp INDIRECT   → finishes the compact list IN PLACE; glowBuf (atomicMax) + ocean glints;
                            selected satellite's record → satListBuf.selected
barrier satVisibleBuf/satListBuf → SHADER_WRITE → SHADER_READ (vertex) / TRANSFER_READ
point / flare-source draws → vkCmdDrawIndirect(satListBuf.draw*)
end of recordCompute      → copy satListBuf header → pickedVisibleBuf (host, read next frame)
```

### Buffers
| Buffer | Memory | Lifetime | Updated by |
|--------|--------|----------|------------|
| `satOrbitBuf` | device-local | uploaded once; rebaked every 7 sim-days | `uploadSatOrbits()` |
| `satTypeBuf` | host-coherent, mapped | header per-frame; types on upload/rebake | `recordCompute()` / `uploadSatOrbits()` |
| `satVisibleBuf` | device-local | per-frame | compact list: `sat_orbit.comp` appends, `sat_flare.comp` finishes in place |
| `satVisibleIdxBuf` | device-local | per-frame | `sat_orbit.comp` (slot → satellite index) |
| `satListBuf` | device-local, INDIRECT | per-frame | reset by `vkCmdUpdateBuffer`; `sat_orbit.comp` (count/args), `sat_flare.comp` (`selected`) |
| `pickedVisibleBuf` | host-coherent, mapped | per-frame | copy of `satListBuf`'s 80-byte header |
| `reflectorTargetsECEFBuf` | host-visible, mapped | uploaded once at target-generation time | `loadReflectorTargets()`/fallback |
| `glowBuf` | host-coherent, mapped | per-frame | `sat_flare.comp` write; App reads back |

`satOrbitBuf`/`satTypeBuf`/`satVisibleBuf`/`satVisibleIdxBuf`/`satListBuf` are created by
`createSatBuffers()`, sized to the loaded roster — which is why `init()` builds the constellation
**before** `createDescriptors()`. `uploadSatOrbits()` bakes straight into a reused 64 MB staging
chunk (it used to hold two full-size copies — 1.3 GB at 10M) and `buildOrbits()` reserves the exact
total, so a 10M roster's startup no longer spikes host memory.

`mirrorNormalsBuf` (persistent per-satellite mirror lock/slew state) and the old per-frame
CPU-compacted `reflectorTargetsBuf` were both removed 2026-08-06 — see "Subsystem: TargetedReflector
/ Mirror Ground Targets" below. `sat_orbit.comp` now reads target data from a static
`reflectorTargetsECEFBuf` (uploaded once at target-generation time), and carries no persisted GPU
state of its own: every frame's TargetedReflector selection and orientation is a pure function of
that frame's push constants.

### Orbit rebake
`kOrbitRebakeDays = 7`. Each `GpuSatOrbit` bakes `u0 = fmod(orig_u0 + meanMot × epochT0, 2π)` so the shader only adds `meanMot × deltaT` where deltaT < 7×86400 s. `uploadSatOrbits()` auto-triggers in `recordCompute()` when `|simDayJ2000 - orbitEpochDay| >= 7`.

**That product is ~700 rad by day 7, and in plain float it was off by a median 60 m and up to
~770 m along-track** — invisible as a point from the ground, fatal for a mesh next to its own
sprite (Phase 4). `orbitPhase()` (`sat_orbit.comp`) now computes it as an exact two-float product:
`deltaT` arrives as `pc.deltaT` + `GpuSatTypeHeader::deltaTLo` (the low half of the CPU's double),
Dekker's two-product over a Veltkamp split gives `meanMot·dtHi` exactly, and 2π is subtracted as a
14-significant-bit `TWO_PI_A` + remainder so every step is exact. **It must stay `precise`** (SPIR-V
`NoContraction`, 26 decorations): a compiler that contracts or reassociates it silently loses
everything — and it deliberately does not use `fma()`, which Vulkan does not guarantee is fused.
Verified by float32 emulation over 200k satellites × random deltaT in 0-7 days: median 1.1 m, p99
6 m, max 9 m (the float32 floor of the final angle). The header grew 16 → 32 B for `deltaTLo`;
`kSatTypeArrayOffset` follows it automatically.

### simTime representation
Split into `simDayJ2000` (int64_t days) + `simSecInDay` (double, re-based to [0, 86400) each frame). Avoids accumulated float precision loss when a large J2000 base is added to a small per-frame delta. The shader receives `deltaT = float((dDays × 86400) + dSec)` where dDays < 7 (ensured by rebake).

### GpuSatOrbit layout (64 bytes, std430)
All plain floats/uints — no vec3 — so C++ struct packing matches GLSL std430 with no padding.
Must match `SatOrbit` in `sat_orbit.comp` exactly. Only genuinely per-satellite data belongs here —
anything that is constant per type goes in `GpuSatType`.
```
[ 0] raan, u0, R_sat, meanMot
[16] cosI, sinI, cosRaan, sinRaan
[32] tumbleRate, tumblePhase, tumbleAxisX, tumbleAxisY
[48] tumbleAxisZ, alignTerminator, typeIdx (uint), constIdx (uint)
```
`static_assert(sizeof(GpuSatOrbit) == 64)` — do not change field order without updating both structs.

The CPU's record (`SatOrbit`, 76 bytes, asserted: 1.5 million are kept) does not store `cosI .. sinRaan`: `uploadSatOrbits()` works
them out with the same `cosf` / `sinf` from the same `incl` / `raan` (0 for an `alignTerminator` plane), and is the only place that needs them.
**Formation ring members** (2026-10-06): `constIdx` carries `kGpuFormationBit` (0x80000000; the shader masks
the index with 31 for the enabled/highlight masks), the tumble slots hold the Clohessy-Wiltshire coefficients
(tumbleAxisX/Y/Z = formP, formQ, formK; tumbleRate/Phase 0), and the Tumble attitude law reads +Z for them —
the CPU's `SatOrbit` keeps its own (unused) tumble fields. `offsetof` asserts pin the slot positions. Since 2026-10-07 `constIdx`
bits 8-15 are the member's cluster size and 16-23 its slot in it (the formation merge, below).

### GpuSatType layout (416 bytes, std430) — `satTypeBuf`
One per `satTypes[]` entry, indexed by `GpuSatOrbit::typeIdx`, at `kSatTypeArrayOffset`: after a
176-byte `GpuSatTypeHeader` (`brightnessScale`, `mirrorBoost`, `occlusionFluxFloor`, `occlusionOn`,
`deltaTLo`, the mesh / formation / Kessler pool fields, and since 2026-10-20 the per-constellation
`constEnabled[8]` / `constHighlight[8]` bits, and since 2026-12-23 the view (`occViewR/U/F`: perf.md, part occlusion) —
rewritten every frame; `SatOrbitPC` is full) and the 448 KB `GpuEarthshineLut` (`earthLut` +
`earthShA/B/C` in the shader, written once by `createSatBuffers()`). Must match
`SatType`/`AttGroup`/`SatTypeBuf` in `sat_orbit.comp` (`offsetof` static_asserts guard the C++ side).
```
[ 0] baseColorR, baseColorG, baseColorB, crossSection
[16] specExp0, specExp1, w1, diffuse
[32] mirrorFrac, groupCount (uint), firstLobe (uint), lobeCount (uint — 0 = legacy path)
[48] surfNormalT0 (vec3, triad coords), surfGroup0 (uint)
[64] surfNormalT1 (vec3, triad coords), surfGroup1 (uint)
[80] groups[4] — GpuAttGroup, 64 B each:
     law, primaryTarget, secondaryTarget, jointMode (uint×4)
     jointAxisT (vec3), jointTarget (uint)
     jointVectorT (vec3), jointLimitRad
     jointAngleRad, parent (uint, 0xFFFFFFFF = root), pad×2
[336] originT[4] (vec4 — each group's rest hinge point, triad coords; Phase 3b)
[400] firstOccluder, occluderCount (uint), pad×2
```
Geometry-model lobes live in `satLobeBuf` (binding 8 of the `sat_orbit` set, host-coherent,
`GpuSatLobe` 64 B: normalT + group, area, diffArea, albedoD, f0, alpha2Mat, sampleFirst,
sampleCount, occluderMask, distribution, transmission, occluderMaskHi, pad), packed per type at `firstLobe`; their occluders and sample points in
`satOccluderBuf`/`satLobeSampleBuf` (bindings 9/10), `sampleFirst` rebased at upload.

### GpuSatVisible layout (32 bytes, std430)
A **compact list** entry: appended by `sat_orbit.comp`, finished in place by `sat_flare.comp`, read
by `sat_point.vert` and `flare_source.vert` via indirect draws.
```
[ 0] skyDir (vec3) + flareIntensity (float)  — ENU unit vector + intensity [0,1+]
[16] color (uint, packUnorm4x8), angularSize (float, sprite px), rangeM (float), pad
```
Between the two dispatches it is a **pre-photometry** record (culled satellites are not in the
list at all): each carries the raw flux, with `color` already eclipse-tinted (its ALPHA = the type's area fill,
`GpuSatType::meshFill`) and `angularSize` = +-(1 + the formation merge factor), negative for a highlighted
constellation (2026-10-07; it was -1 / 0). Highlight mode lights satellites normally and raises them to
at least `highlightFlare`; until 2026-09-24 it skipped the lighting and drew every one at that
~mag 5.4 dot, so highlighting a sunlit ISS made it FAINTER. After `sat_flare.comp`, a satellite below
`visThresh` stays in the list as a zero record. Stars and planets use the same record
(`rangeM` = 0, at infinity; `packVisibleColor()` on the CPU). **Phase 4 (2026-09-23):** the tint
was a `vec3`; packing it freed the slot for `rangeM`, which the point draws write as their depth
(see "Unified scene depth").

### The near list on a PC (2026-12-28; `phoneOrbitDispatch`, `sat_near.comp`; how it works: `web/MOBILE.md`)
- `sat_orbit.comp -DSAT_NEAR` works through a list of the satellites that can stand above the eye's horizon in the next 15 s, made in eight
  frames, up to an eye height of **100 km** (`kDesktopTop`); above it, the whole roster. The launch records and the Kessler pool go through
  whole beside it, the pool only while one of its records flies (`kPoolSpan_`). A PC takes one indirect dispatch; the short pieces are a phone's.
- `display.sat_near_list` false: the whole roster, everything, as before.
- **A dead formation member drifts from its place**, so the list holds every one that is dead. When the roster's death words change
  (`kesslerRecordUploads`: a kill, a rollback), `phoneNear_.stale` has a new list made; no frame is reused meanwhile.
- Measured (RTX 3070 Ti, 1600x900, 1x, interleaved, two runs each; `orbit_compute`, ms, whole roster / list): San Francisco at night from 2 m
  3.04, 3.06 / 2.56, 2.36; 90 km 3.42, 3.39 / 3.28, 3.18; 550 km 3.67, 3.66 / 3.79, 3.86; 5000 km and 300 km after the Fury: no difference. On
  the ground 162,000 are listed and 144,000 are visible: what is left is their light. Pictures with the clock stopped differ as two of the whole roster do.
- **Low's rest** (`display.sat_rest`): up to 1x the orbit pass, the flares and the city sprites run every second frame while the observer stands
  still under 100 km and a satellite 550 km up goes less than half a pixel a frame. The sky's own brightness (`easedH`: the naked-eye gate, the
  occlusion's flux floor) does not hold it off, nor do mirror beams. Measured at San Francisco at night: `orbit_compute` 2.60, 3.19 -> 1.72, 1.76 ms, the
  frame 8.26, 8.77 -> 7.79, 7.91. Harness: `state` -> `sat_frames` [worked out, rested]. **`set` makes the preset Custom**, so an A/B needs `preset Low` after it.

### GpuSatListHeader layout (80 bytes + the mesh candidates and the close-range lists) — `satListBuf`
```
[ 0] count                                        — append counter = list length
[ 4] dispatchX, dispatchY, dispatchZ              — VkDispatchIndirectCommand (sat_flare)
[16] vertexCount, instanceCount, firstVertex, firstInstance — VkDrawIndirectCommand (3 point draws)
[32] selected (GpuSatVisible)                     — selected satellite's final record, or zeros
[64] selectedRawFlux, selectedRangeM, selectedFound, pad — the selection's PRE-photometry values
                                                    (sat_flare.comp copies them before rewriting)
```
The `selected*` raw fields feed the **GPU-parity readout** (benchmarking M2): where `SatOrbitPC` is
built, `parityPending` records that dispatch's exact inputs (sim time, Sun, observer, tilt,
brightnessScale, mirrorBoost); next frame `updateSelectedPhotometry()` re-evaluates the selection with
`evalSatPhotometry()` at those inputs, shows the physical magnitude in the selection panel, and
computes the GPU−CPU gap (Δmag, a mismatch above `kParityWarnMag` = 0.02 is logged with a 120-frame
cooldown). The gap's readout line was dropped from the panel (2026-09-24): the check and its log
remain, the UI no longer shows it.
Legacy types are compared through the evaluator's `legacyFlux()` mirror (`LegacyReflectance`), in
their own display units. The gap is float-vs-double arithmetic. Until Phase 4 it was chiefly
`u0 + meanMot·deltaT` in float (median 60 m, up to ~770 m along-track by day 7 of a rebake); since
2026-09-23 `orbitPhase()` forms that product exactly (see "Orbit rebake"), leaving ~1 m median /
~9 m max from float32 rounding of the final angle and position.
Mirrored as `SatListBuf` in both `sat_orbit.comp` and `sat_flare.comp`; `offsetof` static_asserts
guard the C++ side.

**(2026-12-21) Entry 0 of the exact list is taken at any range: the followed satellite, or the one Track holds.**

**Close-range positions (2026-11-21, issue_20261121_160405 "satellites jitter around when you are up close").**
`sat_orbit.comp` forms a satellite's place relative to the eye as `satECI - pc.obsECI`: two floats of ~7e6 m, so the
difference carries the float floor above (1.1 m median, 9 m max), drawn anew every frame, whatever the range. That is
nothing at 500 km, a pixel at 2 km, and several degrees for the satellite the camera rides 11 m from: on a tier
that draws no mesh in its place (Planetarium when the report was taken, Potato since) the followed satellite's
point jumped 59 px mean / 149 max between frames over a 175 x 108 px patch (the report's view, 50-degree field,
1009 px high; range 10.6-11.4 m on the GPU against 11.255 m). The camera itself is steady against the object (`follow log`: the offset changes 3e-11 of
itself a frame, the view 2e-6 deg). So the header's tail carries the CPU's answer:
```
[84]    nearCandCount                 — atomic counter (reset with the header: it replaced a pad word)
[96 + 16 x 1024]  nearCand[256]       — the satellites this dispatch found within nearRadiusM of the eye
[...]   nearExactCount, nearRadiusM, pad x 2
[...]   nearSat[128], nearRel[128]    — satellite index; satellite - eye, ECI, metres (vec4)
```
Every satellite within `nearRadiusM` (20 km: the float floor is 0.07 px there at a 50-degree field) is appended to
`nearCand`. Next frame, where `SatOrbitPC` is built, the CPU evaluates the nearest 128 of that list, and always the
followed satellite (it never waits for the list), with `satOrbitStateAt(orbitElemsOf(...))` at THIS frame's time,
relative to the eye the meshes are drawn from (`parityPending.eyeEci`: `followObsEcef` while following, else
`normalize(obsDir) x obsEyeRadiusM()`, in double), and writes the vectors with `vkCmdUpdateBuffer` before the
dispatch. The shader takes a listed satellite's vector in place of its own subtraction: one frame of lag in WHICH
satellites, none in WHERE, the mesh hand-off's rule. Taken only when it agrees with the float result to 20 m, so a
launch record the CPU flies off its written Kepler orbit (launches.md, "never draws from the written record") keeps
its record's place. When more than 192 satellites are inside the radius the CPU shrinks it by 20% a frame (which 256
the list holds would be the append order's accident) and relaxes it back at 5% a frame under 85. The followed
satellite's point now stays put in the same view (0.00 px between frames on Potato, at 1x and 10x; the GPU's
direction 1.3e-6 deg = 4e-5 px from the CPU's; `qa/waves/20261121/evidence/c03/`), and a point and its mesh agree
to the float precision of the relative vector (~1e-6 m at 11 m) instead of ~1 m. A stationary observer tracking a
satellite 588 km away sees no change (the list is empty there): 0.0001 px mean between frames at 1x, 0.005 at 10x.
The report's tier, Planetarium, has drawn the models themselves since the same day (satellites.md, "Meshes on
Planetarium"), which the CPU always placed; the points this serves are those with no mesh: Potato, a type with no
model, a model still under the mesh fade-in size (a 3 m satellite at 2 km was a pixel of jitter).
The parity check's CPU side takes the same eye (`in.obsEci = pin.eyeEci`; with the float eye it read 0.03 mag off
at 11 m) and the inputs of the dispatch whose header was read back: every dispatch tags its header
(`selectedPad` = `parityFrameId`) and `parityRing[8]` keeps the inputs by tag. The readback is slotted (two frames
old with two frames in flight); paired with "the last dispatch", the ranges and directions differed by a frame of
the satellite's motion (0.012 deg at 1x for a pass at 588 km, ten times that at 10x).
Harness: `state` -> `satellites.near_listed` / `near_exact` / `near_radius_m`, and `selection.gpu_dir_err_deg` (the
angle between the GPU's drawn direction of the selection and the CPU's, same eye and instant; for a satellite drawn
as a mesh the GPU's direction is its sprite's, moved to the Sun's glint on the model, so it reads that offset).
`static_assert(sizeof(GpuSatVisible) == 32)`

### Push constants

**SatOrbitPC** (128 bytes) — sat_orbit.comp:
```
enuX (vec4), enuY (vec4), enuZ (vec4)  — ECI→ENU basis, offsets 0/16/32
sunDirECI (vec3), deltaT (float)       — offset 48/60
obsECI (vec3), satCount (uint)         — offset 64/76
padMask0, padMask1 (uint; the old highlight / enabled masks, 2026-10-20: GpuSatTypeHeader), simDt (float), elevCutoff (float) — offset 80/84/88/92
beamGain (float), reflectorLockWindowS (float), targetCount (uint),
minBeamElevSin (float)                 — offsets 96/100/104/108
gmstNow (float), windowFrac (float), mirrorMaxRateDegPerSec (float), pad2 — offset 112/116/120,
padded to 128
```
2026-08-06 reversibility rework repurposed the fields at offset 100-124 in place (same total size,
no growth): `mirrorSlewDegPerSec` → `reflectorLockWindowS` (a duration instead of a rate — see
below), `activeTargetCount` → `targetCount` (now the full loaded count, not a per-frame
night-side-compacted subset), `mirrorSnap` → `gmstNow` (current-frame GMST, for rotating a target's
static ECEF entry to its live ECI position), `minBeamElevSinRelease` → `windowFrac` (fractional
position within the current lock window, `fract(simTimeAbs / reflectorLockWindowS)`), and (same-day
follow-up) `pad1` → `mirrorMaxRateDegPerSec` — a real angular-rate cap, added once the original
fixed-fraction-of-window crossfade turned out to read as satellites snapping to target (it only
covered one of several transition cases and wasn't derived from actual angular distance — see
"Orientation" below). All of `deltaT`, `gmstNow`, and `windowFrac` are pure functions of absolute
sim time, computed on the CPU in double precision and narrowed to float only after the relevant
periodic reduction — so `sat_orbit.comp` can extrapolate exactly to a lock window's start instant
(see below) with no persisted GPU state anywhere in the pipeline.

**SatFlarePC** (128 bytes) — sat_flare.comp:
```
enuX (vec4), enuY (vec4), enuZ (vec4)  — offsets 0/16/32
sunDirECI (vec3), satCount (uint)      — offset 48/60
obsECI (vec3), selectedSatIdx (uint)  — offset 64/76
pad3, daySuppression, pad4, visThresh, highlightFlare,
extinctionCoeff, moonSuppression, pad0 — offsets 80–108
moonDirECI (vec3), sunRefIntensity     — offset 112/124
```
`pad3`/`pad4` were `brightnessScale`/`mirrorBoost` until the lighting overhaul's Phase 1 moved the
reflectance model into `sat_orbit.comp`; offset 76 was `elevCutoff`, then a pad, and since Phase 1b
is `selectedSatIdx` (`UINT32_MAX` = none).
`pad2` was `lightPollution` — superseded (session 26) by the directional `lightDomeBuf` SSBO
(binding 3 in the sat_flare.comp descriptor set, 8 floats, host-visible/mapped), which doesn't
need push-constant space. See "Subsystem: Light Pollution Dome" below.

**SatDrawPC** (128 bytes) — `sat_sky.vert`/`.frag` (+ `_lite`/`_minimal`) via `skyBgPipeLayout`:
```
skyView (mat4)                          — offset 0
fovYRad, aspect, gmst, waveTime         — offsets 64/68/72/76
sunDirENU (vec4) — xyz=dir, w=sin(el)  — offset 80
moonDirENU (vec4) — xyz=dir, w=illum   — offset 96
obsECEFDir (vec4) — xyz=ECEF, w=obsHeightOffset — offset 112
```
Exactly the 128-byte `maxPushConstantsSize` floor (oldest AMD integrated parts). Everything that
used to trail past offset 128 — `debugDisableMask`, `screenSizePx`, `skyGlareVisibility`, the four
`beam*` scalars, `mwSuppressEased` — was per-frame-uniform and moved into the **CloudParams UBO**
(`cloud_params.glsl` / `GpuCloudParams` "Push-constant relief" block): `sat_sky.frag` reads them as
`cloud.dbgDisableMask` / `vec2(cloud.skyScreenW, cloud.skyScreenH)` / `cloud.skyGlareVisibility` /
`cloud.beam*` / `cloud.mwSuppressEased`. `buildSkyDrawPC()` fills it.

**PointDrawPC** (128 bytes) — `sat_point.vert`/`.frag` (`drawPipeLayout`) + `star_point.vert`/`.frag`
(`starPipeLayout`, also planets):
```
skyView (mat4)                          — offset 0
fovYRad, aspect, waveTime, noTwinkle    — offsets 64/68/72/76
moonDirENU (vec4)                       — offset 80
obsECEFDir (vec4) — w=obsHeightOffset   — offset 96
screenSizePx (vec2)                     — offset 112   (always ctx.swapExtent — point draws never scale)
debugDisableMask (uint)                 — offset 120   (only sat_point.frag's knockout bit 4096)
manualTerrainTest (float)               — offset 124   (1 at renderScale < 1)
```
Split from `SatDrawPC` so both point pipeline layouts fit 128 bytes while still carrying the two
per-draw flags that genuinely can't be frame-UBO'd: `noTwinkle`=1 on the planet draw, and
`manualTerrainTest`=1 when the frame's depth attachment holds no terrain (`renderScale < 1` without sky TAA; the
comets' tail pass reads it from the same struct).
`buildPointDrawPC()` fills it; callers set the two flags. Each point shader declares only the
prefix it reads.

---

## Subsystem: TargetedReflector / Mirror Ground Targets

Mirrors in `TargetedReflector` mode aim at a ground target chosen by each satellite. All
per-satellite selection and orientation computation runs in `sat_orbit.comp`.

**2026-08-06 reversibility rework.** The previous design (lock + acquire/release hysteresis in
`mirrorNormalsBuf`, rate-limited slew integrated frame-by-frame) was persistent, history-dependent
GPU state: which target a satellite held and how far its mirror had slewed toward it were both a
function of the *sequence of frames* used to reach the current sim time, not of that sim time
alone. Playing forward to an instant and reaching the same instant by reversing time therefore
accumulated different lock/slew histories and could show different satellite/target pairings —
structural, not a tunable-away bug, since hysteresis is deliberately not time-symmetric. Separately,
the per-(satellite,target) preference hash (`hash11(float) `on a large combined index) silently
collapsed to a constant `0.0` for every candidate once a satellite's global dispatch index exceeded
~15,000 float32 mantissa range — Reflect Orbital satellites sit at index ~57,000+ given the
constellation upload order, so EVERY score was tied and argmax degenerated to "first eligible
candidate in scan order," meaning only the lowest-original-index site among a satellite's
simultaneously-eligible set ever won and other co-eligible sites were never picked.

Both are fixed together: `mirrorNormalsBuf` and the old per-frame CPU-compacted
`reflectorTargetsBuf` are gone. TargetedReflector selection and orientation are now pure functions
of the current frame's push constants (themselves pure functions of absolute sim time), so forward
and reverse playback of the same instant produce bit-identical results, and the hash is an
all-integer mix (`pairScore`, `sat_orbit.comp`) immune to magnitude collapse.

### Target generation (once at init) — S1, RELEASE_v1_1_PLAN.md
`SatelliteSim::loadReflectorTargets()` reads `reflector_targets.json` (next to the exe, moddable
exactly like `constellations.json`) — a hand-curated list of ~50 real, publicly-known solar
installations (`{name, lat, lon, capacity_mw}`), with the first entry flagged
`"observer_spawn": true` at the exact fixed spawn point (67°S, 67°W — see "Fixed Simulation
State"). Falls back to `generateReflectorTargetsRandomFallback()` (uniformly-random ECEF points,
still with a real fixed entry at index 0 for the observer-spawn pin) if the file is missing,
malformed, or empty. `kNumReflectorTargets = 201` is a **capacity** (buffer sizing), not the real
count — `reflectorTargetCount` (≤ capacity) holds how many actually loaded.
`reflectorObserverSpawnIdx` records which loaded index is the pin (informational/logging).

Per-target ground radius (`reflectorTargetsRadiusM[]`, real terrain elevation via a 3×3-max
`earthElevCpu` lookup) is computed by the shared `computeReflectorTargetElevationRadius(ti)`
helper — used by both the JSON path and the fallback. Both xyz (unit ECEF direction) and this
radius are uploaded ONCE, at generation time, into `reflectorTargetsECEFBuf` (host-visible,
`vec4` per target: xyz=ECEF dir, w=radius) — read by `sat_orbit.comp` for TargetedReflector target
search. There is no per-frame CPU rotation step any more; `sat_orbit.comp` rotates ECEF→ECI itself,
on demand, for whichever instant it needs (see below).

### Target kinds and solar PV parks (2026-10-02)

Every target carries a `"kind"`: `solar` (59 PV parks, Casa Grande included), `agriculture` (the Iowa
agrivoltaics point), `daylight` (the seven "polar illumination" towns) or `none` (the spawn pin);
`reflectorKind[]`. A file without it is inferred from the name and `capacity_mw`, so old and modded
lists still load. Only `solar` changes anything so far: the park is drawn on the terrain.
- **The Mississippi Delta point is `solar`** (`area_km2` 6, no capacity; 2026-11-24): it is the busiest beam
  site ~55 km east of the opening's vantage (`kIntroStart*`), the first reflector site a player sees, so its
  beam lands on panels. Its name still says agrivoltaics: panels over farmland.
- **Data:** area = `capacity_mw` x 2.2 ha/MW (or `"area_km2"`), mount = single-axis N-S trackers in the
  Americas, India and Australia, fixed tilt facing the equator elsewhere (or `"mount"`). Ivanpah, Noor
  Ouarzazate and Cerro Dominador carry `"tech": "csp"` and are still drawn as PV.
- **CPU (`fillSolarSites`, end of the beam readback):** the 8 nearest solar sites within 2500 km, in
  double, as `GpuSolarSite` (80 B) appended to `GpuGroundBeams` (`solarCount` = the old pad0) — no new
  binding (`sat_sky.frag` is at its sampled-image floor and has many SSBOs). The centre is relative to
  the observer's SEA-LEVEL point, the frame of `terrainQ`, so the shader's difference is float-exact and
  the rows are world-fixed. Trackers turn toward the Sun while it is up at the site, else toward the
  strongest beam landing on the park, else stow flat, eased over ~8 s, clamped +-55 deg.
- **Shader (`solarSiteAt`, before the farm block, which gives way inside a park's plots):** plots of
  4 x 4 blocks in or out of a wobbly outline, blocks of whole rows with 6-m roads, rows and segments as
  exactly box-filtered pulse trains (`solarPulseCover`: no aliasing at any footprint, a dark patch from
  orbit). Coverage is AS SEEN: a panel of width W tilted to n covers W |nz + nx dx/dz| of ground along the
  view (viewed across the rows the panels hide the ground), and casts the same projection along the Sun
  as shadow. Glass (`solarGlint`, Beckmann + Schlick F0 0.03 + Smith, the sea glint's form): sky
  reflection and Sun glint in the terrain lighting; in the ground-spot loop each beam's light
  (`GpuGroundBeam::dirOct`, the old pad0: ground -> satellite, octahedral snorm16) glints off the panels,
  and the spot's diffuse light now follows the surface's brightness (`solarDiffK`; it was the same on
  every surface). Seen from the mirror direction, each beam's glint lands on other rows, so the park
  shows the ring of beam satellites as a glitter band. Per-row tilt jitter +-1.5 deg; unresolved, it
  widens the lobe. Backs are a grey backsheet with no glass reflection. Debug view 27 (`debugview
  solar`): R coverage, G park ground, B normal east. Setting `clouds.solar_arrays` (bool, no UI yet).
  Cost within noise (harness `perf`, Topaz from 800 m). `scripts/solar_parks.satcmd`.
- **Rooftop PV where a park overlaps a city (2026-10-03):** the site evaluation runs BEFORE the city
  day pattern. With the city's presence `solarUrbanK` (cityLum, after the terrain limit), ground blocks
  drop out block by block (a hash per block below urbanK) and the park's smooth radial density
  (`radK`) x urbanK goes to the city pattern as `gCityPvK` (globals beside `gCityViewE`). `cityDayGrid`
  then puts panels on its own roofs, per lot by hash: commercial / perimeter / slab roofs rows of tilted
  panels at a 2.2-m pitch over most of the roof, houses one array on one slope, off-centre. It writes
  `gCityPvCov` (footprint-filtered; expectation `kCityPvMean` x K once unresolved, so it holds to orbit)
  plus a per-roof tilt jitter; after the farms the panels darken the albedo and join the park's glass
  (normal ~15 deg toward the equator, +-8 deg per roof; a broad lobe when unresolved). Reference: the
  user's Odessa snapshot (Roadrunner's coordinates sit on the city; the real plant is in Upton County).
  Cost within noise there.
- **The ground under the beams (2026-11-24):** lit from the beam light volume (`docs/subsystems/clouds.md`, "The beam
  light volume"), as the Sun lights it; the spot loop below now runs only for solar parks' panel glints, or with
  `clouds_v2.beam_volume` 0.
- **Ground spots land on the target's ground (fixed the same day):** the CPU traced every beam to the
  sea-level sphere, so a beam arriving at 11-20 deg on a site 1.7 km up (Villanueva) lit the ground ~5 km
  past it. The ground spot and the cloud lights now intersect the sphere of the target's own radius
  (`reflectorTargetsRadiusM` minus its 75-m margin). The sky shafts still end at R_EARTH.

### The reflector-site census (2026-11-24)
The main orbit dispatch resolves a mirror's target only for satellites past the observer-horizon cull, so `beamSiteConverged`
(the beam readback) counts the LOCAL beams. The Missions window's Reflectors tab needs every lit site on Earth, so
`sat_orbit.comp` is compiled a second time with `-DSAT_CENSUS` (`sat_orbit_census.comp.spv`, CMakeLists.txt; the normal
SPV is byte-identical). Its `main` walks the roster range holding site-aiming types (`censusFirst..censusEnd`, found on
the CPU with `attUsesGroundSite`), skips dead / unflown / disabled mirrors exactly as `processSatellite` does, runs
`findWinner` at the mirror's own lock-window start, drops mirrors in the umbra (the beam's `litFactor > 0`), and
`atomicAdd`s per site the count and the site->mirror ECEF direction x1024. Set 0 is `orbitDescSet` as bound for the
orbit dispatch, set 1 the census buffer; same push constants (`recordReflectorCensus`, right after the orbit dispatch).
It runs only while asked (`reflectorCensusWant`: the tab drawn, `missions reflectors`) and is read back by the
frames-in-flight readback two frames later (`reflectorCensusCollect` -> `rsRows`, busiest first, with the mean beam's
azimuth / elevation from the site and the Sun's elevation there).
- **Exact:** at the Arkansas report view (2036-11-25T23:15:48Z) the census counts 126 mirrors at the Mississippi
  Delta site and `beams` 126 converged there; after a Watch to Cerro Dominador both say 163. Sites far from the
  observer count more in the census than in `beams` (their mirrors are below the observer's horizon), the point of it.
- **Cost:** 5000 mirrors x 201 targets: not measurable (3070 Ti, 1600x900: GPU 27.70 +- 0.33 ms tab closed vs
  27.78 +- 0.23 open, 3 reps, the window's own drawing included).
- **The Watch** (one button per row, `reflectorSiteWatch`): 1x, the observer on the ground 15 km from the site,
  side-on to the mean beam (bearing = beam azimuth + 90 deg), looking at the air 1.5 km over the site, FOV >= 60.
- **Under the Sun's Fury** (2026-11-24, issue_20261124_194453; 95% since 2026-11-25): the storm takes 95% of the
  site-aiming mirrors out of control over its main phase (`kFuryMirrorLossP`, kessler.md "Reflect Orbital mirrors under
  the Fury"); a dead mirror resolves no target (`usesSite` needs `!deadNow`) and writes no ReflectBeam, so it has no
  ground spot, no cloud light, no shaft and no light-volume beam, and the census skips it: every site's beam count falls
  to ~1/20 (Nuuk at the report's instant 17 vs 356 with the scenario off) and the sky keeps the lost mirrors only as
  tumbling glints (the flare photometry of their tumbling attitude).
- **How a site's light scales with its mirrors (updated 2026-12-06 Reflect Orbital audit).** One beam's TOA irradiance,
  in Suns, is E = A F cos(i) lit / (pi R^2), R = sqrt(A / pi) + slant x tan(0.2665 deg) (sat_orbit.comp `intensity` =
  1361 A F cos(i) beamGain lit; every consumer divides by 1361 beamGain, `cv2.beam.w`). The 55 m quad-sail model has
  A = 2819.3 m^2 (`crossSectionM2`) and F = 0.90 (`mirror` preset, matching Reflect Orbital's measured ~90% vapor-deposited
  Al film) in 600-625 km dawn-dusk SSO (`constellations.json`, `raan_spread_deg` 18 deg covering ~2 h post-sunset /
  pre-sunrise while staying inside the ~24 deg sunlit terminator limit; ~5.6-5.9 km nadir spots, matching FCC
  SAT-LOA-20250701-00129 / Everyday Astronaut / Kocifaj et al. 2026 `arXiv:2608.06433`). `cloud_v2_beamvol.comp` multiplies
  each beam's irradiance by clear-air incoming transmittance `bvAirTransmit(sinEl, h)` (Rozenberg airmass, matching
  `common.glsl`'s Rayleigh + aerosol optical depths), narrows upper-air shafts above 15.5 km along the ~612 km cone
  (`1 / fCone^2`), and tints shafts, clouds and ground with luminance-normalized Rayleigh reddening `bvAirTint(sinEl, h)`
  (warm amber at low elevation, neutral white at zenith). The radial profile `bvDisk`/`beamDisk` is an energy-conserving
  limb-darkened solar disk softened over 0.68..1.12 R (peak 1.40x, flat-topped core), and uncovered ground spots
  (`sat_sky.frag`) project perpendicular to `toSat` for the real 1/sin(elev) ground ellipse. Display brightness scales per
  SITE using `bvSiteScale(E_site)` (`beam_vol_warp.glsl`: `(1 + 0.3269 E_site^-0.75) / 280`, matching `bvDisplayE(E, gain)
  = (gain/280) * (E + 0.3269 E^0.25)`; the eye's frames only, see "The eye's display mapping" below) inside
  `cloud_v2_beamvol.comp` `kMode 2` GATHER and `kMode 3` upper shafts (`bvSites[s].az.w`), drawing a single 55 m mirror
  (~5.7e-5 Suns) at ~0.028 display Suns (~2.2x `moonGain`) and 84 converged mirrors (1.7e-3 Suns) at ~0.068, without
  compressing post-shadow/post-disk irradiance: cloud shadows (`exp(-od)`)
  and `bvDisk` edges stay strictly linear across clouds, terrain, sea, and shafts (including `15.5-60 km` upper-air columns).
  Near-cloud handoff `kBvNearM` is `600 m` (~2 z-cells) paired with 3 jittered steps (`100/200/300 m`, `detailAmt` on step 0,
  ice shadow `0.8`) and backed by `bvLightTex.y` (`Efull` -> `odVolNear`), eliminating bright/splotchy undersides on
  `skipL`/`deepL` samples (`issue_20261206_150644`); `D` is weighted by shadowed irradiance, and `beamFinish` adds subtle
  beam-lit blue Rayleigh air fill + ground bounce proportional to `Efull`. Bright beam-lit night scenes within 200-350 km
  of an active box enable `readExposureMeter()` stop-down (`autoExposureEV <= 0`, `issue_20261206_205648`), keeping cloud
  tops detailed in AgX and naturally dimming city lights/stars; very dark atmospheric scenes (`meterMeanLum < 0.012` linear,
  below `40-100 km`, no bright satellite or clipping) allow gentle upward dark-adaptation (`autoExposureEV` up to
  `+1.5 EV * cv2AutoExposure`, `issue_20261206_215137`), lifting twilight sky, airglow, skyglow, Milky Way, and stars
  cohesively through `globalExposureEV()`. The shaft volume (`kBvShX x kBvShY x kBvShZ = 320 x 180 x 64`) distributes
  upper-air columns `U` across their actual depth span `[tU0, tU1]`, steps up to `16` times/slice (`<= 500 m`) inside
  boxes, and `beamShafts` writes the true 3D distance to the nearest illuminated site into `tShaft` so
  `cloud_v2_resolve.comp` reprojects distant beam columns without parallax stepping (`issue_20261206_214435`). The 16-sector
  `beamGlowDome` accumulates per-beam raw skyglow via fixed-point `atomicAdd` (x4096) in `sat_orbit.comp`
  (`kBeamDomeScale = 5e-5`, `kBeamDomeRangeM = 80 km`), splitting linearly across adjacent sector centers
  (`secF = az * (16 / TWO_PI) - 0.5`) so moving around a site never jumps across 22.5-deg boundaries
  (`issue_20261206_221629`). Its skyglow gates the Schaefer/Garstang NELM map (`gridLim` in `updateStars()`, with near-site
  isotropic scatter `exp(-d / 12 km)`), Milky Way (`sat_sky.frag`), planets (`updatePlanets()`), and satellites
  (`sat_flare.comp`, weighted by `1 - gateW` so `skyGateGrid` is never double-counted); all consumers fade tropospheric beam
  scatter out over `10-25 km` observer altitude (`beamAtmFrac`) and hug low elevation (`elevFalloff^2`), preventing
  high-altitude views from carving an empty vertical chasm through constellations while keeping ground-level blue beam
  corridors star-free. Sites beyond the 60 km
  shaft geometric horizon (+150 km margin) are culled from the 4 volume slots so `bvShT1` is not stretched to ~5,000 km;
  ocean pixels under a box add a Beckmann beam glitter lobe, and uncovered `GroundBeamsBuf` spots shade terrain albedo and
  slope normal. A site's rank for a light-volume box is sum(E) / (1 + (d / 150 km)^2), x 1000 within 50 km of the eye ("Which sites
  get a box" below); outside the 4 boxes `GroundBeamsBuf`
  (256 entries, with CPU `tAir * sinElev` and major-axis ellipse `cutoffSq`) carries it.
- **The eye's display mapping, and what the sensor reads (2026-12-16, `issue_20261215_194909`,
  `issue_20261207_195556`, `issue_20261216_181409`).** The beams' light exists in two scales. PHYSICAL: Suns, as above. DISPLAY: what the eye's
  frames draw, D(E) = E + 0.3269 * E * (E + 2.5e-6)^-0.75 display Suns at "Beam light on cloud" 280
  (`bvDisplayE`, `kBvEyeKnee = 2.5e-6` Suns = 1 full Moon): a power law through the eye's own Moon with a smooth linear
  roll-off below full-Moon irradiance so faint/dying beams fade cleanly to zero (scale capped at 5200x instead of
  58,133x at the old `1e-7` clamp, which kept dying clusters glowing at half-moonlight). Above moonlight each 10x of
  light is ~1.78x on the display, monotonic at every count (1..84 mirrors stay within 0.1-3.2% of the pure power law):
  one mirror 0.0276 (2.1x the Moon's light), 5 mirrors (2.7e-4) 0.0419, 16 (7.4e-4) 0.0545, 84 (1.7e-3, ~200 lux)
  0.0680 = 0.76x noon after the night exposure (x 20 against the day's 1.8). It replaced the 2026-12-06 knee E + 0.65 E / (E + 0.0010), which drew 5 mirrors
  at 0.137 (x 20 = 2.7, above noon) and went flat past ~17 mirrors. Measured at issue 194909's shots (Kamuthi, 2 / 16 /
  84 beams on the site; the HUD's 1 / 150 / 362 are the constellation's totals), ground under the observer in the
  eye's u: 2.04e-2 / 8.82e-2 / 1.16e-1 before, 1.16e-2 / 1.79e-2 / 1.98e-2 now; the eye meter's mean 0.120 / 0.412
  (2 % clipped) / 0.526 (auto -0.5 EV, 8.7 % clipped) before, 0.070 / 0.138 / 0.271 (auto 0, 4.1 %) now. A dark site
  with no beams is unchanged (Mauna Kea: zenith 3.24e-4 u, ground 1.635e-3 u, auto +0.5 EV). The auto exposure's range
  ([-3, +0.5] EV) is unchanged: it never went under -0.5 EV in these scenes.
  - Who carries which scale. The light volume is baked WITH the display scale in the eye's frames and without it in the
    sensor's physical render (`cloud.sensorSkyTint[0].w > 1.5`), so the march, the reflection and the resolve read one
    convention (the march's SPIR-V is unchanged). The ground header's `cv2BvHdr[s * 4 + 1].w` is the scale the frame's
    gather used (`bvSiteScale(E_site)`, or 1): `bvGroundLight` (sat_sky.frag) returns the display irradiance and, as
    `Ep`, the physical one (divided by it). The CPU's `bvSiteScaleCpu` (SatelliteSim.h, == the GLSL) gives every
    `GpuGroundBeam` its site's scale (`dispK`: the box's `az.w` when boxed, else the site's summed E) and its own
    irradiance (`eTop` = A F cos(i) / (pi R^2)); the struct is 40 bytes.
  - On the two frames after the gain set changes between the eye's and the sensor's (an exposure's scene render, the
    meter's), the gather bakes every z block instead of alternate ones (`cv2BvGainFlipNow`, + 0.25 on
    `sensorSkyTint[0].w`): a block left from the other set would be ~600x off against the header's scale.
  - Sites beyond the 4 boxes (`GroundBeamsBuf`, the first `groundBeamPad1` entries). The spot's irradiance is physical:
    `w x cv2.beam.w x invFootprintSq / pi x disk` (w = intensity x the fades x the cloud's shadow x tAir x sin(el)).
    The eye draws it x `dispK` x `cv2.beam.z`, as a boxed site, so a site keeps its brightness when it wins or loses a
    box; the sensor's physical render x G; Live View as it is, in u. It was `4e-8 x 2 x w x beamSkyGlowGain / 0.05`:
    no 1 / (pi R^2), ~2.4x the physical for a 3.4 km spot, and no pre-gain in the sensor's render, where the spot was
    simply absent. Copper Mountain (site 21) seen unboxed from 250 km over Solar Star, plateau over background: physical
    3.9e-9 u (= the background) -> 5.2e-5 u; eye 1.5e-4 u -> 5.2e-3 u; the same site boxed from overhead 7.9e-5 u
    physical, eye 4.2e-2 -> 9.6e-3 u (eye / physical 122 boxed, 100 unboxed, the slant path's fades between them). A
    solar park's glass glint keeps the old eye scale (a look: at the display scale one mirror's glint would be ~150x
    what it has been) and is the physical irradiance x the lobe in the sensor's render.
  - Physical check (the sensor's render, clouds off, top-down from 60 km over Kamuthi, night / noon ratio per pixel
    summed over the spot): the ground's light is 0.995 to 1.03x sum(E_i pi R_i^2 T_i) for 2 beams and 0.99 to 1.03x for
    16 (T = 1 .. 0.8 per air mass, direct light only), 16 / 2 beams = 7.94 against 7.80. The spot's centre is 1.29x
    its mean (`bvDisk`).
  - fp16 (the volumes are RGBA16F, E x `kBvScale` 1024): one mirror's peak is 0.058 physical / 0.104 display, 500
    mirrors 30.7 / 0.61; the smallest normal value is 6e-8 Suns physical and the largest 64. The shaft volume holds
    in-scatter, E x the slice's scattering: ~3e-5 for one mirror in a 500 m slice at sea level, in fp16's subnormals
    (steps of 6e-8: ~500 levels at the core, a dozen at 30 km) in either scale.
  - Which sites get a box, and how a box changes hands (2026-12-16, `issue_20261207_195556` "Site beam lighting
    collapse", `issue_20261203_192945`; `SatelliteSim.cpp` "The beam light volume's sites"). The rank is
    sum(E) x near / (1 + (d / 150 km)^2), near = 1000^(1 - smoothstep(50 km, 100 km, d)), d the eye's distance to the
    site: x 1000 inside 50 km, x 1 from 100 km, eased in the exponent so no site sits on a cliff. The site the eye is
    at holds a box while it has one lit beam (one low beam of 5e-6 Suns x 1000 outranks 80 mirrors 150 km away); from
    100 km on, and from orbit, the ranking is the old one. A site keeps its slot while among the best 8; one of the
    best 4 without a box claims the slot of the weakest holder outside them when it outscores it 1.25x
    (issue_20261124_185832), and keeps the claim while it is ahead at all (1x), so a pair near 1.25x does not hover.
    - The handover is a fade, on the CPU (`bvSlotFade`, no shader or struct change): the holder's share falls to 0
      over 1 s of frame time (smoothstep), the slot is then baked whole for the claimant (`cv2BvFullBake`), whose share
      rises over 0.5 s. The share multiplies each beam's E in `GpuBeamVolBeam.g.w`: the bake is linear in it, so
      the box's light in the air, on cloud and on the ground follows; the site's sum `az.w` stays whole (it is the
      display scale). The ground keeps its light: each `GpuGroundBeam` of a fading site stays behind `pad1` with
      weight x share (the solar parks' glint reads every entry) and gets a copy in front of `pad1` with weight x
      (1 - share) and `eTop` 0 (Live View's beam estimate counts it once); with the list full (256) the copy is
      dropped. If the claim lapses the holder fades back in. A holder with no lit beam left frees its slot at once.
      A jump of the eye (more than 20 km in a frame: a bookmark, a report's view, `observer`; and the first frame)
      is a cut: no fade on that frame and the 8 after it (the beams are a readback 2 frames old). `wait settle`
      runs 0.5-s frames, so a settled harness view is never mid-fade; `beams vol` reports each beam's E x the share
      (sum of the beams' E / `E_sum` = the share).
    - What it fixed. The report's trail is a fixed camera at Solar Star (Mojave) with the sim time scrubbed forward to
      about +182 s (02:14:39Z) and back, at up to 60 sim-seconds per path second. The site's beams thin out as the
      mirrors serving it hand over (11 beams, sum(E) 2.3e-4 Suns at 02:12:59; 4-5 beams, all 19-26 deg up, 3.9e-5 at
      02:13:44; 2 at 02:14:39), its old rank sum(E) / (1 + (d / 150 km)^2) fell to 3.9e-5, and site 21, 329 km away
      with 4-8 high beams (sum(E) 2.9e-4 to 4.5e-4, rank 5.0e-5 to 7.7e-5), took slot 1 in one frame; a site without
      a box keeps its ground spot and has nothing in the air below 15.5 km. Played (`path play`, 360 frames, every
      frame of 100-160 captured): the frame mean fell from 64 to 37 of 255 in one frame at frame 120, stayed 36-40
      to frame 130 and came back in two steps; now the lowest of frames 100-160 is 59.0 (where the site has 2 beams
      left: the light really is less) and the largest frame-to-frame step is 4.4 (26.4 before). Stepped at 6 frames
      per 12 sim-seconds the site was unboxed on 2 of 17 steps with a hard-edged trapezoid in the sky (a lit one, 8.5
      levels at its edge, then a dark one, -4.9: the cloud targets' history a few frames behind the light); now slot 0
      is site 19 on every step. issue_20261203_192945 (Ivanpah, 2 beams, 24 km from the eye at 20 km up; Springbok, 1
      beam, 9 km): both sites were unboxed, the four boxes on sites 43-431 km away, and had a ground spot but no
      shaft; both hold a box now.
    - Measured on the handover that remains (two far sites: the eye 150 km above Solar Star, the same time scrub):
      60% of the site's blue air light went in one frame (its 60 x 60 px patch, blue of 255: 26.7 -> 22.2, the rest
      over six more frames of the cloud targets' history) and now falls over the fade (10% to 90% of the fall in 19
      frames at 30 fps), the ground under it level throughout (red 41-46 in both builds). The detour of
      issue_20261124_185832 still gives the boxes back: from the Midwest (40.8 N 87.5 W; slots 28 / 29 / 27 / 31) the
      Delta site 32 gets a box on a jump to the reporter's view (at once) and on a 6-s flight there (site 28 fading
      at share 0.40 as the flight ends, gone 45 frames later). Cost: `cpu_ms.beam_readback` 0.088 ms before and
      0.086 / 0.099 after (two launches each, 8 reps), GPU total 9.58 -> 9.65 ms at the trail's view (inside the
      spread between launches; no dispatch changed).
    - Not covered / follow-up (`issue_20261216_181409`): when a boxed site's last on-site beam goes out (`rk < 0`),
      its box slot frees at once and its lingering `trackedClusters` are retired (and matching already-emitted
      `cloudLights.entries[]` zeroed that frame); likewise unfed clusters are retired on `bvSlotFade <= 0` or a >20 km
      eye jump. Without this, dead clusters that had been masked by `bvSiteAt()` while the box lived unmasked all at
      once when the box closed, appearing as floating detached blue blobs at 15.5 km altitude (`sLo = kBvZ1 / sinE`).
      Unboxed upper-air shafts (`cloud_v2_beamvol.comp` `kMode 3`) also feather smoothly across 15.5-21.5 km
      (`smoothstep(kBvZ1, kBvZ1 + 6000.0, hM)`). In the same pass, `cloud_v2_beamvol.comp` evaluates boxed upper-air
      ray-cylinder tests directly in each site's orthonormal box frame with a 900-km bounding-sphere cull, hoists
      `bvSiteScale`, skips texture/terrain fetches past `od >= 16` in `kMode 1`, and early-outs empty `n == 0` blocks
      in `kMode 2` (`sun_horizon` 1.63 -> 1.45 ms on 4 sites / 196 beams; 0.98 -> 0.79 ms on 3 sites / 41 beams).
      A site more than 100 km from the eye that the camera looks at still gets no preference over busier sites (with
      the fade). An abrupt change of a boxed site's own light can still leave a faint trapezoid for a few frames in the
      cloud targets' history.
- **Single mirrors light what they pass over (2027-01-01, issue_20270101_173637; `clouds.passing_beams`, on, no slider).** A
  mirror that is not locked on a site (turning to the next one, or to its idle attitude: `stowing` in `sat_orbit.comp` writes
  its beam too, target 0xFFFFFFFF, aim error PI) lights the ground where it really points: `passRecs` in `SatelliteSim.cpp`.
  Before, a flare brighter than the Moon stood over ground that stayed black. One mirror is ~5.7e-5 Suns, ~23 full Moons, over ~6 km.
  - Each beam splits by `siteShare` (`beamOnSite`): that share is the site's, the rest lies at the mirror's aim point. So a
    sweeping mirror never drags its site's light along (the 2026-09-28 "rubber-banding", why unlocked mirrors lit nothing).
  - The nearest `kMaxPassingSpots` (48) are kept, fading towards the first one left out. 48 of the 256 ground spots are theirs;
    the sites share 208.
  - Near the eye one of the light volume's four boxes holds them (`bvSlotTarget` = `kBvPassing`, anchored on the ground under the
    eye, kept 10 s after the last beam, set up anew when the eye has moved 25 km or half its altitude). The box lights ground,
    cloud, air and water as a site's does. Past 130-170 km from its anchor, or 100-150 km up, they are ground spots only.
  - The eye's scale of that box is ONE mirror's light (`passE`), and the exposure's distance to the nearest site ignores it.
  - **Clouds' history**: `cv2.sweep` names up to 8 beams that moved in the last 10 frames; `beamSwept` (`cloud_v2_resolve.comp`)
    resolves the pixels they crossed as in motion. Without it the still view's unclamped history kept black and lit blocks for
    ~0.5 s. A higher history weight there on top changes nothing (measured); the soft fall-off behind a beam is the beam's own edge.
  - **Fast time**: at 10x a beam crosses in 1-2 frames and a whole deck flashed about twice a second, so the light is a quarter at
    10x and zero from 60x (`bvPassFade`, by the sim time that really passed, eased over 0.3 s).
  - Cost (RTX 3070 Ti, 1600x900, off -> on): desert 19.05 -> 19.36 ms, over a cloud deck 22.20 -> 22.99, Anchorage 24.85 -> 25.32.
  - Not on the tiers without the volume (Planetarium, Lite, Potato, phones): there only the ground spots.
- **Proposal, not built: sun spots of tumbling mirrors (2026-11-25).** A tumbling sail's Sun image (the same 0.53-deg
  cone, ~4.7 km across from 500 km, one mirror's E) sweeps the ground at 2 omega x slant: 10-800 km/s for its 40-600 s
  tumble at 500-2500 km. About 30% of sunlit tumbling mirrors aim at the Earth at any instant. Within ~25 km of the eye
  that is of order one spot every few seconds (4750 lost, ~half sunlit; a rough estimate), each ~0.1-0.5 s, a ~1.8-lx
  flash crossing the land. Cheapest route: the CPU, which already mirrors the dead tumble (`kessler::deadTumble` /
  `orbitElemsOf`), evaluates each lost mirror's film normal within the horizon (~2000 of 4750, ~0.1-0.3 ms), reflects
  the Sun, intersects the Earth, keeps the hits within the ground list's range and appends them to GroundBeamsBuf after
  the volume sites' sort as 'uncovered' entries (`pad1`), with no target (out of clusters, boxes and the census). The
  shader loop is unchanged (bounded at 256; it costs only where a pixel is within 1.15 R of a spot). Evaluated at the
  frame's own time, not from the 2-frame GPU readback (whose lag is 0.3-27 km at those speeds). No shafts or cloud light
  for them (a 0.2-s, 1.4e-5-Sun flash). Estimate ~150-250 lines in SatelliteSim.cpp plus a harness count; half a day
  with checks.

### Per-satellite selection (GPU, sat_orbit.comp) — deterministic lock windows
Target IDENTITY is chosen per fixed-width **sim-time window**
(`SatOrbitPC::reflectorLockWindowS`, default 90s, settings-window "Target lock window (s)"), not by
a persisted per-satellite lock.

**Per-satellite phase offset (2026-08-06 same-day follow-up).** `SatOrbitPC::windowFrac` is one
GLOBAL value, identical for every satellite dispatched this frame — without correction, every
TargetedReflector satellite's window boundary lands at the exact same sim-time instant, so all of
them ease toward a new target simultaneously: reported as one large synchronized wave of motion
regardless of how `reflectorLockWindowS`/`mirrorMaxRateDegPerSec` were tuned (a short window reads
as constant chaos, a long one as periodic mass movement). Fixed with a per-satellite hash offset —
`windowFracI = fract(pc.windowFrac + hashU(i × 0x2545F491u)/2³²)` — which is exactly the fractional
part of `(simTimeAbs + offsetSeconds_i) / W` (dropping the integer part doesn't care which multiple
of `W` `offsetSeconds_i` came from), i.e. this satellite's OWN window fraction, needing no extra
CPU-side work or push-constant fields. Every use of `windowFrac` in this section below is really
`windowFracI` in the shader; still a pure function of (sim time, satellite index), so still fully
reversible.

`sat_orbit.comp` extrapolates this frame's `deltaT`/`gmstNow` back to the CURRENT window's own
START instant — `toWinStart = -windowFracI × reflectorLockWindowS`, then
`evalDeltaT = deltaT + toWinStart` and `gmstEval = gmstNow + K_OMEGA_EARTH × toWinStart` (and one
more `reflectorLockWindowS` further back for the PREVIOUS window's start). **This extrapolation is
exact, not approximate**, for both quantities in this sim's model: orbital phase
(`u = u0 + meanMot×deltaT`) and GMST are both exactly linear in time, so evaluating at a shifted
`deltaT` is algebraically identical to the CPU having computed `deltaT` relative to a different
reference instant — no precision or physical approximation beyond what `deltaT`/`gmstNow` already
carry. The one real approximation is treating `sunDirECI` as constant across one window (true to
within the sun's ~1°/day drift against a ~90s window).

At each eval instant, `findWinner()` re-derives the satellite's own ECI position (`satEciAt`, same
closed-form math as the real position, evaluated at `evalDeltaT`) and scans **every** loaded target
(`pc.targetCount`, not a pre-filtered subset — the old per-frame CPU night-side compaction is gone),
rotating each target's static ECEF entry by `gmstEval`, rejecting sites where the Sun is above `-1 deg`
(`dot(tDir, sunDirECI) >= -0.01745`) and anything below `pc.minBeamElevSin` (default `reflectorMinElevDeg` =
`20 deg`, giving ~5-6 min passes at 600-625 km; `reflectorLockWindowS` default tightened `90 -> 45 s` for crisper
acquisition/release). **2026-12-06 physics- & demand-weighted scoring:** each eligible candidate scores by
`yield * duskW * demandW * mix(0.55, 1.0, pairScore(satIdx, k))`, where `yield = cosInc * sinElev * exp(-0.134 * am) /
slantMm^2` concentrates mirrors onto overhead, high-yield sites instead of grazing horizons, `duskW` favors the ~2 h
post-sunset/pre-sunrise demand band (`1.0` in 1-33 deg solar depression, tapering to `0.35` in deep midnight), `demandW`
(packed in the second half of `reflectorTargetsECEFBuf`, offset 201) weights utility solar parks by capacity/area
(`1 + 0.55 log2(1 + effMW/500)`, bunching mirrors toward the ~50 W/m^2 inverter floor) above agriculture (`0.90`),
polar daylight towns (`0.75`) and the spawn pin (`0.50`), and the `0.55..1.0` integer hash spreads satellites smoothly
across co-overhead parks. Called once for the CURRENT window's start (`bestIdx`) and once for the PREVIOUS window's
(`bestIdxPrev`) — still a pure function of sim time and mirrored verbatim in `SatPhotometry.cpp`.

**Idle knife-edge stow (2026-12-06, normal rule 2026-12-10):** when a satellite has no eligible target (`bestIdx < 0`),
`idleStowIdeal()` parks the mirror with its normal along `normalize(sunDirECI x nadir)`: edge-on to the Sun (no sunlight
reflected anywhere: Reflect Orbital's published nominal "off" mode) AND horizontal, so the film plane holds both the
Sun line and the vertical. A ray from any ground point reaches the satellite climbing at >= the horizon dip (24 deg at
600 km) and a horizontal mirror keeps its climb, so no observer sees the Earth in the film; tilting the normal more than
~dip/2 off horizontal would show them the Earth's limb. Mirrored verbatim in `SatPhotometry.cpp` (`idleStowIdeal`, CPU
bench vs `satGroundSiteIdeal` 1.7e-6 deg). Exact degeneracy (Sun on the nadir line) falls back to `sun x Z` (the Sun is
never within 66 deg of the pole). Like any normal defined from the Sun-nadir plane (the 2026-12-06 rule had the same),
the stow turns about the Sun line at orbital rate / sin|beta|: for |beta| < ~5 deg faster than 0.75 deg/s, and
discontinuously at beta = 0, over the subsolar point (day below) and the antisolar point (in the shadow) only; it is
topologically unavoidable for a law that stays perpendicular to both. The roster's dawn-dusk SSO keeps |beta| >= 54 deg
all year: max 0.076 deg/s (3 orbits at 1 s, every 5 days of 2036). The model's secondary axis (velocity) is near the
normal twice an orbit there, so the sail's roll about its normal flips 180 deg then (the quad sail is symmetric: not
visible).
- Why (issue_20261210_183029): the 2026-12-06 rule took the nadir projected off the Sun line, i.e. the film facing
  the ground, and every observer under it saw the sunlit Earth mirrored in 2,819 m^2 (reported mirror mag 1.35, i_earth
  2.588 vs i_sun 0.449; now mag 5.23, i_earth 0.007). Measured with a scratch CPU bench (the roster's 5,000 mirrors,
  `evalSatPhotometry`, extinction k 0.18, user reflector settings 45 s / 0.75 deg/s / 20 deg; nights of 2036-03-20,
  06-25, 12-21; idle mirror-hours above 10 deg, twilight -6..-18 | dark < -18), Tokyo-W and Cerro Pachon summed:
  brighter than mag 3, A (2026-12-06) 386 | 18, B (this) 0 | 0, C (Sun-facing) 407 | 43; brighter than mag 6,
  A 1388 | 466, B 734 | 356, C 945 | 360. What B leaves at mag 4-6 is the sunlit booms and bus, which any edge-on stow
  exposes (in A the film hid them from the ground); the film's own light above mag 6 is 0.7 | 0 vs A 850 | 121.
- Cost, were it real (89% of mirror time is idle in the roster): orbit-mean |n.v| A 0.07, B 0.94, C 0.28; |n.sun|
  A 0, B 0, C 1. Face-on the sail sees ~0.024 N of sunlight pressure and ~0.026 N of drag at 600 km (rho 1.5e-13,
  Cd 2.2; x3-4 at solar maximum): in the dawn-dusk orbit B faces the airflow, ~14x A's drag. Mean slew from tracking
  to stow A 66, B 95, C 45 deg (127 s at 0.75 deg/s for B); the ease is clamped to the lock window (45 s), so a
  release faster than the rate cap is pre-existing and more frequent with B.
- Measured and not used, D (edge-on to the airflow): normal = the orbit normal on the Sun's side tilted nu toward the
  zenith. Zero drag, the Sun's image clears the limb by >= 2 nu - 35.6 + 23.95 deg (8.6 at nu 10), the ground sees
  only sky in it, light pressure out of plane. But the film faces the Sun, and its 0.008 diffuse albedo over 2,819 m^2
  is a 22 m^2 white card in full sunlight: mag 1-2 to observers on the Sun's side (mag < 3 idle mirror-hours, same
  bench: nu 10 252 | 27, nu 15 225 | 26, against B's 0 | 0). Any Sun-lit film stow inherits that.

`mirrorMaxRateDegPerSec` default raised from `0.001` to `0.75 deg/s` (2026-12-06, slider ceiling `3.0 deg/s`) to match
physical reaction-wheel tracking/slewing (~0.35 deg/s peak zenith tracking at 625 km).

**Beams need sunlight (2026-10-04):** a beam's intensity is x the satellite's Earth-shadow `litFactor` (the
soft umbra/penumbra, now computed before the ground-site block): until then a mirror in the Earth's shadow beamed
at full strength (user snap: Reflect satellites lighting the Antarctic winter night).

### Orientation — a rate-limited ease, not integrated slew
2026-08-06 same-day follow-up: the first cut of this rework smoothed only ONE transition case (both
the current and a look-AHEAD "next window" valid and different) via a fixed-fraction-of-window
crossfade, unrelated to how far the mirror actually had to swing. Every other transition (acquiring
a target from nothing, losing one, falling back to the nearest night-valid site) snapped instantly,
and even the smoothed case could look abrupt for a wide swing compressed into a fixed ~13.5s —
reported as satellites visibly snapping to target. Replaced with a genuine angular-rate cap
(`SatOrbitPC::mirrorMaxRateDegPerSec`, settings-window "Mirror max slew rate (deg/s)") applied via a
closed-form ease, covering every transition uniformly:
- `bestIdxPrev` (previous window's winner — a one-window lookback, not unbounded history, so still
  a pure function of current sim time) gives `startAim`: the ideal aim direction toward whatever the
  mirror was presumably doing right as the CURRENT window began, evaluated AT the current window's
  own start instant (`idealTowards(satEciCur, targetPosAt(bestIdxPrev, gmstEvalCur), ...)`).
  `nearFallbackIdeal()` (nearest night-valid target, no elevation gate, or `FlatMirror45` if truly
  nothing night-valid exists) substitutes whenever the relevant index is `< 0`, used identically for
  "previous window had nothing" and "current window has nothing."
- `destAtStart` is the same computation for `bestIdx` (current window's own winner) at that same
  start instant — directly comparable to `startAim` since both are evaluated at the identical
  moment, only the target differs. `angle0 = acos(dot(startAim, destAtStart))` is therefore a
  single stable angle for the whole window, not something that recomputes every frame.
- `slewDuration = clamp(angle0 / radians(mirrorMaxRateDegPerSec), ~0, reflectorLockWindowS)` — the
  real time a slew at the configured max rate would take, capped at one window so a huge swing
  can't bleed into the NEXT window's own (independently computed) ease.
- The mirror eases from `startAim` toward `liveIdeal` (the target's true LIVE, unquantized position
  right now — this is what makes it track exactly once caught up, not toward a stale window-start
  snapshot) via `smoothstep(0, slewDuration, windowFrac × reflectorLockWindowS)`. When
  `bestIdxPrev == bestIdx` (the common case — nothing actually changed), `angle0` is exactly 0, the
  ease completes within a clamped instant, and the mirror simply tracks `liveIdeal` for the whole
  window, matching the previous design's "once slew has caught up" steady state.
- `bestIdx` (for beam bookkeeping — footprint, `beamCloudBlock` lookup) is always the CURRENT
  window's winner, using its live position, regardless of ease progress — only ORIENTATION lags
  during a transition, never where the beam is drawn. `aimErrorRad` is the residual angle between
  the eased orientation and `liveIdeal` (0 once caught up) — same field, same downstream consumer
  (`cloud_march.comp`'s beam debug ray fade) as before, just driven by the rate-limited ease instead
  of window-crossfade progress.

Because every one of these quantities — `windowFrac`, `evalDeltaT`/`gmstEval` (current AND
previous), `bestIdx`/`bestIdxPrev`, `angle0`, the ease itself — is a pure function of the current
frame's push constants (themselves pure functions of absolute sim time computed in double precision
on the CPU), the whole pipeline remains reversible by construction: there is nothing to accumulate
differently depending on playback direction, even though the visual result now has a genuine
physically-motivated slew rate.

---

## Subsystem: Reflect-Orbital Beam Cloud Occlusion

See `.plans/BEAM_CLOUD_PLAN.md` for the full session-by-session history — this section is the
current-architecture summary only.

**The visible beam is not called "the debug ray" despite its name.** `showBeamDebugRays`
(`SatelliteSim.h`) started as a literal debug-only visualization (a green line, C12 follow-up #12)
back when a separate volumetric "tube" was the real beam visual. Once that tube was thrown out for
graphics/performance reasons, this ray was reworked in a later session (realistic color, altitude
attenuation) into the actual production beam visual — it defaults to `true` and is what a player
sees, not a diagnostic overlay. The shader-side header comment in `cloud_march.comp` calling it
"Opt-in and off by default" is itself the stale artifact of that history, not a bug — a same-session
pass mistakenly "fixed" the default to `false` reasoning from that comment before this was
clarified (2026-08-09); do not repeat that mistake. This ray was, until 2026-08-09, occluded by
terrain ONLY — genuinely no cloud awareness at all — which is almost certainly what a string of
"beams pass through clouds no matter what" reports were actually seeing, independent of whatever
was fixed in the occlusion math underneath it.

**`beam_self_march.comp`** (2026-08-09) computes real per-BEAM cloud occlusion, replacing
`beam_cloud_block.comp`'s per-TARGET vertical-column approximation (deleted). Dispatched over
`BEAM_MAX_ACTIVE` (8192) threads right after `sat_orbit.comp` (needs the `satENU`/`reflectDirENU`
that shader just wrote), fixed-size every frame (`beamCount` is a GPU atomic counter, not known at
command-buffer record time — inactive slots return immediately). For each active beam it
reconstructs the satellite's true ECEF position from `ReflectBeamsBuf`'s observer-relative ENU
offset (via `terrain.glsl`'s `observerPos()`/`enuBasis()`), then marches the SEGMENT from the
satellite to the mirror's **actual current ground intersection** — `reflectDirENU` traced to
`R_EARTH` via `raySphere`, NOT the chosen target's fixed `targetENU` position — through the cloud
shell, overwriting `blockAltM`/`blockOpacity` on that same `ReflectBeam` entry in place.

**Marching toward `targetENU` instead of the real ray was a second, subtler bug**, found in-app
the same day after the ground-intersection fix above already shipped: occlusion looked correct for
a beam locked onto its target (where `reflectDirENU` and the target direction coincide) but did
nothing for a beam still slewing between two targets (where they genuinely diverge — see
`aimErrorRad`/the TargetedReflector orientation section above). The march was checking cloud along
a path the beam wasn't physically following. Fixed by using `raySphere(satECEF, reflectDirECEF,
R_EARTH)`'s hit point as the near endpoint instead of `targetECEF` — same shell-crossing math
otherwise (the hit point is still guaranteed inside both cloud-base/cloud-top spheres, same as
before), just anchored to reality instead of intent.

**Why per-beam, when "Deliberately NOT per-satellite" was the standing design rule** (see
`beam_cloud_block.comp`'s own retired header, and `TERRAIN_PLAN.md` follow-ups #14-#16): that rule
was about a DIFFERENT failure shape. Follow-up #14's cost blowup was a real `cloudDensity()` march
evaluated per SCREEN PIXEL near each beam's line, once per satellite — cost multiplied by
(satellites × pixels). Follow-up #16's flicker came from a dedup fix that picked one "winning"
satellite's geometry per target per frame, and the winner's identity flipped frame-to-frame among
near-equal candidates. `beam_self_march.comp` is neither: a single bounded march per beam (same
shape `beam_cloud_block.comp` itself already proved cheap at 201 threads — beam_self_march is
~10x the thread count along a segment instead of straight up, still well under 1ms against
`cloud_march.comp`'s own ~16ms), with zero arbitration — every beam computes its own value from its
own stable geometry, so there is nothing to flicker between.

**`blockAltM`/`blockOpacity` keep their pre-existing meaning** (altitude where the path's
transmittance first drops below 50%, and overall 0-1 opacity — including the weighted-mean-
absorption-altitude fallback for a column that never crosses that threshold, so a thin/scattered
cloud doesn't produce a fake cutoff edge pinned to the shell's nominal ceiling). `sat_sky.frag`'s
ground-spot `shadowAtten = 1.0 - groundBeams[bi].blockOpacity` needed zero changes and automatically
reads more physically-accurate per-beam data.

**The visible pointing ray and the volumetric cloud glow were reworked together, same day, per
explicit user direction, once the march above was marching the real path.** Both previously read
NOTHING from `blockAltM`/`blockOpacity` (the ray) or read it through a per-TARGET CPU aggregation
with no directionality at all (the old `beamCloudLighting()`/`BeamCloudLightBuf` glow — a purely
horizontal Gaussian around the target's ground position, gated by a height cutoff averaged/argmaxed
across every satellite servicing that site). The visible ray and the cloud glow ended up on two
DIFFERENT architectures, after an intermediate design that didn't work out:
- **The ray** stayed in `cloud_march.comp`'s `main()`, per-pixel, folded into its existing
  closest-approach loop (`showBeamDebugRays`-gated). It applies a height-cutoff `smoothstep`/`mix`
  shape at its own closest-approach altitude (`qAltM`, already computed there for the vacuum/
  altitude fade), ADDITIONALLY multiplied with the pre-existing `cloudGate` term — the two answer
  different questions and neither substitutes for the other: `cloudGate` gates whether the
  CAMERA's own line of sight to this point is blocked by unrelated cloud; the height-cutoff term
  gates whether the BEAM's own sunlight survives to reach this point along its real path. Both
  must be open for the ray to render there.
- **The cloud glow went through a second design that shipped and was reverted the same day.**
  First attempt folded it into that same per-pixel ray loop, reusing `perpDist` (the CAMERA's
  view-ray-to-beam-line distance) for proximity — cheap, but geometrically wrong: that distance's
  iso-contours are not soft blobs, they're hyperbola-like curves, and it rendered as large white
  rings intersecting the beams. Explicit user correction: this needs to work exactly like the
  sun/moon terms already do, evaluated PER CLOUD SAMPLE inside the volumetric march, not as a
  screen-space effect. Reverted outright (not patched) back to the ray-only per-pixel loop.
- **The glow's current (third) design restores the per-sample shape** (`beamCloudLighting()`,
  called from `cloudMarchCS`'s own loop and added into `inScatter` right alongside
  `sunColorCloud`/`moonContrib` — the "feed forward" the user asked for), fed from a small
  CPU-built list (`SatelliteSim.cpp`, `kMaxCloudBeamLights`=**512**, `GpuBeamCloudLights`; this
  doc said 16 for a long time and was simply wrong — the cap was raised for coverage and the
  number here was never updated, which is exactly why that function's real cost went unnoticed) — the only
  shape proven affordable at per-march-sample call frequency (TERRAIN_PLAN.md follow-ups #14/#16).
  Each list entry is now ONE individual real beam (no per-target aggregation, so nothing to
  average/argmax and nothing to flicker between): `posENU` is that beam's REAL ground intersection
  (`satENU + reflectDirENU` traced to `R_EARTH`, via the same rotation-invariant local-frame
  `raySphere` trick the GPU shaders use — valid on the CPU too, no ECEF conversion needed), and
  `dirToSource` is its REAL direction (ground toward satellite), driving `phaseCloud()` per light
  instead of a shared `normalize(p)` local-zenith stand-in the old per-target version used.
  (**"ONE individual real beam per entry" is history, not current behaviour** — clustering was added
  2026-08-09 and reworked 2026-08-12. The per-beam GEOMETRY described here is still exactly what
  feeds the list; what an entry represents is not. See "Cloud-light identity and cross-frame easing"
  below.)
- `sat_sky.frag`'s ground spot separately anchors at the same real ray-ground intersection
  (`raySphere(satWorldPos, reflectDirENU, R_EARTH)`) instead of `targetENU` — this part of the fix
  was correct from the start (not implicated in the ring bug, a genuinely different computation)
  and was left alone through the glow's redesign. The range-cutoff fade (`beamMaxRangeM`)
  deliberately stays keyed to the fixed target site position, not the transient ray-ground point —
  that's "is the observer close enough to this SITE," which shouldn't flicker as a mid-slew ray
  briefly touches down elsewhere.
- That pre-existing gap — knockout bit 128 gates `sat_sky.frag`'s ground-spot loop and
  `beamCloudLighting()`'s per-sample glow, but NOT `cloud_march.comp`'s per-pixel ray loop, which
  had only ever been gated by `showBeamDebugRays` — **was closed 2026-08-10 by knockout bit 8192**,
  and measuring it is what found the cost below.

### Cloud-light identity and cross-frame easing (2026-08-12)

`GpuBeamCloudLights`, the GPU-side struct and its 512 cap, is **unchanged** — so is every consumer
(`beamCloudLighting()`, `cullCloudLightsForTile`). What changed is how the CPU builds it. Full
session history in `.plans/BEAM_CLOUD_PLAN.md`; this is the architecture summary.

The list used to be rebuilt from scratch every frame, and a cluster's identity was **emergent**: it
was seeded by whichever beam the scan reached first at a target (a 2 m `targetENU` epsilon match)
and admitted members by comparing them against a running partial average that changed as members
were added. That partition is discontinuous in its own inputs — one satellite dropping out
repartitions the survivors, changing cluster count, every direction and every summed intensity in a
single frame. Since `posENU`/`dirToSource`/`blockAltM`/`blockOpacity` are all intensity-weighted
means and `hgG≈0.99`, that reads as lights popping and re-aiming instantly. **A 2026-08-11 attempt
to fix this by adding a fade on top was reverted** (still flickery, 20 FPS): easing a slot whose
*meaning* changes underneath it doesn't help, and recovering identity by proximity-searching a pool
cost O(rawClusters × 256) per frame.

Identity is now **declared**, which is possible because `sat_orbit.comp` carries its `bestIdx`
through as `ReflectBeam::targetIdx` (**this is why the record grew 64 → 80 bytes** — the three pads
next to it are load-bearing, see below):

| | key | why it's stable |
|---|---|---|
| cluster | `(targetIdx, direction bucket)` | bucket is a FIXED quantization of the beam's direction in the **target site's own** local ENU frame (`reflectorSiteEnu*[]`, computed once in `computeReflectorTargetElevationRadius()`) — a pure function of that beam's geometry, independent of scan order, of the cluster's contents, and of the observer |
| individual (transiting) | originating satellite dispatch index (`debugPad`) | already guaranteed stable by `sat_orbit.comp`, unlike the atomic-append slot `s` |

`TrackedBeamLight` (`SatelliteSim.h`) holds the persistent state: two pools with the same reserved
budgets as before (256 + 256 = `kMaxCloudBeamLights`, so the emit can't truncate), each with a
power-of-two open-addressed key→slot index **rebuilt from live slots every frame** — O(live) ≤ 256,
and it avoids tombstones entirely. Values are eased with the `1 - exp(-dt/τ)` idiom
(`mwSuppressEased`'s): intensity asymmetric (`beamClusterFadeInS`/`OutS`, Beams tab), geometry on a
shorter fixed `kTrackedLightGeomEaseS`.

**Three invariants:**
1. **Geometry is stored in Earth-fixed ECEF, in `glm::dvec3` — never observer-relative ENU.** A
   ground site is stationary in ECEF, so an entry that goes unmatched for its whole fade-out cannot
   drift however far or fast the observer moves. `rebase()` still applies to the raw per-beam fields
   (genuinely one frame stale) and must NOT be applied to tracked state: it is rotation-only, built
   for exactly one frame of lag, and the 2026-08-11 revert burned three rounds relearning that.
2. **`ReflectBeam`'s three explicit `uint` pads must exist in BOTH `reflect_beam.glsl` and
   `GpuReflectBeam`.** std430 rounds the GLSL struct up to its 16-byte alignment; C++ does not,
   because `glm::vec3` is 4-aligned. The pre-`targetIdx` total agreed at 64 only by luck. Same
   silent-permutation hazard as `GpuCloudParams`, and the `static_assert` only catches a size change.
3. **Nothing in the readback loop may depend on scan order again.**
4. **The raw per-beam positions are rebased RIGIDLY (review 7):** `satENU`/`targetENU` are positions
   relative to last frame's EYE, so `rebasePos` adds the eye's own move (double, `lastBeamObsRadius`)
   to the basis turn; `rebase` (rotation only) is right for `reflectDirENU` alone. Rotation-only
   positions lagged the observer's per-frame displacement — ~2 km a frame flying at the height-scaled
   speed from 116 km, and the ground spots visibly swung while strafing.
5. **One eye for satellites and shaders:** `obsECI` (and every CPU evaluator: trace, selection
   readout, harness Sun search) uses `obsEyeRadiusM()` = R + max(ground, height offset) + 2 m, the
   shaders' `observerEffHeight`. The ground is the GPU's detailed ground (`obsGroundM()`: terrainFrameBuf .y, last frame's),
   the CPU DEM only before the first readback or while following (2026-10-22: the 18-km DEM read 450 m above the real
   ground in issue 20261022_174155, which pinned the eye there during a climb and ghosted the sky TAA). It was R + ground + offset: over the Sierra a ~3 km different eye, so
   beams landed km off the drawn scene and jumped as the CPU ground under the observer changed. The `std::sort` by `debugPad`
   that used to enforce determinism is deleted — the partition is order-independent now (sums and a
   max), `groundTopK` ranks on intensity, and `nearest`/the opacity diagnostics are commutative.

`beamClusterDirThresholdDeg` kept its slider, label, range and settings key, but its **meaning
changed**: it was the merge tolerance against a running-average direction, it is now the angular
size of a fixed bucket. Settings → Beams also shows live pool occupancy, which is the instrument for
the failure mode that killed the previous attempt — a count pinned at 256 means entries are
respawning instead of matching; a count near the real active-site count means keying is working.

Accepted: the eased list is history-dependent, so it is **not** bit-reversible under time reversal
the way the orbital pipeline is. Same class and precedent as `skyGlareEased`/`mwSuppressEased`.

### Beam pointing-ray tile culling (2026-08-10)

The Anchorage worst-case sweep measured that per-pixel ray loop at **7.54 ms at Medium — 28% of the
whole frame**, and 4.72 ms of Planetarium's ~10.9 ms (43%). It ran `min(beamCount, 2048)` iterations
on every half-res texel (571 beams × 484,800 texels = **277M iterations/frame**) and rejected on
distance only at the END, after ~7 SSBO loads, a `raySphere` with a sqrt and the full
closest-approach solve. Beam rendering in total (this loop + bit 128's two consumers + the
`beam_self_march.comp` dispatch) was **14.0 ms, 52% of the Medium frame** — more than the volumetric
cloud march.

`cullBeamsForTile()` is the standard Forward+ light-cull answer, and it fits for free because this
shader is already dispatched at `local_size 16x16`: one workgroup owns a 16×16-texel screen tile, so
its 256 threads cooperatively test every beam ONCE against the tile's bounding view cone and leave a
short shared-memory list (`sTileBeamIdx`/`RayLen`/`Fade`, cap `kTileBeamMax`=384, ~4.6 KB shared)
that each thread walks. Per-thread iteration count becomes "beams crossing this tile" rather than
"beams that exist", so **cost stops scaling with the observer's location** — Anchorage concentrating
beams was the entire problem.

It also does the **Tier-1 hoist**: `rayLen` (a `raySphere` against `R_EARTH`), `targetDistM`/
`rangeFade` and `aimFade` are per-beam constants the old loop recomputed once per texel — 484,800
times each. They are now computed once per workgroup and passed through shared memory. Doing the
hoist here rather than in `beam_self_march.comp` needs no new `ReflectBeam` fields and no
producer-side plumbing, and — the deciding reason — does **not** make bit 512 (that dispatch's
knockout) an unsafe fallback.

**Three invariants, all easy to break:**
1. **`kDebugRayRadiusM`/`kDebugRayMinAngRad`/`kDebugRayMaxLenM`/`kDebugRayAimMaxRad`/`kSkyBeamFadeM`
   moved to file scope** precisely so the cull and the per-texel loop cannot disagree. If they
   diverge the cull stops being conservative and beams pop at tile boundaries.
2. **The conservatism bound.** Two rays sharing an origin and diverging by at most the tile
   half-angle are separated by at most `tFar * tileHalfAngle` anywhere within `tFar`; the closest
   point on the view ray to any point of the beam segment lies within `tFar` of the origin. So the
   accept test uses `radiusMax*4 + tFar*tileHalfAngle` with `radiusMax` derived from `tFar` (not the
   centre ray's own `t`). The failure mode is unmistakable: beams appearing/disappearing on a
   16×16-texel grid.
3. **The barriers must stay in uniform control flow.** `cullBeamsForTile` is called BEFORE `main()`'s
   out-of-bounds early return, so every thread of an edge workgroup reaches both `barrier()` calls;
   the scan itself sits in a push-constant-only (workgroup-uniform) branch, and the barriers are at
   the function's top level, outside it. `obsEffH`/`obsPos` are therefore also resolved above that
   early return — safe, since `observerEffHeight` depends only on `pc.obsECEFDir`, not on `coord`.

Overflow past `kTileBeamMax` sets `sTileOverflow` and falls back to scanning the whole buffer,
recomputing exactly what the cull would have supplied — a pathological tile gets slow, never wrong.
**Knockout bit 131072 forces that same fallback**, which makes it the cull's correctness A/B (image
must be pixel-identical with it on) and the way to measure what the cull bought — its sweep
`cost_ms` is the SAVING, reported with the opposite sign to every other row.

**Measured:** beam pointing rays 7.54 ms → **1.08 ms** at Medium; the in-sweep A/B says the cull
saves **6.78 ms** there and **3.29 ms** at Planetarium (which dropped 10.9 → 6.85 ms total).

### Cloud-light tile culling (`cullCloudLightsForTile`, 2026-08-10)

Same workgroup, same pattern, different list. `beamCloudLighting()` is called from `cloudMarchCS`'s
innermost loop — once per in-cloud SAMPLE — and walked all `beamLightCount` entries every time,
against a cap of **512**. That was 3.48 ms of the `cloud_march` bucket at Medium. The cull reduces
512 lights to the handful whose influence cylinder can reach any ray in the tile; the per-sample
loop walks that shared list instead.

Its conservatism argument differs from the ray cull's in one place worth understanding:
`tRangeMax` is the tile-centre ray's own far crossing of the **cloud-top sphere**, which
upper-bounds where `cloudMarchCS` can march (`tExit` is min'd against exactly that shell exit, and
both `tScene` and `maxRenderDistM` only shorten it), scaled by `kTileRangeMargin` = 1.25 so a
tile-edge ray whose own shell crossing runs slightly longer is still covered. `kBeamCutoffSigma`
moved to file scope for the same reason the ray constants did — the cull and the per-sample test
must bound against the identical radius. Bit 131072 disables this cull too.

### Beam ground-spot CPU hoist (2026-08-10)

`sat_sky.frag`'s ground-spot loop measured 1.59 ms at Medium, on a `GroundBeamsBuf` sitting at its
full `kMaxGroundBeams` = 256 cap, so every ground-hit pixel paid all 256 iterations at full
resolution. Almost the entire body was view-INDEPENDENT: a `length(targetENU)` + smoothstep range
fade, an `obsPos + satENU` and a `raySphere` (two sqrts) for the real ray/ground intersection, the
elevation fade, and the shadow attenuation. Only the horizontal distance to the landing spot and
the two Gaussians built from it genuinely vary per pixel.

All of it moved to the CPU loop that already builds this buffer each frame, into a new packed
`GpuGroundBeam` (32 bytes, mirrored as `GroundBeam` in `sat_sky.frag` — hand-mirrored, same
convention and same hazard as `GpuCloudParams`): `weight` (= intensity × rangeFade × elevFade ×
shadowAtten) plus `invFootprintSq`/`invCoreSq`/`cutoffSq`. The shader's per-beam work is now a 2D
subtract, a dot, a squared-distance reject and two exps — **with the reject first rather than
last**, and no sqrt anywhere. `intensity` is still carried, unread by the shader, purely so the
CPU top-K eviction ranks on exactly the quantity it did before (ranking stability is load-bearing —
see the flicker history at the insertion site). Entries that fail the elevation/range/ground-hit
tests keep their slot with `weight = 0` rather than being skipped, so top-K membership stays a
function of intensity alone and doesn't churn frame to frame.

---
