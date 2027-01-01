# Points, bloom and glare

How point sources are drawn: satellites, stars, planets and far city lights all become Gaussian sprites from
one shared point-spread model, depth- and cloud-tested against the background, with a quarter-resolution bloom
and full-resolution glare on top. The photometry that decides *how bright* a satellite is belongs to
[Satellite photometry](../simulation/photometry.md) and [Seeing a satellite from the ground](../simulation/visibility.md);
satellites large enough to resolve are drawn as [meshes](satellite-meshes.md).

## The visible list

Satellites reach the screen through one **compact visible list** (`satVisibleBuf`, records of `GpuSatVisible`,
32 bytes), with its counts and indirect arguments in `satListBuf`:

1. `sat_orbit.comp` appends every satellite above the observer's horizon, one shared-memory count per
   workgroup and one global atomic per 64 satellites, and keeps the indirect arguments current with
   `atomicMax`.
2. `sat_flare.comp`, dispatched indirectly over that list, finishes each record **in place**: the day,
   twilight (`clamp(-sin(sunEl) * 5, 0, 1)`, held at the sunset day-term floor) and Moon (phase-law light, not lit
   fraction) sky dimming, line-of-sight extinction, the naked-eye sky gate (`skyGateAt()` from `updateStars()`)
   and light pollution, the mesh hand-off and the sprite size. A formation is gated on the light the **eye** sums
   over it ([The naked-eye gate on a formation](#the-naked-eye-gate-on-a-formation)). Its output brightness is the
   **displayed effectFlare** (see
   [Displayed brightness](#displayed-brightness)), with 0.008 equal to magnitude 6 before the display shift.
3. `city_sprites.comp` appends finished records for far city lights; launch pad lights, rockets and re-entry
   fireballs are appended the same way (see [Launch visuals](launch-visuals.md)).
4. The point, flare-source and glare draws are `vkCmdDrawIndirect` over the list.

| Field | Meaning after `sat_flare.comp` |
|---|---|
| `skyDir` | unit direction in observer ENU |
| `flareIntensity` | effectFlare |
| `color` | `packUnorm4x8`, eclipse-tinted |
| `angularSize` | sprite edge in pixels, from the PSF |
| `rangeM` | distance (m); 0 for stars and planets |
| last float | before photometry the mesh's on-screen size (`meshPx`); after it, the glare of a still point-like mesh (`glareFlare`); −1 marks a city sprite |

!!! warning "Invariant"
    Slot order in the list is nondeterministic (atomic append). That is harmless only because every point
    pipeline blends additively (ONE/ONE) and writes no depth. Never key anything per satellite off
    `gl_VertexIndex` in these shaders: it is a list slot, not a satellite index. The satellite index of a
    slot is in `satVisibleIdxBuf` (0xFFFFFFFF for a city sprite, which picking skips).

Stars and planets have their own small host-written buffers in the same record format, filled each frame by
`updateStars()` and `updatePlanets()`, and drawn with `star_point.vert/.frag` (planets with twinkle off).

## Displayed brightness

A satellite's record carries one value that the point, the bloom, the glare, the sky glow bins and the ocean
glints all read: the physical effectFlare times three display factors. The record is not capped: a flare of
magnitude −10 carries ten times the light of one of −7.5, and its point and glare show it.

\[
F_\text{disp} = F_\text{phys} \cdot 10^{0.4\,g} \cdot k_\text{resolved} \cdot n_\text{merge},
\qquad g = \text{exposure gain} - \text{satellite adaptation}\ (\text{mag})
\]

The point-style UBO's reference and limit magnitudes already carry the exposure shift for stars and planets, so
`sat_point.frag` adds \(g\) back to a satellite's magnitude before `pointPsf()`. The effect is that bloom and
glare follow the exposure exactly as the point does. \(g\) is `SatelliteSim::satDisplayGainMag()`, passed to the
shaders as `satGainMag` in `GpuPointStyle`.

**Resolved satellites.** A model satellite stops being a point once it covers a few pixels. Its effective
diameter is \(d = \text{meshPx}\sqrt{\text{fill}}\), where `meshPx` is its bounding diameter on screen and *fill*
is the type's mean projected area over its bounding disc (about 0.10 for a Starmind satellite, 0.25–0.32 for a
Reflect Orbital mirror), carried in the record colour's alpha. Over a logarithmic ramp in \(d\) from 0.15 to
3.0 px (`smoothstep(log2(0.15), log2(3.0), log2(d))`), the sprite blends geometrically from the point-style
brightness to the model's own mean surface brightness through the sky exposure and tonemap (`resolvedSatFlare()`):

\[
\text{peak} = 1 - \exp\!\left(-\frac{k_\text{phys}\,F_\text{raw}}{N_\text{px}}\right),
\qquad k_\text{phys} = \frac{\pi \cdot \text{skyExposure}}{K_\text{flux}\cdot \text{brightnessScale}\cdot \Omega_\text{pix}}
\]

with \(N_\text{px}\) the object's area in pixels. Distant ground-view satellites (well below 0.15 px) keep
exact star parity, while pulling away from a model spreads the sensitivity transition across range so
\(1/r^2\) dimming cancels it. The sprite spreads over that area (\(\sigma^2 = \sigma_0^2 + N_\text{px}/2\pi\))
with its drawn flux kept, and never reads brighter than the unresolved point. To keep grey diffuse or earthlit
resolved sprites from igniting white bloom pillows beside 3D models, `sat_flare.comp` packs `bloomGlareKeep`
into the output colour's alpha: 1 for unresolved points, stars and city sprites, ramping to 0 where a resolved
sprite's mean displayed brightness falls below `0.8..2.5` in sky-exposure units. The point style is white at
about magnitude 1.5 and a model's pixel at about −7.5: without the blend a satellite a few pixels wide would be a
blazing point beside a grey model.

**Satellite adaptation.** A camera or an eye adapted to a bright resolved satellite, or to the lit Earth, does
not see faint points. Every point (satellites, stars and planets) is dimmed by

\[
A = \min\!\left(\max\!\left(2.5\log_{10}(1 + S/0.003),\ 2.5\log_{10}(1 + M/0.01)\right),\ 8\right)
\]

magnitudes, times "Satellite adaptation", eased with a 0.25 s time constant as it rises and 2.5 s as it falls.

- \(S\) is the drawn models' light over their **adaptation field**, in the sky exposure's units. An eye looking at
  a model adapts to the luminance around it, not to the frame's mean: the field is CIE 88's \(L_{20}\), a 20° cone
  on the line of sight. For each model on screen the light of the models within 10° of it is summed (membership
  eased over 8° to 12°, so a model crossing the cone's edge does not step it) and divided by the cone's pixels, or
  by those models' own area on screen (bounding disc × the type's fill) when they cover more, so \(S\) never exceeds
  their mean surface brightness. The brightest cone wins. A frame narrower than 20° is the field, and \(S\) is never
  below the frame mean. A sunlit Starmind satellite 100 m away fills about 4 % of a 54° frame: over the whole frame
  it would cost the points 0.54 mag and leave the Milky Way at full strength behind it; over its cone it costs
  2.9 mag. A model a few pixels across spreads its light over the cone and costs nothing.
- \(M\) is the exposure meter's mean of the displayed frame. It counts only above the air (ramped in from 40 to
  100 km of eye altitude) and only with auto exposure on; on the ground the day, Moon and light-pollution
  suppression already do this job.
- A bright resolved satellite (\(S\) from 0.02 to 0.2) also lets the auto exposure stop down at night.
- The same magnitudes dim the Milky Way's band and the natural night sky's veil
  ([Atmosphere and sky](atmosphere-and-sky.md#milky-way)).

**Formation merge.** A formation cluster narrower than a few pixels would draw as several overlapping points, and
the display response (flux to the power 0.8) reads several overlapping points brighter than one point of their
summed light, with none of them glaring. So as a cluster shrinks from 3 to 1 px across, `sat_orbit.comp` gives its
slot-0 member N times its light and fades the others (`constIdx` bits 8-15 hold the cluster size, bits 16-23 the
member's slot). The merge applies to the drawn point, bloom and glare only. The sky glow bins and ocean glints
keep each member's own light, so a merged leader cannot brighten the whole sky through a per-bin maximum. The
selection panel and the info window show the formation's combined magnitude.

### The naked-eye gate on a formation

The merge is about pixels; the naked-eye sky gate is about the eye, and it judges a formation by what the eye sums,
whatever the merge setting and whatever the window's size or field of view. A cluster no wider than the eye's
summation diameter (Ricco's area) is one point to it, and every member is gated on all \(C\) members' light. A
cluster three times wider is \(C\) separate points, each gated on its own light × \(C^{1/3}\): the gate's response
rises as \((I / I_\text{lim})^3\), and \(C\) points are \(C\) chances to see one. Between the two the factor blends
smoothly (`gateF` in `sat_orbit.comp`, carried to `sat_flare.comp` in the pre-photometry sprite size).

The summation diameter follows the adaptation (`formationGateArcmin`, set by `updateStars()`): 3 arcmin where the
cones set the limit, that is where the darkest direction of the sky is brighter than 17.3 mag/arcsec² (twilight, a
city, moonlight), 8 arcmin under a dark sky, where the rods pool wider, and linear in the sky's magnitude between
17.3 and 19.3. Through a zoom of magnification \(M\) a cluster is \(M\) times wider to the eye. A rule in screen
pixels would make the same sky show more rings in a wider or a smaller window: 2 to 6 px is 8 to 23 arcmin at a
70° field on 1080 px but 26 to 79 arcmin at 120° on 900 px. See
[Seeing a satellite from the ground](../simulation/visibility.md#formations-and-the-eye).

## The shared point-spread model

`shaders/include/point_style.glsl` (`pointPsf()`, CPU mirror `SatelliteSim::pointPsf()`) maps an apparent
magnitude **as drawn**, after every dimming term, to a Gaussian. Satellites, stars, planets and city lights all
use it, so a magnitude-3 satellite looks like a magnitude-3 star.

\[
D = 10^{-0.4\,\gamma\,(m - m_\text{ref})} - 10^{-0.4\,\gamma\,(m_\text{lim} - m_\text{ref})}
\]

- \(D \le 1\): a Gaussian of peak D and sigma \(\sigma_0\).
- \(D > 1\): the point saturates. Its sigma grows as \(\sigma = \min(\sigma_0\sqrt{D},\ \sigma_\text{max})\) with
  peak \(\min(D\sigma_0^2/\sigma^2,\ 1)\), so the drawn flux keeps growing as D up to \(\sigma_\text{max}\);
  past it the core stays at white and the [glare](#glare) carries the rest. (A core allowed past 1 would only be
  clipped by the display, a hard-edged white disc.)
- The sprite edge is \(2(3\sigma + 1)\) pixels: three sigma plus a pixel of margin each side, never smaller
  than about 5 px, which keeps a sub-pixel point from flickering as it crosses pixel boundaries.
- Subtracting the value at the limit magnitude makes a point fade to exactly nothing there; `sat_flare.comp`
  writes a zero record past it, so faint satellites cost no fill.

Each shader converts its own units first: satellites from effectFlare (`satFlareToMag()`, 0.008 ↦ 6), stars and
planets from relative flux \(10^{-0.4m}\) (`relFluxToMag()`). Point sprites average their Gaussian PSF over the
pixel, keeping their drawn light constant at any sub-pixel position. The parameters live in a small UBO
(`GpuPointStyle`, rewritten every frame). The effective reference and limit magnitudes shift with the global
exposure, so stars and satellites dim with the sky's exposure (see
[Atmosphere and sky](atmosphere-and-sky.md#exposure)).

<a id="screen-scale"></a>
**Screen scale.** Every size given in pixels (the points' sigmas, bloom, glare, planet discs, water streaks, orbit lines) is in
pixels of a desktop monitor and multiplied by `SatelliteSim::pxScale()`. It is 1 on a desktop and a phone's device pixel ratio / 1.2 on a
phone, whose pixels are seen under a smaller angle. Peaks stay, so a magnitude keeps its look and its light per solid angle of sight.
"Point scale (0 = by screen)" (`photometry.point_screen_scale`, default 0 = automatic) sets it by hand.

**Seeing, twinkle and skyglow.** `star_point.vert` modulates each star's brightness (planets off) by the
refraction table's saturated Rytov scintillation index times three sines at 1.1–3.4 Hz × `refraction.speed`, using
a fixed per-star phase hashed from its catalogue index. Both star twinkle and the post-pass atmospheric turbulence
warp (`turb_warp.frag`) run on sim time and scale with `refraction.turbulence` (see
[The Sun as an object](refraction.md)). Light pollution uses one physical skyglow model (Falchi et al. convention,
natural sky = 22.0 mag/arcsec²): 394k night-map sources within 300 km (`skyglow_sources.bin`) summed by Walker's
law into a zenith ratio and per-sector directional excess (`photometry.skyglow_gain`, default 1.0), which feeds
the naked-eye limit grid shared by stars and satellites (see [Atmosphere and sky](atmosphere-and-sky.md)).

## Drawing points and occluding them

All point pipelines are additive, depth-test LESS, and **write no depth**. The background has already written
the nearest of terrain, sea, opaque cloud, mesh and Moon into the unified depth
([Rendering overview](index.md#two-depth-representations)), so the hardware test does the rest.

| Source | Depth z | Cloud test | Terrain and mesh test |
|---|---|---|---|
| satellites (`sat_point`) | their range, in the unified log encoding | `cloudPointVisibilityAt()`, per fragment, power 2 | hardware depth; a manual half-res test where the frame's depth holds no terrain (the plain low-res prepass below 100 % render scale) |
| stars, planets (`star_point`) | infinity (`kDepthFar`) | the filtered cloud alpha (any opaque cloud hides) × transmittance to a power | hardware depth, plus a cull inside the Moon's disc |
| city sprites | their range × 0.995 | as satellites | farthest of the 3×3 half-res `sceneDepthTex` texels around the pixel, with a soft edge (`smoothstep(0.92, 1.0, dMax / rangeM)`) |
| a sprite handing over to its mesh | 95 % of its range | as satellites | stays in front of its own mesh across 4–10 px |

**Cloud occlusion of a point** (`shaders/include/cloud_occlusion.glsl`). The cloud target's alpha is a **signed
distance in km**: ≥ 0 an opaque cloud, < 0 minus the mean distance of translucent cloud. For each of the four
texels gathered around the point:

- an opaque cloud nearer than the source hides it completely;
- a translucent cloud dims it by \(T^p\), faded in around the cloud's distance (±1 % + 300 m), so a cloud
  behind the source does nothing.

The four results are blended with bilinear weights. Testing per texel avoids filtering the alpha first, which
would blend a real distance with the no-cloud sentinel (−60 000 km) into something near 0 km at every cloud
outline and hide every satellite in front of it.

Kilometres, not metres: in an RGBA16F alpha any distance past 65.5 km would overflow to infinity.

**3D models hide the lights behind them.** The shared half-resolution depth holds no models, so lights on the ground (city
sprites, fires, lamps) and points mirrored in water ask the model pass itself: `behindMesh()` (`shaders/include/mesh_hide.glsl`)
reads its per-pixel distance at the window's resolution, without jitter. 0 means no model, a negative value one that covers less
than half the pixel. A light is hidden when the model stands nearer than 0.95 of the light's range (`kGroundLightNear`). The point, its bloom, its
glare, the glare clusters and the water points all use this test.

## City sprites

`city_sprites.comp` draws **far** city lights as point sources, so a distant horizon seen from the ground or an
aircraft is a field of crisp points where the surface can only draw the night map's blur. It walks a
world-fixed lattice whose cell grows with distance, in 7 levels (64 m cells out to 8 km, doubling per level, to
about 1000 km), and appends at most `kCitySpriteMax` = 131 072 records. A cell holds a light with a probability
set by the night map's density, a few metres above the DEM, above the sea-level horizon, within the city's
terrain limit, and only where a pixel spans more ground than "City sprites from (m/px)": near the eye the
ground pattern draws the lights instead. Each light's effectFlare follows the cell's area and \(1/r^2\), the air
along the slant path and scintillation, capped at 8 so it never glares. `sat_point.frag` tests each city sprite
against the farthest depth in the 3×3 half-res `sceneDepthTex` neighbourhood with a soft edge so grazing terrain
raster TAA jitter does not blink horizon lines while lights more than ~2 px below a crest stay hidden. Their
placement and colours belong to [Cities, farms and solar parks](cities.md).

## Bloom

The bloom is a quarter-resolution broad glow, built in three stages.

```mermaid
flowchart LR
  A["flare-source pass<br/>sprite seeds, Sun seed,<br/>mesh_bloom.frag"] --> B["flareSourceImg<br/>RGBA16F, 1/4 res"]
  M["mesh HDR target<br/>RGBA32F, full res"] --> C["glare_find.comp → glare_finalize.comp<br/>(per-instance mesh glints)"]
  B --> D["flare_blur.comp<br/>narrow H, narrow V,<br/>wide H, wide V + add"]
  D --> E["flare_composite.frag<br/>soft knee + glareAccumImg, additive"]
```

1. **Flare source** (`flare_source.vert/.frag`, its own render pass).
    - Each satellite seeds a small Gaussian of strength \(\operatorname{clamp}(\log_2(F_c)/2,\ 0,\ 4) \cdot \text{bloomGlareKeep}\),
      tested per fragment against cloud (`cloudPointVisibilityAt()`, power 1) and the half-res scene depth.
      \(F_c\) is the record's effectFlare \(F\) through a **soft ceiling** relative to the Sun's own seed,
      \(F_c = R F / (F + R)\) with \(R\) = 40 (`sunFlareRefIntensity`, passed as `FlareSourcePC::satCeilingBits`):
      linear for ordinary flares, saturating at \(R\), so no satellite's bloom outshines the Sun's while its
      ordering is kept. The same ceiling applies to the sky glow bins and the ocean glints, whose response is
      tuned to it; the point and the glare read the uncapped value.
    - The Sun adds its own seed (instance index 1), × its cloud transmittance and the share seen past the Moon.
    - `mesh_bloom.frag` adds the satellite meshes' light directly from the mesh lighting pass's HDR target (the larger of the
      energy-matched sprite seed and the displayed surface-brightness response scaled by `photometry.model_glare`;
      see [Satellite meshes](satellite-meshes.md#rendering-the-scene-meshes)).
2. **Blur** (`flare_blur.comp`, four dispatches, ping-pong between the source and a scratch image): a narrow
   separable 9-tap Gaussian (the corona right around each source), then a wide one (σ = 10 texels, about 40
   screen pixels, taps every 2 texels to 3.6 σ) scaled by "Flare streak" and added. Both are separable
   Gaussians, so the glow is exactly round with no truncation edge.
3. **Composite** (`flare_composite.frag`, additive, after the planets). Scaled by "Flare glow gain" × an eye
   adaptation gain (0.35 by day to 1 at night). A **soft knee on luminance** caps it: unchanged below 0.45,
   then an exponential approach to 0.8 with a continuous slope. The cap keeps a satellite's own core brighter
   than its glow, and the soft knee keeps overlapping glows of a dense constellation from flattening into white
   plateaus with hard edges. After the soft knee, the composite adds the full-resolution float sum from
   `glareAccumImg` in one write, so the glare stays above the bloom's ceiling without 8-bit sRGB rounding bands.

The bloom has no spikes: those are the glare.

## Glare

The glare is the sharp part of a bright source: a full-resolution sprite drawn into the dedicated `RGBA16F`
target `glareAccumImg` (cleared whenever satellites are on and composited in one pass by `flare_composite.frag`,
avoiding 8-bit sRGB rounding bands where overlapping glares meet). One profile serves every source, as a
camera's aperture gives every point light the same spikes (`shaders/include/glare.glsl`, `glareProfile()`):

- a **core**, a Gaussian about a pixel and a half wide (faded out for extended bright faces wider than ~3 px,
  where the mesh's own blazing surface is the core);
- a tight **halo**, \(\exp(-r / (0.05R + 1.5))\), widened to wrap extended bright faces;
- **spikes** ("Glare spikes" of them), each with its own hashed length (45-100 % of the radius), brightness and
  angular offset, drawn as a line of **constant pixel width** so it stays sharp and anti-aliased at any radius,
  fading along its length as \((1 - r/\text{len})^{\text{falloff}}\), with softer inner pinch on extended faces;
- everything windowed by \((1 - x^2)^2\) to zero at the sprite's edge, so overlapping glares sum softly.

**Which sources glare.** A source's response (`glareLogB()`) is \(b = 0.5\log_2(\max(\text{effectFlare}, 1))\)
up to \(b = 6.0\), then a smooth asymptotic shoulder \(6 + 6\,(1 - \exp(-(b_\text{raw} - 6)/6))\) up to
\(b_\text{max} = 12.0\), leaving ground-view satellites unchanged while scaling smoothly up to close solar panels
and Sun-class Reflect mirrors. A source glares when \(b\) exceeds "Glare threshold". The sprite radius is

\[
R = \max\!\big(\text{sizePx} \cdot (0.6 + b - \text{threshold}) \cdot \text{near}(r),\ R_\text{ext}\big),
\qquad \text{sizePx} = \text{"Glare size"} \cdot H / 1080
\]

where \(R_\text{ext} = r_\text{bright}\,(1.6 + 0.35\,(b - \text{threshold}))\) expands the reach past extended
bright mesh faces of screen radius \(r_\text{bright}\), clamped to the device's maximum point size (up to 2048 px).

**Proximity** (`glareNearScale()`). `near(r)` ramps smoothly from "Glare near gain" at range 0 to exactly 1 at
"Glare near range" and beyond (and is 1 for an unknown range). A satellite seen from the ground keeps the
distance-tuned look, while a mesh resolved metres from the camera spreads a much wider glare. The range comes
from the record itself: a sprite's `rangeM`, a glint's stored range.

### Satellite glare

`glare.vert/.frag`, one point sprite per listed satellite, drawn into `glareAccumImg`. It takes the larger of
`flareIntensity * bloomGlareKeep` and `glareFlare` (the glare a point-like mesh hands back to its sprite).
Visibility is tested **once, at the source's screen position**: per-texel cloud occlusion and the half-res scene depth.

### Mesh glints

A resolved mesh accumulates its bright-region glare directly per instance rather than hunting 5×5 local peaks:

1. `glare_find.comp` (only in frames that drew meshes) scans the full-resolution mesh HDR target in 4×4 pixel tiles
   and accumulates per-instance specular solar glare into 512 `MeshGlareAccum` slots (64 B each). Like the bloom
   seed, it counts only the pixel's photometric share of the light, gated by **Sun-like** surface brightness
   `smoothstep(1.2, 6.0, l) * roughK` (where `roughK` ramps from 1 to 0 over roughness 0.04–0.10): sunlit solar
   panels (`pi*L/E` ~ 4–36), mirrors, and OSR radiators glare, while diffuse paint (`<= 1.0`), earthshine
   (`<= 0.30`), and rough metal (`>= 0.10`) never glare. Physical radiance `l * glareW` is summed in exact
   64-bit unsigned fixed-point (`kFluxScale = 16.0`), and centroid and tint weights
   \(\log_2(1 + \min(l, 65535))^2 \cdot \text{glareW}\) are summed in 64-bit fixed-point scaled by
   `kWeightScale = 65536.0` (\(2^{16}\)), giving `< 0.02` px centroid precision on a 1-pixel mesh while staying
   overflow-proof even on a 4K solid Sun.
2. `glare_finalize.comp` decodes each active slot, converts summed radiance to `effectFlare` via `inst.glareNorm`,
   scales resolved model glare by `photometry.model_glare` past `8 → 24` px, computes the bright-region screen
   radius `srcRadPx`, and appends up to `kMaxGlints = 512` entries to `GpuGlintList` (`include/glint_list.glsl`),
   storing exact per-instance range `length(inst.origin.xyz)`.
3. `glare_mesh_scene.vert/.frag` draw one glare sprite per entry into `glareAccumImg` via `vkCmdDrawIndirect`.

**Sprite-to-mesh glare handoff.** Below `5` px on screen, glare belongs 100 % to the sprite (`glare.vert`, with
range pulled to `0.95` to prevent self-occlusion); from `5` to `10` px it crossfades linearly in excess
\(s = \text{glareLogB}(\text{flare}) - \text{threshold}\) into the per-instance bright-region glare
(`glare_mesh_scene.vert`); above `10` px it is 100 % mesh glare. The CPU computes each instance's Sun-like
specular share (`glintShare`) with `glare_find.comp`'s own `smoothstep(1.2, 6.0, piL) * roughK` test: only that
specular share holds sprite glare through the diffuse fade-out, so a backlit, earthlit satellite many pixels wide
reads as a dark silhouette rather than a starburst.

### Glare clusters

A camera gives every point light the same spikes, so a tight group of bright lights (a formation, a launch pad's
floods, a lit Reflect ring) would draw as overlapping stars: a spiky tangle. `glare_cluster.comp` (after
`glare_finalize.comp`, over `drawVertexCount` of the visible list and up to `kMaxGlints = 512` mesh glints) sums
every source that glares this frame into a coarse screen grid, a tile about 1/68 of the view height, with weight

\[
q = \left(\frac{F}{F_\text{threshold}}\right)^2 \cdot \text{visibility}
\]

and the q-weighted position inside each tile. It uses `glare.vert`'s own projection, response and occlusion tests.
When the glare is drawn, each source takes \(w = q / (q + Q_\text{others})\), where \(Q_\text{others}\) is the grid's weight
within 0.8 of its glare radius less its own (smoothstep-windowed on each tile's centroid), and keeps \(w^2\)
of its spikes (`glareClusterKeep()`); as \(w\) falls its rays shorten and its halo strengthens slightly. A lone
source is unchanged, the brightest of a group keeps most of its star, and N equal neighbours each keep \(1/N^2\): a
tight cluster reads as a soft glow with at most a few spikes. The core is never reduced. The 3D view's
glare has no grid and is unaffected. Cost is within run-to-run noise.

**In a crowd the halos narrow.** Under a site lit by hundreds of Reflect mirrors, sources of magnitude −5 and brighter
stand inside one another's halos, and the halos would add up to one white sheet. `glareClusterKeep()` therefore also
narrows each source's halo, and the drawn point under it, by

\[
\left(1 + (n/6)^2\right)^{-1/4},
\]

with \(n\) the number of other bright sources within the same window, read from the same grid. The peak stays, so each
source remains a white point. The crowd is counted absolutely, not relative to the source's own light as the spikes are: a
dim light beside one bright one keeps its halo, and a faint satellite train has \(n < 1\) and does not change. The point
never gets narrower than 1.2 px. City lights and the phone build are left out. In a view from a lit site in the 50 000
mirror sky, white pixels fall from 14% of the frame to 1.7%.

!!! note
    Mesh bloom and mesh glints are not occlusion-tested: they come from the mesh's own rendered pixels, which
    the march's half-resolution depth may not hide behind thin terrain or cloud.

## Long exposures

The eye view has no trail overlay: every frame shows the points as they are now. Star trails and satellite streaks
are photographs. In photo mode the Landscape instrument on a fixed tripod, exposed for a minute, trails the stars
and streaks the satellites in electrons on a simulated sensor, with noise and units; a display-space accumulation
of tonemapped sprites has neither. See [Photo mode](../using/photo-mode.md) for the controls and
[Photo mode: the GPU side](photo-mode.md) for how the sensor is drawn.

## Settings

| UI label (tab) | `settings.json` key | Default |
|---|---|---|
| Point peak mag (Photometry) | `photometry.point_ref_mag` | 1.5 |
| Point contrast (Photometry) | `photometry.point_gamma` | 0.8 |
| Point limit mag (Photometry) | `photometry.point_limit_mag` | 8.0 |
| Point size (px) (Photometry) | `photometry.point_sigma_px` | 0.4 |
| Point max size (px) (Photometry) | `photometry.point_sigma_max_px` | 6.0 |
| Point scale (0 = by screen) (Photometry) | `photometry.point_screen_scale` | 0 (automatic) |
| Flare glow gain (Photometry) | `photometry.flare_glow_gain` | 0.0071 |
| Flare streak (Photometry) | `photometry.flare_streak_gain` | 0.37 |
| Glare gain (Photometry) | `photometry.glare_gain` | 0.18 |
| Glare size (px) (Photometry) | `photometry.glare_size_px` | 57 |
| Glare threshold (Photometry) | `photometry.glare_threshold` | 1.9 |
| Glare falloff (Photometry) | `photometry.glare_falloff` | 3.9 |
| Glare spikes (Photometry) | `photometry.glare_spikes` | 8.4 |
| Glare near gain (Photometry) | `photometry.glare_near_gain` | 8.0 |
| Glare near range (km) (Photometry) | `photometry.glare_near_range_km` | 0.1 |
| Glare cluster merge (Photometry) | `photometry.glare_cluster_merge` | 0.72 (0 = every light its own star) |
| Glare crowd shrink (Photometry) | `photometry.glare_crowd_shrink` | 1.0 (0 = halos keep their full size in a crowd) |
| Model glare (Photometry) | `photometry.model_glare` | 4.0 (0 = off) |
| Skyglow (Light Pollution), x calibrated (Photometry) | `photometry.skyglow_gain` | 1.0 |
| Resolved satellites (Photometry) | `photometry.sat_resolved` | 1 |
| Satellite adaptation (Photometry) | `photometry.sat_adaptation` | 1 (range 0-2) |
| Merge formations (Photometry) | `photometry.formation_merge` | 1 |

The glare defaults are the values tuned on screen for satellites seen from the ground at a distance; the
proximity scaling leaves exactly those untouched beyond the near range. City sprite settings are on
[Cities, farms and solar parks](cities.md).

## Where in the code

- `shaders/include/point_style.glsl`, `shaders/include/cloud_occlusion.glsl`, `shaders/include/mesh_hide.glsl`,
  `shaders/include/glare.glsl`,
  `shaders/include/glint_list.glsl`.
- `shaders/sat_point.vert/.frag`, `shaders/star_point.vert/.frag`, `shaders/city_sprites.comp`.
- `shaders/flare_source.vert/.frag`, `shaders/flare_blur.comp`, `shaders/flare_composite.frag`,
  `shaders/mesh_bloom.frag`.
- `shaders/glare.vert/.frag`, `shaders/glare_find.comp`, `shaders/glare_finalize.comp`,
  `shaders/glare_cluster.comp`, `shaders/glare_mesh.vert/.frag`, `shaders/include/glare_mesh_vert.glsl`,
  `shaders/viewer_glare_find.comp`.
- `shaders/sat_flare.comp` (the displayed effectFlare, twilight/sky gate, resolved factor, merge),
  `shaders/sat_orbit.comp` (the formation merge's slot weights and the eye gate's `gateF`).
- `src/simulations/SatelliteSim.cpp`: the adaptation and its 20° field (`satAdaptLum`, `satAdaptMag`,
  `satDisplayGainMag()`), the per-instance `glintShare` and 5–10 px glare handoff in `recordMeshScene()`,
  `glareAccumImg`, `updateStars()` (sky gate, `formationGateArcmin`), and the skyglow model
  (`assets/textures/skyglow_sources.bin`, built by `tools/make_skyglow_sources.py`).
- `src/simulations/SatelliteSimTurbulence.cpp`, `shaders/turb_warp.frag`: seeing warp and `turbClock_`.
- `src/simulations/SatelliteSim.cpp`: `recordCompute()` (flare source, glare find/finalize/cluster, glare pass,
  blur), `recordDraw()` (points, stars, planets, composite), `pointPsf()`.
