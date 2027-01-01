# Storms and the weather catalog

Thunderstorms in SAT LIGHT SIM are **objects**, not regions of the cloud map. A storm catalog spawns them over
the whole globe from a lightning climatology, gives each one its whole life at birth, and answers "which storms,
towers, anvils and tornadoes exist at this instant" as a pure function of sim time. This page covers that model:
how storms are spawned, the five kinds, their towers and lifecycles, the anvil shields, squall lines and
mesoscale convective systems, tornadoes and waterspouts, and the surface wind field that storms drive.

It does not cover how storms are drawn (the towers, anvils and stamped cloud in the volumetric clouds are on
[Storms in the clouds](../rendering/clouds/storms.md)), tropical cyclones (their own page,
[Tropical cyclones](tropical-cyclones.md)) or wildfires ([Wildfires](wildfires.md)). Lightning flashes come from the towers; they are on
[Weather, rain, lightning, fog](../rendering/clouds/weather.md#lightning). How a player finds and watches
storms is on [The Weather window](../using/weather.md).

## A pure function of sim time

Nothing about a storm is integrated frame to frame. The catalog (`wx::Catalog`) divides time into **spawn bins**
of 30 min (`kBinS`) and the globe into equal-area **cells**; every (cell, bin) pair hashes its own storms. A storm
draws its whole life from a seeded generator the moment it is spawned: its kind, motion, towers, their offsets,
start times, lifetimes, peak strengths and growth times, and its anvil's linger. Asking for time *t* means
"collect every storm born in the last 8 h (`kMaxLifeS`) whose life covers *t*, and evaluate each at *t*".

So time warp, reverse playback, bookmarks and issue-report snapshots all see the same storms, and two runs of the
app agree storm for storm. The same idea drives the [Kessler](kessler.md) small re-entries and the aurora's
substorms.

!!! warning "Invariant"
    A storm's state at *t* must depend only on *t*, its seed and the catalog's inputs (the settings, the
    climatology, the cloud map's coverage and drift). Any state carried from the previous frame breaks reverse
    playback and makes a bookmark show different weather from the moment it was taken.

### The cloud map's frame

Storms live in the cloud **map frame**: the drifted sphere the weather cube is baked in, where a map direction
\( \mathbf{d} = R_z(\phi)\,\mathbf{e} \) for an Earth-fixed direction \( \mathbf{e} \) and the drift phase
\( \phi \) (see [Drift: the map moves with the wind](../rendering/clouds/field.md#drift-the-map-moves-with-the-wind)).
A storm therefore rides with the moisture it was born in. `wx::Env::mapToEarth` turns a map point back into an
Earth-fixed one for the things that are Earth-fixed: the climatology, the land mask, the local solar time and
the terrain.

The drift phase is session state (a bookmark stores it), and the catalog keys every cached bin on it
(`stormEnvHash()`): changing the drift, the coverage remap or a storm setting drops the cached bins. The storms
of a moment are the same for the same drift; a different drift moves them all.

Tropical cyclones are the exception: their tracks are Earth-fixed (a hurricane moves west in the trades while the
map drifts east), and they are converted to the map frame each frame.

## Spawning

### The climatology

Where and when storms are born follows a thunderstorm climatology (`wx::StormClimatology`): lightning flash
density in flashes per km² per year, as a function of latitude, longitude, day of year and local solar hour. A
baked table from the NASA LIS/OTD gridded lightning climatology is read from
`assets/textures/storm_climatology.bin` when present (written by `tools/make_storm_climatology.py`); without it an
analytic model answers: an ITCZ that follows the Sun with a lag, the land/sea contrast, the afternoon maximum over
land, the nocturnal maxima of the Great Plains, La Plata and the Sahel, and the maritime early-morning maximum.
The shipped build uses the analytic model (the log says which).

### Cells and the spawn rate

Spawn cells are bands 2° tall cut into \( \mathrm{round}(180 \cos\varphi) \) cells each, about 220 km across
and of equal area. In each cell and bin the number of candidates is a Poisson draw with mean

\[
\lambda = K \cdot f \cdot \rho_{\text{flash}}(\text{place}, \text{season}, \text{hour}) \cdot
\bigl(1 + (s - 1)(1 - \text{land})\bigr) \cdot A_{\text{cell}} \cdot \Delta t_{\text{bin}}
\]

- \( f \) is "Storm frequency (x)".
- \( s \) = 5 (`seaFactor`): a maritime storm makes about an order of magnitude fewer flashes than a continental
  one of the same size, so the flash density alone under-counts ocean storms.
- \( K \) is a calibration constant, computed when the settings change (`calibrate()`): an integral over the globe
  and twelve mid-month days of flash density × area × the local mean storm life, scaled so that about
  **3000 storms** (`targetActive`) would be alive worldwide if the cloud map were cloudy everywhere.

Each candidate takes a random point and moment inside its cell and bin, then is kept with probability
\( \mathrm{smoothstep}(0.15, 0.6, m) \), where \( m \) is the cloud map's coverage averaged over about 100 km
round it (the CPU's 1024 × 512 copy of the map, 3 × 3 texels, remapped like the shaders' coverage). No storm is born
in clear air; full rate from a cover of 0.6. A storm keeps its id (a hash of the cell, the bin and its index in
the cell) for life.

### Kinds

The kind is drawn at birth from the birth's latitude, land share and day of year (`kindMix()`):

| Kind | Share | Towers | Life |
|---|---|---|---|
| **Air-mass** | the rest (about 64%) | one tower | 40-90 min; about half never reach the anvil |
| **Multicell** | 35% (+5% over tropical seas) | 2-4 towers, a new one every 12-30 min | each tower 40-70 min |
| **Supercell** | 1% + up to 14% in warm-season mid-latitudes over land | one dominant tower + 0-2 flanking | the dominant tower 2-4 h |
| **Squall line** | own spawn pass (below) | 3-16 regenerating towers in a line | 6-11 h |
| **MCS** | own spawn pass (below) | an arc of regenerating towers | 8-15 h |

The supercell share peaks between 20° and 56° latitude over land in the hemisphere's late spring and summer (the
cosine of the season peaks near day 165 north, half a year later south).

### Motion and shear

Every storm has a **shear** direction (the way its anvil blows) and a motion. Poleward of about 20° the shear is
toward the east (the westerlies), equatorward of about 12° toward the west (the easterlies), turning through the
poleward direction between; each storm adds ±40°. A single-cell storm moves at 1-6 m/s within ±60° of its shear.
`Storm::centreAt(t)` moves the birth point along a great circle at that velocity.

## Towers

A storm is a set of convective **towers** (`TowerSpec`), each with an offset from the storm centre, a start time,
a lifetime, a peak strength (0 to 1), a growth time and a decay time. Its strength at time \( \tau \) after its
start is

\[
S(\tau) = S_{\text{peak}} \cdot \mathrm{smoothstep}(0, t_{\text{grow}}, \tau) \cdot
\mathrm{smoothstep}(0, t_{\text{decay}}, t_{\text{life}} - \tau)
\]

and 0 outside its life (`towerStrength()`). Strength is what the clouds draw: a weaker tower is **shorter**, not
thinner, and a dominant tower past about 0.42 reaches the anvil and flares its head. Each tower also has a role
(1 = dominant, the only one that can reach the anvil; 0.7 and 0.5 = flanking), a size (which scales its radius
between 0.7 and 1.3 × "Cb tower radius (km)"), an overshoot hash and a seed.

The tower's drawn top climbs to the anvil over **"Tower growth time"** (`clouds_v2.storm_tower_rise_min`, default
120 min; 0 = off) on a cubic ease-out, \( 1 - (1 - \text{age}/T)^3 \), capping the column, its flat top and
(squared) the storm cumulus and cloud field around it. About a third of anvil-reaching towers (overshoot hash > 0.6)
raise their head's top over the core into an **overshooting top**—a broad, low swell of the tower's own head
about 0.55 tower radii across, rising by up to **"Cb overshoot"** (`clouds_v2.cb_overshoot_km`, default 0 km) + 600 m
above the anvil lid and pulsing continuously on a 10-20 sim-minute cycle. Over every tower's top the cloud margin
falls steeply (10 m per metre of height) so nothing stands above it. Storm towers and anvils use the cumulus layer's
cloud material (density, billow erosion, scattering multipliers and thermal bubbles, with fine bubbles disabled on
storms).

- **Multicell**: new towers form on the flank opposite the shear, 0.8-1.4 tower radii from the last.
- **Supercell**: the dominant tower grows over 22-28 min to a peak of 0.85-1 and lives 2-4 h; its flanking towers
  (peak 0.5-0.8) start from 15 min on and step down beside it.
- **Line systems**: each tower slot **regenerates**: a new tower every 45-75 min (`TowerSpec::period`), each cycle
  with its own seed, peak and a small shift along the line, while the system's envelope allows
  (`towerCycleAt()`).

`Catalog::towersAt(t)` lists every tower alive at *t* with its map-frame axis, its strength, its shear and its
age; that list is what the GPU's storm buffer is filled from each frame.

## Anvil shields

Every storm with an anvil-reaching tower carries an anvil **shield** (`wx::Shield`): a capsule on the sphere, a
spine from point *a* to point *b* with radius \( r_A \) at *a* growing to \( r_B \) at *b*, a strength, a
thickness and an age. The volumetric clouds draw the anvil from the shields, not from the weather map's
cumulonimbus typing, so an anvil only ever stands over a storm.

For the single-cell kinds the shield is fed by the dominant towers while they are above 0.42 (`anvOn` to
`anvOff`, precomputed at birth; gated by `clouds_v2.storm_single_anvils`: 0 = none, 1 = supercells, 2 = all):

- It spreads over **"Anvil formation time"** (`clouds_v2.storm_anvil_form_min`, default 240 min) after a dominant
  tower first reaches the anvil, centred on that tower's head blown downwind. Both the shield's strength and the
  tower's flared head follow the ramp \( g(0.6 + 0.4g) \), so visible presence
  (`smoothstep(0.05, 0.6, strength)`) rises from 10% to 90% over 0.385 of the formation time.
- Its length grows with the storm's upper wind (6-18 m/s, drawn at birth) to at most 45 km (air-mass),
  90 km (multicell) or 160 km (supercell).
- \( r_A \) is the flared head's radius (1.15 × the tower radius × flare) times 0.55 rising to 1 as the anvil matures; \( r_B = 1.15\,r_A + 0.25\,L \).
- After the last tower falls below the anvil the shield **lingers** for 1-2× **"Anvil decay time"**
  (`clouds_v2.storm_anvil_decay_min`, default 240 min for an air-mass storm; multicells × 45/35, supercells × 60/35;
  all × "Storm lifetime"). It drifts downwind at 0.8 × the upper wind, thins (thickness down to 0.4 of full) and
  widens, and its age (`age01`, 0 to 1) tells the shader to fray it: orphan anvils turning into cirrus.

The linger is drawn after everything the towers took from the storm's generator, so it does not change the
towers. `Storm::life` includes it; the spawn rate is calibrated on the towers' life alone, so the number of
storms does not depend on it.

## Squall lines and MCSs

Organised systems come from their own spawn pass (`buildLineBin()`): 3-h bins (`kLineBinS`) looking back 22 h
(`kLineMaxLifeS`), on coarser 6° cells. The rate is the flash climatology's monthly mean × an
**organised-convection factor** (`lineSystemFactor()`: warm-season mid-latitude continents such as the Plains and
La Plata, the Sahel and the Indian monsoon band, and the tropical oceans' squall lines) × an evening peak over
land (\( 1 + 0.8\,\text{land}\cos(2\pi(h - 19)/24) \)), calibrated so that about 160 (`targetLineActive`) would
be alive worldwide at full moisture, × "Storm complexes (x)". The moisture gate is a little stricter than for
single storms. An MCS is chosen with probability 0.25 + 0.4 × land (they are continental); the rest are squall
lines.

| | Squall line | MCS |
|---|---|---|
| Length | 180-520 km | 100-220 km, an arc |
| Speed | 9-17 m/s | 6-13 m/s |
| Bow (forward bulge at the middle) | 0-35% of the half length | 25-55% |
| Trailing stratiform region | 45-100 km behind | 110-200 km |
| Convective life | 6-11 h | 8-15 h |
| Shield linger | 1.5-3 h | 1.5-3 h |

A line moves with the westerlies poleward of 20° and with the easterlies equatorward of 12° (±35°); its towers
stand across the motion, spaced 1.8-2.5 tower radii, with the bow pushing the middle ones forward and an MCS's
cells straggling behind its arc. The system ramps up over 1.2-2 h: the middle forms first and the ends die
first.

Its shield is one capsule along the line, behind it: the spine sits 45% of the trail behind the towers, radius
0.55 × the trail + one tower radius, with a **rain** share (the trailing stratiform rain), the share of its
spine that is the convective line (`lineK`) and the line's bow (`bowM`). The weather bake uses these to stamp the
trailing rain, the shelf-cloud band ahead of the line and the clear air ahead of that; see
[Storms in the clouds](../rendering/clouds/storms.md).

## What a storm brings into the weather cube

A storm also brings its own cloud field: the weather bake (`cloud_v2_weather.comp`) stamps a broken cumulus field
thickening toward each tower inside the storm's envelope, a raining stratiform deck under the anvil's forward
flank, an optional clear moat at the envelope's edge and, for line systems, the trailing stratiform region and shelf
band. Inside a storm's envelope only the storm's own rain falls (the map's rain is suppressed), with a rain-free base
on the rear flank.

- **Storm moats.** A clear moat around a storm is drawn twice: the weather bake lowers low-cloud coverage over it, and
  the cloud march's mid layer (altocumulus) gives way over it. It extends from the edge of the storm's own cumulus
  (\( 1.15\,R_c \) + "Storm cumulus reach") out by **"Storm moat width (km)"** (`storm_moat_width_km`, 12 km),
  feathered over **"Storm moat feathering"** (`storm_moat_feather`, 0.6) of the width, around the fraction
  **"Storm moat frequency"** (`storm_moat_frequency`, 0.5) of storms (seeded from the dominant tower), scaled by
  **"Storm clear moat"** (`storm_moat`, 0). With the moat at 0, the mid layer gives way only over the towers
  themselves (\( 1.15\,R_c \)), so storms stand inside the surrounding deck.
- **Interior cumulus.** The cumulus inside a storm object (within its towers' radius plus half "Storm cumulus reach")
  is shaped by **"Storm tower height"** (`storm_tower_height`, 0.28: tower height as a share of the cumulonimbus top),
  **"Storm fullness"** (`storm_fullness`, 0.28: raising the floor and filling canyons between towers), **"Storm overhang"**
  (`storm_overhang`, 0.43: flared heads over narrower stems), **"Storm puffiness"** (`storm_puffiness`, 0.41: lobe size),
  and **"Storm billow lobes"** (`storm_billow_lobes`, 1.8). "Storm cumulus top" (`cb_cumulus_top_km`, 12 km) shapes only
  the outer half of a storm object's reach band.

The detail, and why the bake reads a separate envelope index, is rendering; it is on
[Storms in the clouds](../rendering/clouds/storms.md).

## Tornadoes and waterspouts

A storm's tornado is fixed by its id like everything else about it (`tornadoOf()`):

- **Supercells**: 35% put one down, for 5-25 min, in their mature phase: somewhere between 20 min after the
  dominant tower reaches the anvil and 10 min before it falls back.
- **Waterspouts**: 12% of air-mass and multicell storms whose first tower peaks at 0.6 or more, for 4-14 min
  between the tower's growth and three quarters of its life, and only where the funnel stands over the sea.
- **Terrain gate**: a supercell's tornado needs low, open ground. At its touchdown time the storm's centre and four
  points about 20 km round it (±0.18°) must all be below 1000 m with under 400 m between the highest and lowest.
  The test is made once per storm at its own touchdown time, not per frame. Waterspouts have no gate.
- **Place**: one place that the funnel, its wall cloud and debris, the storm's rotation and the rain-free patch share
  (`stormMeso()`), under a trunk of the storm *as it is drawn*, which depends on the
  [storm type](../rendering/clouds/storms.md#storm-types). With recorded storms it follows one trunk of the multicell
  recording (a table of the trunk's path by minute), and the tornado falls within minutes 16 to 80 of that recording. With
  towers the storm map moves a tower there. A waterspout stands at the upwind edge of its cell's trunk.
- **Place in Simple storms**: on the rear flank of the dominant tower along \( -0.65\,\hat{s} + 0.7\,\hat{p} \) (with \( \hat{s} \) the
  shear, \( \hat{p} \) across it and \( R_c \) the tower's radius at maturity). A supercell has two candidate places:
  an **outer** site at \( 1.1\,R_c \) (the rain-free base past the rain core, when the map's low deck reaches there)
  and an **inner** site at \( 0.8\,R_c \) (under the tower's own base, just inside its edge, where the rain core has
  faded). A waterspout sits at \( 0.3\,R_c \).
- **Width**: a tornado's radius is 60-220 m (most near the small end), a waterspout's 25-65 m.

Tornadoes are drawn for storms whose dominant tower stands within about 200 km of the eye, and only under a real
storm base. Up to four nearby funnel columns a frame are probed by `cloud_v2_lightning.comp` (threads 2-5) for cloud
within 3.5 km of the ground with an optical depth of at least 3 above it. For a supercell of the Simple type, the probe checks both the
outer and inner sites: the funnel is drawn at the outer site while a storm base stands over it, otherwise at the inner
site, and holds its placement while that base holds. Presence (`TornadoNow::present`) eases in and out over ~0.25 s
and scales the funnel, wall cloud, debris cloud and roar; when the volumetric clouds (and thus the lightning pass) are
off, no tornado is drawn.

The funnel runs into the probed base and is lit as the cloud march lights it. In `cloud_march.comp`, non-smoke plumes
(the funnel, debris and wall cloud) composite against the cloud's luminance-weighted centroid depth (12-bit log depth
codes) and pull the sky pass's air split to a two-layer split at the plumes' near distance (soft minimum of closest
approaches, 3 km scale), so haze behind an opaque funnel does not bleed through it. The Weather window's radar marks
each tornado on the ground with a red down-pointing triangle (white outline) at the drawn site (waterspouts only over
water). The geometry, spin and lighting are on [Storms in the clouds](../rendering/clouds/storms.md), and the roar is
the ambience layer `tornado_roar` on [Ambience](../sound/ambience.md).

## Lightning

While [Weather, rain, lightning, fog](../rendering/clouds/weather.md#lightning) covers the channel geometry, glow,
and thunder synthesis, the storm-scale rules for heavy-rain flashes, through-rain visibility and ground lighting live
alongside the weather simulation:

- **Heavy-rain zones.** Outside storm envelopes, `cv2RainZoneProbe` in `cloud_v2_lightning.comp` spawns flashes in
  pre-marked heavy-rain bins whose raining column passes the deep-cloud gate (`clouds_v2.lightning_rain_rate`, default
  6.0 flashes/min per 20 × 20 km). Any bin whose air 500 m above ground is below 2.5 °C (snow or mixed precipitation on
  the radar) is skipped so strikes occur only in rain.
- **Through rain and cloud.** A channel piece is drawn at what the cloud composite in front of it lets through,
  rain shafts included: rain and cloud hide it by the composite's transmittance at the piece's distance alone, and
  terrain, sea and meshes in front hide it outright. Heavy rain (about 4.8 /km) is opaque within about
  150 m, so a ground stroke's trunk seen through a storm's rain core is hidden; the rain and cloud in front widen the
  channel's glow and turn it neutral (`BoltColour` `wet`). A stroke is drawn only while its flash is lit, with the
  flash list's own age and intensity, at every time scale: at 60× and above most strokes fall between frames.
- **Ground and sea illumination.** While a flash is up, `lightning.frag`'s flash pass lights the ground and sea (albedo
  0.15, local up, without terrain shadowing). A ground stroke's trunk acts as a line light from the cloud base to the
  strike point (0.1 Suns·m² per metre: ~7 lux at 1 km, ~full Moon at 5 km), and an in-cloud flash acts as a point light
  on the base beneath it (20 Suns·m²). The light follows the stroke flicker, dims through intervening cloud, air and rain
  (0.35 /km × storm strength), lifts at night like moonlight, and scales with "Lightning glow".

## The surface wind at the eye

The rain, the snow, the sea's surf and several ambience layers follow one **surface wind** at the observer
(`surfaceWindAt()` in `SatelliteSimRain.cpp`), a pure function of place and sim time:

- **A mean wind** from a slow value noise over place (about 500 km) and hours, at the eye's height: median about
  1.4 m/s, up to about 6 m/s, any direction. × "Surface wind (x)".
- **Storm outflow**: away from each tower within about 60 km, strongest a few km out, by its strength (a flanking
  tower half). "Storm outflow (m/s)" is the speed at full strength. The rain map's shower outflow (away from its
  rain-weighted centre) adds 0.25 of that × the rain rate, 0.3 of it for snow.
- **Gust fronts**: events hashed per 15-s bin of sim time and 2° cell. Each is a 1-2 s rise to 50-100% more wind
  (plus up to about 5 m/s near storms and in heavy rain, at most +10 m/s), turned 15-40°, decaying over 5-20 s.
  A bin's chance is about 0.1 in calm air and up to about 0.45 in a downpour beside a storm; it fades in with the
  conditions (a smoothstep on its hash), so a change of conditions never pops a gust in mid-decay. × "Gust fronts".
- **Turbulence**: small continuous wobble, × "Wind turbulence".
- **Tropical cyclones**: a Holland-like profile (see [Tropical cyclones](tropical-cyclones.md#wind-field)).

The result is eased over about 0.25 s. Its gust envelope drives the ambience's `gust` driver and its speed the
`surface_wind` driver. How the precipitation moves in it is on
[Weather, rain, lightning, fog](../rendering/clouds/weather.md#motion).

### The free-atmosphere wind field

Wildfire smoke uses a second, coherent wind field, `wx::windAt(dir, height, t)` (m/s east and north), shared by
every fire so neighbouring plumes agree:

- A **zonal climatology**: trades of 6.5 m/s toward the west (and 2.5 m/s toward the equator) centred on 13°
  latitude, weakening with height; westerlies of 8.5 m/s centred on 46°, strengthening with height
  (× (1 + h / 4 km)); polar easterlies of 3 m/s centred on 75°.
- **Eddies**: the curl of three sets of six travelling waves on the sphere (divergence free): synoptic (2500-4500 km,
  periods of 3-7 days), mesoscale (250-600 km, 6-18 h, changing with height over 3-6 km) and small (15-45 km,
  25-70 min, changing over 0.8-2 km of height; this set gives plumes their wiggle).
- **Friction**: near the ground the large-scale part is slower (0.55 of it at the surface, full by 1 km) and
  backed by about 24° (turned toward low pressure).
- **Thermal wind**: above the surface the wind turns with height by a slowly varying angle, up to about ±35° by
  3 km, so a plume's layers go different ways.

It is independent of the surface wind above: the two are separate fields. See [Wildfires](wildfires.md#wind).

## Performance

The storm update (`updateStorms()`) runs on the main thread each frame and costs about 1 ms: one scan of the
cached bins (each bin's storms' birth and end times are kept packed, so the scan does not touch the 1.3-KB storm
records), the tower and shield lists, and the GPU indices. Bins are built on a persistent pool of threads (three
quarters of the hardware threads, at most 12; `SATLIGHTSIM_STORM_THREADS` overrides the count for A/B
measurements): after a jump in sim time the missing spawn bins are cut into ranges of 512 cells, built in
parallel with the missing line bins and then the missing cyclone seasons, and joined in cell order, so the result
is identical to a serial build. The calibration is kept across a change of the drift (a bookmark, a jump), which
alters the bins but not the settings.

`stormsAt(t)` evicts every bin outside about [t − 9 h, t + 2 h]. A forward search for future events therefore never
runs on the main catalog (it would evict the bins the renderer needs this frame): the Weather window's search runs
on a second **scout catalog** with the same environment and settings, on a worker thread (see
[The Weather window](../using/weather.md)).

When sim time moves more than 2 h a frame for two frames in a row (one week per second and faster) the storms are
hidden: each frame would be a new, unrelated set of storms. A single jump still computes them.

At the end of the frame, the weather bake's storm envelope-index job is waited for at most 1 ms
(`kStormEnvJoinWaitMs`, implemented as a spin rather than a timed sleep). If it is still running, that frame's bake
reads the previous index, and the next frame joins the job, uploads it and starts no new job
(`storms.envJoinWait`, `weather.cube.env_late`).

Harness `state` → `weather.gpu_hash` / `env_hash` is a checksum of everything the storm buffer gives the GPU, for
checking that a change leaves it unchanged.

## Settings

All under `clouds_v2` in settings.json; Settings → Weather → Storm objects and the Weather window's Controls tab.

| UI label | settings.json key | Default | Effect |
|---|---|---|---|
| Storm objects | `storm_objects` | true | off: no storm towers at all (the cloud map only) |
| Storm frequency (x) | `storm_frequency` | 0.2 | × the calibrated spawn rate |
| Storm lifetime (x) | `storm_life` | 5 | × every lifetime (towers, systems, anvil linger) |
| Tower growth time (min) | `storm_tower_rise_min` | 120 | cubic ease-out rise to the anvil (0 = off) |
| Anvil formation time (min) | `storm_anvil_form_min` | 240 | time for a storm's anvil shield to spread |
| Anvil decay time (min) | `storm_anvil_decay_min` | 240 | base linger after the last tower drops (air-mass) |
| Single-storm anvils | `storm_single_anvils` | 2 | 0 = none, 1 = supercells only, 2 = all |
| Storm complex gap | `storm_complex_gap` | 2 | 3-h bin spacing between organised complexes |
| Storm complexes (x) | `storm_complexes` | 0.9 | × the squall lines' and MCSs' spawn rate |
| Tropical cyclones (x) | `storm_cyclones` | 1 | × each basin's cyclones a season |
| Storm cloud field | `storm_field` | 0.65 | each storm's own cloud stamped into the weather cube |
| Storm clear moat | `storm_moat` | 0 | the clear moat round a storm |
| Storm moat width (km) | `storm_moat_width_km` | 12 | moat width past the storm's cumulus |
| Storm moat feathering | `storm_moat_feather` | 0.6 | outer-edge feathering share of the moat width |
| Storm moat frequency | `storm_moat_frequency` | 0.5 | share of storms that carve a moat |
| Storm tower height | `storm_tower_height` | 0.28 | towers' height as a share of the cumulonimbus top |
| Storm fullness | `storm_fullness` | 0.28 | fills canyons and raises the floor between towers |
| Storm overhang | `storm_overhang` | 0.43 | flared heads overhanging narrower stems |
| Storm puffiness | `storm_puffiness` | 0.41 | lobe scale inside the storm mass |
| Storm billow lobes | `storm_billow_lobes` | 1.8 | cumulus-scale lobe weight on deep convection |
| Cb tower radius (km) | `cb_radius_km` | 20 | a tower's base radius (km); flanking offsets scale with it |
| Storm cumulus top (km) | `cb_cumulus_top_km` | 12 | top of the outer half of a storm's cumulus reach band |
| Cb overshoot (km) | `cb_overshoot_km` | 0 | extra overshoot swell height above the anvil lid |
| Lightning rate: heavy rain | `lightning_rain_rate` | 6 | flashes/min per 20 × 20 km in deep non-snow rain zones |
| Surface wind (x) | `surface_wind_gain` | 1 | × the mean surface wind at the eye |
| Storm outflow (m/s) | `storm_outflow_mps` | 8 | a tower's outflow at full strength |
| Gust fronts | `gust_fronts` | 1 | × the gust fronts |

## Harness

`storms` (counts and the nearest towers), `storms list [kind=] [n=]`, `storms go storm=<id> | kind=squall|mcs|super
[day=1]`, `storms tornado [spout=1] [dist_km=] [alt=]` (the next daylit tornado among the storms alive over the
next 12 h, time set into it), `storms tornado draw=0|1`, `weather radar` (`radar.tornadoes_on_map`,
`radar.tornado_marks`), `lightning color` (the stroke's colours and through-rain glow), `lightning ground`, and
`state` → `weather` (counts, `cpu_ms_split`, `cube.env_late`, `tornado_list` with `present`, `placement`, `found`,
`found_outer`, `found_inner`, `tower_km`, `rc_km`, `line_systems`, `shields`). See [Automation harness](../development/harness.md).
`tools/weather_tool/` builds and prints the catalog offline.

## Where in the code

- `src/simulations/Weather.h`, `Weather.cpp`: `wx::Catalog` (spawn bins, `makeStorm()`, `makeLineSystem()`,
  `buildLineBin()`, `calibrate()`, `stormsAt()`, `towersAt()`, `shieldsAt()`, `towerCycleAt()`), the cyclone
  seasons.
- `src/simulations/StormClimatology.h`, `.cpp`: the flash climatology (table or analytic).
- `src/simulations/SatelliteSimWeather.cpp`: `updateStorms()` (the `wx::Env` the catalog reads, the storm
  buffer, `kStormEnvJoinWaitMs`), `tornadoOf()`, `weatherFillTornadoes()`, the storm indices.
- `src/simulations/SatelliteSimRain.cpp`: `surfaceWindAt()`.
- `src/simulations/SatelliteSimLightning.cpp`, `shaders/lightning.vert`, `shaders/lightning.frag`,
  `shaders/include/lightning_draw.glsl`, `shaders/cloud_v2_lightning.comp`: lightning zone probes, tornado column
  probes, the channel's visibility through the cloud composite and ground illumination.
- `shaders/cloud_march.comp`: non-smoke plume compositing and two-layer air split.
- `src/simulations/Wildfire.cpp`: `wx::windAt()`.
- `tools/weather_tool/main.cpp`: the offline catalog tool.
