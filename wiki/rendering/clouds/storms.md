# Storms in the cloud field

This page covers how the weather's **storm objects** are drawn by the volumetric clouds: the four ways a storm gets its
shape (recordings of simulated storms, a map of growing towers, a mix of both, and plain formulas), the storm buffer that
carries the storms to the GPU and its spatial indexes, the cloud
each storm stamps into the weather cube (squall lines' trailing rain, tropical cyclones' bands and central dense
overcast), tornado funnels, and where the wildfire smoke is drawn. Where storms come from, how
they live and move, and what decides a tornado is simulation, covered on
[Weather and storms](../../simulation/weather.md), [Tropical cyclones](../../simulation/tropical-cyclones.md)
and [Wildfires](../../simulation/wildfires.md). The shape profile of the formula towers is
described with the rest of the field on [The cloud field](field.md); lightning, rain and fog are on
[Weather, rain, lightning, fog](weather.md).

## Storm types

Settings → Weather → Storm objects → **Storm type** (`clouds_v2.storm_model`) chooses what a storm is drawn from:

| Storm type | `storm_model` | What is drawn |
|---|---|---|
| **Recorded** (default) | 1 | every cell plays a [recording of a simulated storm](#recorded-storms), with its own anvil |
| **Mixed** | 3 | a single storm that stands alone is a recording with its ice shield; squall lines, clusters, the cloud map's storm regions and the cells under a hurricane are congestus towers |
| **Towers** | 2 | every storm is one surface of [growing cumulus towers](#congestus-towers), without anvils |
| **Simple** | 0 | the [formula shapes](#formula-towers-and-anvil-shields): a tower and an anvil plate |

The type changes the picture and nothing else. All four take the same storms at the same places with the same strength
from the catalog, so rain, lightning and the forecast do not depend on it. And all four do the same thing in the field:
they give a **signed margin**, the distance in metres to the storm's surface, positive inside. `cv2FieldLow()` joins that
margin with the cumulus margin before the lobes, the erosion and the light, so a storm and the cumulus around it are one
surface made of one material.

A type's shaders are built the first time it is picked, which can hold the picture for up to a minute; the specialization
constant 4 compiles the other types out of the march. Without the recordings' file, Recorded draws the formula shapes and
Mixed the towers alone; without room for the towers' map (115 MB), Mixed and Towers draw the recordings. Phones and the
Lite preset draw the largest storms as simpler solids of their own ([The phone's picture](../phone.md#storms-rain-and-thunder)).

### Recorded storms

A recording is a storm computed offline by `tools/storm_sim`, which solves the equations of motion of moist air from the
first cumulus over a heated patch of ground to the dying anvil. `tools/storm_bake/bake.py` turns its output into key
frames: a margin volume of 192 × 192 × 96 voxels and a coarser volume of the motion between two keys. Each key has its
own box, so a young tower has voxels of 30 to 40 m and an old anvil of 130 to 190 m. Keys are a minute apart while the storm
grows and three minutes apart afterwards. The library holds three recordings, two ordinary cells and a multicell cluster,
and 109 MB.

- **The file** is `assets/storms/storms.slib`. It is over GitHub's limit for one file, so the repository carries it in
  parts (`data/storms/storms.slib.part*`, made by `tools/storm_bake/split.py`), and CMake joins them and checks the
  hash when it configures a fresh clone.
- **Streaming.** A worker thread reads and unpacks keys into an atlas of about 200 MB. Every key's quarter-size level is
  always resident; finer levels come as a storm's voxels grow on screen. The shape depends on sim time alone, and only
  its sharpness on what has arrived. An HQ photo waits for all of it.
- **Cells.** A storm is one cell or several of different ages, picked by its seed: which recording, mirrored or not,
  stretched, and turned to the shear. Lines and complexes are chains of cells, and when a cell's recording ends the next one
  grows upwind of it while the storm lives. Supercells play the multicell recording.
- **Shape between keys.** The surface is carried by a motion fitted to the two margins, never by the air's: a
  turret's cap climbs at half the speed of the air in it. Neighbouring cells join by a smooth union of 900 m.
- **Billows.** A recording holds what is larger than about 500 m. Below that, lobes of 1000, 500 and 250 m move the surface
  by 150 to 300 m, more on rising air and few on thin ice. Their noise rides the *air's* motion, in two copies faded
  over each other so that shear never draws it into strands.
- **The base** stands at the condensation level of the country the storm is in, one height for the whole storm. Taken
  sample by sample it would step at a coast.
- **Rain** falls from the recording's own rain core and trails behind it on the way down.

**Old ice.** An anvil that has left its updraft is a thin sheet, 0.5 to 1.5 km deep far out, while a simulation on coarse cells
leaves it a wedge several kilometres thick with smooth lobes. The library therefore marks thin ice, by the time since that
air last rose faster than 4 m/s (from 5 to 20 minutes) and by its distance from the nearest updraught (a minute per
kilometre). Where the mark stands, "Storm anvils as thin ice sheets" (`storm_ice`, 1) thins the column from below by up to
45 percent of its depth, lowers the density toward the underside and the rim, and replaces the billows by fibres along the
outflow. Some broad sunlit faces still look smooth.

**Under a hurricane** a recorded cell is its trunk and a domed cap only. Its own anvil would be wider than the recording's
box and stand around the eye as plates with straight edges.

### Congestus towers

Here every storm, from a single cell to a complex, is one surface of growing cumulus towers made by a formula. Recordings
overlap in a line, and each costs a read at every sample; this surface is read once, however many storms meet.

**The storm map** (`shaders/cloud_v2_stormmap.comp`) holds it: six nested levels around the eye, each 512 × 512 columns of
64 heights 240 m apart, with voxels of 150 m in the finest level (38 km to each side) doubling to the sixth (1229 km). One
level at a time is rebuilt into a spare slot, 8 rows of tiles a frame, and swapped in; all six are made at once after a
jump of the clock or the eye.

- **Where towers stand.** Three sizes stand on jittered lattices in space (cells of 7.6, 4.6 and 2.6 km), each point
  with one tower after another on a clock of its own (about 50, 28 and 17 min). Every clock period is a whole share of
  a day, so the towers are a function of the date alone. The storm's strength packs and raises them; it is a sum of soft
  hills over the storm's cells, so nothing jumps where two storms meet.
- **Shape of a large tower.** It is 0.62 to 1 of the storm's height, grows wider when it is thinner than height / 3.8, and is
  never taller than about 4.8 radii. Eight shoulders step down around the trunk, and 24 turrets swell and sink on clocks of
  their own; they, not the trunk, make the outline. Crowns come in softly below 13.2 km over the base, each at a height of its
  own, so tall towers do not end at one level.
- **Ending.** A tower shrinks to nothing as its storm weakens or its own clock runs out. None disappears in one frame.
- **Rain and lightning** keep the storm catalog's places. Low cloud fills the gaps between towers only where a cell rains. A
  flash looks for the nearest tower within 9 km of its cell, and there is no flash where no tower stands.
- **No anvils**, but wisps of high cloud round older storms: bundles of fibres on top of the map's own cirrus, along the
  shield the storm would have had.

"Storm turret pace", "Storm turret size" and "Storms from the cloud map" tune it. In the view it was measured on, a line of
storms from 2 km beside it at 2560 × 1369, towers take 23 ms of GPU time where recordings take 50.

### Mixed storms

Which kind a storm is, is settled when it is born and never changes: it is recorded if its cloud will not meet that of an
older recordable storm, a line or a cyclone at any time of the life they share. About two thirds to three quarters of the
single storms alive are. The follow-up cells of a cluster are towers until the running recording has ended, so no sample
ever reads more than one recording. Where a recording and towers meet they join by the same 900 m union.

## From catalog to GPU

The storm catalog (`wx::Catalog`, `src/simulations/Weather.h`) is a pure function of sim time: asked for a moment it
returns the storms alive, their towers, their anvil shields and the tropical cyclones. Each frame that sim time
moved, `SatelliteSim::updateStorms()` asks it for the frame's moment and writes the answer into one storage buffer,
the **storm buffer** (`stormBuf`), which every shader that evaluates the cloud field binds:

```mermaid
flowchart LR
  C[wx::Catalog<br/>storms, towers, cells, shields, cyclones] --> U[updateStorms:<br/>records + bin indexes]
  U --> B[(storm buffer)]
  E[buildStormEnvIndex:<br/>flowed copies + envelope index] --> B
  R[(storms.slib<br/>recordings)] --> AT[(atlas)]
  B --> SM[cloud_v2_stormmap.comp<br/>the towers' map]
  B --> M[cloud_v2_march.comp<br/>cv2Field: cells, towers, shields]
  AT --> M
  SM --> M
  B --> L[cloud_v2_lightning.comp<br/>flashes, rain map, tornado probes]
  B --> W[cloud_v2_weather.comp<br/>storm stamp]
  B --> S[beam_self_march.comp, weather_radar.comp]
```

Storms live in the cloud **map's** frame, the drifted sphere the weather cube and noise volumes are read in
(`cv2Drift`), so they ride with the clouds. The buffer is written on the CPU into a shadow copy; the ranges each
writer marks (`VulkanContext::mirrorDirty`) are copied to the device-local buffer at the start of the frame's GPU work.
With time paused nothing is rewritten.

### Layout

`shaders/include/cv2_storms.glsl` declares the buffer; `SatelliteSim.h` mirrors it with `GpuStormTower`,
`GpuStormShield`, `GpuStormCyclone`, `GpuStormCell` and the `kStorm*` / `kShield*` offsets.

| Section | Capacity | Record | Contents |
|---|---|---|---|
| tower head | 1 | `uvec4` | towers, table entries, list entries, frame |
| towers | 8192 | `CV2Tower`, 48 B | axis (map-frame unit vector) and strength; role (1 dominant, 0.7 / 0.5 flanking), size, overshoot, shear bearing; reach (m), seed, anvil width factor, head drift factor |
| tower table / list | 65 536 / 196 608 | `uvec2` / `uint` | open-addressed hash of cube-face bins, 256 a face side (~39 km) |
| shield head | 1 | `uvec4` | shields, bins a face side (0 = shields off), bins, list entries |
| shields | 4096 | `CV2Shield`, 64 B | a capsule along a great-circle chord: strength, radii at both ends, thickness, age, stratiform rain share, a line system's rear tangent and lead; a negative lead marks a cyclone's central dense overcast and holds its eye radius |
| shield table / list | 32 768 / 131 072 | | bins of 128 a face side (~78 km) |
| cyclones | 8 | `CV2Cyclone`, 80 B | centre (map frame and where the low cloud reads it, flowed), intensity, hemisphere, eye / CDO / outer-band radii, band phase, radius of maximum wind, vmax, over land, spiral arm count, the flow map's clock |
| dust head, frame, grid | 512 × 512 | `uint` | unused; kept in the layout |
| cells | 8192 | `CV2Cell`, 176 B | by tower index, for every type but Simple: axis and reach, direction and scale, base and height, the two keys' slots and boxes, trunk radius, rain core, flash-rate factor |
| envelope index | 131 072 / 393 216, + copies | | read only by the weather bake (`CV2_STORM_ENV`) |

Towers and shields are sorted strongest first before they are written. Past a section's capacity the weakest are
dropped, and a crowded bin keeps its strongest: up to 31 shields a bin, and 12 towers under Simple, 31 cells under
Recorded (the march reads each of them) or 63 under Towers and Mixed (only the map's pass reads them).

### Bin indexes

A shader that needs the towers near a point computes the point's **bin key** (`cv2StormBinKeyN()`: the cube face
of its direction and the equal-angle cell on that face, 0 never a key) and probes the open-addressed table (linear
probing, load factor at most 0.5, so probes are short) for the bin's list start and count. A point reads its own bin
and nothing else, on any face, so every tower must be listed in **every** bin its reach touches.

`listStormBins()` finds those bins: the rectangle of bins spanned by 16 points on the reach's rim (on every face the
rim crosses), then, row by row, cut in from both ends to the first bin that the shape can actually touch
(`KeepDisc` for a tower, `KeepCapsule` for a shield: a test of the bin's centre against the shape grown by the bin's
chord circumradius, plus 60 m of slack for the GPU's float key). Everything between the two ends of a row is kept, so
the list is a superset of the exact one. A tower's reach covers everything of it: the widest flared head, blown
downwind, the lean, the anvil hang's footprint and the storm cumulus around it, padded 6 percent. A shield is listed
out to 1.6 radii along its spine, the farthest its frayed outline can reach.

The table is built in host memory and copied in one sequential run: the device-side copy is write-combined, and
scattered 4-byte stores were most of the index's cost. Tower and shield listings run on the storm catalog's thread
pool, each chunk appending to its own list, the lists joined in order, so the result is identical to a serial build.

!!! warning "Invariant"
    The bin key on the CPU (`stormBinKey()`, SatelliteSimWeather.cpp) and on the GPU (`cv2StormBinKeyN()`) must use
    the same face rule and cell rounding, and the bin counts the CPU lists with must be the shaders': the tower bins are
    the constant `kCv2StormBinsPerFace` (256); the shield bins are read from `cv2ShieldHead.y`. A tower listed short of
    its reach is cut along a bin edge.

!!! warning "Invariant"
    A table entry packs `(list start << 6) | count`, so a bin can hold at most 63 entries.
    `GpuStormTower`, `GpuStormShield`, `GpuStormCyclone` and `GpuStormCell` must stay byte-for-byte the GLSL records; their sizes are
    `static_assert`ed, their field order is not.

## Formula towers and anvil shields

These shapes are all of a Simple storm. The other types use parts of them: a squall line's and a cyclone's shield is always the formula plate, and a recorded or a Towers storm feeds the same margin through the same code.

With `clouds_v2.storm_unified` enabled (default `1`), storm towers and anvil shields do not evaluate separate cloud densities or separate noise volumes. Instead, `cv2StormGeom()` (`shaders/include/clouds_v2_layers.glsl`) computes a signed geometry margin in metres for both towers and the anvil plate without noise fetches, while reporting storm strength, tower proximity, overhead dominant head distance, and the heavy rain core (`gCv2RainCore`).

`cv2FieldLow()` (`shaders/include/clouds_v2_low.glsl`) divides that margin by `storm_unified_scale_m` (4000 m per margin unit), joins it with the cumulus margin via a smooth max, and carves both cumulus and storms with a single set of billow-lobe and billow-erosion fetches (`storm_unified_ramp_m` 250 m or 1.5 footprints). Towers and anvil plates therefore share the cumulus layer's material — congestus density, multiple-scattering and ambient multipliers, and thermal bubbles — with fine bubbles turned off on storms so tall convective walls do not read as pitted sponges. Setting `storm_unified` to `0` selects the legacy separate-density path (`cv2ColumnSigma()` and full `cv2AnvilSigmaP()`).

### Towers

`cv2StormGeom()` walks the sample's tower bin (returning early above the latitude's cumulonimbus top plus overshoot so high-altitude rays skip the hash probe and two `atan`s) and keeps the strongest tower margin:

- **Sizing and growth.** Each tower's radius scales with `"Cb tower radius"`, size, strength, and role (weaker towers are shorter rather than thinner). Only dominant (anvil-reaching) towers develop a waist, a flared head under the tropopause lid, and downwind head drift (`CV2Tower.c.zw`, largest on supercells and organised systems). Where the head has flared out past its trunk, its height fraction restarts so the overhang's underside is lit from below as a cloud base; the trunk under the flare keeps the whole tower's height fraction and takes no city light ([field](field.md#cumulonimbus-towers)). A tower's drawn top climbs to the anvil on a cubic ease-out \(1 - (1 - \text{age} / T)^3\) over `"Tower growth time"` (`storm_tower_rise_min`, default `120` min; `0` disables the ramp), capping the column, flat top, storm cumulus, and surrounding field (`CV2Tower.c.w`).
- **Overshooting tops.** About one third of anvil-reaching towers (overshoot hash > 0.6) raise a broad mound about 0.55 tower radii across up to `"Cb overshoot"` (`cb_overshoot_km`, default `0`) + 600 m above the anvil lid, pulsing continuously on a 10–20 sim-minute cycle. Above every tower's top, the margin falls 10 m per metre of height so nothing projects past it, and the march shell extends `"Cb overshoot"` + 800 m over the tropics' anvil lid so domes are not clipped flat.
- **Bubbles and lobe motion.** `"Storm bubbles"` (`storm_bubbles`, default `0.5`) carves and bulges towers and turrets up to ~400 m past the storm surface (omitted on the anvil plate and overshooting domes). Storm-scale lobes rise at 1.5× the wind by sliding the storm noise anchor on the CPU along the short lattice vector of the noise tile nearest the observer's up.
- **Rain core.** `gCv2RainCore` extends up to `kCv2RainCoreUpM` (6000 m) above the cumulonimbus type's base, elongated slightly downwind under dominant towers. `cv2LowA()` terminates the rain branch at its rain floor 400 m above the field's drawn base (`gCv2BaseLow`, where the tower stands), so rain starts seamlessly at the drawn cloud bottom with no clear air gap. Below the drawn base, the storm's height fraction is carried negated so rain-only air skips cloud-body shading while the cloud body recovers it with `abs()`.

A tropical cyclone's eyewall and inner-band towers do not flare: the cyclone's central dense overcast (CDO) serves as their anvil, preventing eyewall towers from reaching across the eye and filling every bin there.

### Anvil shields

Under Simple, single cells spread an anvil shield according to `"Single-storm anvils"` (`storm_single_anvils`, default `2`: `0` none, `1` supercells, `2` all); squall lines and mesoscale convective systems carry the main regional anvils (at most one per 6-deg cell and 3-h bin, separated by `"Storm complex spacing"`, `storm_complex_gap`, default `2`). Each shield is a capsule along the upper wind widening toward its far end, outliving the towers that fed it as an orphan anvil.

- **Formation and decay.** A storm's shield forms once when its first dominant tower reaches the anvil lid (strength 0.42), ramping over \(\min(\text{storm\_anvil\_form\_min},\; 0.7 \times \text{fed span})\) (`storm_anvil_form_min`, default `240` min), holds steady while fed, and lingers after the last tower falls back for 1–2× `"Anvil decay time"` (`storm_anvil_decay_min`, default `240` min for air-mass storms; multicells × 45/35, supercells × 60/35). Both shield strength and tower head flare follow \(g\,(0.6 + 0.4\,g)\) (`presence = smoothstep(0.05, 0.6, strength)`), packed into `CV2Tower.c.z`.
- **Plate union and outline.** `cv2ShieldAtR()` (`shaders/include/cv2_storms.glsl`) selects the shield with the largest **plate margin** \((a - 0.5) \times \text{thickness} \times \text{age}\), where \(a\) is plate presence, uniting overlapping shields without seams or thickness steps. Non-cyclone shields squash their upwind cap ×1.8 along the spine for a sharp upwind edge and perturb their outline with three analytic sine waves (0.7–2 radii wavelengths, seeded per storm in `b.w`).
- **Fibrous plate.** Inside the plate, density has no holes: storm lobes only bulge (`anvil_lid_lobes` default `0.1` on the lid, reduced to ~5% over tower heads; `anvil_under_lobes` default `0.7` on the underside), `"Anvil erosion"` (`anvil_erosion`, default `0.26`) retains that share of cumulonimbus erosion, the skin ramps over 3× the storm surface ramp, and `cv2AnvilFibre()` combs the ice along the wind using absolute drifted Perlin + Worley coordinates (`anvil_fibres` default `0.67`, `anvil_fibre_along_km` 15 km, `anvil_fibre_across_m` 1500 m).
- **Thin-ice veil.** Beyond the plate (`0.46–0.66` presence fade-out so no gap opens), `cv2AnvilSigmaP()` adds the thin-ice veil at coarse march steps without a light march, reading its fray from a single 4×-wider fetch of `cv2AnvilFibreTex()` and lighting it as a deck with slant Sun self-shadow \(\sigma\,(top - h) / \mu_0 \times 0.5\). It also provides high-layer cirrus suppression under the shield.

While storm objects are off (`cv2ShieldHead.y` is `0`), `cv2AnvilSigmaP()` reads the weather map's cumulonimbus typing at the point and 12, 25, and 40 km upwind instead.

## The weather bake's storm stamp

The weather map knows nothing of individual storms, so each storm stamps its own cloud into the weather cube when a face is baked (`cloud_v2_weather.comp`, `stormStampTowers()` then `stormStampFinish()`). Without it a storm could stand in clear map air, its rain falling from nothing under its anvil.

### The envelope index

The bake needs every tower whose **envelope** reaches a texel, \( E = \text{reach} + \max(40\ \text{km}, 0.8\,\text{reach}) \) (`cv2StormEnvRadius()`), well past the anvil. Listing towers that far in the march's index would multiply the tower search, so the bake reads a second index of its own (`buildStormEnvIndex()`): its own copy of the towers and shields, each placed where the low cloud reads the weather cube for it. The low cloud reads the cube through the flow (`cv2FlowDisp`, up to hundreds of km), so the copy uses the tower's **flowed** position (`stormFlowedDir()`, a double CPU replica of the shader's flow); stamped at the unflowed position, a storm's field lands beside it. Shield envelope bins are 64 a face side.

The envelope index is built only on a frame the bake runs (~1–1.3 ms). In time warp, `updateStorms()` runs at the top of the frame and the envelope index is built on worker threads of its own, joined before the frame's uploads (`clouds_v2.storm_env_async`); the result is identical.

!!! warning "Invariant"
    `stormFlowedDir()` duplicates `cv2FlowDisp()` in double. Changing the flow's waves in one and not the other moves every storm's stamped cloud away from its towers.

### What a storm stamps

In coverage units, per texel:

| Channel | Air-mass cells, multicells, supercells | Squall lines and MCSs (from the shield copy) |
|---|---|---|
| convective cloud | a broken cumulus field over the envelope's inner part, congestus within "Storm cumulus reach" of the tower | |
| stratiform deck | the forward flank: an ellipse under the anvil downwind of a dominant tower | the trailing stratiform region behind the line, and a shelf band 1–22 km ahead of it |
| rain | under that deck, heaviest near the tower | the trailing region (weaker in the transition zone 12–55 km behind) |
| clear moat | at the envelope's edge (subsidence) | 25–90 km ahead of the line |

A squall line **bows**: its middle towers stand ahead of its ends (the bow is packed into the shield's rain field), and every distance is measured from the spine moved forward by it. No rain falls ahead of a line. A supercell's **rear-flank rain-free base**, where its tornado stands, clears the map's rain there (`gRainFree`).

The stamp then reshapes the texel: a convective share types it toward congestus, a deck share toward stratiform (the low layer thickens a raining stratiform deck into nimbostratus), and the moat subtracts coverage. Inside an envelope only the storm's own rain falls: the map's precipitation is cut by 95 percent there. With storm objects on, the map's own bright broken regions stop at congestus; cumulonimbus and its convective rain come only from storms. `"Storm cloud field"` scales the whole stamp; `"Storm clear moat"` scales the moat.

### Tropical cyclones

`wx::applyCycloneShape()` applies `wx::CycloneShape` (`storm_cyc_arms` default `0` = intensity-driven, `storm_cyc_tightness` `0.88`, `storm_cyc_arm_speed` `1.3`, `storm_cyc_minor_swirls` `1.1`, `storm_cyc_deck_spiral` `0.45`, `storm_cyc_outflow` `0.92`, `storm_cyc_streaks` `0.23`) to cyclone states before band towers are placed, keeping towers, weather bake, and upper deck consistent. `stormStampFinish()` adds each cyclone (up to 8) around its flowed centre:

- **Spiral arms.** Logarithmic spirals trailing the rotation (2 for a tropical storm up to ~5 at Category 5 when `storm_cyc_arms` is `0`; fractional counts crossfade over the last 15 percent before the next integer). In the weather bake each arm keeps the angular width of ~4 arms (\(b^p,\; p = (4/n)^2\)), narrows along its length, feathers and breaks up outward, and uses integer multiples of \(\theta\) (avoiding `atan` branch-cut seams) with `edge0 < edge1` smoothsteps. `"Hurricane minor swirls"` adds \(2n + 1\) finer bands at 0.8× pitch in the low-cloud weather bake only.
- **Low cloud ramp, smoothing, and eye bowl.** Under `"Hurricane fill"` (`hurricane_fill`, default `1`), the low storm mass under the CDO is one deep overcast cloud whose top ramps smoothly from 0.35 of the span at 0.9 CDO radii up to the CDO sheet's base at the eyewall. `"Hurricane smoothing"` (`hurricane_smoothing`, default `0.77`) reduces lobes (×0.58), erosion (×0.44), and shallow cut-through (×0.3) within 1.3 CDO radii. The eye is a bowl: the weather bake clears 0.45–0.8 eye radii in 2D, while `cv2LowA()` clears inside the eye radius and slopes the eyewall from ~0.16 of the span at the eye's edge to full height at 1.5 eye radii. `"Hurricane eye cloud"` (`hurricane_eye_cloud`, default `0.51`) sets cell-by-cell how much of the ~600 m low floor deck remains inside the eye (`1` = overcast eye with few holes, `0` = clear eye).
- **Eyewall and CDO upper deck.** The 18 eyewall tower objects (`role 1`, `cycloneTowersAt()`) fade out in the march by `Hurricane eyewall × Storm mass × eye_grown_share` and are capped at 0.8 of Cb height (`kCycWallCap`, ~3 km below the CDO lid, without flared head or overshoot), keeping the CDO unbroken from orbit while towers stay visible inside the eye or below; the weather bake keeps their full copy for rain, radar, and lightning. Above, each cyclone has one CDO shield plus one cirrus-deck disc (`cv2CycSpiral()` in `cv2_storms.glsl`, applied to the strongest shield only, toggled by `storm_cyc_spiral` `true`): mode 0 notches the CDO outer edge between the arms; mode 1 draws the arms' cirrus along the low arms' log spirals plus the **outflow canopy** (the outflow sheet thinned by two whole-count anticyclonic streak waves ~60 deg off tangent, \(\theta - 0.55 \ln r\), bent by slow angular waves, with contrast set by `"Hurricane outflow streaks"` and an edge notched inward, capped at 1.3× outflow reach).
- **Swirl.** The bake reads the source map through a static differential rotation about each cyclone (cyclonic, up to 0.6–1.5 rad near the CDO, none past the outer bands, `cycloneSwirl()`), so surrounding cloud trails in spirals without winding up over time.

Because a hurricane's arms and eye edge are a few km sharp, where a cyclone can reach a texel the cyclone part of the stamp is averaged over 3 × 3 points; the smoother tower and line fields are sampled once at texel centre. The cyclone's wind also raises the sea state and coastal storm surge ([The sea](../sea.md), [Tropical cyclones](../../simulation/tropical-cyclones.md)).

### When faces are re-baked

With storms stamped, a face is due once `"Weather cube tick"` (10 s of sim time) behind, faces out of view at a quarter of that rate; at ordinary speed a due face is baked over four frames of rows, and in time warp faces update by a per-frame quota over the visible part of in-view faces. A sim-time jump exceeding 15 min marks every face stale; with time held, every face re-bakes when the uploaded storms change. Details are on [Weather, rain, lightning, fog](weather.md#re-baking-the-weather-cube).

## Tornadoes

A tornado (or waterspout) is not part of the cloud field: it is a set of plume Gaussians in the dust list that `cloud_march.comp`'s volumetric composite draws alongside launch plumes and smoke ([Launch visuals](../launch-visuals.md)). `SatelliteSim::weatherFillTornadoes()` builds them each frame for grounded funnels within 250 km (from dominant towers within 200 km; `tornadoOf()` determines where and when a storm produces one).

**Parts.** A funnel of 10 dense, narrow Gaussians (peak optical depth 40 at a sigma of a third of the funnel's radius, placing the visible edge at the radius), widening 2.2–3× to the base, lowering over its first ~90 s and roping out over its last third; a lowered wall cloud under the base (sigma 700 m, 300 m at sea, 200 m thick, optical depth 8); and once touched down a debris cloud (optical depth 6) or spray ring at sea (3). They stand on the full-resolution DEM under the funnel (read once per ~500 m of track).

**One place.** The funnel, its wall cloud and debris, the storm's rotation (the mesocyclone's flow map) and the patch the rain keeps clear of all ask `stormMeso()` for one place, so the funnel always hangs in the middle of the swirl. Where a supercell plays a recording, the place is under one trunk of that recording, from a table of the trunk's path minute by minute (`kMulti250`, `SatelliteSimStormVol.cpp`), because the recording parts into two trunks and its own axis becomes clear air. Under Towers and Mixed the map moves a tower to the place. A tornado keeps one cell for its whole life, within minutes 16 to 80 of it. The foot stands on the streamed ground tile's height, and eases over about a second when a finer tile arrives.

!!! warning "Invariant"
    A rebaked or new multicell recording needs its own trunk table. Without one the tornado falls back to the cell's axis, which can be clear air.

**Base probe.** A tornado or waterspout is drawn and heard only under a real storm base: threads 2–5 of `cloud_v2_lightning.comp` probe up to four nearest funnel columns from the ground up in 250 m steps plus 5 bisections to the first height where cloud (excluding rain and thin ice) passes `1e-3 /m`, and require cloud within 3.5 km of the ground with optical depth at least 3 above it. `TornadoNow::present` eases over ~0.25 s and multiplies the funnel, wall cloud, debris cloud, and roar; with no probe (clouds v2 or lightning pass off) no tornado draws. Under Simple a supercell's tornado checks two rear-flank places (`-0.65 × shear + 0.7 × across`): **outer** at 1.1× mature radius (the rain-free base past the rain core) and **inner** at 0.8× mature radius (under the tower's own base just inside its edge where the rain core fades). The funnel draws at the outer place while a storm base stands over it, otherwise at the inner place, holding its spot while that base persists. The Weather window's radar marks each grounded tornado with a red down-pointing triangle with a white outline at the drawn location (waterspouts only over water).

**Light.** A funnel is lit like the base it hangs from: sky light through the column's diffuse transmission \( T_d = 1/(1 + 0.11\,\tau) \) plus \(0.35 \times (0.3 + 0.7\,T_d)\) from below, relative to clear sky, keeping sky hue only by \(T_d\) (grey under a storm) plus a little Sun; at night it is unlit except by lightning.

**In the composite.** Tornado Gaussians carry a spin phase in their seed (`seedK` ≥ 256, `ib.w` ≥ 1024); `cloud_march.comp` reads the billow field in log-polar coordinates rotated by that phase (`tornadoCyl()`) so the funnel, wall cloud, and debris spin as rigid bodies. They retain 0.3 of their optical depth in billow troughs, add no sky-light give-back albedo, and skip the near-eye thinning. For non-smoke plumes (including tornadoes, even where wildfire glow reaches them), the sky pass splits the air in front of the composite as two layers — plumes and cloud mass each seen through the nearer one — at the plumes' near distance (soft minimum of closest approaches, 3 km scale), while the cloud opacity profile carries the luminance-weighted cloud centroid depth (12-bit log codes) to dim cloud light behind nearer plumes.

## Lightning, rain illumination, and storm motion

- **Lightning pass culling and strike placement.** `cloud_v2_lightning.comp` (workgroup 0) builds a bitmask of the `6 × 64 × 64` storm regions from the storm-bin table each frame (each listed bin marks its region and 1-bin neighbours; face-border regions are always walked) and skips empty regions before drawing candidate flashes. A share of a dominant tower's ground strokes (air-mass 0.15, multicell 0.25, supercell 0.45, squall line and MCS 0.4) start in the downshear anvil (shear bearing ±26 deg, 0.25–0.6 reach, at least 6 km out) when anvil cloud is present there, striking into 30–45 dBZ stratiform rain; outside storm envelopes and heavy-rain lightning zones, cumulus rain bands produce zero storm-object flashes. The Weather window's radar plots the last 5 minutes of in-reach flashes (`strikeRing_`, 4096 CPU marks: yellow crosses for ground strokes, blue dots for other flashes, toggled by `"Strikes"`).
- **Stroke occlusion and phase.** Ground strokes are hidden by the depth buffer and the opaque cloud/rain composite ahead of them (e.g. opaque at 0.8–2 km outside rain near a supercell, 30–90 m inside 4.8 /km rain). Flashes and engine lights evaluate an analytic Henyey-Greenstein + Draine droplet phase fit at `r_eff = 10 um` (with the ice lobe above the glaciation band); Reflect-Orbital beams evaluate the Mie table at the sample's droplet size (forward peak capped at 40).
- **Sunrise/sunset bases and rain shading.** Inside a cloud, own-cloud Sun-shadow diffuse transmission \(1 / (1 + 0.11\,\tau)\) is weighted by the Sun's top-of-cloud flux factor \(f_\mu = \min(\mu_0\,(2 + 3\,\mu_0) \times 0.375,\; 1)\) (`1` above ~42 deg elevation, `0.013` at +1 deg), keeping storm undersides dark at low Sun. Rain alone below a cloud base (shafts and scud) receives zero own-cloud diffuse transmission; the cloud above shadows it by Beer's law, and its diffuse light comes from the sky probe and the deck-above term. The Sun transmittance volume counts rain at full extinction (~0.36 /km at 1 mm/h, 1.6 at 10, 4.3 at 50, Marshall-Palmer).
- **Low cloud under a storm** takes a grey floor of sky light, the light of the storm's own base ([the deck above](march.md#sky-light)). The rule that shades a wide deck against itself at a low Sun leaves the storm's own cloud out: a recorded storm's share of it changes over at a column's edge, which would draw a straight dark line down a sunlit wall.
- **Hurricanes at a low Sun.** The shield does not swell over the storm map's towers, as it does over recorded ones, because each would raise a flat round disk with a bright rim; and the towers under it stay lower, so that their tops do not pierce the sheet. Their own sunlight fades out between a Sun of 20 and 6 deg, where the shield stands in the way for hundreds of kilometres.
- **Altostratus and clipmap motion guard.** Soft/deck altostratus sheets (no erosion) shade at coarse steps (one sample per two steps) like cirrus and rain. Inside the cloud shell (below `cdc_motion_low_max_m`, 30 000 m), the occupancy clipmap's motion guard tolerates larger frame steps (`cdc_motion_low_frac` 0.25, `cdc_motion_low_epoch` 4) and includes `cv2ShapeFrame` in its epoch so fast flight between storm decks keeps the clipmap active.

## Wildfires

Wildfires draw no cloud in the field; simulation details are on [Wildfires](../../simulation/wildfires.md):

- **Close-up flame band** (`wildfire_flame_band`, default `1`): within 40 km of the nearest front point (faded 25–40 km), active fronts (`wx::fireFrontWiggleM()` four-octave arc displacement) draw as a band of emissive tongues (~9 px apart on screen, LOD-selected nearest first within a 512-Gaussian budget, overlap-divided along grazing views). Resolved tongues render 1–4 swaying/pulsing flames (shedding flame puffs, with trailing and spot flames); unresolved segments become ribbon segments. Embers spawn as point sprites on 2.5–7 s cycles drifting with 10-m wind, and dark smoke puffs rise within 8 km below the smoke streaks.
- **Smoke curtains and air split** (`wildfire_smoke_curtain` `1`, `wildfire_smoke_alloc` `1`): low-layer smoke and palls emit from the bearing-ranked middle section of the front. Trail segments allocate in two passes (in-view first, up to a quarter of remaining budget off-screen, water-fill shared up to 32 pieces/segment), built from the smoke's covariance on nested fixed-emission-time nodes in the dust list's aerosol range (`shaders/include/smoke.glsl`). Where smoke lies in front of or behind a cloud's first contact, `dustCloudsCS()` computes `tBack` (light-weighted smoke distance past contact) and foreground/background opacity, merging with the cloud distance in air-brightness space via `smokeAirSplitM()` (\(1 - e^{-\tau}\) with \(\tau = 0.108\) per molecular column + \(0.0138\) per aerosol column) and passing the merged distance in `DA.a` (flagged by the half-float's lowest mantissa bit) to `cloud_v2_combine.comp`. Smoke palls' Earth-curvature drop fades within 4→2 vertical sigma of the sheet.
- **Burning front sprites and burn scars**: `kessler_fireballs.comp` appends burning-front point sprites snapped to terrain by `wildfire_ground.comp`; `fireScarAt()` in `sat_sky.frag` draws burn scars, and `smokeSunTransmit()` dims Sun on land and sea under smoke.

## Costs

On an RTX 3070 Ti (1600 × 900 unless noted):

| Item | Cost |
|---|---|
| `updateStorms()` | ~1 ms CPU a frame while time runs (catalog 0.15, tower bins 0.15–0.2, index 0.25–0.3, shields 0.3–0.45); 6–15 ms on the frame after a jump (new spawn bins, a new year's cyclone seasons) |
| envelope index | ~1.1–1.3 ms CPU on frames the bake runs (off the main thread in time warp) |
| weather bake near storms | ~1.35 ms GPU a face at 1 h/s (storm stamp ~0.25, cyclone supersample ~0.12) |
| recorded storms against Simple | +1.7 to +1.9 ms in a storm view (1920 × 1009); about +1 ms of cloud march from orbit over lines of storms |
| Towers against recorded storms | 50.4 → 22.8 ms GPU frame beside a line of storms (2560 × 1369) |
| mid-level and high ice wisps round Towers storms | +0.5 ms over a cluster of about 100 towers |
| unified storms vs separate shields | 49.0 → 28.9 ms cloud march at 11 km near an anvil (1920 × 1009), then 22.2 → 16.4 ms with `anvil_fibres`; flying 4.9 km/s between storm decks ~50 → ~28 ms |
| hurricane CDO and eyewall | under CDO at 11.9 km (1080p): 29.5 → 18.9 ms GPU; eye from above: 56.8 → 46.0 ms; capping eyewall towers at 69 km: 27.2 → 24.6 ms GPU |
| lightning region mask | 8.5 → 4.9 ms from 3780 km at night (1920 × 1009) |

| close-up wildfire flame band | +0.35 ms GPU, +0.9 ms CPU at 50 m night view |
| tornado probes | within noise (±0.15 ms) |

What storms cost is mostly the cloud they add, not the spatial search for it.

## Settings

Weather tab, `"Storm objects"` section, and the Weather window's Controls (keys under `clouds_v2` unless noted):

| Label | Key | Default |
|---|---|---|
| Storm objects (Weather window) | `weather.storm_objects` | on |
| Storm type | `storm_model` | `1` (Recorded; 3 Mixed, 2 Towers, 0 Simple) |
| Storm turret pace | `storm_turret_pace` | `1` (Towers and Mixed) |
| Storm turret size | `storm_turret_size` | `1` (Towers and Mixed) |
| Storms from the cloud map | `storm_map_regions` | `1` (Towers and Mixed) |
| Storm anvils as thin ice sheets (0/1) (Clouds tab) | `storm_ice` | `1` (recordings) |
| Storm frequency (x) | `weather.storm_frequency` | `0.2` |
| Storm lifetime (x) | `weather.storm_life` | `5` |
| Storm complexes (x) | `storm_complexes` | `0.9` |
| Storm complex spacing | `storm_complex_gap` | `2` |
| Single-storm anvils | `storm_single_anvils` | `2` |
| Anvil formation time (min) | `storm_anvil_form_min` | `240` |
| Anvil decay time (min) | `storm_anvil_decay_min` | `240` |
| Tower growth time (min) | `storm_tower_rise_min` | `120` |
| Storm cloud field | `storm_field` | `0.65` |
| Storm clear moat | `storm_moat` | `0` |
| Storm moat width (km) | `storm_moat_width_km` | `12` |
| Storm moat feather | `storm_moat_feather` | `0.6` |
| Storm moat frequency | `storm_moat_frequency` | `0.5` |
| Storm tower height | `storm_tower_height` | `0.28` |
| Storm fullness | `storm_fullness` | `0.28` |
| Storm overhang | `storm_overhang` | `0.43` |
| Storm puffiness | `storm_puffiness` | `0.41` |
| Storm billow lobes | `storm_billow_lobes` | `1.8` |
| Storm mass | `storm_mass` | `0.62` |
| Storm bubbles | `storm_bubbles` | `0.5` |
| Anvils | `anvil` | `0.42` |
| Anvil thickness (km) | `anvil_thick_km` | `0.05` (clamped to `0.3` km on GPU) |
| Anvil hang (km) | `anvil_hang_km` | `2.8` |
| Anvil fibres | `anvil_fibres` | `0.67` |
| Anvil erosion | `anvil_erosion` | `0.26` |
| Cb overshoot (km) | `cb_overshoot_km` | `0` |
| Tropical cyclones (x) | `storm_cyclones` | `1` |
| Hurricane main arms | `storm_cyc_arms` | `0` (by intensity) |
| Hurricane arm tightness | `storm_cyc_tightness` | `0.88` |
| Hurricane arm speed | `storm_cyc_arm_speed` | `1.3` |
| Hurricane minor swirls | `storm_cyc_minor_swirls` | `1.1` |
| Hurricane deck spiral | `storm_cyc_deck_spiral` | `0.45` |
| Hurricane outflow cirrus | `storm_cyc_outflow` | `0.92` |
| Hurricane outflow streaks | `storm_cyc_streaks` | `0.23` |
| Hurricane sheet swirl | `hurricane_sheet_swirl` | `0.67` |
| Hurricane eyewall | `hurricane_eyewall` | `0.56` |
| Hurricane fill | `hurricane_fill` | `1` |
| Hurricane smoothing | `hurricane_smoothing` | `0.77` |
| Hurricane eye cloud | `hurricane_eye_cloud` | `0.51` |

Tower radius, storm cumulus reach and storm cumulus top act in full under Simple only; the other types hold them to 6, 12 and 4.5 km ([Storm cumulus](field.md#storm-cumulus)). The anvil rows shape the formula plates, so with recorded storms they act on lines and cyclones alone.

Without UI: `storm_map_rows` (`8`, rows of tiles of the towers' map made a frame), `storm_unified` (`1`), `storm_unified_scale_m` (`4000`), `storm_unified_ramp_m` (`250`), `storm_unified_lobes` (`1`), `anvil_lid_lobes` (`0.1`), `anvil_under_lobes` (`0.7`), `anvil_fibre_along_km` (`15`), `anvil_fibre_across_m` (`1500`), `storm_cyc_spiral` (`true`), `storm_index_tight` (`true`), `storm_shield_bins_ab` (`0`), `storm_env_async` (`true`), `weather_tick_s` (`10`), `cdc_motion_low_frac` (`0.25`), `cdc_motion_low_epoch` (`4`), `cdc_motion_low_max_m` (`30000`), `wildfire_flame_band` (`1`), `wildfire_smoke_alloc` (`1`), `wildfire_smoke_curtain` (`1`), `wildfire_scars` (`true`), `wildfire_debug` (`0`). The remaining tower shape sliders are listed on [the field page](field.md#settings).

Debug view 7 (optical depth per layer) shows the low layer in red and towers and anvils in blue. Harness: `storms`, `storms go`, `storms list`, `storms tornado`, `storms map` (the towers' map), `storms lone` (the recorded storms of Mixed), `lightning map`, `lightning color knock=<bits>`, `fires`, `state` → `weather` (towers, shields, cyclones, `tornado_list`, `cube`, `gpu_hash`); see [Automation harness](../../development/harness.md).

## Where in the code

- `shaders/include/cv2_storms.glsl`: the storm buffer, `cv2StormBinKeyN()`, `cv2StormBin()`, `cv2ShieldAtR()`, `cv2CycSpiral()`, `cv2OutflowAt()` (high cloud round Towers storms), the envelope bins.
- `shaders/include/cv2_stormvol.glsl`, `src/simulations/SatelliteSimStormVol.cpp`: the recorded storms (`cv2VolWalk()`, `cv2VolSkinAt()`; the library, the atlas, `stormSpecWanted()`, `cloudSpecWanted()`).
- `shaders/cloud_v2_stormmap.comp`, `shaders/include/cv2_stormmap.glsl`, `src/simulations/SatelliteSimStormMap.cpp`: the towers' map (`cgLattice()`, `cgStrength()`, `cv2CongWalk()`).
- `tools/storm_sim`, `tools/storm_bake`: the storm simulation and the bake of its output (`bake.py bake`, `ice`, `pack`, `check`, `info`; `split.py` for the parts in git).
- `shaders/include/clouds_v2_layers.glsl`: `cv2StormGeom()`, `cv2ColumnSigma()`, `cv2AnvilSigmaP()`, `cv2CdoShare()`, `cv2Field()`.
- `shaders/include/clouds_v2_low.glsl`: `cv2LowA()`, `cv2FieldLow()`, `cv2AnvilFibre()`, `gCv2RainCore`.
- `shaders/cloud_v2_weather.comp`: `stormStampTowers()`, `stormStampFinish()`, `cycloneSwirl()`, `cycloneNear()`.
- `shaders/cloud_v2_lightning.comp`: region mask culling, flashes from towers/rain zones, tornado column probes (threads 2–5).
- `shaders/cloud_v2_march.comp` & `shaders/cloud_v2_combine.comp`: droplet phase lighting, diffuse own-cloud weighting, air-split combine (`DA.a`).
- `shaders/cloud_march.comp`: the plume composite (`dustCloudsCS()`, `tornadoCyl()`, `smokeAirSplitM()`).
- `shaders/lightning.frag`: `boltDropPhase()` droplet phase for lightning flashes and engine lights.
- `src/simulations/SatelliteSimWeather.cpp`: `updateStorms()`, `listStormBins()`, `fillStormIndex()`, `buildStormEnvIndex()`, `stormFlowedDir()`, `stormMeso()`, `tornadoOf()`, `weatherFillTornadoes()`.
- `src/simulations/SatelliteSimWildfire.cpp`: `wx::fireFrontWiggleM()`, close-up flame band, smoke curtains, embers.
- `src/simulations/SatelliteSimLightning.cpp`: `strikeRing_`, radar strike marks, lightning stats.
- `src/simulations/Weather.h/.cpp`: the catalog, `Catalog::cellsAt()` (a storm's cells), `Catalog::standsAlone()` (Mixed) and `wx::applyCycloneShape()`.
