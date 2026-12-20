# Attitude

How each satellite is oriented: rigid attitude groups with closed-form pointing laws, one-axis joints,
kinematic trees for articulated models, tumbling debris and dead satellites, the attitude of the
brightness-mitigated Starmind, and how the older enumerated attitude modes map onto groups. How groups are
written in JSON is on [Satellite models](../modding/satellite-models.md) and
[Constellations](../modding/constellations.md).

## Rigid attitude groups

A satellite is one to four **rigid groups** (`AttitudeGroup`, `kMaxAttitudeGroups` = 4). Every group
has a body frame; the satellite's surfaces are mounted on groups. The first group, and any group without
a parent, is a **root**; its orientation comes from a pointing law. A **child** is hinged to its parent
and turns about the hinge by a one-degree-of-freedom joint.

Everything is evaluated in closed form from the satellite's orbit state (position, along-track velocity,
nadir) and the Sun's direction at the current sim time. No angular velocity is integrated, so attitude
is reversible like the rest of the [simulation](index.md#reversibility-state-is-a-function-of-sim-time).

### Targets

A pointing law or a joint aims a body vector at one of these directions (`AttTarget`):

| Target | Direction in ECI |
|---|---|
| `nadir` | \( -\hat{\mathbf{r}} \) |
| `zenith` | \( \hat{\mathbf{r}} \) |
| `sun` / `anti_sun` | \( \pm\hat{\mathbf{s}} \) |
| `velocity` / `anti_velocity` | \( \pm\hat{\mathbf{v}} \) (along-track) |
| `orbit_normal` / `anti_orbit_normal` | \( \pm\,\widehat{\mathbf{r}\times\mathbf{v}} \) |
| `sun_reflect_nadir` | \( \widehat{\hat{\mathbf{s}} - \hat{\mathbf{r}}} \): the mirror normal that reflects sunlight straight down |
| `sun_reflect_ground_site` | the mirror normal that reflects sunlight onto the satellite's chosen ground site (see [Reflectors and beams](reflectors.md)) |

The Sun direction is geocentric. Seen from a satellite it differs by at most the orbit radius over 1 AU
(about \( 5 \times 10^{-5} \) rad in LEO), which is negligible.

### The two-vector law (TRIAD)

A root's orientation is set by two body axes and two targets: the **primary** body axis
\( \mathbf{b}_1 \) points exactly at the primary target \( \mathbf{t}_1 \), and the **secondary** body
axis \( \mathbf{b}_2 \) points as close as it can to the secondary target \( \mathbf{t}_2 \). This is the
align/constrain scheme of STK and GMAT, solved with the TRIAD construction. Build an orthonormal triad in
each frame:

\[
\begin{aligned}
\text{body:}\quad & \mathbf{e}_1 = \hat{\mathbf{b}}_1, &
\mathbf{e}_2 &= \widehat{\mathbf{b}_1 \times \mathbf{b}_2}, &
\mathbf{e}_3 &= \mathbf{e}_1 \times \mathbf{e}_2, \\
\text{world:}\quad & \mathbf{w}_1 = \hat{\mathbf{t}}_1, &
\mathbf{w}_2 &= \widehat{\mathbf{t}_1 \times \mathbf{t}_2}, &
\mathbf{w}_3 &= \mathbf{w}_1 \times \mathbf{w}_2,
\end{aligned}
\]

and the rotation from body to world is

\[
R = W B^\top, \qquad B = [\mathbf{e}_1\ \mathbf{e}_2\ \mathbf{e}_3],\quad W = [\mathbf{w}_1\ \mathbf{w}_2\ \mathbf{w}_3].
\]

When the two targets are parallel (for example the Sun exactly along nadir) the roll about
\( \mathbf{t}_1 \) is undefined for that instant; the code picks any perpendicular (crossing with +Z, or
+X near the poles). That instant is a discontinuity in roll and lasts one frame at most.

The default root is primary \( +Z \to \) nadir, secondary \( +X \to \) velocity: a nadir-pointing,
velocity-aligned bus.

### Yaw steering

A nadir-pointing bus with a one-axis solar array has one free angle left, its yaw about nadir, and the
secondary target chooses it. Two choices are in use:

- **Velocity-yawed** (secondary \( +X \to \) velocity): the bus keeps one face forward. A cross-track
  array hinge is then the orbit normal, and an array turning about it stays off the Sun by the orbit's
  beta angle \( \beta \) (the Sun's elevation above the orbit plane): it can never do better than
  \( \cos\beta \) of full power. Over an
  orbit that averages 59 to 70% of full power in shells inclined 86 to 89 deg (2 to 6% in a dawn-dusk
  plane) and 74 to 82% at 50 to 55 deg. Guowang, OneWeb, Iridium, Starlink V2 Mini and V3 and the stations
  fly this law.
- **Yaw-steered** (secondary \( +X \to \) Sun): with \( +Z \) on nadir, \( +X \) lies along the Sun's
  horizontal direction, so a hinge along \( +Y \) stays perpendicular to the Sun and a `track` joint
  brings the array face-on at any beta angle. Qianfan, the 2020 Starlinks, Starlink V1.5 and the Starmind
  models fly this law.

The yaw-steered law is singular at orbit noon in a plane with \( \beta \) near zero: the Sun passes close
to the zenith and the bus turns 180 deg about nadir, at a peak rate of
\( \dot\psi = n / \tan\beta \) with \( n \) the orbit rate. At 1160 km that is 0.6 deg/s at
\( \beta = 5 \) deg and 6.3 deg/s at 0.5 deg. The law has no rate cap: the bus follows the closed form.

The choice changes what an observer sees as well as the power. A yaw-steered Qianfan's median magnitude
differs from a velocity-yawed one's by under 0.1 mag, but about twice as many of them are brighter than
magnitude 6 above 10 deg of elevation with the Sun 12 deg down, because the array is face-on to the Sun.

### Root turn

A two-vector root may carry one more rotation, applied after the law and before any joint: a turn of the
whole craft about its triad's second axis \( \mathbf{e}_2 \) (`AttitudeGroup::rootTurnDeg`). It is never
read from a file; the simulator sets it at run time. For a root whose primary axis is
\( (\sin p, 0, \cos p) \) with the secondary on \( +X \), a turn of \( d \) is exactly the craft built with
the primary axis at \( p + d \): \( B(p + d)^\top B(p) \) is that rotation. Body vectors are stored in the
root's triad coordinates (see [GPU form](#gpu-form)), so the baked lobes and occlusion data stay valid at
any turn and nothing is rebuilt. The [mitigated Starmind's bus pitch](#the-mitigated-starminds-attitude)
is this turn.

### The tumble law

Uncontrolled objects use the `tumble` law instead. Each satellite carries its own spin axis
\( \hat{\mathbf{a}} \), rate \( \omega \) and phase \( \phi_0 \) (drawn at random by the
[RandomShell](orbits.md#randomshell) distribution). With \( \hat{\mathbf{p}}, \hat{\mathbf{q}} \) a fixed
orthonormal pair perpendicular to the axis, body +X sweeps

\[
\mathbf{w}_1 = \cos\phi\,\hat{\mathbf{p}} + \sin\phi\,\hat{\mathbf{q}}, \qquad \phi = \phi_0 + \omega t,
\]

and the frame is \( [\mathbf{w}_1,\ \hat{\mathbf{a}} \times \mathbf{w}_1,\ \hat{\mathbf{a}}] \). The axis
is fixed in inertial space (torque-free spin about a principal axis); there is no nutation.

**Forced tumble.** A debris piece of the [Kessler scenario](kessler.md) is put on the tumble law whatever
its type's own laws say: its root group tumbles, and its child groups are carried with it.

### Dead satellites

A roster satellite that dies in the Kessler scenario does not jump to a tumble frame. It keeps the pose
its own attitude law gave it at the second it died, and that whole pose then turns about a tumble axis:

1. **The frozen pose.** The law is evaluated with the orbit turned back to the death second: nadir, the
   velocity and the ground-site aim are rotated back about the orbit normal by the mean motion times the
   time since death \( \tau \). Joints are evaluated in that frame too, so Sun-tracking arrays stay where
   they were.
2. **The tumble.** The satellite's spin is an integer period \( P \) of 40 to 600 s and a phase
   \( \phi_0 \), both hashed from its index, about a hashed axis. The pose turns about that axis by

\[
\theta(\tau) = \frac{2\pi}{P}\,\tau + \delta\,\operatorname{smoothstep}\!\left(0,\ 30\,\text{s},\ \tau\right),
\]

where \( \delta \) is the absolute tumble phase at the death second, taken modulo one turn
(`deadTumbleAngle()`, `kDeadSpinUpS`; `DEAD_SPINUP_S` in the shader).

At \( \tau = 0 \) the angle is zero, so there is no step in attitude at death. From 30 s on it equals the
absolute phase \( \phi_0 + 2\pi t / P \), taken modulo one period from the scenario's whole seconds, so it is
exact at any date and is the same whether the death was watched or jumped over. Replacing the root's frame
by a free tumble frame at the instant of death would turn the craft by 60 to 180 deg in one frame, and a
large flat satellite would flash by several magnitudes.

The CPU (`evalGroupPoses()` with `AttGeometry::deadOp`) and `sat_orbit.comp` use the same expression, so the
drawn point, the mesh and the occlusion job agree. The second a formation mate of a breakup is drawn dead
from is set by the scenario; see [Kessler](kessler.md).

**Sun-reflecting mirrors during The Sun's Fury.** Any satellite type whose attitude aims at a ground site
(`sun_reflect_ground_site`, such as Reflect Orbital's 55 m film sails) suffers a 95% attitude-control loss
during the storm (`kFuryMirrorLossP = 0.95`, applied via `TypeInfo::stormLossP` in `stormSeedEvents()`),
spread front-loaded between 0.5 and 13 h after CME arrival. Because the geomagnetic surge lifts the
thermosphere roughly eightfold at orbital altitude, aerodynamic drag torque on a large sail (~0.3 N m for a
~1 m centre-of-pressure offset) saturates small reaction wheels within minutes on a face-on pass; only
mirrors already feathered edge-on to the flow or safed in Earth's shadow keep control. Each lost mirror
tumbles as a dead satellite from the pose it held (producing loose glints only), stops aiming at ground
sites (emitting no beam, ground spot, cloud light, or shaft), ceases debris avoidance, and decays within
weeks (ballistic coefficient ~0.3 kg m⁻²).

## One-axis joints

Any group may carry one joint: a rotation by \( \theta \) about a body axis \( \hat{\mathbf{k}} \) (for a
child, its hinge axis). Five modes:

| Mode | Angle |
|---|---|
| `track` | turns a body vector \( \mathbf{j} \) (perpendicular to \( \hat{\mathbf{k}} \)) as close as possible to a target: a solar-array gimbal |
| `edge_on` | turns \( \mathbf{j} \) perpendicular to the target, choosing the smaller of the two solutions: a knife-edge roll |
| `edge_on_continuous` | turns \( \mathbf{j} \) perpendicular to the target, always on the same solution: a radiator that turns steadily, once per orbit |
| `fixed` | a constant angle (`angle_deg`) |
| `flare_mitigation_tilt` | the global "Flare mitigation tilt" setting, never less than the joint's own `angle_deg` and never more than its `limit_deg` |

For `track` and `edge_on`, write the rotated vector against the target \( \hat{\mathbf{t}} \):

\[
\mathbf{j}(\theta)\cdot\hat{\mathbf{t}} = a\cos\theta + b\sin\theta, \qquad
a = \mathbf{j}\cdot\hat{\mathbf{t}},\quad b = (\hat{\mathbf{k}}\times\mathbf{j})\cdot\hat{\mathbf{t}}.
\]

`track` maximises it: \( \theta = \operatorname{atan2}(b, a) \). `edge_on` zeroes it:
\( \theta_1 = \operatorname{atan2}(-a, b) \) and \( \theta_2 = \theta_1 \pm \pi \), the one of smaller
magnitude. `edge_on_continuous` always takes \( \theta_1 \), the solution that turns
\( \hat{\mathbf{k}}\times\mathbf{j} \) toward the target. All are then clamped to \( \pm \) the joint limit (`jointLimitDeg`, default 180). A joint with
`limit_ref` `limb` (`jointLimitFromLimb`) adds the dip of the Earth's limb at the satellite's own radius,
\( \arccos(R_\oplus / r) \), to that limit, on the CPU and in `sat_orbit.comp` alike. When an
authored \( \mathbf{j} \) is not exactly perpendicular to \( \hat{\mathbf{k}} \), its component along
the axis is removed first.

The rotation is applied with Rodrigues' formula to the whole frame, about the axis through the hinge
point:

\[
R' = R_{\hat{\mathbf{k}}}(\theta)\,R, \qquad \mathbf{t}' = R_{\hat{\mathbf{k}}}(\theta)\,(\mathbf{t} - \mathbf{p}) + \mathbf{p},
\]

where \( \mathbf{p} \) is the hinge point in world coordinates.

**Which edge-on mode.** As the target circles the joint axis once an orbit, the smaller of the two
`edge_on` solutions changes side twice an orbit, and the part jumps by 180 deg between two instants. Both
solutions are the same plane, so a lobe model does not notice, but a drawn mesh does. A part meant to turn
steadily, such as the ISS's thermal radiators on their rotary joints, uses `edge_on_continuous`: its angle
is continuous in time and advances by one turn per orbit. `edge_on` remains right for a roll that must stay
small, such as the knife-edge mode below.

### Flare-mitigation tilt

A `flare_mitigation_tilt` joint reads three numbers: the global angle \( \theta_g \) (the Photometry tab's
"Flare mitigation tilt (deg)", default 0), the joint's own `angle_deg` \( \theta_m \) (the tilt the design
flies by itself, default 0) and its `limit_deg` \( \theta_\text{max} \) (default 180, no clamp). The joint
turns

\[
\theta = \min\big(\max(\theta_g,\ \theta_m),\ \theta_\text{max}\big)
\]

(`attFlareTiltRad()`; the same expression in `groupFrame()`). On a Sun-tracking group with the joint axis
\( -Y \) (secondary target nadir), it pitches the Sun-facing normal toward zenith, so the panel's normal
makes exactly that angle with the Sun and its specular lobe moves away from the ground. While the array
tracks, its power is \( \cos\theta \) of the untilted array's; the satellite info window shows the cost
for the tilt the selected satellite flies, which is not always the setting.

A design that flies tilted sets `angle_deg`: the global setting then describes every other design and acts
on this one only above its own tilt. A design whose geometry leaves no room past some tilt sets
`limit_deg`; see [the mitigated Starmind](#the-mitigated-starminds-attitude).

### Joints at rest: the open book

A satellite still flying out of a launch can hold every joint at its rest angle, whatever its laws say
(`AttGeometry::jointsRest`). For a flat satellite with wings this is the "open book": arrays flat with the
bus, the low-drag pose of a train climbing from its parking orbit (see [Launches](launches.md)). A root
turn still applies in the open book; it is part of the root's attitude.

A raising train member flies the open book for its whole climb unless its model's `deployment` block sets
`open_book_below_km`. Then the open book holds only below that height. When the climb passes it, each
joint's angle is its law's angle times an ease that runs from 0 to 1 over 3 h
(`kOpenBookEaseS`) as a smoothstep, so the joint never turns faster than its own Sun tracking
(`satRestEaseAt()` on the CPU, `gJointsLaw` in the shader).

## The mitigated Starmind's attitude

The two brightness-mitigated Starmind variants (`spacex_ai_sat_mitigated_sso` and
`spacex_ai_sat_mitigated_30`, flown when **Brightness mitigation (speculative)** is on; see
[Constellations](../modding/constellations.md#brightness-mitigation)) combine the mechanisms above: yaw
steering, a root turn, a joint limit, a tilt joint and the open book. SpaceX has published no mitigation
for these satellites: this attitude is a model of what Starlink's published measures would do on this
design, not a description of flown hardware.

**Yaw-steered bus, pitched.** The bus is nadir-pointing and yaw-steered, with its primary axis
\( (\sin p, 0, \cos p) \) on nadir instead of \( +Z \). The nadir face, a dielectric mirror film, therefore
leans \( p \) away from the Sun's side. A nadir mirror is sunlit only while the Sun is below the satellite's
horizontal; pitched by \( p \), the film is sunlit only while the Sun is more than \( p \) below it. A
pitch equal to the dip of the Earth's limb (23 to 30 deg at 559 to 1002 km) takes the film out of sunlight
altogether. The nadir face then points \( p \) off nadir at all times, which a phased array steers
electronically.

The model files are written at a pitch of 12 deg, and the pitch is a live setting, separately for the
sun-synchronous planes and the 30 deg shells. Each frame `applyStarmindBusPitch()` compares the settings
with the type table and, where they differ, sets the root turn to the difference from the file's pitch.
Nothing is re-baked and the roster is not rebuilt.

**Array floor.** The arrays track the Sun on a `track` joint whose limit is a floor: they follow the Sun
exactly until the cell face would point less than the floor above the satellite's horizontal, and hold
there. The floor is 20 deg in the sun-synchronous planes (92% of plain tracking's orbit-average power) and
45 deg in the 30 deg shells (84%). The cells then never look down at the night side, and the array's back
never turns to the Sun. Measured from the bus's zenith, which the pitch leans toward the Sun, the joint
limit is \( 90 - \text{floor} - p \): 58 and 33 deg in the files. When the live pitch differs from the
file's by \( d \), the limit is reduced by the same \( d \), so the floor above the horizontal, and the
power, do not move.

A limit of "within 22 deg of flat", which holds a Starlink array edge-on to the limb at 550 km, would not
do here: the limb dips 26 to 30 deg at these shells, and for a Sun between 22 deg and the limb dip below
the satellite's horizon the clamp turns the 631 m² array's back to the Sun.

**Array tilt.** A `flare_mitigation_tilt` joint on top of the tracking group turns the cells further from
the Sun. Both files carry `angle_deg` 15, and at run time the two tilt settings below replace it. The
tilt is limited to \( 90 - \text{floor} - \text{the highest shell's limb dip} \): 40 deg in the
sun-synchronous planes and 15 deg in the 30 deg shells. Past the limit the array's back would face the Sun
while the satellite is lit over a dark observer; a tilt of 30 deg on the 30 deg shells would read median
magnitudes of 3.7 to 3.8, as bright as the unmitigated design.

**Raising.** Both files set `open_book_below_km` to 500. A Starmind train parks at 350 km and climbs for
14 to 36 days. The drag of Sun-tracking arrays is 72% of the climb's thrust at 350 km, 12% at 450 km, 5%
at 500 km and 2% at 550 km (mean solar activity), so below about 500 km the open book buys the climb and
above it the mitigated attitude costs almost nothing. Flying the open book all the way up would leave a
raising satellite flat to the sky, with none of its mitigation, for the whole climb.

### Predicted brightness

Predictions with nothing to compare them against: 5 000 sightings per shell, Sun at least 6 deg down,
satellite at least 20 deg up, the film as calibrated on Starlink V3 (see
[Results](../accuracy/results.md#starlink-v3-mitigated-mallama-et-al-2026)). "Over the limit" is the share
of sightings brighter than the IAU's recommended limit, \( V = 7.0 + 2.5\log_{10}(h / 550\ \text{km}) \).

| Design | Median V, sun-synchronous 575 / 725 / 985 km | Median V, 30 deg shells 559 / 702 / 962 km | Over the limit |
|---|---|---|---|
| as filed (no mitigation) | 3.42 / 3.88 / 4.61 | 3.34 / 3.33 / 3.69 | 100% |
| mitigated, pitch 12 deg, tilt 15 deg (the defaults) | 6.97 / 7.16 / 7.47 | 6.88 / 6.93 / 7.28 | 52 to 62% |

The pitch is the stronger lever, because the film is the brightest surface in most of the sightings over
the limit. With no tilt:

| Bus pitch | Median V over the six shells | Over the limit |
|---|---|---|
| 4 deg | 5.8 to 6.7 | 77 to 82% |
| 12 deg | 6.85 to 7.42 | 54 to 63% |
| 20 deg | 7.7 to 8.1 | 32 to 45% |
| 30 deg (the limb dip) | 8.65 to 9.33 | 26 to 28% |

The tilt removes the cell face as the brightest surface (22% of the over-limit sightings at 575 km with no
tilt, 13% at 15 deg, none from 20 deg) and nothing else: 15 deg adds 0.03 to 0.12 mag to the medians, more
tilt adds nothing, and the power while the Sun is above the floor is \( \cos 15^\circ = 96.6\% \).

!!! note
    `SatModelTool` reads the model files, so its numbers describe the pitch and tilt written in them. A
    trace exported from the app at another pitch replays at the file's.

## Kinematic trees and pivots

Geometry models use the group list as a tree. A child names its `parent` (which must come earlier in the
list) and a `hinge` (position and axis in the parent's body frame). At joint angle 0 the child's body frame
**is** its parent's; its joint then turns it about the hinge. A typical array: a root bus
(nadir/velocity), a child wing hinged on the bus's side with a `track` joint toward the Sun about the
wing's span.

Evaluation runs parents first. Each group's pose is a rigid transform from the model's rest frame (every
joint at zero) to the world:

\[
\mathbf{x}_\text{world} = R_g\,\mathbf{x}_\text{rest} + \mathbf{t}_g.
\]

### Per-component pivots

A component of a child group may set a `pivot` (relative to the group's hinge). The group's joint then
turns that component about the parallel axis through hinge + pivot, at the same angle. One joint thus
drives several parallel axes: the ISS model's four beta gimbals are one group with four pivots.
Orientations are unchanged, so every lobe normal and magnitude is unaffected; a posed **position** gains

\[
\Delta\mathbf{x} = (R_\text{parent} - R_\text{group})\,\mathbf{p}_\text{pivot},
\]

which every position consumer adds: occlusion samples and occluders, the reference ray-casts, OBJ export
and the mesh renderer (`satPivotOffset()` on the CPU, `pivotOffset()` in `sat_orbit.comp`).

## GPU form

On the GPU a group is `GpuAttGroup`, 64 bytes. To keep the shader's work to the minimum, **every body
vector of a tree is stored in the root's TRIAD coordinates**: a body vector \( \mathbf{v} \) becomes
\( (\mathbf{e}_1\cdot\mathbf{v},\ \mathbf{e}_2\cdot\mathbf{v},\ \mathbf{e}_3\cdot\mathbf{v}) \), computed
once per type on the CPU in double (`attTriadCoords()`). The shader then only builds the world triad
\( W \) from the two targets, and a body vector maps to world as \( W\,\mathbf{v}_T \). Lobe normals,
joint axes, joint vectors, occluder axes and sample points all use this convention.

A root's turn is `GpuAttGroup::rootTurnRad`, applied in `groupFrame()` right after the law.

`typeFrames()` builds up to four world frames, parents first, into four fixed registers and selects among
them with explicit comparisons (`pickFrame()`); a dynamically indexed local array would spill to memory.
Groups are read straight from the type buffer by index for the same reason. A child's translation is
rebuilt from the frames and each group's rest hinge point (`GpuSatType::originT`), mirroring the CPU's
pose translation.

`evalGroupPoses()` (`src/simulations/SatModel.cpp`) is the double-precision CPU mirror of
`groupFrame()` / `typeFrames()`, used by the photometric evaluator, traces, the mesh renderer and the
model viewer.

!!! warning "Invariant"
    `evalGroupPoses()` and `sat_orbit.comp`'s `groupFrame()` must stay in step, including the
    degenerate-roll fallback, the root turn, the joint clamp, the flare-tilt expression, the open-book
    ease and the dead-satellite pose. A divergence shows up as a GPU parity mismatch on any articulated
    model.

!!! warning "Invariant"
    The satellite type table is a mirrored buffer. A change to a group at run time (the Starmind pitch and
    tilt) must mark the patched records dirty (`ctx.mirrorDirty()`), or the GPU keeps the old attitude
    while the CPU moves and the selected satellite's parity is off by up to 1.3 mag.

## Legacy attitude modes

Older satellite types declare each surface's attitude as an enumerated `AttitudeMode`. At load,
`resolveAttitude()` converts every legacy surface to a group (`legacyAttitudeGroup()`), deduplicating
identical groups, so the GPU only ever sees groups. Defaults below are primary \( +Z \to \) nadir,
secondary \( +X \to \) velocity, surface normal \( +Z \).

| Legacy mode | Group | Surface normal (body) |
|---|---|---|
| `NadirPointing` | default | \( +Z \) (toward nadir) |
| `AntiNadir` | default | \( -Z \) (toward zenith) |
| `SunTracking` | primary \( +Z \to \) Sun, secondary \( +X \to \) nadir | \( +Z \) |
| `SunPerp` | as `SunTracking` | \( +Y \): edge-on to the Sun, perpendicular to the Sun-nadir plane |
| `SunTrackingTilted` | as `SunTracking`, joint `flare_mitigation_tilt` about \( -Y \) | \( +Z \) |
| `FlatMirror45` | primary \( +Z \to \) `sun_reflect_nadir` | \( +Z \) |
| `TargetedReflector` | primary \( +Z \to \) `sun_reflect_ground_site` | \( +Z \) |
| `KnifeEdge` | default, joint `edge_on` about \( +X \) keeping \( +Z \perp \) Sun, limit 10 deg | \( +Z \) |
| `Tumbling` | `tumble` law | \( +X \) |
| `Perpendicular` (secondary only) | the primary's group | \( +Y \) |

`Perpendicular` meant \( \widehat{\mathbf{n}_0 \times \text{nadir}} \), which has a fixed body equivalent
only when the primary is Sun-tracking; for other primaries it is approximated as \( +Y \) of the
primary's group (and logged when its weight is non-zero). Every shipped roster uses it only with weight
0. For the other modes the conversion reproduces the old per-mode normals to float rounding.

A type whose groups fail validation (a bad parent reference, too many groups) falls back to a single
nadir-pointing group, with the reason in `satlight_log.txt`. Every launch writes the resolved types to
`satellite_types_resolved.json` in the user data folder, in explicit group form that can be pasted back.

## Settings

| UI label | `settings.json` key | Default |
|---|---|---|
| Flare mitigation tilt (deg) (Photometry tab) | `photometry.flare_mitigation_tilt_deg` | 0 (range 0 to 45) |
| Brightness mitigation (speculative) (Constellations tab) | `photometry.brightness_mitigation` | off |
| Starmind bus pitch (deg) (Photometry tab); "SSO Bus Pitch" in the Mitigation Lab | `photometry.starmind_bus_pitch_deg` | 12 (range 0 to 40) |
| "30d Bus Pitch" (Mitigation Lab) | `photometry.starmind_bus_pitch_30_deg` | 12 (range 0 to 40); a settings file without the key takes the sun-synchronous pitch |
| "SSO Array Tilt" (Mitigation Lab) | `photometry.starmind_array_tilt_sso_deg` | 15 (range 0 to 40) |
| "30d Array Tilt (max 15)" (Mitigation Lab) | `photometry.starmind_array_tilt_30_deg` | 15 (range 0 to 15) |

The four Starmind settings act only on the mitigated variants. The Mitigation Lab is a tab of the Missions
window; see [Missions](../using/missions.md).

## Where in the code

| File | Function / symbol |
|---|---|
| `src/simulations/SatModel.h/.cpp` | `AttitudeGroup`, `AttTarget`, `JointMode`, `GpuAttGroup`, `attTriadCoords()`, `evalGroupPoses()`, `attFlareTiltRad()`, `deadTumbleAngle()`, `satPivotOffset()` |
| `src/simulations/SatPhotometry.h` | `satRestEaseAt()`, the dead-satellite attitude inputs |
| `src/simulations/SatelliteSim.cpp` | `legacyAttitudeGroup()`, `resolveAttitude()`, `writeResolvedSatTypes()`, `applyStarmindBusPitch()` |
| `src/simulations/SatelliteSimLaunches.cpp` | `kOpenBookEaseS`, the raising member's record |
| `tools/make_starmind_mitigated.py` | the mitigated Starmind files: `BUS_PITCH_DEG`, `FLOOR_DEG`, `TILT_DEG`, `TILT_LIMIT_DEG`, `OPEN_BOOK_BELOW_KM` |
| `src/simulations/SatelliteSimKessler.cpp`, `src/simulations/Kessler.cpp` | `kFuryMirrorLossP`, `TypeInfo::stormLossP`, `stormSeedEvents()` |
| `shaders/sat_orbit.comp` | `attTargetDir()`, `groupFrame()`, `typeFrames()`, `pickFrame()`, `childOffset()`, `pivotOffset()` |
