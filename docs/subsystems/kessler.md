# Kessler syndrome: The Sun's Fury

The scripted storm, dead satellites, debris pool, engine, dust, re-entries, rollback, prebake, memory.

Part of the subsystem notes (`docs/subsystems/`, map in `AGENTS.md` §4). Moved verbatim from
`CLAUDE.md` on 2026-11-03. Do not read this file whole: `python tools/outline.py docs/subsystems/kessler.md`
lists its sections and topics with line numbers. New notes go next to the section they belong to.

## Subsystem: Kessler syndrome — "The Sun's Fury" (2026-10-16, branch kessler)

Plan, design log and measurements: `.plans/KESSLER_PLAN.md`. Code: `Kessler.h/.cpp` (app-independent: orbit
maths, the breakup model, the engine, the deterministic `kessler::World`), `SatelliteSimKessler.cpp` (the sim
side: worker thread, mirror, GPU uploads, cache, UI, labels), `shaders/sat_orbit.comp` (pool records, dead
satellites), `shaders/sat_rebake.comp`, `SpaceWeather.cpp` (the scripted storm).

**It is not a mode: it happens in sim time.** A Carrington-class CME (flare 2041-05-28 09:30 UTC `kFuryFlareT`,
arrival 2041-05-29 03:00 UTC `kFuryArriveT` = the scenario EPOCH; 2037-07-14 / 07-15 until the 2026-12-10 re-date,
see "The story's dates" below; Kp ~11 for ~half a day; `spaceWeatherSetScriptedStorm`, the aurora
follows with no other code) kills a share of the satellites (by altitude and inclination, crewed stations 10x
less; hash-chosen, `stormSeedEvents`); dead formation members bump their neighbours (lognormal median 4 days,
each bump kills with p 1/2 and may chain); then the cube-method engine carries the collisions forward. **Before
the epoch nothing differs from the plain sky** (every term is gated on the scenario's seconds). Settings > Launches &
debris > THE SUN'S FURY: the toggle (`kessler.enabled`, default on), collision rate (`rate_multiplier`,
x1 = physical), avoidance (`avoidance`, 0.9), horizon (`horizon_years`, 20), dust cloud brightness
(`dust_gain`, x1000 since the 2026-11-25 bake), "Watch the next re-entry", live counts.
Default bookmark "The Sun's Fury" (Monument Valley, 06:30 UTC on the storm night, 1x).

**Nor is it a graphics setting (2026-11-21, issue_20261121_160405 "Planetarium mode disables suns fury").** Nothing
of the scenario reads the graphics tier: the engine, the worker, the mirror, the world hash, the prebake lookup, the
scripted storm, the event windows and the tracker have no branch on `debugDisableMask` or the preset, and a preset
switch restarts nothing (a world is rebuilt only by the four `kessler.*` simulation settings, the player's breakups
and their undo, a roster rebuild and a new deployment-era table). Every tier branch in the app is a draw or a UI gate (the list: render-pipeline.md "What the
light tiers offer"). Measured at 55be2fb0, before any change (harness, `qa/waves/20261121/evidence/c05/numbers.md`): the
jump from 2037-07-14 to 2037-09-10 04:51:51 (day 57.08) on Planetarium and on Medium ends with the same `kessler
fingerprint` (pool b63881e2, 399,570 records; roster 78f02b54, 147,676 changed; events 2e53465b), 451,277 records and
139,280 events mirrored, `cache_source` prebake on both; Medium -> Planetarium -> Medium there leaves the fingerprint
as it was. What a light tier DID switch off until that day was the Sun's Fury's own Watch (the Sky events card and
storm row, the default bookmark: `kNeedAurora`, "the storm night is the aurora"), which read as the storm being off;
it needs nothing of the tier now (`skyEventNeeds`, SatelliteSimSkyEvents.cpp; `defaultBookmarkNeeds`): the night's
dead satellites, collisions, debris and re-entries are points every tier draws, the dust Gaussians every tier but
Potato. A geomagnetic storm's Watch and "Watch the aurora" still need the aurora. **The wait after a jump is the
prebake's replay, on every tier**: sim time holds at the mirrored frontier with the banner "Computing the debris
cascade: day N of M" while the worker replays the shipped events (no sampling): 2.3-3.0 s to day 57, 24-31 s from
there to the Betelgeuse Watch's day 170, Planetarium and Medium alike (two runs each, before and after the Watch
change; Planetarium 2.76 / 2.33 and 24.5 / 26.9 s, Medium 2.28 / 3.00 and 27.8 / 31.0 s on a machine shared with six
other agents). After the change the fingerprint above is also what Potato shows in a Medium -> Planetarium -> Potato
-> Medium walk at day 57.

- **The story's dates (2026-12-10, the user's re-date to the FCC grant's schedule).** The epoch is one solar rotation
  after the real total solar eclipse of 2041-04-30 (greatest 11:52:31 UTC over Angola, the "Great African Eclipse"),
  and 30 min after the Great Comet's closest approach (2041-05-29 02:30, meteor storm ZHR ~6600 at the arrival): the
  CME strikes while the Earth is inside the comet's debris. **The link is narrative and timing only: no comet-debris
  kill term is modelled** (an honest estimate is 0.04-0.08% of Starmind against the CME's 1.5%). `kFuryArriveT` is in
  `worldHash`, so the epoch alone made every shipped prebake stale (`kCacheVersion` 22 unchanged). Rebaked 2026-12-11:
  `data/kessler/suns_fury_860a1d0f8478145e.pak` (43.6 MB, 1100 days, 30.1 M events, 13 min wall with
  `tools/make_kessler_prebake.py`, whose `cme` constant follows the epoch). **The history until 2026-12-30** (today's: "The shipped
  pack" below): the first
  collision 2041-05-29 03:21:32 (21.5 min after the arrival), 10% destroyed 2041-07-10 21:28:49 (day 42.8), 50%
  2041-08-17 02:03:46 (day 80.0), 69.6% on 2041-10-15 (day 139), 70.3% 2042-01-13, 71.2% 2042-10-15, 71.9% 2044-05-15
  (it levels off as before; the 2037 history reached 10% on day 57 and 50% between days 71 and 139). Other numbers
  in this file are the 2037 history's unless dated later. rosterLife's born / gone are int32
  seconds from the epoch (+-68 y: the 2019 births fit). `kFuryBookmarkT` = epoch + 3.5 h.
- **Brightness mitigation does not change the world (2026-12-11, issue_20261211_121804).** `buildWorld` gives a
  roster object flying its constellation's `type_mitigated` variant the BASE type: the engine reads the type for
  mass, area and debris shares only, and the variants are the same 3000 kg satellite (their measured mesh fills
  differ by 0.2-1.6%, the models' triangulation). With the variant's own index `worldHash` moved with
  `photometry.brightness_mitigation` (roster part 5f5c2fa03f2ddacb, world e3486f5ffe7dadda, against the default
  860a1d0f8478145e), so a player with it on never matched the shipped prebake and every jump past the CME
  computed the cascade live (~1-2 s a day: minutes to reach Betelgeuse, day 210). Now both settings are world
  860a1d0f8478145e: a jump to 2042-01-01 (day 217) replays the prebake in 24 s (RTX 3070 Ti; replay is
  applies-bound, ~9 days a second there), and a second jump to the same date is 0.2 s.
- **The flare's sunspot group** (`SatelliteSimRefraction.cpp` fillSunspots, the block after the 48 hashed slots; drawn
  by sat_sky.frag `sunspotFactor`, complexity `cx` 2): heliographic latitude +14 deg (in the ecliptic-pole frame the
  spots use), crossing the central meridian at the flare (2041-05-28 09:30 UTC), carried by the differential rotation
  (13.58 deg/day synodic at 14 deg, one turn = 26.5 d) and on the disc for TWO passages: the one before the flare's
  (over the east limb 2041-04-25 ~06 UTC, 19 deg east of the central meridian at the 2041-04-30 11:52 total eclipse,
  which is 27.9 d before the flare: "a sunspot larger than any on record, turning toward the Earth"; over the west
  limb 05-08 ~12 UTC) and the flare's own (east limb 05-21 ~18 UTC, west limb 06-04 ~01 UTC). `lonCM` adds one turn
  for times earlier than half a rotation before the flare; grown from flare - 38 d to - 30 d (it comes over the
  east limb still growing), decaying from + 9 d to + 20 d. Its size is `refraction.fury_spot_msh` (`furySpotMsh`, default
  12000 millionths of the solar hemisphere, umbrae + penumbrae; clamp 100-40000): the half-length E = 0.24 sqrt(MSH /
  5250), every spot scaling with E. The shader draws it as a complex: the leader a merged penumbra holding five umbrae
  (0.40-0.65 of the leader radius, spread over 0.85 of it), followers 0.85 / 0.45 x the leader (ordinary groups 0.70 /
  0.34, two umbrae). At the default: E 0.363, leader radius 0.111 R, umbrae ~3200 MSH, the group 0.54 x 0.25 R (510" x 230"
  on the true 944"-radius July disc, 780" x 360" on the 1.5x drawn one; the leader 210" across on the true disc). For scale: Carrington's 1859 group ~2300 MSH, April 1947's (the
  largest recorded) ~6100. Measured with a numpy port of `sunspotFactor` (spotted = the photosphere under 0.9 of its
  level); until 2026-11-17 the group was E 0.24 with the ordinary delta look: 3970 MSH (umbrae 860), leader radius
  0.074 R, the group 0.32 x 0.15 R (305" x 140" true, 466" x 215" drawn). Visible through the eclipse glasses (sky-bodies.md "The Sun as an object") and by eye wherever the disc
  is dim enough to leave the saturation (a low Sun).

- **Everything is a pure function of sim time:** an append-only EVENT LOG (`kessler::Event`: kill, bump,
  collision, explosion, ASAT; origin engine / seed / user) with born / dead / end SECONDS since the epoch. Going
  back before an event just stops drawing its debris and brings the satellites back. Random numbers come from
  hashes of (seed, ids), never a shared stream, so results do not depend on threads or order. **Bump
  `kCacheVersion` (SatelliteSimKessler.cpp) whenever the world's logic changes**: the cache key does not see code.
- **Dead satellites stay roster records** (kesslerBuf words 2i / 2i+1 = dead second, end second; since 2026-10-20 the
  deployment era's born / gone words follow from 2N: CLAUDE.md "Launches" > The deployment era): they keep
  their orbit and TUMBLE (`deadTumble`: an integer period 40-600 s and a phase from the index, the angle taken mod
  one period from the scenario's whole seconds, exact at any date; CPU mirror in `orbitElemsOf`, which therefore
  depends on the current sim time for roster satellites), never manoeuvre (engine: passive), and drag sets their
  end (re-entry). The first cut made each dead satellite a pool record: the pool passed 2M records by day 120.
  A dead one leaves its slot and sinks, whatever its constellation: "Clusters" below (`kessler::RosterLaw`).
- **Clusters: drift, dissolution, cascades, crossings (2026-12-30, issue_20261229_212049 "How do these starminds get
  isolated? ... two clusters that intersect each other").** A Starmind cluster is a ring of 10 within 1.5 km (3 km across).
  The rules, each with its source or marked *assumed*:
  - **Drift** (`RosterLaw`, 16 B a satellite, a closed form of time: `rosterDriftAt`, GPU `sat_orbit.comp rosterLaw`,
    five words after the roster's born / gone words, `kLawWord0`). Dead, a satellite moves along its track by `kick` x tau
    (its semi-major axis is off by a normal error of 3 m, *assumed*: the width of a kept slot; plus the push of what hit
    it, -(m/M) v^2/(2V) for a grid hit) and by drag (Cd 2.2, mass and area of its type, a tumbling area factor 0.75-1.25
    *assumed*, one exponential atmosphere at its height, the storm's thicker air as extra drag seconds, `stormDragS`). It
    runs ahead of its slot, sinks (h falls by -H ln(1 - s/T)) and its plane turns with the lower orbit's J2 rate. Against
    a Cowell integration (J2 + drag, 20 members, shells 575 / 720 / 985 km, days 1 / 10 / 60): 180 of 180 within 10 %, all
    but one time under 1.2 %. Median way from the slot after 1 / 10 / 60 days: 90 / 3,800 / 110,900 km at 575 km, 15 / 600 /
    15,000 at 720, 1.1 / 56 / 1,460 at 985: a low cluster's dead leave within hours, a high one's within weeks. The
    shader (two-float sums) agrees with the CPU's doubles to 10 m (p99) at day 120; within `nearRadiusM` the CPU's place
    is drawn.
  - **The operator** (`World::clusterOps`, once a day; *assumed*, no operator has published its rules). For the storm phase
    (`stormBlindS`, 3 days) nobody dodges or keeps station. After it a cluster that lost members closes ranks once (its
    survivors evenly round the ring again), and a cluster is spread to twice its radius once, when each member can expect
    `spreadHitsPerYear` (1) fragment hits a year. That is read from the density grid along the cluster's own plane, so it
    follows the debris by height and inclination; a rate that drops below the limit again starts the wait anew
    (`planeOverS`, kept in checkpoints and snapshots). Neither move comes at once: each cluster waits its own time, 3 to 30
    days from its index (`operatorReactMinS`, `operatorReactMaxS`), and a damaged one closes ranks before it spreads. The
    limit and both times are assumptions. A move takes half a day. Working members of one cluster never collide with each
    other: they all fall together. Share of the clusters that has closed ranks / is spread (offline roster): day 10 2.7 / 0.3 %, day 30
    23 / 32 %, day 60 32 / 94 %; at most 21 % spread within one week.
  - **Contacts** (`scheduleContacts`, EV_BUMP, origin engine): a dead member on its way out can touch its own mates; the
    law says when, each is pushed by up to 0.3 m/s and dies with p 1/2. They wait in `contacts` (journaled, in snapshots).
  - **Impact cascades** (`cascadeHits`): a catastrophic breakup's own fragments (1 cm to 1 m; both sides' streams) are
    flown for 15 min at the mates within 12 km, in BOTH clusters. A hit disables; one of 40 J/g or more breaks the mate up,
    whose fragments fly in turn, until nothing more is hit. Mates disabled per breakup, against a brute-force run of every
    fragment: 5.30 / 5.35 at 0.3 km/s, 3.68 / 3.70 at 1.3, 2.12 / 2.03 at 14.8. (It was a flat 60 % of the ring.)
  - **Two clusters crossing** (`sampleCrossings`, `crossing`): the cube test put a pair together anywhere in a 20-km cube.
    Two orbits in different planes meet only at the two nodes, and only when their radii there agree within the two bodies'
    size; the chance per passage is 2 sqrt(rr^2 - dR^2) / (cos(alpha/2) 2 pi R). Drawn for every dead member against all
    others; the pair is one that passes there together, moved along its track by the least that makes it exact (`trim`,
    median 22 km, 90 % under 630; drifted loners up to a third of a turn). The event has the time and the place of the
    real meeting (miss under 26 m between centres, median 12). `directPairs` adds every further pair of the two rings that
    touches in the same passage. That is rare (one in the ~5,000 cluster pairs of 60 days): 97 % of the pairs have a loner by then, and the
    rings of counter-rotating planes seldom line up. The hits that follow in a pair of clusters come from the fragments.
  - **Order and replay.** `World::stepEvents` is the one way a step's engine events enter the world: crossings solved, all
    applied in time order, what follows from them (`kEvChain`: mates hit, further pairs; contacts) between them at its own
    time. Followers are never stored: the pack holds the (a, b) of the first hits only, and sampling, the pack's replay, a
    rollback's re-run and applying one by one give the same bits (`World::derived`, `keyOf`). A replay loop must call
    `stepBegin` and then `stepEvents` in EVERY step, also one without events.
  - **What it did to the history** (made-up roster, the same for both engines, day 0 = the arrival): dead 5.8 % at day 45
    (13.8 % before), 10 % of the Starminds destroyed at day 87.25 (63.0), 50 % at day 111.75 (79.25). The scripted chain of
    bumps and the flat 60 % had killed several times what the fragments do. By day 60 51 % of the clusters are whole, 44 %
    damaged, 5 % dissolving; by day 100 5 / 41 / 51 % and 3 % gone. SSO against SSO stays the largest family of cluster
    collisions. "Destroyed" here = Starminds broken up or gone. The app's dates
    (event windows, day 42.8 and 80.0 with the old engine) count every satellite that is dead or gone: another quantity ("The shipped pack" below).
  - **The shipped pack** is `data/kessler/suns_fury_6bb1aa81d13975e1.pak` (baked 2026-12-31, `kCacheVersion` 23, 42.2 MB, 1101 days, about
    29 M engine events; Starcloud and the 50,000 mirrors in the roster). `kessler prebake require=1` says whether it is this world's.
  - **The pack before it** (baked 2026-12-30, the same version): `suns_fury_0ffa6f34664e54f3.pak`, 43.3 MB, 1100 days,
    30.1 M engine events, 18.7 min with other builds running. Two live computations (this bake and a run at the user's
    settings) have the same fingerprints at days 30, 45 and 100, and the replayed pack has the bake's at days 30, 45, 100 and 163 (events
    e1fd0cdfe4eaf3a1, pool 103cd9d147d4e87d, roster f91391c5adf60539, laws 1a078d677bce15e0).
  - **Today's default history, the app's own dates** (event windows; dead or gone, of the satellites there at the arrival; prebake
    6bb1aa81d13975e1, baked 2026-12-31 with Starcloud and 50,000 mirrors, measured at 1 mo/s on 2026-12-31; the 2026-12-30 history
    in brackets): first collision 2041-05-29 03:01:15, 75 s after the arrival (the same), 10 % 2041-07-25 22:27:35, day 57.8 (day 76.9),
    50 % 2041-09-16 07:51:04, day 110.2 (day 124.9), 66.1 % on 2041-12-25, day 210. A share read right after a jump of the clock is that of
    the replay still running (`time_held`, `frontier_days`), not of the date: let the clock run there.
  - **Frame times against the build before** (2560x1369, the user's settings, one launch each, median of three, ms, old / new).
    The report's view, day 43, at 1x: GPU 15.6 / 14.9, Kessler CPU 1.2 / 1.0. Day 100 at 1x: GPU 16.4 / 17.9, frame 17.0 / 18.6, Kessler
    CPU 8.6 / 7.0, the orbit pass 6.1 / 8.2. On day 100 364,122 satellites are dead or gone, where it was 996,410.
  - **The full record store is a known limit** (offline, made-up roster). All 5,000,000 slots hold living records from about
    day 100 (day 73 with the old engine). A living record never loses its slot: slots are reused 300 s after their record is
    gone. But a breakup in a full store gets no record at all (maxRec 0): its pieces over 1 m are neither drawn nor hit
    anything, only its small fragments (the density field) go on. Slots are freed in `addRecord` only, which is then never
    called, so the store stays shut. Freeing them in `stepBegin` as well replays exactly, but at day 125 86 % of the
    breakups still find no slot, while the log is 78 % longer by day 160: left out, the pack would grow several times.
  - **Drawn.** The projectile of a crossing is there itself, with whoever still flies with it: `kesslerTrimAt` glides the
    cluster of the event's b (b alone once it is adrift) to its trim over 3 to 24 h before the impact and back after it, a
    pure function of time and log (`kesslerTrimTick` keeps the crossings of the 50 h round the shown time). No stand-in is
    drawn then (`KCollVis::real`). Mates hit show a flash, a sunlit puff and the "Debris hit ..." toast at their own times
    within 100 km, or anywhere for the selected or followed satellite's cluster. The selection's panel says "Cluster damaged:
    7 of 10 working" and "Flying with 8 mates" / "Drifted out of its cluster 12 days ago" (12 km along the track).
    Harness: `kessler crossings`, `kessler state` -> `clusters`, `collisions_near` -> `real_projectile`, `miss_m`.
- **Only what can be seen is a record (round 2, the user: "optimise for what is visible").** Pool records are the
  LARGE pieces, Lc >= 1 m (`WorldSettings::LcRecord`), weight 1 (beyond `maxRecordsPerEvent` 96, tapering as the
  750k pool fills, each stands for several); the largest is 0.15 x the larger object's bounding diameter (<= 25 m:
  a 72-m Starmind leaves ~11-m pieces; it was <= 4 m for everything), and their mass never exceeds 60% of the
  parents'. When a satellite over 20 m shatters, its **appendages shear off whole** (`addStructuralPieces`: 2-6
  array sections and 1-2 radiator sections of up to 0.15 x its size, 10-50 m/s), which the size distribution
  (made for compact bodies) leaves out. Each piece is drawn with the **debris kit** (`tools/make_debris_models.py`
  -> `data/satellite_models/debris_{panel,radiator,chunk}_{s,m,l}.json`: a torn, folded array section with a spar
  stub; a radiator section, white paint + OSR tiles, with its manifold; a piece of bus with MLI and fittings),
  appended as types at load (`kDebrisKit`, 16-lobe budget). The kind follows the parent's surface
  (`SatelliteType::debrisArrayShare / debrisRadiatorShare` from its facets' material presets), the class the
  fragment's area, and the area is SNAPPED to the class's mean area (`meanAreaM2`), so its flux scale is 1: it is
  drawn as a mesh close up and Go to works. Large pieces tumble slowly (seconds to minutes a turn: long glints).
- **The small fragments (0.1-1 m) are a density field** (`kessler::DebrisGrid`): each breakup's small population
  is 16 statistical orbits (stratified in size, weight N/16, their own drag deaths) spread over their whole orbit
  into 20 km x 2 deg x 45-deg-heading cells (ECI longitude averaged), fixed-point counts so adding and removing in
  any order is exact. The engine tests every object against it: rate = sum over headings of n x vRel (from the
  heading difference, + 300 m/s) x pi (r + 0.15)^2 x dt, and a hit's projectile size is drawn from the power law
  (most are 10-cm, tens-of-gram pieces: with the cell's mean mass nearly every hit was catastrophic, 1.1M of them
  by day 60). Small-small collisions are not modelled. They replaced 750k representative records of 10-cm
  fragments, invisible (magnitude 13-17) and mostly colliding with each other.
- **Breakups: NASA Standard Breakup Model** (`breakupCollision` / `breakupExplosion`, `BreakupSizes`):
  catastrophic above 40 J/g, N(>Lc) = 0.1 M^0.75 Lc^-1.71 (explosion 6 Lc^-1.6), Lc >= 10 cm, bimodal A/m,
  lognormal dv. A hit that changes nothing visible (no large piece, a surviving projectile, no kill) is not
  recorded. A catastrophic breakup's fragments are flown at the clusters it happens in ("Clusters" above), a player's at
  everything around it (`blastChain`, "A player breakup's debris hits its neighbours"). A cratering hit kills a
  satellite with p 1/2.
- **Collisions keep momentum, as two streams, exactly (2026-10-30, issue 20261029_213225; 2026-11-03,
  issue_20261030_180204, kCacheVersion 20; the shipped prebake is still version 18 until it is rebuilt, so the cascade is
  sampled live meanwhile):** a catastrophic pair collision's fragment keeps a share beta = 1 - 0.8 u^1.5 (u hashed per
  piece: 0.2 .. 1, mean 0.68) of its parent's velocity relative to the pair's centre of mass, plus the ejecta kick
  (`planFragments`); then all the records are shifted together so their mass-weighted mean velocity IS the centre of
  mass's (the shares keep momentum only on average: over a breakup's few dozen records drawn at random sides and masses
  the centroid was tens of percent off). The small population does the same (`planSmall`: each sample on its side's
  velocity drawn toward the centre of mass, then the samples shifted to it), and the event's `vel` (the dust cloud's
  orbit, the tracker's Watch, the bands) is the centre of mass's. Until 2026-11-03 both the small population and the
  dust kept the TARGET's velocity: after a head-on hit half the broken-up mass and the glowing dust stayed with the
  target's formation (the report's "debris hangs out with the satellites in formation"). The debris spreads ALONG the
  relative velocity: each parent's pieces run on its own way, the contact zone's slower in the middle. Measured
  (harness `kessler poscheck ev=` -> `momentum`, the report's Starmind pair, 2500 kg each, 15.0 km/s head-on, 66
  records): the centroid relative to the target's own orbit 7502 m/s against 7502 predicted at +10 s (ratio 1.000,
  58 m/s across), 0.997 at +60 s (orbital divergence); the target's pieces 2.5 km/s and the projectile's 14.0 km/s along
  the impactor's travel. The 2026-10-29 first cut moved every piece 0.8 of the way to the centre of mass: one cloud,
  the parents indistinguishable.
- **A pair collision seen up close (2026-10-30, `kesslerFillCollisions` / `kesslerCollisionJobs`, render only):** the
  engine finds a pair together at its step's sample time and spreads the event through the 6-h step, so at the impact
  the projectile's own record is thousands of km away (apply carries the encounter onto the target). For the pair
  collisions within 3000 km, the projectile is drawn on that approach line (`kesslerCollStandIn`: the target's state +
  the relative velocity in its radial / along / normal frame x (t - te)) for the last `kCollApproachS` (45 s): its mesh
  in its own reserved launch chunk (`kCollMeshSlots` 8, below the arm's; not selectable), a sunlit point while
  unresolved (evaluator photometry, kFireBuf). At the impact a flash (kinetic energy of the smaller body x 1e-3 over
  ~0.2 s: a Starmind pair at 2.3 km/s ~-12 mag at 1000 km; capped at flare 400, light curve 0.8 e^(-t/0.08 s) +
  0.2 e^(-t/0.3 s)) and an emissive fireball expanding at 0.15 of the closing speed for 3 s, white cooling to orange
  (e^(-t/0.2 s)). Its resolved peak is capped at ~1.2 of displayed white at its hot size (its size at 30 ms, sHot),
  and its surface brightness then falls as (sHot / s)^2 as the vapour grows. The real
  projectile record is untouched (it vanishes far away at the same second). The candidate list is cached over half an
  hour and rebuilt when the log changes. Harness `kessler state` -> `collisions_near` (in_s, vrel, standin,
  `standin_to_target_m`, target_range_m), `collision_flash`.
  - **Impact timing (2026-11-03, issue_20261030_180204):** the roster's dead / end words are whole seconds, so a target
    hit at te = 2702.14 s was drawn dead (its tumble swung the arrays into the Sun: a white "torn" shape) from 2702.0 s,
    then gone: "they turn into debris before the collision".
    `kesslerRosterHold` keeps the two bodies of a collision drawn up close (every mate its fragments reach has an event of
    its own) at the words they had until the continuous time
    reaches te, then puts the real words back (never over a word the worker rewrote). Pool pieces are gated by their
    event's time since 2026-10-30 (`kesslerShowGen`). Frame by frame on the report: the target drawn whole at te-0.141
    / -0.050 / -0.010 s (it was dead from te-0.142 s), 4 satellites held, the 11 new records appear at te.
  - **Death attitude and the debris front (2026-12-15, issue_20261215_200601):** a dead roster satellite is posed by its
    law at the whole second it is drawn dead from (nadir / velocity turned back along the orbit by n tau, the Sun as
    now; the joints evaluated there, so a sun-tracking array stays where it was) and that pose turned about its tumble
    axis by `deadTumbleAngle` = rate tau + delta smoothstep(tau / 30 s), delta the absolute tumble phase at that second:
    0 at death, the old absolute phase ph0 + rate (t - epoch) from 30 s on (so a hold released later, or a jump past
    the death, moves it by the orbit's turn over the held seconds only, < 1 deg). CPU `evalGroupPoses` (AttGeometry
    deadOp, from `orbitElemsOf` via `satDeadAttitude`), GPU `sat_orbit.comp` (deadAng / deadBack on F0-F3, so the
    occlusion job follows); pool records' forced tumble keeps the free frame. Before, the root's frame was replaced by
    the free tumble frame the instant the word flipped: 60-180 deg in one frame, -13.4 to -20.2 mag on the report.
    `kesslerRosterHold` holds a satellite the impact only KILLS (dead word that second, end word not) at the next
    whole second and keeps it held until 30 s past that (KRosterHold::tRel), so the tumble
    starts at 0 from a whole second on both sides. A satellite only ended (destroyed) is released at te, as before.
    Reverse play into an impact from past the release re-holds the mates at te: they step back to their law's pose by
    the tumble they had built in under a second (< ~10 deg). `refreshDeadLabels` (each frame) rewrites the followed
    and selected roster satellite's " (dead)" when it disagrees with its dead word.
  - **Scrubbing back re-arms both gates (2026-11-04):** a step back in time (`tNow < kShownT`) revisits the generations
    born in the second it lands in (`[lo, hi]` instead of `(lo, hi]`), and `kFirstBounds` is kept (pruned with the
    indexes after 30 days) instead of dropped once its second was entered; `kesslerRosterHold` forgets its scans on a
    step back (`kHoldLastT`). Before, after watching an impact once, a jump from te + 1 ms / 0.2 / 0.5 / 1 s back to
    te - 0.05 s showed the breakup's pieces (a white starburst of its own debris) and no held satellites, and so did a
    1 h 45 min rewind and stepping forward. Measured on the report: `collisions_near` -> `pieces_shown` 0 and 4 roster
    holds at te - 0.05 / - 0.01 s on the first pass, after each of those rewinds and after a 6300-s rewind; 66 pieces at
    te + 1 ms every time; the rewound frames match the first pass (mean abs diff <= 0.28, the -0.05 vs -0.01 s floor 0.50).
  - **Impact frames:** the frame whose sim interval (last fill's time, now] holds te, and the next one, show the flash at
    its peak whatever the time scale (at x1000 a frame is ~16 s: the 3-s flash fell between frames). Harness `kessler
    state` -> `impact_frames` (frames_shown, age_at_cross_s, frame_dt_at_cross_s, flash_at_cross), `impact_frame`,
    `roster_holds`.
  - **The fireball does not engulf a nearby camera (2026-11-03, issue_20261030_180204 follow-up):** the cap used to
    grow with s^2, so the vapour at +0.5 s (sigma ~1.1 km at 15 km/s) was as bright per pixel as the young fireball,
    and its 0.25 / 0.7-s tail kept it at 0.13 of the peak: from the reporter's shot 4 (~1 km off) 98% of the frame was
    tinted brown at +0.5 s. With the hot-size cap and the 0.3-s tail: 7.7% (the mask's floor, moving points), the
    point flash at the crossing 375 -> 361, still flare 360 in the impact frame at 16 s and 60 s frame steps. Mask: luma
    over the te-0.24 s frame by > 8/255.
  - **The impactor is selectable:** the stand-in is listed as a transient (`SelTransient` kind 10, a = the projectile's
    satellite) by `kesslerFillCollisions`; a click on its point or its mesh (`rocketMeshSlotToTransient` maps the
    collision chunk) selects it, and the selection's slot takes its state and own attitude (`kesslerCollTransientElems`).
    The panel reads "<name> - on a collision course, impact in x s (v km/s closing)"; it lapses 2 s after the impact.
    `collisions_near` -> `standin_screen_px` is where to `select at`.
  - **Masses:** the pair's masses are the world's (`kesslerTypeMassKg`: the type's, else `defaultMassKg`; a Starmind is
    3000 kg since 2026-11-30, the filing's; 2500 before — the first cut read 500 for types without a mass), and the flash's fireball rides the mass-weighted
    centre of mass along the relative velocity turned into the frame at te (it used the sample time's ECI vector, up to
    6 h of orbit off).
  - **The sound:** one hit per collision on the `impact` layer (sound.md "Collision sounds").
  - **Grid hits are drawn up close too (2026-11-14, issue_20261114_113233):** a hit by one of the small fragments (`b ==
    kSmallRef`, the density grid) breaks a satellite up exactly as a pair collision does, but the list took pair
    collisions only, so a dead Starmind shattering 0.8 km in front of the reporter (ev 195142: 2.57-kg fragment at the
    event's vRel, 2.6e8 J, 41 records) had no flash, no sound and no roster hold. `kesslerCollPair` now builds a grid hit
    too (`KCollVis::grid`): the target is the record, the projectile has none (prj UINT32_MAX, no stand-in, no mesh, no
    selectable transient), its mass is the event's `mProj` and its speed `vRel`; the engine keeps no direction, so the
    fireball's drift (mP / (mT + mP) of it, negligible) takes one hashed from the seed. Grid hits outnumber the pair
    collisions ~10-20x, most of them tens-of-gram pieces cratering a fragment, so one is drawn only when its peak flash at
    the eye (`kesslerCollGridMag`, the flash's own light model) is at or brighter than `kCollGridMaxMag` (magnitude 1).
    Measured within 3000 km of the reporter's orbiting eye, an hour each, day 72 (grid / of them at or under mag 3 / 1 /
    pair): 05:40 40 / 27 / 5 / 2, 04:40 28 / 17 / 5 / 3, 02:40 5 / 3 / 1 / 0, 22:40 4 / 2 / 0 / 0, 05:58 35 / 20 / 6 / 4:
    at magnitude 1 the grid hits drawn are about as many as the pair collisions (a cut at 3 drew 20-27 an hour). Harness `kessler state`
    -> `collisions_near[].grid`, `target_screen_px`; `events_near` (every logged event within 3000 km, 120 s back to 60 s
    ahead: kind, parties, `b` "small" for a grid hit, `flash_peak_mag`, `drawn_up_close`) and
    `collisions_3000km_last_hour` {pair, grid, grid_catastrophic, grid_drawn}.
- **The dust up close:** a cloud starts at 0.2 s of spread (was 1 s: ~sv wide at once), and a resolved piece's light is
  its surface brightness (pi x radiance per unit solar irradiance x "Dust cloud brightness"), blended geometrically from
  the point units (toSky, ~10 mag over a surface's physical brightness) as its smallest sigma goes 1.5 -> 8 half-res px:
  from 790 m a young cloud at x30 was a grey-white screen. Distant clouds are unchanged. Setting
  `kessler.collision_closeup` (no UI, default on) switches the stand-in and the flash off (the A/B). QA script:
  `tools/harness/scripts/kessler_collision_closeup.satcmd`. Open: in that view the target ring's own sprites bloom into
  large white ellipses around the impact whether the stand-in is drawn or not (present in the report's shot 1), hiding it.
- **Pool records** (`kessler::PoolRec`, 64-B `GpuKepOrbit` in kesslerBuf from `poolWord0`, satellite indices
  from `activeSatCount` on; appended to the CPU's `satOrbits` with `poolSlot()`, so every index-based path works).
  Keplerian with **relative J2**: a child keeps its parent's rates plus the J2 DIFFERENCE between them
  (`recordFromState`), so a cloud spreads around its parent's plane without the roster needing J2 of its own.
  Drag (`decayTime`, Vallado's exponential atmosphere x the storm's heating, `stormDensityGain` 7) sets only the
  death second; orbits do not visibly decay (keeps the GPU exact). From 12 days after the CME (the storm's density
  factor is exactly 0) lifetimes come from a lazily filled table (`World::lifetime`: height x log cdAm, log
  interpolated; a breakup makes ~110 of them: apply time 10.7 -> 3.5 s over 30 days). `sat_rebake.comp` re-bakes
  the pool's phases with the same exact fixed-point turns as the roster.
- **The dust clouds** (round 2, `kesslerFillDust`, `cloud_march.comp` `dustCloudsCS`, binding 23): every breakup of
  the last 3 h with dust (`Event::dustKg` = 5% of the broken-up mass, 30% of it for cratering) is a sunlit cloud
  following its parent's orbit (`Event::pos/vel`), spread by the small fragments' rms kick (`dvSmall`, clamped
  80-500 m/s). **A tube along the orbit (2026-10-20, issue 20261019_231126):** the fragments' positions are the
  Clohessy-Wiltshire solution for isotropic kicks; the cloud is cut into pieces along y (arc length on the parent's
  orbit, the profile's sigma sv sqrt(a^2 + b^2), a = 2 (cos nt - 1) / n, b = 4 sin nt / n - 3t), each piece the
  fragments at that y: radial mean / spread conditional on y, cross-track sv |sin theta| / n with theta = nt + y / r
  the angle THOSE fragments travelled since the breakup (so the tube pinches through the breakup point and its
  antipode, where every fragment's orbit crosses, not at one time for the whole cloud); floors ~30 m + 2% of the
  saturated width, and half the bow of a piece's straight extent. Pieces sit at k D with an along-track sigma 0.8 D
  (the centres' spread deconvolved so the sum keeps the profile), D a CONTINUOUS function of age: min(the spacing
  whose straight +-1.6 D bows < width / 3 from the arc, half the profile sigma), widened when the budget binds
  (every cloud gets 15 pieces, or fewer when it is small on screen: pieces are never closer than 3 half-res pixels at
  its nearest part, so a young or distant cloud is 1-5 Gaussians and the budget holds ~40 clouds, not 25; the rest
  shared out in proportion to what each wants; real-valued, so it never steps).
  The end pieces carry the profile's tails, so pieces appear with ~zero weight; lumps are a smooth noise in the
  fragments' along-track kick E[dvy | y], so they move and stretch with them. Each Gaussian gets a view cone (4
  sigma). It was up to 12 straight Gaussians ~2000 km long (ceil of the length / 1500 km), whose count stepped with
  age (the cloud's width jumped ~50% at 1 -> 2), plus hash lumps keyed by the piece index (reshuffled at each step):
  seen from orbit near the arc, straight "beams" crossing at kinks that stretched and glitched as time ran. Clouds
  are ranked by SURFACE BRIGHTNESS: amp / (along-track sigma x half-width + (nearest part's range x 0.02 rad)^2), a
  hash breaking exact ties (issue 20261020_221525, "Dust doesn't seem to appear anymore": ranked by amp / (nearest
  part's range, floored at 100 km)^2, a late cascade's dozens of IDENTICAL breakups strung past the eye (Starmind on
  Starmind) tied at the budget's cut and the cut's fade drew every one at ~0 — no dust at any gain — and those old,
  wide, faint clouds outranked fresh bright ones). A big parent's cloud is brighter as the square root past
  ~5 t of dust at the default gain (`kAmpKnee`): a 420-t station at x100 blew out the view. The cloud_march cost is
  unchanged (cascade day 1: 4.6 vs 4.7 ms; one station cloud 0.5-1.1 ms). Harness `kessler state` -> `dust`
  {gaussians, light_sum, range_km, sigma_km_geomean}; scripts `harness_runs/stationbk` (`user.satcmd`, `strip.satcmd`:
  the issue's own view, 30-s steps). Never narrower than a half-res pixel. The optical depth through a Gaussian
  is closed form (erf), single-scattered (0.6 HG(0.7) + 0.4 isotropic, albedo 0.25), Earth-shadowed at the ray's
  closest approach, extinguished, hidden by cloud from below like the aurora. **Units:** physical radiance through
  the point sources' scale (`toSky`: a cloud of magnitude m carries the on-screen energy of a star of magnitude m;
  kFluxToFlare x pixel solid angle / (the point style's reference flare x 1.27 px^2 x the sky exposure without its
  EV)). The sky's own radiance is not physical at night (the night exposure is only 5.5x the day's), so a physical
  value in sky units is invisible at any gain. "Dust cloud brightness" (`kessler.dust_gain`, x1 .. x1000, default
  x1000, the author's look; x100 before 2026-11-25): physically a cloud fades below the dark sky within minutes. **No pops** (issue 20261018_211013, day 81 at
  x1000: the budget was full and clouds near the cut snapped in and out as the view moved, and every cloud vanished
  at 3 h still bright): a cloud fades over the last 40% of its 3 h, and clouds near the budget's cut fade by
  priority between the cut and 3x it — never the first 60% of those kept. Harness `kessler state` -> `dust.clouds`
  (each drawn cloud's event, kind, dust kg, age, rank size, amp, cut fade).
- **A collision's dust streams along its relative velocity (2026-11-24, issue_20261124_193940 "Sat collision dust":
  "Dust explodes in a spherical shape"; kesslerFillDust, render only; setting `kessler.dust_jets`, no UI, default on =
  the A/B):** the tube above is the cloud of ISOTROPIC kicks, which a collision's dust is not: each body's material runs
  on along the relative velocity. For a collision whose pair `kesslerCollPair` can build (a pair, or a grid hit with
  its seed-hashed direction), a share `jetK` of the cloud's light is drawn as two STREAMS along vrel and the tube keeps
  the rest (the contact zone's vapour at the centre of mass, its isotropic kick capped at 0.25 vrel while the streams
  are drawn, back to the breakup model's sv as they hand over: the model's sv is a hypervelocity one, and a 0.9-km/s
  formation bump threw its core out at ~400 m/s, faster than its own streams, so the cloud stayed round). A catastrophic pair collision: the engine's own momentum
  model (planFragments / planSmall): the projectile's side forward at beta mT / M vrel, the target's backward at beta mP
  / M vrel (beta mean 0.68, sd 0.24), each side's light its mass share (the dust's momentum is the centre of mass's),
  jetK 0.75. A cratering or grid hit: the target's ejecta, a forward spray (1.5 + 2.5 g) sv and a back-spray (1 + 1.5 g)
  sv, light 0.45 / 0.20 of the cloud (jetK 0.65), g = the specific energy's place from 1/100 to 100x the catastrophic
  40 J/g. The cone's half-angle narrows with g: 40 -> 15 deg for ejecta, 30 -> 10 deg for a parent's own stream. Each stream is 7 Gaussians along its speed
  distribution (centres at mean +- 0.8 sd steps, own spread 0.6 sd), each placed by the Clohessy-Wiltshire map of its
  mean kick and kick covariance (exact for Gaussian kicks: CW is linear) and bent onto the sphere (below);
  the streams hand their light back to the tube as they outgrow CW (far end 1500 -> 3000 km, or age 20 -> 30 min). A
  young collision's cloud reserves 14 list slots for them in the tube's budget. An explosion stays round (no
  direction). The engine's records, small population and cache are untouched (no kCacheVersion bump, the shipped
  prebake still matches). Harness `kessler state` -> `dust.clouds[]` `jet_share`, `axis_ratio_major_mid`,
  `axis_ratio_major_minor` (the principal axes of the cloud's light, from its Gaussians' second moments without the
  pixel floor) and `major_vs_vrel_deg`.
  **The frames (2026-12-11, issue_20261211_185501 "Collision momentum": the dust's lobes square to the debris):** vrel
  is `KCollVis::vrelEci`, vrelL carried by the TARGET's frame to the impact (the direction the engine moves the pieces
  along and the stand-in flies in on; the raw ECI difference of the parents' velocities is not it: the engine samples
  a pair whose projectile is elsewhere, 4486 km away 8339 s earlier for ev 29594, and that difference is 27 deg off).
  The streams take its components in the CLOUD's frame at the breakup (the centre of mass's radial, along-track,
  normal from the event's pos / vel: the frame the CW map works in), and their horizontal offset (along- and
  cross-track) is bent onto the sphere with the local axes turned with it. Until then the target's components were
  read as the cloud's: one frame for a slow same-way pair, but a head-on pair's centre of mass moves mostly ACROSS the
  target's track (ev 29594, 15 km/s Starmind on Starmind: (-4, +207, -1276) m/s in the target's frame), so its
  along-track axis lay near the target's normal and the streams were drawn 82 deg off vrel. `major_vs_vrel_deg` is
  measured on the Gaussians as uploaded (centres, covariances from their inverses, light; ECI) against vrelEci; it
  compared the moments with vrel rebuilt in the same wrong basis and read 0.05 deg (it reads 63 deg on that build:
  the tube's share pulls the major axis). Harness `kessler poscheck ev=` -> `axes` (vrel, the drawn pieces' principal
  axis, the drawn dust's major axis, angles and screen projections). Measured, ev 29594 at +0.87 / +5 / +30 s: dust
  0.02 / 0.0002 / 0.001 deg from vrel (was 82 / 80 / 80), pieces 4.8 deg (their own kick scatter: each side's mean
  velocity is 0.6 deg from vrel), dust vs pieces on the reporter's screen 4.4 / 8.7 deg (was 59 / 62); the slow pair
  ev 29589 (1.11 km/s): dust 4.3 -> 0.004 deg from vrel, pieces 2.6 deg. World hash unchanged.
  Measured on the report's collision (ev 367420: a catastrophic pair at 0.879 km/s, 302 km off, 2037-10-05 16:11:48 UTC):
  ratio major / mid 1.02 at the shot (+25.7 s) and 1.016 at +60 s without the streams (major axis 86 deg from vrel); with
  them 2.16 / 2.12 / 2.12 at +5 / +30 / +60 s, major axis 0.03-0.23 deg from vrel, bit-identical on a second pass (the
  first cut without the core cap: 1.54). Cost there +0.43 ms GPU (22.98 +- 0.20 vs 22.55 +- 0.27, 3 reps, 1600x900;
  the cloud bucket +0.30). From that eye the streams lie partly along the line of sight: two lobes more than a streak.
- **Reflect Orbital mirrors under the Fury (2026-11-24, issue_20261124_194453; 95% since 2026-11-25):** a type whose
  attitude aims a ground site (`attUsesGroundSite`: Reflect Orbital's 55-m, 500-kg film sails at 500 km) carries
  `TypeInfo::stormLossP` = `kFuryMirrorLossP` 0.95 (hashed into the world), which replaces the altitude / inclination
  kill model for it in `stormSeedEvents`: each mirror is lost when its hash (channel 11) is under 0.95, so the lost set
  of a lower share is a subset of a higher one's, at arrival + 0.5 .. 13 h (0.5 + 12.5 h2^2: front-loaded on the density
  surge, through the ~13-h main phase of `scriptedStormShape`), as an ordinary EV_KILL. Why: the storm lifts the density
  at 500 km ~8x (`stormDensityGain` 7) to ~4e-12 kg/m^3; q ~1e-4 Pa on up to ~2800 m^2 of film is ~0.3 N, and a ~1-m
  centre-of-pressure offset (sag, uneven unfolding, the face canted toward a site) ~0.3 N m, which saturates a small
  satellite's wheels (~1-5 N m s) in seconds to minutes on a face-on pass while the magnetorquers fight a disturbed
  field. Only a mirror already feathered edge-on to the flow (a few percent of the torque), or in the Earth's shadow and
  safed, when the surge arrives keeps control: one in twenty (the user's call, 2026-11-25; 0.8 the day before). Lost =
  dead to the engine: passive (no avoidance), tumbling (its glint a brief flash), no beam, no ground spot, no cloud
  light (sat_orbit.comp `usesSite` needs `!deadNow`; the census skips it), and drag brings it down (`killRoster`: cdAm =
  2.2 x area / mass, ~3 m^2/kg for a sail, so weeks, not years). Measured, 95% (harness_runs/e1_new, worktree
  smokehaze): the storm night 2037-07-16 03:00 UTC 251 of 5000 in control, 41 beams (836 with the scenario off); the
  report's shot (Nuuk, 2037-10-08 09:24:33 UTC, day 85) 232 alive, 66 beams vs 1410 off, Nuuk 17 vs 356 (80%: 999 / 282 /
  75; the old shell model: 4810 / 1358 / 344). The arc of beams over Nuuk is a handful of single flares. `kessler
  fingerprint` at day 85.267 is identical across launches (95%: events 8f0958f32ef53661, pool ee8fdbbf9b34396a, roster
  902627f400fb4986; 80%: 7b5bafe1dbfd3ea4 / 87aed1ab7d0c1257 / 314b4b23ab7e69da in three launches). Computed live the
  cascade's first 30 days take ~7.5 s (0.27 s/day) and 86 days 33-51 s (0.39-0.62 s/day, machine shared). Cost on the
  storm night (3 reps, 1600x900, separate launches): 95% GPU 21.74 +- 0.07 vs 80% 22.02 +- 0.30 ms, CPU 4.07 vs 3.98; the
  mirror buckets (orbit + flare + points) 1.03 vs 1.09. Twelve stills ~1 s apart caught no more point glints with the
  Fury than without (12 vs 18 at 80%): a tumbling flat mirror's flash is brief and rare. Tumbling mirrors cast no ground
  light today (orbits.md "Proposal, not built: sun spots of tumbling mirrors").
  The shipped prebake was rebaked for the 95% world (2026-11-25, `tools/make_kessler_prebake.py`, 1100 days, 959 s of
  app time): data/kessler/suns_fury_b3dd558186539a35.pak, 33.7 MB, replacing 984125cb6235fb95 (the shell-model world).
- **The dust BANDS (2026-10-31, issue_20261030_175418 "Dust Clouds from kessler"; kesslerFillDust's ring pass):**
  past half an hour a breakup's dust has spread along its parent's orbit far past the point-like cloud the tube
  draws (the along-track sigma is `sv |4 sin(nt)/n - 3t|`: 2 900 km after 30 min for a 500 m/s kick, a whole orbit
  by ~2 h), so its tube pieces are long, thin, ~a millionth of a fresh blob's brightness, its surface-brightness
  rank falls away, and in a late cascade the next breakups — hundreds an hour by day 60 — outrank it: every drawn
  cloud was seconds to minutes old and the debris read as dense glints plus a few round blobs, no dispersed band
  (the report). Each event from 0.5 h to 4 h old is now drawn as a band instead: a chain of clumps (along-track
  sigma `kClump` 400 km, spacing 1.5 sigma, `kClumpsMax` 26) spanning the fragments' along-track 3 sigma, wrapped
  into a full ring once that passes the orbit, each clump with the fragments' radial (marginal) and cross-track
  sigma (20 km floor, `kWidMax` 250 km cap); the event's light (the tube's `Amp` with its age fade) is spread over
  the clumps x `kRingGain` 1.0 in the POINT sources' units — the same display layer as "Dust cloud brightness",
  because a resolved band at a physical surface brightness is ~6 orders of magnitude below the night sky. The
  bands have their own share of the list (`kRingBudget` 144 of `kDustMax` 384; the tube keeps the rest, so the
  cloud march's cost is unchanged: +0.3 ms at the report's view, the CPU kessler block +2.9 ms at day 60, where
  the frame is GPU-bound). The rank is cheap (from the event's own radius, mass and kick; only the drawn bands get
  their orbit propagated) and the bands' rank does not depend on the view, so camera motion never reorders them;
  the one at the budget's cut fades by priority (smoothstep from the cut to 2x it) so time does not pop it. The
  young cloud and its blobs, the fireballs and the point debris (`kFireBuf`) are untouched. At the reporter's view:
- **Near-field collision expansion & glittering micro-debris (2026-12-15, `issue_20261215_200902`, wave 20261215 `c09`).**
  `kesslerFillDust` previously clamped `tA = max(age, 0.2)` and added two `30 m` floors (`p.sy`, `floorW`), freezing
  initial spread for `0.2 s` while the cloud translated and spawning a 600-1600 m smudge at `t = 0`. Now `tA` uses
  `max(age, 0.005)` with a `2.5-3.0 m` parent-scale initial floor ramping smoothly to `30 m` over `0.5..5.0 s`, and
  `kesslerFillCollisions` keeps the prompt plasma fireball tighter (`2 + 0.045 * vrel * age`, `0.06/0.18 s` decay).
  Nearby collisions (`age < 60 s`, `range < 150 km`) emit a `GpuOrbitalColl` record into `SatelliteSimOrbitalFx.cpp`
  (`orbital_fx.vert/.frag`, post-TAA, D32F hardware depth-tested), drawing `2048` procedural instanced tumbling shards
  per collision along the bilateral `DustJet` momentum cones + subtle CW drift with anisotropic solar specular glitter
  flashes (`silver/MLI`, `gold Kapton`, `solar silicon`), crossfading smoothly into the volumetric dust cloud. Zero
  change to `Kessler.cpp` or `worldHash` (`439c6f9a1f13a280`).
  the widest band covers 135 deg of its orbit (37.5 % of an annulus), five bands 544 deg, 115 clumps, 40 km (2
  sigma) thick; the dust's own light lights 63 428 px over 2 display levels vs 8 410 before (+7.5x), the faint band
  0.29 % -> 3.13 % of the frame, bright specks -1.5 %, no new white. One event from 30 000 km: 14.9 deg at 31 min,
  74.3 deg at 2 h. Harness `kessler state` -> `dust.rings` {pieces, arc_deg_max, arc_deg_sum, width_km_max,
  bands[{ev, age_s, arc_deg, width_km, pieces, amp}]}.
  Since 2026-11-03 the bands run from 0.5 h until the event's HOUR is 11-14 h old (they fade by exactly the share the
  rings take: `shellRamp`, by the hour's centre age), each band's light also x exp(-age / 3 d), and a long band's
  clumps are at least 0.8 of their spacing along the track (`kClumpsMax` 36): a wrapped band's 26 clumps sat 1 660 km
  apart with a 400-km sigma, a string of beads.
- **The dust RINGS (2026-11-03, issue_20261030_175418 round 2: "dust clouds disperse as rings around the Earth";
  `kesslerDustRings`).** Every breakup's dust from ~12 h to 30 days old is a full ring around the Earth, merged by
  orbit plane: bins of 25 km in a, 1 deg in i, 4 deg in the node (a late cascade has hundreds of breakups an hour,
  ~150 000 events in the window, 2 224 plane bins at day 61). A bin keeps light-weighted sums (light, normal, a, a^2,
  the fragments' widths, the node-spread terms, mean age) with the weight amp x exp((te - t0) / 3 d), so as sim time
  runs only the HOUR entering (centre age 11 -> 14 h, faded in) and the hour leaving (30 d) are scanned, whole hours
  added and removed exactly; a rollback / clear (`kEventsRev`), a gain change, a time jump or a 5-day-old t0 rebuilds
  it (one scan of the window). Only near-circular orbits with the perigee above 150 km count (a sub-orbital breakup
  was a 3 600-km "ring" inside the Earth and, as the narrowest, took the budget). Widths: the fragments' orbit-averaged
  radial 2.55 sv / n and cross-track sv / (n sqrt 2) sigmas (20-250 km), + the spread of a and of the planes in the bin,
  + the node spread k x age (k = a sin i x the rms difference of the J2 node rates from the kicks' da and di, / sqrt 2:
  the pool's records carry exactly this relative J2, so the ring widens where its pieces do; a 51.6-deg ISS ring 95 ->
  151 -> 302 km at 1 / 3 / 7 days), capped at 1 500 km. Light: the bin's sum x exp(-age / 3 d), knee'd at 2e4
  (above it as the square root: a lone satellite's ring is ~1e4, a cascade bin's raw sum ~6e6 at x1000) x 120
  (`kShellGain`) x `kessler.dust_ring_gain` (no UI, default 1), in the point sources' units. Drawn: the brightest bins
  by surface brightness, 24-64 clumps each (spacing D = 0.8 sqrt(a wR), along-track sigma 0.6 D, so a straight clump's
  bow at 2 sigma stays under half the radial width: with 0.8 D sigmas and D = sqrt(4 a w) the ring's edge was a
  zig-zag, a star around the Earth), `kShellBudget` 256 Gaussians (kDustMax 384 -> 640), the ring at the cut fading by
  priority over 1x -> 1.5x the cut (2x drew 3 rings of the budget in a cascade). The full ranking (~1-2 ms for 8 000
  bins) runs when the sums change or sim time moves 10 min, at most every 0.25 s of wall time; the kept top 64 are
  re-ranked each frame. **Cost** (interleaved A/B in one app, 3 reps, `kessler.dust_rings` false = the bands of
  2026-10-31 alone): the report's view at day 61 (170 km, cascade, x1000) GPU 16.45 vs 16.41 ms (cloud_march +0.18),
  a second set +0.74 (cloud +0.60); the cascade from 12 000 km +0.11 (+0.10); one ring +0.00 (+0.05); CPU frame
  +0.26 / +0.38 / -0.1 ms (the rings' own pass 0.05-0.12 ms; the rest is the bands' longer window); memory: the bin
  table 301 KB at day 61 (1.1 MB before the perigee filter), the dust buffer +20 KB. **Look:** at the report's view
  (x1000) the rings add a haze over 46 % of the frame (+10 display levels, 100 % of directions), from 12 000 km on
  the night side a halo around the Earth over 100 % of the angles (5 % of the frame, +15 levels); point debris
  unchanged (bright specks 754 vs 775), no new white. A LONE satellite's ring (a Starmind breakup, 9.8e3, cross-track
  57 -> 61 -> 79 km at 1 / 3 / 7 d) is drawn but below visibility at x100: the dust's optical depth is its light (the
  Gaussian's w), so a large `dust_ring_gain` makes a thin ring opaque and self-shadowed, not brighter (from 25 000 km:
  44 % of the angles at x10, 29 % at x100, 1 % at x300). Seen from inside Earth's umbra (an observer on the antisolar
  line far out) nothing sunlit is drawn at all, the rings included (an existing renderer limit). Harness `kessler
  state` -> `dust.shells` {bins, drawn, pieces, light, cpu_ms, cache_bins, cache_ramp_hours, cache_hours,
  hours_scanned, events_scanned, rebuilds, ranks, ring_gain, cache_bytes, top_normal_eci, rings[{a_km, incl_deg,
  light, sigma_radial_km, sigma_cross_km, clumps, mean_age_d, events, cut, pri}]}.
- **The engine** (`engineSample`, cube method, Liou 2006): every 6 h of sim time one sample at the step's middle,
  20-km cubes among the roster and the large pieces (sorted in parallel: keys are unique, so the order is the
  same), P = vRel x pi (rA + rB)^2 x dt / V x weights x rate multiplier, x (1 - avoidance) when one is a working
  satellite, active pairs skipped, active satellites subsampled at 0.25 (weight 4); plus every object against the
  grid. **Measured** (round 2, shipped roster, x1): ~150k catastrophic collisions, 314k dead and 155k destroyed
  satellites and ~640k large pieces by day 60 (100k of them L class at day 30) — a runaway, as expected for ~1M
  satellites in narrow shells where each catastrophic Starmind collision makes ~1800 pieces over 10 cm. 30 days in
  14 s (refs 1.2, states + grid 5.4, pairs 2.7, apply 3.5; the worker logs `kessler: engine time`).
- **The worker is lazy** (`KesslerWorker`, below-normal priority, half the cores minus one for position
  sampling): it simulates a minute of the current time warp ahead of sim time (at least 2 days; always the
  storm's first two days at launch) and idles otherwise. The target follows the warp DOWN as well (`wantUntil` is
  set each frame; harness waits are a floor, `kWantFloor`): it only grew until 2026-10-16, so one burst at 1 week/s
  left the worker computing up to 400 days at full tilt after the player was back at 1x (issue 20261016_155342:
  frontier day 342 at sim day 165). `kesslerFillDust` stops its event scan 6 h past now (it scanned to the end of
  the log every frame: millions of future events, 15-25 ms, unbucketed); it is timed in the `kessler` CPU bucket. **Sim time HOLDS at the simulated frontier** (never
  rewinds: a restart pulls the frontier back to the epoch) with a banner, "Computing the debris cascade".
  Rendering is not the cost: at day 60 with a full pool the orbit pass is +0.2 ms GPU and the frame holds vsync
  (harness_runs/kessler2/pw1); what slows a player down is the hold while warping past the frontier.
- **The dust fill reads a cache of unpacked events (2026-12-19, issue_20261219_185732 "Frame drops while moving during
  late-stage kessler"; `kesslerDustEvents`, `DustEventCache kDustEv`).** `kEvents[k]` rebuilds an event from its compact
  core on every read, and the fill reads its whole window twice a frame (the tube's 9 h, the bands' 14.5 h + the 6-h step
  slack): at day 1544 (~50,000 events a day) 13 ms a frame standing still, 18 moving. The window's events are now
  unpacked once with their orbits, extended and trimmed as time moves, started over when `kEvents.src` or `kEventsRev`
  changes or time jumps. Both rankings run in chunks of 1024 on the catalog's pool; a chunk hands on only its best
  `kDustMax` clouds / 74 bands, joined in the log's order, and only what the budget can reach is sorted (partial_sort).
  **What is drawn does not change**: same clouds, bands and pieces as before at the same time, and identical after
  5 min/s forward, reverse, 1 h/s and a jump back and forth. Any new code that rewrites events in place must bump
  `kEventsRev`. Measured (RTX 3070 Ti, 1920x1009, day 1544.2, old / new in the same views): `kesslerFillDust` 12.9 ->
  3.2 ms still, 17.6 -> 4.4 boosting (meteors included, sky-events.md), the frame 20.8 -> ~17 ms boosting (the test
  monitor's 60 Hz). Sections `kesslerDustEvents`, `dust.scan`, `dust.sort`, `dust.tubeDraw`, `dust.rings`. The report's
  own frames (mean 37 ms) were slower than any replay reached (21 ms before the change).
- **The mirror is BUDGETED (2026-10-20):** `kesslerSync` moves the worker's outbox into a queue
  (`KesslerWorker::syncQ`, main thread only) and `kesslerSyncProcess` works through it in order for `kSyncBudgetMs`
  (3 ms) a frame; `kFrontier` is the frontier of what has been MIRRORED, so under a fast warp sim time holds (the
  banner) instead of a frame freezing (at 1 yr/s a single sync took up to ~200 ms: hundreds of thousands of pool
  changes). `kesslerBreakupInPlace` drains the queue (unbounded) before it rewinds the mirror; `kWorkerDone` waits for
  an empty queue. `satOrbits`, `kPool` and `kPoolGen` are reserved for the whole pool (5M) in `kesslerRestart` (address
  space: pages are touched as it fills): grown a slot at a time, satOrbits (with the 1.4M roster in front) was copied
  again and again, 50+ ms each. The history prune runs at most every 2 s of wall time (`kHistPruneWall`; at 1 yr/s a
  simulated day passes every frame, ~40 ms a walk late in a cascade). GPU pool buffers grow x4 (each growth is a
  ~20-30 ms device-idle stall; ~4 a session).
- **The main thread mirrors** the worker's batches (`kesslerSync`: records, roster changes, events) and uploads
  them (`kesslerRecordUploads`, a persistent 16-MB staging buffer, at most 16k new records a frame, roster words
  in budget-sized pieces — a whole-roster run that did not fit the budget was re-sorted every frame and never
  uploaded: 8.7 ms a frame). GPU pool buffers grow by quadrupling up to the cap (553 MB at 5M records), **without a
  device wait** (2026-10-21, `kesslerEnsureCapacity(ctx, n, inFrame=true)` from the sync): the next size's four buffers
  (visible list + index, kesslerBuf, phase bases) are allocated ahead on a worker once the pool passes 40% of its
  capacity (`kesslerPreallocTick`; ~10 ms of vkAllocateMemory in the frame otherwise), the frame's command buffer
  copies the old kesslerBuf and phase bases into the new ones first thing in `kesslerRecordUploads` (`kGrowCopy`; same
  layout: roster words, deployment era, launch block, records), and the old buffers are destroyed two frames later
  (`kRetired`, `kesslerRetireTick` after the fence). Every record already up stays up and the launch block is kept
  (`kesslerBufGen` is not bumped). It was `vkDeviceWaitIdle` + a synchronous roster upload + every record re-sent:
  20-30 ms, ~4 times a session. Restarts and the init still take the synchronous path. **(2026-10-27) Nothing in a growth waits:** the sets binding the pool's buffers are swapped for fresh copies (`swapSatRosterDescriptors`, their own pool, retired a few frames later; its table holds every set `writeSatRosterDescriptors` writes with all bindings of its layout, and every count comes from the table: a count of 10 left over 8 rows crashed at the first growth, and the city lamps' tenth binding, not in the table, was undefined after one) — the in-place update drained both frames in flight, 24-62 ms at 1 d/s after the CME (the allocation itself is 0.5-2.6 ms) — and the sync stops at the first record past the capacity while the buffers made ahead are not ready (`kesslerGrowReady`: sim time holds at the frontier; `kessler state` -> `grow_holds`). The worker's output is
  mirrored within `kSyncBudgetMs` (3 ms) a frame, all of it: pool changes, then roster changes, events and small-
  fragment streams in pieces of 4096 with a look at the clock after each, resuming where it stopped
  (`SyncBatch::rdNext / evNext / stNext`; the batch's frontier is taken only once it is all in, so sim time holds
  rather than the frame freezing; 6-14 ms at 1 yr/s before). The worker builds each batch outside its mutex and
  hands it over by swap (`KesslerWorker::publish`), and `kesslerSync` only try-locks it (a busy mutex: next frame):
  a replay's publish of ~4.7M pool changes was built under the lock and stalled the main thread ~300 ms. `kEvents` is a `SegVec` (64k-element segments: growing
  never copies; ~10M events late in a cascade reallocated 0.4-0.8 GB at each doubling). A stream invalidates the
  expanded hours it reaches by range (`kSmallReHours.lower_bound`; it scanned every expanded hour per stream). The
  history prune (`kPoolHist`) is a pass over the map's buckets within ~1 ms a frame (`kPruneBucket`; one pass was
  16-105 ms late in the cascade). The
  settings tab reads the counts through `kesslerStateCached`: cheap fields at 4 Hz, the counts from a walk spread over
  frames (`kesslerCountsTick`, 150k records + 150k roster + 600k events a frame, only while the tab reads them; a pass
  counts at the second it began). Until 2026-10-16 it walked 5M pieces, the roster and ~10M events four times a second
  on the main thread: 50-180 ms spikes late in the cascade (issue 20261016_155342). Harness `state` keeps the exact
  walk (`kesslerStateJson`); the piece-lifetime diagnostic is harness-only.
- **Player breakups** (info window Explode -> `infoExplodeSelected` -> `kesslerBreakupFromUi` ->
  **`explodeSatellite(int sat, BreakupKind)`** -> `ExplodeResult{ok, reason}`; harness `kessler breakup|collide`) are
  user events at the current sim time, **at any time** (2026-10-19). One kind in the UI since 2026-10-19: Explode
  (`EV_EXPLOSION`: `breakupExplosion`, always catastrophic, N(>Lc) = 6 S Lc^-1.6, low-dv explosion fragments; the
  SBM's S = 1 is for a few-tonne upper stage, so S = max(1, (m / 2 t)^0.75) since 2026-10-20: the ISS made 239 pieces
  over 10 cm and 7 over 1 m, now ~13,000 and ~330 (96 records); kCacheVersion 13). **A destroyed roster satellite
  is gone everywhere** (2026-10-20, issue 20261019_231126): `rosterFateAt(idx, t, &when)` (0 working, 1 dead, 2
  destroyed, 3 re-entered, from the mirrored roster words) — `selectSatellite` refuses 2-3, `kesslerDropGoneSelection`
  (each frame) drops one that goes while selected, the Missions window's station row reads "Destroyed <date>; no
  more crew flights" with Select / Go to disabled, and crew flights stop (Launches > Crew rotations). The
  ASAT strike (`EV_ASAT`) was the COLLISION model with a 20-kg projectile at 9 km/s (`breakupCollision`: Lc^-1.71,
  collision A/m and dv, catastrophic only while 0.5 m v^2 / M >= 40 J/g, i.e. below ~40 t: a station was only
  cratered) — the same cascade from the player's side, so the button went; harness `kessler breakup kind=asat` keeps it. Not for launch objects (rockets, raising trains,
  retirees). They are computed IN PLACE (`kesslerBreakupInPlace`): the worker stops, the world rewinds to its last
  checkpoint at or before the breakup (`World::rollback`), re-runs that step here with the engine's own events of the
  step (they were sampled before the player acted) and the breakup last, the main thread's mirror is rewound to the
  checkpoint (`kesslerMirrorRewind`: every slot shows the world's generation, the history keeps only older ones, the
  roster's seconds are the world's, streams made since go) and takes the step's records the same frame; the worker
  then carries on. Measured (shipped roster, x1, 1600x900): day 9 30-100 ms on the main thread, day 30 229 ms, and
  no hold; the old full rebuild (`kessler breakup ... rebuild=1`, still the fallback) took 0.2-0.3 s plus a 2.4 s
  (day 9) / 4.3 s (day 30) hold during which every dead satellite and fragment vanished. In-place and rebuilt
  histories are identical (two breakups at day 9.1, counts at day 14: 72698 events, 73890 records, 55638 dead,
  64933 fragments in both). The fallback (no checkpoint: time played back past the kept ones, the journal over its
  cap, a breakup before the world's start) is `kesslerRestart(ctx, kUserEvents, t, t)`.
  - **Rollback journal** (`World::checkpoint/rollback`, Kessler.h): one checkpoint per step start from one step
    before the player's time (`KesslerWorker::simNow`, `keepCheckpoints`), and a journal of what every change
    overwrote (pool records, generations, roster seconds, the free list, the release heap as a multiset, grid and
    death-bucket deposits undone by their exact negatives, retired buckets moved in). Bounded by `journalCap` (1M
    entries, ~200 MB); past it the journal is dropped until the next checkpoint. **Every new mutation of World state
    must be journaled** (`jPool`, `jSimple`, `jDeposit`) or a rollback silently keeps it.
  - **Steps are on a fixed grid** (`World::stepStart`, from the epoch; the worker's chunks end on it) and seeded by
    their index (`stepIndex`), not a running counter: the history no longer depends on when the player's time made
    the worker pause (it did: chunk ends were the player's sim time + the lookahead). A step applies its scripted
    events, then the engine's, then the player's (`sortPending`), in sampling and in replay alike. `kCacheVersion` 12.
  - **Before the CME** (2026-10-19, the user: "if the user clicks the explode button, we presume we want to start the
    Kessler situation"): a breakup starts the world at its own step (`WorldSettings::startT`, `kWorldStart`; a
    disabled scenario is switched on) and that step is computed in place. Before the epoch working satellites dodge
    everything (avoidance 1: they are left out of the engine's objects), so only the debris, the dead and the passive
    roster junk collide; the configured avoidance applies from the CME on. Seconds before the epoch are negative
    (`sat_orbit.comp` no longer gates the roster words on `scenNowSec >= 0`, and takes a floored modulo for the dead
    tumble; re-entries index by floored hours). Going back before the breakup undoes it (pure function of time).
    **The rebuild runs on a thread of its own (2026-10-21):** with no rollback point (any breakup before the world's
    start) `kesslerRestart(..., async = true)` resets the mirror on the main thread and builds the world (buildWorld,
    the hash, the cache read, the breakup's step) on `kRestartThread`; sim time holds meanwhile (`kWorkerDone` false,
    banner "Computing the debris cascade: the breakup"), and `kesslerSync` installs it when ready (`kesslerRestartPoll`;
    every other restart, `kesslerShutdown` and a roster rebuild join it first). Same inputs, same world. The replaced
    world is freed on `kDisposeThread`; the launch state keeps its planes, candidates and rival day index
    (`launchInitBlock(keepPlanes)`: they read only the roster and the catalog; the batches go, freed on a detached
    thread); the worker's idle wait is a condition variable (`KesslerWorker::cv`: its 30-ms sleep made `stopThread`
    take up to ~50 ms). Click frame: 69-79 ms of `kesslerRestart` + the next frame's ~75 ms plane rebuild -> 13 ms;
    the world is installed ~150 ms later. Harness `kessler state` -> `restart_building`. **A breakup clicked while that
    world is building is QUEUED** (2026-10-21c, `kRestartQueue`): its event goes into `kUserEvents` at once (the seed
    keeps its index), and when the world is in (`kesslerSync`, after `kesslerRestartPoll`) each queued breakup is
    applied as if clicked then — in place (`kesslerBreakupInPlace`), else one more async rebuild with every player
    event. It used to join the running build on the main thread (171 ms for the second of two clicks, now 0). Same
    world: `kessler state` counts identical to the joining build (two breakups before the CME, counts at day 9).
    `restart_queued` in `kessler state`.
  - **The clock turns forward** (`infoExplodeNow`, 2026-12-28, issue_20261221_194700): a breakup is at the current
    time, so with the clock in reverse the next frame lay before it and the satellite was whole again. An Explode
    that succeeds in reverse sets `timeDir` to +1 at the same speed (paused stays paused) and the toast says so; both
    UI routes (the button, the warning's Yes, after it gives the clock back) end there. The player reversing or
    setting the time back before the breakup afterwards still undoes it. Harness `kessler breakup` leaves the clock.
  - **A player breakup's debris hits its neighbours** (`World::blastChain`, 2026-12-29, issue_20261221_194700). The
    engine samples encounters once per 6 h, so the minutes in which a fresh cloud crosses the satellites around it were
    never tested: a formation got a flat 0.6 whatever the distance (dead and tumbling, no debris),
    and nothing outside it was touched. A player's explosion / ASAT strike / catastrophic collision now flies its
    debris against every satellite within `blastReachM` (100 km) for `blastDurS` (30 min), inside its own `apply()`.
    - Small fragments (`blastLcMin` 1 cm .. 1 m; ~12,900 for a 3-t Starmind) as 192 expanding shells, one size and
      speed each from the breakup model's own draws. A satellite meets shell k where |d + w t| = u_k t and takes
      n_k A / (4 pi rho^2) x |v_rel| / |v_rel . r| hits; the count is Poisson. A satellite flying along (relative speed
      < 3 n d) counts as at rest: on a straight line the slow shells never caught it (-39 % at 32 km), at rest the share
      is the Clohessy-Wiltshire flux's within 5 %. Large pieces (records) singly, by closest approach.
    - A hit is an event of its own (`Event::pad` = `kEvBlast`, origin USER) at the first whole second after it lands, so
      the dead word, the event and its pieces agree. The struck part, by surface: an array (the satellite dies with
      p 1/2), a radiator or the body (it dies); one to three metre-size pieces of it and its shards come off
      (`addTornPieces`). A hit on the body bursts a tank with p `blastBurstP` (0.25): an explosion whose own debris is
      flown at the same neighbours, in time order (a heap), at most `blastMaxEvents` (128) in all.
    - `Event::sampleDt` of a small-fragment hit = how many events back its breakup is (its direction, `kesslerCollPair`).
      The tracker's list of significant breakups leaves the hits out unless the satellite broke up.
    - A pure function of the breakup's seed and the world, every change journaled. Only origin USER events come here:
      the shipped history, its hash and `kCacheVersion` are untouched, and the new settings are NOT in `worldHash`.
    - **The lethality is a rule, not energy.** The 1-cm limit is the hypervelocity convention; an explosion's
      fragments leave at ~40 m/s (median), so a 1-cm one carries ~1 J. With an energy limit almost no
      explosion would touch a neighbour 1 km away. It follows the engine's own rule that a cratering hit kills with p 1/2.
    - Not covered: satellites that cross the cloud at km/s from further than 100 km away (~6 pass within 10 km in
      10 min, at ~0.01 hits each).
    - Measured without the app (200 seeds): a ring of 10 at 1.5 km takes 1.9 hits a breakup (1.2 satellites disabled; none
      hit in 15 %), 0.6 for the nearest (927 m), 0.05 for the furthest; first hit after 33 s on average; hits against
      distance over 0.5-32 km within 1.5 sigma of 1 / r^2. In the app (1.39M satellites) the blast takes 5-13 ms of a
      breakup in place, which takes 68-89 ms in all (85-102 with the old rule); `blastNear` tests a formation's centre once
      for its members. The FIRST breakup before the storm still holds its frame 0.6-0.9 s with either rule, seconds on a loaded machine
      (`kesslerRestart` on the main thread: `launch.planTower` + `launch.buildBatch`, and `kr.stopWorker` waiting for a chunk), not this code: its blast runs on
      the restart's thread.
    - What says so: `kesslerBlastTell` puts "Debris hit <satellite> (and disabled it / and broke it up)" in the toast and
      the log when a hit lands while time runs forward over it (steps up to 120 s; a jump says nothing), from `kBlastSeen`,
      which `kesslerBlastCollect` reads out of the world after each breakup, before the worker's thread starts. The
      Kessler tab's "Latest breakups" row of the breakup counts the satellites hit so far; before the storm that list
      shows only once the player has made a breakup.
    - A struck satellite is still DRAWN WHOLE (its pieces fly off, the model keeps the part); only a disabled one tumbles.
    - Harness: `kessler state` -> `blast_hits` (all, landed or to come); the log says how many. Environment
      `SATLIGHTSIM_KESSLER_BLAST=0` is the old flat share.
  - **Time keeps running**: sim time may lead the frontier by ~2 s of the current warp (at most one step) before it
    holds (SatelliteSim.cpp; the banner only while actually held): events published a moment late appear then.
- **Cache and the shipped prebake** (2026-10-28): the engine's events + frontier in `<user data>/kessler/suns_fury_<hash>.pak`
  (the hash covers the roster, types, settings, the kit and `kCacheVersion`), written longer only, never while the player
  has breakups; **the default history is SHIPPED**: `data/kessler/suns_fury_<hash>.pak` -> `<exe dir>/kessler_prebake/`
  (CMakeLists POST_BUILD + sync, `PackageRelease.cmake`; its own folder so the user cache's "keep 3 newest" prune never
  deletes it), 1101 days past the CME (to 2040-07-20), 22.0M engine events, 33.6 MB (2026-11-18 bake, world 984125cb: 13.5 min
  end to end, the 1100-day `kessler wait` 773 s at 0.70 s a day). `kesslerRestart` takes the longest
  of user `.pak`, shipped `.pak`, old user `.bin` whose header hash matches (no player events; with them only up to the
  first one's step; a pre-CME breakup: none); the worker opens it on its own thread (25 ms). **Rebuild it with
  `python tools/make_kessler_prebake.py [--days 1100]` after anything that moves the hash, and once more with `--web`** (the browser flies
  another roster, so another world: `data/kessler_web`, 62 days, for its cascade ends 60 days after the CME) (~20 min; the log says
  "no cache suns_fury_<hash>.pak" when it no longer matches).
  - **Roster sets** (2026-11-30, orbits.md "Roster sets"): the hash skips a set's type that no roster object
    flies, so installing set files does not move the main roster's hash; a set other than the main one is computed
    live, never cached and logs no stale-prebake warning. Each restart logs the hash's parts.
  - **Staleness check** (2026-11-18, h01): `kesslerRestart` lists `<exe>/kessler_prebake/suns_fury_*.pak` right after
    the hash and records whether one is this world's (`RestartOut::prebakeMatches` -> `kPrebakeMatches`); the app logs
    `kessler: WARNING the shipped prebake (...) is not this world's` once per world, `kessler state` carries
    `world_hash`, `prebake_shipped`, `prebake_matches`, `prebake_days`, `cache_source` (`prebake` / `user` / empty) and
    `cache_days`, and harness `kessler prebake require=1` fails unless it matches: `tools/harness/selftest.py`
    (`launches_schedule_and_phasing`, built-in defaults, no extra launch) runs it, so a commit that moves the hash
    fails the self-test instead of a script 16 minutes in. Why: the 2026-11-04 prebake (36752c04) went stale the same
    day — the Reflect Orbital changes 5bbfa392 (mirror geometry: the type's mesh area), 90e775b6 (Starship, 300 kg,
    25 a ship, model scale: mass, area and the deployment era's born seconds) and 59bf9104 (release spacing: born
    seconds) moved it to 984125cb (every harness log from 11-08 on) — and for two weeks every Sun's Fury past the
    user's own 115-day cache was computed live (measured: 0.33-0.46 s a day over days 0-60, ~1 s a day later;
    event_windows.satcmd's `kessler wait days=1100` 989 s). `kessler wait` now reports `prebake_hit` / `eta_s` and
    refuses a live computation it cannot finish in its budget (docs/HARNESS.md "Stall guard"); the bake itself passes
    `maxs=0`. Any data change to a roster type's model, mass or launch cadence moves the hash: rebake in the same
    change.
  - **Format** (`packEngineEvents` / `EngineEventReader`, Kessler.cpp; magic "KSF3"): per 6-h step the grid hits'
    targets (sorted, Rice-coded gaps, ~1.36 B a hit) and the pairs (varint); time, seed and sampleDt are rebuilt by
    `engineEventOf` (the sampling loop's own function), a grid hit's speed and mass at replay by `World::fillGridHits`
    (the same grid draw, from the world after the step's scripted events and retirement — the replay loop now runs a
    step as `simulate` does: seeds, `retireParticles(ts)`, engine events, the player's) with a per-step check of their
    bits (a mismatch logs and samples live from that step). A step that does not rebuild exactly is stored whole.
    98% of the events are grid hits; ~24.5k events a day from day ~150 on.
  - **Replay is applies only, made parallel** (`World::applyBatch`, every engine step's events, sampling too): each
    breakup's pure outputs (fragments, records, small-population plan: `ApplyPrep`, `prepInputs` / `prepOutputs`) are
    prepared ahead on the engine threads and taken at the event's turn only if nothing it reads was touched since
    (`touchPool` / `touchRoster` in `jPool` / `jSimple`; the record budget re-preps the rest when the pool's fill
    moves it), else made again; the small samples' grid / bucket deposits are queued and summed in parallel
    (`flushDeposits`: integer sums, order-free). `parallelChunks` uses a persistent pool (`ChunkPool`) and every core
    but one while replaying or while the player waits (`setEngineThreadsWide`, `KesslerWorker::userWaiting`). Env A/Bs:
    `SATLIGHTSIM_KESSLER_PARALLEL=0` / `_PREP=0` / `_DEFER=0`. The mirror takes 12 ms a frame instead of 3 while time is
    held (`kSyncBudgetHeldMs`), and its history prune also runs when the frontier moves with time standing still.
  - **Identical to live** (harness `kessler fingerprint` at paused dates 2 / 30 / 100 / 163 / 321 days: replay of the
    prebake == live sampling, and the counts at 163 / 321 / 535 days == the pre-change exe's). Measured (RTX 3070 Ti
    box, 16 threads, harness, default settings, a fresh launch): the supernova Watch (day 163) 416 s -> 41 s;
    2038-06-01 652 -> 62 s; 2039-01-01 901 -> 93 s; 1 week/s from the CME: 95 days reached in 3 min (held all the way)
    -> sim time never held to day ~1100 (frame mean 35 -> 27 ms). The Sun's Fury bookmark (day 0.15) was already
    instant. Live sampling past the prebake: ~1.1 s a day.
- **The explode warning (2026-11-17, `explodeWarnNeeded`, SatelliteSimEventWindows.cpp).** The info window's Explode
  (`infoExplodeSelected`) first opens the event window as a warning ("WARNING / Exploding satellites disrupts the
  space-time continuum. Are you sure?", 1) Yes, 2) No, 3) PRAISE BE TO THE SUN in the danger colour; no sub-line
  since 2026-11-18, and its banner is `assets/events/explode_warning.png`) when **the sim
  clock is before the CME's arrival (`kesslerEpoch()`) and no player breakup before it is in `kUserEvents`**: such a
  breakup moves the world's start to its own step (`kesslerRestart`'s startT), so no cache or prebake matches and the whole
  cascade is computed live. A breakup after the CME only cuts the prebake from its step on: no warning. Yes = the
  breakup (`infoExplodeNow`), after which the condition is false (no more warnings) until "Undo my breakups" empties
  `kUserEvents`; No = nothing; 3 = the Sun's Fury's own Watch (`missionsGoToFury(1)`, its event window). The warning
  gives the clock back as it found it. Off in a harness run until `events on`; `kessler breakup` and every other
  breakup path never ask. The Sun's Fury's event windows (the Fury, the first collision, 10% / 50% of the satellites
  destroyed) are sky-events.md "Event windows".
- **Memory (2026-10-28, the memory audit; harness `kessler mem` = bytes by structure + working set / private bytes).**
  The 10-35 GB working sets of a long replay were the ROLLBACK JOURNAL: its cap (1M entries, ~200 B each) was checked only
  at the next checkpoint, and when the player's time jumped ahead of the frontier the last checkpoint stayed behind, so
  every change of the replay was journaled until the world got there (a jump to the supernova: 10.7 GB, freed at day 170).
  Now `World::capJournal()` holds the cap every step and `dropCheckpointsBefore` drops a lone checkpoint more than a day
  behind the player (rewinding there would replay it all on the main thread anyway: a breakup then rebuilds async).
  Also: **the event log is ONE copy**: `World::events` is a `kessler::EventLog` (65536-event segments behind a FIXED table
  of 16384 segment pointers: growing never moves an element or the table) and the main thread's `kEvents` is a VIEW of it
  (`KEventView`: the world's log + the count the mirror has taken in; set at install / reset / rewind; elements are never
  written after push_back; shrinking only with the worker stopped). Publishes carry the event count, not copies.
  **Generations dropped at publish** (`KesslerWorker::pruneOldGenerations`): a generation whose slot's NEXT generation in
  the same publish was born more than 8 days before the player's time (the mirror's 7-day history + a day) never reaches
  the mirror, nor do its deaths; `kHistPrunedUntil` takes the replacing generation's birth (going back before it replays,
  as the mirror's own prune). `SATLIGHTSIM_KESSLER_PUBLISH_PRUNE=0` = the A/B. **Backpressure**: the worker waits while the
  mirror has > 3M published pool changes still to take (`kBacklogCap`, `syncBacklog`). `w.poolChanges` is shrunk after a
  big publish (a replay's 30-day chunk left ~600 MB of capacity for good). The mirror drops small-fragment streams, their
  expanded hours and re-entry index hours more than 30 days before the shown second (`kesslerPruneOldIndexes`; raises
  `kHistPrunedUntil`). Results identical: `kessler fingerprint` at days 30 / 60 / 100 / 163 / 365 / 700 / 1100 equal to
  the pre-change exe's, and with / without the publish prune across an in-place breakup, a 5-day rewind and a 40-day
  replay. Measured (harness, RTX 3070 Ti box, 16 threads, default settings; `harness_runs`-style scripts in the audit's
  report): the supernova Watch from sim start 79 s -> 32 s, peak working set 17.6 -> 4.1 GB, settled 5.0 -> 3.9 GB;
  replaying 0 -> 1100 days in steps 720 s -> 260 s, peak 22.7 -> 6.4 GB, at day 1100 9.8 -> 6.4 GB working set. What is
  left at day 1100 (6.4 GB): the event log 2.4 GB (31M x 80 B), the small-fragment streams 0.73 GB (mostly future
  windows), the pool three times over (world 0.53, mirror `kPool` 0.50, `satOrbits`' pool tail 0.48), death buckets 0.22,
  the roster ~0.3, the rest of the app ~1.3. Boot (no cascade yet): ~1.6 GB working set; private bytes ~4.4 GB, ~1 GB of it
  the pool's reserved (committed, untouched) `kPool` / `satOrbits` / `kPoolGen` capacity. The bench line also gives the
  replay split (`chunks` = seeds, retire, log read, grid hits, batches; publish; waiting for the mirror; dropped).
- **Memory, round 2 (2026-10-29, branch memcompact; workstream A).**
  - **The event log keeps 20-byte CORES** (`kessler::EventLog`, Kessler.h): an engine collision's time, seed and sampleDt are
    rebuilt from its step index and pair (`engineEventOf`), a grid hit's projectile mass from (step, target)
    (`gridProjectileMass`), its speed sits in the core in b's place. Everything else — scripted and player events, a
    CATASTROPHIC PAIR collision (the tracker's significant breakups), anything that does not rebuild bit for bit — is
    SPILLED whole; `push_back` checks the rebuild with a memcmp of the whole Event. The 40 bytes of DETAIL (nReal, dustKg,
    dvSmall, pos / vel, a pair's vRel) are per-segment arrays the worker drops (`dropDetails`, at publish) for whole
    segments older than 31 days before the player's time and before every rollback checkpoint; the main thread frees them
    (`reclaim`, start of `kesslerSync`); `prunedUntil` (= their newest + 4 h) makes going back there a replay, as the
    mirror's own 30-day index window (`kesslerPruneOldIndexes`) already does (9 days, the first cut, forced replays the
    old build did not make). `operator[]` returns an Event BY VALUE (`KEventView` too): never keep a
    pointer to one; the counts walk reads `core(i)` / `tUpper` / `tOf` (no rebuild). Detail-less events read those fields
    as 0. A replay of the old world's events (going back, a rebuild) goes through `packEngineEvents(..., tBefore)` (now
    streamed) and the reader, like the prebake, not a list of whole events.
  - **`satOrbits` is a `SatOrbitTable`** (SatelliteSim.h): the roster and the launch block in a vector, the pool's entries
    MADE ON READ from `kPool[j]` (`SatOrbitTable::poolOrbit`, kesslerSetPoolOrbit's old rule; `bindPool` in kesslerRestart).
    A pool entry read through operator[] lives in a per-thread ring of 512: read what you need, never keep the reference;
    writes reach the stored part only. `resize` / `reserve` past the pool's base are clamped; `clear()` unbinds.
  - Measured (harness, uncontended, default settings): day 1100 working set 6369 -> 4128 MB (events 2395 -> 647 MB,
    satOrbits tail 477 -> 0), day 170 3858 -> 3026 MB; fingerprints at 30 / 100 / 163 / 170 / 365 / 535 / 700 / 1100 and
    across an in-place breakup and a rewind equal to the pre-change exe's. Jump times unchanged by these (the supernova
    Watch from a fresh launch 23.6 s, the worker's replay). Left at day 1100: streams 731 MB, the pool twice (world 527,
    `kPool` 496), death buckets 224.
- **In a browser (2026-12-31)** a page has 4 GB, address space included, and the program holds 1.85 of them before the cascade. The heap grows to
  2.4 GB at day 57 after the CME and 3.6 at day 78-81; the page ended between day 78 and day 125. So there (`__EMSCRIPTEN__`,
  SatelliteSimKessler.cpp) the world ends at day 60 (`tEnd`; the debris keeps its orbits, a player's breakup after that day makes no new pieces), the
  pool grows by half instead of being reserved whole (kPool's own capacity decides: satOrbits' never counts the pool, and asking that one copied the
  whole pool for each new record), a replay runs in chunks of 3 days with 400,000 changes waiting at most, and no snapshots are kept
  (343 MB at day 60, in the visitor's browser storage).
- **World snapshots (2026-10-29, branch memcompact; SatelliteSimKessler.cpp "Snapshots").** Default history only (no
  player events, the world starting at the CME; setting `kessler.snapshots`, default on, no UI). In the user cache
  (`<user data>/kessler/`): the STREAM ARCHIVE `suns_fury_<hash>.streams` (every small-fragment stream in the order made,
  appended at publish: the world keeps none, a restored mirror needs them) and up to 4 SNAPSHOTS
  `suns_fury_<hash>_dNNNNN.snap` (`World::saveState`: pool, generations, free list, release heap, roster seconds, grid,
  death buckets, the compact event log; ~0.9-1.4 GB each). One is written per catch-up while the player waits (time held
  at the frontier: `kesslerSync` sets `snapWant` = the last 30-day mark 8 days before the player's time; never within
  60 days of another): built in memory by the worker (~0.6 s pause), written by a thread of its own. A jump more than 30
  days past the mirrored frontier, and a replay after going back, restart the world ASYNC from the latest snapshot at or
  before the player's time (`kSnapRestore`, the restart job; `kesslerRestartInstall` rebuilds the mirror from the world:
  every slot's current record, roster words, re-entry index, the archive's streams; `kHistPrunedUntil` = its frontier), and
  the worker replays from there. A player breakup turns them off for the session (`snapOn`). Not shipped: a snapshot is
  ~1 GB (the 5M-slot pool alone 0.5 GB), against the prebake's 45 MB. Harness `kessler mem` -> `snapshots`.
- **Roster rebuilds and determinism** (also needed by the cache): `buildOrbits()` draws from `SatRng` (MSVC's
  rand() LCG, one stream per constellation, recorded on the first build — the shipped layout is bit-identical on
  Windows and now the same everywhere), the cluster jitter is keyed by load order (`defIndex`), terminator planes
  by the first build's Sun. `rebuildRoster()` (harness `roster list|remove|add`) restarts the scenario.
- Fragments belong to the "Collision debris" pseudo-constellation (appended at load, no roster satellites, the
  debris type): Show / Hlt work as for any constellation; **highlighted debris is tinted orange and its census
  dot is 8x the satellites'** (`|angularSize| + 100` from sat_orbit.comp to sat_flare.comp: the census dot,
  photometry.highlight_flare 0.01, sits near the eye's limit and barely showed). The separate "Highlight the
  debris" toggle is gone. Labels: "<constellation> #<n> (dead)", "Debris <event>.<k>".
- `GpuSatTypeHeader` grew to 48 B (poolBase, poolCount, scenNowSec, poolWord0); `sat_orbit.comp` binds 12 storage
  buffers (binding 11 = kesslerBuf; the device check asks for 12). CPU bucket `kessler` (harness `perf`).
- Harness: `kessler state | wait [days=] [done] | breakup <sat|sel> [kind=explosion|asat] | collide <a> <b> |
  select [k=] | select dead [k=] [formation=1]`; `state` carries `kessler` (counts now, `pieces_by_class`,
  `dust_clouds_drawn`). Scripts in harness_runs/kessler, harness_runs/kessler2 (round 2: `r2_asat`, `r2_dust_orbit`,
  `r2_long`, `r2_sky`, `r2_check`, `r2_pieces`).
- **Re-entry fireballs** (round 3, `kesslerFillFireballs` + `kessler_fireballs.comp`, SatelliteSimKessler.cpp): every
  re-entry (a death AT the drag decay second: `PoolRec::decaySec`, `World::rosterDecay`; a destruction is not one)
  is indexed by hour (`kReentries`, (satellite, second)) and drawn for 200 s from that second, under where its orbit
  puts it then (the orbit itself never decays: the object vanishes from its altitude and the fireball appears below).
  From re-entry observations (Starlink re-entries over North America, ATV-1, Hayabusa): glow from 100 km,
  brightening; main breakup at 78 km (~81 s) with a flash; 3-80 fragments by mass (`fbFrag`): the remnant keeps its
  speed longest, others slow on 15-115 s timescales (light ones fall behind and below), a few lead the main body
  (+150-350 m/s), cross-track spread ~110 m/s, glow ~ v^2 x the air's density, out below ~2 km/s or 45 km, tumbling
  flicker, a quarter flare once; colour from yellow-white (fast) to orange and red-orange (slowing). Brightness: the
  main body at breakup -4 - 2.5 log10(mass / 100 kg) at 100 km (-7.5 for a 2.5-t Starmind), fragments together about
  as bright as the body; + distance, the extinction along the eye-to-fireball segment (`atmExtinctionMag`) and
  daylight. (A 1 / sin(el) airmass clamped at 0.03 added ~8 mag to every fireball seen from ABOVE: issue
  20261016_154921.) The trails' Gaussians carry that extinction already; in cloud_march.comp they are not extinguished
  again, scattered dust is extinguished to its own (brightness-weighted) distance, not to infinity (looking down, that
  path ran into the ground), and clouds hide both only from an eye below 20 km (the aurora's 95-km test hid trails
  behind the clouds under them from 60-95 km). A fragment's trail is centred 0.55 L behind its head with sigma
  0.28 L (L its last 1.5 s of path), the train's segments sigma 0.3 L: a Gaussian about the path's midpoint with
  sigma 0.45 L reached ~0.4 L AHEAD of the head (issue 20261018_205438). **Material colours** ("Fireball material
  colours" `kessler.fireball_colors`, Off / Subtle 0.4 / Vivid 0.8, default 0.8; `fbFrag`'s matK): each fragment
  hashes a material that tints its temperature colour — steel / soot / composites 38% (no tint), aluminium 25%
  white (AlO bands), copper 12% green (wiring, motors), titanium / magnesium 8% blue-white, sodium 10% yellow-orange,
  lithium cells 7% crimson, strongest while they flare; a big object's remnant (k 0) keeps the hull's temperature
  colour, a small re-entry's (N <= 3) takes one too. Heads are point sprites appended to the finished
  visible list after sat_flare.comp (`kessler_fireballs.comp`, host-visible `kFireBuf` of up to 8192, tagged as city
  lights: meshPx -1, slot index 0xFFFFFFFF; bloom and glare like any satellite); each bright fragment's trail (its
  last 1.5 s of path) and the main body's train (6 segments over ~18 s, fading over 8 s, spreading) are EMISSIVE
  Gaussians in the dust list (`col.w` = 1: no phase, no shadow; the dust keeps at most 3/4 of the 512). "Watch the
  next re-entry" (settings, harness `kessler reentry [watch=1]`, `kesslerGoToNextReentry`): dead satellites over a dark sky
  (Sun below -8 deg there) within 48 h, else the heaviest piece within 6 h; the settings button (watch) at decay + 45 s
  (mid-glow), the side of the track under the clearer sky, FOV 35, the fireball (kind 5) tracked; the harness default
  25 s before breakup, 1x, from 120 km
  beside the track and 80 km back. State: `reentries_now`, `fireball_heads`, `fireball_trails`,
  `fireballs_az_el_mag_km`, `reentries_next_24h`, `piece_lifetimes`.
  **Ballistic pieces re-enter on their own arc** (2026-11-04, issue_20261104_015233 "Odd mirrored debris?",
  kCacheVersion 21): a record whose perigee is at or below the decay floor (120 km) dies, and its fireball starts,
  where its Kepler arc next crosses 100 km descending (`World::deathTime` -> `ballisticEntryDelay`: closed form,
  matches a numerical integration to 0.1 s), not at the breakup second (`decayTime` returns 0 for such orbits). A
  head-on pair collision leaves dozens of these (the pieces keep only a share of their parent's velocity relative to a
  near-zero centre of mass: perigees thousands of km inside the Earth). Until then all of them died at the breakup
  and their fireballs were drawn at 100 km straight under it, each along its own heading: the two sides burst out of
  one point in opposite directions (measured, ev 55997 at 980 km, day 7.9: 58 re-entries at the breakup second, heads
  6-8 km apart; after, 6 unrelated ones). From 980 km a piece with 0.5 / 2 / 4 / 6.9 km/s of horizontal speed now enters
  8.0 / 8.3 / 9.5 / 25 min later, 230 / 940 / 2160 / 9900 km downrange, and stays visible on its way down.
- **Small-fragment re-entries** (round 4, 2026-10-16). Each breakup's small statistical orbits that re-enter inside
  the horizon become at most 4 `kessler::SmallStream`s (merged by decay time; 24 bytes: decay and breakup seconds, a
  window of 15% of the lifetime + the merged spread, 1 h .. 5 days, plane, J2 RAAN rate, count, log mass), published
  by the worker like events (`World::smallStreams` -> `outStreams` -> `kSmallStreams`, by the day their window opens;
  a replay makes them again). The main thread expands them per HOUR (`kesslerSmallReHour`: each overlapping stream
  puts count x overlap / width re-entries in the hour, the fraction rounded by a hash; each at a hashed second, point
  of the orbit and RAAN spread growing over 30 days; sorted by second) — a pure function of the hour, so time runs both
  ways — and `kesslerFillFireballs` draws those within 200 s through the same fragment model as the large ones
  (`drawReentry`: 1-3 pieces, m0 = -1.5 - 2.5 log10(mass kg) at 100 km, minus 2.5 log10 of "Small re-entry brightness"
  `kessler.small_reentry_gain`, Off / x1 / x3 / x10 / x30 / x100, default x30; x1 is physical, meteor-faint: a 0.1-kg
  piece ~+1 from 100 km, matching a kinetic-energy x luminous-efficiency estimate). Not past 1 h/s of warp. Measured
  (shipped roster, x1 cascade, day 100): ~80-90k small re-entries an hour, ~4400 glowing at once worldwide (vs ~50 large
  re-entries an hour); median fragment 0.07 kg, p90 0.27-0.43 kg; 6.4M streams (~155 MB on the main thread; 9.8M /
  350 MB before the merge and packing); +0.4 ms CPU a frame. From the ground they are obvious streaks; from orbit
  moving magnitude 0-3 dots (they are 400-2000 km away). State: `small_reentries` {now, this_hour, streams, gain,
  mass_p50_kg, mass_p90_kg}.
- **Garbage collection: slots recycle** (round 3, `World::addRecord`). A record's slot is released 300 s after its
  death (re-entry or destruction: the fireball finishes) and reused by the next record born after that (LIFO free
  list fed in time order: deterministic, so a replay reassigns every slot identically and the event log's references
  stay valid; a generation counter per slot). `poolCapacity` (5,000,000) therefore counts LIVE pieces. The worker's
  change log carries a copy of every record as placed (`World::PoolChange`; sending only a slot's latest record lost
  pieces that lived and were replaced between two publishes, and their fireballs). The main thread shows, per slot,
  the generation alive at the current second (`kPool` = shown, `kPoolHist` = the generations of reused slots from
  the last 7 days, `kGenBounds` = the seconds slots change hands, re-checked when sim time crosses them, either way);
  going back past what was pruned restarts the world keeping its events (`kReplayPending`: a replay, no sampling).
  Checked: day 60 -> 58 -> 60 identical counts, and a jump back to day 20 (a replay) identical to the first pass.
  `kessler select k=` scans the pool for the breakup's records (they are no longer contiguous); labels are
  "Debris <slot> (breakup <event>)".
- **Engine speed and memory at scale** (round 3, benchmark `harness_runs/kessler2/bench_year.satcmd`, the worker logs
  `kessler: bench day N` every 10 days). The small fragments leave the grid through **death buckets**
  (`DeathBucket`, one dense delta grid per 30-day window of deaths, subtracted when it ends: exact, bounded): one
  stored record per statistical orbit reached 66M records and ~5 GB by day 150. Deposits use 32 samples by a
  rotation recurrence, equal-area latitude bands and octant heading bins (no trig per sample), 4-16 statistical
  orbits by fragment count; `World::stateOf` has a direct Kepler path for pool records (no attitude terms, Newton
  stops when converged); engine events are spread through their 6-h step (`hash01`) and applied in time order (all
  at the midpoint, every collision of a step happened in the same second: dust clouds and re-entries in bursts). **A pair collision is carried to its spread time** (2026-10-24, `Event::sampleDt`, the old unused `firstRec`; kCacheVersion 17): the pair is together only at the sample time, and the projectile's fragments were built where IT was at the event's time, 350-13000 km from the target's (and from `Event::pos`, the dust cloud and the tracker's Watch); now its velocity relative to the target at the sample time, in the target's local frame (radial, along, normal), is turned into that frame at the event time and the projectile is placed on the target: same impact speed, one place (every piece at 0 km from `Event::pos` at the event; harness `kessler poscheck [n=] [ev=]`).
  **Measured** (RTX 3070 Ti, shipped roster, x1, `harness_runs/kessler2/b4`): one simulated year in 507 s (before
  these: 670 s and 13.3 GB); days 0-50 in 28 s, the busiest stretch (days 60-100: millions of collisions) ~3 s per
  sim-day, days 100-365 ~1.2 s per sim-day; working set 1.9 GB at day 50, 3.2 GB at 100, 4.3 GB at 351 (still growing
  ~0.2 GB per 50 days: the event log, 10.9M events by day 368). The 5M slots are full from ~day 80; live pieces then
  fall as the cascade grinds everything down (3.6M at day 100, 1.4M at day 365); by day 100 934k satellites are
  destroyed and by day 365 1.07M. Frame at 1 h/s: 19.5 ms at day 100 (GPU 13.5; the orbit pass 2.2 ms with 5M slots;
  the rest is the engine's threads competing while it computes the busiest stretch), 17.2 ms at day 365.
- Not modelled: orbits shrinking under drag (only the re-entry time), the impact flash,
  small-small collisions, the dust past 3 h (a ring around the orbit: physically invisible), re-entry smoke trails
  lit by the Sun after dusk.
