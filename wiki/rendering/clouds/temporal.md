# Temporal resolve and the far layer

Marching every pixel every frame is expensive near the ground, and a single march is noisy (jittered starts,
sub-texel ray positions, short light marches). The cloud pipeline therefore marches all or a subset of the pixels
of its grid each frame and accumulates them in a reprojected history. This page covers the cloud grid's resolution,
how the rate is chosen, the resolve, `cloud_march.comp`'s post pass (which produces what the rest of the frame
reads) and the full-resolution combine, the clouds' shadow on the ground, how clouds hide stars and satellites, HQ
exports, and the **far cloud layer** that replaces the march from far orbit. The march itself is in
[The cloud march](march.md).

## Pass order

All of this runs inside the `cloud_march` GPU timestamp bucket, orchestrated by `recordCloudsV2()` and
`fillCloudsV2Params()` in `src/simulations/SatelliteSimCloudsV2.cpp`.

```mermaid
flowchart TD
  P[fillCloudsV2Params: UBO, anchors,<br/>rate decision, reprojection inputs,<br/>Sun-volume and clipmap coordinates, in double] --> E[recordWeatherEvolution:<br/>weather cube faces, when due]
  E --> LUT[cloud_v2_sunlut.comp:<br/>Sun / sky table, when the gains change]
  LUT --> FAR[cloud_v2_far.comp: far layer, full res<br/>if far blend > 0]
  FAR -->|far blend ≥ 0.999 and<br/>no kept storms| STOP[stop: no march, no resolve,<br/>history invalidated]
  FAR --> LI[cloud_v2_lightning.comp:<br/>flashes, eye rain map, probes,<br/>Sun transmittance volume, cloud over the ground]
  LI --> TS[cloud_v2_terrsun.comp, cloud_v2_froxel.comp, sky_ap.comp:<br/>terrain Sun horizon, god-ray froxels, aerial perspective]
  TS --> CDC[cloud_v2_cdc.comp: clipmap check + bake]
  CDC --> TI[cloud_v2_tiles.comp:<br/>adaptive vote or smooth-tile classification]
  TI --> A[the cloud march pass A<br/>walk, light, shade<br/>+ pass F: smooth tiles]
  A --> B[pass B: listed tiles at full rate<br/>or the smooth tiles' fill]
  B --> R[cloud_v2_resolve.comp:<br/>reproject, clamp, blend, age]
  R --> H[ping-pong resolved / history<br/>and age / age history slots]
  H --> CM[cloud_march.comp: post pass, half res]
  CM --> CB[cloud_v2_combine.comp:<br/>full-res cloud targets]
  CM --> SKY[sat_sky.frag composite]
  CB --> SKY
```

The march is three dispatches over one buffer ([Three stages over one buffer](march.md#three-stages-over-one-buffer)); the
far layer and the lightning pass do not depend on its walk and run on the GPU at the same time as it.

The combine pass runs only with full-resolution clouds; otherwise `cloud_march.comp` writes the cloud targets
itself.

| Image / buffer | Format | Size |
|---|---|---|
| new samples (+ depth) | RGBA16F + RG32F | the cloud grid; the sparse rate uses its \(1/K^2\) top-left |
| full-rate tiles (pass B) | RGBA16F + RG32F | the cloud grid |
| resolved (+ depth, read back as depth history) | RGBA16F + RG32F | the cloud grid |
| history | RGBA16F | the cloud grid |
| age, age history (`.x` sample age, `.y` resolved distance in m) | RG32F | the cloud grid |
| opacity profile | `uvec2` per 2 × 2 block | the cloud grid |
| post-pass targets A / B (+ derivatives with full-res clouds) | RGBA16F | half res |
| cloud targets A / B (full-res clouds) | RGBA16F | full res |
| far layer | RGBA16F | full res |
| Sun / sky table | RGBA16F array | 256 × 76 × 5 |
| flash buffer (flashes, rain map, Sun transmittance volume, god-ray froxels, cloud over the ground) | storage buffer, device-local and host-visible | about 30 MB |
| density clipmap | storage buffer | about 96 MB, allocated on first use |
| weather cube | RGBA8, 2048² × 6, 9 mips | — |

"Half res" is half of the window, scaled by the active render scale when "Clouds follow render scale" is on (see
[The cloud march](march.md#ray-setup)). "Full res" is the window, likewise scaled. Above 30 km of eye altitude
(latching off below 25 km), "Lower render scale in orbit" (`display.orbit_render_scale_on`, on by default) caps the
frame at `min(Render scale, Orbit render scale)` (80% by default; 100% disables it) and turns "Clouds follow render
scale" on for the frame; automatic render scale takes precedence with the orbit scale as its ceiling, and the orbit
scale stays off during HQ photos and on Potato / Planetarium. When the size changes, the images are recreated and the
history and resolved images are blitted into the new size, so the accumulation carries on instead of restarting.

The flash buffer lives in device-local, host-visible memory when the device offers it: every lit cloud sample and
every sky pixel's god rays read it, and in system memory those reads cross PCIe (about 1-2 ms of the sky pass).
`SATLIGHTSIM_FLASH_HOSTMEM=1` forces system memory.

All clouds screen images live in `VK_IMAGE_LAYOUT_GENERAL`; passes are separated by memory barriers only. The
cloud targets A/B are the exception: they move between general and shader-read layouts each frame for
`sat_sky.frag`.

## The cloud grid and full-resolution clouds

The march and the resolve run on the **cloud grid** (`computeCloudExtent()`, `cv2.grid`): half the render
resolution, or, with "Full-resolution clouds" (`full_res`), the full render resolution. The scene depth stays half
res either way (`computeHalfExtent()`), and so does `cloud_march.comp`'s post pass.

On the full-res grid the live view's march **always runs sparse**: one full-res pixel per \(K \times K\) block a frame, cycling
over the \(K^2\) offsets (`sparse_block` defaults to 2, i.e. 2 × 2; 3 uses a Latin-square order; 4 uses a Bayer order).
At 2 × 2 that matches the ray count of the half-res full rate; below 30 km a still view switches to 3 × 3
(`sparse_block_still` 3), and above 30 km the orbit block switches to 4 × 4 (`sparse_block_orbit` 4). The
half-rate checkerboard and the adaptive tiles never run on the full-res grid (their tile targets are half-res
sized), and full rate runs there only for an [HQ photo](#hq-photos-and-cinematic-exports) or under
`full_res_moving_mode` 2 (below).
The noise is read at the **half-res** pixel's level of detail (`cv2.motion.w`), since at the full-res pixel the
sub-pixel noise flickers from orbit; the march's scene depth is corrected for the half pixel between the depth's ray
and the march's ([The cloud march](march.md#ray-setup)).

**The combine.** `cloud_march.comp` composites at half res (aurora, airglow, beams, plumes and dust, the ground
shadow, cirrus), taking the cloud as the full-res image's 2 × 2 box (the bilinear tap at the half texel's centre),
and writes, besides the composite \((A_h, B_h)\), its **derivatives** with respect to that cloud's transmittance
\(a\) and radiance \(b\), carried through every step. `cloud_v2_combine.comp` then writes, per full-res pixel,

\[
B = B_h + \frac{\partial B}{\partial b}(b_f - b_h) + \frac{\partial B}{\partial a}(a_f - a_h),\qquad
A = A_h + \frac{\partial A}{\partial a}(a_f - a_h)
\]

with every half-res term bilinear. Where nothing but the cloud is in the composite this is the full-res cloud
exactly; the affine steps (plumes in front of or behind it, cirrus) are exact; the power-law suppressions (aurora and
dust behind cloud, beam lines) are first order. The despeckle, the missing-distance fill and the occlusion alpha
(below) are done there at full res. The sky pass skips its joint-bilateral upsample when the targets are finer than
the scene depth.

On by default on Medium, High and Ultra, off on Low, Planetarium and Potato. On an RTX 3070 Ti at 1920 × 1009 it
costs about 1 to 4 ms of cloud bucket over half-res full rate (the resolve about 1 ms of it), and gives cloud edges
at full sharpness; the [smooth tiles](#smooth-tiles) pay part of it back. `full_res_moving_mode` (no UI, an A/B):
0 the sparse rotation, 1 the sample held at one pixel of each 2 × 2 block while moving (default), 2 every pixel
marched while the eye moves from above "Full rate above".

## Rate modes

| Mode (`misc.z`) | Pixels marched per frame | When |
|---|---|---|
| **sparse** (0) | one pixel per \(K \times K\) block (`sparse_block` 2 by default; 3 when still below 30 km; 4 in orbit above 30 km) | the full-res grid's live view; on the half-res grid with the eye below "Full rate above" (30 km), or above it in a still view with "Sparse when still" on |
| **full** (1) | every pixel | the half-res grid with the eye above "Full rate above"; either grid while an HQ photo is taken |
| **half** (2) | a checkerboard, alternating each frame | where full rate would run, with "Half rate while moving" on (half-res grid) |
| **adaptive** (3) | sparse, plus full rate in 32 × 32 tiles that need it (pass B) | where full rate would run, with "Adaptive rate while moving" on (half-res grid) |

The decision, per frame, on the CPU:

```mermaid
flowchart TD
  FR{full-res clouds?} -- yes --> SP[sparse K×K<br/>+ smooth tiles at 2×2]
  FR -- no --> H{eye above Full rate above?}
  H -- no --> SP2[sparse]
  H -- yes --> ST{Sparse when still on<br/>and 8 still frames?}
  ST -- yes --> SP2
  ST -- no --> HR{Half rate while moving?}
  HR -- yes --> HALF[half]
  HR -- no --> AD{Adaptive on, history valid,<br/>eye moved ≤ 150 m, 16×16 groups?}
  AD -- yes --> ADA[adaptive]
  AD -- no --> FULL[full]
```

With full-resolution clouds the High, Ultra and Medium presets march sparse at any altitude. The Low, Planetarium
and Potato presets (half-res grid) turn on "Adaptive rate while moving" and "Sparse when still", the cheaper
configuration they are measured with.

**Why full rate from altitude** (half-res grid). From orbit a moving camera keeps invalidating the history, and a
sparse grid without history is visibly blocky. A ray from altitude crosses only a thin shell, so marching all of
them is affordable. **Why sparse when still** (when chosen): a still view's sparse march converges on the same
image through the history at about a third of the cost.

**Still and orbit sparse blocks (full-res grid).** Below "Full rate above" (30 km), once nothing has moved for 64
frames (no turn, step, zoom or time warp; 1× time counts as still) with valid history, the sparse grid switches from
2 × 2 to 3 × 3 (`sparse_block_still` 3), returning to 2 × 2 on the first moving frame. Above 30 km, the **orbit
block** runs 4 × 4 (`sparse_block_orbit` 4) and stays active in motion (`sparse_block_orbit_moving` 1). Its gate
(`orbit_gate` 1) classifies motion by what the history loses to it:

- A **turn** reprojects exactly, so the orbit block rides turns up to `orbit_turn_px_s` (480 cloud-grid px/s) and
  `orbit_turn_px_frame` (16 px/frame). Excess turn pixels accumulate as debt draining at that limit; past
  `orbit_burst_px` (64 px), the block drops to the 2 × 2 held pixel until the view stops turning for
  `orbit_wait_frames` (16 frames) and `orbit_wait_s` (0.8 s). On turning frames while the orbit block holds, the
  resolve's accumulation cap (`sampler_accumulation`) ramps down toward `orbit_turn_accum` (8) based on recent turn
  load (a single mouse nudge leaves it at the still cap).
- A **jump** (invalid history), an eye step, or a time-warp slide past 0.1 cloud-grid px/frame waits
  `orbit_jump_frames` (64 frames), or `orbit_wait_frames` (16 frames) and `orbit_jump_s` (1.0 s) if that comes first.
- A **zoom** waits `orbit_zoom_frames` (32 frames) and `orbit_wait_s` (0.8 s).

Setting `orbit_gate` to 0 uses a frame-only gate (64 quiet frames; any turn past 0.3 px/frame or any zoom restarts
the count).

**History validity and the Sun transmittance volume.** The screen history is valid when it was valid last frame, the
hash of every cloud setting that changes what a pixel shows is unchanged, the eye moved less than 20 km (or
`history_jump_frac` of eye height when non-zero), sim time moved less than 600 s, and no clock jump exceeded
`history_time_jump_s` (30 s, counting only the part of a sim step not run by the time scale — such as a time set,
scrub, bookmark or report time). Cinematic cuts, shader reloads, target recreation and the far layer taking over
invalidate it.

The Sun transmittance volume and the clipmap ([march](march.md#the-suns-shadow-beyond-the-light-march)) live in
the clouds' space, so a screen-only reset (recreating images for an HQ photo or a render-scale step, or a march-rate
change) keeps them, while a teleport or field-setting change resets them; the clipmap's motion guard returns after 16
still frames. The Sun transmittance volume is baked at every time rate (`sun_volume_timelapse` 1; time running never
disables it on any tier, and camera paths or cinematics stepping sim time each frame count as time running). Only a
clock jump restarts it when screen history drops (`history_time_jump_s`), the jump exceeds `sun_volume_max_step_s`
(1 s; Ultra \(10^6\)), and it exceeds 4× the previous frame's jump. Past 600 s of sim per frame (1 day/s and up),
every cloud history restarts each frame and the volume turns off; below that, the volume trails the clouds and Sun by
its update cadence (32 to 64 frames).

**A still view** has no camera rotation beyond 0.3 of a pixel, no eye motion beyond 1 m, a sim time step of at most
0.5 s, no zoom change, and valid history.

**Fast-flight LOD** ("Fast-flight cloud LOD", 0 = off by default): at 1, with valid history, while boost is held
and the eye moves more than 2 m a frame, or whenever it moves more than 150 m a frame, the march takes at most 2
light steps, a 1.5 × base step and 60 percent of the iteration budget; at 2, whenever the eye moves more than
2 m a frame. Above 150 m a frame the history is of little use anyway, and the march switches its jitter per frame
(see [Jitter](march.md#jitter)).

## Smooth tiles

On the full-res grid at 2 × 2 (`sparse_block_now == 2`), the sparse march takes four times the rays of the half-res
sparse grid, and that resolution matters at cloud edges and fine structure, not across a smooth cloud body or clear
sky. With "Smooth tiles at half density" on, `cloud_v2_tiles.comp` classifies each 32 × 32 tile of the grid from
**last frame's resolved clouds**: smooth when no 4 × 4 window in it (with a one-pixel ring) varies by more than "Smooth
tile threshold (levels)" (30) of display radiance (the sky's tonemap at its exposure) or twice that of transmittance.
Pass A skips a smooth tile; pass F marches it at a quarter of the sparse grid's density (one 2 × 2 block of each
4 × 4, the four rotating every four frames, so each pixel still takes its own ray once in 16 frames), and a fill pass
gives the other blocks the marched samples, so the resolve sees a complete sparse grid.

Smooth tiles stay active while the eye moves and in fast flight (`smooth_moving` 0.5 by default): until 64 eye-still
frames, the smooth-tile threshold is multiplied by `smooth_moving` (15 levels by default), because last frame's
resolved image in motion is partly the quarter grid's tent and reads smoother than it is. Setting `smooth_moving` to
0 restricts smooth tiles to 64 eye-still frames and steps of at most 150 m. Smooth tiles are disabled when the sparse
block is 3 × 3 or 4 × 4.

## Adaptive tiles

`cloud_v2_tiles.comp` runs one 16 × 16 workgroup per 32 × 32 half-res tile (each thread owns one 2 × 2 block's
sparse pixel). A tile votes for full rate when, for any of its pixels:

- **parallax** exceeds "Adaptive parallax" (1.6 px): \( (|\Delta\text{eye}| + \text{volume slide}) /
  (d_\text{prev} \cdot \text{pixel angle}) \), with \(d_\text{prev}\) last frame's resolved cloud distance; or
- **its history is off screen**: the rotation-only reprojection falls outside the previous frame. This test has
  no margin, because a pan uncovers only about 2 px a frame and any margin would mean no edge tile ever votes.

Voting tiles are appended to `TileBuf` with indirect arguments (4 workgroups each) and flagged. Pass A returns
early on a flagged workgroup; pass B (the same shader with specialisation constant 2 = 1, dispatched indirectly)
marches the listed tiles into the full-rate images and also writes their sparse-grid samples, so the quarter grid
stays complete for the resolve.

**Why two passes:** inside one full-rate dispatch, skipping pixels saves nothing, because a warp costs as much as
its slowest lane. **Why the vote is its own pass:** inside the march it pushes the shader past the 128-register
allocation ([design constraints](march.md#design-constraints)).

In a still view nothing votes and the cost is the sparse grid; flying through a storm, only tiles with near cloud
pay full rate. "Foveated full rate (radius)" (0, experimental) additionally makes tiles within that radius of the
screen centre vote.

## The resolve

`cloud_v2_resolve.comp` runs one thread per pixel of the cloud grid and writes the resolved colour, depth and age.

### Fresh samples and the spatial estimate

A pixel is **fresh** if it was marched this frame: every pixel at full rate, this frame's parity at half rate,
the block's one pixel at sparse rate, every pixel of a listed adaptive tile (read from the full-rate images).

Over the 3 × 3 of this frame's new samples the resolve sanitizes non-finite or extreme (`> 4096`) radiance values via
`cv2Sanitize()` and gathers: min, max, mean and standard deviation in **mean-colour space**,
\( (\text{rgb} / \max(1 - T, 0.02),\ T) \); min and max in plain radiance; the nearest cloud distance; the
opacity-weighted mean distance; and the sum of the four axial neighbours. Pixels with no fresh sample take a spatial
estimate:

| Rate | Fresh pixel | Other pixels |
|---|---|---|
| sparse | half its own sample, half the axial mean | bilinear read of the sparse grid |
| half | \( 0.5 \times \) own + \( 0.125 \times \) each diagonal | mean of the four (fresh) axial neighbours |
| full, adaptive tile | own; plus a 3 × 3 tent `blur` used in fast motion | — |

On every sparse grid, what fast motion and a lost history lean on (`blur`) is a [1 2 1] **tent** of the sparse
grid's samples (four bilinear taps half a sample out), widened to about 4 × 4 samples as the parallax passes 6 to
24 px (with taps clamped to the filled `0.5 .. qs - 0.5` region so 4 × 4 blocks near borders never read unwritten
texels). The bilinear estimate alone carries single rays to the screen: inside cloud in fast flight, the blue-noise
tile's all-or-nothing samples show as a speckle that repeats every 64 samples.

**Surface classes (`cv2SameClass`).** Each new sample takes a surface class from the half-res scene depth at its
pixel: sky, or a surface within a factor of ~1.65 (`kClsLogTol` = 0.5 in log distance) of the pixel's own surface
distance. Sky samples carry a class distance equal to where the pixel's ray exits the cloud shell (`gSkyLogT`, from
`cv2.shell.y`; rays that miss the shell keep sky as a class of its own). A ridge a few km out against the sky stays
two classes, whereas Earth's limb seen from orbit (where sea distance and shell exit sit within ~1.65×) is one class,
avoiding staircase seams along the limb. Where a pixel's 3 × 3 of new samples holds both classes — excluding mesh
pixels, whose composite hull drop needs mixed distances — the clamp box (3 × 3), wide ring (7 × 7), resolved distance
and between-ray estimates (an own-class tent instead of bilinear / `[1 2 1]` taps) use only samples of its own class.
The sky pass's edge upsample of the cloud targets gives a sky texel the same shell-exit distance in its depth
weight, so a flat far horizon in rain or haze is not snapped to depth-texel blocks while a near ridge keeps its
sharp edge ([Atmosphere and sky](../atmosphere-and-sky.md)).

**In blocks of 12 × 12.** A workgroup covers 12 × 12 pixels, which holds whole blocks of 2, 3 and 4 pixels, and reads the
new samples and history its pixels share once into shared memory (1.76 → 1.06 ms).

**Per block.** On the sparse grid the pixels of a block share their new sample, so every non-class box they take
depends on the block alone. Each workgroup works the boxes out once per block in shared memory (the 7 × 7 ring split
over four threads and reduced, the 3 × 3 box by one thread, in the same order), and each pixel reads its block's:
the same result at about two thirds of the cost (about 1.1 ms at 1920 × 1009 on the full-res grid). Other rates and
class-filtered edge pixels keep the per-pixel loops.

### Reprojection

All reprojection inputs are computed on the CPU in double precision: the previous view rotation, the previous
eye, the eye's ECEF displacement, and the change in the map's drift angle.

1. Take the pixel's view direction in ECEF.
2. Choose a depth: its own resolved distance; else the nearest cloud distance among its 3 × 3 new samples (a
   cloudless pixel reprojected at infinity would drag small clouds into streaks in motion); else infinity. On a
   ground or surface pixel (`onSurf`), nothing can lie farther than the surface distance `tSurf`, so reprojection
   uses `min(cloud distance, tSurf)` (or `tSurf` if no cloud distance exists) rather than infinity or a sky cloud's
   distance, preventing clouds above a ridge from dragging down onto a rising hillside.
3. The world point is turned by the drift change (the clouds move with the map), offset by the eye's
   displacement plus the **horizontal** component (at the eye's local up) of the shape wind's shift (0.9 of "Wind";
   `reproj_wind_vertical` 0 by default, 1 = full 3D slide), and projected into the previous view. Because the noise
   slides along a fixed ECEF wind vector (up to ~45% vertical by place) while cloud layers stay at fixed heights and
   billows boil through them, only the horizontal slide tracks the clouds' screen motion.

This is exact for any rotation about a known eye. The history is sampled with a 9-tap Catmull-Rom filter; a
bilinear read at a fractional offset is a small blur that compounds every frame while the view slides slowly.

### Motion

**Motion is parallax, not pixel motion.** `motionPx` is the distance between the reprojection at the cloud's
depth and the same ray reprojected at infinity, in pixels, with two floors: the noise volumes' own relative slide
(the part reprojection cannot follow), and the eye's sideways motion at the pixel's depth, the depth capped at
`min(tSurf, max(50 km, 2 × eye height))` on surface pixels (`max(50 km, 2 × eye height)` in the sky). A pure rotation
reprojects exactly and is not motion; raising the blend weight during a pan would swap the accumulated image for the
sparse grid's noisy samples.

**Neighbourhood parallax.** The clamp box, its slack and the variance clipping follow `mNb`: the parallax of the
**nearest** cloud in the 3 × 3 (or, for a pixel with no cloud of its own, the 7 × 7) new samples, multiplied by
the history's memory (1 / the still weight). A far horizon cloud moves about 0.1 px a frame while the eye climbs
fast, which reads as still by its own parallax, but over a history of ~50 frames that is 5 px of lag; and a pixel
just behind a cloud's trailing edge, reprojected at infinity, would keep the cloud it showed a frame ago. The
blend weight itself keeps the pixel's own `motionPx`. A truly still eye has no eye term, so still views are
unchanged.

### Clamping

- **Still** (`mNb` under 0.05 to 0.5 px): the box is the range of the **7 × 7** new samples around the pixel,
  widened by its own range. The samples are often all-or-nothing (a light-march point lit or self-shadowed under
  a grazing Sun), and in a 3 × 3 the nine samples sometimes agree: a zero-width box then clamps the history's mean
  to one value, and which frames agree depends on the blue-noise tile, so the tile is drawn over every
  half-shadowed surface. Forty-nine samples nearly always hold both values. A tight box against sparse-grid
  neighbours also makes blocky 2 × 2 squares in far cloud.
- **Moving** (0.1 to 1.5 px): the box tightens toward the 3 × 3 mean ± "Motion clamp (sd)" (1.4) standard
  deviations (variance clipping), which rejects the ghost of a small cloud next to clear sky. Its **colour**
  (opacity keeps the tight box) also spans the 5 × 5 new samples within ±25 percent of the pixel's distance,
  fading out over 1 to 3 px of the neighbourhood's parallax: nine all-or-nothing light samples would otherwise
  collapse the box and clip a lit cumulus to a blocky speckle whenever the view moves. A near cloud's samples
  never widen a far pixel's box.
- **Truly still, unclamped.** When the reprojection's own parallax, the volumes' slide and the eye's move at the
  nearest cloud are all under about 0.05 to 0.15 px a frame, the history is taken unclamped (`uK`): there is nothing to
  reject, and with time running the clouds' drift moves the eye under a metre a frame relative to them, which a
  tight box would turn into flicker on every sub-pixel puff. `uK` is withheld (`cu2.w`, from the CPU) for the
  first 64 to 96 frames after the Sun transmittance volume resets, because the shadows arriving then are a real
  change the clamp must let through.
- **The spike ceiling.** An unclamped history can hold a single anomalous bright frame for seconds. So in a still
  view the history is never brighter than `4 * rMx + 0.05` in summed RGB, `rMx` being the brightest of this frame's
  7 × 7 new samples: a history past that level is scaled down **to** it (`CV2_SPIKE_CEIL`), and the pixel loses age
  in proportion to what was cut. A trapped flash a hundred times over the level goes in one frame; a pixel a little
  over loses a little and keeps its history. The ceiling must be continuous. Backlit cloud within a few degrees
  of the Sun is lit by the droplets' forward peak times a jittered light march: most samples dark, one in tens
  very bright, so a converged pixel's mean legitimately sits several times above this frame's brightest sample. A
  release that switched the whole clamp on and reset the age there would restart converged pixels from single rays
  in step with the sparse block, and draw a dot grid at the block's pitch over every bright backlit band.
- History is clamped first in mean-colour space, then in plain radiance: mean-colour space divides by opacity,
  which inflates near-transparent pixels (the clear air inside beam shafts) by up to 50 times, and clamped only
  there, history at cloud edges blows up into bright blocks.

### Blending and age

\[
w_\text{new} = \text{mix}\big(w_\text{still},\ \max(w_\text{still}, w_\text{moving}),\ \text{smoothstep}(0.05, 1, \text{motionPx})\big)
\]

- \( w_\text{still} \) is "History weight" (0.039, at most 0.15: higher values make a woven checker as each pixel
  alternates between its own ray and its neighbours' estimate). It falls to 40 percent of that between 300 and
  3000 km of eye altitude, against flicker of small clouds seen from medium orbit.
- \( w_\text{moving} \) is "History weight moving" (0.05, at most 0.5).

**Age.** Each pixel carries the number of samples its history holds in `age.x` (`RG32F`, reprojected with the colour
and stored in its own ping-pong image; `age.y` carries the resolved mean distance in metres for `history_depth_test`).
The blend weight is at least \( 1/(\text{age} + 1) \), so a young pixel (uncovered by a pan, disoccluded, or rejected
by the clamp) takes the running mean of its samples instead of keeping its first noisy rays at the low still weight
for seconds. While young (under about 2 to 10 samples) it also leans on its neighbourhood's smooth estimate by
"New pixel smoothing" (0.21). What the clamps remove from the history lowers the age in proportion. The age grows by
1 a fresh sample (0.5 for an interpolated pixel) up to "Accumulation" (32; 0 turns the age off). With accumulation
at 0 and a still weight near 0.02 a reset takes hundreds of frames to converge; at 32 the grain is under a level after
40 frames.

**The deposit limit.** In a still view a new sample counts for at most \( 1 + 0.3 / w \) times a reference
(`CV2_STILL_FIREFLY` = 0.3): the larger of the pixel's history and the mean of its four axial neighbours' new
samples, in luminance, with \(w\) the weight a pixel takes its own ray at. That is 8.7 × at the still weight
0.039, and at \(w = 1\) one visit lifts a pixel by at most 30 percent. The pixels between rays take the limit of
the ray's own pixel, not one from their own smaller weight, or they would keep more of a bright ray than its own
pixel does and the block's pitch would show. It cuts the same heavy tail as the spike ceiling, one frame earlier;
in motion the clamp box does this job.

**Clear sky returns to exactly clear.** A turn or a zoom has no parallax, so its history is taken unclamped
(`uK`), and each resample of a clear pixel stores its transmittance of 1 one half-float step (0.0005) short. The
still weight moves it back by less than a step a frame, so without help it would never get there. A transmittance
0.5 to 2 percent short of 1 is invisible almost everywhere, but within about 1° of the Sun the sky pass's
[aureole](../atmosphere-and-sky.md#sun-disc-glare-and-corona) scales with the cloud's optical depth about 1600
times over, and each old frame's footprint would stay as a bright, grained box round a Sun seen through clear sky.
So where every new sample in the pixel's clamp box is clear (its least transmittance over 0.9995) and the blended
history is over 0.9, the history's transmittance gains 0.001 (two steps) a frame until it reaches 1.

**Block convergence.** As motion or the new-sample weight rises, a fresh pixel leans toward its spatial estimate
and the other pixels of a sparse block take a matching weight, so all pixels in the block update nearly alike. For
sparse blocks larger than 2 × 2, non-fresh pixels scale their blend weight by \( 3 / (K^2 - 1) \) in the still 3 × 3
mode below 30 km (keeping each pixel's own rays at their 2 × 2 share against the interpolated estimate) and by
\( 1 / (K^2 - 1) \) in the orbit block above 30 km (preserving small puffs from orbit). In fast parallax (6 to 24 px)
the fresh samples blend toward this frame's tent and the weight toward 0.7 (`history_depth_test`, default 0 = off,
reduces this to 0.3 and skips the widened tent when `age.y` matches the reprojected distance within 6–20%). Without
valid history the output is this frame's spatial reconstruction (the tent on a sparse grid). A non-finite value is
written as no cloud, so it cannot spread through the history.

### The resolved depth and air split

On sparse grids, the resolved distance is a **per-pixel bilinear opacity-weighted interpolation** of the surrounding
sparse samples at continuous coordinate `posS` (or a position-weighted `dClsW / dClsWs` interpolation in the
surface-class path), rather than a block-constant 3 × 3 average (which produces horizontal banding across curved
horizon clouds on 3 × 3 and 4 × 4 blocks). Other rates use the 3 × 3 new samples' opacity-weighted mean distance.

**The distance keeps the colour's history.** In a view without parallax (still, turning or zooming) the distance is the
mean of its history, read at the colour's own reprojection, and this frame's, each weighted by its share of the
colour's opacity. Without that, a zoom keeps the colour's history while the distance is a few new samples' alone, and
the sky pass gives a near cloud's edge pixels the far cloud's haze and the reverse: light and dark blocks of 2 to 6 px
along every edge. Distances are averaged by **ratio** (in the logarithm): in kilometres a 5 percent share at 150 km
would move a cloud at 10 km to 17, by ratio to 11.5, near the mean of the haze itself. In flight the distance is this
frame's alone (`histK`: 1 up to 1 px of eye motion a frame at the nearest cloud, 0 from 2 px), because a distance
history at speed smears a storm outward into a fan with dark holes.

**The opaque distance is a vote.** The depth's second channel (`outDepth.y`) is the distance at which the ray
turned opaque, or none; the composite tests the ground against it. On the sparse grid it is a vote of the 3 × 3
new samples of the pixel's own surface class: their mean opaque distance when at least half of them are opaque,
else none. In a still view the pixel keeps its state until the share crosses 0.3 (to clear) or 0.7 (to opaque).
The block's one sample alone would not do: it moves through the \(K \times K\) block every frame, and where heavy
rain turns opaque at about the distance of the ground behind it (a far city skyline), its yes or no flips whole
blocks between hazed and unhazed city every few frames, while the colour history sits still. The vote costs about
0.05 ms of cloud march.

The sky pass splits the air in front of clouds using this resolved depth ([Atmosphere and sky](../atmosphere-and-sky.md)),
so a depth that jumped with the sparse cycle would flicker that air. Inside `cloud_v2_march.comp`, each lit sample
is attenuated by `cv2AirOD` (Rayleigh + aerosol column on the straight path between the eye's and sample's heights),
and the march solves by bisection on `cv2AirOD` for the air split distance where air transmittance matches the
samples' light-weighted mean transmittance (correcting the final radiance by the exact ratio at that split). A ray
passing near rain and far cloud thus gives the far cloud its haze and the near rain almost none.

## HQ photos and cinematic exports

HQ photos (F8) and cinematic HQ exports set "Full rate above" to 0 and "Sparse when still" off for their duration,
with time paused, and settle each pose for the HQ photo's "Settle frames" (`display.photo_frames`, 48).

**A running mean.** Over the settle frames the clouds' resolve and the sky's temporal AA take weight \( 1/n \) on
frame \(n\) (`cv2HqHistWeight`, set per frame in `updatePhoto()` and `cineTick()`) instead of their still weights,
with the clouds' accumulation cap raised to 256: every frame counts equally. At the still weight the history is an
exponential mean that remembers about 20 frames whatever the setting says, so the result would keep a sixth of
the per-sample noise, as grain on wispy cloud edges, and more settle frames would not help. An export seeds each
pose with the previous frame's result as a prior worth one pose of samples (none after a cut), so an exported
frame is the mean of about twice the settle frames' samples, half of them shared with its neighbour. The spike
ceiling and the deposit limit act on the running mean too (the limit is \( 1 + 0.3\,n \) there).

**An HQ photo marches every cloud pixel on every frame**, so "Settle frames" is the number of rays in each
pixel's mean. On the full-res grid, which otherwise always marches sparse, `fillCloudsV2Params()` forces the full
rate while a photo is taken, up to 9 million cloud-grid pixels (`kPhotoFullRatePixels`; 1920 × 1009 at photo scale
2 is 7.7 million). A larger photo marches the 2 × 2 sparse grid, since one frame's march in a single dispatch must
stay well inside the driver's watchdog; it never takes the still or orbit blocks. With those blocks, 48 frames
would be 3 to 12 rays a pixel, and backlit sunset cloud at a narrow field shows rings and squares at the block's
pitch. A photo at 3840 × 2018 with 48 frames takes 7 to 10 s on an RTX 3070 Ti. A cinematic HQ export on the
full-res grid keeps the sparse march, and its settle frames average the sparse block's rotation.

## The post pass: cloud_march.comp

`cloud_march.comp` is a half-resolution compute pass (16 × 16) that turns the resolved clouds into the two
targets every later consumer reads (with full-res clouds, into the half-res inputs of the combine). Despite its name
it does not march the volumetric clouds; it composites them with everything else that lives at half resolution. In
order:

1. **Ray, eye ground, tile culls** of the beam pointing rays and the Gaussian volumes (before the bounds check, so
   their barriers stay in uniform control flow).
2. **Legacy cirrus** (`cirrusMarchCS`), active only when the volumetric march is knocked out.
3. **Read** the resolved radiance, transmittance and depth; with full-res clouds, the 2 × 2 box of the full-res
   images (opacity-weighted mean distance, nearest opaque distance).
4. **Despeckle** (half-res grid only; the combine does it at full res). A cloud texel with at most one neighbour of
   comparable opacity is replaced by its 3 × 3 tent, and an edge texel (opacity falling sharply across it) leans
   60 percent on the tent: isolated sub-pixel wisps caught on some frames flicker otherwise.
5. **Depth fill.** A cloudy texel with no distance takes its neighbours' opacity-weighted distance.
6. **Cloud behind a surface.** A resolved cloud whose distance is past the texel's scene depth (by 5 to 25 percent
   plus a margin) is dropped. The march clamps its new samples to the depth, but the history does not know about a
   surface that moved in front of it: flying past a mesh, the cumulus behind it would stay in its texels as blocky
   patches.
7. **Far-layer fade.** Radiance × (1 − far blend), transmittance toward 1.
8. **Aurora and red airglow**, added to the radiance (see [Aurora and airglow](../aurora-airglow.md)).
9. **Gaussian volumes** (`dustCloudsCS()`): Kessler debris dust clouds, rocket exhaust plumes and flames, wildfire
   smoke, tornado funnels and re-entry fireball trails, composited **through** the cloud by
   depth. The cloud's [opacity profile](march.md#integration-and-outputs) along this texel's ray, scaled to the
   resolved opacity, splits each Gaussian's optical depth and light over four depth segments (first contact, half
   opacity, last contact); front to back, each segment's cloud light is dimmed by the plumes in front of it, each
   plume's light by the cloud in front of it. Without a profile the cloud's mean distance ±15 percent stands in.
   Plumes and smoke are lit through the clouds' Sun shadow (the Sun transmittance volume at the Gaussian's lit
   point), the sky through the deck above them and the sunlight that deck scatters down, and their multiple
   scattering is that of the optical depth stacked along the ray. See [Launch visuals](../launch-visuals.md),
   [Storms](storms.md#tornadoes) and [The Sun's Fury](../../simulation/kessler.md).
10. **Beam pointing rays**: each beam's drawn line, cut by the scene depth, the beam's own cloud block altitude
    and the view ray's opaque cloud.
11. **Ground shadow** (below).
12. **The air split.** Where smoke or another plume is in front of a cloud, the alpha's distance (where the sky
    pass splits the air) is the opacity-weighted mean of the plume's distance and the cloud's, the plume's capped at
    the cloud's own distance (its profile's half point), so the air between them is not added undimmed by the plume.
    Plumes an engine light reaches keep the cloud's distance, or the engine-light pass would light them twice.
13. **Write the targets**, and with full-res clouds the derivatives the combine needs.

Lightning and the rain, snow and diamond dust at the eye are not part of this pass. A flash lasts a few frames
and a drop is smaller than a half-res texel, so both would be swallowed or smeared by the cloud history and the
sky's temporal AA. They are drawn in the main render pass after the sky TAA, at full resolution, over the
tonemapped frame (lightning channels and glow first, then the drops), and read the cloud targets only to be
hidden by the cloud in front. See [Weather](weather.md#precipitation-at-the-eye).

| Target | rgb | a |
|---|---|---|
| `cloudMarchTargetA` | radiance: clouds, cirrus, aurora, red airglow, Gaussian volumes, beam lines and shafts | signed occlusion distance in **km** |
| `cloudMarchTargetB` | transmittance, per channel | ground shadow: Sun transmittance at the surface point |

The alpha of target A encodes occlusion: \( \ge 0 \) is an opaque cloud (the ray's transmittance fell below
0.1) at its mean distance (or the half-opacity point if no mean exists); \( < 0 \) is minus the mean distance of
translucent cloud; −60000 means no cloud. It is in kilometres because the target is RGBA16F, whose largest value
is 65504: in metres every cloud beyond 65.5 km would be infinite. A texel with no cloud but an emissive volume or
plume in it carries that light's distance instead, **flagged** by the half float's lowest mantissa bit
(`cloudAlphaFlag()`, `cloudAlphaIsEmit()` in `shaders/include/cloud_occlusion.glsl`; the bit is cleared on every
real cloud distance). Gathered texels are exact, so the bit survives; a filtered read is not a flag.

!!! warning "Invariant"
    Anything that treats target A's alpha as "a cloud is there" must skip flagged texels, as the engine-light
    and lightning passes in `lightning.frag` do. Otherwise a plume is lit twice: once in this pass and again as
    if it were a cloud at its own distance.

!!! note "Naming trap"
    Inside `cloud_march.comp` the transmittance accumulator is named `A_*` and is stored in target **B**; the
    radiance `B_*` is stored in target **A**. The names follow the composite `colour × A + B`.

## Hiding point sources

Stars, planets, satellite points, flare sources and glare sprites are hidden by cloud through
`cloudPointVisibility()` (`shaders/include/cloud_occlusion.glsl`): an opaque texel nearer than the source hides it
completely; translucent cloud in front dims it by \( T^\text{power} \), ramped in across the cloud's distance
(±1 percent + 300 m) so sources behind thin cloud dim and sources in front do not.
`cloudPointVisibilityAt()` evaluates this per **texel** for the four texels around the source (gathered) and
blends the four results bilinearly. Filtering the alpha instead would mix a real cloud distance with the no-cloud
marker into something near 0 km, which reads as an opaque cloud in front of everything along every cloud outline.
See [Points, bloom and glare](../points-bloom-glare.md).

## The cloud shadow on the ground

For surface pixels only (the scene depth hit something), the post pass reads the
[Sun transmittance volume](march.md#the-suns-shadow-beyond-the-light-march) at the surface point: the same shadow
the clouds and the air take, from one lookup. It fades out between 0.6 and 1 × "Cloud shadow range (m)" (Terrain
tab, 300 km) from the eye, and is skipped where the texel and its eight neighbours all lie behind cloud that
transmits under 1 percent: ground the clouds hide needs no shadow.

The result rides in target B's alpha and multiplies the direct sunlight on terrain and sea. Consumers read it
through the sky pass's [1 2 1] tent (`cloudShadowT`), never the raw centre texel. Knockout bit 256 disables it.

## The far cloud layer

From far orbit a half-res pixel spans kilometres, and the march's sub-texel sampling flickers on small clouds. The
**far layer** (`cloud_v2_far.comp`) replaces the march there with a 2D evaluation of the same placement, per
full-resolution pixel.

**When.** The far blend is a smoothstep of the eye's altitude between "Far cloud layer from" (200 km) and "Far
cloud layer full at" (400 km) (`SatelliteSim::cloudFarBlend()`). The pass is skipped while its share is below
`far_layer_min_share` (0.03), and above that threshold the share is rescaled from 0 to 1 so the transition stays
continuous. The layer requires the eye above 16 km.

Because the far layer has no storm towers or anvil shields, `far_keep_storms` (1, default) keeps them in the
volumetric march (`CV2_FAR_KEEP`): inside the cloud field, non-storm clouds and fog/dust (`cv2FogDust`) thin by
the per-ray far share `gFarK`, and once `cloudFarBlend()` reaches 0.999 the march stays active for storm towers and
shields alone (skipping rays whose path meets no storm bin and skipping `cv2FogDust` when `gFarK >= 0.999`). When
`far_keep_storms` is 0 or no storm towers exist, `cloudFarBlend() >= 0.999` skips the march, resolve, lightning and
Sun-volume passes altogether, and history restarts on descent.

**Hurricanes** pass over to the far layer whole. The layer asks the field for a hurricane's sheet and its outflow
(`CV2_FAR_SHEET`), and the march draws a hurricane entirely or not at all along one ray, so the two never share one
shield between them.

When the far layer is active (`baseShare > 0`), `cv2FarShareAt(baseShare, mu)` ramps the per-ray far share smoothly
toward 1.0 as the surface-normal cosine `mu` drops from 0.28 to 0.10 (faded in over `baseShare` 0 to 0.12 so climbs
across `far_layer_from_km` stay smooth).

**Per pixel.**

- The ray meets a sphere 1.5 km above sea level. `cv2FarColumn()`, the hand-kept 2D copy of the low layer's
  placement ([field](field.md#one-field-for-every-consumer)), gives the strength `e`, the cover fraction, the
  type's extinction, base and top. Near the limb, `cloud_v2_far.comp` widens the footprint via
  `t * pixAng / max(muRaw, 0.04)`, damps finite-difference relief (`smoothstep(0.04, 0.18, muRaw)`), and feathers
  the horizon edge into the limb haze by `smoothstep(0.0, 0.075, muRaw)`.
- **The edge is the march's eroded edge.** The march draws cloud only where a column's density at the cloud's
  widest point survives the mean erosion, so the coverage it draws moves a lot with "Erosion detail". The column
  finds the field margin at which `cv2FieldLow()`'s eroded density is positive, by a 10-step bisection on the same
  terms, and the pixel's cloud share ramps up from there over 1.25 × the cells' sub-pixel spread (plus a lobe width
  while the cells resolve), tuned by "Far cloud layer edge softness" (1.5).
- **Optical depth:** \( \tau = \sigma_\text{type} \cdot \text{thickness}(e) \cdot 0.6 \cdot D \). "Coverage bias"
  (−0.19, field units) shifts the threshold. The factor \(D\) follows the Sun (`cfDensityScale()`). "Far cloud layer
  density" (0.26, fitted on views with the Sun 6° up) stands in for the 3D tops' self-shadow, which a uniform slab
  cannot cast. Turrets about as tall as they are wide shade a share \(1 - e^{-\tan z_\odot}\) of the field, so the
  setting is applied in that share of its logarithm: \(D = \text{density}^{\,1 - e^{-\tan z_\odot}}\). A grazing Sun,
  night and the fit views keep the fitted factor; a high Sun gets the column's own depth, so an overcast deck is as
  opaque and white from 9,000 km as the march draws it from 300 km. A constant density cannot fit both: 0.26 leaves
  a noon deck a translucent quarter of its depth, 1.0 over-darkens the grazing-Sun views.
- **The air in front.** The layer's light reaches the eye through the air between the eye and the 1.5 km sphere,
  as each volumetric march sample's does: × \(e^{-(\tau_R + \tau_M)}\), the curved Chapman column of
  `atmosphere.glsl`. `sat_sky.frag` adds the haze in front of the layer up to the same sphere, so the layer's light
  and the haze over it are not counted twice, and a daytime deck stays white from high orbit rather than turning
  blue-grey where the far layer takes over from the march.
- **Slant coverage:** at a zenith angle z, the apparent cover is \( 1 - (1 - f)^{1 + k \tan z} \) (k "slant
  coverage", 0 by default, capped at 12).
- **Relief:** two more columns a footprint away give e's gradient, which tilts the shading.

**Lighting** (`shaders/include/cv2_far_lit.glsl`, `cfSlabLit()`, shared with orbital Reflect mirrors in
`cloud_refl.comp`) evaluates the volumetric march's own source terms on a uniform slab integrated over 6 depth
samples per layer:

- **Key light:** the Sun's colour from `cv2SunLutTex` (with Earth's horizon test and eclipse attenuation, or the Moon
  at night), scaled by "sunlight" (0.46). A flat slab's incidence \(\mu_0\) is softened to
  \( \mu_0^{1/(1 + k_\text{low})} \) with \(k_\text{low}\) "low-Sun light" (0.21) so cloud domes stay lit near the
  terminator.
- **Scattering and sky:** single scattering with the droplets' Mie phase (or tuned lobes / ice lobe), low orders
  (`cfMicroOrders`) and the diffuse field (`cfDiffuseField`), or multiple-scattering octaves for thin ice, plus the
  sky's two hemispheres from `cv2SunLutTex` scaled by "sky light" (0.75), and the moonless night sky.
- **Direct transmittance:** \( T = \exp(-\tau / \max(\mu, 0.02)) \).
- **City light by night:** the night map under the cloud at mip 3, through the same cubic B-spline and saturating
  curve as the march's term (`textureBspline()`, `cityBrightness()`; read bilinearly, the curve would draw each
  39 × 29 km texel as a flat-topped square, a grid over every lit region from orbit), × "City light on clouds",
  × the slab's opacity \(1 - T\) and what its diffuse reflection leaves, in the direct lamp colour
  `cloud.cityLampTint` ([Cities](../cities.md#lamp-colours)).

**Mid and high layers** are sampled at three heights each inside their cluster-placed lenses (from the same cluster
reads as the march), lit as water and thin-ice slabs via `cfSlabLit()`, and composited front-to-back over the low
layer. Over low cloud, middle cloud is never darker than the low cloud alone (`cfOver()`:
`L = mix(Lm, max(Ls, Lm + Tm * Ls), fr)`, with `Ls` the light from below and `fr` the low cloud's share of the pixel): the
light one cloud passes down to another comes back from it, and with plain attenuation the middle layer's cloudlets
show as grey-blue patches on hurricane shields and fronts. Over open ground the middle cloud attenuates as usual. The
clouds in a satellite's mirror follow the same rule; the ones mirrored in water do not.

**Composite.** `cloud_march.comp` fades non-storm clouds out by the far share, and `sat_sky.frag` reads
`cloudFarImg` with a 4-tap bilinear `imageLoad` (nearest tap on `SKY_LITE`) and places the far layer **behind** the
half-res composite: \( c' = (c\,T_f + L_f)\,T + L \), so aurora, airglow and beam light stay in front. Satellite
models are drawn over the finished sky by their own pipeline. The far layer has no scene-depth
test against terrain, no Cb towers, no rain and no ground shadow.

## Debug views

| View | Shows |
|---|---|
| 6 | rain at the eye: red the rate in the eye rain map (bursts included), green the map's maximum (drawn by `cloud_march.comp`) |
| 11 | adaptive full-rate tiles tinted red (drawn by the resolve; the march then sees view 0) |

Harness `state` reports the current rate under `clouds_v2.rate` (sparse, full, half or adaptive),
`clouds_v2.sparse_block_now`, `clouds_v2.orbit_block`, `clouds_v2.orbit_gate` (`turn_px`, `debt_px`, `over`,
`still_frames`, `still_s`, `since_jump_frames`, `since_jump_s`, `since_zoom_frames`, `turn_load`, `accum_now`), and
`clouds_v2.fast_lod`, and the cloud bucket's per-pass GPU times under `clouds_v2.pass_ms`; `tools/harness/tstab.py`
measures temporal stability against settled references (see [Automation harness](../../development/harness.md)).

## Settings

Clouds tab, "Quality / performance" (keys under `clouds_v2`):

| Label | Key | Default |
|---|---|---|
| History weight | `history_weight` | 0.039 (max 0.15) |
| History weight moving | `history_weight_moving` | 0.05 (max 0.5) |
| Accumulation (samples, 0 = off) | `sampler_accumulation` | 32 (0-128) |
| New pixel smoothing | `sampler_new_smoothing` | 0.21 |
| Motion clamp (sd) | `sampler_motion_clamp_sd` | 1.4 |
| Full rate above (km) | `full_rate_above_km` | 30 |
| Sparse when still (0/1) | `sparse_when_still` | 0 (1 on Low, Medium, Planetarium, Potato) |
| Half rate while moving (0/1) | `half_rate_moving` | 0 |
| Fast-flight cloud LOD (0/1/2) | `fast_flight_lod` | 0 |
| Foveated full rate (radius) | `fovea_radius` | 0 |
| Adaptive rate while moving (0/1) | `adaptive_rate` | 0 (1 on Low, Medium, Planetarium, Potato) |
| Adaptive parallax (px) | `adaptive_parallax_px` | 1.6 |

Weather tab, "Rebuild experiments" (the grid's rows):

| Label | Key | Default |
|---|---|---|
| Full-resolution clouds (0/1) | `full_res` | 1 (on Medium, High, Ultra; off on Low, Planetarium, Potato) |
| Smooth tiles at half density (0/1) | `smooth_tiles` | 1 |
| Smooth tile threshold (levels) | `smooth_tile_threshold` | 30 (0.5-32) |

Display tab (`display`):

| Label | Key | Default |
|---|---|---|
| Lower render scale in orbit (0/1) | `orbit_render_scale_on` | 1 |
| Orbit render scale | `orbit_render_scale` | 0.8 (80%; 1.0 = off) |
| Clouds follow render scale (0/1) | `clouds_follow_render_scale` | 0 (1 on lighter presets and in orbit) |
| Settle frames (HQ photo) | `photo_frames` | 48 (4-240) |

Changing "Clouds follow render scale" or the render scale manually switches the preset to Custom.

Clouds tab, "Noise scales" (the far layer rows, keys under `clouds_v2`):

| Label | Key | Default |
|---|---|---|
| Far cloud layer from (km) | `far_layer_from_km` | 200 |
| Far cloud layer full at (km) | `far_layer_full_km` | 400 |
| Far cloud layer sunlight | `far_layer_sun_gain` | 0.46 |
| Far cloud layer sky light | `far_layer_sky_gain` | 0.75 |
| Far cloud layer slant coverage | `far_layer_slant` | 0 |
| Far cloud layer coverage bias | `far_layer_cover_bias` | −0.19 |
| Far cloud layer density | `far_layer_density` | 0.26 |
| Far cloud layer edge softness | `far_layer_softness` | 1.5 |
| Far cloud layer low-Sun light | `far_layer_low_sun` | 0.21 |

Without UI (`clouds_v2` keys in `settings.json`): `full_res_moving_mode` (1), `sparse_block` (2),
`sparse_block_still` (3), `sparse_block_orbit` (4), `sparse_block_orbit_moving` (1), `orbit_gate` (1),
`orbit_turn_px_s` (480), `orbit_turn_px_frame` (16), `orbit_burst_px` (64), `orbit_wait_s` (0.8),
`orbit_wait_frames` (16), `orbit_jump_frames` (64), `orbit_jump_s` (1.0), `orbit_zoom_frames` (32),
`orbit_turn_accum` (8), `smooth_moving` (0.5), `history_depth_test` (0), `reproj_wind_vertical` (0),
`history_jump_frac` (0, i.e. 20 km), `history_time_jump_s` (30), `sun_volume_max_step_s` (1; Ultra 1e6),
`sun_volume_timelapse` (1), `far_layer_min_share` (0.03), `far_keep_storms` (1).

## Where in the code

- `src/simulations/SatelliteSimCloudsV2.cpp`: `fillCloudsV2Params()` (rate decision, orbit gate, history validity,
  reprojection inputs, smooth-tile gating), `recordCloudsV2()` (pass order, ping-pong history and barriers),
  `createCloudsV2Targets()`, `createCloudCombine()`; `computeCloudExtent()` / `computeHalfExtent()` for the grids.
- `src/simulations/SatelliteSim.cpp`: `updateOrbitRenderScale()`, `refreshRenderScaleNow()`; `requestPhoto()`,
  `updatePhoto()`, `endPhoto()` (the HQ photo and its running mean).
- `src/simulations/SatelliteSimCinematic.cpp`: `cineTick()` (the HQ export's running mean).
- `src/simulations/SatelliteSim.h`: `cloudFarBlend()`, `cloudFarKeep()`, `cloudsV2MarchRuns()`.
- `shaders/cloud_v2_march.comp`: `cv2AirOD()` air split bisection, `CV2_FAR_KEEP` storm keeping.
- `shaders/cloud_v2_tiles.comp`: the adaptive tile vote (mode 0), the smooth-tile classification (1) and fill (2).
- `shaders/cloud_v2_resolve.comp`: reprojection, surface classes (`cv2SameClass()`), clamping, the spike ceiling
  and deposit limit (`CV2_SPIKE_CEIL`, `CV2_STILL_FIREFLY`), blending, age, depth interpolation, the opaque-distance
  vote and distance history.
- `shaders/cloud_march.comp`: the post pass, `dustCloudsCS()`, the ground shadow lookup, the derivatives.
- `shaders/cloud_v2_combine.comp`: the full-resolution combine.
- `shaders/cloud_v2_far.comp`: the far layer; `cv2FarColumn()` in `shaders/include/clouds_v2.glsl`; `cfSlabLit()` in
  `shaders/include/cv2_far_lit.glsl` (with `cfDensityScale()`). `tools/harness/far_fit.py` fits the far layer's
  settings against the march on five views (four broken-cumulus views under a 6° Sun and a near-overcast tropical
  deck under a 75° Sun, nadir from 600 km), `--iters N` rounds.
- `shaders/include/common.glsl`: `cv2FarShareAt()`.
- `shaders/include/cloud_occlusion.glsl`: `cloudPointVisibility()`, `cloudPointVisibilityAt()`, the emissive flag,
  `smokeAirSplitM()`.
- `shaders/sat_sky.frag`: the composite of the cloud targets and the far layer.
