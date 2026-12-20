# Aurora and airglow

The emissive upper atmosphere: the faint airglow that every night sky carries, the natural night sky's own veil
of light, and the aurora around the
geomagnetic poles. All are drawn as emission added to the sky; airglow does not light the ground, while the aurora
contributes a sky-integrated ambient light to the clouds, sea and ground. The scattering atmosphere they sit in is on
[Atmosphere and sky](atmosphere-and-sky.md); the half-resolution compute pass that draws the aurora is shared with the
clouds ([The cloud march](clouds/march.md)).

## Where each part is computed

| Part | Pass | Resolution |
|---|---|---|
| Green and sodium airglow | `sat_sky.frag`, inside the atmosphere loop | full |
| Red airglow | `cloud_march.comp`, `airglowRedMarchCS()` | half |
| The natural night sky's veil | `sat_sky.frag`, after the tonemap, with the Milky Way | full |
| Aurora volume and sheets | `cloud_march.comp`, `auroraMarchCS()` | half |
| Aurora in environment probes and mirrors | `sat_sky.frag`, `envAurora()` (`SKY_ENV` only) | probe |
| Aurora and airglow reflected in the sea | `sat_sky.frag`, ocean branch | full |

The half-resolution results are added to the cloud composite's in-scattered light (`B_total`, stored in the
cloud target A), which `sat_sky.frag` composites as `color x cloudB + cloudA`. The aurora therefore respects the
shared scene depth: terrain in front hides it ([Terrain](terrain.md#the-terrain-march)).

## Airglow

Three emission bands, each a Gaussian shell in altitude:

| Band | Line | Peak | Half-width | Colour (linear) | Gain |
|---|---|---|---|---|---|
| Green | O I 557.7 nm | 96 km | 9 km | (0.35, 1.0, 0.25) | "Airglow green" |
| Sodium | Na D 589.3 nm | 90 km | 6.5 km | (1.0, 0.65, 0.15) | "Airglow sodium" |
| Red | O I 630 nm | 275 km | 75 km | (1.0, 0.12, 0.05) | "Airglow red" |

The density at a sample is \( \exp(-((h - h_{\text{peak}})/w)^2) \) times the step length, all times
"Airglow gain" and `kAirglowScale` (5e-7). The colours are the lines' own. From inside the air at night the eye view
shows the green and sodium bands in the natural night sky's neutral colour, keeping their brightness pattern
([The natural night sky](#the-natural-night-sky)); from orbit the limb shows the lines' colours.

**Day and night per sample.** Each sample is gated by its own geographic day/night, not the observer's:
`night = 1 - clamp((up . sun + 0.15) / 0.3, 0, 1)`. Looking across the terminator, the night side glows and the
day side does not. There is no Earth-shadow test beyond that.

**Patchiness and time evolution.** Each band is multiplied by `0.6 + 0.4` of a warped Perlin noise over the sky
direction, and by a coverage mask (`smoothstep(-0.2, 0.5, noise)`, a separate seed per band) mixed in by "Airglow
coverage". The noise traces a closed loop through noise space once per UTC day (radius 0.6, ~70 m/s morphing) while
the patterns turn about the pole at twice the clouds' drift phase (~47 m/s zonal), so nothing jumps at 00:00 UTC.
Per-sample brightness also follows hours \( t \) since local sunset (each curve averaging ~1 over a night):

- **Green:** \( 0.85 + 0.4\,e^{-0.4 t} \) plus a post-midnight bump.
- **Sodium:** scaled by a winter maximum (~2-3× summer at 45° latitude).
- **Red:** \( 0.66 + 2.06\,e^{-t/2} \), multiplied by up to 2.5 in the equatorial-anomaly arcs
  (\( |\text{geomagnetic lat}| \approx 15^\circ \)) until 3-7 h after sunset.

Above 40-100 km of eye altitude, the bands multiply by the Sun's glare gate (`skyGlareVisibility`, matching the Milky
Way), so the limb line disappears when the Sun is on screen (not in `SKY_LITE` / Planetarium).

**Polar boost** (red only): \( 1 + \text{"Airglow polar boost"} \times \text{ss}(45^\circ, 12^\circ, \theta) \)
times a coverage mask, where \( \theta \) is the geomagnetic colatitude: the red line brightens toward the
auroral zones.

**Where they are marched.**

- Green and sodium peak inside the main atmosphere loop's range (its ceiling is about 100 km), so they accumulate
  in that loop at no extra march cost, naturally covered by clouds in front of them.
- Red peaks at 275 km, well past that ceiling. Extending the main loop for one band would coarsen the
  near-surface scattering everything else depends on, so red has its own 16-step midpoint march through its shell,
  from 100 km to 500 km, at half resolution in `cloud_march.comp` (`airglowRedMarchCS()`). A ray's path through the
  shell comes in up to **two pieces**, and the 16 samples are spread over both, laid end to end:
    - the **near piece**, from the eye (or the shell's top, for an eye above 500 km) down to where the ray meets the
      air, or to the shell's far side if it misses the air. It lies in front of everything on the ray and is added
      to `B_total` unchanged;
    - the **far piece**, from where the ray leaves the air out to the shell's top. It lies behind that air and its
      clouds, so it is multiplied by the cloud composite's transmittance (`A_total`: cirrus, clouds and plumes).

    From under 100 km the whole band is the far piece, and the march is skipped where `A_total < 1e-3`. From above
    100 km a ray that crosses the air without meeting the ground has both: without the far piece every ray between
    the Earth's limb and the air's (10.3° to 2.3° below the horizontal from 105 km) would lose the band behind the
    air, a black gap under a hard edge. Seen from above the air the band therefore runs on down to the Earth's limb.
    Both pieces are cut at the scene depth.

**Variants.** Planetarium and Potato knock out the red march (bit 16); environment probes keep green and sodium
but have no red airglow. `SKY_LITE` (Planetarium) draws both the **green and sodium** bands in closed form once per
pixel at the full sky's mean level (no patches or coverage noise):

- A ray that grazes a shell at tangent height \( h_T \) holds \( 1.813\sqrt{2 r_0 w}\,
  \exp(-((h_T - h_\text{peak})/w)^2) \) of it, \( r_0 \) the shell's radius and \( w \) its half-width (1.813 is
  the integral of \( e^{-u^4} \)).
- A ray that crosses the shell at local zenith angle \( Z \) holds \( w\sqrt{\pi}/\cos Z \) per crossing: two
  crossings if it passes under the shell and out again, one if it starts inside the shell.
- A ray from above the shell that ends on the Earth keeps its crossing only near the limb (faded out as
  \( \cos Z \) rises from 0.18 to 0.32), so the night disc seen from orbit is not tinted green.
- The column is capped at the grazing peak, gated by night at the ray's point nearest Earth, multiplied by `0.6` (the
  patch mean) × \( (1 - 0.727 \times \text{airglow\_coverage\_gain}) \) (with green additionally × `0.73` for the
  share under the full sky march's 100-km ceiling), and scaled by the evening decay, sodium's winter maximum, and
  `skyGlareVisibility` from orbit. It obeys the same `clouds.airglow_gain`, per-band gain, and `airglow_coverage_gain`
  settings.

## The natural night sky

A moonless sky far from any city is not black: airglow, starlight and zodiacal light together give 22.0 mag/arcsec²
at the zenith. The eye view draws that light as a neutral **veil** behind the clouds, and draws the green and sodium
bands in the same colour. The bands' line emission alone cannot carry the night sky: it sits under AgX's toe at
0 EV and turns olive when the exposure lifts it, and a flat floor on sky, cloud and ground alike gives a cloud
nothing to stand against.

### The veil

The veil is added after the tonemap in the Milky Way's block of `sat_sky.frag`
([Atmosphere and sky](atmosphere-and-sky.md#milky-way)). It has no constant of its own.

**Level.** The Milky Way's anchors put 21.0 mag/arcsec² at 0.05 on screen, so the natural sky's 22.0 is
\(0.05 \times 10^{-0.4} = 0.0199\), times "Milky Way gain (ground)" and the exposure, as the band is. The band
therefore stands about twice over the sky beside it, as in a photograph, and the two move together on that slider.

**Share.** The veil is scaled by the natural sky's share of the sky's light, the chain the band's background takes,
in linear form:

\[
s = \min\!\left(\frac{k_\text{adapt}}{1 + Z + 10^{-0.4\,(m_\text{tw} - 22)} + 39.8\,M + R_\text{beam}},\ 1\right)
\]

with \(Z\) the skyglow model's zenith ratio (`skyglowInfo.x`), \(m_\text{tw}\) the twilight model's zenith
brightness, \(M\) the Moon's share (a full Moon high up is 18 mag/arcsec², 39.8 natural skies), \(R_\text{beam}\)
the reflector beams' sky ratio and \(k_\text{adapt}\) the satellite adaptation's factor
([Points, bloom and glare](points-bloom-glare.md#displayed-brightness)). A city, the Moon, a lit reflector site and a
bright satellite's dazzle take the veil away. The skyglow and the twilight count at their **zenith** levels in every
direction: the eye adapts to the sky as a whole. Direction by direction, the dome's and the twilight's rise toward
the horizon would cancel the natural sky's own and leave the sky flat. The share is 0.94 with the Sun 17° down, 0.12
at 12° and \(4 \times 10^{-4}\) at 6°: the veil belongs to night, and through civil and nautical twilight the eye's
sky is the air's rendered light alone.

**Shape.** Half of the natural zenith sky is the airglow layer, which a line of sight crosses on a longer path
toward the horizon (van Rhijn's law for a thin shell at the green line's 96 km: 1.9 times at 30° of elevation, 4.1
times at 10°), the excess dimmed by the air's extinction. The other half (starlight, zodiacal light) is flat. The
veil is brightest about 10° up, at 1.6 times the zenith, and back at the zenith's level on the horizon.

**Colour** (`eyeNatHue`). The natural sky as photo mode sums it through its daylight-balanced colour lens
(`cloud.nightSkyTint`, luminance 1), pulled toward the rod-vision grey `(0.90, 1.00, 1.24)` by "Milky Way night
vision", as the band is.

**Occlusion.** The veil is multiplied by the clouds' transmittance (linear: a uniform background, not a point's
detail), so clouds are silhouettes against it. It is not drawn on terrain, the sea or the Moon's disc, and it fades
out between 40 and 100 km of eye altitude. The sea and the terrain do not reflect it.

### The bands in the same colour

The green and sodium bands' own light, and nothing else of the pixel's, is recoloured before the tonemap to
`eyeNatHue`, its luminance and so its pattern kept. The weight is \(k = N / (N + L_\text{air})\), with \(N\) the
natural sky (22.0 mag/arcsec²) and \(L_\text{air}\) the air's own rendered sunlight in the same physical units: 1 at
night and about 0 from civil twilight on. It is not the share above, because the bands in their line colours read
olive in a city's and the Moon's sky too. Only sky rays are recoloured, and only inside the air: from orbit the limb
keeps its green and sodium lines.

AgX's look (saturation 1.4, a power of 1.5 on the encoded curve) multiplies a colour's log ratios several fold in
its toe, where the night sky sits. So for the bands' part of the pixel's light the tonemap keeps the scene's
chromaticity at AgX's luminance; a city's dome, an aurora and lit cloud keep AgX's look. The red band rides in the
cloud composite and keeps its own colour.

At a dark site (sky model 21.4 mag/arcsec²) the sky reads about 21 / 255 overhead and 27 / 255 low down at 0 EV,
and about 50 and 71 at +2.7 EV with blue at 0.80 to 0.92 of green. The cost is under 0.1 ms of the sky pass. The
veil and the recolour are compiled into the eye's own sky variants only (`SKY_NIGHT_VEIL`): not `SKY_LITE` (its
SPIR-V budget), not probes or mirrors, and not photo mode's sensor variants.

### Photo mode's colours for the eye

`photometry.eye_photo_colours` (0 to 1, default 0, settings file only) gives the eye's clear night and twilight sky
the hues of photo mode's colour frames of the same place and time. At 1, each clear-sky pixel inside the air keeps
its luminance and takes the hue of the sum photo mode's scene render draws there, in physical units: the natural
sky, the city's skyglow (`darkSkyArtRatio()` in `cloud.cityGlowTint`), the moonlit sky (`cloud.moonSkyTint`) and the
air's own rendered light. The tonemap then keeps that hue for the whole sky pixel (weighted by the cloud
transmittance, so clouds keep AgX's look), the night floor takes the same colour, the Milky Way loses its rod pull,
and the red airglow band takes the zenith's colour (`cloud.zenithSkyTint`). The linear colour ratios then agree with
photo mode's scene render within 2 %.

It applies to sky rays only: on rays that end on the Earth the air's tiny twilight chromaticity would be amplified
onto the haze's much larger display luminance and turn it magenta. The default is 0 because a daylight-balanced
silicon sensor's red sensitivity makes the natural sky 1.35 : 1 : 0.80, which is a camera's night, not a
dark-adapted eye's. How photo mode itself colours the sky is on
[Photo mode: the telescope and camera model](../simulation/photo-mode.md).

## Aurora

### The geomagnetic frame

The oval is centred on the geomagnetic pole, `kGeomagPoleECEF` = (0.0481, -0.1543, 0.9868), a dipole whose
antipode serves the southern hemisphere: each sample picks the pole on its own side. `auroraFrame()` gives a
sample's geomagnetic **colatitude** and **azimuth** around the pole. The azimuth is fixed to the ground and
drives the noise (folds, columns, coverage); the oval's shape is fixed to the Sun and uses magnetic local time.

**Magnetic local time (MLT).** The CPU projects the anti-Sun direction onto the dipole's equatorial plane each
frame and passes it as `cloud.auroraMidnight.xyz` (ECEF): that direction is magnetic midnight, 0 MLT. A sample's
MLT angle is its angle around the pole from that direction, positive toward dawn. The Earth turns under the oval
once a day, which is how a site at a fixed latitude passes under the midnight bulge in the evening.

### The oval

The oval is a **ring** around the pole, not a cap: inside its poleward edge is the dark polar cap, outside its
equatorward edge the sky is dark too. `auroraOvalGeom()` (`shaders/include/aurora_oval.glsl`) gives the two edges
at a sample's MLT, and `auroraOvalBand()` the brightness between them.

**Shape in MLT.** The ring is widest and furthest equatorward about an hour before magnetic midnight (near
23 MLT) and thinnest, closest to the pole, near noon. Each edge is interpolated between its midnight and noon
colatitude with the weight \( w = \tfrac12 + \tfrac12\cos(\varphi + 0.26) \), \( \varphi \) the MLT angle (the
0.26 rad offset puts the widest point on the dusk side of midnight).

**Edges from Kp.** The edges follow the activity index Kp (see [Space weather](#space-weather)), in magnetic
latitude (MLAT = 90 deg minus colatitude), a Feldstein-Starkov-like fit (`auroraOvalBounds()`):

| Edge | Midnight (MLAT, deg) | Noon (MLAT, deg) |
|---|---|---|
| Equatorward | 66.5 - 2.1 Kp | 76.5 - Kp |
| Poleward | 72.5 - 0.8 Kp | 79 - 0.6 Kp |

A quiet oval (Kp 0) spans 66.5-72.5 deg at midnight; at Kp 9 its equatorward edge is near 47 deg, overhead at
mid-latitudes. Kp is clamped to 0-11.5 here.

**Edge profiles.** The two edges differ:

- the **poleward edge** is sharp, a ramp over 2 deg (from 0.8 deg into the polar cap to 1.2 deg into the oval): the discrete
  arcs end there;
- the **equatorward edge** is soft, fading over 5.5 deg (2 deg inside to 3.5 deg outside): the diffuse aurora.

Both edges are rippled by a slowly drifting noise around the ring (3 cycles per turn, +-1.5 deg). The dayside is
dimmer: the band is scaled from 0.3 near noon to 1 toward midnight.

**Brightness from activity.** The whole band is multiplied by \( 0.4 + 0.2\,\text{Kp} \), clamped to
0.25-2.6: 1 at Kp 3, dim on a quiet night, more than twice as bright in a great storm.

**Discrete and diffuse light.** `auroraDiscreteShare()` splits the light between the [sheets](#sheets) and the
volume: the poleward part of the oval (the first 30% of its width) gives the sheets their full share, and over
the equatorward part (past 75% of the width) their share falls to a quarter. The diffuse equatorward aurora is
therefore mostly the soft volume.

**Coverage** (`auroraCoverage()`): a warped Perlin over azimuth and colatitude, thresholded from 0.2 (quiet)
toward a storm value, so a quiet night shows patches and a storm fills in. The storm value is -0.6 with arc
systems off (the oval fills completely) and rises to -0.1 as "Arc systems" goes to 1: with [arc systems](#arc-systems) carrying the
storm's structure, coverage alone must not fill the oval into a uniform ring. Its frequencies and drift are the
"Coverage" sliders. The storm level it reads is derived from Kp (below), plus 0.6 x a substorm's local
intensity.

**Early out.** The CPU also passes the largest colatitude the oval can light this frame (the midnight
equatorward edge plus a substorm's equatorward shift, the larger of the soft edge with the ripple and the
[storm red glow](#storm-aurora)'s reach plus 2 deg, and 1 deg of margin, `cloud.auroraOval2.y`). Samples beyond it
return at once, and so do rays whose path stays more than 10 deg beyond it (see [The march](#the-march)).

!!! warning "Invariant"
    `auroraOvalWeightCpu()` in `src/simulations/SpaceWeather.cpp` is a hand-kept CPU mirror of
    `auroraOvalGeom()` + `auroraOvalBand()` (without the ripple); the ambience's `aurora` driver reads it. Change
    the shader's shape and the mirror together, or the sound and the picture disagree about where the oval is.

### Space weather

The activity index is a Kp equivalent (0 to about 11 for a Carrington-class event), computed on the CPU each
frame by `spaceWeatherAt()` (`src/simulations/SpaceWeather.cpp`). It is a **pure function of absolute sim time**
(seconds since J2000), with every random draw a hash of a time bin, like the orbits and the Reflect lock windows.
Time reversal, time warp and a bookmark therefore see the same storm at the same instant.

Kp combines three drivers through a smooth maximum (the strongest dominates, a second adds a little):
\( \text{Kp} = a + 0.2\ln\sum_i e^{k_i - a} \), \( a = \max_i k_i \), clamped to 0-11.5.

**The solar cycle.** An 11-year envelope from the cycle 25 minimum (December 2019), \( 0.15 + 0.85\sin^2(\pi p^{0.75}) \)
with \( p \) the phase in the cycle: it peaks about 40% of the way through and declines more slowly. It scales the
background, the coronal holes' odds and the CME rate.

**The background**: \( 0.5 + 1.6\,\text{cycle} \times \text{noise} \), wandering over half a day, plus +-0.3 of
three-hourly jitter: Kp 0.5-2.5.

**Recurrent coronal-hole streams.** Two hole slots, each at a fixed phase of the 27.27-day solar rotation. In
each 6-rotation epoch a slot holds a hole with probability \( \min(0.9, (0.4 + 0.4\,\text{cycle})\sqrt{r}) \)
(\( r \) = "Storm frequency"). A live hole's high-speed stream arrives once per rotation, rises over 0.6 day to a
peak of Kp about 2.8-7.2 (scaled by the square root of the equinox factor) and decays with a 2.2-day e-folding
time: moderate storms that recur every 27 days.

**CME storms.** Each day has one chance of a CME arrival, with probability \( 0.15 \times \text{cycle} \times
\text{equinox} \times r \). The **equinox factor** \( 1 + 0.3\cos(4\pi(d - 80)/365.24) \), \( d \) the day of the
year, is the Russell-McPherron effect: the solar wind's southward field couples best near the equinoxes. A storm's
peak Kp is drawn from a survival curve through these knots (log-linear between them):

| Peak Kp at least | 4.3 | 6 | 7 | 8 | 9 | 10 | 11.3 |
|---|---|---|---|---|---|---|---|
| Share of CMEs | 1 | 0.40 | 0.17 | 0.075 | 0.004 | 0.0006 | 0.00006 |

Calibrated with the cycle and rate above against NOAA's per-cycle counts of three-hour intervals at each storm
level (G1 1700, G2 600, G3 200, G4 100, G5 4), the model gives about 936 / 501 / 174 / 103 / 9 per cycle.

A storm's profile: a **sudden commencement** (a jump to half the peak within about 40 minutes of arrival), a
**main phase** of 3-9 h, a hold of 2.5-13 h near the peak, then an exponential **recovery** with an e-folding time
of 0.5-1.3 day, longer for bigger storms. A +-0.35 flicker on a 1.5-h scale gives storm-time intermittency.

**Substorms.** Each 2.5-h bin of sim time holds a substorm with probability \( 0.35 + 0.6\,\text{ss}(1, 4,
\text{Kp}) \) (Kp of that bin; ss = smoothstep), so they come every few hours and nearly every bin in a storm.
The strongest one in progress drives the oval:

- **onset** between 22.1 and 23.5 MLT, at a random time in its bin;
- **expansion**: the light brightens within about 5 minutes; a **bulge** pushes the poleward edge
  \( (2 + 4.5\,s) \) deg toward the pole (\( s \) its strength, 0.35-1 times \( 0.5 + 0.12\,\text{Kp} \)), growing
  over about half an hour as its MLT half-width widens from 0.8 h to 3.2 h and its centre drifts 0.7 h west (the
  westward travelling surge);
- **recovery** from 30 minutes on, an e-folding time of 55-85 minutes, so a substorm is over in about two hours.

Inside the bulge (a Gaussian in MLT angle) the band brightens by \( 1 + 1.5\,b \), its equatorward edge moves
\( 0.8\,b \) deg equatorward and its coverage fills in, \( b \) the local intensity.

In manual mode the index is the fixed "Aurora Kp (manual)" value; substorms still come and go, at that activity.

**The scripted storm.** On top of the simulated history, one Carrington-class CME is scripted
(`spaceWeatherSetScriptedStorm()`): the CME of [The Sun's Fury](../simulation/kessler.md), with a peak of about
Kp 11. Its shape follows the procedural storms (a sudden commencement to 60 % within half an hour, a main phase of
about 3 h, about 10 h near the peak, a 20 h recovery) and it enters as a CME driver, so the aurora follows with no
code of its own.

**Storm level.** The fold chaos and coverage fill read a storm level derived from Kp,
\( \text{storm} = \text{clamp}((\text{Kp} - 1)/9, 0, 0.85) \) (`cloud.stormStrength`). It stops at 0.85
because at 1 the coverage gate fills the whole oval and a storm reads as a featureless ring from orbit.

The NOAA geomagnetic storm scale shown in the readout is G1 at Kp 5 up to G5 at Kp 9 (`geomagStormScale()`).

!!! note "AURORA NOW"
    The Atmosphere tab shows the current activity above the aurora sliders: **Activity** (Kp, its G scale or
    "active"/"quiet", and "(manual)" in manual mode), **Driver** (a CME storm and the hours since it arrived, a
    high-speed solar wind stream, the background with the solar cycle's level, or "fixed Kp"), **Substorm**
    (expansion or recovery, minutes since onset, and its MLT, or "none") and **Oval at midnight** (the magnetic
    latitude range of the midnight oval).

### The curtain volume

The volume lives between 95 km (`kAuroraShellInnerM`) and 300 km (`kAuroraShellOuterM`), with soft sigmoid
edges (7.5 km below, 15 km above). Per sample (`auroraCurtainSample()`):

- **Night gate** at the sample, as for airglow.
- **Column window**: each azimuth column has its own height range inside the shell, read from the noise bake,
  with 12 km soft edges, so curtains have varied bottoms and tops.
- **Folds** (`auroraCurtainNoise()`): curtain noise stretched to be fine across the azimuth (frequency 40 per
  radian, about 55 km cells, finer in a storm), coarser in colatitude (about 94 km), and long in altitude
  (about 167 km): many separate folds, each a long vertical streak. A live warped noise ("Fold shimmer rate")
  shifts the folds' phase over time.
- **Colour** by altitude: green at the base, toward red-magenta (0.65, 0.15, 0.45) at the top; it blends into the
  airglow colours at both shell edges, so the aurora meets the airglow layers without a seam.

### The noise bake

Sampling warped noise per step is what made the aurora costly, so the fold and column noise is baked once at
init by `shaders/aurora_noise.comp`: a 1024 x 16 x 256 RGBA8 volume (U = geomagnetic azimuth, wrapping;
V = altitude over 40-410 km; W = colatitude over 0-75 deg), periodic gradient noise wrapping in U.

| Channel | Holds |
|---|---|
| R | the curtain folds (256 cells per turn of azimuth) |
| G, B | the column window's two height bounds (64 cells per turn) |
| A | unused |

Sampler: linear, repeat in U, clamp in V and W. It is binding 16 of the sky set and binding 8 of the cloud march
set. The only live noise call left per sample is the shimmer phase.

### The march

`auroraMarchCS()` marches the padded shell from 40 km to 410 km. In a storm (Kp past 5, with any storm feature
switched on) the top rises with the storm level up to 700 km, so tall curtains, the red glow and giant rays fit;
a quiet night marches exactly the quiet shell. Every sheet's emission fades out over the top 35% of the march's
reach above 100 km (`gAurTopM`), so a tall curtain seen from orbit never ends on a hard ceiling where the lines of
sight leave the shell.

- **Legs.** The ray's path through the shell depends on where the eye is. From inside or above it, a ray that
  dips below the inner sphere has a **near leg** and a **far leg** (beyond the dip); both are marched
  (`auroraMarchSegment()`). Dropping the far leg halves the path near the horizon and the aurora looks cut off at
  a fixed altitude.
- **Terrain and clouds.** Both legs end at the scene depth; rays whose entry into the real shell is behind terrain,
  rays sunlit at every sample point, and rays behind opaque cloud seen from below skip the march.
- **Bounding test.** Five points along the path; if all lie more than 10 deg beyond the largest colatitude the
  oval can light this frame, the ray is skipped. Most of the sky away from the poles costs nothing.
- **Steps.** Adaptive: \( N = \text{clamp}(\lfloor L / 15\,\text{km} \rfloor, 4, 64) \) per leg, evenly spaced.
- **Jitter.** The start is jittered per pixel by interleaved gradient noise and per frame by the TAA's Halton
  phase (`gAurJitter`), so the step pattern averages out in the sky's temporal AA instead of banding.

### Sheets

Over the diffuse volume, thin emissive curtains: the crisp, folded sheets of a real display.

- **Index field** (`auroraSheetIndex()`): \( S = (\theta - \theta_c) / \text{spacing} + W \), where
  \( \theta_c \) is the middle of the oval at the sample's MLT (halfway between its two edges, so the sheets run
  along the oval's shape) and \( W \) is a sum of travelling waves in azimuth (3, 11, 29 and 71 cycles per turn).
  The sheets are the level sets \( S = n \) for integer \( n \), spaced "Sheet spacing (deg)" apart. Where \( W \)'s gradient across
  the oval passes 1, a sheet folds back on itself into curls; "Sheet folds" scales the 11 and 29 cycle waves.
- **Exact integration per step.** With \( S \) taken as linear in \( t \) over a march step, each sheet's Gaussian
  profile (width \( \sigma \) in index units) integrates in closed form:

  \[ L = \Delta t\,\sigma\sqrt{\pi/2}\;\frac{|\operatorname{erf}(b) - \operatorname{erf}(a)|}{|\Delta S|}, \qquad
     a, b = \frac{S_{0,1} - n}{\sigma\sqrt 2} \]

  (Winitzki's erf, error below 1.3e-4). Edge-on curtains are therefore crisp ribbons at any resolution with no
  sampling noise. Candidate sheets are those within 1.2 sigma of the step's range of \( S \), at most four per
  step, faded at the edge of that window; on an actual crossing, two regula-falsi steps refine the exact index.
  The index is carried across every sample, including those where the oval mask is zero, so sheets are not cut
  into whole-step chunks.
- **Pieces on long steps.** A step longer than 20 km (`kAurSheetStepM`; the limb-grazing rays seen from orbit take
  steps of about 80 km) is split into four linear pieces. The index is read at the three interior points by
  `auroraSheetIndexLerp()`, which interpolates the sample frame (colatitude, azimuth, oval centre) between the
  step's two samples and evaluates only the four sines of \( W \): over one step the frame is smooth and nearly
  linear along the ray, while the 11, 29 and 71 cycle folds are not. Each sheet's first crossing is found among
  the four pieces, its regula-falsi refinement reads the same interpolated index, and the erf path length above is
  summed over all four pieces. A shorter step uses a single linear piece. With one linear piece over an 80 km
  step, the folds turn by 1-2.6 rad, so the crossings and widths would depend on where the step falls; the step
  lattice would show as bands, which the per-pixel jitter turns into a fine diagonal hatch that the sky TAA does
  not average out. The sheet's light is still evaluated once per sheet per step.
- **Crisp or fuzzy** per sheet and per region: \( \sigma \) from 0.28 (fuzzy) to 0.03 (crisp) index units,
  with "Crisp sheets (share)" setting the mix.
- **Light along a sheet** (`auroraSheetLight()`):
    - a sharp **lower border** near 100 km (+-8 km per sheet, rippled), below which the light dies within
      about 2.5 km, coloured pink (N2), turning green within about 3 km above it;
    - above the border, an exponential fall-off with a 35-70 km scale height, turning red 80-150 km above the
      border;
    - **rays**: field-aligned striations, a sharpened sinusoid in azimuth (170-260 cycles per turn) wavering
      slowly with time. From under the oval they converge toward the magnetic zenith;
    - a per-sheet brightness from 0.25 to 1.75.
- Each sheet's light is weighted by the oval mask, the night gate and the discrete share at its point (full in
  the poleward part of the oval, a quarter in the diffuse equatorward part).
- The sheets' total is weighted by "Curtain sheets" and added to the volume's.

### Arc systems

A real display is not every sheet alike: a few bright arc systems carry most of the light. `auroraArcWeight()`
groups the sheets five at a time (`kAurArcGroup`). About 70% of groups are arc systems, each bright over one or two
long stretches of the oval (a sinusoid in azimuth with 1-2 cycles per turn, thousands of km), with a per-group
strength; inside a stretch a sheet is about six times the mean. Adjacent groups blend smoothly across their
boundary. The diffuse volume follows the arc systems at 0.6 of their contrast, since the diffuse aurora is the glow
around them. "Arc systems" mixes from all sheets alike (0) to the full grouping (1); a saved value outside 0-1 is
clamped on load. With arc systems on, a storm's coverage stops short of filling the oval ([Coverage](#the-oval)).

### Storm aurora

Above Kp 5 the display changes character, ramped by \( \text{ss}(5, 8.5, \text{Kp}) \) (`auroraStormHi()`) and
scaled by "Storm features":

- **Tall sheets.** A share of the sheets, growing with the storm, have a 190 km scale height above their lower
  border (35-70 km otherwise), redden from about 35 km above it (80 km otherwise) and are more strongly rayed: the
  red pillars of a great storm.
- **Magenta borders.** Bright sheets get a deep magenta lower border about 9 km lower than usual (harder
  electrons reach about 90 km: N2 first positive and N2+ first negative, red over violet), and magenta between their
  green and their red top.
- **Sunlit tops.** Above 150-300 km, a sheet out of the Earth's shadow adds N2+ resonant scattering of sunlight,
  blue-violet. The shadow test is per crossing point, softened over 60-140 km of altitude.
- **Storm red glow** (`auroraStormRed()`, "Storm red glow"). The 630 nm glow of soft electrons at 290-380 km
  (higher toward its equatorward end), reaching up to 7 deg past the green aurora's equatorward edge, brightest
  toward midnight and patchy along the oval (from the baked column noise). It is dim per unit length and shows
  because a ray toward the horizon crosses hundreds of km of it: at Kp 9 a red glow across the northern sky from
  about 41 deg magnetic latitude, a faint red skirt from orbit. It is accumulated apart from the arc-system
  weighting.
- **Giant blue rays** ("Blue rays (chance)", ramped in over Kp 4-7). In about 220 km cells along each sheet, a cell
  with that chance becomes a stretch of the curtain about 100 km long whose own rays stand to 350-650 km, soft at
  both ends and fading at the top: blue where sunlit, the sheet's dim red in the Earth's shadow. They are rare, like
  red sprites.

### Visibility

- **Brightness**: the march's sum x `kAuroraScale` (1e-6) x "Aurora gain".
- **Light pollution**: the aurora is treated as an extended source of a magnitude per square arcsecond and dimmed
  against the physical sky background (`darkSkySurfMag()`, `darkSkyVis()`, `darkSkySkyMag()` in
  `shaders/include/darksky.glsl`). The background combines twilight (`darkSkyTwilightMag()`) and artificial skyglow
  (`darkSkyPollutionMagPhys()`):

  \[ m_\text{sky,art} = 22.0 - 2.5\log_{10}(1 + \text{ratio}), \qquad \text{ratio} = Z \cdot \text{iso}(el) + D(az) \cdot \text{dome}(el) \]

  where `skyglowInfo.x` is the zenith ratio \( Z \) and `lightDomeEased[16]` holds each compass sector's directional
  excess \( D \) (recomputed on the CPU when the eye moves 200 m by summing 394k baked sources from
  `assets/textures/skyglow_sources.bin` within 300 km using Walker's law and height attenuation, scaled by
  `photometry.skyglow_gain` = 1; calibrated to 0.28 mag rms across 16 reference sites from Paranal 22.0 to Manhattan
  17.1). `iso` runs from 1 at the zenith to 1.8 at the horizon, and `dome` runs from 0 at the zenith to 1 at the
  horizon. The Milky Way, zodiacal light, comet tails, stars and aurora all share this physical sky model, with
  `darkSkyArtContrast()` additionally dividing out \( 1 + \text{ratio} \) where skyglow is not rendered in the
  background. Under a pristine sky the gate returns 1.
- **Moonlight**: dimmed by up to 85% under a high, full Moon.
- **From orbit**: those two gates are for a sky seen through the air; they fade out between 40 and 100 km of eye
  altitude, so from space the aurora shows against the night side.
- **Extinction**: the line-of-sight extinction (`atmExtinctionMag()`, [Atmosphere and sky](atmosphere-and-sky.md)).
  From below 95 km it is taken to infinity; from above, only to the aurora's inner sphere, since looking down the
  path to infinity runs into the ground.
- **Clouds**: from below 95 km, the aurora is hidden by the cloud transmittance in front of it (cubed).

### Light on clouds, sea and ground

Once a frame, `auroraSkyLightCpu()` (`src/simulations/SpaceWeather.cpp`) integrates the oval's column brightness over
the sky (treating 557.7 nm green as a layer at 120 km and 630 nm red — the curtains' red tops plus the storm-time
equatorward red glow — as a layer at 280 km) using the curved-Earth \( h/r^3 \) irradiance kernel over 8 rings × 16
azimuths per layer (zero GPU cost). The column brightness of each line comes from `auroraColumnsCpu()`, which mirrors
the oval's band and its discrete share:

- **Green** stays bright across the poleward part and core of the oval in any storm and is cut only toward the
  equatorward edge: \( \text{green} = \text{band}\,(1 - 0.85\,e) \) with
  \( e = \text{stormHi} \cdot \text{ss}(0.25, 0.70, f) \), where \( f \) runs from 0 at the oval's poleward edge to 1
  at its equatorward edge and stormHi is the storm ramp \( \text{ss}(5, 8.5, \text{Kp}) \). A green corona overhead
  in a great storm therefore lights the ground green.
- **Red** is \( \text{band}\,(0.10 + 0.14\,\text{stormHi} + 0.35\,e) \): the curtains' red tops everywhere, red-dominant
  in the storm's widened equatorward zone, plus the equatorward storm red glow ([Storm aurora](#storm-aurora)) at
  its mean patchiness, scaled by "Storm red glow".

The two lines are weighted per unit of integrated column brightness by `kAuroraLightGreen` = 0.032 and
`kAuroraLightRed` = 0.012 (luminance as a share of the full Moon overhead), and coloured by the lines' own colours at
unit luminance. Green carries the larger weight because 557.7 nm sits at the peak of photopic sensitivity, about four
times 630 nm. The result scales with "Aurora gain" and with the activity brightness squared (Kp 3 gives 1, Kp 9
about 5), so overhead it is about 0.03 of a full Moon under a quiet Kp 3 oval, about 0.12-0.18 under a Kp 5 green
substorm, about 0.5-0.8 under a G5 green corona and about 0.3-0.4 in the equatorward red zone of a storm; it is near
zero with the oval on the horizon. It fades out between 20 and 100 km of eye altitude, since one value for the view
cannot light only the ground under the oval.

This RGB irradiance (`CloudParams.auroraLight`, scaled by `clouds.aurora_light`, default 1) is the `AURORA_LIGHT` of
`shaders/sat_sky.frag`. It adds to the night sky light on the clouds' ambient, the far cloud layer, lightning,
the clouds reflected in the sea and the ground, and in the sky pass it also lights:

- **The lower air**: isotropic Rayleigh and Mie in-scatter of an extended overhead source,
  \( 0.25\,E\,(1 - e^{-\tau}) \) along the view ray's optical depth \( \tau \), added after
  [photo mode's colours for the eye](#photo-modes-colours-for-the-eye) so the aurora-lit air keeps the lines' colour, and split into the full ray and the haze in
  front of the clouds. The sea's reflection carries the same term along the reflected ray.
- **The sea**: the water's subsurface light, the shore's surf and wet sand, and the whitecap foam
  ([The sea](sea.md#foam-whitecaps-surf-and-wet-sand)).

In a sensor build these terms use the same gain as the moonlit sky (the Live View's moon flux or the physical
render's moon gain). Each sits behind a branch on `AURORA_LIGHT` being zero, uniform over the frame, so a night
without aurora light and the day cost and draw exactly as without these terms; all of it is compiled out of
SKY_LITE.

### Other views

- **Environment probes and mirrors** (`envAurora()`): a 16-step midpoint march of the volume through the shell,
  with extinction, no sheets and no visibility gates.
- **In the sea**: a 6-step march of the volume along the reflected ray, with extinction, hidden behind reflected
  clouds and faded with the wave range ([The sea](sea.md#reflected-clouds)).

## Cost

The volume, the sheets and the red airglow run at half resolution. The noise bake and the bounding test keep the
aurora's cost small where there is none in view; the sheets add about 0.5 ms of cloud march in a storm view
(RTX 3070 Ti, harness); the storm features cost nothing measurable (a Kp 9 view over Coldfoot measures the same
with them off). The sheets' four pieces on long steps cost nothing: at a storm limb view from 570 km the cloud
march measures about 0.6 ms less than with one linear piece (10.23 against 10.84 ms, 1920x1009), because the
crossings' refinement reads the cheap interpolated index instead of a full sample frame. The red airglow march (16 fixed steps) would cost about 1 ms at full resolution, which is why it runs at half.

## Settings

Sky tab ("Airglow & zodiacal light" and "Aurora" folds); all keys below live under `clouds` in `settings.json` except
the three `photometry.` keys.

| UI label | Key | Default |
|---|---|---|
| Airglow gain | `airglow_gain` | 0.77 |
| Airglow green | `airglow_green_gain` | 0.053 |
| Airglow red | `airglow_red_gain` | 0.005 |
| Airglow sodium | `airglow_sodium_gain` | 0.095 |
| Airglow coverage | `airglow_coverage_gain` | 0.47 |
| Airglow polar boost (red) | `airglow_polar_gain` | 2.4 |
| Skyglow (Light Pollution), x calibrated (Photometry) | `photometry.skyglow_gain` | 1 |
| Milky Way gain (ground) (Photometry): also the natural sky veil's level | `photometry.milky_way_gain_ground` | 0.47 |
| (no UI) photo mode's colours for the eye's night sky | `photometry.eye_photo_colours` | 0 (range 0-1) |
| Space weather (0 manual / 1 auto) | `aurora_activity_auto` | 1 |
| Aurora Kp (manual) | `aurora_kp_manual` | 3 (range 0-11) |
| Storm frequency (x) | `aurora_storm_rate` | 1 (range 0-5) |
| Aurora gain | `aurora_gain` | 0.1 |
| — | `aurora_light` | 1 (range 0-10) |
| Coverage freq | `aurora_coverage_freq` | 0.58 |
| Coverage az freq | `aurora_coverage_az_freq` | 3.1 |
| Coverage drift | `aurora_coverage_drift_rate` | 0.0012 |
| Fold shimmer rate | `aurora_shimmer_rate` | 0 |
| Curtain sheets | `aurora_sheets` | 1.4 |
| Sheet spacing (deg) | `aurora_sheet_spacing_deg` | 0.34 |
| Crisp sheets (share) | `aurora_sheet_crisp` | 0.77 |
| Sheet folds | `aurora_sheet_fold` | 1.1 |
| Arc systems | `aurora_arc_systems` | 1 (range 0-1; 0 = all sheets alike) |
| Storm features (red / magenta) | `aurora_storm_features` | 1.2 |
| Storm red glow | `aurora_storm_red` | 1.1 |
| Blue rays (chance) | `aurora_blue_rays` | 0.004 |

"Space weather" switches between the simulated history (1) and a fixed index (0, "Aurora Kp (manual)").
"Storm frequency" multiplies the CME arrival rate and the coronal holes' odds; 0 leaves only the background.

Knockout bits: 32 the aurora march, 16 the red airglow march. The Low preset turns the aurora off; Planetarium and
Potato turn off both.

!!! tip "Testing"
    Test from a dark site under the oval in winter (for example Coldfoot, 67.25 N 150.18 W, in December). A
    city's skyglow gates the aurora out, so a site such as Fairbanks shows little. The harness command
    `aurora [next <kp>|substorm|kp <v>|auto]` reports the activity, jumps sim time to the peak of the next storm or
    just after the next substorm onset, or fixes Kp; `state` carries an `aurora` block (Kp, G scale, drivers, the
    oval's magnetic latitudes, the observer's MLAT and MLT) and a `sky_quality` / `light_dome` block (zenith and
    low-elevation mag/arcsec², NELM, ratio, 16-sector directional excess). See `docs/HARNESS.md`.

## Where in the code

| File | What |
|---|---|
| `shaders/cloud_march.comp` | `auroraMarchCS()`, `auroraMarchSegment()`, `auroraCurtainSample()`, `auroraSheetIndex()`, `auroraSheetIndexLerp()`, `auroraSheetLight()`, `auroraArcWeight()`, `auroraStormRed()`, `airglowRedMarchCS()` |
| `shaders/include/darksky.glsl` | `darkSkyArtRatio()`, `darkSkyPollutionMagPhys()`, `darkSkyArtContrast()`, `darkSkySkyMag()`, `darkSkySurfMag()`, `darkSkyVis()` |
| `tools/make_skyglow_sources.py` | bakes `assets/textures/skyglow_sources.bin` (394k sources) |
| `shaders/include/aurora_oval.glsl` | the oval's geometry: `auroraOvalGeom()`, `auroraOvalBand()`, `auroraDiscreteShare()` |
| `src/simulations/SpaceWeather.h/.cpp` | `spaceWeatherAt()`, `spaceWeatherKp()`, `auroraOvalBounds()`, `auroraGpuParams()`, `auroraOvalWeightCpu()`, `auroraColumnsCpu()`, `auroraSkyLightCpu()`, `geomagStormScale()` |
| `shaders/aurora_noise.comp` | the noise bake |
| `shaders/sat_sky.frag`, `shaders/include/sky_atmos.glsl` | green and sodium airglow, `auroraSampleAt()`, `envAurora()`, the sea reflection, the aurora's light from above (`AURORA_LIGHT`) on the air, sea and ground; the natural night sky (the `SKY_NIGHT_VEIL` and `SKY_EYE_PHOTO_COLOURS` blocks) |
| `src/photo/SkySpectrum.cpp` | `photo::skyTermRgb()`: the natural and moonlit skies' colours behind `cloud.nightSkyTint` / `moonSkyTint` / `zenithSkyTint` |
| `shaders/include/cloud_params.glsl` | the aurora and airglow UBO fields |
| `src/simulations/SatelliteSim.cpp` | `createAuroraNoisePipeline()`, `updateLightPollutionDome()`, per-frame space weather and aurora UBO/light fields |
| `src/simulations/SatelliteSimUI.cpp` | the Sky tab's airglow and aurora sliders and the AURORA NOW readout |
| `src/simulations/SatelliteSimHarness.cpp` | the harness `aurora` command |
