# Launch visuals

This page covers how a rocket launch is drawn: the exhaust plumes and the ground clouds at lift-off and landing,
the flames out of the engines, the light the engines and floodlights throw on clouds, haze, exhaust, the ground,
the sea and the meshes, and the launch pads and landing ships at night. It is written for a graphics programmer.

What it does not cover: how rockets fly (tracks, staging, attitude, recovery, droneships) is
[Rockets](../simulation/rockets.md); which launches happen and when is [Launches](../simulation/launches.md); the
rocket, pad and ship models' JSON format is [Satellite models](../modding/satellite-models.md); the pads' graded
ground, apron pattern and coast patches are on [Terrain](terrain.md) and the cities' exclusion round pads on
[Cities](cities.md); the mesh renderer itself is [Satellite meshes](satellite-meshes.md).

## Overview

Everything here is a pure function of sim time and the launch's batch (its hashed seed): time warp, reversal and
bookmarks show the same plume. The CPU builds most of it each frame and hands the GPU small lists:

```mermaid
flowchart LR
  P[buildParcels<br/>worker thread, once per launch] --> F[launchFillVisuals<br/>each frame]
  F -->|plume + flame Gaussians| D[dust buffer<br/>2048 entries]
  F -->|engine / flood lights| T[dust buffer tail<br/>32 entries]
  F -->|heads, pad and ship lights| FB[kFireBuf point sprites]
  F -->|mesh local lights| M[GpuMeshFrame lights, 8]
  D --> CM[cloud_march.comp<br/>dustCloudsCS]
  T --> CM
  T --> LF[lightning.frag mode 2<br/>clouds, ground, haze]
  T --> SK[sat_sky.frag<br/>sea glints of the lights]
  M --> SM[sat_mesh.frag]
  FB --> PT[point / bloom / glare]
```

| Effect | Where it is drawn | Units |
|---|---|---|
| Exhaust plumes, ground clouds | `dustCloudsCS` in `shaders/cloud_march.comp`, half resolution, composited through the clouds by depth | Sun's light per unit solar irradiance, in the sky's units |
| The hot-staging cloud and the lift-off cloud near the pad | a ray-marched volume, the [plume brick](#rims-jellyfish-hot-staging-and-plume-bricks) (`shaders/plume_brick.comp`), handed to the same composite | the plumes' units |
| Flames, a ship's deck glow at a distance | the same list, emissive (`col.w = 1`) | on-screen energy of a point, or surface brightness once resolved |
| The first 1800 m of Starship's orbital vent | `shaders/orbital_fx.frag` mode 0, full resolution after the sky TAA and the mesh composite | the plumes' units |
| A nearby burning stage's plume cone, its shear-layer wisps and sparks, the flame in the pad's diverter | `shaders/orbital_fx.frag` modes 2 and 3, the same full-resolution pass | additive, normalised by the exposure |
| Rocket heads, pad and ship lights | point sprites appended to the visible list from `kFireBuf` | effectFlare, like a satellite |
| Engine and flood light on clouds, haze, ground | `shaders/lightning.frag` mode 2, full resolution after the sky TAA | intensity in suns × m² |
| The same lights on the exhaust | `dustCloudsCS` | same |
| The same lights on meshes | `shaders/sat_mesh.frag` local lights | same |
| The same lights mirrored in the sea | `shaders/sat_sky.frag` | same |

The dust buffer is shared with the [Kessler dust clouds and re-entry trails](../simulation/kessler.md), and with
the other volumetric events drawn the same way: [wildfire smoke and flames](../simulation/wildfires.md) and
tornado funnels. Of its 2048 Gaussians (`kMaxDustClouds`) the Kessler dust
takes at most 640, re-entry fireball trails up to 704, and plumes and flames the rest. Launches go first, leaving
what weather requested last frame (tornadoes, wildfire smoke demand, and the flame floor of 256; at least
256 slots overall, never cutting plumes below 384). Plumes have a 384-Gaussian floor and top up by screen
coverage (`launches.plume_cover_max`, default 16 screens), easing the room 3% per frame. With sixteen
launches within 38 minutes of one another over Texas, plumes and flames have 1723 places, and most launches keep 27 to 87
pieces. Everything on this page
that lives in the list (plumes, flames, ground clouds) is shaded and composited by the same code as smoke and
funnels, described under [Shading](#shading-in-dustcloudscs).

Under the weak-hardware tiers ([Potato and Planetarium](hardware-tiers.md)), `SatelliteSim::launchPlumesDrawn()`
is false: no exhaust parcels, plumes, plume bricks or launch-made noctilucent clouds are built or drawn, and a
launch renders only the rocket's point, 3D model, 4-Gaussian engine flame, engine light and the full-resolution
near-field plume cone and particles (which need no parcels).

## Exhaust parcels

The exhaust of each burn is a sequence of **parcels**: lumps of gas emitted every 1 s (the booster's ascent below
60 s, the upper stage, deorbit burns), 1.5 s (the booster's ascent later), 2 s (boostback, entry and landing burns)
or 0.5 s (a vent). `buildParcels()` integrates every parcel of a launch once, over its whole life, and samples it at
log-spaced ages (`launch::Parcel`: centre, radius, condensed share, swept air). Each frame `Parcel::at()`
interpolates the samples. The build runs on a worker thread (at most four at once) from up to two minutes before
lift-off, only for launches within about 4500 km of the eye, and not past 1 h/s of warp.

`launch::makeParcel()` (`src/simulations/Launches.cpp`) is the physics, in the Earth-fixed frame:

- **Expansion and entrainment.** The parcel's radius grows at the exhaust's own expansion speed (about 2 km/s for
  rocket gas into near vacuum, 100 m/s for vented propellant) weighted by the exhaust's share of the mass, \(
  v_{exp} \, m / (m + M_e) \), plus diffusion \( K_d / \sigma \) with \( K_d \) = 25, 8 and 400 m²/s below 15 km,
  to 60 km and above. It sweeps up air at \( 4\pi\sigma^2 \rho (\dot\sigma + 0.25 |v_{rel}|) \). Above 80 km the
  coupling to the air falls to 3% by 160 km: the air's mean free path is about a kilometre there and the exhaust
  largely passes through it, which is why a twilight launch's bell grows to hundreds of kilometres. So low down a
  parcel is a narrow trail the wind carries; high up it is a bell expanding at km/s that falls back into thicker
  air.
- **Momentum.** Entrained air mixes in at the wind's velocity (an exact update for any step size). Gravity acts on
  the exhaust's share only; Coriolis and centrifugal terms are included.
- **Wind.** Each launch has a hashed wind direction at the pad. Speed varies with height: a few m/s at the ground,
  a jet near 12 km, strong winds near 95 km, layered oscillation above about 35 km. The direction turns with height
  (vertical wavelengths of 9 and 23 km, strongest above 50 km), so high trails twist and kink over minutes, like the
  corkscrewed trails of real twilight launches.
- **Condensation and evaporation.** The condensed share is
  \( e^{-a/\tau_{evap}} (1 - e^{-a/\tau_{cond}}) \,\big(1 - \text{smoothstep}(0.4, 1, a/a_{max})\big) \). The exhaust
  is invisible at the nozzle: \( \tau_{cond} \) runs from 0.25 s low down to 1.5 s at 90 km. It evaporates over
  7 minutes below 3 km, 25 minutes to 18 km, an hour above (sea spray and ground clouds set their own). The last
  factor fades a parcel out over the last 60% of its life \( a_{max} \) (2400 s for a parcel emitted below 40 km,
  3600 s above), so nothing is left of it when it ends.
- **Turbulent growth** (`ParcelOpts::growK`): the radius also grows at `growK` × the speed through the air, capped
  at 60 m/s (a young parcel still moves at km/s). The ascent trail uses 0.05 below about 1.5 km above the pad,
  fading out by 6 km: the low column thickens as it entrains.
- **Dispersal with age** (`ParcelOpts::richK`): old exhaust keeps widening by turbulence and shear, a Richardson
  term \( \dot\sigma \mathrel{+}= k_R\,\sigma^{1/3} \) (m/s) with \( k_R = 0.18 \) × "Plume growth" ×
  `launches.plume_dispersal` in the troposphere, half that above 12-20 km and none in the bells above 60-90 km
  (already hundreds of kilometres wide there, widened further they would veil the whole sky). The cross-section
  stays the same, so a widening trail thins: a low trail is about 1 km wide after 10 minutes and about 5 km at the
  end of its life. Only burn exhaust disperses this way; vents and the ground clouds keep their own growth.
- **The ground** (`ParcelOpts::groundM`): a parcel that reaches it spreads along it with a small rebound. Parcels
  within 30 km of the pad rest on the pad's own ground height.

The scattering cross-section per kilogram (`kappaAt`) runs from 10 m²/kg low down (condensing vapour and soot) to
1000 m²/kg above about 90 km, where the exhaust's water freezes into sub-micron ice. The albedo rises from
0.95 − 0.55 × the vehicle's soot to 0.98 above 40 km. Plumes are drawn for 40 minutes (low) to an hour (high).

### The trail as a polyline

A burn's parcels are the knots of a polyline. Each Gaussian spans the chord between two neighbouring knots as they
are now (centre the midpoint, axis and length the chord), so the trail bends and shears with the winds that carry
it. Its along-trail sigma is 0.35 to 0.5 of the chord (tighter while young, so it does not reach ahead of the
stage); its radius and condensed share are the means of its two ends. The newest piece of the older polyline runs from the youngest parcel to the stage, while the **young exhaust** of a
burning stage (its first 10 s of age) is drawn as Gaussian pieces between knots at **fixed ages** behind the
nozzle (`0, 0.02, 0.05, 0.1, 0.2, 0.35, 0.5, 0.75, 1, 1.5, 2, 3, 4, 5.5, 7.5, 10` s). A knot of age \(a\) sits
where exhaust of that age is: the nozzle's position at the knot's own emission time, plus the displacement that exhaust
of age \(a\) has from its nozzle, interpolated in emission time between the two parcels that bracket it (both read
from their histories at age \(a\)). Its width and condensed share come from the same two histories. Exhaust leaves at
about 3 km/s and the air stops it, so its distance behind the nozzle is a curve in age; placing the knot on a chord
between parcels as they are now would cut that curve's corner by an amount that changes with the youngest parcel's
age, and the young cone (and the engine light on it) would pulse once per parcel interval. Built this way it stays
identical across the 1–1.5 s parcel emission cycle. In `cloud_march.comp`,
a burning stage's exhaust Gaussians are clipped at the nozzle plane in closed form and lit at the centroid of the
remaining segment, preventing exhaust glow from wrapping over the hull. The cut is feathered: the optical depth is
multiplied by \( c^2 \), with \( c \) a smoothstep over the first 0.75 of the Gaussian's sigma along the ray (that sigma floored at 8 m) behind the plane, so a wide
ascent or vacuum Gaussian seen side-on has no straight wall across the sky; the sharp near-nozzle structure is drawn
by the [full-resolution plume cone](#near-the-engines-the-full-resolution-plume). When a worker plume build finishes while its
launch is already flying, it eases in over ~0.75 s; rebuilds triggered by changing "Plume growth" or dispersal keep
the previous plume drawn until the new build is ready.

**Orbital vent and train dispersion.** Starship's upper stage vents continuously throughout its orbital flight
(from SECO to the deorbit burn, and from burn end until just before entry interface), reading from the ground at
twilight as a sunlit fan of ice opening behind the ship. A steady vent from a coasting ship is a steady fan in the
ship's frame, so it is not built as parcels (hours of them for every launch) but drawn each frame, in two parts
that hand over to each other. Both are scaled by `launches.orbit_vent` (default `0.29`, 0 = off) and use the gas's
figures from `launches.json`: vented aft at `orbit_vent_m_s` = 250 m/s, spreading at `orbit_vent_spread_m_s` =
80 m/s, `orbit_vent_kg_s` = 5 kg/s.

- **The tail: Gaussians in the dust list.** `launchFillVisuals()` places 24 knots at fixed ages behind the ship,
  spaced geometrically from 1.2 s to 360 s (a ratio of about 1.28 a step, so no two neighbours differ enough in
  width to show as separate lobes). Each knot is the gas vented at that age, coasted ballistically to now and
  placed relative to the ship as drawn; consecutive knots are joined by one Gaussian per chord whose cross-section
  is the mass vented between them and whose radius is 2.6 m plus the spread times the age. The tail fades in
  between about 2 and 7 s of age, where the near cone ends, and out over the last 60% of the 360 s. Its Gaussians
  are clipped at a plane 24 m aft of the ship, as a burning stage's exhaust is at its nozzle, so none reaches
  forward over the hull and the near cone's narrow start reads against space; they carry no limb-brightened rim.
- **The near cone: an analytic pass at full resolution.** The first 1800 m behind the ship are too small and too
  sharp for the half-resolution dust pass, which shows them as a blob over the hull. They are drawn instead by
  `recordOrbitalFx()` (`shaders/orbital_fx.frag`, mode 0) after the sky's temporal resolve and the mesh composite:
  one screen-space quad per venting ship (at most 16). The vent is a relief port 0.18 m across on the rim of the
  ship's aft skirt (`upperFrame()` × (0, 4.42, 0.25) m), venting straight aft. Each pixel intersects its ray with a
  truncated cone from the port whose radius is 0.18 m plus 0.272 of the distance down the axis (0.85 of spread over
  speed), and integrates a Gaussian radial profile along the chord in 28 steps, plus a condensed sunlit core in the
  first few tens of metres (falling off as \( e^{-z/30\,\text{m}} \)) so the jet reads at its port even with the vent
  turned low. The light is the tail's: the same Mie ice phase function and multiple-scattering term, the same
  extinction and Earth-shadow factor, through the same tonemap. The cone writes the depth of its front surface and is
  depth-tested against the scene, so the ship's mesh cuts it cleanly, and it fades out between 650 and 1800 m as the
  tail fades in. It is purely additive (alpha 0): with an alpha it would punch a dark disc into the sunlit tail
  behind it.

The near-field positions (this vent, the plume cones and particles below, and the engine lights) are computed
relative to the eye in double precision, from the same observer position and Earth rotation as `recordMeshScene()`.
The eye's float32 ECI position has a step of about 0.5 m at orbital radius, which moved a close-up vent by about
10 px from frame to frame while riding a ship at 7.3 km/s.

!!! warning "Invariant"
    The cone's ray intersection is done about the point of the ray nearest the vent port
    (\( t_\text{ref} = \mathbf{p}_0 \cdot \hat{\mathbf{d}} \)), not about the eye. A ship 420 km away with a 0.18 m
    port is beyond float32 when the quadratic is formed from the eye: the cone flickers or vanishes.

Deployed payload train members separate ahead of the venting ship via a retrograde along-track push graded linearly
by release order (`train_spread_mps`, Starship `0.7` m/s for the first member down to `0` for the last).

Old, wide parcels overlap their neighbours, so a burn's knots are **thinned by width**, continuously. A knot's
level is \( \lambda = \log_2(\sigma / 1.5\,\ell) \) (its width over its spacing \( \ell \)), limited to one level
per 4 s of age from 20 s on, at most 6: at level \( L \) only every \( 2^L \)-th knot is kept, up to every 64th
(a vacuum bell's 1-s parcels are about 150 km wide after 90 s, twenty overlapping Gaussians where one does). Over the
last 60% of each level's step, a knot the next level drops slides onto the midpoint of the two that stay (its
centre, radius and condensed share move to their means), so when it is dropped the chord through it is already the
chord that replaces it: the cross-section is kept and nothing jumps. The puffs of a ground cloud are never dropped;
each is drawn × \( 2^\lambda \) (at most 16) instead.

### Rims, jellyfish, hot staging and plume bricks

High up (above 60 km, radius over 2 km) a parcel that has swept up about its own mass of air piles gas at its rim:
a limb-brightened shell, the "jellyfish" bell. Up to 45% of its cross-section goes to the rim. Along a trail the rim
is a tube whose limb is two Gaussians beside the segment, as long as it, so neighbours join into the tube's two
edges. A lone parcel, or a trail seen end-on, gets a ring of 7 Gaussians round the line of sight.

Above ~100 km, the upper stage's exhaust spreads at 0.3× the exhaust speed (plume divergence), condenses ~3× faster
above 100–160 km, receives ×5 night sunlight above 70–130 km, and gives every Gaussian a limb-brightened rim above
90–140 km. **Streaks** fan out of the bright nucleus: \(K\) polylines (`launches.json` `upper_engines`, 6 for
Starship; 4 filaments for a single nozzle) carrying 40% of the young vacuum exhaust (up to 240 s of age), offset by
1.0–1.8× the plume radius and 0.1× wide, sharp near the ship and widening/fading after "Jellyfish streak length"
along short Catmull-Rom pieces of the trajectory curve. Each parcel shares its cross-section across the streak knots
by the overlap of its emission interval `[age, age + dt]` (with the youngest interval since the last parcel read
from the next parcel's pre-built history so streaks always reach the burning nozzle), phase-averaged over the
emission cycle so close-up streaks do not pulse at 1 Hz.

**Hot staging and plume bricks.** Vehicles with `hot_staging` (Starship, Soyuz-2, Long March 2F) emit 18
turbulent lobes around the interstage at separation (0.4–1.4 km/s outward, 250–550 m wide growing to a few km in
~30 s, orange-tinted `(1, 0.78, 0.5)`, ~2× billow contrast with a second octave, plume seeds 192–255). With
`launches.plume_bricks` enabled (default true), a launch's staging cloud (the hot-staging lobes and exhaust from
~10 s before to ~90 s after staging) is splatted into a 64³ volumetric **plume brick** (`SatelliteSimPlumeBricks.cpp`,
`shaders/plume_brick.comp`) and raymarched with WDAS cauliflower billow lobes (`launches.plume_brick_lobes`), a
smoothly warped envelope outline (0.4-brick cells, 0.05 displacement) so hot-staging clouds bulge organically, a
light march toward the Sun, and multiple scattering. A launch's lift-off cloud near the pad has a brick of its own,
with its own lobes and lighting ([below](#the-lift-off-cloud-brick)). Up to 4 bricks run per frame, prioritising
lift-off clouds near the eye, then hot-staging lobes and compact groups, preserving slot holders and cross-fading
over ~1/3 s; a staging brick wider than ~150–250 km falls back to Gaussians. Upper-stage exhaust water deposited at 80–115 km over the past 9 days also feeds the 83 km
noctilucent cloud shell (`shaders/nlc_shell.comp`); see [Noctilucent clouds](noctilucent-clouds.md).

### Colour

Each plume Gaussian's colour is the Sun's light at the parcel times its albedo:

1. The sunlight's path through the air (per-channel extinction coefficients 0.11, 0.2, 0.42 of the grey column).
2. The ozone shell's Chappuis absorption along the Sun's path (vertical optical depth 0.019 / 0.027 / 0.0016 at
   680 / 550 / 440 nm), counted once with the secant capped at 12.
3. **Ice Mie optics** (`plume_mie.glsl`, `assets/textures/plume_mie.rgba16f`, built by
   `tools/make_mie_lut.py --ice`): 12 effective radii from 0.05 to 3 µm (effective variance 0.03, 2048 angles),
   storing spectral single scattering in rows 0–11 and sphere-mean multiple-scattering colour in rows 12–23. The
   effective radius follows altitude (3 µm below 15 km, 0.8 at 35 km, 0.25 at 60 km, 0.1 at 100 km, 0.06 above
   150 km) and, inside plume bricks, the cube root of local density, modulated in patches by `launches.plume_iridescence`
   (0.55–1.8× at 1). Both plume renderers (bricks and Gaussians, `cloud_march` binding 29) use it when
   `launches.plume_mie` is on.

Both smoke and rocket plumes also take the Moon's shadow during a solar eclipse (for both sunlight and sky light).
Below 25 km the CPU adds the blue sky's light on the parcel and, where that is more than 2% of the Sun's, applies
the Earth's shadow to the Sun's part itself and passes the sky's share of the colour to the shader, which lights
that share isotropically with half the self-shadow. Above 25 km the shader draws the Earth's shadow per pixel (the
bell's lit edge is the terminator).

### Units

The sky and the clouds use phase functions normalised to a mean of 1 (4π per steradian); `dustCloudsCS`'s phases
are per steradian. The CPU therefore multiplies a plume's light by 4π by day. At night it uses 10, because the
night exposure is not physical: a sunlit plume against the dark sky would otherwise read far dimmer than it is
(the same reason as the Kessler dust). `nightBoost` blends the two by the Sun's height.

### Budget

Candidates are ranked by cross-section over range squared, raised by their peak optical depth. Only the drawn ones
and the first past the cut are sorted (`std::partial_sort`). The total plume room has a 384-Gaussian floor and tops
up by screen coverage until candidate cones fill `launches.plume_cover_max` screens (default 16), leaving at least
256 slots (or whatever weather requested last frame) for weather. A phone and the Lite preset draw the same parcels as at
most 384 round pieces instead ([The phone's picture](phone.md#plumes-and-flames)).

**Eased priority fading.** Near the cut, Gaussians fade by **eased priority** rather than rank so pieces of a trail
or bell do not pop in and out as other candidates appear:

- **Each launch keeps a share.** Every launch drawing plumes is reserved its strongest
  \( R = \min(48, \text{room} / (2\,n_{launches})) \) Gaussians, drawn whatever their rank. That launch's reserved
  share fades between the priorities at ranks \( R_e - 8 \) and \( R_e \) (eased in log space 6% per frame, with
  nothing held past \( R_e + 16 \)), and \( R_e \) itself eases by a quarter of a rank a frame (snapping only when it
  must halve).
- **Global cut.** Near the global limit, Gaussians fade against an eased cut priority moving toward `kPlumeCutHeadroom`
  (40) ranks above the count limit (never below the hard cut); entries faded to 0 are omitted from upload.
- **Young vacuum hold.** The young vacuum exhaust's priority hold (`Cand::jellyW`) fades smoothly over the last 30 s
  of the streak window (`kJellyHoldFadeS`) and over 100–110 km altitude. Candidates below a quarter of last frame's
  cut and of their launch's weakest reserved priority skip CPU colour and rim evaluation.

## Shading in `dustCloudsCS`

For each plume Gaussian the shader integrates its optical depth along the ray in closed form (an erf), as for the
Kessler dust. Plumes are real clouds: their optical depths are summed, their light per unit optical depth
averaged, and the composite is \( 1 - e^{-\tau} \). They are composited **through** the volumetric clouds by depth
([below](#compositing-through-the-clouds)), and lit by the clouds' shadows and sky light.

The list is culled three ways, none of which changes the image by more than a bound far under one display level:

- **Per tile** (`cullDustForTile()`): each 16×16-texel workgroup tests every Gaussian's view cone once against the
  tile's own cone and keeps a bit mask in list order, so the sums run in the same order as a full scan and give the
  same result. Each Gaussian also carries a mask of the engine lights that can reach it.
- **Per texel, the faint skip**: a plume whose optical depth at the texel is below \(10^{-5}\) and whose light is
  below \(2 \times 10^{-7}\) of white at the frame's sky exposure (word 2 of the dust buffer's header) is skipped
  before its lighting. Summed over the whole list that is at most 1% dimming and \(2 \times 10^{-4}\) of white.
- **On the CPU** (`dustCullInsignificant()`): plume Gaussians whose summed worst-case bounds stay under
  \(2 \times 10^{-4}\) of white and 1% dimming are not uploaded at all. Old, wide, Earth-shadowed exhaust is the
  typical case: in a droneship view 160 of 390 Gaussians covered every texel while adding about \(10^{-6}\) of white.

Knockout bits 16777216 (tile cull and faint skip off) and 33554432 (CPU cull off) are their A/Bs.

- **The eye inside a Gaussian.** Its optical depth thins from a Mahalanobis radius of 3 to 1.5 sigma, down to 10%,
  so the exhaust round a stage the camera follows is structure in front, not a fog the camera is in.
- **Billows, aloft.** Above about 12 km each Gaussian is modulated by the clouds' baked Perlin-Worley
  (`cloudNoiseTex.r`) at the ray's closest approach, read in the parcel's own frame: its offset from the centre in
  Earth-fixed axes, in units of its width. The pattern rides with the parcel, stretches as it spreads, and does not
  rescale as the camera moves round it. Each parcel is seeded (`ib.w` = 4 × seed + a fraction). The mean is
  divided out (`kPlumeNoiseMean` 0.70), so the trail's brightness is unchanged on average. Gaussians fainter than
  τ = 0.01 skip the noise.
- **Billows, low down.** Below 3 to 12 km the billows come from one field shared by every Gaussian there, read in
  ECEF relative to the terrain detail's integer-anchored 2048-m cell (cells of 2048/3 and 2048/9 m, whole numbers
  of texture periods per anchor cell), so overlapping puffs form one lumpy mass and the field stays with the air.
  The faint tails are cut (τ × smoothstep(0.02, 0.35, τ)) for crisp, cauliflower edges. The field's change toward
  the Sun (one more fetch 70 m sunward) lights lobes facing the Sun and darkens those behind them; its density
  darkens the mass against the engine lights.
- **Self-shadow.** Every Gaussian with τ > 0.01 takes its own optical depth toward the Sun, in closed form, from
  where its light comes from: the closest approach moved toward the eye by up to 1.5 sigma as the ray's optical
  depth grows (a thick puff is seen by its near surface). A floor of 0.4 (0.25 low down) stands for multiple
  scattering.
- **Lit by the clouds.** Below 16 km a plume Gaussian with \( \tau > 0.01 \) takes the Sun through the clouds'
  shadow (the [Sun transmittance volume](clouds/march.md#the-suns-shadow-beyond-the-light-march), `cv2StvT()`, at
  its lit point), its sky light through the cloud above it (the deck's diffuse transmission \( T_d \),
  `cv2VtUpCell()` / `cv2VtUpH()`), and the sunlight that deck scatters down,
  \( 2\mu\,\big((\tfrac12 + \tfrac34\mu)\,T_d - T_{sun}\big) \) with \( \mu \) the Sun's cosine, isotropically. A
  plume or ground cloud under an overcast is therefore lit as the clouds round it are, not as under a clear sky.
  Tornado funnels are lit on the CPU through their storm's column instead.
- **Phase and multiple scattering.** With `launches.plume_mie` on, single scattering and the sphere-mean
  multiple-scattering colour come from `plume_mie.rgba16f` (ice Mie optics); otherwise single scattering uses
  0.45 HG(g 0.8) + 0.55 isotropic. The Sun's and the sky's multiple scattering is that of the **stack** of
  Gaussians along the ray, \( \tau\,m(\tau) \) with \( m(x) = 0.075\,(1 - e^{-0.6x}) + 0.17\,(1 - e^{-0.25x^2}) \):
  each Gaussian takes its share \( x_b\,m(x_b) - x_a\,m(x_a) \), where the running optical depth goes from
  \( x_a \) to \( x_b \) across it. The second term brings an optically thick sunlit steam cloud to about albedo / π.
  Taken per Gaussian instead, a trail or smoke pall made of hundreds of thin pieces would lose most of its light.
  The engine lights use only the first term, per Gaussian.

!!! warning "Invariant"
    A half-res texel with no cloud of its own but a plume or flame carries that light's distance in the cloud
    target's alpha, **flagged** in the half float's lowest mantissa bit (`cloudAlphaFlag` /
    `cloudAlphaIsEmit`, `shaders/include/cloud_occlusion.glsl`). Its opacity is the plume's, which `dustCloudsCS`
    has already lit by the engine lights. Any pass that treats the alpha as "a cloud is here" must skip flagged
    texels, or it lights the exhaust a second time (`lightning.frag`'s engine-light mode and the sea's reflection
    do).

The flag also marks lift-off smoke in front of a cloud. Where a plume brick's smoke lies in front of a cloud and is
over 35% opaque, within 20 km and nearer than 0.7 of the cloud's mean distance (`brickFront` in `cloud_march.comp`),
the texel carries the flag, and within 3 km its distance is pulled to the smoke's own (the meshes are depth-tested
against it, so the launch tower behind the smoke stays hidden by it rather than by a split kilometres out among the
far clouds). The brick has already lit the smoke by the engine; unflagged, the engine-light pass would light it a
second time as cloud, white wherever a far cloud stood behind it. Thinner smoke carries no flag, because the flag
also drops the engine light on the cloud behind, and thin smoke over a lit cloud would show a grey fringe; by night
it also keeps the cloud's distance, so its edge over a lit cloud has no bright outline.

With full-resolution clouds, `cloud_v2_combine.comp` rebuilds each pixel's distance and flag from the full-resolution
cloud. A pixel can hold a thin far-cloud wisp that its half-resolution texel did not see (that texel is flagged, its
distance the plumes'). Such a pixel keeps the half-resolution texel's flag under the same rule (`emitKeep`: smoke over
35% opaque, within 20 km, nearer than 0.7 of the cloud). Without it the engine-light pass would take the pixel for a
cloud a few hundred metres past the smoke, beside the burning engine, and light it by the smoke's whole opacity:
bright 1-3 px dashes along the far cloud's streaks behind the smoke, crawling as the eye moves.

### Compositing through the clouds

The volumetric cloud march records each ray's **opacity profile** (`cv2Profile`, one entry per 2×2 block of the
cloud grid): the cloud's first contact, its half-opacity point and its last contact, as log-distance codes, and its
transmittance. It is written before the fog and dust march, so fog is not in it. The composite scales the profile to
the resolved cloud's opacity and splits every Gaussian's optical depth and light over its four depth segments
(`dustSegW()`: three erfs, skipped where the ray meets no cloud). It then composites front to back: in each segment
the cloud's light there (its share of the resolved radiance), dimmed by the plumes in front and half the segment's
own; and the plumes' light, dimmed by the cloud in front of each Gaussian's own closest approach (linear to the
half-opacity point, then an exponential approach to the last contact). Emissive light (flames, the lit exhaust,
fireball trails) is dimmed by the cloud in front of it the same way. A plume inside a cloud, or a funnel in a rain
shaft, is therefore hidden by the part of the cloud in front of it and covers the part behind. A texel with no
profile this frame uses the cloud's mean distance × (0.85, 1, 1.15) as its three depths.

Whatever lies behind a plume is dimmed by \( e^{-\tau} + 0.85\,a\,(1 - e^{-\tau}) \) with \( a \) its albedo: a clean
plume scatters the sky's light back and barely dims the sky, a sooty one silhouettes against it. The plumes'
distance, used for the air split and the mesh test below, is weighted by their light, not their optical depth, so a
bright exhaust beside a stage is not pushed behind a dim, thick cloud kilometres away.

A Gaussian the eye is inside thins (above), except a tornado's: within about a kilometre of a funnel the eye is
inside its wide base and debris Gaussians, which must stay opaque.

A burning stage sits inside its own exhaust, whose light-weighted distance is about the hull's. `sat_sky.frag`
therefore composites the cloud texel over a mesh pixel with a soft depth test: fully when nearer than the mesh,
not at all past 1.25 × its distance + 20 m.

### Under the sky TAA

The [sky TAA](atmosphere-and-sky.md#sky-taa) reprojects a static world, and meshes and the exhaust have no motion
vectors. `sat_sky.frag -DSKY_TAA` marks a mesh pixel, and a composite texel lit only by plume or flame Gaussians
(the flagged alpha above), in the TAA input's alpha (0.875). The resolve (`sky_taa.comp`) stores their depth
negated, so the next frame knows where they were (`taa_depth_restore.frag` takes the absolute value), and wherever
the 3×3 neighbourhood or the history's 2×2 holds one it clips the history and depth-tests it even when the view is
still. A rocket descending past the camera leaves no trail or translucent ghost.

The half-resolution composite meets a mesh per texel: a half-res texel is clamped to a mesh when any pixel of it, or
the one-pixel ring round it, is mesh; a mesh pixel tests each of its four texels' composite distance against its
own; the engine-light pass lights cloud or fog on a mesh pixel only in front of the mesh; and a resolved cloud whose
distance is past the texel's surface is dropped. A catch tower's open lattice therefore shows the fog in front of it
and the cloud behind it with no half-res staircase along its members (details on
[Satellite meshes](satellite-meshes.md)).

## Ground clouds

`buildParcels()` adds parcels that start on the ground (`Parcel::ground` 1 and 2). Landing clouds are drawn by the
low-altitude path above as lumpy, self-shadowed masses; the lift-off cloud near its pad is a
[plume brick](#the-lift-off-cloud-brick) of its own.

**Lift-off.** While the stack is within \( h_{imp} = 60\,(\dot m / 1000)^{0.4} \) m of the pad (about 200 m for
Super Heavy, 90 m for Falcon 9, at least 3 s, at most 20 s), every 0.75 s six puffs of exhaust and deluge steam
leave the pad as **wall jets** (`launch::makeWallJetPuff()`), spread over the step so they do not beat. Four of
them carry 80% of the mass out of the flame diverter: on a Starship pad (which sprays water up through its steel
deflector) out of the diverter's two ends, alternately along \( +u \) and \( -u \) of the pad's axis; on other pads
out of the flame trench's mouth 60 m behind the pad, along \( -u \). Each leaves in a fan of up to ±35°, denser on its
axis. The other two puffs carry 20% and go out all round. The mass per step is the stage's flow × 0.75 s × 1.3
(deluge) or 0.9, scaled by \( (1 - h/h_{imp})^{1.5} \) with a floor of 0.15.

A lone puff in still air would take in its own mass of air at once and stop within metres; the puffs of a jet push
each other along. A wall-jet puff's distance from the pad grows as
\( \dot r = K / \max(r, r_0) \,/\, (1 + (t / 14\ \text{s})^2) \), so the front goes as \( r^2 \approx r_0^2 + 2Kt \)
(about 300 m in 10 s for a Super Heavy) and rolls up as it slows. \( K_0 = 4500 \sqrt{\dot m / 20000} \) m²/s, scaled
by \( 0.35 + 0.65\,(1 - h/h_{imp})^{1.5} \) as the stack climbs, and by a hashed 0.55–1.3 for a diverter puff (0.16–0.38
for an all-round one). A puff starts 7 m wide, 20 m (Starship) or 12 m out, widens by 0.2 × "Plume growth" per metre
travelled plus Richardson growth, rises at up to 4 m/s, and drifts with the pad's ground wind. Its steam evaporates
with an e-folding time of 45 s (60 s out of a trench), so the pad shows again after about a minute and is clear by
two.

The exhaust that reaches the pad belongs to this cloud. While the nozzle is within 0.5 to 2 \( h_{imp} \) of the
mount, up to 97% of the booster's ascent exhaust is taken off the trail, so it does not also hang over the pad at the
nozzle's height as a smooth dome that veils the lift-off cloud.

**Landings.** In a landing burn's last stretch, while the stage is within \( 80\,(\dot m / 1000)^{0.4} \) m of the
ground, three parcels every 0.5 s spread from under it. What they are depends on the surface (`boosterLandingAt()`
gives the recovery and the touchdown point):

| Surface | Look | Life |
|---|---|---|
| A pad (a tower catch) or landing zone | steam and exhaust, grey-white | 5 min |
| Bare land (DEM over 1 m, not water) | tan dust (tint 1, 0.84, 0.64; albedo 0.6) | 8 min |
| Open sea | white spray (κ 14) | about 90 s |
| A landing ship's deck | a thin, low exhaust skirt deflected by the steel deck | under a minute |

A landing burn's trail is drawn at half the ascent trail's cross-section (one deeply throttled engine, no deluge).

### The lift-off cloud brick

With `launches.plume_bricks` on, the lift-off puffs are splatted into a plume brick of their own (`Cand::kind` 3,
its own brick key per launch) while the eye is within 14 km of the pad; beyond 20 km the Gaussian list draws them,
blended in between. The brick's box is cut at the pad's ground (half of each puff's 3-sigma extent lies under it, and the 64
voxels of height with it), and it hands back to the list as its half extent grows from 1.8 to 3 km. Its reference
extinction is the harmonic mean of the puffs' peaks, so the small fresh puffs at the pad set it rather than the large
old ones.

- **Lobes** (`groundLobes()` in `shaders/plume_brick.comp`): three octaves of fixed size, periods 280, 125 and 52 m
  (the finest only within 3 km of the eye and fading out between 20 and 40 s of age). They do not scale with the
  puffs' growing size, which would make them zoom. A two-phase flow map (a 1.8-s cycle, the two phases cross-faded,
  each moved to a fresh part of the field every cycle) carries them along the jet: radial speed \( K / r \), capped
  at 40 m/s, plus a rise, with \( K \) easing off after 8 s. The lobes churn outward without stretching, and ride the
  same ground wind as the puffs.
- **Steps.** 96 march steps at lift-off, easing to 36 between 10 and 40 s of age, when the cloud is soft and thin
  and often round the eye; at 96 steps a minute-old cloud costs about 5 ms.
- **Light.** The Sun through the brick's shadow atlas (lobes and all), as single scattering plus an isotropic
  diffusion term for the deeper light (a thick sunlit face reads as a white wall, about \( 1/\pi \)); the sunlit
  ground's bounce on the shaded side (0.085 × the sine of the Sun's elevation, weaker higher up); its own sky light,
  less in the crevices and near the ground under it; and the burning engine's light. The engine light is the strongest one on the
  brick from the engine-light list (with last frame's eye adaptation), taken through the mass between it and each
  sample: two short steps through the lobes, then five through the smooth extinction, stored in the shadow atlas's
  second channel. Without the lobes' own shade the night cloud is one flat white shape.
- **No sky give-back.** The brick hands the composite no background light (`outT.g` = 0): given the 0.85 that thin
  high exhaust passes back, an opaque cloud would show the horizon through it like a pane of glass.

The full-resolution pass that draws the flame in the diverter's mouth runs after the cloud composite, so it dims its
flame and sparks by the bricks' optical depth in front of them (`brickThrough()` in `shaders/orbital_fx.frag`: the
brick march's optical depth, counted fully past 1.3 × its mean distance).

## Flames

A burning stage's flame comes out of its model's engines. `engineGeomOf()` reads the exit plane, the radius the
nozzle exits span and the body length from the model's components named `engines*`, `upper_nozzle*` and
`side_nozzle*` (cones or profiles), and caches them per type. The flame is a chain of three emissive Gaussians along
the stage's axis behind the exits:

| | Length (exit diameters) | Width (exit radii) | Share of the light |
|---|---|---|---|
| core | 1.2 | 0.75 | 50% |
| flame | 3.5 | 1.1 | 32% |
| tail | 9 | 1.8 | 18% |

All lengthen by (1 + 2.5 k) and widen by (1 + 2 k) as the air thins, k = smoothstep(20 km, 90 km, altitude). Each
is centred far enough behind the exit that its forward tail stays inside the bell. The core is white-hot; the tail
takes the exhaust's colour.

**Point and resolved flame.** The flame's light comes from its magnitude seen from 100 km (`flame1_mag_100km` /
`flame2_mag_100km` in `data/launches.json`; landing burns +1.5 mag, boostback and entry +0.7), scaled by
`launches.rocket_gain`. Unresolved, its Gaussians carry the on-screen energy of a point of that magnitude. As the
core grows from 1.5 to 8 px wide they blend geometrically to a surface brightness in the sky's own units
(π × radiance per unit solar irradiance) × `kFlameCore` (30 by day, 0.18 of that at night, where the exposure is
about 5.5 times the day's). Resolved and seen along its axis, a Gaussian's surface brightness is held at its
side-on value, and from the exhaust side within about 40° of the axis it thins to 15%, so the lit nozzles show
through. A Gaussian the eye is inside fades out (Mahalanobis 3 to 1.5 sigma).

The point sprite (bloom, glare) sits 0.08 exit diameters behind the exit plane, on the engine cluster. Once the
flame resolves its brightness stops following \( 1/r^2 \): it is held as if the flame were 4 px long, then cut to
30% as the flame grows from 4 to 30 px, and above an effectFlare of 14 (just past the glare threshold) blended
geometrically toward 14. A glare remains at every scale; the flame's Gaussians and the lit nozzles carry the rest.

**The lit exhaust.** At night a fourth Gaussian stands two of its lengths behind the engines: the exhaust lit by the
flame, 12 exit diameters across low down growing to 330 aloft, 0.12 of the flame's light, fading out as the eye
comes within 2-6 of its lengths.

**Nozzle glow.** While a stage burns, the inside of every bell glows in `sat_mesh.frag`: materials whose
`lattice.w` is 1 (the rocket models' `soot` preset, the bells' inner material) take an emission from orange at the
lip to white-hot up toward the throat, passed as `SatOrbitElems::engineGlow` in the fraction of
`GpuMeshInstance::earthShC.w`. Each channel is capped at what displays as orange (lip) to yellow-white (throat) at
the frame's exposure, so the glow keeps its colour at night. The bells are render-only, so they seed no bloom or
glare.

**Entry plasma.** Starship's ship, the crew capsules and Dream Chaser glow where the entry heating is, through one
emitter: a thin **shock layer** on the windward face (a capsule's heat shield, of radius `heat_shield_r_m`; the
belly of the ship and of Dream Chaser, along the middle of the body), a short hot wake just behind the body (0.12 of
the layer's brightness) and the glowing path wake of the last seconds (0.15). It is never at the model's origin,
which for the ship is the aft end at the engines. Its colour runs from orange to a violet-pink as the speed rises
toward 7.5 km/s. Unresolved, each Gaussian carries the on-screen energy of the point it stands for; as it resolves
(1.5 to 8 px) it becomes a surface brightness, about 4 times a sunlit white face at peak heating, held at its
face-on value from any view and capped at 2.0 of displayed light (times the sky exposure, so the same cap holds by
night). The plasma lights its own hull through physical [mesh local lights](satellite-meshes.md), neither lifted at
night nor adapted: three under the ship's belly, two under Dream Chaser's, one ahead of a capsule's shield. Its
light on the clouds below is placed at the layer too. Booster entry burns are engine burns and stay at the engines.

**A coasting stage.** A sunlit stage that is not burning is a point at the middle of the stage (magnitude 3 at
1000 km for a booster, 3.8 for an upper stage) that fades out as its mesh grows from 2 to 8 px. A landed booster
is scenery: no point.

### Near the engines: the full-resolution plume

Close up, the first few hundred metres of a burning stage's exhaust hold structure the half-resolution Gaussians
cannot: shock diamonds, a barrel shock, the edge of a vacuum expansion. `recordOrbitalFx()` draws it in the same
full-resolution pass as the [orbital vent's near cone](#the-trail-as-a-polyline), after the sky TAA and the mesh
composite, for every burning stage within 50 km of the eye (at most 16, `kMaxOrbitalPlumes`). `launchFillVisuals()`
writes one `GpuOrbitalPlume` (128 B) per stage into `orbitalFxBuf`.

**The cone (mode 2).** One screen-space quad per stage. Each pixel intersects its ray with an envelope cone about
the exit plane (the same origin shift as the vent's cone) and integrates an analytic emission model in 32 steps.
The air pressure \( p = e^{-h / 7200\ \text{m}} \) and the altitude choose the regime, blended smoothly (\( D \) is the
diameter the engine exits span):

| Regime | Half-angle (tan) | Look |
|---|---|---|
| Sea level and the low troposphere | 0.075 | a collimated core with a train of crossed shock diamonds 1.35 \( D \) apart |
| High altitude (about 68 km) | 0.44 | an under-expanded barrel shock, hollow inside, with a primary and secondary Mach disc |
| Vacuum (above about 180 km) | 0.90 | a wide Prandtl-Meyer expansion bell with 3- or 4-fold filaments where the nozzles' plumes meet |

The cone is \( D\,(12 + 24\,k_{mid} - 5\,k_{vac}) \) long (35 to 380 m), the weights \( k \) blending in over 6-75 km and 75-180 km. Its colour
follows the vehicle's `soot`: methalox has a blue-white core with a peach-rose shear layer low down and cyan-violet
in vacuum; kerolox is gold and amber. Its strength is 0.68 × the burn (landing 0.72, boostback and entry 0.85) ×
the stage (upper 0.88) × "Flame brightness", divided by the frame's exposure (at least 0.25) on the CPU and multiplied
by it again in the shader. The cone therefore keeps its colour and contrast through the tonemap by day, at twilight
and in orbit instead of clipping to white. It fades out from 32 to 50 km, thins to 14% seen straight along its axis,
and is purely additive; it writes its front depth and is depth-tested against the meshes. Near the pad (a booster
within about 300 m of it, or a landing within 260 m of the ground) it is cut at the ground plane and adds a stagnation
glow where the jet hits the pad.

!!! warning "Invariant"
    When the ray is steeper than the cone's wall, `intersectTruncatedCone()` picks the forward nappe by the
    apex-relative coordinate being \( \geq 0 \), not by comparing with the base. Looking straight up into the
    nozzles from inside the cone otherwise clips a dark disc out of the plume.

**The particles (mode 3).** 800 GPU-procedural instances per stage (`kPlumeParticlesPerStage`), drawn as small
motion-stretched quads with no buffer of their own: positions are hashed from the instance and the time.

- 512 shear-layer wisps and sparks along the plume's boundary and the nozzle skirt, cycling over 0.2 to 0.7 s lives.
  They soften the cone's silhouette and the hand-over to the Gaussians; in vacuum the sparks become fine ice
  filaments.
- 160 flame jets out of both ends of the pad's flame diverter, in a fan of about ±22°, ending within about 100 m.
- 128 ballistic sparks and embers thrown along the diverter's lanes and round the pad.

The last two families draw only near the pad. The smoke the flame turns into is the
[lift-off cloud brick](#the-lift-off-cloud-brick), and the flame and sparks are dimmed by that smoke in front of them.

**Hand-over to the Gaussians.** While a stage has a cone, its three flame Gaussians fade to 6% as their core grows
from 1.5 to 6 px wide. Within 1.5 to 6 km of the nozzle the youngest exhaust Gaussians ease in with age (from 0.02 s
to 0.10 s low down, to 0.55 s in vacuum), so a blurry Gaussian never washes out the shock structure at the nozzle.

!!! warning "Invariant"
    `orbitalFxBuf` is mirrored, one copy per frame in flight (`createMirrored()`). Its positions are relative to
    the eye; as one host-visible buffer it is overwritten while the previous frame still draws, and the flame slides
    off the engines whenever the observer moves round the rocket. A paused or still view cannot show the fault.

## Engine and flood light

At night a burning engine lights everything around it. Every burn counts (ascent, boostback, entry, landing), as
does a returning ship's entry glow, each landing ship's deck floodlights, and meteors. Launch pads at night do **not**
register engine lights in the air, cloud or fog: pad floods and beacons are point sprites (`launchFillPadLights()`),
the pad apron is lit in `sat_sky.frag`, and tower and mount meshes receive floods as mesh local lights within 6 km.

**Sources.** `engineLightAdd()` registers a point light. Its intensity in suns × m² (the irradiance at 1 m, in units
of the Sun's) comes from the flame's magnitude at 100 km through `flameIntensitySunsM2()` (magnitude 0 = 2.54e-6
lux, the Sun 1.27e5 lux): a Super Heavy at −6 is about 6e6 cd, which gives a cloud base 3 km up about 0.7 lux,
roughly three full Moons. The flame's light sits 0.4 of the flame's length behind the exits, with a soft core
radius \( r_0 \) of half that length (at least 25 m). Its colour is the flame's pushed 85% toward deep orange (deeper
for sooty fuels). A landing ship's deck floods count as 0.3 suns × m², 15 m over the deck.

**Night lift.** By day the lights are physical, so nothing shows. At night they are raised by the same factor as the
Moon's light, `moonGain` / 2e-6, about 2600: the night exposure is not physical. Each light's reach is where a white
cloud it lights falls to 2e-3 of white on screen (at most 300 km). At most 32 lights a frame (`kMaxEngineLights`),
those whose lit region is nearest the eye first. They are written into the dust buffer's tail, after its 2048
Gaussians, with the count in its header (`engineLightsFlush()`).

**Eye adaptation.** The night lift is right for an eye adapted to moonlight. Close to a rocket the eye stands in far
more: 300 m from a Super Heavy it is about 260 full Moons. The adaptation \( A = (1 + R/2)^{-0.75} \), with \( R \)
the illuminance at the eye from all the lights in full Moons, scales the night lift and nothing else: with \( d \)
the daylight weight (0 at night, 1 by day, by the Sun's height) and \( n \approx 2600 \) the night lift,
`engineLightsFlush()` scales every light's intensity by

\[ \frac{d + (1 - d)\,n\,A}{\max\big(d + (1 - d)\,n,\ 1\big)} \]

and its reach by the square root of that. By day it is 1, as the lights there are physical. At twilight the night
share of the lift, \( (1 - d)\,n \), is still hundreds and is adapted as at night; blending the factor itself toward
1 by \( d \) would floor it at \( d \) and leave a twilight lift-off many times brighter than one at full night. It
eases toward darker in about 0.3 s and back in about 2 s. A cut snaps it: a sim-time jump of more than 2 s, the camera
moving more than max(300 m, a fifth of the distance to the nearest light) in one frame, or a Go-to flight in progress. Measured: × 0.04 at 310 m, × 0.11 at
1.5 km, about × 0.5 from 2.5 km of a lift-off, about 1 from 10 km or orbit. The flame's own Gaussians, its point and
the nozzle glow are not adapted.

### On clouds, ground and haze: `lightning.frag` mode 2

One full-screen triangle drawn after the sky TAA, screen-blended, whenever there are lights (it shares the
lightning pipeline; set 0 binding 4 is the half-res scene depth, 5 the dust buffer, 6 the mesh distance). For each
light:

- **Clouds and fog.** The cloud composite's opacity from a 3×3 tent of the half-res transmittance, and its distance
  from an opacity-weighted [1 2 1] tent over the 3×3 texels, so a strongly lit deck's outline and gaps are smooth
  rather than half-res steps. With `launches.engine_light_volume` on (default 1), up to six engine lights hold
  slots in the lightning flashes' **light volume** (`cloud_v2_flashvol.comp`, 32×32 directions × 16 distances to
  24 km; flashes take slots first out of the 16 shared slots). The volume measures the cloud optical depth between
  the light and the lit point (read 200 m short of the lit point with cubic B-spline directional blending, pixel
  opacity for the lit point's own cloud, and `clouds_v2.ms_side_escape` for the diffuse slab): a cloud of a few
  optical depths passes most light and goes dark past ~10, preventing a rocket inside a deck from blowing out the
  clouds behind it. A moving light pre-bakes its next volume ahead (100–600 m along its path) and blends by travel; a
  standing light re-bakes on cloud drift and fades over 0.3 s. Lights without a volume slot (more than six, beyond
  24 km from the cloud layer, or on Potato/Planetarium) fall back to distance alone:
  \( 0.85 \times \text{opacity}^{1.5} / (r^2 + r_0^2) \), × 0.35 on the far side of the cloud. Flagged plume texels
  are skipped.
- **Ground and sea.** Albedo 0.15 × the cosine to the light, behind the clouds' transmittance, not on the rocket's
  own hull (a cylinder up the nose axis) and not on mesh pixels (those are lit in `sat_mesh.frag`).
- **Haze.** Single scattering by air and low haze (scale heights 8 km and 1.5 km) at the light's height, integrated
  in closed form along the ray (the integral of \( 1/(d^2 + s^2) \) is an arctangent), ending at the ground or, in
  the cloud's share of the pixel, at the cloud, and attenuated by the same light volume when active. The light's own
  extent softens the 1/d core in quadrature (\( d^2 + 0.12\,r_0^2 \)), a glow concentrated on the light with no
  flat disc.
- Each term fades over the outer 40% of the light's reach, so its edge is never a circle.

### On the exhaust

`dustCloudsCS` adds each light's irradiance on every plume Gaussian, × its albedo, with the isotropic phase and
the thin multiple-scattering term. The inverse square is averaged over the Gaussian's depth along the ray
(\( I / (r^2 + 1/q + r_0^2) \), \( 1/q \) its variance along the ray), and the light is self-shadowed through the
Gaussian's own mass between it and the engine (closed form, floor 0.25), so the side of a thick column facing the
flame glows and the rest takes about a quarter. The low billows darken the mass against the light.

### On meshes

`meshLightAdd()` registers a mesh light: each engine light adds one (from just behind the nozzles, 0.12 of the
flame's length, above the deck it is landing on), and each floodlight of a pad (about 2e4 cd, 0.16 suns × m², a
40° beam aimed at the pad's centre, within 6 km of the eye) and of a landing ship (0.1, 45°, aimed at the deck) is
its own light. `recordMeshScene()` takes last frame's list with the eye's adaptation and keeps the 8 most important
to the camera (\( I / (d^2 + 2500) \)) in `GpuMeshFrame::lightPos/lightCol/lightDir`. `sat_mesh.frag` adds each as
irradiance \( I / (r^2 + r_s^2) \) with the diffuse term and the material's specular lobe (`mesh_deferred_light.comp`
does the same for the deferred path). The diffuse term treats the light as a sphere of radius \( r_s \) clipped at
the surface's own horizon (`sphereLightCos()` in `shaders/include/sat_mesh_common.glsl`): with \( \sin\alpha \) the
sphere's angular radius, a face with \( n \cdot l \ge \sin\alpha \) takes \( n \cdot l \), and inside the penumbra it
takes \( (n \cdot l + \sin\alpha)^2 / (4 \sin\alpha) \). An engine's light reaches the hull above it at a grazing
angle; as a point it would leave a flying rocket's hull black at night, and a linear wrap would light faces turned
well away and flatten the hull into one gradient. A floodlight is soft over
the outer 10° of its beam. There are no shadow rays (cost), and the light is not in the photometric model, so it
seeds no bloom. A landing booster, a pad's tower and a droneship's deck are lit this way.

### In the sea

`sat_sky.frag` mirrors every light in the list from where it is: after the Sun glint it evaluates the sea's Beckmann
lobe with the light's direction from the sea point and its irradiance there, dimmed by the clouds the eye sees in
front of the light. A light near the eye mirrors at its true specular point, always deeper below the horizon than
the light is above it. The screen-space reflection of the cloud composite drops texels where a flame dominates and
its light cannot lie on the reflected ray. Details on [The sea](sea.md).

## Rocket, pad and ship meshes

Rockets, pads, ships and stacked payloads are drawn by the [satellite mesh renderer](satellite-meshes.md) through
reserved launch slots at the end of the launch record range, each kind past about 1.4 px on screen:

| Slots | Holds |
|---|---|
| 6 + 2 | rocket stages near the eye (`launchMeshJobs()`), the followed transient, the selection |
| 16 | launch pads (`pad_starship`, `pad_falcon`, `pad_generic`), keyed by pad and kind |
| 48 | stacked payloads still on their stage (`launchStackJobs()`) |
| 8 | landing ships and their securing robots (`launchShipJobs()`) |

Each is an explicit state (position, velocity, axis, optionally a full attitude) rewritten every frame. At staging,
`launchMeshJobs()` places the upper stage's aft end at the stack top minus the upper model top and parts the stages
smoothly (40 m/s over 5 s, fading out by SECO), while the booster flips over a 16-s causal Hann window around its
centre of mass (0.3 of its length up). Pads stand on their plateau with the Earth's rotation as velocity (omitted
under Potato, which draws no terrain relief). A landing ship rides a swell (heave, pitch and roll from three
sinusoids of about 7, 9.5 and 12.5 s, hashed per ship, scaled by the sea state at the ship, eased over 20 s; the
larger Jacklyn moves 0.6 as much), and the booster on its deck, its lights and its securing robot move with it. The
robot (`ship_robot`) drives out 75 s after touchdown at 0.6 m/s and swings its clamp arms under the booster (the
model's unfolding, 15 s).

Open lattices with members under a pixel (a catch tower from a kilometre, grid fins) use a per-pixel threshold:
ground-fixed towers step every frame while sky TAA runs so TAA averages them to their coverage, whereas moving rocket
grid fins hold a fixed threshold so they stay steady. A grid fin's cells are drawn solid at the grid's mean once a
cell is under 3 to 6 px. Meshes glare only where a reflection is a compact image of the Sun (roughness below about
0.1), so stainless steel and paint do not glare along their edges; see
[Points, bloom and glare](points-bloom-glare.md).

## Pad and ship lights at night

Pads and ships carry point lights drawn as sprites in `kFireBuf` (appended to the visible list after the satellites,
so bloom and glare treat them like any point), within 150-160 km and not behind the Earth's curve. Each light's
magnitude at 1 km plus distance and extinction gives its effectFlare, × the night factor, capped at 14 (just past
the glare threshold, so a mast's cluster reads as one soft glow; see glare clusters on
[Points, bloom and glare](points-bloom-glare.md)).

| Light | Magnitude at 1 km | Colour |
|---|---|---|
| Pad flood cluster (masts, tower levels) | −3 | white |
| Pad red beacon (tower top, masts), 0.45 s on in 1.5 | −2 | red |
| Landing zone flood | −3 | warm white |
| Ship deck flood | −2 | warm white |
| Ship red beacon, 0.33 s in 1.3 | −1.5 | red |
| Ship masthead, side (red / green) and stern lights | 0 | white, red, green |

A pad's concrete is lit by its floods in the ground pattern (`padFlood` in `sat_sky.frag`; see
[Terrain](terrain.md)): brightest toward the mount and under the masts' aim. While a landing ship is small on
screen (under about 6 to 30 px), two emissive Gaussians stand in for its floodlit deck (−4 at 1 km) and the booster
on it (−3.5); once its mesh resolves, the mesh lights take over.

## Settings

**Settings > Launches**, section GRAPHICS: ROCKETS AND EXHAUST. The compiled-in defaults hold the tuned look;
"Reset exhaust to defaults" restores them.

| UI label | settings.json key | Range | Default |
|---|---|---|---|
| Launch site graphics | `launches.pad_graphics` | on / off | on |
| Plume opacity (x) | `launches.plume_gain` | 0-5 | 0.23 |
| Plume brightness (x): × the scattered light | `launches.plume_brightness` | 0-5 | 0.25 |
| Plume width (x): same cross-section, so wider is thinner | `launches.plume_width` | 0.25-4 | 0.86 |
| Plume billows (x): the noise's contrast | `launches.plume_billows` | 0-3 | 0.99 |
| Plume growth (x): the turbulent growth and dispersal parcels are built with | `launches.plume_growth` | 0-5 | 0.43 |
| Ground clouds (x): lift-off steam, landing dust or spray | `launches.ground_cloud_gain` | 0-5 | 1 |
| Flame brightness (x) | `launches.rocket_gain` | 0-10 | 1 |
| Rocket light on clouds (x) | `launches.engine_light_gain` | 0-10 | 0.905 |
| Jellyfish streaks (0 = one per engine) | `launches.jelly_streak_count` | 0-12 | 0 |
| Jellyfish streak brightness (x) | `launches.jelly_streak_brightness` | 0-5 | 1 |
| Jellyfish streak spread (x) | `launches.jelly_streak_spread` | 0-5 | 0.95 |
| Jellyfish streak length (s) | `launches.jelly_streak_length_s` | 2-240 | 26 |
| Jellyfish streak diffusion (x) | `launches.jelly_streak_diffusion` | 0-10 | 0.59 |
| Jellyfish nucleus brightness (x) | `launches.jelly_nucleus_brightness` | 0-10 | 1.04 |
| Hot-staging cloud (x) | `launches.jelly_staging_cloud` | 0-5 | 1.90 |
| Starship orbital vent (x) | `launches.orbit_vent` | 0-4 | 0.036 |
| (no UI) plume dispersal with age, 0 = off | `launches.plume_dispersal` | ≥ 0 | 2.9 |
| (no UI) plume coverage cap (screens), 0 = 384 cap only | `launches.plume_cover_max` | ≥ 0 | 16 |
| (no UI) volumetric plume bricks (staging and lift-off clouds) | `launches.plume_bricks` | true / false | true |
| (no UI) plume brick billow lobes, 0 = smooth | `launches.plume_brick_lobes` | ≥ 0 | 1 |
| (no UI) plume Mie ice optics | `launches.plume_mie` | true / false | true |
| (no UI) plume ice radius patch modulation | `launches.plume_iridescence` | 0-4 | 1 |
| (no UI) orbital vent rim fade near the eye (without effect: the vent draws no rims) | `launches.vent_rim_lod` | true / false | true |
| (no UI) engine-light cloud volume, 0 = distance only | `launches.engine_light_volume` | 0 / 1 | 1 |
| (no UI) noctilucent clouds and fibres | `launches.nlc`, `launches.nlc_fibres` | bool, ≥ 0 | true, 1 |

Opacity, brightness, width, billows, jellyfish, vent and light sliders act at once. Growth and dispersal are built
into the parcels, so changing them rebuilds the plumes in view (keeping the old plume drawn until ready). The same
tab's LAUNCHES and THE SUN'S FURY sections are on [Launches](../simulation/launches.md#settings) and
[Kessler syndrome](../simulation/kessler.md#settings); its GRAPHICS: DEBRIS AND RE-ENTRIES section (dust, fireball
colours, small re-entries) on the latter.

## Costs and limits

Measured on an RTX 3070 Ti at 1600×900:

- A Vandenberg twilight launch's bell filling the view (320 Gaussians): `cloud_march` +0.9 ms.
- The plume billows: within 0.2 ms over three views of a launch (GPU 21.3 / 16.0 / 18.5 ms with them).
- The ground clouds: within noise at a Starship lift-off from 2.5 km.
- The lift-off cloud brick (GPU total at a pad view, against the same scene drawn by the Gaussian list): 16.6 → 16.2 ms
  at lift-off, 19.6 → 17.4 ms 8 s later, 18.0 → 18.2 ms a minute later with the eye inside the cloud.
- The Gaussian culls: `cloud_march` 8.1 → 6.6 ms in a droneship view, 4.3 → 3.4 ms at a daytime lift-off,
  3.3 → 3.0 ms following a stage at night from 300 m. Time these with no other app on the GPU.
- The engine-light pass: +0.26 ms (Starship at T+15 s under broken cumulus, 6 km from the pad); the exhaust's
  engine lighting +0.05 to +0.25 ms of cloud march.
- Compositing through the clouds' profile and lighting by the clouds: within noise to +0.2 ms of the cloud bucket
  at a launch.
- Dispersal at its default: the Twilight Starship bookmark at T+10 min costs about 8.3-9.2 ms of `cloud_march`,
  against about 7.8 ms with `launches.plume_dispersal` 0 (wider, fainter Gaussians are admitted to the budget).

Not modelled: the engine light does not know a cloud surface's orientation (the screen derivatives of the half-res
distance draw a crosshatch); a light inside a cloud does not diffuse through it as lightning does; terrain does not
shadow it; mesh local lights cast no shadows; the lit cloud's outline can show half-res texels where the light is
strong.

## Debugging

The harness (see [Harness](../development/harness.md)) has `launch next ... pad_dist_m=<m> [lead=<s>] [side=-1]`
(on the ground beside a pad), `launch landing [booster=1] [droneship=1]` and `launch droneship`, `launch pad <site>`
and `launch state`, which reports `ground_clouds`, `engine_lights`, `engine_light_gain`, `engine_light_adapt`,
`engine_light_volumes` (and bakes), `plume_high`, `dust_list` (the list's counts by kind) and `cpu_split_ms`;
`lightning light e_side= e_single= e_skin_m= e_level= e_od=` tunes or probes the engine-light volume, and
`shaders reload` also reports the composite's register count. Scripts: `tools/harness/scripts/pad_smoke.satcmd`,
`follow_visuals.satcmd`, `droneship.satcmd`. Pause time and clear the clouds (`set clouds_v2.coverage 0`) before
judging a ground cloud.

## Where in the code

- `src/simulations/Launches.cpp` / `.h`: `makeParcel()`, `makeWallJetPuff()`, `Parcel::at()`, `ParcelOpts`, `WallJetOpts`.
- `src/simulations/SatelliteSimLaunches.cpp`: `buildParcels()` (ascent, burns, ground clouds, landings),
  `engineGeomOf()`, `launchFillVisuals()` (flames, points, plumes, orbital vent, budget), `engineLightAdd()`,
  `meshLightAdd()`, `engineLightsFlush()` (adaptation, upload), `flameIntensitySunsM2()`, `launchFillPadLights()`,
  `padLightsOf()`, `launchFillShipLights()`, `shipLightsOf()`, `launchFillShipGlow()`, `shipSwell()`, `shipFrame()`,
  `launchMeshJobs()`, `launchShipJobs()`, `launchStackJobs()`.
- `src/simulations/SatelliteSimOrbitalFx.cpp`: `recordOrbitalFx()`; `shaders/orbital_fx.vert` / `.frag`,
  `shaders/include/orbital_fx.glsl` (`GpuOrbitalVent`, `GpuOrbitalPlume`): the orbital vent's near cone (mode 0), the
  near plume cone (mode 2) and its particles and the diverter's flame (mode 3), `brickThrough()`. The same pass draws
  the [collision shards](../simulation/kessler.md#collision-shards) (mode 1).
- `src/simulations/SatelliteSimPlumeBricks.cpp`, `shaders/plume_brick.comp`: the plume bricks (`groundLobes()`,
  `engineDepth()` for the lift-off cloud); the bricks' candidates and the lift-off brick's light and flow are chosen in
  `launchFillVisuals()`.
- `src/simulations/SatelliteSimNLC.cpp`, `shaders/nlc_shell.comp`: launch-fed noctilucent cloud shell.
- `shaders/include/plume_mie.glsl`, `assets/textures/plume_mie.rgba16f`, `tools/make_mie_lut.py`: ice Mie optics.
- `src/simulations/SatelliteSimLightning.cpp`, `shaders/cloud_v2_flashvol.comp`, `shaders/include/flash_volume.glsl`:
  engine-light cloud volume.
- `src/simulations/SatelliteSim.cpp`: `recordMeshScene()` (mesh local lights, lattice threshold phase).
- `shaders/cloud_march.comp`: `dustCloudsCS()`, `dustSegW()`, `cullDustForTile()` and the plume compositing at the
  end of `main()`; `shaders/cloud_v2_march.comp` writes the opacity profile (`cv2Profile`).
- `shaders/sky_taa.comp`, `shaders/taa_depth_restore.frag`: the moving-object marks under the sky TAA.
- `shaders/lightning.frag` (mode 2), `shaders/include/lightning_draw.glsl`.
- `shaders/sat_mesh.frag`, `shaders/mesh_deferred_light.comp`: local lights (`sphereLightCos()` in
  `shaders/include/sat_mesh_common.glsl`), nozzle glow, lattice threshold.
- `shaders/sat_sky.frag`: the mesh soft test, the sea's light glints and reflection filter, `padFlood`.
- `shaders/include/cloud_occlusion.glsl`: `cloudAlphaFlag()`, `cloudAlphaIsEmit()`; `shaders/cloud_v2_combine.comp`
  keeps the flag at full resolution (`emitKeep`).
