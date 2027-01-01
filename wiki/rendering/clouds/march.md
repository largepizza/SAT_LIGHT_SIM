# The cloud march

`shaders/cloud_v2_march.comp` ray-marches the [cloud field](field.md) on the cloud grid, in three compute passes, and
lights every sample: the Sun or Moon through a short light march and the Sun transmittance volume beyond it, multiple
scattering as the diffuse field of a slab, the sky's light through the cloud, light reflected from below, city light and
Reflect-beam light at night, and the halos and rainbows of ice and rain. It also marches fog and dust, and
integrates the Reflect beams' shafts through clear air. This page covers one ray. Which pixels are marched each
frame, the cloud grid's resolution and how the results are accumulated are in
[Temporal resolve and the far layer](temporal.md).

## Overview

```mermaid
flowchart TD
  subgraph W[1 walk: one thread a ray]
    S[ray setup: eye, direction, scene depth] --> SEG[shell segments 0..2]
    SEG --> C{coarse step}
    C -- clipmap: known empty --> C
    C -- field without erosion: empty --> C
    C -- cloud --> BK[back up, switch to a jittered fine lattice]
    BK --> F[fine step: eroded field,<br/>surface refinement]
    F -- cloud --> KEEP[keep the sample in the ray buffer<br/>integrate T, depth, checkpoints]
    KEEP --> F
    F -- 5 empty --> C
  end
  subgraph L[2 light: one thread a sample that needs one]
    LM[light march toward the light and away from it]
  end
  subgraph H[3 shade: one thread a ray]
    LT[light every sample: Sun transmittance volume,<br/>diffuse field, sky, light from below, night] --> FILL[budget left? fill with mean extinction]
    FILL --> PROF[opacity profile]
    PROF --> FOG[fog, dust and ice fog march]
    FOG --> ATT[attenuate by the air in front]
    ATT --> SH[beam shafts]
    SH --> OUT[colour: radiance, transmittance<br/>depth: mean distance, opaque distance]
  end
  W -->|samples, light list| L
  L -->|optical depths| H
```

The march outputs radiance **already attenuated** by the air between the eye and the cloud, but adds no air
light of its own: the sky pass integrates the air in front of each cloud and composites it, so a cloud and the
clear sky beside it share one atmosphere (see [Atmosphere and sky](../atmosphere-and-sky.md)).

## Ray setup

- **Eye and frame.** The eye is 2 m above the detailed ground under the observer (`terrainFrame.x`, written by
  `scene_depth.comp`), in the observer's local east-north-up (ENU) frame centred on the Earth.
- **The cloud grid.** The march runs on the grid `cv2.grid.xy`: half the render resolution, or the full render
  resolution with "Full-resolution clouds" ([Temporal: rates and resolution](temporal.md#rate-modes)).
- **Direction.** Each visit of a pixel moves the ray within its texel (see [Jitter](#jitter)).
- **Scene depth.** `tScene` is read from the half-resolution shared depth (terrain, sea, meshes) at the pixel
  shifted down by `cv2.grid.z` (0 or 1). On the full-resolution grid the depth texel's ray passes through the
  half-res texel's centre, half a full-res pixel off the march's ray, and near the limb from orbit the ground's
  distance changes by tens of km over that half pixel. The depth is therefore corrected by the difference between
  the two rays' hits on the sphere through the depth's own hit (exact for flat ground at any height), bounded to
  ±25 percent of the depth so a ridge's silhouette bleeds at most that on the half pixel it straddles. Uncorrected,
  every ray of one row parity stops at the lower ray's ground, short of the cloud, and whole cloud systems vanish on
  the frames that sample those rows.
- **Resolution and LOD.** With "Clouds follow render scale" (`display.clouds_follow_render_scale`) on, the grid
  follows the *scaled* window (`computeHalfExtent()`, `computeCloudExtent()`). The noise level of detail stays at
  the half-res pixel of the 100 percent window: `cv2.motion.w`, the march pixel over that pixel, scales the
  footprint, so the clouds keep their texture at any scale or resolution; read at the full-res pixel the noise
  flickers from orbit, read at a coarser one the storm cumulus texture filters away. A change of size recreates
  the images (`recreateComputeScaledTargets()`, checked at the start of `recordCompute()` before anything is
  recorded) and blits the temporal history across, so the clouds do not restart.
- **Shell segments.** `cv2ShellSegments()` intersects the ray with the shell between the lowest cloud base and
  the highest top and removes what lies inside the inner sphere, giving 0 to 2 segments. No special cases are
  needed for an eye below, inside or above the shell.
- **End of the march.** Each segment ends at `min(segment end, tScene, tLimit)`, where `tLimit` is "Max
  distance" (600 km) measured from the **shell entry**, not the eye: from orbit the Earth is farther away than
  the limit.
- **Soft ground contact.** Extinction fades out over the last `clamp(3 × footprint, 40 m, 600 m)` before the
  scene depth. Dense cloud meeting a slope otherwise ends on a hard line that the half-resolution depth
  stair-steps; real cloud also thins against the ground.

## Stepping

With \( t_r \) the distance past the shell entry, a step is

\[
\Delta t = \min\!\big(b + g\,t_r,\ \max(c,\ 0.012\,t_r)\big), \qquad
\Delta t \le \frac{200\ \text{m}}{\max(|\hat d \cdot \hat u|, 0.01)}
\]

with \(b\) "Step at eye" (60 m), \(g\) "Step growth" (0.014), \(c\) "Step max" (1700 m), and \( \hat u \) the
vertical **at the sample**. Steps grow with distance because the noise is read at the pixel footprint there
anyway; the vertical cap keeps any step from crossing more than 200 m of altitude, so a thin deck seen from
orbit is not stepped over.

**Coarse mode.** Each segment starts coarse, after an offset of \( 2\Delta t \times \text{jitter} \): a whole
coarse interval, so across visits the coarse lattice takes every phase and a thin deck is found at all of them.
Coarse samples read the field with no erosion, an upper bound of the eroded density. Where the
[density clipmap](#the-density-clipmap) knows the air is empty, a coarse step takes its stride without evaluating
the field at all. An empty coarse sample advances by a stride of its own, \( 2\Delta t\,(0.75 + 0.5\,u_k) \) with
\(u_k\) drawn from a per-step hash of the ray's jitter and step index (`cv2StrideU(jitter, iters)`), so each stride
is 1.5 to 2.5 steps. A lattice offset once at the segment start still meets a smooth, dense surface at a depth that
follows the surface's height with the lattice's period, whatever the start jitter; the light that depth receives then
draws evenly spaced contour rings on anvil heads and tower walls. Hashing each stride independently turns the lattice
into a random walk within a few steps and eliminates depth-periodic bias across visits.

**Switch to fine.** At the first coarse sample with density the march backs up by \( (2 - j_f)\Delta t \) and
switches to fine steps, so the fine lattice is jittered too (\( j_f = \text{fract}(1.618\,j + 0.5) \), derived
from the start jitter). If the back-up passes the segment start, the march restarts at the start plus a
jittered offset; clamping to the start itself would put every ray from inside a cloud or rain on one lattice
aligned to the eye, which draws contour rings. Fine samples read the eroded field with
`detailAmt = 1 − smoothstep(D, 4D, t)`, D being "Detail fade start" (8900 m). After more than 5 consecutive
empty fine samples the march returns to coarse mode.

**Surface refinement.** Far from the eye a fine step is hundreds of metres (1.2 percent of the distance) while
a dense cloud's sunlit skin is tens of metres, so the first sample inside a tower lands at a random depth under
its surface and comes back sunlit or self-shadowed by chance. When a sample is opaque over its own step
(\( \sigma\,\Delta t \ge 1 \)), the sample before it was not, the ray's transmittance is still above 0.1 and the
step is longer than \( (2 + 1.5\,j) \) base steps (from about 7 to 14 km at the defaults, dithered per ray so
the switch draws no line), the crossing is bisected three times with unlit field reads and the bracket's inner
end is the sample that is kept. Near the eye the steps are already skin-sized, and refining every lump of a close
cumulus field costs milliseconds for nothing visible.

**Cheap samples.** A coarse sample that is almost all high-layer ice (`thin > 0.9`), rain alone below a cloud base
(`f.rain > 0 && f.hf <= 0`, covering rain/snow shafts and scud), or the mid layer's altostratus sheet
(`f.soft > 0.9 && f.deck > 0.5`, which has no erosion) is kept on the spot and never enters fine mode; these layers
are nearly uniform media with weak structure.

- **Thin ice** stands for two steps where the pixel spans more than 60 m; closer, it is one step, because
  two-step samples near the eye catch the fibres on some frames and miss them on others.
- With the eye inside the high layer every ray runs through its near haze in 60–120 m steps, each a field
  evaluation and a lit sample. Within a 12 m footprint a pure ice sample stands for "Near cirrus stride" (4) steps.
  A dense cloud starting inside a stride is entered up to about two steps late.
- **Rain alone below a base** stands for **four** steps. Under the Sun (or under the night key light when the
  transmittance volume holds it), it skips the light march (`CV2_RAIN_LIT`) and takes its key light directly from
  the transmittance volume at the sample itself (the deck above and storm beyond), using optical depth
  `σ × light_len_m` toward the light and `σ × 2 light_len_m` away from it (treating rain as uniform), while still
  reading the sky probe and beams. Moonlit rain without a night volume keeps the full light march.
- **First long stride hash.** When a ray's *first* sample stands for more than one step (such as an eye starting in
  rain), its first stride is scaled by `0.5 + cv2StrideU(jitter, 1)` (0.5–1.5×). Combined with the `U[0, 2]` start
  offset, `U[0, 2] + U[2, 6]` is uniform modulo 4, preventing concentric zenith rings on an overcast base above.
- **Altostratus** (`f.soft > 0.9 && f.deck > 0.5`) stands for two coarse steps.
- **Faint fine samples** (`CV2_FAINT_STRIDE`, 2): a fine, non-ice sample whose optical depth over the light march's
  length is under `CV2_FAINT_OD` (0.2) stands for two steps, **only while the doubled step stays within the 200 m
  vertical cap** (`CV2_FAINT_STRIDE × stepF × |dz| <= 200 m`). Grazing rays through haze keep the two-step saving,
  while steep downward rays through scattered cumulus take single steps so thin cloud skirts are not stepped over
  at half hit rate.

**Termination, opacity stop, and deep light.** The march ends when transmittance falls below `opacity_stop_t`
(default `0` = off, meaning the 1% cut `T < 0.01`; `0.06` on Low preset), at the end of the segments, or when the
iteration budget (`misc.x`, "March budget", 430) runs out. When `opacity_stop_t > 0` stops a ray, the final sample
takes the remaining weight `T`. Any unmarched remainder, including whole segments never reached, is **filled** with
the path's mean extinction, \( T_\text{rem} = e^{-(\tau_\text{path}/\ell_\text{path})\,\ell_\text{rem}} \), lit with
the mean colour so far, at a depth halfway into the remainder; leaving it transparent would let the horizon show
through clouds.

- **Cloud-entry depth (`Tent`).** The march tracks `Tent`, the transmittance where the ray entered the cloud body it
  is currently in, so the diffuse field knows the sample's view depth from the cloud face. A ray starting inside a
  cloud receives ~20 optical depths of interior depth behind the eye (faded out over 1–4 steps). Rain alone below a
  cloud base is *not* that cloud: an entry encountered in rain is tagged separately (`-2 - T`), so the first cloud-body
  sample met above or beyond the shaft is entered at its outer face.
- **Deep light** (`clouds_v2.deep_light_t`, default `0.1`; `0.30` on Low preset): in the lighting loop, a lit sample
  whose transmittance inside its own cloud (`T`) is below `deep_light_t` (and is neither rain nor faint) borrows the
  previous lit sample's optical depth toward the key light plus its own extinction over the extra height difference
  (`lOdL + σ × max(lH - h, 0) / max(u·l, 0.1)`), skipping its own light march and beam occlusion march while keeping
  the sky probe.

### Three stages over one buffer

A GPU runs a group of rays (32 on NVIDIA) in lockstep, so every iteration of a loop costs what its most
expensive ray costs. A lit sample is ten or more field evaluations (the view sample, seven light steps, a far
sample, a sky probe and two steps away from the light); an empty step is one. In a single loop, rays in empty air
would wait out their neighbours' light marches, and the march's time would be the longest ray's step count times a
lit sample's cost.

The march is therefore three shaders that share a **ray buffer**. All three are compiled from
`cloud_v2_march.comp`, which the define `CV2_STAGE` cuts to one stage, so every term is written once:

| Stage | Shader | Threads | Work |
|---|---|---|---|
| 1 walk | `cloud_v2_walk.comp.spv` | one a ray | the density field along the ray: empty-space skipping, the fine lattice, the surface refinement, transmittance and the depth statistics. Keeps each sample and lists those that need a light march |
| 2 light | `cloud_v2_light.comp.spv` | one a listed sample, dispatched indirectly | the light march (`lightAmbOD()`) |
| 3 shade | `cloud_v2_shade.comp.spv` | one a ray | the light of each sample from what the two others left, fog and dust, beam shafts, the output texels |

Two things make this faster than one shader. The whole march in one shader needs 255 registers on an RTX 3070 Ti,
which lets two groups of rays run on a GPU partition at once; each stage needs 128, which lets four run. And no thread
waits for another ray's light march: the walk's threads are busy for 83 to 92 percent of its steps in most views, and
every thread of the light list has a sample to light.

GPU time of the cloud march and of the whole frame at 1600 × 900 on an RTX 3070 Ti, with the same image within what two
captures of one shader differ by:

| View | One shader: march / frame (ms) | Three stages: march / frame (ms) |
|---|---|---|
| hurricane from 164 km | 19.9 / 31.0 | 10.4 / 21.3 |
| inside rain | 9.9 / 18.3 | 4.7 / 12.9 |
| city at night | 9.1 / 17.1 | 5.1 / 12.9 |
| cumulus | 5.4 / 15.0 | 3.4 / 13.0 |
| no cloud | 1.2 / 10.7 | 1.0 / 10.5 |

**The ray buffer** (`shaders/include/cv2_rays.glsl`) holds 12 words a ray, samples of 8 words in chunks of four, and 6
words for each light march. Samples are stored as half floats and 16-bit fields, except the distance along the ray, which
stays a full float. The walk judges a sample by its value *as stored* (`cv2SigmaKept()`), so all stages agree on which
samples are faint or thin.

- **Size.** The buffer follows what the last completed frame kept, with a quarter to spare, up to 256 MB (128 MB in
  the browser, WebGPU's default limit for one storage binding). Chunks and light-list entries share the room by fixed
  proportions, never by the earlier frame's: a frame of thin ice alone needs no light marches, and a split copied from it
  would leave the deck in the next frame unlit.
- **Rounds.** A cloud grid that needs more than the limit goes through the buffer in bands of rows, each walked, lit
  and shaded in turn (at most 16 bands, about 0.6 ms each). Bands share nothing, so they leave no seam.
- **A full pool.** Each ray owns its first chunk of four samples; further chunks come from the shared pool. The pool was
  sized by an earlier frame, and a fast dive into a layer can ask for several times as much. When it is full, the ray's
  last two samples stand for all that follow, one for thin ice and one for other cloud: each newcomer takes the place of
  the kept one with a chance equal to its share of their weight, which is right on average and costs a little grain.
  Losing samples instead would draw dark 32-pixel squares for a frame.
- **Small passes beside it.** The far layer or the sea's cloud reflection and the lightning pass run beside the walk, the
  flash volumes and the terrain's Sun map beside the light march, and the god-ray froxels and the aerial-perspective
  volume beside the shading (`pass_overlap`, 1), which saves 0.1 to 1.3 ms a frame.

`CV2_STAGE` 0 is the whole march in one shader. It serves the debug views, the field-evaluation counters and
`march_stages` 0, and its pipelines are built when something first asks for them. There the lighting loop takes
samples in batches of 32 (`kBatch`), marched ones first.

!!! note "Adding to the march"
    Work that every sample needs goes in the walk only if the walk decides something by it. Light goes in the shading,
    unless it walks the field, and then in the light stage. Check the register count of all three afterwards: one stage
    at 255 gives most of the gain back.

### Jitter

Every jitter sequence advances per **visit** of a pixel, not per frame: a sparse pixel is marched every fourth
frame, and a sequence stepped per frame would leave each pixel of a 2 × 2 block in its own cluster of offsets,
which shows as 2 × 2 squares in far cloud. The four per-visit offsets step by the four R4 constants
(\(1/\phi_4^k\), \(\phi_4 = 1.1673\)), so no two of them advance together.

| What | Source | Advances by |
|---|---|---|
| Sub-texel ray position | interleaved gradient noise per pixel + visit · (0.8567, 0.7339); the texel centre in fast flight | per visit |
| March start | 64 × 64 void-and-cluster blue-noise tile (an SSBO) + visit · 0.6287 | per visit; per frame in fast flight |
| Fine-lattice restart | `fract(1.618 · jitter + 0.5)`, derived from the start jitter | — |
| Light march | another cell of the blue-noise tile + visit · 0.5386; each light step, the far sample and the steps away from the light add their own golden-ratio offsets | per visit; per frame in fast flight |

The sub-texel motion lets the history integrate the whole texel footprint, so thin far cloud does not draw as
hard stairs. Fast flight is an eye moving more than 150 m a frame (`misc2.z`), where there is no useful history.
The light march has its own jitter because a shared one moves a sample's depth inside a flat cloud top together
with its light-step positions, and their product never averages out. The sub-texel x offset and the light
jitter must not share a step either: on a sloping surface the sub-texel point is the surface's depth phase.

## The density clipmap

Coarse view steps are most of a frame's field evaluations, and in empty air each costs a full early-out path.
`cloud_v2_cdc.comp` keeps a **clipmap** of the coarse field's occupancy about the eye (`shaders/include/cv2_cdc.glsl`,
march binding 23):

- **Cells.** 8 levels of 128 × 128 horizontal cells, 100 m on level 0 doubling per level, × 64 cells of 320 m in
  height (to 20.48 km above sea level), on a gnomonic plane at an anchor fixed in the drifting cloud frame, stored
  toroidally about the eye. A point reads the finest level that holds it; the march uses the levels below
  `cdc_max_level` (6). About 96 MB, allocated the first time it is on.
- **Values and layer masks.** Each cell holds the **maximum** coarse extinction over 36 points (`3 × 3 × 4`,
  heights 160 m apart) of a box twice its size (a dilation by half a cell each way, so a cell's value bounds its
  neighbourhood), read at the march's footprint there, plus a 16-bit stamp: its window wrap (a slot that changed hands
  as the eye moved), the epoch, and a staggered sim-time quantum of half a cell of wind slide. In its low 16 bits,
  each cell also stores a **layer mask** (`CV2_LAYER_HITS` in the bake, `gCv2LayMask` in the march) recording which of
  `cv2Field`'s layer functions (storm towers, low, mid, high, anvils/shields) are active in the
  cell's bake points, plus bit `64` (`"some cloud"`). The march sets `gCv2LayMask` from the sample's cell before each
  view and light-march field read, skipping empty layers; unknown or outside cells, and every other shader, call all
  layers. With `clouds_v2.cdc_base_band` (default `1`), each column is read again at 30, 80, and 130 m above the low
  field's own base (`gCv2BaseLow`) where those heights fall inside the pattern's range, catching thin flat-based
  cumulus margins and humilis fields thinner than the 160 m vertical spacing. Near a cyclone or mesocyclone vortex,
  both the march and the bake evaluate the flow-map displacement (`gCv2CycD`) at every point so the skip stays
  conservative. A cell whose stamp does not match reads **unknown**, and the march evaluates the field as without the
  clipmap: correctness never depends on the fill.
- **Bake and expiry.** A check pass lists the stale cells, then a bake pass bakes up to `cdc_budget` (65 536) of
  them a frame with four lanes a cell. Cells expire after half a cell of 40 m/s wind slide or half a pixel's footprint
  at the nearest cloud (`max(eyeH - shellTop, 0) + 20 km`), whichever is longer, in powers of two per level
  (`clouds_v2.cdc_far_expiry`, default `1`); nothing expires while time is paused. Inside the cloud shell, the bake
  brackets each level ring's nearest and farthest footprints, skipping the second read where the two footprints agree
  within 15 percent.
- **Epochs.** A new epoch (every cell unknown) starts on a teleport, a field or storm setting change,
  `cdc_base_band` change, on re-anchoring, when the low shape volume's observer rotation (`cv2ShapeFrame`) switches,
  on a clock step of at least 8 level-0 quanta (10 s; repeated steps such as
  scrubbing hold the clipmap off until 64 frames after the last step), and from the motion guard below. While
  `cv2ShapeFrame` cross-fades to a new rotation over 90 frames (`shapeB`), the clipmap stays off.
- **When.** Up to `cdc_max_rate` (4×) of time warp: faster, cells expire faster than the budget bakes them. Inside the
  cloud shell (`eyeH < min(shellTop + 2 km, cdc_motion_low_max_m)`, `cdc_motion_low_max_m` = `30000`), the **motion
  guard** stays active up to `cdc_motion_low_frac` (`0.25` of its 20 km distance scale = 5 km per frame) and starts a
  new epoch after `cdc_motion_low_epoch` (`4`) × that scale of travel (or a quarter of it in height). Above the shell,
  it drops the clipmap when the eye moves more than 0.4 percent of the distance to the nearest cloud per frame (a bake
  read at a lower footprint reads empty where a coarser orbital footprint sees cloud). After a fast frame or view
  change, the clipmap returns in a new epoch after **16** still frames (`kCdcSlowFramesOn = 16`).

Measured on an RTX 3070 Ti at 1920 × 1009, it saves 4 to 9 ms of cloud march below orbit at full rate and nothing
from orbit, images at the noise floor.

**Light from the clipmap** ("Light march from clipmap", `cdc_light`, on). The bake also stores, per cell, the
mean and mean square of the light march's effective extinction over its points. Light steps 3 and on (`k >= 2 &&
k < nL`) read them instead of the field on levels below `cdc_light_levels` (3: cells up to 400 m): trilinear between
the 8 nearest cell centres (the moments are linear, so they interpolate exactly), through the **gamma model**

\[
E\!\left[e^{-L e}\right] = \left(1 + L\,\frac{\text{var}}{\text{mean}}\right)^{-\text{mean}^2/\text{var}}
\]

over at most one cell's length per independent draw. A cell **mean** alone, \( e^{-L\,\text{mean}} \), is darker
than the mean transmittance that point samples converge to (Jensen's inequality): broken cloud reads tens of levels
too dark. A path longer than a cell crosses cells that are not independent draws (a tower is cloud for kilometres),
so the model is applied cell by cell. A corner not yet baked drops out and the field takes the point with the
missing share's chance, and the last level fades into the field stochastically over its outer 40 percent, so neither
a waiting region nor the clipmap's reach draws a box in the clouds' light. The light march's far sample and the two
steps away from the light never read the clipmap: in a storm the moments there read far clearer than the field, and
for the far side, clipmap reads would flatten distant clouds outside `cdc_light_levels` or under time warp.

## Lighting a sample

The radiance a sample scatters toward the eye is

\[
S = S_\text{key} + S_\text{amb} + S_\text{bounce} + S_\text{night}
\]

Phase functions are Henyey-Greenstein normalised so that isotropic scattering is 1 (no \(1/4\pi\)), the
codebase's convention; `SUN_INTENSITY` is 1.

### Phase functions

Computed once per ray for the fallback/non-droplet phases, ice, and rain; with the **droplet phase** (`droplet_phase`
1, the default) enabled and `ms_model == 1`, non-thin cloud with a light march uses a per-sample physical phase:

| Medium | Phase |
|---|---|
| cloud, droplet phase (`droplet_phase` 1) | Lorenz-Mie table (`cloud_mie.rgba16f`) at adiabatic \( r_\text{eff} \) (blended to `0.45 HG(0.995) + 0.55 HG(0.55)` ice above glaciation), composed low orders 1–3 (`cv2MicroOrders()`), and diffuse field at the sample's droplet \(g\) |
| cloud, single scattering (`droplet_phase` 0) | \( 0.6\,\text{HG}(g) + 0.4\,\text{HG}(-0.25) \) (\(g\) = "Forward scatter g", 0.37), blended toward the droplets' Mie phase by "Mie phase" |
| cloud, silver lining (`droplet_phase` 0) | \( s\,(0.12\,\text{HG}(0.92) + 0.5\,\text{HG}(0.8)) \), \(s\) = "Silver lining" (0.2) |
| cloud, multiple scattering (octave model) | \( 0.85\,\text{HG}(0.2) + 0.15\,\text{HG}(-0.4) \) |
| ice (`thin`) | \( \text{HG}(0.3) \) + ice optics / 0.55 |
| rain | \( 0.3\,\text{HG}(0.97) + 0.55\,\text{HG}(0.35) \) + 0.5 × rain optics |
| snow shafts | the rain phase blended toward faint ice optics and a pillar where the shafts are below freezing |

**Droplet phase** ("Droplet phase (0/1)", `droplet_phase`, default `1`). Each lit water or ice sample with a light
march computes an adiabatic effective droplet radius from its height `dz` above its cloud base:
\( r_\text{eff} = \text{clamp}(\text{droplet\_size} \times 1.15 \times (\text{dz} + 40\ \text{m})^{1/3},\, 4,\, 30)\ \mu\text{m} \)
("Droplet size", default `0.97`: ~5 um at a cumulus base, ~20 um high in a tower). Above the glaciation band (−10 to
−35 C from the sea-level temperature under the eye lapsed at 6.5 C/km), the cloud transitions to an ice phase
(mean cosine `0.75`, no cloudbow or glory). Single scattering reads the Mie table at `r_eff` (capped at
`kCv2MoonMieCap` = 40 for the Moon and Reflect beams). Light scattered `k = 1..3` times on the way in
(`cv2MicroOrders()`) is weighted by Poisson probability and evaluated at the Jendersie & d'Eon (2023) HG + Draine fit
composed `k + 1` times (Legendre moments to the `n`-th power): the narrow diffraction peak stays sharp for low orders
and isotropizes order by order, so thin wisps stay dark from the side and silver linings arise from physical forward
scattering rather than a separate tuned lobe. Higher orders pass to `cv2DiffuseField()` at the sample's own droplet
`g`, multiplied by `tCh / (tCh + 2)` (`tCh = od + odBk`, modeling side escape from small clouds) and "Droplet
multi-scatter gain" (`droplet_ms_gain`, `2.4`).

**Mie.** `tools/make_mie_lut.py` bakes the Lorenz-Mie phase table for water droplets
(`assets/textures/cloud_mie.rgba16f`: 2048 angles × 12 effective radii from 4 to 30 µm, a gamma size distribution,
integrated over 400–700 nm against sunlight into linear sRGB; g 0.84–0.88, a cloudbow 37–40 deg from the antisolar
point, a glory). When `droplet_phase` is 0, "Mie phase" (0.11) sets its share of single scattering; "Mie optics"
(0.33) multiplies the tuned share by the table's structure relative to its own smoothed shape (corona rings, cloudbow,
glory) and keeps the tuned energy; "Droplet radius (um)" (9.1) picks the row. The physical phase alone has about
twenty times less side scattering than the tuned pair and reads flatter. For the Moon the diffraction peak is capped
at `kCv2MoonMieCap` (about 3 deg out): moonlit cloud carries the night view's lift and the drawn Moon disc does not, so
the aureole would draw a bright disc over a crescent.

**Ice is delta-scaled.** About 45 percent of an ice crystal's scattering is a narrow forward peak that carries
on almost undeviated. It is removed from the extinction, \( \sigma \leftarrow \sigma(1 - 0.45\,\text{thin}) \),
and the phase keeps only the broad lobe (renormalised by 0.55). Counting the peak as extinction would dim
everything behind cirrus as if that light were lost. In the light march and the shadow bakes the factor is
\( 1 - 0.8\,\text{thin} \), because what reaches cloud *below* a cirrus veil includes light the ice scatters within
a few degrees (an effective g near 0.8): real cirrus barely dims the cloud under it.

**Rain** has a diffraction spike well under a degree wide plus a broad refracted lobe; a single wide lobe would
light shafts toward the Sun as white walls.

**Silver lining** (active when `droplet_phase` is 0) is sunlight scattered forward *through* thin water cloud: the
droplets' narrow diffraction peak plus a wider lobe of a few forward scatterings. It is attenuated at 0.3 of the
optical depth toward the light, because forward scattering is not loss. It applies to water cloud only (not ice, rain,
the mid layer's sheets or dust): on a sheet lying across the Sun over tens of degrees it would be a glare many times
the Sun's.

### Key light

The key light is the Sun, or, when the Sun is below the sample's horizon at night, the Moon through the same
light march (`moonGain` × "Moon gain", 0.47).

- **The Sun / sky table** (`cloud_v2_sunlut.comp`, `include/cv2_sunlut.glsl`): a 256 × 76 RGBA16F array of five
  layers, indexed by the cube root of the Sun's zenith cosine and by height in 800 m levels from 0 to 60 km.
  Layer 0 is the Sun's colour, layer 1 the zenith sky's single-scattering radiance, layers 2 and 3 the upper and
  lower hemispheres' mean radiance ([Sky light](#sky-light)), and layer 4 holds the atmosphere's
  multiple-scattering function. All depend only on height, the Sun's zenith angle, the scattering gains and the
  ground albedo, so the table is baked when one of those changes (and after a shader reload), never per frame, in
  three dispatches. Linear filtering between rows is exactly the interpolation between 800 m levels; fixed levels
  matter, because colours that step at a different depth on every ray draw rings looking down.
- **Sun colour** (`sunColorAt()`, in the bake): the Rayleigh and Mie columns toward the Sun by the Chapman
  function (`include/atmosphere.glsl`), which handles a grazing path's tangent point exactly, plus ozone: a layer
  from 15 to 35 km crossed for the path's exact chord (`atmOzoneTau()`); its Chappuis band turns twilight cloud
  pink rather than orange. The clouds' Rayleigh has its own gain, "Cloud sunlight Rayleigh" (0.65 × physical),
  separate from the sky's.
- **Earth's shadow.** `smoothstep(horizon ± 0.004, sun elevation)` at the sample itself.
- **Solar eclipse.** × `eclipseSunVis()`, the share of the Sun's disc visible from the sample (see
  [Moon and eclipses](../moon-and-eclipses.md)).
- **Terrain shadow.** When the Sun's elevation at the sample is below ~20 deg (`sunUp < 0.34`), `keyCol` is multiplied
  by `cv2TerrSunT(rel)` (the terrain Sun-horizon map, active while the Sun is up at the eye, below 60 km, and terrain
  is in reach), keeping clouds behind mountain ridges in shadow at sunrise and sunset without taxing high-Sun views.
  Moonlight is not shadowed by terrain.
- **Clouds beyond the light march** shadow the sample through the
  [Sun transmittance volume](#the-suns-shadow-beyond-the-light-march).
- **Rain near the eye** additionally takes `mix(1, sunCloudT, e^(−t/100 km))`, the eye's own Sun
  transmittance through cloud ([Weather](weather.md#the-sun-behind-clouds)), so a shaft's sharp forward lobe
  does not draw the Sun's disc under a storm that hides it.

### The light march

`lightAmbOD()` holds the shader's **only** lighting call of `cv2Field()` and does five jobs in one loop (each
extra call site inlines another copy of the whole field, roughly 60 KB of GPU code):

| Index | Sample | Accumulates |
|---|---|---|
| 0 … nL−1 | **equal** steps toward the light, summing to "Light march" (1000 m), each jittered over its whole step at its own offset; the first two read eroded detail (self-shadowed lumps), the rest mean erosion, or the clipmap's moments | optical depth, ice × \(1 - 0.8\,\text{thin}\), mid layer × "Mid layer shadow" |
| nL | one far sample, jittered between 1.2 and 2.0 × the march length: the far side of a tall tower | \( \sigma \times 0.8\,L \) |
| nL + 1 | a probe 250 m straight up (skipped stochastically past 250–500 m footprints) | `sigUp`, for the sky light |
| nL + 2 … nL + 4 | three jittered steps (`100, 200, 300 m`, total `kBvNearM` = 600 m) along the mean Reflect-beam direction, night only | beam optical depth |
| nL + 5, nL + 6 | two steps **away** from the light: over a quarter of "Multi-scatter reach away from light" (280 m), then the rest, jittered ±450 m vertically and ±300 m across the light | optical depth on the light's far side, for the [diffuse field](#scattering-the-key-light) |

nL is "Light steps" (7). **Why equal steps.** A sample whose `exp(−τ)` is either about 1 (a gap) or about 0
(a cloud) is all-or-nothing, and the temporal history converges on the *mean* of `exp(−τ)`, which is far brighter
than `exp(−mean τ)` (Jensen's inequality). Long far steps of a geometric series are exactly such single samples
standing for kilometres: under a low Sun the clouds in another cloud's shadow come out tens of levels too
bright. Equal steps give the same field reads the least variance at the same cost. The far sample is jittered over
the interval it stands for: at a fixed distance it lands inside or under a flat anvil base depending on the
sample's height alone, and a storm seen edge-on from near that height shows a straight lit / shadowed band.

**Orographic lenses** (`f.deck < -0.5`): because `gCv2Oro` is computed once at the main view sample (not inside
`lightAmbOD()`, to stay within the register budget), a lens sample supplements `od` with its own optical path to
`topH` along the light and uses its own path to `topH` for `odBk`.

**Sampling footprint.** Every light sample reads the field at the view sample's footprint, or at "Light march
footprint (x length)" × the march length if that is larger (0 by default: point samples). A coarse footprint
hides grain but does not conserve a cumulus's optical depth, so a backlit cloud loses its self-shadow and reads
flat. The footprint must be one value for every call of `lightAmbOD()`; a per-step footprint pushes the march
over its register budget.

**Steps merged in pairs.** Where the view sample's footprint exceeds about twice the first step of a 1.6
geometric series over the march (\( 2 \cdot 0.6\,L / (1.6^{n_L} - 1) \), about 46 m at the defaults), two light
steps would resample the same mip texels, so one sample stands for each pair: seven steps become four samples of
the same lengths. Views from altitude gain about a fifth of their march time; a sample seen at a finer footprint
keeps every step.

**Light LOD** ("Light LOD footprint (m)", 0 = off, the default): where the ray's transmittance is below 0.5, the
footprint exceeds the setting, or the sample is rain, the middle steps collapse into one, two steps over the
same length. It is ignored for a light march longer than 3 km, where its second step would be one point sample
for kilometres: grainy, and brighter than the full march.

**Ice samples** skip the light march entirely and use \( \tau = \sigma \times 400 \) m.

**Faint samples.** A sunlit, non-ice sample whose optical depth over the light march's length is under 0.2
(`CV2_FAINT_OD`, \( \sigma < \) 2e-4 /m at the default length: haze) takes no light march and no sky probe,
unless beams light it. Its Sun shadow is the Sun transmittance volume read at the sample itself, and it takes none
of the diffuse field: with no optical depth toward the light it would read as the lit face of a thick slab, and
haze under cumulus would glow. Inside a layer of haze, where most samples are faint, this is most of the march's
lighting work.

**Decks at grazing light.** A deck lit at a low angle is shadowed by the rest of the deck, tens of km away, far
beyond the light march. The optical depth is raised to at least half of
\( \text{deck}\cdot\sigma\,\big((h_\text{top} - h)/\max(\hat u \cdot \hat l, 0.03) - 2L\big)_+ \): only the
path **beyond** what the light march already read (the deck's nominal top sits hundreds of metres above a lumpy
top's real surface, and the whole path at a 4 deg Sun would be kilometres of cloud). Without the term the band
along the terminator glows red from orbit. The mid layer's share leaves the term to the Sun transmittance volume.

### The Sun's shadow beyond the light march

A sample's light march reaches about 2L toward the Sun (the steps and the far sample). Beyond that, the
**transmittance volume** (Sun transmittance volume, `cv2Stv`) gives the shadow of every other cloud. It is the
clouds' primary long-range shadow: the key light of cloud samples, the fog and dust march, the ground under the
clouds (`cloud_march.comp`), the god rays in the air ([Atmosphere and sky](../atmosphere-and-sky.md)), and the
plumes and smoke in the volumetric composite ([Launch visuals](../launch-visuals.md)) all read it.

- **Rays.** 4 nested levels of 128 × 128 parallel rays toward the key light, on two axes across its direction
  (`cv2SunGridAxes()`: a horizontal one and the other; the lightning pass writes them every frame). Their spacing is
  "Sun shadow cell (m)" (250) × 1, 4, 16 and 64 (250 m to 16 km), and a level reaches 48 to 56 cells from its
  window's centre (about 14 km to 900 km). The window is centred on the eye, or, from above mid-shell, on the point
  under the eye at mid-shell: centred on an eye in orbit, the clouds below would lie hundreds of km off the window
  across a low Sun.
- **Knots by height, under a high light.** Each ray holds the transmittance **beyond** its point at 48 heights, from sea
  level to 1 km above the shell's top, on its lightward branch: the point at height h is at
  \( s = s_C + \sqrt{(R + h)^2 - c_L^2} \) along the ray (\(s_C\), \(c_L\) the ray's closest approach to the
  Earth's centre, written cancellation-free). A level therefore covers every point within its reach across the light
  at any distance along it; a point on the far side of its ray's lowest point reads the lowest knot.
- **Knots along the ray, under a low light** ("Low Sun cloud shadows", `low_sun_shadow`, 1; `cv2StvAlong()`). Heights
  390 m apart are 390 m / sin(elevation) apart along the ray: 22 km at 1 deg, and the clouds on that stretch would cast
  no shadow, which lights undersides and flanks behind a storm red. So below about 22.7, 5.5 and 1.4 deg levels 0, 1 and 2
  keep their 48 knots at equal distances along the ray instead: 1, 4 and 16 km apart. Across the ray the second axis is
  then nearly the vertical, with cells of 125, 250 and 500 m. Past the last knot the bake goes on to the shell's top in
  128, 64 and 32 reads, each 2 to 3 percent of the way on, so clouds beyond the window still count. Each level changes over
  at the angle where both ways place its knots equally far apart, with half a degree of hysteresis, and refills while the
  next level out stands in; at any other angle the change shows. After a jump level 2 is baked whole over the first two
  frames and stands in for the finer ones.
- **Lookup** (`cv2StvT()`). The four rays around a point, bilinear, at two knots; the finest level that reaches the
  point, blended into the next over its edge (48 to 56 cells), read from the finest level out and stopped once the
  finer levels cover the point; lit beyond the coarsest. With the light within about 3 to 5 deg of the horizon the levels
  disagree, since a coarser one lets more light through a sheet, so each hands over to the next across most of its window (20
  to 56 cells); blended over the last eighth, the difference is a straight dark edge across a hurricane's shield. A cloud
  sample reads the volume where its own light march ends
  (\(2L\) toward the light, 0 for a faint or rain-alone sample), plus half a knot (up, or toward the light when the
  knots lie along the ray), since a knot holds the sample's own cloud; thin ice reads it at the middle of its layer,
  because at a grazing Sun one jittered height inside it speckles. When a ray starts *inside* a cloud (`Tent` interior, never rain alone below a base), the share of `tauS`
  belonging to the sample's own cloud reaches it as diffuse transmission \( 1 / (1 + 0.11\,\tau_\text{own}) \)
  weighted by the Sun's flux on the cloud top, \( f_\mu = \min(\mu_0(2 + 3\mu_0)\cdot 0.375,\, 1) \) (1 above
  ~42 deg, 0.013 at +1 deg), keeping storm undersides dark at sunrise while avoiding black interiors at midday.
- **Bake** (`cloud_v2_lightning.comp`). From the top of the shell down each ray, in steps of about two cells
  growing by 1.2 percent of the distance from the eye (a far blocker's shadow is no sharper than the Sun's disc
  makes it), at most 4 per knot interval, the field read fine (at max(150 m, a quarter cell)) whatever the level: a
  coarse read of the thresholded field loses a cloud's optical depth. Thin ice counts as in the light march, the mid
  layer at "Mid layer shadow", and rain at **100 percent** of its extinction. Each ray is two sub-rays at jittered
  points of its cell (four on a leading edge), its 48 knots split over 8 threads joined by a prefix sum of their
  optical depths. With knots along the ray a bake is one sub-ray, two while the level catches up. The bake holds
  clouds only, no Earth: every reader has its own horizon.
- **Who takes the low-light shadow.** Clouds, rain, the ground and the sea read the knots along the ray in full. The sunlit
  air (`low_sun_haze`, 0) and the high ice (`low_sun_ice`, 0) do not: the ice keeps an estimate of its own (next
  section), because the volume counts all light that meets a crystal as lost while ice scatters most of it forward.
- **Night key** (`clouds_v2.night_volume`, default `1`). While the Sun is above −5.7 deg at the eye (`sinE > -0.1`),
  the volume holds the Sun; below −5.7 deg, it switches to the brighter of the Moon and the Betelgeuse supernova (when its
  horizon-gated brightness exceeds 1 percent of the full Moon, never an averaged direction). Moonlit clouds get far
  cloud shadows, ground shadows (where the Sun is below that ground's horizon), and the faint/rain no-light-march
  shortcuts. Sun-lit consumers (god rays, fog, sea reflection, plumes) read only the Sun flag (`stvH.z`), so they
  never take a Moon shadow.

**Riding with the clouds.** Each level's lattice coordinate is integrated on the CPU from the eye's motion relative
to the clouds (the drift turned out, as the resolve's reprojection does), in double precision, and the rays are
stored toroidally, so a ray keeps its slot while the eye flies and a bake rounds old still stands where its clouds
are. A value records which of 8 wraps of its slot it was baked for (the eye's coordinate goes to the GPU modulo
1024 cells); a slot that changed hands reads as invalid until it is rebaked, and the next level out stands in.

**Running means.** A ray's stored value is the mean of its jittered bakes (1, 1/2, 1/3, then a floor), stored as
10 bits with stochastic rounding. The floor follows how far sim time moves the clouds in one level-0 round: 1/32
with time still or at 1×, up to 1/4 under warp. At a fixed 1/4 the stored shadow keeps a bake's noise for ever: the
ground under an overcast wanders by a few levels and cumulus shadows shimmer with time paused. When the clouds change
while the clock stands, the means start over, so a paused view looks the same whatever the way to it.

**Schedule and time-lapse.** The lightning pass is 113 workgroups: the flash list and the probes at the eye, the
rain map, the volume, and the cloud over the ground (below). The volume's level 0 bakes 512 rays a frame (every ray
in 32 frames), levels 1–3 256 (64 frames); while the eye moves, level 0 takes the window's leading edge first, and
while levels 0 and 1 catch up (moving more than half a level-0 cell a frame, the 128 frames after, and the first 64
frames of a fill) a second set of workgroups bakes them four times faster (disabled on Low preset). A level starting
to fill is cleared first and weighted in over 16 (level 0) or 32 frames. Time running never switches the volume off
up to 600 s of sim time per frame (past 600 s per frame, screen history drops and the volume is off); only a **clock
jump** (non-warped step past `history_time_jump_s` 30 s, past `sun_volume_max_step_s` 1 s, and more than 4× the
previous frame's jump; or switching between Sun and night key) restarts it. Recreating the screen images (an HQ
photo, a render-scale step) or changing the march rate does not reset it, because it lives in the clouds' space.

Against a brute-force reference (the march compiled with `-DCV2_SUN_REF`, the field marched to the shell's top in
100 m + 1 % steps), a cumulus field under a storm is within about 2.4 display levels on average. An eye-centred
lattice of 128 rays cannot resolve a far shadow's edge sharply: shadows 100 km or more away are soft. At sunset, against the
same reference, the knots along the ray remove 68 to 97 percent of the false red that height knots leave in cloud behind a
storm, and keep at least 93 percent of the golden light on sunlit cumulus. They cost about 0.4 ms at 2560 × 1369. What
stays too bright is the sea under a deck with the Sun just below the horizon, and flanks that face the Sun keep up to a
third of the false red.

### The high ice's own shadow

Cirrus is too thin to shade itself when the Sun is high. Below a Sun of about 17 deg (sine 0.3) the light crosses the layer
at a slant on a round Earth: tens of kilometres of ice at the horizon, and below the horizon the path sinks out of the layer
and crosses it a second time. `cv2HighSelfSun()` ("Cirrus self-shadow", `clouds.cirrus_self_shadow`, 1) dims the key light on
thin ice by that path times the layer's **mean** extinction at the near and the far crossing, read from the layer's regime.
The sample's own density along the path would draw speckle. The depth counts at 0.4, since ice scatters mostly forward.
Without the term a streak's far end is as orange as the end nearest the Sun. The march, the far layer and the water's
reflection share it.

### The cloud over the ground

The same pass bakes a map of the cloud over the ground round the eye (`cv2Vt`, `cv2VtUp`; on with "Ground light
under cloud"): 5 nested levels of 32 × 32 cells, 1 km × 4^level (1 to 256 km), on a gnomonic plane at an anchor. The
cells are fixed on that plane and the window of 32 × 32 round the eye's cell is stored toroidally, so flying moves
the window by whole cells and only the cells entering it start again; the anchor follows the eye only past about
500 km (level 0) to 2000 km. One level is baked a frame from sea level to 14 km in 20 steps crowded low, with the
cloud field read at `clamp(cell / 8, 100 m, 500 m)` (ice at 20 percent) so every level agrees on the mean cloud
optical depth; levels 0–1 take 2 jittered vertical columns per visit and levels 2–4 (16–256 km cells) take 4. Each
column's values are averaged, then kept as a running mean over visits (1, 1/2, 1/3, then 0.15), per slot with a
stamp:

| Map | Per cell |
|---|---|
| `cv2Vt` | x the sky light's diffuse transmission \( 1/(1 + 0.11\,\tau) \); y the Sun scattered down through the cloud, \( (1/2 + 3\mu/4)\,T_d - e^{-\tau/\mu} \); z the vertical \( \tau \); w the direct beam's transmission \( e^{-\tau/\mu} \) |
| `cv2VtUp` | the sky light's diffuse transmission through the cloud above 1, 2.5, 5 and 9 km |

They are means of the columns, not the transmission of a mean column: scattered cumulus is gaps and thick cloud, not
a uniform thin sheet that turns most of the Sun into diffuse light. Lookups (`cv2VtAt4()`, `cv2VtUpCell()`) take the
finest level that holds the point, bilinear, blended into the next over its outer 3 cells, clear sky past the last.
The sky pass lights the ground under cloud from it ([Terrain](../terrain.md)); the march reads it for the deck above
a sample ([Sky light](#sky-light)) and for the light from below ([Light from below](#light-from-below)). It costs
about 0.1–0.15 ms.

### Scattering the key light

\[
S_\text{key} = C_\text{key}\;\big(p_{SS}\,e^{-\tau} + p_\text{silver}\,e^{-0.3\tau} + k_\text{ms}\,J\,b_\text{ms}\big)
\]

\( p_{SS} \) is blended toward the ice phase by `thin` and toward the rain phase by `rain`; \( b_\text{ms} \) is the
type's brightness, dimmed toward the base by the lobe occlusion (below). The multiple-scattering term \(J\) has two
models ("Multi-scatter model").

**The diffuse field (model 1, the default).** Most of a cloud's light has scattered many times; it builds up deep in
a cloud and leaks out of every face, so thick cores are bright and wisps and the parts near a surface are dark.
`cv2DiffuseField()` takes it as the diffuse field of a conservative **delta-Eddington slab** along the light: its
optical depth toward the light \( \tau_T \) is the light march's, and its depth away from the light \( \tau_B \) comes
from the two jittered field reads away from the light (combined through the gamma model over `ms_back_m`, 280 m,
and floored by the column's own path to the base under a high Sun, `smoothstep(0.3, 0.7, u·l)`), blended smoothly
over pixel footprints from 150 to 225 m into the capped column path to the base (also used beyond 225 m, when `T <= 0.1`,
and for orographic lenses `f.deck < -0.5`). Delta scaling moves the droplets' forward peak (\( f = g^2 \), where \(g\)
is the droplet phase's mean cosine when `droplet_phase` is 1, or "Multi-scatter droplet g", `0.52`, when 0) into the
direct beam: \( t = (1 - f)\tau_T \), \( t^* = t + (1 - f)\tau_B \), \( g' = g/(1 + g) \). The Eddington solution
\( I = I_0 + \mu I_1 \) with Marshak boundaries, in units of \( F/4\pi \), is

\[
C_1 = \frac{5 - e^{-t^*}}{(1 - g')\,t^* + 4/3},\qquad
I_1 = C_1 - 3e^{-t},\qquad
I_0 = 5 - \tfrac{2}{3}C_1 - (1 - g')\,C_1\,t - 3e^{-t}
\]

Toward the eye, with \( \mu \) the cosine between the view and the light,

\[
J = 1.6\,\Big[\big(I_0 + 0.3\,g\,\mu\,I_1\big)_+ + \text{beamX}\,(1 - f)\,(1 + 3g'\mu)_+\,\big(e^{-t} - e^{-\tau_T}\big)_+\Big]\,e^{-k_\text{side}\,t}\,h_V
\]

The second term (`beamX = 1` when `droplet_phase` is 0; `0` when `droplet_phase` is 1, where `cv2MicroOrders()`
supplies the low orders directly) is the light the forward peak carried past the unscattered beam, scattered once more.
Three factors correct a slab for a finite 3D cloud: the 0.3 (the field is nearly isotropic), \( e^{-k_\text{side} t} \)
("Multi-scatter side escape", `ms_side_escape`, `0.33`: light escapes sideways out of lobed clouds before reaching the
shaded base), and \( h_V = 1 - e^{-(1 - f)x} \), the leak through the face the eye looks at, with \(x\) the view's
optical depth **into the cloud the ray is in now** (reset at every empty step, so the next lobe's face is not read
as interior), averaged over the sample's step (a cloud's first sample is often several optical depths thick). They
were fitted to path-traced references (`tools/cloud_ms_reference.py`, `tools/cloud_micro_reference.py`).
\( k_\text{ms} \) is "Multi-scatter diffuse strength" (`ms_diffuse_gain`, `1.4`) when `droplet_phase` is 0, or
`droplet_ms_gain` (`2.4`) × `tCh / (tCh + 2)` when `droplet_phase` is 1. Thin ice keeps the octave model; a faint
sample takes none.

**The forward peak along the Sun's line.** Within 5 deg of the Sun (`kCv2FwdCos` = 0.9962; the Sun as key light,
the droplet phase and the diffuse-field model on) the single scattering is the Mie table's diffraction peak:
400–1300 at 1.2–1.5 deg against 1–8 away from the Sun. A far cloud's view step is kilometres long and a pixel
metres wide (3.6 km against 6 m at 300 km through a 1.2 deg field), so one jittered point of the step decides
whether the pixel takes the peak. A step the march counts as opaque whose light reads happen to be clear, the
sunward skin of a lump, arrives at the full peak a few visits in a hundred, and a still history turns such rare
bright samples into a stipple that does not converge. So the march averages the peak over positions it already
has. A light read at distance \(s\) along the Sun's line lies \(s \sin\theta\) off the view ray; a read within
`kCv2FwdPix` (4) pixels of the ray is treated as another position of the same view step, carrying its own
extinction (the step's opacity there) and the reads beyond it (its shadow), at no extra field read. A read past the
step's own length does not count: in cloud a few to tens of km away the steps are short, and reads beyond them lie in
the cloud behind, whose lit side the sample hides. The mean is used alone within 3.5 deg of the Sun (`kCv2FwdCosIn`)
and fades into the sample's own light by 5 deg, so the cone has no edge; with a hard end and no length limit it is a
bright disc of 5 deg over the clouds around a low Sun. The sample's
\(e^{-\tau}\) and the Poisson weights of its low orders (`cv2MicroOrdersQ()`) become the mean over the sample and
those positions. Each position counts for at most `CV2_FWD_LONE` (20) × (1 + `CV2_FWD_RISE` (8) × the share of
the positions that are lit), in units of the phase: one lit position among dark ones is held to the phase's value
5 deg out, where the cone ends, while a veil lit at every position keeps up to 180. Positions that would run no
light march of their own (thin ice, faint cloud, rain under a base) count as dark. Past the cone, by moonlight,
or where no read lies within 4 pixels of the ray (cloud within a few km), a sample takes the peak at its own
position. Both alternatives lose more: capping the phase at 20 costs about 15 percent of a backlit region's
brightness, and an unlimited mean brightens it by about a quarter, because more, smaller jumps then pass the
resolve's [deposit limit](temporal.md#blending-and-age). The term adds no measurable cost.

**Octaves (model 0).** \( J = p_{MS} \sum_{k=1}^{n} b^k e^{-a^k \tau} \) (Wrenninge): each octave sees a fraction
\(a\) ("Multi-scatter reach", 0.13) of the optical depth and contributes a fraction \(b\) ("Multi-scatter
strength", 0.34), over \(n\) "Multi-scatter octaves" (4). The octaves know only the depth toward the light, so every
sunlit sample, a 50 m wisp or a 5 km tower, takes the same multiple scattering, and thin cloud comes out several
times too bright. In this model the "powder" factor \( 1 - k\,e^{-300\sigma}(0.5 - 0.5\cos\theta) \)
(\(k\) = "Powder", 0.23) darkens thin edges seen away from the light.

### Sky light

The ambient is the **diffuse** transmission of the cloud above the sample (two-stream, conservative
scattering, g about 0.85), plus light from below:

```text
τ_up   = max(σ_up · 250 m, 0.6 σ (topH − h))
ambVis = mix(0.7, 1, hf) / (1 + 0.11 τ_up) · mix(1, e^(−150σ), 0.3)
ambLow = 0.35 (1 − hf) · (0.3 + 0.7 / (1 + 0.11 τ_up))
```

A straight-line Beer's law, \( e^{-\sigma_\text{up} \cdot 250\,\text{m}} \), is near 0 inside cumulus and would
turn every large cloud's lower part a flat dark grey.

- **Hue through cloud.** "Sky light keeps its colour" (`sky_light_hue`, default `0.7`) blends between neutralised
  diffuse sky light `1 / (1 + 0.11 τ_up)` (at 0) and full sky hue preservation (at 1; cloud scattering is neutral
  grey, so sky light diffused through cloud retains its blue tint on shaded faces while sunlight carries the white
  interior diffuse field).
- **The hemispheres** ("Sky light model" 1, the default). The incoming light is the mean radiance of the upper
  hemisphere through \( \text{ambVis} \) and of the lower hemisphere through \( \text{ambLow}/0.35 \), each × 0.5
  (half the sphere a sample scatters from) × "Sky light on clouds (x physical)" (`2.3`). The table's layers 2 and 3
  hold them at the sample's height and Sun angle: the upper hemisphere from 8 rings of equal solid angle × 12
  azimuths of single plus multiple scattering, the lower one the air below the horizon plus the ground lit by the
  sky ("Ground albedo (sky light)", `0.19`; the Sun-lit ground is the light from below, next section). The multiple
  scattering is Hillaire's function \( \Psi = L_2/(1 - f_\text{ms}) \) (EGSR 2020), baked in the table's layer 4 over
  64 directions; the sky pass uses the same function ([Atmosphere and sky](../atmosphere-and-sky.md)). Twilight and
  dusk need no terms of their own: the whole dome's light is in the table.
- **The sky behind the cloud.** What is described so far has no view direction; the sky's light that comes *through* a
  cloud toward the eye has one, and replaces part of it ([next section](#the-skys-light-through-a-cloud)).
- **The deck above** (with "Ground light under cloud"). The probe and the column estimate see only the sample's own
  cloud, not a deck kilometres above it. The cloud-over-the-ground map's transmission above the sample's own top
  (`cv2VtUpH(..., max(f.topH, p.h))`; above its own height for rain, whose column's top steps where a recorded storm's
  columns end) is turned into an optical depth:
  \( \tau_D = \max\big((1/T_\text{map} - 1)/0.11,\, 0\big) \). Both hemispheres then take the deck's diffuse
  transmission, and the sunlight it scatters down,
  \( 2\mu\,\big(\min((1/2 + 3\mu/4)\,T_D, 1) - e^{-\tau_D/\mu}\big)_+ \times \) the Sun's colour (gated by
  `eclipseSunVis()` during a solar eclipse), lights the sample from above (and × the ground albedo from below).
  Cumulus under an overcast is neutral grey rather than lit by a clear blue sky. Under a deep cloud (optical depth from 10 to
  40) the light has a floor: `CV2_DECK_SIDE` (0.85) of the open sky's, taken 85 percent of the way to grey. It is the light of
  the storm's own base, which looks out to the side; without it the low deck under a storm lies navy blue beneath a pale base.
  Rain and the storm's own cloud do not take the floor. The term costs about 0.3–0.4 ms of cloud march.
- **The zenith model** (0): \( L_\text{zenith} \) (layer 1, a 12-step single-scattering integral up the vertical)
  × "Sky ambient" (1.5) × (1 + "Twilight sky light" (0) × a twilight window), faded over the Sun's first ~5 deg
  below the sample's horizon so a cloud is never brighter than the sky drawn around it; from below 30 percent of its
  hue. It undercounts the dome by a different share at every Sun elevation.
- **Night.** The moonlit sky (a share of the Moon) and the moonless night sky (the terrain's "Night sky light" plus
  host-integrated `cloud.auroraLight.rgb` on the moonlit-sky scale, ungated, so night clouds are never black against
  the airglow or aurora) are added in both models.
- **Eclipse.** A solar eclipse multiplies every sky term by `eclipseSkyLight()`.
- **Lobe occlusion** ("Lobe occlusion (sky light)", 0): the ambient is scaled by
  \( 1 - k\,\text{clamp}(-4\,\text{lobes}, -0.6, 1) \), the lobe noise's own value at the sample: darker in the
  creases between lobes, brighter on their tips, mean about 1, at no extra field read. Toward the base it dims the
  multiple-scattered sunlight too, or the creases would keep the Sun's colour and the lobes the sky's.

Ice samples skip the transmission terms.

### The sky's light through a cloud

Cloud scatters light mostly forward, so a thin edge shows the sky *behind* it, a little blurred. An ambient that is one
colour times one brightness, whatever way the eye looks, draws that edge as a pale grey outline instead. For a view ray
of optical depth \(\tau\), three shares of the sky's light reach the eye ("Sky light through thin cloud",
`sky_light_through`, 1; `cv2SkyThru()`):

- \( e^{-\tau} \) passes straight through, which is the composite's own transmittance;
- \( g(\tau) - e^{-\tau} \) arrives scattered forward: the sky about the view ray, blurred by a Henyey-Greenstein lobe of
  0.85 at a thin edge to 0.4 in a thick one (`cv2SkyBehind()`);
- \( 1 - g(\tau) \) is the hemispheres' ambient of the last section,

\[
g(\tau) = e^{-\tau} + \frac{e^{-0.04\,\tau} - e^{-\tau}}{0.96}\; e^{-(\tau/18)^2}
\]

fitted to path-traced clouds (`tools/cloud_sky_reference.py`: relative rms error 0.28, against 0.60 for the ambient alone).
The blurred sky is 24 more layers of the Sun / sky table, by direction and azimuth from the Sun. They hold a clear sky, so
the mean light of the high ice at that place is mixed in by its cover; without it, edges at sunset stand in a sky too blue.
By night the light behind is the moonlit sky and the city's dome.

**How deep the cloud is.** \(g\) needs the ray's whole depth, and the walk stops at 1 percent transmittance (\(\tau\) 4.6).
"Sky light by cloud depth" (`sky_light_depth`, 1) reads the rest ahead: five steps, each twice the last, 7.75 km in all,
each one cell of the [density clipmap](#the-density-clipmap)'s mean extinction. The cell is picked by chance from the 27 around
the point with its quadratic B-spline weight, so the history averages to a smooth interpolation at one read a step. Past
the clipmap's reach the coarse field is read. Four more stretches, out to 72 km, read the coarse
cloud-over-the-ground map, so a cloud standing before a storm is as dark in its body as along its edge. A depth guessed from
one look ahead comes to a third to a half of the true one and leaves a pale rim inside every outline.

Limits that keep the term to where it holds: it fades out where a pixel spans 120 to 350 m on the cloud, so views from orbit
have none of it; under a deck, and along a thick deck near the level, the ambient stands, since the table is a clear sky;
a hemisphere's share is capped near the light that actually arrives.

**Rain takes no part.** Rain is extinction too, and counted as thin cloud it would pass on what stands behind it scattered
as well as straight, so that distant clouds shine through a shower. The walk sums the ray's rain depth separately, and \(g\)
is taken over the cloud's depth alone, behind \( e^{-\tau_\text{rain}} \).

A faint pale outline remains where a neutral cloud stands before blue sky: the low clouds beside the edge are not part of
the light behind it.

!!! warning "Invariant"
    The term divides by the ray's opacity, which is exactly 0 on a ray that met only a trace of cloud. Rays under 1e-4 of
    opacity skip it. The resolve reads a NaN as clear sky and drops the fog and haze composited on the same ray with it, so
    any new division by the opacity needs the same limit.

### The side a tower shows the eye

The ambient reaches a sample down through the cloud over it, up to 10 km of it in a storm, and the bounce from below dies
with height. A tower's wall, though, sees half the sky sideways, and the ground. In path-traced towers
(`tools/cloud_tower_reference.py`) a shaded flank has about 40 percent of its lit side's light, nearly all of it sky and
ground. So the sky, the lower hemisphere and the sunlit ground also enter through the face the eye looks at
(`cv2FaceOpen()`): `CV2_FACE_SKY` (0.75) × the diffuse transmission \(1/(1 + 0.11\,\tau)\) of the depth from the eye ×
the half sphere above or below the horizon. Where an anvil stands out over the face it takes its share of the sky
away, not of the ground. The term applies to a storm object's cloud and to any cloud deeper than 3.5 to 7 km. At the
traced strength (2.2) the shaded flank would be as bright as the sunlit folds and read as one flat sheet.

"Folds in a storm's shaded side" (`storm_flank_folds`, 0) doubles the light and reduces it between the lobes by the cloud
0.5 km out, read from the clipmap. Its code is compiled out at 0 (specialization constant 4), because that read takes the
shading stage from 128 to about 240 registers.

**The Sun through a storm.** A storm also takes the sunlight that has diffused around through its body
(`cv2StormDiffuse()`): \( 6\,S^{1.5} / (1 + 2.4\,S^{1.5}) \) of the key light with \( S = 1/(1 + 0.11\,\tau) \), fitted to
traced cylinders, so tops and edges glow while the deep side keeps the sky's colour. Under a hurricane's shield this light
fades out for a Sun below 20 deg and is gone by 6 deg: the shield itself then stands in the way for hundreds of
kilometres, farther than the term can see.

### Light from below

\[
S_\text{bounce} = C_B\,\max(\hat u\cdot\hat l, 0)\,\operatorname{mix}(0.15, 0.3, k_\text{high})\,\text{(Ground bounce)}\,(1 - hf)^2
\]

with "Ground bounce" 1.8 and \( k_\text{high} \) = smoothstep(4 km, 9 km, height): a high sheet sees cloud tops
(albedo up to 0.3) under it, a low base the ground (0.15). \( C_B \) is the sunlight on what lies under the sample,
not at the sample, which a cloud's own shadow would zero under an anvil:

- With "Ground light under cloud" on, \( C_B \) = the Sun's colour × the map's direct + diffuse Sun on the ground
  (`cv2Vt` w + y), read where the Sun's ray from the ground reaches the sample's height
  (\( h/\tan(\text{elevation}) \) sunward, at most 30 km), so a narrow anvil's own shadow falls aside while a storm's
  walls and its anvil take the same light from below.
- Without the map, \( C_B \) is the key light at the sample plus, from 4 to 9 km up, 0.6 of the difference to the
  unshadowed Sun (a high sheet's view of the ground mostly outside its own shadow).
- By moonlight or in a solar eclipse \( C_B \) is the key light.

High ice also receives the light reflected by the cloud under it, scaled by the coverage there (mip 2): cirrus over
white cloud is lit from below. The coverage is read along the flowed direction the field sample has already
computed (`gCv2FlowD`), so it costs one texture read rather than another evaluation of the eight-wave flow.

### Night: city light and Reflect beams

When the sample is on the night side (`dayness < 0.9`):

- **City light from below** ([Cities](../cities.md#under-clouds)): the night map (`earthNightTex` mip 3, texels
  of about 39 km, read through the cubic B-spline `textureBspline()` so its saturating curve draws no texel grid
  on a deck) under the sample enters the cloud's **base** and climbs through it as direct transmission
  \( e^{-\tau_\text{down}} \) plus the slab's diffuse field (`cv2DiffuseField(tDn, tUp, hV, -dot(dir, up), g, 1.0)`
  × `ms_diffuse_gain`), scaled by `cityBrightness(lum) * cv2.grain.y * (1 - dayness) * kCityUpwellStrength *
  ambientGain` ("City light on clouds") and coloured by `cloud.cityLampTint`, the place's lamp mix seen directly.
  The depth to the base is \( \sigma\,hf\,(h_\text{top} - h)/(1 - hf) \), so bases (\(hf\) near 0) are lit most,
  lit cloud glows through from above, and brightness varies with viewing angle. A storm tower's trunk keeps the
  whole tower's height fraction and stays dark; only the underside of its flared head counts as a base
  ([field](field.md#cumulonimbus-towers)). The light reaching a base has first passed the cloud decks below it
  (`cv2CityUnderT()`, with "Ground light under cloud" on): their diffuse transmission \(1/(1 + 0.11\,\tau)\),
  read from [the cloud over the ground](#the-cloud-over-the-ground) with no extra marching. The \(\tau\) is the
  whole column's less that of the cloud above a point 1.5 km under the base (`kCv2CityGapM`, which keeps the
  cloud's own column out; the map's height knots are 1.5 to 4 km apart). A lit street is a broad source, so a
  high base takes its light from a wide patch: the 1 km cells give way to the 4 km ones as the base rises from 2
  to 6 km. Bases under 1 km are not shaded (part of their own cloud lies below the map's lowest knot, so a low
  deck would shade itself), and the shading eases in up to 2 km. The clouds in the sea's and a mirror's
  reflection (`cloud_v2_searefl.comp`, `cloud_refl.comp`) take the same factor.
- **City skyglow from above.** A cloud near a city is also lit by the glowing air over it, the same
  light-pollution dome the sky pass draws ([Atmosphere and sky](../atmosphere-and-sky.md)). The term is the dome's
  mean radiance over the upper hemisphere at the sample's height \(h\),
  `cityBrightness(lum)` × `kCityDomeUp` × \( e^{-h/H_R} \), with `kCityDomeUp` = 2.67e-3 (the dome's in-scatter
  per metre, 0.758 × 2e-7, × the Rayleigh scale height 7994 m × 2.2, the hemisphere's mean air path in scale
  heights). It is taken like the sky light: half the sphere × "Sky light on clouds (x physical)", through the
  cloud above (`ambVis`), × "City light on clouds", in the scattered dome colour `cloud.cityGlowTint`. Without
  it, thick tops over a city are dark silhouettes against a sky that is mostly dome near the horizon. Over dark
  land the term is the night map's faint base.
- **In photo mode's physical gain set** (`cloud.sensorSkyTint[0].w` = 2, set by `photoSceneApplyGains()`), the
  eye's two terms are off ("City light on clouds" is 0 there; the sensor's own background holds the skyglow) and
  the light from below takes the sensor's linear model in the same place: the night map less its land / ocean
  base (0.006, 0.006, 0.0132) and a 0.0005 floor, × `sensorSkyTint[1].w` (the map's value 1 in sensor units times
  the render's pre-gain) × 0.6 × `cv2.grain.y`, with the eye's base-to-top shading and lamp colour. A thick base
  seen from below returns about 0.6 × the map, and each sample is dimmed by the air in front of it like any
  other cloud light. The far cloud layer does the same (0.6 from below, 0.25 through a top). See
  [Photo mode](../photo-mode.md).
- **Reflect-beam light volume** (`clouds_v2.beam_volume`, default `1`; see
  [Reflectors and beams](../../simulation/reflectors.md)). `cloud_v2_beamvol.comp` bakes the Reflect-Orbital beams'
  light once a frame into up to **4 site boxes** (`kBvSites = 4`), each `128 × 128 × 64` cells covering `±200 km`
  horizontally (asinh-warped via `beam_vol_warp.glsl`: 0.58 km columns at the site to ~10 km at the walls) and
  −2.5 to +15.5 km vertically (281.25 m levels).
  - *Slot allocation.* Lit sites (excluding those below the 60 km shaft horizon) are scored by
    `summed irradiance / (1 + (dist / 150 km)^2)`. A site keeps its slot while among the best 8 unless an unslotted
    top-4 site outscores it by `1.25×` (avoiding slot thrashing). Because slot indices stay fixed, empty slots
    (`bvSites[s].o.w < 0.5`) can precede occupied ones; `bvInBox()` rejects empty slots and slot handovers dispatch
    all `kBvNZ / 4` z-blocks in `kMode 2` instead of the normal half-box per-frame update.
  - *Bake passes.* `kMode 0` bakes the box's cloud extinction; `kMode 1` traces a `20 × 20` ray map per beam through
    the box (halted by terrain elevation and attenuated by `bvAirTransmit()` Rozenberg spherical-Earth airmass and
    `bvAirTint()` Rayleigh reddening); `kMode 2` gathers per-cell irradiance (plane 0 `x` beyond `kBvNearM` = 600 m
    for clouds, `y` total for air/ground/fallbacks; `zw` octahedral shadowed mean direction; plane 1 `x`/`y` per-beam
    air Mie and cloud two-lobe HG sums), applying per-site display compression `bvSiteScale(E_site)` once per site so
    cloud shadows and `bvDisk()` edges (`0.68..1.12 R`, peak `1.40×`) stay linear.
  - *Cloud march.* `beamGather()` sums every box containing the sample (boxes overlap near close sites). `lightAmbOD()`
    marches 3 jittered steps (`100, 200, 300 m` = `kBvNearM`) along the mean direction; `beamFinish()` takes the max of
    that near optical depth, `odVolNear = -log(Efull / Esum)` (preventing `od = 0` dropouts on faint/deep samples),
    and the column floor `odColFloor`, then applies the **droplet phase** (`droplet_phase` 1, Mie peak capped at
    `kCv2MoonMieCap`), ice/snow/rain optics via `cv2IceOptics2()` (sharing texture fetches for thin ice and snow),
    and subtle beam-lit Rayleigh sky fill plus ground bounce, scaled by "Beam light on cloud" (`32`).
- **Flashes on clouds in front of a storm.** The composite keeps one distance a pixel, and on a front cloud's soft edge that
  mean lies in the clear air before the storm, outside every shadow. `lightning.frag` (`boltPlaces()`) therefore lights the
  flash at both clouds' distances, the nearest and the farthest about 7 texels around the pixel, and mixes them by
  the share that gives the pixel's mean. Lit at the mean distance, every front cloud would wear a bright outline.
- **Lightning flashes** (`clouds_v2.lightning_light`, default `1`) and burning rocket engines light clouds in a
  separate full-resolution pass (`lightning.frag`) after the sky TAA rather than inside the march, keeping the march
  at 128 registers and preventing temporal smearing of 35 ms strokes ([Weather](weather.md#lightning)).
  `cloud_v2_flashvol.comp` bakes `32 × 32 × 16` optical-depth volumes out to 24 km for up to 16 nearest emitters
  (at most 4 per frame when new or moved 600 m), and `lightning.frag` shades them with the droplet phase (`r_eff = 10 um`,
  ice above glaciation) and cloud-interior trapping (`<= 40×`). Near terrain ridges, `lightning.frag` (mode 1) weights
  only sky texels in the 2 × 2 half-res block (falling back to neighbouring blocks) and writes `gl_FragDepth` just
  past their ground hit so the full-resolution terrain depth clips flashes cleanly to 1 px silhouettes.

Burning rocket engines and launch-pad floodlights also light cloud, fog and haze at night in that separate
full-screen pass, described in [Launch visuals](../launch-visuals.md).


## Atmospheric optics

Ice halos, arcs, and rainbows are added to the single-scattering phase for the Sun, the Moon, and Reflect beams
(so moon halos and moonbows appear too).

Every Reflect mirror that lights a patch of thin ice makes its own halo and sundogs there, centred on the mirror as the
eye sees it (`beamIceOptics()`), weighted by its light. Halos in snow, rainbows and the corona of water clouds use the
site's mean beam direction.

- **Traced crystal table** ("Ice optics: traced crystal table", `ice_optics_table`, default `1`): `cv2IceOptics()`
  reads `assets/textures/ice_optics.rgba8`, a `244 × 277 × 43 RGBA8` table (`11.6 MB`) ray-traced by
  `tools/make_ice_optics.py` (Monte-Carlo geometric optics with Fresnel reflection and total internal reflection per
  colour channel) across five crystal populations: randomly oriented columns (22 deg halo), compact random crystals
  (46 deg halo), flat plates (sundogs, parhelic circle, circumzenithal arc below 32.2 deg, circumhorizon arc above
  57.8 deg, subsun, subparhelia), singly oriented columns (tangent arcs, circumscribed halo above ~29 deg,
  supralateral/infralateral arcs), and Parry-oriented columns (Parry arcs).
- **Indexing and habit.** The table is indexed by scattering angle (`0..64 deg` at `0.5 deg`, `64..180 deg` at `1 deg`),
  azimuth `phi` (`0..180 deg` at `2 deg`), and light elevation over the **crystals' local horizontal** (`0..20 deg` at
  `1 deg` for smooth subsun/subparhelia interpolation, `22.5..60 deg` at `2.5 deg`, `65..90 deg` at `5 deg`; negative
  elevations mirror `phi` so orbital views above ice decks see subsun and subparhelia). The first ice sample per ray
  sets `cv2IceHabit()` (`x` random columns, `y` plates, `z` well-aligned, `w` compact), weighted by "Ice optics:
  column share" (`ice_optics_columns`, `0.33`) and "Ice optics: Parry share" (`ice_optics_parry`, `0.14`), and scaled
  by `CV2_IO_GAIN = 0.25`.
- **Analytic fallback and bows.** When `ice_optics_table` is `0` or the asset is missing, `cv2IceOpticsAnalytic()`
  provides analytic Snell's-law 22/46 deg halos, sundogs, parhelic circle, and circumzenithal arc. The sun pillar
  (`cv2PillarOptics()`) and primary/secondary rainbows (`cv2RainOptics()`) remain analytic; below about −1 C (500 m
  above ground under the eye, lapsed at 6.5 C/km), rain shafts transition to snow optics (no bow, faint halo,
  sundogs, and pillar). "Optics (halos, rainbows)" (`optics_gain`, `1.1`) scales all optics, and `cv2IceOptics2()`
  fetches table rows once when a beam lights both thin ice and snow shafts.

## Integration and outputs

Each kept sample is taken as constant over its step, with single-scattering albedo 1:

```text
T_step = exp(−σ · stepW);   w = T · (1 − T_step)
L += w · S;   wAcc += w;   dAcc += w · t;   T *= T_step
```

The march records `tHalf`, where \(T\) first falls below 0.5, the first and last cloud contact, and checkpoints
`tq` where \(T\) falls below 0.8, 0.5, 0.2 and 0.05; `cv2TAt()` interpolates the ray's cloud transmittance at any
distance from them for the beam shafts.

**The opacity profile.** Before the fog and dust are added, the ray's first contact, half-opacity point, last
contact, light centroid (`ldA`), and transmittance are written for its 2 × 2 block of the cloud grid (`cv2Profile`,
one `uvec2` per block). `cloud_march.comp` scales the profile to the resolved cloud's opacity and composites each
plume, smoke, and flame Gaussian through the cloud's four depth segments in order, dimming the cloud's light by the
plumes in front of the light centroid so a funnel in a rain shaft or a plume inside a cloud is occluded cleanly by
the cloud in front of it ([Temporal: the post pass](temporal.md#the-post-pass-cloud_marchcomp)).

**Fog and dust** are then marched separately and composited by distance around the clouds' mean depth (see
[Weather](weather.md#fog-dust-and-ice-fog)). From above their band, a ray whose cloud transmittance has fallen
below 0.01 skips that march: nothing beneath an opaque cloud shows, and dust above it is faint seen from above.
By night the fog and dust glow with the city under them in the scattered dome colour (`cloud.cityGlowTint`, the
night map read bilinearly at mip 3 to 4). In photo mode's physical gain set (`cloud.sensorSkyTint[0].w` = 2) their
sky-light term is scaled by \(1 - \text{nightF}\), with nightF 1 once the Sun is about 5.7 deg below the haze's
horizon: the sensor adds its own sky background behind the haze undimmed, so sky light on the haze would count
that light twice. By day and in twilight the haze keeps its sky light, and the eye's view always does.

**Air in front.** Each kept sample's light is attenuated by the curved air column between the eye and that sample
(`cv2AirOD()`, using `atmColumn()` from `atmosphere.glsl` with Rayleigh 8 km and aerosol 1.2 km scale heights).
The march adds no air light: the sky pass adds the air in front up to the split distance `tAirFrontM` and
composites it outside the cloud's attenuation, shadowing that air by the same Sun transmittance volume
([god rays](weather.md#god-rays-and-haze-near-clouds)). To keep the split accurate for limb rays from orbit
(where nearly all air lies near the tangent point), `tAirFrontM` is solved by a 12-step bisection on `cv2AirOD()`
between the eye and the samples' mean distance until the column's transmittance equals the samples' light-weighted
mean transmittance (`aAcc / wAcc`), then the exact 12-step `optDepth()` path from the atmosphere entry adjusts `L`
by the ratio `attn / aSp`. In the sky pass (`sat_sky.frag`), opaque cloud depth (`tCloudOcclude`) for sky samples
behind clouds is computed per texel of the half-res cloud target (joint-bilaterally weighted at surface edges)
rather than from filtered alpha.

The air's **city glow** is split at the same distance, but only for distant cloud: the share of the glow in front
of a cloud is drawn over the cloud by `smoothstep(lo, hi, tAirFrontM)`, with (lo, hi) = (3 km, 25 km) for an eye
below 5 km, rising to (40 km, 150 km) from 20 km up. A near cloud takes none of it, since the glow is a
horizon-band effect; a ramp that started much farther out would leave clouds some 35 km away as dark caps against
the glowing sky behind them. The split uses the opacity-weighted `tAirFrontM`, never the nearest of the four
gathered texels, which one faint near wisp would snap to a few km. The glow itself is on
[Atmosphere and sky](../atmosphere-and-sky.md).

| Output | Format | Contents |
|---|---|---|
| colour | RGBA16F | rgb: attenuated cloud radiance + beam shafts; a: transmittance \(T\) |
| depth | RG32F | x: transmittance-weighted mean distance (0 = no cloud; the 3D site distance on a ray with only a shaft); y: `tHalf` if \(T < 0.1\), else −1 |
| opacity profile | `uvec2` per 2 × 2 block | first contact, half opacity, last contact, light centroid, transmittance |

At sparse rate the march writes the quarter-size top-left of the colour and depth images; at full rate, every
pixel of the grid. The signed-kilometre occlusion alpha the rest of the frame reads is made later by
`cloud_march.comp` ([Temporal](temporal.md#the-post-pass-cloud_marchcomp)).

## Beam shafts

A Reflect beam is visible in clear air only by what scatters it: a little by air, far more by aerosol, so a shaft
glows low down and in hazy air and fades above about 15 km.

- **Shaft volume** (`cloud_v2_beamvol.comp` `kMode 3`, `bvShaftTex`): a `320 × 180 × 64` log-spaced screen-depth
  volume spanning the active beam boxes' depth range (`bvShT0()` to `bvShT1()`). Each texel stores the beams'
  clear-air scattered light integrated to the slice's **far** end in RGB (stepping up to 16 times per slice inside
  boxes and adding upper-air columns from `15.5` to `60 km` narrowed by `1 / fCone^2`; a site without a box
  contributes its merged cluster lights from 15.5 km up, feathered in over 15.5 to 21.5 km) and the slice's light
  centroid as a fraction of its length in alpha.
- **Sub-slice lookup** (`bvShaftAt()`): reads the two slice ends around depth `t` (without hardware depth filtering)
  and reconstructs the intra-slice integral via a power law \( x^p \) matching the alpha centroid (avoiding
  distance-slice banding on descending rays).
- **Cloud occlusion and depth** (`beamShafts()`): evaluates `bvShaftAt()` at the ray's cloud transmittance
  checkpoints `tq` up to `tScene`, weighted by the transmittance bands between them, and outputs `tShaft`, the
  true 3D distance along the ray to the nearest illuminated site, so `cloud_v2_resolve.comp` reprojects cloudless
  columns at the right parallax.

"Beam shafts" (1.0) scales them; at 0 the beams are drawn instead as the per-pixel pointing-ray lines in
`cloud_march.comp`. With shafts on, those lines remain as each beam's faint companion streak ("Beam lines (per
beam)", 0.25).

## Design constraints

!!! warning "Invariant: the register cliff"
    On NVIDIA each stage of this shader compiles either to 128 registers or to 200–255, and the high-register regime is
    20 to 60 percent **slower**. All three stages run at 128, and trivial edits can flip one (the one-shader march sits at
    255 whatever is done): a second blue-noise read live across the
    loop, the adaptive-tile vote inside the march, a one-line debug-view exemption, any new `CV2Field` member, a
    second weather read for the far fraction, a per-step light footprint, hoisting a light step's length into a
    variable, clearing `gCv2CycD` across `lightAmbOD()`, gating deep light on the night volume, a clipmap read in the
    shading, sums kept over the samples to mix afterwards, or the Sun's height taken at the sample instead of the eye.
    Check the register count (harness `shaders reload`, see
    [Automation harness](../../development/harness.md)) before timing a variant, and A/B variants in one running
    app; run-to-run noise is 5 to 10 percent. Edits inside `cv2ColumnSigma()` flip it most readily; edits in the
    march file mostly do not.

!!! warning "Invariant: code size"
    `cv2Field()` is inlined at every call site. There are exactly two active call sites: the view sample (coarse and
    fine share it) and `lightAmbOD()`. The small fixed loops carry
    `[[dont_unroll]]`. Code merely present costs, even never run, so what a frame does not need is compiled out through
    specialization constants: constant 4 holds the storm type, the flank folds and the thin storm ice. A smaller workgroup that forces fewer registers spills and is slower; marking the
    field functions `DontInline` in the SPIR-V is honoured by the driver and is three to four times slower. A cost
    probe that duplicates a function call is superlinear for the same reason: measure a loop by running it twice
    inside its function.

- **Workgroup size** is a specialisation constant (default 16 × 16) because it bounds the registers a thread may
  have. The adaptive rate, the smooth tiles and the tile light cull assume 16 × 16.
- The rate, eye height and per-sample lighting are per ray, so the march has no cross-pixel state except the
  tile's light list.
- **Measured** (RTX 3070 Ti): the march's times are in the table under
  [Three stages over one buffer](#three-stages-over-one-buffer). The
  diffuse field adds 0.1 to 0.8 ms over the octave model, the deck lookups about 0.3–0.4 ms, and the beam light
  volume costs 1.3–4.1 ms across busy night sites.

## Debug views

`clouds_v2.debug_view` (the march's views):

| View | Shows |
|---|---|
| 1 | iterations / budget (blue to red) |
| 2 | opacity \(1 - T\) |
| 3 | mean distance, banded every 50 km |
| 5 | rain optical depth |
| 7 | optical depth per layer (see [the field](field.md#debug-views)) |
| 8 | beam light volume on a horizontal plane: red total irradiance, green cloud-only share, blue density bake |

Shader variants compiled with `-DCV2_EVAL_COUNT` count field evaluations per caller and clipmap misses into the
flash buffer (harness `state` → `clouds_v2.eval_count`); a per-pass GPU timer in the cloud bucket is reported as
`clouds_v2.pass_ms`.

## Settings

Clouds tab, "Lighting" (keys under `clouds_v2`):

| Label | Key | Default |
|---|---|---|
| Cloud sunlight Rayleigh | `cloud_sun_rayleigh` | 0.65 |
| Twilight sky light | `twilight_sky` | 0 (zenith model only) |
| Sun gain | `sun_gain` | 1.0 |
| Moon gain | `moon_gain` | 0.47 |
| Sky ambient | `ambient_gain` | 1.5 (zenith model only) |
| Ground bounce | `bounce_gain` | 1.8 |
| Powder | `powder` | 0.23 (octave model only) |
| Multi-scatter reach | `ms_extinction` | 0.13 |
| Multi-scatter strength | `ms_strength` | 0.38 |
| Optics (halos, rainbows) | `optics_gain` | 1.1 |
| Ice optics: traced crystal table (0 = analytic lobes) | `ice_optics_table` | 1 |
| Ice optics: column share (tangent arcs) | `ice_optics_columns` | 0.33 |
| Ice optics: Parry share (Parry arcs) | `ice_optics_parry` | 0.14 |
| Forward scatter g | `phase_g` | 0.37 |
| Light march (m) | `light_len_m` | 1000 (up to 16000) |
| Light steps | `light_steps` | 7 |
| Light LOD footprint (m) | `light_lod_footprint_m` | 0 (off; ignored past a 3 km light march) |
| Light march footprint (x length) | `light_sample_footprint` | 0 |
| Multi-scatter octaves | `ms_octaves` | 4 (1–8) |
| Multi-scatter model (0 octaves / 1 delta-Eddington) | `ms_model` | 1 |
| Multi-scatter droplet g | `ms_diffusion_g` | 0.52 (`droplet_phase` 0 only) |
| Multi-scatter diffuse strength | `ms_diffuse_gain` | 1.4 (`droplet_phase` 0 only) |
| Multi-scatter reach away from light (m) | `ms_back_m` | 280 |
| Droplet phase (0/1) | `droplet_phase` | 1 |
| Droplet size | `droplet_size` | 0.97 |
| Droplet multi-scatter gain | `droplet_ms_gain` | 2.4 |
| Sky light model (0 zenith / 1 hemispheres + multi-scatter) | `sky_light_model` | 1 |
| Sky light on clouds (x physical) | `sky_light_gain` | 2.3 |
| Ground albedo (sky light) | `sky_ground_albedo` | 0.19 |
| Ground light under cloud (0/1) | `ground_overcast` | 1 |
| Sky light keeps its colour | `sky_light_hue` | 0.7 |
| Sky light through thin cloud | `sky_light_through` | 1 (0–1) |
| Sky light by cloud depth | `sky_light_depth` | 1 (0–1) |
| Low Sun cloud shadows | `low_sun_shadow` | 1 |
| Folds in a storm's shaded side (0/1) | `storm_flank_folds` | 0 |
| Multi-scatter side escape | `ms_side_escape` | 0.33 (0–0.4) |
| Lobe occlusion (sky light) | `lobe_occlusion` | 0 |
| Silver lining | `silver_lining` | 0.2 (`droplet_phase` 0 only; 0–4) |

"Sky model (0 single / 1 multi-scatter + ozone)" (`sky_multiple_scattering`) in the same section is the sky pass's
([Atmosphere and sky](../atmosphere-and-sky.md)); "Ground light under cloud" needs it. The scene-wide tonemap
controls are in the Photometry tab's EXPOSURE AND MOON section, also described there. "Cirrus self-shadow"
(`clouds.cirrus_self_shadow`, 1) is with the scattering sliders of the Sky tab. "City light on clouds"
(`clouds.ambient_gain`, 1, Night lights tab) scales the city light from below and the dome's light from above
([Cities](../cities.md#settings)).

Clouds tab, "Quality / performance" (the march's rows; the rate and resolve rows are on the
[temporal page](temporal.md#settings)):

| Label | Key | Default |
|---|---|---|
| Step at eye (m) | `step_base_m` | 60 |
| Step growth | `step_growth` | 0.014 |
| Step max (m) | `step_max_m` | 1700 |
| March budget | `max_iters` | 430 |
| Max distance (km) | `max_dist_km` | 600 |
| Detail fade start (m) | `detail_lod_start_m` | 8900 |

Graphics presets set three of these: March budget / Light steps / Step growth are 300 / 6 / 0.015 at Low and
Medium, 430 / 7 / 0.014 at High (the defaults) and 640 / 8 / 0.008 at Ultra. Low preset also sets `deep_light_t`
to `0.30` and `opacity_stop_t` to `0.06` (vs `0.10` and `0.0` on Medium–Ultra).

Weather tab, "Cloud shadows & god rays": "Sun shadow cell (m)" `shadow_ring1_cell_m` 250 (100–1000), the
transmittance volume's finest cell; the god-ray rows are on the [weather page](weather.md#settings).

Weather tab, "Rebuild experiments" (the march's rows):

| Label | Key | Default |
|---|---|---|
| Occupancy clipmap (0 off, 2 on) | `cdc_skip` | 2 |
| Light march from clipmap (0/1) | `cdc_light` | 1 |
| Mie phase (physical share) | `mie_phase` | 0.11 (`droplet_phase` 0 only) |
| Mie optics (bows, glory, corona) | `mie_optics` | 0.33 (`droplet_phase` 0 only) |
| Droplet radius (um) | `droplet_reff_um` | 9.1 (`droplet_phase` 0 only) |
| Near cirrus stride (1 = off) | `near_cirrus_stride` | 4 (1–4) |

Without UI (keys under `clouds_v2`): `cdc_budget` (65536), `cdc_max_level` (6), `cdc_max_rate` (4),
`cdc_motion_guard` (1), `cdc_motion_low_frac` (0.25), `cdc_motion_low_epoch` (4), `cdc_motion_low_max_m` (30000),
`cdc_base_band` (1), `cdc_far_expiry` (1), `cdc_light_levels` (3), `cdc_near_m` (0), `cdc_fp` (−1: the march's own
footprint), `march_stages` (1; 0 = the one-shader march), `pass_overlap` (1), `march_mb` (0 = the built-in limit of the
ray buffer, in MB), `low_sun_ice` (0), `low_sun_haze` (0), `deep_light_t` (0.1), `opacity_stop_t` (0), `sun_volume` (1; 0 lights clouds by the light march alone, a
diagnostic), `sun_volume_max_step_s` (1; Ultra 1e6), `sun_volume_timelapse` (1), `night_volume` (1), `beam_volume`
(1), `lightning_light` (1).

Beams tab (keys under `clouds_v2`): "Beam shafts (0 = drawn line)" `beam_shafts` 1.0, "Beam haze / dust"
`beam_haze` 1.6, "Beam light on cloud" `beam_light` 32, "Beam lines (per beam)" `beam_lines` 0.25.

Knockout bit 32768 skips the volumetric cloud march and everything of clouds v2 but the weather cube's evolution
([Weather](weather.md#with-the-volumetric-clouds-off)); bit 128 removes the beams' light and shafts. See
[Profiling](../../development/profiling.md).

## Where in the code

- `shaders/cloud_v2_march.comp`: `main()` of each stage (`CV2_STAGE`: setup and walk, light march, shading with the
  opacity profile, the fog march and the outputs), `lightAmbOD()`, `cv2SkyThru()`, `cv2SkyBehind()`, `cv2CdcMeanPick()`,
  `cv2FaceOpen()`, `cv2StormDiffuse()`, `cv2FwdOrders()`, `cv2DiffuseField()`, `cv2MicroReff()`, `cv2MicroIce()`, `cv2MicroShape()`,
  `cv2MicroOrders()`, `cv2MicroOrdersQ()` and the `CV2_FWD_*` constants (the forward peak along the Sun's line),
  `cityBrightness()`, `kCityDomeUp`, `msOctaves()`, `beamGather()`, `beamFinish()`, `bvShaftAt()`, `beamShafts()`, `cv2AirOD()`,
  `cv2TAt()`, `cv2StrideU()`.
- `shaders/include/cv2_rays.glsl`: the ray buffer the three stages share; `recordCv2StagedMarch()` and
  `cv2EnsureRayBuffer()` in `src/simulations/SatelliteSimCloudsV2.cpp` record the stages and size it.
- `shaders/cloud_v2_sunlut.comp`, `shaders/include/cv2_sunlut.glsl`: the Sun / sky table (`sunTransmit()`,
  `sunColorAt()`, `skyZenithAt()`, the hemispheres and \( \Psi \); copies of the first three in `cloud_v2_far.comp`
  and `cloud_v2_lightning.comp`).
- `shaders/cloud_v2_lightning.comp`: the transmittance volume and cloud-over-the-ground bakes;
  `shaders/include/cloud_lightning.glsl`: the flash buffer's layout, `cv2SunGridAxes()`, `cv2StvT()`,
  `cv2StvAlong()`, `cv2StvLevelT()`, `cv2StvTFine()`, `cv2VtAt4()`, `cv2VtUpCell()`, `cv2VtUpH()`, `cv2CityUnderT()`, the stamps.
- `shaders/cloud_v2_beamvol.comp`, `shaders/include/beam_vol.glsl`, `shaders/include/beam_vol_warp.glsl`: the Reflect
  beam light volume (`kMode` 0–2, `bvInBox()`, `bvSiteAt()`, `bvDisk()`, `bvSiteScale()`) and shaft volume
  (`kMode` 3, `bvShaftU()`).
- `shaders/cloud_v2_flashvol.comp`, `shaders/include/flash_volume.glsl`, `shaders/lightning.frag`: lightning flash
  optical-depth volumes and full-resolution cloud/ridge-edge flash pass.
- `shaders/cloud_v2_cdc.comp`, `shaders/include/cv2_cdc.glsl`: the density clipmap (`cv2CdcEmpty()`,
  `cv2CdcMask()`, `cv2CdcMeanAt()`).
- `shaders/include/clouds_v2.glsl`: `cv2ShellSegments()`, `cv2IceHabit()`; `shaders/include/cv2_optics.glsl`:
  `cv2HG()`, `cv2IceOptics()`, `cv2IceOptics2()`, `cv2IceOpticsAnalytic()`, `cv2RainOptics()`, `cv2PillarOptics()`.
- `shaders/include/beam_cloud_lights.glsl`: the beam light list and `cullCloudLightsForTile()`.
- `shaders/include/atmosphere.glsl`: the Chapman columns (`atmColumn()`), `atmOzoneTau()`.
- `tools/make_mie_lut.py`, `tools/make_ice_optics.py`: the Mie droplet and traced hexagonal-ice optics tables;
  `tools/cloud_ms_reference.py`, `tools/cloud_micro_reference.py`: the path-traced references for the diffuse field
  and droplet phase.
- `src/simulations/SatelliteSimCloudsV2.cpp`: `fillCloudsV2Params()` (the volume's lattice coordinates, fill,
  time-lapse and night key logic; the clipmap's anchor, epochs, expiry and motion guard), `recordCloudsV2()`,
  `createCloudMie()`, the blue-noise tile (`makeBlueNoise64()`).
