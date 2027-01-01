# Constellations

`constellations.json` defines every satellite in the simulation. It has two lists: **satellite types**, which
say what a satellite is and how it reflects light, and **constellations** (orbital shells), which place many
copies of one type in orbit. This page documents every field of both, with examples and the usual mistakes.
The satellites' 3D geometry, which most types refer to, is on [Satellite models](satellite-models.md).

The file sits next to the executable and is read once at start-up. `constellations.schema.json` beside it is a
JSON Schema: point an editor at it (the shipped file already does, through `"$schema"`) for autocomplete,
tooltips and validation as you type.

## File structure

```json
{
  "$schema": "./constellations.schema.json",
  "version": 1,
  "satellite_types": [ ... ],
  "constellations": [ ... ]
}
```

| Key | Meaning |
|---|---|
| `$schema` | Editor support only; ignored by the program |
| `version` | Schema version, 1. Not read by the program |
| `satellite_types` | The list of types (below). Required by the schema |
| `constellations` | The list of shells (below). Required by the schema |

Missing optional keys take their defaults, and the program ignores keys it does not know (the schema flags them).
If the file is missing or is not valid JSON, the program uses a built-in roster instead and prints why on standard
error; see [Modding](index.md#failure-behaviour-at-a-glance).

## Satellite types

A constellation refers to a type by its `name`, exactly and case-sensitively. A type is described in one of two
ways:

- **A geometry model** (`"model"`): a separate file with the satellite's parts, materials and moving joints. Its
  brightness is a physical apparent magnitude computed from that geometry. Every type in the shipped roster is a
  model type.
- **The legacy two-surface form**: one or two reflecting surfaces with a Phong lobe each, an area, a diffuse floor
  and a mirror fraction. Brightness is in tuned display units rather than a physical magnitude, and features that
  need geometry (the 3D view, Go to, magnitude traces and exports, part shadowing) are not available.

### Model types

```json
{
  "name": "Starlink V2 Mini (Gen2)",
  "model": "starlink_v2_mini",
  "base_color": [0.80, 0.87, 1.00]
}
```

| Field | Type | Default | Meaning |
|---|---|---|---|
| `name` | string | required | Unique name; shells refer to it |
| `model` | string | none | Model id: loads `satellite_models/<id>.json` next to the executable |
| `base_color` | `[r, g, b]`, 0 to 1 | `[0.95, 0.95, 1.0]` | Tint of the satellite's point of light. Cosmetic; it does not change the brightness |
| `mass_kg` | number > 0 | a default by model | The satellite's mass, used by [The Sun's Fury](../simulation/kessler.md) for collisions, breakups and drag |

With `model` set, every legacy field (`cross_section_m2`, `primary`, `secondary`, `diffuse`, `mirror_frac`,
`attitude_groups`) is ignored: the model file owns the geometry and the attitude. If the model file cannot be
loaded, the type falls back to its legacy fields, so a model type with no legacy fields becomes a plain 10 m²
nadir-pointing satellite. The reason is in `satlight_log.txt`.

**Lobe budget.** At start-up each model is reduced to a list of reflection lobes (one per distinct surface
orientation and material). A type flown by more than 10 000 satellites in total gets at most 48 lobes, a type
flown by fewer gets up to 256, because the per-frame cost is the number of visible satellites times their lobes.
A complex model in a large shell is merged down to 48 lobes, which costs some magnitude accuracy. See
[Satellite photometry](../simulation/photometry.md).

**Mirror types.** A model whose root attitude group aims at `sun_reflect_ground_site` casts beams onto the ground.
The beam's mirror area and reflectance are taken from the model's faces that point along that group's primary
axis; with no such face the type casts no beams (and the log says so).

### Legacy types

```json
{
  "name": "My Legacy Sat",
  "base_color": [1.0, 0.9, 0.8],
  "cross_section_m2": 10.0,
  "primary":   { "attitude": "NadirPointing", "spec_exp": 18.0, "weight": 1.0 },
  "secondary": { "attitude": "SunTracking",   "spec_exp": 6.0,  "weight": 0.3 },
  "diffuse": 0.02,
  "mirror_frac": 0.05
}
```

| Field | Type | Default | Meaning |
|---|---|---|---|
| `name` | string | required | Unique name |
| `base_color` | `[r, g, b]`, 0 to 1 | `[0.95, 0.95, 1.0]` | Tint, multiplied into the flare. Required by the schema for a legacy type |
| `cross_section_m2` | number > 0 | 10 | Reflective area. Brightness scales with \( \sqrt{A / 10\,\text{m}^2} \). Required by the schema |
| `primary` | surface | nadir-pointing, Lambertian, weight 1 | The dominant surface. Required by the schema |
| `secondary` | surface | weight 0 (off) | An optional second surface |
| `attitude_groups` | list of groups | none | Explicit rigid attitude groups for the surfaces to mount on (below) |
| `diffuse` | 0 to 1 | 0.02 | A Lambertian floor, visible from every angle. 0 makes the satellite visible only while a surface is aligned |
| `mirror_frac` | 0 to 1 | 0 | Fraction of the primary that is a near-perfect mirror: adds a very narrow spike (300 times the Phong peak) on top of the lobe |

**Surfaces.** A surface is oriented either by a legacy attitude string or by mounting it on an attitude group:

```json
{ "attitude": "SunTracking", "spec_exp": 12.0, "weight": 0.3 }
{ "group": "wings", "normal": [0, 0, -1], "spec_exp": 18.0, "weight": 1.0 }
```

| Field | Type | Default | Meaning |
|---|---|---|---|
| `attitude` | string | `NadirPointing` | A legacy attitude mode (table below) |
| `group` | name or index | none | An entry of this type's `attitude_groups`. Wins over `attitude` when both are present |
| `normal` | `[x, y, z]` | `[0, 0, 1]` | The surface normal in the group's body frame (only with `group`) |
| `spec_exp` | number ≥ 0 | 0 | Phong exponent: 0 is Lambertian, about 18 a sharp panel flash, 200 a sub-degree spike |
| `weight` | number ≥ 0 | 0 | Contribution relative to the primary (the primary is normally 1) |

Mounting a surface on a group changes only where it points; the brightness model is still the legacy one.

### Legacy attitude modes

Each mode is converted at load into an attitude group plus a body normal. The program then only works with
groups, and the converted form is written to `satellite_types_resolved.json` in the user data folder.

| Mode | Surface normal | Typical use |
|---|---|---|
| `NadirPointing` | Toward the Earth's centre | Antenna face (Starlink) |
| `AntiNadir` | Away from the Earth's centre | Radiators facing space |
| `SunTracking` | Toward the Sun | Solar arrays |
| `SunTrackingTilted` | Toward the Sun, tilted toward the zenith by the *Flare mitigation tilt* setting | Arrays steered to keep their glint off the ground |
| `SunPerp` | Along the Sun × nadir direction: always edge-on to the Sun | Radiators that never see the Sun; visible through `diffuse` |
| `FlatMirror45` | Halfway between the Sun and nadir: reflects sunlight straight down | A mirror lighting the ground below it |
| `TargetedReflector` | Reflects sunlight onto the satellite's chosen ground site | Orbital mirrors; sites come from [`reflector_targets.json`](reflector-targets.md) |
| `KnifeEdge` | Nadir-pointing, rolled about the velocity axis to turn edge-on to the Sun, at most ±10° | Starlink's roll policy |
| `Tumbling` | Spins with the satellite's own random axis and rate | Debris |
| `Perpendicular` | Secondary surface only: +Y of the primary's group | Kept for old files; exact only when the primary is `SunTracking` or the weight is 0 |

An unknown mode string is reported on standard error and treated as `NadirPointing`.

### Attitude groups

An attitude group is a rigid body frame that some of the satellite holds still in. Its orientation is a
**two-vector law**: one body axis points exactly at a target, and a second body axis points as close as possible
at a second target, which fixes the roll. An optional one-axis **joint** then turns the group. The same format is
used by model files, which add parent-child trees; see
[Satellite models](satellite-models.md#attitude-groups-and-the-kinematic-tree) and [Attitude](../simulation/attitude.md).

```json
{
  "name": "wings",
  "primary":   { "axis": [0, 0, 1], "target": "nadir" },
  "secondary": { "axis": [1, 0, 0], "target": "velocity" },
  "joint": { "mode": "track", "axis": [0, 1, 0], "vector": [0, 0, -1], "target": "sun" }
}
```

| Field | Type | Default | Meaning |
|---|---|---|---|
| `name` | string | `group<index>` | Referred to by a surface's `group` |
| `law` | `two_vector` or `tumble` | `two_vector` | `tumble`: uncontrolled spin about the satellite's own random axis; body +Z is the spin axis and +X sweeps the plane around it |
| `primary.axis` | `[x, y, z]` | `[0, 0, 1]` | Body axis that points exactly at `primary.target` |
| `primary.target` | target | `nadir` | |
| `secondary.axis` | `[x, y, z]` | `[1, 0, 0]` | Body axis pointed as close as possible at `secondary.target`. Must not be parallel to the primary axis |
| `secondary.target` | target | `velocity` | |
| `joint.mode` | see below | `none` | Required inside `joint` |
| `joint.axis` | `[x, y, z]` | `[1, 0, 0]` | The rotation axis, in the group's body frame |
| `joint.vector` | `[x, y, z]` | `[0, 0, 1]` | The body vector that `track` and `edge_on` aim. Must not be parallel to the axis |
| `joint.target` | target | `sun` | What `track` and `edge_on` aim at |
| `joint.limit_deg` | number | 180 | Rotation limit for `track` and `edge_on`, either side of the rest angle. With `limit_ref` `limb` it is added to the limb dip and may be negative (down to −90). For `flare_mitigation_tilt`: the most the joint tilts, whatever the setting |
| `joint.limit_ref` | `rest` or `limb` | `rest` | `limb`: the limit is `limit_deg` plus the dip of the Earth's limb below the satellite's horizontal, \( \arccos(R_\oplus / r) \), at the satellite's own radius (23.2° at 560 km, 29.6° at 960 km) |
| `joint.angle_deg` | number | 0 | The rotation for `fixed`. For `flare_mitigation_tilt`: the tilt the design flies by itself, with the setting at 0 |

Joint modes: `none`; `track` (turn so `vector` points as close as possible at `target`, like a solar-array
gimbal); `edge_on` (turn so `vector` is perpendicular to `target`, the smaller of the two solutions);
`edge_on_continuous` (edge-on on one fixed solution, so the joint turns smoothly once per orbit instead of swapping
solutions twice an orbit: a thermal radiator); `fixed` (a constant `angle_deg`); `flare_mitigation_tilt` (the
angle of the global *Flare mitigation tilt* setting, never less than the joint's `angle_deg` and never more than
its `limit_deg`).

`limit_ref` `limb` exists for arrays that must stay edge-on to the Earth's limb at every altitude. On a
nadir-locked parent whose tracked vector points at the zenith at rest, `limit_deg` 0 with `limit_ref` `limb` lets
the array tilt toward the Sun until its face lies along the line to the limb, and no further: the ground cannot
see the cells, and the back stays dark until the Sun drops below the limb. A fixed `limit_deg` gives that only at
one altitude.

Targets:

| Target | Direction |
|---|---|
| `nadir` / `zenith` | Toward / away from the Earth's centre |
| `sun` / `anti_sun` | Toward / away from the Sun |
| `velocity` / `anti_velocity` | Along / against the orbital velocity |
| `orbit_normal` / `anti_orbit_normal` | The orbit's angular-momentum axis, and its opposite |
| `sun_reflect_nadir` | The normal that reflects sunlight straight down |
| `sun_reflect_ground_site` | The normal that reflects sunlight onto this satellite's chosen ground site |

A legacy type's surfaces and groups together may use at most four groups (the schema allows two in
`attitude_groups`). Anything invalid (parallel axes, a joint vector along its axis, a surface naming a missing
group) is logged and the type falls back to a single nadir-pointing group.

## Constellations

Each entry is one constellation of one type. Most entries are one shell (one altitude, one pattern); a `Shells`
entry carries a whole filed table of shells, and a `List` entry a set of named satellites (below).

```json
{
  "name": "Starlink Gen2 shell 1",
  "type": "Starlink V2 Mini (Gen2)",
  "alt_km": 530.0,
  "incl_deg": 53.0,
  "num_planes": 72,
  "per_plane": 22,
  "enabled": true,
  "distribution": "Walker"
}
```

| Field | Type | Default | Meaning |
|---|---|---|---|
| `name` | string | required | Shown in the Constellations tab; also the key under which its on/off state is saved |
| `type` | string | required | A `satellite_types` name, exactly. An unknown name skips the shell |
| `alt_km` | number > 0 | required (not for Shells or List) | Altitude above the Earth's mean radius (6371 km) |
| `num_planes` | integer ≥ 1 | required (not for Shells or List) | Walker: number of planes. Other distributions: only a factor of the total |
| `per_plane` | integer ≥ 1 | required (not for Shells or List) | Satellites per plane. **Total = `num_planes` × `per_plane`** for Walker, RandomShell and Disk |
| `incl_deg` | 0 to 180 | 0 | Inclination. Above 90 is retrograde. RandomShell: the maximum |
| `enabled` | boolean | true | Whether the shell is shown (see the note on saved settings below) |
| `distribution` | `Walker`, `RandomShell`, `Disk`, `Shells`, `List` | `Walker` | How the orbits are generated. Any other value is treated as `Walker` |
| `category` | string | inferred from the name | The group the Constellations tab lists the entry under (see [Categories](#categories)) |
| `alt_jitter_km` | number ≥ 0 | 0 | RandomShell and Disk: each satellite's altitude is offset by a uniform random amount within ±this |
| `raan_deg` | number | 0 | Disk: the plane's right ascension of the ascending node |
| `align_terminator` | boolean | false | Disk: put the plane on the day-night terminator, sun-synchronous (overrides `incl_deg` and `raan_deg`) |
| `num_rings` | integer ≥ 1 | 1 | Disk: number of concentric rings |
| `ring_spacing_km` | number ≥ 0 | 0 | Disk: altitude step between rings |
| `groups` | list of shell groups | none | Shells: the shell table (see [Shells](#shells)). Required for Shells |
| `members` / `members_file` / `class_types` | | none | List: the named satellites (see [Named satellites](#named-satellites-list)). One of the first two is required for List |
| `cluster_size` | integer ≥ 1 | 1 | Walker, Disk and Shells: satellites per formation cluster. 1 = no clusters |
| `cluster_shape` | `line` or `ring` | `line` | How a cluster's members are arranged (see [Formation clusters](#formation-clusters)) |
| `cluster_spacing_km` | number > 0 | 1 | `line`: along-track distance between neighbouring members |
| `cluster_radius_km` | number > 0 | 0.2 | `ring`: the formation's size ρ, its along-track semi-axis (the radial amplitude is ρ/2) |
| `cluster_relative_orbit` | `circular`, `projected_circular`, `in_plane` | `circular` | `ring`: the shape of the relative orbit (see [Formation clusters](#formation-clusters)). An unknown value logs a line and uses `circular` |
| `walker_phasing` | number ≥ 0 | none (random phases) | Shells: the Walker phasing factor F; each plane of a shell starts F / `planes_per_shell` of a cluster gap ahead of the plane before it (see [Shells](#shells)) |
| `cluster_alt_jitter_km` | number ≥ 0 | 0 | Shells: each cluster's altitude is offset by up to ±this |
| `cluster_phase_jitter` | number ≥ 0 | 0 | Shells: each cluster's position along the orbit is offset by up to ±this fraction of the gap between clusters |
| `cluster_raan_jitter_deg` | number ≥ 0 | 0 | Shells: each cluster's node is offset by up to ±this |
| `cluster_incl_jitter_deg` | number ≥ 0 | 0 | Shells: each cluster's inclination is offset by up to ±this |
| `raan_spread_deg` | 0 to 90 | 0 | Shells, sun-synchronous groups only: each plane's node is offset from its terminator node by up to ±this |
| `raan_spread` | `even` or `random` | `even` | How the offsets of `raan_spread_deg` are chosen |
| `ltan_h` | number | `18` | Disk with `align_terminator`, and Shells with sun-synchronous groups (each shell's first plane): local time of the ascending node in hours (`18` = dusk node, `6` = dawn node) |
| `desktop_only` | boolean | `false` | Left out of the roster the browser and phone builds pack. The desktop app ignores it |
| `orbit_lines` | boolean | `false` | Draw rings along this constellation's orbital planes (the ORB pill in the Constellations tab) |
| `orbit_color` | `[r, g, b]`, 0 to 1 | auto | Optional colour for this constellation's orbit rings |
| `type_mitigated` | string | none | A `satellite_types` name used instead of `type` when **Brightness mitigation (speculative)** is enabled |

All orbits are circular.

### The distributions {#the-three-distributions}

**Walker.** `num_planes` planes at inclination `incl_deg`, their ascending nodes evenly spread over 360°, each
with `per_plane` satellites. Each satellite's position along its orbit is random, so the planes are not phased
against each other (with clusters, the clusters are evenly spaced from a random start instead).

**RandomShell.** `num_planes` × `per_plane` satellites, each with a random node, a random inclination between 0
and `incl_deg`, a random position along the orbit, and an altitude jittered by `alt_jitter_km`. Each also gets a
random tumble axis, rate and phase. Use it for debris and mixed-inclination populations.

**Disk.** Concentric rings in one orbital plane: the "flat disk" seen from orbit. The total `num_planes` ×
`per_plane` is divided evenly over `num_rings` rings (the last rings take any shortfall). The rings are centred on
`alt_km` and spaced by `ring_spacing_km`, so the shell spans `(num_rings − 1) × ring_spacing_km` of altitude.
Within a ring the satellites are evenly spaced. With `align_terminator: true`:

- each ring's inclination is the sun-synchronous inclination for that ring's own altitude (from the Earth's J2
  oblateness), so rings at different heights are tilted slightly differently;
- the node starts from the mean Sun's right ascension plus the `ltan_h` offset (default `18`, the dusk terminator node
  90° ahead of the mean Sun; `6` gives the dawn node) at the simulation start, and precesses one turn per year to
  keep that relation to the Sun. Using the mean Sun avoids shifting the local time by the start date's equation of
  time.

**Shells.** A table of shell groups, such as the Table 1 of a filing with the US Federal Communications
Commission (FCC). Each group puts `shells` shells evenly over an altitude range, each with `planes_per_shell`
planes of `per_plane` satellites; a group is either sun-synchronous or a Walker set. See [Shells](#shells).

**List.** Named satellites, each its own orbit and possibly its own type: the geostationary belt. See
[Named satellites](#named-satellites-list).

!!! warning "Tumbling types need RandomShell"
    Only RandomShell gives each satellite a tumble axis and rate. A type whose attitude is `tumble` (or the legacy
    `Tumbling`) flown in a Walker, Disk or Shells entry does not spin: every copy holds the same fixed orientation.

### Shells

A `Shells` entry has no `alt_km`, `num_planes`, `per_plane` or `incl_deg`; it has a `groups` list instead. Each
group is one row of a shell table:

| Field | Type | Default | Meaning |
|---|---|---|---|
| `alt_min_km` | number > 0 | required | Altitude of the lowest shell |
| `alt_max_km` | number > 0 | `alt_min_km` | Altitude of the highest shell |
| `shells` | integer ≥ 1 | required | Number of shells, spread evenly from `alt_min_km` to `alt_max_km` (a single shell sits at the middle of the range) |
| `planes_per_shell` | integer ≥ 1 | required | Orbital planes in each shell |
| `per_plane` | integer ≥ 0 | required | Satellites in each plane |
| `sun_synchronous` | boolean | false | Make every shell of the group sun-synchronous |
| `incl_deg` | 0 to 180 | 0 | Inclination of every shell (shorthand for equal minimum and maximum) |
| `incl_min_deg` / `incl_max_deg` | 0 to 180 | `incl_deg` | Inclination of the lowest / highest shell; the shells between run linearly from one to the other |

A group holds `shells` × `planes_per_shell` × `per_plane` satellites. Without clusters, the satellites of a plane
are evenly spaced around it from a random starting phase.

**Walker groups** (`sun_synchronous` false) spread their planes' nodes evenly over 360°, and stagger each shell
by a fraction 1/`shells` of the gap between planes, so the planes of neighbouring shells do not coincide.

**Sun-synchronous groups** ignore the inclination fields: each shell takes the sun-synchronous inclination for
its own altitude, and its node precesses once a year with the Sun, as a terminator-aligned Disk does. The planes
start at the mean Sun's **dusk node**, the node at 18:00 local time (LTAN 18:00, mean Sun right ascension + 90° at
simulation start), and are spread evenly in right ascension from there. `ltan_h` moves that first node: with `6`, a
single plane per shell is a ring whose satellites climb northward at dawn, as Starcloud's do. Two planes per shell therefore give the 18:00
and 06:00 planes: two near-polar rings along the terminator that cross at the equator, an "X-ring" seen from the Sun.

**Node spread.** `raan_spread_deg` shifts each sun-synchronous plane's node by up to ± that many degrees from its
terminator node (15° is one hour of local time). With `raan_spread` set to `even`, the shifts follow a
golden-ratio sequence over the entry's planes, which covers the range evenly; `random` draws them uniformly,
which clumps. Without a spread, every shell of a group shares the same two planes, and shells only a couple of
kilometres apart, flying clusters hundreds of metres to kilometres across, pass through each other; see
[Orbits](../simulation/orbits.md#node-spread). Walker groups ignore the spread.

**Walker phasing.** Without `walker_phasing`, every plane of an entry starts at its own random phase, so the
planes of a shell bear no relation to each other. With `walker_phasing` F (the F of a Walker T/P/F pattern), only a
shell's first plane keeps a random start; plane \( p \) of the shell's \( P \) planes starts

\[
\Delta u_p = p\,\frac{F}{P}\,\frac{2\pi}{K}
\]

ahead of it, with \( K \) the number of clusters in a plane (the number of satellites, without clusters). The
shell then flies as one regular lattice: with F = 1 the pattern of each plane is shifted by 1/P of the gap between
clusters from its neighbour's, and comes round to exactly one gap after all P planes. Shells at different altitudes
keep unrelated starts, since they slip past each other anyway. Both shipped Starmind entries set F = 1.

The derived values the rest of the program needs are filled in from the table: the total satellite count, and an
`alt_km` equal to the satellite-weighted mean altitude (where the 3D model view places the satellite). An entry
whose groups hold no satellites is skipped, with a line in `satlight_log.txt`.

!!! tip "Keep one filed table in one entry"
    Each entry is one Show and one Highlight switch, and one row in the Constellations tab. The switches cover the
    first 256 entries; a filing with dozens of shells reads better as one `Shells` entry than as one entry per
    shell. The shipped roster has 34 entries.

### Named satellites (List) {#named-satellites-list}

A `List` entry flies a set of individually named satellites, each with its own orbit and, if it says so, its own
type. It has no `alt_km`, `num_planes` or `per_plane`. The members are given inline in `members`, or in a separate
file next to the executable named by `members_file` (its `"members"` array is appended to the inline ones), or
both. The shipped GEO belt is a `List` entry reading `geo_satellites.json`: 398 real geostationary satellites at
their slots, written by `tools/make_geo_belt.py` (edit the table there, not the JSON).

```json
{
  "name": "GEO belt",
  "type": "GEO comsat (medium)",
  "distribution": "List",
  "category": "GEO",
  "members_file": "geo_satellites.json",
  "class_types": { "large": "GEO comsat (large)", "weather": "GEO weather satellite" },
  "members": [
    { "name": "My relay", "operator": "Example", "lon_deg": -71.5, "class": "large", "purpose": "comsat" },
    { "name": "My LEO probe", "alt_km": 700.0, "incl_deg": 98.0, "raan_deg": 40.0, "u0_deg": 0.0 }
  ]
}
```

| Member field | Default | Meaning |
|---|---|---|
| `name` | `Satellite` | Shown in the selection panel, the info window and the member list |
| `operator`, `purpose` | none | Shown with the name; searched by the member list |
| `type` | none | A `satellite_types` name. An unknown name is logged and the entry's `type` is used |
| `class` | none | Picks the type through the entry's `class_types` map when `type` is absent |
| `lon_deg` | none | With no `alt_km`: a geostationary satellite over this longitude (degrees east) |
| `alt_km` | 0 | Otherwise: the altitude of a circular orbit |
| `incl_deg` | geostationary: 0.02 to 0.08 (hashed); else 0 | Inclination |
| `raan_deg` | geostationary: hashed; else 0 | Node |
| `u0_deg` | 0 | Non-geostationary: the argument of latitude at J2000 |

A member's type is its `type`, else `class_types[class]`, else the entry's own `type`, so one entry can fly
several models. A geostationary member sits at the radius whose mean motion, as the GPU holds it, equals the
Earth's rotation rate, phased at the first build's simulation time so that it is over its longitude and drifts by
less than 0.01° a year; keeping that initial build time makes roster round-trips bit-identical. Members that share
a slot are spread ±0.06° in longitude across the slot's box. An entry with no members is skipped, with a line in
`satlight_log.txt`.

### Formation clusters

With `cluster_size` above 1, the satellites of each plane (or each Disk ring) fly in clusters of that many
members, the clusters evenly spaced around the orbit. If the plane's count is not a multiple of `cluster_size`,
the last cluster is short.

- **`line`**: the members in a row along the track, `cluster_spacing_km` apart, centred on the cluster's
  position.
- **`ring`**: a passive formation. Every member flies the cluster centre's circular orbit plus a bounded,
  drift-free relative orbit about it (the Clohessy-Wiltshire solution; equations on
  [Orbits](../simulation/orbits.md#formation-clusters)), the members evenly spaced around it from a random start.
  A member below the centre runs ahead and one above falls behind, so the formation turns once per orbit, with
  no thrust. `cluster_radius_km` is its size ρ, and `cluster_relative_orbit` its shape:
    - `circular` (default): a circle of radius ρ tilted 60° out of the orbit plane. Every member stays ρ from
      the centre, so neighbours keep the same distance.
    - `projected_circular`: a circle when seen from directly above (the cross-track amplitude is ρ, the radial
      ρ/2).
    - `in_plane`: a 2:1 ellipse in the orbit plane, ρ along the track and ρ/2 up and down.

The clusters of a Walker or Shells plane start from a random phase (a Shells entry with `walker_phasing` phases
its planes against each other instead); those of a Disk ring start at phase 0.

**Scatter.** In a Shells entry, the four `cluster_*_jitter` fields offset each cluster (each satellite, without
clusters) by a different amount within ± the given value, so a constellation of millions does not draw perfect
lattices across the sky. `cluster_alt_jitter_km` offsets a cluster's orbital radius only while keeping the shell's
mean orbital period (`SatOrbit::periodAltM`), so station-kept clusters hold their spacing instead of drifting apart.
The offsets are deterministic: the same file gives the same layout on every launch and every platform, whatever else
is in the roster. A ring's members share their cluster's offsets, so the formation stays whole. Keep the altitude
scatter below the spacing of the shells if their clusters should not interleave.

### Categories

The Constellations tab groups its rows by `category`, in this order: `Broadband`, `Stations`,
`Orbital data centers`, `Reflectors`, `GEO`, `Science`, `Benchmarks`, `Debris`, `Other`. Any other name makes a new
group after those. Without `category`, the group is inferred from the name (for example "starlink" or "oneweb" is
Broadband, a `List` entry is GEO, an entry of at most three satellites is Stations). Each group folds and has ON and
HLT switches for all its entries; an entry of one satellite (a station) gets Select and Go to buttons, and a `List`
entry a searchable list of its members.

### Constellations and launches

Satellites in the roster are positions, kept filled by launches: each program in `launches.json` keeps flying the
entries whose `name` contains one of its `match` strings (see [the launch catalogue](index.md#the-launch-catalogue-launchesjson)
and [Launches](../simulation/launches.md)). Renaming an entry can therefore take it out of a program, and a new
entry is launched only if a program matches it. With the deployment era on, an entry a program matches is filled
over the years by its launches, and a satellite whose slot has not been filled yet is not in the sky. How fast it
fills is not set in this file: the program's `deployment` block in `launches.json` gives the build-up's `start`
and `complete` dates and, optionally, a `midpoint` (0 to 1 of that span) that centres the S-curve. A late centre
is a slow start. Starmind's block runs from 2027-08-01 to 2040-11-25 with `midpoint` 0.6. <!-- history-ok -->

### Determinism

Every random number in the roster (phases, nodes, inclinations, cluster scatter) comes from a stream of its own per
entry, seeded the same way on every platform. The same file gives the same sky on Windows, Linux and macOS, and an
entry keeps exactly the same satellites when other entries are added, removed or reordered; only satellite indices
move.

### Saved on/off state and orbit lines

The Constellations tab's ON/OFF, highlight and ORB switches are saved in `settings.json` under each shell's `name`,
and they win over `"enabled"` and `"orbit_lines"` in this file at the next start. To make a change to `"enabled"`
take effect, toggle the shell in the tab, or give the shell a new name. Which groups are unfolded, the open member
list and its search are saved too.

Each constellation's ORB pill (or `"orbit_lines": true`, or the harness command `orbits "<name>" on`) draws a ring
along each of its orbital planes in `"orbit_color"`. Under `orbit_lines` in `settings.json`, `terminator` and
`equator` add reference great circles at `reference_alt_km` (0 = ground), drawn at `width_px` (default `1.5`) and
`opacity` (`0.85`). For sun-synchronous entries, the Lines UI and `orbits next "<name>" align|extreme` inspect the
band's angle off the terminator.

### Brightness mitigation

A constellation entry with `"type_mitigated"` switches its satellites to that `satellite_types` entry when **Settings
→ Constellations → Orbital data centers → Brightness mitigation (speculative)** (`photometry.brightness_mitigation`
in `settings.json`, on by default) is enabled. The orbits do not change; only the type flown does. Both shipped
Starmind entries name mitigated variants, one per orbit family because the attitude differs:

- **Surfaces.** A black bus whose nadir face is dielectric mirror film (the `dielectric_mirror_v3` preset) and a
  dark array backsheet.
- **A pitched bus.** The bus flies pitched 12° about its Y axis, the film leaning away from the Sun's side, so the
  film is sunlit only while the Sun is more than 12° below the satellite's horizontal.
- **An array floor.** The arrays track the Sun down to a floor: an array stops turning once its cell face would
  point less than the floor above the satellite's horizontal, 20° for the sun-synchronous variant and 45° for the
  30° variant (`limit_deg` 58 and 33, measured from the pitched bus's zenith). The cells then cannot face the
  ground, and the back of the array never faces the Sun. The cost is array power: about 92% (sun-synchronous) and
  84% (30°) of plain Sun tracking, averaged over the orbit.
- **An array tilt.** The cells turn a further 15° from the Sun (a `flare_mitigation_tilt` joint with `angle_deg`
  15), limited to 40° on the sun-synchronous variant and 15° on the 30° variant. It costs 3.4% of the power while
  the array tracks.

The pitch and the tilt are live settings with separate values for the two entries; the model files carry the
defaults. [Attitude](../simulation/attitude.md#the-mitigated-starminds-attitude) explains each measure and gives the
predicted magnitudes: a median V of 6.9 to 7.5 against 3.3 to 4.6 as filed. The models are generated; see
[Satellite models](satellite-models.md#generated-models).

## Worked examples

### A new shell of an existing type

```json
{
  "name": "My polar shell",
  "type": "OneWeb Gen1",
  "alt_km": 1100.0,
  "incl_deg": 87.0,
  "num_planes": 36,
  "per_plane": 40,
  "distribution": "Walker"
}
```

Add it to `constellations`, restart, and it appears at the end of the Constellations tab with 1440 satellites.
The type name must match a `name` in `satellite_types` (check the shipped file for the exact spelling).

### A dawn-dusk mirror disk

A terminator-aligned `Disk` placing 5000 mirrors in three rings 10 km apart around 500 km, on the dusk node (`ltan_h` 18):

```json
{
  "name": "Dawn-dusk mirror disk",
  "type": "Reflect Orbital mirror",
  "alt_km": 500.0,
  "num_planes": 10,
  "per_plane": 500,
  "distribution": "Disk",
  "alt_jitter_km": 0.05,
  "align_terminator": true,
  "ltan_h": 18,
  "num_rings": 3,
  "ring_spacing_km": 10.0
}
```

The shipped Reflect Orbital constellation instead uses four `Shells` entries of sun-synchronous X-rings. The first has
five shells evenly spaced from 600 to 625 km, two planes per shell (18:00 dusk and 06:00 dawn nodes), 500 mirrors per
plane, `raan_spread_deg` `18.0` and `cluster_alt_jitter_km` `0.05` (5000 mirrors). The other three are bands of 15 000
mirrors each; see [Orbits](../simulation/orbits.md#the-reflect-orbital-roster).

### Single rings at chosen heights

Rings of one plane each at the dawn node, as the shipped Starcloud entry flies them. Each ring is its own group:

```json
{
  "name": "Dawn rings",
  "type": "Starcloud-3",
  "distribution": "Shells",
  "ltan_h": 6,
  "cluster_phase_jitter": 0.02,
  "groups": [
    { "alt_min_km": 620.0, "sun_synchronous": true, "shells": 1, "planes_per_shell": 1, "per_plane": 17600 },
    { "alt_min_km": 660.0, "sun_synchronous": true, "shells": 1, "planes_per_shell": 1, "per_plane": 17600 }
  ]
}
```

`cluster_phase_jitter` works without clusters too: here each satellite stands up to 2% of the 2.5 km gap off its place.

### A filed shell table in formation

A sun-synchronous X-ring and a set of Walker shells, flown in ring formations of ten satellites 1.5 km in radius
(3 km across, neighbours 927 m apart), phased as a lattice with a little scatter. The two groups are the first
group of each of the two shipped Starmind entries, combined here into one entry with the shipped formation values:

```json
{
  "name": "My orbital data centres",
  "type": "SpaceX Starmind AI1",
  "distribution": "Shells",
  "cluster_size": 10,
  "cluster_shape": "ring",
  "cluster_radius_km": 1.5,
  "cluster_relative_orbit": "circular",
  "walker_phasing": 1,
  "cluster_alt_jitter_km": 0.05,
  "cluster_phase_jitter": 0.01,
  "cluster_raan_jitter_deg": 0.03,
  "cluster_incl_jitter_deg": 0.006,
  "raan_spread_deg": 10.0,
  "groups": [
    { "alt_min_km": 565.0, "alt_max_km": 585.0, "sun_synchronous": true,
      "shells": 10, "planes_per_shell": 2, "per_plane": 4180 },
    { "alt_min_km": 550.0, "alt_max_km": 568.0, "incl_min_deg": 26.0, "incl_max_deg": 32.0,
      "shells": 10, "planes_per_shell": 30, "per_plane": 280 }
  ]
}
```

The first group is ten sun-synchronous shells 2.2 km apart, each with an 18:00 and a 06:00 plane of 4180
satellites (418 rings), the planes' nodes spread over ±10°. The second is ten Walker shells of 30 planes, the
inclination rising from 26° in the lowest shell to 32° in the highest; `raan_spread_deg` does not touch them.
Together: 83 600 + 84 000 = 167 600 satellites. `per_plane` counts satellites, not clusters (a plane of `n`
satellites flies `ceil(n / cluster_size)` clusters); keep `per_plane` a multiple of `cluster_size` so that no cluster
is short. The scatter is small on purpose: 0.05 km of altitude, a hundredth of the gap between rings along the
orbit, 0.03° of node and 0.006° of inclination break up exact repetition without disturbing the lattice that
`walker_phasing` sets up.

### A debris cloud

```json
{
  "name": "Fragments",
  "type": "Debris fragment",
  "alt_km": 800.0,
  "incl_deg": 100.0,
  "num_planes": 1,
  "per_plane": 5000,
  "distribution": "RandomShell",
  "alt_jitter_km": 150.0
}
```

### The same satellite, legacy and explicit

`data/custom/constellations_attitude_example.json` defines a Starlink with the legacy `KnifeEdge` / `NadirPointing`
surfaces, and its exact twin written with explicit attitude groups:

```json
"attitude_groups": [
  { "name": "panel",
    "primary":   { "axis": [0, 0, 1], "target": "nadir" },
    "secondary": { "axis": [1, 0, 0], "target": "velocity" },
    "joint": { "mode": "edge_on", "axis": [1, 0, 0], "vector": [0, 0, 1], "target": "sun", "limit_deg": 10 } },
  { "name": "bus",
    "primary":   { "axis": [0, 0, 1], "target": "nadir" },
    "secondary": { "axis": [1, 0, 0], "target": "velocity" } }
],
"primary":   { "group": "panel", "normal": [0, 0, 1], "spec_exp": 18.0, "weight": 1.0 },
"secondary": { "group": "bus",   "normal": [0, 0, 1], "spec_exp": 5.0,  "weight": 0.2 }
```

The same file adds a type whose wing tracks the Sun on a gimbal, which no legacy mode can express. For a real
model type with parts and materials, start from a shipped model; see [Satellite models](satellite-models.md).

## Roster sets and extra rosters

### Alternate roster sets

A **roster set** is a roster file in `data/constellation_sets/<id>.json` using the same schema as `constellations.json`
plus a few keys of its own:

| Key | Meaning |
|---|---|
| `label` | The name shown in the UI (default: the file's name) |
| `note` | A description |
| `order` | The place in the list |
| `base` | `"main"`: the set flies on top of the main roster. Without it the set stands alone |
| `replaces` | With `base`: names of main-roster entries the set leaves out |

A variant of the real sky therefore lists only what differs. The shipped `reflect_5k.json` names the three later
Reflect Orbital bands in `replaces` and has an empty `constellations` list. An entry whose name already exists in the main
roster is skipped, so give a replacement a name of its own.

 Switch sets in
**Settings → Constellations → Roster** or with the harness command `roster set <id>|main`. Only the active set is
flown; inactive sets cost nothing per frame.

Four sets ship:

| Id | Label | Contents |
|---|---|---|
| `demo` | Demonstrators | 5040 satellites across seven single-effect demonstrator models and two sun-synchronous bands (see [Demonstrators](../simulation/demonstrators.md)) |
| `mirror_disk` | Mirror disk 2M | 2 000 000 flat mirrors on a dawn-dusk sun-synchronous disk, 500 to 2000 km |
| `bench_10m` | Benchmark 10M | 10 000 000 geometry-model satellites in four Walker shells (scale benchmark) |
| `reflect_5k` | 5k mirrors | The main roster with the first 5000 Reflect Orbital mirrors only |

Switching back to `main` restores the shipped roster bit-identically so [The Sun's Fury](../simulation/kessler.md)
keeps its shipped precompute; in any other set the Kessler world is computed live and never cached.

### An extra roster for a scripted run

The environment variable `SATLIGHTSIM_EXTRA_CONSTELLATIONS=<file>` names a second JSON file whose
`satellite_types` and `constellations` lists are **appended** to those of `constellations.json` at load, in the
same format. Appending keeps every shipped entry's index, so nothing that depends on the load order (cluster
jitter, the debris history, the launch schedule) moves. It exists for scripted runs, such as a technical video
that replays one real satellite's pass beside the shipped sky, without editing the shipped file. A file that
cannot be parsed is ignored; `satlight_log.txt` records how many entries were appended.

## The shipped roster

`data/constellations.json` carries 31 types (including two brightness-mitigated Starmind variants), all geometry
models, flown by 34 entries: about 1.52 million satellites, every entry enabled. The largest are SpaceX's Starmind
orbital data centres: two `Shells` entries scaled from SpaceX's filing with the FCC to the 1 000 000 cap, 996 780
satellites in rings of ten on a 1.5 km relative orbit (the sun-synchronous X-ring 500 280, the 30° shells
496 500); see
[Orbits](../simulation/orbits.md#the-starmind-roster) for how the table was derived. The roster also holds the
broadband constellations (Starlink, OneWeb, Amazon Leo, Guowang, Qianfan), nine stations and a depot group,
Starcloud's orbital data centres (88 000 in five dawn-dusk rings), Reflect Orbital (50 000 mirrors in three
sun-synchronous bands), a 300 000-object debris field, Hubble, the two 2020
Starlink benchmark shells and the 398-satellite GEO belt.

## Limits

| Limit | Value | Notes |
|---|---|---|
| Satellites in all shells | 10 000 000 | Beyond this the roster is cut. GPU memory is about 100 bytes per satellite actually loaded |
| Entries in the Constellations tab | 256 | Every entry loads and renders; only the first 256 have a row and their own Show and Highlight switches |
| Reflect beams | 8192 above the horizon | Beams of mirror types at ground sites; 2048 in the browser |
| Attitude groups | 4 per type | Parents before children in model files |
| Lobes per model type | 48, or 256 for types flown by at most 10 000 satellites | |

## Troubleshooting

| Symptom | Likely cause |
|---|---|
| The roster looks like the built-in nine shells | `constellations.json` is not valid JSON; the parse error is on standard error |
| A shell never appears | Its `type` does not match a type `name` exactly, or it is switched off in the Constellations tab (the saved state wins over `enabled`) |
| A change to `enabled` has no effect | The saved setting for that shell name wins; toggle it in the tab |
| A model type is faint, featureless or has no 3D view | Its model failed to load and it fell back to legacy fields; read `satlight_log.txt` |
| Editing `cross_section_m2` or `primary` changes nothing | Correct for a model type: those fields are ignored. Edit the model file |
| A tumbling type does not tumble | It is in a Walker, Disk or Shells entry; use RandomShell |
| A `Shells` entry is missing, with a log line | Its groups hold no satellites (`per_plane` 0 or missing) |
| A shell has no row in the Constellations tab | The entry is 257th or later in the file; merge shells into a `Shells` entry |
| A `List` member shows a different model than intended | Its `type` or `class` did not resolve (logged); the entry's `type` was used |
| A new shell is never refreshed by launches | No program in `launches.json` matches its name |
| Clusters in neighbouring shells pass through each other | Sun-synchronous shells share their planes; set `raan_spread_deg` |
| A mirror never casts beams | The model has no face along its site-aimed axis, or `reflector_targets.json` has no reachable site |
| An edit has no effect at all | The copy trap: see [Modding](index.md#how-changes-are-picked-up) |

## Where in the code

- `src/simulations/SatelliteSim.cpp`: `loadDefinitions()` (this file), `parseSurfaceSpec()`,
  `legacyAttitudeGroup()` and `resolveAttitude()` (legacy conversion), `buildOrbits()` (the distributions, the
  formation clusters and the List members), `computeSSOInclination()`, `constCategoryOf()`,
  `writeResolvedSatTypes()`, `loadHardcoded()` (the built-in roster), `rebuildRoster()`.
- `src/simulations/SatelliteSimOrbitLines.cpp`: orbit ring and reference circle rendering.
- `src/simulations/SatelliteSimUI.cpp`: `buildSettingsConstellationsTab()`.
- `tools/make_geo_belt.py`: writes `data/geo_satellites.json`.
- `src/simulations/SatModel.cpp`: `parseAttitudeGroupJson()`, `validateAttitudeGroups()`.
- `data/constellations.schema.json`: the schema.
