# Sun, Moon and planets

The ephemerides of the Sun, the Moon (including lunar base glints), the five naked-eye planets plus
Uranus, eclipses and celestial event finding, and the star catalogue (including the scripted Betelgeuse supernova).
How the Moon's disk, the corona and the eclipse sky are drawn is on
[Moon and eclipses](../rendering/moon-and-eclipses.md); [Comets](comets.md) covers comets and their tails.
All of this runs on the CPU in double precision once per frame (`updatePositions()`), from the sim time \( t \)
in seconds since J2000 (see [Time and reference frames](time-and-frames.md)).

Throughout, \( d = t / 86400 \) is days since J2000 and \( T = d / 36525 \) Julian centuries.

## The Sun

`sunDirEciAt()` uses the low-precision formula of the *Astronomical Almanac* (accuracy about 0.01 deg
over a few centuries around 2000):

\[
\begin{aligned}
L &= 280.46^\circ + 0.9856474^\circ\,d && \text{mean longitude} \\
g &= 357.528^\circ + 0.9856003^\circ\,d && \text{mean anomaly} \\
\lambda &= L + 1.915^\circ \sin g + 0.020^\circ \sin 2g && \text{ecliptic longitude} \\
\varepsilon &= 23.439^\circ - 0.0000004^\circ\,d && \text{obliquity}
\end{aligned}
\]

\[
\hat{\mathbf{s}} = (\cos\lambda,\ \sin\lambda\cos\varepsilon,\ \sin\lambda\sin\varepsilon).
\]

The distance, from the same series (`sunDistAuAt()`), is

\[
r_\odot = 1.00014 - 0.01671\cos g - 0.00014\cos 2g\ \ \text{AU},
\]

and the Sun's **true angular radius** \( \arcsin(R_\odot / r_\odot) \) with \( R_\odot = 6.96 \times
10^8 \) m runs from 0.2624 deg in July to 0.2711 deg in January. It is what decides whether a solar
eclipse is total or annular. The drawn disc multiplies this true radius by **Sun size (x real)**
(`clouds.sun_size`, range 0.25 to 4, default 1) across all sky variants (full sky, Planetarium/probe
`SKY_LITE`/`SKY_ENV`, and Potato `sat_sky_minimal.frag`), passed in the frame UBO (`surgeInfo.w`) and
integrated into the refraction table's visible-disc share. Within about 2 deg of the Moon, the drawn
radius eases back to true size regardless of the slider so eclipses remain accurate.

The direction is geocentric: the Sun's parallax from the Earth's surface (at most 8.8 arcsec) is ignored,
except in the eclipse limits below. Near the horizon the drawn Sun is refracted, flattened and possibly mirrored by
the air's profile at the eye; see [The Sun as an object](../rendering/refraction.md).

### Eclipse glasses and the solar corona

**Eclipse glasses** (`hud.right_panel.eclipse_glasses`, default off; in the View popup and Settings >
Photometry > Exposure) draw the Sun's disc at its true radius as through a solar filter: limb darkening,
sunspots, and the Moon's silhouette in black during a partial eclipse, without glare, aureole, lens flare
or bloom. Only the Sun itself is filtered while the rest of the frame keeps its normal exposure. Each
pixel retains its bent-path atmospheric transmittance—with disc-centre loss divided out so a setting Sun
remains flattened, orange-red, and bright enough to show spots—and at totality the Moon stays black while
the corona draws normally. Eclipse glasses and the coronagraph ("Occult the Sun" under inertial lock) are
mutually exclusive and apply to full sky variants only (`SKY_LITE` draws its standard disc).

During totality, and whenever the coronagraph occulter is active, a dynamic **solar corona** is built each
frame (`SatelliteSimCorona.cpp`) as a pure function of sim time from the 11-year solar cycle, a warped
heliospheric current sheet, polar coronal holes, helmet streamers tied to heliographic longitudes and large
sunspot groups, and CMEs (Earth-directed halos preceding space-weather storms and cycle-driven limb CMEs).
In the coronagraph view the corona is lifted radially by \( r^{1.2} \) (`photometry.corona_display_lift`).
Planetarium (`SKY_LITE`) uses a simpler symmetric corona. See
[Moon and eclipses](../rendering/moon-and-eclipses.md) for the rendering details.

### Sunspots

The Sun carries bipolar active-region groups, a pure function of sim time so that time warp, reverse play and
bookmarks see the same disc (`fillSunspots()`):

- 48 slots, each a sequence of groups with its own cycle of 24-64 days. A group exists with a chance that follows
  the 11-year solar cycle's activity (the same cycle that drives the space weather and the aurora); it lives 4 to 60
  days (bigger groups longer), grows over its first ~12 % and decays over its second half.
- Sizes are heavy-tailed: most groups are a few pores, a few are large, complex regions.
- Each sits 6-32° from the solar equator in either hemisphere, tilted by **Joy's law** (the leader nearer the
  equator, by about half the latitude), and is carried across the disc east to west by the Sun's **differential
  rotation**, a synodic rate of \( 14.713 - 2.396\sin^2\varphi - 1.787\sin^4\varphi - 0.9856 \) °/day.
- The Sun's Fury's flare region is an abnormally large complex of five umbrae in one merged penumbra with
  large followers (\( 0.54 \times 0.25 \) solar radii) at 14° N, sized by `refraction.fury_spot_msh` (default
  12000 millionths of the solar hemisphere, about twice the April 1947 record of ~6100 MSH and five times
  Carrington's 1859 group of ~2300 MSH). It crosses the central meridian at the scenario's X-class flare
  (28 May 2041 at 09:30 UTC, 17.5 h before the storm arrives; see [Kessler syndrome](kessler.md)) and is on <!-- history-ok -->
  the disc for the two weeks round it, from 21 May to 4 June. It is also there one rotation earlier (26.5 days <!-- history-ok -->
  at its latitude), from 25 April to 8 May: at the total solar eclipse of 30 April 2041 it is full grown and <!-- history-ok -->
  19° short of the central meridian, turning toward the Earth. It then goes behind the Sun and comes back
  round the east limb a week before the flare.

The 16 largest groups on the visible side are sent to the sky pass, which draws them; see
[The Sun as an object](../rendering/refraction.md#sunspots). The Sun's rotation axis is taken as the ecliptic pole.

## The Moon

### Position: Meeus chapter 47

`moonGeoEciAt()` evaluates the main periodic terms of Meeus, *Astronomical Algorithms*, chapter 47 (the
ELP-2000/82 truncation): 14 terms in longitude, 7 in latitude and 10 in distance, with the Earth's
orbital eccentricity factor \( E = 1 - 0.002516\,T \) on the terms involving the Sun's anomaly. The
fundamental arguments are

\[
\begin{aligned}
L' &= 218.3164477^\circ + 481267.88123421^\circ\,T && \text{mean longitude} \\
D &= 297.8501921^\circ + 445267.1114034^\circ\,T && \text{mean elongation} \\
M &= 357.5291092^\circ + 35999.0502909^\circ\,T && \text{Sun's mean anomaly} \\
M' &= 134.9633964^\circ + 477198.8675055^\circ\,T && \text{Moon's mean anomaly} \\
F &= 93.2720950^\circ + 483202.0175233^\circ\,T && \text{argument of latitude}
\end{aligned}
\]

and the leading terms are, for example, \( \lambda = L' + 6.288774^\circ \sin M' + 1.274027^\circ
\sin(2D - M') + 0.658314^\circ \sin 2D + \dots \) and \( r = 385000.56 - 20905.355\cos M' - \dots \) km.
Ecliptic longitude and latitude are rotated to the equator by the obliquity of date. The truncated
series is good to about 0.05 deg in position, which is a few minutes in the timing of an eclipse. Terms
that would push it to Meeus's full accuracy (about 10 arcsec) are left out.

### Topocentric direction and size

The Moon is close enough that the observer's position matters. Its direction in the sky is
**topocentric**, from the observer's eye (up to about 1 deg of parallax from the ground, far more from
deep space):

\[
\hat{\mathbf{m}}_\text{topo} = \widehat{\mathbf{r}_\text{moon} - \mathbf{r}_\text{obs}},
\]

and its true angular radius is \( \arcsin(1737.4\ \text{km} / |\mathbf{r}_\text{moon} -
\mathbf{r}_\text{obs}|) \). The disk scales by **Moon size (x real)** (`clouds.moon_size`, default 1,
range 0.25 to 4), except within a few degrees of the Sun: between 4 and 1.5 deg of separation the scale
eases back to 1, so a solar eclipse's contacts, totality and annularity happen at their real times.

### Orientation

The Moon's body frame follows the IAU WGCCRE 2009 rotation model (Archinal et al. 2011, Table 2), evaluated in
double each frame:

\[
\begin{aligned}
\alpha_0 &= 269.9949^\circ + 0.0031^\circ\,T - 3.8787^\circ \sin E_1 - 0.1204^\circ \sin E_2 + \dots \\
\delta_0 &= 66.5392^\circ + 0.0130^\circ\,T + 1.5419^\circ \cos E_1 + 0.0239^\circ \cos E_2 - \dots \\
W &= 38.3213^\circ + 13.17635815^\circ\,d - 1.4\times10^{-12}\,d^2 + 3.5610^\circ \sin E_1 + 0.1208^\circ \sin E_2 - \dots
\end{aligned}
\]

with the periodic arguments \(E_1 = 125.045^\circ - 0.0529921^\circ\,d\) through \(E_{13}\). \(\alpha_0, \delta_0\) give
the north pole and \(W\) the prime meridian's angle. The model is in the ICRF, taken as the sim's inertial frame,
which is of date: the roughly 0.6° of precession between the two at the story's dates is left out. Everything the face shows
comes from it: the **optical libration** (up to about ±7.9° in longitude and ±6.7° in latitude as seen from the
Earth's centre), the pole's position angle (the lunar pole lies
near the ecliptic pole, so the face is tilted as it really is), the observer's own parallax, and the real far side
seen from deep space. The drawn surface (albedo and relief maps) is on
[Moon and eclipses](../rendering/moon-and-eclipses.md#the-moons-disc).

### Brightness and the night key light

The Moon's light relative to full Moon follows Allen's phase law,

\[
\frac{F(a)}{F(0)} = 10^{-0.4\,(0.026\,a + 4 \times 10^{-9} a^4)}, \qquad a = \text{phase angle in degrees} \approx 180^\circ - \text{elongation},
\]

which is about 0.09 at quarter and 0.04 for a 32% crescent, far less than the lit fraction because of the
lunar surface's opposition surge. The drawn disc follows the same law at the viewer's own phase angle
(which differs from the geocentric one from deep space), shaded with the Lommel-Seeliger law of the regolith;
the lit **fraction** \( (1 - \hat{\mathbf{s}}\cdot\hat{\mathbf{m}})/2 \) remains only in its earthshine
term and in the Planetarium tier's simpler shading.

For scene lighting, the Moon and the scripted Betelgeuse supernova combine into a single directional
**night key light** (`nightKeyLightENU()`): its direction is the light-weighted mean of the two sources
(a Moon below the horizon does not pull the direction downward), its strength is their summed irradiance
relative to the full Moon (0.31 lux; the supernova peaks at V = -11.2, giving 0.077 lux, or about a quarter
of full Moon), and its colour (`nightKeyTint()`) blends the Moon's lunar-eclipse tint toward white by the
supernova's share. Every moonlit surface—ground, sea glint path and foam, clouds' key light with phase
and halos, moonlit sky colour, and Milky Way / zodiacal-light dimming—takes this night key light. The Moon's
own disc, corona and halo remain on the Moon itself; Planetarium (`SKY_LITE`) and reflection probes use
the Moon alone.

!!! note
    The satellites' moonlit-sky suppression in `sat_flare.comp` computes its own moon term from the lit
    fraction rather than the phase-law value (see
    [Seeing a satellite from the ground](visibility.md#sky-brightness)).

### Lunar base glints

Two south-pole lunar bases defined in `data/lunar_bases.json`—China's ILRS on Shackleton's south-east
ridge (88.8° S, 123.4° E; 1 km² in 500 rows, built January 2032 to June 2035) and NASA's Artemis Base Camp
on the Shackleton–de Gerlache connecting ridge (89.684° S, 196.739° E; 0.1 km² in 100 rows, built June 2032
to December 2033)—carry vertical sun-tracking solar arrays (`LunarBases.cpp`). Because the Sun stays within
~1.5° of the polar horizon, vertical panels tracking the Sun's azimuth reflect sunlight back toward the
Sun's azimuth at elevation \( 2\,\text{lean} - e_\odot \). A glint reaches Earth only when Earth stands near
the Sun's azimuth in the base's sky (within a few degrees of full Moon) and near that elevation (the Moon
near an orbital node during eclipse seasons).

Each row carries a hashed Gaussian tilt error (0.8° / 0.6°), azimuth error (0.3° / 0.25°), and 0.05° panel
flatness over Schlick cover glass (`F0 = 0.04`). The observed flux sums each row's mirrored solar-disc lobe
\( R(i) A_\text{row} \cos(i) \, p(\Delta) / D^2 \) in units of solar irradiance, reproducing
\( m = -26.74 - 2.5 \log_{10}(R A \cos i / (\Omega_\odot D^2)) \) for a single aligned panel, cut by the
base's 1.5° local rim horizon and by Earth eclipses. Over November 2036 to November 2038, ILRS glints
brighter than mag 3 (above the air) 12 times (peaking at mag -1.2 to -2.4) and Artemis 7 times (mag 0 to
+1.9), each window lasting 2–11 hours within 0.4°–5° of full Moon. Each glint renders as a point source on
the drawn Moon (`kFireBuf` bloom and glare, refracted and extinguished like a star) and appears as a
`MOON BASE GLINT` entry in [Sky events](../using/sky-events.md). See [Lunar bases](../modding/lunar-bases.md)
for the JSON schema and `LunarGlintTool`.

## Eclipses

### Solar eclipses

For the observer, the fraction of the Sun's disk hidden by the Moon is the overlap area of two disks of
angular radii \( \theta_\odot \) and \( \theta_m \) at separation \( s \) (both topocentric):

\[
f = \frac{\theta_\odot^2 \cos^{-1} c_1 + \theta_m^2 \cos^{-1} c_2 - \tfrac{1}{2}\sqrt{(-s + \theta_\odot + \theta_m)(s + \theta_\odot - \theta_m)(s - \theta_\odot + \theta_m)(s + \theta_\odot + \theta_m)}}{\pi\theta_\odot^2},
\]

with \( c_1 = (s^2 + \theta_\odot^2 - \theta_m^2)/(2s\theta_\odot) \) and
\( c_2 = (s^2 + \theta_m^2 - \theta_\odot^2)/(2s\theta_m) \) (`discOverlapFrac()`). The visible
\( 1 - f \) scales the Sun's glare, its bloom, and the observer's adaptation.

For every other point (ground, air, cloud) the shaders use a cheaper per-point form
(`eclipseSunVis()`, `shaders/include/eclipse.glsl`): the covered share is the equal-disk lens area at
the point's position between the umbra's edge (separation \( |\theta_m - \theta_\odot| \)) and first
contact (\( \theta_m + \theta_\odot \)), with a floor of \( 1 - \theta_m^2/\theta_\odot^2 \) for an
annular eclipse. It is exact for equal disks and within about 2% of the Sun's disk for the real radii.
A blurred version (averaged over about 180 km) gives the sky light in the shadow. All sunlit terms take
this factor, so the Moon's shadow falls consistently on everything; see
[Moon and eclipses](../rendering/moon-and-eclipses.md).

### Lunar eclipses

The Moon's surface is shadowed point by point by the Earth's disk seen from that point, against the Sun's
disk (including the Sun's 0.15 deg parallax between the Earth and the Moon), through the penumbra into
the umbra. The Earth's disk is enlarged by 1/85 to account for its atmosphere (the Danjon enlargement),
and the umbra carries the red light refracted through the Earth's atmosphere.

### Finding eclipses

`findEclipse()` searches forward from a time, for up to three years:

1. Step hourly through the angle between the Moon's geocentric direction and the Sun (solar) or the
   anti-Sun (lunar), and find local minima below 3 deg.
2. Refine each minimum by golden-section search (40 iterations).
3. Accept it if the minimum separation is below the eclipse limit:

\[
\text{solar: } s < \pi_m + \theta_\odot + \theta_m - \pi_\odot, \qquad
\text{lunar (umbral): } s < 1.0118\,(\pi_m + \pi_\odot - \theta_\odot) + \theta_m,
\]

with \( \pi = \arcsin(6378.137\ \text{km} / \text{distance}) \) the horizontal parallaxes and
\( \theta \) the angular radii. The solar limit accepts any eclipse visible somewhere on Earth, partial or
central; the lunar one accepts umbral eclipses only.

The time returned is the minimum of the **geocentric** separation, close to (but not by definition) the
instant of greatest eclipse.

### Verification

Running the search and comparing with published eclipse predictions:

| Eclipse | Search result (minimum geocentric separation) | Published greatest eclipse |
|---|---|---|
| total lunar | 13:59:48 UTC, 0.40 deg from the anti-Sun | about 14:01 UTC |
| total solar | 02:42:56 UTC, 0.68 deg | about 02:40 UTC, over central Australia |

The two are the total lunar eclipse of 31 January 2037 and the total solar eclipse of 13 July 2037. <!-- history-ok -->
The search times were reproduced independently from the formulas on this page. The harness script
`tools/harness/scripts/eclipses_2037.satcmd` views both from Australian sites at their real UTC
times, and the harness `eclipse solar|lunar` command finds the next one and places the observer under it.

The eclipses of the story's own calendar come from the same search. The first after the default start date is
the total solar eclipse of 30 April 2041, which the search puts at 11:52:31 UTC with its greatest eclipse over <!-- history-ok -->
Angola (near 10° S, 12° E): the story's Great African Eclipse, crossing the continent from Angola to Somalia.
The Great Comet stands 1.65° from the Sun during it ([Comets](comets.md)), and the Sun's Fury's sunspot group is
on the disc ([Sunspots](#sunspots)). The opening is followed by the total lunar eclipse of 18 November 2040 <!-- history-ok -->
(about 19:05 UTC).

### Conjunctions, occultations, and Sky events

`SatelliteSimSkyEvents.cpp` searches a rolling 2-year horizon off the main thread (~150 ms total,
restarting whenever sim time jumps forward more than 30 days or moves backward) using the sim's own
positions (Moon of date, planets J2000). Alongside solar/lunar eclipses, lunar base glints, comets,
meteor showers, and the Betelgeuse supernova, it detects:

- **Conjunctions**: two planets from Mercury through Saturn within 2.5 deg, or the Moon and a planet
  brighter than mag 1.5 within 1.5 deg, both at least 12 deg from the Sun.
- **Lunar occultations**: Mercury through Saturn passing behind the drawn Moon. A Watch lands one minute
  before the planet reappears at the drawn Moon's limb, placing the observer under a clear dark sky at the
  Watch moment.

See [Sky events](../using/sky-events.md) for the HUD window, Watch camera behaviour, and harness commands.

## Planets

Mercury, Venus, Mars, Jupiter, Saturn and Uranus are computed (Neptune, at magnitude 7.8, is never
naked-eye and is left out).

### Positions

Each planet, and the Earth-Moon barycentre, follows a Keplerian ellipse whose elements change linearly
with time: JPL's *Keplerian Elements for Approximate Positions of the Major Planets* (Standish), the table
valid 1800 to 2050 (the story's dates, 2040 to 2041, are inside it). For each body, at time \( T \):

1. Elements \( a, e, i, L, \varpi, \Omega \) from their J2000 values and centurial rates.
2. Mean anomaly \( M = L - \varpi \), wrapped to \( \pm 180^\circ \).
3. Kepler's equation \( M = E - e\sin E \) by Newton-Raphson (to \( 10^{-9} \) rad, at most 8
   iterations).
4. Position in the orbital plane \( (a(\cos E - e),\ a\sqrt{1 - e^2}\sin E) \), rotated by
   \( \omega = \varpi - \Omega \), \( i \), \( \Omega \) into the J2000 ecliptic.
5. Geocentric vector = planet minus Earth-Moon barycentre, rotated to the equator by the obliquity of
   date.

Not applied: light time (up to about 2.7 hours for Uranus, in which it moves under 0.01 deg),
aberration (20 arcsec), the Earth-Moon barycentre offset (up to 4700 km, negligible at planetary
distances), and the J2000-to-date precession of the ecliptic.

### Brightness

Apparent magnitudes follow Paul Schlyter's formulas, with \( r \) the planet's distance from the Sun,
\( \Delta \) from the Earth (AU) and \( \alpha \) the phase angle at the planet (degrees):

| Planet | \( V \) |
|---|---|
| Mercury | \( -0.36 + 5\log_{10}(r\Delta) + 0.027\alpha + 2.2 \times 10^{-13}\alpha^6 \) |
| Venus | \( -4.34 + 5\log_{10}(r\Delta) + 0.013\alpha + 4.2 \times 10^{-7}\alpha^3 \) |
| Mars | \( -1.51 + 5\log_{10}(r\Delta) + 0.016\alpha \) |
| Jupiter | \( -9.25 + 5\log_{10}(r\Delta) + 0.014\alpha \) |
| Saturn | \( -9.00 + 5\log_{10}(r\Delta) + 0.044\alpha \) |
| Uranus | \( -7.15 + 5\log_{10}(r\Delta) + 0.001\alpha \) |

Saturn's rings are omitted (they need the ring-plane geometry, not just the phase angle), so Saturn reads
up to about a magnitude too faint when the rings are wide open. The phase angle is
\( \cos\alpha = \mathbf{r}_\text{helio}\cdot\boldsymbol{\Delta}_\text{geo} / (r\Delta) \).

A planet's magnitude is converted to a relative flux \( 10^{-0.4V} \) and goes through the same sky,
extinction, light-pollution and point-spread chain as a star (see
[Seeing a satellite from the ground](visibility.md)), except that planets do not twinkle: their discs average
the scintillation out, though their images still jitter with the turbulence. Each planet has a single true
mean colour shared between its point source and its resolved disc (`planet_disc.frag`) so the point-to-disc
transition keeps its hue: Mars is butterscotch in linear RGB `(1, 0.62, 0.32)` from its full-disc
reflectance spectrum under sunlight (\( B - V \approx 1.35 \)), with its surface texture's own tint divided
out so only albedo detail remains; Jupiter and Saturn take their map mean colours (\( B - V \) of 0.87 and
1.04); and Mercury, Venus, and Uranus use flat colours.

## Stars

The star field comes from `assets/stars/star_catalog.bin`, generated by `tools/make_star_catalog.py` from
the **HYG database v4.1** (CC BY-SA 4.0): 61,816 stars down to \( V = 8.5 \), sorted brightest first,
including 417 stars with IAU proper names alongside Bayer/Flamsteed designations, spectral type,
constellation, \( B - V \) colour index, and distance (for example, Betelgeuse at 168 pc). The positions are
true J2000 positions: HYG carries the Hipparcos positions from 1991.25 to 2000.0 with the proper motion in right
ascension applied as a coordinate rate, which leaves fast stars away from the equator short in right ascension
(16 arcsec for Epsilon Indi), and the generator adds the missing
\( \mu_\alpha \times 8.75\ \text{yr} \times (1/\cos\delta - 1) \). If the binary
catalogue is missing, `star_catalog.h` provides a fallback compiled-in Yale Bright Star Catalogue subset
(8,404 stars to \( V = 6.5 \), without names).

Each star's relative flux is \( 10^{-0.4V} \) (capped at 8, about \( V = -2.3 \)), and its colour comes
from \( B - V \) through a linear ramp:

\[
(R, G, B) = \big(\operatorname{clamp}(0.9 + 0.1\,\beta,\ 0.6, 1),\ \operatorname{clamp}(1 - 0.15\,\beta,\ 0.5, 1),\ \operatorname{clamp}(1 - 0.9\,\beta,\ 0.1, 1)\big), \qquad \beta = B - V.
\]

Each frame, J2000 unit vectors rotate into the observer's ENU frame in worker chunks. Only a brightest-first
prefix brighter than both the point style's limit and the darkest direction's naked-eye limit is written
and drawn. When `stars.sky_limit` is enabled, each star is gated by a Schaefer-style naked-eye limiting
magnitude (NELM) evaluated on a per-frame sky grid from city light pollution, twilight, moonlight, and the
supernova, tuned by `stars.limit_boost` (default 1.2 mag). Under pristine skies, faint stars draw
deeper by `stars.dark_sky_extra` (default 1.0 mag); above the atmosphere, stars are not gated by the
twilight sky. Named stars and stars brighter than \( V = 4.5 \) can be clicked in the sky to inspect their
name, designations, spectral type, constellation, magnitude, distance, and colour.

The unresolved starlight behind the catalogue is the Milky Way texture, a photographic panorama whose colour
and level from region to region are set at load from Gaia's star counts, and at night the eye view adds the
natural sky's own light (airglow, starlight and zodiacal light, 22.0 mag/arcsec² at the zenith) as a veil that
moonlight, skyglow and twilight take away. Both are described on
[Atmosphere and sky](../rendering/atmosphere-and-sky.md); the fainter stars and deep-sky objects that
[photo mode](photo-mode.md) draws come from the [deep star catalogue](../rendering/deep-star-catalogue.md).

### Betelgeuse variability and the supernova

When `stars.betelgeuse_variable` is enabled, Betelgeuse oscillates with a ~416-day pulsation and ~2100-day
long secondary period (±0.35 mag around its catalogue \( V \approx 0.45 \)). With `stars.supernova`
enabled, Betelgeuse explodes as a Type II-P supernova on 25 December 2041 at 03:00 UTC (`kSupernovaT0`, <!-- history-ok -->
`supernovaMagAt()`, a pure function of sim time), seven months after the Sun's Fury:

- **Breakout and rise**: shock breakout reaches mag -6 within ~20 minutes and -7 by 6 hours, rising to a
  blue-white peak of \( V = -11.2 \) at day 7 (0.077 lux, about a quarter of full Moon).
- **Plateau and drop**: a hydrogen-recombination plateau fades gradually to -10.2 by day 100, followed by
  a 3.2-mag drop over 25 days.
- **Radioactive tail**: an orange-red \( ^{56}\text{Co} \) tail fading at 0.98 mag per 100 days (steepening
  after day 400 as dust forms), dropping below \( V = +0.5 \) roughly two years after explosion.

While brighter than mag -1, the supernova renders as a `kFireBuf` point source with bloom and glare, is
visible in daylight near peak, dims faint stars like moonlight, and contributes to `nightKeyLightENU()` for
ground, sea, cloud, and sky illumination. It appears as a `SUPERNOVA` event in
[Sky events](../using/sky-events.md).

## Precession

The Sun and the Moon are computed in the mean equinox **of date**; stars, the Milky Way texture and the
planetary ecliptic are J2000. General precession is 50.3 arcsec per year, so at the story's dates, four
decades after J2000, the two frames differ by about 0.6 deg, mostly along the ecliptic. Star patterns are unaffected (they rotate together),
but a star's position relative to the Sun, the Moon or the horizon is off by up to that amount. Nutation
(up to 17 arcsec), stellar proper motion and annual aberration are also not applied.

## Atmospheric refraction

Stars, planets, the Moon, comet heads and comae, and the Sun's disc are refracted by the air above the
observer: within about 1.7° of the horizon each is placed at its **apparent** elevation from a table traced
through the air's profile at the eye (a standard atmosphere, the surface layer over a warmer or cooler sea,
sometimes an elevated inversion), so a body a little below the true horizon still shows and one below the
apparent horizon does not. Higher up the refraction continues as Saemundsson's formula scaled to the table.
The same table gives the turbulence that makes stars twinkle and their images jitter. Satellites are not
refracted. The model, its profile and the table are on
[The Sun as an object](../rendering/refraction.md).

## Settings

| UI label / location | `settings.json` key | Default |
|---|---|---|
| Moon size (x real) (Sky tab > The Moon) | `clouds.moon_size` | `1` |
| Sun size (x real) (Sky tab > Refraction and mirages) | `clouds.sun_size` | `1` |
| Eclipse glasses (View popup / Photometry > Exposure) | `hud.right_panel.eclipse_glasses` | `false` |
| Fury sunspot area (MSH, no UI) | `refraction.fury_spot_msh` | `12000` |
| Coronagraph radial lift (no UI) | `photometry.corona_display_lift` | `1.2` |
| Moon base glints (Sky tab > The Moon) | `moon_bases.enabled` | `true` |
| Moon base array errors (x) | `moon_bases.tilt_jitter_scale` | `1` |
| Moon base event limit (mag) | `moon_bases.event_mag_limit` | `3` |
| Planets on/off, per planet (Sky tab > Planets) | `planets.show_planets`, `planets.list` | `true` |
| Faint stars only under dark skies (Sky tab > Stars) | `stars.sky_limit` | `true` |
| Naked-eye limit boost (mag) | `stars.limit_boost` | `1.2` |
| Dark-sky extra stars (mag) | `stars.dark_sky_extra` | `1` |
| Betelgeuse supernova | `stars.supernova` | `true` |
| Betelgeuse varies | `stars.betelgeuse_variable` | `true` |

## Where in the code

| File | Function / symbol |
|---|---|
| `src/simulations/SatPhotometry.cpp` | `sunDirEciAt()`, `sunDistAuAt()`, `moonGeoEciAt()` |
| `src/simulations/SatelliteSim.cpp` | `updatePositions()`, `keplerEclipticPos()`, `planetApparentMagnitude()`, `kPlanetElements`, `discOverlapFrac()`, `findEclipse()`, `updateStars()`, `updatePlanets()` |
| `src/simulations/SatelliteSimStars.cpp` | `loadStarCatalog()`, `nightKeyLightENU()`, `nightKeyTint()`, `supernovaMagAt()`, `betelgeuseMagAt()`, `supernovaFill()` |
| `src/simulations/SatelliteSimPlanets.cpp`, `shaders/planet_disc.frag` | Resolved planet discs and true mean colours |
| `src/simulations/LunarBases.h`, `LunarBases.cpp`, `SatelliteSimMoonBases.cpp` | Lunar base glint photometry, row scatter, and `MOON BASE GLINT` search |
| `src/simulations/SatelliteSimCorona.cpp` | Dynamic solar corona and CME model |
| `src/simulations/SatelliteSimSkyEvents.cpp` | Off-thread event search (eclipses, conjunctions, occultations, glints, supernova) |
| `src/simulations/SatelliteSimRefraction.cpp` | `fillSunspots()`, `refractEnu()` |
| `shaders/include/eclipse.glsl` | `eclipseSunVis()`, `eclipseSkyLight()` |
| `assets/stars/star_catalog.bin`, `tools/make_star_catalog.py` | HYG v4.1 binary star catalogue and generator (`star_catalog.h` fallback) |
