# Moon and eclipses

How the Moon is drawn as a body at its true position, and how both kinds of eclipse are rendered: the Moon
darkened by the Earth's shadow, and the Sun hidden by the Moon with the Moon's shadow falling on the air, the
ground and the clouds. The ephemeris (the Moon's position, the Sun's distance, eclipse search) belongs to
[Sun, Moon and planets](../simulation/sun-moon-planets.md); this page starts from the values the CPU hands to
the shaders.

## What the CPU provides

`updatePositions()` computes the Moon's geocentric position and, from it, everything the shaders need. These
ride in the `CloudParams` UBO and the push constants:

| Value | Where | Meaning |
|---|---|---|
| `moonDirENU.xyz` | `SatDrawPC`, `PointDrawPC` | the **topocentric** direction from the observer (up to about 1° of parallax from the ground, far more from deep space) |
| `moonDirENU.w` | `SatDrawPC` | the **night key** strength relative to full Moon: the Moon's phase-law light \( V(a) = V_0 + 0.026\,a + 4\times10^{-9} a^4 \) (scaled by lunar-eclipse dimming) summed with the scripted Betelgeuse supernova's light when active. Every moonlit term reads it. A quarter Moon gives about 0.09 of full, a 32 % crescent about 0.04; the supernova at V -11.2 adds 0.25 (0.077 lux vs full Moon's 0.31 lux). |
| `moonDirENU.w` | `PointDrawPC` | the drawn angular radius (rad), for the star cull |
| `cloud.moonCenter.xyz` | UBO | the Moon's centre from the Earth's centre, in the observer's ENU axes, km |
| `cloud.moonCenter.w` | UBO | the drawn angular radius (rad) |
| `cloud.moonMisc.x` | UBO | the share of the Sun's disc the observer sees past the Moon |
| `cloud.moonMisc.y` | UBO | 1 when a solar eclipse is possible this frame (the Moon within 2° of the Sun, geocentric) |
| `cloud.moonMisc.z` | UBO | 1 when a lunar eclipse is possible (the Moon within 2.5° of the antisolar point) |
| `cloud.moonMisc.w` | UBO | the Moon's distance, km |
| `cloud.moonPole.xyz`, `cloud.moonPrime.xyz` | UBO | the Moon's body frame in the observer's ENU: its north pole and the direction of its prime meridian on the equator (the IAU rotation model, below) |
| `cloud.moonPole.w`, `cloud.moonPrime.w` | UBO | "Moon relief" and "Moon shadows" |
| `cloud.moonTint` | UBO | RGB colour tint applied to moonlit surfaces during a lunar eclipse |
| `cloud.taaJitter.w` | UBO | the Sun's **true** angular radius (0.2624° in July to 0.2711° in January) |

The Sun's true radius is what decides whether an eclipse is total or annular, so it is computed from the Sun's
distance rather than taken as a constant. Its name in the shaders is `kSunAngR`.

The two "possible" flags exist so that every per-pixel eclipse test is a uniform branch: outside an eclipse
season the eclipse code costs nothing but the branch.

## The Moon's disc

`sat_sky.frag` tests each pixel's ray against the Moon's sphere of angular radius `cloud.moonCenter.w`. In full sky
variants, the ray first passes through the same [refraction table](refraction.md) as the Sun (`refrLookup()`): each
pixel's apparent elevation maps per colour channel to the true direction the light came from (channels whose ray hits
the ground draw nothing), and the disc limb is anti-aliased per channel from the small offset angle across one input
pixel (with the normal taken from the lateral offset). Moon pixels carry the sky TAA marker `0.975`, and on a still
view the TAA resolve skips the flash rule on them so crater rims and the limb accumulate cleanly without staircase
flicker. `SKY_LITE` and `SKY_ENV` keep the unrefracted straight ray. On a hit:

- **Size.** The drawn radius is the true radius × "Moon size (x real)" (default 1, its true 0.5° disc). Within
  1.5°-4° of the Sun any larger scale eases back to 1, so a solar eclipse's contacts, totality and annularity happen
  at their real geometry.
- **Orientation: the real rotation.** The surface point is turned into the Moon's body frame (`cloud.moonPrime`,
  `moonPole`) and looked up by selenographic longitude and latitude. The body frame is the IAU WGCCRE 2009 rotation
  model (Archinal et al. 2011: the pole's right ascension and declination and the prime meridian's angle, with the
  periodic terms E1 to E13), computed on the CPU in double, in the ICRF taken as the sim's inertial frame. The optical
  libration (about ±8° in longitude and ±7° in latitude), the pole's position angle (the lunar pole lies near the
  ecliptic pole, not the celestial one) and the parallax of the observer's own position all come out of it, and from
  deep space or behind the Moon the real far side shows.
- **The map** (`assets/textures/moon_maps.rgba16f`, binding 2): an RGBA16F equirectangular mip chain, 2048 × 1024 at
  level 0, in selenographic longitude and latitude. RGB is the albedo from the LROC WAC colour mosaic, A the height in
  km from the LOLA elevation model (`ldem_16`). `tools/make_moon_maps.py` bakes it from the NASA SVS CGI Moon Kit
  (cached in `build/moon_cache/`), scaling the albedo so the near side's face-on mean matches the photometry the
  disc was tuned with. The file is `"SLMN"`, width, height and mip count (little-endian `uint32`), then the levels'
  half floats, level 0 first; the app uploads it without decoding. If the file is missing, `createMoonMap()` spreads
  the face-on `full_moon.png` over the near hemisphere instead. The level is chosen from the pixel's footprint on the sphere (explicitly: the longitude seam
  would break derivatives).
- **Relief.** The heights' gradient at that level tilts the normal, × "Moon relief" (× the LOLA heights; 0 is the
  smooth sphere), faded in as the disc's radius passes 8 to 30 pixels.
- **Cast shadows** ("Moon shadows"). Near the terminator, where the Sun is less than about 17° above the smooth
  sphere and the disc is over 20 pixels in radius, `moonTerrainSunVis()` marches 14 steps toward the Sun over the
  heightfield, growing geometrically from 1.5 texels of the pixel's level (reading coarser levels as the steps grow,
  so nothing aliases), and takes the least elevation margin over the terrain against the Sun's angular radius: the
  share of the Sun's disc a point sees. Crater floors and mountain shadows fill the terminator, and peaks past it
  catch the light.
- **Photometry: Lommel-Seeliger.** Regolith scatters as \( 2\mu_0 / (\mu_0 + \mu) \) (\(\mu_0\), \(\mu\) the cosines
  to the Sun and to the eye on the tilted normal), not as Lambert: the full Moon is a flat disc and a half Moon is
  bright up to its terminator. The disc's total light follows Allen's phase law at **this view's** phase angle
  (`moonDirENU.w` is the geocentric one, which differs by up to 180° from beyond the Moon), divided by the
  Lommel-Seeliger sphere's own integrated phase function, so the disc carries exactly the phase law's light; the
  scale keeps the full Moon's total light. A constant 0.605 stands in for the limb darkening the photo carried.
- **Earthshine** \(0.0008\,\mu\,(1 - f)\), with \(f\) the lit fraction: strongest at new Moon, when the Earth seen
  from the Moon is full.
- **Air.** In full sky variants, extinction uses the bent path's air columns plus haze near clouds toward the Moon;
  other variants attenuate by the camera-side Rayleigh and Mie column.
- **A limit for the whole disc.** At the night exposure a high full Moon would fill with white. The disc is multiplied by one
  factor, \((1 + l^4)^{-1/4}\), where \(l\) is its level from the phase, the eclipse, the limb darkening, the air and the
  exposure. That brings the map's middle grey (0.62) to at most 1.1 before the tone curve, so the seas stay readable. One factor for the
  disc keeps the contrast between seas and highlands. A crescent, the daytime Moon and the umbra are below the limit. Moonlight and the Moon's glow do not
  take it, nor do photo mode's sensor and the environment probes.
- **Occlusion.** Any terrain, sea or opaque cloud on the pixel's ray hides it.
- **Moon-base glints.** Solar-array glints from [Lunar bases](../modding/lunar-bases.md) are pickable within 8 px of a
  drawn glint (displaying the base, magnitude, array area/rows, phase angle, glint window and lit rows).

**Variants.** The environment probes (`SKY_ENV`) draw the map without relief or shadows. `SKY_LITE`
reads the map with the implicit level and keeps Lambert × the lit fraction with the limb darkening
\(0.35 + 0.65\sqrt{\mu}\), within its size budget. Potato's `sat_sky_minimal.frag` keeps a face-on full-Moon photo:
`updateMoonDescriptor()` rebinds binding 2 when the minimal sky is in use. The phone's sky draws the same map, frame, relief, phase
law and eclipses as the full sky, without cast shadows ([The phone's picture](phone.md)).

**Glow and sky dimming.** After the tonemap the Moon adds a tight corona and a wide diffuse halo centred on the
refracted Moon as seen, scaled by the air the ray crosses so neither appears above the atmosphere. In full sky
variants, the moonlit sky, corona and halo are weighted by what the pixel shows of the air: behind a cloud by the
cloud's transmittance, and in front of a cloud by the share of the ray's Rayleigh in-scatter \( (1 - e^{-\tau}) \) in
front of the cloud (from the composite air split), keeping the halo cut at the horizon (`hClip`) for both shares.
`moonSkyBgMag` adds the Moon's phase-law light (18 mag/arcsec² at full Moon high up, scaled by \( (\sin el / 0.5)^2 \)
and the air's share) to `darkSkyVis` in linear light, dimming the Milky Way, star clouds, zodiacal light and sea
reflection from the faint arms inward. See [Atmosphere and sky](atmosphere-and-sky.md#moonlight-moon-glow).

### Night key and the supernova

The Moon and the scripted Betelgeuse supernova (Type II-P, peak V -11.2; see
[Sun, Moon and planets](../simulation/sun-moon-planets.md#betelgeuse-variability-and-the-supernova)) fold into one
directional **night key** light
(`nightKey`) whose direction is their light-weighted mean (a Moon below the horizon does not pull it down) and whose
strength is their summed light relative to the full Moon. The ground (direct and moonlit sky ambient), sea glint and
foam, cloud key light (with phase, halos and bows), moonlit sky colour and Milky Way / zodiacal light dimming all read
the night key, while the Moon's disc, corona and halo stay on the Moon. `SKY_LITE` and `SKY_ENV` keep the Moon alone.

### Depth

The Moon writes its own distance into the unified depth when no nearer surface does (`cloud.moonMisc.w`), so:

- stars and planets behind it are hidden by the hardware depth test (they draw at infinity);
- satellites, all nearer than the Moon, draw in front of it.

`star_point.vert` additionally culls stars inside the Moon's drawn (refracted) radius (`PointDrawPC::moonDirENU.w`)
before rasterising them, and the Milky Way and zodiacal light are gated off on the disc.

### Selecting the Moon

The Moon is a selectable body, like a satellite, a planet or a star. A click on its drawn disc selects it
(`pickMoonAt()`, `selectMoon()`); the click is tested against the disc as drawn, refracted and scaled by "Moon
size" (`moonDiscPx()`). Its place in the pick chain (`pickAndSelectAt()`) follows what is in front of what:

1. a comet, then a Moon-base glint, both of which keep priority on the disc;
2. the disc itself, unless a satellite is drawn there (a transit: the satellite is in front and is selected).
   Planets and stars behind the disc are not drawn, so they are not tested;
3. planets, stars and satellites elsewhere;
4. last, the margin round a small Moon: a click within 6 px of the disc (or within 12 px of its centre when
   the disc is smaller than that, as in a wide field) selects it only when nothing else is there.

The selection draws corner brackets round the disc and a readout panel beside it, rewritten every frame
(`formatSelectedMoonInfo()`): the phase by name (waxing while the Moon is east of the Sun along the ecliptic),
the lit share \( (1 + \cos a)/2 \) and the phase angle \( a \), the apparent magnitude, the true angular
diameter, the topocentric distance, and altitude and azimuth. The magnitude is Allen's phase law at the
observer's own phase angle and distance \( d \) (`moonApparentMagnitude()`):

\[
V = -12.73 + 0.026\,|a| + 4\times10^{-9}\,a^4 + 5\log_{10}\frac{d}{384\,400\ \text{km}},
\]

which gives -6.9 for a 7% crescent. The same function serves photo mode's target lookup.

!!! warning "Invariant"
    `moonDirENU.w` is the Moon's **light** relative to full (the phase law itself, with eclipse dimming and the
    supernova), not its lit fraction. A magnitude derived from it as if it were the lit fraction reads about
    2 mag too faint for a thin crescent. Anything that needs the Moon's magnitude calls
    `moonApparentMagnitude()`.

The panel's Track button (and the T key) keeps the camera on the drawn disc's centre. Clicking empty sky
deselects the Moon, and any other selection replaces it. In [photo mode](../simulation/photo-mode.md), while
the Moon, a planet, a comet or a star is selected, the Pointing group's "Point at selected" aims the
instrument at it through the target go-to, with the same frame lock and tracking as a looked-up target.
Harness: `select moon`; `state` reports `selection.moon`, `moon_lines`, `moon_screen` and `moon_disc_px`.

## Lunar eclipses

When `cloud.moonMisc.z` is set, every point of the lit disc is shaded with the Earth's shadow **seen from that
point**:

1. The point's position on the Moon, Earth-centred, km.
2. The Earth's disc from there: angular radius \(\arcsin(6446\,\text{km} / d)\). 6446 km is the Earth's radius
   enlarged by 1/85 for the atmosphere's contribution to the shadow (Danjon's rule).
3. The Sun's disc from there, including the Sun's 0.15° parallax between the Earth and the Moon.
4. The visible share of the Sun is one minus the overlap of the two discs (`discOverlapFrac()`), which gives the
   penumbra's gradual darkening and the umbra's edge with no special cases.
5. Inside the umbra, red light refracted into the shadow by the Earth's atmosphere,
   \( (1, 0.33, 0.12) \times 0.025 \), brightest at the umbra's edge and dimming to 0.45 at its centre.

Each frame near a lunar eclipse, the CPU integrates this disc shading over the visible lunar face into an RGB factor
relative to the uneclipsed Moon. Its luminance scales the Moon's light (`moonDirENU.w`) for everything the Moon lights
(clouds, ground, sea, moonlit sky, halo, star dimming), and its colour (`CloudParams.moonTint`) tints them — falling to
about 0.007 of full Moon (~5.4 mag) and deep red at totality, clamped from below by `clouds.moon_eclipse_floor`
(default 0.04 of full Moon) so clouds remain faintly red-lit at totality while the Moon's disc keeps its full darkening.

## Solar eclipses

A solar eclipse is rendered in two parts: what the observer sees of the Sun, and the Moon's shadow on
everything the Sun lights. The story's own solar eclipse is the real total eclipse of 2041-04-30 over Africa <!-- history-ok -->
(the "Great African Eclipse" of the event windows and the default bookmark of that name). Two scripted bodies
are in the sky with it and follow the same eclipse light: the Great Comet, 1.65° from the Sun and dimmed by the
sky's light share rather than by daylight ([Comets](../simulation/comets.md)), and the Sun's Fury's sunspot
group on the disc ([Sun, Moon and planets](../simulation/sun-moon-planets.md#sunspots)).

### The Sun seen past the Moon

Near the Moon (centre separation below about 2°, eased between 0.02 and 0.035 rad) the Sun's disc changes:

- it takes its **true** radius regardless of the "Sun size" slider (`clouds.sun_size`, default 1);
- pixels on the Moon's disc hide it;
- the glare lobes and the wide corona scale with `cloud.moonMisc.x`, the share of the Sun the observer sees;
- at totality — weighted by \( (1 - \operatorname{smoothstep}(0, 0.02, \text{share}))^2 \) — the **solar corona**
  is drawn around the Sun **as seen** (its refracted disc's ray);
- when the Sun is hidden (totality or coronagraph), the zodiacal light brightens inward as the F-corona rather than
  stopping 5-10° from the Sun.

The lens flare and the Sun's bloom seed (`FlareSourcePC::sunRefIntensity`) scale with the same share. The
satellites' soft brightness ceiling (`SatFlarePC::sunRefIntensity`) deliberately does not: it caps every
satellite, and zeroing it would zero them all.

### The Moon's shadow per point

`shaders/include/eclipse.glsl` gives the shadow at any point in space:

- **`eclipseSunVis(p, sunD, blurKm)`**: the share of the Sun's disc seen from p past the Moon. The covered share
  is the equal-disc lens area evaluated where the Moon-Sun separation lies between the umbra's edge
  \(|a_m - a_s|\) and first contact \(a_m + a_s\); this is exact for equal discs and within about 2 % of the Sun
  for the real radii. An annular eclipse leaves the ring \(1 - a_m^2/a_s^2\). `blurKm` > 0 widens both edges by
  that radius, which turns the direct visibility into the visibility of the sunlit air around the point.
- **`eclipseSkyLight(p, sunD, h)`**: the **sky light** at a point in the shadow. The visibility blurred over
  180 km (`kEclipseSkyBlurKm`, the sunlit air that lights a point's sky), coloured by the path that light takes:
  80 km sideways through the air at the point's height (`kEclipseSideKm`), plus the ozone shell crossed at a
  grazing angle (secant about 20). Low in the shadow it is deep orange, the 360° sunset of totality; high up it
  is pale; outside the shadow it is white. The ozone's Chappuis band removes green and yellow, which makes the
  shadow's zenith deep blue rather than teal.

`cloud_v2_march.comp`, `cloud_v2_far.comp` and `sat_sky.frag` all call these with the same geometry, so the
shadow falls identically on air, ground and cloud. A CPU mirror, `eclipseSunVisCpu()`, gives the observer's own
sky light for exposure.

### The sky in the Moon's shadow

In the atmosphere loop, aerial-perspective volume (`sky_ap.comp`) and sea reflection march, every sunlit sample calls
one shared helper `eclipseLightK()` (exactly 1 outside the penumbra):

\[
a \leftarrow a \left[ v_D + (1 - v_D)\,k\,S(p) \right],
\qquad v_D = \text{eclipseSunVis}(p, 0),\quad S = \text{eclipseSkyLight},\quad k = 2
\]

where \(k\) (`kEclipseMultiScatter`) stands in for second-order scattering from the sunlit air around the
shadow. Single scattering alone would leave the umbra black. The orange horizon of totality comes out of this
without any colour grading: the lit air beyond the umbra seen through the low air, plus the reddened sideways
light. Because the test is per sample, from space the air over the shadow is dark too, and the shadow on the
ground stays sharp. The sea's sky-reflection march applies the same expression.

### Which terms take the eclipse factor

Every term lit by the Sun must take it, or that part of the scene stays at full daylight through totality.

| Term | Where | Factor |
|---|---|---|
| sky in-scatter, per sample | `sat_sky.frag` atmosphere loop and `sky_ap.comp` | direct + 2 × sky light |
| sky multiple scattering, per sample | the same | direct + 2 × sky light |
| sky reflected in the sea | `sat_sky.frag` reflection march | direct + 2 × sky light |
| land, direct sun | `sat_sky.frag` (`sunDiscVis`) | `moonSunVisible()` = direct |
| sea, direct sun | `sat_sky.frag` (`directSun`) | direct |
| terrain sky light | `sat_sky.frag` (`skyAmbientTerrain`) | sky light |
| cloud key light, per sample | `cloud_v2_march.comp` | direct (`eclipseSunVis`) |
| cloud sky light (zenith cache) and deck diffuse sunlight | `cloud_v2_march.comp` | sky light, direct |
| fog and dust, Sun and sky | `cloud_v2_march.comp` fog/dust march | direct, sky light |
| far cloud layer | `cloud_v2_far.comp` | direct, sky light |
| Sun disc, glare, corona | `sat_sky.frag` | the observer's share |
| lens flare | `sat_sky.frag` | the observer's share |
| the Sun's bloom seed | `FlareSourcePC::sunRefIntensity` | the observer's share |

None of these change the cloud march's register count; it stays at 128 (see
[The cloud march](clouds/march.md)).

### Exposure during totality

`SatelliteSim::skyExposure()` multiplies its dayness by the sky light left at the observer
(`moonEclipseSkyObs`, the 180-km blurred visibility), so it moves linearly toward the night exposure: at the
umbra's few percent of sky light it is about twilight's. `skyExposure()` sets the exposure of the environment
probes and the mesh bloom threshold. The sky pass's own exposure ramp in `sat_sky.frag` applies the same factor
(`cloud.moonMisc.y` carries 1 + the sky light left while an eclipse is possible), so the two agree; the point
sources follow the global exposure (`globalExposureEV()`), which an eclipse does not change.

## The solar corona

`fillCorona()` (`SatelliteSimCorona.cpp`) computes the dynamic solar corona on the CPU each frame as a pure function
of sim time (passed via `GpuRefraction::cor*`), and `solarCoronaDyn()` in `sat_sky.frag` evaluates it out to
24 solar radii (`kCoronaMaxR`, fading over the outer half and scaled by `kCoronaGain` = 0.4; `SKY_LITE` keeps a
simpler symmetric corona within its SPIR-V budget):

- **Solar cycle and current sheet.** Near solar minimum the corona flattens into a belt along a nearly flat neutral
  current sheet with polar coronal holes full of plumes; near maximum it rounds out, with the current sheet warped up
  to ~70° and streamers at all latitudes as the Sun turns with a 27.2753-day synodic Carrington period.
- **Field lines and symmetry.** Fibres follow dipole field lines (\(\sin^2\theta / r\) constant) out to a source
  surface at 2.5 R (`kCoronaRss`) and run radial beyond it, with footpoints mirrored across the solar equator so
  hemispheres join without a seam. Past ~3 R the smooth K-corona background falls away faster than ray bundles and
  helmet streamers, leaving beams in the outer corona.
- **Mip-chained fibres.** Because `cloudNoiseTex` has no hardware mips, the shader cross-fades a hand-made octave
  chain by texels per pixel (2.6× octave where resolved, coarser octaves elsewhere; 6.3× filaments only where resolved
  inside ~8 R) so rays flow smoothly under time warp without TAA choppiness.
- **Streamers and sunspot limbs.** Up to 12 soft-capped helmet streamers (living 2-5 rotations along the current sheet,
  or anywhere near maximum) plus the largest sunspot groups near the limbs project along the east and west limbs.
- **CMEs.** Up to 6 soft-capped CMEs combine Earth-directed halo CMEs behind geomagnetic storms (leaving at transit time
  before arrival, e.g. the Sun's Fury 17.5 h before impact) and limb CMEs (three-part bubble: bright loop, dark cavity,
  bright core) governed by the solar cycle and their own launch bin's Kp. Limb CMEs cross the 24 R field in ~3-18 h,
  fade in over 1 h and out over 12-24 R, sweep corona rays aside and blow out crossed streamers (which reform over
  ~1 day).
- **Colour, chromosphere and axis.** Pearl white (slightly warmer at the limb) with an H-alpha pink chromosphere rim
  (~0.015 R) and prominences up to ~0.1 R; the Sun's rotation axis is taken as the ecliptic pole projected on the sky.

## Settings

| UI label (tab) | `settings.json` key | Default |
|---|---|---|
| Moon size (x real) (Sky > The Moon) | `clouds.moon_size` | 1 (0.25-4) |
| Moon relief (x LOLA heights) (Sky > The Moon) | `clouds.moon_relief` | 1 (0-4) |
| Moon shadows (0/1) (Sky > The Moon) | `clouds.moon_shadows` | 1 |
| Moon gain (Terrain) | `clouds.moon_gain` | 0.013 |
| — | `clouds.moon_eclipse_floor` | 0.04 (0-1) |
| Sun size (x real) (Sky > Refraction and mirages) | `clouds.sun_size` | 1 (0.25-4) |

The eclipse geometry constants (`kEclipseSkyBlurKm` 180, `kEclipseSideKm` 80, `kEclipseMultiScatter` 2, `kCoronaGain`
0.4) live in the shaders. The harness command `eclipse solar|lunar` jumps to the next eclipse and places the observer in
it (see [Automation harness](../development/harness.md)). Harness `state` → `moon` reports the libration
(`libration_lon_deg`, `libration_lat_deg`), the pole's position angle (`pole_pa_deg`) and the sublunar point
(`sublunar_lat_deg`, `sublunar_lon_deg`).

## Where in the code

- `shaders/sat_sky.frag`: the "Moon disc" block, `moonMapUV()`, `moonTerrainSunVis()`, `discOverlapFrac()`,
  `moonSunVisible()`, `solarCoronaDyn()`, the eclipse terms in the atmosphere loop and the Sun disc block.
- `src/simulations/SatelliteSimCorona.cpp`: `fillCorona()` (dynamic corona, streamers, CMEs).
- `tools/make_moon_maps.py`: the albedo and elevation map.
- `shaders/include/eclipse.glsl`: `eclipseSunVis()`, `eclipseSkyLight()`, `eclipseLightK()`.
- `shaders/cloud_v2_march.comp`, `shaders/cloud_v2_far.comp`: the cloud, deck diffuse and fog terms.
- `shaders/sky_ap.comp`: aerial-perspective eclipse attenuation.
- `shaders/star_point.vert`: the star cull behind the Moon.
- `src/simulations/SatelliteSimMoonBases.cpp`: selecting the Moon (`moonDrawnEnu()`, `moonDiscPx()`, `pickMoonAt()`,
  `selectMoon()`, `moonApparentMagnitude()`, `formatSelectedMoonInfo()`, `pickAndSelectAt()`).
- `src/simulations/SatelliteSim.cpp`: `updatePositions()` (IAU body frame, lunar eclipse light/tint integration, night key), `skyExposure()`, `CloudParams` fill, `createMoonMap()`, `updateMoonDescriptor()`.
