# Clouds v2 (the volumetric clouds)

The cloud field, shapes, layers, rain particles, march, resolve, lighting, perf passes, reviews. Storms / weather objects are in weather.md.

Part of the subsystem notes (`docs/subsystems/`, map in `AGENTS.md` §4). Moved verbatim from
`CLAUDE.md` on 2026-11-03. Do not read this file whole: `python tools/outline.py docs/subsystems/clouds.md`
lists its sections and topics with line numbers. New notes go next to the section they belong to.

## Subsystem: Clouds v2 — the volumetric clouds (2026-09-27; v1 deleted the same day)

Design log and status: `.plans/CLOUDS_V2_PLAN.md`. The only volumetric cloud renderer: v1's
`cloudMarchCS`, its ground shadow, its copy in `beam_self_march.comp` and its sliders are gone (there
is no toggle). Every tunable is a Clouds-tab slider AND a settings.json key under `clouds_v2`, so the
harness can sweep it (`set clouds_v2.<key>`). Cirrus (`cirrusMarchCS`) and the flat 2D layers are
still the older model (v1's ground fog was retired 2026-09-29 for the v2 fog + dust, below) and keep their own sliders ("Cirrus", "Flat layers" sections) — the old cirrus
only as the stand-in when the volumetric march is knocked out (see HIGH LAYER below).
- **One field** (`shaders/include/clouds_v2.glsl`, `cv2Field`) serves the view march, its light march,
  the ground shadow (`cloudGroundShadowV2`, cloud_march.comp) and beam occlusion (beam_self_march.comp).
  Weather cube (baked from the 8K map: coverage, classified type, precipitation, tropopause) x
  mesoscale fields on the sea-level sphere x 3D shape noise x detail erosion; 5 cloud types
  (`cv2Types`, SatelliteSim.h). Metric coordinates anchored at the observer's sea-level point (CPU
  double), like terrain detail — never an absolute ECEF position in float.
- **The map drifts** (~16 deg of longitude per 12 h), and every consumer reads ONE phase:
  `SatelliteSim::cloudDriftPhase()` = rate x (t - 2036-06-21) + `cloudDriftPhaseOffset` (session state;
  the default keeps the default rate's map exactly where rate x (t - J2000) put it). It used to be rate x
  the time since J2000 (~7500 rad), so any change of the rate threw the map to an unrelated longitude —
  and the intro FORCED its own rate (6.55e-6), which settings.json then saved: every intro silently moved
  the player's clouds. The intro now sets only the session offset. **The whole field is read in the
  drifted frame** (`cv2Drift`: the weather cube AND the noise volumes, anchors rotated on the CPU), so the
  clouds move with the map as one body, and the resolve reprojects that motion exactly (`extra.zw` = the
  drift since last frame, `obsDelta` = Rz(d) eye - prevEye + the shape wind's shift); `motion.x` is the
  volumes' relative slide it cannot follow, which raises the new-sample weight. A `time sun` jump moves
  the clouds — pick benchmark spots at a fixed time: `python tools/harness/find_cloud_spots.py <ISO time>`
  (assumes the default rate; a harness run from a user settings file should `set clouds.drift_rate
  0.0000065`).
- **Coverage** is the map's brightness remapped (`cover.xy`: clear below 0.12, overcast above 0.6);
  the raw value used as a fraction never let anywhere close over.
  **No cloud at zero coverage, continuously** (2026-11-14, issue_20261114_112011 "Clouds flickering on and off?";
  `cv2ZeroCoverLift`, UBO `cloudflip`, `clouds_v2.zero_cover_fade` 0.02, no UI, 0 = the old step). The low field draws
  cloud where `field > 1 - covT`, and its cells, morphology and the small-cumulus lift take `field` past 1 over much of
  any region, so any `covT` over 0 drew a whole fair-weather cumulus field while `cov <= 0 && covF <= 0` returns
  nothing: a step at zero. Since the 11-10 bake ("Clear below" 0, Coverage 0.42) a clear map region's coverage is the
  JPEG's noise floor (0-10/255) plus the evolution's growth offset, and there the ~20-km fraction (`covF`, mip 2) crossed
  0 back and forth as the two advected copies slid sub-texel through the 6-min window ("Weather evolution window" 0.1 h).
  At the report's spot (29.58 N 92.22 W, 2036-11-21 20:33-20:48 UTC, paused) the whole sky switched between cumulus and
  clear every ~2-3 sim minutes. Found by elimination: the UBO (every field copied from a cloudy frame into a clear one)
  changed nothing; a weather cube frozen at a cloudy time made the clear time cloudy; all three evolution terms off made
  it steady; the march with the zero early-out removed drew the cumulus at the clear time; painted test decks showed
  `cov` 0 near the eye at both times and `covF` > 0 only at the cloudy ones. (Bake variants judged with the occupancy
  clipmap on are unreliable: its cells are baked by the unmodified field and skip what a variant adds; use `cdc_skip 0`.)
  Now, at zero coverage, the threshold rises by `cloudflip.y` (0.75, past the field's largest value; `cv2LowA` and
  `cv2FarColumn`) and the cloud's margin `m0` falls by `cloudflip.z` x the same (2.7: the lobes, bubbles and turrets
  stand on the margin, and with only the threshold lifted they kept a full field standing at e = 0), both back to their
  own over `zero_cover_fade` of coverage. Cloud grows from nothing as coverage grows. Measured at the spot: every cloudy
  frame of the sweep had max(cov, 0.5 covF) <= 0.02 under the eye (a painted test deck at that threshold never showed),
  so the fair-weather field the step drew there was the map's noise floor; with the fade the region is clear at every
  time (shot 2's cumulus are gone with it), and ordinary cumulus regions (coverage 0.1-0.4) are unchanged. Tried and
  dropped: blending the copies' coverage after their clamps in the bake (no change: the mip-2 fraction already clamps per
  tap and per copy); the threshold lift alone (0.02 or even 0.3: the lobes kept the big clouds).
- **The shape is a 3D margin, not a heightfield** (2026-09-27): cloud exists where
  `m = e(x,y) + lobes(x,y,z) - g(z) - gBase(h) > 0`. `e` = how far inside the thresholded 2D field;
  `lobes` = inverted-Worley 1.75 km / 875 m / 440 m octaves in the SAME units as `e`, so they move the
  side surface sideways (cauliflower lobes, overhangs), faded with the footprint and damped near the
  base; `g(z)` = the strength needed to reach height z (convective z^1.2: small cells low mounds, cores
  towers; decks flat with a lumpy top, `alt.z` = flatness); `gBase` curls the base up toward the edge.
  **Why:** v1 and the first v2 cuts extruded a 2D presence under a height, and a heightfield cannot
  bulge: every cloud, down to the smallest puff, was a flat-bottomed can with vertical sides (the
  "cola can"). Noise on the TOP height moves a steep wall almost not at all — it has to be in `e`'s
  units. Deep types also read the cells two mips coarser (wider towers). Erosion is reduced deep inside
  (`form.z`) — full-strength erosion holed the interior and the sky showed from inside a cloud.
- **Decks** (2026-09-28): a deck's thickness follows the closed cells and a km-scale Perlin field
  (`deckVar`, `zTop`), a thicker part hangs lower, and every base is bumped in 3D by the lobes (`hbE`,
  `baseAmp` = 40 m cumulus .. 220 m stratus x `storm.w` "Base roughness"): from below an overcast is seen
  by the light it transmits, so its thickness is its texture. `CV2Field.deck/topH` let the march shadow
  a deck lit at a grazing angle by the path to its top (tens of km, far past the light march) — without
  it the terminator band glowed red from orbit.
- **Deep convection**: lobes and erosion storm.x ("Storm feature size", 2x) larger via second anchors
  (`anchorStorm`, `anchorStormDetail` — never scale an anchored coordinate: frac(a)/k pops when the
  observer crosses a period), erosion kept storm.y; **anvils** (`cv2AnvilSigma`, storm.z "Anvils"): an
  ice shield under the tropopause where the weather cube read ~30 km coarse and 25 km upwind says deep
  convection, 3 km thick at the core, flat domed lid, frayed outline; the Cb towers overshoot it by
  250 m. Straighter-walled deep towers (0.9 z^1.8) were tried and extruded vertical flutes: reverted.
- **Cells** (`cloud_v2_noise.comp` mode 2): three sizes of blobs (8/16/32 per period) in warped space,
  merged by a SOFT UNION and clumped by Perlin — max() of one or two sizes thresholded into Voronoi
  polygons from altitude.
- **Genera so far:** the low system's 5-type table (stratus .. cumulonimbus); nimbostratus = a
  stratiform deck thickened by up to 3.5 km where the map rains; a MID LAYER (`cv2MidSigma`, 2.8-7 km,
  `misc.w`, "Mid layer (Ac/As)"): altocumulus cloudlets in a thin lens where the low cloud is broken,
  translucent altostratus where it is stratiform, only where the map has cloud and a mid-level regime
  field (cluster Perlin) allows. **HIGH LAYER** (`cv2HighSigma`, 2026-09-28, `high`/`high2`, sliders
  "High layer (Ci/Cs/Cc)", density, "Cirrus stretch", "Cirrus wind"): at ~0.74 of the tropopause,
  cirrus streaks (the shape volume read with the along-wind coordinate = drifted longitude x R at a
  period that divides the equator an integer number of times — no antimeridian seam — stretched,
  meandered, sheared with height for fall streaks, combed by a 9x read), cirrostratus veils where the
  map is stratiform, cirrocumulus patches. Its samples are lit cheaply (`CV2Field.thin`: no light
  march, no ambient probe — it spans the whole sky). It replaces `cirrusMarchCS` and flat layer 1:
  `layers[1].enabled` is 0 while it is on and the march isn't knocked out. **The baked Perlin fBm is
  0.50 +- 0.057** (measured by replicating the bake in numpy): thresholds on it must be set against
  that spread — the first cut of the high layer used 0.5-0.7 and drew nothing.
  `cv2Field` = low + mid + anvil + high, so every consumer (march, light march, ground shadow, beams)
  sees them all.
- **Terrain-relative bases** (2026-09-28): the weather cube's ALPHA is the DEM height / 8 km, smoothed per mip
  (`cloud_v2_weather.comp` binding 3), read at the EARTH-FIXED direction (`cv2Ground`, the map drifts, the
  terrain does not); the tropopause it used to hold is a function of latitude (`cv2Tropo`). Low bases rise
  by 0.6 (decks) .. 0.9 (convective) x the ground, tops with them but capped at the Cb top; the mid layer by
  0.8x. Until then every base was above SEA level and the Andes/Tibet stood inside the cloud.
- **Varied bases, mid-level wisps, orographic lenses** (2026-11-05, night wave "vertical"; `clouds_v2.glsl`
  `cv2BaseShift`, `cv2LowA`, `cv2FarColumn`, `cv2MidSigma`, `cv2OroField`; UBO block `vert / vert2 / oro0 / oro1`; slots 528-535, 531 free).
  - The low base = type base + lift + `cv2BaseShift` (regional spread + condensation-level proxy) + per-cell offset - deck
    variation, clamped to [lift + 150, top - 400]. The regional term normalises the cluster Perlin like the fog / mid layer
    (`clamp((cl.a-0.5)*8.8, ±1.5) * alt.w`): the old `(cl.a-0.5)*2*alt.w` moved a 300 m setting by ±34 m (cl.a is 0.50 ± 0.057).
  - The LCL proxy: convective types -350 m over the sea (ground < 5-60 m), -250 m x rain, -200 m x (cov - 0.5), +1400 m over
    dry land (~20 km cover < 0.02-0.35, no rain) by day, +300 m over any land by day; decks -150 m sea, -150 m rain. The top
    rises by half a positive shift (desert cumulus are high AND tall); `anvil3.zw` carries +900 m x "condensation level".
    `cv2FarColumn` takes the same `cv2BaseShift` (no per-cell term), so bases agree at the near/far placement boundary.
  - Shell: `lo` widens by 1.5 alt.w x regional + 600 m x LCL; with rain on (default) shell.x is 0 anyway.
  - There is no fractus (scud) under raining bases: below a raining base the rain branch draws only the rain shafts
    (curtains squeezed 0.85 along the wind everywhere, `f.rain` 1). `vert.w` is spare; slider slot 531 is free; an old
    settings file's `clouds_v2.fractus` is ignored on load.
    History: fractus (2026-11-05, night wave "vertical"; "Fractus (ragged scud)", `cv2Fractus`, `CV2_FRACTUS` in the
    march and the clipmap bake) was a band 60 m .. 250-550 m under a raining base where the curtains' squeeze eased
    off and the shaft texel was thresholded into ragged shreds (sigma 0.006, 3-7 km from the eye, 80-250 m off the
    ground, seen from below only after issue_20261115_132950). Its integration fixes (flat-topped blue-grey blobs on
    the horizon, pale lenses from level with the band, a dark veil at 0.012) are in git history before 2026-11-18.
    Removed 2026-11-18 at the user's request (issue_20261118_210125 "Cloud wisps in rain": "these small little clouds
    that form at the top of rain columns aren't up to the look of the sim"): from under the base (Gulf of
    Tehuantepec, 20 m) it drew a grainy, speckled ragged layer under the raining base. Knockout (fractus 0) at the
    three shots removed it and nothing else; away from rain (cumulus from the ground at Sydney and from 3 km at Melbourne)
    the image is unchanged within the two-capture spread (0.58 / 0.98 levels vs 0.69 / 2.2). Cloud march 128 registers
    before and after (binary 703,872 -> 699,392 B); time unchanged within the A-A spread (shot 3 10.07 -> 10.23 ms, A-A
    0.25; shot 1 10.57 -> 10.66, A-A 0.17; 1920x1009, 3 interleaved reps). Evidence: qa/waves/20261118/evidence/c05/.
  - Mid-level wisps: `cv2MidSigma`'s low mode, 1.5-2.5 km + 0.8 ground, 260-460 m thick (>= 260: the CDC reads are 160 m
    apart), one shape fetch on its own anchor (`vert2.yzw`: anchorMid's, with the drifted frame's z squeezed x0.4, reduced
    in double on the CPU) -- the squeeze is a fixed linear map of the WORLD position, ~2.5x longer east-west than north-south at
    the equator, ~1.7x at 30 deg. (It was a squeeze of the eye-relative offset across the local east: centred on the eye, the
    wisps slid and changed as the eye moved, issue 20261105_084815. Any non-unit scale of `rSeaE` needs its own anchor.) sigma 0.03, where the low cover is 0.15-1 but not overcast and the
    cluster Perlin's a > 0.54-0.62 at "Mid-level wisps" 1 (about a fifth of the area; the slider widens it by 0.05 per unit). Measured (cumulus at 3 km, uncontended): the first cut over
    ~75% of the area cost +0.9 ms of cloud_march, this one +0.4. Reusing the low field's coverage through a global (to skip
    the mid layer's weather fetches) put the march at 249-251 registers.
  - Orographic clouds (2026-11-06, issue 20261105_174850; `cv2OroField` -> `gCv2Oro`, read by `cv2MidSigma` and `cv2Field`;
    where `CV2_ELEV_BINDING` is defined: the DEM is binding 25 of the march / CDC / lightning sets). NOT an object: a
    modifier of the layers the wind carries over the relief. Per sample, Earth-fixed, from the DEM: the streamlines' lift
    = e(0.1 lambda upwind) + 0.7 e(lambda) - 0.6 max(e(lambda/2) - e(0.1 lambda), 0), e = the DEM mip-1 relief's excess over
    the mip-2.3 massif (~5 km over ~13 km), lambda = 2 pi U / N (N 0.01 /s); saturating, x 1.5 km / (1.5 km + lift)
    (uncompressed, a fifth of the Himalaya condensed: one smooth plate tens of km across). The condensation lift:
    mix(1400, 300, `oro_moist` x a slow regional lat/lon wave) x the wind's dryness factor x 1.3 .. 0.7 with the mid
    layer's cover covM.
    - Mid layer: lifted by half the lift (sunk in the troughs, where its regime thins to 15%). Where the lift passes the
      condensation lift (rim over 80 m) its cloud condenses into a lens: a saucer centred in the layer, half-height
      0.5 (lift - dry) + 150 m (>= 150: the CDC's coarse reads are 160 m apart), flatter below, the cloudlets' texture
      kept at low contrast (floor 0.3: from 0 it tore dark holes through the lens), x1.5 density. Forms in moist air even
      with no altocumulus regime (covM > 0), never with "Mid-level amount" 0. Fuji: a saucer just downwind of the summit
      (with `oro_moist` 1); the eastern Himalaya: lens trains along the ridges, seen from the ground as sharp-rimmed almonds.
    - Low field: where the relief envelope (the 2.7 km DEM + 0.8 x its excess over the massif: the bare DEM under-reads
      the peaks the terrain detail draws, which poked ~1 km through a deck 900 m over it) stands 150-700 m prominent over
      the ~20 km ground the bases ride on, low cloud below envelope + 900 m gives way (ramp from envelope - 300 m): the
      deck lies in the valleys and the massif stands in a clear gap with cloud walls round it.
    - Replaced the lens OBJECT (`cv2OroSigma`, 2026-11-05: a cap + one lee lens from the DEM excess, with 1-4 stacked
      `fract` plates): from above it was a smooth blob with parallel stripes and chevrons (the plates) and lighting
      glitches (issue 20261105_174850). Flat land is unchanged (Kansas off/on: 0.01 levels mean, no pixel over 8).
    - Round 2 (2026-11-06, issues 20261105_201331 "too uniform and persistent, lighting odd", 20261105_201521 "sharp V";
      branch qa/20261106/lens-b). At `oro_moist` 0.75 (the user's) the threshold sat at ~540 m everywhere, all the time:
      every range wore smooth ribbons tens of km long. Now:
      - Wave-cloud days: `mo` = `oro_moist` x smoothstep(0.2, 0.6, wv), wv = 0.6 sin(23 lon + oro1.z) sin(29 lat + oro1.w)
        + 0.4 sin(37 lon - 19 lat - 1.3 oro1.z + 2) (oro1.zw turn over in ~3 days): the gate is open (partly) over ~33% of
        the area-time, fully over ~8%; closed, the condensation lift is 1400 m x dryness, past the saturating lift.
      - Finite lenses: the condensation lift moves with the cluster Perlin (+-225 m), the mid shape volume's `a` (+-220 m),
        and the 4-32 km Perlin of the closed-cell volume (`anchorCell`, read only inside a lens: +-300 m AND a cut,
        smoothstep(-0.4, 0.2, n)). Added to the lift alone the noise only frayed a crest lifted far past its threshold.
        Half-height (0.5 excess + 200 m) x (0.75 + 0.5 sh.g); texture x2.2 contrast, floor 0.4; density x3.5.
      - Smooth response: lift taps at DEM mip 1.2 over the mip-2.8 massif (were 1.0 / 2.3); the parting envelope is the
        mip-1 relief + 1.5 x its excess over mip 2.8 (was mip 0 + 0.8 x over 2.3), prominence from the same mip-1 read.
        The V roof over the 201521 ridge was the PARTING (it stays with "Mid-level amount" 0). At mip 1.5 for the envelope
        and prominence the prominence fell under its ramp at the reporter's ridge and the deck closed over the eye.
      - Lighting: neither the light march nor the march away from the light (the diffuse slab's far side, odBk) saw the
        lens (gCv2Oro is the main sample's alone), so the diffuse field took it for a wisp: grey-blue and flat. cv2MidSigma
        flags a lens with a negative deck share (strat - lensC); the key light takes od = max(od, sigma x (topH - h) /
        max(mu, 0.15) x lens share), and a lens sample (deck < -0.5) takes odBk from its own path to its base (the
        no-march formula). Measured on the 201331 view, lens pixels over clear ground vs the cumulus in the same frame
        (luminance p10/50/90 183/210/224, B/R 0.99): before 129/160/202, B/R 1.21; with od alone 130/164/191, B/R 1.15 (as
        with gCv2Oro kept live over the light march, 254 registers); with odBk too 127/215/225, B/R 1.00. The far side was
        most of it. (STV skipped for lenses, or ice off: no change.)
      - Cost (the live app's 1600x900 window, user settings, GPU shared with two other agents' apps; lens-a SPVs vs these,
        march + lightning + CDC): with no lens on either side the code costs nothing measurable (201331's place at +2 d,
        3 ABBA pairs, cloud_march 13.41 vs 13.36 ms; the reporter's view with both lens densities zeroed, 48.0 vs 47.7 ms
        under contention). At the reporter's own view cloud_march is +1.1-2.9 ms (quiet pairs 16.8-17.2 -> 18.0-19.7):
        lens-a's opaque ribbons covered ~33% of that frame and ended its rays 3-4 km above the cumulus; the broken lenses
        cover ~6% and the cumulus under the old ribbons is marched again. March at 128 registers.
      - Tried: the ribbon breaks from the cluster Perlin alone (8-64 km, +-450 m): a regional gate, the lens either gone
        or a ribbon; the lift taps at mip 1.6 / 1.4: lenses too weak to form at Fuji; envelope and prominence at mip 1.5
        (or +400 m, or 2.5 x the excess): the prominence fell under its 150-700 m ramp and the deck closed over the
        201521 eye; density x4 alone (lens-a): no change of colour (it was already opaque).
      - Test views: qa/waves/20261106/evidence/lens-b/final.satcmd (reporter views, lens / no-lens masks, the +0 / +6 h /
        +1 d / +2 d / +3 d series, Fuji 2036-11-21 04 UTC with `oro_moist` 1 -- the gate is open there then -- Kansas
        ground / 8 km), final2.satcmd + perf*.satcmd (ABBA), lenscolor.py (lens vs cumulus colour from a lens / no-lens
        pair).
  - **Registers:** computed inside `cv2Field` at every inlined march call site, the 2026-11-05 lens object put the march at
    251. The march (`CV2_ORO_EXTERNAL`) sets `gCv2Oro` at its ONE main sample, before `cv2Field`, and zeroes it right
    after: kept live across the light march it was 254 registers; zeroed, 128 (the light march does not see the terrain
    terms; a lens stands in its own path to its top, round 2 above; the STV sees it). The CDC and lightning shaders compute it in
    `cv2Field` (no cliff there): lenses and parting are in the occupancy clipmap and the Sun volume.
  - **Cost** (2026-11-06, the reporter's view of issue 20261105_174850, the live app's window, the user's settings; GPU
    shared with two other agents' apps, so frame times swung 17-68 ms): cloud_march, the 2026-11-05 lens-object SPVs
    (march + lightning + CDC) vs these, 16 ABBA pairs of 60 frames: median paired difference +0.2 ms; the three pairs
    taken while the GPU was quiet (march 9-12 ms) +0.16, +0.57, +1.26. The field costs one asin / atan and five DEM
    fetches per main sample over relief (ground > 250 m), nothing elsewhere. March at 128 registers.
  - Test views: qa/waves/20261106/evidence/lens-a/final.satcmd, final2.satcmd (the reporter's view; the same massif from
    the ground and 1 km up; parting with `cover_full` 0.35 and `mid_amount` 0 from 2.5 km; Fuji from the ground NE of
    Gotemba with `oro_moist` 1; the Bernese Alps 2026-11-11 10 UTC; Kansas on/off from the ground and 8 km);
    lift.py beside them models the lift field offline from the R8 DEM.
  - Test views: qa/waves/20261105/evidence/vertical/*.satcmd (Fuji from Yamanakako az 245 el 12 fov 40 with cover_clear
    0.9; Rainier, Aconcagua, Andes 12 km / orbit; trade cumulus ground / 900 m / 10 km; inland Darwin; a storm via
    `weather go 0` then the ground 35 km toward it).
- **Erosion detail fades with distance toward its MEAN, at full strength** (`df = mix(0.45, fetched,
  detailAmt)`). It used to fade the erosion toward NONE and then switch to the mean where detailAmt hit 0: a
  band of uneroded cloud just inside 4 x `detail_lod_start_m`, seen from orbit as a ring (~220 km out).
- **The source map is a JPEG**: its 8x8 blocks (~40 km) sit just above/below the clear threshold. Anything
  switched on by `cov > 0` alone draws them as straight-edged rectangles (the mid layer did; it now fades in
  with `smoothstep(0, 0.35, cov)`). Scale new layers by coverage, never gate them on it.
- **High layer from orbit**: its regime follows the map's coverage over ~150 km (weather mip 4) — cirrus
  lives with the weather systems — and its streaks come in bundles (the volume read 4x coarser; the CPU keeps
  the along-wind period count a multiple of 4). On noise alone it covered the globe in even splotches.
- **Cirrus shadows itself (2026-12-29, issue_20261228_181758; "Cirrus self-shadow" `clouds.cirrus_self_shadow`, slot 641):**
  `cv2HighSelfSun` (clouds_v2_layers.glsl) x the Sun on thin ice, below Sun elevation sin 0.3, in the march's key light, and in the far
  layer and the water's reflection (`gCfIceSun`). Without it a streak's far end was as orange as its Sun end. It is the path through
  the layer on the round Earth (half-thickness d: 80 km at 0 deg, 25 at +1; below the horizon the path sinks out, passes R(1 - cos e)
  lower and crosses the layer again 2R sin|e| on), times the layer's MEAN extinction from `cv2HighRegime` at the near and the far
  crossing (3 texture reads each), never the sample's own density along it: that was speckle (the setting of 2026-10-14, removed with the
  old shadow maps on 2026-10-22). Depth x 0.4 (g ~ 0.77), less the 0.2 the Sun transmittance volume holds. The low cloud under the
  sinking half of the path shuts it by its cover where its tops reach the path's lowest point; the rising half is in the volume.
  **In the march's key light only on the share of the light that the Sun volume's levels with knots along the ray do not give** (2026-12-30,
  above): those hold the layer's own shadow. The far layer, the water's reflection and the ice over a cloud's edge still take it whole.
- **Fibrous cirrus (2026-11-05, the user: "about there, but ... gooey"; ref qa/waves/20261105/refs/cirrus_uncinus.png):**
  `cv2IceFibres(p, lodR)` is self-contained (an anvil's fray or a cyclone's outflow can call it): p = the shape volume's
  coordinates, x along the fibres (stretched by the caller), y across, z up; every factor it applies to x is an integer
  (no seam). TUFTS: the Perlin (A) read 4x along / 1x across (elements ~3:1), y = smoothstep(-0.3, 1.1, sd + 0.5 x the
  B billow in sd): cirrus comes in patches with clear sky round them. STRANDS: the Perlin 4x across (~700-m cells at
  the 11 km period), height 0.5x, RIDGED (1 - smoothstep(0, 0.8, |sd|), squared) x a 3x finer ridged hair: thin bright
  lines where the stretched fBm crosses its median, dark between; read in a frame deflected by the tufts' positive
  excursion (+0.12 max(sd + 0.3, 0)^2 across): the strands bend round each element's head and fan out (hooks, feathers),
  one-sided, so they do not wind like stirred paint. Faded to their mean (0.32) from LOD 1.5-3.5 of the strand read.
  cv2HighSigma: ci = tuft (threshold 0.6 -> 0.12 with the regime, over 0.2) x mix(0.9, mix(0.04, 2.2, strands), "Cirrus
  fibres" `clouds_v2.cirrus_fibres` 1, ciHu.x); HEADS = tuft > 0.75 and sd > 0.9-1.8, x0.6-2.4 up the layer, x "Cirrus
  hooks" `cirrus_hooks` 1 (ciHu.y), which also bends the fall streaks: the along-wind lag is dep (2 + hooks x dep / 600)
  m (was 2 dep: straight slanted sheets) and a cross-wind drift hooks x dep^2 / 2500 m. The cluster meander is +-0.35
  period (was 0.7) and the bundles' crowding 0.5 (was 1.2): both read as marbling. Why it was gooey: two octaves of the
  stretched Perlin thresholded over 0.07 of a +-0.04 spread (a soft ramp over the whole field), so every streak was a
  smooth ribbon and the gaps never cleared; and the strands' height period moved a ridge ~a cell across over the layer's
  depth (blur from below). Same fetch count (bundle, tuft, strand, hair). Not in the far layer's look beyond what
  cv2HighSigma's far blend (LOD 1.5-4: the bundles' veil) already gave: from orbit cirrus is unchanged.
  Cost (interleaved A/B, contended GPU, cloud_march ms, A-vs-A floor in brackets, high_amount 2 at 7 N 170 W): ground
  looking up 5.15 [5.14] -> 5.21, 10 km across 9.11 [9.02] -> 9.32 (~+2%); 128 registers.
    - Cirrus flow map (2026-11-08, branch `weather-salvage`, from weather-v2's noise flow map, where the user found the
      cirrus "astonishing in motion"): `cv2CirrusFlow` displaces the fibres' coordinates (the fibres and their bundles; the
      regime, meander and cloudlets stay with the map) by the jet-level wind (`wind_field.glsl` wfWind at 10 km, less the
      fibres' own even slide `wind1.w` = "Cirrus wind" - the map's drift) x the time since the texture renewed. Two phases
      half a window apart ("Cirrus flow window" `clouds_v2.cirrus_flow_window_h` 2 h, 0 = off, slot 546; blend 0.15 each
      side, `cirrus_flow_blend`), renewals staggered by a ~3000-km field and jumped by a hash of the window index; within
      a blend the other phase's fibres are read too (cv2IceFibres twice) and mixed. Cost +0.25 ms from 400 km (28.1 vs 27.9
      GPU), 0 from the ground; march 249 -> 252 registers. The resolve still reprojects cirrus by the even slide alone.
    - The far side's depth beyond a 225-m footprint (2026-11-08, issue_20261106_172424 shot 2, the "phase boundary as a
      sharp ring"): its path estimate (`odBkA`, cloud_v2_march.comp) is capped at the far march's reach `cv2.ms.w`, what the
      field read inside the footprint measures, and the switch is blended over 150-225 m. Uncapped it was the whole column
      to the base: over a CDO or a deck from altitude the far clouds' diffuse field read a slab many km deep, brighter than
      the field-read disc round the nadir. Image change elsewhere ~4 levels mean (orbit, ITCZ storm walls a little more
      shaded). Still open: the clipmap's light (`cdc_light`) draws a faint rectangle (its level boxes) over a CDO from 36 km.
    - Flat bases (2026-11-08, issue_20261108_135011, the user: "pie-crust ends ... every cloud has a convex downwards bottom",
      "rain poke downs"): (1) the base curl `gBase` acts over 80 m above the bumped base (350 m before: every cumulus'
      underside curled up toward its edge). (2) A storm's margin stands on the low field's OWN base at that column
      (`gCv2BaseLow`, set in cv2LowA once the base is known; the cumulonimbus type's 900 m + 0.9 ground only where cv2LowA
      returned before it): the type's fixed base has none of the field's condensation-level spread, and under every storm
      cell the cloud hung hundreds of metres below the base around it, a V poking down into its rain from 600 m. March 252
      registers, unchanged.
    - The relief in the weather map (2026-11-08, cloud_v2_weather.comp, the user: weather-v2's clouds "breaking or flowing
      over mountains", "the elevation term ... cheaply"; v2 had no explicit term, the look came from its clouds moving over
      the fixed relief): along the climatology's low-level wind (the trades within ~25 degrees, the westerlies outside), the
      DEM at the level's scale 30 / 60 km upwind: a windward rise of 250-1200 m adds up to +0.25 cover, a ridge upwind
      300-1500 m over the point (the foehn gap) takes up to -0.35. Land only, `kWxOroK` (a constant: the bake's push
      constants are full). Frame cost: none (the bake's); the march's follows the cloud it adds (Andes from 350 km +2.8,
      Alps -0.4 ms, single runs).
    - **The Sun volume stays on in time-lapse** (2026-11-21, issue_20261121_162947 "the sun can pierce through huge storm
      clouds"; `sun_volume_max_step_s` 1 s; fillCloudsV2Params, `stvJump`). Time RUNNING never switches the volume off, at
      any rate and on any tier. Only a JUMP of the clock restarts it: the part of a frame's sim step that the time scale
      did not run (`clockJumpS`: a time set, a scrub, a bookmark's or a report's time) when it drops the screen history
      too (`history_time_jump_s`, 30 s), is past the limit AND past 4 x the frame before's -- a camera path's or a
      cinematic's sim channel steps the clock every frame without the time scale, and that is time running (no restart
      at 1 min/s or 5 min/s; faster, one where it starts). Ultra's 1e6 = no restart below the 600-s rule. Past 600 s
      of sim a frame (1 day/s; 1 h/s under 6 fps) every cloud history restarts each frame and the volume is off: at
      1 day/s the Sun moves 12 degrees a frame and there is no shadow to hold. Below that it lags by its rounds (32
      frames level 0, 64 the others; 16 for levels 0-1 while catching up): about 2 s of real time at any rate, which at
      1 h/s is 2 hours of sim and 30 degrees of Sun -- there the shadow is present but late (four runs of one 1 h/s
      view: the ground under a storm read shadowed in three, 0.85-0.92 x settled, and sunlit in one, 1.55 x, at the
      same instant; every level's valid share 1.0).
      `sun_volume_timelapse 0` (no UI) brings the cut-off back for an A/B in one app.
      *Why:* from 2026-11-08 (31527ceb) to 11-21 the volume was off while ANY frame advanced sim time by more than the
      limit, i.e. at 1 min/s from 30 fps down (2 s a frame; every tier but Ultra, a8677fa6). It is THE Sun shadow, so
      the ground's cloud shadow read 1, the god rays went and every cloud beyond its own light march was sunlit: under
      a storm at sunset the ground and the undersides turned orange with the Sun's glow on the horizon, grey again the
      moment time was held (the report's shots 2 / 3; the report's own state at shot 3: `sun_volume.on` false, frames 0).
      Reproduced at shot 3's view (a 1/30 s fixed step, mean luminance of a ground box / a cloud-underside box, ground
      R): 1x settled 27.9 / 43.4, R 37; 1 min/s 37.6-39.7 / 58-66, R 71-75 (= `sun_volume 0` with time held: 37.8 /
      59.0, R 75); with the volume kept 28.6-33.2 / 45-50, R 38-44, and no Sun glow (0.81-0.97 / 0.89-0.97 x the settled
      frame of each instant: the light under the storm rises 27 -> 41 levels over those 35 s of sim).
      *The cut-off's reason does not hold:* it was for storm shadows trailing growing towers at 5 min/s, read off
      artifacts.py, whose still scenarios key the path as `path key 0` + `path key T simadd=X` -- the sim channel on the
      second key alone, so the clock JUMPS X s on the first frame and stands still (probed: `path goto 1` of 4 gives
      +240 s; with `simadd=0` on the first key +60 s). With time really running (the same tool with that key fixed,
      `harness_runs/c07/artifacts_tl.py`; the ITCZ report, 1920x1009, 16 frames after 30, two runs each; cut off -> kept):
      1 min/s lag 10.3 -> 8.1 levels, lag16 17.8 -> 14.3%, ghostT 29.1 -> 25.4%, lagT max 127 -> 60; 5 min/s 12.3 -> 6.4,
      17.7 -> 9.4%, 26.9 -> 17.8%, 134 -> 27; 1 h/s 6.9 -> 5.6, 3.5 -> 2.6%, 5.5 -> 2.4%, 15.4 -> 13.2 (rev12 6.7 -> 5.5%).
      Cost at 1 min/s under the storm (RTX 3070 Ti alone, 1920x1009, three interleaved reps, `sun_volume_timelapse` 0 ->
      1): GPU 37.7 -> 32.0 ms, cloud march 23.8 -> 18.2 (without the volume the light march lights every sample
      itself); at 1x nothing changes (28.4 / 27.7 ms, the floor +-1.0; no shader change: the SPVs are the same bytes).
      *Tried, not kept:* dropping only the levels whose rays "cannot keep up" (a limit of 1 s x 4^level, the bake's 13
      workgroups dealt to the levels left: rounds of 5-16 frames). It holds the storm's shadow as well as the whole
      volume does (the boxes within 2% of it at 1 min/s and 5 min/s) but coarse levels alone shade a tower differently
      from the settled image: ITCZ ghostT 31.9% at 1 min/s, 44.8% at 5 min/s, 6.5% at 1 h/s with level 3 alone and
      20% with levels 2-3 -- worse than both the cut-off and the whole volume at every rate.
      *Not the volume's:* a time-lapse frame at sunset trails its own settled image whatever the Sun shadow does. The
      same view with NO volume in the run or in its reference: the ground box 0.78-1.66 x settled at 1 min/s, 0.59-1.46
      at 5 min/s; with the volume 0.67-2.8 x at 1 min/s, the 2.8 where the Sun is 0.1 degree up and the storm's shadow
      sweeps the box 54 -> 16 levels in two minutes of sim (every level forced on, as Ultra: the same within 6%). At 13 degrees of Sun: 0.81-1.27 (cut
      off: 1.2-1.95). The light of a paused frame arrives over ~30-130 frames after a hold.
      Also tried on 2026-11-08, no gain: weather-v2's evoK history (a3aa2ad) and the volume's lattice following the
      noise wind.
    - **Ultra keeps the light shafts in time-lapse** (2026-11-10, issue_20261110_190018 "Light rays under timewarp"). The
      shafts the user sees through a deck's gaps are the light march reading the occupancy clipmap's light (`cdc_light`):
      knocked out paused (`cdc_light` 0 or `cdc_skip` 0) the deck reads flat, with the Sun volume off they stay. The
      clipmap is off past `cdc_max_rate` x real time (4), so 10x already lost them (the report's shot 1), and the Sun
      volume went past `sun_volume_max_step_s` (until 2026-11-21: the note above; the key is the clock-JUMP limit
      now). Both are in the graphics-preset table: Ultra 1e6 / 1e6 (no cut-off, no restart), every
      other tier 4 / 1 (High = the defaults); a settings file saved at Ultra takes them at load (the named preset
      re-derives its row). artifacts.py on the ITCZ report at Ultra, cut-offs -> kept: 5 min/s ghostT 25.8 -> 20.0%,
      lagT max 72 -> 30 levels; 1 min/s 19.0 -> 11.0%, 71 -> 37 (the settled reference is lit by the clipmap and the
      volume, so keeping them in time-lapse is closer to it; the volume's ghost of 2026-11-08 did not return).
- **Debug view 7**: per-layer optical depth (red low incl. rain, green mid, blue anvil, white high) — the
  first thing to look at when a cloud artifact has an unknown owner.
- **Motion** (`cloud_v2_resolve.comp`): the new-sample weight and the clamp box follow PARALLAX (the
  reprojection at the cloud's depth vs at infinity) plus the clouds' own evolution — not total pixel motion.
  A rotation reprojects exactly; raising the weight during a pan swapped the accumulated image for the
  quarter grid's noisy samples (a knitted cross-hatch). In parallax all four pixels of a 2x2 block take
  nearly the same update. Check motion with `path play record=` (a settled `capture` hides it).
  - **The wind's share of the reprojection is HORIZONTAL** (`obsDelta`'s `windShift`, SatelliteSimCloudsV2.cpp;
    `clouds_v2.reproj_wind_vertical`, default 0 = horizontal only, 1 = the old 3D slide). The noise slides along the fixed
    ECEF `windDir` (up to ~45% vertical by place) but the layers' height profile stands still, so a deck's top does not
    move vertically: the vertical part is evolution, not motion. Reprojected in 3D (until 2026-11-08), a grazing view of a
    deck had its history walked up/down the screen by ~0.4 half-res px a frame at 1 min/s (5 km out), and the same vertical
    metres entered `eyePx` as parallax and clamped the history to the sparse grid's grain: the billows of
    issue_20261108_171948 vanished under time-lapse and came back on pausing. **How it was found** (so the next agent does
    not repeat it): a resolve variant with `outC = fresh` (true raw: `history_weight` is clamped to 0.15, `sky_taa_weight 1`
    is not raw either, smooth tiles fill from the history) showed the march's per-frame output the same paused and running;
    `time set` steps of 0.45 vs 0.55 s with time paused reproduce it without the time scale. Not the cause: the Sun volume,
    the clipmap, the rate / held / smooth-tile modes, weather evolution, storm objects, motion.x. Measured (band-pass
    2.5-10 px std of the deck, time-lapse frame / paused-settled at the same instant): 1 min/s 0.62 -> 0.69, 5 min/s
    0.62 -> 0.67. Dropping the HORIZONTAL wind share too (drift only) scored 0.73 at 1 min/s but 0.62 at 5 min/s: kept at
    0.9. What is left is real evolution inside the history's ~22-frame memory (the settled field decorrelates to 0.93 in
    10 sim s here) -- the noise's own vertical slide (the "noise slide" above), which no reprojection can follow.
  - **The ground bounds a pixel's distance** (`cloud_v2_resolve.comp` `tSurf` / `onSurf`, binding 11 = the march's scene
    depth, issue_20261115_133245 "Odd clipping on terrain"). The march stops at the ground, so nothing a ground pixel shows
    is farther than the surface: its reprojection distance is min(cloud distance, tSurf) (tSurf alone with no cloud of its
    own), and the eye-parallax floor's cap `capD` is tSurf. Before, a ground pixel with no cloud reprojected at infinity or
    at a far cloud's distance taken from the sky past the ridge (`dNear`), so its parallax was the 50-km floor's: "still"
    1 km from a hillside, history taken unclamped (`uK`) at the still weight. Dropping into a valley at walking pace, the
    hill rose over the sky and the clouds above the ridge stayed on it as blobs and stair-stepped bands, one per frame of
    the descent, fading over ~120 still frames (a settle / history reset cleared them). The volumes' slide (`motion.x`)
    and the colour box's depth class (`dRef`) keep the cloud's own distance (`ndCl`); sky pixels are bit-identical.
    Measured (the report's shot-1 trail, frame 360, terrain crop x1100 y330 820x250, interleaved in one app): terrain mean
    luminance 58.3 -> 38.7 against 38.2 for the same frame with no cloud history at all (a resolve with `outC = fresh`)
    and 32.5 settled (the rest is the sky's eased glare, not the clouds); still shots 2/3 mean |diff| 0.31 / 0.47;
    GPU 19.80 -> 19.90 ms (+-0.16). In motion the airlight in front of the ground is now clamped to its new samples like
    any near pixel's: a little more of the godrays' grain on hazy slopes under the Sun while moving (`harness_runs/qa-c04/ab`).
    The composite's own behind-the-surface drop (cloud_march.comp `cv2Behind`) stays mesh-only: it acts on the resolved
    distance, which on terrain is the neighbourhood's mean, not this history's.
  - **The surface class: estimates do not cross a silhouette** (`cloud_v2_resolve.comp` `cv2SameClass` / `cls`,
    issue_20261118_181806 "Dark seam on terrain within reflect lights"). A new sample's class is its pixel's scene depth:
    the sky, or a surface within a factor of ~1.65 (`kClsLogTol` 0.5 in log distance) of this pixel's. Where a pixel's 3x3
    of new samples holds both classes, its 3x3 box, 7x7 ring, opacity-weighted distance (`dW`), `dNear`, and the
    estimates between rays (`spatial` / `blur`, an own-class tent; the S9 wide tent is skipped) take its own class's
    samples only, per pixel (the shared block box and ring are skipped there). Not on mesh pixels (depth `.g` 3): the
    hull drop in cloud_march.comp relies on their mixed distance. Why: along a ridge against the sky the classes hold
    different light -- in the Reflect beams the sky's samples carry tens of km of lit haze, the crest's a few km -- and
    the bilinear / tent estimates and the clamp box mixed them, so sky pixels within one or two samples of the ridge
    took the crest's darker samples, and in motion their disoccluded history (the hillside) passed a box that held the
    crest's samples too: a dark band on the sky side of every silhouette in the beams, stepped in the sparse grid's
    blocks, deepest after a walk and decaying over ~250 still frames. Knockouts (shot 3, crop 800,340 400x160, dip = sky
    row mean minus the darkest pixel within 16 px above the edge): `beam_light 0` / knockout `reflect_beams_glow_and_spot`
    / `volumetric_cloud_march` remove it (the beams are the sky's light there); `fog_layer`, `dust_amount 0`, render
    scale 1, sky TAA off, full-res terrain shadows, `sky_ap 0`, `haze_aloft 0`, the cirrus march, the beam pointing rays
    and the beam self-march do not (4.2-5.0 vs 4.3-5.5); `history_weight 1` halves it, `sparse_block_still 2` and
    `full_res 0` deepen it (wider blocks). Measured (RTX 3070 Ti, 1920x1009, render scale 0.67): shot 3 after the
    report's trail 21.3 -> 0.7-1.0 levels (the reporter's frame 27.8), 250 frames later 7.3 -> 0.2, loaded settled
    4.2 -> 0.2; shot 1's near ridge against the far ridge 39.6 -> 1.8 after the trail, 15.5 -> 1.3 still; beams off
    and at night no change (0.3 / 0.5 -> 0.3 / 0.1, no halo); a snow ridge at noon without beams mean |diff| 4.1 vs an
    A-vs-A floor of 4.4. Cost: the resolve 0.78 -> 0.90 ms (the 9 depth reads that find `cls` on every pixel), GPU
    total 19.53 / 19.79 (A, A') vs 19.76 ms, within the A-vs-A spread.
    **The sky's class distance is where the pixel's ray leaves the cloud shell** (`gSkyLogT`, 2026-11-21,
    issue_20261121_154506 "Odd horizon darking and pixelation"), compared like a surface's (the same factor 1.65); a ray
    that misses the shell keeps "the sky" as a class of its own. A sky sample holds cloud only as far as that exit, so
    a surface about as far out holds the same light. That is the Earth's limb seen from a few tens of km up and
    higher: from 428 km the sea is 2340 km out and the sky's shell ends ~2800 km out (factor 1.2). With the sky at
    infinity the limb was a silhouette: the pixels either side of the half-res depth's staircase along it took their
    own side's samples only, so on the sparse 3x3 grid the sky side read the thinner cloud above it and showed the
    limb's haze through it, the ground side the thicker cloud below: a row of white dashes over a dark line along the
    whole limb, in the depth texels' 3-px steps (hidden under the air split's dark band until that was fixed, "The air
    split from orbit" below). **Named by knockouts at the issue's shot 4** (428 km, 50-deg field; pixels more than 6
    levels over their 11x11 median in the shot's area, where that median is above 205; `band_metrics.py dashes`):
    449 as shipped; knockout `scene_depth_pass` 40 and the classes off (`cv2SameClass` true) 84; the limb volume off 388,
    the aerial volume off 387, sky TAA off 504, render scale 1.0 526, the 2x2 rate 216, `full_res 0` 576, the far layer /
    cirrus / fog / terrain march / ocean reflection off 436-459, the march without S9's depth parallax 442, the march
    with no depth cut at all 510, the sky pass without its joint-bilateral cloud read 501. **After:** 438 -> 86, 425 ->
    80 and 433 -> 84 on three launches (the last on the committed build); the transmittance's hard staircase at the limb is a smooth edge. Unchanged: a ridge
    against the sky from the ground (the classes' own issue, shot 3: largest difference 1 level), mesh edges
    (issue_20261021_174219 shots 1-2: 4-7 levels, no pixel over 8), the limb lines of issue_20261110_180445 shot 1 (3
    levels) and issue_20261111_170539 shots 1-2 (0.05% of the pixels change), limb cloud contrast in turned views
    (luminance std 32.35 -> 32.39, 32.53 -> 32.57). Cost: one ray-sphere a pixel; GPU 15.36 / 15.27 (base twice) vs
    15.23 ms at shot 4, 19.73 / 19.78 vs 19.75 at the ridge view (5 interleaved reps). **Not this, open:** the white
    band under the limb at that issue's shot 1 (1.23-deg field, ~24 px tall, +20 levels, only under opaque cloud, +5
    with `clouds_v2.sky_ap_limb 0`). It is the limb volume read at the cloud's slice between its last two ground rows,
    23 px apart at that field (96 rows over the atmosphere's 2.5 deg at any field of view): it peaks mid-way between
    the rows and is the same with a row put on the limb itself (tried: the two rows either side of the limb snapped
    onto it, `qa/waves/20261121/evidence/c04/not_committed_limb_row_snap.patch`, no difference at any of 13 views), so it is the
    interpolation between rows, not the hold at the limb.
  - **Open: the bright 1-px line on a ridge against a city-lit overcast at night** (wave 20261125 e4, the user's "seam
    between terrain and sky"; evidence `qa/waves/20261125/evidence/e4/`). Chamonix 45.93 6.88 agl 300, az 200 el 14
    fov 60, 2036-12-14T22:00Z, the Moon down, the user's settings, 1600x900: the sky row just above the ridge is +1.0
    levels on average over the sky 3-7 rows up (p90 +3.1), in 12-15% of the ridge's columns > +2 (sky ~10 levels);
    in those columns the three rows above the crest climb 21 / 26 / 34 against 15 with the sky TAA off, in the depth
    texels' 2-px stair-steps (the TAA halves it). It is the deck CUT at the half-res scene depth, which stands a texel
    or two proud of the full-res silhouette: on those columns `debugview cloudtrans` rises 108 -> 137 in the rows above
    the crest, `cloudairsplit` and the opaque distance (`cloudalpha` r) collapse to the ridge's distance, so more of
    the open sky column (the city glow along a long horizontal path) shows through. Knockouts: `volumetric_cloud_march`
    and `scene_depth_pass` remove it (share > +2: 0.03 / 0.05), `atmosphere_loop` too (no glow); `fog_layer`,
    `cirrus_march`, `clouds_v2.sky_ap 0` do not (0.15 / 0.15 / 0.12); sky TAA off doubles it (p90 +10.8). The same
    mechanism's dusk fix (issue_20261022_180225, 2a890ef: `silDepthNear`, the cut share takes `airFront` in place of
    the open-sky column) was lost in the 2026-10-31 mass revert aee0b24a and never re-landed; re-applied (with
    `cityGlowFront` added for the night) it flags 4-5 rows above every crest, darkens the clean columns 15 -> 10 (a
    dark band in place of the line) and leaves the bright columns at 30 of 34
    (`qa/waves/20261125/evidence/e4/not_committed_silDepthNear_reland_fix2.patch`): not shipped. Clean: a moonlit
    overcast over a ridge (60.008 -159.312 alt 1060, 2036-12-04T08Z: row above the crest -4 levels, an anti-aliasing
    ramp, no overshoot), Anchorage's Chugach (12-04 08Z), a 20 deg/s pan and a 500 m/s walk there (a 2-3 px TAA ramp).
    A fix belongs where the march is cut (the cloud texels whose depth texel is a crest the full-res ray misses), not
    in the composite's background.
- **Far field (orbit)**: a fractal presence from the cluster Perlin at 1x and 4x (3-90 km, `fz`), thresholded
  to the map's coverage (area ~ cov), replaces the sub-pixel cells' uniform haze as the cells stop resolving
  (`farK`), and clusters the near field a little (0.08) so orbit and ground agree on where the holes are.
  Before it, clouds from space were the map's warped 5-10 km blobs.
- **Beams as LIGHT** (2026-09-28, `.plans/BEAMS_V2_PLAN.md`, `cv2.beam`: "Beam shafts" x, 0 = the old drawn
  line; "Beam haze / dust" y): `beamLightCloud` lights cloud samples like the Moon does (3-step march toward
  the satellite, the cloud phase lobes, ice/rain optics); `beamShafts` integrates each culled beam's Gaussian
  column across the view ray in closed form (air + aerosol scattering at the closest point, phase at the
  angle to the beam, occluded by the ray's clouds through transmittance checkpoints `tq`) inside the march,
  so the resolve anti-aliases it. Verified in pass 10 (harness_runs/cloud_v2_p10b, _p10c: Anchorage, 133-214 beams, clear and cloudy). **Pass 10 (2026-09-28):** a beam is a DISK (`beamDisk`: the Sun's
  limb-darkened disk seen in the mirror, radius = `footprintRadM`, edge blurred over ~the mirror's width),
  not a Gaussian of that sigma cut at 4 sigma — that lit ~16x the area, drew a glow ~4x the spot ending in
  a hard circle ("blobby, sharp-edged beams"), and crowded ~4x the beams into each tile (`kBeamDiskCut`
  1.1 in the cull). The ground spot (sat_sky.frag, same total energy) follows. Light is PHYSICAL: mean
  irradiance = reflecting area / disk area in Suns (`beam.w` = 1/(1361 beamGain) undoes sat_orbit.comp's
  intensity), x `beam.z` "Beam light on cloud" (30: the night view's moon is ~2400x physical, so 1 reads
  dim beside it); v1's `beamSkyGlowGain` no longer applies. `beamLightCloud` sums the lights first and
  marches occlusion ONCE along their mean direction: three field samples per beam per cloud sample cost
  350 ms frames over Anchorage (the user's profile; 3-4 ms after). Harness framing: `beams` / `beams go`
  (the site where beams converge NOW — a guessed time and site framed none three times), coverage forced to
  0 / up for clear / cloudy nights (harness_runs/cloud_v2_p10b.satcmd).
  **Each mirror has its own halo and sundogs** (2026-12-29, issue_20261221_195754, `beamIceOptics`): at a ray's first
  beam-lit ice sample the ice optics table is read for every beam whose disk covers the point, weighted by its irradiance
  there x the site's display scale, and the sum serves the ray (as `phIceSun` does for the Sun). The direction is toward the
  SATELLITE (range = (R - 30 m) / 0.0046505, the footprint's radius run backwards), not along the beam's axis, so the ring
  is concentric with the mirror the eye sees (the axis is up to ~1 deg off at cirrus height). The table at the site's mean
  direction (`dirS`) made ONE halo about a point between the mirrors, which moved with none of them. The snow's halo, the
  rain's bow and the droplet phase's narrow part still stand at the mean direction.
  With one mirror the picture is the axis's one with the sundog moved ~0.3 deg onto the mirror. Cost at the report's view
  (RTX 3070 Ti, 1920x1009, 10 interleaved pairs of 60 frames): +0.20 +- 0.10 ms GPU total (median +0.09).
  **Multiple scattering is the Moon's** (2026-11-13, issue_20261113_183043): `beamFinish` takes the diffuse field
  (`cv2DiffuseField`, cv2.ms.x 1) at the beam's phase angle, the far side the column's path to its base along the beam
  (the Moon's `odBkA`, no field reads), `hV` = the march's `bH`. With the octaves (still the fallback, cv2.ms.x 0) a
  deck under a beam seen from above was a flat blue wash, lit most toward the satellites. Report shots (3070 Ti,
  1600x900): lit tiles +4-6 levels from above, -1..-6 toward the satellites; 128 registers both; march +0.1/+0.5 ms
  inside the A-vs-A spread (+-0.6-1.2). Brightness against the Moon: the beam is physical x `beam.z` 30, the night
  view's Moon ~2400x physical, and Betelgeuse rides the Moon's key light (`nightKeyLightENU`), so it is lit as the Moon is.
  What the beams' occlusion costs (2026-11-23, harness_runs/beamceil): a march with the beam field reads removed
  (lightAmbOD's k = nL+2..4) and beam-lit samples allowed the faint / deep shortcuts (`!wantB` lifted) against the
  shipped one, issue_20261113_183043 (80 converged beams), 3 interleaved reps, 128 registers both: shot 1 29.85 / 30.67
  (A-vs-A) -> 29.26 ms, shot 2 33.17 / 33.20 -> 31.85 ms. ~1.3 ms at most there: the ceiling of replacing the reads with
  a baked per-beam profile.
  Tried and NOT kept (2026-11-23, `harness_runs/beamceil/`, patch `beamvol_grid_attempt.patch` there): (a) the beam's
  shadow read along its AXIS (one 150-m read at the sample, then reads up the axis to ~21 km; a look prototype): the axis
  is up to 2.5 km sideways from a sample, so it measured another cloud: shot 1's deck 2-3x brighter, shot 2's near deck
  dark. (b) Per-light transmittance GRIDS baked like the Sun volume (16 slots x 16 x 16 rays across the disk x 24 knots,
  rebaked each frame in the lightning pass, `volSlot` in BeamCloudLight): any grid read in beamGather beside the 150-m
  read, the per-beam block altitude or the column-top floor put the march at 255 registers (a read per light, one read for
  the brightest light, guard branches, nearest-knot reads: all 255). Only grids ALONE gave 128, and then (i) no frame
  time won: shot 1 29.31 -> 29.55 ms, shot 2 32.00 -> 31.83, p90 +1.2 ms (the bakes cost what the march saved), and
  (ii) the deck under the beams went flat white: without the 150-m read no grid this coarse (400-m cells, 650-m knots)
  gives a lobe's top any depth toward the satellites. The three reads up the beam stay.
  **The beam light volume (2026-11-24, `cloud_v2_beamvol.comp`, `include/beam_vol.glsl`; issue_20261124_000411 "Reflect
  beam lighting bench points"; setting `clouds_v2.beam_volume`, default 1):** the beams' light is baked once a frame per
  busy site, each beam with ITS OWN cloud shadow, and every consumer reads it instead of looping over the clustered lights.
  The CPU (`SatelliteSim.cpp`, after the cloud-light emit) keeps up to 4 sites (`bvSlotTarget`: the beams' summed
  irradiance / (1 + (distance / 150 km)^2), x1000 for a site within 50 km of the eye easing to x1 by 100 km, and a
  slot that changes hands fades over ~1 s: orbits.md, issue_20261207_195556; a site keeps its slot while among the best 8, unless one of the best 4 has
  none and outscores it 1.25x: with 8 or fewer lit sites, the usual case, "among the best 8" alone never gave a slot
  back, and four far sites that took the boxes on a detour held them for good while the site under the eye kept only
  the old ground spot and the merged shafts, ~1/4 of its light: issue_20261124_185832, ground 13 vs 55 levels) and sends every converged
  on-site beam of them (up to 512: ground point and direction in the site's frame, mean irradiance, footprint R) after
  the cloud lights in `BeamCloudLightBuf`. Each site is a box fixed in its frame (east / north / up at the target): +-200
  km, -2.5 .. 15.5 km, 128 x 128 x 64 cells, x / y asinh-warped (`beam_vol_warp.glsl`: 0.58 km at the site, 1.3 km 20 km
  out, ~10 km at the walls; z 281 m), stacked by slot in one rgba16f 3D texture of two planes side by side in x (plane 0
  the light below, plane 1 the per-beam phase sums and the density bake). The bake (after the
  lightning pass; timed in the `sun_horizon` stamp): kMode 0 the density (the field at the cell's footprint with
  `gCv2NoFar`, x 1000 into plane 1's z, a quarter of the z levels a frame, skipped in blocks no beam reaches), 1 a ray map per beam (20 x 20 rays parallel to the beam
  across its disk, marched down through the density: the optical depth above each z level), 2 the gather (half the z
  blocks a frame; a 4 x 4 x 4 block culls the site's beams into shared memory (up to 256), each cell sums disk x e^-od
  per beam: x = with only the cloud beyond kBvNearM 1.95 km up each beam, y = with all of it, zw = the direction,
  octahedral; plane 1: x = sum of y's terms x phaseM at each beam's own angle to the eye's line to the cell, y = sum of
  x's terms x the march's two HG lobes likewise),
  4 the ground (the volume at the terrain's height, `cv2Ground`, per column, into the flash buffer: `cv2BvGround` /
  `cv2BvHdr`, the sky set having no sampled image left), 3 the shafts (160 x 90 screen tiles x 64 log depths over the boxes' range: from 50 m near a box, else 0.7 x
  the nearest one's distance, to 200 km past the farthest; slot 0 / 1's md.w: per tile the air's light toward the eye integrated front to back, sampled only inside the boxes (a column short of the walls, `kBvInner`); past them each beam's column from where its
  axis leaves its box, top or wall, to 60 km in closed form; the merged cluster lights only for sites without a box; a
  texel holds the integral to its slice's FAR end, alpha the centroid of the slice's own light as a fraction of the slice,
  and the march's `bvShaftAt` reads the two slice ends around a depth and rebuilds the inside of the slice as x^p with
  mean = that centroid. Until 2026-11-29 a texel held the integral to its slice's middle, read linearly between middles:
  with four boxes the range runs 50 m - ~2000 km, a slice is ~18% of its depth (5-10 km at a ground 50-70 km away), and a
  descending ray's air (the haze's above all) thickens several-fold across one, so the read's error repeated slice by
  slice: bands of constant distance across the beams, sliding with the eye (issue_20261129_180513; band spacing measured
  1.17-1.20x = the slices' 1.18x; denser bake samples and dropping the past-box term changed neither). Cost: none
  measurable (3070 Ti, 1920x1009, report view, 3 interleaved reps: GPU 24.77 -> 24.74 ms; march still 128 registers)). Consumers: the march's `beamGather` reads x at the sample (the three
  reads up the beams and the column floor take the near cloud, as the Sun's light march and its volume split the path)
  and plane 1's y: the HG lobes as summed (`phSum`), the droplet phase at the mean direction x (that sum / the lobes at the
  mean direction), at most 16, under the Moon's cap;
  `beamShafts` reads the shaft volume at the ray's transmittance checkpoints; sat_sky.frag's `bvGroundLight` lights the
  terrain (albedo x E x cos + 0.12 of it from the lit air) and the sea (`seaE`, + a faint blue reflection) at the clouds'
  scale (`cv2.beam.z`). The 256-beam ground-spot loop now runs only for solar parks' glints (or with the volume off).
  **Overlapping boxes are summed** (issue_20261203_192945, 2026-12-03): each box holds only its own site's beams, and
  close sites' +-200 km boxes overlap (the Mojave: Ivanpah, Springbok, Solar Star, Gemini ... 10-200 km apart), so every
  reader adds the light of every box holding the point (`bvGroundLight` / `bvGroundLightRefl` in sat_sky.frag, the
  march's `beamGather`, cloud_refl.comp's beam-lit clouds; directions irradiance-weighted). Until then each took the
  FIRST slot whose box held it: a site in slot 3 inside slot 0's box read slot 0's light, near zero (Springbok dark
  with Ivanpah lit, or the reverse, by slot order). `bvSiteAt` (first box) stays only for "is it in any box" and
  debug view 8. Cost: none measurable (report shot 2, 1600x900, 2 interleaved reps: GPU 11.02 +- 1.64 -> 9.47 +- 0.80
  ms, march 4.96 -> 4.72); the march stays at 255 registers either way (it is at 255 at 60d2369f, not 128).
  Beam-lit samples may take the faint / deep shortcuts (they save 1.6 ms at shot 1; barring beam-lit samples from them
  changed no pixel statistic). Terrain shadows the beams: a ray-map ray more than 350 m (a level) under the terrain is
  opaque from there down; the height is the ground pass's (the elevation map, ~2.7 km pixels, stored in its free half
  as the box's z, read by the next frame's ray maps). Without the 350-m margin the ground shaded itself (Fairbanks' whole
  foreground dark). A slot that changes hands bakes its whole density that frame (`bvPad0`; else up to 4 frames of the
  old site's cloud). A busy site beyond the 4 boxes keeps the old ground spot (the CPU sorts its
  beams to the front of the ground list, `pad1` their count; the loop runs over all of them only on a solar park, for
  the panels' glints) and the merged lights' upper shafts; its clouds are lit only by the far layer (from high orbit).
  More slots cost ~17 MB of video memory each (both planes) and ~0.2 ms of bake while a site holds them.
  Measured (3070 Ti, 1600x900, user settings, interleaved reps; 128 registers): the report's shot 1 GPU 33.51 -> 31.31 ms
  (p90 39.5 -> 35.5), shot 2 36.74 -> 34.20 (43.4 -> 39.3), time running 35.91 -> 34.09, orbit 400 km over Alaska's 5
  sites 22.57 -> 19.93 (sky -2.9: the spot loop over every ground pixel), Alps noon (no beams) 18.72 -> 18.67, image at
  the floor; at the user's window (1920x1009) after replaying each shot's trail: 41.57 -> 39.16 / 47.23 -> 44.12 ms
  (p90 46.7 -> 43.6 / 57.4 -> 52.1). Bake ~0.9-1.0 ms at shot 1 (ray maps ~0.3, gather ~0.3, shafts ~0.15-0.2, density
  ~0.1). Beams' remaining cost there (knockout): ~2.9 / 2.55 ms GPU, was ~5.2 / 5.1. Frame-to-frame change at 60x time 5.9-8.2 -> 4.6-5.0 levels
  (the old clusters' fades popped). What failed on the way: one 150-m read + the volume read AT the sample (the near
  cloud in 625-m cells): a flat, over-bright deck (shot 2 deck mean 188 -> 225 levels, std 40 -> 32); the volume read
  2 km up the mean direction: samples beside a slanted beam took its light (lit cloud bases); the full-attenuation value
  for faint / deep samples: 255 registers. With fixed 50 m - 3000 km depth slices (80 km deep at 460 km) the beams'
  streak seen from orbit smeared into the deck; over the boxes' range it reads as the old per-pixel shafts drew it.
  **Round 2 (2026-11-24, issue_20261124_085028 "Reflect box visibility", _085151 "Box glitches"):** the +-40 km boxes
  were visible as rectangles in the air and on the deck: the beams come from all over the sky (`beams vol`: 120-210
  beams a site at ~1% of its light each, half the light more than 20-35 deg from the mean direction), and a 5-25 deg
  beam is 46-126 km from its site at 3 km and 126-177 km at 10 km. The box became +-200 km with warped columns (the
  same texel count), the shafts past a box continue each beam from its own exit point (the clusters' columns started at
  the top only, and their sum was not the volume's: the top and side faces drew), and the single mean direction gave way
  to per-beam phase sums toward the eye (plane 1): with the lobes at the mean direction a satellite's silver lining was
  spread over the whole deck; now the clouds toward the satellite train rim-light. The r32f density image folded into
  plane 1, so the march set's layout is back to 8 storage images (MoltenVK's 8; it was 9). Cost (3070 Ti, 1920x1009,
  user settings, knockout delta, A-vs-A < 0.3 ms): the report's shot 1 / 2 3.8 / 4.1 ms, Arkansas 1.3, Fairbanks 2.1;
  march 128 registers. **Shadows and shafts are soft by physics, not resolution** (measured with `debugview beamground`
  and march debug view 8, the light on a level with no cloud in the way): a single beam's light has its clouds' shadow
  band, the sum of a site's beams does not, because each beam's shadow of a cloud 1 km up lands 1.2-5.7 km away in its
  own direction (cot of 10-40 deg); the Anchorage cumulus is a thin layer at ~1.0-1.5 km. A debug field probe in the
  march agreed with the density bake (on a LOG display a trace of density reads as full: compare bakes linearly).
  **The air past a box is each beam's chord wherever the VIEW RAY is outside the box** (the box interval along the ray
  subtracted, up to two stretches per beam, `bvColumnLight`), complementing the volume exactly. Starting it where the
  beam's AXIS left the box drew a step along the box top (the Arkansas report's upper edge, ~4 levels in 6 px): a low
  beam's slanted cylinder is ~10 km thick vertically, so above the top half of it was nobody's and below half was
  counted twice. Found by rendering the two parts alone and moving the hand-off to 8 km (the step moved with it).
  **The ray maps read the field on their own line inside cloud** (where the coarse bake has any): a cell's MEAN density
  closes every break smaller than the cell (a half-open 1-km cell kept an optical depth ~10 through a deck), so no beam
  came through a gap. Each ray is a point sample (footprint half the rays' spacing, 100-500 m), only for sites within
  150 km of the eye and only until the ray's optical depth reaches 12. Cost (3070 Ti, 1920x1009, interleaved, A-vs-A
  +-0.45): +0.7 ms at issue_20261124_000411 shot 1, +0.8 at issue_20261124_085151 (ungated +1.4: a site 417 km away
  held 210 beams). A single beam's shadow pattern on a level is visibly crisper; the summed one too. Fairbanks
  (issue_20261124_085151, site 62): the overcast is ~0.8-1.8 km and the beams arrive at ~22 deg, so a break must be
  ~2.2 km wide along the beam to pass light; only one spot in ~25 km passes the full beam (`debug_view 8` at 300 m),
  and its lit air is a low slanted slab under the deck, not a column. Beam direction spread (`beams vol`) at the US
  sites at both new reports' times: 20-200 beams a site, half the light 12-37 deg from the mean: no site is lit from
  one angle there.
  **Terrain shadow on the clouds' sunlight (2026-11-23, step 5 of the lighting audit):** the Sun's key light at a cloud
  sample is x `cv2TerrSunT(rel)` (the terrain Sun-horizon map the air, fog and god rays read; on with the Sun up at the
  eye, below 60 km, terrain in reach), below 20 deg of Sun at the sample only (`sunUp < 0.34`). 128 registers (binary
  732 KB). Measured (3 interleaved reps, GPU ms): over the Alps from 4 km at noon 25.84 -> 25.99 with the gate (26.43
  ungated); at sunrise (+3 deg) 33.59 -> ~34.3 (the lookup runs: +0.6-0.9). Image: Everest region from 5.5 km, Sun
  +4 deg rising, looking toward it: the sunlit glow and rays on cloud beyond the eastern ridges are gone (3.3% of pixels
  past 8 levels against a 0.01% floor); Chamonix from 4 km at +3 deg: no change past the floor (the deck sits above the
  ridges' shadow; that view's capture floor is 2.6-4.3 levels with snow falling). A debug variant that tints the
  shadowed share red (harness_runs/terrshadow/find.satcmd, `v_tdbg`) shows where it acts. The Moon is not shadowed by
  terrain (the map is the Sun's and is off at night).
  **The map's lines over level ground (2026-12-30, issue_20261230_135350 "Shadow banding").** A point reads the four lines round it. A line
  UNDER it meets level ground sooner, on the Sun's side, by its depth x the cotangent of the Sun's elevation: 2 km for the 250-m cells at
  7 deg. The slack of a cell + 30 m took that ground for a hill, and the air and cloud near level ground carried stripes square to
  the Sun, one per cell. `cv2TshDown` gives the lines under the point that slack (`mB`); the lines over it need none. The price: right
  behind a ridge no higher than a cell the shadow starts late, by at most that length.
  The lines' phase is the eye's own motion since the last jump of over 200 km (`tshLatA_` / `tshLatB_`), as the Sun volume's is. It was the eye's
  place measured from the Earth's centre, across the Sun: that turns with the Sun, 45 m a frame at 10x and 30 fps, half a cell between two
  pictures 17 frames apart, and the stripes flickered.
  **City light from below (2026-11-23, step 4 of the lighting audit; issue_20261123_192207 "City cloud ambient light":
  "looks very basic and not like it includes mie, phase"):** the night term in cloud_v2_march.comp ("CITY LIGHT FROM
  BELOW") was a flat (cr / lum) x cityBrightness x 0.004 on the lower 45% of every column. Now the city's light enters
  the BASE and climbs: e^-tauDown (down to the base, sigma x height above it) + ms.z x cv2DiffuseField(tauDown, tauUp,
  hV, -dot(dir, up), ms.y, 1): a base lit most, a gradient up the cloud, a lit-from-below cloud glowing through when
  seen from above, the view's angle to the light below (no field reads). Scale `cv2.grain.y` (host,
  fillCloudsV2Params): 3 / its value at a thick base seen from below; x 3 matches the old clouds' mean level seen
  side-on from the ground at the report (12.1 display levels; x1 7.2, x2 11.1, x4 16.4). The night map stays at mip 3
  (39 km: the city light as the air spreads it): read at a blur of the sample's height (the geometric reach), a deck
  1-2 km up offshore lost the coast's light and stood darker than the lit sky behind it. Registers 128: the march went
  to 255 with `textureSize(earthNightTex)` in the mip, and with the gain as a literal 3.0 in the shader (2.0 and 4.0:
  128); it lives on the host. Measured (3 interleaved reps): the report's view GPU 22.60 -> 22.84 / 22.18 ms (A-vs-A);
  London at night from the ground 19.81 -> 19.66 / 19.40, from 400 km 18.28 -> 18.29 / 18.18. Mean levels at the
  report's place: ground 12.1 -> 13.9, 6 km 18.2 -> 19.3, 400 km 6.4 -> 6.9 (p90 6.7 -> 8.7, tops over the cities). The term
  reads the night map WITH its blue base ((0.006, 0.006, 0.0132) on all land, a luminance of 0.0065 against the
  term's floor of 0.002) and takes the map's hue: over unlit land a cloud takes a navy share, lost under the sky
  light at the eye's gains. Photo mode's sensor render turns the term off (`cloud.ambientGain = 0`) and adds its own
  in `sat_sky.frag -DSKY_SENSOR` (photo-mode.md "City light on the clouds is the variant's own term").
  Not done: the fog / dust, far layer and sky-dome copies of the city light keep their own models.
  **Its colour is the city dome's (2026-12-12, photo/qa3-colour):** every copy of the city light on cloud (the march's
  base light and its fog / dust glow, the far layer `cv2_far_lit.glsl`, the reflections `cloud_refl.comp` /
  `cloud_v2_searefl.comp`, the rain particles `cloud_v2_lightning.comp`) is `cloud.cityGlowTint.rgb` (luminance 1: the
  observer's lamp mix, `photo::cityGlowRgb(lampMixAt)`) x the same strength, where it was the night map's hue
  (cr / lum at luminance 1, so the brightness is unchanged). The map only sets how much. The lamps, their dome and
  the bases they light share one hue per place (terrain.md "City lamp colours"); per place, not per city, as the dome
  (from orbit every lit deck takes the sub-observer mix). Over unlit land the term's small share from the map's blue
  base is now lamp-coloured, not navy. Cost: a UBO read for a divide.
  **The droplet phase on beams (2026-11-23, step 3 of the lighting audit):** `beamFinish` scatters the beams' light as the
  key light's `cv2.micro` path does: the Mie table at the sample's droplet size (`cv2MicroReff` / `cv2MicroIce`), the
  low orders (`cv2MicroOrders`), the diffuse field at the droplets' mean cosine with the chord factor and `cv2.micro.w`,
  the forward peak capped at `kCv2MoonMieCap` (the beams carry the night view's lift as the Moon does). The two HG lobes
  (`phSum`) remain only with the droplet phase off; the ice / snow / rain optics are mixed on top as before. 128
  registers (binary 720,896 -> 725,120 B). Measured (issue_20261113_183043, 3 interleaved reps, GPU ms): shot 1 31.01 /
  30.89 (A-vs-A) -> 32.04, shot 2 33.13 / 33.13 -> 33.94: +0.8-1.0 ms where beams light cloud, nothing elsewhere. The
  beam-lit deck gains the lobes' relief (bright cores, dark wisps) and is brighter: display levels in the lit region
  14 -> 50 (shot 1) and 15.5 -> 31 (shot 2). The user kept that level (no retune of `beam_light`); the light march's
  grain shows on the brighter lobes as it does on moonlit ones.
- **Rain / sleet / snow / diamond dust at the eye are PARTICLES** (2026-10-04, `rain_particles.vert/.frag`,
  `SatelliteSimRain.cpp`): one instanced draw in the main pass after everything else, i.e. AFTER the sky TAA,
  at full resolution, premultiplied over the tonemapped frame (ONE / ONE_MINUS_SRC_ALPHA: a drop dimmer than the
  sky behind it darkens it). Everything is procedural from `gl_InstanceIndex`: nested world-fixed boxes in the
  rain frame (`cv2.rainE/N/U`, the nearest 0.25-degree point, eye position from double wrapped to 1024 m), box k
  = 4 m x 2^k holding N0 x 2^k drops ("Drop particles (x1000, nearest box)" `rain_particles_k` 16, slot 261),
  drawn over [L/4, L/2] and cross-faded with the next over [0.4, 0.5] L, out to "Drop reach (m)" (`drop_reach_m`
  32, slot 208, at most 64 = 6 levels; the old `drop_distance_m` was the lattice's and is not read). **Rain drops
  (2026-10-23 rework, the user: "extremely floaty and blowing straight sideways", even at fall x10)**: a particle
  carries a fixed share of the rain's cross-section, so its size is drawn from the AREA-weighted Marshall-Palmer
  distribution Gamma(3, Lambda) with Lambda from the rate round the eye (`RainDrawPC::dropLambda`, the old unused
  `aspect`: 2.5 / mm at 10 mm/h, 1.7 at 60) and falls at its terminal velocity (Atlas, ~4-7 m/s). It was the NUMBER
  distribution above 0.5 mm at a fixed 5 mm/h: median 0.74 mm, 2.9 m/s — the drawn rain fell at drizzle speed and
  any wind of a few m/s blew it sideways. And each particle is REDRAWN elsewhere every "Drop persistence (ms)"
  (`drop_persistence_ms` 60, slot 334, 0 = never; `cv2.snowMotion.zw` = sim time / it and on, each particle at its
  own phase, faded over the epoch's ends): it stands for ~12 (level 0) to ~3000 (level 4) real drops, and kept as one
  body the far levels (which hold most of the particles) crept across the screen as lumps at 2-3 px a frame — the
  "floaty" look; raising the fall speed only turned them into long faint lines. Now every frame holds unrelated
  streaks, as a camera sees rain. Flakes (2-8 mm at ~1 m/s, fluttering) and diamond dust are kept for good and take
  0.35 of the shutter (a flake is seen, not a dash). **Motion is integrated over sim time on the CPU**
  (`updateRainMotion`; `cv2.rainMotion` / `rainWind`, wrapped to 1024 m): the fall phase (a drop's offset = its
  terminal speed, quantised to 1/64 m/s, x the phase) and the wind drift of rain and of snow, so speed and wind change
  smoothly. Fall = "Drop fall speed (x physical)" (`drop_fall_speed` 1, slot 330; heavier rain falls faster through
  its sizes); ICE has its own phase (`cv2.snowMotion.xy`) at that factor capped at 1.5. **Wind = the surface wind at
  the eye** (`surfaceWindAt`, a pure function of place and sim time; harness `state` -> `clouds_v2.rain.surface_wind`):
  a mean wind from a slow noise over place and hours at eye height (median ~1.4 m/s, up to ~6, any direction; "Surface
  wind (x)" `surface_wind_gain` 1, slot 331); the storm towers' OUTFLOW (wx::Catalog's towers, read only, within 60 km,
  away from each, strongest a few km out; "Storm outflow (m/s)" `storm_outflow_mps` 8, slot 332); the shower's outflow
  from the rain map's rain-weighted centre (0.25 x that x the rate, 0.3 of it for snow); **GUST FRONTS** ("Gust
  fronts" `gust_fronts` 1, slot 333): events hashed per 15-s bin of sim time and 2-degree cell, a 1-2 s rise to +50-100%
  of the wind + up to ~5 m/s more by storms, at most +10 m/s, turned 15-40 deg, decaying over 5-20 s; a bin's chance
  ~0.1 in calm air to ~0.45 in a downpour by a storm, faded in with it (no pop when conditions change); small
  turbulence ("Wind turbulence" `wind_turbulence` 1, slot 266); eased over 0.25 s. Snow drifts at "Snow drift (x surface
  wind)" (`snow_drift` 0.7, slot 209). It was 0.4 x the cloud wind aloft toward the east + a 9.5-14 m/s outflow from
  ANY shower (snow too, x 1.2 for flakes): ~5 m/s on flakes falling ~1.5 m/s. The old keys (`rain_fall_speed`,
  `rain_wind_gain`, `rain_storm_wind_mps`, `rain_gusts`, `snow_wind`) are not read: they were tuned against the lumped
  drift. Measured (Venezuela bookmark, shower 0.3): wind 2.5-4.5 m/s, the visible drops slant ~25-35 deg; 8 km from a
  Cb tower in its core (rate 1): 7-12 m/s in gusts, ~50-60 deg. The `gust` envelope drives the ambience (below). Which drops exist follows the rain map at each drop (`cv2RainMapAt` x
  `cv2RainBurst`, now in cloud_lightning.glsl): a shaft's drops appear in the far levels first. **Coverage is
  conserved:** a drop is the streak it sweeps over "Drop shutter (ms)" (`rain_shutter_ms` 33, slot 262; + the
  eye's velocity, capped at 30 m/s), each pixel's alpha the share of the exposure it spent there, and each
  particle carries (the real rain's geometric cross-section per m^3, Marshall-Palmer at R = 60 rate^1.5 mm/h;
  snow x4) / (particles per m^3): summed along a ray the particles' coverage is the rain's optical depth. Where
  one particle would carry so much that it draws as a bright dot (far, heavy rain: alpha 0.12-0.35) it fades and
  the volume carries that distance. "Drops at the eye (visibility)" (`rain_streaks`, slot 157) multiplies the
  alpha: 1 = physical. **Light = the march's rain sample at the eye**: cloud_v2_lightning.comp thread 1 writes
  `cv2RainKey` (Sun x its cloud transmittance x the Earth's shadow, or the Moon), `cv2RainKeyDir` (w the liquid
  share), `cv2RainAmb` (zenith sky through the column above as the march's ambVis, + the ground bounce + city
  light at night; its HUE kept only by the column's diffuse transmission and at most 60% of the zenith's, as the
  march's `ambHue`, 2026-10-23: under a Cb the drops were sky-blue, ambient B/R 1.58 at tau 275 -> 0.97, same
  luminance), already / the white balance (`kCv2RainLightOffset`); copies of the march's `sunColorAt` /
  `skyZenithAt` there (keep in step). The phase is the volume's own (`include/cv2_optics.glsl`, moved out of
  clouds_v2.glsl unchanged — the march's SPIR-V is identical): drops 42 degrees from the antisolar point flash
  the bow's colours, drops toward the Sun glow in its diffraction lobe; flakes add a fluttering plate glint;
  diamond dust (ice fog at the eye in sunshine, no rain) draws only tumbling plates' glints. The host draws
  only when the lightning pass ran this frame and the previous frame's map held rain (or diamond dust).
  Harness `state` -> `clouds_v2.rain` (mode, instances, rate at the eye / max, `max_at_en_m`, key, ambient);
  benchmark: the user's Venezuela snapshots (`profile_log` 40-41, harness_runs/rain_rebuild/base.satcmd; walk
  into a shaft with time PAUSED: the clouds drift ~40 m/s and outran a timed walk). Cost ~0.35 ms at the
  defaults (496k instances, mostly culled in the vertex shader), +0.45 at 64 m; the cloud march lost ~1 ms
  without the old drops. Not modelled: the volume still marches the rain within the particles' reach (tau
  ~0.02-0.05, a slight double count). Lightning lights the drops (thread 1 adds each flash to `cv2RainAmb`), and so
  do the **Reflect beams the eye stands in** (2026-10-06): the CPU evaluates beamGather at the eye from the
  cloud-light list (`cv2BeamEyeIrr` / `cv2BeamEyeDir`, SatelliteSim.cpp after the emit; disk profile, Suns, the
  beam's block altitude/opacity) into `cv2.beamEye` (x irradiance x "Beam light on cloud", y 1 - dayness) /
  `beamEyeDir`, and rain_particles.vert lights every particle by it through the same phase (`dropPhase`: drops show
  the bow opposite the satellites, flakes and ice crystals glint and halo around them). Harness `state` ->
  `clouds_v2.rain.eye_temp_c / shaft_temp_c / beam_eye_irr_suns / beam_eye_dir_enu`. **Precipitation type**:
  `cv2.precip.x` = the air temperature at the eye (`SatelliteSimCloudsV2.cpp`: -18 + 45 cos(lat)^1.5 at sea
  level, + the season swing, - 6.5 C/km); snow below ~-1 C, rain above ~2.5 C, sleet between. Only the eye's
  precipitation changes type. The `rain` ambience driver takes the liquid share (`cv2EyeTempC`) and the rain
  map's centre. **Replaced** (review 3-22): `cloud_march.comp`'s `rainDrops`, a per-pixel search of a 3D
  lattice's nearest cells in up to 9 depth layers inside the HALF-RES composite: a few hundred fat streaks, smeared
  by the sky TAA, lit by the cloud colour along the ray, a far drop "a clump" ((rad/w)^0.25) — and before it
  streaks in direction space that travelled with the eye. Debug view 6 now shows the rain at the eye (r) and in
  the map (g). **Snow shafts
  show no rainbow** (review 6: the shafts' air is 500 m above the GROUND under the eye, and the season
  swing is 0.25 x |lat|, at most 15 C — 0.35 x |lat| made the Antarctic plateau rain in November) (cloud_v2_march.comp, per ray): below freezing ~500 m up (the eye's temperature,
  6.5 C/km), the rain phase's bows give way to faint ice optics (sundogs, a weak 22 degree halo, a pillar
  under a low Sun) — a snow shower's big aggregates scatter broadly; only its few plates make optics.
  **The beams' light follows the same rule** (2026-10-06, `beamFinish`; `cv2.precip.w` = the shafts' liquid share,
  CPU, from the same temperature): until then every beam-lit shaft took the rain phase, and the user's McMurdo
  view (mid-April twilight, -23 C at 384 m and in the shafts' air) showed a bright "satbow" opposite the Reflect
  satellites in a snow shower. Snow gives the snow phase (no bow; a faint halo and sundogs around the satellites).
  `cv2PillarOptics` gives nothing for a source above ~25 deg, so beams make no pillar; a real light PILLAR from a
  beam's ground spot (plates reflecting the lit snow below) would need the spots as light sources in the fog/snow
  march — not built.
  **A phone's** are a shader pair of their own (`phone_rain.vert/.frag`, web/MOBILE.md "The rain"): four boxes, the rate and the light from a
  one-point probe in place of the lightning pass's output. The shaders above are not used there.
- **Per-layer scales (pass 10):** the shape period ("Shape period (m) - low cloud") no longer sets the
  cirrus fibres (`cv2CirrusPeriodM`, "Cirrus period") or the altocumulus (`anchorMid`, "Mid layer
  period"); the mid layer has its own density (`atmo.z`) and the anvils only "Anvils" (neither reads
  "Density" any more). "Storm feature size" is still a multiple of the low shape period; the rain
  curtains still read it.
- **Anvils are fed by their towers (pass 10):** the weather at ~10 km (mip 1) at the point and 12/25/40 km
  upwind, Cb-typed and covered; it read one 30 km-blurred texel 25 km upwind, so only storm regions hundreds
  of km across had one and it did not sit on its towers.
- **Cloud sunlight vs the sky (pass 10):** the key light's Rayleigh is its own (`atmo.x` "Cloud sunlight
  Rayleigh", x physical), not the sky's `atmosRayleighGain`; "Twilight sky light" (`atmo.y`) boosts the sky
  ambient from ~7 deg below a sample's horizon to ~14 deg above it (the zenith alone under-counts the dome;
  past the terminator its ozone blue turns the last red light purple). Ice is DELTA-SCALED: the forward
  peak (0.45) is not extinction (`sigma x (1 - 0.45 thin)`, phase = the broad lobe, optics / 0.55) —
  full extinction dimmed the clouds under cirrus as if the peak were lost (dark bands from orbit) — and
  the high layer is lit from below by the cloud under it (albedo from the map's coverage).
- **Sky light through cloud (pass 10b):** the ambient at a sample is the DIFFUSE transmission of the cloud
  above it, 1 / (1 + 0.11 tau) (two-stream, g ~0.85; tau from the probe 250 m up or the column to the top),
  plus light from below (the ground and horizon sky, 0.35 x (1 - hf)). It was exp(-sigma x 250 m): ~0 inside
  cumulus, so every large cloud's lower part was one flat dark grey under a hard line (user report, near sunset).
- **Beam shafts are a ray-cylinder intersection (pass 10b):** the stretch of the view ray inside each beam's
  column (clipped to the eye, the scene depth, the ground point and 60 km), with the air integrated along it;
  the column's edge widens to 1.5 pixel footprints (energy kept). The closest-point chord it replaced turned
  with the camera when standing inside a beam (billboarding). The light cull reaches 60 km, not the cloud top.
  Debug view 8 (`clouds_v2.debug_view 8`, since 2026-11-24): the beam light volume on a level 200 m under the eye (300 m
  above sea level from above 2.5 km), no cloud in the way: r all the light, g the clouds' share, b the density bake
  (linear, 1 = 20 /km); 1 = 3e-3 Suns.
- **Pass 11 (2026-09-28):** the user's cloud settings are the compiled defaults (clouds_v2 only; the presets' 
  max_iters/light_steps/step_growth and the perf-heavy full_rate_above_km 0 were left out). **Flow** (anchorFlow, 
  flow.x, sliders "Flow warp" / "Flow scale"): the mesoscale reads, and half as much the weather lookup, are 
  displaced by a smooth 2-component field (the Perlin channel at 6000 km, coarse mip) so systems bend into curves; 
  the shear must stay < 1 (0.07 of a 2400 km period folded the low field into combed brush strokes). **Layer 
  spread** (flow.y): the mid layer keys on the weather over ~80 km (mip 4), not only the low cloud under it, and 
  cirrus less on the low systems. **Storm veins**: the erosion detail volume uses a smooth-min F1 (no creases) and 
  deep convection bites 70% fewer cracks. **Beam lines** (atmo.w, 0.25) draw each beam's own streak beside the 
  shafts, Rayleigh-blue and 1-20 km; shafts write their weighted distance as depth so the resolve reprojects them 
  at the right parallax while walking.
- **Pass 12 (2026-09-28):** **Convective profile** (`cv2FieldLow`, "Top-heavy" `flow.z`, "Tower top" `flow.w`,
  0 = the pass-11 cones for A/B): each CELL is one cloud — its top T from the cell-scale strength (the cells
  2 mips coarser, 4 for deep types) at most "Tower top" of the span, and a required strength parabolic about
  its widest point high up (a narrower stem, a round dome; no flat stretch, which extruded the 2D field into
  vertical walls), capped by the cells' own dome (smooth min) so dense fields keep turrets instead of mesas;
  convective lobes 2.5x, faded in from the cell edge. It was `e - z^1.2` with each column's own top: a cone
  per cell, and strong cores cut flat at the type's top. Tried and dropped: normalising e by the cell's peak
  (dense fields became slabs). Weak cells now have a minimum height (0.25 of the span): fair-weather fields
  draw as fields of puffs where the old shape drew a few dots. **Flow**: the early out read the map at the
  UNflowed point at mip 4 while the lookup moved up to ~200 km, cutting clouds along 80 km texel edges; it now
  reads the flowed point (`cv2FlowDisp`, fixed mip), and the mid/high/anvil layers read the same flowed map
  (`cv2FlowWeatherDirAt`). **Beam cloud light**: only beams landing within ~1 footprint of their site (the
  line's perpendicular miss) feed its light, fading out as they leave; slewing beams get none (a departing
  mirror dragged the site's light out, then it snapped back).
- **Pass 13 (2026-09-28):** **The flow is ANALYTIC** (`cv2FlowDisp`: the curl of eight smooth waves on the
  drifted sphere, float, divergence-free; `anchorFlow` = x its slow evolution phase, w 1/period). It was the
  RGBA8 mesoscale volume's Perlin channel at a coarse mip, and hardware filtering has 8-bit sub-texel weights:
  at ~375 km texels the displacement stepped every ~1.5 km, shifting the clouds by hundreds of metres per step
  — blocks with straight seams on the texture grid, anchored at the observer, worse with the warp (and the
  v1 distortion had the same). Never read a displacement (or anything multiplied up by a large factor) from a
  hardware-filtered 8-bit texture; the DEM hit the same limit. **Cirrus** (section "Cirrus (high layer)"; the
  old "Cirrus" section is v1, drawn only with the march knocked out, now labelled legacy): its regime noise is
  read at its own field size (`high2.y`, "Cirrus field size", 1200 km, two octaves) on a frame displaced by the
  low flow x `high2.z` ("Cirrus flow", 1.5); it was the cluster-scale noise (splotches) and ignored the flow.
  **Cb columns**: strong deep cores (`deepCol`) run the full span up to the anvil (capped at "Tower top" the
  anvil floated free) with a concave profile — wide base, a waist (0.55 + 0.2 x Top-heavy), a flare under the
  lid, flat top. Every deep cell at full height cost 56 ms inside a storm; cores only, ~the old cost.
  **Snapshots carry the view**: `view` (obs_dir, height, camera, cloud drift phase/rate) and the full
  `settings`; harness `snapshot <profile_log.jsonl> [index=]` restores one exactly — the user's way to hand
  over a location (lat/lon + time alone framed other clouds: the drift phase is session state).
- **Pass 14 (2026-09-28, the user's snapshots):** **The weather-lookup warp folded the map**: its third
  component was the closed-cell RIM field (`ce.b`, a near step) x 7 km, so the lookup jumped ~4 km across
  every Voronoi rim and storms extruded the folds into planar walls and fins; now smooth Perlin only. The
  weather cube (`cv2WeatherSmooth`) and the coarse cell reads (`cv2MesoSmoothG`) are read C1-smooth (the
  fractional texel coordinate smoothstep-remapped before one fetch): linear filtering of 5 km texels / a
  4-16 texel mip is flat facets with straight creases. Deep cells use the coarse cells only (the fine
  cells' edges were grooves up a 10 km column); a Cb's head reads a wider, downwind-displaced cell field
  above its waist (`headW`, the mushroom overhang); shallow cells get no stem narrowing (`tallC`) and
  "Base flatness" (`high2.w`, 0.8) damps the lobes and the erosion at convective bases (mammatus look).
  **Flow**: bends only the weather map (full flow) and the cluster field — never the cells (any warp
  stretches every field read through it by its shear); "Flow warp" capped at 0.1. **Ground shadow**
  (`cloudGroundShadowV2`): starts 10 m up (on the sea the start point straddled the 0 m shell floor in
  float rounding: rings and lines of shadow around the nadir), reads the field at the step's footprint,
  jittered; 20 steps through the lowest 3.5 km above the ground, then 12 through the rest (review 3: 24
  even steps over the whole shell were ~600 m apart under a high Sun, so each pixel's jitter hit or
  missed a 300-m deck — the shadow of a thin overcast was a grain of full shadow and none; +~0.8 ms). **Sun-colour cache** in the march refreshes on 800 m of altitude too (from inside the anvil
  a ray lit the cumulus 10 km below with the 12 km sunlight: clouds flipped gold to white with 1 km of
  eye altitude). **Night side**: the cloud's sky ambient fades over the Sun's first ~5 deg below the
  sample's horizon (`skyDusk`; skyZenithAt's six midpoints over-counted twilight). **Beam spots**: a
  soft dome (1 - smoothstep(0.25R, 1.15R), x 1.885 = same energy) on the ground and on cloud.
  White balance backs off below ~11 deg of Sun. Open: fine contour ripples on smooth storm domes
  (not the march steps, anvil, mid/high layers or the light march; present before this pass).
- **Pass 15 (2026-09-28, the user's third batch):** **Cumulonimbus is three layers**: the low layer's
  storm regions stop at "Storm cumulus top" (`column.w`, no full-span deep cores while "Cb columns" > 0);
  `cv2ColumnSigma` draws discrete towers on a jittered 3D lattice (`anchorCol`, 64 cells per period so the
  cell hash is stable; a centre is kept within 0.45 cell of the sea-level sphere, and the 2x2x2
  neighbourhood is exact to 0.75 cell), each with its own axis and a concave radius profile: wide base,
  waist, head flare under the lid, blown downwind, with storm-scale lobes. `cv2AnvilSigma` hangs lower
  around a tower's head (`near`). A margin field thresholded per height cannot narrow and flare again, so
  the old Cb was a mountain sloping up into a floating anvil. Every shape constant is a setting (sliders
  164-175: `cb_columns`, `cb_spacing_km`, `cb_radius_km`, `cb_cumulus_top_km`, `cb_waist`, `cb_flare`,
  `cb_head_drift_km`, `cb_lobes`, `cb_sparsity`, `cb_overshoot_km`, `anvil_thick_km`, `anvil_hang_km`),
  so one harness launch can sweep configurations with `set`. Column strength is read once per sample
  from weather mip 3; a read at each candidate centre (up to 8 scattered cube fetches) took storm views
  from 10 to 29 ms. **The flow is evaluated once per field sample** (`gCv2FlowSet`/`gCv2FlowD`, set by
  `cv2Field`): low, mid, anvil, high and columns each paid the eight waves. Columns cost ~1.5 ms in a
  storm view. **Cloud airlight** (`cloud_v2_march.comp`): the path's in-scatter was weighted by
  (1 - attn) as well as (1 - T), counting extinction twice (inherited from v1's camPathInscatter). A
  cloud got a fraction of the haze beside it, and past the terminator from 15-60 km it read as dark
  blue patches in golden haze. It now also takes the sky pass's orbital terminator gate, so the two
  agree above 40 km. "Storm feature size" goes to 12. Open: the dome tips seen from above have
  pits/rings; a thin anvil (< 1.5 km) streaks horizontally at grazing views.
- **Pass 16 (2026-09-29, the user's fourth batch, 12 km towers):** the tower lattice is **2D on an
  equal-angle cube map** of the drifted sphere (2x2 search, 3x3 once a tower's reach passes 0.72 cell;
  only the upper half of a tower can need it). The 3D lattice (pass 15) cut big towers along cell faces
  (grid seams) and rejected most candidates as off the sphere; the 2D one cannot straddle a cube-face
  edge, so towers whose reach crosses one fade out (a tower-free band, never a cut); `anchorCol` is
  unused. **Every tower meets the anvil**; its head rounds off over 1.5 km and stays 300 m INSIDE the
  anvil, and only about a third of towers push an overshooting dome through (`cb_overshoot_km`, 0.8,
  replaced `cb_full_frac`). Heads closing at the lid stood above it as flat plates tens of km wide:
  march-step contour rings, a moat, and from orbit dark "tumours" (a grazing Sun's light-march ray skims
  a plate; decks avoid that through the path-to-top term, towers do not). Tower edges ramp over a fixed
  ~300 m (0.2 x the radius was 2.4 km of fog around a 12 km tower). The cirrus layer (0.69-0.93 of the
  tropopause) gives way over storms (one weather read), since it cut through anvil sides. The march's
  sun-colour cache is kept at fixed 800 m levels and interpolated. The ground height is read once per
  field sample (`gCv2GroundSet`). **Perf is open:** with the user's 12 km towers, 3.6 km anvil hang and
  3.3 km anvil, storm views are ~34-41 ms of cloud march vs ~16-29 ms with towers off. Towers at 0.3
  density cost the same, so it is not the volume, but no per-sample cut tried moved it (3D -> 2D lattice,
  fewer fetches). Also open: the concentric rings looking down from inside the anvil (user snap 1), not
  the sun-colour cache.
- **Pass 17 (2026-09-29, the user's fifth batch, 1920x1009):** the tower lattice's cell is at least
  (full reach)/1.2 (`reachFull`, uniforms only), so the 3x3 search covers whole towers: 12 km towers
  flared 2.6x reach ~55 km, and on 20 km cells everything past 25 km was dropped (heads and hang cut
  on arcs). "Cb spacing" is now a minimum, and the change MOVES every tower (a snapshot framing a
  storm shows a different one). The hang footprint fits the search. A non-overshooting tower's dome
  apex sits 300 m inside the anvil (it was AT the lid for every tower); the column reports its local
  top (the dome's surface over the point — the apex made dark craters via the deck/ambient terms); a
  head's lobes and erosion fade over its last ~1.2 km (their lumps showed through the thin lid as a
  cell pattern). The mid layer's altitude reads the Perlin stretched to +-2 sigma (raw it was one flat
  sheet at ~4.5 km, a dead-straight line across storms seen from near its height) and gives way over
  storms (`CV2Col.storm`). Tried and REVERTED: sinking heads 900 m (+15 ms from above), joining
  towers and anvil by max (thinner storm, +30-50%), a light-march od cutoff + probe skip + opaque-ray
  stride (all three together SLOWER, ~13 ms). Measured (harness = in-app within ~10%): the user's
  pass-16 exe 33 / 64 / 42 ms cloud march at the three snaps; pass 17 30 / 85 / 55. Open: a
  waffle-grid texture on lit anvil walls (not the shape texels: a C1-smooth fetch did not change it),
  floating anvil fragments far from towers, and the storm cost.
- **Pass 18 (2026-09-29):** the corrugated tower walls ("waffle") were the tower strength read from
  weather mip 3 (~40 km texels) by hardware filtering, whose 8-bit sub-texel weights step every ~150 m;
  it scales an 11 km radius, so the wall moved in steps: vertical flutes up the whole tower. Now
  `cv2WeatherBilinear` (four texel-centre fetches blended in float, C1). A tower's radius goes to ZERO as the storm
  strength fades (sqrt(smoothstep(0.02, 0.5, str))): floored at 0.7 of its radius it vanished at full
  density where the strength crossed the 0.02 cutoff — a flat vertical crescent wall ~10 km wide, which
  the march drew with flutes and rings (the rest of the "waffle"). `cv2Add` weights the deck flag
  by density share (max() gave a tower crossed by a thin anvil the deck's path-to-top shadow at the
  tower's density: a black band). Open: wood-grain contour rings on smooth tower surfaces (the pass-14
  "contour ripples", obvious with low lobes); the mid layer's base seen from just below it draws a dark
  grazing band across storms behind it.
- **Pass 19 (2026-09-29):** a weaker tower is SHORTER, not thinner: its top (`topC`) sinks from under
  the anvil at full strength to its base at the 0.02 cutoff, its radius stays >= 0.8, and only towers
  reaching the anvil (`full`) get the waist, flared head and overshoot dome (shrunk in radius, storm-edge
  towers stood as thin "straws"). "Storm cumulus top" is a TARGET for the storm regions' low tops
  (`mix`, not `min`: the congestus type already topped out below it, so raising it did nothing).
  **Full rate only while moving** (`cv2SparseWhenStill`, slot 176, key `sparse_when_still`; default OFF since 2026-10-20 — High / Ultra march at full rate always, the lighter presets
  turn it on): after 8 frames with no camera turn (> 0.3 half-res px), eye motion, zoom, time warp or history
  loss, the march goes back to 1 pixel in 4 even above `full_rate_above_km`; the history converges on
  the same image. Measured at 1920x1009 overlooking anvils: 16 ms still vs 44 ms full rate; a settings
  change takes ~4x longer to reconverge (grain for a few seconds at history weight 0.05).
- **Storm cells (review 4, 2026-09-29, `cv2CbRole`):** towers come in CLUSTERS: the lattice is grouped
  in 3x3 blocks, a block holds a storm cell with probability "Cb fill" (`column3.w`, now per block): one
  DOMINANT tower (the only one reaching the anvil: flared head, overshoot, the anvil's hang, lightning)
  and a flanking line of 0-2 towers stepping down beside it (height x0.7 / x0.5, radius x0.8-0.9, never
  anvil-reaching). cloud_v2_lightning.comp flashes dominant towers only. A tower's outline BULGES
  (turrets: 3rd and 5th angular orders, turning with height, within ~23% so the lattice search still
  covers it), and a non-anvil tower's top rounds off over up to 3 km (flat boxes at 1.5 km). Defaults:
  waist 1.0 (none), flare 1.3, anvil hang 0.6 km — the waist, flare and hang around EVERY tower made an
  even forest of mushroom-capped smokestacks (user snapshot 7, review 3). The lattice moved again (the
  flare sets the cell). Open: the dominant tower's walls up close are still near-vertical.
- **Storms as clusters, not map regions (review 5, 2026-09-29):** the map types regions hundreds to
  thousands of km across as Cb. (1) The low layer's storm cumulus ("Storm cumulus top") now rises only
  within "Storm cumulus reach" (km, `column3.x` in METRES, 0-60) of a tower's edge — `CV2Col.prox`, from
  the column search, which cv2Field now runs BEFORE cv2FieldLow (`stormProx` argument; 0 for the eye's
  rain) — and away from towers a Cb-typed region is capped at the cumulus type's top. Taken over the whole
  region it was a continent-wide 5-7 km floor with the towers standing in it (user snapshots 1-2). The
  proximity is computed at every height (below the Cb base too: `colH`), or the low tops would step there.
  (2) The towers' flared heads ARE the anvils: the user tuned a "perfect anvil" with the map-fed shield
  OFF, and those settings are the defaults (radius 15 km, flare 1.6, waist 0.7, lobes 0.18, columns 1.5,
  storm feature size 12, fill 0.57, cumulus variation 0.8, anvil thickness 0.95 / hang 2.4 km, `anvil` 0):
  a 15 km tower sets ~42 km lattice cells, so storms stand ~125 km apart. (3) "Cb head lobes"
  (`cb_head_lobes`, slot 207, `motion.z`): the head (zeta 0.5-0.75 up, anvil-reaching towers) has its
  own lobe strength. (4) The map-fed shield (`cv2AnvilSigmaP`, still available) is smooth: fray 0.15
  (was 0.45), a soft edge (presence 0-0.6, squared), a gentler underside — it was lumpy and grey
  (snapshot 5). A separate storm layer not rooted in the map (hurricanes) is a possible later step.
- **Storm cumulus is wide cells (2026-10-26, issue 20261026_192322, "large narrow spikes"):** cv2FieldLow's coarse
  "deep" cells were chosen by the map's TYPE only, so the storm cumulus round a weak tower, raised to "Storm cumulus
  top" (12 km) on a cumulus-typed map, was 1-2 km cells extruded 10 km: rows of spires. `deep` also follows the cloud's
  own span (smoothstep 3.5-8 km of topMax - base). Ordinary cumulus A/B (cloud suite towers / trade / cu_air / sea):
  visually identical, cost equal; 128 registers.
- **Inside a storm: its own height, fullness, overhang and puffiness (2026-11-10, issue_20261110_183113 "Storms and
  hurricane odd towers", worktree storms; `stormsB` in the cloud UBO, slots 571-574).** The report stood 6-9 km up
  INSIDE a weak tropical storm (Ancha, towers 0.03-0.1 strength): its flat-walled drums and the canyons between them are
  the STORM MASS (`cv2LowA` sK: `storm_mass` 0 removes them; `storm_field` 0 too, the bake's CDO typing; `cb_columns`,
  `cb_cumulus_reach_km`, `hurricane_eyewall` 0 leave them). "Storm cumulus top" reached it through the low field's first
  early-out bound (`column.w` x (1 + `column3.z`)), which ran before the cyclone's raise of the bound: the mass was cut
  wherever the cumulus top was set below its own (at 4 km a flat sheet at ~7 km). The cyclone raise (`massB`, within
  1.6 CDO radii + 50 km) now feeds that first test too, so the cumulus top no longer touches the mass. Four controls act
  on the storm's own cloud: "Storm tower height" `storm_tower_height` (0.85; the towers' rise and cap x it / 0.85, the
  far column's top likewise: 0.85 = the mass as it was), "Storm fullness" `storm_fullness` (0.6: the shoulders' floor
  + 0.3 x it of the span, and the weak columns between the towers keep that share of the floor, not of the towers (that drew rows of spires): the canyons fill),
  "Storm overhang" `storm_overhang` (0.4: + 0.35 x it on the stem's requirement, heads standing out over narrower stems)
  and "Storm puffiness" `storm_puffiness` (0.4: the lobes x (1 + it)). The same four act inside a STORM OBJECT's own
  cumulus (`CV2Storm.inner`, `cv2StormGeom`: within its towers' radius + half "Storm cumulus reach"; x the tower's
  prox): there the cumulus' top is "Storm tower height" x the Cb top, not "Storm cumulus top" x (1 + its variation),
  which keeps the outer half of the reach band, the cumulus round a storm. The early-out bounds take the larger of the
  two tops where `inner` > 0.

- **Pass 20 (2026-09-29):** "Storm cumulus top" reaches the cloud AROUND a storm: the weather map
  types only a storm's core as Cb (which the towers cover) and the cloud around it as stratocumulus,
  so keyed on the Cb class the slider changed 0.2% of a storm view. Low cloud now takes it by storm
  proximity (weather type at mip 4, float-bilinear, 0.3-0.6), fully for cells, half for
  stratocumulus: 26% of the view moves between 2 and 7 km. The mid layer gives way wherever towers can
  stand (`col.storm` 0-0.15): a mid-layer sheet cut a weak storm-edge tower as a horizontal belt.
  "Storm cumulus reach (km)" (`cb_cumulus_reach_km`, 10, slot 177, `column3.x` (since review 5: metres from a tower's edge) = the weather mip whose texels
  are that wide) sets how far; the storm threshold falls with the mip (0.62 - 0.06 x mip), since a fine mip sees
  the core undiluted and at 0.3 it caught plain cumulus everywhere. Head drift applies to anvil-reaching towers only. The lumpy "fields" beside towers seen from altitude
  were the mid layer (debug view 7 green), not cumulus.
- **Perf sprint (2026-09-29, overnight):** the storm views' cloud march is ~62-67% cheaper at full rate
  (the user's 68 ms overlook: 22.5 ms), images within noise of before (`harness_runs/perf_sprint/`:
  `baseline.json` vs `cp1.json`, captures `cap_ref` / `cap_e14`). **What governs this shader's speed:**
  (1) every call site inlines the whole field (~60 KB of GPU code each): the light march, far sample,
  sky probe and beam occlusion now share ONE call (`lightAmbOD`), and the coarse and fine view samples
  another — 459 KB -> 220 KB, -45%; (2) NVIDIA gives it either 128 registers (small spill) or ~227 (no
  spill), and 227 is 20-60% SLOWER. Trivial edits flip it — a per-sample loop bound, three debug
  counters, values cached in globals — so check `shaders reload`'s Register Count (harness,
  docs/HARNESS.md) before timing any variant, and A/B variants interleaved in ONE live app (run-to-run
  noise is 5-10%). A smaller workgroup forcing fewer registers spills and loses (32x32: 2.4x slower).
  Kept: the one call site; **light LOD** (`cv2LightLodFootprintM`, "Light LOD footprint (m)", slot 178,
  key `light_lod_footprint_m`, 40, 0 = off: behind T < 0.5 or past that pixel footprint, 2 light steps
  over the same length with the first kept — dropping the first step flattened the towers' self-shadow);
  cirrus shaded at COARSE steps (a thin-ice sample stands for two steps and never drops the march into
  fine steps: they were a large share of the steps from altitude); the low field's altitude bound (no
  low cloud tops past the congestus top / "Storm cumulus top" + the ground's lift); `[[dont_unroll]]` on
  the field's small loops. **"Half rate while moving"** (`cv2HalfRateMoving`, slot 186, key
  `half_rate_moving`, default OFF): where the march would run at full rate it takes a checkerboard of the
  half-res pixels, alternating each frame (`cv2.misc.z` = 2; the resolve estimates a stale pixel from its
  four fresh neighbours and pulls a fresh one toward its diagonals in motion): -25% of the cloud bucket
  in storm views, but visibly grainier in motion than full rate (harness_runs/perf_sprint/motionb_c.png) —
  the user's to judge. Tried and dropped: a per-tile tower list (lists of dozens of towers from
  altitude: slower), a shared-memory tile cache of the lattice (slower), a lighting context caching the
  view sample's coarse reads in globals (the register flip), reusing the far sample / probe every other
  lit sample (0%), one call site for view + light (234 registers: +60%). Remaining cost: the towers'
  candidate search (~35% of the rest), mostly coarse steps through broken cumulus out to max distance.
  **From orbit (420 km, ~13-14 ms full rate) the cost is spread over the layers** — each off: Cb
  columns -3.5 ms, mid -2.6, anvil -2.0, high -2.0, light steps 1 -1.8, max_iters 80 -2.3
  (`harness_runs/orbit_lod/attrI.json`). **From inside the high layer (11 km, 2026-10-04)** the cirrus is ~11 of 32 ms: horizon
  rays stay in its band for ~200 km and every sample is evaluated and shaded (density does not change the cost); the
  anvil heads ~3, columns ~2.4. Its bounce term now reuses the field's flow (`gCv2FlowD`) instead of re-running the
  eight waves. Tried: 4x steps for far thin-only samples (-1.2 ms) and a 100-km sun-colour cache (-1.3, sunset
  colours change): not adopted. Tried and dropped: skipping the empty shell above a
  conservative per-column ceiling (tropopause top + overshoot, ground-lifted low tops) — 0% (the
  steps are inside the cloud, not above it); a vertical step cap growing with the footprint (200 -> up
  to 500 m) — -0.4%. An orbit LOD needs a cheaper field (an impostor), not fewer steps.
- **The merged march's 255-register regime, measured and mapped (2026-11-11, regdiet-b, branch `qa/20261110/regdiet2`;
  batches `harness_runs/regdiet2/` (`gen_s1.py`, `gen_attr.py`, `gen_gate.py`, `scan1.py`), evidence
  `qa/waves/20261110/evidence/regdiet-b/`; the three features it is the sum of: weather.md "The cyclone flow map", round 3):**
  (1) **Did the 2026-11-10 wave slow the ordinary views?** Yes, a little; the storm views more. f1ce160 (128 registers,
  local memory 2032 B) against c95630d (255, 1808 B), the SAME script on each exe in two sequential sessions (not
  interleaved: launch-to-launch noise 5-10%), the user's settings, 1600x900, `perf frames=60` x 3 after a 160-frame settle,
  the third rep (settled) as cloud_march / GPU total ms: 400 km over the Pacific 13.4 / 23.4 -> 16.5 / 26.4; cumulus from
  1.5 km 6.0 / 10.1 -> 7.6 / 11.7; a 4-km field 6.7 / 15.6 -> 7.1 / 16.0; issue_20261109_184510 (the fill view) 11.5 / 16.8
  -> 17.8 / 24.7; issue_20261109_184801 (the eye from 46 km) 18.1 / 27.2 -> 26.4 / 34.5. The march pass itself
  (`clouds_v2.pass_ms.march_a`) 9.8 -> 12.9, 1.3 -> 2.8, 1.66 -> 1.86, 6.9 -> 12.7, 13.5 -> 21.0. The merged tree also
  CONVERGES SLOWER after a view change: its first rep after the settle sits 1-13 ms over its third (the layer-map pass
  1.6-6.4 ms in that rep against 0.1-0.3 on f1ce160), so by the 2-s rule it is slower still than the settled numbers say.
  (2) **What the ordinary views pay for, interleaved in one app at 400 km (cloud_march, 3 x 60 frames):** the shipped SPV
  (255) 18.2; the fill block out 17.6; the flow map out 17.2; the ray's ice lookups out 17.8; all three out, which the
  compiler gives 128 registers (local 2080 B) 15.7 -- and 8.4 -> 7.9 at the 1.5-km cumulus. A NATURAL 128 is therefore
  2.5 ms faster at the orbit view where the forced one (`wg=32x16`, 2176 B) was 2.4 ms slower: the regime is worth having,
  the cap is not. (3) **The register map** (`shaders reload` on one build, every variant a text substitution of the same
  source, `scan1.py`): any one feature out 254-255; the ray's two ice-table lookups out 246; the beams' two lookups out
  (beamFinish, inside the light loop) 254, but WITH the fill out 128, or with the flow out 128; all three 128. Exact
  restructures that did NOT move it: the fill loop called twice so nothing of it crosses the meso / curtain fetches (255;
  with the beams' lookups out 252); the two beam lookups as ONE frame with each table row fetched once (`cv2IceOptics2`,
  bit-identical: 255); a per-ray reach gate on the fill loop (255); the ray's lookups halved, or analytic (255); the ray's
  lookups out with the habit kept (251); with the beams out, the fill out 128 but the flow out 255. The compiler's choice
  follows code in the light loop and the field's inlined copies, not liveness: a 128 needs the beams' lookups out of the
  light loop AND the fill loop out of the field's copies, which only approximations give (the beams' halo once per ray at
  the energy-weighted beam direction; the fill's hR / hW / hE from the main sample kept across the light march, as the
  flow's displacement is) -- not done. (4) **Kept, behaviour-identical, 255 registers as before** (`v_d4`): the per-ray
  reach test for the hurricane fill (`gCv2HurrNear`, the march beside the flow map's `cycNear`: `cv2HurrAt` looped over every
  cyclone on the planet, 1-2 at an ordinary view, at every low-field sample; on a ray none can reach within 1.3 CDO radii
  + the flow warp's margin every iteration would `continue`); `cycNear` folded into `tCycD` (+1e30 = no vortex near); the
  beams' ice and snow halos from one `cv2IceOptics2` call (gone 2026-12-29: the ice's is per mirror, once a ray). Gate (base vs d4 interleaved, 3 x 60 frames, cloud_march):
  orbit 17.80 / 17.68, cumulus 8.45 / 8.42, field 7.95 / 7.92, fill view 19.03 / 19.09, eye 40.87 / 40.97 -- every pair
  inside the A-vs-A spread, no view slower, none measurably faster. Parity: the halo view (issue_20261110_180734 shot 2)
  0.05% of pixels past 8 levels against a 0.04% floor; the fill and eye views cannot resolve it -- two reloads of the SAME
  SPV differ by 8.5% / 2.6% there (the history and layer map re-converge for seconds after a reload, even settled 160
  frames), d4 against the base reloaded right before it 0.8% / 1.4%, and the heatmap is a smooth level shift over the whole
  storm, not a local feature.
  **Back to 128 (2026-11-11, hurrperf):** the march compiles to 128 with every feature kept through a never-run register guard
  (`CV2_REG_GUARD`, cloud_v2_march.comp top; docs/subsystems/perf.md "The hurricane march pass"): the eye view's cloud bucket
  -15 ms with the deep-light reuse beside it. Check `shaders reload`'s Register Count after any edit to the march.
- **Perf recovery after the 2026-11-10 wave (2026-11-11, perfrec, branch `qa/20261110/perfrec`; batches and generators in
  `harness_runs/perfrec/`: `gen_attr.py` settled / first-2-s setting knockouts, `trace*.satcmd`, `gen_ab.py`, `gen_bake.py`,
  `scan2.py`, `gen_final.py`).** The user's settings, 1600x900, one live app, interleaved, 3 x `perf frames=60`.
  (1) **Settled, by SETTING knockout (cloud march ms; base = every feature on):** orbit 400 km 15.9; cdc_base_band 0 15.8,
  hurricane_rotation 0 15.5, hurricane_fill 0 16.1, the whole hurricane block (fill + eyewall + smoothing 0) 15.9,
  ice_optics_table 0 16.1, storm_moat_frequency 0 16.1, history_time_jump_s 0 16.1 -- all inside the A-vs-A spread; the
  same at the 1.5-km cumulus (6.9-7.1) and the 4-km field (6.7-6.8). So the ordinary views' +2.5-3 ms against f1ce160
  is NOT a feature's runtime cost: it is the 255-register regime (the note above), which no setting switches off. At the
  fill view (issue_20261109_184510, the eye INSIDE the storm's cloud) 16.9: the hurricane block 14.4 (-2.5: fill alone
  15.8), the rest within noise; hurricane_rotation 0 reads 5.4 there because the texture at the eye changes and the ray
  ends in dense cloud at once (the capture is a different grey) -- not a saving. At the eye (184801) 26.1: the hurricane
  block OFF is SLOWER (nofill 35.9, the block 42.7: the eye fills with cumulus to march), rotation 25.3, the rest 25.7-26.7.
  (2) **The first 2 s after a view change were misread.** The merged tree's "slow re-convergence" against f1ce160 was the
  harness: f1ce160 predates the 2-s settle cap (a675400), so its `wait settle auto` ran up to 160 frames and hid what a
  capped settle shows. Traced with `state` every 10 frames (`trace2.satcmd`): an `observer` jump and a `report load` trip
  the clipmap's MOTION GUARD (2026-10-22, `cv2CdcSlowFrames`), which held the clipmap OFF for 60 still frames -- the march
  with no skips: orbit 13-14.5 ms against 9 settled, the fill view 23-37 against 11 -- and only then a new epoch and the
  ~70-frame re-bake at the 65536-cell budget (orbit 1.1-2.5 ms a frame, the hurricane views 4-10), i.e. the view converges
  ~130 frames (3 s) after the change on BOTH trees; a `time set` alone is an epoch with no guard (the bake starts at once).
  Now the guard returns after 16 still frames (`kCdcSlowFramesOn`, SatelliteSimCloudsV2.cpp): a view change is a teleport,
  one fast frame then still. And the bake is cheaper a frame (cloud_v2_cdc.comp, `v_ab2_cdc.spv` against the shipped,
  `gen_bake.py`: a `time add` epoch, 60 of the ~70 bake frames timed): per CELL the cyclones' reach test skips the
  hurricane fill's loop and the flow map's where none can reach (exact), and the footprint BRACKET's second read is
  dropped where its two footprints are within 15% (from orbit both ends of a level's ring are ~the eye's height away: the
  second read of every point was the first again) -- the bake's pass 1.45 / 1.13 -> 0.84 / 0.70 ms a frame at orbit,
  5.6 / 3.7 -> 5.2 / 2.7 at the fill view, 6.0 / 5.3 -> 5.7 / 2.5 at the eye (the storm pairs noisy: each epoch moves the
  storm an hour on). Parity of the new bake (`post.satcmd`, `cdcpar2.satcmd`: the shipped bake twice against it, each
  after the same fresh epoch, settled): orbit 0.40 levels mean against a 0.57 same-bake floor; the 1.5-km cumulus 0.8 / 1.3
  against 3.6 (a uniform 1-4 level drift of the whole frame between any two captures there, no pixel past 8 levels); the
  eye 4.8 against 4.7 (the storm's own 20-s evolution). The base band (`cdc_base_band`) costs the bake 0.5-0.8 ms a frame
  at orbit and ~1.5 at the fill view while it runs; it is kept (it draws the cloud that was missing).
  (3) **The two approximations the regime note proposed were tried and do NOT move the count** (`v_ab1_march.spv`, a
  byte-identical base beside it): the beams' ice and snow halos summed per sample and read ONCE per ray after the march at
  the energy-weighted beam direction (exact up to that direction), and the hurricane fill's loop at the main sample only
  (`cv2HurrSelect`, the ramp and reach held across the light march, the eye's bowl recomputed per sample from the held
  centre): 255 registers, binary +3.4 KB, orbit 12.6 -> 12.7, cumulus 6.70 -> 6.71, field 5.52 -> 5.62, the fill view
  11.3 -> 12.1, the eye 27.0 -> 26.5. On top of it (`scan2.py`, 13 variants) the ray's, the fog's and the snow's table
  lookups out (together, and with the deferred halo out), the table binding out, the flow loop out, the select out, the
  flow AND the select out: every one 255 (binaries 470-547 KB). The restructure is not shipped (reverted); the regime
  stays, and the ordinary views stay ~+2.5 ms over f1ce160 at orbit until a different idea reaches 128 -- the previous
  note's register map (one feature out 254-255, two out 128) holds for the shipped code, not for this restructure of it.
  (4) **Final, f1ce160 against this tree (`final.satcmd` on each exe, sequential sessions, `final_table.py`; settled =
  reps 2-3 after 200 frames, cloud march / GPU total ms):** orbit 13.6 / 23.9 -> 16.6 / 26.7; cumulus 1.5 km 6.0 / 10.4 ->
  7.5 / 11.9; the 4-km field 6.9 / 15.8 -> 7.4 / 16.4; the fill view 11.0 / 16.6 -> 17.7 / 24.9; the eye 17.5 / 26.8 ->
  26.6 / 34.9. **The first 2 s after a view change** (`perf frames=60` twice straight after the load, cloud march p0 ->
  p1, and the bake's pass ms a frame): orbit f1ce160 14.4 -> 12.4 (bake 2.5 -> 1.2, still running at frame 120), this tree
  18.7 -> 13.8 (0.8 -> 0.07: the bake is DONE by frame ~90); the eye 30.7 -> 23.8 (3.4 -> 1.9, running) against 48.1 ->
  28.6 (3.8 -> 0.07, done); the fill view 26.3 -> 16.8 (running) against 14.1 -> 10.0 (done). The clipmap now returns
  ~1.1 s sooner after a jump than on f1ce160; what remains over f1ce160 in every window is the 255-register march itself
  (p0 at orbit: the march with no skips 15.4 against 11.5), and at the fill view the clipmap's own effect: this tree's
  march reads 3 ms while its cells are unknown and 12 once baked, f1ce160's 19 -> 9 -> 6. **The fill view's cost is
  bistable on this tree** (`cdcskip.satcmd`): the same report, paused at its own time, reads cloud march 6.1 in one visit
  (clipmap on 6.1 / off 6.3: the same image, 0.03 levels) and 16.9-17.7 in others (the attribution and final sessions),
  with the eye inside the storm's cloud mass; the flow map's phase clock runs on the CPU per frame, so what lies at the
  eye differs per visit, and f1ce160 (no flow map) reads a steady 11. At the eye the clipmap is a plain win (on 26.7 /
  off 40.4 ms, the image 0.9 levels apart), so the +9 ms there against f1ce160 is the march itself.
- **Perf pass (2026-10-13, `harness_runs/perf13/`: `mkvar.py` builds text-substituted march variants, `ab.py`
  times them interleaved in one live app, `tab2.py` tabulates).** Cloud bucket at 1920x1009, the user's settings
  (430 iterations, 7 light steps, full rate above 30 km, sparse below), before -> after: orbit storm 388 km
  78 -> 38 ms (limb 41 -> 21), 130-145 km 22-28 -> 14-17, 58 km 38-48 -> 22, anvils at sunset 17 -> 9.2, cumulus
  from 6 km 16.3 -> 9.2, under storms 10-13 -> 6-10.5; a climb over the anvils 14.1 -> 9.2 ms mean. All at 128
  registers, images within run-to-run noise except where noted.
  - **THE COST MODEL: a group of rays (32) runs in lockstep, so every iteration costs what its most expensive
    ray costs.** A lit sample is ten field evaluations (view + 7 light steps + far + sky probe); an empty step is
    one. In one loop, rays in empty air waited out their neighbours' light marches: time = (the longest ray's
    steps) x (a lit sample's cost). Everything below follows from it, and so do the failures: early termination
    of opaque rays (T < 0.02-0.05, tail filled) gained 1-4% (the group runs as long as its longest ray), and
    skipping work on alternating samples gains nothing unless every ray skips together.
  - **Density first, then light, in batches** (`kBatch` 32, `bF/bT/bTr/bCov/bW`): the march loop walks the ray on
    the field alone (coarse steps, fine lattice, refinement, transmittance and every depth statistic) and keeps
    the samples with cloud; a second loop lights the batch (`L += bW[bj] * S`). Same samples, order, weights. In
    the lighting loop `t`, `T`, `f`, `covB`, `rel`, `p`, `fp`, `detailAmt` are locals SHADOWING the march's —
    anything the lighting needs from the density loop must be buffered. Batches of 4 gained nothing from orbit,
    16 most, 24-64 the same. -14% .. -40% everywhere. Tried on the way: one sample per batch ("search, then
    light": +13-35% on overcast, every lit ray waited on the slowest search), a bounded search (233 registers),
    thin-ice samples at the batch's far end (noise).
  - **The Sun / sky colour table** (`cloud_v2_sunlut.comp`, `include/cv2_sunlut.glsl`, march bindings 13 storage /
    14 sampled, a 256 x 76 x 2 RGBA16F array: layer 0 the Sun's colour, 1 the zenith sky's): both are functions of
    height and Sun zenith cosine alone (x = cube root of the cosine, y = 800 m levels, so linear filtering IS the
    old interpolation between levels). Baked when `cloud_sun_rayleigh` / the sky's Rayleigh or Mie gain change
    (`cv2SunLutKey`) and after `shaders reload`. It replaced a per-ray cache recomputed at every level crossed
    (a 12-step zenith integral with Chapman columns; one ray refreshing stalled its group): -16..-18% from orbit,
    -6% at 58 km, ~-3% near the ground; old vs new at the noise floor at eight views incl. an eclipse and
    twilight. `sunTransmit` / `sunColorAt` / `skyZenithAt` now live in the bake (copies remain in
    cloud_v2_far.comp and cloud_v2_lightning.comp: keep in step). The march's fog pass reads the table too.
  - **Light steps merge in pairs under large pixels** (`lodN` in `lightAmbOD`: fp > 2 x the first light step,
    i.e. from ~100 km up): 7 steps -> 4 samples of the same lengths. Orbit -19%, nothing below ~60 km. Day
    cumulus identical; anvil lids at a grazing Sun read ~2 levels lighter — as they do with a 25-m view step,
    while 12 light steps read darker: a lid's brightness there is the light march's discretisation whichever is
    used. Its sample length must be written out at both uses (hoisted into one variable: 220 registers).
  - **Ground shadow gate** (cloud_march.comp): no `cloudGroundShadowV2` march where the texel and its eight
    neighbours have resolved cloud transmittance < 1% (the tent's reach). 0.5-1.3 ms near the ground, 2.6 ms
    from 58 km. That march runs for every half-res ground pixel every frame (32-72 field samples): it is still
    ~0.6-1.5 ms where the ground shows.
  - **Dead ends, measured:** a view-step floor at 0.2 x the pixel footprint (-17% from orbit, but faint contour
    rings on anvil lids; its dithered forms: 231 registers); the tower search rewritten by storm-cell blocks
    (4 hashes instead of 18: 255 registers, +20-40%), with a fake cheap role (220), or skipped in light samples
    (215) — every edit INSIDE `cv2ColumnSigma` flips the register count, edits in the march file mostly do not;
    `DontInline` patched into the SPIR-V for the field functions (honoured by the driver: 3-4x slower).
  - **What is left** (same views): near the ground the bucket is ~9 ms of which ~5 is not the march (composite
    ~2-3, resolve, the lattice bakes, ground shadow); the SKY PASS is now the larger item there (10-18 ms: its
    atmosphere loop ~9.5, the god rays 2-4 of that). From orbit: full rate vs sparse 38 vs 14 ms, Cb columns
    -30% (content as much as search), step base 120 m -15%, light steps 2 -14%, high layer -13%. The user's
    `shadow_ring1_cell_m` 100 (default 250) costs ~0.5 ms; `fovea_radius` does nothing with the adaptive rate off.
- **Cloud march perf pass (2026-11-09/10, issue_20261109_184851, `harness_runs/cloudsky/`; matrix and numbers in perf.md
  "Clouds and sky pass, 2026-11-09/10").** RTX 3070 Ti, 1920x1009, the user's settings; GPU frame ms, interleaved in one
  app, 128 registers. The orbit block is under "Amortization" above, the far-layer threshold under "The far layer's edge".
  - **Lit samples first** (cloud_v2_march.comp, commit 8d707c1; exact: same samples, same image). The march keeps up to
    32 samples a batch and lights them in a second loop. The batch is filled from both ends: samples that will run a
    light march (not thin ice, not faint) from slot 0 up, the rest from the top down, and the lighting loop visits the
    front first. The ray's crystal habit is read at its first ice sample BEFORE the loop (the loop is no longer in ray
    order). Why: only a few kept samples run a light march (`-DCV2_EVAL_COUNT`: from 6 km 0.76 of 23.3 kept samples a
    ray, from 733 km 2.25 of 8.2), and in ray order they sat at a different batch slot in each ray, so the group's
    lighting loop ran to the highest slot any ray had. Measured (user's settings x2): shot 1 70.8 -> 63.3, shot 3
    62.3 -> 59.2, shot 5 37.7 -> 34.9, overcast deck from 6.5 km 27.0 -> 24.6, dense cumulus 2 m 17.8 -> 17.2. Images at
    the A-vs-A floor at every view.
    **Moonlit samples go to the front too** (2026-11-22, c19 orbitperf, issue_20261122_213341: 3780 km over the night
    side, a half Moon up): under the Moon no sample is faint (the faint path reads the Sun's transmittance volume), so
    every moonlit sample runs its light march, and the guess (`litG`: sigma x light length >= `CV2_FAINT_OD`) put the
    faint ones at the back of the batch, out of step with their neighbours' marches. `litG` also takes a sample whose
    Sun is 0.06 below its horizon (past Earth's shadow edge: the Moon is its key). GPU 49.6 -> 47.1 ms at the issue's
    view (3 interleaved reps, +-0.2), the 540-km day view unchanged, image at the A-vs-A floor (mean |diff| 0.14 / 0.23
    against 0.21 between two captures of the old shader), 128 registers. On that view the moonlit night clouds' lighting
    is ~11 ms of the frame (all night-side samples without a light march: 51 -> 40 ms, but the moonlit clouds change):
    the next candidate, a look change for the user to judge.
  - **Faint stride** (`CV2_FAINT_STRIDE` 2.0 in cloud_v2_march.comp, commit 9721a8a; 1.0 = off, `-D CV2_FAINT_STRIDE=1.0`
    for an A/B; a look change, user-approved in principle). A FINE sample that is faint (sigma x light-march length under
    `CV2_FAINT_OD` 0.2: it runs no light march) stands for 2 steps. 3.0 measured within noise of 2 at most views. Measured
    on top of lit-samples-first (x3): shot 1 63.6 -> 60.2, shot 3 59.9 -> 57.7, shot 5 34.1 -> 29.6; in the final stack
    stride 1 costs +4.5 ms at shot 5 and +1.6 at the overcast deck from 6.5 km. Image vs stride 1 (mean |diff| / changed
    pixels; the floor in brackets): shot 5 0.50 / 0.22% (0.34 / 0.05%), overcast 6.5 km and dense 2 m at the floor, shot 1
    (733 km) 1.50 / 3.2% (0.73 / 0.4%): the faint veil between puffs changes grain. The user picks 2 or 3 from pairs
    (sent 2026-11-10); the user kept 2.
    **The strided step stays under the vertical cap** (2026-11-15, issue_20261115_015822, cluster c03 "faintcontour"):
    a stride is taken only while `CV2_FAINT_STRIDE x stepF x dz <= kMaxVertStep` (200 m of altitude, the cap every step
    has). A stride skips the position after its faint sample, and what is skipped is not always faint: a thin, dense
    sheet under a faint margin (a cumulus skirt at a low density, opaque where a ray meets it) was met at half the rate,
    and the doubled weight of the haze sample does not stand in for an opaque sheet it missed. Looking down (el -71,
    FOV 120) from 7.7 km over the Antarctic coast at the reporter's density 0.22 the skirts were thinned and see-through
    along their outlines, dark contour lines on the sea, in the raw march as much as settled (cloudtrans mean 174 levels
    with the stride, 156 without; at the 0.5 baked since, 28 vs 15; weighting the haze sample x1 instead of x2 gave 174
    too: the haze's own opacity is not what moved). Tried: backing
    up when the sample after a stride was no longer faint (only partly: 13.4 of 18.6 levels left; 255 registers);
    deciding the stride from the PREVIOUS sample (unbiased for thin media, no help for an opaque sheet: hit rate, not
    weight); striding only where density does not rise (255 registers). Gate thresholds (one step's altitude): 12-100 m
    match the no-stride image at the report's view (|d| 1.3 levels = the A-vs-A floor), 150 m does not (15.5). Cloud
    march (1920x1009, RTX 3070 Ti, interleaved x3, ms): the report's view 10.56 -> 11.00 (no stride at all: +0.39), at the
    density-0.5 look 10.44 -> 10.68; Brisbane inside the mid layer (6 km, el -4) 11.62 -> 11.74 / 11.62 -> 11.97 at 0.5
    (no stride: +1.32); cumulus from 4.5 km at el -45 (0.5) 9.39 -> 9.59; issue_20261109_184851 shot 5 (orbit, where the
    stride saves ~5 ms) 24.62 -> 24.60. Elsewhere the image is at the A-vs-A floor (bk6, cumulus from 3 and 4.5 km: 0.3-0.5
    vs 0.5-0.7 levels). 128 registers. harness_runs/c03 in the faintcontour worktree.
  - **No sky probe under a large pixel** (`CV2_PROBE_FP` 250.0 in cloud_v2_march.comp, lightAmbOD; 0 = always read). The
    light march's read 250 m above the sample (sigUp, the sky light's occlusion) is skipped where the sample's footprint
    is past 250-500 m (the threshold jittered per visit, so no ring round the nadir): from ~250 km up the read is inside
    the pixel, and the shading's other bound, the path to the column's top (tauUp), stands alone. Interleaved x3
    (1600x900, the user's settings), cloud bucket: ovc_850km 16.2 -> 15.5, stA_850km 15.75 -> 15.38, dense_300km 12.66 ->
    12.34; dense_6km and stA_2m unchanged. Images at the floor in all five (mean |diff| 0.49-1.79 against 0.48-1.77 for a
    recapture of the same shader). 128 registers.
  - **A cache of light marches by world cell does not hold the look** (2026-11-10, not kept; perf.md "Round 2").
  - **Where the march's time goes, 2026-11-09** (knockout variants, shot 1 / shot 3 / shot 5, cloud bucket ms). Base 60.2 /
    47.3 / 28.0; no march at all 6.2 / 4.9 / 5.1 (the rest of the bucket: far layer, lightning + Sun volume bakes, froxels,
    AP volume, resolve + copies, composite). No lighting loop 26.1 / 23.9 / 13.4, so the light loop is 34 / 23 / 15 ms;
    without the light march only (shading kept) 30.3 / 25.9 / 16.4, so the light march itself is 30 / 21.5 / 12 ms; the
    density walk 20 / 19 / 8 ms. Counters a ray (shot 1 / 3 / 5): coarse steps 54 / 76 / 20 (+63 skipped by the clipmap
    at shot 5), fine steps 20 / 15 / 33 of which empty 14 / 10.6 / 9.5, surface-refinement reads 1.2 / 1.5 / 1.2; kept
    samples 8.2 / 8.8 / 23.3 of which thin or faint 5.9 / 6.9 / 22.5 and lit 2.25 / 1.9 / 0.76; light reads per lit sample
    ~6 from orbit (pairs), ~11 at 6 km. Lit samples carry the image: mean weight 0.22 at shot 1, and only 2% (shot 1) to
    17% (shot 3) are under 0.01. Rays: 458k a frame at shot 1 (2x2 of 1920x1009 less the smooth tiles), 216k at shot 5
    (3x3 still).
  - **Tried and dropped, 2026-11-09** (each measured, shot 1 unless said).
    - A separate, compacted light pass (wavefront): a diagnostic variant capping every ray at one light march a batch
      removed 69% of the marches and ~13 of ~22 ms: the cost per march is about constant (20-29 ns), so the cost follows
      the rays that march, not how they are packed. Compaction would gain little; not built. (WRONG, and built 2026-12-22,
      "The staged march" below: the probe kept the one shader and its 255 registers. The gain is in the stages' 128.)
    - Shared light marches from altitude (lit samples within a pixel footprint in one cloud share one march, corrected by
      the view ray's optical depth along the light): -10 ms, but the field reads lighter between puffs (mean 6.4 levels,
      31% of pixels). Parked: needs a better depth model.
    - Tight far coarse read (the coarse read applies the mean erosion past the detail range, so it IS the fine read):
      -2 ms, image above the floor (2.7 vs 0.8 levels). Dropped.
    - No re-walk on re-entry into fine steps: -1.5 ms here, nothing elsewhere (noise level). Dropped.
    - Leaving fine mode after 2 empty steps instead of 6: 2x SLOWER (140 vs 71 ms): the coarse field (no erosion) is far
      fatter than the cloud, so rays re-enter at once and re-walk. 68-70% of fine steps from orbit find nothing (14 of 20
      a ray).
    - Vertical step cap 200 -> 800 m, termination at T 0.05 instead of 0.01: within noise at shots 1 and 5 (-5 ms at
      shot 3 for the termination).
    - A per-ray cache of the map / cell reads along a column: texture reads are ~10-15% of the march at shot 1 when
      variants are compared in one speed regime (doubling every noise-volume read +3.7..+6 ms, every weather-map read
      +0.9 ms, of ~42); an earlier reading of "half" compared across regimes (perf.md, the two speed regimes). Not built.
    - 4x4 from orbit: 36.0 ms vs 3x3's 46.1 (first-cut numbers), visibly softer.
- **The staged march (2026-12-22, `web-port`).** The view march is three compute shaders over one buffer, all compiled from
  `cloud_v2_march.comp` (`CV2_STAGE` in CMakeLists.txt): **1 walk** (`cloud_v2_walk.comp.spv`: the ray through the field; keeps
  its samples), **2 light** (`cloud_v2_light.comp.spv`: the light march of every sample that needs one, one thread each,
  indirect), **3 shade** (`cloud_v2_shade.comp.spv`: the samples' light, fog and dust, the output texels). Stage 0 is the whole
  march in one shader: what debug views, `-DCV2_EVAL_COUNT` and `shaders reload march=` run, and `clouds_v2.march_stages` 0
  (the A/B). Its pipelines are built only when something asks (`cv2EnsureOneMarch`).
    - **Why it is faster.** The one shader compiled to 255 registers on the 3070 Ti, so 2 groups shared a GPU partition; each
      stage compiles to **128** (4 groups; the driver's own numbers, in the answer of `shaders reload`). And a light march
      no longer waits for the rays of its workgroup that have none: the walk's threads are busy 83-92% of its steps in most
      views (50% at a hurricane's eye, 75% over a city at night), the light list's are all lit.
    - **Measured** (3070 Ti, 1600x900, the user's settings, coverage 0.75, 3 interleaved reps, GPU ms, march | whole frame):

      | View (`user_data/reports`) | One shader | Staged |
      |---|---|---|
      | Hurricane from 164 km (20261111_164105) | 19.9 \| 31.0 | 10.4 \| 21.3 |
      | Hurricane fills the frame (20261109_184510) | 15.2 \| 24.5 | 8.7 \| 17.9 |
      | At the eye (20261109_184801) | 11.9 \| 21.3 | 6.6 \| 15.7 |
      | Inside rain (20261110_181505) | 9.9 \| 18.3 | 4.7 \| 12.9 |
      | City at night (20261123_192207) | 9.1 \| 17.1 | 5.1 \| 12.9 |
      | Puffs (20261104_181014) | 8.0 \| 16.0 | 4.6 \| 12.7 |
      | Anvil (20261108_172846) | 7.2 \| 15.0 | 4.3 \| 12.4 |
      | Storm (20261104_111947) | 5.4 \| 18.3 | 4.1 \| 16.5 |
      | Cumulus (20261108_171510) | 5.4 \| 15.0 | 3.4 \| 13.0 |
      | No cloud | 1.2 \| 10.7 | 1.0 \| 10.5 |

      Moving with the smooth tiles on 22.7 -> 17.3 ms, the adaptive rate 19.7 -> 15.9. The image is the one shader's: captures
      differ by what two captures of one shader do, in 14 views, two Reflect sites by night with and without cloud, and
      32-frame photos (mean 0.1-0.4 levels).
    - **The buffer** (march set binding 34, `shaders/include/cv2_rays.glsl`): 12 words a ray, samples in chunks of 4 (8 words
      each, linked), 6 words a light march, and the workgroup table of the indirect dispatch. A sample is kept as half floats and
      16-bit fields (extinction x 1024; its distance along the ray stays a full float). The walk judges on the values as they are
      kept (`cv2SigmaKept`), so all stages agree which sample is faint or thin.
    - **Rounds.** Its size follows what the last completed frame's rays kept (`cv2EnsureRayBuffer`; the readback of each round's
      header) x 1.25, up to 256 MB, 128 MB in the browser (WebGPU's default binding limit). A grid that needs more goes through
      it in bands of rows, walk -> light -> shade each, at most 16; a round costs ~0.6 ms, no seam (the bands share nothing).
      Beyond 16 the one shader runs. `clouds_v2.march_mb` sets a smaller limit (0 = none; a test of the rounds). A buffer more
      than twice what 900 frames needed shrinks. Samples that find no room: the next item.
    - **When the pools do not hold a frame** (2026-12-28, issue_20261228_211152 "Pixelation seen when rapidly descending").
      The pools are sized by an earlier frame, and falling through a thin veil at 19.7 km/s (1.2 km a frame) the next one can
      ask for several times as much: from inside the veil whole bands of rows keep more than 30 samples a ray. The rays that
      find a pool full are the last dispatched, the bottom rows and pass F's smooth tiles, so whatever they lose is drawn as
      dark 32-px squares for a frame. Three rules keep that from showing:
        - **A ray owns its first chunk** (the one of its number, not off the pool; `chunks` / `chunks_per_ray` in `state` count
          the further ones). Off the pool, a ray could be left without a single sample: opaque, and black.
        - **Past a full pool the ray's last two samples stand for the rest**, one for thin ice and one for all other cloud,
          each replaced by a newcomer of its kind with the newcomer's share of the weight (a reservoir of one): right on
          average, a little grain. With one slot for both kinds a veil over a deck was orange-and-grey speckle.
        - **The room left over is split by a cut's proportions** (`kCv2RayCutPer`), never by the earlier frame's
          (`cv2RayLayout`), and the light list has at least half an entry a chunk. A frame of thin ice alone (samples, no light
          marches) left the list 2% of a half-empty buffer, and the next frame's deck was drawn in its own shadow.
      The recorded trail (264 frames at 22 fps): 7 frames with block edges before, 0 after, also with a 128 MB limit (the
      browser's); the split alone, 11-12. Rounds sized for the worst case instead (5 chunks a ray while the eye climbs or
      falls) still ran short. `state`'s `clouds_v2.march_stages.short` counts the refused entries since the start (chunks,
      light, probe), `short_frames` the frames with any. March at the anvil walk
      (issue 20261104_111947, moving, 1920x1009): 21.56 ms against 21.31 (A B A B, two launches each); still images the same.
    - **The small passes run beside it** (2026-12-22, `recordCloudsV2`, `clouds_v2.pass_overlap`). The far layer or the sea's
      reflection and the lightning pass (its Sun volume) go beside the walk, the flash volumes and the terrain's Sun-horizon map
      beside the light march, the god rays' froxels and the aerial-perspective volume beside the shading: no barrier but the
      slot's own. The walk and the light march read nothing they write; the shading reads the flash buffer, so what writes
      it must be in an earlier slot. -0.1 to -1.3 ms a frame (cumulus 13.1 -> 12.8, city night 13.2 -> 12.5, beams by night
      17.3 -> 16.0), the same image. `pass_ms` then counts them in `march_*` and gives 0 for their own: set it to 0 to time a
      pass. In the browser it changes nothing: WebGPU puts its own barrier between two passes that write.
    - **In the browser** (Low, 1600x900, 3070 Ti, `gpu_run.py --timers`; the whole frame): hurricane 13.8 -> 10.0 ms, cumulus
      8.9 -> 7.7, puffs 7.1 -> 6.7, the sea's cheaper reflection (terrain.md) included. Low marches so few rays there (25,000)
      that the GPU is not full: the walk lasts as long as its longest ray, and more rays would cost little on such a card.
    - **Tried and dropped.** Registers: every stage forced to 64 with `barrier()` or a 32x32 workgroup was 2-3x slower (a
      workgroup starts and retires as one, the wide ones starve). Compacting the rays between steps: the walk is already 83-92%
      busy. A **column clipmap** (the field's column values, top, base and type, baked per level so a step reads one texel): the
      reads it saves are not what a step costs, and its error showed at anvil edges; the patch is kept in `.plans/` only.
    - **When you add to the march**: work that every sample needs goes in the walk only if the walk decides something by it;
      light goes in stage 3 unless it walks the field, then in stage 2 (`main` of each stage is one `#if` block). Check
      registers of all three: one at 255 gives most of the gain back.
- **The empty-space loop comes first** (2026-12-22): the march's inner loop skips occupancy cells until the next occupied one
  before it evaluates the field, instead of one skip or one sample an iteration; threads then reach their samples together.
- **The resolve works in 12x12 blocks** (2026-12-22, `cloud_v2_resolve.comp`): a workgroup reads its 3x3 neighbourhoods and the
  ring round it once into shared memory; every pixel read 9-25 texels of three images before. 1.76 -> 1.06 ms, in every view.
- **Cloud rebuild experiments (2026-10-21/22, `.plans/CLOUD_REBUILD_PLAN.md`, runs and `summary.txt` in
  `harness_runs/s0/`).** All OFF by default (Weather tab "Rebuild experiments", slots 302-308) except the flash buffer's
  placement. Measuring tools kept: `-DCV2_EVAL_COUNT` variants count field evaluations per caller (`cv2EvalCount` at the
  flash buffer's end, `state` -> `clouds_v2.eval_count`; compile by hand, load with `shaders reload march=`), and a 9-stamp
  per-pass GPU timer in the cloud bucket (`state` -> `clouds_v2.pass_ms`). Coarse view steps are 70-94% of field
  evaluations but **evaluation count is not cost**: empty-air evaluations are cheap (early-outs).
  - **Occupancy clipmap** (`cdc_skip` 2, `cv2_cdc.glsl`, `cloud_v2_cdc.comp`, march binding 23): 8 levels x 128 x 128 x
    64 cells (100 m doubling, 320 m tall) on the layer map's anchored plane, toroidal, stamped (wrap, epoch, a staggered
    sim-time quantum); each cell = the max coarse extinction over 36 points (3 x 3 x 4) of a 2-cell box at the march's
    own footprint; a coarse step in a known-empty cell takes its stride without the field, unknown cells evaluate it.
    Two passes (check + list, then a 4-lane bake: a one-pass bake serialised one lane per warp, 5-12 ms). 6 levels used;
    off above 4x time. -4..-9 ms below orbit at full rate, ~0 from orbit, images at the noise floor, motion (tstab) equal.
    Coarse-footprint bakes are NOT conservative (more misses); jumping to cell exits gained nothing.
    **Expiry from afar** (2026-11-22, c17 perfpass; `cdc_far_expiry` 1, no slider, 0 = the old expiry): a level's cells
    expire after half a cell of 40-m/s wind slide OR half a pixel's footprint at the nearest cloud (the motion guard's
    distance: height over the shell + 20 km), whichever is longer, in powers of two (`cv2CdcStretchExp`, 0.25 of
    hysteresis; a change re-stamps the affected levels once, a refill). Below ~100 km nothing changes (the exponent is
    0 there at an 80-deg field of view: half a pixel at the shell + 20 km is under 50 m). From orbit the fine levels'
    re-bakes were all cost: at issue_20261122_114811 shot 1 (1037 km, time
    1x) the clipmap's bake took 0.81 ms of `layer_map` for no march saving (march_a 17.23 ms with the clipmap, 17.27
    without). Measured (RTX 3070 Ti, 1920x1009, time at 1x, interleaved, 3 reps): 1037 km `layer_map` 0.83 -> 0.42 ms,
    GPU 35.72 -> 34.39; 420 km 1.01 -> 0.77, GPU 34.43 -> 33.70 (+-0.4); march unchanged; image diff mean 0.47 / 0.87
    against 0.62 / 1.45 between two captures of the old expiry (time running). What is left at 1037 km (~0.4 ms) is the
    check pass over 6 levels and the coarse levels' bakes.
    **Low in the shell** (2026-11-04, issue 20261104_020257; `cdc_motion_low_frac` 0.05, `cdc_motion_low_epoch` 4,
    `cdc_motion_low_max_m` 6000, no UI; frac 0 = the old guard): with the eye below 6 km (and the shell top + 2 km) the motion
    guard tolerates 5% of its 20-km scale a frame (1 km: 30 km/s at 30 fps) instead of 0.4%, takes a new epoch after 4x the
    scale of travel or a quarter of it in height, and the bake BRACKETS its footprint (`cdcC.w`, whenever frac > 0): the
    field at the level ring's nearest (0 / half the reach, at the cell's height from the eye) and farthest (sqrt 2 x the
    reach) distances, max of the two, so a cell is conservative for every eye that can read it. Cells the check pass
    refuses for budget are marked unknown (stamp 0, always) instead of keeping another place's data (the wrap bits repeat
    every 2048 cells, 205 km on level 0; at 40 km/s the check refused ~620k cells a frame against the 65k budget).
    Measured: flying at 4.9 km/s from the storm report's pose (4.85 km), cloud march ~38 -> ~28 ms, misses 0.004% of the
    skipped steps (still 0.0013%), frames within ~1 level of the march without the clipmap; the report's 20 km/s trail at
    600 m at the floor with the bracket (0.4% of pixels > 16 levels without it). Since 2026-11-04 (qa clip-motion) at
    every height inside the shell (`cdc_motion_low_max_m` 30000: the shell top + 2 km decides) and up to 25% of the scale
    a frame (`cdc_motion_low_frac` 0.25). The 12-km storm-tops loss that had kept it low (12-19% of the pixels > 16
    levels) was the low shape volume's frame (`cv2ShapeFrame`, chosen at the observer) missing from the epoch, not the
    footprint: the epoch now includes it (perf.md "Moving costs the clipmap").
    **The base band** (2026-11-10, issue_20261110_182715 "Pixelated cloud edges", `clouds_v2.cdc_base_band` 1, no UI;
    `cv2.grain.x`; cloud_v2_cdc.comp "THE BASE BAND"). The pattern's four heights are 160 m apart (cell centre +-80 /
    +-240 m), and a low cloud thinner than that between two of them read empty at all 36 points: the margin of every
    flat-based cumulus (its top comes down to its base) and whole fields of thin humilis. The march skipped it and the
    clouds' outlines followed the cells: stair-stepped edges, isolated square puffs, from any height (the report's 48 S
    150 W field; the user's own settings too: no setting the reporter changed made it). Measured at the report's shot 1
    with `-DCV2_EVAL_COUNT` and probes: 46.8k of 5.45M skipped steps held cloud (0.9%; 92% dense), all of it the low
    layer, levels 0-1, 0-150 m over the field's own base (mean 65 m), ~100 m thick, horizontally km-wide (97% still cloud
    50 m away); the read footprint (1 m .. 4x), the bracket, the plane round trip (exact), the oro / storm / terrain
    paths changed nothing. Each lane now reads the 9 columns again at 30 / 80 / 130 m over the lowest and highest
    `gCv2BaseLow` its own pattern reads met (only heights inside the pattern's range; the same call site, k >= nS):
    misses 46.8k -> 27, skipped steps 5.45M -> 5.19M. Cells nowhere near a base read nothing more; paused, nothing
    re-bakes. Cost = the cloud that is now drawn: view field evaluations +24% at shot 1 (3.69M -> 4.59M), +1% at shot 4
    (10.3 km); cloud march at shot 1 with time running ~10.0 -> ~11.2 ms (RTX 3070 Ti, 1920x1009, the reporter's
    settings; the uncontended reps of an A/B on a GPU shared with another app, the rest unusable). The image now matches
    the march without the clipmap in shape (mean |diff| 21.3 -> 4.3 levels; the rest is S2's light moments).
    **A clock step is a new epoch** (2026-11-10, issue_20261107_163510 "Cloud trails"; SatelliteSimCloudsV2.cpp "A CLOCK
    STEP"). A cell's sim-time quantum is 4 bits (`floor(ph) & 15`, half a cell of 40 m/s slide: 1.25 s at level 0,
    doubling per level), so a step of a whole multiple of 16 quanta (every 20 s at level 0, 40 s at level 1) matched the
    stamps of cells baked before it; only a 600-s step (`lightValid`) took a new epoch. The cells baked empty from the old
    clouds then skipped the cloud now there: SQUARE TILES of missing cloud over the anvil at the report's shot 4, which
    with time paused never expire. Deterministic repro (1920x1009, the reporter's settings): from shot 4, `time add 320`
    or `-320` drew blocks at 2 s and 200 frames on; `time add 330` none; `cdc_skip 0` none. The shot 3 -> shot 4 load (a
    519-s step) hit it in about half the tries, by the clock's sub-second phase. Now any step of 8 level-0 quanta or more
    (|dSimT| >= 10 s; the clipmap runs only up to `cdc_max_rate` 4x, where a frame's step is far below that) takes a new
    epoch; a second step within 64 frames (a scrub) switches the clipmap off until 64 frames after the last one, then one
    more epoch (the 3-bit epoch must not wrap onto cells baked a few steps back). After: +-320 s clean at 1 s and 2 s, the
    shapes those of `cdc_skip 0`. Steady views are untouched (a CPU branch): cloud march A-vs-A within the spread at
    shot 4 and from 400 km. The trail's scrub frames (120/121, 200/201) are within 1.5-2.9 levels of base, the speckle
    unchanged: that grain is the sparse grid under the scrub's time steps, not the clipmap.
    The screen history drops on such a step too (`history_time_jump_s` 30, no UI, 0 = the 600-s rule only): the part of
    the frame's sim-time step the time warp did not run (`cv2SimAdvanceAcc`, the sim's dt x time scale, less a Kessler
    hold; a hitch under warp is not a jump). Without it the still frames after a step blend the old clouds out at the
    still weight with the wide box. The Sun shadow volume restarts on the same jump (past `sun_volume_max_step_s` too; not while time runs, 2026-11-21).
    **The march's field must be the bake's** (2026-11-11, issue_20261111_165715): a cell is conservative only for the field
    the bake reads. The cyclone flow map's displacement held for 1 km of a ray (the march's only per-ray cache of a field
    input) made the march read cloud the bake never saw, and the skip cut it at the cells' faces: blocks in every hurricane
    view (1.47M of 12.9M skipped steps "missed" against the held value, 53 against the point's own). Any new per-ray or
    per-step cache of a field input needs the same validity in the bake, or the clipmap draws its cells (weather.md
    "Held for 1 km").
  - **S2** (`cdc_light`, `cdc_light_levels` 3): light steps 3+ read the cell's mean + variance of the light extinction
    through the gamma model E[exp(-L e)] (a cell MEAN alone darkened broken cloud by up to 18 levels: Jensen). Modest.
    Not the diffuse field's far side (tauB) since 2026-11-06: that is jittered field reads at every range ("The look at
    every range and rate", under the droplet phase).
  - **Layer mask** (2026-11-04, follow-up to "Storms between decks"; `cv2Field`'s `gCv2LayMask`, `kCv2Lay*` bits): each
    cell's low 16 bits (which held half(max coarse sigma), only ever tested for zero) are a mask of the layer functions
    that matter there -- towers (`cv2ColumnSigma`), low, mid, high, anvils/shields (+ dust, never skipped) -- with bit 64
    = cloud at some bake point (clear = empty, the skip as before). The bake (`CV2_LAYER_HITS`, `gCv2LayHit`) sets a
    layer's bit where its function was non-zero OR changed another layer at any point: the towers' strength where it cut
    a mid sheet, their proximity / rain core where the low field reads differently without them (re-run with both 0),
    their heads where the shields do (re-run without the hang), the anvil's presence where it cut the cirrus. Every lane
    ORs its bits (`atomicOr`; the check pass wrote the stamp). The march sets the mask from the point's own cell before
    each view read (the coarse step's lookup, shared with the skip) and each light-march field read; `cv2Field` calls
    only those functions; unknown / outside cells (and every other shader) call all. The lookup returns "unknown" past
    the last level's reach x 1.5 before any plane maths (orbit: +0.1 ms without that test). Conservative only as the
    skip is (the bake's 36 points at the march's footprint; the light reads' coarser footprint is not bracketed).
    Measured (RTX 3070 Ti, 1600x900, the storm report's settings, old = perf-frames 4f97691 march + bake, interleaved
    x3, `harness_runs/lm/` in the worktree): storm shot 1 still 14.2 -> 12.6 ms (march pass 9.5 -> 8.1), flying east
    from it at 4.9 km/s 21.4 -> 19.1, shot 2 still 7.5 -> 7.2, cumulus from 3 km 9.3 -> 8.4, orbit 6.6 -> 6.8, the
    report's trail 1 (climb to 326 km) 21.6 -> 22.0, trail 2 (600 m, 20 km/s) 11.6 -> 11.75; 128 registers; images at
    the noise floor (shot 1 0.95 vs 0.84 levels between same-shader passes, 0.57 vs 0.52 within one pass; cumulus,
    shot 2, orbit at the floor). The mask on the view reads alone gives about half (shot 1 -0.7, cumulus -0.4). Light
    lookups only where S2 does not serve the step: -0.9 at shot 1 instead of -1.4, nothing gained in motion.
    Per ray at shot 1 (CV2_EVAL_COUNT, the light march's field reads): the mask skipped the towers in 6.0, the low
    field in 16.9, the mid layer in 7.5, the high in 18.6, the anvils in 12.9; 0.01 found the cell unknown (cumulus:
    3.7 / 2.9 / 3.2 / 3.5 / 3.1 of ~4.5). Smaller than the -2..-4 estimated: in an As sheet within a tower's reach the towers' strength (`col.storm`, which
    cuts the sheet) keeps the tower walk on, and outside the reach the walk is already cheap (the bin's distance tests).
    FAST (camera moving) the mask costs a little: the motion bake brackets footprints and cells turn over, so lookups
    find no more to skip while the code is larger (trail 1 +0.3-0.4 ms; not the lookups: gating them off above 30 km
    changed neither orbit nor trail 1).
  - **God-ray froxels** (`godray_froxels`, `cloud_v2_froxel.comp`, `cv2GodFrox` in the flash buffer: 320 x 180 x 64,
    log depths 50 m - 400 km): the sky pass reads it instead of 3 cascade + 24 shaft lookups a step; sky -0.2..-2.9 ms,
    images at the floor (the shafts only within their reach along the view, as the old path). **Sampling (2026-10-23,
    issue 20261023_003455 "pixelation on edges"):** the shafts were a 160 x 90 bilinear upscale (12-px tiles, one ray
    through each tile's centre): thin shafts aliased and every edge was a 12-px staircase, at any resolution (the HQ
    photo too). Now each froxel's ray + depth sit at a per-frame R-sequence point in its cell (`cv2FroxJitter`, `frox.w` =
    the frame index, -1 = fixed centres without the sky TAA) and the lookup reconstructs from the same points, so the
    sky TAA averages a tent over the tile; 2 depth samples a froxel (4 at fixed depths without the TAA; 1 was grain in
    motion: tstab walk 1.17 -> 1.54), read with `cv2StvTFine` / `cv2TerrSunTFine` (finest level out, stopping once
    covered: the froxel pass got CHEAPER at 8x the reads; the march keeps `cv2StvT`). Report view (1920x1009, 0.67):
    error vs the exact direct path in the crop 2.37 -> 1.51 levels, GPU +0.1 ms (sky +0.2, froxels -0.15), flash buffer
    +11 MB, tstab walk 1.17 -> 1.20 / pitch 0.65 -> 0.71. **The HQ photo uses the direct path** (`requestPhoto` sets
    `cv2GodrayFroxels` 0 for its duration): per-pixel shafts, photo 3.9 -> 6.3 s at scale 2 (the direct path is +22 ms
    a frame at 1920x1009 0.67: never for play). The cinematic HQ export keeps the froxels.
    **No froxel sample below the sea (2026-11-24, issue_20261124_185624):** a sample past the ray's sea-level hit takes
    the surface's value. Past it, the terrain shadow map reads the inside of the Earth (T ~ 0) and the trilinear read of
    the slice straddling the surface darkened the haze in front of it: sawtooth rings of constant distance from altitude
    (terrain.md, "Rings round the nadir"). Land above sea level can still put a slice's far samples inside a hill.
  - **Flash buffer in device-local host-visible memory** (ON; `SATLIGHTSIM_FLASH_HOSTMEM=1` restores system RAM): the
    Sun shadow lattices were read across PCIe by every lit sample and sky pixel; sky -0.9..-2.3 ms.
    Where no memory type is both (GTX 970M on driver 441 / Vulkan 1.1, issues 20261125_171559 / _172129: Low at 1-2 fps,
    the cloud passes 76x the 3070 Ti's against 5-9x for the rest of the frame), the fallback is plain device-local memory
    zeroed by `vkCmdFillBuffer`, never host memory: nothing maps it but `state sun_volume=1` (skipped there). The log
    line names the placement (`device-local host-visible` / `device-local (not mapped)` / `host`). On the 3070 Ti
    (typhoon view of _172129, Low, 1857x1057): cloud bucket 6.9-7.2 ms BAR, 6.5-6.7 device-only, 10.6-10.8 host;
    the device-only frame is bit-identical. `SATLIGHTSIM_FLASH_DEVONLY=1` forces the fallback.
  - **Mie** (`tools/make_mie_lut.py` -> `assets/textures/cloud_mie.rgba16f`, march binding 24): `mie_phase` = the physical
    droplet phase (flatter clouds: ~20x less side scattering than the tuned HG pair, the MS term was tuned with the HG),
    `mie_optics` = the tuned phase x the table's structure (corona, cloudbow, glory), `droplet_reff_um`.
  - **Cap lobes** (noise mode 3, `shape_lobes` 1): the shape volume's lobe channels as rounded caps, remapped to 1 - F1's
    mean / spread; a second volume, descriptors swapped at the top of recordCompute.
  - **Billow lobes** (2026-11-04, noise mode 4, `shape_lobes` 2 = the default; "Lobe noise (0 cones, 1 caps, 2 billows)",
    slot 307, which was "Cap lobes (0/1)" / `shape_caps` — a NEW key, so settings saved with caps on get the billows;
    the old key is not read). A third shape bake (`cv2ShapeBillowImg`, same seed, +9 MB), selected by the same descriptor
    swap: no per-sample code, the march is unchanged. Each octave is a union of flattened hemispheres,
    max_i (R_i^2 - d_i^2)^0.3, R 0.7-1.0 cells; G = 4/8/16/32 cells, B = 8/16/32, amplitude x0.6 per octave; each channel
    remapped to the cap channels' mean / spread (G 0.475 / 0.120, B 0.479 / 0.119; `BILLOW_*` in cloud_v2_noise.comp).
    **Why — matched against the Disney WDAS cumulus** (`.refs/wdas_cloud/`, CC BY-SA 3.0: a reference only, nothing
    of it ships). Its VDB (read through Blender 4.3's bundled `pyopenvdb`; scripts outside the repo) at 1/8 res, taken
    as 1 km tall: the interior is a flat 0.5 under a ~0.07 H shell of 0.5-0.95; the edge reaches 0.57 within 2 voxels
    (~0.006 H: a surface, not a ramp); the base is flat (widest at 0.1-0.2 H). The comparison put each noise on the
    SAME envelope (the WDAS shape blurred by 0.12 H, as a signed distance) at the amplitude that gives the WDAS rms
    surface displacement (81 m), then measured the surface. WDAS / caps (the old default) / cones / billows:
    mean-curvature skew on the surface (sigma 4 vox) -0.32 / +0.78 / +1.53 / -0.48 (cauliflower = broad convex lobes
    with narrow sharp creases; Worley cones are pointed tips over broad valleys); convex share 0.60 / 0.62 / 0.65 /
    0.58; median lobe radius at the surface (morphological opening) 0.018 H / 0.061 / 0.067 / 0.036; surface per
    volume 0.096 / 0.062 / 0.058 / 0.073; volume in lobes of radius 0.024-0.048 H 0.14 / 0.035 / 0.024 / 0.107.
    The WDAS lobe sizes hold about equal volume per octave of radius (an r^-3 count), down to ~0.006 H.
    Below ~0.06 H (60 m at 1 km) every shape-volume noise is flat out (indicator spectrum slope -3.9..-4.0 against
    WDAS's -3.36 at 0.1-0.03 H wavelengths): the 128^3 volume's texel is 14.8 m at the 1.9 km period, so the finest
    lobes are the detail volume's (erosion) business. Tried: hemispheres with R 0.9-1.25 (overlapping, few creases:
    skew +1.78), a multiplicative cascade (finer caps on parent crowns: +0.57..+1.36), x0.5 per octave (+0.57); the
    flattened profile (exponent 0.6 on the hemisphere) is what turned the skew negative.
    Measured: cloud_march A/B in one live app (RTX 3070 Ti, 1600x900, the user's settings, 3 interleaved reps, two other agents' apps on the GPU, two contended reps dropped): caps -> billows 8.30 -> 8.42 ms (level flight at 1.5 km), 9.24 -> 9.35 (3 km looking down), 10.63 -> 10.89 (ground), 8.67 -> 8.66 (6 km over Darwin); caps-vs-caps spread 0.3-0.8 ms: neutral within the noise, the march SPV is unchanged. In the app (`harness_runs/cloudnoise/` in the worktree, not committed) the billows put
    more, smaller lobes on cumulus outlines and fewer detached round puffs beside them.
  - **Billow erosion** (2026-11-04, noise mode 5, the same `shape_lobes` 2): the detail volume's R / G (the erosion,
    4/8/16 and 16/32/64 cells of smooth F1 at the 1.8 km `detail_period_m`) as billows too — R 4/8/16/32, G 16/32/64,
    x0.6 per octave, flattened hemispheres SMOOTH-unioned (log-sum-exp of R^2 - d^2 over the 27 cells, k 8; the detail
    is smooth because hard creases drew dark veins over storm tops), remapped to the smooth-F1 channels' mean / spread
    (R 0.523 / 0.099, G 0.517 / 0.104; `DBILLOW_*`). A sixth bake (`cv2DetailBillowImg`, the detail's seed),
    `cv2DetailActiveView()` swapped into march binding 4 with the shape; the march SPV is unchanged.
    Erosion in the billow regions is mix(df, 1 - df, billow): 1 - df carves the creases and leaves the lobes, so the
    detail acts as a second, finer lobe field. Measured as above with the erosion added to the margin (0.6 x the
    lobes' spread, the detail at its own period), WDAS / caps + smooth F1 (before) / billows + smooth F1 / billows +
    billow erosion: curvature skew -0.32 / +1.80 / +1.04 / +0.27; convex share 0.60 / 0.63 / 0.60 / 0.58; median
    surface lobe radius 0.018 H / 0.042 / 0.030 / 0.030 (p25 0.018 H for the last); surface per volume 0.096 / 0.076 /
    0.082 / 0.089; volume in lobes of radius 0.006-0.024 H 0.097 / 0.022 / 0.029 / 0.040. The smooth-F1 erosion is an
    inverted cone with a rounded tip: it pushed the skew positive by +0.3..+1.0 on any shape noise. The spectrum
    slope at 0.1-0.03 H stays -3.9 (WDAS -3.36): the detail texel is 14 m, so radii of 6-14 m (WDAS's finest) are
    below what either 128^3 volume holds; matching them needs a finer volume or a third fetch.
    Measured: cloud_march caps -> billows (shape + erosion), same A/B as above: 8.42 -> 8.35 ms (1.5 km level), 9.03 -> 8.90 (3 km down), 10.24 -> 10.45 (ground), 8.35 -> 7.95 (6 km; +-0.9 rep spread): neutral. In the app the erosion's change is confined to cloud outlines (image diff vs the shape-only billows 0.37-0.70 levels mean against a 0.26-0.67 same-setting floor; telephoto on a cumulus 3-5 km away 0.49 vs 0.26, crisper small lobes on the top edges): at these distances the 28-112 m erosion lobes sit within a few pixels of the silhouette.
  - **Full-resolution clouds** (`full_res`, "Full-resolution clouds", S9, `cloud_v2_combine.comp`): the CLOUD grid
    (`computeCloudExtent()`: the v2 march / resolve images and the final cloud targets A/B) is twice the half extent;
    `computeHalfExtent()` stays half (scene depth, `cloud_march.comp`'s dispatch). The march always runs sparse there
    (1 full-res pixel in 4 = the half-res full rate's rays; full / half / adaptive rates off) and reads its grid from
    `cv2.grid` (no longer the scene depth's size) and the depth at `pix >> grid.z`. `cloud_march.comp` composites at half
    res into `cmHalf*` (bindings 5/6 rewritten, + 24/25: its storage images are at the 4 floor), taking the cloud as the
    full-res image's 2x2 box (the bilinear tap at the half texel's centre) and carrying the composite's DERIVATIVES with
    respect to the cloud's transmittance and radiance through every step (aurora / dust suppression, plumes in front /
    behind, beam lines, cirrus); the combine pass writes B = B_h + dB/db (b_f - b_h) + dB/da (a_f - a_h) and
    A = A_h + dA/da (a_f - a_h) per full-res pixel, all half terms bilinear: exact for the cloud alone and the affine
    steps, first order for the pow() suppressions. The half-res fix-ups (isolated texel tent, edge lean, missing distance)
    and the alpha's signed distance move into the combine at full res; the ground shadow is a [1 2 1] tent of the half
    texels. The sky pass skips its joint-bilateral upsample when the targets are finer than the scene depth. The resolve
    uses a [1 2 1] tent of the quarter grid (widened under 6-24 px of parallax) where it has no usable history — on EVERY
    sparse grid (half-res too: tstab "chaos" there 7.85 -> 4.91). **ON for Medium / High / Ultra** (the compiled default,
    `applyGraphicsPreset`: off on Low / Planetarium / Potato), 2026-10-22 (the user; Medium too, issue 20261022_180607: half res
    flickered badly at Medium's 67% render scale). The noise LOD stays the HALF-res
    pixel's (`motion.w` = 2): at the full-res pixel it cost +2 ms at 58 km and the sub-pixel noise flickered from orbit.
    **The march's scene depth is parallax-corrected on the full-res grid** (2026-10-22, issues 20261022_210358 "Tremendous
    flicker when moving above clouds", 1278 km at ~700 km/s, and _220214; `cloud_v2_march.comp` after the `tScene` fetch):
    the depth is the half-res texel's, traced through its centre, half a full-res pixel off the march's ray. Near the limb
    from orbit the ground's distance changes by tens of km over that half pixel, so every ray of the even (higher) rows
    stopped at the lower ray's ground, short of the cloud: on the frames whose sparse offset sampled even rows (the y
    offset alternates each frame) whole cloud systems vanished — a period-2 flicker in motion and "lost far masses"
    (`harness_runs/rc1022c-e`: debugview cloudtrans alternated 187 / 243 frame to frame; the sample held at an even row
    never showed the mass, at an odd row always did; a still view's sub-pixel jitter hid it). Fix: + the difference
    between the two rays' hits on the sphere through the depth's own hit (exact for flat ground at any height), bounded
    to +-25% of the depth (a ridge silhouette bleeds at most that on the half pixel it straddles); 128 registers. Before
    finding it, two workarounds went in and stay as A/Bs (`clouds_v2.full_res_moving_mode`, default 0 = the sparse
    rotation): 1 holds the sample at one pixel (no flicker; masses lost, since it held an even row), 2 marches every pixel
    while the EYE moves from altitude (`cv2EyeStillFrames`; +1-6 ms). After the fix, mode 0 vs 2 (`harness_runs/rc1022g`,
    the four issue paths): flicker (pixels reversing > 12 levels a frame) 0.48 / 0.39 / 2.69 / 0.79% vs 0.47 / 0.39 /
    2.69 / 0.93%, far band within ~1 level of settled, GPU 11.7 vs 18.0 ms on the 1278-km flight (before: 3.92% and
    -17.9 levels in mode 0). **The adaptive rate and the half-rate checkerboard never run on the full-res grid** (their
    tile targets are half-res sized: with mode 2, decelerating under 150 m a frame turned it adaptive and drew tile-sized
    squares, and a 165 deg/s pan at 455 km a stair-stepped frame of misplaced cloud — issue 20261022_220214). Also fixed: the
    clipmap motion guard counted a frame as slow when the cloud history was invalid (> 20 km a frame), so the fastest
    flight switched the clipmap back ON with stale cells. **Harness trap:** `report load` restores only the keys saved in
    the report: a `set` of a newer key persists into later variants; and a long `wait settle` at a pose leaves state that
    makes the next run's moving frame at that pose look right — A/B in separate runs or in a fixed order.
    Measured (1920x1009, clipmap on, vs half-res full rate, `harness_runs/s0/s9b`, `lodviews`): cloud bucket 58 km 12.5 ->
    14.9 ms, anvils 10.6 -> 12.1, cumulus 13.9 -> 15.7, Pacific 9.0 -> 10.9; resolve +1.0, composite + combine +0.2..+0.4
    (the probe that ran the composite at full res: +0.6..+5.3); 128 registers. Cloud edges full-res sharp
    (`harness_runs/s0/lod_crops.png`). Motion: tstab cumulus 2.91 -> 3.13, equal but "chaos" (fast flight inside cloud)
    2.1 -> 4.3. Edge flicker (issue 20261021_173131's three shots, `zig.py`, `harness_runs/s0/flk`, share of reversals
    > 12 levels): the user's settings 0.053 / 0.171 / 0.310%, half-res full rate 0.004 / 0.022 / 0.019%, full res 0.014 /
    0.063 / 0.065%. No validation errors. Not done: the lightning pass's engine-light ground term gathers the half-res
    depth with the cloud grid's weights. A user settings.json saved with `full_res` 0 (the key existed off since
    2026-10-21) keeps it off.
  - **Amortization: what the full-res grid already does, and larger blocks** (2026-11-04, branch qa/20261104/cloud-upscale,
    `harness_runs/cu/`; the user's reference: EVE's volumetrics, which march 1 pixel in 9-16+ a frame and reproject).
    With `full_res` 1 (the user's) the march ALREADY runs 1 ray per 2x2 block a frame below `full_rate_above_km`: the keys
    `adaptive_rate` / `sparse_when_still` / `half_rate_moving` act only on the half-res grid (and above 30 km), so "full
    rate" in the user's settings is the sparse 1/4. **`sparse_block`** (2, 3 or 4; default 2; no slider) sets the block on
    the full-res grid's sparse march (`cv2SparseBlockNow`, `cv2.gnd.z`): one ray per K x K block, the offsets over K*K
    frames (3x3 a Latin-square order, 4x4 Bayer's), the per-visit jitter steps per K*K frames; the resolve's quarter-grid
    maths take K (`b = c / K`, `isNew`, the bilinear / tent positions), its shared ring (laid out for 2x2) gives way to the
    per-pixel loop, and smooth tiles stay 2x2-only (off for K > 2). The opacity profile (`cv2Profile`, per 2x2 block) is
    written only by the blocks marched this frame: older entries persist up to K*K frames.
    **Cost** (RTX 3070 Ti, render 0.8 of 1920x1009, interleaved x2 in one app, `harness_runs/cu/b7.satcmd`; `march_a` /
    the cloud bucket, ms): anvil issue 20261104_111947 still 2x2 43 / 49, 3x3 29 / 36, 4x4 21-24 / 28-31; walking (the
    player's 1 x AGL / s = 9 km/s at 11 km, `path play fps=60`, bucket) 121 / 68 / 47. Storm 20261104_020257 shot 1 still
    10.7 / 16.5, 9.8 / 16.2, 6.5 / 12.6; walking 26 / 16.5 / 13.5. Cumulus (profile_log_1004j 37, noisier run) 3.0 / 5.3,
    2.0 / 4.4, 1.6 / 4.0. The resolve costs +0.5 ms at 3x3 / 4x4 (per-pixel ring). The half-res grid at 1/16 of the render
    pixels (`full_res` 0, sparse) is 21 / 26 still at the anvil: there the march's cost is proportional to its rays.
    **Moving, the anvil's march costs 2.5x its still cost** at 2x2: the occupancy clipmap's motion guard switches the
    skip off (`cdc_motion_guard`, perf.md "Moving costs the clipmap"; guard 0: ~75 ms instead of 120-180).
    **Quality in motion** (tstab-style, shared settled references, `harness_runs/cu/gents.py` + `scorets.py`: mean |diff|
    vs settled; `edge` = on the reference's strongest 5% gradients): every full-res pixel marched every frame (`full_res_moving_mode`
    2) is within ~5% of the 2x2 rotation (anvil walk 2.93 vs 3.06, storm walk 1.26 vs 1.36): **the moving image's grain and
    stair-stepped edges are not the amortization** but the resolve's fast-motion path (past 6-24 px of parallax a frame it
    takes 0.7 of a tent of this frame's single rays) and, at the anvil, the Sun shadow volume's bake following the eye
    (dark diagonal bands that the settled frame does not have). 3x3 vs 2x2: anvil walk 3.20 / 3.07, pan90 2.25 / 2.08;
    storm walk 1.27-1.51 / 1.36-1.53, pan90 0.84 / 0.85; cumulus walk 1.05 / 1.17, pan90 0.68 / 0.61. 4x4: anvil walk
    3.35-3.52, pan90 2.37-2.42; storm walk 1.47-1.74, pan90 0.71-0.95; edges +25-50% in pans (storm 1.42 -> 2.13).
    Run-to-run spread of one variant ~0.1-0.2. Still views converge to the same image (diff 0.3-0.4 levels).
    **At the user's frame rate it is different** (the same walks played at 10 fps, the anvil report's 10 FPS: six times the
    motion a frame): every pixel marched vs 2x2: storm walk 1.37 vs 1.76 with the high-pass error (grain, 2-px blocks,
    stair-steps) 0.41 vs 0.92; anvil walk 2.54 vs 2.76, edges 8.2 vs 9.0; 4x4 1.88 / 3.44. There the history is lost every
    frame and the resolve draws the sparse grid's tent: the "pixelation on cloud edges while moving" is the 2x2
    amortization at a low frame rate, and the cure is frame rate (or every pixel in motion, ~4x the march).
    **Not adopted** (A/B variants, `harness_runs/cu/v/*.txt` for `shader_variant.py resolve`): a GUIDED estimate for the
    pixels without a ray (the four samples weighted by their likeness to the clamped history): storm pan edges 1.42 ->
    1.06 but anvil pan 3.62 -> 4.21 (it made the history sticky); scaling those pixels' weight by 4 / K^2: slightly worse
    in walks. **Kept as an A/B, default OFF** (`history_depth_test`, `cv2.gnd.w`): the depth-consistent history (resolve
    comment "DEPTH-CONSISTENT HISTORY"; the resolved distance rides in the age image's y, RG32F, always written): storm
    walk 4x4 1.74 -> 1.54-1.63, but 2x2 1.36 -> 1.57 and anvil neutral — taking 0.3 instead of 0.7 of the new frame in
    fast motion trades grain for lag, and the settled-reference error counts the lag. **No block size reached parity
    with 2x2 in motion, so `sparse_block` stays 2 (the user's settings unchanged)**; 3 is the closest (~5-10% more error
    for ~20% less march at the anvil).
    **A STILL view takes 3x3** (`sparse_block_still` 3, default; 2 = off; no slider; 2026-11-08, issue_20261108_172846
    "Big laggy formation"): once `cv2StillFrames` reaches 64 (no turn, step, zoom or time warp; 1x time counts as still),
    the eye below `full_rate_above_km`, and the history valid, `cv2SparseBlockNow` is 3; the first moving frame is 2x2
    again, so motion is unchanged. The host marks the mode with 0.25 on `cv2.gnd.z` (both shaders round K) and the resolve
    scales the weight of a pixel WITHOUT a ray this frame by 3 / (K^2 - 1), after the age floor: its own rays keep the 2x2
    grid's share against the interpolated estimate (at full weight the 8 in-between frames blended the 3-px estimate in
    2.7x as much and the settled image was visibly softer: lobes' outlines, the deck's grain). From orbit (900 km) the
    settled 3x3 lost the small cumulus puffs at any weight (0.97-1.24 levels from 2x2 vs an A-vs-A 0.53; 1/(K^2-1): 0.97,
    0 = no estimate: 1.41 and grainier), hence the height gate (2026-11-08; superseded 2026-11-09: that loss was the
    estimate's share, and from orbit a block of its own now runs at 1/(K^2-1): see "THE ORBIT BLOCK" below). The smooth tiles are off at 3x3; the trade wins anyway
    where they do little (the report's anvil: 82% of the 2x2 slots marched) and also measured faster in smooth-ish views.
    Cloud march (RTX 3070 Ti, 1920x1009, interleaved x3 in one app, 2 -> 3, ms; `qa/waves/20261108/evidence/laggy/`):
    report shot 1 31.4 -> 21.4, shot 2 30.2 -> 23.7, the ITCZ tower (issue 20261106_184711) 18.7 -> 13.2, cumulus from
    100 m 11.3 -> 9.3, from 3 km 12.5 -> 9.8, trade cumulus from 20 m 11.2 -> 9.2, orbit unchanged (gated). Settled
    captures vs 2x2 (mean |diff|, the A-vs-A floor in brackets): 1.47 (1.55), 0.78 (0.65), 1.25 (1.34), 1.75 (1.90),
    0.77 (0.78), 2.61 (3.35); shot 2's crops show slightly less grain in the deck's speckled patch. A still view with time
    running refreshes each pixel every 9 frames: slow evolution lags a little more in the history.
  - **THE ORBIT BLOCK: one ray per 3x3 from orbit while the view is quiet** (`clouds_v2.sparse_block_orbit` 3; 2 = off;
    2026-11-09, issue_20261109_184851, commit dc8cad8). **Defaults since 2026-11-23** (wave 20261122 c30, the user's pick
    of the first-ascent option A, perf.md "The first-ascent views"): `sparse_block_orbit` 4 (one ray per 4 x 4) and
    `sparse_block_orbit_moving` 1 (the block in motion too, 8 frames after the history is valid), with the orbit render
    scale (render-pipeline.md "The orbit render scale"): settled 48.6 -> 29.8 ms at 1517 km, 46.0 -> 28.8 at 540 km.
    Both act only above `full_rate_above_km` (the `high` / `eyeH >` tests in "FROM ORBIT"): the ground view is
    untouched. Softer from orbit, by the user's choice (crop `qa/waves/20261122/evidence/c30/`). **Gate of 2026-11-09** (`clouds_v2.orbit_gate` 0; the default
    gate is "THE ORBIT BLOCK'S GATE: the turn budget" below; SatelliteSimCloudsV2.cpp `fillCloudsV2Params`, "FROM
    ORBIT"): the eye above `full_rate_above_km` (30 km), the history valid, the eye's step plus the volumes' slide under
    time warp under 0.1 cloud-grid pixel a frame (over the nearest a cloud can be), NOT turning or zooming, for 64
    frames. Real orbital speed and 1 min/s pass; boosted flight, 1 h/s, a pan and the first second after a jump do not
    (they keep the 2x2 grid, held pixel, as before). **Resolve:** a pixel without a ray this frame takes 1 / (K^2 - 1)
    of its 2x2 weight toward the interpolated estimate (`cv2.gnd.z` fraction 0.375; the still block below 30 km keeps
    3 / (K^2 - 1), fraction 0.25). Unlike the 2x2 grid in "moving" states the block keeps ROTATING its ray (not held):
    at 1 min/s from orbit the history holds, so the full-resolution image accumulates (held, it would be a
    third-resolution image).
    **Why the 2026-11-08 gate no longer holds** ("from orbit the settled 3x3 loses the small puffs"): it was the
    estimate's share. Settled crops at issue shot 1 vs 2x2 (mean |diff| / pixels changed; A-vs-A 0.61 / 0.02%): 3x3 at the
    full weight 2.40 / 8.0%, at 3/(K^2-1) 1.88 / 3.7%, at 1/(K^2-1) 1.58 / 0.64%, no estimate 3.56 / 12.6% (grainier). The
    user compared the crops: "they match".
    **Measured:** shot 1 2x2 71.9 -> 3x3 37.5 ms (base march); in the final stack the block alone is worth 9.1 ms at shot 1
    and 12.8 ms at shot 3; at 1 min/s (the report's state) shot 1 69.2 -> 36.7 with the whole stack. 4x4 is ~-4 ms more
    at shot 1 (cloud bucket 23.7 vs 26.8) but softer: not adopted.
    **Stability** (matrix, mean |diff| moving vs settled). The FIRST CUT (8 quiet frames, on through turns) made every
    orbit pan 0.3-0.7 levels worse (sunset_300km look 0.94 -> 1.66, stA_300km 0.79 -> 1.34, signed +: softer) and the
    jump to 850 km 1.93 levels from settled at +60 frames (2x2: 0.68): hence "not while turning, 64 frames". The SHIPPED
    gate (`mx/orbit2`): the pans are back at base's share of pixels past 16 levels (0.1%) and 0.05-0.3 levels of mean above
    base (brk_300km 0.58 -> 0.70, dense 0.55 -> 0.60, ovc 0.46 -> 0.66, stA 0.79 -> 0.98, term 0.53 -> 0.62, sunset 0.94 ->
    1.26): the moving frames are the 2x2 grid's as before, their settled reference is now the 3x3 image. Fast flight is
    within 0.2 levels of base, time-warp steps 0.75 -> 0.70 / 0.65 -> 0.58 / 0.65 -> 0.60. One flag is left in
    `cloudsky_matrix.py compare`: the stB_300km pan, signed 0.54 -> 1.24 (mean 1.06 -> 1.39, 0.0 -> 0.1% past 16).
    **When a view becomes quiet** the image moves from the 2x2 image to the 3x3 one over the next frames (~1.6 levels
    mean, 0.6% of pixels past 8 at shot 1): 60 frames after a jump to 850 km a frame is 1.7 levels from its settled
    reference where the base run is 0.7.
    **Costs with the shipped gate** (matrix `orbit2`, GPU p50 / path mean): stills as the first cut (ovc_850km 54.2 ->
    30.8, dense_850km 46.2 -> 29.1, stA_850km 50.3 -> 24.9); a 90 deg/s pan keeps most of base's cost (brk_300km 25.3 ->
    23.4, ovc_300km 34.2 -> 28.8, stA_300km 30.7 -> 27.6, sunset_300km 31.7 -> 27.5); time warp started from a settled
    view keeps the block (brk_300km 27.0 -> 20.7, dense_300km 35.5 -> 24.7, stA_300km 39.6 -> 24.0).
    **The resolve's wide estimate stays inside the filled region** (2026-11-24, issue_20261124_195458 "Odd corner
    artifact"): in motion (`mf` > 0) the [1 2 1] tent widens with four taps 1.5 samples out of `tqPos`, which is clamped
    to [1, qs - 1]; the taps reached the row and column just past the quarter grid's `qs` samples. The new-sample
    texture is the whole grid's size and at 4 x 4 those texels are never written, so they held samples from an older
    view (a 2 x 2 stretch earlier in the flight): climbing 10 -> 257 km at night, the last 6 rows and ~8 columns showed a
    bright orange band (bottom rows 100-110 levels over the rows 10 px in). Each tap is now clamped to [0.5, qs - 0.5].
    Knockouts that named it: `sparse_block_orbit_moving` 0 -> 0.0; rejecting moved history reads near the edge only
    109 -> 81. Measured (RTX 3070 Ti, 1920x1009, the report's trail at 30 fps, frames 200 / 280 / 330): edge excess 39.9 /
    100.9 / 110.0 -> 0.0 on the bottom, 4.5 / 31.7 / 41.2 -> 0.0 on the right; cloud bucket in motion 22.69 -> 22.54 ms (3
    interleaved reps, resolve only).
  - **THE ORBIT BLOCK'S GATE: the turn budget** (`clouds_v2.orbit_gate` 1; 0 = the gate of 2026-11-09 above, exactly;
    2026-11-22, issue_20261122_114811; SatelliteSimCloudsV2.cpp `fillCloudsV2Params`, "THE TURN BUDGET"; settings.json
    keys, no sliders; harness `state` -> `clouds_v2.orbit_gate`: `turn_px`, `debt_px`, `over`, `still_frames`, `still_s`,
    `since_jump_frames`, `since_zoom_frames`, `turn_load`, `accum_now`). The 11-09 gate counts 64 quiet FRAMES and a
    turn past 0.3 cloud-grid pixel a frame, or any zoom, zeroes the count. In the first-person camera (2026-11-17)
    every mouse motion turns the view and one mouse pixel is 1.9 cloud-grid pixels at a 46.5 deg field: any touch cost
    the 2x2 grid for 64 frames, 3.7 s at 17 fps (the report: 57.4 ms, march 44.5, taken 29 frames after the camera
    stopped; settled 3x3 44.4). The gate sorts motion by what the history loses to it. Every number below is the
    report's view (1037 km, looking down, High, 1920x1009, RTX 3070 Ti) unless a cell is named; evidence, generators
    and tables: `qa/waves/20261122/evidence/c13/`.
    **A turn** reprojects exactly, so the block rides it: up to `orbit_turn_px_s` 480 cloud-grid pixels a second and
    `orbit_turn_px_frame` 16 a frame (the turn = the view rotation's angle over a pixel's angle; at 46.5 deg on a
    1009-px grid a pixel is 0.049 deg: 23 deg/s at 60 fps, 16 deg/s at 20 fps). Pixels turned above the limit are a
    debt that drains at the limit; past `orbit_burst_px` 64 the block is off (the 2x2 grid's held pixel, as before)
    until the view has not turned (0.3 pixel a frame) for `orbit_wait_frames` 16 frames and `orbit_wait_s` 0.8 s. A
    nudge or a flick under the burst costs nothing. The limit has a per-second and a per-frame part because the error
    has both: the strip a turn uncovers takes nine frames to fill, so its width is nine FRAMES' turn (at 46 and
    92 px a frame with the block held on, +0.3 to +0.6 levels against the 2x2 grid; at 20 px a frame nothing over the
    slow turns), while the softening below grows with the number of frames turned.
    **The accumulation cap while the block turns** (`orbit_turn_accum` 8; 0 = off): `cv2.samp.x` ("sampler_accumulation",
    32) comes down to 8 on the frames that turn, in octaves over a load of 2 to 8 turning frames (the load forgets over
    32 frames: one nudge leaves the cap at 32), and a still frame has the still cap again (a pixel's age grows back by
    itself). WHY: on the block a pixel's own ray comes every ninth frame and weighs 1 / (cap + 1) = 3%; the eight
    Catmull-Rom resamples of the history between two rays then compound over ~300 frames, and the block held through a
    turn at the still cap (`sparse_block_orbit_moving` 1) is softer the longer the turn lasts, whatever its rate: last
    frame of a 2-s pan against the settled view, mean |diff| above the 2x2 grid's, at 20 fps (40 frames) +0.20 to
    +0.27 from 0.5 to 20 deg/s, at 60 fps (120 frames) +0.6 at 2 and 5 deg/s (1.65 against 1.00; 0.67% of pixels past
    16 levels against 0.10%; signed negative: small puffs lost). With the cap (2 / 5 deg/s at 60 fps, same run): 16
    +0.35 / +0.35, 8 +0.04 / +0.16, 4 +0.08 / +0.19; at 20 fps 8 +0.10 / +0.22. The settled image is not involved:
    the cap is 32 on every frame that does not turn, and the frames after a stop converge on the same reference.
    **A jump** (no history), **an eye step or a time-warp slide** past the 11-09 tenth of a pixel a frame (per frame,
    as before): `orbit_jump_frames` 64 frames, the 11-09 count. Not shortened: the Sun volume and the clipmap refill
    under the history after a jump, and frames 60 after identical jumps (20 fps, 9 trials a kind) are 1.35 to 3.2
    levels from settled in two modes; waits of 32 and 20 frames were in the worse mode more often than 64 (+60 mean
    over 6 trials: 1.96 / 2.22 / 2.50). The report's own arrival was a go-to (70-km steps a frame, i.e. jumps): its
    wait is still 64 frames (3.9 s at 16.6 fps).
    **The jump's wait in seconds** (`orbit_jump_s` 1.0; 0 = frames only; 2026-11-22, issue_20261122_213304 /
    _190752): the block is also back once `orbit_wait_frames` 16 frames AND `orbit_jump_s` seconds have passed since
    the jump, if that comes before the 64 frames: 60 fps keeps ~60-64 frames, 17 fps waits 17 frames (1 s) instead of
    64 (3.8 s). WHY: a player climbs from orbit in bursts (Q / E boosted: 35-190 km a frame, every frame a jump past
    the 20-km history step) and stops to look; both reports' trails (`trail` in report.json) show it, and their state
    was taken 17 and 40 frames after the last climb step (`eye_still_frames` = the frames since that step exactly;
    `hints.live.still_s` counts only turns of the view, not the climb). Played back as the user plays (their trail with
    `path play fps=17`, 1920x1009, their settings) the frames after a stop ran the 2x2 grid for ~3 s: 61-63 ms at
    540 km, 67 at 1517 km, then 43 / 49 on the block. With the 1-s wait, the 64 frames from the report's moment on
    (interleaved in one app, 3 reps High / 2 Medium): 540 km High 53.9 -> 44.7 ms, Medium 31.6 -> 27.2; 1517 km
    (already 40 frames past its step) High 53.2 -> 48.6, Medium 30.6 -> 27.7; the 64 frames after unchanged. COST: the frames 1-4 s after a stop are further from settled
    (the 3x3 grid converges 2.25x slower): at 540 km +20 frames 2.9 against 1.8 levels, +60 2.2 against 1.3 (half-size
    captures; the two settled references differ by 1.2 there: lightning), at 1517 km +20 1.3 / 1.0, +60 1.1 / 0.8.
    Measurements and sheets: `qa/waves/20261122/evidence/c21/`.
    **A zoom** resamples the history at another scale: `orbit_zoom_frames` 32 and `orbit_wait_s` (after a 1.5x zoom
    in, 120 frames on, the frame is 0.94 from settled with a 48-frame wait, 0.98 with 32, 1.05 with 16, 1.14 with none).
    **The wait after a fast pan** (1 s at 90 deg/s, then still, 20 fps; error against settled at +4 / +20 / +40 / +80
    / +120 frames): the 11-09 gate 0.88 / 0.70 / 0.64 / 0.56 / 0.51; block back after 48 frames 0.99 / 0.78 / 0.67 /
    0.57 / 0.54, 32 0.97 / 0.76 / 0.68 / 0.59 / 0.56, 16 1.01 / 0.80 / 0.68 / 0.61 / 0.58, 9 1.01 / 0.86 / 0.76 /
    0.67 / 0.64, never off 1.37 / 1.06 / 0.90 / 0.78 / 0.72: 16 frames (8 of the held pixel + two rounds of the 2x2
    grid) is as good as 48 within 0.05, 9 is not. What the earlier block costs is the tail: the 3x3 grid converges
    2.25x slower, and 80 to 100 frames after a stop the new gate's frame is 0.05 (fast pan), 0.10 (zoom) and 0.13 (a 5 deg/s
    turn ridden on the block) further from settled than the 11-09 gate's (0.54-0.65 against a floor of 0.22).
    **No pop at the switch:** frame-to-frame mean change of the cloud region after a pan stops (half-size frames,
    median 0.07, an 8-frame beat of 0.11-0.13 on both gates): the block comes on at +16 / +17 with steps 0.08 / 0.12 /
    0.09, on the 11-09 gate at +64 / +65 with 0.07 / 0.08 / 0.07; the largest step after the stop is 0.20 on both.
    **Turn table** (last frame of a 2-s pan ending at the view's pose against its settled frame, matrix way: 0.5x, 3x3
    median; mean |diff| / % past 16 levels; path GPU ms; 11-09 gate | new gate | `sparse_block_orbit_moving` 1).
    The view at 20 fps (settled 44.4 ms): 0.5 deg/s 0.86 / 0.06 57.5 | 0.89 / 0.06 44.6 | 1.11 / 0.12 44.5; 2 0.91 /
    0.04 57.5 | 1.00 / 0.10 44.4 | 1.17 / 0.18 45.3; 5 0.89 / 0.03 56.1 | 0.97 / 0.11 43.9 | 1.25 / 0.17 43.7; 10 0.88
    / 0.02 54.4 | 0.99 / 0.12 43.6 | 1.16 / 0.15 44.8; 20 (20.5 px a frame: off after the burst) 0.90 / 0.01 52.3 |
    0.96 / 0.02 49.3 | 1.24 / 0.21 37.5; 45 1.01 / 0.02 41.9 | 0.95 / 0.02 45.4 | 1.31 / 0.28 36.5; 90 1.09 / 0.07
    39.1 | 1.07 / 0.07 33.4 | 1.53 / 0.50 31.0. At 60 fps: 0.5 (under the 11-09 threshold: all three on the block)
    1.25 / 0.12 38.7 | 1.33 / 0.13 37.2 | 1.48 / 0.14 37.6; 2 1.08 / 0.11 48.6 | 1.12 / 0.17 37.2 | 1.69 / 0.70 37.0;
    5 1.08 / 0.08 49.2 | 1.21 / 0.13 37.1 | 1.59 / 0.51 37.5; 10 1.07 / 0.08 46.0 | 1.21 / 0.22 37.8 | 1.66 / 0.48
    37.3; 20 1.04 / 0.05 46.0 | 1.16 / 0.14 37.2 | 1.45 / 0.32 36.4; 45 (15 px a frame: off) 1.02 / 0.04 41.2 | 1.07
    / 0.05 41.5 | 1.41 / 0.30 35.3; 90 1.05 / 0.04 36.0 | 1.00 / 0.03 35.9 | 1.38 / 0.31 32.8. Matrix cells at 60
    fps, user settings: sunset_300km (settled 28.5 ms) 2 deg/s 0.68 37.0 | 0.59 28.8 | 0.81 28.5; 5 0.70 37.4 | 0.72
    28.9 | 0.83 28.6; 20 0.68 38.0 | 0.68 28.3 | 0.76 28.0; 90 0.73 40.3 | 0.71 40.7 | 0.77 30.8; ovc_850km (settled
    39.4) 2 deg/s 1.41 49.9 | 1.29 34.5 | 0.93 36.7; 5 1.48 46.6 | 1.07 32.7 | 0.79 33.6; 20 1.37 43.7 | 1.51 30.3 |
    1.15 31.5; 90 1.57 39.9 | 1.65 42.9 | 1.22 28.0 (over the deck the 2x2 grid's held pixel is the worse image, signed
    +1.5; path GPU means also follow what the pan sweeps over, and repeat within ~3 ms).
    **Cost** (time at 1x, real frame time, first-person mode, 3 interleaved reps): settled 48.3 ms (11-09 gate) /
    48.4 (new); a 1-px mouse move every 30 frames 62.0 +- 0.1 / 48.0 +- 0.3. Preset Medium at the same view: settled
    27.0 / 27.7, the mouse 35.2 / 27.5, a 5 deg/s pan 34.1 / 26.3. After a 1-s 90 deg/s pan the block is on 16 frames
    after the stop (0.96 s at 16.6 fps) instead of 64 (4.1 s). Below `full_rate_above_km` the gate only resets its
    counters (stA_2m 22.9 / 22.7 ms, ovc_11km 26.8 / 26.7; captures differ by their own A-vs-A).
  - **Smooth tiles while moving** (`smooth_moving` 0.5, no slider; 2026-11-04, perf.md "Moving marched every sparse
    slot"): the smooth tiles (cloud_v2_tiles.comp kMode 1 / 2, march pass F: a 32x32 tile whose last resolved frame
    varies by less than `smooth_tile_threshold` 30 levels in every 4x4 window is marched at a quarter of the sparse
    grid) stay on while the eye moves, and in fast flight, at the threshold x `smooth_moving` (15 levels); after 64
    eye-still frames the full threshold. 0 is the old rule (only after 64 eye-still frames and steps <= 150 m), under
    which a moving view marched every sparse slot (anvil 360k rays vs 224k still) -- that, and not disocclusion or a
    moving mode, was the moving view's extra rays. The classification reads last frame's resolved clouds at the same
    pixel (no reprojection); in motion that frame is partly the quarter grid's tent and reads smoother than it is, which
    is why the moving threshold is halved: at 1 (moving rays = still rays) the 10-fps anvil walk drew coarser
    stair-steps (+6% of pixels past 16 levels), at 0.5 it is at the A-vs-A spread.
  - **Defaults (2026-10-22, the user: "continue forward"):** the occupancy clipmap (`cdc_skip` 2) and the god-ray froxels
    (`godray_froxels` 1) are ON; S2, Mie and cap lobes stay off. Default-settings totals at 1920x1009 (`harness_runs/s0/defs`,
    no validation errors): 58 km 26.3 ms (old defaults 34.0), anvils 29.0 (24.4), cumulus 32.0 (27.2), Pacific 27.7 (25.4):
    full-res clouds cost +2..+5 ms near the ground over the old half-res sparse march, the clipmap and froxels pay part back.
  - **The Sun transmittance volume (S3, 2026-10-22; `cloud_lightning.glsl` cv2Stv / cv2StvT, bake in
    `cloud_v2_lightning.comp` logical workgroups 5-17, each split over 8 physical ones of 32 rays x 8 threads (a ray's 48
    knots, 6 a thread, joined by a prefix of their optical depths; dispatch 5 + 13 x 8 — 2026-10-23: one thread a ray on 13
    workgroups was ~0.9 ms of latency with the GPU idle), UBO stvL0-3 / stvH / stvV; **each of that pass's jobs reads
    `cv2Field` from ONE call in a loop** (2026-12-22): the field is ~11k operations written out, a driver's build time
    follows that size, and 13 calls made the pass the slowest shader of all; `web/tools/inline_size.py` shows it. The
    browser builds the jobs as five pipelines, `CV2_LT_PART`):
    THE Sun shadow for the cloud key light, the god rays (froxels or direct reads in sat_sky.frag), the fog / dust and the
    GROUND (one lookup in cloud_march.comp). **The fine grid, the two shaft rings, the cascade and the layer shadow map are
    DELETED** (2026-10-22, the user: "delete it"): their bakes, buffers, UBO fields (sunCasc0-8, layEye / layRef / layBake;
    `layA/E/N` stay as the clipmap plane's axes, `cv2CdcAnchor`), `cloud_v2_layers.comp`, `cv2_layer_map.glsl`,
    `cloudGroundShadowV2`, and the settings "Far cloud shadows", "Far cloud shadow range", ring 2 cell / depth, "Layer
    shadows", "Cirrus self-shadow" and "Sun shadow volume" (slots 269, 282, 287, 288, 296, 297, 312 free); march set binding
    22 is unused (bound to the blue-noise tile). "Haze near clouds" moved to `mid3.w`, the resolve's fill gate to `cu2.w`.
    The flash buffer shrank ~5.5 MB. Sections below that describe those structures are history. 4 nested levels of
    128 x 128 parallel rays toward the Sun, cells = "Sun shadow cell (m)" (key `shadow_ring1_cell_m`, slot 286) x 1 / 4 / 16 / 64 (250 m .. 16 km, reach 56
    cells: ~14 .. 900 km), riding with the clouds and toroidal with the rings' wrap stamps; each ray holds the
    transmittance BEYOND its point at 48 HEIGHTS (0 .. the shell top + 1 km) on its SUNWARD branch (s = sC + sqrt((R+h)^2 -
    cL^2), cancellation-free), so a level covers every point within its reach across the Sun at any distance along it (no
    along-Sun window, knot shift or one-knot bias); a sample on the far side of its ray's lowest point reads the lowest knot.
    Windows centred on the eye, or from above mid-shell at mid-shell under it (the cascade's rule: from orbit the clouds
    below sat hundreds of km off across a low Sun). Bake: from the top of the shell DOWN each ray, steps ~2 cells growing
    1.2% with distance (<= 4 an interval), the field at a quarter cell (>= 150 m), 2 sub-rays (4 on a leading edge),
    running mean of 4; thin layers as the light march counts them (1 - 0.8 thin - mid2.z soft), rain at its full extinction
    (since wave 20261122 c20; it was 15%, inherited from review 8's ground shadow, whose coarse reads made the curtains their
    0.45 mean under the map's whole rain area. Physically rain is ~0.36 /km at 1 mm/h, 1.6 at 10, 4.3 at 50 (Marshall-Palmer
    drops, Q_ext 2; visibility 11 / 2.5 / 0.9 km), so tens of km of curtains in front of a low Sun are dark. Measured from a
    storm base at sunrise, issue_20261122_214014: along the Sun the rain read at 4 km carries LESS optical depth than the fine
    read (10.3 vs 13.0 at the view's centre, 10.6 vs 13.5 overhead, 6.9 vs 11.0 at 30 deg toward the Sun), no coarse overcount; from 180 km at +4.4 deg the
    change is 1.1 levels mean). The march's `-DCV2_SUN_REF` reference counts rain the same way; `-DCV2_SUN_PROBE=1|2|3`
    (a measurement build of the march, read with `debugview 48`) writes the Sun path's cloud / rain optical depth, the rain
    path, the volume's tau and the coarse-read rain at the surface each pixel sees. Level 0: 512 rays a frame (32-frame
    round), levels 1-3: 256 (64); levels 0-1 four times more while catching up (`stvV.z`: > 0.5 level-0 cells a frame,
    the 128 frames after, a fill's first 64). The lookup takes the finest level reaching the point, blended over 48-56
    cells; the key light reads it where the light march ends, half a knot up. **Measured against a brute-force reference**
    (the march compiled with `-DCV2_SUN_REF`: the field to the shell top in 100 m + 1% steps; `harness_runs/s3/ref1-3`,
    `orb2`, `orbtw`), mean |diff| old -> volume: cumulus under a storm 32.4 -> 2.4 (the old lattices missed the storm's
    shadow: the foreground lit), orbit 388 km 21.8 -> 15.9, anvil from above 4.3 -> 3.4, 58 km and twilight equal (both
    soft at ~100 km: an eye-centred lattice of 128 rays cannot resolve a far shadow's edge). Cost (bakes +0.3..1.0 ms,
    composite -0.3..-3 ms, march sometimes cheaper): defaults totals within +-1 ms. Motion: tstab cumulus 2.95 -> 2.21
    (walk 4.60 -> 1.90, walkpan 6.63 -> 1.95; boost 2.28 -> 3.22). Hop settle (45 km, `harness_runs/s3/hop*`): pixels past 16
    levels at frame 10 / 40: old 1.0 / 0.5%, volume 1.4-1.75 / 0.7-0.8%, equal by 160. 128 registers, no validation errors.
    The old structures remain behind the toggle; deleting them is the plan's next step.
    **Running mean floor (2026-10-22):** a ray's value is a running mean of its jittered bakes, 1, 1/2, 1/3, then a
    floor the CPU sets from how far sim time moves the clouds over one level-0 round (`stvV.z`'s fraction: 1/32 still or
    at 1x, 1/4 under warp; the integer part is the catch-up flag), stored with stochastic rounding (10-bit T). At a fixed
    1/4 the stored shadow kept the bakes' noise for ever: with time PAUSED the ground under an overcast wandered +-2-3
    levels over tens of frames and cumulus shadows shimmered (user: "shadows fade in, then go away"). Ground std under an
    overcast 1.17 -> 0.40; cloud_suite motion: overcast ground 1.29 -> 0.70, under a cumulus base 1.36 -> 0.77; cost 0.
    **The mean starts over when the clouds change in place (2026-12-30, d04; issue_20261229_194728):** the clock stands and the weather
    cube is baked again, or a storm's finer volume arrives. `cv2CloudsChanged` (which also bumps the clipmap's epoch, whose cells never
    expire while paused) sets `cv2StvMeanAge` = 0 and the floor goes 1, 1/2, 1/3 ... per 64 frames. At 1/32 a round the volume kept the
    light of the clouds that were gone for ~1000 frames: the first view after the start had a gold sea under a storm (red 159), the same
    view after a trip a dark one (54).
    **Not a light volume for the march (measured 2026-11-04, worktree sun-volume, `harness_runs/sv`, not kept):** a lit
    sample inside level 0's window kept light steps 0-1 on the field and took steps 2-5 and the far sample as this volume's
    optical depth between the end of step 1 (840 m sunward) and the key light's read (ln T(b) - ln T(a), one call site, 128
    registers). Interleaved in one app (1600x900, the user's settings, other agents' apps on the GPU, min of 3 reps), cloud
    march: cumulus 3 km 17.5 -> 16.4 ms, storm 020257 shot 1 29.3 -> 27.9, anvil 111947 62.1 -> 60.0: steps 2-5 are mostly S2
    clipmap reads already (`cdc_light`), so only the far sample's field read goes. The image does not hold: anvil +6.2
    levels mean, 26% of pixels past 8 levels (A-vs-A floor 0.8 / 0.9%); cumulus 1.5 / 2.6% (0.9 / 0.1%); storm 1.2 / 1.8%
    (0.9 / 0.0%). The three views have the Sun within 2 deg of the horizon, the volume's worst case: its knots are by HEIGHT
    (shell top / 47, ~340 m), so one knot spans 340 m / sin(Sun elevation) ALONG a ray (~10 km at 2 deg) and T is
    interpolated linearly across it: a tower's optical depth between 0.8 and 5 km sunward is spread over the interval
    and the anvil's towers come out lit through. Three field steps instead of two, or reading the near end without the
    half-knot lift, changed nothing. A volume that replaces light steps needs knots ALONG the ray (by distance), which
    this one had not then (it has at a low Sun since 2026-12-30, below; the light march was not tried on them).
    **In motion (2026-11-04):** walking at the anvil (issue 20261104_111947, 9.2 km/s at 60 and at 10 fps, time paused,
    moving frames against settled captures at the same poses) the moving image's error is the same with the volume off
    (`sun_volume 0`: mean |diff| 3.00 / 2.96 levels at 60 fps, 2.74 / 2.73 at 10 fps), a march lit by the volume alone
    shows no motion-only bands, and a lookup that returns level 0's VALID share stays at 1 strafing ACROSS the Sun at
    3.7 level-0 cells a frame (10 fps; `harness_runs/sv` stvvalid): the lead lines plus the catch-up round keep every slot
    in view baked. The "dark diagonal bands" seen walking over the anvil's tops before the storm rework (build ea61f3f,
    the same walk) are not this volume's either: with it off they stay (3.52 / 3.58 levels at 16-px scale, mean 4.23 /
    4.34); they are the light march's grain without history (a diagonal hatch on the sunlit tops, gone in a march lit
    without its light march) and the clipmap's motion guard (`cdc_motion_guard 0`: mean 4.30 -> 3.02, 16-px 3.59 ->
    2.35; S2 off on top of it 3.13). The moving image's remaining error at the anvil is the march's and the resolve's
    (grain on the translucent haze, the edges), see "Quality in motion" above.
    **At a low Sun the knots lie ALONG the ray (2026-12-30, d04; issue_20261229_194728, issue_20261229_195144, before them
    issue_20261121_162947 and issue_20261228_181758; "Low Sun cloud shadows" `clouds_v2.low_sun_shadow`, slot 638, 0 = by height always).**
    By height the knots are ~390 m apart, which is 390 m / sin(Sun elevation) along the ray (22 km at 1 degree), and the read half a knot
    up skips half of that: the clouds on that stretch cast no shadow, so undersides and flanks were red and the sea gold in a storm's
    shadow. Now (`cv2StvAlong`, UBO `stvS` / `stvB`) levels 0 / 1 / 2 keep their 48 knots 4 cells apart along the ray (1 / 4 / 16 km),
    toroidal in the knot number (its wrap is in the stamp), and are read half a knot TOWARD the Sun. Across the ray the second axis is
    then nearly the vertical, with cells of 125 / 250 / 500 m and level 0's window round the eye or the low clouds. Past the last knot
    the bake goes on to the shell's top in 128 / 64 / 32 reads for level 0 / 1 / 2, each 2-3 % of the way on, leaving out the stretch
    under the sea. One sub-ray a bake, two while a level catches up (`nSr`; by height it is two always).
    - A level changes over where both storages have their knots equally far apart along the ray: sin = (shell top / 47) / (4 cells), 22.7 /
      5.5 / 1.4 degrees, half a degree of hysteresis. It starts anew there and the next level out stands in. Changing over at higher or lower
      angles showed (a block of 32 px off by 14-16 levels); a fade between the two did not hide it.
    - The bake holds CLOUDS only, no Earth: every reader has its own limb (`sunVis`, `sunDiscVis`), and a sea point's straight line to
      a refracted Sun runs 300 m under the sea. A rule "below -300 m = dark" darkened the sea twice.
    - Too few reads past the last knot make the shadow too LIGHT, not noisy: 5-6 km apart they find the gaps between a deck's clouds.
      With the Sun 0.57 degrees down the line from the sea runs 60 km under it and as far up again: 79 of level 0's 128 reads fell there.
    - The jitter across the ray is half a cell in the second axis; a line that scattered the whole ray over the cell's height put false
      shadow on high clouds and took the gold off sunset cumulus.
    - The ice cloud reads the volume at its own place (`stvB.w` bit 2, `low_sun_ice` 1). Its own estimate (`cv2HighSelfSun`, below) then
      only takes the share of the light that came from levels with knots by height or from none (`gCv2StvByH`): both on the same light count
      one shadow twice, and past the reach or during a fill it stands in.
    - **`low_sun_ice` is 0 by default (2026-12-30)**, the ice keeps its own estimate. With 1 the big cirrus of 194728/1 all but vanishes, and the CV2_SUN_REF march agrees only
      because it shares the assumption: e^-tau over the whole path, all light that meets a crystal lost. With the Sun 0.57 degrees down a ray stays about 166 km inside a 1-km ice
      layer (vertical depth 0.1 -> 17 along it), but ice scatters mostly forward (g ~0.8: about 3.3). Bright cirrus just after sunset is not shown to be wrong; the user chooses.
    - **After a hop** the whole volume starts anew (as at a start or a jump of the clock: `lightValid`). Level 2 is then baked whole over the
      first two frames (`cv2StvHop`, `stvV.z` integer part 3, 2: 32 more logical workgroups past the lightning zones'; not in the browser),
      with half the reads between knots, and counts at once instead of fading in over 32 frames. It stands in for the finer levels.
      Without that a sunset's cirrus was orange for more than a second. After a 100-km hop the worst 32-px block is off by 36 / 31 / 11 / 9 / 8
      levels every 12 frames (knots by height 15 / 9 / 5 / 4 / 4).
    - The sunlit AIR is not changed (`low_sun_haze` 0, a test switch): with the whole shadow the sky of 194728 falls by 35-44 levels, and there
      is no reference that says whether that is right.
    - **Measured** against the march with `-DCV2_SUN_REF`, compiled WITHOUT `cv2HighSelfSun` (it marches the ice itself; with it the reference counts the
      ice twice): false red (red less blue above the reference, in cloud) removed 97 % / 94 % / 68 % in 194728 shot 1 and 195144 shots 1 and 2, 70 % at a
      golden cumulus (181758's place facing the Sun); gold kept 93-98 %. Clear-sky cirrus of 194728/1 0.6 levels off (31.9 before).
      The sea's share of the Sun against an exact march from the sea: 195144/1 0.002 (0.001; 0.34-0.38 before); 194728/1 0.65
      (0.42; 0.82 before): OPEN there.
      GPU time, 2560x1369, 194728/1, 6 interleaved rounds: +0.37 ms (standard error 0.09), of which leaving out the stretch under the sea
      ~0.1 (not significant); noon +0.16 ms in the cloud passes.
    - Open: the water's reflection (`cloud_refl.comp`, `cloud_v2_searefl.comp`, `cv2_far_lit.glsl`) and the ice over a cloud's edge
      (`cloud_v2_march.comp`, "THE HIGH ICE OVER THE CLOUD") still take the ice's shadow from both. Sun-facing flanks of 195144/2 keep a third
      of their false red.
    - When comparing pictures: after `shaders reload` the SEA needs several seconds to settle (191 -> 151 -> 146 levels of red at one place over ~10 s, time
      paused). A sea picture taken sooner is too bright; the clouds settle in about 2 s.
    **The same view gives the same shadow (2026-12-29, c14, issue_20261228_181758).** The rays' lattice coordinate is integrated from the
    eye's motion, and it used to start at the last value: the rays stood at another fraction of a cell in every run and after every trip.
    Under a grazing Sun the orange patches came and went with it: shot 1 from 6 anchors differed in 1.0-6.1 % of the pixels (red less blue by
    > 12 levels), two captures at one anchor in 0.03 %. A level that starts over now stands on an absolute lattice (the Earth's
    centre at a node, `SatelliteSimCloudsV2.cpp`, diagnostic key `clouds_v2.grid_snap`): 0.0-0.6 %. And a slot's mean is a true mean
    until its floor, 1, 1/2, 1/3 ... 1/32 (5 bits of count where the unused third stamp field was): it went from 1/3 to 1/32 at once and
    held on to its first three jittered bakes for hundreds of frames, so refills differed.
  - **The volume at night holds the night key (2026-11-23, nightvol; `clouds_v2.night_volume`, default 1).** With the Sun
    below -5.7 deg at the eye the volume was off. It is now baked along the NIGHT key: the brighter of the Moon and the
    2037 supernova, each by its light x its horizon gate as `nightKeyLightENU` picks its own direction (the same rule since 2026-12-11), never a merged direction
    (a volume baked between them shadows along neither; the light march keeps the merged light). Below 1% of the full
    Moon there is none. `cv2.stvKey` (appended to the cv2 UBO): xyz the volume's direction (Earth-fixed, the Sun by day),
    w 1 = on for the night key. `stvH.z` stays the SUN's flag, so every Sun consumer (god rays, froxels, fog and dust, the
    sea reflection, plumes, the terrain map) reads nothing at night, as before. The CPU (`fillCloudsV2Params`) picks the
    key, builds the lattice axes from it and restarts the levels when the light changes (`cv2StvKeyUsed`; harness
    `state` -> `clouds_v2.sun_volume.key`: 0 Sun, 1 Moon, 2 supernova). The bake (`cloud_v2_lightning.comp`) and the
    lookup axes (`cv2SunProf[2..7]`) take `stvKey.xyz`. In the march the volume block runs after the key is chosen, for
    whichever key the volume holds (`keyVol`), and moonlit samples take the faint and rain-light paths when it does.
    Ground: `cloud_march.comp` writes the volume's shadow to the ground channel where the Sun is below that ground's
    horizon, and `sat_sky.frag` takes it on `moonContribTerrain` (not SKY_ENV / SKY_LITE).
    Deep light (`cv2.hurrperf.x`) runs for ANY key: gated on the night volume, `(!moonIsKey || keyVol)` in deepL and in
    the lOdL update, the march went from 128 to 255 registers; ungated it is 128 (binary 720,896 B vs 720,768 at
    a4bfb2c6). At the terminator a moonlit deep sample can borrow a sunlit sample's depth (T < 0.1, under 10% of the pixel).
    Measured (RTX 3070 Ti, 1600x900, user settings, one live app, 3 interleaved reps, GPU ms; harness_runs/nightvol/gen2.py):
    issue_20261123_194608 "Moon shadows?" (1.3 km, moonlit cumulus over land) a4bfb2c6 march 22.42 +-0.68, new with the
    volume 20.33 +-0.43 / 20.14 +-0.47 (A-vs-A), without 22.05; issue_20261122_213341 (3780 km, moonlit night side)
    37.94 +-0.20 -> 35.70 +-0.17 / 35.93, without 37.59; daytime at the first view's place 19.44 -> 19.13 (2 reps), image
    mean |diff| 3.5 levels against 5.1 between two captures of the old march. The night view changes on 36% of pixels:
    the overcast's shadow on the ground, bases shaded by cloud beyond the light march's ~2 km. Not checked: the dusk
    handover in motion (the Sun's volume stops at -5.7 deg as before; the night one fills over 16-32 frames).
  - **Cloud regression suite** (`tools/harness/cloud_suite.py`, docs/HARNESS.md): 11 daytime scenes at ordinary angles
    (cumulus from the ground / 3 km / cloud height, broken and overcast decks, sea, tropical towers, cumulus shadows on
    land at a 34 deg Sun from 3 km / 800 m / the ground, an overcast at 33 deg), each settled, time paused for 1200
    frames, time running at 1x, and five player-speed motion paths. Use it beside the sunset anvil views.
    **For anything that moves or changes altitude, run the MATRIX suite first** (`tools/harness/matrix_suite.py`,
    2026-10-22, docs/HARNESS.md "Matrix suite"): altitude rows 0 m .. 5000 km over one place x motion columns (still noise,
    walk, strafe, boost, look, rise, descend at the player's speeds for that height) + context rows (storm, sea, night,
    Reflect beams, aurora ground / orbit, ISS and Starmind in follow mode, a launch plume, the 2037 eclipse), one launch
    (~13 min `--quick`, ~22 full); `--fragment` pastes into a larger batch (captures `mx_*`), `compare` flags regressions.
  - **Anvil undersides are lit from below** (2026-10-24, issue 20261023_230636 "Anvil darkness", 6.6 km under a Cb at
    0.3 S 98.9 E): seen from below an anvil was near black navy (0.02 linear against 0.10 for the shadowed tower walls
    beside it, 0.74 for its sunlit top). Two causes, found with a march variant writing one pixel's terms to the eval
    counters (harness_runs/sl in the storm-look worktree): (1) the ground BOUNCE used `keyCol`, which carries the clouds'
    shadow AT THE SAMPLE (the Sun transmittance volume): every sample of an anvil's underside is in the anvil's own
    shadow, so its light from below was exactly 0. A HIGH sheet's underside sees the ground and the cloud tops far out
    round it, mostly outside its shadow (which falls h / tan(Sun elevation) away): from 4 to 9 km up the bounce takes
    `kBounceOpen` (0.6) of the UNSHADOWED Sun over an albedo rising from 0.15 to `kBounceAlbHigh` (0.3, cloud tops);
    low decks unchanged (their ground is the one they shade). (2) an anvil-reaching tower's flared head took the tower's
    whole zeta as `hf` (0.75-0.9 at its overhang), so `(1 - hf)` / `(1 - hf)^2` gave its underside no light from below:
    black blotches between the shield's lit underside. cv2ColumnSigma's `hf` is now (zeta - 0.7) / 0.3 in the head
    (`bestFull`), its density still by zeta. Underside 0.02 -> 0.14 linear (tower walls 0.10), grey with darker (not black) mammatus-like blotches;
    storm views elsewhere within ~1 level; cost within noise; 128 registers.
    With storms through the cumulus field (`cv2StormGeom`, the default) the restart is weighted by `oK`, how far the
    head has FLARED past its trunk at the sample's height (`smoothstep(0.02 Rc, 0.1 Rc, dF)`, dF the trumpet's added
    radius), carried in `bestFull`, which only `hfT` reads. The trumpet starts at `topC - hH` (zeta ~0.73-0.77 for a
    12-14 km tower at the default "Anvil hang"), below which the head is still the trunk: without the weight the restart
    put hf 0 on the trunk at zeta ~0.63-0.72, and the march's city light from below (depth to the base
    `hf (top - h) / (1 - hf)`) lit a flat sodium band right round every anvil-reaching tower at night
    (issue_20261211_174239; band / tower 40 rows below, 8-bit luminance at the reporter's three views: 14.4 -> 1.31,
    5.8 -> 1.03, 12.0 -> 1.19; the overhang's city-lit underside 16.6 -> 16.2; a city-lit low deck unchanged). The same
    trunk strip took a little more ground bounce by day and the head's smoother, thinner material (`sigK`, `billow` in
    cv2FieldLow read `sg.hf`): a daytime storm from 9.7 km changes by up to 35 levels there, 0.13 / 255 over the frame,
    the same as with no restart at all. The legacy `cv2ColumnSigma` path (storm_unified 0) keeps the unweighted restart.
  - **Anvil puffiness** ("Anvil puffiness" `anvil_puffiness` 1, "Anvil top lift (m)" `anvil_lift_m` 800, slots 310-311, UBO
    `anvil3`; `cv2ColumnSigma`): the anvils are the anvil-reaching towers' flared heads, and their lobes and erosion were faded
    out over the head's last 1.5 km for the map-fed shield's thin lid (off by default): smooth plates with knife edges, "an
    entirely different material", and the light march's grain on the smooth tops. Now, without a shield: the head keeps its
    lobes (x (1 + 1.5 puff) "Cb head lobes"), its top is LIFTED by them (`bestLiftG`, the margin's rate of change with a
    vertical lift of the rounded top, carried out of the tower loop as one float; upward only, `max(lobes + 0.4 lobF + 0.12,
    0)`: troughs dug into the top read as holes) and its edge ramps in over up to 800 m (was 300). The erosion stays faded
    on the head's top (`headTopE`: its cracks read as rock). 128 registers, cost within noise (`harness_runs/anv2`: ab1-ab3,
    views at 25 N 134 W at sunset placed from snaps2 index 18). Still-view noise on the lit anvil from above 1.07 -> 1.29
    levels (std): it moves from grain over the smooth top to the billows' lit edges (`anv2/noisemap.png`).
  - The agent's own build tree for this work is `build-clouds` (gitignored), launched through `harness_runs/s0/runx.sh`
    (waits until no app instance runs: another session shares the machine).
- **Issue round (2026-10-13b, issues 20261013_184710 / _181252, `harness_runs/fb14`):**
  - **Edge trails in motion** (cloud_v2_resolve.comp, `dWide` / `eyePx`): a clear pixel with no cloud in its 3x3 new
    samples but cloud in the 7x7 takes that cloud's distance for its eye-parallax floor. It was floored at 50 km
    ("still" at any flying speed), so 2-6 texels behind a cloud's trailing edge the still view's 7x7 box (which holds
    the cloud) passed last frame's cloud at the still weight: granulated copies of every edge, in sparse-grid blocks
    (2.5 km/s at 2.5 km over cumulus; render scale 0.65 makes a block 6 screen px). Not from the batched march (the
    pre-batching shader shows it). Replay: `report load` + `path play fps=60 record=`.
  - **"Light march footprint" defaults to 0** (was 0.08): at 640 m the light march no longer saw a cumulus's own
    body — a backlit cloud was flat and glowing above a straight far-shadow line. The footprint read does not
    conserve optical depth for cumulus since the shape pass; do not raise it without fixing that.
  - **"Silver lining" is forward-scattered TRANSMISSION**: 0.12 HG(0.92) + 0.5 HG(0.8), x exp(-0.3 od), beside the
    single scattering's exp(-od). The narrow lobe alone at full extinction moved a backlit rim ~6 levels from 0 to 3.
    128 registers, cost within noise; five other views change < 1 level mean at 0.5.
  - **"Fast-flight cloud LOD" defaults to off** (the user: it looks terrible). Adaptive rate's default is unchanged.
  - **Thin layers cast no shadow in the NEAR lattices** (issue 20261013_192258; the shaft rings and the fine grid count
    `1 - thin - soft`, i.e. neither the high layer nor the mid layer's sheets). The rings carried the mid layer's
    shadow and the cascade does not deliver it (Sun 4 deg), so every cloud within a ring's reach of the eye was grey
    under altocumulus / altostratus and white beyond: a shadow that followed the observer. The cascade and the light
    march still count the mid layer at "Mid layer shadow". LOST: low cloud under an altostratus overcast is no longer
    shaded at all at a low Sun. The general answer (not built): a 2D map of the mid + high layers' vertical optical
    depth around the eye, baked in the lightning pass, read at the point where a sample's Sun ray crosses each layer.
  - **"Cloud tops too dark" (issue 20261013_193122) is the multiple-scattering setting at a 4-10 deg Sun**: no layer,
    lattice, tower or light-march toggle moved it; `ms_octaves` 4 / `ms_strength` 0.42 (the user ran 2.6 / 0.30)
    whitens the tops and keeps the relief; 6 / 0.5 is flat white. Defaults unchanged.
  - **Round 3 (2026-10-13c, five agents sharing one live app; briefs and diffs in `harness_runs/fb15/<agent>/`; harness
    `shaders reload` gained `resolve=` / `lightning=` / `composite=` so each batch names its own SPVs):**
    - **Sunlit tops grey (193122) was the DECK term** (`odDeck`, cloud_v2_march.comp): sigma x the path to the layer's
      nominal top, which sits hundreds of metres above a lumpy top's real surface — x 1/sin(4 deg) = km of cloud (od ~15
      where the light march found ~1). It now counts only the path beyond 2 x the light march's length. Not the
      multi-scatter settings (those only hid it).
    - **The time-warp fringe (193400 shot 2) is the SKY TAA**, not the cloud resolve: with the eye still it holds the
      still weight while clouds move on their own (drift + wind), and its 3x3 clip cannot reject over the sea (glitter
      widens the box). recordSkyTaa raises the still weight toward the moving one by the clouds' own screen motion at
      max(1.5 km, eye AGL): ~2.7 px a frame at 10x, unchanged at 1x and paused.
    - **Horizon smears climbing (202117)**: a far cloud's own parallax (~0.1 px a frame at 700 m/s) called it still: wide
      7x7 box at the still weight, and near clouds' edges left their history on far pixels. The still box, slack and
      variance-clip ramp follow `mNb` = the NEAREST cloud's parallax in the 3x3 / 7x7 x (1 / still weight); the weight
      itself keeps the pixel's own motionPx. Horizon band vs settled 3.99 -> 2.85 levels, near band unchanged.
    - **The cirrus wedge (192258 shot 3)** was the mid layer's shadow in the fine grid, a 400-km tube along the Sun when
      the cascade is off; fixed by d0ebf6e (the user's exe predated it).
    - **Sunset grain in motion (201800) is NOT fixed.** It is the far light steps (k >= 3 of 7: 0.5-3 km each, one point
      sample: lit or black by chance). Reading them at a 2 km footprint cut the moving grain 8.1 -> 2.2 levels but
      ERASED large clouds' far shadows (a Cb anvil's shadow over a cumulus field: mean +11 levels) — coarse field reads
      lose cumulus / tower optical depth, the same non-conservation as "Light march footprint". Reverted. Needs an
      unbiased estimator (several stratified point samples, or the shadow lattices' baked means for the far steps).
    - Plan for layer shadows: `.plans/LAYER_SHADOW_MAP_PLAN.md` (coarse reads: altocumulus ~2x too thick at 2-8 km,
      cirrus 0.33x; altostratus fine).
  - **Round 4 (2026-10-13d, three agents, `harness_runs/fb16/<agent>/`, verify batch `harness_runs/fb16/verify.satcmd`):**
    - **The horizon band ("since forever", issue 215856) was the sky pass's Earth-shadow test** (sat_sky.frag N_VIEW
      loop): each ~15-km step was lit or shadowed by its MIDPOINT, and near the horizon the first step holds almost all the
      haze (H_M 1.2 km, "Haze near clouds"' 2.5 km), so it flipped as a block at the elevation where its midpoint left the
      shadow (4.3 deg at a -0.84 deg Sun; the 2nd/3rd steps at ~1 / 0.4 deg): a hard brightness/colour step, and below it
      the grey sky-lit air laid over every cloud past ~15 km through `airFront` at the half-res cloud distances — the
      blurred, blocky "ghost" band. Now the ray's interval in the shadow cylinder is solved once per pixel and each step
      takes its sunlit SHARE (`tShA/tShB`, `litF`). Row luminance across the old edge 186.1 -> 177.7 before, smooth now;
      within 2.9 levels of 40 view samples. Same midpoint test still in the sea-reflection marches, `skyZenithSky` and
      the flat layers' twilight block (not changed). A resolve that outputs flags (fb15 fringe `v_DBG2.comp`) is how it
      was found: cloud shapes showed through a resolve that drew none (the air split's distances).
    - **Grain on moving clouds (214939) is the light march's shared jitter `jL`** (raw per-sample std 23.5 levels at the
      user's settings; view jitter, sub-texel, far sample, IGN vs blue noise: no change), let through by the resolve's
      motion clamp: all-or-nothing samples make the 3x3 box collapse and clip the history's mean to one value (blocky
      speckle). In motion the COLOUR boxes (mean colour, radiance) widen to the 5x5 new samples within +-25% of the
      pixel's distance, fading out over 1-3 px of the neighbourhood's parallax (no `lagK`); opacity keeps the 3x3 clip.
      Walk grain 3.66 -> 2.16, 1 s after stopping > 16 levels 13.1% -> 0.4%, still view unchanged. Not changed: the
      shared `jL` itself (per-step `fract(jL + 0.618 k)`: std 23.8 -> 17.2 but the settled image ~18 levels darker,
      i.e. less Jensen bias — the user's call); the orbit flicker (small puffs, shot 4).
    - **`jL`'s tile is read at a hashed offset per 64 x 64 pixel block (2026-11-06, issue_20261105_181702 "Darker shades
      always noisy": rings and cells repeating at a fixed pixel period over shaded cloud).** A shaded sample's light hangs
      on whether its light steps land in a lobe, so its value is nearly a threshold of `jL`, and the 64 x 64 blue-noise
      tile, read identically in every block, printed its rank pattern every 64 px. Measured on the high-passed shaded
      crop (1920x1009, the report's trail at 2.8 km/s): autocorrelation at 64 px 0.71 moving / 0.53 still; `jL` held at
      0.5 -> 0.00 (the source); the view jitter `bn` held -> 0.60; the tile shifted per FRAME -> 0.70 (still periodic in
      each frame: in motion the current frame dominates); a fixed per-block offset (a multiply hash of `pix >> 6`) -> 0.01 / 0.01,
      grain std unchanged (4.1 / 1.5 levels), 128 registers. A per-frame per-block offset raised the still grain 1.5 ->
      2.1 (the golden-ratio sequence per pixel is lost). The grain itself in motion (the resolve passing one frame's
      samples near the eye) is unchanged.
    - **Far shadows broke when moving (220718): the shaft rings are toroidal**, so slots at the trailing edge became the
      leading edge holding the shadow from ~a window away until their bake (every 32 frames), then blended out at 1/4.
      Ring values now carry a STAMP (`cv2ShaftPack`: 10 bits of T + the slot's offset from the eye in bins); a lookup
      drops slots that changed hands (the next ring / the cascade stands in) and a bake takes them whole. Rings are
      cleared on a fill start (`kCv2SunShaftOffset`), fade in over 16 frames (was 33 + 8), the cascade from frame 4.
      Fill: > 16 levels 41.8% -> 0.7% by frame 20 (was 130 frames to the floor); a 6-km hop 15% -> 1%; +0.3 ms. Exact up
      to ~60 ring cells per 32 frames (~12 km/s at 40 fps at 159-m cells); a wrap count via modP 256/64 would make it
      exact to ~50 km/s. The cascade is gated off above 60 km eye altitude (could go to ~600 km with the range scaled).
  - **Round 5 (2026-10-14, `harness_runs/fb17/<agent>/`; two live apps in parallel — fine while not timing fps):**
    - **Orbit / high flicker (214939 shots 4-5) was the resolve's motion clamp under TIME, not the camera.** With time
      running the drift moves the eye ~0.7 m a frame relative to the clouds; the eye-parallax floor capped the distance
      at 50 km and Round 4's lagK (x 1 / still weight = 50) turned that into "moving": tight box + variance clip, and every
      sub-pixel puff / wispy edge (hit or missed by the jittered ray) flipped between sky and cloud each frame, its age
      reset by the rejection. Paused, the sky TAA's FROZEN mode hid it (sky TAA off: paused flickers too). Now the cap
      is max(50 km, 2 x eye height) and a view whose TRUE parallax (no lagK) is under 0.05-0.15 px takes its history
      unclamped (`uK`). Per-frame pixels past 8 levels: 158 km 0.10% -> 0.0002%, 20.8 km 1.14% -> 0.00002%; tstab at
      shot 1 (paused and live time) and 184710 within the base-vs-base floor. **Harness trap:** `path play` with time
      paused holds sim time (`simRate` = 0) — `time play` first or the path measures a frozen sky; `report load` pauses.
    - **Light march: EQUAL steps, each its own jitter** (`kLightRatio` 1, `fract(jitter + 0.618 k)`; merge threshold kept
      at the old first step). The 1.6 geometric series made the far steps single point samples for 1-3 km, and the
      history converges on the mean of exp(-od) (Jensen): under a low Sun, clouds in another's shadow were 30-60 levels
      too bright vs a 128-step reference; now +8-10 (raw std 26.5 -> 9). Look: shadowed sides darker (shot 1 -7.6, the
      201800 sunset -11.2 levels mean), high Sun / orbit unchanged; GPU within noise; 128 registers.
    - **Far shadows at any speed:** ring coordinates go to the GPU mod 1024 cells / 256 knots so a stamp records which
      of 8 wraps a slot holds (exact to ~8 windows between bakes); 2 bits per value count bakes (per-slot mean 1, 1/2,
      1/3, 1/4); moving, one workgroup per ring bakes the 2-4 columns at the leading edge (`sunCasc5.zw` = the eye's
      motion in ring 1 cells) while the other keeps a 64-frame round; the fine grid stamps knot 16; the cascade stays on
      while the march draws clouds (was cut at 60 km: a pop), rings and god rays still stop at 60 km. 4.5 km at 30 km/s,
      pixels past 16 levels after 10 / 40 frames: emulated HEAD 6.0 / 2.5% -> built 2.6 / 2.3% (the rest is the user's
      0.02 history weight: 3.4% at 160 frames with the previous resolve, 2.4% now).
    - **Earth-shadow midpoint tests** (Round 4's band) also fixed in `skyZenithSky`, the flat layers' twilight zenith,
      `skyAmbientTerrain` and the sea's sky-reflection march (`earthShadowSpan` / `earthShadowLit`); offline replicas
      52% -> 2.5% max step per 0.01 deg of Sun. Root of the class: `optDepth`'s 2 Sun-path samples (the user's light
      samples 2.4) under-count a grazing path; `sunTransmit` (Chapman) there would remove it (look change, not done).
    - **Follow-up (2026-10-14):** the unclamp is gated by `mid3.w` (CPU: 0 until the Sun shadow lattices have filled
      for 64-96 frames after a reset): unclamped at the still weight, shadows arriving after a load darkened the clouds
      over seconds. And **ring 2 was cleared EVERY FRAME with time running at a 6-18 deg Sun**: its refill test compared
      `dsS2 + cell2` exactly, and dsS2 (5000 m / sin el) follows the Sun. It now refills on a new cell or a > 10% change
      of its knot spacing (`cv2Shaft2KnotUsed`). Shot 5 (20.8 km) running: 0.88% -> 0.00002% of pixels past 8 levels a
      frame; load fill > 16 levels at frame 20 / 40: 1.0% / 0.04%. **2026-10-14 02:33 the PC rebooted with two live
      harness apps running in parallel** (freezes not fixed after all): one app at a time.
    - **Shadow settle after fast moves (2026-10-14, the user's shot 7: "move backwards: cloud shadows fade in"):** after a
      30 km/s hop from shot 7 the clouds' own history settles in ~10 frames and the shadows took ~160 (pixels past 16
      levels at 10 / 40 frames: 2.4 / 1.5% with far shadows, 0.1 / 0.01% without). Ring 0 is the culprit (at 2-km cells
      the same hop settles to 0.27 / 0.01%): a 45-km hop moves the user's 159-m ring ~280 cells, so the whole ring changed
      hands and refilled over 32-frame rounds and four more bakes of its running means. Now: workgroups 17-18 (dispatch
      19) bake ring 0 a second time while it catches up (`cu2.w`, CPU `cv2ShaftBoost`: moving > 0.5 cell a frame, the 128
      frames after, its first fill): 4 more leading-edge columns moving, a second round half a round out of phase still;
      and a LEADING-EDGE bake (a slot's first) takes 4 sub-rays instead of 2. Interleaved A/B over the hop: frame 10
      1.6% -> 0.4-1.2%, frame 40 0.45-1.05 -> 0.1-0.5%; +0.2-0.35 ms of cloud time while moving fast, none still. The
      CASCADE got the rings' wrap stamp too (its last knot, always 1, carries 3+3 bits of wrap and a bake count; the CPU
      passes its lattice coordinate mod 1024 / 256): a slot that changed hands is rebaked whole instead of blending the far
      side's shadow out at 1/8 a bake. Neutral in this test (the motion barely wraps the visible cascade). Benchmarks:
      `harness_runs/fb17/back.py` (backwards flight at 1 / 5 km/s vs settled poses: ~3% of pixels, mostly the clouds'
      history, not shadows) and the hop batches there; compare a hop against its OWN late frame (two fresh loads of one
      pose differ by ~1.8 levels: the settled shadows depend a little on the lattice's phase).
    - **Layer shadow map (2026-10-14, `include/cv2_layer_map.glsl`, `cloud_v2_layers.comp`; `.plans/LAYER_SHADOW_MAP_PLAN.md`):**
      the mid and high layers' shadow on everything under them, at any distance. A 2D map on a gnomonic plane tangent at an
      ANCHOR fixed in the drifted cloud frame (CPU `cv2LayAnchor`, re-anchored past 1500 km: a refill), two levels of 256 x 256
      toroidal cells (1 km; 6 km doubling to 48 km with the eye's height so it covers what can be seen from orbit), every value
      stamped (window wrap + epoch, a cleared buffer reads invalid). Device-local buffer, march set binding 22 (6 MB).
      - **Columns** (mode 0, 32 workgroups a frame, each cell every 16 frames): per cell a running mean of each layer's
        VERTICAL tau, tau^2 and tau-weighted height moments, from jittered points read at a 100-m footprint (coarse reads do
        not conserve the layers' optical depth, plan F2). `cv2MidColumn` / `cv2HighColumn` are HAND-KEPT COPIES of
        `cv2MidSigma` / `cv2HighSigma` (2D terms once per column, kLayK = 6 stratified heights; keep in step), with
        cv2Field's two suppressions (mid under Cb storms, cirrus under anvils). 4 points a bake on a cell's first bakes, then
        1; the mean converges (1 / bakes, 64 at most) and moves only as fast as sim time moves the layers (`layBake.y` = the sim
        time between bakes / 60 s: 0 paused). Re-jittered every bake with a 1/8 floor it never stopped moving, and the history
        took seconds to settle after a hop.
      - **Slant** (mode 1, a quarter of the cells a frame): per cell X on the layer's reference sphere (5 / 9.5 km), the Sun's
        transmittance through that layer along the whole Sun ray through X: 16 FIXED taps from where the ray rises out of the
        band's floor to its top, each tap the overlap of its height stretch with that column's band (its centroid +- the
        uniform-slab thickness), gamma model E[exp(-m tau)] from mean + variance, x the shadow share ("Mid layer shadow";
        cirrus 0.2, delta-scaled ice). First cut took the FAR root of the band floor (the ray's lowest point, 670 km back and
        underground at 6 deg): slant tau 0.16 where the columns said ~8.
      - **Lookup** (`cv2LayerShadowT`, one call site in the march's key light, 128 registers): where the sample's light march
        ends, the Sun ray's crossing of each reference sphere (the root on the Sun's side of the ray's lowest point), four slant
        cells bilinear (near level, the far one where it is not baked or reached), T^(share of the band above the point). The
        light march counts what it saw; the map the rest. At a 35 deg Sun it changes nothing (+0.09 levels).
      - With the map on, the cascade drops the mid layer too (all layer shadow from one place: the cascade's mid shadow on the
        AIR drew shot 3's fake sunbeam wedges; the air under a sheet is now unshadowed by it, god rays from the map are a
        follow-up), and the deck term leaves the mid layer's share to the map.
      - Validated against a brute-force march of the field along the Sun ray (`harness_runs/fb18/l_dbg4.comp`): T at 0 / -10 /
        -20 km from the eye under the shot-2 altostratus 0.85 / 0.27 / 0.006 vs 0.95 / 0.02 / 0 (the map softens the sheet's
        edge). Issue 192258: shot 2 deck -5 levels mean (the sheet ends ~35 km sunward, so the deck under the eye is lit from
        under its edge at 6 deg), sideways -8.5; no edge following the eye; none from 300 km. Hop 45 km at 30 km/s: >16 levels
        at 10 / 40 / 160 frames 0.60 / 0.02 / 0% (off 0.35 / 0.03 / 0%). Cost +0.2 ms GPU. Settings "Layer shadows (mid / high)"
        `clouds_v2.layer_shadows` 1, "Cirrus self-shadow" `cirrus_self_shadow` 0 (slots 296-297). Harness `state` ->
        `clouds_v2.layer_map` (the probe at 1.5 km under the eye: columns, slant T and tau where its Sun ray crosses).
    - **The cascade from orbit (2026-10-21, issue 20261021_002345 "Odd shadows from space": a sharp-edged trapezoid of black,
      ray-streaked cloud under the eye at 333 km).** Two bugs, both only above the shell:
      (1) **The lattices' axes (`cv2SunProf[2..7]`) were written only with the eye inside the shell** (lightning thread 1's
      Sun-profile branch). The cascade stays on from orbit, so every lookup used the axes of the LAST place the eye had been low
      (another ENU frame, another Sun): each cloud sample mapped to a wrong ray and knot and the window drew its rays' total
      optical depth. After a fresh load at altitude the axes were 0 and the cascade silently did nothing (which is why a
      `report load` could not reproduce it: visit a low point first, `harness_runs/` r13 in the fix's worktree). Now written
      every frame.
      (2) **The knots ride with the eye along the Sun, not with the clouds**: a and b are integrated (above), but a ray's knots
      stand at fixed distances from the window's centre under the eye, so a bake read a few frames later (or a running mean)
      was shifted along its rays by the eye's motion since — at the height-scaled speed from orbit (~330 km/s) by several knots:
      a dark rectangle under the eye while flying. The CPU integrates the eye's motion along the Sun (`cv2CascS`), keeps each
      ray half's knot origin at its last bake (`cv2CascBakeS`; half (frame >> 1) & 1 bakes on odd frames) and passes the shift
      since (`cv2.sunCasc8.xy`, UBO 1056 -> 1072 B past the types); `cv2SunCascT` reads each corner's row half at its own knot,
      and a bake taken while the eye moved replaces the slot's running mean (`sunCasc3.w` = 1). 128 registers; the ground storm
      view 38.4-38.8 ms old vs new interleaved, the shot's view 11.0 vs 11.7 ms cascade on / off. Harness `state` ->
      `clouds_v2.sun_cascade` / `sun_cascade_ubo`.
      The same shot's faint circle round the nadir was the terrain march's range ("Terrain fade end", 600 km there): only terrain
      hits took the ground bounce (`bounceK`), so snow inside the range was ~15% brighter than the same snow past it. Land past
      the range takes it too now (`cityLand && tdEnabled()`).

  - The user's settings.json was lost to release.bat's wipe on 2026-10-13; a copy from that morning is
    `harness_runs/perf13/user_settings.json`.
- **Multiple scattering = a delta-Eddington diffuse field (2026-10-26, branch cloud-ms; `cv2DiffuseField`,
  cloud_v2_march.comp; the user, after a cloud-plugin developer's notes: "edge darkening is not present in our march").**
  The octaves (`msOctaves`) knew only the optical depth toward the light, so every sunlit sample (a 50-m wisp or a 5-km
  tower) took the same multiple scattering: flat-shaded noise, no dark wisps, a front-lit cloud a flat disc to its rim.
  Now each lit sample's multiple scattering is the diffuse field of a conservative delta-Eddington slab along the light
  (f = g^2, t = (1 - f) tau, Eddington I0 + mu I1 with Marshak boundaries, closed form): tauT = the light march, tauB = a
  march AWAY from the light (`lightAmbOD` k = nL + 5..6, a quarter of `ms_back_m` then the rest; the clipmap's mean
  extinction where `cdc_light` bakes it, else the field; past a 150-m pixel the path to the column's base, no reads).
  Toward the eye: I0 + 0.3 g mu I1 + the forward peak's extra beam scattered once more, x e^(-0.05 t) (light escaping
  sideways), x the leak through the face the eye looks at, 1 - e^(-(1 - f) x), x = the view's optical depth INTO THE
  CLOUD THE RAY IS IN (`Tent`, reset at every empty step: from the eye, the next lobe's face read as interior = bright
  veins on cloud bases), AVERAGED over the sample's step (`bH`: a first sample is often several optical depths thick, and
  at its start x = 0 it got none). The three corrections and the 1.6 are fitted to a path-traced reference
  (`tools/cloud_ms_reference.py`: soft / hard / lumpy / cauliflower blobs lit from above, the front, behind, the side; one
  gain for all): correlation old 0.78-0.92, new 0.89-0.96; level vs reference old 0.32-12.8x (thin cloud 4-13x too
  bright), new 0.41-1.54x. The reference's multiple scattering is SMOOTH at lobe scale: the old crisp lobe shading was
  too strong; lobe relief comes from the single scattering (unchanged). Thin ice keeps the octaves; "Powder" applies to
  the old model only. Settings (Clouds tab, slots 342-345): `clouds_v2.ms_model` 1 (0 = the octaves, the A/B),
  `ms_diffusion_g` 0.85, `ms_diffuse_gain` 1 (~ the octaves' energy in a thick cloud; ~1.6 = path traced),
  `ms_back_m` 1200; UBO `cv2.ms` appended (+16 B). 128 registers. Cost (RTX 3070 Ti, 1920x1009, matrix `--quick`, user
  settings): cloud march +0.1..+0.8 ms, storms +0.1 (15 km) / +0.8 ms (ground), orbit -0.3; still noise and every motion
  column equal or better (3 km look 1.14 -> 0.79, noise p99 0.73 -> 0.46). The light-LOD gate now reads the transmittance
  within the current cloud (`bTr`), not from the eye. Tried and dropped: the slab alone at physical strength (3-7x the
  old energy, flat: a slab along the light assumes mu0 = 1 and holds the light in), the octaves x the slab's reflectance
  over the sample's neighbourhood (saturates in dense cumulus: no visible change).
  - **The far side has a floor: the column's path to the base under a high Sun** (2026-11-08, issue_20261108_172314
    "the clouds get dark, and then suddenly brighten near the ground", issue_20261108_171510; branch qa/20261108/bottoms).
    The two reads away from the light sit 0-300 m and 300-1200 m down the light's line, jittered +-450 m up and across
    (`kCv2BackJitZ` / `H`). Under a high Sun that line is near vertical, and a cumulus a few hundred metres deep has no
    cloud there: at the report's view (Australian interior, Sun ~75 deg, cells 235-280 m deep, probes = march variants
    writing one term into `debugview cloudrad`) the tops' tauB read 0.6-2.7 against ~10 down their column, so a top was
    lit as a wisp (diffuse field 0.4-0.6 x the key) while the wall below it, deeper toward the Sun, built up to 1.3: dim
    grey-blue tops over a bright skirt. `odBk = max(reads, odBkA x smoothstep(0.3, 0.7, mu))` (odBkA = the path to the
    column's base, capped at `ms_back_m`, which the far samples already used alone); faded out under a low Sun, where the
    line runs along the layer and the reads stay in it. Measured (user settings, auto exposure): the luminance rise from a
    side's darkest row down to its base, 3 columns, +25/+40/+98% -> 0/0/0% (the tops are now the brightest part); orbit
    (420 km) and a 12-deg Sun at the same places unchanged (diff = the A-vs-A floor); from 25 km over the same field the
    shallow cumulus are white instead of translucent grey-blue. Bases seen from below +6% (their lowest samples' tauB was
    also read short). No new setting.
  - **What lights a fair-weather base, measured (same reports).** Knockouts at the report's under-cloud view (fixed
    exposure): the key light alone draws the bases at ~95% of the full image, the sky ambient ~10-15% of the base's
    light, the ground bounce a few %. The bases there are cells 350-1100 m deep (od toward the Sun 6-34, extinction
    0.02-0.06 /m); the diffuse field at a base is 2-2.8 x the key against ~5 at a sunlit top: ~0.5, which is the slab's
    T / R for tau ~20, and the radiance toward an eye below is already under the Eddington value (I0 + 0.3 g mu I1, not
    I0 + I1). The "storm" in 172314 shot 3 is one of these (rain under ~1 km of cloud), not a deep tower. Bases get darker
    only with optically thicker cloud (the 2026-11-04 note above: the field is 3-6x thinner than real cumulus); density
    2x darkened them 10-30% (linear). The reporter's `ambient_gain` and `sky_light_gain` are 2 (default 1).
  - **Shallow cumulus are heaps, not pucks (issue_20261108_171510; `cv2LowA` "SHALLOW CUMULUS HEAPS", UBO `cv2.pucks`).**
    Weak cells sit at T's floor (235-280 m at the report's view) with a 2D strength e of only ~0.05-0.35, ramping from the
    edge to the core (a probe writing e into `debugview cloudrad`: not a plateau). Under the tall cells' profile (the
    requirement flat at reqMin up to the widest point zm = 0.55, then 1.3 vC^2) such a cell stood straight for its lower
    ~130 m and domed only its top ~50 m: a puck, km wide, its 2D outline extruded; the lobes could not break that wall (finest
    period 440 m, x0.4 on weak cells, damped at the base; the user's "Cumulus lobes (bottom)" is 0). Now a shallow cell
    (shK: 1 below ~350 m of depth, 0 above ~900 m; convective; not deep, a deck or a storm mass) takes its widest point at
    0.12 of the cell and a dome scaled to such strengths (0.5 at the top, not 1.3), so its outline slopes in from the base
    all the way up and its height follows e; and it is deeper by "Shallow cumulus depth" (`cumulus_heap_depth` 0.8: T x
    1.8). "Shallow cumulus heaps" (`cumulus_heaps` 1, slot 549; 0 = the old profile, identical maths) and the depth (slot
    550). The base never gets a rising requirement: that is the narrower stem that rounded undersides into the rejected
    "pie-crust" bottoms (issue_20261108_135011). Measured, user settings, 4 nadir spots at the report's region (probes
    writing the column's height above the base): width / depth median 3.8 -> 2.8 (depth 190 -> 260 m); cover from 25 km
    +6% at alpha > 0.1, +13% mean alpha, from orbit +2% / +5% (deeper heaps are more opaque at their rims; the base
    footprints do not move). The clouds of issue_20261108_172314 shot 1 are the same 200-300 m cells and change the same
    way; storms (135011 shot 1) do not. 255 registers before and after; cloud march at the report's shot 1 no slower
    (interleaved A/B, contended GPU). Dead ends (each alone): a stem on every cell (0.15 / 0.5 x uC^2: nothing, or
    pie-crust); the widest point at 0.2 with the old dome scale (thin lenses, most volume gone); the dome alone without
    the depth (flat lenses ~150 m deep, cover -8%); lobes undamped at the base (little change). Still smooth mounds up
    close at the user's lobe settings: the side texture is the lobes' and bubbles'.
- **The sky's light on the clouds = the hemispheres with multiple scattering (2026-10-26, branch cloud-ms;
  cloud_v2_sunlut.comp layers 2-4).** The march took the ZENITH's single-scattering radiance x "Sky ambient" (2 in the
  user's settings) x the twilight boost ("Twilight sky light") and the dusk fade: the zenith is the darkest part of the
  dome, by a different share at every Sun elevation. The Sun / sky table (now 5 layers) bakes in three passes (one
  dispatch each, the dispatch's z count = the pass): Hillaire's multiple-scattering function Psi = L2 / (1 - f) (EGSR
  2020; layer 4's 32 x 32 corner, mu_s (piecewise: 24 columns on -0.4 .. 0.2, `cv2PsiX`) x sqrt(height), stored as ln Psi;
  a workgroup a texel, 32 azimuths x 64 elevations x 40 steps with exact Earth-shadow shares since 2026-12-12, sky-bodies.md
  "Twilight"; the ground at "Ground albedo (sky light)"), then the
  upper hemisphere's mean radiance (8 equal-solid-angle rings x 12 azimuths, 20 quadratic steps each, single + Psi
  multiple scattering), then the lower one (the air below + the sky-lit ground: albedo x the upper hemisphere at the
  ground; the SUN-lit ground stays the march's ground bounce). Baked when a gain or the albedo changes. The march: each
  hemisphere x 0.5 (half the sphere a sample scatters from), the upper through `ambVis`, the lower x `ambLow / 0.35`; no
  twilight terms. Settings `clouds_v2.sky_light_model` 1 (0 = the zenith), `sky_light_gain` 1 (physical),
  `sky_ground_albedo` 0.25 (slots 346-348, UBO `cv2.amb`). At physical gain the daytime look matches the user's
  zenith x 2 within a few %; twilight clouds a little darker (the old boost over-lit them); anvil undersides lighter
  (the lower sky). 128 registers, +2 texture reads per lit sample.
- **The sky's light THROUGH a cloud (2026-12-29, issue_20261228_181758 "Light grey edges around clouds";
  cloud_v2_march.comp `cv2SkyThru` / `cv2SkyBehind`, setting `clouds_v2.sky_light_through` 1, slot 635, UBO
  `cv2.grain.w`; 0 = the look before).** The ambient above is a colour x a brightness: a hemisphere's mean, whatever way the
  eye looks, at full strength at a cloud's thinnest edge. It was 70-77 % of the light of a twilight cumulus' grey (shot 4)
  edges; taking the upper sky away removes them, no other light term does (each knocked out alone). Cloud scatters
  forward, so a thin edge shows the sky BEHIND it, spread a little. For a view ray of optical depth tau: e^-tau goes through
  (the composite), g(tau) - e^-tau arrives scattered forward (the sky about the ray, blurred: HG 0.85 for a thin edge, 0.4 for
  a thick one), 1 - g(tau) is the ambient as it was; g = e^-tau + (e^-0.04tau - e^-tau) / 0.96 x e^-(tau/18)^2. Fitted to
  path-traced clouds under this sky (tools/cloud_sky_reference.py: relative rms error 0.60 -> 0.28).
  The blurred sky is 24 layers of the Sun / sky table (cv2_sunlut.glsl `kCv2Sky*`: 12 raw, 8 narrow, 4 wide, by azimuth from
  the Sun and direction; baked with the hemispheres, only when a gain or the albedo changes).
  Rules, each from an artefact seen: g is taken over the WHOLE ray and each sample's ambient counts by the drop of g across it
  (a product per cloud made a layered deck at a low angle transparent, with hard edges); what is lit behind a thin
  cloud is boosted by g / e^-tau, let go past tau 3 (without it: dark outlines in front of a deck); past the 1% cut the
  depth still ahead is read on (next block); under a deck (the map's cover above the last sample's top, or below) the old
  ambient stands, the table being a clear sky, and so it does along a thick deck near the level (a pale glow stood over the
  horizon) and looking down by night (the lamps' way through is their own term's); all of it fades out where a pixel is
  120-350 m wide on the cloud, so orbit keeps its look; a hemisphere's share is capped at 1.1 / 1.5 of what arrives
  (`cv2SkyCap`), the user's sky gain x 2.66 being meant for a cloud's depth. Depth, gates and end values are settled BEFORE the
  samples (the shading pass has the whole ray): sums of its own to mix afterwards took the pass from 128 to 208 registers. The
  one-shader march (stage 0, debug) keeps the old ambient.
  By night the light from behind is the moonlit sky and the city's dome. The lamps under a cloud keep their own slab
  transport (the block on the city light from below); only a thin edge seen from below loses 0.85 e^-(tau/3) of it, which it
  cannot send back. A cloud base takes 35 % of its city light from the night map at ~4x its height (it was the 39-km mip
  alone: every base of a city alike).
  Measured (issue shots, RTX 3070 Ti, 1920x1009): rim-to-sky colour distance (u'v' x 1000) shot 1 23.8 -> 7.0; the
  cloud's core against its lit side +1 / -6 / +3 % (shots 1, 3, 4); setting 0 = the old shader's image (0.00-0.18 levels);
  GPU at shot 4 16.40 -> 16.38 ms (5 interleaved reps), an earlier build of the same pass +0.25. An edge lit by the Sun itself (shot 3:
  ~58 % direct light) is unchanged.
  Still a colour x a brightness: the moonlit night sky (`skyNgt`), the ground bounce, the beams' ambient, fog and dust, the far
  layer (cv2_far_lit.glsl), the sea's and the mirrors' clouds (cloud_v2_searefl.comp, cloud_refl.comp).
- **A trace of cloud and this term (2026-12-29, issue_20261228_181758):** it divides by the ray's opacity wAcc = 1 - T, which is
  EXACTLY 0 where every kept sample is under ~6e-8 of optical depth a step (the outline of the high ice's regime, where the veil goes
  to 0 with it). The ray was NaN, `cv2Sanitize` in the resolve reads NaN as clear sky, and the fog / dust / haze composited on the
  same ray went with it: thin blue lines in any hazy sky, also at noon. `thruK` is 0 at wAcc <= 1e-4. A new division by wAcc or
  T differences needs that limit. The other ones in the march have it (the unmarched fill, the air split, the fog's place, the
  profile). To look for more: a `shade` variant writing `any(isnan(outRgb))` as the colour with T = 0, shown by `debugview cloudrad`
  (stars, satellites and lamps draw over it). The thin dark outline round low clouds at dusk is NOT this.
- **Rain is left out of this term (2026-12-30, issues 20261229_200755 / 190258 / 191228; a regression of the day before).** Rain is
  extinction like cloud, so as thin cloud it passed on what is behind it scattered as well as straight: at rain depth 1 / 2 / 3 the clouds
  behind a shaft came through at 0.92 / 0.66 / 0.36 where e^-tau is 0.37 / 0.14 / 0.05 (distant clouds shone through rain, scraps of
  cloud stood out in it), and a shaft in front of dark ground took the clear sky's glow (a tan band cut at the terrain's outline). The walk
  sums the ray's rain depth (`odRn`, ray word 11: extinction x the field's rain share), the shading takes g over the CLOUD's own depth behind
  the rain's e^-odR: gE = e^-odR g(tau - odR), so a ray through rain alone adds nothing and a rain sample's ambient weight is its opacity.
  The hemisphere cap, the streets' share and the lamps' loss at a thin edge skip rain by its share too. With no rain on the ray every
  number is the old one. Measured (2560x1369): red spread of the far clouds behind rain, 200755, 72 / 67 / 73 -> 33 / 26 / 30 levels;
  largest red step at the terrain outline, 190258, 43 -> 9 (over 8 px); rain-free views at the noise of two equal runs; 128 registers.
  Rain depth along neighbouring rays above and below the horizon (200755): 1.3-2.0 against 1.2-1.3, no cut at the horizon.
- **How deep the cloud is behind the point where the march stops (2026-12-29, issue_20261228_181758 reopened, c14;
  cloud_v2_march.comp `kSkyDepthN` / `cv2CdcMeanPick`, setting `clouds_v2.sky_light_depth` 1, slot 637, UBO `cv2.optics.w`; 0 = the
  guess).** g(tau) above hangs on the ray's whole depth, and the march stops at 1 % transmittance (tau 4.6). One look 1.25 km ahead
  came to a third to a half of the depth traced on through the field, so a broad band inside every outline of an opaque cloud passed
  on 3-5 x the light it should: a pale grey rim, lighter than the body AND than the sky. The rest of the ray is now read in five
  steps of 250 m x 2^i (7.75 km, stopping at tau 30), each one cell of the clipmap's light mean picked by chance with its quadratic
  B-spline weight (so the history averages to the interpolation; the pick also dithers the level borders), and where the clipmap holds none
  (past ~25 km, or while it fills) one read of the coarse field. A change of the field's extinction reaches it by itself, storms too.
  Error of g against the traced depth (mean / rms): shot 4 +0.111 / 0.177 -> -0.004 / 0.066, shot 1 +0.190 / 0.250 -> -0.005 / 0.083,
  facing the sunset +0.155 / 0.245 -> -0.027 / 0.120. What stays along an edge against blue sky is a line one to a few pixels wide
  at tau 1-15: the sky behind, really passed on; it is gone by tau 25-35.
  **And on to 72 km (2026-12-31, issue_20261230_140141 shot 3, issue_20261229_194728; `kSkyFarN`, `kSkyFarM`).** A cloud before a storm 10-50 km behind it took the
  clear sky's glow through its body (the look ended at 7.75 km), while on its thin edge the march itself reached the dark storm: a dark outline round a pale
  cloud. Four more stretches (7 km x 1.6^i) read the coarse map's transmission over the ray's height, its depth over a stretch as over 6 km of height.
  `kSkyThruFr` 6. The dip along the edge (140141/3): 23.2 -> 4.1 levels. Single random reads of the field in place of the map missed half the storm;
  letting the look count for more (m3) drew thin bright lines round far decks.
  *The read's three random numbers must be independent.* Until the same evening they were one jitter plus constants. One of them also
  places the read along the ray, so it moved in step with the cell picks: where a step crosses about one 100 m cell the dither cancelled,
  every visit read the same cell, and the light passed on jumped at the cell walls (straight, soft-edged panels inside the body of shot 1,
  parallel walls in a picture of the depth; gone with field reads instead of clipmap reads, and with the setting at 0). Now each advances by
  its own R3 constant a visit, and the pick covers 27 cells (two uniform numbers an axis) instead of 8, which takes the crease of the
  trilinear weights at every wall. Coarser cells for the farther steps were as smooth but passed on more light at shot 4's rims.
  **The high ice is in what lies behind** (2026-12-29, `cv2SkyBehind`; same setting, no control of its own). The table of the sky by
  direction is a CLEAR sky; at a low Sun lit cirrus warms it a lot, so the thin edges stood in a sky too blue: a light-blue band
  round a grey body. The high layer's mean at that place and time (`cv2HighRegime`: its regime, tau ~0.05 x 1 / slant 0.75-1)
  covers its share and gives the drawn ice's light (Sun x phase + octaves, `cv2HighSelfSun`, `cv2StvT`; the upper sky). Measured by
  putting 12 views of the drawn sky together at Sun +0.3 deg (shot 1), weighted as the phase does, HG 0.85 / HG 0.4: R/B 0.75 / 0.99
  drawn, 0.52 / 0.79 table, 0.69 / 0.94 with the ice; radiance x1.21 / x1.23 drawn, x1.22 / x1.18 with it. (The table itself agrees with the
  drawn sky without cirrus: 0.52 / 0.51, 5 % in radiance.) Free (+-0.1 ms), 128 registers. Clear sky and noon unchanged. NOT in it: the
  low clouds beside this one (with them the same mean is R/B 1.06 and 20 % darker), and the ambient on the body still sees a clear sky.
  The direct Sun is not missing at such an edge: the clouds toward it take it (brute force: 1 % of the edge's light; without any shadow the
  edge would be 2.5 x as bright at R/B 4.1).
  **Not kept:** the low clouds beside the edge, from the map's cover at the same place (share 1 - (1 - cover)^(cot e), their light a part of
  the hemispheres' and the Sun's). One version tried: the edge became neutral (R/B 0.78 -> 0.90) but not darker (147 -> 148 levels) and noon
  edges rose 1-3 levels. Its light of a neighbour was twice what the clouds of that view have (0.040 against 0.018-0.020, a missing 1/2).
  **Not kept:** turning the direction the sky is read in toward the side the face is open to (the clipmap's gradient, four reads).
  Path-traced cumulus asks for it (rms 0.25 -> 0.16), the views did not show it, and it cost +0.15 ms.
  **The brown body** of the same report was the air's (ozone in the upper sky's light, setting `clouds.sunset_colour`), not this term's.
- **A storm's cloud carries no `f.deck` (2026-12-30, issue_20261230_135513: a straight edge down a storm's wall, dark on its sunlit side).** `cv2KeyOD`
  adds the path to the cloud's top along the light, x sigma x `f.deck`, for sheets wide enough that a grazing Sun crosses their whole width.
  A recorded storm's share of it was `cv2VolSkinAt`'s `over`, the height of its COLUMN's base: 0 in the trunk, 1 one step of the recording's map
  further, at every height. So the wall itself changed over at a straight line, and on one side of it a face in the Sun had tens of km
  of invented cloud before it. `cv2FieldLow` now takes the storm's share out of `f.deck` (the walk packs it, so light and shading agree); the
  underside's rolling reads the plate's share from `deckU`. The shield's shadow on itself is the light march's and the Sun volume's.
  Checked against the exact Sun march (`-DCV2_SUN_REF`): 135513 shots 1 and 2 agree by eye. How it was found: each factor of the key light painted alone,
  all smooth across the edge but the optical depth. Ordinary decks keep the rule (194728, 195144, 190258: slightly redder rims without it,
  nearer the exact march; a follow-up). By moonlight without the night volume a shield's underside has only its 2-km light march.
- **Low deck and rain under a storm (2026-12-30; the "Cloud ABOVE the sample" block of cloud_v2_march.comp).** Two rules of the deck-above term:
  - `CV2_DECK_SIDE` 0.85 (issue_20261230_135023): under cloud deeper than tau 10-40 the sky light has a floor, 0.85 of the open sky's, `CV2_DECK_GREY` 0.85 of
    the way to grey: the light of the storm's own base, which looks out to the side. Without it the deck lay navy under a pale base. Not for
    rain nor for the storm's cloud. More than 0.3 without the grey draws bright blue veins along thin edges; with it none.
    From one paused moment the storm's base is x times as bright as the deck, shots 1 / 2: 2.97 / 3.05 at 0.45, 1.73 / 2.35 at 0.75, 1.32 / 1.97 at 1.0.
  - Rain reads the cloud above it at its OWN height, not at `f.topH` (issue_20261229_191228): rain's topH is its column's, which steps where the
    recording's columns end, and the map's transmission with it: straight-edged pale wedges in the rain. cloud_refl.comp and
    cloud_v2_searefl.comp still read at `max(topH, h)`.
  - **A straight edge across a sheet at a grazing Sun (2026-12-31, issue_20261230_143204; `cv2StvLevelT`).** The Sun volume's levels disagree at a grazing Sun:
    their rows are 125 / 250 / 500 m apart, and a coarser level lets more Sun through the sheet. With the light under ~2-4.5 deg each level hands over to
    the next across most of its window (cells 20 to 56 of 64, knots 6 to 22), not over its last eighth (48 to 56, 18 to 22), where the difference was a
    straight dark edge. Not at a higher Sun: at 14 deg (140141 shot 3) a cloud in a storm's shadow turned white on one side.
    Single cells still show faintly at a Sun of 1.2 deg. Without effect: moving the coarser read by 0.1 / 0.25, a constant height offset per level.
- **The light on a storm's shaded flank (2026-12-29, c05 part B; cloud_v2_march.comp `cv2FaceOpen`, `faceOut`, `CV2_FACE_SKY`;
  setting `clouds_v2.storm_flank_folds` 0 / 1, default 0, slot 636).** The ambient lets the sky reach a sample down through the
  cloud over it alone (`ambVis`), up to 10 km of it in a storm, and the bounce dies with height squared: a trunk was as dark and
  blue as the sea or haze behind it. A wall sees half the sky sideways, and the ground. Path traced
  (tools/cloud_tower_reference.py: a 10 km cylinder, with and without an anvil), a shaded flank has ~40 % of its lit side's light,
  nearly all sky and ground: the Sun through the tower gives 1-10 %, so letting more of it through is wrong. The march's terms give
  0.17 of the traced light there (knockouts in the app: sky above 43 %, light from below 54 %, bounce 2 %, Sun ~0).
  So sky, lower hemisphere and Sun-lit ground also enter through the face the eye looks at: `CV2_FACE_SKY` x the diffuse
  transmission 1 / (1 + 0.11 tau) of the depth from the eye x the half sphere's share above / below the horizon, taken where it
  is more than the old term; nothing with the eye inside the cloud. The sky's part is cut where an anvil stands out over the
  face (its reach from the map's cloud above the face's height, `cv2VtUpH` 3 and 11 km toward the eye, once per ray); the
  ground's is not (path traced: an anvil overhead takes none of it). A lobe's underside (cloud 250 m up, `sigUp`) takes x 0.75 of
  the sky (a lumpy tower, traced: 0.8 - 0.9).
  WHERE: a storm object's cloud (its share of the low field, `gCv2StormShare`, 7 bits of the walk's sample), and any cloud deeper than
  3.5-7 km (`kFaceDeep`). By depth alone the trunk had hard dark patches: a recorded column's top is its own turret's.
  HOW STRONG: 0.75, a third of the traced smooth tower's level (2.2). Shaded trunk / lit side in linear cloud radiance, three storm
  views: 0.11-0.13 before, 0.17-0.20 now; 2.2 made the flank as bright as the lit folds, and from 1.1 up it reads as one flat
  sheet, because the light enters without regard to the lobes. `storm_flank_folds` 1 = 1.5 x (1 - 0.6 x the cloud 0.5 km out toward the
  eye and up, from the clipmap, one read per 150 m of the ray while it still shows; its mean 0.76 beyond the clipmap): 0.20-0.29,
  folds visible in the shade; nothing gained beyond the clipmap (a storm ~55 km away stays smooth).
  COST, 4 interleaved pairs, no compiler running: the default -0.02 ms in a view without a storm (issue_20261104_230832 shot 1), -0.13 ms at a
  storm's place with storm_model 0, both ~0 (pairs spread over 0.2 and 0.7 ms), so it has no skip for rays without storm cloud: one was tried, same
  image, no gain. Near a storm the light alone was +0.03 ms (5 pairs, at 2.2). With the folds +0.37 ms in the view WITHOUT a storm (3 pairs),
  where they change nothing: their clipmap read takes the shading pass from 128 to 237 registers (every variant with it, runs 3 and 4). Near a storm unresolved, -0.09 ms over 3 pairs (+0.53 with a read per
  sample). Hence the switch is bit 3 (8) of specialization constant 4 (`cloudSpecWanted`; the low 3 bits are the storm model): at 0
  the folds' code is not in the pipeline, and walk / light / shade are at 128 registers. OPEN: the folds within 128 (the read in the walk, kept with the sample). Ordinary cloud: 0.00-0.04 levels against the old shaders in the same settled view.
  RELIEF: std / mean inside the shade is lower than before (N40 0.108 -> 0.064, folds 0.090), as the mean rose; against the lit side the
  lumps keep about their size, with the folds they are larger. Traced for a lumpy tower: 0.075.
  OPEN: smaller cloud lacks the same light (a 4.5 km congestus has 0.28 of the traced, 1.6 km 0.45); `kFaceDeep` 1500-4000 gives the
  congestus 0.91 in the trace, but changed <= 1 % of the pixels in the app's views. The mirrors' and the sea's clouds keep the old terms.
- **The droplet phase (2026-11-04, branch qa/20261104/cloud-phase; `cv2Micro*` + `cv2DiffuseField`, cloud_v2_march.comp;
  `cv2.micro`; the user: "water droplets have a very peaky phase ... it changes with droplet size ... the phase isotropizes
  the deeper light travels ... clouds are really bright in their cores").** Water and ice cloud with a light march (not the
  thin high layer, not rain: those keep their own phases) take a per-sample microphysics instead of the tuned lobes:
  - **Size**: the effective radius grows with the height above the cloud's base (adiabatic liquid water ~2 g/m^3/km, half
    of it realised, ~200 droplets/cm^3): r_eff = 1.15 um x (dz + 40 m)^(1/3) x "Droplet size", clamped to the Mie table's
    4-30 um; dz from the sample's height fraction and its column's top (hf (top - h) / (1 - hf)). ~5 um at a cumulus base,
    ~12 um 1 km up, ~20 um 5 km up a tower. **Ice**: the air (sea level under the eye less 6.5 C/km; `cv2SeaTempC`) glaciates
    from -10 to -35 C, so Cb heads and anvils take an ice phase (a 0.45 peak at g 0.995 on HG(0.55): mean cosine 0.75, no
    bow or glory). One temperature for the view (the eye's sub-point): from orbit far clouds take the eye's climate.
  - **Single scattering** = the Mie table (`cloud_mie.rgba16f`) at the sample's radius, its full share (row by a quadratic
    fit in log r to the table's radii, `cv2MicroRowV`, to 0.2 of a row; the load logs a warning if a regenerated table no
    longer matches). The "Mie phase" share, "Mie optics", the tuned lobes and "Silver lining" stand aside in this model.
  - **Low orders** (`cv2MicroOrders`): light scattered k = 1..3 times on the way in (Poisson in the optical depth toward the
    light) then once toward the eye, at the droplet phase composed k + 1 times. Composition multiplies Legendre moments
    (HG(g) * HG(g) = HG(g^2) exactly), so the peak goes as share^n, HG(g^n) and the rest is an HG keeping the composed
    mean cosine gtot^n; the peak shape per size is Jendersie & d'Eon 2023's HG + Draine fit (d = 2 r_eff). This IS the
    silver lining and the backlit glow, and the order-by-order isotropization: a thin wisp is lit by orders 1-2 (peaky:
    dark from the side, bright toward the Sun), a thick core by the diffuse field.
  - **Diffuse field** (orders past 3) = `cv2DiffuseField` at the droplets' own mean cosine (0.86-0.88 water, 0.75 ice),
    without its Eddington-phase forward-beam term (the low orders carry it), x T / (T + 2) (T = od + odBk, the chord along
    the light: a small cloud loses diffuse light out of its sides) x "Droplet multi-scatter gain" 1.8 (x "Multi-scatter
    diffuse strength").
  - **Fit** (`tools/cloud_micro_reference.py`: the ms reference's blobs path-traced with the JdE phase at d = 20 um, its
    peak capped at g 0.97 to keep next-event estimation from spiking; levels = model / reference, 14 blobs x lights):
    the shipped HG model (+ silver) against droplet cloud: geo-mean 0.69, backlit 0.38-0.42, thick tops 0.66-0.72; this
    model: geo-mean 1.01, thick 0.99-1.08, backlit 0.68-0.78, thin soft blobs 0.9-2.4 (they were 0.9-2.0). Without the low
    orders backlit drops back to ~0.3-0.5; the T / (T + 2) term cut the level spread 1.46 -> 1.36.
    At the centre of a FRONT-lit blob (Sun behind the eye; ms + single scattering vs reference ms + exact single):
    thin (tau 2) old 0.61 / new 0.22 / ref 0.19; tau 5 0.84 / 0.53 / 0.46; tau 30 1.38 / 1.48 / 1.46; lumpy 60
    1.50 / 1.69 / 2.20; cauliflower 80 1.54 / 1.84 / 2.39. The tuned pair's backward lobe (0.4 HG(-0.25): ~7x the droplets'
    side-to-back scattering) lit thin front-lit cloud 3x too bright and left thick cores dark; the droplet model brightens
    the cores and dims the thin cloud (the thickest still ~0.77 of the reference: e^(-0.05 t) and T/(T+2) saturate).
    The fit holds at d = 10 um (geo-mean 1.04, spread 1.37).
  - In the app (user settings, 1600x900, `harness_runs/cloudphase/`, luminance levels on changed pixels, new - old):
    shaded deck under a low Sun +5 (cores and bases lighter), Pacific towers +2.8 (their darker parts +2.6), front-lit
    trade cumulus -4 (its bright tops -6), the fair-weather field from 400 km -9, from 30 km -4, backlit ~0 (the low orders
    replace the silver lining at about its level), cumulus from below -2.5 with less lobe relief (the Mie single
    scattering is flatter at the side than the tuned pair, so the relief is the diffuse field's, which is smooth).
  - Cost (RTX 3070 Ti, 1600x900, two other agents' apps on the GPU, interleaved x3 against the branch compiled out, A-vs-A spread 0.1-0.2 ms): towers
    / cumulus from 3 km / towers from 6 km / orbit all within the A-vs-A spread (<= +0.2 ms GPU); 128 registers both;
    binary 389,760 -> 394,752 B.
    **In a storm** (issue_20261104_020257 shot 1, 4.8 km between the decks, ~6.9 lit samples a ray, 57% the As sheet;
    user settings, 1600x900, one live app, three interleaved reps, A-vs-A 0.1-0.2 ms; `harness_runs/dc/` in the
    droplet-cost worktree): cloud march droplet_phase 1 / 0 = 14.46 / 13.73 ms still, 13.85 / 13.39 ms with the report's
    trail playing; the branch compiled out (`if (false)`) 13.82 vs 14.21-14.36 in one batch, 13.81 vs 13.64-13.81 in
    another. So the phase costs **0.3-0.7 ms (2-5%)** there, 128 registers both, ~5 KB of binary; the cumulus from 3 km
    view is within the spread (9.25 off / 9.33 on). Knocking out its pieces one at a time (the Mie row fetch, the low
    orders, the HG + Draine shape, its diffuse-field call) each moves it <= 0.15 ms: no single piece dominates, so
    nothing is tabulated. Neither does skipping the tuned path's two Mie fetches the droplet branch overwrites,
    `cv2HG` as `rsqrt^3` instead of `pow(x, 1.5)` (the driver already emits that: identical binary size), or evaluating
    the ice lobe only where ice > 0 (all within the spread). The droplet path does not touch the march's stepping: the
    As sheet's coarse steps (`coarseThin`, storm-perf) are decided before the batch's lighting and hold with it on.
    **A measurement trap**: a `perf` 5 frames after a `shaders reload` or a cloud-field setting (`shape_lobes`) reads
    24 ms here (the dropped history and the clipmap refill), against 13.7 after a lighting-only toggle such as
    `droplet_phase`; an A/B that alternates the two ordering reads ~10 ms of "droplet cost" that is not there.
    `wait 160` after either before timing (the perf-ab skill).
  - Settings (Clouds tab, slots 486-488): `clouds_v2.droplet_phase` 1 (0 = the tuned phase, the A/B), `droplet_size` 1,
    `droplet_ms_gain` 1.8. Needs "Multi-scatter model" 1 and the Mie table. UBO `cv2.micro` appended (+16 B).
  - **The look at every range and rate (2026-11-06, issue_20261105_202810 "Droplet phase range and cloud discontinuity",
    issue_20261105_203119 "No droplet phase on moving clouds"; branch qa/20261106/phase-a).** What the user calls the droplet
    look -- grey-blue shaded lobes and crevices on front-lit cumulus -- is the diffuse field where little cloud lies BEHIND
    a sample (tauB, `lightAmbOD` k = nL + 5..6) at the scale of a few hundred metres. Knockouts at 202810 shot 1 (5.9 km,
    the marked towers ~20 km out): `cdc_light` 0, `cdc_skip` 0 (the clipmap off) or tauB alone from the field (a variant)
    -> every cloud flat white; the light steps alone from the field -> no change; `droplet_phase` 0 flattens too; tauB x0.35
    -> no change (it is not the level, it is where tauB is small); `cdc_light_levels` 8 -> the far towers shaded. So tauB
    came from the clipmap's cell moments (S2, gamma model over 100-400 m cells, which mix the clear air round a surface
    into it) within `cdc_light_levels`' reach (3 levels: the stochastic fade at 15-25 km), and from two point reads of
    the field elsewhere, which inside a cumulus always find dense cloud. Hence: flat beyond ~20 km, flat under time warp
    past `cdc_max_rate` (4x: the clipmap is off; 203119 shot 2 ran at 1 min/s) and for the refill after it ("takes a
    while to kick in"), and the shading's scale jumped at each level (100 / 200 / 400 m cells). Extending the levels
    (`cdc_light_levels` 8 for tauB only) carried the look further for +0.3 ms but turned the far band grey (1.6-3.2 km
    cells are mostly clear air) and kept the time-warp hole. **Now** tauB never reads the clipmap: its two field reads are
    jittered over a neighbourhood (+-450 m along the local up, +-300 m across the light, `kCv2BackJitZ` / `kCv2BackJitH`,
    antithetic: the second read mirrors the first) and their mean and variance go through the same gamma model over
    `ms_back_m`. The same estimator at every distance, rate and motion: no hand-over. Measured (user settings, 1920x1009,
    display luminance of cloud pixels, shaded = p10, contrast = p95/p10): 202810 shot 2 (the look the user liked) old
    1.261 / new 1.227, shot 1's towers 1.296 / 1.217 (old: half flat); 203119 at 60x time warp vs the same moment settled:
    old 1.121 vs 1.216 (p10 +10%), new 1.183 vs 1.175 (p10 -1%). The far band (50-200 km) is shaded too (it was flat warm
    white). Grain: still +0.2 levels (high-pass std 1.36 -> 1.58), under 60x time warp 1.29 -> 1.9 (the resolve passes
    more new samples there). A sample the eye sees through less than a tenth of its cloud (`T` < 0.1) skips the reads
    (the column estimate, as past a 150-m pixel): -0.15..-0.25 ms, contrast within 0.01.
    **Cost** (RTX 3070 Ti, 1920x1009, user settings, one live app alone on the GPU, interleaved, cloud march): 202810
    shot 1 13.86 -> 14.75 / 13.63 -> 13.85, shot 2 14.23 -> 14.47, 203119 shot 1 (a storm with an anvil) 12.70 -> 13.88 /
    11.38 -> 12.95 (two batches): +0.2..+0.9 ms over cumulus, +1.2..+1.6 ms in the storm view -- over the +0.5 budget:
    the far side's two reads are field reads (with the layer mask) where they were two clipmap lookups within ~25 km.
    128 registers. Dead ends, measured: the clipmap within its reach and the jittered field beyond (any form: a flag
    for which source served the first read, or a sentinel in the read's `thin`) puts the march at 250-251 registers;
    the clipmap's moments read at the jittered points and combined the same way stay at 128 but darken and flatten
    the near look (contrast 1.18 at shot 2); a footprint floor of 40 / 100 m on the reads costs the same; the sample's
    own sigma as the second read (one field read fewer) is flat (contrast 1.15); the coarse field (-1, no erosion)
    -0.2 ms but contrast 1.17; +-250 / +-150 m finer and crinklier. (A trap met here: `--target CompileShaders` writes
    build/shaders/, not build/Release/shaders/ where the exe and a bare `shaders reload` read; copy them, or a "new"
    timing measures the previous build's SPV.)
  - **The shape frame cross-fades** (same issue, shot 3 "Sudden shape change"): the low shape volume's frame
    (`cv2ShapeFrame`, one of four tile rotations chosen at the observer) switched 1 -> 0 between two poses 200 m apart on
    the reporter's trail (31.47 N 118.63 E), reshaping every lobe in view in one frame (a recorded path: one step 8x the
    median frame difference); the clipmap's epoch then refilled, so the look also went flat for ~1 s. Now a change starts
    a 90-frame fade (`kCv2ShapeFadeFrames`): `shapeB[5]` (UBO, +80 B) carries the old frame's rotation and anchors and
    the share of RAYS that still take it (smoothstep of the frames left; IGN of `gl_GlobalInvocationID` with a new
    offset each frame, so a ray -- one invocation of the view march -- sees one frame's field whole; a per-ray global
    set by the march instead put it at 253 registers), and the history blends the two images; the clipmap is off meanwhile (its cells hold one frame's field), and a jump (`nearPrev`
    false: a teleport, a report load) switches at once. A frame in use is kept while it is still clear enough
    (hysteresis: the identity down to clearance 0.035, another while it holds 0.05 and the identity is under 0.065), so
    a flight along the switch line does not flip back and forth. Same path: largest step 1.3-1.4x the median. Mid-fade
    the two layouts overlap (a soft double exposure for ~1-2 s): a cross-fade of two different lobe fields cannot be
    a shape-preserving morph. Picked per POINT (the first try) a ray crossed a random mix of the two fields: foggy mush.
    Each use selects its PRODUCT with the UBO matrix, not the matrix: a selected mat3 and anchors held across the
    reads put the march at 250 registers.
  - **Cloud bases are as bright as their optical depth (issue_20261104_180745 "Cloud Bottom with multiscattering":
    "bottoms always seem unusually bright ... why are clouds so transparent?").** Measured, nothing changed.
    `tools/cloud_micro_reference.py --below` path-traces the blobs and decks with the eye under them: the droplet model
    is 0.65-1.0x the reference at a cumulus base (centre 0.8-1.03x), 0.2-0.5x at a deck's (the view leak and
    e^(-0.05 t) fitted to blobs take a slab's transmitted field down too), never brighter. With the reference's single
    scattering added, a soft tau-30 blob's base / side centre ratio is 0.42 (reference 0.48). In the app (the report's
    view: 186 m over the sea at -26.07, 170.25, Sun 59 deg; fixed exposure, linear; probes = shader variants writing one
    term as the sample's radiance, divided by a constant-radiance variant): the visible base samples' optical depth toward
    the Sun is **13-19** (a forced overcast, `cover_full` 0.03: 16-23), their extinction 0.02-0.03 /m, the cloud ~1.2 km
    deep; the light march is not short (`light_len_m` 4000 or `cdc_light` 0: the same). The base's light: multiple
    scattering ~47% (msK 1.0-1.7 x the key light), single + sky + ground bounce ~20%, the air in front 13-15%. A tau-15
    cloud transmits ~45% of the sunlight: a light grey base 3-4x the zenith sky is right for it. An adiabatic cumulus
    of that depth (the droplet phase's own ~1 g/m^3/km and r_eff) has tau ~100 (30-60 with entrainment): the FIELD is
    3-6x thinner than real cumulus, and that is the "transparent" look. `clouds_v2.density` 2 / 3 (fixed exposure): the
    bases -10/-18% overhead, -21/-35% at mid distance, tops from 4.5 km p90 +3/+4% (under auto exposure the change is
    smaller and reads as grey relief on the bases); cloud march 23.6 vs 24.0 ms (no cost). Left at 1: a look change
    across every view, the user's call. The user's own `droplet_ms_gain` 2.28 (fitted 1.8) lights the bases +3-5%.
    The air under a cloud already takes its shadow (sky pass `SKY_SUN_SHADOW`) and the ground the deck's diffuse
    transmission (`ground_overcast`); the shadowed air is lit by the clear zenith's light, and an overcast's diffuse
    transmission (~0.4 x the Sun's under tau 15) would make it BRIGHTER, so the report's "overcast ambient under the
    clouds" would veil distant bases more, not less. `harness_runs/cb/` in the cloud-bottoms worktree.
- **Cloud contrast: the shaded side (2026-11-04, branch qa/20261104/cloud-contrast; `cv2.shade`, cloud_v2_march.comp).**
  Real cumulus have deep blue-grey shaded faces and crevices against near-white lit lobes; ours were a light grey. Measured
  (user settings, 1600x900; views and scripts in `qa/waves/20261104/evidence/cloud-contrast/`):
  - **What lights a shaded face.** Probe variants that write one term as the sample's radiance (x0.1), read through
    `debugview cloudrad` and decoded (Reinhard x20 inverted), on opaque cloud (`cloudtrans` < 0.05), lit = top 10%, shaded =
    bottom 10%: in a squall line from 14 km at Sun 21 deg the shaded pixels are 61% sky light and 38% diffuse field, in
    cumulus fields from 12 km and from the ground 23-37% sky light and 52-79% diffuse field; ground bounce <= 4%; the air in
    front is not in the term. The sky light on shaded faces had blue / red 0.4-0.9 (grey-warm); the photos' shaded faces
    1.6-2.6.
  - **The diffuse field lights a lobed cloud's shaded side 1.5-2.2x too brightly** (`tools/cloud_micro_reference.py
    --contrast`, the Sun at right angles: lit / shaded multiple scattering, reference vs model, lumpy tau 150 21 vs 11,
    cauliflower 80 33 vs 12, 200 78 vs 29; the lit half 0.76-0.95). The slab holds the light in sideways; a lobed cloud loses
    it through the valleys before the far side. **"Multi-scatter side escape"** (`clouds_v2.ms_side_escape`, slot 474, the
    k of the field's e^(-k t)) **0.11** (was the fixed 0.05): the lobed shaded halves 0.90-1.22 of the reference, the
    blobs' overall level 5% darker (reference / model 1.02 -> 1.07), a uniform tau-100 sphere's shaded side 13x too dark
    (it was 3x: uniform spheres are not cumulus).
  - **Side escape is what darkens a base: default 0.31** (2026-11-10 bake of the user's tune; was 0.11). The diffuse
    field is the light that has scattered many times inside the cloud; e^(-k t) is the share of it that is still inside
    after diffusing a delta-scaled optical depth t from the sunlit surface. In a slab every photon that leaves sideways
    is replaced by one coming in from the neighbouring column, so nothing is lost; a real cumulus is finite and lobed,
    and the light that wanders out through its sides and valleys never reaches the base. The deeper a sample sits under
    the sunlit top, the more of the field has left, so the base, which has the most cloud between it and the Sun, darkens
    most while the sunlit top (small t) barely changes. The user's judgement from the ground: 0.31 is "the missing link
    for cloud bottoms being too light" (issue 20261104_180745). Measured under the new defaults (High, 2036-11-22 21:30 UTC,
    -26.07 170.25, 200 m, looking up 25 deg at an overcast base, three headings; 0.11 -> 0.31 alone): the scene-referred
    base needs +1.1-1.2 EV more auto exposure (global EV -1.49 / -1.52 / -1.68 -> -0.35 / -0.31 / -0.53, i.e. it is about
    half as bright before exposure), and the displayed base is still 4-7% darker (display-linear mean of the upper 60%
    0.415 / 0.392 / 0.384 -> 0.385 / 0.374 / 0.359). Free: a uniform. At the issue's own pose the whole 2026-11-10
    default set (this plus the shape / lighting / tonemap tune) takes the overhead deck from display-linear 0.38 (the old
    defaults' overcast) to 0.135 (a storm's base).
  - **Coordinate scales are baked exactly, not to 2 significant figures** (`shape_period_m`, `detail_period_m`,
    `cirrus_period_m`, `flow_period_km`, `mid_field_km`, `clouds.drift_rate`): each multiplies a world coordinate many
    times its own size (or months of sim time), so rounding one re-rolls every cloud (built-in defaults vs the tuned
    file at one pose: 6-14% mean difference rounded, 0.4-0.7% exact). The storm catalog's inputs (coverage, cover_full,
    storm_frequency, storm_tower_rise_min, storm_complexes) are rounded: that re-rolls a few storms only (319 vs 303 alive
    at 2036-11-22 21:30; one anvil edge shifts, 2.2% at the issue pose).
  - **The sky's light keeps its colour through cloud.** "Sky light keeps its colour" (`clouds_v2.sky_light_hue`, slot 473)
    1: the sky light's hue was greyed by the cloud above (1 / (1 + 0.11 tau)) on the reasoning that it arrives "mixed with
    the sunlight"; cloud scattering is grey, the sunlight's share is the key term's diffuse field, so the greying counted it
    twice. Small (near-surface samples have little cloud above): blue / red of the shaded tenth +0.0-0.02 alone.
  - **In the app** (display-linear luminance on opaque cloud, p95 / p10, and blue / red of the darkest 15%; old 0 / 0.05 ->
    new 1 / 0.11; A-vs-A by re-running old after a toggle): squall line from 14 km, Sun 21 deg **3.7-3.9 -> 5.4**, b/r
    1.32-1.35 -> 1.49; anvil top from 18 km, Sun 18 deg 1.75 -> 1.76; cumulus field from 12 km, Sun 25 / 19 deg 1.53-1.57 ->
    1.59, 1.52-1.56 -> 1.64; from the ground under cumulus, Sun 25 deg 1.54-1.58 -> 1.59; towers on the horizon from the
    ground, Sun 21 deg 2.07-2.17 -> 2.16. Sunlit tops (p95) -2%. The photos (`refs/shapes` 3-6, cloud crops): p95 / p10
    3.4 / 6.9 / 5.0 / 14.8, b/r of the darkest 15% 2.1 / 2.6 / 1.6 / (6: saturated blue). The change moves the views with
    relief (towers, crevices) toward the photos; the fair-weather fields stay flat: their shaded sides have little optical
    depth toward the Sun (small, convex clouds; the shape work) and the haze in front.
  - **The tonemap compresses the rest.** In the squall-line view the decoded scene radiance of lit / shaded opaque cloud is
    ~28:1, the display 4:1 (AgX is a log curve; "Tonemap contrast" 1.15 in the user's settings). At contrast 1.35 (AgX's
    "punchy" power) the same views read 8.3 / 1.9 / 1.67 / 1.76 / 1.70 / 2.37, with the lit tops -7%: the evidence sheets
    carry it as a third column; a look decision, not changed. Auto exposure only darkens (target mean 0.32, display-linear),
    so it does not pull a cloud frame toward mid grey.
  - **Tried and dropped: the sky from the open side.** The upper hemisphere split into its Sun and anti-Sun halves, each
    through the cloud on its side (the light march toward the Sun, the march away from it): in this sky model the anti-Sun
    half's mean luminance is 0.94-0.98 of the hemisphere's at Sun 7-50 deg (the Psi multiple scattering and the bright
    horizon all round), a +-5% effect; and either a fetch of its own (a sixth table layer) or the hemisphere's radiance
    changed beside the light march put the march at 247-252 registers.
  - Cost: two uniforms, binary 438,400 B either way, 128 registers; cloud march old / new / old (interleaved x3, another
    agent's app on the GPU): squall line 13.48 / 13.68 / 12.93 ms, field 11.75 / 11.67 / 11.45, ground 10.05 / 9.91 / 9.79:
    within the spread. UBO `cv2.shade` appended (+16 B; x hue, y side escape).
- **The sky pass's multiple scattering + ozone (2026-10-26, branch cloud-ms).** The sky (sat_sky.frag's atmosphere loop,
  sky_ap.comp's volume, the sea's reflected-sky march) was single scattering: the air in the Earth's shadow was lit by a
  hand-made "sky-lit shadowed air" term (review 7), and the Sun's path had no ozone, so the twilight sky read olive /
  brown-grey. Now each step adds the Psi_ms of the clouds' bake (Hillaire 2020: the sunlit air's multiply scattered light
  per unit of scattering, by height and Sun cosine) x (beta_R rho_R + beta_M rho_M) x the camera transmittance x the
  eclipse factor, and the review-7 term is skipped. cloud_v2_sunlut.comp's pass 1 also writes Psi into the flash buffer
  (`cv2SkyPsi`, 32 x 32 vec4 after the terrain sun horizon, `kCv2SkyPsiOffset`; cloud_lightning.glsl `cv2SkyPsiAt`, a
  manual bilinear in the log: the sky set's sampled images are at the 16 floor). The Sun's path to each sample is exact
  (`sunPathTauExact`, sky_atmos.glsl: the Chapman R / M columns + ozone) instead of optDepth's midpoints. **Ozone**
  (atmosphere.glsl `atmOzoneTau`, every copy: sunlut, far layer, lightning, sky) is a uniform layer from 15 to 35 km
  crossed for the ray's exact chord: it was a thin shell at 25 km x the clamped secant, infinite at the tangent, so for
  points above 25 km the ozone jumped 0 -> ~1.6 optical depths where their Sun ray grazed it (a hard-edged ghost in the
  twilight sky once the sky used it). The volume's additive term (shadowed air / MS) is stored x `kSkyApShScale` 1e4
  (sky_ap.glsl): ~1e-7..1e-5 per unit air is below a half float's normal range and drew contours. Setting
  `clouds_v2.sky_multiple_scattering` 1 ("Sky model (0 single / 1 multi-scatter + ozone)", slot 352, UBO `cv2.amb.w`).
  SKY_LITE / Potato / SKY_ENV keep the old model (`sunPathTauExact` is a stub in SKY_LITE: 222 of 225 KB). Look: twilight
  blue-violet zenith, day sky slightly deeper blue, the sea's reflection follows. Cost (RTX 3070 Ti, 1920x1009): sky pass
  -0.3..+0.2 ms (the exact column is about as cheap as the sampled path).
  **The ground and the fog follow it (2026-10-26):** with the sky model on, `skyAmbientTerrain` is `cv2GroundSkyAt` (flash
  buffer `cv2GroundSky`, 64 x 16 vec4 after `cv2SkyPsi`, `kCv2GroundSkyOffset`; sunlut pass 2's COSINE-weighted upper
  hemisphere mean, every 4th column, rows 0-12 km) x 1/3.2, so the uses' x 0.4 x "Terrain sky light" (8) give the physical
  irradiance; the civil-twilight gate is off there (`skyAmbGate`). The old zenith x 3.2 matched it within ~4% at a 60-deg
  Sun (harness_runs/ms/gs1c: debug views 29 `skyambhemi`, 30 `skyambraw10`, both x2) but was ~1.5x too blue by day and
  olive at twilight. The land's direct Sun takes `sunPathTauExact` (ozone). The fog/dust march's sky light is the
  hemispheres' mean x `cv2.amb.y` (with `sky_light_model`), and the fog's multiple scattering the clouds' delta-Eddington
  field (with `ms_model`; far side = the fog below the sample, no finite-cloud leak). Cost -0.1..-0.3 ms. Not yet: dust's
  diffuse term (0.9) and ice fog's (0.3) are constants; SKY_LITE / SKY_ENV keep the zenith integral.
  **The ground under cloud (2026-10-26, `clouds_v2.ground_overcast` 1, slot 353, UBO `cv2.gnd.x`; needs the sky model).**
  Before, only the direct Sun was shadowed: under an overcast the ground took the CLEAR sky's light, blue and undimmed.
  The lightning pass's last 4 workgroups bake `cv2Vt` (cloud_lightning.glsl, flash buffer after `cv2GroundSky`,
  `kCv2VtOffset`): 5 nested 32 x 32 levels on the gnomonic plane at the eye's sea-level point, cells 1 / 4 / 16 / 64 / 256
  km, one level a frame; per cell 2 jittered vertical columns a visit (sea level to 14 km, 20 steps, field at cell / 8,
  >= 100 m, thin ice x 0.2), running mean 0.15 (restart on a stale level or a half-cell move). Stored as MEANS over the
  columns, not of tau: x the sky light's diffuse transmission 1 / (1 + 0.11 tau), y the Sun scattered down ((1/2 + 3/4 mu)
  x that, Eddington, less the direct beam), z tau. A mean tau treated scattered cumulus (tau ~25 over a third of a cell)
  as a uniform tau-8 sheet that turned the Sun diffuse: the ground between clouds +40%. `cv2VtAt` (finest level first,
  3-cell edge blends, clear past the last / when stale): `skyAmbientTerrain` = the sky's x x + sunSpecTint x 1.5 mu y (the
  direct term's units). Under a thick deck shadowed ground keeps ~its brightness but goes neutral grey (sky B/R ~1.5 ->
  ~1.3 on the ground, the diffuse Sun white). Cost +0.1..0.15 ms; still-view shimmer 0.07 -> 0.09 levels. Debug view 31
  `groundtau` (R log2(1 + tau) / 10, G sky transmission, B Sun scattered down). harness_runs/ms/ov3-ov5.
  **Clouds under a deck take it too (2026-10-26):** the bake also stores `cv2VtUp` (the same cells: the means of the sky
  light's diffuse transmission through the cloud ABOVE 1 / 2.5 / 5 / 9 km), and the march's new-model ambient
  (`cv2.amb.x`) takes the deck over each lit non-thin sample beyond its own column (`cv2VtUpCell` + `cv2VtUpH`, per sample:
  tau_deck = the map's equivalent tau over the sample's own cloud TOP, `f.topH`; 2026-10-27, issue 20261027_183553: it was
  the map's tau over the sample's height less its `tauUp`, two quantities of different kinds, and under an anvil the cumulus
  cores, tauUp past the map's, lost the deck and took the clear sky's blue while their edges took its diffuse sunlight: dark
  blue cores, bright white veins over the anvil's whole shadow; mottling high-pass 8.0 -> 4.1 levels, shadow B/R 1.10 -> 1.04,
  the cumulus under the cuair overcast darker and lumpier, march -0.8 ms there): both hemispheres x its diffuse transmission, plus the
  Sun it scatters down, 2 mu ((1/2 + 3/4 mu) Td - e^(-tau / mu)) x sunCol above and x the albedo below. The probe (250 m
  up) and the column estimate see only the sample's own cloud: cumulus under an overcast took the clear sky (navy, issue
  view cuair: -37.8, 145.0 from 3 km at 02:06 UTC) and now read neutral grey. Cost ~+0.4 ms of march from orbit
  (per-pass timers), ~0.3 near the ground; one lookup per batch or a per-ray cache cost the same (a group of rays runs it
  when any one needs it). 128 registers. harness_runs/ms/cup1-5.
- **Two perf skips (2026-10-26, reworked from the parked ee29203):** a FAINT cloud sample (sigma x the light march's length
  < `CV2_FAINT_OD` 0.2, i.e. sigma < ~8e-5 /m: haze, Sun-lit, no beam) takes no light march and no sky probe: its Sun shadow is the transmittance
  volume at the sample, and it gets NONE of the delta-Eddington field (`CV2_FAINT_MODE` 0): with tau toward the light 0
  it read as the lit face of a thick slab and haze under cumulus glowed beige (the column estimate as its far side). Mode 1
  (a 2-step march) saved nothing. And the sky pass skips shading a surface whose cloud transmittance in front is under
  `SKY_SURF_HIDDEN_T` 1e-3 (the sea's TAA flag kept). Interleaved (1920x1009): cloud march -0.3..-1.1 ms, sky up to
  -0.9 ms from orbit, images within noise. harness_runs/ms/faint1-2. The threshold was 0.02, then 0.2 (harness_runs/ms/fo1-2:
  base-vs-base floor at every view up to 1.0; 0.5 changed cumulus lobe rims seen from 3 km): from 6 km INSIDE the mid layer
  (Brisbane, -27.5 153.0 at 02:06 UTC, az 60 el -4; its haze was 25 of 34 ms) 33 -> 25.5 ms; matrix suite total -4.2 ms,
  every quality metric unchanged (harness_runs/mxc/on vs fo02).
  At low densities (0.22-0.5, 2026-11-15) the lighting skip was A/B'd as the cause of the contour lines round thin cumulus
  skirts (issue_20261115_015822): lighting faint samples fully (light march + diffuse field, the faint stride kept) left
  them, and so did giving faint samples the diffuse field from a uniform-medium estimate; the cause was the faint STRIDE
  (cluster c03; "Faint stride" above, "The strided step stays under the vertical cap").
- **Storms between decks (2026-11-04, issue 20261104_020257 "Performance in storms": 4.85 km over KwaZulu-Natal at sunrise,
  the reporter's High settings, FOV 120, 1920x1009, RTX 3070 Ti; worktree storm-perf, `harness_runs/storm/`).** A storm view
  costs 2-3x an ordinary cloud view because its layers are TRANSLUCENT and STACKED, not because they are layers: the march is
  already one walk through the whole shell and `cv2Field` sums every layer at each sample. Lit samples a ray (CV2_EVAL_COUNT
  build, spare counters by the sample's class): 6.9 at the storm view against 1.0 at cumulus from 3 km; 57% of the shaded
  samples were the mid layer's altostratus sheet (`soft`), crossed nearly edge-on from near its height without its
  transmittance falling, 27% cirrus, 16% the storm cloud. Knockouts there: mid layer -8.4 ms, Cb towers -6.0, anvils -4.4,
  low layer -3.6 (of ~20; the lighting as a whole ~-7.5 at 238 registers). **The As sheet is shaded at coarse steps**
  (`coarseThin` takes `soft > 0.9 && deck > 0.5`, a sample of two steps, as thin ice and rain): `cv2MidSigma` has no erosion,
  so its coarse read is its fine one; lit samples 6.9 -> 4.4 a ray, still view cloud march 22.5 -> 17.0 ms, the image at the
  noise floor (0.80 vs a same-shader floor of 0.86 levels), 128 registers; altocumulus keeps fine steps. Tried: lighting every
  other As sample from its neighbour (-2.6 ms alone, nothing on top), the sky probe from the clipmap's cell means (0 ms).
  The image near the eye changes slightly where a thin As haze lies in front of cumulus (looking down from 3 km: a patch ~3.5
  levels darker, the sheet's entry stride is no longer re-sampled as the fine lattice did; same for cirrus and rain).
  **The reporter's 47.5 ms was a MOVING frame** (both trails are fast flight): the clipmap's motion guard switched the
  occupancy skip off (26 M coarse field evaluations a frame instead of 5 M + 21 M skipped). See "Cloud rebuild experiments"
  > occupancy clipmap > "Low in the shell". Shot 1, 1920x1009, interleaved: still 22.2 -> 16.5 ms; flying east at 4.9 km/s
  ~50 -> ~28 ms (old shader 49.8, new shader 38.9, + the clipmap kept on 27.7-29.0); the reporter's trail 1 33.2 -> ~28;
  shot 2 still 8.5 -> 8.5; cumulus from 3 km 11.3 -> 11.0 (non-storm, no regression); 128 registers.
- **Rain with scud strides like rain** (2026-11-07, issue_20261107_163713, under a snowing deck from 500 m): `rainAlone` is
  `f.rain > 0.0 && f.hf <= 0.0` (> 0.2 from 2026-11-07, > 0.9 before; 2026-11-10: "Rain below a base has no light march"). The fractus band under a raining base lowers the rain's share of its samples,
  and every ray from an eye under the deck took fine steps and a full light march through it for 3-7 km: fractus was 18 of
  41 ms of cloud march there. Now 40.4 -> 32.9 ms, mean 2.5 levels (the scud slightly softer). With weather v2's stratiform
  rain under most decks and the user's rain_amount 3, precipitation was ~2/3 of that view's march (rain 0: 14 ms).
- **Rain alone is BELOW the base** (2026-11-06, issue 20261105_180442 "Cloud base edge contour", branch qa/20261106/contour-a).
  `coarseThin`'s rain case (a coarse sample standing for four steps, review 22) takes `rainAlone = f.rain > 0.9 && f.hf <= 0.0`:
  a sample with no cloud body under it (`cv2LowA` sets `f.hf` once it gets past the rain branch, i.e. above the base).
  The rain also fills a floor up to `kCv2RainIntoM` (400 m) over a raining base (2026-10-22), in the clear air above a thin
  cloud too. A ray from above met that pure rain first, strode four steps (~250-400 m from a few km) and skipped a cloud
  whose top was within ~4 steps of its base: a see-through line just inside the edge of every raining field (where the top
  falls into the floor; outside it there is no rain under the margin), and a thinned, grainy margin elsewhere. Found by
  knockouts at the reporter's view (51.34 N 111.74 E, 4.6 km, looking down): none of the base / LCL / regional / cell /
  fractus / wisps / bubbles / turrets / core settings, the occupancy clipmap, the cv2FieldLow cull or top cull, the scene
  depth / ground-contact fade, erosion, lobes or gBase changed it; 15 m steps thinned it to faint double lines (a stride
  artefact); dropping `f.rain > 0.9` from `coarseThin` removed it; keeping the stride for pure rain (`f.rain >= 1`) above
  the base did not. The fix moves the frame toward a 15 m-step reference (mean |diff| 12.9 -> 5.4 levels) and changes
  ~60% of that frame (thin margins over rain fill in, the gap shrinks). Motion (tstab walk / pitch at that view): 4.43 /
  1.81 -> 3.97 / 1.50 (floor 1.43). Cost within the A-A spread (contended GPU, 3 reps): from the ground under the rain
  28.1 / 29.5 (A, A) vs 28.4 ms, the reporter's view 30.9 / 29.9 vs 29.7. 128 registers.
- **A tower's rain core is set up to its DRAWN base** (2026-11-22, issue_20261122_154502 "Rain gap below supercells", branch
  qa/20261122/raingap). `gCv2RainCore` (cv2StormGeom, cv2ColumnSigma) is set up to `kCv2RainCoreUpM` (6000 m) over the
  cumulonimbus TYPE's base (types[4].alt.x + 0.9 x the ground: all the tower search knows); cv2LowA's rain branch ends the
  rain (its floor, kCv2RainIntoM over the field's base). It was set only below the type's base (`hb < 0`), while a tower
  has been drawn on the low field's own base since 2026-11-08 (`gCv2BaseLow`: + the regional spread, the condensation
  level, the cell offset and the regional ground's full lift, hundreds of metres higher over land by day): the core's rain
  stopped at the type's base and the cloud began at the field's, a slab of clear air under every such tower. At the
  report's column (18.55 S 47.69 E, smoothed ground 1829 m): rain to 2572 m, the field's base 2902 m, cloud from ~2960 m,
  the eye at 2604 m in the slab; along 16 km of the shot's heading the clear stretch between rain and cloud was 387 m
  (median; every raining column over 50 m) and is 0 m (median and p90; 2% of the columns over 50 m, max 65 m: a hole of
  the curtain pattern at the core's faint edge). Measured on VERTICAL SLICES of the field (a march variant drawing
  cv2Field over 16 km x 6 km in debug view 3, decoded against a black reference: `qa/waves/20261122/evidence/c15/tools/`,
  `sl4_*_subs.txt` + `slice_gap2.py`). Other storms, old -> new, share of raining columns with a clear stretch over 50 m:
  the same supercell's other tower 32% -> 0, Ethiopian highlands 0 (9% counting only rain > 0.0003 /m) -> 0, Colombian
  lowlands 5.5% -> 0, New South Wales 0 (4.7%) -> 0, a multicell 0 (2.4%) -> 0, a squall line and an MCS over the sea 0 -> 0
  (there the field's base is BELOW the type's and the core already reached it). The map's rain under decks and showers
  never had the slab (its floor follows the field's base) and is unchanged. A constant in the same comparison: the march
  stays at 128 registers.
- **A storm's height fraction counts from its DRAWN base, carried negated below it** (2026-11-22, same issue, branch
  qa/20261122/perfpass). cv2FieldLow sets `f.hf = mix(f.hf, c.hb > 0 ? sg.hf : -sg.hf, wS)` (`c.hb`: height over the drawn,
  unbumped base); the cloud body takes it back at its density (`f.hf = abs(f.hf)`, after `f.rain`), and the march and
  cloud_v2_searefl.comp clamp it to >= 0 after reading the field (the march after its `rainAlone` test). Why each part:
  `sg.hf` counts from the cumulonimbus TYPE's base, so the rain filling the slab up to the drawn base carried hf > 0 and
  the march took it for cloud (`rainAlone` is `f.rain > 0 && f.hf <= 0`): fine steps and a full light march per rain
  sample, 24.5 -> 33.6 ms GPU at the reporter's view. Zeroing it below the drawn base fixed that, but the storm's body
  hangs down to 2.2 x baseAmp (440 m) below the unbumped base in its bumps, and those bumps carry the rain floor's share
  (`f.rain > 0`): with hf 0 they were RAIN-LIT (no light march, the Sun volume read at the sample, `odL` from the rain's
  uniform model), and the storm's base seen from outside on its sunward side turned bright cream (8 / 20 km from the
  report's supercell at base height, and from 1900 m looking up). Negated, rain alone still reads <= 0 and the bumps
  get their old height fraction back exactly. Measured (RTX 3070 Ti, 1920x1009, the report's settings, interleaved, 3
  reps, GPU ms): reporter's view 21.43 -> 21.86 (+0.4; cloud march 13.39 -> 13.70), under the rain looking out 21.87 ->
  21.99 (+0.1), against the build before the rain fix (the same without the march's clamp: +0.8 / +0.1); the three outside views match it (no cream; the thin bright line of the
  old gap at the base is gone); cloud_v2_march.comp 128 registers. Evidence `qa/waves/20261122/evidence/c17/`.
- **A ray's first long stride is hashed** (2026-11-14, cluster c03 "zenith rings": the user's "concentric ring lighting
  glitch right above you at 67, 67 on harness starts"). The march's start jitter spans TWO steps (`t += 2 x step x jitter`);
  rain alone strides a fixed FOUR. A ray whose first sample is rain (the eye under a raining deck) therefore met the base at
  half the lattice's phases, with a share that changed with the base's distance: converged bright/dark rings concentric
  round the zenith, which no jitter sequence averages out (white-noise jitter: the same rings; a constant jitter: sharp
  contour rings; spacing follows `step_base_m`). The default harness start (-67, -67, 2036-11-22) sits under a raining
  overcast, with rings at sunset (Sun 0.4 deg), twilight (-0.5) and midday (39). Now when the FIRST sample of a ray stands
  for more than 1.5 steps, its stride is `stepW x (0.5 + cv2StrideU(jitter, 1))`: offset U[0,2] + stride U[2,6] is uniform
  modulo 4, so one stride is enough. The stride must be the hash and not `jitter` (2j + 4(0.5 + j) covers 1.5 periods: one
  ring stayed). Ring amplitude (sector-coherent band-pass of the radial profile, 800x450, levels) 0.35 / 0.78 / 0.67 ->
  0.18 / 0.20 / 0.14; a 20 m-step reference reads 0.26 / 0.26 / 0.27 (the scene's own structure). Hashing EVERY long stride
  (rain, thin ice x2, the faint stride) gave the same image at +0.46 ms GPU (rays in rain fall out of step); the first
  stride alone measures +0.15 / +0.24 / +0.29 ms GPU in three interleaved batches at the zenith view (A-vs-A 0.01-0.15;
  1600x900, 128 registers), within the noise at a horizon view there. Tried: a deterministic first stride
  `stepW (0.5 + j) + stepF (1 - 2j)` (uniform modulo 4 in theory, +0.08 ms): fine rings remained (the step grows and is
  capped, so the start offset is not exactly two of the first sample's steps). Not covered: a faint fine sample's x2 stride from the fine lattice's
  one-step phase (the same class; no rings were seen from it). Evidence: `qa/waves/20261114/evidence/zenithrings/`.
- **Storms through the cumulus field (2026-11-04, issue 20261104_111947 "Anvil performance"; `clouds_v2.storm_unified` 1,
  no UI, `storm_unified_scale_m` 4000 / `_ramp_m` 250 / `_lobes` 1; worktree storm-rework, `harness_runs/att/` and `look/`;
  design + tables: `qa/waves/20261104/resolutions/storm-rework.md`).** A storm object's towers and anvil shield are a
  MARGIN the low field carves, not density functions with noise of their own. `cv2StormGeom` walks the point's tower bin
  (cv2ColumnSigma's radius profile: base, waist, flared head under the lid, overshoot dome, lean, head drift, turrets;
  plus near / storm / prox / the rain core, unchanged) and the strongest shield (`cv2ShieldAtR`: a lens under the lid,
  its outline where the shield's unfrayed presence passes 0.5, thickness "Anvil thickness" x (presence - 0.5) / 0.5 +
  "Anvil hang" under a head + 150 m) for a margin in metres, no fetches. `cv2FieldLow` = `cv2LowA` (the cumulus' carve
  scalars, struct CV2Carve, computed exactly as before) + the carve: the storm margin / scale joins the cumulus m0 as a
  smooth max (0.2 e units) and every carve scalar blends toward the storm's where it dominates (Cb type density x "Cb
  columns", or the shield's 0.01 x "Anvils" x 0.35..1 toward its edge; Cb erosion x "Storm erosion"; storm-scale lobes on
  (bigL = deep = 1) at column2.w x the base radius x 0.35 per noise unit ~2 km, 40% of it on the plate's lid; the density
  ramp over 250 m or 1.5 footprints), then ONE shape + storm-shape fetch and one storm detail fetch (the cumulus-scale
  detail is skipped at deep ~ 1) carve cumulus, towers, heads and plate alike: the billow lobes and billow erosion are
  the storms' too. The shield's VEIL beyond the plate (presence below 0.45-0.6, a cyclone's outflow cirrus) is still
  `cv2AnvilSigmaP`'s (`gCv2AnvVeil`; it returns before its walk and fetches inside the plate, `gCv2PlateA`, and reuses
  the geometry's shield walk, `gCv2Sh`), added to the thin-ice share: coarse steps, no light march. The storm lobes'
  pre-fetch bound is 1.4 lobeS (the cumulus' 3.35 lobeK formula kept every point within ~6 km of a storm surface
  fetching: coarse view reads x1.8 looking down on a plate). The switch is the march's SPECIALIZATION CONSTANT 4
  (`kCv2StormSpec`, every pipeline gets the entry; a change rebuilds the cloud pipelines with the last `shaders reload`
  overrides): both paths behind the uniform cost ~0.6 ms of code size in views without storms (cumulus from 3 km 9.5 ->
  10.1 ms; binary 401 KB perf-frames, 410 KB spec off, 432 KB spec on, 478 KB both). Other shaders (the clipmap bake, the
  Sun volume, lightning, radar) read the uniform `cv2.stormU.x`; the clipmap re-bakes when any storm_unified key changes.
  ATTRIBUTION at the report (11.03 km, inside the anvil band, sunset; CV2_EVAL_COUNT, a layer bit per kept sample): ~38
  kept samples a ray, 36.3 of them the old shield's translucent haze (density x presence^2 at "Anvils" 0.16), 46.5 fine
  field reads, 4.4 lit; towers 0.44, cumulus 0.40, tower AND cumulus 0.007 (the "double dip" of overlapping layers is
  not the cost: the march is one walk, the layers barely overlap in content; what IS per layer is each field read
  calling every layer's walk). Run-time knockouts (`&& cv2.gnd.w > 0.5`, 128 registers): of 74 ms, shields -42.7,
  low -16.2, cirrus -12.3, mid -10.4, towers -7.1. MEASURED (RTX 3070 Ti, 1920x1009, the user's settings, kessler off,
  another agent's app on the GPU; interleaved x3; cloud march ms old -> new): the report still 49.0 -> 28.9, its trail
  moving 57.8 -> 36.7, above the plate at 14.5 km 28.9 -> 26.1, a supercell from 200 km 37.2 -> 34.6, a supercell's
  plate from 19 km 23.6 -> 26.7 (dense billowed lid vs a smooth haze: the one view that costs more), hurricane from orbit
  31.9 -> 31.9, the 020257 storm 13.6 -> 13.0; 128 registers. Rejected on the way: the plate's outline at presence 0.35
  (the eye at 11 km stood in a plate of fog, lit samples 4.8 -> 22 a ray, only -10%).
  LOOK (sheets `qa/waves/20261104/evidence/storm-rework/`): the towers' heads and walls are billowed cumulus, the same
  material as the field round them (their own flowing storm lobes are gone); the anvil plate is a cloud with a billowed
  edge and underside and a smoother lid, the thin veil beyond it reads as ice (whiter than the old lit haze, e.g. the
  020257 sky); from orbit the plates are smoother and the overshoot domes' dark dots weaker. Not done: deleting
  cv2ColumnSigma and the shield's plate code (kept for the switch until the user judges the look).
  **The plate, polished (2026-11-04, worktree storm-polish, `harness_runs/sp/`; sheets
  `qa/waves/20261104/evidence/storm-polish/`).** (1) THE PLATE IS THE UNION OF THE SHIELDS: `cv2ShieldAtR` takes the
  shield with the largest plate margin m = (a - 0.5) x (inside: its thickness x age factors), a =
  `cv2ShieldPlateA` = sT x (1 - smoothstep(0.25, 1.25, u / ext)), for every caller. It took the strongest by
  p = sT x (1 - smoothstep(0.3, 1.6, u)), a wider fade than the plate's: a smaller shield won p inside a big one's plate
  where it stood outside its own plate, and cut a channel through it (the dark crease across issue 111947's anvil from
  14.5 km); and the thickness stepped where the choice switched. The bins' strongest-first early out stays exact
  (m <= a.w - 0.5). The old path (storm_unified 0) reads the same choice. (2) THE EDGE: the margin to the outline is
  m x 12 km (continuous where shields overlap; it was metres from the outline, ~1.2 sT a radius, so the lobes frayed a
  100-km outline by a km), cut below a = 0.25 (-3 km, past the lobes' 1.4 lobeS reach); toward the outline (m < 0.12)
  the lobes shrink to half (CV2Storm.cap, the lobes' damping share): at full height the edge was a wall of billows
  +-1.5 km about a plate a few hundred metres thick. The veil fades out across it (plate presence 0.42-0.55; it overlapped
  the solid plate to 0.65 at first, and its thin-ice share relit a ring round the plate's inside) and the cirrus gives way
  from the same fade (presA continuous with the plate's 1). (3) THE DOMES: over a tower's head (`near`) the lid keeps
  ~5% of the lobes (0.6 + 0.35 near of them damped), a dome keeps a quarter, is the tower's cloud (wT) down its last km,
  and stands `kCv2DomeU` 600 m higher than "Cb overshoot" puts it (140 m at the user's settings, buried in a lid of +-600 m
  lumps: the domes' dots from orbit had faded). (4) THE FLOW: the storm-scale lobes rise at 1.5 x the wind, as
  cv2ColumnSigma's did: `anchorStormA` slides along L, the lattice vector (components -2..2) of the noise tile nearest
  the observer's up in the shape frame, by fract(phase) of it (the tile repeats: seamless; L changes, one jump, only
  when the observer's up passes to another lattice vector). No shader cost. REGISTERS: the march is AT the 128 cliff;
  each of these went to 244-255 and was dropped: a flow-map cross-fade of the storm read (two reads in a dont_unroll
  loop), a bool parameter on the shield walk choosing the metric (even folded constant), a second running choice in the
  walk, two globals handing the plate's cluster fetch on to the veil, CV2Storm.base carried across cv2LowA (now
  recomputed from the cached ground: that freed the register `cap` takes). Rejected for the look: fraying the plate's
  outline with the cluster noise as the veil does (+-0.12 presence: the fringe reached 111947's eye at 11 km, which
  stood in fog, and the fetch cost ~3 ms over a plate). PERF (RTX 3070 Ti, 1920x1009, the user's settings, alone on the
  GPU, interleaved x3 in one app, min of reps; cloud march ms, storm-rework 451f6b3 -> this): issue 111947 at 11 km 26.7 ->
  24.8, the same from 14.5 km 25.6 -> 24.2, a supercell from 200 km 42.0 -> 42.6, its plate edge-on from 19 km 19.0 ->
  19.2, over its core from 19 km looking down 10.3 -> 10.7: neutral (+-1 ms, the A-vs-A spread). 128 registers. Batches:
  `.worktrees/storm-polish/harness_runs/sp/` (views.py: the five views; genperf.py / genlook.py write the batches).
  **Storms in the cumulus look (2026-11-05, night wave, worktree storm3; `harness_runs/storm3/` there: views.py,
  genab.py, genlook.py, final.satcmd).** AUDIT of what a storm view pays beyond the cumulus field (run-time knockouts,
  `&& cv2.shade.w > 0.5`, 128 registers; cloud march ms, interleaved x3 in one app, contended; A-vs-A within +-0.2):

  | storm term (per field read)                               | 111947 @ 11 km | Cb from 30 km | anvil edge-on 10 km |
  |-----------------------------------------------------------|---------------:|--------------:|--------------------:|
  | base                                                      | 26.0           | 32.0          | 17.0                |
  | the VEIL (cv2AnvilSigmaP: 3 fetches + thin-ice shading)   | -7.7           | -4.7          | -0.3                |
  | the plate (shield walk + its share of the low carve)      | -1.8           | -4.5          | -1.4                |
  | cv2StormGeom whole (tower bin walk + plate)               | -7.0           | -10.1         | -4.3                |
  | the storm-scale detail fetch (deep carve)                 | ~0             | ~0            | ~0                  |
  | (for scale: cirrus / mid / the whole low field)           | -1.8 / -2.1 / -9.6 | -3.9 / -1.5 / -18.9 | -2.7 / -2.5 / -9.9 |

  What is left is ONE storm term besides the cumulus carve: the tower / shield walk (geometry, no fetches) and the
  veil. The towers and plate were already the cumulus field's (storm-rework); the storm detail fetch replaces the
  cumulus one rather than adding to it. Replaced tonight: the veil's three fray fetches (cluster field + two storm-lobe
  octaves) by ONE read of the plate's fibre volume (`cv2AnvilFibreTex`, 4x wider across the wind for the veil), so the
  veil frays into the same fibres as the plate's edge. Not replaced: the veil itself (it also draws a cyclone's
  outflow deck, agent D's), and the walk (it IS the storm's placement).
  THE ANVIL (`cv2AnvilFibre`, cv2FieldLow's storm block; "Anvil fibres" `clouds_v2.anvil_fibres` 1, "Anvil erosion"
  `anvil_erosion` 0.2, `anvil_fibre_along_km` 15, `anvil_fibre_across_m` 1500, `anvil_lid_lobes` 0.25,
  `anvil_under_lobes` 0.7; UBO `storm3a/b`; slots 504-506): the swiss cheese was the storm lobes (+-1.5 km) and the
  Cb erosion cutting HOLES through a plate a few hundred metres thick. Now (plK = the plate's share x fibres) the
  plate's lobes only BULGE (`m -= lobeRef A 2 max(-lobes, 0)`: gentle domes on the lid at 0.25 of the storm lobes,
  pouches on the underside at 0.7), its erosion is 0.2 of the Cb erosion, its skin ramps over 3x the storm ramp, and
  its density is combed by fibres: the shape volume's Perlin + Worley read in ABSOLUTE drifted lon / lat (the
  along-wind period divides the equator: no seam; an observer-relative stretch would slide), meandered, 0.55-1.1 inside
  and opening into wisps toward the skin (edge = 1 - Ph). The plate's share is carried past the fetch as a NEGATIVE
  lobeRef (inert where it is read: max(lobeRef - hb, 0)); the fibre fetch runs only where the plate has density.
  Tried: the fibres as a margin shift before the carve (ridges / fingers; a fetch over the whole band the surface may
  reach: +1-2 ms looking down on a plate); the veil at the plate's 10:1 stretch (seen along the wind from 10 km: a
  sunburst of rays converging on the vanishing point); choosing the veil's fetch on "Anvil fibres" at run time (253
  registers: the veil path is now unconditional in unified mode).
  THE TOWERS ("Storm bubbles" `clouds_v2.storm_bubbles` 1, slot 506 -> UBO storm3a.w): a tower takes the cumulus
  bubbles (cu5) on its margin and the turrets' skew on its storm lobes, from the storm fetch it already makes, carried
  NEGATIVE in wispE (inert: its readers take max(wispE, >= 0)); off the plate and the domes (x (1 - deck)^2 (1 - 1.5
  cap)): at the plate's edge their creases pitted the lid with dark specks. Faded out by a 1-km footprint. They CARVE,
  and bulge at most 0.1 margin units (~400 m) past the storm surface (`min(bubbled, m0 + 0.1)`): added freely as on a
  cumulus, a tower's margin (metres / 4000, kilometres deep) let them stand as detached blobs up to ~2 km out, a debris
  of puffs round every tower and along the anvil's edge; the clamp also keeps the pre-fetch bound at lobeS 1.4 + 0.1.
  PERF (RTX 3070 Ti, 1600x900 window, the user's settings with kessler off, interleaved x3 in one live app, the GPU
  shared with another agent's app: contended; cloud march ms, perf-frames 3638ae3 -> this, A-vs-A within +-0.2 unless
  noted): issue 111947 at 11 km in the anvil band 22.2 -> 16.4 (-26%; again 20.7 -> 16.2 with the bubble clamp); storm
  A from 30 km looking down at sunset 29.2 -> 31.6 (+8%: the fibre fetch in a plate seen across its whole lid, and the
  bubbles); storm B's anvil edge-on from 10 km 15.1 -> 16.1; storm B from 30 km 33.8 -> 30.3 (+-3: noisy); congestus
  from 10 km (no storm surface) 11.1 -> 11.2 (neutral). Flying at 9 km toward storm B (path play, 30 fps): 15.7 -> 16.1;
  moving-vs-settled mean |diff| 3.3 -> 2.7 levels (no new flicker). 128 registers (the veil's fetch chosen on "Anvil
  fibres" at run time was 253). Evidence (main checkout, untracked): `qa/waves/20261105/evidence/storm3/`.
  **Storms from above (2026-11-05, night wave, worktree storm-above; evidence, untracked, in the main checkout:
  `qa/waves/20261105/evidence/storm-above/`).** THE CRATER: from orbit and 30 km at sunset (storm A, 43.4 N 119.6 W,
  the Sun ~1 deg up at the storms) every anvil was a capsule with a bright halo, a DARK RING round it and a darker
  inside. Knockouts: the plate is opaque (debug view 2: no density hole); with the veil (cv2AnvilSigmaP) knocked out
  the plates are smooth light patches with no ring; the light march without the clipmap's mean extinction changes
  nothing. Both marks were the veil's. (1) Its LIGHT: thin ice takes a fixed 400-m self-shadow (`od = f.sigma x 400`,
  the march), so under a grazing Sun the veil was lit through its whole depth, (1 - e^(-tau / mu)) e^(-400 sigma) per
  column, where a slab's single scattering seen from above is ~mu0 / (mu0 + mu), ~0.03 at 1-2 deg: ~5x the plate beside
  it. cv2Field adds the veil as a DECK (cv2Add's flag 1; unified mode had 0), so it takes the march's deckK term, the
  slant path to its top sigma (topH - h) / mu0 x 0.5, without the light march's length subtracted for thin samples
  (they march none). (2) A GAP: the plate's outline (presence 0.5) is a 150-m wedge with a 750-m skin and reaches its
  density only by ~0.6, while the veil faded out over 0.42-0.55; between them the shadowed low cloud showed through,
  the ring. The veil now fades over 0.46-0.66 (its early out at 0.66): lit as the plate is, it no longer relights a
  ring inside the plate as it did at 0.65 in storm-polish. What is left of the "crater" at sunset is physical: a flat
  lid under a 1-deg Sun is ~mu0 dim beside the sun-facing billows of its edge and towers.
  THE OUTLINE (`cv2ShieldAtR`, `CV2_ANVIL_OUTLINE`; kCv2UpSq 1.8, kCv2OutA 0.45; not SKY_LITE; not a cyclone's CDO or
  cirrus deck): behind the core (t < 0 along the spine) the cap is squashed x1.8 along it, a flatter, sharper upwind
  edge with a narrow veil (faded in over |ab| ~0.5 radius: a round cell has no upwind); and u x (1 + 0.45 (0.5 + 0.5 n)),
  n three sines in the shield's (along, across) frame in radii (wavelengths 0.7-2 radii; at 1.5-5 the outline took one or
  two bumps and stayed an oval), phases from the storm's seed in b.w's FRACTION (64ths,
  SatelliteSimWeather.cpp; the shields are re-sorted by strength every frame, so the index is no identity; the radius
  loses < 1 m). Both only GROW u: the walk's 1.6-radius bins stay exact. Modest: from orbit the plates are soft-edged
  ovals, not yet the photos' irregular plumes. (A margin term in cv2FieldLow for the hurricane's low cloud, 251 registers,
  and a tower-material fade above a tower's top in cv2StormGeom, 247, both crossed the register cliff: dropped.)
  THE DOMES' SHELL: the march's shell top was the Cb top x 1.35 (the tropics' cv2Tropo), and a dome stands "Cb overshoot"
  + kCv2DomeU (600 m) over the lid, 250 m under that top: in the tropics up to ~0.5 km over the shell, cut flat and entered
  from above inside dense cloud: BLACK BLOTS from overhead (Yun-yeung's eyewall from 160 km). The shell's top is now at
  least the tropics' lid + "Cb overshoot" + 800 m (SatelliteSimCloudsV2.cpp). The domes' three lobe tips still read dark
  from overhead (not the shell, not the Sun volume: open).
- **Overshooting tops are a swell of the head, not a dome (2026-11-06, issue 20261105_201719 "Anvil shootthrough
  mushroom").** A tower's margin over its own top is no longer `-d` (the distance from its axis, whatever the height): the
  head's rounding `r *= sqrt(1 - zh^2)` reaches 0 at the top, and from there `r -= 10 (h - top)` (10 m of margin a metre,
  cv2StormGeom and cv2ColumnSigma). With `-d`, the lobes and "Storm bubbles" (+-1-2 km of margin) stood a pillar ~2 km wide
  over EVERY anvil-reaching tower's axis, up to the search's cut at lid + overshoot + kCv2DomeU + 200 m: the mushroom's
  stem (a flat-topped spire even with `cb_overshoot_km` 0), which grew out of the lid as the head reached it. The dome
  primitive (0.35 Rc, 1 km high, a quarter of the lobes) is gone with `CV2Storm.cap`'s dome share and `bestCap`: an
  overshooting core (hO > 0.6, about a third) raises its head's top by `sw = (300 + osM osS) (1 - (d / 0.55 Rc)^2)^2`, a
  broad low mound (~0.55 Rc in radius, at most "Cb overshoot" + 600 m over the lid) that is the tower's cloud above the lid
  and merges into the plate by the smooth max. hO PULSES on the CPU (SatelliteSimWeather.cpp, the GPU tower's b.z): from
  0.6 to its own value and back on a 10-20 sim min cycle per tower, continuous in the tower's age. The domes' "three
  lobe tips read dark from overhead" above were most likely this pillar too. Register count unchanged (128); cloud march
  at the issue's view 8.93 -> 8.62 ms (interleaved, 3 reps, within noise).
- **Storms take the cumulus' material (2026-11-06, the user after issue 20261105_201719: anvils read as another material,
  met the cumulus at a seam, skipped the bubbles, and only scattered like cloud at density ~0.1).** cv2StormGeom gives the
  SHAPE only (its margin: towers, flared heads, lid, plate, the overshoot swell; it is the footprint lookup that stays, the
  storm bins' tower loop). Its density is a FACTOR (`CV2Storm.sig`: 1 on a tower, the plate's age / edge thinning on the
  shield) on the congestus type's density (`types[3].shape.x x look.y`, x 0.6-1 up the cloud as every cumulus), and
  cv2FieldLow's storm block takes the congestus' billow, erosion (`storm.y` deep-convection share, the plate's "Anvil
  erosion"), multiple-scattering brightness and ambient, the cumulus bubbles (`c.bub`, off the plate) instead of the "Storm
  bubbles" (`storm3a.w` no longer read there), and one skin ramp (no 3x soft plate skin). The plate's thin-ice density
  (0.01 x `storm.z`, ~0.0014 /m at the user's settings), the tower's `types[4] x cb_columns` density and the hurricane
  CDO's top density factor (`ciHu2.x`) are gone. Kept: `deep` (the storm-scale lobes and detail, as the cumulus field's own
  deep convection), the lid's lobe damping and bulge-only plate lobes, the plate fibres ("Anvil fibres").
  The cumulus' FINE bubbles (cu5.z, ~30-330 m, 8x the storm read) are off on deep convection (`x (1 - deep)`): on a
  20-km tower wall they carved a sponge of dark pits seen from 30-40 km (`harness_runs/storm_b_ab` variants m4/m6, 0.4 of
  them still pitted); with them, close up, the wall is a cauliflower (the reporter's view). A storm-scale bubble octave
  is the open next step. 128 registers. Cloud march at the issue's view 8.79 -> 8.57 ms, from 32 km over a storm
  16.88 -> 17.02 (interleaved, within noise): the separate shape evaluation was already shared (one fetch set since
  2026-11-04), so nothing measurable is saved. The non-unified path (`storm_unified` 0, cv2ColumnSigma) is unchanged.
- **Storm billow lobes: cauliflower heads on deep convection (2026-11-12, issue_20261112_220642 "Storm shape": "flat
  vertical storm mountains ... where are the billows?").** On deep convection (cv2LowA's `deep` -> 1: the storm mass `sK`,
  a congestus-typed map, a storm object's towers through cv2FieldLow's `c.deep = max(c.deep, wS)`) the lobes are
  `2.5 x lobS + k x lobes x (0.35 + 1.3 x crown)`: lobS the storm-scale read (the shape volume at 2 x the storm anchor),
  lobes the cumulus-scale one. k is "Storm billow lobes" (`clouds_v2.storm_billow_lobes` 2.0, `storms2.x`, slot 622) mixed
  in by `deep` from "Storm cumulus fine lobes" (`cu.w`, 0.28 at the user's settings), which keeps every other cloud,
  and faded back to `cu.w` over footprints of 25-100 m (~25-100 km at 1080p): unfaded, a storm object's tower from 60 km
  (14 km up) turned to a perforated popcorn of sky-blue gaps; faded, it is as before. WHY:
  at "Storm feature size" 30 (clamped to 16 on the CPU) x the 3.1 km shape period (the 2026-11-10 bake; the comments
  written at 12 x 1.9 km read 2.2x smaller) lobS's octaves are 6.2 / 3.1 / 1.6 / 0.8 km -- they ARE the towers' mass --
  and the cumulus' 0.8 / 0.4 / 0.2 km lobes at 0.28 were invisible: smooth ridges with only the storm erosion's grain.
  KNOCKOUTS at the shot (reporter settings, harness crops; `qa/waves/20261112/evidence/storms/`, gitignored): the lobes'
  900 m lift (kCv2LobeLiftM) raised to 2.5 / 5 km on deep: the ridge stays, a few detached heads; the thermal bubbles
  (`c.bub`'s (1 - deep)^2) and the fine bubbles (`shF`'s (1 - deep)) on deep: nothing visible; `storm_erosion` 0.04 -> 0.5:
  nothing; `storm_cumulus_fine_lobes` 0.28 -> 1: lumps on the crown (the cause); `storm_scale` 12: lobes, but every cloud
  re-rolled; `storm_mass` 0: the towers go (they are the mass, not storm objects: the nearest object was 1170 km off).
  The early-out bounds follow k: cv2LowA's `lobeB` (0.4 x k on bigL) and the storm block's (`lobeS x (1.4 + 0.3 k)`).
  MEASURED (RTX 3070 Ti, 1920x1009, the reporter's settings, one live app, 3 interleaved reps + an A-A, locked exposure):
  cloud march at the shot 14.24 -> 14.33 ms (A-A 14.22; unfaded 14.47 -> 14.89 in an earlier batch), 5 km over the storm
  mass 12.82 -> 13.02 (A-A 12.96); 128 registers both. Top edge of the main tower (crop 760,280 700x420): convex lobes
  3 -> 4, edge roughness at ~200-800 m 6.75 -> 8.30 px rms. Mean |diff| against the A-A floor: fair-weather cumulus
  (the view turned) 0.22 / 0.23, the shot's foreground cumulus 0.72 / 0.75 (unchanged); 5 km over the mass 2.62 / 0.51
  (melted mounds -> heads); 30 km 0.78 / 0.65 and the storm object from 60 km 1.01 / 0.95 (the fade: as before).
  Turning (the reporter's trail, 6 frames): no new shimmer on the tower edges.
- **Anvils round 11-10 (cluster c11, issues 20261105_233447, 20261106_171931, 20261106_184711, 20261107_124812, 20261107_125130).**
  THE TOWERS' UNION IS SMOOTH: cv2StormGeom blends every tower's margin into `best` by `cv2SMax(.., 1500 m)` and mixes the
  chosen top / zeta / full by the same weight (it took the strongest alone: two heads at one height met in a crease where the
  profile switched, issue 233447's seam). THE HEAD FLARES over a band `1.5 x "Anvil thickness" + "Anvil hang"` under its top
  (600 m .. 0.45 of the tower) on s^2 (a trumpet), not over zeta 0.62..0.94 on a smoothstep. KNOCKOUTS at 171931 shot 4
  (reporter settings): the "slab" with the blue wall is the tower's FLARED HEAD (`cb_flare` 0.5 removes it), not the shield
  (`anvil` 0, `anvil_thick_km` 0.3, `anvil_hang_km` 0 leave it; the shield is the grey sheet above), and its blue "wall" is the
  flat underside seen from below; the band change does not visibly thin it at that view (open: the head's underside wants the
  plate's under-lobes, and its rim a taper). THE INSIDE OF A STORM (cloud_v2_march.comp): a ray whose first dense sample lies
  within 1-4 steps of the eye enters with `Tent = T e^20` (faded over the steps): the diffuse field's face leak hV is ~1 there,
  and on such rays (T < e^-14) the share of the Sun shadow volume's optical depth that is the sample's own cloud (its path to its
  own top along the Sun, capped by the volume's tau) reaches it as diffuse transmission 1 / (1 + 0.11 tau), not e^-tau,
  x the Sun's FLUX on the cloud's top: that expression is Eddington's thick-slab transmission (2 + 3 mu0) / (4 + 3 (1 - g) tau)
  at g = 0.85 and mu0 = 2/3, and the flux into the top is mu0 times it, so the diffused part is weighted by
  fMu = min(mu0 (2 + 3 mu0) 0.375, 1) (1 at mu0 >= 2/3: the daytime interiors below unchanged; 0.013 at +1 deg; between e^-tau
  and the full diffusion as e^-tau + (1/(1 + 0.11 tau) - e^-tau) fMu). Without it (wave 20261122 c20,
  issue_20261122_214014) a sea-level eye in the rain under a storm (the rain at the eye sets the inside rule) saw the whole
  underside at sunrise (+0.95 deg) lit at 12% of the full Sun, flat orange, through a Sun path of tau 63-72 (the Sun volume,
  measured at the base) / > 190 (a 50-m march of the field): view luminance 76 -> 41, at +15 min 107 -> 71 (the beige diffused
  Sun gone, sky light left), 10 min before and 88 min after within 3.4 levels; 128 registers before and after. Measured
  (mean RGB of the view, 1600x900): issue 124812 at 4.3 km inside a tower 0.1/0.2/0.5 -> 98/98/100 (black/navy -> grey);
  171931 trail inside the tower top at 11 km under the shield 54/80/122 -> 68/93/133 (still blue: the Sun is behind the
  ANVIL there, another cloud, which keeps Beer's law; the sky light at "Sky light gain" 2 with its hue kept dominates).
  NOT FOR RAIN BELOW A BASE (2026-11-24, issue_20261124_184831 "Odd highlights on bottom storm clouds", 12.58 N 102.30 E,
  144 m, a day storm base seen from inside its rain): rain alone under a base (`f.rain > 0 && f.hf <= 0`, the shafts and the
  scud in them) takes no own-cloud diffusion, the deck's shadow on it is Beer's law. With the eye in a shaft the rain keeps
  the eye-inside entry ("RAIN IS NOT THE CLOUD" marks it, it does not reset it), so every rain sample passed the T < e^-14
  gate, and its "own" share f.sigma x the column to the storm's top / mu reached the volume's whole tau wherever the rain was
  dense: those lumps took 1 / (1 + 0.11 tau) of the Sun (0.13 at tau 60), sharp-edged grainy white cauliflower patches on a
  dark base, the rain's density outline. Knockouts at shot 1: `-DCV2_SUN_REF` (brute-force Sun path, no diffusion) removes
  them; `-DCV2_RAIN_LIT_OFF` most of them; ground bounce, faint path, `rain_amount 0` (no rain, another view) not the cause.
  Splotch mask (pixels > 12 levels over the box's 30th percentile, 143k px) minus the base round it: +22.7 -> -4.7 levels
  (reference -3.7; the reporter's shot +22.2). Shot 2 (good base) 0.63 levels vs a 0.63 A-A floor; a sunlit storm from the
  side 2.37 vs 2.62, from 20 km above 0.35 vs 0.36. 128 registers; cloud march 15.84 -> 15.01 ms, GPU 21.57 -> 20.62 (shot 1,
  1920x1009, interleaved x3, +-0.8: no cost). Evidence `qa/waves/20261124/evidence/c02/`.
  Applied to every sample the own-cloud diffusion relit every shaded tower face (~4 levels over a storm view): gated to
  inside rays. The trail's "pop" (frames 170 / 198-200, 14% of pixels) is the eye passing into and out of the tower's top
  at -6 min/s, not an anvil spawning. 255 registers before and after (binary 548352 -> 549248 B); cloud march (RTX 3070 Ti,
  1600x900, interleaved x3, alone) 233447 11.83 -> 11.98 ms, 171931 shot 4 14.08 -> 14.12, orbit 125245 16.11 -> 16.39.
  ANVIL TIMING (Weather.cpp): a single cell's linger is "Anvil decay time" x 1 / 1.3 / 1.7 (air mass / multicell / supercell)
  x 0.75..1.25 (was decay / 35 min x 35 / 45 / 60 min x 1..2: up to ~3.4x the slider), its radius matures over the
  formation time itself (was min(formation, 0.7 x the feed span): every setting past ~40 min drew the same anvil); a line
  system's shield rise (0.9 of its ramp), trail growth and linger scale by formation / 60 min and decay / 70 min. Measured at
  233447's multicells (60 km overhead, 15-min captures): white area at +60 / +75 min 0.088 / 0.097 at formation 30 min,
  0.034 / 0.062 at 240; the storm's life 152 / 278 / 447 min at decay 30 / 120 / 240.
  **RAIN IS NOT THE CLOUD (2026-11-15, cluster c02 "sunsetedge", issue 20261114_234423 shots 3-4):** the eye-inside rule
  keys on the first dense sample, and under a raining deck that is the rain at the eye (rain alone below the base: f.rain 1,
  hf 0, sigma ~1e-5 /m). Tent then carried T / Tent = e^-20 through the shaft into the deck: every base a ray reached through
  UNBROKEN rain was shaded as the cloud's interior (hV ~1, no march away from the light -- `T > 0.1` fails -- and the Sun
  volume's own-cloud share diffused), every base reached through a gap in the rain as a face. The lit / shaded switch drew
  the rain region's outline on the overcast at sunset: a huge orange area bounded by long straight edges and steps (16.3 N
  91.5 W, ~1 km, Sun 0.75 deg; debug view cloudrad stepped, cloudtrans smooth). Identified by elimination: the edge stayed
  with `sun_volume 0`, `terrain_godrays 0`, `cdc_light 0`, `cdc_skip 0` (all at once too), a constant terrain lift and
  `base_lcl` / `base_regional` 0; it went with the key light (a `keyS` knockout) and a per-pixel dump of the first lit
  sample read T / Tent 0 inside, ~1 outside, with the same light-march depth. Now Tent set by rain alone is stored as
  `-2 - T` and the first cloud-body sample after it sets it afresh (a bool beside Tent took the march to 255 registers; the
  sign code keeps 128). Rain samples themselves are lit as before. Measured (RTX 3070 Ti, 1920x1009, the reporter's
  settings, interleaved x3): longest hard straight edge above the horizon strata (2-px step > 0.03, half-res) shot 3 253 ->
  155 px (the 155 is the horizon strata, present in both), shot 4 163 -> 73; a 120-m climb x 8 from shot 3 moves the
  crepuscular shadows smoothly (no blocks). Look elsewhere (adjacent captures, mean |d|): midday cumulus 0.26, towers in
  rain 0.89 (A-vs-A 1.07), anvil 111947 0.06. Cost: the deck's first optical depths behind the rain now take the light
  march and the far-side reads every other deck face takes (light steps +59%, far-side reads +115% at shot 3): cloud march
  19.7 -> 20.4 ms, GPU 29.3 -> 30.1 at shot 3, 28.1 -> 29.1 at shot 4 (spread +-0.2).
- **The unified volumetric composite (2026-10-26, branch perf-frames; the user: the plumes, smoke and tornadoes "feel entirely
  distinct in quality" and clip against rain, dust, smoke and clouds).** The dust list's Gaussians (launch plumes, flames,
  wildfire smoke, tornado funnels, haboob far field, Kessler dust and fireball trails) are still composited in cloud_march.comp
  at half resolution, but THROUGH the cloud by depth: the v2 march writes each ray's cloud **opacity profile**
  (`cv2Profile`, march binding 22 / composite binding 26, `cv2ProfileBuf`, one uvec2 per 2x2 block of the cloud grid, sized
  with the cloud targets: first contact, half opacity, last contact as log2-metre 16-bit codes, + the cloud's transmittance;
  written before the fog / dust march, so fog is not in it). The composite scales it to the RESOLVED cloud's opacity, splits
  each Gaussian's optical depth and light over its four depth segments (`dustSegW`: three erfs, skipped where the ray has no
  cloud) and composites front to back: in each segment the cloud's light there (its share of the resolved radiance) dimmed by
  the plumes in front and half the segment's own, the plumes' light by the cloud in front (its opacity at the segment's
  middle); legacy cirrus / aurora behind it all. Emissive light is dimmed by the cloud in front of it the same way (it was
  "front if nearer than the mean distance", else the old 3rd-power suppression). The S9 derivatives follow (`gBB` = the
  plumes' transmission over the cloud's light, `gBA` + the plumes' / emissive light x their mean opacity share). No profile
  this frame: the mean distance x (0.85, 1, 1.15). It replaced ONE front / behind blend over +-(15% + 150 m) of the cloud's
  mean distance: a funnel 3 km away in a rain shaft was hidden whole (the rain's mean distance in front), a plume inside a
  cloud was wholly in front or behind.
  **The profile's light centroid** (2026-11-11, issues 20261111_171327 / 171428): `cv2Profile` packs 12-bit depth codes
  (log2 m x 4094/27, 0.46% steps; x = first contact | half opacity << 12 | T x 254 << 24, y = last contact | the light's
  centroid << 12): the march sums luminance x depth over its lit samples (`ldA`). The cloud's light is dimmed by the plumes
  in front of that depth (each segment's plumes spread evenly over it), not by each opacity segment's share: with rain near
  the eye and bright cloud far behind, the near segment held the far cloud's light in front of a funnel. Plumes that are
  not smoke take a two-layer air split (weather.md "The air in front of a funnel").
  **Lit by the clouds** (plumes and smoke, not tornadoes: the CPU lights those through their storm's probed column): the Sun
  through `cv2StvT` at the Gaussian's lit point, the sky share through the deck above (`cv2VtUpCell` / `cv2VtUpH`) and the
  sunlight the deck scatters down (2 mu ((1/2 + 3/4 mu) Td - the direct), isotropic), below 16 km. Multiple scattering is
  per GAUSSIAN now (was of the whole stack along the ray, which the segments no longer sum). Not yet: the fog / dust march in
  the profile, the rain particles (post-TAA) against plumes, the plumes' sky light from the hemisphere tables (still the CPU's
  constant blue below 25 km) and their night x10 boost. Composite 128 registers. Cost (RTX 3070 Ti, user settings,
  interleaved x3): cloud bucket tornado / haboob / launch within noise .. +0.2 ms, a big wildfire's smoke +0.5 ms (each of
  the two lookups ~0.15). Scenes: `harness_runs/uv/` (u8 = the tornado in rain, `storms tornado dist_km=3 alt=60 el=12`).
- **AgX tonemap (2026-10-26, branch cloud-ms; sat_sky.frag `skyAgX`).** The sky pass tonemapped 1 - e^-x per channel
  ("Highlight roll-off" blends a longer shoulder): each channel saturates alone, so bright orange skews yellow and sunlit
  cloud flattens to paper white (where the physical multiple scattering puts it). AgX (Sobotka; Wrensch's polynomial
  fit): an inset gamut, a log2 curve over -12.5..+4 EV about mid grey (0.18 -> ~0.18, the exposure means what it did),
  then a look (power = contrast, saturation about the luminance) and display gamma back to linear for the sRGB
  swapchain. Not in SKY_LITE / SKY_ENV (`SKY_SUN_SHADOW` guard; the probes are HDR). Settings (Photometry > EXPOSURE AND
  MOON, slots 349-351, UBO `cv2.tone`): `clouds_v2.tonemap` 1 (0 = the old curve), `tonemap_saturation` 1.15,
  `tonemap_contrast` 1.15. With it the multiple scattering's physical level (`ms_diffuse_gain` 1.6) no longer clips lit
  cloud; a low Sun's disc stays a disc in its glow; a twilight band goes pinker (hue kept, not clipped to yellow).
  Post-tonemap terms (Milky Way, stars, the orbit grade) are unchanged.

- **User feedback round (2026-09-29, after the sprint):**
  **Lightning** toned down (glow x2, bolts x60 in `lightningCS`; were x5 / x150). **Bolts (review 4):** a
  FRACTAL tree built in one sequential pass per pixel (the main channel's random walk carried along, not
  re-summed per vertex): a branch from ~60% of the main vertices (6 segments, angling down and out,
  shrinking with height lost) and twigs off ~55% of branch vertices (4 segments); each segment
  (`boltSeg`) draws a core whose PEAK is capped (so an overexposed stroke keeps a pixel-ish width instead
  of swelling into round-capped tubes whose radius jumped along the channel) plus a faint halo, dimmed
  SMOOTHLY where it passes behind the cloud; a bounding test skips rays far from the tree. Default glow
  0.088 (the user's: at 1 the flash's cloud glow drowned the bolt). Cost ~0. **Red sprites** (easter
  egg, "Lightning sprites (chance)" `lightning_sprites` 0.05, slot 191, `misc2.x`): a ground stroke may
  set off a sprite ~75 km up (flash list kind 2, `spriteCS` in cloud_march.comp: a deep-red head,
  8-13 tendrils to ~40-50 km, each forking twice as it falls and spreading out (`spriteSeg`), the tips
  leaning violet, ~0.1 s; review 3 made it darker and branched — 5-8 unforked tendrils read as a comb); thunder and the harness skip/label it.
  **Cb columns**: "Cb fill" (`cb_fill` 0.5, slot 189, `column3.w`) — the share of lattice cells holding a
  tower at all (the user's sparsity ~0 put one in every cell: an even grid of columns); centres jitter
  over 0.15-0.85 of a cell (was 0.25-0.75), so the 2x2 search is exact to 0.65 cell and the 3x3 to 1.15
  (`limM` 0.62 / 1.12, cell >= reach / 1.12) — this MOVES every tower again; "Cb tower radius" reaches
  20 km. `cloud_v2_lightning.comp` applies the same fill and jitter. "Storm cumulus variation"
  (`cb_cumulus_variation` 0.3, slot 190, `column3.z`): the storm cumulus top varies +- that fraction by
  region (the cluster Perlin). **Motion**: WASD moves ~0.08 rad/s of arc (~510 km/s, boost ~3200 km/s),
  i.e. ~17 km a frame, so the history is useless and a frame is one march — whose IGN start jitter lined
  neighbouring rays' steps up into corduroy bands ("clouds lose all form"; a 550 m/s harness path shows
  nothing wrong). When the eye moves > 150 m in a frame (`misc2.z`) the march jitters from a 64x64
  void-and-cluster BLUE-NOISE tile (`makeBlueNoise64`, built at init, march binding 15, SSBO) + a golden
  step per frame, and the resolve blends toward a 3x3 tent of this frame's samples as the parallax passes
  6-24 px (or with no valid history). White noise was tried first: clumpier. Harness:
  harness_runs/motion2 (fastG = before, fastG4 = after, paths at the real walking speed).
- **Adaptive rate / dynamic sampling (2026-09-29, `cv2AdaptiveRate`, "Adaptive rate while moving (0/1)",
  key `adaptive_rate`, slot 192; default OFF since 2026-10-20 (the compiled defaults = High / Ultra; Low / Medium /
  Planetarium / Potato set it on, `applyGraphicsPreset`); "Adaptive parallax (px)" `adaptive_parallax_px` 1.6, slot 193,
  `misc2.w`; rate `misc.z` = 3):** where the march used to go full rate because the view moved, it runs the
  sparse grid (pass A, `cloud_v2_march.comp`) and marches at full rate only the 32x32 half-res tiles whose
  clouds show more than that parallax a frame (|eye delta| + the volumes' slide over last frame's resolved
  depth, march binding 16) or whose history comes from off screen (a pan's uncovered edge). A classify pass
  (`cloud_v2_tiles.comp`, one 16x16 workgroup per 32x32 tile, same set) lists them (`TileBuf`, binding 19:
  indirect args + tile list + flags, reset by fill/update each frame) and pass A returns on a listed tile; pass B (`cv2MarchPassBPipeline`, the same shader with
  spec constant 2 = 1, `vkCmdDispatchIndirect`, 4 workgroups per tile) marches them into `cv2FullImg` /
  `cv2FullDepthImg` (bindings 17/18) AND writes their sparse-grid samples, so the quarter grid stays
  complete; the resolve (bindings 6-8) takes a listed tile's pixels as fresh (`tileFull`, `freshAt`).
  Why tiles and two passes: skipping pixels inside a full-rate dispatch saves nothing (a warp costs its
  slowest lane). Not used without history, in fast flight (> 150 m a frame: full rate + blue noise) or
  with a workgroup size other than 16x16. **The vote was first inside the march, and it (together with a
  one-line `dbg != 11` exemption) flipped the march to ~224 registers: +19% at full rate** — it is its own
  pass for that reason, and debug view 11 reaches only the resolve (`fog2.z`; the march sees view 0). The
  off-screen test has NO margin: a pan uncovers ~2 half-res px a frame, and a 1% margin (~10 px) meant
  no edge tile ever voted. Measured at 128 registers (harness `path play` reports `gpu_ms_mean`): storm
  views flying / panning 20.2 -> 9.5 ms, 22.5 -> 7.9-10.6; light views ~equal — there the frame is set by
  the longest (horizon) rays, so sparse and full cost about the same (a still anvil view: 6.0 vs 6.2 ms).
  Images match full rate (mean |diff| < 1/255, <= 0.2% of pixels past 12, no tile seams at 8x). At 550 m/s
  nothing passes 1 px (the deck below is ~0.5-1 px). Debug view 11 tints the full-rate tiles red. Harness
  `state` reports the rate (`clouds_v2.rate`: sparse / full / half / adaptive).
- **Fog/dust/ice fog review (2026-09-29, the user's snapshots):** (review 2: the variation is GENTLE —
  regions 0.3-1 at ~500-1500 km, plumes 0.35-1 with a wide threshold; hard-edged regions x plumes read
  as distinct blobs; the ice fog's Antarctic term needs land, it covered the Southern Ocean) dust is patchy by REGION
  (`cv2DirNoise`, an analytic value noise on the direction at ~300-1000 km: a dust event covers a region,
  the next stays clear; the whole dry continent sat at one level) with a lower plume floor, and fades
  seen from above (x0.08 by 60 km of eye altitude since 2026-10-06, was x0.25 by 80 km: from orbit at night its
  city-lit glow drew soft tan blobs round desert and Mediterranean cities; mostly terrestrial). Its exponential height profile
  (and the ice fog's) is integrated EXACTLY over each march step (a sample at one height per step drew
  the step pattern as rings on the ground from 70 km), steps crowd at the far (ground) end when the eye
  is above the band, and the 150-km cap keeps the ground end from above. **Ice fog / diamond dust**
  ("Ice fog amount" `ice_fog_amount` 1, slot 204, `fog2.w`; "Ice fog density (1/m)" `ice_fog_density`
  0.0002, slot 205, `sunE.w`): over Antarctica, Greenland's high interior and the high Arctic's land
  under a clear sky, scale height 250 m, patchy; lit with the ice optics at a halo-rich habit (22/46
  degree halos, sundogs, parhelic circle, CZA) plus a sun pillar (`cv2PillarOptics`), Sun or Moon.
  Since 2026-10-30 (issue_20261030_204305) the ice mask is also multiplied by its own large-scale regions
  (`cv2DirNoise` at 6.64 and 10.86, x0.12..1, ~590-960 km): the ice fog is no longer one uniform film
  from orbit (the dust path has had regions since 2026-09-29; the ice branch did not). No eye-altitude
  fade, unlike the dust's x0.08 by 60 km: the effect is wanted at altitude; an open-ocean exclusion would
  need a sea-ice / shelf mask (the `1 - smoothstep(-80, -72, lat)` fallback exists because shelves read
  the sea's 0 m in the DEM).
  Knockout 2048 switches it off with the fog. Harness: observer lat=-78, `camera look sun`.
- **History weight moving** ("History weight moving" `history_weight_moving` 0.7, slot 203,
  `motion.y`): the resolve's new-sample weight once the view has parallax (from a quarter half-res
  pixel), with a variance clamp (mean +- 1.25 sd) in motion. "History weight" (0.05) stays the still
  view's: at 1 each pixel alternated between its own ray and its neighbours' estimate (a checkerboard
  flicker), and the fixed 0.35 ceiling in motion let small clouds ghost (user snapshot 4). How it moves
  is the user's to judge; a harness path over 150 m a frame is the fast-flight mode, not this.
  **The still weight is capped at 0.15** (slider and settings load, review 2): at 1.0 the user's clouds
  were a woven checker and deck tops showed "wood grain" (snapshots 4, 6); 0.3 still weaves visibly.
- **Fog + dust (2026-09-29, replaced v1's `fogMarchCS`, a global 1.4 km noise haze):** `cv2FogDust`
  (clouds_v2.glsl), driven by the weather cube. FOG over the SMOOTHED ground (`cv2Ground`, ~15 km), so
  valleys fill deeper and ridges stand out: radiation fog on clear-to-broken nights in valleys (ground
  below its ~80 km mean) and on low ground by the sea, burning off by ~12 deg of Sun; sea / advection fog
  on the coast and at sea under a stratiform regime, day or night; light mist in rain; patchy on the
  cluster field; its top undulates with the low shape noise (a flat sheet read as a painted plane). DUST
  over dry land (the map clear over ~80 km, not sea, not rain) in plumes on the coarse cluster field,
  falling off with height; tan albedo, forward phase, a diffuse multiple-scattering term (without it a
  dusty sky read as a grey veil). **Not part of `cv2Field`:** any addition to the main march loop — even an
  unused `CV2Field::dust` member — flipped the march to ~224 registers. They get a 20-step march of their
  own AFTER the clouds' (u^2 spacing through their band, cut at the scene depth and 150 km), lit cheaply
  (the key light at the band's middle x the map's cover overhead x the path to the fog's top; sky zenith;
  Moon and city light at night), composited by distance around the clouds' mean depth. Cost ~0 at the
  benchmark views; from above the band it is skipped where the cloud's T < 0.01 (2026-10-04: its 20 steps under
  opaque cloud were ~3 ms of an orbit storm view, user snap 1; image within run-to-run noise). Settings (section "Fog & dust", slots 194-199): `fog_amount` 0.6, `fog_depth_m` 250,
  `fog_density` 0.012, `dust_amount` 0.5, `dust_height_m` 1500, `dust_density` 0.00025. Knockout bit 2048
  (was "fog layer"; the Low / Planetarium / Potato presets set it) switches both off. Harness scenes:
  harness_runs/fogdust (Po valley at sunrise from 2.5 km is the reference look). Not yet: fog in the light
  march / ground shadow / beams, wind-driven dust storms (needs a wind field).
- **Light volume + godrays (2026-09-29; DELETED 2026-10-13 — `cloud_v2_lightvol.comp`, its image and pass are gone, march bindings 13/14 are the Sun / sky colour table; kept here for the reasoning):** `cloud_v2_lightvol.comp` bakes a
  camera-centred 128 x 128 x 32 R16F volume of sun transmittance (march set bindings 13 storage / 14
  sampled; +-"God ray range" `godray_range_km` 400 about the eye, sea level to 16 km, gnomonic columns; 4 of
  its 32 levels per frame, each voxel 16 growing steps toward the Sun, ~127 km) — the plan's phase-3 light
  volume, so far feeding only the godrays. "God rays" (`godrays`, 0 = off and no bake, slot 187; range slot
  188): for SKY pixels the march scales its output transmittance by the share of the ray's single-scattered
  airlight that lies in cloud shadow (16 samples + a 4-sample tail to the atmosphere's exit), so the
  composite dims the sky by it. Two first cuts failed: SUBTRACTING the shadowed airlight (negative radiance
  from the march's air model, which does not match the sky pass's) overshot to black under an anvil at
  sunset; scaling T on surface pixels darkened the sea, which already has its own cloud shadow. As it
  stands the effect is subtle (a low Sun's airlight comes mostly from beyond the volume) and unjudged —
  real shafts need a dedicated jittered sub-march over the volume's reach — NOT the sky pass's N_VIEW
  loop, whose ~10 km steps (100 km / viewSamplesMin) are far coarser than a shaft, and which would take
  `sat_sky.frag`'s 16th and last sampled-image slot besides. Ground shadows and beam shadowing
  could read the same volume later.
- **Soft ground contact (pass 10):** the march fades extinction over the last max(40 m, 3 pixel
  footprints) before the half-res scene depth: dense cloud meeting a slope ended on a hard,
  stair-stepped line.
- **Rain-only samples stand for four coarse steps** (2026-10-04, `rK`): each runs a light march whose steps evaluate
  the whole field (towers included). Under a snowing storm at night (user snapshot, Dushanbe, 2 km) the cloud march went
  40.6 -> 27.2 ms; in review 22's daytime storm 8.3 -> 6.8, a shaft's edge ~3 levels brighter. Tried: skipping the
  rain light march (-20 ms, but sunlight would reach shafts under thick cloud again), reusing it over 1.5-4 km of rain
  (222 registers).
- **Rain below a base has no light march, and its scud strides like rain** (2026-11-10, issue_20261110_181505 "FPS within
  storms", `CV2_RAIN_LIT` in cloud_v2_march.comp; `-D CV2_RAIN_LIT_OFF` = the old light march, the A/B). A sample with any
  rain share below the base (`f.rain > 0 && f.hf <= 0`: a shaft, and the fractus band in it, which until then took fine
  steps below a 0.2 rain share) stands for four coarse steps (`rainAlone`) and, lit by the Sun, reads only the sky probe
  (and the beams); its key light is the Sun transmittance volume read
  AT the sample (cv2StvT, lL = 0: the deck over it and the storm beyond), its optical depth toward the light
  `f.sigma x cv2.light.x`, its far side `f.sigma x 2 cv2.light.x` (uniform rain). Why it holds: the old "sunlight under thick
  cloud" objection predates the volume (2026-10-22). Measured in the base (CV2_EVAL_COUNT, per lit rain sample): the light
  march's optical depth was f.sigma x 8-38 km (it is the deck's, not the rain's), the far side's f.sigma x ~2 km, the probe
  250 m up ~29 x the sample's own density. Moonlit rain keeps the march (no Moon volume).
  ATTRIBUTION (81.5 S 26.2 E, 4.4 / 4.1 km, inside a snowing deck, rain_amount 3, the reporter's settings; RTX 3070 Ti, alone
  on the GPU, 3 interleaved reps): cloud bucket ~17-21 ms; rain 0 -> ~9-10 (`rain_amount 0`, or the field's rain alone off in
  the shader: the same); fractus 0 -2..-5; no light march at all -12; per ray ~11 kept rain-alone samples (every coarse
  sample of the ray) + ~2.3 scud samples (fractus, rain share <= 0.2, fine steps and a full light march), of ~11 lit samples
  a ray (1.5 with rain 0). Removing the rain-alone samples' shading and light alone saved only 0.5-4 ms, the scud alone
  2-3; both together -8 to -10 (a warp waits on its slowest lane: rays hold either). RESULT (cloud_march bucket, reps 2-3 of
  3, interleaved A B C, the app alone, 1600x900, 128 registers either way): shot 1 24.1 / 24.4 -> 14.6 / 14.5 ms (-40%),
  shot 2 19.5 / 19.4 -> 14.5 / 14.7 (-25%), issue_20261110_180734 shot 3 25.8 / 24.7 -> 14.5 / 14.5 (-42%); the shafts'
  light alone (threshold 0.2, no scud change) gave only -14 / -12 / -14%. From 400 km over the same storm 15.8 / 15.7 ->
  15.8 / 15.8; a rain-free cumulus view (180734 shot 2) 7.9 / 8.7 -> 8.7 / 8.2. Image (settled, vs the base; the base
  against itself 1.3 / 0.7 levels): mean |diff| 4.0 / 1.7 / 5.8 levels at shots 1 / 2 / 3, signed -3.7 / -0.7 / -3.5 (the
  rain a little darker: the uniform od over cv2.light.x), the shafts' and scud's shapes unchanged, slightly smoother.
  Motion (artifacts.py at shot 1, 1x / 1 min/s, a `snow_in` scenario): rev12 0 -> 0, grain 0.40 / 0.31 -> 0.22 / 0.23,
  lag16 0 -> 0, blkS2_lv 0.01 / -0.01 -> 0.08 / 0.05 levels, lagT_max 5.5 / 3.6 -> 4.8 / 6.7.
  Evidence: `qa/waves/20261110/evidence/rainperf/`.
- **Rain + optics** (2026-09-28, `.plans/ATMOS_OPTICS_AND_STORMS.md`): rain shafts are cv2FieldLow's
  below-base branch (`CV2Field.rain`; the shell floor is 0 m while Rain > 0); rain at the eye drives a
  streak overlay in cloud_march.comp (after the resolve, so it animates). Halos / sundogs / parhelic
  circle / circumzenithal arc (`cv2IceOptics`) and the bows (`cv2RainOptics`) are Snell's-law positions
  per colour channel added to the single-scatter phase of ice (`thin`) and rain samples, per RAY in the
  march, for the Sun or the Moon. Debug views 5 (rain optical depth) and 6 (rain at the eye, streak
  mask). Ice optics are gated per REGION by crystal habit (`cv2IceHabit`, evaluated at a ray's first ice
  sample): a 22 deg halo in ~1/3 of cirrus, sundogs less, the CZA/parhelic circle rarely, 46 deg very rarely.
- **Ice halos are PREDICTED from crystal geometry, not placed (2026-11-10, issue_20261110_180734 "Optics physics").**
  `cv2IceOptics(v, s, up, hab)` (include/cv2_optics.glsl) reads `assets/textures/ice_optics.rgba8`, a 244 x 277 x 43
  RGBA8 3D texture (11.6 MB, march binding 28, rain particles binding 6, `createCloudIceOptics`) that
  `tools/make_ice_optics.py` ray-traces through hexagonal ice prisms (Monte-Carlo geometric optics: Fresnel reflection,
  refraction, total internal reflection through the 8 faces, 2 M rays per population x elevation x colour channel at
  the ice indices R 1.3069 / G 1.3108 / B 1.3165, ~15 min on the CPU; shipped, not baked at start). Axes: x the
  scattering angle from the light (0..64 deg at 0.5 deg, then 64..180 at 1 deg), y the crystal POPULATION and the
  azimuth about the light from its zenith side (rows 0-1 random columns c/2a 2.5, 2-3 random compact 1.0, then 91
  rows of phi 0..180 at 2 deg for plates (c/2a 0.25, tilt sigma 1 deg), singly oriented columns (tilt 1.5 deg) and
  Parry-oriented columns (a prism face level, spin sigma 1 deg)), z the light's elevation over the crystals' local
  horizontal (0..20 at 1 deg, 22.5..60 at 2.5, 65..90 at 5). Texel = (P / 512)^(1/3), P the phase in cv2HG's isotropic = 1
  convention without the undeviated rays (0.25-0.29 of the geometric light goes straight through two parallel faces:
  the march's delta-scaled extinction carries it). The lookup is 3-5 trilinear fetches per ray (the Sun and the Moon
  each) at the ray's FIRST ice sample, the fog's midpoint and each particle, weighted by the habit: x random columns
  (and "Ice optics: column share" `ice_optics_columns` 0.5 of them singly oriented), y plates, z well-aligned
  crystals ("Ice optics: Parry share" `ice_optics_parry` 0.2 of them Parry), w compact random crystals; `CV2_IO_GAIN`
  0.25 puts the traced 22 deg halo peak (~16 x isotropic) where the approved analytic one sat (4): the RELATIVE
  strengths are the trace's (sundogs ~30 x the halo near the horizon, the 46 deg halo ~1/8 of it, fading with
  elevation as the plates' effective index grows). "Ice optics: traced crystal table" `ice_optics_table` 1 (0, or a
  missing asset, = the analytic lobes `cv2IceOpticsAnalytic`, kept as the A/B). What the table predicts and the tool's
  `--check` verifies against closed forms (all within one 0.5 deg texel): the 22.0 / 46 deg halos at the minimum
  deviations 21.6 / 21.9 / 22.3 and 45.1 / 45.9 / 47.2 deg (R/G/B); the sundog's distance 21.9 deg at the horizon,
  23.1 at 20 deg, 27.7 at 40, 32.5 at 50, gone past 61; the circumzenithal arc at asin(sqrt(n^2 - cos^2 e)) - e above
  the Sun, Sun below 32.2 deg only; the circumhorizon arc below 46-58 deg under the Sun, Sun above 57.8 only; the
  tangent arcs' tops 22 deg above / below, closing into the circumscribed halo above ~29 deg; the supralateral arc
  at ~46-48 deg above; the subsun at 2e below the Sun; the Parry arc above the upper tangent arc. The light's
  elevation is taken over the crystals' OWN vertical (`up` = the first ice sample's `CV2Pos.dirE` in ENU; the fog's
  `normalize(pm)`; `vec3(0,0,1)` at the eye for particles, snow and beams): from orbit the sample's horizontal is
  degrees from the eye's. A light below that horizontal (twilight cirrus lit from under) is the mirror pattern
  (e -> -e, phi -> 180 - phi). FROM ABOVE THE LAYER the physics says, and the table draws: the circular halos'
  lower halves (random crystals scatter the same in every direction: aircraft photograph the 22 deg ring on cloud
  decks below), the subsun, subparhelia and subparhelic circle (plate reflections at -e), NO sundogs, parhelic
  circle, CZA or tangent arcs below the horizon (those leave plates / columns upward only). The sun pillar stays
  analytic (`cv2PillarOptics`: wobbling plates, tilts 5-15 deg, a population the table does not carry). Iridescence
  and coronae are diffraction by droplets / young ice crystals (a size-distribution effect, Mie): the droplet table
  (`cv2MieTex`, `make_mie_lut.py`) carries the corona and the cloudbow for liquid cloud; there is no ice-crystal
  corona (small-crystal diffraction) in either table. Cost (2026-11-10, RTX 3070 Ti, 1600x900, the GPU shared with a
  second agent's app so absolute numbers are inflated): the base march SPV against the table one interleaved 3 reps
  per view, cloud march 20.1 -> 19.2 ms at the diamond-dust view (180734 shot 2) and 25.0 -> 25.8 ms at the orbit
  cirrus view (shot 1), both inside the rep spread (+-1.7..3.7 ms); 128 registers and the same local memory in both,
  the binary 512640 -> 543488 bytes (the table path inlined at five call sites beside the kept analytic one). The
  table's own lookups are 3-5 trilinear fetches per ray per light, once per ray.
  **The subsun and subparhelia are vertical streaks, and that is the physics** (issue_20261111_164656 "Weird optic",
  11.9 km above a deck, the Sun ~7 deg up: three vertical streaks under the Sun and the sundogs). They are reflections
  off the plates' basal faces (the subsun externally, the subparhelia inside the crystal between two prism faces), so
  a plate tilted by t moves the ray 2t in elevation and only ~2t sin e in azimuth: at a low Sun the plates' 1-deg
  wobble spreads them almost purely vertically, and the lobe peaks far above the table's clip (~1000 x isotropic for
  the subsun at e = 7: P >= 128 over ~9-10 deg of elevation in the trace). What was wrong was the LAYERS: the subsun
  sits 2e below the Sun, so between two layers 2.5 deg apart the trilinear blend drew two lobes 5 deg apart, one
  streak up to ~40% longer (P >= 128: 13.9 deg at e = 6 against 9.4-9.9 on a layer; P >= 32: 15.9 against 11.9), the
  length pulsing as the Sun rose through the layers. Below 20 deg the layers are now 1 deg (43 layers, +3.2 MB): the
  same extents 9.4-10.4 deg at every elevation. The layers they share with the old table differ by the Monte-Carlo
  noise only (|byte| mean 0.4, p99 4): the halos and sundogs are unchanged. At the report's view (the Sun near the
  7.5-deg layer, so the old blend was mostly one layer) the subsun's half-peak length went 86 -> 80 px; the analytic
  lobes (`ice_optics_table 0`) draw no subsun at all, which is how the three streaks were identified as the table's
  plate population. Cost: the same fetches (cloud march 29.6 ms both, 3 interleaved reps at the view).
  The sun path to every cloud sample is the Chapman column (`sunTransmit`, include/atmosphere.glsl) plus
  ozone: a 12-step midpoint rule along a grazing path misses the tangent point's dense air.
- **Tonemap controls** (Photometry tab, EXPOSURE AND MOON section since 2026-10-06 — they were deep in the Clouds
  tab's lighting section; slots 158-160/163 and the keys unchanged; `clouds_v2.exposure_ev / highlight_rolloff /
  white_balance / auto_exposure`, UBO `exposureScale / highlightRolloff / whiteBalance`, the old cloudsV2
  pads): **one GLOBAL exposure** (`globalExposureEV()` = Exposure (EV) + the metered auto offset) scales the
  sky's radiance, the point sources (the point style's ref/limit magnitudes shift by `exposureGainMag()`,
  like the zoom gain) and the Milky Way / zodiacal light; `skyExposure()` mirrors it. **Auto exposure**
  meters the displayed frame WITHOUT the UI (`recordExposureMeter` from the pre-UI hook `recordPreUiCopy`: the
  central 60% blitted to 64x36, read next frame in `readExposureMeter`), steps toward a linear mean of 0.32 and harder when > 4% clips, only DARKENS (to
  -3 EV x "Auto exposure (day)") and only by day. Harness `state` reports it under `exposure`.
  - **The meter must not see the UI (2026-11-06, issue_20261105_181849 "Cloud bottoms too bright").** Metered after the
    UI, the Settings window's dark panel over the metered centre lowered the mean, and the meter (which only darkens)
    darkened less: at the report's view -1.20 EV with the Settings open against -1.72 closed (that run at
    `droplet_ms_gain` 2.27), the whole frame +0.52 EV (x1.43) while the user tuned the clouds, easing in over ~1.6 s
    whenever a window opened (the reporter's shot was metered at -1.09, ours closed at the user's settings -1.61).
    Every frame the meter runs, App now ends the main pass after recordDraw (the video / settle-probe hook) and the UI
    draws in the load pass. With the fix, user settings: -1.62 open, -1.61 closed (closed unchanged). The "first frames after a reset are dark, then it converges
    bright" half of the report is not a temporal bias: with exposure locked (-3.5 EV, near-linear) the cloud base's mean
    at frames 2, 3, 10, 60, 300 after a history reset is within 1-2% of each other (frame 1 alone -14%: the first
    frame's sparse samples; noisy speckle also reads darker through the tonemap's curve). Knockouts that would show a
    bright-biased (Jensen) light estimate went the other way: the light march's jitter held at 0.5 lit the base +12%,
    24 light steps +12% (region means at -1.6 EV fixed). So the base-brightness note above (path-traced reference,
    issue_20261104_180745) stands. Highlight
  roll-off blends the tonemap toward 1 - 1/(1 + x + x^2/2) (same toe, long shoulder); White balance adapts
  to the low Sun's colour (a low Sun is yellow; without it every cloud read beige).
  - **White balance's reference sunlight is the Sun 2 km over sea level under the eye, not at the eye (2026-11-05,
    light2; `cloud.wbRef`, sat_sky.frag + the rain particles' copy in cloud_v2_lightning.comp).** The user: "at low sun
    angles most clouds pick up this off-yellow ... clouds should stay whiter for longer ... from the top a sea of
    off-yellow red clouds". Measured first, nothing in the cloud lighting was wrong: the Sun table's transmittance to a
    sample is the sample's own height and path (Chapman + ozone; `qa/waves/20261105/evidence/light2/sun_trans_light2.py`
    against a brute-force spherical integral: equal to 3 digits at 0-14 km, Sun 2-45 deg), Mie is negligible above 2 km
    (H_M 1200), ozone takes ~20% of the green at 2-5 deg (magenta, not yellow). The display was: the reference was the
    sunlight AT THE EYE, which swings with a kilometre of the eye's height near sunset, so it was faded out from 11.5 deg
    of Sun to 1 deg, exactly where the light turns yellow (at 5 deg its weight was 0.19 x 0.6), and from an aircraft the
    Sun at the eye is nearly white, so a sea of cloud below was not adapted at all. Now the reference height is fixed
    (it blends back to the eye's from 60 to 200 km, where the frame spans the terminator) and the adaptation holds to
    "White balance holds to" (`clouds_v2.white_balance_hold_deg` 6, slot 513; off at ~1 deg, so the last degrees keep
    their orange). 2 km, not sea level: the reference takes the sky's Rayleigh while the clouds take "Cloud sunlight
    Rayleigh" (0.65 in the user's settings), so a sea-level reference over-corrected high cloud (a 10-km deck lit b/r
    1.64 at 10 deg, lavender from 18 km; 1.45 at 2 km). "White balance from the eye" (`white_balance_at_eye`, slot 512)
    1 + hold 11.5 = the old behaviour. Lit-face colour (blue / red of the sunlight on a 2 km cloud after the adaptation
    at the user's 0.6, from the ground): Sun 3 deg 0.25 -> 0.30, 5 deg 0.48 -> 0.70, 6 deg 0.60 -> 0.85, 8 deg 0.85 ->
    0.96, 10 deg 1.06 -> 0.98, 20 deg 1.08 -> 1.01, 45 deg 1.05 -> 1.01 (from the ground the old over-corrected a
    little: the eye's Sun is yellower than the clouds').
  - **Where the grey and the off-yellow come from (the same views, term probes = march variants writing one term x0.1
    as the sample's radiance, decoded from `debugview cloudrad`, on opaque cloud; `probe_terms_light2.satcmd`,
    `terms_light2.py`).** Darwin cumulus from the ground, Sun 5 deg behind the eye: scene-linear lit / shaded 23.6 : 1,
    blue / red lit 0.33 (saturated gold), shaded 0.47. Lit faces are 96% the diffuse field; the shaded faces 47% diffuse
    field (the Sun's orange, b/r 0.18), 23% the upper sky (b/r 0.86: the clear hemisphere is b/r 1.6-2.0, the deck term's
    diffuse sunlight warms it), 25% the lower hemisphere (b/r 0.53: the haze below lit by the low Sun). So lit and shaded
    faces have nearly the SAME hue in the scene; on screen (AgX, contrast 1.15) the lit faces come out cream (display b/r
    0.69-0.73, the tonemap's path to white) and the mid-tones khaki (sRGB ~178 171 155), contrast 3.1-3.4 : 1. The
    reference photos (`refs/cb_*`): lit b/r 0.18-0.43, shaded ~1.9, contrast 5-8 (33 with lightning). The adaptation
    separates the hues the way an eye does at sunset (the lit faces whiter, the sky-lit parts bluer: the shaded tenth's
    display b/r 1.29 -> 1.60 at 5 deg); the contrast is the tonemap's (see "Cloud contrast": AgX contrast 1.35 is the
    third column of the evidence sheets, a look choice). The sky's light at 2 km by halves (`sky_halves_light2.py`, a
    numpy port of the bake): the anti-Sun half is 0.92-0.94 of the hemisphere in luminance and only ~5% bluer at 2-45 deg,
    so splitting it would not change the shaded faces' hue.
  - **The display look: "AgX range" and the meter's target (2026-11-05, light3; `qa/waves/20261105/evidence/light3/`).**
    The grey was mostly auto exposure: by day the meter (`readExposureMeter`) holds the displayed frame's linear mean at
    its target, and a frame of blue sky and white cloud is brighter than 0.32, so it stopped down -1.0 to -2.4 EV (Darwin
    from the ground and from 14 km, Sun 5-45 deg; `state` -> `exposure.auto_ev`), and lit cloud sat about 1 EV over mid
    grey, in AgX's flat middle, never near its shoulder (display lit Y 0.67-0.74, sRGB ~220). And AgX spans 16.5 EV, a
    camera's whole latitude, so the 4.5 EV between a lit and a shaded face is a small slope. Two controls, both
    post-process: "AgX range" (`clouds_v2.tonemap_range`, slot 536, `cv2.tone.w`; the planet discs' copy takes it in
    `pd.tone.x`) scales the scene's log contrast about mid grey before the curve; BELOW mid grey the extra contrast
    saturates 1.5 EV down (`1.5 tanh(d / 1.5)`, the curve stays smooth: at 1.4x everywhere the ground at a low Sun went
    black; a 2.5-EV knee still took a low Sun's ground nearly to black). "Auto exposure target" (`clouds_v2.auto_exposure_target`, slot 538; was the constant 0.32) is the meter's
    frame mean (below 100 km; the orbit spot meter keeps its 0.47). Defaults since 2026-12-27 (the owner's choice from a sheet): target 0.40, range
    1.4, density 1.0. At 0.60 / 0.95 / 0.5 a large cumulus' base had 0.30 of its lit side's light in the scene and 0.65 on screen; smaller
    ones were too thin for a dark base (17 clouds, median base / lit: scene 0.62 -> 0.45, screen 0.88 -> 0.74). Contrast (a power on the display curve, about 0, not
    mid grey) darkens everything, lit faces included: "punchy" (contrast 1.35, saturation 1.4) took the ratio 3.6 -> 5.2
    but lit Y 0.71 -> 0.61, i.e. greyer. Measured on opaque cloud pixels (mask = `debugview cloudalpha` r; lit / shaded =
    the brightest / darkest tenth, `cstat_light3.py`), Darwin cumulus from the ground at Sun 5 deg, auto exposure settled
    (90 frames): before lit Y 0.67, lit / shaded 4.0, shaded b/r 1.47; range 1.4 + saturation 1.35: 0.81, 6.1; + target
    0.40: 0.84, 5.2; + "Multi-scatter side escape" 0.30: 0.84, 5.6, shaded b/r 1.66 (a 2.5-EV knee; with the 1.5-EV one
    as built: 0.69 / 3.7 / 1.45 -> 0.85 / 5.2 / 1.61; from 18 km over the Congo anvils, Sun 45 deg: 0.57 / 3.4 -> 0.72 /
    4.7; frame time unchanged within noise, sky pass 7.21 vs 7.05 ms contended). Defaults since: range 1.4,
    saturation 1.35, contrast 1.15, target 0.40. What it costs: at a 2-deg Sun from 14 km the lit tops reach the shoulder
    (lit Y 0.98) and lose a little gold (b/r 0.85 -> 0.93).
  - **The auto exposure protects the whites (2026-12-27, `clouds_v2.highlight_protect`, json only, 0..1, default 1).** The mean says
    nothing about a bright part: with target 0.40 / range 1.4 and Exposure 0.95 a 3-deg Sun over Darwin had 12% of the frame
    pure white (every channel > 0.95 linear) and the terminator from 420 km 13%, at +0.95 EV with no auto exposure at all (the
    black of space keeps the mean low, and the orbit spot meter is only 13% in at that height). So `readExposureMeter` has a second
    want, and the darker of the two holds. The meter's one blit has a second region: the WHOLE frame into rows 36-71 of the
    same small image (no new pass; the mean and `phoneGroundCheck` still read the central 60% in rows 0-35).
    `meterHighlightErr`: each cell's darkest channel, a 3x3 erosion (a white thing narrower than ~3 of 64 cells is none: lamps,
    glints, stars, flames), the Sun's 3 deg and the drawn models' discs left out, and the level 1% of the cells exceed is brought to
    0.89. The display curve is a sigmoid, so the error in stops is the difference in log2(v / (1 - v)) / 1.35 (measured slope).
    Gate: the Sun over -1 deg (off by -6) or the eye over 20-100 km; at night on the ground it is off. Floor -4 EV (-5 from
    space), and never under 0.35 of the target on what is lit.
    No pumping: the want has its own easing, down in 0.8 s, up in 8 s and only for whites more than 0.2 EV under the level. At 60x cloud
    racing past a low Sun drops the level from 0.9 to 0.3 for a second at a time: with the usual 1.6 s up the exposure
    reversed 9 times by more than 0.1 EV over a sunset; now once (2 without the protection). A view turned away by more than its
    field of view lets go at 1.6 s (`meterHiDir_`). Measured off -> on at Exposure 0.95, 1600x900: sunset -1.14 -> -2.43 EV, white
    12.0 -> 0.5%; terminator +0.95 -> -0.06, 13.2 -> 1.0% (16 -> 4% over sRGB 242: a pale core stays); orbit by day, clear day,
    desert, three cumulus views, two cities at night, the Milky Way, a launch, a satellite close by: within 0.01 EV. At Exposure 0
    the sunset moves by -0.35, the terminator by -0.06, the rest by 0. Auto exposure off, `exposure hold` and photo mode's
    sensor (its own exposure) never see it; HQ photos and videos use the player's meter, so they do. `state` ->
    `exposure.hi_level`, `hi_want`.
  - **The white balance's illuminant is the clouds' sunlight (light3, `cloud.wbRef.y`).** The reference took the sky's
    Rayleigh (0.98 in the user's settings) and no ozone, while the Sun table that lights the clouds takes "Cloud sunlight
    Rayleigh" (0.65) and the ozone (`cloud_v2_sunlut.comp` sunTransmit), so the reference was yellower than the light it
    divided out: high cloud read lavender from above. Now `BETA_R_BASE x wbRef.y` + `atmOzoneTau` (sat_sky.frag and the
    rain particles' copy); "White balance from cloud sunlight" (`clouds_v2.white_balance_cloud_sun`, slot 537) 0 = before.
    Congo anvils from 18 km, Sun 10 deg, lit b/r 1.21 -> 1.12 (the Sun behind: 1.28 -> 1.17); Sun 5 deg 1.12 -> 1.08 (behind: 1.17 -> 1.13). Still
    over 1: the anvil tops (12+ km) are lit by a whiter Sun than the 2-km reference, and the sky light on them is blue.
    Not in SKY_LITE (its SPIR-V was 92 bytes under budget).
  - **The white balance's divisor is limited along the sunlight's own colour** (2026-11-10, issue_20261109_185137 "why do
    clouds and lighting get green here"; `cv2WbLimit`, atmosphere.glsl, used by sat_sky.frag and the rain particles'
    copy). Its channels were clamped to 0.4 .. 2.5 one by one: with the Sun 2-3 deg up the reference is ~(1.9, 0.83,
    0.10), so blue lost most of its correction while red and green kept theirs, and every light that is not the sunlight
    itself (the sky's ambient, the multiply-scattered light in a cloud) came out green-yellow. Now every channel's log is
    scaled by one factor so the largest stays within ln 2.5 (the correction stays on the illuminant's axis). Attribution
    on the report (Sun 2.4 deg, 1.7 km, the reporter's white balance 0.6 from the eye, cloud sunlight 0, saturation 1.4,
    Kp 11), mean CIELAB a / b of the deck: as replayed -4.4 / +9.5 (the shot -4.4 / +9.5); Kp 0, airglow 0, saturation 1:
    -4.3 / -4.3 / -3.2 (not them); white balance from cloud sunlight 1: -0.7; white balance 0: +7.1 / +27 (orange).
    After: +4.8 / +12.3 (warm). Same place, Sun 4 deg: -1.6 -> +2.4; 8 deg (no channel past the limit): unchanged. Full
    sky shader only (`#ifdef SKY_SUN_SHADOW`; SKY_LITE keeps the per-channel clamp, its SPIR-V budget).
  - **Multi-scatter "edge definition" (light3, probes only).** The diffuse field (cv2DiffuseField) at optical depth tau
    toward the Sun peaks at t = (1 - g^2) tau ~1 and is nearly flat to t ~5 (I0 = 5 - 2/3 C1 - (1 - g') C1 t - 3 e^-t):
    a crevice 11 optical depths behind a lit lobe takes ~the same diffuse light as the lit face (estimate at the user's
    gains: lit 2.3 vs crevice 1.95 in key-light units), so lobes separate only by their single scattering and low orders.
    A gap-aware slab cannot be read off the light march: its steps are ~1.1 km (equal steps, 2026-10-14), far coarser
    than a lobe. The lever that exists is "Multi-scatter side escape" (`ms_side_escape`, e^-k t): 0.18 (the user's) ->
    0.30 darkens and blues the shaded faces (Darwin ground Sun 5 deg: shaded Y 0.135 -> 0.116, b/r 1.47 -> 1.60; Sun
    behind: 1.63 -> 2.08) and leaves lit faces within 2%. A backlit storm base (Amazon, Sun 20 deg) shows a silver rim
    already (the droplet phase's forward peak at exp(-od) + the low orders); a lower "droplet_ms_gain" only darkened all.
- **The Earth from space vs the Artemis II photographs (2026-09-30, `harness_runs/artemis_ref/`, Wikimedia
  Commons JPGs).** Measured: in the photos sunlit cloud is ~10x the open sea in linear light; the sim showed
  ~2.5x (a sky-cyan sea under a milky veil). The raw sea surface was right (debug view 43: navy); the cause
  was exposure + tonemap. (1) **Auto exposure spot-meters the lit Earth from altitude** (`readExposureMeter`,
  100 -> 1500 km ramp): the mean over pixels brighter than 0.08 (the whole-frame mean counted black space, so
  a small bright Earth never darkened) toward 0.42 (the photos' lit-Earth mean in the meter's units), clip
  counted against the lit pixels, down to -5 EV, gated by lit Earth in view instead of the Sun at the
  observer's nadir (the night-side crescent blew out). (2) **Orbit colour grade** after the tonemap
  (`sat_sky.frag`, `cloud.taaJitter.z` = "Orbit colour grade" x a 30 -> 300 km ramp, slot 219, key
  `clouds.orbit_grade`): y = 1.16 x^2.2 display-linear (fitted to the photos' values) + 30% desaturation.
  **Only on the sunlit Earth** (review 11): weighted per pixel by the Sun at the surface point (the tangent point for
  a ray that misses), over -6 .. +3 deg; on the night side its x^2.2 crushed city light, moonlit cloud, airglow and
  aurora ~10x (the night side from orbit read nearly black).
  The Mie and Rayleigh gains had NO effect on the veil from 70,000 km — do not chase it there.
- **Rainbows are done** (user-approved 2026-09-28): they show at storms on the terminator (low Sun behind
  the observer); a harness run that does not frame one is a location problem, not a render one.
- **Target A's alpha is a signed distance in KILOMETRES** (`include/cloud_occlusion.glsl`): >= 0 opaque
  cloud, < 0 the mean distance of translucent cloud. In metres an RGBA16F alpha was +inf past 65.5 km, so
  from orbit clouds dimmed every satellite in front of them. Point sources use `cloudPointVisibility()`.
  **A texel with no cloud but a plume / emissive light carries that light's distance, FLAGGED** (2026-10-20): the
  half float's lowest mantissa bit (`cloudAlphaFlag` / `cloudAlphaIsEmit`, cloud_occlusion.glsl; cloud_march.comp
  clears it on every real cloud distance, 1/1024 of the distance). Gathered texels are exact, so the bit survives;
  a filtered read is not a flag. Anything treating the alpha as "a cloud is there" must skip flagged texels (the
  engine-light and lightning passes in lightning.frag do).
- `sat_sky.frag` upsamples the half-res clouds joint-bilaterally where a surface edge crosses the half-res
  grid (the ridge/cloud stair-steps).
  **The resolved OPAQUE distance on the sparse grid is a vote of the own-class 3x3 new samples, with hysteresis in a
  still view** (cloud_v2_resolve.comp, before the distance history; 2026-12-14, wave 20261214 c02,
  issue_20261213_205219 "pixelation in rain near city lights"). A pixel's `outDepth.y` had been its block's one sample's
  (the sample moves through the K x K block every frame, 3 x 3 in a still view) with a still history only while that
  sample found opaque cloud. Where heavy rain turns opaque at about the distance of the ground behind it (a far, flat
  city skyline from 1.2 km), the whole block flipped with the sample's phase between "the ground is behind opaque rain"
  and "in front of it": square blocks of unhazed city came and went along the skyline, every 2-3 frames. Now y is the
  mean opaque distance when at least half the own-class samples of the 3x3 are opaque (a still view keeps its state
  until the share crosses 0.3 / 0.7). At the report's view, 12 captures 2 frames apart: pixels above the skyline
  brighter than the sky by 10 levels 81-479 a frame shipped (temporal sd in the strip 4.0-4.5), 143-164 fixed (0.3);
  a near ridge by day and a cumulus view within the A-vs-A floor; cloud_march +0.05 ms. Ruled out first (each 12
  frames): the joint-bilateral upsample below (off, threshold fixed, smooth gate), the colour history (clamp, age,
  spike release, `cls`), the sky TAA, the terrain raster; `full_rate_above_km 0` is not full rate (it is the orbit
  block, 4 x 4). Single frames mislead here: compare a dozen.
  **Dark caps on far night clouds (issue_20261213_204920) are not the upsample** (no variant of it changes them):
  they are set by how much of the city glow in front of the cloud (`cityGlowFront`) is drawn; the clear sky beside the
  cloud carries the whole path's glow. The front glow ramps in over 3-25 km of cloud distance at low altitude (40-150 km
  from 20 km up). It was 12-65 km: the report's clouds sit at ~35 km (`debugview cloudairsplit`), where that gave ~40%
  of it, cap 38 / body 43-48 / sky 60+; with 3-25 km the cap is 52-54 (body 57), and the moving-vs-settled distance in
  the horizon band falls from 0.85 to 0.59. The price, accepted by the user (2026-12-15): night clouds near a city are
  hazier and lower in contrast.
- **Passes** (inside the `cloud_march` timestamp bucket, `recordCloudsV2`): `cloud_v2_march.comp` (three shaders since
  2026-12-22: "The staged march")
  marches one pixel per 2x2 half-res block per frame; `cloud_v2_resolve.comp` reprojects history
  (exact: rotation about a known eye + the eye's ECEF delta), clamps, and blends at `look2.w` (0.1)
  rising to 0.35 with reprojection motion; the clamp box WIDENS for a still view (a tight box against
  the quarter-grid neighbours made blocky 2x2 squares in far cloud); the result is copied to history
  and cloud_march.comp composites it. **Full rate from altitude** (`misc.z`, `cv2FullRateNow`, above
  `full_rate_above_km` = 30): every half-res pixel is marched every frame — from orbit the sparse
  march's history is invalidated by motion and the fallback was a 1/8-resolution upsample (the
  "pixelated mess" from space). The march targets are half-res sized for this; sparse frames fill
  their quarter-size top-left. Riding the ISS at 1x is clean (harness_runs/cloud_v2_o). sat_sky.frag skips flat layer 0 (unless the march is knocked out, bit 32768) and the
  3x3 cloud blur.
- **Jitter per VISIT, not per frame**: a sparse pixel is marched every 4th frame, and 4 x 0.618
  stepped its golden-ratio offset by ~0.47 per visit, so each pixel of a 2x2 block kept its own two
  clusters of offsets and its own bias — far clouds (long steps) showed 2x2 squares.
- **The march**: steps grow with distance FROM THE SHELL ENTRY (and the max distance is measured from
  there — from orbit the Earth is further than the limit); the switch from coarse to fine steps lands
  on a jittered lattice (without it a flat deck top drew contour rings around the nadir). When the back-up
  to the fine lattice passes the segment start it restarts JITTERED there: clamped to the start itself,
  every ray from inside a cloud or rain stepped one lattice from the eye (contour rings of the cloud base
  looking up through rain, review 3). A ray that runs out of budget (`misc.x`,
  presets 160-640) is FILLED with the path's mean extinction and the cloud's mean colour, not left
  transparent (that was the horizon "seeing through" the clouds).
- **FIXED (2026-12-06): one-frame white/golden cloud flashes (and black `7×7` NaN halos) across the globe** (`issue_20261124_190819`, `issue_20261206_120756`, `issue_20261206_151438`, `issue_20261206_160320`):
  - **Root cause (`shaders/include/beam_vol.glsl` `bvInBox`):** The beam light volume keeps up to `kBvSites = 4` site slots (`bvSlotTarget[k]`), preserving each slot's index so an empty slot (`bvSites[s].o.w == 0`, zeroed axes `ax = ay = az = 0`) can precede an occupied higher slot (`s < bvSiteCount`). Every other consumer (`cloud_v2_beamvol.comp` `kMode 3/4`, `cloud_refl.comp`, `sat_sky.frag` `bvGroundLight`) checked `o.w < 0.5`, **except `bvInBox()`**. With zeroed axes, `bvInBox` computed `L = (0, 0, 0)` and returned `true` for **every cloud sample on Earth**. Because `L.z = 0` sits in even z-block `bz = 2` (`(0 - (-2500)) / 281.25 = 8.89`) and `cloud_v2_beamvol.comp` `kMode 2` (GATHER) only updates half the z-blocks per frame (`bz = ... + (bvFrame & 1)`), whenever a lower slot vacated on an **odd `bvFrame`**, `bz = 2` kept the vacated site's full center irradiance (`t.x >> 0`) for 1 frame. `beamGather()` then summed `dS = 0` and passed `dirS = normalize(vec3(0.0)) = NaN` into `beamFinish()`: IEEE `max(NaN, 0.15)` / `bvAirTint(clamp(NaN, ...))` clamped to horizon sunset tint (flooding every cloud on Earth with Rayleigh-reddened golden/white beam light, `R >> G >> B`), while `NaN`-propagating branches poisoned `cloud_v2_resolve.comp`'s `7×7` box into black squares (and `uK = 1` still-orbit mode froze the single-frame spike in `histColorTex` for 3–5+ s). That explains every mystery across all four reports: why it started on 2026-11-24 (the day `cloud_v2_beamvol.comp` landed), why it hit only night-side clouds (`1 - dayness`), why 57/59 reproduced flashes landed on one `mod 2` frame parity (`bvFrame & 1`), why time-scrubbing / altitude sweeps / stargazing triggered it as Reflect Orbital sites rotated out of the top-8 list, why `clouds_v2.beam_volume 0` wiped `bvSlotTarget` and killed it, and why unrelated toggles (`plume_bricks`, `lightning`, `shaders reload`) intermittently hid it by shifting `bvFrame` parity on the vacate frame.
  - **Fix:**
    1. `shaders/include/beam_vol.glsl`: `bvInBox()` now returns `false` immediately when `bvSites[s].o.w < 0.5`.
    2. `shaders/cloud_v2_march.comp` (`beamGather`) and `shaders/cloud_refl.comp`: guard `dot(dS, dS) > 1e-20` before `normalize(dS)` so zero direction vectors can never emit `NaN`.
    3. `shaders/cloud_v2_beamvol.comp` (`kMode 2`) and `src/simulations/SatelliteSimCloudsV2.cpp`: when `cv2BvFullBakeNow` (`bvPad0 != 0`, slot handover), dispatch all `kBvNZ / 4` z-blocks instead of half so a newly assigned slot never carries 1 frame of the previous site's irradiance in alternate z-blocks.
    4. `shaders/cloud_v2_resolve.comp` (defensive): `cv2Sanitize()` guards every `newColorTex`/`fullColorTex` fetch and `sampleHistory()` against non-finite / `>4096` values, and still-mode `uK` releases (`0`) if `hist > 4 * rMx + 0.05`.
  - **Verification (`harness_runs/verify_flash_fix`, 1,904 frames at `1920×1009`):** `issue_20261206_160320` `s12_trail` 600f: `4 -> 0` flashes (`max_d 2.03`); `s11_fwd5m` 501f: `2 -> 0` flashes (`max_d 0.21`); `s12_1h` 501f: `5 -> 0` flashes (frame 237 dead-night mean `103.9 -> 5.3`); post-`+10h` `debugview cloudrad` 151f: `11+ -> 0` flashes (frame 38 mean `159.6 -> 78.0`); normal post-`+10h` 151f: `11+ -> 0` flashes. `SKY_LITE` 209/225 KB; all modified SPVs pass `spirv-val`.
- **Backlit cloud near the Sun in a still, zoomed view: the release is a ceiling, a sample's deposit is limited, and
  what is left is the lighting's own sampling noise (2026-12-16, issue_20261215_192512 "Horizon crispness sunset";
  `cloud_v2_resolve.comp` `relThr` / `CV2_SPIKE_CEIL`, `CV2_STILL_FIREFLY`).** The view: 8.4 km up, Sun at -3.7 deg,
  fields of 6.1 and 1.2 deg at 1.7-2.2 deg from the Sun, cloud 300+ km away, Medium preset (render scale 0.67,
  full-res grid, `sparse_when_still 1`, `sparse_block_still 3`: the 3 x 3 still block, confirmed in the captures'
  state). Within a few degrees of the Sun the key light is the droplets' forward peak (x 100s) times `e^-od` of a
  jittered light march, so a ray's sample is heavy-tailed: most dark, one in tens very bright.
  - **The dot grid on the bright band was the still-mode spike release** (above, 2026-12-06). There a pixel's settled
    mean is legitimately several times the brightest of this frame's 49 samples, so the release fired on converged
    pixels all over the band. It dropped `uK` to 0: the whole clamp came on, cut the pixel to the samples' box (about
    half the threshold) and rejected its history (`rej` -> 1, age -> 0), and the pixel restarted at w = 1 from its
    next raw ray (or 3/8 of the estimate between rays), in step with the block's phase. With the release compiled
    out the band is smooth, and trapped bright specks come back (high-pass sd of the stipple 4.9 against 4.0-4.2).
  - **Now the release is a ceiling:** a still history brighter than `relThr` (4 x the 7x7 samples' maximum + 0.05)
    is scaled down TO the threshold, after the clamps. Continuous across the threshold: a pixel a little over loses
    a little and keeps its age (`rej` follows what was cut); a trapped flash 100x over still goes in one frame.
  - **And a new sample's deposit is limited in a still view** (`CV2_STILL_FIREFLY` 0.3): it counts for at most
    1 + 0.3 / w times the larger of the pixel's history and its four axial neighbours' new samples, w the weight an
    own-ray pixel takes it at (8.7 x at the still weight 0.039; 1.3 x at w = 1; 1 + 0.3 n in an HQ photo's running
    mean). The pixels between rays take the same limit: limited by their own much smaller weight they kept more of a
    bright ray than its own pixel did and the block's pitch showed again.
  - **What is NOT the cause** (one live app, variant SPVs, `harness_live/run_20261216_015103`; high-pass sd of
    luminance, 9x9 box, in the stipple region of shot 3, shipped 3.95-4.2): the faint sample's skipped light march
    (`-D CV2_FAINT_MODE=1`: 3.90) and the faint stride (`-D CV2_FAINT_STRIDE=1.0`: 3.99) change nothing, both
    together 3.93. A footprint floor on the light march's reads (`fpFar` >= 0.5 or 2 light steps) makes the clouds
    BRIGHTER (region mean 93 -> 111 / 134 levels) and no less grainy (4.3 / 4.5): it changes the look and is not a
    fix. The 2 x 2 grid instead of the 3 x 3 still block is grainier 4 s in (5.4). A 4x longer accumulation for
    noisy still pixels (weight and age cap / 4, gated on the 3x3 samples' relative sd) gained 3% after 14 s: dropped.
    Capping the Sun's forward peak at 20 halves the grain (2.2) and darkens the region 15%: the peak IS the
    amplifier, but the droplet phase is the approved look, and the Sun's 0.53-deg disc convolved with a peak about
    2 deg wide (10-um droplets) leaves its value at 1.7 deg unchanged, so there is no physical cap to apply.
  - **Measured** (RTX 3070 Ti, 1920x1009, the report's settings, time paused, ~6 s settled; base and fix interleaved
    in one app, `harness_live/run_20261216_020822`; scripts `qa/waves/20261215/evidence/c07/metric.py`, `motion.py`).
    High-pass sd of the stipple region: shot 3 **3.99 -> 3.32 (-17%)**, shot 2 6.65 -> 6.16 (-7%); region mean
    95.8 -> 92.8 and 97.6 -> 95.1 levels (-3%), the bright band's mean unchanged (241.8 -> 241.7, 175.3 -> 174.2).
    The band's dot grid is gone at 6 s in the 6x crop and faintly mottled at 14 s (an FFT peak at the block's
    4.48-px pitch does not separate even the reporter's own shot from clean captures: judged by eye). A 96-deg
    sunset (shot 1): 0.095 levels mean |diff| against a 0.058-0.094 A-vs-A floor. In motion (shot 4's 12-s trail at
    60 fps, frames 240 / 480 / 700 against their settled references): horizon band 0.92 / 0.97 / 1.10 levels shipped,
    0.89 / 0.81 / 0.97 fixed (two settles differ by 0.24). Cost: cloud bucket +0.04 / -0.01 / +0.06 / -0.02 ms at
    shots 1-4 (3 reps, half-range 0.01-0.2), the resolve pass within 0.01 ms; the march is untouched (255 registers).
    Only views still in fact run the new code (`stillV`): in motion the shader's path is the old one.
  - **Open.** The stipple that is left is each ray's own variance: a bright sample reaches the pixels round it through
    the estimate between rays at a still weight that remembers ~25 visits, and an HQ photo (48 full-rate rays a
    pixel, equal weight, capture.md "HQ photo") still shows small clumps there, 8% darker than the sparse photo did
    (the ceiling and the limit act on its running mean too; a photo without them was not tried). Reducing the
    forward-peak term's variance in the march is the real fix and is not done. Trap: an HQ photo taken right after a
    `shaders reload` comes out smoother and 12% brighter (one capture; cause not established, the Sun volume refills
    after a reload): do not use one as the converged reference.
- **The forward peak along the Sun's line (2026-12-16, issue_20261215_192512 "Horizon crispness sunset", cluster d02;
  `cloud_v2_march.comp` "THE FORWARD PEAK ALONG THE SUN'S LINE", `CV2_FWD_LINE` / `CV2_FWD_LONE` / `CV2_FWD_RISE`,
  `kCv2FwdCos`, `kCv2FwdPix`, `gFwE` / `gFwO`, `cv2MicroOrdersQ`).** What was left of the red-orange stipple on backlit
  cloud near a low Sun (the note above, "Open").
  - **Cause, established on the replay** (one live app, variant SPVs, `harness_live/run_20261216_114749`; shot 3, the
    report's settings: field 1.23 deg, the Sun 1.2-1.5 deg from the stippled cloud, cloud 300+ km away, light march
    6 x 167 m, point footprint). There a pixel is ~6 m of cloud and a view step ~3.6 km (`step_max_m` and the 1.2%
    growth), so ONE jittered point of the step decides what the pixel takes, and the droplet phase is 400-1300 (8 P
    of the Mie table, 4-30 um) against 1-8 away from the Sun. The bright samples are steps the march counts as opaque
    (`sigma x step` > 1: capping those alone gives all of the cap's effect) whose light reads happen to be clear: the
    sunward skin of a lump, wherever the stride's jitter put it. It is the VIEW step's position, not the light march:
    freezing the light jitter changes nothing (high-pass sd 3.40 -> 3.40), freezing the view jitter turns the grain
    into a fixed pattern (6.5, of which 1.2 still moves). It is the single scattering of light-marched samples (cap
    20 on them alone: 2.56), not the faint samples (3.37) or the low orders (3.34). The Sun's disc over the phase
    (3 taps across 0.38 deg) changes nothing (3.48): the peak is ~2 deg wide.
  - **Why longer accumulation never helped**: the still view's deposit limit (`CV2_STILL_FIREFLY`, above) lets a
    sample count for 1 + 0.3 / w times the history, which is a jump of +30% of the pixel at any weight. The stipple
    is the shot noise of those jumps (a few visits in a hundred), the same 4 s and 8 s after a reload (3.40 / 3.36),
    and the region's brightness is their rate x 30%, not the samples' energy: a cap on the phase at 200 costs 4% of
    the mean, at 20 15%.
  - **What the march does now.** Within 5 deg of the Sun (`kCv2FwdCos`; Sun as key, droplet phase on) a light read
    lies along the Sun's line, which is the view ray's to within `s sin(angle)`: a read within `kCv2FwdPix` (4)
    pixels of the ray is another position of the same view step, with its own extinction for the step's opacity and
    the reads beyond it for its shadow. No field read is added. The sample's single scattering and low orders
    (Poisson weights of the optical depth, `cv2MicroOrdersQ`) are the mean over the sample and those positions, so a
    lit skin is met several times as often at that fraction of the weight. Each position counts for at most
    `CV2_FWD_LONE` (20: the phase ~5 deg out, where the cone ends) x (1 + `CV2_FWD_RISE` (8) x the share of the
    positions that are lit): one lit position among dark ones is the firefly; a veil lit at every position keeps up
    to 180. Positions that would run no light march of their own (thin ice, faint, rain under a base) count as dark:
    such samples are lit at their own weight. With no read within the pixels (the first read, 167 m at the default
    light march, is 4 pixels off the ray: cloud nearer than ~4 km at 5 deg in a 50-deg field), past the cone, by the
    Moon or without the droplet phase the sample is computed as before, operation for operation. A wide field that
    looks INTO a low Sun does use the positions for its distant cloud (a pixel is `t x pixAng x motion.w`: 90 m at
    100 km in a 50-deg field, so all six reads are within 4 pixels at 3 deg).
  - **Measured** (RTX 3070 Ti, 1920x1009, time paused, 4 s after `shaders reload`, base = photo_mode f218a4b3 and
    fix interleaved in one app, `harness_live/run_20261216_123057`; `qa/waves/20261216/evidence/d02/metric2.py`:
    c07's high-pass sd, and its split into what two captures 4 s apart share and what they do not). Shot 3:
    high-pass sd **3.44 -> 2.65** (3.44 / 3.45 / 3.42 -> 2.64 / 2.66 / 2.67 over three loads), the part that
    changes between captures **2.53 -> 1.54**, the shared part 2.2 -> 2.1; region mean 92.5 -> 96.1 levels (+3.9%),
    the bright band 241.6 -> 230.0 (-4.8%). Shot 2: 6.17 / 6.29 -> 6.28 / 6.22 (that region is the scene's own
    detail, shared part 5.6-5.9), changing part 2.75 -> 2.07, the band's own high-pass sd 8.26 -> 6.55, region mean
    +4.0%, band -4.1%. HQ photo at shot 3 (2x, 48 frames, box-scaled to the window): 4.39 -> 3.48, mean 81.0 -> 86.0
    (the photo and the window differ less: -12% -> -10%). Away from the Sun (the user's settings; mean |diff| fix
    vs base against base vs base): day cumulus 0.050 / 0.038, sunset 137 deg from the Sun 0.073 / 0.134, moonlit
    night 0.040 / 0.041 and a Moonless one 0.031 / 0.022 with the city lights' pixels left out (their sprites shift
    by a sub-pixel between any two captures). Cost, cloud bucket: shot 3 9.59 -> 9.75 ms (+0.16; 5 interleaved reps,
    base within 0.03, fix 9.67-9.91); a day view 10.36 -> 10.65 over 3 reps on the user's settings, where the bucket
    sits at 10.1 or 10.9 from one rep to the next with either shader (the two pairs in the same state: +0.00,
    +0.03), and 8.08 -> 8.22 over 4 on the report's (medians 8.22 -> 8.21). 255 registers before and after.
    The figures above are `shader_variant.py` SPVs, which skip the build's `spirv-opt` pass. The SPVs the build
    ships (the same flags by hand; sha1 equal to the build's old and new `cloud_v2_march.comp.spv`), interleaved in
    `harness_live/run_20261216_124442`: shot 3 3.43 / 3.47 / 3.45 -> 2.63 / 2.64 / 2.64, changing part 1.54, region
    mean 92.6 -> 96.1, band 241.7 -> 229.9; cloud bucket 9.57 / 9.56 / 9.58 -> 9.54 / 9.58 / 9.57 ms (+0.00; the
    app's first rep left out), 255 registers. The report's wide shots into the Sun, one capture each on the shipped
    SPVs, no base-vs-base floor: shot 4 (50-deg field, Sun 3.3 deg below centre) every 20-row band's mean within
    0.15%, high-pass sd over the horizon rows 4.48 -> 4.49, the differences are on the horizon silhouette (0.14% of
    pixels over 8 levels); shot 1 (96 deg) band means within 0.3%, 5.39 -> 5.41, but its two captures differ by
    ~10 px of pose (taken after different views), so it is not a pair.
  - **The 2.0 target is below the scene's own detail.** Six captures of the base (c07's run) put the part of the
    metric that every capture shares at 2.1 levels; with the forward peak capped at 20 everywhere, 15% darker, the
    whole metric is 2.00. At the approved brightness nothing in the march gets under ~2.3.
  - **Tried and dropped** (shot 3: high-pass sd / region mean / band mean; base 3.40 / 92.6 / 241.7): a cap on the
    phase, 200: 3.11 / 88.9, 60: 2.50 / 83.8 / 225, 20: 2.00 / 79.1 / 204; a cap on phase x transmittance, 20:
    1.97 / 77.6 / 210, 8: 1.62 / 74.3 / 189 (no better a trade than the phase's: the bright band is steady light
    above the cap); a cap at 8.7 x the sample's diffuse light: 2.14 / 78.7 / 195; the peak times the step's own
    slab transmission (the consistent single scattering of an opaque step): 2.21 / 80.9 / 221; the mean over
    positions with no limit: 3.09 / 113.9 / 236 (more, smaller jumps pass the still limit: brighter), with weights
    by the cloud found behind the sample: 3.52 / 122.7, with each read's own step added to its shadow: 2.84 / 100.6;
    with a cap of 20 on the mean: 2.51 / 97.4 / 207 (the band); the brightest position limited to 20 + 3 x the
    others' mean: 2.80 / 95.6 / 236; a limit rising with the square of the lit share: 2.85 / 99.5 / 235; rise 30
    instead of 8: 2.91 / 105.0 / 235.
  - **A position ends with the step, and the mean fades out at the cone's edge (2026-12-28, issue_20261228_211856,
    cluster c02).** `gFwReach` is the smaller of the 4 pixels and the view step's own length, and `cv2FwdOrders` blends the
    mean into the sample's own weights between 3.5 deg (`kCv2FwdCosIn`: the mean alone) and 5 deg (`kCv2FwdCos`: none of
    it). With the pixels as the only limit a sunset drew a sharp-edged disc of 5 deg radius over the clouds. A step is at
    most ~1.2% of the distance (from `march.z` up), so in cloud a few to tens of km away the reads (6 x 167 m) ran past
    it into the cloud behind, whose sunward side is lit and which the sample hides: the mean brightened everything in the
    cone, by up to 60 levels at its edge. At the zoomed view above (300+ km, a 3.6-km step) every read is inside the step
    and nothing changed. The limit is what keeps the light right, the blend takes the seam that is left: at the report's
    shot 1 the median step across 5 deg, measured against `CV2_FWD_LINE 0`, is 7.4 levels before, 1.5 with the limit
    alone, 0.65 with the blend alone (which leaves the false light inside the cone: +13% at 2-3 deg), 0.26 with both.
    Measured on the shipped SPVs (RTX 3070 Ti, 1920x1009, time paused, 200 frames after each reload; old -> new; `radial.py`
    in `qa/waves/20261228/evidence/20261228_211856`). Median step at shot 1: 10.7 -> 0.42 levels (the scene's own: 0.20);
    largest 4-deg sector of the step against the mean switched off, shots 1 / 2 / 3 / 5: 64 / 42 / 46 / 65 -> 11 / 6 / 3 / 7
    (two captures of one shader: up to 23). Shot 4 looks at cloud too dark there to show it (1.4 -> 1.2). The stipple of
    192512 shot 3 stays away: high-pass sd 2.8-3.5 -> 2.5-3.7 (3.9-4.0 with the mean off), region mean 120.3 -> 120.4, band
    230.0 -> 229.9; shot 2: 5.9 -> 5.9. Light pass 1.31 -> 1.34 / 1.09 -> 1.10 / 0.35 -> 0.34 ms (shots 1 and 5, 192512
    shot 3; 5 interleaved reps); 128 registers in each stage, 255 in the one shader, before and after.
  - **Open.** What is left at shot 3 is the same one-point-per-step sampling acting on the diffuse light (changing
    part ~1.2-1.3 with the peak capped away) and the scene's detail. The band reads ~5% less bright (its phase is
    limited at 180). The still view's deposit limit is why no amount of accumulation converges on such a pixel: a
    limit that shrank with the pixel's age would, and is the resolve's to try. Not measured: motion, and a
    base-vs-base floor for the wide views into the Sun.
- **Lightning as LIGHT (2026-11-21, issue_20261121_163317; `include/flash_volume.glsl`, `cloud_v2_flashvol.comp`,
  `lightning.frag` boltLightAt, `SatelliteSim::boltLightAssign`).** A flash lights the cloud through the cloud around
  it, by the formula the march gives a cloud sample under a reflector beam (`beamFinish`): E (ph e^-od + ms D), with E the
  flash's irradiance by distance (`boltGlow`), od the optical depth from the emitter to the cloud point, ph the cloud's
  two-lobe phase (`cv2.phase`) at the angle between the light's path and the view, D the slab's diffuse field
  (`cv2DiffuseField`, copied as `boltDiffuse`: keep in step). It is NOT in the march: the light is added after the sky
  TAA, at full resolution, to the resolved composite (the march's output is accumulated over frames: a 35-ms stroke in
  it smears and lags, why the flash left the march on 2026-10-05; and the march sits on the 128-register cliff). What
  the composite lacks, the cloud between a flash and what it lights, is a small VOLUME per emitter: 32 azimuths x 32
  elevations (the flash's own frame; 16 x 16 drew its cells on cloud close to the light) x 16 distances (r = 24 km x
  ((k + 0.5) / 16)^2: ~25 m to 24 km), the running optical depth outward from the emitter, one of 16 slots of a 32 x
  32 x 256 RGBA16F image (2 MB). `cloud_v2_flashvol.comp` bakes a slot in four workgroups (1,024 directions x 28 field
  reads at a 120-500 m footprint, counted as the Sun volume's bake counts them) when its emitter is new or has moved
  600 m (a spider's fronts), at most 4 a frame, nothing in a frame without a flash; the host hands the slots to the
  nearest emitters (`boltLightAssign`; an emitter without one keeps the glow by distance alone). `lightning.frag` takes
  the pixel's cloud as one place (the composite's opacity-weighted distance), reads od there, and weights the single
  scattering by the pixel's opacity and the diffuse field by wD = the march's face leak 1 - e^-(1 - f) x summed over
  that opacity (op - (1 - (1 - op)^(1 + a)) / (1 + a), a = 1 - g^2: 0.217 for an opaque pixel, ~op^2 for a wisp).
  What differs from a beam, each for a reason. **N**: a flash inside a cloud loses no light by being inside it; what
  the slab turns back goes on scattering in the same cloud and leaves it elsewhere. The bake also finds, per direction,
  the depth of the emitter's OWN cloud (up to the first clear stretch past 600 m) and N = 1 / the mean over the sphere
  of the slab's far-face fall-off through it (1 / (1 + 0.11 tau) x the side escape), kept in the alpha of the slot's
  first texel: the diffuse term is x min(N, `boltLightNCap` 40), so a flash deep in a storm lights it like a lantern,
  brighter than the bare inverse square through its thin sides and dimmer through its thick ones, and an emitter in
  clear air has N = 1. **The side escape** is the flash's own (0.03 per unit of scaled depth, not `ms_side_escape`: it
  radiates all round). **The far side** (the slab's depth beyond the point) is the pixel's own cloud: -ln(1 - op) x
  (1 - cosB) / 2 (the point is the first cloud the eye meets: nothing beyond it with the light behind it, the view's
  depth with the light on the eye's side); read from the volume 1200 m further out it stepped at the volume's
  distances and drew rings round every flash seen through cloud. **The emitters are where the light is**: a ground
  stroke gets two more on its descent below the cloud (40% and 80% of the way down), which light the base, the rain
  and the flanks from outside. The forward lobe is as wide as the emitter (1.5 km of channel seen from the point). The
  level (`boltLightTune.w` 1.2) puts a storm lit from inside at about the old glow's mean. `clouds_v2.lightning_light`
  (settings.json, 1; 0 = the glow by distance alone, the A/B; no slider); harness `lightning light [side=] [single=]
  [src_m=] [level=] [ncap=]` changes the tunables live, `lightning` lists `light_slots` / `light_bakes`.
  Measured (RTX 3070 Ti, the report's shot 3 with in-cloud flashes placed 6, 12 and 25 km along the view, 1600x900,
  the flash alone = capture - the same view without it, linear light): the spread of the flash's light inside the lit cloud (p90 / p10) 2.1-2.2 by distance alone -> 3.6 (the flash 6 km off, in the
  near flank) and 11.6 (12 km off, deep in the tower); a flash 25 km off, on the far side of the tower, lights the near
  flank at 0.6% of what the glow by distance gave it, and what little shows is the outline (edges 288 x the body; 0.95 x
  before). With the flash INSIDE the tower the outline against the sky is not what lights up (edge / body 0.27 -> 0.02
  and 0.48 -> 0.46): the cloud nearest the flash glows, shaded by its own lobes. Mean level against the old glow 145%
  (6 km) and 18% (12 km); the report's own flash at shot 3, a spider under the base seen from above the storm, is hidden.
  Cost (interleaved in one app, `clouds_v2.lightning_light` 0 / 1): a flash held at shot 3, 6 reps a side, GPU 29.81 +- 0.56 -> 29.86 +- 0.71 ms (the main
  pass's bucket with the draw 0.38 -> 0.41 ms); time running over the flash's life (its fronts re-baked as they spread)
  32.05 +- 0.30 -> 32.28 +- 0.36; from 300 km over the storm 36.25 -> 36.18; no flash 28.28 +- 2.09 -> 27.44 +- 1.48, the
  same setting twice in that slot 26.93 / 25.48 (the run's own drift). The cloud march is not touched: 128
  registers and the same binary with and without it (699,392 B on 55be2fb0; 720,128 B and 128 registers on 99194955,
  with the curved-path air column of the same day; there a flash held at shot 3 costs 30.13 +- 0.28 -> 30.39 +- 0.31 ms
  and a frame without one 27.93 -> 27.93).
  **The droplet phase (2026-11-23, step 3 of the lighting audit):** `boltCloudShade`'s single scattering is
  `boltDropPhase`, the march's droplet fit (Jendersie & d'Eon HG + Draine) analytically, r_eff 10 um x `cv2.micro.x`
  (this pass has no Mie table and no droplet size per pixel), the ice lobe above the glaciation band at the lit point's
  height (`BoltLight.drop.y` = `cv2.micro.y`, the eye's altitude `pc.spare.x`), capped at 40; the two HG lobes with
  `drop.x` 0. Flashes and engine lights alike; the host's engine-light level reference (`elTune.w`,
  `recordLightning`) takes the same phase at -1 (water). The diffuse field is unchanged. A flash 6 km into the report's
  storm (shot 3): 4.5% of pixels past 8 levels, mean 1.9: the side faces across the flash's path a little dimmer
  (less side scattering), the core as before. Cost not measured (a few ALU ops a lit pixel in a post-TAA pass).
  Options weighed and not built: the flash as a point light inside the march (3 field taps toward it per lit sample, as
  the beams' occlusion march: estimated +2-5 ms where a flash lights cloud on screen, a second light loop in a shader
  on the register cliff, and the history's smear); its cheap form (the view ray's own depth + one tap toward the flash:
  one tap cannot see a tower 5-20 km away, same cliff, same smear); a screen-space shadow of the glow (only what is on
  screen occludes, and the composite has no depth of the cloud).
  **The slots are shared with the engine lights** (2026-11-22, issue_20261122_105107; launches.md "Rocket light
  through the light volume"): a burning stage, a pad's floods and a fire's glow light the cloud by the same formula
  (`boltCloudShade`, one function: `boltLightAt` for a flash, `engineLightAt` for an engine light) from slots of the
  same image. A flash comes first: it takes a free slot among 0-14 (its code for "none" is 15, so an emitter handed
  slot 15 never read its volume), else the least engine light's, and its bakes are listed first in the 4-a-frame
  budget; the engine lights fill from slot 15 down (`SatelliteSim::engineLightVolumes`, at most 6 lights in 8 slots).
  Every slot, a flash's and an engine light's, is baked alike: each distance step read at 6 places without a
  per-direction jitter, red = the depth, green = the transmittance e^-depth, blue = where along each distance step the
  step's depth is centred; `fvOdFine` blends over the directions by a cubic B-spline and reads the depth inside a step
  from the centre, for both callers: an engine light (`engineOd`) blends the transmittances, a flash (`boltLightAt`,
  `meanDepth`) the depths, linear in sqrt(r) between the steps' ends, as its bilinear read did. (Blended as
  transmittances, a flash inside a tower read the open directions round it and lit the whole tower near white: the
  light's level, which the user had judged, is the mean depth's; eased about each step's centre of depth, the steps'
  ends drew concentric rings round an emitter seen through its own cloud.) **Why the flashes too**
  (2026-11-22, issue_20261122_213848, a spider lighting a Cb seen from 1.2 km under it): a flash's slot had a fixed
  jitter per direction and 1-2 reads a step, read by `fvAt`'s bilinear blend of the DEPTHS; the depth differed from
  one direction to the next by where its samples fell and the blend creased along the directions' lines, and a
  spider's fronts hold the light long enough to see it: faceted polygon patches over the lit tower and a starburst of
  spokes round each emitter. (`fvAt` is deleted; the alpha of a slot's first texel still holds N.) Cost: a flash's
  bake reads 96 field samples a direction (was ~28); the clouds' lightning pass bucket while a spider spreads (its
  fronts re-baked, time running, 40 frames, 3 reps a side, `clouds_v2.lightning_light` 1 / 0 in one app, report
  issue_20261122_213848's view) 1.50 / 1.24 ms, i.e. the bakes +0.27 ms in a frame with a spreading flash (not
  measured against the old bake); a frame without a flash bakes nothing. The cloud march is not touched.
  **At a ridge** (2026-11-23, wave c24, .plans/TERRAIN_EDGES_PLAN.md phase 1.2; the user: "lightning flashes show a
  hard, pixelated boundary between the lit sky and the ground"): the flashes' light on the cloud is drawn by
  lightning.frag (mode 1, a full-screen quad after the sky TAA, nothing smooths it) from the half-res cloud composite.
  A composite texel marched to the ground holds only the cloud in front of the ground; one marched to the sky the
  lit cloud behind the ridge. Blended bilinearly, the light bled onto the ridge's pixels and the sky pixels over it
  were dimmed: a 2-px staircase along every ridge against flash-lit cloud (phase 0: steps 2 px tall with the TAA on,
  off and on the flash's first frame; gone with mode 1 discarded; a sunlit ridge against the same cloud shows only
  the march's own 1-px aliasing, which the TAA softens). The pixel columns showed the light ENDING early: the depth
  passes count a crest's near miss as a hit, so the half-res ground stands a texel proud of the full-res silhouette
  and the sky pixels just over the ridge had only ground texels round them. Now each of the four texels is classed
  by the scene depth under its centre (texelFetch of sceneDepthTex; the two grids differ by a texel's rounding).
  Where all four are ground, the eight blocks one texel over are tried and the first holding a sky texel lends its
  gathers. Where both classes meet (or a block was borrowed) the light is the SKY texels' alone (their bilinear
  weights renormalised), drawn with `gl_FragDepth` at min(1.1 x the farthest ground those texels hit, 0.95 x the
  nearest lit cloud), so the main pass's full-res depth (the per-pixel march's silhouette, restored from the sky
  TAA's copy) cuts it off every ground pixel and passes it on sky and opaque-cloud pixels. Elsewhere gl_FragDepth =
  gl_FragCoord.z (the quad's 0): unchanged. Measured (Chamonix 45.924N 6.869E, az 180 el 14, a cg flash 18 km out,
  `qa/waves/20261122/evidence/c24/`): the lit edge's row per column matches the same camera's daylight silhouette to
  a pixel (was 2 rows x 6-8 px on even rows; without the cut it reaches one row onto the ground); three frames
  differ by at most 1 px at a few columns (the restored depth is the jittered frame's). Cost with a flash up, 3
  interleaved reps, `shaders reload bolt=`: the main-pass overlays bucket 0.59 -> 0.67 ms, GPU total 29.39 -> 29.61
  (+-0.7). Limits: a ground pixel farther than 1.1 x the ground its texels hit (a far slope just under a near
  ridge) still takes the sky's light; the cloud in front of the ground within a texel of a ridge loses its light.
- **A flash on the clouds in front of the storm (2026-12-31, issue_20261229_210055; lightning.frag `boltPlaces`).** The composite holds one distance a
  pixel, the opacity-weighted mean. On a front cloud's soft edge that is a point in the clear air before the storm, outside every shadow: lit as such it drew a
  bright line round each front cloud. The flash's light is worked out at the nearest and the farthest distance about 7 cloud texels round the pixel (four gathers) and
  mixed by the share that gives the pixel's mean, so it is never brighter than both clouds. Where 0.55-0.8 of the ring stands at the
  pixel's own distance that place counts. Tried and worse: the march's opacity profile (one ray a block and frame: speckled edges), weighted means of the ring
  (bright outlines return), snapping small shares to the pixel's own distance (hairlines), 16 + 4 reads (contours round small holes). The places without the pixel's
  own: an offset contour. Cost +0.55 ms while a flash burns (12 single reads in a loop +0.85). Left: faint thin contours beside some edges. `fvOdMean` reads four depths for a flash.
- **Key light**: the Sun, or at night the Moon through the same light march (`misc.y` x `moonGain`);
  sky ambient is occluded by the cloud above and by the sample's own density (detail on shaded sides).
  **The aurora's light (2026-11-25, issue_20261124_232008; rebalanced + sky/sea added 2026-12-16,
  issue_20261216_181946 & issue_20261207_204202):** `CloudParams.auroraLight` (RGB, a share of the full Moon
  overhead, the night sky light's units) joins `terrainErosion.z` wherever the night sky light lights clouds (march
  ambient + dust/fog, far layer, lightning's ambient, sea reflection) and the ground (sat_sky.frag `tNightSky`,
  `AURORA_LIGHT`; none in SKY_LITE). Since 2026-12-16 it also scatters isotropically through the lower atmosphere
  (`sat_sky.frag`, `0.25 * AURORA_LIGHT * aurAirGain * nightFactor * (1 - exp(-tau))`, Rayleigh + Mie, placed after
  `SKY_EYE_PHOTO_COLOURS` and split into `color` + `airFront` for clouds; same term along `reflDir` before reflected
  clouds) and joins the sea's subsurface irradiance (`seaE`), shore surf/wet sand (`sunLitS`), and whitecap foam
  (`foamL`), all gated `#ifndef SKY_LITE` (SKY_LITE SPIR-V byte-identical at 220,436 B) and skipped via uniform branch
  when `AURORA_LIGHT == 0`. An extended source overhead, not a key: the host (`auroraSkyLightCpu`, SpaceWeather.cpp)
  integrates the oval's column brightness (`auroraColumnsCpu`, noise at its mean; green 557.7 nm as a layer at 120 km,
  red 630 nm at 280 km: red tops + the storm-time red glow) over the sky with the irradiance kernel h_eff / r^3 (8
  rings of equal share x 16 azimuths a layer, 0 below the horizon). Mirroring `aurora_oval.glsl auroraDiscreteShare`,
  discrete green stays strong across the poleward/core oval even in G5 storms, while the equatorward zone of a
  storm-widened oval (`eqStorm = stormHi * smooth01(0.25, 0.70, ovalF)`) suppresses green by 85% and shifts into red
  (`0.10 + 0.14 * stormHi + 0.35 * eqStorm` plus `auroraStormRed`). Scale x activity brightness^2 (`oval2.x`), x
  `auroraGain` / 0.1, x `clouds.aurora_light` (1), per-line luminance `kAuroraLightGreen = 0.032` / `kAuroraLightRed
  = 0.012` (557.7 nm sits near peak human photopic sensitivity, ~4x 630 nm red; the old 0.008 / 0.012 plus a flat
  60% storm green cut left overhead G5 green coronas red-dominant at RGB 0.315 / 0.112 / 0.042 and Kp 5 green
  imperceptible against `terrainErosion.z = 0.2`); faded out from 20 to 100 km of eye height (one value cannot light
  only the ground under the oval from orbit); 0 with the aurora knocked out (bit 32, Potato). Measured (1920x1009,
  `qa/waves/20261216b/evidence/r02/`): `issue_20261207_204202` (58.1 N, Kp 10.98 green corona) lum 0.155 -> 0.686,
  RGB [0.328, 0.115, 0.043] -> [0.321, 0.834, 0.293], snow mountains (25, 11, 12) -> (38, 83, 47);
  `issue_20261216_181946` (55.9 N, Kp 10.91) RGB [0.315, 0.112, 0.042] -> [0.280, 0.761, 0.268], horizon sky (4, 3, 6)
  -> (4, 18, 7); Coldfoot Kp 5 substorm lum 0.037 -> 0.129, RGB [0.037, 0.164, 0.058] (G/R 4.45); Gulf of Alaska
  ocean Kp 9 (`aurora_light=0` vs `1`) ocean +6.7 G, clouds +11.7 G, horizon +22.0 G; mid-lat red storm (42 N, Kp
  10.91) stays red-dominant RGB [0.690, 0.278, 0.103] (R/G 2.48), farmland (59, 21, 9) -> (60, 27, 9); dark site
  (Atacama) aurora light 0, mean |diff| 0.06 levels, sky pass 4.55 -> 4.34 ms. History: a per-pixel ground glow
  (`auroraGlowAt`, `auroraGroundGain`, green only) was removed 2026-09-30 ("looks green and bad"), and the clouds'
  local aurora ambient (`auroraCloudGain`) went with clouds v1; both UBO fields are still filled and unread.
  **Night (review 5):** the ambient carries the terrain's moonless "Night sky light" (`terrainErosion.z`,
  x 0.2 onto the moonlit-sky scale), ungated like the terrain's; and `sat_sky.frag` keeps the city glow's
  in-scatter IN FRONT of the clouds (`accumCityFront`, up to the cloud's distance from `cloudA.a`) out of
  the cloud's attenuation: `color * A + B + cityGlowFront * (1 - A)`. The composite multiplied the whole
  night sky by the cloud's transmittance, and the march's airlight has no city glow, so the clouds along a
  night horizon were a black, stair-edged band darker than the ground under them (snapshot 6: band 24 ->
  38, ground 37). **Review 6:** the split distance is the NEAREST cloud of the four half-res texels
  (`textureGather` of the alpha: the filtered alpha blended a cloud's distance with the no-cloud -60000 km
  and changed every frame — a black flicker on night cloud edges), and the term fades in over 40-150 km
  of cloud distance (a near cloud's resolved distance is noisy and moved the split through the dense low
  air; from above most of the glow is below it anyway). Still-frame flicker 1.2% -> 0.27% of pixels
  (0.19% without the term).
- **The decks under a cloud shade the city's light from below** (2026-12-19, issue_20261219_125614 "City lights pass
  through low clouds"; `cloud_lightning.glsl` `cv2CityUnderT`, called in the march's "CITY LIGHT FROM BELOW" block,
  `cloud_refl.comp` and `cloud_v2_searefl.comp`). The term knew only the sample's own column, so a high deck over an
  overcast was lit as if the overcast were not there. The cloud-over-the-ground map already holds each cell's diffuse
  transmission, whole (`cv2Vt.x`) and above four heights (`cv2VtUp`): the light through the cloud below a base is
  1 / (1 + 1/T_all - 1/T_above), T_above read 1500 m under the base so the cloud's own column stays out of it. No march.
  Level 0 (1-km cells) gives way to the 4-km cells between 2 and 6 km of base height: the streets are a broad source.
  Bases under 1 km (the lowest knot) take 1, eased in by 2 km: below the knot a deck's own cloud counts as cloud under it,
  and the first cut darkened an overcast seen from the street by 20 levels. The far layer (`cv2_far_lit.glsl`) does not
  take it (one layer, no height inside it).
  Report view, 3 interleaved reps: march 6.94 -> 7.18 ms, GPU 16.38 +-0.22 -> 16.47 +-0.10 ms; the street view of the
  same overcast 0.5 levels mean from the old shader.
- **The city's skyglow lights a cloud from above** (2026-12-13, issue_20261213_013725 "Does cloud skylight term include
  skyglow"; `cloud_v2_march.comp` `kCityDomeUp`, in the "CITY LIGHT FROM BELOW" block). The night sky drawn round a
  cloud near a city is mostly the dome's in-scatter (`accumCity`): at the report's view (6.1 km over Tucson, Sun -17,
  no Moon) knocking it out of the sky took the sky beside the horizon cloud tops from linear 0.109 / 0.088 / 0.138 to
  0.006 / 0.015 / 0.010 (83-95%); airglow was 14-20%. The march's light from above held only the natural night sky
  (`terrainErosion.z`) and the Moon, and the city light came only from below, through the column (`lC`), so a thick top
  was a dark olive silhouette on its own glowing sky: top / adjacent sky 0.08 / 0.10 / 0.37 (the light from below is
  60-75% of what a top had). The term: the upper hemisphere's mean radiance of the same dome over the sample, `cb x
  H_R e^(-h / H_R) x 2.2 x 0.758 x kNightGlowScale` (cb the march's own mip-3 `cityBrightness` read; 2.2 = the
  hemisphere's mean air path in scale heights with the sky's extinction and a ~60 km glow, 2.1-2.3 from 2 to 6 km),
  taken as the sky light is (0.5 x `cv2.amb.y`, x `ambVis`, x `f.ambient`), x `cloud.ambientGain` (photo mode's
  physical render sets it 0: its background model holds the skyglow). Over dark land `cb` is the map's blue base
  (~0.05), as in the sky's own dome. Measured (RTX 3070 Ti, 1920x1009, the reporter's settings): top / sky 0.082 /
  0.104 / 0.372 -> 0.142 / 0.210 / 0.457, inside albedo 0.6-0.9 x the eye's hemispheric mean (~0.022, from captures at
  el 3 / 30 / 89) / the adjacent sky: 0.12-0.25 and 0.15-0.31 at the first two (the third patch holds thin cloud);
  Puerto Penasco (zenith ratio 0.005, same Sun) image diff 0.276 levels against 0.282 between two captures of the old
  shader; Sun +25 0.098 against 0.135; Sun -6 over the city 1.11 levels (12% of the frame, +8 levels on ~59: the
  sky draws the dome at full from Sun -2.9 deg, `nightFactor`). March 12.62 / 12.71 (A-A) -> 12.57 ms, 255 registers
  both. Not carried: the fog / dust city term, the lightning pass's rain ambient, the sea reflection, the far layer
  and `cloud_refl.comp` (none is the night horizon from inside the air).
- **Review 7:** **Shadowed air is sky-lit.** Air in the Earth's shadow gets isotropic in-scatter of
  half the zenith sky's radiance (faded as the clouds' sky ambient, `skyDusk`), in the march's airlight
  (shadowed steps, `sR`/`sM`) and in sat_sky.frag's loop (`shR`/`shM`, `skyZenithSky` at the shadowed
  stretch's mean point), off from orbit (x (1 - terminator gate)). Single scattering left it black:
  facing away from a just-set Sun, the far clouds along the horizon were a near-black band (user
  snapshot: 18 against ~70 for the clear horizon; now ~40, the clear horizon 65 -> 84). What remains is
  real: those clouds hide the still-sunlit air beyond them. Day views unchanged (mean |diff| 0.05).
  **Motion grain:** the march's blue-noise jitter now switches on at 1 m of eye motion a frame (was
  150 m): with a moving history weight of 0.7-1.0, IGN's regular structure showed as a dotted
  honeycomb on lit tops during a slow strafe. The resolve, as the moving weight rises, gives the
  refreshed sparse pixel the smoothing its three interpolated neighbours have (half its four axial
  neighbours) and the same weight (`mk` also from `wNew`); full-rate pixels lean toward their 3x3 tent
  by 0.4 x mk x w. At "History weight moving" 1 in sparse tiles the image is still single-frame rays:
  grain, no longer a checker.
- **Review 8/8b:** **The air in front of every cloud is the sky pass's** (`airFront` in sat_sky.frag,
  accumulated in its atmosphere loop up to `tAirFrontM` — the four half-res texels' distances weighted
  by bilinear share x opacity, each step by its covered fraction — and composited x (1 - A)); the march
  outputs `attn * L` only. Its own 8-step airlight read far darker than the sky's at a grazing Sun
  (horizon clouds were dark silhouettes 100-600 km out), and a distance split between the two (review 8)
  disagreed at cloud edges: dark 2x2 specks and flicker along silhouettes. **Blue-noise jitter always**
  (per visit): the history's residual of IGN was a fine crosshatch over still clouds. **"History weight
  moving" <= 0.5** (default 0.4; load clamps): at 1.0 motion showed the quarter grid's raw rays.
  **Low bases over plateaus:** the regional ground (weather alpha mip 4, ~80 km, never above the local)
  lifts in full, only the relief above it at 0.6-0.9 — over Tibet the decks sat inside the plateau (a
  clear disc with a ring rim from orbit). **Ground shadow** (`cloudGroundShadowV2`): the field without
  the far-field substitution (`gCv2NoFar`), rain curtains at 15%, read footprint <= 3 km (coarser, the
  weather mips drew straight-edged squares), and past the terminator it marches along the horizon (the
  sun ray into the Earth met no cloud: a hard line along the ground terminator). The far field has a
  16-km octave. Harness note: with `auto_exposure` on, frames after `wait settle` still drift in
  brightness — set `clouds_v2.auto_exposure 0` before measuring flicker.
- **Review 9:** the air split's distance ignores texels with a 0 distance (resolve-blended edges) and
  falls back to the nearest real cloud (not the filtered alpha); the resolve clamps history in MEAN-COLOUR
  space (rgb / opacity, `cv2ToMean`); cloud_march.comp replaces an isolated cloud texel by its 3x3 tent
  and leans edge texels 60% on it; a thin (cirrus) sample stands for two steps only past a 60 m pixel.
  The flickering specks along cloud edges seen from 9 km at 62 N were LOW cloud glimpsed through gaps at
  the edges of the high layer (which the eye is inside there), in its shadow: reduced ~40%, not gone
  (high layer off removes them). **Ground shadow:** a 2x2 ORDERED start offset (was white noise: grain)
  with sat_sky.frag's shadow blur a [1 2 1] tent at 1 texel, which averages a period-2 pattern exactly.
- **Review 10 (2026-09-30):** a texel with cloud but NO distance (the resolve blended history's cloud into a
  texel whose own sample found none) takes its neighbours' opacity-weighted distance (cloud_march.comp);
  an OPAQUE texel stores max(tHalf, mean distance) — along a grazing path through a cirrus veil the half
  point landed IN the veil (~20 km) in front of a cumulus at ~55 km, and the sky pass split the air there
  (every point source is 100+ km away, so their occlusion is unchanged). The cirrus shadow on lower cloud is
  delta-scaled harder in the light march (`1 - 0.8 thin`, g ~0.8: real cirrus barely dims what is under it),
  and seen from INSIDE the high layer (view footprint 4-20 m) the fibres give way to the layer's mean haze.
  Specks along cumulus edges seen from inside cirrus (user snapshot, 9 km at 62 N) are reduced, not gone:
  debug views 46-49 (harness `debugview cloudairsplit|cloudtrans|cloudrad|cloudalpha`) show where the air
  split steps. Tried and reverted: w^2-weighted mean distance, a dark-outlier despeckle in cloud_march.comp
  (both global, neither measurably helped here).
- **Review 12 (2026-09-30):** **the resolved DEPTH has history** (`cloud_v2_resolve.comp`, binding 5 is
  read back: a still view, motionPx < 0.5, blends 0.1 of the new distance): a sparse block took its one
  sample's distance, so the sky pass's air split (`tAirFrontM`) moved on the 4-frame cycle and the air in
  front of the clouds flickered — from orbit, near the limb, while still (std > 5: 2.6% -> 0.13% of pixels).
  The resolve's motion also has an EYE-PARALLAX floor (the eye's move across the ray at the pixel's depth,
  capped at 50 km): moving up/down, a near beam shaft in front of far cloud ghosted. Point sources test
  cloud per TEXEL (`cloudPointVisibilityAt`, four gathered texels weighted bilinearly): the filtered alpha
  mixed a cloud distance with the no-cloud sentinel and dimmed the AI ring's satellites at cloud outlines.
  Aurora from orbit: the dark-sky gate opens over 40-100 km of eye altitude and the extinction starts at the
  shell's inner sphere (looking down, the path to infinity ran into the ground). City night: arterials
  continue to a 150-m footprint (was 10) with their share fading 4-150 m (the street lines stopped in a ring).
  Intro: vantage 300 m SSW (the eroded ridge filled the right of frame); Q/E starts from the ground
  (an offset left below it, 0 after the intro, had to be climbed out of invisibly).
- **The distance's history is the colour's (2026-12-30, issue_20261230_144834 "Pixelation around cloud edges").** `nd.x` in
  `cloud_v2_resolve.comp` is the mean of the history's distance (`outAge.y`, read at the colour's own reprojection) and this
  frame's, each by its share of the colour's opacity, in a view without parallax: still, zoom, turn. In flight it is this frame's
  alone, by the code from before (`histK`: 1 up to 1 px of move a frame, 0 from 2 px; the move is the eye's whole one past the
  clouds, `length(obsDelta)`, at the nearest cloud, 50 km at most: `motionPx` is 0 at the point the eye flies toward). WHY NOT
  IN FLIGHT: with a history at every speed, a storm at 10 km/s was smeared outwards in a fan with dark holes (issue_20261229_210055's
  place, error against the settled picture 2.40 -> 6.03 levels). The clouds' own drift at 1x (about 1.4 m a frame at 30 fps) moves
  a point 10 km off by up to 0.7 px in a 15 deg zoom, so a limit as low as the colour's (`uK`, 0.05-0.15 px) would switch the repair off.
  Until 2026-12-30 the distance had a history only in a still view (review 12): in a zoom (no
  parallax, so the colour keeps its history) it was the few new samples' alone, and the sky pass gave a near cloud's edge pixels
  the far cloud's haze and the reverse: 2-6 px blocks, light and dark, along every edge. Distances are averaged by RATIO (log):
  in km a 5 % share at 150 km moved a cloud at 10 km to 17; by ratio 11.5, close to the mean of the haze itself. The four history
  texels are gathered at their common corner (`(floor(p) + 1) / size`): gathered at the pixel's centre, the sampler's rounding
  picked other texels than `fract()` weighted, and in a still view the distance slipped a row a frame (vertical streaks, 6.3 % of
  the report's area). The report's own zoom replayed (`path play` along its trail): specks on 2.5-4.0 % of the area before,
  0.00-0.03 % after; settled 0.04 % -> 0.00 %; 128 registers. A replay that loads the report's last pose shows none of it: its
  record says "still", since a zoom moves no eye. (Those numbers are of the version with the history at every speed.)
- **Review 13 (2026-09-30):** **opaque cloud texels store the MEAN distance** (cloud_march.comp `occKm`; the
  half-opacity point only when there is no mean). The sky pass splits the air at that distance, and opaque
  texels used max(tHalf, mean) while translucent ones used the mean: tens of km apart along a grazing
  horizon, so the bright air in front of far clouds stepped wherever a texel's opaque/translucent class
  flipped — hard 2-4 texel blocks at any resolution (debug views cloudairsplit / cloudalpha showed it;
  transmittance and radiance were smooth). The mean is the transmittance-weighted origin of the cloud's
  light, i.e. the right split. Also: the march's ray moves within its texel each visit (an R2 sequence,
  not in fast flight) so the history integrates the texel's footprint.
- **Rain curtain air split (2026-11-08, issue_20261108_172203, branches qa/20261108/rainart + airsplit).** One air split
  per pixel serves a ray that meets rain a few hundred metres out AND cloud or smoke far out only approximately (the
  eye in or beside a rain curtain, looking at the horizon). The march attenuates each lit sample's light by the air
  between the eye and it (`cv2AirOD`: the curved path's column, `atmColumn`, since 2026-11-21; see "The air split from
  orbit" below) and puts the split where the air transmittance equals the samples' light-weighted mean (`aAcc`; solved
  on `cv2AirOD` by bisection, then the `optDepth` ratio at the split). The row of jagged blocks the reporter saw (29.99 S
  146.04 E, 452 m) was NOT the clouds: it was a wildfire pall at the horizon behind the rain, which took the rain's
  split (weather.md "Smoke behind a cloud takes its own air"); knocked out by `clouds_v2.wildfire_rate 0` or the
  composite's plume block. Horizon band luminance std (12 rows above the horizon, 9-px horizontal median against the
  rain streaks; `qa/waves/20261108/evidence/airsplit/band2.py`): HEAD 9.0, the smoke fix alone 5.3, with this march term
  2.8 (no wildfire at all: 2.7). Registers (`shaders reload`, RTX 3070 Ti): the march is 255 on weather-salvage
  (local memory 1808 B, shared 520 B) and 128 with `cv2AirOD` (local memory 2032 B, shared 48656 B: the driver moved its
  spills to shared memory); the composite stays 128. Interleaved perf (4 reps, the GPU shared with two other agents'
  apps, frames 50-75 ms): the cloud bucket from orbit 53.5 -> 46.3 ms and at the curtain 33.4 -> 28.3 with this term
  (HEAD's march + the smoke fix -> both), i.e. no slower, likely faster at 128 registers. Dead ends (rainart): the resolve's still history on the pixel's own
  distance (7x more dark far "shafts" just outside the curtain: those were the same smoke) and haze-space averaging of
  the 3x3 distances. Harness gotcha: each `shaders reload` reloads EVERY cloud shader, the ones it does not name from
  the build's SPVs, and the combine pass has no slot: swap its SPV on disk between batches
  (`qa/waves/20261108/evidence/airsplit/ab_driver.py`).
- **The air split from orbit (2026-11-21, issue_20261121_154506 "Odd horizon darking and pixelation", branch
  qa/20261121/limbsmudge).** `cv2AirOD` is the CURVED path's column (`atmColumn`, the Chapman column of
  atmosphere.glsl, x H for metres of sea-level air), and the split is the distance where `cv2AirOD` equals the
  samples' mean optical depth, found by bisection between the eye and the mean distance (12 halvings, after the march:
  once a ray). Both replaced estimates that hold only near the ground. The column was the straight line between the
  eye's height and the sample's (`beamColumn(eyeH, h, t)`): from 428 km a limb ray's height is nowhere near linear in
  distance, so a sample at the tangent point (2 km up, 2369 km out) got 0.63 of optical depth where the path has 4.3,
  and a sample PAST the tangent point less air than one at it. The split was `meanT x odS / odM`, the optical depth
  taken linear in distance: all of a limb ray's air is in its last ~200 km, so samples spread over a few hundred km
  of the shell put the split hundreds of km short of the nearest of them, at 4-20 km of altitude. The sky pass then
  gave the cloud none to about half of the haze its samples have in front of them (the formulas offline, a ray 1 km
  over the limb: two samples 250 and 20 km before the tangent point got 0.45 of the saturated airlight where they
  have 0.79; one 300 km before and one 100 km past it 0.07 against 0.89), and the march attenuated its light by the
  split's thin air. Seen from orbit at the limb: a band of dark purple and brown streaks
  where clouds overlap in depth, in the march texels' blocks (the split is one number a texel), over the white haze
  of single clouds. **Named by knockouts at the issue's shot 1** (4.51 S 124.47 E, 428 km, field of view 1.23 deg,
  render scale 0.67): `volumetric_cloud_march` removes the band; the limb volume, the aerial volume, the far layer,
  the Sun volume, the per-pixel cloud shadow, the self-shadow cone, cirrus, fog, sky TAA, render scale 1.0 and the
  2x2 rate do not (the last two thin it);
  the cloud's radiance and transmittance (`debugview cloudrad` / `cloudtrans`, `knockout atmosphere_loop`) are smooth
  where the streaks are, and a variant with the split at the mean distance has none. **Measured** (shot 1's area, row
  means of luminance, the band's rows against the line through the 10 rows above and below;
  `qa/waves/20261121/evidence/c04/band_metrics.py`): deepest dip 7.5 -> 1.0 levels, worst 64-px column 24.0 -> 4.8,
  horizontal pixel steps of 3 levels or more 188 -> 4, largest row-to-row step 23.7 -> 9.7 (a cloud's lower edge).
  The band is now brighter than the clear limb beside it, as lit cloud behind haze is: (185, 190, 199) against
  (167, 181, 193) with the clouds knocked out; it was (175, 178, 186). Turned 90 degrees at a 16.8-deg field the limb
  clouds' contrast is unchanged (luminance std 32.25 -> 32.33 and 32.53 -> 32.53). In motion the band changes less
  from frame to frame (largest mean change in the area, a slow pan: 0.91 -> 0.53 levels; the reporter's zoom-out:
  6.2 -> 5.4). The rain-curtain view above is unchanged (its band std 3.3 -> 3.1; signed mean difference under 0.1
  level, the rest is the rain's animation). **Cost** (RTX 3070 Ti, 5 interleaved reps, the base run twice): the march
  stays at 128 registers; GPU at shot 1 18.61 / 18.68 (base) against 18.90 ms, the cloud bucket 12.74 / 12.79 against
  12.99 (reps within +-0.5); at the 50-deg orbit view (shot 4) 16.24 / 16.01 against 16.23, cloud 10.99 / 10.66
  against 10.91. **Dead end:** bisection on the straight-line column alone. It removes the dark streaks, but that
  column falls past the tangent point, so clouds on both sides of it keep a split too near: the band stayed under
  the clear limb's level in green and blue ((177, 179, 186) against (167, 181, 193)). **Not the split**: the white line on the
  sea-level limb that the dark band partly covered. At 4-50 deg fields it was the resolve's surface classes (white
  dashes, fixed: "The surface class" above, the sky's class distance); at the 1.23-deg field it is a band ~24 px tall
  from the limb volume (open, same paragraph). At the issue's shot 3 (16.8 deg) the band's dip is 7.2 -> 4.1 levels: what is left is the clear gap
  between a thin upper layer and the main band (transmittance 0.85-0.97 at shot 1's zoom, equal to the clouds-off
  frame within 2 levels).
- **Review 14 (2026-09-30):** **no dust or ice fog under the ground** in the fog march (`pp.h < cv2Ground - 30`;
  their height terms come back clamped at 0, so a sample below the surface read the densest value). Past the
  detailed terrain march's range the scene depth lands below the real surface, and from 180 km over the Ronne
  ice shelf the ice fog whitened everything beyond a hard ring ~550 km out (user snapshot 3; the radiation fog
  is exempt — it pools below the smoothed ground in valleys). With no surface at all the march ends at the
  sea-level sphere (it ran to the band's exit on the far side of the Earth). The Antarctic ice fog's land gate
  counts everything south of ~78 S as ice and tests the regional (~80 km) ground elsewhere (the shelves read
  ~0 m and were "sea").
- **Review 15 (2026-09-30, temporal stability):** **the resolved DEPTH's history is gated on the texel's whole
  shift, rotation included** (`shiftPx`): review 12 gated it on the parallax alone, which a pure turn leaves at 0, so
  while the camera PITCHED each texel took 90% of the distance of another direction (sky above the horizon, a cloud
  300 km out below it) and the sky pass split the air there — horizontal streaks and dark shapes along the horizon
  (user screenshot; yaw pans hid it, the horizon's structure being horizontal). On the sparse grid fast motion leans
  on the bilinear estimate, not the block's one sample (`blur` was `nc`: 4x4-pixel squares). Measured with
  `tools/harness/tstab.py` (docs/HARNESS.md "Temporal stability": player-speed paths vs settled references; pitch
  mean |diff| 5.4 -> 1.3, > 16 levels 10.9% -> 0.2%); the harness's `path play record=` had rendered ~12 frames per
  recorded frame (it waited on the PNG encode), which is why no earlier motion test saw the ghosting. Lowering
  "History weight moving" changed nothing measurable; the adaptive rate below 30 km (full_rate_above_km 0) cut the
  boost error 1.5 -> 1.0 at ~3x the cloud cost (8 -> 24 ms): not adopted.
- **Review 16 (2026-09-30):** **the light march has its own jitter** (another cell of the blue-noise tile, its own
  golden step): it took the VIEW march's, so a sample's depth inside a flat cloud top and its light steps' positions
  moved together and their product never averaged out — contour rings round the nadir on the Cb heads' lids from
  16 km (4 light steps over 2.5 km; light steps 8 hid them, the view step's size moved them, the storm noise did not).
  The heads still SHIMMER at a grazing Sun (two settles of one view differ by 7.4 levels at 4 light steps, 5.3 at 6,
  4.5 at 8, 0.8 with the towers off; the light LOD and lightning are not involved): each long light step lands in the
  lit skin under the top or above it. Medium's light steps are 6 (were 4). Tried: lighting heads by the path to their
  top — no effect at a grazing Sun, reverted. A variance-adaptive still history weight (x0.4 / x0.25 where the 3x3
  new samples are noisy) measured within run-to-run noise (4.85 / 5.29 vs 5.3): reverted.
- **Review 17 (2026-10-01): the "blocky far reflections" at sunset were the CLOUD SHADOW on the sea** (debug view 50,
  `oceanshadow`; knockout 256 removed them): (1) `cloudGroundShadowV2`'s dense stretch ended at 3.5 km / max(sun up,
  0.05), ignoring the Earth's curvature — ~70 km out and ~400 m up near sunset — so a deck at 1-2 km fell to the upper
  stretch's ~30 km steps and was hit or missed per texel offset (rows of unshadowed texels: a stair-stepped bright band);
  now the curved-ray distance to 3.5 km. (2) A low Sun's ~100-km shadow path made any coverage over the clear threshold
  full shadow, i.e. a binary map of the source JPEG's 8x8 blocks: the shadow reads the weather map coarser as the Sun
  drops (`gCv2WxLod`, up to mip 3, C1; written only by the shadow, so the march folds it away — 128 registers).
- **Cloud morphology (review 17, 2026-10-01; `tools/make_cloud_morph.py` -> `assets/textures/cloud_morph.rgba8`,
  march binding 20, `CV2_MORPH_BINDING`, UBO `anchorMorph`/`morph`, sliders "Morphology (orbit)" 0.8 / "(near)" 0.5 /
  "period (km)" 320, slots 234-236):** four tiling channels made from scratch (FFT noise, Voronoi on a torus),
  rank-equalised to uniform so a threshold at 1 - cov covers cov: R closed cells, G open cells, B streets, A clustered
  cumulus. `cv2MorphZ` picks them by type (decks closed; convective over the sea poleward of ~30 deg open; streets in
  some regions; cumulus fields elsewhere) through a triplanar cube projection. Far field: the morphology replaces the
  Perlin share and the map sets the cloud FRACTION over ~20 km (the early-out's mip-2 read `wCoarse`, half with the
  5-km cov; decks capped at 0.9 so cell rims open) — thresholded on the 5-km texels it moved 3.5% of an orbit view's
  pixels. The mid layer's regime takes the closed cells too (one read). Only the view march binds it (the shadow,
  beams, lightning, light volume keep the Perlin). **A second weather read for the fraction flipped the march to 228
  registers** — reuse `wCoarse`. From orbit much of what shows is the mid and high layers stacked over the low: the
  low layer's cells show (faint honeycomb, `mid_amount 0 high_amount 0`); the map's own hole shapes still dominate.
  Open: the high layer (cirrus regime) is still Perlin; the morphology is not wind-aligned (streets follow the cube face).
  **Benchmark** (`tools/cloud_stats.py`: cloud mask by brightness - saturation, Otsu; perimeter-area dimension D, object
  size exponent b, the MASK's spectral slope, holes per 1000 km^2). Eight public-domain MODIS scenes (Wikimedia Commons:
  open/closed cells, streets, popcorn cumulus, a frontal band; harness_runs/cloudref, not committed): D 1.48-1.72, mask
  slope 1.5-2.3, 3-16 holes / 1000 km^2, thousands of objects. Ours, nadir from 420 km at five broken-cloud places
  (harness_runs/fb24/nadir.satcmd): D 1.31-1.36, slope 2.5-2.7, 0.5-1.4 holes — the outlines are the 5-km map's
  coverage thresholded; the morphology moves every number the right way but little (holes +20-50%, objects +25-40%).
  Tried: the ~20-km fraction alone (inflated the coverage: fewer holes), a flatter threshold (x0.55: 231 registers
  for +15% holes). **Compare at one ground resolution** (`--scale`: the renders' clouds are half-res, the MODIS thumbnails
  sharp; at full res every render reads D ~1.33 whatever the layers): at ~1 km/px real D 1.47-1.73, slope 1.5-2.35,
  holes 1.9-9.8; ours (morph on) 1.37-1.42, 2.27-2.41, 0.6-1.3. Isolating layers changed nothing (low only = all);
  baking the coverage FRACTION into the weather cube and taking the far field's fraction from ~20 km alone (local branch
  `coverage_frac`, unmerged) changed nothing either. The remaining gap is 1-5 km structure, which the half-res march
  cannot resolve from orbit (the morphology's fine term is filtered to its mean there). The mid layer's sub-pixel haze
  takes the closed cells at its regime's area fraction (`uMid`).
- **Review 18 (2026-10-01): MEO flicker, imagery morphology, true coarse coverage.** (1) **Flicker** of scattered
  puffs from medium orbit: each visit's ray lands at another point of its 5-20 km texel (the R2 sub-texel jitter),
  and the far field's 2D reads were filtered to the footprint itself, so a puff near the threshold was hit or missed
  per visit. The far field reads at twice the footprint (`fpF`), stretched by 1/|dir.up| at grazing views
  (`gCv2Stretch`, set by the view march only), and the still history weight falls to 40% from 300 to 3000 km
  (CPU, `look2.w`). 8000 km: pixels with std > 8 levels 1.0% -> 0.31% (`tools/harness/flicker.py`,
  harness_runs/meo). The sparse vs full rate and the step size made no difference (sub-texel sampling, not steps).
  (2) **`cloud_morph.rgba8` is real imagery** (`tools/make_cloud_morph.py`; the procedural set is
  `make_cloud_morph_procedural.py`): four MODIS scenes from NASA GIBS (closed cells off Peru, open cells in the
  North Atlantic, streets off Japan, popcorn cumulus over the Amazon), cloud = the darkest linear channel minus
  the clear background (a local opening for the land scene), clear pixels ordered by blurred distance to cloud,
  Moisan's periodic component (seamless), locally standardised over ~30 km, clear stretches filled from another
  scene, rank-equalised. Credited in THIRD_PARTY_NOTICES.txt and the Attributions tab. (3) **The weather cube's
  coarse mips hold the brightness whose coverage is the TRUE mean coverage** of the fine texels
  (`cloud_v2_weather.comp`, N x N taps, `remap` push constants; mip 0, the types and precipitation unchanged;
  Coverage / clear / full are in the bake's settings hash). (4) **Far field:** the fraction 85% from mip 2
  (`wCoarse`, was 25%), the 5-km map's zero contour no longer drops a far-field sample (`cov <= 0` early-out
  only when the 20-km fraction is 0 too), and the strength sets the optical THICKNESS (`d *= 0.02 + 0.98 e^2`,
  thin parts translucent). "Morphology from (m/px)" (`morph_far_footprint_m` 1400, slot 237, `morph.z` = log2) =
  where the far field is full (in from a quarter of it), "Morphology breakup" (`morph_breakup` 0, slot 238,
  `morph.w`, pulls the far fraction toward 1/2: measured little; left at 0). Cost +0.4 ms at 420 km, +0.65 ms at
  8000 km (cloud march, 1920x1009). **What the morphology can show is bounded by the map:** from 420 km the far
  field is already full (the half-res pixel is ~1 km at fov 60), and over most of a broken region the map's
  coverage, even averaged over 20-40 km, is near 0 or 1, so the imagery only shapes the edges and the inside
  thickness; its 1-3 km structure (rims, puffs) is below the half-res pixel. The limb from 20000 km shows
  alternating half-res columns in cloud (open; not the far-field reads, the march settings, the TAA or the rate).
  (5) **The FAR CLOUD LAYER** (`cloud_v2_far.comp`, the user's design: "from afar switch to the detail textures
  instead of running the march"). What resolution buys was measured first: an HQ photo at 2x (the march at window
  resolution), downsampled, read D 1.51 / slope 2.03 / 19 holes per 1000 km^2 against 1.31 / 2.58 / 1.7 — MODIS is
  1.47-1.73 / 1.5-2.35 / 1.9-9.8. Sharper far-field reads in the half-res march gave only 1.38 ("Far-field sharpness",
  `far_sharpness`, slot 238, `morph.w` = 2^-it; left at 0). The layer: per FULL-RES pixel, the ray meets a sphere
  1.5 km up; `cv2FarColumn` (clouds_v2.glsl, a hand-kept copy of cv2FieldLow's far branch: same flowed and warped
  weather, the 20-km fraction, the morphology) gives the strength e; the optical depth is the type's extinction x a
  thickness from e (presence ramps in from e = -0.15: the march's lobes put cloud a little outside e = 0) and it is
  lit as a two-stream slab (R = a tau / (1 + a tau), a = 0.75 (1 - g), g 0.85) by the march's own `sunColorAt` /
  `skyZenithAt` (copied), with relief from e's gradient (two more columns a footprint away), the Moon and city light
  by night; the mid and high layers are sampled inside their lenses (3 heights each, placed from their own cluster
  reads) and added over it by the ADDING method (a plain attenuator drew grey camouflage over the decks). Output: full-res
  RGBA16F (`cv2FarImg`), march set binding 21, sky set binding 29 (imageLoad; the sky set's storage images 3 of 4).
  `CloudParams.farBlend` (was v1's unread hgG; `SatelliteSim::cloudFarBlend()`, smoothstep of the eye's altitude between
  "Far cloud layer from (km)" 600 and "... full at (km)" 1500, slots 239-240): cloud_march.comp fades the march's
  clouds out by it (and drops their occlusion distance once not opaque), sat_sky.frag composites the layer behind the
  half-res composite (`cloudA += farBlend L T_march; cloudB *= mix(1, T_far, farBlend)`; the air in front splits at the
  layer's distance for its share), and at 1 the v2 march and resolve are not dispatched. "Far cloud layer sunlight" 3
  (matched to the march's brightness from 8000 km, p97 232 vs 234) / "sky light" 1 (slots 241-242, `cv2.farLight`).
  Measured: 8000 km cloud bucket 9.3 -> 1.4 ms, 2000 km 11.9 -> 3.1-4.0 ms; still-view flicker at 8000 km 1.0% (start
  of review 18) -> 0.04% of pixels past 8 levels, 20000 km 1.4% -> 0.27%. **Not in the layer:** Cb towers and the
  map-fed anvil shield (storms from far orbit are the low layer's deep types), cloud shadows on the ground, rain.
  **No scene-depth test:** the half-res depth read per full-res pixel alternated over land from orbit (a dot grid
  through the layer). The march's scattered small puffs at ~2000 km (low layer, independent of the morphology: the
  margin's lobes) are not reproduced; the cross-fade band (600-1500 km) matches.
  - **The far layer from LEO; the march keeps the storms** (2026-11-30, issue_20261130_225726 "Mirrors are sharper than
    actual view graphics"). A Reflect mirror from orbit draws the far layer (cloud_refl.comp Part B, per 2x2 quad at the
    mirror's pixels), the main view drew the march up to `far_layer_from_km` 600: at 510 km the reflection's 1-5 km cells
    were sharper than the view's soft blobs. Measured at the report's shot 2 (RTX 3070 Ti, 1920x1009): the march's softness
    is the field's, not its rate -- 4x4 / 3x3 / 2x2 orbit block and render scale 0.8 / 1.0 give the same blobs (2x2 costs
    +11 ms); the 4x4 block adds a 4-px screen-door grid. Defaults now `far_layer_from_km` 200, `far_layer_full_km` 600
    (were 600 / 8900, the user's pick). The layer has no towers or shields, so with `clouds_v2.far_keep_storms` 1
    (SatelliteSim::cloudFarKeep, sent as `CloudParams.auroraLight.w`; needs unified storms and towers in the catalog) the
    march does not fade its output by farBlend: under `CV2_FAR_KEEP` (cloud_v2_march.comp, cloud_v2_cdc.comp) cv2Field
    thins every cloud by the share except the storm body (`smoothstep(-3000, -1000, sg.m)`), and past full share the bake
    drops the cells with no storm. The march, resolve, Sun volume and lightning keep running past full share
    (`cloudsV2MarchRuns()`); a ray whose shell segment meets no tower or shield bin (read every <= 20 km, cv2StormsNear)
    skips the march. Costs (GPU ms, old 600/8900 -> new; storms dropped): 400 km 21.4 -> 23.5 (both passes in the band),
    510 km 20.5 -> 22.0, 1500 km 28.6 -> 21.7 (12.1), 5000 km 26.7 -> 20.3. Storm-only at 1500 km: march 4.1 ms (6.1 before
    the per-ray skip), lightning 2.0, resolve 1.1, Sun volume 1.2. The march is still at 255 registers (it was before).
    **A mesh hides the layer:** sat_sky.frag's per-texel mesh test runs before the far composite, so the layer drew over
    every satellite model (from 16 m, the main view's Earth as a dark crescent across a mirror); it now composites only
    where no mesh is nearer than its 1.5 km sphere.
  - **The far layer lit by the march's terms** (2026-11-30/12-01, same issue; `shaders/include/cv2_far_lit.glsl`
    `cfSlabLit`, shared by cloud_v2_far.comp and cloud_refl.comp Part B). Audit, march-only vs far-only at the same frames
    (510 km oblique and nadir, 1500 km terminator, 300 km): the old layer was ~1.5x darker, blue-grey and translucent, and
    dark where the march's clouds glow orange. Causes: (1) it lit by stale copies of the march's `sunColorAt` /
    `skyZenithAt` ("keep in step") while the march reads the Sun / sky table (`cv2SunLutTex`) and since 2026-10-26 the
    sky's two HEMISPHERES (`cv2.amb`), not the zenith: the zenith x "sky light" made it blue; (2) a two-stream slab
    reflectance x a free gain instead of the march's phase / diffuse field; (3) `exp(-0.3 tau / mu)`: 70% of the forward
    peak let through, a gauze; (4) the low-Sun `mu0^(1/(1+k))` hack in place of the table's reddened Sun. And its seven
    sliders did nothing in practice: from 600 km, full at 8900, its share stayed under `far_layer_min_share` 0.03 up to
    ~2000 km. Now each slab (low; mid as water cloud; high as thin ice) is integrated through its depth at N = 6 samples
    in equal shares of 1 - T (exactly the march's sum sigma T J ds for a uniform slab), each sample with the march's key
    (table Sun x look2.y, its Earth-shadow test, the Moon by night), its droplet Mie phase (cv2MieTex, binding 24, now also
    in the mirror's set) / ice HG(0.3) / tuned lobes, `cv2MicroOrders` + `cv2DiffuseField` x the face leak
    hV = 1 - e^(-(1 - g^2) x) (without hV the slab's top glowed with the interior's whole field: ~10x), and the hemispheres'
    ambient with the march's ambVis / ambLow / ambHue; T = e^(-tau / mu); the slabs composite high over mid over low by T,
    as along a ray. What a slab cannot know (the 3D tops' self-shadow, cell sides, deck opacity) is in the seven settings,
    FITTED to the march by `tools/harness/far_fit.py` (one live app; tile statistics: 96-px tile means, the 8-px tile
    luminance quantiles, the cloudy tiles' colour; a per-tile error rewarded a grey blur and was dropped): sun 0.46, sky
    0.75, density 0.26, slant 0, coverage bias -0.19, softness 1.7, low Sun 0.21 (score 3.21 at the march's own gains ->
    1.24; old model 1.41 on the per-tile metric). Cloud colour of the top 20% tiles within 1-3% at 510 / 1500 km; 300 km
    oblique still ~30% bright. Climb 150 -> 700 km over one place (`far_climb3`): blend vs march indistinguishable at
    frame scale, crisper cores from ~550 km; 1500 km shipped 21.6 ms vs march 27.5, the terminator's anvils kept (storm
    keep). Far pass ~1.9 ms (was ~2.2). Left: tower shadows cast on the far layer (the march draws grey streaks behind
    towers from ~550 km), cloud-scale relief at a grazing Sun.
  - **Mid cloud over low cloud never darkens it** (2026-12-30, issue_20261229_192100 "Looks like some other cloud layer is
    coming up here", 845 km over a hurricane; `cfOver` in `cv2_far_lit.glsl`, used by cloud_v2_far.comp and cloud_refl.comp
    Part B). Past 400-3000 m a pixel the mid layer's cloudlets are near-binary sheets of tau ~7. Composited over the low layer
    as Lm + e^-tau Ll they were grey-blue patches in the hurricane's shield (22% of its opaque pixels) and in frontal decks
    (4%); `mid_amount 0` removes them. e^-tau drops the light a cloud passes down on another one and gets back, so over the
    low cloud's share of the pixel the pair is now max(Ll, Lm + e^-tau Ll): 0.00% in both. Over clear ground the terms are
    unchanged. Fading the mid layer by height where the low cloud stands above it cleared the shield but not the fronts (same tops).
  - **The far layer's light is seen through the air in front of it, and its density follows the Sun** (2026-12-08,
    issue_20261208_232440 "Day clouds read as blue": zooming out from 273 km over a tropical Pacific deck, 8 N 149 E,
    Sun 75 deg, the reporter's `far_layer_from_km` 200 / `full_km` 400). **The blue is the far layer, not the air or
    the march.** Same ground patch, same pose, altitude sweep (`qa/waves/20261208/evidence/c02/patch2.py`): the
    brightest 5% display R/B 0.985 (273 km), 0.984 (300), 0.968 (350), then 0.840 from 400 km on, flat to 0.811 at
    9,259 km: the step is the far share, not the aerial-perspective volume's 1000-km cut (no step there). The march
    alone (far layer off, `wait 300` for the clipmap to refill), same patch: 0.980 / 0.979 / 0.967 at 600 / 2,277 /
    9,259 km, white and opaque at every altitude; the far layer alone at 273 km: 0.842. Two causes: (1) the layer's
    light had NO extinction by the air in front of it (cloud_v2_far.comp), while sat_sky.frag adds the haze up to its
    sphere (`tFarL`) x (1 - T), as for the march, whose samples each carry `cv2AirOD`: now x e^-(the same curved
    column, eye to the 1.5-km sphere); (2) the deck itself: `far_layer_density` 0.26 (the 2026-11-30 fit) makes it a
    translucent quarter of the march's optical depth, broken and see-through to the blue sea and haze. (1) is fixed:
    R/B 0.834 -> 0.861 at 600 km, the reporter's shot 1 area 0.836 -> 0.864, shot 2 0.907 -> 0.930, shot 3 (273 km)
    unchanged; clear sea within 0.6 level; the cloudy Earth under the limb from 400 km 3-6 levels darker (its clouds
    now behind the limb path's air, as the march's are), the sky above the limb unchanged; far pass 0.84 -> 0.81 ms
    at shot 1 (separate launches). (2): one constant density could not fit both (far_fit score, fit views / deck:
    0.26 -> 1.05 / 1.36, 0.5 -> 1.22 / 0.68, 1.0 -> 1.43 / 0.41). The fitted density is not a property of the deck
    but of the light: it stands in for the 3D tops' self-shadow, which a uniform slab cannot cast, and all four fit
    views have the Sun 6 deg up. Turrets of aspect ~1 shade a share 1 - e^-(tan zenith) of the field (all of it at a
    grazing Sun, none at noon), so `cfDensityScale(mu0)` (cv2_far_lit.glsl, used by cloud_v2_far.comp and cloud_refl.comp
    Part B) applies the setting in that share of its log: tau x density^(1 - e^-(tan zenith)). Grazing / night / the
    fit views: the fitted factor, unchanged (fit-view scores identical to 4 decimals); Sun 75 deg: x 0.26^0.02, the
    column's own depth. No new setting; "Far cloud layer density" (slot 253, same range, default 0.26) is now "the
    slab's depth under a low Sun". far_fit.py has this deck as its fifth view (E600deck, loaded from the issue: Sun 75 deg)
    and `--iters`; one round with it moved sky light 0.75 -> 0.99, softness 1.7 -> 2.27, low Sun 0.21 -> 0 for a total
    1.55 -> 1.50, trading C1500 (0.19 -> 0.40) for D300 / B510 (-0.24): not adopted, the seven defaults stand. Same
    live app, same views (`fiteval.py`): four fit views 1.107 (before) / 1.107 (after), deck 1.193 / 0.445. Reporter's
    shot 1 area R/B 0.836 (before both) -> 0.855 (air) -> 0.964, shot 2 0.907 -> 0.929 -> 0.980, shot 3 0.980 x3.
    Sweep, the reporter's 200 / 400 km: every adjacent step <= 0.014 (350 -> 400 was -0.100; then 0.959 flat to 0.955
    at 600, 0.947 at 9,259 with defaults); brightest-5% luminance across the hand-over within +2.6% / step (was -8.9%).
    Left: the far deck's darker half is still bluer than the march's (top-50% R/B 0.89 vs 0.97: its gaps and thin
    edges show the sea), and the clear-sea share of broken cumulus is unchanged by this (F510noon, Sun 60 deg: march
    0.019, far 0.024 before / 0.023 after at 5 levels; 0.111 / 0.103 / 0.102 at 10). Far pass at shot 1, interleaved
    in one app: 0.836 -> 0.839 ms. Limb from 400 km within 1.5 levels per row of before, the sky above it 0.0; the
    sea's cloud reflection (searefl, unchanged shader) and a Reflect mirror's face (cloud_refl.comp) unbroken.
  - **The city light under the cloud reads the night map through a cubic B-spline** (2026-12-12,
    issue_20261212_225127 "a very pixelated cloud grid"; `common.glsl textureBspline`, used by `cfSlabLit` (far layer,
    cloud_refl.comp Part B) and the march's city term). The map at mip 3 (39 x 29 km texels at 42 N) stays the light's
    spread; read bilinearly, `cityBrightness`'s saturating raw / (raw + 0.08) turned each texel's tent into a flat-topped
    square, and from 728 km at night (41.6 N 1.6 E, the far layer at full share) the lit deck over Spain / France was a
    grid of soft squares one to two texels wide (24 x 30 px at the frame's centre, 1.16 / 1.29 km per px). Knockouts at
    that shot: the far layer's transmittance has no grid, its radiance does, "City light on clouds" 0 removes it, the
    read at mip 1 shrinks the squares 4x. The march showed the same squares, softer, from 120 km. The B-spline is C2
    across the texel lines and keeps the mean (weights sum to 1; the spread grows by 1/3 texel^2 of variance). Measured
    (city term = frame - the same frame with the term off, 600 x 500 crop, band 1.5-6 px): band RMS / mean 0.197 ->
    0.135, gradient-orientation peak / mean 1.57 -> 1.31 (the two lattice directions gone); the term's mean +6%. Over a city
    core the term moves little (a CPU model of the map over France: Toulouse 0.693 -> 0.676, rural -14%, regional mean
    +3..9%); at the issue's 14-km overcast over Toulouse the frame is unchanged (diff 1.06-1.10 levels vs 1.03 between
    two captures of the old shader). Cost (RTX 3070 Ti, 1920x1009, render scale 0.67, 3 interleaved reps): far pass
    2.106 -> 2.106 ms at 728 km; march 1.10 -> 1.15 (728 km), 5.13 -> 4.98 (120 km), 4.11 -> 4.16 ms (14 km), GPU total
    within the reps' spread at all three; registers 255 -> 255. Still bilinear at mip 3: the sea's
    cloud reflection (cloud_v2_searefl.comp), the lightning pass's ambient and the march's fog / dust city term (mip 3-4,
    linear in the map: no plateaus).
  - **Horizon banding, sparse-block depth, per-ray grazing handoff, and limb feathering** (2026-12-01,
    `issue_20261201_202332`, plus `issue_20261201_201332` shot 2). Three cloud-side causes combined on the orbital limb:
    (1) `cloud_v2_resolve.comp`'s sparse-orbit resolve (`sparse_block_orbit` 3/4) took a single block-constant
    `dW / dWs` depth for the whole 4x4 block's reprojection and `outDepth`, so `sat_sky.frag`'s `tAirFrontM` air split
    stepped in 4-render-px (5-swapchain-px) horizontal bands across curved horizon clouds; `cloud_v2_resolve.comp` now
    computes per-pixel bilinear opacity-weighted depth at `posS` on sparse grids (and position-weighted `dClsW / dClsWs`
    in the class-filtered path), removing 88-97% of the 5-px stripe power even with the far layer disabled.
    (2) Under `CV2_FAR_KEEP` the global altitude `farBlend` left the volumetric march active at 1000-2500 km grazing
    horizon angles (where `cv2FogDust` also ran unthinned), producing coarse blocks and a double horizon; `cv2FarShareAt`
    (`common.glsl`, `#ifndef SKY_LITE`) ramps the per-ray far share toward 1.0 as `mu` drops from 0.28 to 0.10 (faded in
    over `baseShare` 0..0.12 for smooth climbs), `cloud_v2_march.comp` skips non-storm rays once `gFarK >= 0.999`, and
    `cv2FogDust` thins by `1.0 - gFarK`.
    (3) `cloud_v2_far.comp` now feathers grazing limb clouds by `limbW = smoothstep(0.0, 0.075, muRaw)`, lets the grazing
    footprint widen (`t * pixAng / max(muRaw, 0.04)`), damps limb relief `* smoothstep(0.04, 0.18, muRaw)`, and
    `sat_sky.frag` composites `cloudFarImg` with a 4-tap bilinear `imageLoad` (guarded `#ifndef SKY_LITE` to keep
    Planetarium at 205 KB / 225 KB budget). Measured (RTX 3070 Ti, 1920x1009, `harness_runs/qa-c03-final2`): GPU frame
    time dropped across all three benchmark shots (shot 1 20.88 -> 16.72 ms, shot 4 17.08 -> 13.84 ms, shot 5
    25.96 -> 22.45 ms).
- **Review 19 (2026-10-01): ONE cloud placement at every distance.** Climbing straight up over one place, review 18's
  clouds were REPLACED between ~35 and 450 km: the near field (the cells thresholded by the 5-km map) and the far field
  (the imagery thresholded to the ~20 km fraction) were two placements switched by the pixel footprint (`farK`). Measured
  with `tools/harness/climb.py` (docs/HARNESS.md "Climb consistency"): detail seen from 40 km correlated ~0 with any view
  from 450 km up. Now `cv2FieldLow`'s placement is the near field PLUS the imagery at a fixed share ("Imagery share",
  `imagery_share` 0.5, slot 235, `morph.y`: 0.3 x it x clamp(zMs) in field units, zMs = the Perlin / morphology mix of
  "Morphology (orbit)"), thresholded at 1 - max(cov, 0.5 x the ~20 km fraction), the same at every footprint; a wider
  footprint only filters it. Cells too small for the pixel become PARTIAL COVER (`presFar` = 0.5 + (field - thr) /
  (2.5 sigU), sigU the cell variance the mip averaged away), the sub-pixel haze's opacity — never a second placement.
  `farK`, the far thinning (`d *= 0.02 + 0.98 e^2`) and "Morphology from (m/px)" are gone (`morph.z` unused).
  `cv2FarColumn` computes the same field and fraction (`CV2Far.frac`, the far layer's optical depth x it). EVERY consumer
  binds the morphology now — `cloud_march.comp` 22 (the ground shadow: shadows fell under the old placement), beam
  occlusion 9, lightning / light volume 20 — or its clouds sit elsewhere. Climb (user snapshot, fov 40): r vs 40 km at
  1500 km -0.06 -> 0.72, vs 200 km at 2500 km 0.25 -> 0.57, worst step 0.49 -> 0.70; close-ups match review 18's;
  cost unchanged. Tried first and dropped: the imagery ALONE everywhere (consistent, but the map-driven cumulus masses
  became scattered puffs and stratocumulus decks flat pancakes — the near look the user liked). **Resolve:** a pixel
  with no cloud of its own reprojects at the nearest cloud distance of its 3x3 new samples (`dNear`): at infinity, in
  motion low over small puffs, its history came from where a puff had been and the parallax floor (50 km) called it
  still — every small cloud smeared into a streak and faded (snapshot 2: walk |diff| vs settled 5.2 -> 3.1).
  **The sea:** the sky reflection's march was gated on reflStr (Fresnel ~0 within ~34 deg of the nadir) and the foam and
  surf take reflColor as sky light, so at dusk a hard light-blue disc sat under the observer; the open ocean's water level
  decoded to 2e-5 m (a "lake"); reflected clouds come only from on-screen texels.
- **Review 20 (2026-10-01, the user's night snapshots over SoCal):** **dust is lit by city light and the moonless sky
  at night** (cloud_v2_march.comp fog/dust march; the fog had city light, the dust only the Moon): from inside its band
  (eye under ~1.5 km) a long horizontal path through it hid the city-lit sky and gave nothing back — a near-black band
  along every night horizon that vanished on climbing (horizon 7 -> 42 levels; dust off reads ~60), and where a far
  cloud's half-res silhouette hid the dust behind it, a pale blocky band (snapshot 1: lower contrast now, its blocks
  remain). The dust reads the night map at ~80 km (`mix(3, 4, fd)`), `kDustCityK` 1. **The resolve reads its history
  Catmull-Rom** (sky_taa.comp's 9-tap form) and **"still" is stricter**: the moving weight, the tight box and variance
  clipping ramp in from 0.05 / 0.05 / 0.1 px of parallax (were 0.25 / 0.3 / 0.5). Climbing at the player's Q speed,
  horizon clouds 30-100 km out move ~0.1 px a frame and kept the still weight and wide box, so depth errors built up
  into a soft vertical smear (snapshot 4, beside the Reflect beams — not the shafts: shafts off changed nothing):
  tstab rise 0.87 -> 0.65 (full rate 0.51 at +5.8 ms), review 15's scenarios 1.21 -> 1.18, still floor unchanged.
  The adaptive rate's parallax threshold is not the lever there (0.2-1 px identical: nothing passes it).
  **Review 20b — the "chunkiness":** (1) **the resolve also clamps history in plain RADIANCE** (the new samples' rgb
  box, same slack): the mean-colour space divides by opacity (floor 0.02), and inside the Reflect beams every clear
  pixel carries shaft light at ~0 opacity, i.e. x50 there — a cloud-edge history texel clamped up to it came out as
  bright blue-white 2x2 blocks along every cloud edge in motion (user snapshot, 5.4 km over the Anchorage site; rise
  >16 levels 1.0% -> 0.1%). (2) **The resolved distance is the 3x3 new samples' opacity-weighted mean** (`dW/dWs`),
  in motion and into the still history: a translucent haze's mean distance is a noisy per-ray estimate, in motion a
  sparse block took its one sample (the depth history is still-only, review 15), the sky pass split the air tens of km
  too near, and dark 2x2 blocks flickered along distant cloud edges (snapshot 2, 11 km; debugview cloudairsplit in a
  `path play record=` shows it — transmittance and radiance were smooth). Still, the same noise left a thin dark
  stair-stepped line there and blocks in the horizon band (snapshot 1). Still-view flicker (420 km limb, 2000 km
  nadir) identical; review 15's set 1.21 -> 1.18.
  **Still along the ray too** (2026-11-22, issue_20261122_213657, `cloud_v2_resolve.comp` end of main): the distance
  history is kept only while the eye's move ALONG the texel's ray is under 0.1% of the distance (60 m/s at 1 km), beside
  the parallax and shift gates. The parallax is the eye's move ACROSS the ray, 0 at the point the eye flies toward: in
  fast flight (40-65 km/s, ~1 km a frame) the texels round the screen centre kept 90% of a distance the eye had since
  closed, ~9 km too far, and the flashes' light (lightning.frag, the composite's distance) read the cloud there
  kilometres inside the tower: a black disc 10-30 px wide at the screen centre on every flash-lit cloud, grey with
  `clouds_v2.lightning_light 0`. A still view and a walk are unchanged (cm a frame against km).
- **Review 21 (2026-10-01):** **Sunset ground shadows** (`cloudGroundShadowV2`): the low stretch takes as many steps as
  keep them <= 2.5 km (20-60, read at 1.2x the step, <= 3 km). At a 0.3 deg Sun the stretch is ~200 km and a 1-km cloud's
  height band holds the ray for ~190 km: at 20 steps of ~10 km each step that landed on a small cumulus drew its own disc,
  one cloud's shadow a chain of separate ellipses (user snapshot, 8 km at sunset). Now one long streak (a faint ladder
  remains on thin ones). +2.3 ms of cloud march in that view, nothing above ~17 deg of Sun. Tried: the step's whole length
  as the footprint (the scattered cumulus averaged away: no shadows) and per-frame jitter (needs the sky TAA, which is OFF
  below render scale 1 — the user runs 0.85). **The far cloud layer's light** ("Far cloud layer sunlight" 10, was 3;
  "sky light" 0.3, was 1): from orbit most of a cloud pixel is the haze in front of it, and at 3 the layer's own light was
  a third of the march's and its blue sky term dominated (debugview cloudrad, cloud cores: far R/B 0.76 vs march 1.43) —
  bluish clouds from ~1500 km. The orbit grade is not involved. At 10 / 0.3 its radiance matches the march at 1460 km and
  its image at 3000-8000 km (review 18's "3" was matched on p97 at 8000 km, where few pixels are cloud). Saved settings
  keep the old values. Also: partial cover is an area mix in the layer (share x full-depth light), not one thinner cloud
  (no visible change here). **Sea:** waves out to "Sea wave range (km)" (`ocean_wave_range_km` 100, slot 237, UBO
  `oceanWaveRangeM` = v1's unread marchSteps; was a fixed 3-8 km) and "Sea wave sharpness" (`ocean_wave_sharpness` 0.1 since 2026-10-20, was 0.5,
  slot 243, `oceanWaveFootK` = v1's unread lightSteps: x the footprint the octaves are filtered at; 1 = review 14); +0.1 ms.
  The reflection no longer decays with distance (exp(-d / 40 km), from the first waves). The reflected clouds' screen fade
  lies just OUTSIDE the frame (review 19's fade inside it took every row's last 8% off the clouds at a horizon view:
  bright bands at both edges). Open: the dark line where an overcast's far underside meets the sea horizon (not the sea
  shading: oceansurf is uniform there). Note: a harness `set clouds_v2.dust_amount` changed the whole scene there (clouds
  and Sun gone) and `knockout +fog_layer` nothing — not understood.
- **Review 22 (2026-10-02, the user's notes + snapshots 1-9 = profile_log records 9-17, record N = snap N - 8;
  plan in `.plans/REVIEW_22_PLAN.md`):**
  - **Cumulus lobes taper with height** ("Cumulus lobes (bottom)" 0.2 / "(top)" 0.07, slots 244/245, keys
    `cumulus_lobes_bottom/_top`, UBO `farLight.zw`): on convective types they replace "Lobes (3D)" (form.x, same
    units) over smoothstep(0.2, 0.9, zeta) of the cell; the old 0.8 -> 1.25 rise with height is gone. The old look
    is ~0.26 / 0.40. Tops are now smooth domes over lumpy bases.
  - **Rain falls ~10 m/s** near (8.4 in far layers; was 8). It cannot follow the rain rate: a drop's offset is v x t
    with t up to 600 s, so any change of v moves every drop at once.
  - **Rain-only samples take the thin-ice path** (one sample per two coarse steps, no fine steps, light LOD): under
    the record-10 storm the cloud march was 22 ms, ~15.5 of it the shafts' fine steps; 31.3 -> 20.2 ms GPU total.
  - **Drops follow the rain volume**: cloud_v2_lightning.comp's workgroups 1-4 fill a 32 x 32 rain-rate map (40 m
    cells, +-640 m about the eye at its height, `cv2RainMap` + `cv2RainWgMax` after the flashes in the flash
    buffer; host offset `kCv2RainMapOffset`); each drop layer reads it at its own point (`rainMapAt`), so a shaft's
    drops appear in the far layers first. It replaced a cv2FieldLow at the eye PER PIXEL in cloud_march.comp
    (cloud bucket ~20 -> ~12 ms in the storm). The rain ambience reads the map's centre +-120 m on the host;
    `terrainFrame.w` is no longer written.
  - **Heavy rain under the dominant towers**: `gCv2RainCore` (set by cv2ColumnSigma, read by cv2FieldLow's rain
    branch; cv2Field calls them in that order — any other caller of cv2FieldLow sees 0) is a core under each
    anvil-reaching tower's base, 2.5x longer downwind; the shafts take max(map rate, core) at up to 2x density.
    The tower search now runs down to the ground while it rains (it stopped at 400 m). The curtains read 1.5 mips
    coarser with a softer threshold (the striped on/off pattern).
  - **Rain falls only from cloud drawn over its column** (2026-11-04, issue 20261104_020642 "Precipitation does not
    map to clouds"): the map's rain (not the tower cores) is x `under` = smoothstep(0, 0.08, mBase), mBase the body's
    margin at the base before the lobes (cv2FieldLow: the convective profile's req0 against the cell-capped strength
    min(e, 0.3 + 0.7 cells), a deck's raw e; recomputed in the rain branch from values already read, ALU only),
    faded to 1 for sub-pixel footprints (300-2000 m, as the shaft's own mean). It keyed on the 2D strength e alone, so
    in a dense storm field it hung in the gaps between cells, where the profile leaves no cloud: a grey curtain with a
    flat top (the type's base + kCv2RainIntoM) under open sky, and drops at the eye there (at the shot, 2100 m: rain
    0.21 with tau_up 0.017 -> 0). The particles need no change of their own: the rain map they read IS this field at
    the eye's height (cloud_v2_lightning.comp workgroups 1-4), so particles and curtain are one system; the radar too.
  - **The Sun behind the clouds toward it** (`CloudParams::sunCloudT`, was the unread `cloudsV2`): the lightning
    pass's thread 1 marches 400 km toward the Sun from the eye (below the shell top; 1 above it) into
    `cv2FlashPad2`; the host eases it (0.15 s, `sunCloudTEased`) into the UBO. It multiplies the Sun disc, glare,
    corona and lens flare (min with the pixel's cloudBlock), the Sun's bloom seed (`sunRefIntensity`), the direct
    in-scatter of air within ~50 km below 8-14 km AND within ~3 km of the eye's line to the Sun (sat_sky.frag; over
    the whole sky one cumulus in front of the Sun would darken everything), and the key light of RAIN samples within
    ~100 km (the rain phase's sharp forward lobe drew the Sun's disc in the shafts; with rain_amount 0 the glow is
    gone). A dim, soft glow remains.
    Bounding the key light of ALL cloud samples near the Sun's direction was tried and reverted: it punched a dark
    hole where the cloud toward the Sun is thin. Harness `state` -> `clouds_v2.sun_cloud_t`.
  - **No concentric rings round the nadir** (snap 8): the ray's start jitter now spans the COARSE interval (two
    steps); over one step the coarse lattice took half its phases and a thin deck seen from above was skipped at
    some, found at others. Test: a 30% change of "Step base" moved +-16-level bands before, 2 levels after
    (`harness_runs/r22_ringdiff*.png`). The fine restart's jitter is fract(1.618 j + 0.5). A per-interval sample
    position or a second blue-noise read flipped the march to 222 registers.
  - **"Fast-flight cloud LOD"** (slot 246, `fast_flight_lod`, default on; state `clouds_v2.fast_lod`): boost held
    and moving, or > 150 m a frame: <= 2 light steps, 60% of the iteration budget, a 1.5x base step. Only -0.5 ms
    climbing through the storm in the harness. Value 2 = whenever the eye moves (> 2 m a frame), boost or not (the
    harness holds no keys): boosting at record 10 (109 m, ~11 m a frame) cloud march 11.5 -> 9.8 ms but tstab boost
    1.80 -> 2.35 and the worst frame unchanged (~26 ms; `path play`'s `gpu_worst_frame_ms`: the spikes are the
    cloud march, 18-22 ms against a ~12 ms mean).
  - **"Foveated full rate (radius)"** (slot 247, `fovea_radius`, morph.z, default 0): an experiment — centre tiles
    at full rate while moving made strafing WORSE (tstab 1.60 -> 2.10) at the same cost. Left off.
  - **Far cloud layer**: the key light's reflectance is the two-stream slab's at the beam's incidence (`slabRmu`).
  - Looked at, not changed: snap 4 (record 12, 14 km) is the anvil lid's own horizon with the high layer seen past
    it and a taller storm beyond (debug view 7); snap 7 (record 15) shows no visible flicker in the harness (0.04%
    of pixels past 8 levels, on lit cloud bottoms under a 2-deg Sun); review 21's `set clouds_v2.dust_amount` "blanking"
    is the cloud history's reset (one noisy frame, then recovers; the settings hash includes it); snap 6 descending (record 14, tstab `fall`
    3.8 vs `rise` 1.8): history lag as the deck expands toward the eye, and the sky TAA's band as the eye's height
    changes.
- **Review 22b (2026-10-02, the user's follow-up):** **the Sun hidden by a storm, and the clouds in front of it
  dark:** at record 10 the composite's cloud transmittance toward the Sun was ~0.005 — the glow was the clouds' OWN
  forward-scattered light, the light march (a few km) not seeing the storm between them and a low Sun. The lightning
  pass's Sun march now writes a PROFILE (`cv2SunProf` in the flash buffer: its length + the optical depth from the eye
  at L (k/16)^2, k 0..16; the march includes cloud_lightning.glsl at binding 12): a cloud sample near the eye's line to
  the Sun takes exp(-(depth beyond its point)) on its key light, faded by its distance from the line (Gaussian, 2 km;
  8 km darkened a sunset-lit deck 3 km above the line). Clouds beyond the blocker keep their light (silver linings).
  The first cut overwrote the profile's last value with 8 after a full march (every cloud near the Sun line went
  dark): fill only after an early out. 128 registers. **Clouds through satellite meshes:** sat_sky.frag skips the cloud
  composite on a mesh pixel when the cloud's distance (|alpha|, km) is beyond the mesh — the march clamps only to the
  half-res depth (thin panels and truss missed) and the far layer has no depth test. **Go to:** 0.8-2.5 s
  (`followFlightDuration`), the view eases from where it looked to the satellite over the first third, and the arrival
  point is on the line from the satellite back to where the flight came from (`followFlightAlign`), so it settles in
  the facing it approached with. **Far sea:** the reflected clouds are averaged over 5 taps along the screen's vertical
  (spread by distance and roughness) and lean 30% more to the sky's own reflection past 3-30 km: a mirror finish to the
  horizon.
- **Review 23 (2026-10-02):** **Go to flies straight along the line of sight** when the Earth is not in the way
  (`followFlightLine`): the distance to the satellite closes by a constant ratio, along the start's line, onto the arrival
  point on that line; the arc (kept for a satellite behind the Earth) ended in a vertical climb to a point beside the
  satellite, where the facing came from a near-zero horizontal view and spun. The follow aim's facing keeps the previous
  one near the zenith / nadir (`setView`). **The aim is FREE on arrival**, held in the satellite's frame
  (`followBasis*`), so the satellite stays put on screen without the lock. **The sea's body** (kSeaBase, the crest and
  the subsurface term) is lit by the Sun + sky irradiance on the sea (`seaE`, as the foam), not by the cloud shadow alone:
  it kept its noon brightness up to the terminator and read cyan at sunset. **Sea grid:** a periodic 2D warp of the whole
  wave field (24 / 8 cells, `seaNoise2P`) and each octave's second component on a 45-degree lattice; the warp the
  octaves had was a shift along the diagonal only, and the ridges read as a square grid.
- **Review 24 (2026-10-02, the user's snapshots = profile_log records 2-7, harness_runs/r24_snaps.jsonl):** **Go to
  rides the OBSERVER'S line of sight both ways** (the parked ground observer to the satellite, re-aimed every frame;
  `followHomeEcef`, `followFlightS0/Delta0`): the distance changes geometrically, the arrival offset is on that line,
  and the way home keeps the satellite in view for ~60% before turning to the saved view, so a flare the observer
  sees stays in view in and out (benchmark: snap 3, Starlink Gen3 Direct-to-Cell n=7350). **Far-sea ripple**
  ("Far sea ripple", slot 248, `seaTune.x`): where the footprint filter has removed the wave octaves, a ripple normal
  tilted along the view, its cells ~3 along-view footprints (resolvable, so no aliasing; long thin bands on screen),
  on the waves' lattice with periods dividing kSeaCells — the far band was a mirror. "Sea warp" / "detail" (249-250,
  defaults 3.5 / 1.2: 4.5 stretched the ridges in places). **The far cloud layer was ~0.2 clearer than the march**
  (mean transmittance 0.76 vs 0.58 at nadir from 900 km): the march's 3D lobes put cloud past the 2D field's edge.
  "Far cloud layer coverage bias" (0.12, slot 252, `farTune.y`, field units) matches it (0.580 vs 0.576 nadir,
  0.43 vs 0.41 oblique at 668 km); "slant coverage" (251, apparent cover 1 - (1 - f)^(1 + k tan z)), "density" (253),
  "edge softness" (254). **Its key light went as mu0** (a flat slab) and went dark ~200 km before the terminator where
  the march's 3D tops stay lit: mu0^(1 / (1 + "low-Sun light")) (255, 0.5; far/march by strip across the terminator
  0.3-0.66 -> 0.92-1.23). The "Flat layers" sliders are v1's 2D layers: drawn only in reflections / probes, SKY_LITE
  and Potato, not the main view while the march runs. **Exposure from orbit**: the lit gate 0.08 -> 0.04 (review
  23's darker sea fell under it) and the lit target 0.42 -> 0.47 (snap 4: -1.37 -> -1.09 EV).
- **Review 24b (2026-10-02, records 8-9):** the far layer's defaults are the user's tuning (full at 8900 km, slant 0.91,
  bias 0.12, density 1.2, low-Sun 0.38, sunlight 4.1, sky 0.6). **Go to on moving satellites** (benchmarked at 1x,
  view-to-satellite angle per frame, harness_runs/r24b_goto2): the arrival takes the offset where the flight ends (the
  line rotated during the flight: a 1.4 deg jump on landing), and the way home stays on the satellite to the end and
  lands looking at it (turning back to the start's view swung the camera up to 55 deg while zooming out); 0.0 deg
  both ways. **The sea's waves fade with altitude over 20-60 km** (`altFadeW`; was 3-8 km, a pop of the wave texture
  and glitter path descending through ~7 km); the footprint filter does the rest. Mirrored features keep 3-8 km.
- **The far layer's edge is the march's ERODED edge (2026-10-21, issue 20261021_173412: "2D and volumetric clouds do
  not match", climbing 980 -> 6656 km over 7.9 N 131.8 E).** At the shipped "Detail" 0.77 the march draws cloud only
  where a column's density at the cloud's widest point survives the mean erosion; the coverage it draws moves a lot
  with "Detail" (from 980 km: 94% of the frame at 0, 37% at 0.77, 17% at 1.5). `cv2FarColumn` thresholded the plain
  field at `1 - covT - bias`, i.e. ignored the erosion and the convective profile, and the review-24 bias (+0.12, tuned
  against a march with less erosion) pushed it further: the far layer had 90% cloud where the march had 45%
  (r 0.59 at 980 km). Now it finds the margin xeMin at which cv2FieldLow's eroded density is positive (10-step
  bisection on the same terms: small-cumulus lift, eS / capS, reqMin from eB, flatK / convW, phK / phP, subPix /
  presFar, the mean erosion with billow and wisps; lobes left out) and the pixel share ramps up from there over
  1.25 sigU (+ a lobe width while the cells resolve). "Far cloud layer coverage bias" defaults to 0 (was 0.12; a saved
  settings.json keeps its own). Kept in step with cv2FieldLow BY HAND. Measured (`harness_runs/iss173412`, march alone
  vs far layer alone at the same altitudes, red > 0.6 cloud fraction / 3-px-blurred r): 980 km 0.44 / 0.36 r 0.93,
  2200 km 0.31 / 0.28 r 0.96, 5000 km 0.19 / 0.18 r 0.97, 9000 km 0.13 / 0.13 r 0.99 (before: 0.45 / 0.90 r 0.59, 0.32 /
  0.86 r 0.55, 0.19 / 0.61 r 0.59, 0.14 / 0.37 r 0.86). A diagnostic far shader that integrates cv2FieldLow down each
  ray (`harness_runs/iss173412/mkdiag.py`) checks the edge against the march at any "Detail" (mask IoU 0.78 / 0.95 / 0.69-0.75
  at 0.77 / 0 / 1.5).
- **The far layer's image also holds the sea's cloud reflection** (2026-11-15, `cloud_v2_searefl.comp`; terrain.md "The
  reflected clouds come from a low-resolution march"): two quarter-res regions at its top-left, written only on frames the
  far layer does not run (`CloudV2Params.shade.w` says which; the dispatch sits with the far layer's, pass timer "lut_far").
  Anything that makes the far layer run lower down must move the reflection out of this image first.
- **The far-layer pass is skipped below a visible share** (`clouds_v2.far_layer_min_share` 0.03; 0 = the pass from "from"
  up). `cloudFarBlend()` returns 0 below the threshold and rescales above it (continuous, still reaches 1), so the pass
  starts at ~1450 km with the user's range 600 .. 8900 km. The far layer is cross-faded with the march, which draws the
  same clouds: at a share s the image moves by s x (far - march), under a level below a few percent. Measured at
  issue_20261122_114811 shot 1 (1037 km, the share there 0.004; RTX 3070 Ti, 1920x1009, interleaved, 3 reps): 35.40 ->
  33.52 ms GPU (`lut_far` 1.65 -> 0), image diff mean 0.26 against 0.35 between two captures of the old setting.
  History: 2026-11-09 (issue 20261109_184851, commit c1bb3a8) the threshold was 0.004 (`far_layer_min_blend`, pass from
  ~905 km: at 733-850 km the share was 0.0008-0.003 while cloud_v2_far.comp cost 2.1-3.1 ms); raised and renamed
  2026-11-22 (c17 perfpass; the new key so saved settings, which carry the old one, take the new value).
- **Review 25 (2026-10-02, records 10-12):** **a straight line across the sky in the clouds** (from under / inside a deck
  at 65 S) was review 22b's Sun-path darkening, applied only for cosSun > 0: with samples within ~2 km it was full on one
  side of the great circle 90 deg from the Sun and off on the other (debug view cloudrad stepped; transmittance and the
  air split were smooth). (The one-ray profile is gone since 2026-10-10: see the Sun shadow grid below.) Behind the eye the distance to the eye's Sun RAY is the distance to the eye (continuous at
  90 deg); sat_sky.frag's near-air dimming doubled it there (also fixed). **Far-sea ripple cells are 5 along-view
  footprints** (3 drew value-noise blocks ~3 px tall: "pixelated") plus a component on the 45-deg lattice.
- **The Sun shadow grid (2026-10-10, replaces review 22b's profile; user snapshots = profile_log records 10-12,
  harness_runs/sunshadow/snaps.jsonl, snaps2.jsonl):** cloud_v2_lightning.comp's workgroups 5-8 (the dispatch is 9)
  march a 32 x 32 grid of parallel rays toward the Sun, 250 m apart across it about the eye, and store the Sun's
  TRANSMITTANCE beyond 17 points of each ray (`cv2SunGrid`, appended to the flash buffer with `cv2SunWgMax`: each
  workgroup's largest optical depth, all 0 = the march skips the block; ice at the light march's 0.2; `cv2SunProf`
  now holds only the rays' length [0] and the two axes [2..7]). A cloud sample takes the four rays around it
  (bilinear) at the point where its own light march ENDS (2 x `cv2.light.x` further along; 0 for thin ice, which
  has no light march), fading out 3-3.9 km from the eye's line. The profile was ONE ray applied within a 2-km
  Gaussian of it, from the sample's own point: (a) the Sun slipping behind a cloud's tip darkened every cloud within
  ~2 km of the eye's Sun line — 340 m of walking turned the whole overhead cloud dark blue-grey; (b) the blocking
  cloud took its own depth twice (light march + profile), so the spot the Sun stood behind was the darkest. Thread
  1's own ray still gives the Sun DISC's transmittance (`sunCloudT`). With the offset at 0 the grid draws each near
  cloud's self-shadow as hard radial wedges converging on the Sun: the offset is what keeps them out.
  **Three things keep it from aliasing** (the first cut, 7 x 7 rays 500 m apart, drew straight-edged SQUARES of light
  and shadow on a sunset deck that flipped with ~100 m of climb; user record 12, Afghanistan, 7.7 km): each ray is
  the mean transmittance of four sub-rays over its cell; 48 steps per sub-ray, each sub-ray at its own phase of the
  step (the far steps are ~15 km: one ray hits or misses the cloud tops); and the rays' length is NOT a function of
  the eye's height (`cv2SunGridLen`: with (shell top - eye) / sin(el), every sample slid along its ray as the eye
  rose, and the far shadows changed with it). Test it with a FINE climb (120-m steps from the snapshot: the first
  check, at 2-4 km steps, showed nothing). 128 registers; cost within noise (14.9 ms vs 15.2 at record 12). Not
  re-verified: a low Sun behind a DISTANT storm with cumulus in front (the case 22b was built for).
- **Anvil pass (2026-10-10, user snapshots = profile_log records 13-17, harness_runs/anvil/snaps.jsonl; 25 N 134 W, Sun 0.6 deg):**
  - **Surface refinement in the view march** (`cloud_v2_march.comp`, `tLo/tHi/refN`): a fine step is 1.2% of the distance
    (~460 m at 40 km) and a tower's lit skin tens of metres, so the first sample inside dense cloud sat at a random depth
    under the surface: each ray came back sunlit or self-shadowed by chance. That was the "grid" on distant anvils (grain
    at the sparse grid's 4-px scale that the history never averaged out) and a ~17% dark bias against a 25-m-step
    reference (`set clouds_v2.step_growth 0; step_base_m 25; max_iters 6000`). When a sample is opaque over its step
    (sigma x step >= 1), the one before it was not, T > 0.1 and the step is past (2 + 1.5 x jitter) base steps (~7-14 km,
    dithered), the crossing is bisected three times with unlit field reads at the SAME call site (`continue`) and the
    bracket's inner end is shaded. Distant towers are brighter and smooth; snap 4's high-pass noise 8.3 -> 2.6 levels,
    still-view flicker std 1.25 -> 0.78, tstab 2.03 -> 1.79; +0.4-1.1 ms still, +1.0-1.3 ms moving; 128 registers.
    Tried: no distance gate (+3.4 ms looking down into near cumulus, no gain there); two bisections for shorter steps (a
    hard-edged darker oval where they gave way to three: the brightness follows the bracket's width); shading where the
    view ray's optical depth reaches ~0.7 from the density slope across the bracket (corduroy stripes, 222 registers).
    Open, visible now the grain is gone: hatching in the towers' self-shadow penumbrae and faint contour arcs on the
    heads (the light march's long jittered steps; the light LOD's second step is ~2.4 km).
  - **The towers' lobes flow up and out** (`cv2ColumnSigma`, `kCv2ColFlowSpan` 0.35): every noise anchor slides along ONE
    direction of the drifted ECEF frame (`windDir`), and the towers stand still in that frame, so the storm lobes crossed
    them at whatever angle that direction makes with the local vertical — at these snapshots 56% of the wind straight
    DOWN ("clouds falling down their columns"). The towers now read the storm shape volume at a wind-free anchor
    (`anchorCol.xyz`, the unused 3D-lattice anchor's slot) displaced against a flow — up the stalk, and in an
    anvil-reaching tower's head outward from its axis — at two phases half a cycle apart, cross-faded and renormalised
    (`anchorCol.w` = the phase, 1.5 x "Wind" over 0.35 of a period: ~11 min a cycle at the user's 22.8-km storm period).
    The erosion detail reads a wind-free anchor too (`lightning2.yzw`). A paused view's lobes differ from before (another
    part of the volume). **Register notes:** carrying the outward VECTOR out of the tower loop, or a second inlined
    `cv2ShapeSmooth`, each gave 222 registers; one carried float (the bearing, `bestAng`) and a 2-iteration fetch loop keep
    128. Not changed: the low layer's lobes (storm cumulus, every cumulus) still slide along `windDir`, so they sink or
    rise by place; the map-fed shield (`cv2AnvilSigmaP`, off by default) still reads the wind anchor.
  - **The one-direction slide is what reads as "noise moving toward the anvil"** (issue_20261108_171948, 29.6 S 145.7 E, 2.3 km,
    1 min/s; harness knock-outs, qa/waves/20261108/evidence/anvilflow): every slid anchor (shape 1.0, detail 1.6, cells 0.85,
    storm 1.0, mid 1.0 x "Wind") moves along `windDir`, so an anvil's lobes and every deck around it travel the same way.
    No change in the time-lapse with the storm lobes' rise 0, "Storm mass" 0, cumulus bubbles and turrets 0, or detail 0.
    Tried and dropped (no visible change in the filmed time-lapse, and every anchor change reshuffles the whole field):
    sliding each tile along a lattice vector near the wind's HORIZONTAL direction at the observer (here windDir is 44%
    vertical); one common horizontal advection at 0.85 plus the relative rates as a vertical boil. Separately, under
    1 min/s the deck's billows vanished into a fine grainy texture: the resolve reprojected the slide's VERTICAL part
    (see "Motion", `reproj_wind_vertical`).
  - **The Sun shadow CASCADE** (`cv2SunCasc` in the flash buffer, `cv2.sunCasc0-2`, "Far cloud shadows (0/1)" slot 269,
    `clouds_v2.sun_cascade`, default on). A sample's light march reaches ~5 km and the fine Sun shadow grid covers
    3-3.9 km about the eye's line to the Sun, so a tower 20 km off stood sunlit behind a storm that shaded it and the
    shadow popped in on flying up to it (user snaps 1-2; `harness_runs/anvil`: the approach test). The cascade is the
    same thing over the view: 128 x 32 parallel rays across the Sun's direction (the fine grid's axes: a horizontal,
    3.2-km cells, +-205 km; b the other, cells = (205 km x |sin el| + (mid-shell + 2 km) x cos el) / 16: 0.8 km at
    sunset, ~10 km at 45 deg), the window centred at mid-shell under the eye, 49 knots along the Sun (40 uniform
    intervals through the window, ~10 km at sunset, 8 stretched sunward by shell top / sin el, at most 500 km), each
    knot = the transmittance BEYOND it.
    - **The lattice rides with the clouds and is stored toroidally.** The CPU integrates the eye's motion relative to
      the clouds (the resolve's `Rz(dDrift) eye - prevEye`) along a and b into the eye's lattice coordinate
      (`cv2CascLatA/B`, double; never an absolute coordinate: a change of axes or cell size then pivots the lattice about
      the eye and moves no ray by more than metres between refreshes); ray (I, J) lives at [(J mod 32) x 128 + (I mod 128)].
      A ray keeps its slot while the eye flies, so a bake up to 32 frames old is still in the right place.
    - **Same bake cost as the fine grid alone:** with the cascade on, odd frames bake 2048 cascade rays (workgroups 5-12,
      2 sub-rays x 48 steps) and the fine grid refreshes on even frames only: the same field reads per frame as before.
      The dispatch is 13 workgroups. A reset (`!valid`: a teleport, a time jump, a settings change; Sun below -6 deg; eye
      above 60 km) zeroes its weight for 33 frames, then eases it in over 8 (`sunCasc2.x`). **Harness: `wait settle 160`
      after anything that resets it** (the default 40 frames captures it empty).
    - **Lookup** (cloud_v2_march.comp, after the fine grid's): four rays bilinear, two knots, read ONE KNOT SUNWARD of
      where the sample's light march ends (`sunCasc2.y`): a knot interval holds the sample's own cloud, and without the
      bias every sunlit face is shadowed by the body behind it. Final shadow = mix(cascade, fine grid, the fine grid's
      weight). 128 registers.
    - **Measured** (RTX 3070 Ti, 1920x1009, on vs off): still views' cloud march 0.3-0.8 ms LOWER with it on (shadowed
      samples end their rays' work sooner), moving (tstab paths) total 16.6 / 18.1 / 19.1 vs 16.6 / 17.6 / 20.1 ms;
      tstab pitch 1.14 -> 0.86, rise 1.27 -> 1.19, walk 2.94 -> 2.58. No new validation messages.
    - **Limits:** blockers 5-15 km sunward of a sample fall in the bias (the light march sees the first 5 km); above a
      ~15 deg Sun a knot plus the bias is several km of HEIGHT, so an anvil's shadow on the cumulus under it is mostly
      missed (it would need knots by height); no shadow beyond +-205 km; a paused harness view must settle 90 frames.
      Not yet read by anything else: godrays (the air's in-scatter along the view ray x this transmittance) and far
      ground shadows are the next consumers.
  - **Cascade round 2 (2026-10-10, user snaps = profile_log records 18-20, harness_runs/anvil/snaps2.jsonl; "insanely
    blocky and positionally unstable"):**
    - **Both bakes jitter their sub-rays per bake and keep a RUNNING MEAN** (`cv2.sunCasc3.zw` = the new bake's weight:
      1 / bakes since a reset, at least 1/8; an R2 offset in the cell and a golden-ratio step phase from each ray's
      hash). With fixed sub-rays a ray knew a cloud top's height to a quarter cell (62 m fine, 380 m cascade), and at a
      0.5-deg Sun that is 7-40 km along the ground: shadow edges were stairs. The stored value is now the cell's mean.
      **Harness: `wait settle 160`** after a reset (33 frames to fill + ~32 for the mean).
    - **The fine grid's lattice rides with the clouds and is toroidal too** (`cv2GridLatA/B`, `sunCasc3.xy`): it bakes
      on even frames only while the cascade is on, and an eye-centred grid a frame old sat a cell off at the player's
      speed. With the cascade up it is used only within 3-6 km of the eye (`w *= 1 - smoothstep(3 km, 6 km, t)`): as a
      tube along the whole line to the Sun it drew its own answer through the cascade's on whatever stood down-Sun.
    - **Thin ice casts no shadow in either bake** (`od += sigma x (1 - thin)`): along a grazing ray the high layer
      shadowed itself over tens of km. Thin samples read the cascade at the MIDDLE of their layer (`f.topH`, `f.hf`):
      at a jittered height in it the shadow speckled.
    - **The lookup is `cv2SunCascT(rl, sAlong)`**, one function for the cloud samples' key light and the godrays (128
      registers with both call sites).
    - **God rays = the sky pass shadowing its own air by the cascade** (sat_sky.frag `SKY_SUN_SHADOW`: every variant
      but SKY_LITE and the SKY_ENV probes). Each N_VIEW step's sunlight is x the mean of three `cv2SunCascT` reads
      along the step (half a knot sunward; one read per 10+ km step drew a shadow's edge as bands), and the shadowed
      share is lit by the sky like the air in the Earth's shadow (`shR` / `shM`: or a storm's shadow is a black wedge).
      `airFront` takes it too, so the haze in front of a cloud is shadowed with the sky beside it. The cloud samples'
      key light reads the same lattice: one Sun shadow for the clouds and the air between them. "God rays"
      (`clouds_v2.godrays`, slot 187, `cv2.lightVol.w`) is now 0..1 = how much of the shadow the air takes, default
      1 (a saved 3 loads as 1); section renamed "Cloud shadows & god rays". Review 22's `sunCloudT` dimming of the air
      near the eye's line to the Sun gives way to it (x (1 - sunShK)).
      - **Bindings:** the sky set grew to 32: 30 = the clouds' flash buffer (its 10th storage buffer; the device check
        asks for 11), 31 = the clouds v2 UBO (`clouds_v2.glsl` with `CV2_PARAMS_ONLY`). `cv2SunCascT` lives in
        `cloud_lightning.glsl` behind `CV2_SUN_CASC_FN` (it needs the cv2 UBO).
      - **It replaced the march-side godrays** (and `cloud_v2_lightvol.comp` is no longer dispatched: `bakeLightVol`
        false; the volume and its bindings remain). The march could only scale a pixel's transmittance, and the sky
        pass (since review 8b) dims only the air BEHIND a pixel's cloud distance: a clear pixel was never dimmed and
        one with the faintest veil was, by all of it. The user's "pixelated shadow on the cirrus" (snap 2, "God rays"
        3) was that sheet, with the stair-stepped outline of "any cloud found" (`debugview cloudtrans` smooth,
        `cloudairsplit` blue = no distance in the hole) - the same edge whichever volume it read. Tried and reverted
        while chasing it: a wider footprint for the air split's distance, and the mean cloud distance taken in
        airlight space (1 - exp(-t / 40 km)).
      - **Measured** (1920x1009, sky_taa off as the user runs): sky pass +0.7-1.0 ms, GPU frame 19.55 vs 18.80 ms
        looking at the Sun; still-view flicker std 0.12-0.17 levels (0.04 off); no new validation messages. Looking
        down-Sun at sunset the shadows converge on the antisolar point (anticrepuscular rays).
    - **Near-field shafts + haze (2026-10-11, in progress, unjudged):** a third lattice, `cv2SunShaft` (flash buffer,
      128 x 128 rays at 250 m across the Sun, 32 toroidal knots along it spaced so +-16 reach ~5 km of height,
      `cv2.sunCasc4/5`, CPU `cv2ShaftLatA/B/S`), baked by lightning workgroups 13-14 (512 rays a frame, all in 32;
      each starts from the cascade at the window's sunward end; dispatch 15). The sky pass samples it 24 times over
      a step's first 14 km (`cv2SunShaftT`, haze-weighted). "Haze near clouds" (`clouds_v2.haze_aloft` 1, slot 188,
      the old "God ray range"; `cv2.sunCasc2.w`) adds Mie with a 2.5-km scale height, 0.25 + 0.75 x the weather
      cube's cover (+ rain), so lit shafts glow toward the Sun. The fog/dust march's sunlight reads the cascade (one
      dithered ray, `sunC`; NOT gated by "God rays" yet). Cost: sky pass 4.5 vs 2.7 ms with god rays off (cumulus
      view, haze 3). **Register note:** removing the old march-side godray block left `godT` the constant 1.0 and the
      march went to 220 registers; `godT = (cv2.lightVol.w > 1.5) ? 0.0 : 1.0` brings 128 back.
    - **Cloud tuning pass (2026-10-11, the user's snapshots = profile_log records 21-29, harness_runs/r11):** the
      compiled clouds_v2 defaults are the user's tuned settings (High's march budget 430 / light steps 7 / growth 0.014
      follow). New, slots 270-282 (`kCloudSliderSlots` 283), UBO `tune / mid2 / mid3 / samp` (appended):
      "Small cumulus" (`small_cumulus` 0.06: the low field lifted at the coverage threshold, `max(xe, min(xe + d,
      d + 2/3 xe))`), "Erosion / Lobe variation" (one regional value `rV` from cl4.a), "Erosion size" / "Lobe size"
      (the detail / shape periods, moved to Shape), the mid layer's "Altostratus density", thickness, field size, cover
      bias and "Mid layer shadow" (`CV2Field.soft` = the mid layer's share; the light march and the Sun shadow bakes
      count 1 - mid2.z x soft of it: a sheet crossed at a grazing Sun drew a hard horizontal shadow line across every
      cumulus rising through it), "Cirrus direction warp" (five whole-count waves on the across-wind coordinate + the
      bundles broken into patches), "Far cloud shadow range (km)" (the cascade's half width, was a fixed 205).
      **Resolve: per-pixel AGE** (`cv2AgeImg` / `cv2AgeHistImg`, R32F, resolve bindings 9 / 10, copied with the
      history): weight max(w, 1 / (age + 1)), young pixels lean on the neighbourhood estimate, clamp rejection lowers
      the age ("Accumulation", "New pixel smoothing", "Motion clamp (sd)"). tstab at record 27: pan 2.19 -> 1.90,
      pitch 1.72 -> 1.36, walk 3.81 -> 3.54. **Register notes:** a second regional value (cl16.a) carried to the
      erosion block, and a smoothstep form of the small-cumulus lift, each gave 222. **Benchmark trap:** records
      28-29 were saved with `detail` 0; `snapshot` restores a record's settings, so compare with `settings=off` and
      the user's settings.json when judging the current look. With detail 0 the sub-pixel cover (presFar) shows
      20-30% cloud from 450 km where the resolved field has ~1-2% below 300 km; with detail 0.77 the erosion removes
      those marginal puffs at every distance. Open: the mid layer's shadow still has an edge; cirrus bundles from
      orbit are still wavy bands; "Small cumulus" at 0.15 visibly fills gaps in near views.
    - **Grain root cause (2026-10-11b, records 30-33, harness_runs/r11/snaps2.jsonl): the LIGHT LOD.** With the user's
      8-km light march and "Light LOD footprint" 16 m (so everything past ~5 km, and every sample behind T < 0.5),
      the 2-step light march's second step is ONE jittered point sample standing for ~7.5 km: in a cloud or in a gap,
      so each view sample came back sunlit or black. Raw frame-to-frame std (full rate, history 0.15, no TAA, a
      520x320 crop) 3.69 levels with it, 0.93 without; it is also far BRIGHTER than the 7-step march (crop mean 173
      vs 117), a lit / shadowed switch at a fixed distance from the eye (the "observer-centric" shadows). The default
      is now 0, and the CPU ignores the setting for a light march over 3 km (record 34 was still saved with 16 m and looked the same as before) (+2.5-3 ms GPU at those views, full frame ~30 -> ~32 ms). **"Light march footprint (x length)"**
      (`light_sample_footprint` 0.08, slot 283, `samp.w`; `kCloudSliderSlots` 284): every light sample reads the field at
      that x the march's length (640 m of 8 km; 0.04 left ~150 specks in record 34's lit top, 0.08-0.1 a handful, +~5% brightness): std 0.93 -> 0.6, pixels past 4 levels 3.6% -> 0.3%, same mean.
      It must be ONE footprint for all of lightAmbOD's calls: a per-step one gave 221-224 registers three ways.
      Settled view at record 32, old -> new: dark specks (5x5 median high-pass < -10) 2728 -> 193, temporal std
      0.229 -> 0.090. The specks were mostly the SAME pixels frame after frame: a running mean of ~100
      all-or-nothing samples still differs by several levels between neighbours. The resolve's age drop on clamp
      rejection is kept in still views too (without it 313 specks instead of 193). A saved settings.json keeps its
      own `light_lod_footprint_m`: set it to 0 there. Debug note: `debugview cloudrad` showed the specks in the
      march's radiance while cloudairsplit / cloudalpha / cloudtrans were smooth.
    - **Dark, blue cloud tops under a low Sun (2026-10-11c, records 35-36, harness_runs/r11/snaps4.jsonl; Sun 10-12 deg):**
      not the shadows (cascade off, light footprint 0, mid / high layers off, light march 2.5 km: all within 1 level).
      The user's "Multi-scatter strength" was 0.026 (from 0.52), so the key light was single scattering alone: at a
      grazing Sun that is the top few metres of a flat top, and the sky light (blue) carried the rest. Two octaves
      could not give both brightness and relief (raised, the second octave lights the whole interior: flat white).
      **"Multi-scatter octaves"** (`ms_octaves` 2, 1-8, slot 284, `mid3.y`; a runtime `[[dont_unroll]]` loop in
      `msOctaves`, 128 registers, cost within noise): at 6 octaves, extinction 0.7, strength 0.5 the top's mean went
      163/177/206 -> 202/207/223 with the lobes' relief kept (41-px high-pass std 2.04 -> 2.08; 0.5 / 0.5 gave 1.22).
      **"Lobe occlusion (sky light)"** (`lobe_occlusion` 0, slot 285, `mid3.z`): `f.ambient` x (1 - k clamp(-4 lobes,
      -0.6, 1)), the lobe noise's own value (creases low, tips high): no extra field read. Subtle at 0.6.
      `kCloudSliderSlots` 286. Defaults unchanged (the user's to judge).
    - **The Sun shadow grids are not reset with the SCREEN history** (`lightValid`, `cv2FieldHash`,
      `cv2ScreenResetOnly`): they live in the clouds' space, so recreating the screen images (the HQ photo's target, a
      render-scale step) or changing the march rate (`cv2FullRateAboveKm`, hashed after `hField`) keeps them. Tied to
      `valid`, the HQ photo's first ~40 frames had no far cloud shadows and no god rays, and they dropped out again
      for ~0.7 s in the window after it (user report). A teleport, time jump or field setting still resets them.
    - **A lightning flash in a paused snapshot lights the shadowed cloud** (snap 1's "grey slab" was the flash's glow on
      the shadowed stalk): `time add 5` before judging cloud lighting.
    - **Measured** (snap 18, 1920x1009, on vs off): cloud march 13.0 vs 14.9 ms still; moving (tstab paths) total
      16.8 / 17.4 / 19.0 vs 18.4 / 18.4 / 21.2 ms; tstab pitch 0.81 -> 0.49, rise 1.52 -> 1.32, walk 1.73 -> 1.56; a
      10-km strafe returns to the same image (0.57 levels mean difference).
- **Purple twilight clouds (2026-10-12, user records 39-40 = harness_runs/purple/snaps.jsonl; 38 S 117 E, Sun -1.7 deg):**
  the clouds' sky light (`skyZenithAt`, cloud_v2_march.comp + its copies in cloud_v2_far.comp / cloud_v2_lightning.comp) is
  a 12-step zenith integral (was 6). At six, one sample at ~8 km stood for the whole troposphere (deep red under a grazing
  Sun) and the next, at 25 km, for the stratosphere (blue), with nothing between carrying green: from about +1 to -3 deg of
  Sun every cloud's sky-lit side was magenta (linear R/G 1.7, B/G 1.9 measured; ambient gain 0 removed it, sun gain 0 and
  white balance did not) under a sky that was not. `harness_runs/purple/zen.py` replicates the integral: 6 steps 1.53 / 1.72,
  converged 1.00 / 1.29, 12 steps within a few percent from +10 to -5 deg (equal-mass exponential strata were WORSE: they
  starve the stratosphere). After: 0.96 / 1.23 in the render. 128 registers, cost within noise (it runs only on the
  sun-colour cache refresh). The terrain's own zenith integral (`N_ZT` 4, sat_sky.frag) is unchanged. "Terrain sky light"
  defaults to 8 (range 0-20): the user's tuning for twilight terrain.
- **Sky-coloured blobs on cloud bases (2026-10-12, user record 41 = harness_runs/purple/snap3.jsonl; 50 N 27 E, Sun 6.4 deg,
  under an overcast):** the ambient's light FROM BELOW (`ambLow`, cloud_v2_march.comp) is now the ground's: x (0.3 + 0.7 x the
  column's diffuse transmission 1 / (1 + 0.11 tauUp)) and 70% neutral (the sky light's luminance; 30% its hue). It was 0.35 x
  the ZENITH sky's colour, unshaded by the cloud above: an overcast's base glowed as blue and nearly as bright as clear
  sky, and the user's "Lobe occlusion (sky light)" 1 broke it into sky-blue blobs between warm seams (ambient gain 0
  removed them; sun gain 0 left them pure blue). Bright patches' linear B/R 1.31 -> 1.18. The lobe occlusion still mottles
  the base in grey at 1 (0 = a smooth base). 128 registers, cost within noise. The far layer and the rain light have no such term.
- **Cumulus shape pass (2026-10-13, user issues 20261012_235712 (9 shots) / _235159; `harness_runs/iss13/`, reference
  photos in `refs/` there, not committed).** What was wrong, in `cv2FieldLow`, and what replaced it (slots 289-295,
  `kCloudSliderSlots` 296, UBO `cu` / `cu2` appended, 928 -> 960; keys `cumulus_height_variation` 0.6,
  `cumulus_breakup` 0.6, `cumulus_top_headroom` 0.5, `storm_cumulus_fine_lobes` 0.5, `cb_fine_lobes` 0.5,
  `cumulus_wisps` 0.5, `silver_lining` 0.5):
  - **Pancakes** = (a) the lobes were damped to 5-30% at the base and reached full strength 700 m up, so a cloud
    thinner than that had none; (b) T (a cell's top) had a 0.25 floor and came from the coarse cells, one value per
    neighbourhood; (c) a stratiform TYPE at low coverage stayed a deck: a lens km wide, a few hundred metres thick.
    Now: `hVar` (the top varies by region, cl16, and by fine cell on shallow types; floor 0.12); `lowCov` / `flatK`
    (a deck type other than stratus is shaped as cells where covT < 0.25-0.65: placement unchanged); the lobes are
    read at `lobeRef` above the base (extruded down: puffs with flat bottoms) and `AshK` carves a shallow cloud in
    proportion to its own strength.
  - **Flat mesas ("blocky layers")**: the profile's requirement at the cell's top is 1 + 0.5 x headroom, past what a
    column has, so tops are shaped by field + lobes instead of cut at zeta = 1.
  - **No cauliflower ("gumdrops", "lobeless")**: as a margin the lobes moved a dome's top by tens of metres (the
    profile is steep there). `liftK`: to first order they LIFT the upper surface by `kCv2LobeLiftM` (900 m) x their
    strength, at most 0.7 of the cell's own thickness (uncapped, 300 m puffs took 300 m bumps and a clean cumulus
    field broke into shreds). Deep convection read ONLY the storm-scale volume (12x at the user's settings: 10 km
    lobes): now BIG lobes = the storm volume read at 2x its coordinates (5 / 2.6 / 1.3 km at 12x; an anchored
    coordinate may only be multiplied by an INTEGER, or the tile jumps when the observer crosses a period), x2.5, PLUS
    the cumulus-scale lobes on their crowns (`cu.w`); `bigL` gives the same to any convective cloud thicker than
    ~1.2-3.5 km at 0.7 (a tall cumulus was a cone stuck with equal 0.5-km balls: the cumulus volume's strongest octave
    is one size). Tried: the storm scale itself on thick cumulus (smooth blobs); a third, 4x finer fetch and a
    per-cell height variation for deep types by the cell volume's Perlin channel (219 registers each). The Cb towers (`cv2ColumnSigma`) take the same fine volume as a third pass of their one fetch
    site (`Af`, `kCv2ColFineM` 500 m x `cu2.x`; the storm coordinates x round(storm.x), no flow).
  - **Out-of-focus near clouds**: a weak cell never left the foot of the one density ramp (`form.w`). `phK` / `phP`:
    the ramp steepens with 1 / the cell's strength ABOUT the level the erosion cuts at (steepened about zero, every
    small cloud grew by the margin the erosion removes and a broken field closed into a sheet); the edge sharpening
    is x3 by an 8-m footprint (from 80 m) and the detail's fine octave gets +0.35 share there.
  - **Wisps** (`cu2.y`): erosion x1.7 and the sharpening released on weak cells (e < 0.05-0.3) and on the parts of
    a formed cloud the shape volume's Perlin channel picks. x2.5 erased most of a fair-weather field.
  - **Silver lining** (`cu2.z`, march): + 0.12 x HG(g 0.92) on single scattering, water cloud only (x (1 - thin)
    (1 - rain) (1 - soft): on the mid layer's sheets across the Sun it was a blown-out glare).
  - **Contour rings on anvil heads and tower walls** (the "wood grain", open since pass 14; shot 6's "odd texturing,
    a different material"): evenly spaced bands of light following the surface's height, a few per km. NOT the lobes
    (lobes 0 kept them), the shadow lattices, the light jitter, the sub-texel jitter, the density terms or the
    coarse-to-fine hand-off (each tested as a march variant, `harness_runs/iss13/m_*.comp`): they survived even a
    white-noise start jitter, vanished at 15-m view steps or with "Light march footprint" 0.08 (the user runs 0), and
    grew with more light steps. What removed them: **each coarse stride is 1.5-2.5 steps** (2 on average), by a
    per-step golden sequence off the ray's jitter (`cj` in the march's coarse branch), so the lattice is a random walk
    a few steps past the entry instead of one lattice offset once. Why the start jitter alone left a height-periodic
    bias was not explained. **Hashed strides** (2026-11-10, issue_20261110_182715 "Concentric circles", `cv2StrideU`):
    the golden sequence fract(j + 0.618 i) made every stride of a ray a function of ONE number, so over the jitters a
    pixel visits the coarse samples' depths were still not uniform modulo the stride (a model of the walk, 150-m steps,
    60-m slab, 44 visits: hit share 0.20 +- 0.074 over the slab's depth). A cloud thinner than the stride (the thin
    cumulus of the report, 10.3 km over the 48 S field) converged to concentric rings round the nadir at the stride's
    period (21 px there; 40 px at step growth 0.008). Each coarse stride now draws its share from a hash of (jitter,
    step): bias +- 0.001 (the sampling floor), per-pixel noise 0.061 vs 0.048 (Monte Carlo instead of the golden
    sequence's low discrepancy). Tried: fract(k_i j + c_i), k_i in 1-4 (model bias 0.008, noise 0.053): in the app no
    less grain than the hash and more ripple left (ring sector band amplitude 0.35 vs 0.21-0.27), not kept. The hash
    changes no work (field evaluations within 0.3% at both shots; uncontended cloud march 9.9 vs 10.5 / 9.8 vs 10.3 ms,
    within the contended A/B's noise). Ring sector of shot 4's radial profile (21-px band amplitude, levels): 0.88 ->
    0.21 (reporter's settings), 0.87 -> 0.22 (the user's); the golden strides with the base band alone 1.06. Also: the four per-visit offsets (sub-texel x 2, start jitter, light jitter) now step by
    the four R4 constants (the light jitter and the sub-texel x shared 0.7549: locked together for ever). With the
    high layer over a head a finer moire remains at 12 light steps (the cirrus fibres' shadow), faint at 7.
    cv2ShapeSmooth's terraces (zero slope at texel centres) were suspected and are NOT the cause (a two-tap
    half-texel average changed nothing: reverted).
  - **Decks:** the lobe lift applies to a deck's top too (up to ~100 m), and stratocumulus (a deck type that is half
    convective) takes x2.4 on "Lobes (3D)": its tops were smooth mounds.
  - **Registers:** with the shape terms the march went to 222 whatever was folded, reordered or switched off one at a
    time (31 partial-fold variants, six one-feature variants: all 220-224). What brought 128 back was REMOVING code:
    the pass-14 deep cores (`deepCol`, drawn only with "Cb columns" 0) and the pass-11 "old cones" (`legacy`, Tower
    top 0). Both are gone ("Tower top" is 0.3-0.95; with the columns off a storm is tall congestus). The 128 state is
    the one under MORE allocation pressure (its binary is ~306 KB against ~300 KB): folding post-fetch maths into
    pre-fetch scalars did not help. `harness_runs/iss13/regs.py` + `var.py` build text-substituted variants of
    clouds_v2.glsl and print each one's Register Count in one live batch.
  - **Cloud bottoms (issue _235159):** the "sky-coloured noise pattern" under an overcast at a low Sun was the lobe
    occlusion modulating ONLY the sky ambient (blue lobes, Sun-coloured creases). (1) the occlusion also dims the
    multiple-scattering sunlight toward the base (`f.msBright *= mix(min(occL, 1), 1, hf)`: on sunlit tops the creases
    went dirty grey); (2) `ambHue`: sky light that came down through
    thick cloud keeps its hue by the diffuse transmission 1 / (1 + 0.11 tauUp), the rest arrives white.
  - **Measured** (RTX 3070 Ti, 1600x900, the nine shots, GPU total): 19.8-22.5 ms after vs 21.2-24.8 before, 128
    registers. tstab at shot 5 (walk 6.4 km/s, pitch, rise; motion vs settled): 1.45 -> 1.88 (walk 1.79 -> 2.57, rise 1.84 -> 2.07,
    pitch 0.71 -> 1.00, floor 0.31 -> 0.47; the near-field edge tightening at x4 was 0.5 of the walk's loss, hence x3): more relief is more to get wrong while moving; no single slider recovers it (wisps, break-up, fine
    lobes, height variation off: 2.77-2.92; edge sharpness 1.5: 2.51). Looking down from 3 km .. 1500 km the placement
    is the same; from ~40 km a broken field shows more small cloud than before (weak cells are now opaque).
  - Open: a tower's flared head and the map-fed anvil are still smooth (their lobes are the user's "Cb head lobes");
    stratus at full coverage seen edge-on is still a slab; near clouds have nothing finer than the detail volume's
    24-m cells.
- **Cumulus turrets (2026-11-04, issue 20261104_181014 "General Cloud Shapes"; `cu3`, keys `cumulus_turrets` 1.0,
  `cumulus_turret_stretch` 0.5, `cumulus_turret_lean` 2.0, `cumulus_turret_skew` 1.0, slots 476-479, UBO 1312 -> 1328).**
  Why the field reads 2D: a low-cloud point's margin is `m0(x,y,zeta) = e(x,y) - req(z / T(x,y))` (convective) or
  `e - gStrat(z / zTop)` (decks), i.e. a 2D strength against ONE vertical profile per cell, plus zero-mean lobes. The
  lobes are the only 3D term, and at the user's settings they are small: `shape_period_m` 1900 puts the cumulus lobes'
  octaves at 475 / 238 / 119 m on clouds 2-6 km across, with "Cumulus lobes (bottom/top)" 0.16 / 0.14. The scale
  between the cells (1-4 km) and the lobes (<0.5 km) had only `bigL`'s storm-volume read, on convective cloud thicker
  than 1.2 km. And the issue's shower field (and most mid-latitude cumulus fields at > 65% cover) is typed between
  stratocumulus and cumulus (`w.g` ~0.25-0.5): `flatK` 0.35-0.7, `convW` < 0.3 nearly everywhere (a march variant
  that faded convW < 0.3 erased almost the whole frame), so it is shaped as a lumpy DECK with a hump per cell.
  Turrets: the big-lobe fetch (storm volume x2, octaves 2.9 km / 1.4 km / 710 m / 360 m; no new fetch site) applies
  to every cloud with a convective share, `turW = cu3.x x ty.look.z x (1 - deep)` (half on stratocumulus, none on
  stratus or Cb), ADDED to the margin after the base bumps (the small billows and the flat base are unchanged). Its
  coordinate is shifted along the sample's own up by -stretch x hb (columns taller than wide) and east by
  lean x form.y x hb (with the cells' lean): a shift by the sample's own height keeps the anchored tile in register.
  Positive excursions grow by skew x 1.5 (a few tall turrets over many low ones). Amplitude 0.5 x (1 + liftK) on the
  convective profile (faded in over 250-900 m of thickness), 1.0 on a deck; a deck's requirement keeps rising over its
  top (1 e unit per 1.5 km x turW) and `topMax` is raised by turW x 1200 m, so turrets stand out of a sheet up to
  ~1.2 km. Registers: the deck term written into `gStrat` (with z, zTop) put the march at 250; subtracted from m0
  after `f.topH` it is 128 (march, composite, no-haboob march all 128). Measured: see the resolution's table
  (`qa/waves/20261104/resolutions/cloud-shape3d.md`, main checkout). Open: near masses still have soft, foggy flanks
  (a deck's density ramp is not steepened; phK keys on convW), and the scale of the small lobes is fixed by
  `shape_period_m`, not by the cloud's size.
  - **Round 2 (same issue; `cu4`, UBO 1328 -> 1344, slots 480-483).** What made the shower field read as soft blobs was
    mostly RAIN, not shape: at the user's `rain_amount` 3 the map's rain (`w.b`) hung a translucent curtain, and the
    400-m rain floor inside the base, under every cloud base of a showery region, wrapping the field in grainy haze
    (rain 0 at the shot: crisp outlines at once). **"Showers from cores"** (`showers_from_cores` 1, on): on a convective
    type the map's rain falls only from strong cells, `rate x mix(1, smoothstep(0.55, 0.9, eB), cu4.w x look.z)`
    (storm cores, `gCv2RainCore`, unchanged). Built and measured, OFF by default:
    **"Cumulus body"** (`cumulus_body` 0): the adiabatic water profile, `sigma x (1 + 2 x body x (hb / 1 km)^(2/3))`
    (x3 at 1 km over the base; not on a storm's own surface). Under auto exposure it changed the image little (sides
    and tops are bright once tau > ~10; the creases did not darken visibly) and smoothed the near masses a little.
    Written into cv2LowA's sigK it put the march at 248 registers; at `f.sigma` in cv2FieldLow it is 128.
    **"Cumulus edge"** (`cumulus_edge` 1 = off): the margin's density ramp (phK) x this on convective-share cloud. At
    x4 it REMOVED surface detail: erosion only acts where density < 1, so a steeper ramp leaves a thinner eroded skin
    and smoother blobs (the old ramp is what shows the billow erosion). **"Showers as cells"** (`showers_as_cells` 0):
    lowCov (cells instead of deck shaping) where the map rains on a convective-share type: more broken, about the same
    heights; not clearly better.
  - **Cumulus bubbles (structure round, same issue; `cu5`, UBO 1344 -> 1360, keys `cumulus_bubbles` 3,
    `cumulus_bubble_relief` 0.2, slots 494-495; `cumulus_turret_stretch` 0.5 -> 0.2).** After the turrets the user's
    verdict was "cauliflower better, large-scale shape unchanged: convex gumdrops, 2-D". A cumulus is now a cluster of
    thermal bubbles inside its dome. **The bake:** the billow shape volume's R (mode 4; its readers used R only as a
    density variation, mix(0.75, 1, R), and a ~0.5-mean field still does that) is the signed distance to a union of
    spheres, three octaves of jittered centres per period^3: ~200 of radius 0.45-0.9, ~1400 of 0.18-0.38, ~8200 of
    0.08-0.15 eighth-periods (radius^2-weighted: many small, few large), hard max (the creases are the concavities),
    stored 0.5 + sd / 1.2; 52% of the volume inside (`bubbleSdf`, cloud_v2_noise.comp). **The read:** none new -- it
    comes with the turret fetch (storm volume x2: at 1.9 km x 12 the eighth-period is 1.43 km, bubbles ~110 m - 1.3 km),
    so it inherits the turrets' upward stretch and lean. **The margin:** `m0 -> (m0 + x B) / (1 + x)`, B = 2.4 y (R - 0.5)
    = 2 y sd, x = `cumulus_bubbles` x the turret gate (convective share, thicker than ~250 m, not deep; faded out by a
    footprint of 150 m-1 km). The dome is the envelope (where, how big, how high the cloud is); dividing it lets the
    bubbles, the turrets and the small billow lobes (all undivided) shape the surface at 1 + x times their old weight.
    **Why this form:** added to the dome undivided (m0 + x B), B had to out-steepen the dome to show, and a steep margin
    is one the lobes barely move: the bubble faces came out smooth, glassy facets and "sausages" (x 1-2 at y 0.7-2.4,
    `harness_runs/cs_scout/` p5-p6 in the worktree); the same with B as a min/max shell around a shrunk dome (creased
    facets where the shell clipped a bubble); reading the meso cells in 3D (the cells' 1-4 km spheres with the height
    as the third axis, a third meso fetch: 253 registers, and the clouds stayed domes). At y 0.2 the bubble field is
    about as steep as the dome, so the lobes keep their reach. The turrets' 0.5 stretch made the bubbles 2x taller than
    wide: smooth hanging columns from the ground; 0.2 reads round. Lean unchanged. The pre-fetch bound is exact:
    nothing where m0 + 1.2 x y + (1 + x) L <= 0 (`c.lobeB`). "Cumulus turrets" 0 also turns the bubbles off.
    **Measured** (RTX 3070 Ti, 1600x900, the user's settings, one live app, 3 interleaved reps, another agent on the GPU;
    4 views `qa/waves/20261104/evidence/cloud-structure/`, after the contrast merge): cloud_march off -> on 7.00 -> 7.24 ms
    (trade cumulus, 3 km across), 7.32 -> 7.88 (Darwin, 10 km down), 11.01 -> 11.78 (storm-region field from the sea),
    8.26 -> 8.37 (shower field, 3 km across); rep half-ranges 0.02-0.24 ms; march and composite 128 registers. The
    cost is the extra surface the march walks near, not the bound: an exact vs a 9x looser `lobeB` timed the same.
    Cover seen from 10 km (bright unsaturated pixels) 0.35 / 0.34 / 0.60 / 0.81 -> 0.34 / 0.34 / 0.50 / 0.76: the
    clouds stay where they were (the shower deck breaks up). From 400 km: 2.5 levels mean.
    Tstab (cloud_suite, 1920x1009, motion vs settled; walk/strafe/pan90/pitch/rise): sea_air (Darwin, 3 km) 0.88 -> 0.93, trade_cu (ground) 1.26 -> 1.31; still grain 1.75 -> 1.74, 7.13 -> 7.25. More relief is more to get wrong while moving (+4-6%).
    Open: bubble faces near the threshold (fragments, decks' outlines) can still be smooth ovals; the storm region's
    dense field from below still reads as a draped sheet; the bubble sizes follow `shape_period_m` x `storm_scale`,
    not the cloud's size (no lobe-to-cloud-size scaling yet); the cells (placement) are unchanged, so the size
    distribution of whole clouds is still the three blob sizes.
  - **Bubble hierarchy (shape2 round, 2026-11-05; UBO `cu5.z` and `cu5.w` = floor(1000 x size) + base, keys
    `cumulus_bubble_hierarchy` 1, `cumulus_bubble_size` 1, `cumulus_bubble_base` 0.6, slots 496-498).** **Packed, not a new
    member:** with a `vec4 shape2` appended after `shade` the app died silently at boot creating rain_particles.vert's
    graphics pipeline (`createRainParticles`, NVIDIA 596.19; no FATAL line, no dump; located with log lines between the
    pipeline creations); packed into `cu5.zw` it boots. `ciHu` / `ciHu2` were appended the same night and boot, so the
    member count alone is not the cause: after adding a member to CloudV2Params, test a boot. Why the bubbles
    still read as gumdrops: their sizes were fixed by `shape_period_m` x `storm_scale` (110 m - 1.3 km at the user's
    settings), so a cloud smaller than the big bubbles was one oval slice of one sphere ("smooth glassy ovals"), and a
    big bubble's face was a smooth sphere with nothing on it. **Lobes on lobes** (`cu5.z`): the bubble volume is read
    a second time 4x finer (`anchorStorm x 8`: bubbles ~30-330 m) and shapes a shell of +-shF (0.45 x, in the big read's
    eighth-periods) around the big bubbles' surface: `sd = clamp(sdF, sdB - shF, sdB + shF)` (the IQ "SDF fBm" form:
    deep inside or far outside a big bubble nothing changes; on its face the fine bubbles add and carve). sdF is
    3x its geometric value (0.9 x z x (R - 0.5)): at 1x and a 0.15 shell the harness views did not change. The fine read
    fades out over a footprint of 80-400 m (and is skipped past it). **Size follows the cloud** (`cu5.w` floor / 1000): the big
    bubbles' distance is scaled by `smoothstep(250, 1800, thickM)` (cv2LowA, carried as `CV2Carve.thk`), so a small cloud
    is shaped by the fine bubbles alone and a tall one by big bubbles carrying fine ones. **Base flatness**
    (`cu5.w` fract): the bubbles' share of the margin (gB) is x (1 - z) at the base, back to full by 0.4 x the cloud's
    thickness: one flat-ish base (the dome's) under distinct towers. **Decoupled from the turrets:** the bubbles' gate
    is `CV2Carve.bub` = the turret gate without `cu3.x` (the old `min(tur / (0.5 cu3.x), 1)`, but ramped in over
    60-400 m of thickness, not 250-900: small clouds are where the fine bubbles matter), so "Cumulus turrets" 0 keeps the
    bubbles. The pre-fetch bound's bubble term is `x 2y (0.6 + 0.45 cu5.z)`. **Smooth creases** (`bubbleSdf`): the
    spheres are unioned by a polynomial smooth max (k = 0.3 cell within an octave, 0.08 / 0.12 between octaves), not a
    hard max: at a V crease the normal turned at once from a lit bubble top to the next bubble's shadowed underside, a
    white-to-grey step along a line (issue 20261104_230832, "Odd shading on turrets"). That issue's tower (5.96 N
    166.6 W, seen from 5 km) is built almost entirely by the bubbles: with `cumulus_bubbles` 0 it is not there (m0 is
    just under zero over the region, and (m0 + x B) / (1 + x) grows cloud wherever B > -m0 / x). Ruled out there: the
    pre-fetch bound (100 units looser: the crop moved 1.2 levels mean), `cdc_light` 0, softer `edge_sharpness`.
  - **Heavy-tailed cells (same round; the meso bake, `cloud_v2_noise.comp` mode 2 G).** The whole-cloud placement's
    blobs gain a fourth, rare octave (4 cells per period: 8 km cells at `cell_period_m` 32 km, a quarter kept, radius
    0.55-1 cell, peak 0.6-1), the other octaves' radii spread down to 0.3 of a cell (was 0.45: the sizes between the
    octaves fill in), every blob's peak (its cloud's height, through eB) correlates with its radius (corr 0.5-0.6; was
    independent), and the 8-cell octave is thinned 0.3 -> 0.25 so the cover holds (numpy over the lattice's statistics,
    the fraction of sqrt(cells) over 0.2 / 0.4 / 0.6 / 0.8: 0.79 / 0.64 / 0.40 / 0.12 before, 0.78 / 0.63 / 0.42 / 0.14
    after). Cloud streets were not built: the meso volume is read in a drifted ECEF frame, so rows baked along a
    texture axis would not follow the wind, and a per-sample anisotropic read of an absolute coordinate shears with
    the wind's turning over the globe.
  - **Cumulus envelope: "Cumulus tower spread" (envelope round, 2026-11-05; key `cumulus_tower_spread` 0.75, slot 552,
    UBO `shade.z`, packed: no new member).** What sets a cumulus' silhouette is not its surface terms but its envelope:
    `m0 = eS(x,y) - reqC(z / T)`, a 2-D strength against one vertical profile whose top T comes from the CELL-scale
    strength eB (two mips coarser than the cells) x `hVar` (+-cu.x by region and by fine cell). A mass of merged cells
    therefore had ONE top, and the bubbles, turrets and lobes (all zero-mean perturbations of m, |grad| below the dome's
    1.5-3 e units / km) only dressed its surface: "gumdrops, still 2D". Now hVar takes k x (1.8 s - 1), s =
    smoothstep(-1, 1, clamp(6 (ce.a - 0.5), -1, 1) + 0.8 (cells - 0.55)) (the cell volume's Perlin, 1-8 km octaves, plus
    the cells, at the cell fetch's mip), and T's clamp is 1.7 x flow.w (was 1), then the type's span. Inside one mass towers
    several km tall stand beside shoulders a few hundred metres high; seen across or from below a cloud reads as a
    skyline of separate heads, not one dome. The flat base and the cloud's footprint are unchanged (zeta = 0 there).
    **Variants tried tonight** (one live app, `shaders reload`, evidence `qa/waves/20261105/evidence/envelope/`, main
    checkout): (a) this, with a narrow ramp (x9 over +-0.7): sheer vertical walls where a tall top met a low one; the
    x6 / +-1 ramp slopes them. (b) A lean: the cells read displaced by a height-proportional vector whose direction
    comes from the cell Perlin (0.15-0.6 m/m): at 0.4+ it sheared tall masses into smooth slanted planes and floating
    sheared fragments; at 0.15 little visible change. Dropped. (c) "Bubble relief" 0.8 with "Cumulus bubbles" 4 and
    turrets 1.5: smooth glassy bubble ovals (as round 1 found). (d) A Gaussian pinch at 0.3-0.6 of each tall cloud's
    thickness (stacked masses): invisible at these views and 250 registers. Also tried: the tower field from the Perlin
    at a fixed coarse mip read with the smooth cells (cellsC), to rule out a footprint artefact: tops varied too slowly
    (a whole mass tall again) and the march went to 249 registers; the ranks of tall lit columns seen from 25 km are the
    same with it, so they are towers, not fins. **Registers (the 128 cliff):** written as T x mix(1 - k, 1 + 0.8 k, s) after
    T's clamp (min'd to the span) the march was 128 on the pre-merge tree but 249 on the merged one (with the vertical
    round's base terms); the same with k a compile-time constant was 128, so was the additive form with the cap at 1; a cap
    of 1 + 0.9 k (uniform) was 249. The shipped form (additive k term in hVar, CONSTANT cap 1.7) is 128 (march, composite).
    Side effect: at k = 0 a cell whose hVar already exceeded 1 (cu.x) now rises to 1.7 x flow.w instead of flow.w.
  - Cumulus core (2026-11-05; key `cumulus_core` 0.5, slot 553, `ciHu2.y`; cv2FieldLow after the margin m): the user, after
    the night wave, "keep turrets contained a bit so that they don't entirely tear up clouds into tiny pieces. We still need
    some big continuous clouds". m -> mix(m, max(m, mEnv), k (1 - deep) smoothstep(0, 0.25, mEnv)), mEnv the envelope's margin
    before the bubbles divide it: the carving fades with depth into the envelope, so a cut cannot go through a big mass; the
    skin (blend 0) and the towers (positive side) are unchanged. A hard floor max(m, mEnv - D) bared the envelope's smooth
    inner shell wherever the bubbles cut past D (paper cut-outs, gumdrops); at k = 1 the blend also smooths too much (smooth
    patches on the report's Himalaya view). 128 registers (march). Evidence qa/waves/20261106/evidence/core/core_ab3.png.
  - Bubble warp (2026-11-05; key `cumulus_bubble_warp` 150 m, slot 554, `ciHu2.z`): the turret / bubble read rT is displaced by
    (s.g, s.b, s.a) - (0.45, 0.45, 0.5), x4 the setting (the cumulus lobes already fetched; no fetch). The bubbles are a union
    of true spheres, and from below their faces and creases read as circles and polka dots (A/B: gone with the bubbles off,
    kept with the fine ones off). 150: the circles break up; 300 tears the edges.
  - Head width (2026-11-05; key `cumulus_head_width` 0.5, slot 555, `ciHu2.w`): hVar's cell term reads
    mix(cells, 0.15 + 0.85 smoothstep(0.05, 0.45, cells), k): a cell's top near-constant over the cell, so the vertical profile
    (widest at zm) shapes the tower rather than the cell's 1 - d^2 dome stretched kilometres up. Fuller masses at the defaults,
    a little towering on decks at low bubbles. 128 registers.
  - Cost of core + bubble warp + head width (live A/B, user settings, 1600x900, RTX 3070 Ti, 3 interleaved reps, A-vs-A
    spread <= 0.2 ms; harness_runs/ab_cumulus_terms/gen.py): all three at 0 vs on, GPU ms: showers view (issue 181014)
    20.83 -> 20.38, below (180745) 21.43 -> 21.12, turrets (230832) 16.63 -> 16.41. On is 0.2-0.45 ms faster: the
    fuller masses leave less thin fringe for the march; the extra ALU does not show.
  - Open (2026-11-05): at the DEFAULT bubbles (3.0) the tall towers at Darwin (-12.5 130.8, 2036-11-22 07:00) have flat vertical
    faces, all on the same side, a few km tall (qa/waves/20261106/evidence/below/top_zoom.png). Not the clipmap (cdc_skip 0
    keeps them), not the weather cube's seam, not tower spread / LCL / per-cell or regional bases / core / edge; the cell
    lattice moves them. Not seen at bubbles 0.15.
    **Measured** (RTX 3070 Ti, 1600x900, the user's settings, one live app, perf-frames 3a40b2e's march vs this, 3
    interleaved reps, other agents on the GPU): cloud_march 10.19 -> 10.87 ms (Amazon from the ground), 7.87 -> 8.34
    (Amazon across at 4 km), 11.19 -> 11.33 (Darwin across, 3 km), 8.22 -> 8.41 (trade across, 3 km), 12.29 -> 12.01
    (congestus across, 7 km); rep half-ranges <= 0.16 ms. The cost is the taller towers' extra volume, not the code.
- **Layer cloud shapes: shreds, clustering, altostratus veil** (2026-12-29, wave 20261228 c13; `cv2LowA` /
  `cv2FieldLow` / `cv2FarColumn` / `cv2MidSigma`). Three settings, each 0 = the shape before it; none acts in SKY_LITE.
  - `cumulus_shreds` (`hurrlook.y`, 0..2, slot 522): where a cell is weak (`wispE`, strength e < 0.3; at 2, e < 0.8) the erosion is
    the lumps of 340-17 m (shape B + detail R), after a density boost that keeps the cover. The bubbles stand outside their
    cell's dome and the erosion was ~12 %, so a small cloud was a smooth egg. Thresholding the fine detail alone drew 20-40 m
    specks (confetti). A storm's own cloud (`wispE` <= 0) is left alone.
  - Near clouds stay soft: the ramp (50-150 m) is what is seen. Two forms of a "skin detail" were taken out
    again (below a 100 m footprint): a zero-mean term added to d moves the surface by ~7 m and cannot be seen; lumps that cut into
    the ramp's foot after a density boost change only the outline's texture, at any of three strengths. It needs a steeper margin.
  - `cumulus_clustering` (`pucks.z`, 0..1, slot 524; `cv2ClumpZ`, `cv2Clump`): 45 % of the cells' contrast gives way to the cluster
    Perlin at 1x, 4x and 16x, and between the groups the margin falls away (`lane`). THE LANES ARE THE POINT: e is clamped at 0,
    so the margin of clear sky is ~0 however far the field lies under the threshold, and the bubbles' crests lift it over 0
    everywhere: ~400 m round puffs at the same places at 0.10 and at 0.45 coverage. The lanes follow the 0.5-64 km cluster noise
    only. With the field's whole shortfall the imagery term (~320 km) emptied entire regions of their fair-weather cumulus.
    `cv2ClumpK`: gone from 0.65 to 0.95 coverage, so a deck stays closed (lanes through one cost ~1 ms, issue_20261109_184851 shot 5).
    Drawn cover straight down from 25 km, mean of 4 ocean sites, at map cover 0.10 / 0.25 / 0.45 / 0.70: without it 0.11 / 0.11 / 0.13 /
    0.20, with it 0.10 / 0.11 / 0.15 / 0.22 (single sites 0.04-0.26 at 0.45, without it 0.11-0.14). Area in clouds under 0.8 km
    (an earlier build, same weights): 55 / 63 / 57 / 27 %, then 32 / 26 / 13 / 6 %.
  - No setting of its own for stratocumulus: one that halved the span, lifted the field inside the closed cells and took the bubbles
    away could not be told from the clustering alone at 0.8 coverage, and cost 0.1-0.5 ms. From orbit the type at 0.8 is still
    scattered cloud, not a deck of closed cells.
  - `altostratus_veil` (`hurrlook.w`, 0..1, slot 531): on the altostratus share the mid layer's shaping noise falls to a fifth. With the
    altocumulus' cloudlet noise it was a field of broken cloudlets from the ground. NO SECOND FETCH here: a read of the shape volume
    stretched along the wind, behind `if (veil > 0)`, cost up to ~0.8 ms with the setting at 0 too.
  - Cost against the shaders without them, all three on (GPU frame, 3-4 interleaved repeats): issue_20261109_184851 shot 5 +0.1 ms,
    shot 4 0.0, natural cumulus from 9.5 km +0.2, near congestus +0.1. Code in `cv2LowA` costs with its setting at 0 as well.
  - Judge cover at several sites 100 km and more apart: one site can lie in a clear patch of the imagery term. A laboratory view is a
    `weather` shader variant that stores one type and one coverage over the globe; it does not place altocumulus (`cv2MidSigma`
    has its own regional noise).
- **Natural cloud bases: level, relief and patchy water by condition** (2026-12-29, c16; `natural_bases`, `pucks.w`, 0..1, slot 547,
  0 = one smooth level per region; not in SKY_LITE). The user: clouds are "just noise on a flat layer". What made them read so,
  measured: under a closed deck the base's spread within 1 km was 15 m, and the underside's brightness varied by 0.7-1.4 % of its
  mean at the scales where deck photos have 1.3-9 %. "Base roughness" and "Cumulus height variation" are one value for the globe and
  move neither. THE BRIGHTNESS COMES FROM OPTICAL DEPTH, not from the relief: the relief alone (up to 350 m) left the plates smooth.
  - Level (`cv2NatLevel`, shared by `cv2LowA` and `cv2FarColumn`): +-68 m over 1-8 km on convective types (neighbours share it; base
    AND top move), 180 m lower under rain (base alone). The CPU's bounds (`shell.x`, `lowTopB`) carry these numbers BY HAND.
    Taken out: a second level ~450 m up in patches where a deck and cumulus overlap. It drew grey, hard-edged patches in closed decks
    from 120 km (knockouts: this term alone makes them; why the lifted cloud goes grey was not found).
  - Tops: `hVar` takes the cell's strength and the ~4 km cluster noise.
  - Relief: raise only (the base height is the cloud's lowest point, as the clipmap's base band assumes), carried as a NEGATIVE
    `baseAmp`: 130 m on a fresh cumulus, 300 m on a deck, 450 m under rain, none on weak cells and none on a cloud's thin
    rim (none at e < 0.1, full at 0.5), else the outline moves inward: cover -9 % on a broken deck, -10 to -20 % in fair-weather
    fields (ramp 0-0.35: still -4 to -8 % on a coast; 0.1-0.5: within 2 %), x 0.15-1.35 by region
    (`rV`, ~4-16 km), at most 0.35 of the cloud's depth: x 1.5 at the noise's crests, 0.5 went through closed decks. Both noises are normalised to their standard deviation (Perlin 0.06: the
    first version's nominal 170 m were 40). A deck takes the Perlin waves only: the Worley lumps hung as round pouches (mammatus).
  - Patchy water (last step of `cv2FieldLow`, `f.sigma *= exp(..)`): lognormal over 200-800 m, spread 0.8 x relief / 250 m, mean
    kept, gone by a 1 km footprint. In f.sigma, so the march, the light march, the clipmap and the shadow volumes all have it. Storms
    have none: their `baseAmp` is positive.
  - ONE CAPTURE OF A GRAZING-SUN UNDERSIDE PROVES NOTHING ABOUT ORANGE PATCHES: with the same shaders, simulation time and settings
    a patch of direct sunlight stood on the deck in some captures and not in others (issue_20261228_181758 shot 1; today's build 2 of
    5, faint in a third). Cause not found. Repeat a capture several times before blaming a term or `light_len_m`.
- **The blue-noise tile drawn over half-shadowed cloud, and shadows only near the eye (2026-10-12, user issues
  20261012_202341 / _195811; Sun 0.1-0.9 deg, light footprint 0, accumulation 0, history weight 0.02):**
    - **Clear sky returns to exactly clear (2026-12-19, issue_20261219_194209 "Odd temporal artifact on the sun grazing
      horizon").** A turn or a zoom has no parallax, so its history is taken unclamped (`uK`), and each resample of a
      clear pixel stores its transmittance a half-float step (0.0005) short of 1; the still weight moves it back by less
      than a step, so it stayed. Nothing shows it except the aureole within ~1 deg of the Sun (sat_sky.frag, ~1600 x the
      optical depth): old frames' footprints stood there as bright, grained boxes for as long as the view was held. Where
      every new sample round a pixel is clear (`mn.a` > 0.9995) the history gains at least 0.001 a frame
      (cloud_v2_resolve.comp, after the blend). Any other use of -log(T) near T = 1 needs the same care.
  - **The resolve's still-view clamp box is 7x7 new samples** (`cloud_v2_resolve.comp`, `stillW`, motionPx < 0.05-0.5),
    not 3x3. All-or-nothing samples (a point sample lit or self-shadowed under a grazing Sun): a frame whose nine
    samples agree has a zero-width box and the history's mean was clamped to that value; which frames agree is a
    function of the 64-texel blue-noise tile, so the tile showed (autocorrelation 0.85 at 128 px, 9.3 levels of grain,
    16 levels darker than the mean). 7x7: 0.4 levels, the unclamped mean (5x5: 1.8; a slack of 0.75 x the box mean:
    4.8); cost within noise. Measure with a high-pass std + the lag-128 autocorrelation of a still capture.
    **With "Accumulation" 0 a reset still takes ~500 frames to converge at weight 0.02** (15 levels at 40 frames, 3 at
    240); at 32 it is 0.8 at 40 frames.
  - **Cloud samples read the SHAFT lattice** (`cv2SunShaftT`, cloud_v2_march.comp after the cascade's lookup, at the
    point where the light march ends; 128 registers) within its window (~14 km across the Sun), and **its rays march
    their own far field** (`kShaftFar` 16 quadratic steps from the window's sunward end to `cv2SunGridLen`, the same
    loop and call site) instead of starting from the cascade's value; it is baked whenever the cascade is on (was:
    only with "God rays" > 0). The cascade's cells are 0.8-1.4 km across the Sun's b axis and a grazing Sun's far
    shadow is a layer a few hundred metres deep: it read lit where the fine grid read full shadow, so a cloud was
    shadowed only inside the fine grid, i.e. within 3-6 km of the eye (isolated with march variants: cascade only /
    + shaft / the fine grid as a tube). Cost within noise (43-45 ms either way at the test view).
  - **Two RINGS of the shaft lattice** (`cv2SunShaft[2 x 128 x 128 x 32]`, flash buffer +2 MB; ring 1's lattice in
    `cv2.sunCasc6`, both cells and ring 1's knot spacing / bake weight in `sunCasc7`, UBO 896 -> 928; CPU
    `cv2Shaft2Lat*`): a ring reaches 56 cells from the eye across the Sun. Section "Cloud shadows & god rays":
    "Cloud shadow ring 1 cell (m)" (`clouds_v2.shadow_ring1_cell_m` 250, slot 286: ~14 km; also the god rays' reach),
    "ring 2 cell (m, 0 = off)" (`shadow_ring2_cell_m` 1000, slot 287: ~56 km), "ring 2 depth (x)"
    (`shadow_ring2_depth` 0.5, slot 288: its knot spacing along the Sun = ring 1's x the cells' ratio x this);
    `kCloudSliderSlots` 289. Lightning workgroups 15-16 bake ring 2 (dispatch 17; the field read at a quarter-cell
    footprint); a changed cell refills its ring (~40 frames). The march reads both through `cv2SunShaftRings` (ONE
    call site, a 2-iteration `[[dont_unroll]]` loop: 128 registers), inner ring first, then the cascade. GPU frame
    identical with ring 2 off / 1000 / 2000 m (29.9-30.0 ms). Beyond ring 2 it is still the cascade. Not judged in
    fast flight: a ring's ray is re-baked every 32 frames.
  - Harness: a script's `report load` path needs FORWARD slashes (the parser takes a backslash as an escape);
    `reports.py show` prints it so.
- **Review 27 (records 13-14):** the far-sea ripple's level blend drew RINGS round the observer (worst in motion): a level
  took a different offset as the incoming and the outgoing one (`seaRippleLevel(k)` is now one function of k), and the
  mix of two independent levels dipped to 0.71 contrast mid-way (renormalised). "Far sea ripple size (px)" (slot 256,
  `seaTune.w`, default 1.5 since 2026-10-20, was 5): the cell in along-view footprints; lower = finer ripples, more shimmer.
- **Review 28 (record 15):** **the sea's hard line at the wave range** was the reflection's lost-slope roughness
  (`seaRough`), set only inside the range (blend < 0.99): past it the roughness fell from ~seaState / 2 to 0 in a pixel,
  wherever the range was. It is computed from the footprint everywhere now; "Sea wave range fade" (slot 257,
  `ocean_wave_range_fade` 0.4, UBO `cityLod2.z`) is the share of the range the waves fade over. **Mesh flares sit on
  their glint:** a meshed satellite's sprite (point, bloom, the point-like glare) is placed at the Sun's image in its
  dominant lobe (d = s - 2 (s.n) n from the camera, clamped to the lobe as a square of its area along the group's in-plane body axes (2026-10-06; a circle of half the
  side put it 25 px off a Reflect mirror's Sun image from 500 m), weighted by its specular share;
  CPU double, `GpuMeshKeepList` entry w, octahedral), not its centre, so the flare no longer jumps when the mesh's own
  glints take the glare (12-36 px). Benchmark: Reflect Orbital #2700 from Fairbanks — the observer is 1.26 deg off its
  beam axis (it sees the mirror lobe's GGX tail), so up close the Sun's image is a FIXED point in the sky 1.26 deg from
  the satellite and the mirror grows past it (the "drift" is the optics; with time running it moves as the mirror
  tracks its site). The environment probes are not involved (the Sun glint is analytic; sharp reflections are per
  frame). The GPU-parity log's mismatches at ~170 m are the GPU's float satellite position (0.5 m = 0.17 deg there);
  0.02 mag at 6 km.
- **The low shape volume is read in a rotated frame (2026-10-04, `shapeRotA`, `anchorShapeA/StormA`):** a tiling 3D volume
  sliced by the sphere repeats wherever the local horizontal plane holds a short lattice direction of the tile (an axis,
  a face or body diagonal): the equator always holds z, and with the drift the meridians every 45 deg hold x, y or a
  diagonal - rows of the same puffs (user snapshot, 9.6 N 134.6 W, frame 0's clearance 0.007). The CPU keeps the identity
  where its clearance (min |up . v| over those directions, longer ones x1.3 / x1.6) is >= 0.05, else the clearest of
  three fixed rotations (harness `state` -> `clouds_v2.shape_frame`). A switch reshapes the lobes, never the
  placement. Tried: per-sample warps (Perlin, analytic sines, in place or not) all flipped cv2FieldLow to ~220
  registers (+5-9 ms); a cross-fade of two frames cost 0.7 ms idle. Only the low lobes and storm lobes use it; the
  detail erosion, cells, mid layer etc. still tile in the drifted ECEF frame.
  **The cumulus CELL volume too, since 2026-11-07** (`cellA` / `cellB`, clouds_v2.glsl `cv2CellUV`; issue_20261107_125245
  "noise repetition"): Weather v2 removed the drift, so the map frame is the Earth's and the 32-km cell tile's rows stood
  still along the equator: from orbit the cumulus lay in straight N-S streaks and a ~100-km lattice (-2.5 146.7, -1 -150).
  Read now through the same frame and, during a frame change's fade, a ray's share in the old one (a change moves the
  cells; the history eases it). Same registers (250) and cost; gate unchanged. Diagonal cloud rows at ~35 N -150 remain:
  they are not the cells, the mesoscale terms or the morphology (all knocked out), and read as streets.
- **`GpuCloudV2Params` mirrors `CloudV2Params`** (all vec4/mat4; offsetof asserts) — keep the order.
- Noise volumes are mip-mapped and read at the pixel footprint (`cv2Lod`). Lighting, shadow and beam
  samples pass detailAmt 0 (MEAN erosion) and the VIEW footprint; the coarse march passes -1 (none).
- All v2 screen images live in VK_IMAGE_LAYOUT_GENERAL (memory barriers only).
