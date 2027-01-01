# Photometry, point sources, bloom and glare, sky glow

Flare/magnitude conventions, the point-source model, bloom and glare, the sky glow SSBO.

Part of the subsystem notes (`docs/subsystems/`, map in `AGENTS.md` §4). Moved verbatim from
`CLAUDE.md` on 2026-11-03. Do not read this file whole: `python tools/outline.py docs/subsystems/photometry.md`
lists its sections and topics with line numbers. New notes go next to the section they belong to.

## Subsystem: Photometry / Shader Constants

**Sizes in pixels are in MONITOR pixels** and multiplied by `pxScale()` (`photometry.point_screen_scale`, 0 = automatic: 1 on a
desktop, 2.3 on an S22; `web/MOBILE.md` "The picture"): point sigmas, bloom and glare extents, orbit lines, water streaks,
planet discs. `pointStyle.px.x` in the shaders.

Photometry values are **runtime members** on `SatelliteSim`, synced each frame to `SatFlarePC` —
except `brightnessScale`/`mirrorBoost`, which the reflectance model in `sat_orbit.comp` reads from
`GpuSatTypeHeader` at the front of `satTypeBuf`. They are persisted in `settings.json` and adjustable in the settings window.

| Member | Default | Description |
|--------|---------|-------------|
| `brightnessScale` | 1.0 | global flux multiplier |
| `daySuppression` | 500.0 | sky background suppression ratio (sun) |
| `mirrorBoost` | 1000.0 | mirror peak multiplier (MIRROR_BOOST) |
| `visThresh` | 0.0 | visibility cull threshold |
| `highlightFlare` | 0.05 | fixed flare for highlight/census mode |
| `moonSuppression` | 4.0 | sky background suppression ratio (moon) |
| `skyglowGain` | 1.0 | x the calibrated skyglow model (`photometry.skyglow_gain`) — see "Subsystem: Light Pollution Dome" |
| `extinctionCoeff` | 0.18 | sea-level zenith extinction, magnitudes — see "Subsystem: Atmospheric Extinction" |

`effectFlare = flare / (1 + (dayBright × daySuppression + moonBright × moonSuppression) × atmFrac)`,
then `×= extinction` (line of sight), then `×= (1 − domeVal × 0.85)` (light pollution)
`magnitude = kMagRef - 2.5 × log10(effectFlare / kMagRefFlare)` where `kMagRef=6.0`, `kMagRefFlare=0.008`

**Point-source appearance (2026-09-23) — one model for satellites, stars and planets.**
`shaders/include/point_style.glsl` (`pointPsf(mag)`, CPU mirror `SatelliteSim::pointPsf`) maps an
apparent magnitude — AFTER every suppression and extinction term, i.e. as drawn — to a Gaussian
PSF: displayed flux `D = 10^(-0.4·γ·(m − refMag))` minus its value at `limitMag` (so a point fades
to exactly nothing there), drawn with sigma `sigmaPx` and peak D while D ≤ 1; brighter points keep
peak 1 and widen (`σ = sigmaPx·√D`, flux-conserving) up to `sigmaMaxPx`. Sprite edge =
`2·(3σ + 1)` px (≥ ~5 px, which also keeps the S2a sub-pixel flicker fix). Each shader converts its
own record units to a magnitude first — satellites keep `effectFlare` (`satFlareToMag`: the
flare_source bloom, picking and the UI read it), stars/planets `10^(-0.4 m)` (`relFluxToMag`).
Users: `sat_point.frag` + `sat_flare.comp` (sprite size, and a zero record past `limitMag` so faint
satellites cost no fill; highlight mode too), `star_point.frag` + `updateStars()`/`updatePlanets()`
(size every frame). Parameters: the five "Point ..." Photometry sliders (`pointRefMag` 1.5,
`pointGamma` 0.8, `pointLimitMag` 8.0, `pointSigmaPx` 0.45, `pointSigmaMaxPx` 6.0, persisted under
`photometry.point_*`) → `GpuPointStyle` → `pointStyleBuf`, a host-coherent UBO rewritten every frame,
bound as `descSet` binding 11 and `starDescLayout` binding 5. Until this, satellites (sigmoid core,
log-sized sprite with a range term) and stars (sqrt core, sqrt-sized sprite) had separately tuned
curves: a mag-3 satellite drew about as bright as a mag −2 star (Jupiter), a mag-5 satellite ~13× a
mag-5 star. Not unified yet: the bloom/corona (`flare_source`) exists for satellites and the Sun only.

**Satellite display (2026-10-07) — the record holds a DISPLAYED effectFlare.** `sat_flare.comp` writes physical
effectFlare x 10^(0.4 `satGainMag`) (exposure gain minus the satellite adaptation; `GpuPointStyle`'s former pads)
x the resolved-object factor x the formation merge, so the point, bloom, glare (which ignored the exposure before)
and the HUD's peak magnitude (corrected back by the gain) follow one value; `sat_point.frag` adds `satGainMag` back
to the magnitude (the UBO's reference magnitude already carries the shift for stars, planets and city lights).
- **Resolved satellites** ("Resolved satellites" `photometry.sat_resolved` 1): a model satellite's sprite fades
  from the point into its model's mean surface brightness (`resolvedSatFlare`, point_style.glsl: 1 - exp(-satPhysK
  x raw flux x extinction / its area in px), `satPhysK` = pi x skyExposure / (kFluxToFlare x brightnessScale x
  Omega_pix), exactly a model's mean pixel) over a logarithmic effective-diameter ramp `dEff = meshPx x sqrt(fill)` of
  `0.15 -> 3.0 px` (2026-11-30, was linear `0.8 -> 2.5 px`, leaving ground satellites at `dEff <= 0.11 px` untouched
  while letting `1/r^2` dimming keep Earth-lit pull-outs monotonic), spread over that size (sigma from the sprite size;
  drawn flux kept). `sat_flare.comp` packs `bloomGlareKeep = mix(1, smoothstep(0.8, 2.5, surfX), resolvedK)` into
  `sat.color.a` (read by `flare_source.vert`, `glare.vert`, `glare_cluster.comp`) so grey diffuse/Earth-lit resolved
  sprites do not ignite white bloom balls or starbursts beside 3D meshes (`issue_20261130_193030`). Never brighter
  than the point.
- **Adaptation** ("Satellite adaptation" `photometry.sat_adaptation` 1): points (satellites, stars, planets) lose
  max(2.5 log10(1 + S / 0.003), above the air 2.5 log10(1 + M / 0.01)) magnitudes, eased 0.25 s up / 2.5 s down,
  capped at 8: S = the drawn meshes' light in their adaptation field in the sky exposure's units, M = the exposure
  meter's displayed mean (auto exposure on: with `clouds_v2.auto_exposure` 0 the meter does not run and M is 0).
  The field (2026-12-10, issue_20261210_184158) is CIE 88's adaptation luminance L20: the models' light within a
  20 deg cone on each model (membership eased over 8-12 deg; the brightest cone wins) over the cone's pixels, or
  over the models' own area (bounding disc x `meshFill`) when they cover more, so S never exceeds their mean
  surface brightness; a frame narrower than the cone is the field, and S is never below the frame mean (the rule
  until then: `state` `exposure.sat_adapt_frame_lum`). The frame mean let a sunlit Starmind 100 m away (~4% of a
  54 deg frame, a 20 deg cone being ~5% of it) cost 0.54 mag with the Milky Way at full strength behind it; the
  cone makes it 2.89 (the band's contrast 24 -> 0.8 levels; the model's own pixels unchanged, it is not in
  `satDisplayGainMag`). The same model 30x farther (~25 px) spreads its light over the cone: 0.02 mag; that view's
  measured 0.16 is its cluster neighbours a few km off, lit surface ~1% of their cone (the frame mean: 0.01). A
  model in the Earth's shadow costs 0; a Reflect mirror's glint at 4 km stays at the cap (frame-mean S 27).
  Linear in covered area on purpose: L20 is a mean luminance. The ground keeps its day/moon/pollution suppression (the M term is
  gated above 40-100 km). User snapshot (Antarctic limb from 583 km) 2.7 mag; a Reflect mirror reflecting the Sun
  from 4 km, the cap. S past 0.02-0.2 also lets the auto exposure stop down at night (only as clipping asks).
- **Formation merge** ("Merge formations" `photometry.formation_merge` 1, sat_orbit.comp): over a cluster 3 -> 1
  px wide its slot-0 member draws N x its light and the others fade; the point's display response (flux^0.8) read
  eight overlapping members ~0.45 mag too bright and none glared. Drawn point, bloom and glare only: the sky glow
  bins and ocean glints keep the members' own light (a merged leader's 8x in a per-bin MAX brightened the whole
  night sky from the ground). Selection panel / info window: the formation's combined magnitude.
- **The sky behind a satellite is the stars' sky (2026-11-30, issue_20261130_173631 "Starmind Magnitude
  Calibration": a Starmind ring of combined mag 3.9 drew ~6x brighter than Fulu, mag 3.7, beside it, Sun 4.4 deg down).**
  sat_flare.comp now takes updateStars()' chain: (1) the twilight factor min(dayTerm, max(nightF, dayTerm0)), nightF =
  clamp(-sin(sun el) x 5) as the stars', dayTerm0 = the day term with the Sun on the horizon (the day is unchanged;
  below ~-1.3 deg it is exactly the stars'). `dayBright` is 0 below -3 deg, so satellites had no twilight term at all.
  (2) The naked-eye gate: updateStars' Ilim / Ilim_pristine grid (25 x 33, `kSkyGateGu/Ga`) rides in GpuPointStyle
  (`skyGate`, `skyGateGrid[207]`, 3360 B) to `skyGateAt` (point_style.glsl), faded out as the Sun rises 0 -> 5 deg; with
  it on, the linear city-dome dim steps aside (the city glow is in the gate, as for stars). Hashed into the orbit-cache
  key. (3) An unresolved formation is gated on its cluster's light: sat_orbit.comp packs 512 x round(2 x (gateF - 1))
  on top of |angularSize|, gateF = 1 + (N - 1)(1 - smoothstep(2, 6 px)) regardless of the merge setting; and the
  `visThresh` cull tests a merged leader x mergeF (it culled the leader on one member's light). (4) The Moon term uses
  its LIGHT relative to full (`SatFlarePC::moonLight` = moonDirENU.w, the phase law) not the lit fraction: at the
  default moonSuppression 16 a 22% crescent (light 0.021) took 1.6 mag off satellites and 0.02 off stars.
  Measured (report view, turbulence 0 so the twinkle does not pick the frame): drawn mag Fulu 8.89 / ring 8.72, peak
  17 / 18 over a sky of 11 (before: the ring 4.4 mag brighter). Fulu read "barely visible" partly because the paused
  frame caught its twinkle low (turbulence 0: peak 80). Twilight frames lose many faint satellites (the report's view,
  local maxima 923 -> 388). Residual: under a crescent the satellites' 1/(1 + 16 m) still dims ~0.3 mag more than the
  stars' 1 - 0.9 m. Harness: `state` -> `selection.gpu_record.drawn_mag`, `selection.star_record` {intensity, drawn_mag}.
- **A formation is one point to the eye only within the eye's summation diameter (2026-12-12, issue_20261212_223232).**
  The gate's cluster factor (sat_orbit.comp `gateF`) is gateF = mix(C^(1/3), C, 1 - smoothstep(1, 3, d / theta)), d the
  cluster's sky angle, theta = `SatelliteSim::formationGateRad()` (SatOrbitPC `gateClusterRad`, offset 84, the old
  padMask1) = `formationGateArcmin` / the zoom's magnification: 3' where the darkest direction's sky is brighter than
  17.3 mag/arcsec^2 (the cones set the limit: twilight, a city, the Moon), 8' under a dark sky, linear in the sky's
  magnitude to 19.3 (updateStars). Resolved, the C members are each gated on their own light x C^(1/3): the gate's
  response goes as (I / Ilim)^3 under the limit, so C chances at seeing one point add as C x I^3. It was the screen's
  2-6 px whatever the field and window (8' to 23' at fov 70 on 1080 px, 26' to 79' at fov 120 on 900 px). Why the
  eye still shows hundreds of Starmind points at Sun -4.75 (the report's view, 14 mm field az 116.5 alt 23, limit 2.75
  there, `stars skymag` 11.49 mag/arcsec^2): the photo truth list holds 45,230 streaks, 4,352 Starmind rings (median 6.2'
  across, p10/p90 4.3' / 12.2'), members V 1.6 to 7; 1,034 rings have a combined V brighter than the limit, 138 members
  alone are (203 rings with the brightest member x C^(1/3)). Eye points (5x5 maxima 15 levels over the sky, the field's
  box, 1600 x 900): 917 -> 844 at fov 120, 1598 -> 1212 at fov 40. Rings 6' wide sit at 2 theta in twilight, half
  summed. A point at the limit is drawn at ~20 % of white (the gate takes 0.75 mag there, the display's limit is
  `point_limit_mag` 8 + the exposure): the eye view shows points down to ~1 mag under the limit, stars and satellites
  alike (open: a display choice for the user).
- The mesh candidates carry the displayed flux and log2 of the share the resolved factor kept; the mesh's bloom
  follows the displayed sprite, its glints' glare (glareNorm) the unresolved one (a sun glint is not the mean
  surface brightness), normalised so bloomScale x glareNorm is unchanged.

**Bloom and glare (2026-09-24).** The bloom (`flare_source` → `flare_blur` → `flare_composite`) is a
quarter-resolution BROAD glow: a narrow separable Gaussian plus a wide one (σ 10 texels, "Flare
streak" scales it), exactly round, final result back in `flareSourceImg` (four dispatches — see
`flare_blur.comp`'s header). Its last pass was a six-spoke, then a 16-direction streak: a bright point
came out as a dotted starfish that stopped dead where the taps ran out. The composite's ceiling is a
soft knee on luminance (unchanged below 0.45, exponential approach to 0.8); it was a hard per-channel
`min(c, 0.8)`, which flattened overlapping glows into white plateaus with sharp edges.
The sharp part is the glare (`include/glare.glsl`): a full-resolution point sprite past
`glareThreshold` in the bloom's log response — a glint core, a tight halo, and `glareSpikes` spikes of
their own length and brightness, each a line of constant pixel width (anti-aliased at any radius)
fading along its length as (1 − r/len)^`glareFalloff`, windowed smoothly to zero at the sprite edge so
a crowd of glares sums softly. The first cut used the sun corona's angular noise (hundreds of rays,
an aliased centre) and a blue anamorphic streak the sun doesn't have; both are gone.
- Satellites: `glare.vert/.frag`, one sprite per listed satellite, flare source descriptor set,
  occlusion tested at the source's screen position.
- Mesh glints: `mesh_bloom.frag` writes each texel's mesh light in effectFlare units into the flare
  source's ALPHA (per-instance `GpuMeshInstance::glareNorm` = the sprite's effectFlare per unit of
  bloom seed; satellite sprites write alpha 0), capped at 1e4 per texel (glare saturates at 256; a
  Reflect mirror in its beam overflowed the RGBA16F target to inf, so its glint's position was NaN
  and the Sun in the mirror never glared). Which light may glare: only SUN-LIKE surface brightness
  (π·L/E 150 → 1500: the Sun in a mirror ~4e4, an OSR radiator ~2e3; a rough-metal edge, even grazing,
  < 50). While the mesh is still point-like (below `kGlarePointPx` = 12 px, gone by 36) its glare is
  the SPRITE's, at its centre: the keep list's z (glare keep) goes to `sat_flare.comp`, which writes
  effectFlare × it into the visible record's last field (the pre-photometry mesh size, free by then),
  and `glare.vert` glares on max(flareIntensity, that) (2026-09-25). Until then mesh_bloom counted all
  of a point-like mesh's light, so its one glare sat on whichever few texels of the small mesh were
  brightest and jumped about until the satellite was close. **Only the sun-like share of the light keeps that glare** (2026-10-07,
  `glintShare`: each lobe's sunlight x smoothstep(150, 1500, pi x its mean radiance), mesh_bloom's test): the rest
  (diffuse, glossy, earthshine) glares only while the mesh fades in (fadeIn -> fadeFull, 1.5 -> 3 px). Keeping all
  of it to 12-36 px drew a backlit, earthlit StarMind 17 px wide (mag -4.5 at 4.7 km, its mesh near black) as a
  full starburst, x7 by the near gain. A Reflect mirror's glint share is 1 (unchanged). **The dominant lobe's
  glint keeps the sprite's glare at every size (2026-11-12):** its share of the sun-like light (`glintDomShare`, x
  smoothstep(0.5, 0.9, the glint weight w)) holds the glare keep at max(point-like, it), and the mesh's glints give
  up the same share (`GpuMeshInstance::glarePoint`, mesh_bloom's 1 - it). Resolved, a white mirror spread its glint
  over thousands of texels each holding its share of the flux, and no 5x5 maximum glared: tracking a Reflect mirror
  from 5 km in its beam, the starburst was gone from ~80 px (`harness_runs/glare_before` / `glare_after`, fov 40 ->
  2.5, 19 -> 323 px). The Sun's image in a flat lobe is one compact region at glintDir, so its glare is the
  unresolved flux's there. The first cut let
  all of it glare: every edge and vertex of a close-up satellite flared (each a sliver of a very
  bright satellite's flux) and filled the 64 slots with ~400 px sprites, a large part of the close-up
  frame-rate drop. `glare_find.comp` lists every 5×5 local maximum past the threshold into `glintBuf`
  (`GpuGlintList`, `include/glint_list.glsl`, 64 max, its own indirect args); `glare_mesh.vert/.frag`
  draws them with the same profile. **Sub-texel position (2026-10-06):** a parabola through the log light of the
  peak texel and its axis neighbours (exact for a Gaussian lobe), blended toward the 9x9 near-peak centroid by how
  much light besides the peak's is in it (flat tops). At texel centres the glare moved in 4-px jumps with holds —
  the "wandering" glare of the release cinematic's mirror shot (`scripts/mirror_glare.satcmd`,
  `tools/harness/glare_track.py`: the glint list is in `state` -> `selection.glints`, host copy `glintReadBuf`).
- **Observer→satellite Rayleigh reddening (2026-12-07):** `sat_flare.comp` multiplies `satCol.rgb` (non-highlighted
  satellites) by `atmRayleighTint(colRay, pc.extinctionCoeff)` (`include/atmosphere.glsl`), reusing the curved-Earth
  molecular column `colRay = atmColumn(pc.obsECI, losECI, range, ATM_H_RAY)` already computed for scalar extinction.
  Excess column above 1 zenith airmass (`ex = max(colRay - 1.0, 0.0) * max(k * 4.0, 0.0)`) applies peak-normalized
  Rayleigh optical-depth differences (`vec3(1.0, exp(-0.06155 * ex), exp(-0.21823 * ex))`, matching `common.glsl`'s
  `BETA_R_BASE * H_R` so channels stay in `(0, 1]` for `packUnorm4x8` without clipping R). Zenith and deep-space views
  stay neutral; low-elevation and limb-grazing satellites warm cleanly across point sprites, bloom coronas, and
  diffraction glares to match reddened Reflect Orbital beams without changing reported magnitudes.
- **Unified per-instance bright-region model glare (2026-11-30, `issue_20261130_193030`):** replaced the quarter-res
  5×5 local-maximum peak hunter (`glare_find.comp` reading `flareSourceImg.a`) with a 4×4-tile per-instance reduction
  over full-res `meshColorImg` (`glare_find.comp` → `meshGlareAccumBuf`, 512 slots × 64 B → `glare_finalize.comp` →
  `glintBuf`, `kMaxGlints = 512`), plus a matching single-workgroup float32 reduction in `viewer_glare_find.comp`.
  Flux (`sumL`), centroid (`sumW/WX/WY`), and tint (`sumR/G/B`) all accumulate in 64-bit fixed-point (`kFluxScale = 16`,
  `kWeightScale = 65536`, 2026-12-01, `issue_20261201_184001`): per-tile `w * 65536 <= 2^28` gives `< 0.02 px` centroid
  precision even on a 1-pixel distant mesh while staying 130,000× below `2^64` on a 4K solid Sun, and `kMaxGlints = 512`
  matches `kMaxMeshGlareSlots` so dense clusters never drop glints via atomic races (`glare_cluster.comp` loops with
  stride 64 over `glints.vertexCount`). Each glaring pixel accumulates its physical specular radiance (`sumL * inst.glareNorm`),
  weighted centroid, tint, and glaring pixel count (`r_bright_px` +
  `gainScale` packed in `glintColor.a`, exact per-instance range in `glintPos.w`). Specular radiance threshold is
  `smoothstep(1.2, 6.0, l) * roughK` (replacing `150..1500`), so sunlit solar panels (`solar_cell`, `pi·L/E ~ 4..36`)
  and mirrors glare cleanly while diffuse/Earthshine (`<= 1.0`) and rough metal (`rough >= 0.10`) never do.
  `glareLogB()` (`include/glare.glsl`, shared by `glare.vert`, `glare_mesh_vert.glsl`, `glare_cluster.comp`) keeps exact
  `0.5 * log2(flare)` to `b = 6.0` and smoothly shoulders to `12.0` (`maxPointSize` cap 2048 px); `glareProfile`
  fades the 1.5-px pinpoint core and widens halo/spike reach for extended bright faces (`srcRadiusPx > 3 px`). Sprite
  glare hands off linearly in glare excess `s` over `px = 5 → 10 px` (with `range *= 0.95` preventing self-occlusion),
  and `photometry.model_glare` scales resolved model glare past `8 → 24 px`. `sat_mesh.frag` (`specCosMirrorSun`, visual
  render only) renders true mirrors (`rough < 0.005`) with an exact limb-darkened solar disc so GGX tails do not fog
  `SKY_REFL` reflections. GPU `flare` bucket on Shot 2 / Shot 4: 0.39 / 0.44 ms (down from 2.00 ms).
- **Proximity (2026-09-26, `glareNearGain` / `glareNearRangeKm`):** sprite radius =
  `glareSizePx` × (0.6 + s) × `glareNearScale(range)`, which ramps 1 → `glareNearGain` over
  `glareNearRangeKm` → 0, smoothstepped — exactly 1.0 at or beyond that range, for a range of 0
  (unknown / none) and wherever `glareNearGain` ≤ 1 (the off switch). So a source hundreds of km off
  — any satellite seen as a point sprite from the ground — keeps the distance-tuned look, while the
  viewer's model and a mesh resolved in the main view, metres from the camera, spread their glare
  `glareNearGain` (3) times wider. The range comes from data the record already carries — no extra
  pass, buffer or RTT: a sprite's `GpuSatVisible::rangeM` (`glare.vert`), a glint's `glintPos.w`
  (`glare_find.comp` writes `SatelliteSim::meshGlareRangeM`, the nearest mesh it drew this frame;
  `viewer_glare_find.comp` writes `ViewerGlare::rangeM`, the viewer camera's own `viewerDist`), both
  read back through the one `glareNearScale` in `include/glare.glsl`. `GlarePC`'s old `pad0`/`pad1`
  became `nearGain`/`nearRangeM` (metres). (Since 2026-10-20 `glare.vert` has its own `glarePipeLayout` and
  GlarePC is 128 B: the cluster grid below.)
- **Glare clusters (2026-10-20, issue 20261019_222938 "Glares": "clusters have always had a spidery, sea-urchin-y
  look").** `glare_cluster.comp` (recordCompute, after glare_find; 256 workgroups striding over the visible list's
  vertex count, + the mesh glints when glare_find ran) sums every source that will glare into a screen grid
  (`glareGridBuf`, a tile ~1/68 of the view's height, 3 uints a tile: the weights and the weighted position inside the
  tile, fixed point), each weighted q = (flare / the threshold's)^2 x its visibility (glare.vert's own projection and
  occlusion tests). `glare.vert` and `glare_mesh_scene.vert` then give each source w = q / (q + the others' q within
  0.8 x its glare radius, smoothstep-windowed on each tile's centroid) and keep w^2 of its spikes (`glareClusterKeep().x`,
  include/glare.glsl), with shorter rays and a slightly stronger halo as w falls: a lone source is unchanged (exact:
  measured <= 2 levels), the brightest of a group keeps most of its star, N equal neighbours each 1/N^2 (a soft glow).
  Core untouched (the halo: "The crowd" below). "Glare cluster merge" (Photometry, `photometry.glare_cluster_merge`, 0.72; 0 = as before;
  slot 38, the photometry arrays are [39]). Bindings: descLayout's 5-7 (cloud targets, depth) are also VERTEX | COMPUTE;
  glareMeshDescLayout = 0 the glint list, 1 the grid (VERTEX | COMPUTE); glarePipeLayout / glareClusterPipeLayout =
  {descLayout, glareMeshDescLayout}. The viewer's glare (`glare_mesh.vert`, SatMeshRenderer) has no grid (gridW 0); the
  body is shared in include/glare_mesh_vert.glsl. Cost within noise (Reflect ring from 20 km: 9.7 vs 9.6 ms GPU).
- **The crowd (2026-12-31, 50,000 mirrors).** Under a lit Reflect site hundreds of mirrors of mag -5 and brighter stand
  within one another's halos and 6-px points, and the sum was one white sheet. `glareClusterKeep().y` narrows both by
  (1 + (n / 6)^2)^(-1/4): n = the grid weight of the others in the window, counted in capped sources (2^12, s >= 3).
  Counted absolutely, not against the source's own weight as the spikes are: a dim light beside one bright one keeps its
  halo, a train (faint) has n < 1. The halo's sigma takes it in `glareProfile`; the point's in `sat_point.vert`, which
  reads the grid through set 1 and the push-constant fields only the stars use (`GLARE_OWN_PC`), ramped in over s 0..1.5
  and never under 1.2 px; city lights and phones (PHONE_LIST) are left out. The peak stays, so a source stays a white
  point. Setting "Glare crowd shrink" (`photometry.glare_crowd_shrink`, 1; 0 = as before; slot 56, arrays [57]);
  `GlarePC::clusterPk` holds it and the merge as two half-floats. `createDrawPipeline` runs after the flares' (it needs
  `glareMeshDescLayout`). Measured (1600x900, the user's settings, Topaz 2040-10-02T02:06Z): white pixels 14.0 -> 1.7 %
  of the frame with 50,000 mirrors (halos alone: 7.3 %), 0.70 -> 0.24 % with 5,000; a lone flare, the remote sky and the
  Twilight Starship bookmark unchanged (within the repeat's noise); GPU 19.6 / 19.5 ms; no flicker at 1x.
- **The glare is summed in float, then added once (2026-11-15, issue_20261115_131830 "Flare glare banding").**
  `glare.frag` and `glare_mesh.frag` draw into `glareAccumImg` (full swap extent, RGBA16F, `glareAccumRenderPass`:
  CLEAR -> SHADER_READ_ONLY, with external dependencies both ways), recorded in recordCompute right after the glare
  clusters and always cleared while satellites are on; `flare_composite.frag` adds it (binding 1, `texelFetch` at the
  fragment) after the bloom's soft knee, so the glare stays outside the bloom's ceiling as before. **Why:** the
  sprites used to blend one by one into the 8-bit sRGB swapchain, and every add rounds there: where tens of sprites
  overlap (a fresh launch train flaring), a halo tail under half a level vanished and one over it counted as a whole
  level, so the pile summed into stepped rings with a dark-grey rim around the white (row profiles: 6-8 jumps of
  6-15 levels with reversals, then 0). Measured at the report's view (`harness_runs/c01_repro` vs `c01_after`): in
  the 132x126 area, seams (a 1-px step >= 4 levels and > 2x the steps either side) 707 -> 3; the area's light +5.5 %
  (what the rounding dropped), the whole frame +0.6 %, a lone glare +0.2 %; GPU total 20.29 -> 20.24 ms (two launches).
Photometry sliders "Glare gain / size (px) / threshold / falloff / spikes" (`photometry.glare_*`),
plus "Glare near gain / near range (km)" (`photometry.glare_near_gain`, default 3.0, and
`glare_near_range_km`, default 400). The five glare defaults are now the values tuned on screen for
satellites seen from the ground at a distance — a release build's own `settings.json` (gain 0.684,
size 29.79 px, threshold 1.765, falloff 4.678, spikes 10), not the earlier untuned 1.0/48/0.3/2.5/10
— so a fresh install starts at the shape the proximity scaling must leave alone.
  **Measured 2026-09-26** (`harness_runs\nearcheck2`, the `viewer_glare.satcmd` g20/g21/g22 A/B,
  `imgtools` at threshold 2 on a 360×280 crop of the viewer — the only place this view draws a glint):
  gain 3 vs gain 1 changes 7.1 % of that crop (bounding box 363×378 px around the glint) against 1.5 %
  (162×150) for glare on-vs-off at gain 1, i.e. a ring ~4.6× the disc it surrounds → a radius ratio of
  ~2.4, and visibly a whole burst instead of a compact star. Over glare-off, a 120×120 window on the
  glint reads +17.3 mean luminance at gain 3, +3.8 at gain 1, +11.8 for the pre-proximity build
  (`viewer_glare_final2`, which has no `glareNearScale` at all) — so the near case restores something
  like the old on-screen size while the off case is the new release shape, ~1/3 of it. Nothing outside
  the glints moves: the g10 viewer crop and a 300×300 main-view sky crop are byte-identical
  (`mean_abs` 0.0) between the two builds with the low threshold both on and off. Two whole-frame diffs
  of the same pair are *not* comparable — the sun-pillar beam and the status bar's fps text change
  frame to frame — so A/B the crop.

`dayBright`/`moonBright` are elevation-ramp scalars (squared linear, sun/moon dot observer-zenith)
computed once per frame — **uniform across the sky, not per-satellite-direction**. This is an
accepted simplification for both (unlike light pollution below, neither has been made directional).
`moonBright` additionally omits the near-moon sky-brightening halo (real moonlight scatters more
strongly close to the moon's disc) — not built, no current plan to.

Stars (`SatelliteSim::updateStars`, CPU-side) apply the same three suppression sources
independently, with their own fixed (non-slider) response caps: `kStarPollutionMaxDim=0.85`,
`kStarMoonMaxDim=0.9`. Day suppression for stars is `nightFactorEff` (sun-elevation ramp), not
`dayBright`/`daySuppression` — a separate, older formula; the two were never unified.

## Subsystem: GpuSatInput (deleted 2026-09-22)

The 80-byte `sat_orbit.comp` → `sat_flare.comp` hand-off record no longer exists — see "Lighting
overhaul Phase 1" under "Subsystem: GPU Orbital Pipeline". Its job is done by the pre-photometry
`GpuSatVisible` encoding. Below-horizon and disabled satellites are simply never appended to the
compact list (Phase 1b); `sat_orbit.comp` also dropped the per-satellite `asin` that existed only
to feed `sat_flare.comp`'s duplicate horizon cull.

---

## Subsystem: Sky Glow SSBO

**Air toward the satellite (review 6):** `sat_sky.frag`'s glow loop weights each bin by the smaller of
the air along the pixel's ray and the air between the eye and the bin's direction (from the eye's height,
or the tangent height of a path below the local horizontal; Chapman airmass capped at ~35). From 40+ km
the pixel-ray weight alone lit the whole limb around every glaring satellite. Unchanged from the ground.

`sat_flare.comp` writes a spatial histogram + per-satellite flare list each frame → `sat_sky.frag` reads them.

**The bins SUM, since 2026-10-16** (issue 20261016_162337, the sky flickering with Kessler debris): each bin is the
summed displayed effectFlare (uint, `atomicAdd`, each flare capped at 1e6) of the flares past `GLOW_THRESH` 20
(~mag -0.8), and the glow's response is log2(sum / 300) / 4, clamped 0..1.5 (`kGlowRef`). It held the bin's brightest
satellite with log2(max) / 4, full at a single mag -3.5, so one tumbling -4 piece of debris lit a 51-degree patch of
sky as much as a whole Reflect site. A Reflect site (~150 mirrors at ~-3 in a bin, summed ~6000) gives ~1.1; a single
-4 glint 0. `GpuGlowBuf::peak` (floatBitsToUint max) feeds the HUD's peak magnitude. Harness `state` ->
`satellites.peak_magnitude / sky_glow_max_bin_flux / sky_glow_bins_lit`.

### GpuGlowBuf layout (std430)
```cpp
static constexpr int kGlowBins  = 64;   // 8 azimuth × 8 elevation cells (45° × 11.25°)
static constexpr int kMaxFlares = 8;    // per-satellite lens-flare slots

struct GpuGlowBuf {
    uint32_t bins[kGlowBins];           // atomicMax(floatBitsToUint(effectFlare)) per bin — wide Gaussian glow
    uint32_t flareCount;                // number of entries claimed (capped at kMaxFlares)
    uint32_t flarePad[3];
    glm::vec4 flareEntries[kMaxFlares]; // xyz=ENU dir, w=effectFlare — spiky corona + lens artifacts
};
// sizeof = kGlowBins*4 + 16 + kMaxFlares*16
```
`static_assert(sizeof(GpuGlowBuf) == kGlowBins * 4 + 16 + kMaxFlares * 16)`

`kGlowBins` and `kMaxFlares` must match constants in `sat_sky.frag`. `glowBuf` must be zeroed with `vkCmdFillBuffer` before each `sat_flare.comp` dispatch (floatBitsToUint(0.0) == 0u, so fill value 0 correctly marks bins empty).

---

## Subsystem: Satellite Light Statistics GPU Pass (`-DSAT_STATS`, 2026-12-07)

`sat_orbit.comp` compiled a third time with `-DSAT_STATS` (`sat_orbit_stats.comp.spv`, managed in `SatelliteSimSatStats.cpp`) reuses `orbitDescSet` (set 0) **read-only** (`#ifndef SAT_STATS` skips `nearCand`, `reflectBeams`, `beamGlowDome`, `occJobs`, `visible`, `listCount`) and accumulates full-roster sky statistics into a 5-slot set-1 buffer (`GpuSatStatsSlot`, 84,544 bytes/slot, indexed by unused `SatOrbitPC::padMask0`):

- **Slot 0**: live-frame telemetry (runs only while `satStatsChrome.open`, recording, or requested by the harness; executes outside `!satOrbitReuse` so it works even while paused).
- **Slots 1..4**: 4-sample-per-frame headless GPU sweeps (**Night** sunset→sunrise, **24h**, and **June 21 vs December 21 Solstices** at the current observer latitude) without disturbing the live camera or `simTime`.
- **Histograms**: 64 constellation slots × 5 disjoint elevation bands (`0–10°`, `10–20°`, `20–30°`, `30–45°`, `45–90°`) × 32 half-mag bins (`≤ -3.5` to `> +11.5`) for **both** Physical V (atmospheric extinction only) and Sky-Gated (day/twilight/moon/light-pollution suppressed), enabling instant zero-recompute CPU re-slicing.
- **Population metrics**: summed physical flux (`1e-5` mag-0 units) per constellation and elevation band (all sunlit + unresolved `mag ≥ 6.0` fog) for diffuse NSB brightening vs 22.0 mag/arcsec²; and summed transverse angular speed $\omega = v_\perp / \rho$ (`0.01 mrad/s` units) per `(elBand, magBin)` for the Bassa/Tyson expected trails-per-exposure formula across Rubin/LSST, Wide-field Astro, Deep-sky Scope, and All-sky Camera presets.
- **Exports**: `<user data>/exports/satstats_<series>_<sim time>_m<mag>_e<elev>_<phys|sky>.csv` (`sat-light-sim-stats-curve/1`) and `satstats_<sim time>_m<mag>_e<elev>_<phys|sky>.json` (`sat-light-sim-stats/1`); the cut is in the name (2026-12-07) so one sweep exported at several thresholds keeps every file.
- **No part occlusion.** The pass bins each lobe's flux unoccluded (the occlusion jobs are `#ifndef SAT_STATS`). A model that hides a face only by occlusion is overcounted: a coating plane over a painted box face (until 2026-12-07 the mitigated Starmind's film; still `starlink_v2_mini`, `_dtc` and `starlink_v3`, whose black box has a film plane 5 cm over its nadir face) counts the painted face's grazing glint. Model coatings as the surface itself (`make_starmind_mitigated.py` `bus_panels`).

---
