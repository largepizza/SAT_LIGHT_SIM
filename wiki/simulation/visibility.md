# Seeing a satellite from the ground

What happens between a satellite's above-atmosphere brightness (see [Satellite photometry](photometry.md))
and the point of light on screen: the Earth's shadow, the horizon, atmospheric extinction, the brightness
of the sky it is seen against, light pollution, and the point-spread model that turns a magnitude into
pixels. Stars and planets go through the same chain, so equally bright objects look equal.

## The chain in one line

For a satellite, `sat_orbit.comp` produces the above-atmosphere flux in effectFlare units (0.008 = mag 6)
and `sat_flare.comp` applies, in order:

\[
F_\text{shown} = \operatorname{ceil}\!\Big(
F \cdot S_\text{sky} \cdot 10^{-0.4\,X} \cdot G_\text{sky}
\cdot \big(1 - 0.85\,P\,(1 - w_g)\big)
\cdot \big(1 - 0.85\,P_b\,(1 - w_g)\big)
\Big)
\]

where \( S_\text{sky} \) is the daytime/twilight and lunar suppression factor, \( X \) is atmospheric
extinction in magnitudes, \( G_\text{sky} \) is the shared star/satellite naked-eye sky-brightness gate
(with active weight \( w_g \)), and \( P \) and \( P_b \) are the city light-pollution and Reflect-Orbital
beam-glow domes (which step aside when \( w_g \) already carries them). Peak-normalized Rayleigh reddening
(`atmRayleighTint()`) tints the displayed sprite, bloom, and glare without altering reported magnitudes.
Each term is described below. Stars and planets use the same sky-gate and extinction terms, computed on the
CPU (`updateStars()`, `updatePlanets()`).

## Earth's shadow

A satellite is lit unless it is inside the Earth's shadow. The shadow is modelled as two cones from the
Sun's and the Earth's real sizes (Sun radius \( 6.96 \times 10^8 \) m at 1 AU, Earth radius 6371 km),
with half-angle tangents

\[
\tan\beta_u = \frac{R_\odot - R}{1\ \text{AU}}, \qquad \tan\beta_p = \frac{R_\odot + R}{1\ \text{AU}}.
\]

For a satellite at \( \mathbf{r} \), let \( x = -\mathbf{r}\cdot\hat{\mathbf{s}} \) be its distance
behind the Earth's centre along the shadow axis and \( \rho \) its distance from that axis. The umbra and
penumbra radii there are

\[
\rho_u = \max(0,\ R - x\tan\beta_u), \qquad \rho_p = R + x\tan\beta_p,
\]

and the lit factor is \( f_\text{lit} = \operatorname{smoothstep}(\rho_u, \rho_p, \rho) \) for
\( x > 0 \), else 1. In LEO the penumbra is about 60 km wide; at GEO about 400 km. The smoothstep is a
stand-in for the true visible fraction of the solar disk (a lens-area function of the disk overlap);
both run from 0 at the umbra's edge to 1 at the penumbra's.

Not modelled: refraction of sunlight into the umbra by the Earth's atmosphere, and the atmosphere's
extra shadow height (the "shadow" is a hard sphere of radius \( R \)). As a visual cue only, satellites in
the penumbra are tinted toward red by \( 4 f_\text{lit}(1 - f_\text{lit}) \), peaking mid-penumbra, for
the long grazing path their sunlight takes through the air. Brightness benchmarks exclude penumbra
passes, as the published campaigns do.

## The horizon

A satellite below the observer's Earth limb is not processed further (see
[Orbits](orbits.md#horizon-cull-and-the-compact-list)). Stars and planets below the limb are culled the
same way: at the ground the limb is the horizontal; from altitude it dips to
\( -\arccos(R/r_\text{obs}) \).

## Atmospheric extinction

Light from a point source loses \( X \) magnitudes on its way through the air. One function computes it
for every consumer (satellites, stars, planets, the Milky Way, zodiacal light, aurora):
`atmExtinctionMag()` in `shaders/include/atmosphere.glsl`, with a double-precision C++ mirror in
`src/simulations/SatPhotometry.cpp`.

### The model

Two exponential components share the **sea-level zenith extinction** \( k \) (the "Extinction" setting,
default 0.18 mag):

| Component | Scale height | Share of \( k \) |
|---|---|---|
| molecular (Rayleigh, ozone folded in) | \( H_m = 8 \) km | 60% |
| aerosol haze | \( H_a = 1.2 \) km | 40% |

\[
X = k\left[0.6\,N(H_m) + 0.4\,N(H_a)\right],
\]

where \( N(H) \) is the column of a component along the line of sight, in units of the sea-level
vertical column \( \int_0^\infty e^{-h/H}\,dh = H \). The model is absolute: looking straight up from sea
level loses exactly \( k \); from orbit, a ray that does not dip into the air loses nothing.

### The Chapman column

For a ray starting at radius \( r \) with zenith angle \( \chi \) and running to infinity, the column is
given by the Chapman function. With \( x = r/H \):

\[
N_\infty(r, \chi) = e^{-(r - R)/H}\,\sqrt{\frac{\pi x}{2}}\ \operatorname{erfcx}\!\left(\sqrt{\frac{x}{2}}\,|\cos\chi|\right), \qquad \cos\chi \ge 0,
\]

the asymptotic form for large \( x \) (here \( x \ge 800 \)). For a descending ray (\( \cos\chi < 0 \)) the
column is the whole line through its tangent point, radius \( r_t = r\sin\chi \) (never below \( R \)),
minus the part behind the start:

\[
N_\infty(r, \chi) = 2\,e^{-(r_t - R)/H}\sqrt{\frac{\pi r_t}{2H}} - N_\infty(r, \pi - \chi).
\]

A finite segment to a target at distance \( L \) (a satellite at its range) is the difference of two
infinite columns, evaluated forwards for a climbing or tangent-crossing ray and backwards for a ray that
only descends. So a satellite silhouetted against the Earth, seen from orbit, gets only the air between
it and the eye.

The scaled complementary error function uses a one-parameter fit,

\[
\operatorname{erfcx}(y) \approx \frac{1}{\sqrt{\pi}\,\big(0.6564\,y + 0.3436\sqrt{y^2 + 2.6961}\big)},
\]

exact at 0 and at infinity, with a maximum relative error of 0.33%. The whole column agrees with a
brute-force ray integral to 0.32% for observers from sea level to 400 km and elevations from +90 deg to
-19 deg (`SatModelTool --selftest`).

### Numbers

Extinction in magnitudes for a source at infinity:

| Eye height | \( k \) | Zenith | 30 deg | 10 deg | Horizon |
|---|---|---|---|---|---|
| sea level | 0.18 (default) | 0.18 | 0.36 | 1.02 | 10.4 |
| 4 km | 0.18 | 0.06 | 0.14 | 0.38 | 2.5 |
| 10 km | 0.18 | 0.03 | 0.06 | 0.17 | 1.1 |
| sea level | 0.25 | 0.25 | 0.50 | 1.41 | 14.4 |
| 4 km | 0.25 | 0.09 | 0.19 | 0.53 | 3.5 |
| 10 km | 0.25 | 0.04 | 0.09 | 0.24 | 1.5 |

The horizon value is larger than a classic airmass formula would give (Kasten and Young's airmass of
about 38 times \( k \)) because the low aerosol layer stacks up along grazing paths. Real clear-sky V-band
values of \( k \) are 0.2 to 0.3 at sea level; the default 0.18 is a clear sky.

### Rayleigh reddening

For non-highlighted satellites, `sat_flare.comp` applies peak-normalized Rayleigh reddening along the
observer-to-satellite line of sight (`atmRayleighTint(colRay, pc.extinctionCoeff)` in
`shaders/include/atmosphere.glsl`), reusing the curved-Earth molecular column `colRay` already computed for
scalar extinction:

\[
\text{ex} = \max(\text{colRay} - 1, 0) \cdot \max(4k, 0), \qquad
\mathbf{t} = \big(1,\; e^{-0.06155\,\text{ex}},\; e^{-0.21823\,\text{ex}}\big).
\]

Overhead and above-atmosphere satellites stay neutral white (`1, 1, 1`), while low-elevation and limb-grazing
flares shift warm yellow to amber-orange consistently across point sprites, bloom halos, and diffraction
glares (matching `bvAirTint()` on Reflect Orbital beams). Keeping the red channel at 1 keeps all channels in
\( (0, 1] \) for `packUnorm4x8`, and the scalar magnitude \( X \) carries the intensity attenuation, so
reported photometric magnitudes are unchanged.

### Limits

Fixed scale heights and a fixed 60/40 split; no weather, no site-specific haze, and no refraction (apparent
elevations are geometric). Stars are not tinted by `atmRayleighTint()`.

## Sky brightness

A satellite seen against a bright sky is harder to see. Satellites share the stars' twilight curve and
naked-eye sky-brightness gate so equally bright stars and satellites match across twilight, moonlight, and
urban skyglow:

1. **Daylight and twilight suppression:** `sat_flare.comp` computes
   \( D = \operatorname{clamp}((\sin e_\odot + 0.05)/0.39, 0, 1)^2 \), where \( e_\odot \) is the Sun's
   geocentric elevation (rad), and the twilight factor \( \text{nightF} = \operatorname{clamp}(-5 e_\odot, 0, 1) \)
   (clamped at the sunset day-term value \( \text{dayTerm}_0 \) so daytime brightness is unchanged):

   \[
   S_\text{sky} = \frac{\min\!\big(\text{dayTerm},\ \max(\text{nightF},\ \text{dayTerm}_0)\big)}{1 + M\,s_m\,a},
   \qquad \text{dayTerm} = \frac{1}{1 + D\,s_d\,a},
   \]

   where \( s_d \) is "Day suppress" (default 570), \( s_m \) is "Moon suppress" (default 6.6),
   \( M = t_m^2\,\ell \) with \( t_m = \operatorname{clamp}(\sin e_\text{moon} / 0.5, 0, 1) \), and \( a \)
   is the atmospheric fraction (1 up to 40 km, falling linearly to 0 at 100 km).
2. **Shared naked-eye sky gate (`skyGateGrid`):** `updateStars()` in `SatelliteSim.cpp` builds a per-direction
   grid of the naked-eye limit (25 elevations × 33 bearings, uploaded via the point-style UBO) from the
   sky-brightness model and the eye's thresholds described below. `sat_flare.comp` evaluates
   `skyGateAt(skyDir, satFlareToMag(physFlare * gateF))` over solar elevations below 5 deg (`gateW`), where
   `gateF` is the light the eye sums over a formation ([Formations and the eye](#formations-and-the-eye)). The
   gate passes a point well above the limit unchanged and falls as \( (I / I_\text{lim})^3 \) below it. From
   orbit (\( a = 0 \)), stars and planets use the Sun-glare visibility gate instead.

### The sky-brightness model

The sky's surface brightness in a direction is a sum of independent lights, in linear units of
\( 10^{-0.4 B} \) with \( B \) in mag/arcsec² (`starSkyLum()`, and term for term `darkSkySkyMag()` in
`shaders/include/darksky.glsl` for the Milky Way, zodiacal light, comets and aurora):

\[
L = L_p\,(1 + r_\text{city}) + L_\text{tw} + L_\text{moon} + L_\text{beam}, \qquad L_p = 10^{-0.4 \times 22.0}
\]

- \( L_p \) is the natural sky, 22.0 mag/arcsec², and \( r_\text{city} \) the skyglow model's
  artificial-to-natural ratio in that direction ([Light pollution](#light-pollution)).
- \( L_\text{moon} \) is an 18 mag/arcsec² sky at full Moon high up, scaled by the Moon's phase-law light and
  elevation (the Betelgeuse supernova is folded into the same term).
- \( L_\text{beam} \) is the Reflect-Orbital beams' glow ([Beams](#beams)).
- Twilight, the Moon and the beams are the air's light: all three fade out above it.

**Twilight** is a table fitted to the rendered twilight sky, which is itself checked against measured twilight
(see [Atmosphere and sky](../rendering/atmosphere-and-sky.md#twilight-against-measurement)). The zenith's
brightness runs from 7.1 mag/arcsec² with the Sun on the horizon to a 26.0 floor through nine knots, one every
3 deg of Sun depression, at shares 0, 0.128, 0.334, 0.524, 0.673, 0.834, 1, 1, 1 of the way. Away from the
zenith two terms apply, both fading out over 18 to 24 deg of depression: the sky is brighter toward the Sun by
1.1 mag × ½ (cos of the angle to the Sun − sin of the Sun's elevation), and brighter all round near the horizon
by 1.7 mag × \( (1 - \sin e)^2 \).

| Sun's depression (deg) | 3 | 6 | 9 | 12 | 15 | 18 |
|---|---|---|---|---|---|---|
| twilight term at the zenith (mag/arcsec²) | 9.52 | 13.41 | 17.01 | 19.82 | 22.86 | 26.0 |
| with the natural sky | 9.52 | 13.41 | 16.99 | 19.68 | 21.59 | 21.97 |
| measured (Patat et al. at Paranal, on the same 22.0 natural sky) |  | 13.30 | 17.00 | 19.73 | 21.62 |  |

### The naked-eye limit

The faintest point the eye sees against a sky of brightness \( L \) is the lower of Schaefer's (1990) two
thresholds, the rods' and the cones' (`ilimOf()` in `updateStars()`):

\[
I_\text{lim} = I_0 \,\min\!\Big( \big(1 + 20701\sqrt{L_\text{rod}}\big)^2,\ 28.18\,\big(1 + 207\sqrt{L}\big)^2 \Big)\; 10^{-0.4\, b\, w},
\qquad I_0 = 10^{-0.4 \times 7.93}
\]

The rods' branch alone is the familiar \( V_\text{lim} = 7.93 - 5\log_{10}(1 + 10^{4.316 - B/5}) \). The cones'
branch wins in a sky brighter than about 18.3 mag/arcsec²; with the rods alone a twilight sky at a Sun 6 deg down
would give a limit of −0.5, where observers see stars of magnitude 3. \( b \) is `stars.limit_boost` (1.2 mag: a
keen, fully dark-adapted eye, which reaches 7.82 under a pristine sky) and
\( w = 1 / (1 + 0.25\,\max(L_a / L_p - 1,\ 0)) \) fades it as the sky brightens. The zoom's aperture gain shifts
\( I_0 \) ([From magnitude to pixels](#from-magnitude-to-pixels-the-point-spread-model)).

Twilight's own light \( L_t \) (the twilight term above its 26.0 floor) counts for more on the rods' side, in two
places:

- \( L_\text{rod} = L + 0.45\,L_t \). The rods see scotopic light. The twilight sky is blue (Rayleigh scattering
  through the ozone's Chappuis band) and gives 1.45 times the scotopic light per unit of V that the moonlit sky
  does (`kNelmTwScot`, from the sky spectra of `tools/harness/sky_spectra.py` × CIE \( V'(\lambda) \)). The
  cones' branch keeps V.
- \( L_a = L + 5\,L_t \). The boost is the last, slow stage of dark adaptation, which cannot keep up with a sky
  that dims about 0.2 mag a minute in nautical twilight: the eye is adapted to the sky of about 2 deg of Sun
  earlier (`kNelmTwAdapt` = 6, fitted to the limit with the Sun 12 deg down).

Without twilight both terms vanish and the night limits are untouched. No function of the sky's V brightness
alone can fit the observations: a moonlit Mauna Kea sky of 18.94 mag/arcsec² is brighter than the twilight sky
with the Sun 12 deg down (19.6) yet shows more stars, and a city sky of 17.25 is darker than twilight at 9 deg
(17.0), where observers reach 4.40, past the cones' ceiling of 4.30.

Zenith limit at a dark mountain site (Mauna Kea, a 100 deg field of view) against observers (Belokrylov et al.
2011, more than 600 sightings): <!-- history-ok -->

| Sun's depression (deg) | 3 | 6 | 9 | 12 | 15 | 18 |
|---|---|---|---|---|---|---|
| limit (mag) | 1.53 | 3.53 | 4.14 | 5.11 | 7.09 | 7.80 |
| observers (mag) | 0.42 | 2.85 | 4.40 | 4.94 | 5.48 | about 6.0 |

At 3 and 6 deg the cones' branch is near its absolute threshold, and Schaefer's cones are 0.7 to 1.1 mag more
sensitive than those observers. From 15 deg on the gap is the observers' own night limit (about 6.0) against the
keen eye modelled here (7.8). At night: a pristine sky 7.82, Mauna Kea moonless 7.80 and 4.33 under a full Moon
82 deg up, Phoenix and São Paulo 4.21. `tools/harness/sensor_scene_gate.py` holds the 12 deg limit within 0.6 mag
of the observers' 4.94.

Stars under a dark sky are also drawn as if the point limit were `stars.dark_sky_extra` (1 mag) fainter, weighted
by how dark each star's own sky is, so a dark site shows its peppering of faint stars; satellites and planets keep
the shared limit.

### Formations and the eye

A satellite formation (a Starmind ring, a train) is gated on what the **eye** sums over it, not on what the screen
merges. A cluster no wider than the eye's summation diameter (Ricco's area) is one point, gated on all \( C \)
members' light. A cluster three times wider is \( C \) separate points, each gated on its own light ×
\( C^{1/3} \): with the gate's cubic slope, \( C \) points are \( C \) chances to see one. The diameter is 3 arcmin
where the cones set the limit (the darkest direction of the sky brighter than 17.3 mag/arcsec²: twilight, a city,
moonlight) and 8 arcmin under a dark sky, linear in the sky's magnitude between 17.3 and 19.3; a zoom of
magnification \( M \) makes a cluster \( M \) times wider to the eye. The rule is in angle, so the same sky shows
the same formations at any window size and field of view. In twilight a ring several arcminutes wide is resolved
into members that each fall below the limit, although their combined magnitude would pass it. The screen-side
merge of a formation's sprites is on
[Points, bloom and glare](../rendering/points-bloom-glare.md#displayed-brightness).

## Light pollution

City light scattered in the air brightens the sky toward cities and, less, overhead. One physical skyglow model
serves every consumer: the ratio of artificial to natural sky brightness at the observer (natural =
22.0 mag/arcsec²), as a zenith ratio \( Z \) and a directional excess \( D \) in 16 compass sectors.

### The skyglow model

`computeSkyglow()` sums every lit texel of the night-lights map within 300 km of the observer (394k sources
worldwide, baked into `assets/textures/skyglow_sources.bin` by `tools/make_skyglow_sources.py`). A source of
flux \( F \) at ground distance \( d \), whose ground lies \( \Delta h \) below the observer, contributes

\[
c = F\,\big(d^2 + d_0^2\big)^{-1.25}\; e^{-d / 120\,\text{km}}\; \big[\,0.2\,e^{-\Delta h / 8\,\text{km}} + 0.8\,e^{-\Delta h / 1.2\,\text{km}}\,\big]
\]

- the first factor is Walker's law, with \( d_0 \) = 4 km for the near field of a 5 km texel;
- the second is the extinction of the long paths;
- the third is the observer's height above the **source**: the glow is scattered mostly by the lowest air (20 %
  molecules, 80 % boundary-layer aerosol), so a mountain observatory above its island's towns sees about a quarter
  of their glow and an airliner over a city a few per cent. Above 60 km the model is zero.

\( Z = 4.37 \sum c \); the constant is fitted to 16 reference sites from Paranal (22.0 mag/arcsec²) to Manhattan
(17.1) with 0.28 mag rms. Each source also puts the share \( d / (d + 15\,\text{km}) \) of its glow into
the sector of its bearing (a source overhead lights the whole sky alike), and the sectors are smoothed with a
circular 5-tap kernel (0.1, 0.2, 0.4, 0.2, 0.1) to give \( D \). The sums are redone when the eye has moved 200 m
or 20 m in height, eased in time by `updateLightPollutionDome()`, and multiplied by "Skyglow (Light Pollution), x calibrated".

### Reading the model

Toward azimuth \( A \) and elevation \( e \), with \( f = 0.35 / (\max(\sin e, 0) + 0.35) \) and \( D \)
interpolated linearly between the two nearest sector centres, the ratio is

\[
r_\text{city} = Z\,\frac{0.4 + 0.6 f}{0.556} + D(A)\,\frac{\max(f - 0.259,\ 0)}{0.741}.
\]

The first term runs from 1 at the zenith to 1.8 at the horizon, the second from 0 at the zenith to 1 at the
horizon (`skyglowRatioAt()`, and `darkSkyArtRatio()` in `shaders/include/darksky.glsl`). This is the
\( r_\text{city} \) of [the sky-brightness model](#the-sky-brightness-model), so it sets the naked-eye limit of
stars and satellites alike.

**The point wash-out.** Where the shared sky gate is not active (`gateW = 0`), points take a simpler dimming from
the same model: \( c(A) = R_h / (R_h + 15) \) with \( R_h = 1.8 Z + D(A) \) the ratio toward the sector's
horizon (half at a sky of about 19 mag/arcsec²), read as

\[
P = \operatorname{clamp}\!\Big(c(A)\,\big[\,0.4 + 0.6 f\,\big],\ 0,\ 1\Big).
\]

The bracket is 1 at the horizon and 0.56 at the zenith; without the 0.4 isotropic share it would be 0.26 at the
zenith, and real urban skyglow brightens the zenith by over an order of magnitude. An object's flux is multiplied
by \( 1 - 0.85P \) for satellites and \( 1 - 0.99P \) for stars and planets, so the brightest objects still show
in a city.

**Diffuse sky features (Milky Way and zodiacal light).** Because the rendered night background is not itself
brightened by artificial skyglow, `shaders/include/darksky.glsl` scales the Milky Way (direct and sea
reflection) and zodiacal light by both the directional detection threshold `darkSkyVis` (faint regions vanish
first) and `darkSkyArtContrast(dir) = 1 / (1 + ratio)`, where `ratio` is the skyglow model's
artificial-to-natural sky brightness ratio in that direction (matching the contrast an eye adapted to the
brighter sky perceives). Comets and the aurora take the detection threshold against the same sky model
(`comet_composite.frag`, `cloud_march.comp`) but not the contrast term.

### Beams

Reflect-Orbital beams landing near the observer accumulate raw per-beam skyglow in a second 16-sector dome
(`beamGlowDome` in `sat_orbit.comp`) via fixed-point `atomicAdd` (`x4096`) split linearly across adjacent
sector centres (`kBeamDomeScale = 5e-5`, `kBeamDomeRangeM = 80 km`), then Reinhard-compressed
(`raw / (raw + 1)`). `updateStars()` folds the directional and 12 km near-site isotropic scatter into
`skyGateGrid` and `starNelmZenith` (only the isotropic part while the beam light volume holds a site,
`cv2BvSites > 0`: the volume draws the beams' light in their own columns and nothing draws the dome), while `sat_sky.frag` and `updatePlanets()` apply matching near-site
isotropic beam attenuation. In `sat_flare.comp`, `beamGlowDome` steps aside where `skyGateGrid` is active
(`1 - gateW`), hugs low elevations with `elevFalloff^2`, and fades out over 10–25 km observer altitude
(`beamAtmFrac`) so stratospheric and orbital views keep unbroken constellations. See
[Reflectors and beams](reflectors.md).

## The brightness ceiling

The satellite's own record is not capped: the point and its glare take the effectFlare as computed, so a
brighter flare draws as a brighter, wider point. What is capped is everything that spreads a satellite's light
over the sky: its bloom seed, the sky glow bins and the ocean glints. Those take

\[
F_c = \frac{S\,F}{F + S},
\]

where \( S \) = 40 (`sunFlareRefIntensity`, the Sun's own bloom reference, not dimmed by cloud). It is linear
for faint objects and saturates at \( S \), so no satellite's glow outshines the Sun's while the ordering of
bright flares is kept. See [Points, bloom and glare](../rendering/points-bloom-glare.md).

## From magnitude to pixels: the point-spread model

Satellites, stars and planets are drawn by one model, `pointPsf()` in
`shaders/include/point_style.glsl` (CPU mirror in `SatelliteSim.h`), from the magnitude as shown (after
every term above). The displayed flux is

\[
D = 10^{-0.4\gamma(m - m_\text{ref})} - 10^{-0.4\gamma(m_\text{lim} - m_\text{ref})},
\]

clamped at 0, so a point fades to exactly nothing at the limit magnitude \( m_\text{lim} \). It is drawn
as a Gaussian of standard deviation \( \sigma_0 \) pixels and peak \( D \) while \( D \le 1 \). A brighter
point keeps its peak at 1 and widens, \( \sigma = \sigma_0\sqrt{D} \) (the drawn energy keeps growing
as \( D \)), up to \( \sigma_\text{max} \), past which the core brightens instead. The sprite holds
\( 3\sigma \) plus a pixel of margin each side, at least about 5 px, which keeps a faint point from
flickering as its sub-pixel centre moves.

| Parameter | Setting | Default |
|---|---|---|
| \( m_\text{ref} \): magnitude whose peak reaches 1 | Point peak mag | 1.5 |
| \( \gamma \): display contrast (1 = linear) | Point contrast | 0.8 |
| \( m_\text{lim} \): faintest drawn | Point limit mag | 8.0 |
| \( \sigma_0 \) | Point size (px) | 0.45 |
| \( \sigma_\text{max} \) | Point max size (px) | 6.0 |

**Zoom gathers light.** Narrowing the field of view acts like a telescope whose aperture grows with the
magnification \( M = \tan 35^\circ / \tan(\text{fov}_y/2) \): the effective aperture is
\( \min(7\,\text{mm}\times M,\ A_\text{max}) \) and both \( m_\text{ref} \) and \( m_\text{lim} \) shift
fainter by \( 5\log_{10}(\text{aperture}/7\,\text{mm}) \). \( A_\text{max} \) is "Zoom aperture max (mm)"
(default 200, so up to 7.3 mag of gain). The global exposure shifts them the same way.

A satellite whose shown brightness falls below "Vis threshold" (default 0.0001 in flare units, about
mag 10.7) is dropped before drawing.

## Satellite Light Statistics

The **Satellite Light Statistics** window (`SatelliteSimSatStats.cpp`, opened from the bottom-right HUD bar;
harness `satstats`) measures constellation visibility, sky brightening, and astrophotography impact from a
read-only GPU compute variant of `sat_orbit.comp` compiled with `-DSAT_STATS` (`sat_orbit_stats.comp.spv`).

- **5-slot telemetry & sweeps (`GpuSatStatsSlot`):** slot 0 tracks the live frame (even while paused), while
  slots 1–4 run headless 4-sample-per-frame GPU time-window sweeps (Night sunset-to-sunrise, 24 h, and June vs
  December Solstices) without touching live rendering buffers or `simTime`.
- **Histograms & re-slicing:** each slot records 64 constellations × 5 elevation bands (0–10, 10–20, 20–30,
  30–45, 45–90 deg) × 32 half-magnitude bins (\(-3.5\) to \(+11.5\)) for both **Physical V** and
  **Sky-Gated** brightness, plus summed linear flux (total and `mag >= 6` unresolved fog) and summed
  transverse angular speeds (`v_perp / range`).
- **Derived metrics & exports:** per-constellation/category tables with A/B **Pin Baseline** deltas,
  integrated diffuse night-sky brightening (NSB % over 22.0 mag/arcsec², \(\Delta\)mag/arcsec², μcd/m²,
  unresolved fog share), survey trail rates and frame contamination probabilities across four presets
  (Rubin/LSST, Wide-field Astro, Deep-sky Scope, All-sky Camera), magnitude CDF/histogram plots with IAU Mag 7
  markers, and CSV/JSON exports to `user_data/exports/`.

## Settings

| UI label (Photometry tab) | `settings.json` key | Default |
|---|---|---|
| Day suppress | `photometry.day_suppression` | 570 |
| Moon suppress | `photometry.moon_suppression` | 6.6 |
| Skyglow (Light Pollution), x calibrated | `photometry.skyglow_gain` | 1.0 |
| Extinction | `photometry.extinction_coeff` | 0.18 |
| Vis threshold | `photometry.vis_thresh` | 0.0001 |
| Point peak mag | `photometry.point_ref_mag` | 1.5 |
| Point contrast | `photometry.point_gamma` | 0.8 |
| Point limit mag | `photometry.point_limit_mag` | 8.0 |
| Point size (px) | `photometry.point_sigma_px` | 0.45 |
| Point max size (px) | `photometry.point_sigma_max_px` | 6.0 |
| Zoom aperture max (mm) | `photometry.zoom_aperture_max_mm` | 200 |
| Faint stars only under dark skies (Sky tab, Stars) | `stars.sky_limit` | on |
| Naked-eye limit boost (mag) (Sky tab, Stars) | `stars.limit_boost` | 1.2 (range −2 to 3) |
| Dark-sky extra stars (mag) (Sky tab, Stars) | `stars.dark_sky_extra` | 1 (range 0 to 3) |
| Twilight sky mag: the zenith with the Sun on the horizon | `photometry.dark_sky_twilight_zenith_mag0` | 7.1 |
| Twilight end (deg): the span of the twilight table | `photometry.dark_sky_twilight_table_deg` | 24 |
| Twilight anisotropy (mag) | `photometry.dark_sky_twilight_aniso_zenith` | 1.1 |

## Where in the code

| File | Function / symbol |
|---|---|
| `shaders/sat_orbit.comp` | Earth shadow (`litFactor`), eclipse tint, horizon cull, `beamGlowDome`, the formation's eye gate (`gateF`), `-DSAT_STATS` telemetry |
| `shaders/sat_flare.comp` | sky suppression, `skyGateAt()`, extinction, `atmRayleighTint()`, light pollution, `beamGlowDome`, point size |
| `shaders/include/atmosphere.glsl` | `atmColumnInf()`, `atmColumn()`, `atmExtinctionMag()`, `atmRayleighTint()` |
| `shaders/include/darksky.glsl` | `darkSkyArtRatio()`, `darkSkyArtContrast()`, `darkSkyVis()`, `darkSkyTwilightMag()`, `darkSkySkyMag()` |
| `shaders/include/point_style.glsl` | `pointPsf()`, `satFlareToMag()`, `pointSpriteSizePx()`, `skyGateAt()` |
| `src/simulations/SatPhotometry.cpp` | `atmColumn()`, `atmExtinctionMag()` (CPU mirror) |
| `src/simulations/SatelliteSim.cpp` | `computeSkyglow()`, `skyglowRatioAt()`, `updateLightPollutionDome()`, `updateStars()` (the sky gate's grid, `ilimOf()`, `formationGateArcmin`), `starSkyLum()`, `twilightRamp()`, `updatePlanets()` |
| `tools/harness/sensor_scene_gate.py` | the twilight sky and naked-eye limit rows of the photometry checks |
| `src/simulations/SatelliteSimSatStats.cpp` | `Satellite Light Statistics` window, sweeps, survey presets, CSV/JSON export |
| `src/simulations/SatelliteSim.h` | `pointPsf()`, `opticsGainMag()`, `GpuSatStatsSlot` |
