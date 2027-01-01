# Kessler syndrome: The Sun's Fury

"The Sun's Fury" is a Kessler-syndrome scenario that happens in sim time: a solar storm kills satellites, the
dead ones collide, every collision makes debris, and the debris makes more collisions. This page covers the
physical model (the storm, the breakup model, the collision engine, drag), up-close collisions, how the history
is computed, cached and kept reversible, and how debris, dust clouds, bands, rings and re-entries are drawn. The
launches that stop after the storm are on [Launches](launches.md); the aurora the storm brings is on
[Aurora and airglow](../rendering/aurora-airglow.md); the modal story notifications are on
[Sky events](../using/sky-events.md).

There is no mode to switch on. Before the storm arrives nothing differs from the plain sky, unless the player
breaks something up, which starts the scenario at that moment. Graphics presets change what is drawn, never what
is simulated: the same cascade, prebake, collisions, debris and re-entries run on every tier (including Potato
and Planetarium), and switching presets mid-cascade restarts nothing.

## The scenario

A Carrington-class coronal mass ejection (CME) leaves the Sun on 2041-05-28 at 09:30 UTC and arrives at the <!-- history-ok -->
Earth 17.5 h later, on 2041-05-29 at 03:00 UTC (`kFuryArriveT`). Its arrival is the scenario's **epoch**: <!-- history-ok -->
every time in it is counted in whole seconds from that moment (see
[Time and reference frames](time-and-frames.md#scenario-seconds)). The storm drives the space-weather model to
Kp about 11 for about half a day, so the aurora reaches mid-latitudes. Its Watch is offered on every graphics
preset (on Potato the storm night shows the dying satellites, collision flashes, debris and
re-entries, without the aurora).

The date ties the storm to the rest of the story's calendar. The arrival is 28.6 days, a little over one solar rotation, after
the Great African Eclipse of 2041-04-30, at which the flare's sunspot group is already on the disc, 19 deg short <!-- history-ok -->
of the central meridian (see [Sun, Moon and planets](sun-moon-planets.md#sunspots)). It is also half an hour
after the [Great Comet](comets.md) passes 560 000 km from the Earth, so the storm night falls inside the comet's
[meteor storm](../rendering/meteors.md) (zenithal hourly rate still about 7000 at the arrival). The coincidence
is story and timing only: the CME alone kills satellites, and no comet-debris term is modelled.

What follows, in order:

1. **The storm kills satellites.** Each working satellite present at the epoch dies with a probability that
   depends on its altitude and inclination (the radiation environment), drawn from a hash of its index:

    | Altitude | Probability |
    |---|---|
    | below 650 km | 1.5% |
    | 650 to 1100 km | rising linearly from 1.5% to 5% |
    | 1100 to 5000 km | 8% |
    | above 5000 km | 12% |

    multiplied by \( 0.7 + 0.6\sin^2 i \) (high inclinations cross the auroral zones), and by 0.1 for crewed
    stations (anything over 10 t: shielded and redundant). 85% of the deaths come in the first 15 hours, most
    of them early; the rest are latent failures over the following 1 to 21 days. Debris is passive and is not
    killed.
2. **Sun-reflecting mirrors lose control.** Any satellite type whose attitude aims a ground site (Reflect Orbital's
   55 m film sails) uses a dedicated storm-loss probability of **95%** (`kFuryMirrorLossP`,
   `TypeInfo::stormLossP`) instead of the generic altitude table. The storm lifts thermospheric density at 500 km
   roughly eightfold; aerodynamic drag torque on a face-on sail (~0.3 N·m with a ~1 m centre-of-pressure offset)
   saturates small reaction wheels within minutes, leaving only mirrors already feathered edge-on or safed in
   Earth's shadow in control. Each lost mirror fails between 0.5 and 13 hours after CME arrival (front-loaded on
   the density surge) as an ordinary storm kill: it tumbles, makes no beam, ground spot, cloud light or shaft,
   performs no collision avoidance, and re-enters within weeks (ballistic coefficient about 0.3 kg/m²).
3. **Dead formation members drift out of their clusters.** A dead member of a Starmind ring no longer holds its <!-- history-ok -->
   station. On its way out it can touch a mate (each contact kills with probability one half), and far along the
   orbit it can meet another cluster (see [Clusters after the storm](#clusters-after-the-storm)).
4. **The collision engine carries the cascade forward.** Every 6 hours of sim time it samples who is close
   to whom and draws collisions at physical rates. Every collision is a debris cloud from the NASA Standard
   Breakup Model, and the debris joins the next sample.

Four modal **event windows** mark the scenario as the running clock crosses them (see
[Sky events](../using/sky-events.md)): the CME's arrival (`suns_fury`), the cascade's first collision
(`first_collision`), and 10% (`destroyed_10`) and 50% (`destroyed_50`) of the roster satellites present at the
CME destroyed. The share milestones fire at their exact second (the \( k \)-th earliest death among satellites
present at the CME, \( k = \lceil \text{share} \cdot N_0 \rceil \)). Each window pauses time, snaps the clock
to the event's moment, and sets the rate to 1x forward.

A dead satellite tumbles on its orbit until drag brings it down; a destroyed one is gone. Each roster
satellite therefore has a **fate** at any sim time: working, dead (tumbling), destroyed (broken up) or
re-entered. A destroyed or re-entered satellite cannot be selected, a selection that goes is dropped, and a
lost crewed station gets no more crew flights (see [Crew flights](crew-flights.md)). The "(dead)" on a selected
or followed satellite's label is part of the same function of time: `refreshDeadLabels()` rewrites the label
whenever the fate at the current second differs from the text, so a rewind past the death shows a live
satellite again.

## The history: an event log

A collision depends on everything that collided before it, so unlike the rest of the simulation the scenario
has a genuine history. It is kept as an **append-only event log** (`kessler::EventLog`): a time, the objects
involved, a kind and an origin.

| Kind | What |
|---|---|
| kill | a satellite dies (the storm, or damage) and tumbles from then on |
| bump | a dead formation member touches a mate on its way out of the cluster |
| collision | a hypervelocity collision between two objects, or between an object and a small fragment |
| explosion | an object breaks up on its own (the player's Explode) |
| ASAT | a 20 kg interceptor at 9 km/s (harness only) |

The origin is the scripted storm, the engine or the player. Applying an event writes the pool records it
creates and the born, dead and end seconds of the objects it touches. Everything drawn is then a **function of
the current second**: a record is shown between its born and death seconds, a roster satellite tumbles from its
dead second and vanishes at its end second. Playing time back before an event simply stops drawing its results,
so time runs both ways exactly, as everywhere else in the simulation.

**Compact single-copy storage.** The engine holds one copy of the event log in fixed-table segments of 65 536
entries that never move in memory; the main thread reads it directly through a view (`KEventView`) up to the
count it has mirrored. Each event keeps a 20-byte core: an engine collision's time, seed and `sampleDt` are
rebuilt from its 6-hour step and pair (`engineEventOf()`), and a small-fragment hit's projectile mass is rebuilt
from its step and target (`gridProjectileMass()`) while its speed sits in the core. Scripted events, player
breakups, catastrophic pair collisions (used by the tracker's significant breakups) and anything that does not
rebuild bit-for-bit are spilled whole. The remaining 40 bytes of per-event detail (position, velocity, dust mass,
fragment counts, pair relative speed) live in per-segment arrays that are dropped once a whole segment is more
than 31 days behind the player's time and behind every rollback checkpoint; rewinding further than that already
replays the cascade and rebuilds them.

Random numbers come from hashes of (seed, index, channel), never from a shared stream. Engine seeds are
derived from the 6-hour step's own index on a fixed grid from the epoch, and a step applies its scripted events,
then the engine's, then the player's, in time order. So the history does not depend on thread count, on the
order objects are evaluated in, or on when the background computation happened to pause.

## Dead satellites

A dead roster satellite stays a roster record: it keeps its orbit and never manoeuvres again. Two things change.

- **It tumbles, starting from the pose it died in.** The tumble has an integer period of 40 to 600 s, a phase
  and an axis hashed from the satellite's index (see [Attitude](attitude.md#the-tumble-law)). The craft keeps
  the pose its attitude law gave it at the whole second it is drawn dead from: nadir and velocity are turned
  back along the orbit to that second, and every joint stays at the angle it had, so Sun-tracking arrays freeze
  where they were. That frozen pose then turns about the tumble axis by
  \( \omega\tau + \delta\,\text{smoothstep}(\tau / 30\ \text{s}) \), with \( \tau \) the time since that second,
  \( \omega \) the tumble rate and \( \delta \) the absolute tumble phase at death (`deadTumbleAngle()`,
  `kDeadSpinUpS`; `DEAD_SPINUP_S` in `sat_orbit.comp`). The angle is 0 at death, so nothing jumps as the
  satellite dies, and from 30 s on it is the absolute tumble phase, taken modulo one period from the scenario's
  whole seconds: a death that was watched and one that was jumped over show the same attitude, and the GPU and
  the CPU (`evalGroupPoses()` with `AttGeometry::deadOp`) agree at any date, so the mesh, the point and the
  occlusion job match.
- **A dead formation member drifts out of its ring**, along a closed form of the time since its death
  ([next section](#clusters-after-the-storm)).

Drag also sets its **end second**: when it re-enters (see [Drag](#drag-and-lifetimes)).

## Clusters after the storm

A Starmind cluster is a ring of 10 satellites 3 km across. What becomes of a damaged one follows from its
members' own orbits.

**Drift** (`rosterDriftAt()`; `rosterLaw()` in `sat_orbit.comp`, 16 bytes a satellite). A dead member moves along
its track for two reasons. Its semi-major axis is slightly off: a normal error of 3 m, the assumed width of a kept
slot, plus the push of whatever hit it. And drag acts on it alone (\( C_d = 2.2 \), its type's mass and area, a
tumbling area factor of 0.75 to 1.25, and the storm's thicker air as extra drag time), so it runs ahead of its slot
and sinks, and its plane turns with the lower orbit's J2 rate. Against a numerical integration with J2 and drag
the closed form stays within 10% out to 60 days. The median distance from the slot:

| Altitude | After 1 day | After 10 days | After 60 days |
|---|---|---|---|
| 575 km | 90 km | 3800 km | 110 900 km |
| 720 km | 15 km | 600 km | 15 000 km |
| 985 km | 1.1 km | 56 km | 1460 km |

A low cluster's dead leave within hours, a high one's within weeks.

**The operators** (`World::clusterOps()`, once a day). For the first three days after the arrival nobody dodges or
keeps station. After that a cluster that lost members closes ranks once: the survivors space themselves evenly round
the ring again. A cluster is also spread once, to twice its radius, when each member can expect one fragment hit a
year, read from the density field along the cluster's own plane. Each move comes 3 to 30 days after its reason, a
time fixed by the cluster's index, and takes half a day. The limit and both times are assumptions, since no operator
has published its rules.

**Breakups inside a cluster** (`World::cascadeHits()`). The fragments of a catastrophic breakup, from 1 cm to 1 m,
are flown for 15 minutes at the mates within 12 km, in the clusters of both parents. A hit disables the mate; a hit
of 40 J/g or more breaks it up, and its fragments fly in turn until nothing more is hit. A breakup disables about
five mates at 0.3 km/s, four at 1.3 km/s and two at 14.8 km/s.

**Two clusters crossing** (`World::sampleCrossings()`). Two orbits in different planes meet only at their two common
nodes, and only if their radii agree there to within the bodies' size. The chance is drawn per passage for every
dead member against all others, and the pair is moved along its track by the least that makes the meeting exact
(median 22 km). The event therefore has the time and place of a real meeting, and the projectile is the satellite
itself: `kesslerTrimAt()` glides its cluster to the meeting over the 3 to 24 hours before the impact and back after
it. Any further pair of the two rings that touches in the same passage collides too, which is rare.

Everything that follows from a breakup this way is derived again on replay, never stored in the log's prebaked pack
(`World::stepEvents()`).

!!! warning "Invariant"
    A replay loop must call `stepBegin()` and then `stepEvents()` in every step, including steps without events, or
    the operators' moves and the clusters' chains differ from the live run's.

## Breakups: the NASA Standard Breakup Model

Every collision and explosion is evaluated with the NASA Standard Breakup Model (Johnson et al. 2001,
Krisko 2011), in `breakupCollision()` and `breakupExplosion()`.

**Collisions.** With target mass \( M_T \), projectile mass \( M_P \) and relative speed \( v \), the
specific energy is \( E = \tfrac12 M_P v^2 / M_T \). At \( E \geq 40 \) J/g the collision is
**catastrophic**: both objects shatter and the fragmented mass is \( M = M_T + M_P \). Below it the target is
cratered and \( M = M_P\,(v / 1\ \text{km/s})^2 \) of ejecta comes off. The number of fragments larger than a
characteristic length \( L_c \) (m) is

\[
N(>L_c) = 0.1\,M^{0.75}\,L_c^{-1.71}.
\]

**Explosions.** \( N(>L_c) = 6\,S\,L_c^{-1.6} \). The model's scale factor \( S = 1 \) describes a
rocket stage of a few tonnes, so a heavier parent breaks into more pieces:
\( S = \max\!\big(1,\ (m / 2\ \text{t})^{0.75}\big) \), the collision law's mass exponent. The ISS makes about
13 000 pieces over 10 cm and about 330 over 1 m.

Each fragment takes:

- an area \( A = 0.556945\,L_c^{2.0047} \) and an area-to-mass ratio from the model's bimodal distribution in
  \( \chi = \log_{10}(A/m) \), whose two modes and weights depend on \( L_c \);
- an ejection speed lognormal in \( \nu = \log_{10} \Delta v \) with mean \( 0.9\chi + 2.9 \) (collision) or
  \( 0.2\chi + 1.85 \) (explosion) and standard deviation 0.4, in an isotropic direction.

The size distribution is truncated to \( [0.1\ \text{m}, L_\text{max}] \), where the largest piece is 0.15 of
the larger object's bounding diameter (at most 25 m), and it is cut at 1 m into two populations, handled
differently below.

**Momentum conservation in pair collisions.** In a catastrophic pair collision, each large piece keeps a share
\( \beta = 1 - 0.8\,u^{1.5} \) (\( u \in [0, 1] \) hashed per piece, giving \( \beta \in [0.2, 1] \) with mean
0.68) of its parent's velocity relative to the pair's centre of mass, plus its ejecta kick (`planFragments()`).
All records of the breakup are then shifted together so their mass-weighted mean velocity equals the
centre-of-mass velocity exactly. Each parent's debris therefore runs on in its own stream along the relative
velocity, with slower contact-zone pieces between them, while total momentum is conserved. The small-fragment
population (`planSmall()`) applies the same two-stream model and centre-of-mass shift, and the event's recorded
velocity (used by the dust cloud, bands and tracker Watch) is the centre-of-mass velocity.

**What happens to the objects.** A catastrophic collision ends both. A cratering collision that leaves no piece
over 1 m, by a projectile that survives it, on a target it does not kill, changes nothing visible and is not
recorded (once debris abounds there are millions of these). A cratering hit kills a working satellite with
probability one half: it tumbles from then on. When a formation member breaks up catastrophically, its fragments
are flown against the mates of its cluster, each hit at its own time
([Clusters after the storm](#clusters-after-the-storm)).

Each breakup also records its **dust**: 5% of the fragmented mass as fine dust (30% of that for a cratering
hit), its small fragments' count and rms ejection speed, and where and how fast the event moves. These drive
the [dust clouds, bands and rings](#dust-clouds-bands-and-rings).

## Large pieces: records drawn with the debris kit

Fragments of 1 m and more are what can be seen, so each is a **record** of its own in the debris pool: a
Keplerian orbit (see [Orbits](orbits.md#records-beyond-the-roster)) with a born second, a death second, a mass,
a radius and a ballistic coefficient \( C_d A/m \) with \( C_d = 2.2 \). To avoid storing the pool a third time,
the CPU satellite table (`SatOrbitTable`) synthesises pool-slot entries on demand from the mirror's `kPool`
array rather than keeping a separate copy of every debris orbit.

- **Count.** Up to 96 records per breakup while the pool is empty, fewer as it fills; beyond that each record
  stands for several real pieces (its weight). The large pieces never carry more than 60% of the parents' mass.
- **Orbit.** The breakup's centre-of-mass velocity plus the fragment's parent-stream and ejection velocity,
  converted to elements. A child keeps its parent's secular rates plus the J2 *difference* between its orbit and
  the parent's, so a cloud spreads around its parent's plane by differential precession while the roster itself
  needs no J2.
- **Spin.** Large pieces tumble slowly, seconds to a couple of minutes a turn: their glints are long flashes.
- **Appendages shear off whole.** The size distribution was made for compact bodies. When a satellite larger
  than 20 m shatters, 2 to 6 solar array sections (if arrays are more than 20% of its surface) and 1 or 2
  radiator sections (more than 5%) of up to 0.15 of its size (at most 12 m) tear off at 10 to 50 m/s. A
  Starmind leaves array sections about 10 m long; they stay near the parent's orbit and are the brightest
  flashes in the debris.

**The debris kit.** Each piece is drawn as one of nine models made by `tools/make_debris_models.py`: a torn,
folded array section with a spar stub (`debris_panel_*`), a radiator section of white paint and optical solar
reflector tiles whose glints flash like mirrors (`debris_radiator_*`), and a piece of bus with insulation and
fittings (`debris_chunk_*`), each small, medium and large. The kind follows the parent's surface (the share of
its facets in array and radiator materials, `debrisArrayShare` / `debrisRadiatorShare`), and the area is
snapped to the nearest size class's mean area, with the mass scaled to keep the fragment's area-to-mass. A
piece's brightness is therefore its model's, exactly: close up it is drawn as a mesh, and Go to and the info
window work on it.

The pieces belong to the **Collision debris** pseudo-constellation, appended to the list at load. Its Show and
Highlight work like any constellation's; highlighted debris is tinted orange and its census dot is drawn eight
times larger than a satellite's, since the census dot alone sits near the eye's limit.

## Small fragments: a density field

The fragments from 10 cm to 1 m are magnitude 13 to 17, never visible, and far more numerous: tracked one by one
they would mostly collide with each other. They are a **density field** instead (`kessler::DebrisGrid`).

- Each breakup's small population is 4 to 16 **statistical orbits**, stratified in size, each carrying an equal
  share of the count.
- Each statistical orbit is spread over its whole orbit into cells of 20 km of altitude × equal-area latitude
  bands (90) × 8 headings of 45 deg (110 altitude bins from 150 km), with the longitude averaged out. Its
  argument of latitude is sampled at 32 points by a rotation recurrence.
- Counts are fixed-point integers (4096 per fragment), so adding and removing deposits in any order is exact,
  and the history does not depend on order.
- They leave the field through **death buckets**: each statistical orbit's drag lifetime puts its deposit in
  the bucket of the 30-day window in which it dies, and when a window ends its bucket is subtracted from the
  grid. Memory is bounded (one bucket per window ahead), and deaths are up to 30 days late.

**Hits from the field.** For an object at radius \( r \) with velocity \( \mathbf{v} \), each heading bin of
its cell contributes \( n_h\,v_{\text{rel},h} \), where \( n_h \) is the bin's density over the cell's volume
and

\[
v_{\text{rel},h} = \sqrt{\big(2|\mathbf{v}|\sin\tfrac{\Delta\psi_h}{2}\big)^2 + (300\ \text{m/s})^2},
\]

\( \Delta\psi_h \) being the angle between the object's heading and the bin's (the 300 m/s stands for the
radial speeds of eccentric orbits). The probability of a hit in a step of \( \Delta t \) is
\( \sum_h n_h v_{\text{rel},h} \times \pi (r_\text{obj} + 0.15\ \text{m})^2 \times \Delta t \), times the
object's weight and the rate setting, times \( 1 - a \) for a working satellite (avoidance \( a \)). The
projectile's size is drawn from the \( L_c^{-1.71} \) power law between 10 cm and 1 m and its mass from the
area-to-mass distribution, so most hits are by 10 cm pieces of tens of grams, which crater rather than
shatter. Collisions between two small fragments are not modelled.

## The collision engine: the cube method

`engineSample()` implements the cube method (Liou 2006). Every 6 hours of sim time it takes one sample at the
step's middle:

1. Every live object is placed: the roster's dead and passive satellites, a quarter of the working ones
   (subsampled, each with weight 4), and every pool record (with its weight).
2. Space is divided into 20 km cubes; objects are sorted by cube.
3. Every pair sharing a cube, at least one of them passive, collides with probability \( P \) below. Pairs
   of two working satellites are skipped: they belong to coordinated constellations. Two cluster satellites are
   tested at their orbits' common nodes instead ([Clusters after the storm](#clusters-after-the-storm)).
4. Every object is tested against the small-fragment field (above).

\[
P = \frac{v_\text{rel}\,\pi (r_A + r_B)^2\,\Delta t}{V}\, w_A w_B \times \text{rate} \times (1 - a)^{[\text{one is working}]},
\]

with \( V \) the cube's volume and \( w \) the objects' weights.

The collisions found are spread over the step at hashed times and applied in time order, so collisions do not
all happen in the same second. Collision radii are \( \sqrt{A/\pi} \) of each object's mean projected area.

**Where a collision happens.** A pair is together only at the sample time, but its collision is applied at its
own, spread time. At that time the target is placed on its orbit and the **projectile is placed on the target**,
with the velocity it had relative to the target at the sample time, expressed in the target's local frame (radial,
along-track, orbit normal) and turned into that frame at the event time (`Event::sampleDt` carries the offset
between the two times). The impact speed and geometry are the ones the engine sampled, and both objects' fragments
start from one point: the event's recorded place (`Event::pos`, `Event::vel`). That is where its
[dust cloud](#dust-clouds-bands-and-rings) is drawn and where the [tracker's](#the-kessler-tracker) Watch looks.
Harness `kessler poscheck [n=] [ev=]` measures every piece's distance from that place at the event time (0 km)
and checks the debris centroid against the centre-of-mass velocity.

**Before the storm** (only when the player breaks something up early), working satellites dodge everything
(avoidance 1) and are left out of the sample: only the dead, the debris and passive junk collide. The
configured avoidance applies from the CME on.

### Drag and lifetimes

A record's death second is its drag lifetime: the time for its orbit to decay to about 120 km, integrated
through a piecewise exponential atmosphere for moderate solar activity, with eccentric orbits losing their
apogee first. A ballistic fragment whose perigee is already at or below 120 km dies where its descending arc
reaches 100 km (`ballisticEntryDelay()`), rather than at the breakup moment. During the storm the thermosphere's
density is multiplied by \( 1 + 7\,s(t) \), with \( s \) the scripted storm's shape. From 12 days after the CME
the storm's factor is exactly zero, so lifetimes depend only on the orbit and \( C_d A/m \); they come from a
lazily filled table (perigee height × log ballistic coefficient, log-interpolated). Orbits do not visibly decay
before the re-entry second; the object vanishes from its altitude and the fireball appears below it.

## Collisions up close

Collisions within 3000 km of the observer receive render-only close-up effects (`kesslerFillCollisions()`,
`kesslerCollisionJobs()`, toggled by `kessler.collision_closeup`, default on). Both tracked pair collisions and
bright small-fragment grid hits participate:

- **Pair approach stand-in.** Because the engine spreads collisions over the 6-hour step, the projectile's real
  record is thousands of kilometres away at the impact time. For the final 45 s (`kCollApproachS`) before a pair
  collision, a stand-in projectile is drawn along its true approach line (the target's state plus the relative
  velocity in the target's radial, along-track and normal frame times \( t - t_e \)), as a mesh in a reserved
  launch chunk (`kCollMeshSlots`) when resolved and as a sunlit point while unresolved, in the projectile's own
  attitude. The stand-in is selectable as a transient (`SelTransient` kind 10, panel reading
  `"<name> - on a collision course, impact in x s"`). When two clusters cross, the projectile is there itself with
  whoever still flies with it, and no stand-in is drawn (`KCollVis::real`).
- **Grid hits.** Hits by small 0.1 to 1 m fragments from the density grid have no approach projectile; their
  flash and sound use the fragment's mass and impact speed. Because grid hits outnumber pair collisions roughly
  10 to 20 times (mostly tens-of-gram pieces cratering fragments), a grid hit is drawn up close only when its
  peak flash at the eye reaches magnitude 1 or brighter (`kCollGridMaxMag = 1.0`), yielding roughly as many
  drawn grid hits as pair collisions.
- **Impact flash and fireball.** At impact, a flash powered by \( 10^{-3} \) of the smaller body's kinetic
  energy (capped at flare 400) follows \( 0.85\,e^{-t/0.06\text{ s}} + 0.15\,e^{-t/0.18\text{ s}} \), cooling
  from white to orange with \( e^{-t/0.14\text{ s}} \). An emissive fireball rides the centre of mass for 3 s
  with a sigma of 2 m plus 0.045 of the closing speed times its age; its resolved surface brightness is capped
  at its hot size (30 ms, \( s_{\text{hot}} \)) and falls as \( (s_{\text{hot}} / s)^2 \) as the vapour grows.
  The fireball is kept this tight so that it does not swallow the shards and the young dust cloud leaving the
  impact, or engulf a nearby camera. At any time warp, the frame whose sim interval crosses \( t_e \) and the
  following frame show the flash at peak so brief impacts are not skipped.
- **Shards.** Within 150 km of the eye, each collision younger than 60 s also throws 2048 glittering shards,
  drawn at full resolution after the half-resolution dust (see [Collision shards](#collision-shards)).
- **Sub-second birth and death gates.** Because the GPU's orbit shader (`sat_orbit.comp`) gates records and
  roster fates on whole seconds, the mirror enforces sub-second precision around impacts so satellites do not
  switch to dead or spawn converging fragments during the fraction of a second before \( t_e \):
  - `kesslerRosterHold()` holds every roster satellite a nearby collision kills or ends (its two bodies and
    every roster satellite within 200 km whose dead or end second is that second) whole in its own attitude
    until continuous sim time reaches \( t_e \). A satellite the impact kills without breaking up (a formation
    mate damaged by the breakup's cloud, up to a few kilometres away) dies later still: it is drawn dead from
    the whole second the debris front reaches it, \( \lceil t_e + d / 300\ \text{m/s} \rceil \) for a mate at
    distance \( d \), at most 10 s after the impact (`kDebrisSweepMps`, `kDebrisMaxDelayS`), and the hold on
    it lasts until its 30 s spin-up is over. Its tumble therefore starts from the pose of that second, and
    neither the GPU's whole-second gate nor the release of the hold moves it.
  - `kFirstBounds` and `kPoolUnborn` gate newly born pool slots (`bornSec = kNever` on the GPU until \( t_e \)):
    `kesslerShowGen()` and `kesslerShowUnborn()` compare each record's exact event time against continuous sim
    time, revealing new fragments on the first frame at or after \( t_e \) (and keeping a reused slot on its
    previous generation until then). Scrubbing backward in time re-arms both gates.
- **Collision sound.** Each collision drawn up close triggers one hit on the `impact` layer of the ambient
  synth (see [Ambient sound](../sound/ambience.md)): gain from centre-of-mass kinetic energy and distance
  (\( (1 + d / 2\text{ km})^{-0.75} \) in orbit), a falling 30 to 80 Hz bass thump, a crack and a short FDN
  reverb up close; when the observer is below 100 km altitude, a slow low-passed boom (~250 Hz) with a long
  dark tail on a 300 km distance scale.

## Computing the history in the background

The world (`kessler::World`) lives on a worker thread at below-normal priority, using about half the cores for
placing objects (and all cores but one while replaying or while the player waits at the frontier, on a
persistent thread pool `ChunkPool`). It is **lazy**: it simulates only a minute of the current time warp ahead
of sim time (at least two days, and always the storm's first two days), and idles otherwise. After a fast warp
it stops rather than computing hundreds of days ahead.

The main thread **mirrors** the worker's output each frame: new and changed records, roster changes, events
and small-fragment streams, worked through within a time budget per frame (3 ms normally, 12 ms while time is
held), then uploaded (a persistent 16 MB staging buffer, at most about 16 000 new records a frame). At fast
warps the deaths of records already on the GPU are sent in the order they arrive, at most about 24 000 (about
2 ms) a frame, without sorting the backlog, and the roster's dirty list sorts only what is new.

**Non-blocking GPU pool growth.** GPU pool buffers quadruple in size up to the 5 million-record cap. Once the
pool passes 40% of its current capacity, the next size's buffers are allocated ahead on a worker thread
(`kesslerPreallocTick()`). When growth triggers during a frame, the five descriptor sets that bind the pool's
buffers (`descSet`, `orbitDescSet`, `satRebakeDescSet`, `citySpriteDescSet`, `kFireDescSet`) are copied into
fresh sets from a pool of their own and swapped (`swapSatRosterDescriptors()`), while the old sets and buffers
stay valid for frames in flight and are destroyed a few frames later. If the mirror reaches capacity before the
pre-allocated buffers are ready (`kesslerGrowReady`), sync stops at that record and sim time holds at the
mirrored frontier rather than blocking the frame.

**Memory bounds and backpressure.** `World::capJournal()` enforces the 1 million-entry rollback journal cap at
every step, and lone checkpoints left more than a day behind the player are dropped. Generations of a pool slot
superseded more than 8 days before the player's time are dropped when the worker publishes
(`KesslerWorker::pruneOldGenerations()`), the worker pauses while more than 3 million published pool changes
await mirroring, and the mirror drops small-fragment streams and re-entry hour buckets more than 30 days behind
sim time (`kesslerPruneOldIndexes()`).

Sim time may run about two seconds of the current warp (at most one 6-hour step) past what has been mirrored;
past that it **holds**, with a banner, "Computing the debris cascade: day n of N", until the worker catches up.
The live counts in the settings are gathered over about a second of frames, not walked all at once.

### Player breakups

The info window's **Explode** button breaks up the selected satellite or debris piece at the current sim
time, at any date. Rockets, raising trains and retiring satellites cannot be broken up, nor a satellite whose
slot is not filled yet. A breakup before the CME starts the scenario at that step (switching it on if it was
off).

**Pre-CME warning.** When the clock is before the CME and no player breakup before the epoch exists yet,
clicking **Explode** opens a warning modal (`explode_warning.png`: *"WARNING / Exploding satellites disrupts
the space-time continuum. Are you sure?"* with **Yes**, **No**, and **PRAISE BE TO THE SUN**, the third button
jumping to the Sun's Fury Watch). A breakup before the CME moves the world's start to that step, bypassing the
shipped prebake so the cascade computes live. The warning pauses time and restores the clock rate it found.

A breakup is computed **in place**, without replaying the history:

1. The worker stops. The world keeps a **checkpoint** at each step start from one step before the player's time,
   and a **journal** of what every change overwrote since the oldest one: pool records, slot generations,
   roster seconds, the free list, the release heap, grid and bucket deposits (undone by their exact negatives).
2. The world is rewound to the last checkpoint at or before the breakup (`World::rollback()`), undoing the
   journal in reverse.
3. That one step is re-run on the main thread: the engine's own events of the step (they were sampled before
   the player acted) and then the breakup. The main thread's mirror is rewound to the same moment.
4. The worker carries on from there.

The debris is there the same frame and time keeps running: 30 to 100 ms on the main thread on day 9 of the
shipped cascade, 229 ms on day 30. The journal is capped at a million entries (about 200 MB); past that, when
time has been played back past the kept checkpoints, or for a breakup before the world's start (the first breakup
before the CME), the breakup falls back to rebuilding the history from the epoch with the breakup in it. That rebuild
(`kesslerRestart()` with `async` true) runs on a thread of its own: sim time holds at the breakup under the banner
"Computing the debris cascade: the breakup" until `kesslerRestartPoll()` installs the new worker (about 0.15 s for a
breakup before the CME), so the frame of the click is not stalled. A breakup clicked while such a rebuild runs is
queued and applied once the rebuild is in, again without a wait on the main thread. Both paths give identical
histories.

**Its debris hits the neighbours** (`World::blastChain()`). The collision engine samples encounters every 6 hours,
too coarse for the minutes in which a fresh cloud crosses the satellites around it. So a player's breakup flies its
debris, from 1 cm up, against every satellite within 100 km for 30 minutes:

- The small fragments are 192 expanding shells. A satellite of area \( A \) at distance \( r \) expects about
  \( N A / (4\pi r^2) \) hits; the count is drawn from a Poisson distribution. Pieces of 1 m and more are tested
  one by one.
- A hit tears pieces off the struck part. On a solar array it disables the satellite half the time, on a radiator or
  the body always. A hit on the body also bursts it one time in four, and that explosion's debris flies on, up to 128
  events in all.
- In a ring of ten Starminds a breakup makes about 1.9 hits and disables 1.2 satellites; in 15% of cases nothing is
  hit.

The 1 cm limit is the convention for hypervelocity impacts. An explosion's fragments leave at about 40 m/s, where a
1 cm piece carries about 1 J, so the damage is generous. Each hit is announced in the notice line as it lands
("Debris hit ... and disabled it"), and the Kessler tab counts the satellites each breakup has hit. A struck
satellite keeps its whole model: its pieces fly off, and only a disabled one tumbles. The shipped history has no
player breakup in it, so none of this affects its hash.

**Time turns forward.** A breakup belongs to the current moment, so one made while the clock runs in reverse sets the
clock forward at the same speed; a paused clock stays paused. Reversing afterwards, or setting the time back before
the breakup, undoes it.

!!! warning "Invariant"
    Every change to `World` state must be journaled (`jPool()`, `jSimple()`, `jDeposit()`), or a rollback
    silently keeps it and the in-place and rebuilt histories diverge.

The player's breakups are session state. Settings > Launches > THE SUN'S FURY lists them and can undo them all
("Undo my breakups"), which re-simulates without them.

### Shipped prebake, user cache and world snapshots

The default Sun's Fury history ships **prebaked** in `data/kessler/suns_fury_<hash>.pak` (copied to
`<exe dir>/kessler_prebake/`), covering about 1100 days past the CME in 42 MB. The compact
format (`KSF3`, `packEngineEvents()` / `EngineEventReader`) stores per 6-hour step only the sorted Rice-coded
targets of small-fragment grid hits and varint pair collisions; event times, seeds, `sampleDt`, and grid-hit
projectile speeds and masses are recomputed on replay with a per-step verification check, ensuring replay is
bit-identical to live sampling (verified with harness `kessler fingerprint`).

Replay applies events without sampling, preparing each breakup's pure outputs in parallel on all cores but one
(`World::applyBatch()`). The world hash covers the roster and its deployment dates, satellite types, scenario
settings, the debris kit and `kCacheVersion`. The app picks the longest matching history from the user cache
(`<user data>/kessler/suns_fury_<hash>.pak`, keeping the three newest) and the shipped prebake; any player
breakup truncates replay to its step (or skips the prebake altogether if before the CME). When a data or
logic change moves the hash, rebuild the prebake with `python tools/make_kessler_prebake.py` (~15 to 20 min);
harness `kessler prebake require=1` fails when the shipped prebake is stale.

!!! warning "Invariant"
    Bump `kCacheVersion` in `SatelliteSimKessler.cpp` whenever the world's logic changes. The hash sees data,
    not code, so an old cache or prebake would otherwise replay a history the new code would not produce.

**World snapshots.** For the default history (no player breakups, `kessler.snapshots` on), the app maintains in
`<user data>/kessler/` an append-only archive of small-fragment re-entry streams (`suns_fury_<hash>.streams`)
and up to four full-world snapshots (`suns_fury_<hash>_dNNNNN.snap`, about 0.9 to 1.4 GB each) at 30-day marks
(at least 60 days apart). One snapshot is written in the background during a catch-up wait. A later jump past a
snapshot, or a deep rewind requiring replay, restarts asynchronously from the latest snapshot at or before the
target time instead of replaying from the CME (for example, jumping from day 100 to day 535 takes about 7 s
instead of 35 to 50 s). Snapshots are not shipped because of their size.

## Slot recycling

The pool holds up to 5 million **live** pieces (about 553 MB of GPU memory when full). A record's slot is
released 300 s after its death (re-entry or destruction, so the fireball can finish) and reused by the next
record born after that, from a last-in-first-out free list fed in time order. Re-entry is therefore the garbage
collection. Each reuse is a new **generation** of the slot. The list is deterministic, so a replay reassigns
every slot identically and the event log's references stay valid.

The worker's change log carries a copy of every record as placed, so a piece that lives and is superseded
between two hand-overs still reaches the main thread. The main thread shows, per slot, the generation alive at
the current second (gated to the exact event time for newborn pieces), keeps the generations of reused slots
from the last 7 days to play backwards over, and re-checks a slot when sim time crosses a second at which it
changes hands, in either direction. Playing back further than that rebuilds the world from its event log (or
latest snapshot).

## Dust clouds, bands and rings

A breakup's dust evolves through three stages drawn in the half-resolution cloud pass (`cloud_march.comp`,
`dustCloudsCS`): a young cloud along the orbit (from the impact to 3 h), an orbital band (0.5 h to 11-14 h), and a
merged orbital dust ring around the Earth (~12 h to 30 days).

### Stage 1: young clouds and collision streams

Each breakup of the last 3 hours with dust is drawn as a sunlit cloud following its event's orbit
(`kesslerFillDust()`).

**Tube along the orbit.** For isotropic kicks \( \Delta\mathbf{v} \sim \mathcal{N}(0, \sigma_v^2 I) \) at the
breakup (\( x \) radial, \( y \) along-track, \( z \) cross-track, \( n \) the mean motion), the fragments
follow the Clohessy-Wiltshire solution:

\[
\begin{aligned}
x &= \tfrac{\sin nt}{n}\,\Delta v_x + \tfrac{2(1 - \cos nt)}{n}\,\Delta v_y, \\
y &= \tfrac{2(\cos nt - 1)}{n}\,\Delta v_x + \Big(\tfrac{4\sin nt}{n} - 3t\Big)\Delta v_y, \\
z &= \tfrac{\sin nt}{n}\,\Delta v_z,
\end{aligned}
\]

with \( \sigma_v \) the small fragments' rms kick, clamped to 80 to 500 m/s. The cloud is cut into pieces along
\( y \) (arc length on the orbit). Each piece holds the fragments at that \( y \): Gaussian across, with
the radial mean and spread conditional on \( y \), and a cross-track width \( \sigma_v|\sin\theta|/n \) where
\( \theta = nt + y/r \) is the angle those fragments have travelled since the breakup. So the tube **pinches**
through the breakup point and the point opposite it, where every fragment's orbit crosses, as real debris
clouds do. The widths are floored at 2.5 m in the first half second, rising to 30 m by 5 s (plus a little of the
saturated width), and at half the bow of a piece's straight extent from the arc. The spread starts at the
impact itself (the age is clamped at 5 ms only), so the cloud grows out of the parents' own size without a
frozen first frame.

The pieces are Gaussians at a regular spacing \( D \) whose sum is the cloud's along-track profile. \( D \) is a
continuous function of age: short enough that a straight piece stays inside the tube as the arc curves, never
shorter than about three half-resolution pixels at the cloud's nearest part, and longer when the budget binds.
Because it never steps, the cloud stretches into an arc without jumps; the end pieces carry the profile's tails,
so pieces appear and leave with almost no weight. Lumps along the cloud are a smooth noise in the fragments'
along-track kick, so they move and stretch with the fragments.

**Directional collision streams.** For a collision (pair or grid hit), a share of the young cloud's light is
drawn as **two directional streams** along the relative velocity while the tube keeps the core at the centre of
mass (`kessler.dust_jets`, default on):

- In a **catastrophic pair collision**, the two streams follow the momentum model (each side keeping a share
  \( \beta \) with mean 0.68 of its parent's velocity relative to the centre of mass, 75% of the cloud's light
  split by mass share).
- In a **cratering or grid hit**, target ejecta sprays forward and back along the impactor's path (65% of the
  light), faster with specific energy.
- While streams are active, the core's isotropic kick is capped at \( 0.25\,v_{\text{rel}} \) so low-speed
  formation bumps stay elongated rather than spherical. Cone half-angles narrow with specific energy (ejecta
  40 to 15 deg, parent stream 30 to 10 deg).
- Each stream is 7 Gaussians placed by the linear Clohessy-Wiltshire map of its mean kick and covariance; the
  streams hand their light back to the tube as they reach 1500 to 3000 km or 20 to 30 minutes of age.
  Explosions have no impact direction and stay round.

The streams' axis is the pair's relative velocity **in ECI** (`KCollVis::vrelEci`): the target's radial,
along-track and normal components of it, carried by the target's own frame at the impact. That is the direction
the engine moves the pieces along and the approach stand-in flies in on. The Clohessy-Wiltshire map, however,
works in the dust cloud's frame, which is the centre of mass's radial, along-track and normal at the breakup, so
`kesslerFillDust()` takes the ECI direction's components in that frame, and bends each stream's horizontal offset
(along- and cross-track) onto the sphere as the tube's pieces are.

!!! warning "Invariant"
    The target's components of the relative velocity are not the cloud's. The two frames coincide for a slow
    pair moving the same way, but a head-on pair's centre of mass moves mostly across the target's track, so its
    along-track axis lies near the target's normal: read in the wrong frame, the streams of a 15 km/s pair come
    out about 80 deg off the pieces. Any check of the dust against the relative velocity must compare in ECI.
    Harness `kessler state` reports `dust.clouds[].major_vs_vrel_deg`, measured on the Gaussians as uploaded
    against `vrelEci`, and `kessler poscheck ev=<i>` reports `axes`: the relative velocity, the drawn pieces'
    principal axis and the drawn dust's major axis, with their angles and screen projections. On a head-on
    Starmind pair the dust lies 0.02 deg from the relative velocity and the pieces 4.8 deg (their kick scatter).

**Light and close-up blending.** The optical depth through each Gaussian is closed form (an error function along
the ray). It is single-scattered with a phase \( 0.6\,\text{HG}(0.7) + 0.4 \) isotropic and an albedo of 0.25,
shadowed by the Earth at the ray's closest approach, extinguished by the air, and hidden by cloud from below.
Brightness is a physical estimate put on the point sources' scale: a cloud of magnitude \( m \) carries the
on-screen energy of a star of magnitude \( m \). Physically a cloud fades below the dark sky within minutes;
"Dust cloud brightness" (default ×30) keeps it visible longer. A big parent's cloud grows as the square root
of its dust past about 5 t at ×100, so a station's cloud does not blow out the view.

When a piece is resolved up close (its smallest sigma growing from 1.5 to 8 half-resolution pixels), its light
blends geometrically from point-source units to physical surface brightness (\( \pi \times \) radiance per unit
solar irradiance \( \times \) "Dust cloud brightness"), so from close range a fresh cloud reads as a faint veil
rather than filling the screen in white.

### Collision shards

The dust is a half-resolution volume: up close, in the first seconds, it cannot show the solid pieces a
collision throws. Each collision younger than 60 s and within 150 km of the eye (fully within 25 km, fading out
by 120 km; at most 16 at once) therefore also draws **2048 shards** as instanced quads in a full-resolution
pass after the sky's temporal resolve (`recordOrbitalFx()`, `shaders/orbital_fx.vert` / `.frag`), depth-tested
against the scene and the satellite meshes.

The shards are procedural, a pure function of the event's seed and age, and render-only: they are not the
engine's records and the world does not see them. Each one is assigned to one of the two momentum streams or to
the isotropic core, with the same weights, mean speeds, spreads and cone angles as the dust streams above, and
moves ballistically along the relative velocity from an offset on the parent's hull, so at age 0 the cloud is
the size of the satellite. A second-order Clohessy-Wiltshire term (\( a_R = 2nv_S \), \( a_S = -2nv_R \)) keeps
the shards on the dust as both drift over the minute. Sizes run from 8 cm foil flecks to 1.85 m panels (about a
fifth are panels of 0.55 m and more); each tumbles about its own axis at 2.5 to 26 rad/s and is one of three
materials (silver insulation and hull, gold Kapton foil, blue solar cells) whose narrow specular lobe flashes
as the tumbling normal crosses the Sun-eye half vector. A resolved shard is shaded as a surface; an unresolved
one is held at about 1.5 px (up to 3.4 px in a glint) and dimmed by its true coverage. Shards in the Earth's
shadow are lit only by the impact flash, which fades with a time constant of 0.18 s.

The two representations cross-fade: within the shards' range the volumetric dust of a young collision starts
at 0.18 of its light and eases to full over its first 2.5 s, so the sharp shards lead the impact, and the
shards fade out between 28 and 60 s of age as the dust cloud takes over.

### Stage 2: orbital bands

From 0.5 hours until an event's hour reaches 11 to 14 hours of age, the along-track spread
\( \sigma_v |4\sin(nt)/n - 3t| \) stretches thousands of kilometres (wrapping into a full orbit past ~2 h). The
band pass draws each event as a chain of clumps along its orbit: 400 km along-track sigma, 1.5 sigma spacing,
up to 36 clumps per band (`kClumpsMax`), with radial and cross-track spread floored at 20 km and capped at
250 km. On long or wrapped bands each clump's along-track sigma is at least 0.8 of its spacing so the ring is
continuous rather than beaded. Each band's light decays with \( e^{-\text{age}/3\text{ d}} \), scales by
`kRingGain` (2.0) in point-source units, and fades smoothly into the dust rings as the event's hour crosses
11 to 14 hours. Bands are ranked independent of the camera so view motion never reorders them.

### Stage 3: orbital dust rings

From roughly 12 hours to 30 days after breakup, near-circular breakups (perigee above 150 km) are merged by
orbital plane into persistent rings around the Earth (`kesslerDustRings()`, `kessler.dust_rings`, default on):

- **Plane bins.** Events are accumulated into bins of 25 km in semi-major axis, 1 deg in inclination and 4 deg
  in ascending node. As sim time advances, only the hour entering (11 to 14 h) and the hour leaving (30 days)
  are scanned.
- **Spreading and decay.** A ring's light decays as \( e^{-\text{age}/3\text{ d}} \) with a square-root knee at
  \( 2 \times 10^4 \), scaled by `kShellGain` (120) \( \times \) `kessler.dust_ring_gain` in point-source units.
  Its cross-track width grows with age from differential J2 nodal precession of the fragments (for example, a
  51.6 deg ISS-like ring widens from 95 to 151 to 302 km sigma at 1, 3 and 7 days, capped at 1500 km).
- **Geometry.** The brightest bins by surface brightness are drawn with 24 to 64 clumps each (spacing
  \( D = 0.8\sqrt{a\,w_R} \), along-track sigma \( 0.6\,D \)). In a late cascade overlapping rings form a broad
  haze across the sky from low Earth orbit and a halo around the Earth from high orbit; a single satellite's
  ring is drawn but stays faint.

### Budget

The dust system may use up to `kDustMax` = 640 of the 2048 Gaussians per frame of the shared emissive list
(`kMaxDustClouds`; the rest go to fireball trails and rocket plumes):

- **Young clouds and tubes:** up to 240 Gaussians (each young collision reserves 14 slots for its two streams).
  Clouds are ranked by surface brightness, every kept cloud receives its minimum pieces (15, fewer when small
  on screen), and clouds near the cut fade smoothly by priority (never the top 60%) and over the last 40% of
  their 3-hour window.
- **Orbital bands:** up to 144 Gaussians (`kRingBudget`), with the band at the cut fading by priority.
- **Orbital dust rings:** up to 256 Gaussians (`kShellBudget`), with the ring at the cut fading by priority.

### The fill on the CPU

Each frame `kesslerFillDust()` scans the events inside its window twice: the young clouds' 9 hours and the bands'
14.5 hours plus the collision engine's 6-hour step slack. Late in the cascade that window holds tens of thousands
of events (about 50,000 a day at day 1544), and the event log stores each one compactly, so reading an event means
rebuilding it. The fill therefore reads a cache of unpacked events (`DustEventCache`, `kesslerDustEvents()`) that
holds the window's events with their orbits: as time moves on it trims the front and appends the new events, and it
starts over on a jump, a roll-back or another world (the log's source or `kEventsRev` changing).

Both rankings, the young clouds and the bands, run in chunks of 1024 events (`kDustChunk`) on the storm catalog's
thread pool. A chunk hands on only its own best candidates (as many as the budget could draw), the chunks are joined
in the log's order, and only the part of the list the budget can reach is sorted. The result is the same set of
clouds, bands and pieces a single sorted pass draws.

!!! warning "Invariant"
    Code that rewrites events in the log in place must increment `kEventsRev`, or the dust fill keeps drawing the
    cached copies.

## Re-entries

Everything drag brings down re-enters as a fireball: dead satellites, large pieces, and (as a lighter version)
small fragments. A re-entry is drawn for 200 s from the second drag ends the object, under where its orbit puts
it at that moment. Only deaths **at** the drag second are re-entries; a destroyed object makes none.

**The model** follows re-entry observations (Starlink re-entries over North America, ATV-1, Hayabusa):

- The object glows from 100 km at 7.6 km/s, brightening as it descends (6 mag fainter at 100 km than at
  breakup).
- The main breakup comes at 78 km, about 81 s in, with a flash.
- Then a train of 3 to 80 fragments, by mass (\( 3 + 40\sqrt{m / 2500\ \text{kg}} \)). The remnant keeps its
  speed longest (a 160 s deceleration timescale); others slow over 15 to 115 s, light ones falling behind and
  below. About one in eight leads the main body by 150 to 350 m/s; cross-track spread is about 110 m/s.
- Each fragment's light goes as \( v^2 \) times the air's density, with a tumbling flicker; a quarter flare once
  (a tank, a battery). Nothing glows below about 2 km/s or 45 km.
- Colour runs from yellow-white while fast through orange to red-orange as it slows.
- **Brightness:** the main body at breakup is magnitude \( -4 - 2.5\log_{10}(m / 100\ \text{kg}) \) at 100 km:
  −7.5 for a 2.5 t Starmind. The fragments together shine about as the body did. Distance, daylight and the
  extinction along the eye-to-fireball path apply, so a fireball seen from above (an aircraft, orbit) is not
  dimmed by air it does not cross.
- **Material colours** ("Fireball material colours"): each fragment hashes a material that tints its
  temperature colour: steel, soot and composites 38% (no tint), aluminium 25% white, copper 12% green, titanium
  and magnesium 8% blue-white, sodium 10% yellow-orange, lithium cells 7% crimson (strongest while they flare).
  A large object's remnant keeps the hull's temperature colour.

Heads are point sprites appended to the visible list after the photometry pass (`kessler_fireballs.comp`), so
they get bloom and glare like any satellite. Each bright fragment's trail (its last 1.5 s of path, ending at its
head) and the main body's fading train (6 segments over about 18 s) are emissive Gaussians in the dust list.

**Small fragments re-enter too.** Each breakup's small statistical orbits that come down within the horizon are
merged by decay time into at most 4 **streams** (24 bytes each: decay and breakup seconds, a window of 15% of the
lifetime plus the merged spread, 1 hour to 5 days, plane, J2 node rate, count, mean mass). The main thread
expands them **per hour**: each stream overlapping an hour puts its share of re-entries into it, each at a hashed
second, point of the orbit and node spread. That is a pure function of the hour, so time still runs both ways.
They are drawn with the same model as 1 to 3 pieces, at magnitude \( -1.5 - 2.5\log_{10}(m/\text{kg}) \) at 100 km
divided by "Small re-entry brightness" (×1 is physical: about +1 for a typical 0.1 kg piece, meteor-faint). They
are not drawn past 1 h/s of time warp. From the ground they are obvious streaks; from orbit, moving dots.

"Watch the next re-entry" (Settings > Launches, harness `kessler reentry watch=1`) finds the next dead satellite
coming down over a dark sky (Sun below −8 deg there) within 48 hours, or else the heaviest piece within 6 hours,
and lands on it already burning: 45 s into its glow (the main breakup about 35 s later), at 1x, on the ground
120 km beside its track and 80 km back, on the side under the clearer sky (from the coarse cloud map), looking at
the breakup point with a 35 deg field of view, the fireball selected and tracked. Without `watch=1` the harness
lands 25 s before the breakup at the same distances (always on one side), with an 80 deg field of view and nothing
selected.

## Measured behaviour

With the shipped roster at the physical rate (RTX 3070 Ti, 1600×900, 16 threads):

- **Cascade scale.** The cascade runs away as expected for about a million satellites in narrow shells. In the
  shipped history the storm kills about 82 000 satellites. Of the roster's 1.52 million objects, 136 000 are dead or
  gone by day 45, 660 000 by day 100 and 1.16 million by day 163. 10% of the satellites
  present at the storm are destroyed on 2041-07-25 (day 58), 50% on 2041-09-16 (day 110) and 66% by 2041-12-25
  (day 210). The last whole cluster breaks between day 100 and day 163. The pool holds about 420 000 debris records at day 47 and its full 5 million by day 100, and the prebake's
  log is about 29 million events over 1100 days. Of the 50 000 Reflect Orbital mirrors, 95% lose control during the
  storm's first 13 hours, leaving about 2500 in control and dropping active beams worldwide by roughly 95%.
- **Prebake replay and snapshots.** From a fresh start, jumping across the cascade replays the shipped prebake
  instead of sampling live: about 2.5 s to two months past the storm, about half a minute to half a year past
  it, and ~7 s to re-enter a date past a cached world snapshot (e.g. day 100 to day 535). At 1 week/s from the
  CME, sim time runs through the prebaked range without holding. Live sampling past the prebake runs at roughly
  0.4 to 1.1 s per simulated day depending on cascade density.
- **Memory.** Working set is about 3.0 to 4.1 GB at day 170 and about 4.1 GB at day 1100 (event log ~650 MB,
  small-fragment streams ~730 MB, world and mirror pools ~1.0 GB combined, death buckets ~220 MB).
- **Frame cost.** Drawing is cheap: with a full pool the orbit pass costs about 2.2 ms, dust rings add under
  0.7 ms GPU and 0.4 ms CPU at worst cascade views, and collision dust streams add ~0.4 ms GPU. At day 1544 the
  dust fill (`kesslerFillDust`, meteors included) takes about 3.2 ms of CPU standing still and 4.4 ms while boosting
  in orbit (1920×1009). The shard pass
  draws nothing unless a young collision is within 150 km. The CPU bucket
  `kessler` (Performance tab, harness `perf`) holds the main thread's share.

## The Kessler tracker

The Missions window's **Kessler** tab (see [Missions](../using/missions.md)) shows the cascade at a glance
(`SatelliteSimKesslerTracker.cpp`):

- **A Sun's Fury strip**: the countdown to the CME, then "DAY n" of the cascade, and "computing" while the
  frontier holds sim time.
- **Big counts**: collisions, catastrophic ones, pieces of 1 m and more, 10 cm fragments made, dead, destroyed and
  re-entered satellites, satellites still working.
- **A globe** seen from the equator, with the debris shells drawn round it as a polar plot: radius = altitude
  (exaggerated 1.6 times), angle = latitude. The limb of an equatorial view is a meridian, so each latitude band's
  density sits where that latitude meets the sky. Blue marks where working satellites fly; a heat scale shows the
  chance a year that a 10 m² satellite there is hit by a tracked object (dead satellites and pieces of 1 m and
  more, not the small-fragment field),
  \[ P = 1 - e^{-n\,v\,A\,t}, \quad v = 10\ \text{km/s},\ A = 10\ \text{m}^2,\ t = 1\ \text{yr}, \]
  with \( n \) the objects per km³ of the shell's altitude-latitude cell. Numbered markers show the eight latest
  significant breakups (catastrophic collisions, explosions, ASAT tests, the player's) at their exaggerated place,
  and a cyan dot the observer. Dragging the globe turns it.
- **Collisions per day** since the CME, as a plot.
- **The latest breakups**, each with the number of satellites a player's breakup has hit and **Watch**: the clock goes to 3 s after it, at 1x, the eye 80 km beside the
  orbit (across its velocity) and 25 km below it so the debris shows against black space, with a 70 deg field of
  view; once the main thread's mirror holds a piece of that breakup it is selected and tracked.

Everything on the tab comes from the counts walk, which is spread over frames while the tab is open, so nothing
there walks the event log or the pool in one go. The globe is a CPU raster (256² pixels) re-drawn only when its
inputs change (a finished walk, a drag, the Sun moving about a degree), at most four times a second.

## Settings

The UI settings are in **Settings > Launches**: THE SUN'S FURY holds the simulation, GRAPHICS: DEBRIS AND
RE-ENTRIES the look. Changing the rate, avoidance or horizon re-simulates from the storm; the graphics settings
re-simulate nothing.

| UI label | `settings.json` key | Default |
|---|---|---|
| The Sun's Fury (2041-05-29) <!-- history-ok --> | `kessler.enabled` | on |
| Collision rate (×0.1, ×1, ×10, ×100) | `kessler.rate_multiplier` | 1 (physical) |
| Collision avoidance (0, 50, 90, 99%) | `kessler.avoidance` | 0.9 |
| Simulate up to (5, 20, 50 y) | `kessler.horizon_years` | 20 |
| Dust cloud brightness (×1 to ×1000) | `kessler.dust_gain` | 30 |
| Fireball material colours (Off, Subtle, Vivid) | `kessler.fireball_colors` | 0.8 (Vivid) |
| Small re-entry brightness (Off, ×1 to ×100) | `kessler.small_reentry_gain` | 30 |

Additional `settings.json` keys without UI controls (for testing and A/B checks):

| `settings.json` key | Default | Effect |
|---|---|---|
| `kessler.snapshots` | `true` | save and restore user-cache world snapshots at 30-day marks |
| `kessler.collision_closeup` | `true` | draw up-close collision stand-ins, flashes and fireballs |
| `kessler.dust_jets` | `true` | draw directional dust streams along collision relative velocity |
| `kessler.dust_rings` | `true` | draw orbital dust rings from ~12 h to 30 days (off = bands only, faded by 4 h) |
| `kessler.dust_ring_gain` | `1.0` | brightness multiplier for orbital dust rings |

Avoidance is the share of encounters between a working satellite and a tracked object (a dead satellite or a
fragment) that the working satellite dodges; dead satellites dodge nothing. THE SUN'S FURY also has "Watch the
next re-entry", live counts (days since the storm, how far the history is computed, collisions), "Open the Kessler
tracker" and, when the player has broken something, their count and "Undo my breakups". The default bookmark
"The Sun's Fury" lands on the storm's first night over Monument Valley, and the Missions window's Upcoming tab
and Sky events window carry cards for the CME. Launches stand down at the CME; see [Launches](launches.md).

The harness has `kessler state | mem | fingerprint | prebake [require=1] | savecache [out=] |
poscheck [n=] [ev=] [pair=1 [vmax=]] [kind=explosion] | crossings [hours=] [n=] [mates=] | wait [days=] [done] | breakup <sat> [kind=explosion|asat] |
collide <a> <b> | select [k=] | select dead | reentry` (see [Harness](../development/harness.md)).

## Limits

- Debris orbits do not decay before re-entry: drag sets only the death second. A dead cluster satellite does sink.
- While all 5 million records are alive, from about day 100, a new breakup gets no large pieces: only its small
  fragments join the cascade.
- A player's breakup does not test satellites that cross its cloud from more than 100 km away.
- Small-small collisions are not modelled; the small fragments are orbit-averaged in longitude.
- Collision avoidance is a constant share, not a manoeuvre.
- In the [browser version](../using/browser.md) the cascade ends 60 days after the CME, for memory: the debris there is keeps its orbits. The phone
  version has no Kessler event at all.
- Dust rings decay with a 3-day timescale and are dropped after 30 days; seen from inside Earth's umbra far out
  on the antisolar line, sunlit dust rings are not drawn.
- Re-entry smoke trails lit after dusk are not modelled, and tumbling mirrors cast no moving sun spots on the
  ground.
- The storm's kill probabilities are a scenario's choice, not a radiation-effects model.
- The Great Comet's debris kills nothing: the Earth is inside its meteor storm when the CME arrives, but only
  the CME takes satellites out.
- Collision shards are a close-up effect only: they are not records, cannot be selected and do not collide.

## Where in the code

| File | Function / symbol |
|---|---|
| `src/simulations/Kessler.h/.cpp` | `kessler::World` (`apply()`, `applyBatch()`, `simulate()`, `rollback()`, `checkpoint()`, `capJournal()`, `saveState()`), `EventLog`, `Event` (`pos`, `vel`, `sampleDt`), `breakupCollision()`, `breakupExplosion()`, `planFragments()`, `planSmall()`, `engineSample()`, `DebrisGrid`, `decayTime()`, `ballisticEntryDelay()`, `stormSeedEvents()`, `deadTumble()`, `rosterDriftAt()`, `clusterOps()`, `cascadeHits()`, `sampleCrossings()`, `stepEvents()`, `blastChain()`, `packEngineEvents()`, `EngineEventReader` |
| `src/simulations/SatelliteSimKessler.cpp` | `KesslerWorker`, `kesslerRestart()`, `kesslerSync()`, `kesslerPreallocTick()`, `kesslerBreakupInPlace()`, `explodeSatellite()`, `rosterFateAt()`, `kesslerFillCollisions()`, `kesslerCollPair()` (`KCollVis::vrelEci`), `kesslerRosterHold()`, `kesslerTrimAt()`, `kesslerShowGen()`, `kesslerShowUnborn()`, `kesslerFillDust()`, `kesslerDustEvents()` (the unpacked-event cache), `kesslerDustRings()`, `kesslerFillFireballs()`, `fbFrag()`, `kesslerGoToNextReentry()`, snapshots and cache, `buildKesslerSettingsSection()`, `buildKesslerGraphicsSection()`, `kCacheVersion`, `kFuryMirrorLossP` |
| `src/simulations/SatelliteSimKesslerTracker.cpp` | the Missions window's Kessler tab: `buildKesslerTrackerTab()`, the globe raster, `kesslerWatchEvent()`, `kesslerWatchPieceTick()` |
| `src/simulations/SatelliteSimEventWindows.cpp` | `kEventWinDefs` (`suns_fury`, `first_collision`, `destroyed_10`, `destroyed_50`), `explodeWarnNeeded()` |
| `src/simulations/SatelliteSim.h/.cpp` | `SatOrbitTable`, `swapSatRosterDescriptors()`, the frontier hold in `recordCompute()`, `refreshDeadLabels()` |
| `src/simulations/SatModel.h/.cpp` | `deadTumbleAngle()`, `kDeadSpinUpS`, the dead pose in `evalGroupPoses()` (`AttGeometry::deadOp`) |
| `src/simulations/SatelliteSimOrbitalFx.cpp`, `shaders/orbital_fx.vert`, `shaders/orbital_fx.frag`, `shaders/include/orbital_fx.glsl` | collision shards (`recordOrbitalFx()`, `GpuOrbitalColl`) |
| `src/simulations/SpaceWeather.cpp` | the scripted storm (`spaceWeatherSetScriptedStorm()`) |
| `shaders/sat_orbit.comp` | dead satellites' pose, tumble (`DEAD_SPINUP_S`) and drift, pool records |
| `shaders/sat_rebake.comp` | re-baking pool records' phases with the roster's |
| `shaders/kessler_fireballs.comp` | fireball heads appended to the visible list |
| `shaders/cloud_march.comp` | dust clouds, bands, rings and emissive trails (`dustCloudsCS`) |
| `tools/make_debris_models.py` | the debris kit models |
| `tools/make_kessler_prebake.py` | builds `data/kessler/suns_fury_<hash>.pak` |
