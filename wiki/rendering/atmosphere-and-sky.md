# Atmosphere and sky

`shaders/sat_sky.frag` draws one fullscreen triangle and produces the background of the frame: atmosphere,
terrain, sea, satellite meshes, clouds, Sun, Moon, Milky Way and zodiacal light, tonemapped. It is also the
**compositor**: it reads the results of every earlier pass and writes the unified depth that point sources are
tested against. This page follows `main()` in order. Terrain, sea, clouds, aurora and the Moon have their own
pages, and the Sun's disc, refraction and mirages are on [The Sun as an object](refraction.md); here they appear
only where the sky pass consumes them.

## Inputs

- **Push constant** `SatDrawPC` (exactly 128 bytes): the camera matrix, field of view, aspect, GMST, wave
  time, the Sun and Moon directions in observer ENU, and the observer's ECEF direction plus height offset.
- **`CloudParams` UBO** (binding 9): every other per-frame uniform, including the knockout mask, the sky
  render-target size, the exposure scale and the eclipse geometry.
- **Results of earlier passes:**

| Binding | From | Holds |
|---|---|---|
| 0 | `sat_flare.comp` | the 64-bin satellite sky-glow histogram |
| 10 / 11 | `cloud_march.comp` | `cloudTargetA` (cloud light, signed-km distance) / `cloudTargetB` (transmittance, ground shadow), ½ res |
| 19 | `scene_depth.comp` | `sceneDepthTex`, ½ res, metres |
| 20 | `sat_flare.comp` | the ocean-glint list |
| 21 | CPU | Reflect-beam ground spots, solar park sites, and the refraction table with the sunspots ([The Sun as an object](refraction.md)) |
| 23 | mesh lighting pass | the models' true distance, full res (`imageLoad`), read only over the Sun's disc |
| 26 | `scene_depth.comp` | `terrainFrame.x`, the eye's detailed ground height |
| 29 | `cloud_v2_far.comp` | the far cloud layer, full res (`imageLoad`, excluded from `SKY_LITE`) |
| 30 | cloud passes | the clouds' flash buffer: the Sun/night transmittance volume, the god-ray froxels, the multiple-scattering table \( \Psi \), the ground's sky-light table and the cloud cover map over the ground |
| 31 | CPU | the clouds v2 UBO (`clouds_v2.glsl` with `CV2_PARAMS_ONLY`) |
| 32 | CPU | the dust list: wildfire smoke (for the Sun's light on the ground) and, at its tail, the engine and floodlight list the sea mirrors |
| 33 / `tcSet` b4 | `sky_ap.comp` | the [aerial-perspective + limb 3D LUT](#the-aerial-perspective-volume) (`160 × 154 × 96` `RGBA16F`, `sampler3D skyApTex` in `tcSet` binding 4) |

"½ res" means half of the render-scaled extent (see [Resolution scaling](#resolution-scaling)). The
sampled-image bindings in set 0 sit at the Vulkan per-stage minimum of 16 (see
[Weak-hardware tiers](hardware-tiers.md#the-hardware-floor)), which is why the newer full-resolution inputs are
storage images read with `imageLoad` and the 3D aerial-perspective LUT sits in `tcSet` (set 1).

## The ray and the first surface

1. **View direction.** The interpolated, unnormalised ENU direction from `sat_sky.vert`. Under `SKY_TAA` it
   is offset by the frame's sub-pixel jitter through its screen derivatives, which are exact because the ray
   varies linearly across the fullscreen triangle.
2. **Eye.** `obsEffH = terrainFrame.x`, the same detailed ground every pass uses; the eye is 2 m above it.
3. **Terrain.** Below 30 km eye height, `terrain_raster.vert/.frag` rasterizes a polar grid around the
   observer as a conservative seed (`clouds.terrain_raster`, modes 1/4/5). The full-resolution terrain march
   starts from the larger of the half-res `sceneDepthTex` and the pixel's raster seed (mode 5 evaluates one
   clipmap/erosion tap plus one secant refinement step at the raster hit; see [Terrain](terrain.md)); a ray
   that misses falls through to the sea-level sphere and the water test (see [The sea](sea.md)).

Satellite, station and rocket models are not surfaces of this pass: they are drawn, lit and composited over its
result by their own [deferred pipeline](satellite-meshes.md#rendering-the-scene-meshes), which reads the air in
front of a model from this pass's aerial-perspective volume. The sky reads the models' distance only over the Sun's
disc ([Sun disc, glare and corona](#sun-disc-glare-and-corona)).

## Reading the clouds

The half-resolution cloud targets are read **before** the atmosphere loop, because the loop needs to know where
the cloud is. The cloud pipeline itself is on [The cloud march](clouds/march.md) and
[Temporal resolve and the far layer](clouds/temporal.md).

**Upsampling.** A bilinear tap at the pixel's UV. The clouds' temporal resolve already anti-aliases their
silhouettes, so nothing is blurred. Where a **surface** edge crosses the half-res grid, the colour is re-averaged
joint-bilaterally over the 5 × 5 scene-depth texels around the pixel, each read at its own centre:

\[
w_k = \exp\!\left(-0.9\,|\Delta_k|^2\right)\,\exp\!\left(-s\,\left|\ln d_k - \ln t_\text{surface}\right|\right)
\]

with \(\Delta_k\) the texel's offset from the pixel in depth texels, \(d_k\) its half-res scene depth and \(s\) the
depth sharpness. A ridge against cloud then keeps the full-resolution silhouette instead of half-res stair-steps.
The filter engages when the log depth range over the 2 × 2 texels, or the pixel's own surface beyond all four,
exceeds a threshold. The second test matters because the depth passes count a near miss of a crest as a hit: the
half-res depth stands about a texel proud of the true silhouette, and the sky pixels just above a ridge would show
clear sky through the cloud behind it.

A sky texel's depth is the ray's exit from the 20 km cloud shell (the value the clouds' resolve uses), not the
"no surface" sentinel, whose logarithm is 69: against a horizon 50 to 150 km away the sentinel locks the clouds to
depth-texel blocks along the skyline. The filter also relaxes with the distance of the nearest of the four texels,
from 25 to 90 km: the threshold goes from 0.15 to 0.85, \(s\) from 6 to 2.2, and the result is blended up to
half-way back to the bilinear tap. A mountain 5 km away keeps its sharp edge; rain and haze along a city-lit horizon
stay smooth.

**Far cloud layer.** Above `far_layer_from_km` (600 km) of eye altitude, when the share reaches
`far_layer_min_blend` (0.004), `cloud_v2_far.comp` runs and `sat_sky.frag` composites `cloudFarImg` with a
4-tap bilinear `imageLoad` (excluded from `SKY_LITE`). `cv2FarShareAt(baseShare, mu)` ramps the per-ray far
share smoothly toward 1.0 as `mu` drops from 0.28 to 0.10:

```glsl
cloudA.rgb += farBlend * L_far * cloudB.rgb;
cloudB.rgb *= mix(1.0, T_far, farBlend);
```

**Distances.** The target's alpha is a signed distance in **kilometres** (`include/cloud_occlusion.glsl`):
≥ 0 is an opaque cloud, < 0 the transmittance-weighted mean distance of translucent cloud.

- `tCloudOcclude` is the opaque distance (or −1) that gates the Sun and Moon discs and feeds the depth. It is
  computed **per texel** of the half-res cloud target, never from the filtered alpha: each gathered texel whose
  alpha exceeds 1 m counts as opaque, and the sample is opaque when those texels hold at least half of the
  bilinear (or joint-bilateral at surface edges) weight, at their weighted distance.
- `tAirFrontM`, the **air split**, is where the air "in front of" the cloud ends. In `cloud_v2_march.comp`,
  each lit sample is attenuated by the curved Chapman air column (`cv2AirOD` / `atmColumn`), and `tAirFrontM`
  is solved by 12-step bisection on `cv2AirOD` between the eye and the samples' mean distance so that the
  split's column transmittance equals the samples' light-weighted mean transmittance. The sky pass averages the
  four gathered texels' distances weighted by bilinear share × opacity (ignoring texels with no real distance,
  and taking the far sphere's distance for a far-layer share).
- `tCloudFrontM` is the nearest real cloud among the four texels. The city glow's split uses the air split
  `tAirFrontM` and falls back to `tCloudFrontM` only where no air split exists: a hard minimum snaps to a faint near
  wisp in one texel of four and punches dark specks into distant clouds along a lit horizon.

The distance in the alpha already accounts for plumes and regional haze shells. `cloud_march.comp` pulls it
toward the light-weighted distance of every plume in front of the cloud (a tornado, fresh
wildfire smoke, launch exhaust that no engine light reaches), by the plume's opacity there: an opaque funnel a
few km away in front of rain or haze tens of km out must not have all the horizon haze in between laid over it.
Where wildfire smoke or a plume lies **past** a cloud's first contact, `cloud_march.comp` merges `tBack` in
air-brightness space (`smokeAirSplitM`) and carries the merged distance in `DA.a` flagged in the half float's
lowest mantissa bit. Engine-lit exhaust is left out: the engine-light pass would light it a second time as
cloud. Following `cloud_march.comp`, `nlc_shell.comp`, `smoke_layer.comp` (a 128 × 128 eye-tangent-plane
regional wildfire haze map integrated in curved coordinates and split at the texel's cloud distance) and
`plume_shell.comp` (aged high-altitude launch exhaust) add their shells onto the composite targets. See
[Launch visuals](launch-visuals.md) and [Wildfires](../simulation/wildfires.md).

## The atmosphere

**Range.** From the ray's **entry** into the atmosphere (`tStart`, 0 from inside it) to
`min(atmosphere exit, tSurface)`. The atmosphere is a shell 100 km thick (`R_ATMOS`). Starting at the entry
matters from orbit, where nearly every step from the eye would fall in vacuum and the few left in the air would
undersample it.

**Two ways to integrate it.** Most pixels read the integral from the
[aerial-perspective + limb 3D LUT](#the-aerial-perspective-volume), computed once per screen tile by a compute
pass. Outside the limb grid's range, above 1000 km, or when the volume is disabled, the sky pass runs the same
integral per pixel, as described in the rest of this section.

!!! warning "Invariant: one integral in two places"
    `sky_ap.comp` duplicates the per-pixel loop of `sat_sky.frag` (the step rule, the media, the shadows, the god
    rays, the eclipse, the city glow, the airglow). The two meet at the band's edge, so any change to one must be
    made to the other, or a step appears round every horizon.

### Steps

A march whose step length is held at about \(100\,\text{km}/N_\text{min}\):

\[
N_\text{VIEW} = \operatorname{clamp}\!\left(\left\lceil \frac{t_\text{end} - t_\text{start}}{100\,\text{km} / N_\text{min}} \right\rceil,\ N_\text{min},\ N_\text{max}\right)
\]

A grazing ray therefore gets more steps than a steep one from the same altitude, instead of a coarser step.
While the count is not clamped, every step is exactly the target length and the **last step is the remainder**.
\(N_\text{VIEW}\) is a whole number that grows with the path; spreading the path evenly over it would move every
sample each time the count steps, every few degrees of elevation, and draw rings of constant elevation of 1 to 2 %
in a twilight sky, whose multiply scattered light changes about tenfold over one step's height.

Each step's densities are **integrated over the step** (`atmHalfAvg3()`, exact mean of \( e^{-h/H} \) for a
linear height across the step, splitting the step that holds the ray's lowest point), and each step's
sunlight-to-eye transmittance is **integrated over the step** as well (`atmStepAttn()` in
`shaders/include/sky_atmos.glsl`). The Sun's Rayleigh and Mie columns are evaluated at the middle of the step's
lit segment and scaled across the step by one exponential of the height difference with its exponent bounded (separate
exponentials of two heights can overflow or become 0 × infinity when the compiler reorders them, and one such sample
spreads through the volume's texture filtering as a black patch), while the camera column integrates from the step start via the
exact mean of \( e^{-h/H} \); Rayleigh averages two Gauss-Legendre nodes weighted by density, and Mie takes the
median of its own column along the step. Steps where the Sun transmittance varies little, invisible steps, and
rays from above the atmosphere keep the one-point evaluation. The two forms **cross-fade** over a spread of the
Sun's exponent across the step of 0.3 to 0.7: they differ by a few per cent in a twilight sky, and a hard switch
would draw a ring where a step's spread crosses the threshold. The stretch of a
step in front of the clouds is always integrated and evaluates multiple scattering \(\Psi\) at its own height. With
the default \(N_\text{min}\) = 6.5 (steps of about 15 km looking up), integrating over the step removes
step-count rings around the zenith.

The step's start height and its exponentials are carried from the previous step's end, so each step costs one
vector `exp`. In the horizon band, the per-pixel loop stops just past the air in front of an opaque cloud.

### Media and the Sun's path

Rayleigh with \(\beta_R = (5.8, 13.5, 33.1) \times 10^{-6}\,\text{m}^{-1}\), scale height 7994 m,
phase \(\tfrac34(1+\cos^2\theta)\). Mie with \(\beta_M = 2.1 \times 10^{-5}\,\text{m}^{-1}\), scale height 1200 m,
Cornette-Shanks phase with g = 0.26, and extinction 1.1 × scattering for aerosol absorption. Both coefficients are
multiplied by the "Rayleigh gain" and "Mie/haze gain" sliders.

**Thin air up high.** One 8 km exponential holds two to three times the real air above 30 km (the US Standard
Atmosphere 1976 has 0.64 of it at 30 km and 0.2 at 90 km). By day that air is about 4 % of the zenith's light, but
in twilight it is the only air still sunlit, and with it the zenith is 0.4 to 1.1 mag too bright in nautical
twilight. Rayleigh **scattering** is therefore multiplied by `atmRayScatK(h)` (`shaders/include/common.glsl`),
\( (1 - 0.56\,\operatorname{smoothstep}(12, 42\,\text{km}, h))\,(1 - 0.6\,\operatorname{smoothstep}(70, 100\,\text{km}, h)) \),
in the sky loop, the aerial-perspective volume and the \(\Psi\) bake. The extinction columns keep the plain
exponential: its excess is under 0.1 of optical depth on any Sun path that lights twilight air.

**Haze near clouds.** Humid air under and around weather systems carries more aerosol. Below 12 km each step's Mie
column gets an extra term, "Haze near clouds" × (0.25 + 0.75 × the weather cube's cover + 0.6 × its rain), with a
2.5 km scale height, integrated over the step like the others. Aerosol scatters forward: with it a sunlit stretch
between cloud shadows glows toward the Sun as a ray, where clean air would show only darker bands.

**The Sun's path** to a sample is, with the multiple-scattering sky model (the default), exact: the Chapman Rayleigh
and Mie columns plus **ozone** (`sunPathTauExact()`, `include/sky_atmos.glsl`). Ozone is a uniform layer from 15 to
35 km with the Chappuis band's vertical optical depths 0.039 / 0.027 / 0 in red, green and blue
(`atmOzoneBand()`, `include/ozone.glsl`), crossed for the
ray's exact chord (`atmOzoneTau()`, `include/atmosphere.glsl`). Red is taken near 610 nm, on the band's peak and close
to what the eye's red response sees; at 680 nm the band is half as deep, and a low Sun comes out too red. Against an
integral over the whole spectrum from 380 to 780 nm the low Sun's red-to-green ratio is within 2 to 9 % and the sky's
within 5 %, while both stay 5 to 10 % too yellow (green against blue). "Sunset colour" mixes from the 680 / 550 / 440 nm
depths (0) to these (1). Magnitudes have an extinction of their own and do not depend on it.
A thin shell at 25 km times a secant would beinfinite where a sample's Sun ray grazes it and draw a hard-edged ghost in the twilight sky; the chord through a
layer stays finite. Every copy of the ozone model (the clouds' Sun table, the far cloud layer, the lightning pass)
uses the same layer. With the single-scattering model the Sun's column comes from `optDepth()`, a midpoint march of
"Light samples" steps without ozone.

**Haze by place** (off by default, `SatelliteSimAir.cpp`) scales the haze a low Sun shines through by where the eye is:
an aerosol optical depth from the land cover, known hazy regions, season, cloud and time of day. Half of it goes in,
levelling off at 0.15, in full for a Sun between −6° and +8° and not at all above +25° or below −14°, nor from 600 km up.
It is off because thin clouds in heavy haze get light rims. Its optical depths have a median ratio of 1.03 to the
measured monthly medians at 21 sites of AERONET (version 3, level 2.0 data, accessed 2026-12-29; NASA Goddard Space <!-- history-ok -->
Flight Center; Holben et al. 1998, Remote Sensing of Environment 66, 1–16). We thank the PIs and Co-Is and their
staff for establishing and maintaining the 21 sites used in this investigation.

### Per step

With \(\tau_\text{cam}\) the column back to the eye:

- **Sunlit sample** (the Sun is not behind the Earth from it):
  \( a = \exp(-[\beta_R(\tau^R_\text{cam} + \tau^R_\text{sun}) + 1.1\beta_M(\tau^M_\text{cam} + \tau^M_\text{sun})] - \tau_{O_3}) \),
  (the ozone term with the multiple-scattering model only), accumulated into Rayleigh and Mie in-scatter weighted
  by the step's integrated densities, then multiplied by:
    - the **orbital terminator gate**, above 40 km of eye altitude only, weighted by the sample's own
      geographic Sun elevation. It is a deliberate tone-mapping correction rather than physics: the twilight
      tail of the scattering integral is correct but survives the tonemap far more visibly than in orbital
      photographs. Daylit samples are untouched.
    - the **god rays**: the shadow of clouds and terrain on the air (below);
    - the **cloud-hidden Sun**, only while the god rays do not already shade the air: `cloud.sunCloudT` (the eye's
      transmittance toward the Sun) for air below 8-14 km, within about 50 km along the ray and about 3 km of the
      eye's line to the Sun. One cumulus in front of the Sun must not darken the whole sky, but under a storm the
      haze's forward peak must not draw a bright Sun-shaped glow where the disc is hidden;
    - the **eclipse**: see [Moon and eclipses](moon-and-eclipses.md#the-sky-in-the-moons-shadow).
- **The Earth's shadow, exactly.** Once per pixel the shader solves the interval of the view ray that lies inside
  the Earth's shadow cylinder (`tShA`, `tShB`, a quadratic), and each step takes the **sunlit share** of its
  length, summed from the lit pieces before and after the shadow. (One minus the shaded part rounds to about 1e-7
  inside the shadow, and lights the night air faintly.) Its Sun path is taken from the middle of the lit part. A test at each step's midpoint would make a step
  of 10-15 km lit or shadowed as a block, and near the horizon the first step holds almost all the haze, so at the
  elevation where its midpoint left the shadow the sky would change brightness and colour in a hard band, laid over
  every cloud in it through the air split. The same exact share (`earthShadowSpan()`, `earthShadowLit()`) is used by
  every other Earth-shadow integral in the shader: the zenith sky light (`skyZenithSky()`), the flat layers'
  twilight and the sea's sky reflection.
- **Multiple scattering** (the default sky model): each step adds
  \( (\beta_R \rho_R + \beta_M \rho_M)\, \Psi_\text{ms}(h, \mu_\odot) \) attenuated by the camera column, where
  \(\Psi_\text{ms}\) is Hillaire's (2020) multiple-scattering function: the light that sunlit air at height \(h\)
  and Sun cosine \(\mu_\odot\) receives from all orders of scattering, per unit of scattering. It is the 32 × 32
  table the clouds' sky-light bake already makes (`cloud_v2_sunlut.comp`, ground albedo "Ground albedo (sky light)"),
  read from the flash buffer by `cv2SkyPsiAt()`. This is what lights the air in the Earth's and the clouds' shadow
  and turns the twilight zenith blue-violet; during a solar eclipse it takes the eclipse's direct share and sky light.
  The table is built for twilight, where \(\Psi\) falls about tenfold per 2° of Sun: it stores \(\ln\Psi\) and is
  interpolated in the logarithm, and its columns are piecewise linear in the Sun's zenith cosine (`cv2PsiX()`), 24
  of the 32 on \(\mu\) from −0.4 to 0.2 (1.4° a column). Linear values on evenly spaced columns would take the chord
  of a decade between texel centres (1.5 to 4 times too bright) and kink at them. The bake runs one workgroup per
  texel: 32 azimuths over the half turn from the Sun's vertical × 64 elevations, dense at the horizon, × 40 steps,
  each step with its exact sunlit share of the Earth's shadow. A point in the Earth's shadow sees sunlit air only
  within a few degrees of its horizon toward the Sun, which a few dozen directions lit all-or-nothing cannot sample.
  The bake runs once at start and again when a scattering gain changes (about 5 ms of GPU in that one frame).
- **Single-scattering model**: the shadowed share is accumulated as *shadowed air* instead, and after the loop it is
  lit as isotropic in-scatter of half the zenith sky's radiance at its density-weighted mean point
  (`skyZenithSky()`), faded over the first few degrees of Sun depression there; off from orbit, where the terminator
  gate owns the twilight air. Without it the air beyond the terminator is black and the horizon facing away from a
  just-set Sun reads as a dark band.
- **City glow**: the night map under the sample (`cityGlowLum()`), attenuated toward the eye. From the ground and
  aircraft the map is read twice: 75 % of the light at mip 4 (a blur of about 80 km, so a horizon glow gathers the
  light of a whole region) and 25 % (`kCityGlowTail`) from one trilinear read between mips 5 and 6, a blur of 160 to
  310 km. A city lights the air past its own edge; without the tail the glow of a lit coast ends in a vertical edge
  at the horizon. The two are mixed in linear light, before the brightness compression, so the tail moves a city's
  light outward and adds none. Air at height h is lit by the cities within a few h, so seen from high orbit (blended
  in over 800-3000 km of eye altitude) the tail fades out and the mip follows the sample's height,
  \( \log_2(3h / 4.9\ \text{km}) \) clamped to 0-4 (about 1.5 at the 8 km scale height): a town's glow is a halo the
  shape of the town rather than a disc some 150 km wide. Below 800 km a 10-20 km texel spans tens of pixels, and
  bilinear filtering would draw it as squares. Skipped while the composite would multiply it by 0 (by day).
- **Airglow**: the green (96 km) and sodium (90 km) bands, gated by the sample's own geographic night, with their
  noise evaluated only between 62 and 130 km, where the profiles are not negligible. The red band is marched at half
  resolution in `cloud_march.comp`. After the loop the bands' light is recoloured to the natural night sky's
  ([The natural night sky](#the-natural-night-sky)). See [Aurora and airglow](aurora-airglow.md).
- **The piece in front of the clouds.** The step the air split falls in is cut there. The piece in front takes its
  own integrated density, its own share of the Earth's shadow and of the clouds' shadow (four god-ray reads of its
  own), and reaches the eye through the air to the piece's own middle, not the step's. It goes to separate "front"
  accumulators, as do whole steps in front of the split; the city glow in front of the split goes to
  `accumCityFront`. A step below the horizon is about 16 km long and one just above it up to 24 km, so a piece that
  took the whole step's light or attenuation would be wrong by kilometres of low, hazy air: a light band along the
  horizon across shaded clouds, or a dark line through a wall or funnel a few km away.

After the loop:

```glsl
color    = SUN * (pR*βR*accumR + pM*βM*accumM) + multiple scattering (or the shadowed-air term) + city dome + airglow + ...
airFront = SUN * (pR*βR*accumRF + pM*βM*accumMF) + the same terms for the front pieces
cityGlowFront = (city glow in front of the cloud) * smoothstep(lo, hi, tAirFront)
```

`color` holds the air along the **whole** path to the surface, including the stretch in front of any cloud.

**The city dome's colour** is the place's street-lamp mix scattered by the air, not one sodium orange:
`cloud.cityGlowTint` is `photo::cityGlowRgb(photo::lampMixAt(observer))`, the regional lamp mix (high-pressure
sodium, 4000 K and 5000 K LEDs, metal halide; the LED share is `kCityLedShare` 0.8 × the region's own) as a spectrum
times the air's scattering, through a daylight-balanced colour sensor, at luminance 1. The shader multiplies it by
0.758, the luminance of the sodium orange `(1.0, 0.72, 0.42)`, so the mix sets the hue and never the brightness. An
LED city's dome is near neutral (Phoenix about 1.02 : 1 : 0.91, R : G : B) and a region with more sodium is
warmer. The tint is the **observer's** mix, one colour for the whole sky, and it is the colour photo mode's
frames show for the same place. The lamps on the ground and the light they throw on cloud bases use the same lamp
model without the air's scattering: see [Cities, farms and solar parks](cities.md).

**The front ramp** (`lo`, `hi`). The city glow in front of a cloud is put back only for distant clouds, the horizon
band it exists for. With the eye below 5 km it starts at 3 km of cloud distance and is complete at 25 km; from 20 km
of eye altitude up the ramp is 40 to 150 km, blended between the two heights. A ramp that started later would leave
a cloud 35 km away with a dark cap against the glowing sky behind it.

### Twilight against measurement

The twilight sky is not a separate model: it is this loop's single scattering plus \(\Psi\) with the Sun below the
horizon, and it is checked against measured twilight. The zenith of a moonless dark site (Mauna Kea, 4.2 km),
rendered in physical units by photo mode's sensor variant of this shader and added to the 22.0 mag/arcsec² natural
sky, is held by `tools/harness/sensor_scene_gate.py` within 0.5 mag of 13.30 / 17.00 / 19.73 / 21.62 mag/arcsec²
with the Sun 6 / 9 / 12 / 15° down, the zenith measured at Paranal (Patat, Ugolnikov & Postylyakov, A&A 455, 385).
With the Sun 18° down the scattered twilight is about 2 % of the natural sky. The \(\Psi\) table's bake and
logarithmic lookup, the thinner Rayleigh scattering up high and the fixed step length carry that agreement. The
sky-brightness model that gates stars and the Milky Way is fitted to the same render
([Seeing a satellite from the ground](../simulation/visibility.md#the-sky-brightness-model)); photo mode's use of
the air is on [Photo mode: the telescope and camera model](../simulation/photo-mode.md).

### God rays: shadows on the air

The air between the clouds is shaded by the same Sun shadow the clouds themselves take, so clouds and the air
around them share one light. The shadow is the clouds' **Sun transmittance volume** (four nested lattices of
parallel rays toward the Sun, 250 m to 16 km cells, see [The cloud march](clouds/march.md)) times the terrain's own
Sun-horizon map ("Terrain god rays"). The sky pass reads it in the full variants (`SKY_SUN_SHADOW`: every variant
except `SKY_LITE` and the `SKY_ENV` probes and mirrors).

**The froxel volume.** When the aerial-perspective + limb volume does not cover the full screen (above 1000 km or
with `sky_ap` / `sky_ap_limb` off), the sky pass reads a god-ray froxel volume (`cloud_v2_froxel.comp`,
"God-ray froxels", on by default): 320 × 180 screen tiles × 64 depths spaced logarithmically from 50 m to 400 km,
filled each frame from the transmittance volume. Samples past a ray's sea-level-sphere hit clamp to the surface
value so below-sea terrain shadow samples never form concentric rings. Each froxel samples its own point in its
cell, stepped each frame along an R-sequence (`cv2FroxJitter()`, two depths a froxel), and the sky pass
reconstructs trilinearly from those same points (`cv2GodFroxT()`), so the [sky TAA](#sky-taa) averages successive
frames into a smooth tent over each tile: shaft edges have no staircase and thin shafts do not alias. Without the
sky TAA the samples sit at the cells' centres (four depths a froxel). When both `sky_ap` and `sky_ap_limb` cover
the screen (below 1000 km), `cloud_v2_froxel.comp` is skipped (`sky_ap.comp` evaluates `cv2StvTFine()` directly at
its 160 × 90 tile centers). With the froxels off (`godray_froxels` 0, as in the HQ photo while settling), the
per-pixel loop reads the transmittance volume and terrain map directly (`cv2StvTFine()`, `cv2TerrSunTFine()`).

Per atmosphere step:

1. **Skip where nothing shades.** A step whose lowest point is more than 3 km above the transmittance volume's top
   (and the terrain ceiling, 9.4 km), under a Sun above the sample's horizon, is in no shadow; its reads all return
   1 and are skipped. Most of a horizon ray's steps run up there.
2. **Reads.** "God ray reads" points along the step within 30 km of the eye (8 by default), half that beyond, at a
   per-pixel and per-frame phase. Each read is weighted twice, by how the Rayleigh (7994 m) and the Mie and haze
   (1500 m) columns thin along the step with height, giving one shadow share for each, so a step's shadow sits where
   its air is. The weights are ray constants, computed once per pixel.
3. **Shading.** The step's sunlight is scaled by \( 1 - k\,(1 - T) \), with \(k\) = "God rays" (0 to 1, how much of
   the shadow the air takes). The shadowed air is lit by the sky like the air in the Earth's shadow (by multiple
   scattering, or the shadowed-air term), so a storm's shadow is a blue-grey wedge, not a black one. The piece in
   front of the clouds takes its own four reads in the same loop, so the haze in front of a cloud is shadowed like
   the sky beside it.

The terrain's shadow lines are given some slack where they meet level ground, so that flat country does not shade the
air over itself at a low Sun. The shadow clouds cast along a low Sun's ray on each other
([The cloud march](clouds/march.md)) is not applied to the air (`low_sun_haze` 0).

Looking down-Sun at sunset the shadows converge on the antisolar point (anticrepuscular rays).

### The aerial-perspective volume

`shaders/sky_ap.comp` runs the atmosphere loop above **once per screen tile** instead of once per pixel, and stores
its running sums in a single **18.05 MiB** hardware-filtered 3D `RGBA16F` LUT (`skyApImg`: `160 × 154 × 96`,
sampled via `sampler3D skyApTex` in `tcSet` binding 4; `include/sky_ap.glsl`):

- **Layout and planes.** `X = 160` (main tiles and limb azimuth, with `addressModeU = REPEAT` for seamless 360°
  orbital wrap), `Y = 154` (`0..89` main frustum AP tiles, `90..153` the horizon/orbital limb grid uniform in
  `sin(elevation)`), and `Z = 96` (`3 × 32` depth slices packing `A0 = (accR.rgb, accM)`, `A1 = (shadow.rgb, city)`,
  `B = (odR, odM, airG, airS)`). Each plane and Main/Limb region clamps texture coordinates strictly to
  `[0.5, N - 0.5]` texel centers so hardware trilinear filtering never bleeds across planes or across the Earth's
  limb.
- **Depth slicing.** Hit and ground-ending rays use a **normalised** distance \( u = (t - t_\text{start}) / L \)
  along the ray's path through the air (to the atmosphere's exit or the sea-level sphere), spaced logarithmically
  from **both** ends (200 m from each end): fine near the eye for near surfaces, and fine near the end, where a ray
  descending into dense air gathers most of its light. Orbital rays that miss `R_EARTH`
  (`obsR > R_ATMOS && tBase.x <= 0.0`) use `asinh` Z-slicing centered at the tangent point (`u = 0.5`, `b = 0.10`) to
  concentrate slices through the dense troposphere instead of entry/exit vacuum. A pixel maps its own distance
  through its own ray's \(t_\text{start}\) and \(L\).
- **What is stored.** The in-scatter, glow and columns are stored **per unit of the ray's own air column** to that
  depth (`skyApNorm()`, which integrates short segments under half a scale height directly via Simpson's rule on
  \(\exp(-h/H)\) and uses the Chapman column for longer segments) and multiplied back by the pixel's own. Raw sums
  grow like the path near the limb, and a tile's bilinear blend of that convex growth reads brighter than the
  pixel; per unit of air they vary slowly. The shadowed and multiply scattered light is stored × 10⁴ so it stays
  within half-float normal range.
- **The horizon band.** Round the horizon, the Earth's limb and (seen from above the air) the atmosphere's top, the
  integral changes too fast across a `160 × 90` tile for the tile volume to hold it. `skyApBand()` sizes the band in
  \(\sin(\text{elevation})\) past the grazing range, in tiles as the screen draws them at the view's centre,
  \( 2 \tan(\text{fovY}/2) / 90 \) (the mean tile, \(\text{fovY}/90\), is 1.65 times too small at a 120° field).
  Out to 2.5 tiles the pixel reads the limb volume alone; from there it cross-fades to the tile volume (`apW`) out
  to the band's outer edge, the sine of "Aerial perspective horizon band" (`clouds_v2.sky_ap_band_deg`, 2°) held
  between 3.5 and 6 tiles. The tile volume is read at the sky TAA's per-frame sub-tile jitter (`cv2FroxJitter()`,
  a cycle of about 3 frames); the limb volume is not jittered. Close to the limb a jittered bilinear read across the
  twilight band's steep profile changes with the jitter's phase, the sky TAA keeps about a third of each change, and
  the red band right above the horizon would pulse at about 10 Hz; read unjittered, it holds still. With the limb
  volume off (`sky_ap_limb` 0) the per-pixel loop fills the band instead, cross-faded the same way. The CPU's
  limb-dispatch cull in `SatelliteSimCloudsV2.cpp` mirrors `skyApBand()`.
- **The limb volume (`clouds_v2.sky_ap_limb` 1).** Rows `90..153` cover the horizon band (clamped to the camera's
  visible elevation span + 6 % margin when the pole is outside the frustum cone) and replace the per-pixel loop
  there below 1000 km. A pixel selects only the rows on its own side of
  the limb (from exact eye height above the sea-level sphere); the two rows straddling the limb (`kG = floor(fH)` and
  `kS = kG + 1`) pin to `limbZ ± eps` with continuous remapping on adjacent intervals and zero cross-limb blending.
- **The pass and read.** One thread per tile (`160 × 154`), taking god-ray shadows directly via `cv2StvTFine()` and
  shadowed-air sky light at the shadow's mean point up to each slice. `sat_sky.frag` reads the LUT via hardware
  trilinear fetches at the pixel's distance, at the air split, and at the nearest cloud (skipping redundant fetches
  when `tAirFrontM >= tEnd`, or reading slice `Z - 1` directly on `SKY_ONLY`). On the Sky TAA path below 1000 km,
  the `-DSKY_AP_ONLY` stencil buckets compile out the per-pixel `N_VIEW` raymarch loop entirely.
- **Off** above 1000 km of eye altitude (the loop then starts at the top of the atmosphere and is cheap), on the
  light tiers (`SKY_LITE` / Potato), and in environment probes and mirrors. The HQ photo (F8) **keeps**
  `clouds_v2.sky_ap` on. Setting `clouds_v2.sky_ap` to 0 runs the per-pixel loop everywhere.

## Surfaces and pre-tonemap terms

In order of `main()`:

- **The Moon's disc**, drawn through the refraction table at its true topocentric position and size, anti-aliased
  across its limb, and occluded by any surface or opaque cloud. See [Moon and eclipses](moon-and-eclipses.md).
- **Satellite sky glow.** The 64 bins of `sat_flare.comp`'s histogram (8 azimuth sectors × 8 elevation bands)
  each hold the **summed** displayed effectFlare of the bin's flares brighter than 20 (about magnitude −0.8). A
  bin's response is \( \operatorname{clamp}(\log_2(\max(F/300, 1))/4,\ 0,\ 1.5) \): it starts at a summed
  magnitude of about −4.4 and saturates 64 times past it. A lit Reflect site (about 150 mirrors at magnitude −3
  in one bin, summed about 6000) reaches about 1.1, while one tumbling piece of debris at −4 gives nothing.
  The bins are drawn as wide Gaussians (σ = 0.9 rad). Each is weighted by
  the **smaller** of two air columns: along the pixel's ray, and between the eye and the bin's direction (from
  the eye's height, or the tangent height of a downward path, Chapman airmass capped at about 35). The glow is
  the satellite's light scattered by that air; weighting by the pixel's ray alone would light the whole limb
  around every bright satellite seen from 40 km up. Knockout bit 65536 skips the loop.
- **The surface**: land or sea shading × \(\exp(-\tau_\text{cam})\). City-light anisotropic ground filtering
  caps the long-axis footprint `cFootA` with the rendered terrain's screen-space horizontal quad step `cFootQuad`
  (scaled by `skyLodScreenH / skyScreenH`) and scales `footA` into cube-face coordinates in `cityGlitterLevel` via
  `clamp(lv2, 0.5, 1.0)`. Reflect-beam ground spots
  (shaded with terrain albedo and slope normals) and beam-lit ocean wave glitter are part of the surface shading;
  the cloud transmittance volume (`clouds_v2.night_volume` 1) supplies night cloud shadows from the Moon or the
  Betelgeuse supernova when the Sun is below −5.7° and Moon light is at least 1 % of full.
- **Flat 2D cloud layers** (`evalCloudLayer()`). In the main view these draw only when the volumetric march is
  knocked out (bit 32768). They are the clouds of environment probes and sharp reflections (excluded from
  `SKY_LITE` and Potato), read from the same evolving weather cube the volumetric clouds are built from.

## The cloud composite

```glsl
color = color * cloudB.rgb + cloudA.rgb + (cityGlowFront + airFront) * (1.0 - cloudB.rgb);
```

Reading it:

- `color · B` attenuates everything behind the cloud: the surface, and the air **including** the stretch in
  front of the cloud.
- `airFront · (1 − B)` puts that front stretch back, so it ends up unattenuated, as it should be.
- `cloudA.rgb` is the cloud's own light, already attenuated by the air in front of it, plus everything else
  `cloud_march.comp` and the shell passes (`nlc_shell`, `smoke_layer`, `plume_shell`) carry: aurora, red airglow,
  lightning, rain drops, beam shafts, wildfire smoke and dispersed launch plumes.

**Why split the air this way.** The cloud march outputs no airlight of its own. The air in front of a cloud is
the sky pass's own integral, so a cloud on the horizon sits in exactly the same haze as the clear sky beside
it. A separate airlight in the march reads darker than the sky's at a grazing Sun and turns horizon clouds into
dark silhouettes. The city glow in front of a cloud is kept out of its attenuation for the same reason;
otherwise night clouds along a lit horizon form a black band.

**Models.** The composite holds the whole cloud column whatever model is in front of or behind it. The
[mesh pipeline](satellite-meshes.md#the-air-and-cloud-in-front-of-a-model) takes the share of the cloud nearer
than a model from the cloud march's opacity profile and draws the model over this composite.

## Exposure

**The sky's exposure.**

\[
E = \operatorname{mix}(20,\ 1.8,\ \text{dayness}^{0.4}) \cdot 2^{\,\text{EV}},
\qquad \text{EV} = \text{"Exposure (EV)"} + \text{EV}_\text{auto}
\]

with dayness \(= \operatorname{clamp}((\sin \text{el}_\odot + 0.2)/1.2)\). The night baseline of 20
(`EXPOSURE_NIGHT`) places a dark-site night sky on AgX's toe at 0 EV, so the night needs little lift from the auto
exposure; the day's 1.8 (`EXPOSURE_DAY`) keeps a high Sun from washing out. During a solar eclipse dayness is
also multiplied by the share of sky light left at the observer (`moonEclipseSkyObs`, carried as
`cloud.moonMisc.y` = 1 + that share while an eclipse is possible), so the eye adapts as it does at twilight:
totality is shown at about twilight's exposure and the stars come out. The factor \(2^{\text{EV}}\) is the
**global exposure** (`globalExposureEV()`, uploaded as `cloud.exposureScale`). It also scales the point sources
(their reference and limit magnitudes shift by \(2.5 \log_{10} 2^{\text{EV}}\), so stars and satellites dim with
the sky) and every display-space term below. `SatelliteSim::skyExposure()` is the CPU mirror, eclipse term
included, used by the mesh bloom threshold, the environment probes and the post-tonemap terms, so the sky pass
and every other consumer agree on the exposure in and out of an eclipse.

**Auto exposure** (`readExposureMeter()`) is a closed loop on the **pre-UI** frame:

1. While auto exposure is on, the main render pass ends after the scene (before UI), and `recordExposureMeter()`
   blits the central 60 % of the presented image to 64 × 36, and the whole frame to a second 64 × 36 for the
   highlights (step 5); the UI then draws in `renderPassLoad`, so open panels
   never bias the meter. Photo mode's viewfinder panel is drawn after that copy too (`recordPostPreUiDraw()`), so
   a bright exposure on screen does not stop the eye down. HQ photos (which draw no UI) run `recordExposureMeter()`
   in `recordScreenshotCopy()`. The CPU reads both the next frame. The meter image is `RGBA16F`
   where the device can blit into that format and copy out of it, and `RGBA8` otherwise: the whole range the night's
   dark adaptation works in, a linear mean of 0 to 0.015, is fewer than four levels of an 8-bit image.
2. **Near the ground (day)** it steps the offset toward `clouds_v2.auto_exposure_target` (default `0.40` linear
   mean), darkening harder when more than 4 % of pixels clip (down to −3 EV × `clouds_v2.auto_exposure`). Full
   daytime stop-down applies above about 6° of Sun, easing to 0 at night.
3. **Night beam stop-down and dark adaptation.** At night, if an active Reflect-Orbital beam volume site lies
   within 200–350 km (`cv2BeamNearWeight`), stop-down auto-exposure (`autoExposureEV <= 0`) remains active so
   high-mirror cloud tops keep detail under AgX. Elsewhere at night, gentle upward dark adaptation lifts
   `autoExposureEV` (up to `+0.5 EV × cv2AutoExposure`) toward a `0.015` linear mean. It fades out above 40–100 km,
   under a bright resolved satellite (its adaptation light from 0.005 to 0.05), and as 2 to 8 % of the metered
   pixels clip, a gate wide enough that a handful of city lamps or bright stars does not pull the night exposure
   down. The lift keeps dark twilight, airglow and skyglow scenes legible while staying coupled to
   `globalExposureEV()`; a pristine dark site sits at the +0.5 EV cap.
4. **From orbit** (blended in from 100 to 1500 km) it becomes a **spot meter on the lit Earth**: the mean of
   pixels brighter than 0.04, toward 0.47, with clipping counted against the lit pixels only, down to −5 EV,
   gated by lit Earth in view rather than the Sun at the observer. A whole-frame mean counts black space and
   would never darken a small bright Earth.
5. **Highlight protection** (`clouds_v2.highlight_protect`, 1). A mean says nothing about a small bright part: a
   sunset's clouds can be flat white in a frame that is dark on average. The second meter reads each cell's *darkest*
   channel (a saturated orange is not white), takes the minimum over 3 × 3 cells, leaves out 3° round the Sun and the
   drawn models, and holds the level that 1 % of the cells exceed at 0.89 of white. The darker of the two meters' wants
   is used. It acts with the Sun above −1° (gone by −6°) or from 20–100 km up, never lower than −4 EV (−5 from space)
   and never so far that the lit part falls below 0.35 of the target; it is off at night on the ground, with auto
   exposure off and in photo mode's sensor. Pure white in a frame at +0.95 EV falls from 12.0 to 0.5 % at a sunset with
   the Sun at 3° (−1.3 EV), and from 13.2 to 1.0 % at the terminator from 420 km (−1.0 EV).
6. It eases with τ = 0.8 s when darkening and 1.6 s when brightening. While the highlights hold it down it brightens
   over 8 s, unless the view has turned away, and it rests within 0.2 EV, so clouds drifting through the frame do not pump it.

The 0.47 target and the orbit grade below were fitted to Artemis II photographs of the Earth, in which sunlit
cloud is about ten times the open sea in linear light.

## Tonemap and colour

In order, at the end of `main()`:

1. **White balance.** The colour is divided by the colour of reference sunlight (the Chapman column of both
   species, luminance-normalised, clamped to 0.4–2.5 per channel), scaled by `clouds_v2.white_balance` (0.6)
   and full down to `clouds_v2.white_balance_hold_deg` (2.5° of Sun, fading off by ~1° so the final degrees before
   sunset keep their orange). When `clouds_v2.white_balance_at_eye` is 1 (default), the reference is sunlight at
   the observer; when 0, it uses the sunlight 2 km over sea level under the eye up to 60 km (blending to the eye
   by 200 km). `clouds_v2.white_balance_cloud_sun` (default 0) switches the reference from sky Rayleigh to cloud
   sunlight Rayleigh plus ozone.
2. **Tonemap: AgX** (Troy Sobotka's, in Benjamin Wrensch's polynomial fit; `skyAgX()`). With \(x = E \cdot c\),
   before the curve `clouds_v2.tonemap_range` ("AgX range", default `1.4`) scales log contrast about mid grey
   (0.18), saturating extra contrast below mid grey at \(1.5 \tanh(d / 1.5)\) so dark ground keeps detail. The range
   and the auto-exposure target are chosen together for clouds with dark bases: a cumulus base is 0.45 of its lit side
   in the scene, and the curve has to keep that on screen (0.74). A target of 0.60 pushes both into the flat top of the
   curve, where they look alike. The
   colour is then taken into an inset gamut (a matrix pulling the primaries inward), mapped by a log2 curve over
   −12.5 to +4 EV about mid grey through a sixth-order polynomial, given a **look** (a power on the curve's output
   for contrast, "AgX contrast" `1.5`; saturation about the luminance, "AgX saturation" `1.4`), and taken back
   out of the inset gamut to display-linear for the sRGB swapchain. Highlights roll off to white **keeping their
   hue**. Mid grey 0.18 maps to about 0.18, so the exposure keeps its meaning. A low Sun's disc stays a disc in
   its glow, and a twilight band goes pinker rather than clipping to yellow.

   With "Tonemap" at 0 (and on Potato), the curve is the per-channel exponential
   \[ c' = \operatorname{mix}\!\left(1 - e^{-x},\ 1 - \frac{1}{1 + x + x^2/2},\ r\right) \]
   where \(r\) is `clouds_v2.highlight_rolloff` (`0.88`, read only by this curve). The second curve equals the
   first to second order (same toe and midtones) but has a long shoulder. `SKY_LITE` uses AgX,
   ozone, and multiple scattering; `SKY_ENV` probes output HDR and are tonemapped by the view that shows them.
3. **Orbit colour grade.** Weighted by "Orbit colour grade" × a ramp from 30 to 300 km of eye altitude, and
   per pixel by the Sun's elevation at the surface point (or the limb's tangent point), from −6° to +3°:
   \( g = \min(1.16\,c'^{2.2}, 1) \), desaturated 30 %. It applies only on the sunlit Earth: on the night side
   its power curve would crush city light, moonlit cloud, airglow and aurora about tenfold.
4. **Night floor**: a faint bluish lift, `(0.0008, 0.001, 0.002)` × nightness, on sky, cloud and ground alike. The
   night sky's own light is not this floor: it is the veil of [The natural night sky](#the-natural-night-sky).

## Display-space terms

These are added after the tonemap and multiplied by `cloud.exposureScale`, so they read at a consistent
brightness whatever exposure the HDR scene needed that frame.

### Milky Way

**The texture.** `milkyWayTex` is an `RGBA16F` panorama in galactic coordinates that `createMilkyWayBaked()`
builds on the CPU at load. RGB starts as the starless ESO panorama (`assets/textures/8k_stars_milky_way.jpg`,
4096 × 2048) decoded to linear; alpha is a denoised glow luminance (`assets/textures/milky_way_glow.r16f`, from
`tools/make_milky_way.py`), which the faint, noise-dominated sky reads in place of the photograph's 8-bit steps.
Two corrections then tie the band to Gaia's starlight, the source photo mode draws its own Milky Way from:

- **Colour.** Every texel is multiplied by the starlight's colour in its direction over the panorama's own mean
  colour there, both at luminance 1, and its luminance is put back exactly. The starlight's colour is the B-V of
  Gaia's star counts in 12 galactic longitudes × 4 latitude bands (`kMwBV`, from `tools/photo/mw_colour.py --table`)
  through photo mode's daylight-balanced colour lens, bilinear between cells: the bulge about 1.4 : 1 : 0.45
  (R : G : B), the anticentre 1.1 : 1 : 0.7, the galactic poles 1.05 : 1 : 0.75. The photograph's dust reddening
  and nebula tints stay inside a region as ratios to it, and no luminance a shader reads from the texture moves.
- **Level.** The panorama is a stretched photograph: on the eye's scale its galactic centre stands 0.55 mag over
  Gaia's starlight and the rest of the band 0.5 to 1.6 mag under it. A 180 × 90 ratio map
  (`assets/textures/milky_way_gaia.bin`, written by `tools/make_milky_way.py --gaia-level`: Gaia's starlight over
  the panorama's glow, both smoothed over 3°, exactly 1 away from the band) multiplies colour and glow alike.
  Structure under about 5° is the photograph's; the level from region to region is Gaia's to 0.16 mag rms. Without
  the file the levels are the photograph's, and the log says so.

Both take about 75 ms at load and nothing per frame (the same colour looked up per pixel costs 0.14 to 0.17 ms of
the sky pass). Every reader of the texture takes the result: the eye's sky from the ground and from orbit, the sea's
reflection, mirrors and probes.

**The read.** The panorama is read in the galactic frame (`cloud.mwBasisRow*`) via `textureGrad` with
the longitude wrap stripped from the derivatives so there is no seam at the galactic anticentre (\(l = 180^\circ\)).
Its surface brightness is anchored at 0.05 on screen = 21.0 mag/arcsec² (`kMwRefLum`, `kMwRefMag`).
Below `photometry.milky_way_star_zoom_from` (8 input pixels per panorama texel, complete at `1.03`), the band
blends smoothly (`photometry.milky_way_zoom`) to a C1 denoised glow, blurred colour mip, sub-texel dust
structure, and unresolved **star clouds** on an iso-latitude galactic lattice (`1.6 px` cells, `0.3 px` Gaussian,
conserved mean, excluding magenta emission nebulae), plus an analytic Andromeda galaxy scaled from the LMC. Under
the air the colour is pulled toward a rod-vision blue-grey `(0.90, 1.00, 1.24)` at the texel's own luminance, by
"Milky Way night vision" (`photometry.milky_way_night_vision`, 0.33); above the air it keeps full colour. With the
default pull the band's core reads about 1.10 : 1 : 0.93 on screen, where photo mode's frame of it reads
1.10 : 1 : 0.92. Its
visibility is the product of:

- night and the CPU-eased Sun glare gate (`cloud.skyGlareVisibility`), blended toward "no sky" by the eye's
  altitude between 40 and 100 km;
- the **dark-sky gate** (`include/darksky.glsl`): `darkSkyVis` compares this texel's surface brightness against
  the sky background's surface brightness (the physical skyglow model from `skyglow_sources.bin`, Walker's law
  summed over 394k sources around a 22.0 mag/arcsec² natural sky with `photometry.skyglow_gain` 1, twilight, and
  linearized moonlight + the Betelgeuse supernova via `moonSkyBgMag`, 18 mag/arcsec² at full Moon high up). Because
  the gate is per texel, faint outer arms drop out first while the core hangs on;
- the **satellite adaptation**: the magnitudes the points lose to a bright resolved satellite or the lit Earth
  ([Points, bloom and glare](points-bloom-glare.md#displayed-brightness)) brighten this background by the same
  amount and dim the band's light by the same factor, so the band goes with the faint stars;
- **artificial skyglow adaptation contrast**: `darkSkyArtContrast(dir) = 1 / (1 + ratio)` scales the feature by
  the eye's adaptation against the skyglow model's artificial-to-natural brightness ratio;
- a lit Reflect beam's sky glow, taken as **sky brightness**, the same term the faint stars' naked-eye limit sums
  (`beamSkyRatio()`, the GPU twin of `SatelliteSim::starSkyLum`): the larger of the beam glow dome's sector
  hugging the low sky, \((0.25 / (el + 0.25))^2\), and near a lit site the isotropic glow (the brightest sector ×
  0.25 × \(e^{-d / 12\,\text{km}}\)), as 4 × the raw glow × an 18 mag/arcsec² sky, faded out over 10–25 km of eye
  height. It is added to the background in linear light before `darkSkyVis` (as the Moon is), and to the contrast
  loss as the city glow is: visibility × \(1 / (1 + \text{city ratio} + \text{beam ratio})\). So the band washes out
  under a lit beam column exactly as the stars do, and with no beam lit the ratio is 0. While the
  [beam light volume](../simulation/reflectors.md#beam-light-volume-and-cloud-occlusion) holds a site
  (`bvAnySite()`; `cv2BvSites > 0` on the CPU), only the isotropic term counts: the volume draws the beams' light as
  shafts in their own columns, and nothing draws the sector dome, whose tent over one 22.5° sector would gate the
  sky out of a hard-edged wedge above a distant site (for a site 17 km away, a beam ratio near 100 up to 40° of elevation) with
  no light in its place. With the volume off the dome applies. Probes and mirror reflections (`SKY_ENV`) take no
  beam term;
- line-of-sight extinction (`atmExtinctionMag()`, shared with satellites and stars);
- the Sun's glare: zero within about 7° of a Sun above the horizon, full beyond about 29°;
- not behind a surface or the Moon's disc;
- cloud transmittance cubed (a "mostly opaque" 0.25 must hide it).

### The natural night sky

A moonless sky far from any city is not black: airglow, starlight and zodiacal light give 22.0 mag/arcsec² at the
zenith. The eye view draws that light in this block as a neutral **veil** behind the clouds, with no constant of its
own: its level is the Milky Way's anchor (21.0 mag/arcsec² at 0.05 on screen, so 0.0199 for the natural sky, times
"Milky Way gain (ground)" and the exposure), scaled by the natural sky's share of the sky's light (a city, the Moon,
twilight, a lit reflector site and a bright satellite's dazzle take it away), brighter toward the horizon as the
airglow layer's path lengthens, and dimmed by the clouds' transmittance. The Milky Way therefore stands about
twice over the sky beside it, as in a photograph. Before the tonemap the green and sodium airglow bands are
recoloured to the same neutral colour, and the tonemap keeps that hue.

The natural sky's share is one number for the whole sky, taken at the zenith: the city's skyglow and twilight
there, the Moon, and of the beams only their isotropic glow near a lit site (`vBeamR`), never the directional
sector dome of `beamSkyRatio()`. The sector dome is 22.5° wide, so looking toward a distant reflector site it would
collapse the veil inside one sector and carve a dark, converging wedge through the natural sky. The model, its
numbers and the optional
`photometry.eye_photo_colours` mode are on
[Aurora and airglow](aurora-airglow.md#the-natural-night-sky).

### Zodiacal light and gegenschein

An analytic cone in the ecliptic: an inner fade clear of the solar corona (0.09–0.17 rad), an outer fade at
"zodiacal outer fade" (80°), a Gaussian in ecliptic latitude whose width ("Zodiacal width") narrows with
elongation, plus a dim gegenschein patch (7 % of the cone) opposite the Sun. When the Sun is occulted (solar
eclipse totality or inertial-lock coronagraph), the zodiacal light brightens inward as the F-corona instead of
stopping 5–10° from the Sun. Its colour is a pale warm white, and its visibility uses the same gates as the
Milky Way (`darkSkyVis`, `darkSkyArtContrast`, `moonSkyBgMag`, the beams' sky brightness, except Sun glare) with its own surface-brightness
anchor (0.01 ↦ 21.6 mag/arcsec²) and cloud transmittance squared.

### Moonlight, Moon glow

A faint moonlit ambient (× the night-key elevation and light, × the air column, folding the Betelgeuse
supernova with the Moon into one directional night key), plus a tight corona at the Moon's disc and a wide
diffuse halo scaled by the air the ray crosses so they vanish above the atmosphere.

### Sun disc, glare and corona

Drawn when the Sun is above the limb (`limbZ`, the sine of the horizon's depression from the eye's altitude) at
its true angular radius (0.262–0.271°) × `clouds.sun_size` (default `1`, easing back to 1× within ~2° of the Moon
for eclipses). In the full variants the disc is drawn through the refraction table: flattened near the horizon,
with mirages, a green rim and a boiling limb, at its physical radiance through each disc pixel's bent air column
and the cloud composite, with limb darkening and sunspots. A cloud in front of the Sun dims the disc by its
transmittance, fades it out as stored transmittance drops from 0.1 to 0.02, and adds a forward-diffraction
aureole (\(\pi L / E = 0.25/\sigma^2 \cdot \tau e^{-\tau} \cdot \text{Gaussian}(\theta, \sigma)\),
\(\sigma^2 = 0.012^2 + (r_\text{disc}/2)^2\)). All of that is on [The Sun as an object](refraction.md).

Three stacked glare lobes and a wide corona are added as veiling light over everything in front (clouds,
terrain, sea), following the light reaching the eye from the Sun (the cloud composite sampled at 5 points over the
drawn disc, `cloud.sunCloudT`, and the visible disc share). A model or a ridge in front of the Sun dims them by the
share of the drawn disc it covers (`sunDiscSeen()`): 16 taps over the disc in a sunflower spiral of equal areas
(`include/sun_disc_taps.glsl`), a tap covered when any of its pixel's four model samples is, or the scene depth there
is a surface nearer than the sea-level sphere. With no row or column of taps for an edge to cross at once, a Sun
sliding behind a panel's edge fades in 1/16 steps. The mesh lighting pass computes the same share with the same taps
from its G-buffer and draws the glare over the models' pixels, so the halo is one image across both (see
[Satellite meshes](satellite-meshes.md#the-sun-behind-a-model)). Near the Moon the disc is hidden under
the Moon's disc, glare and corona scale by `(1 - smoothstep(0, 0.02, share seen))^2` near totality, and at
totality (or with inertial lock's "Occult the Sun" coronagraph, lifted by \(r^{1.2}\) via
`photometry.corona_display_lift`) a dynamic solar corona renders out to 24 \(R_\odot\) with a solar-cycle
warped current sheet, helmet streamers, a hand-made 3D noise mip chain, and halo/limb CMEs (`SKY_LITE` keeps
the symmetric corona). See [Moon and eclipses](moon-and-eclipses.md#solar-eclipses).

### Stars, planets, comets, meteors and seeing warp

In the main render pass after the sky background:

- **Stars** (`assets/stars/star_catalog.bin`, HYG v4.1, 61,816 stars to V 8.5, 417 with IAU proper names, plus
  the Betelgeuse supernova) are gated by a per-direction naked-eye limit (`stars.sky_limit`, `stars.limit_boost`
  1.2 mag, `stars.dark_sky_extra` 1): Schaefer's rod and cone thresholds on a sky brightness that sums the natural
  sky, skyglow, twilight, moonlight, the supernova and the Reflect beams' glow (`beamGlowDome`, faded over 10–25 km
  observer altitude; only its isotropic part near a lit site while the beam light volume holds a site, as for the
  [Milky Way](#milky-way)). The
  model and its twilight numbers are on
  [Seeing a satellite from the ground](../simulation/visibility.md#the-naked-eye-limit). Under inertial camera lock ("Lock view to the stars" in
  [Sky events](../using/sky-events.md)), stars seen above the atmosphere skip the twilight gate.
- **Planets** render as points and, once equatorial radius exceeds ~1 px, as [resolved discs](../simulation/sun-moon-planets.md)
  cross-faded from 1 to 2.5 px with matched mean colours.
- **[Comets](../simulation/comets.md)** splat 3D heliocentric dust and CO+ deep-indigo `(0.16, 0.26, 0.72)` ion
  particles into a 6-level half-res RGBA16F atlas (`comet_splat.vert/.frag`, `comet_field.frag`) composited with
  an analytic Haser coma, extinction, dark-sky gate, cloud occlusion, and a brightest-channel shoulder.
- **[Meteors](meteors.md)** draw as point heads and eye-persistence streaks (fireballs/bolides up to 1 min/s
  warp).
- **Atmospheric seeing warp (`shaders/turb_warp.frag`)**: when max \(3\sigma\) angle-of-arrival displacement in
  view reaches 0.3 px, a post-scene, pre-UI 5-tap Catmull-Rom resample warps the frame through a vector
  value-noise field scaled by the refraction table's angle-of-arrival RMS × \((1 - \exp(-d/\text{aoaS}))\) ×
  \(\sqrt{\text{refraction.turbulence}}\) (eddy scale `refraction.cell_size` 1.0, sim-time speed
  `refraction.speed` 1.0), faded out from 30 to 80 km eye altitude. Not on Potato.

### Lens flare

`lensFlare()` draws ghosts and a starburst for the **Sun only**, in screen space. Its visibility is tested at
the Sun's own screen position, not the pixel's: the cloud transmittance there, `cloud.sunCloudT`, the share of
the drawn disc seen past models and surfaces (`sunDiscSeen()`, the taps clamped to the screen, any surface
counting), and the share of the Sun seen past the Moon. Every variant with a screen applies the disc share, the sky
TAA's pure-sky tiles included, and the mesh lighting pass repeats the flare over the models' pixels.

The large bokeh ghost is a disc reflected through the screen centre, drawn as three offset colour copies (the
chromatic fringe), each with the profile
\( \left(1/(1 + 32 r^2)\right)^3 \), the cube of a Lorentzian in the distance \( r \) from the ghost's centre. A
plain Lorentzian is still at half brightness 0.18 of the screen height out, so with the Sun in view from orbit its
tail lays a brown wash of about 0.05 (linear) over half the frame, enough to hide a dim earthlit station in front of
it; cubed, a ghost is a disc with an edge. Ghosts fade out as the Sun nears the screen centre
(`smoothstep(0.03, 0.12, |pos|)`). Satellites have no lens flare;
their glow is the bloom and glare of [Points, bloom and glare](points-bloom-glare.md).

## Depth output

```
t = terrain hit, else sea / far-land hit, else opaque cloud distance;  else the Moon's distance
gl_FragDepth = t >= 0 ? sceneDepthFromDistance(t) : 1.0
```

The models' composite (`mesh_composite.frag`) then writes their depth where a model covers half the pixel or more.

`SKY_TAA` writes the same value to an `rg32f` colour copy (`skyTaaHistDepthImg[2]` storing `(depth, d2Best)`);
`SKY_ENV` has no depth attachment. While still on static geometry, `sky_taa.comp` converges each pixel's depth
to the jittered sample closest to the pixel centre (resetting `d2Best` to `1e9` in motion). The encoding and the
rule it serves are on the [Rendering overview](index.md#two-depth-representations).

## Sky TAA

Temporal anti-aliasing of the whole background (terrain silhouettes, detail normals, far textures, city
glitter, the sea), all of which alias because the sky pass shades one ray per pixel. Below 100 % render scale
the same pass is a **temporal upscaler** (see [Resolution scaling](#resolution-scaling)). It runs when
`skyTaaWanted()` holds: "Temporal anti-aliasing" on, the swapchain supports transfer-destination use, and
neither weak-hardware sky tier is selected. The render scale does not enter the test.

```mermaid
flowchart LR
  A["sat_sky.frag -DSKY_TAA<br/>4 stencil buckets + Halton jitter<br/>RGBA16F + RG32F depth"] --> B["sky_taa.comp<br/>reproject, reject,<br/>clip, blend"]
  H[("history<br/>ping-pong")] --> B --> H
  B --> C["blit to swapchain"] --> D["taa_depth_restore.frag<br/>opens the main pass"]
  D --> E["points, stars, planets,<br/>lightning.frag"]
```

1. **Render.** The background renders offscreen with a Halton (2, 3) sub-pixel jitter (`cloud.taaJitter.xy`,
   in input pixels) into an RGBA16F colour target and an RG32F copy of its depth. When `sky_ap` +
   `sky_ap_limb` cover the screen (< 1000 km), `sky_tile_classify.comp` bins 32 × 32 tiles from `sceneDepthImg`
   (using material tags encoded in `.g`) into four buckets: `0 = SKY_ONLY`, `1 = OCEAN_ONLY`, `2 = TERRAIN_ONLY`,
   and `3 = MIXED_FULL`. An 8-bit stencil attachment (`VK_FORMAT_S8_UINT`, fallback `D24_S8`/`D32_S8`) clears to
   `3` (`MIXED_FULL`), a vertex-only double-rate stencil pass (`sky_tile.vert`) stamps buckets `0..2`, and each
   non-empty bucket draws one fullscreen triangle (`early_fragment_tests`, `VK_COMPARE_OP_EQUAL`) with
   `-DSKY_AP_ONLY`, compiling out the per-pixel atmosphere loop and skipping unused ocean or terrain code. The
   cycle is 8 phases at 100 % and 16 when upscaling, since each output pixel then needs more input positions. The
   input images are full-size; below 100 % the pass draws only their top-left `skyTaaInExtent()` through a
   dynamic viewport, so a change of scale recreates nothing.
2. **Resolve** (`sky_taa.comp`, 16 × 16 workgroups, one thread per **output** pixel):
    - **Analytic terrain edges.** When a ray misses terrain (or hits > 15 % farther than the half-res seed),
      `tdEdgeCoverage()` scans the true height along the ray and stores `e - 1` (gap in pixel footprints) in
      the colour alpha `[0.98, 0.995]` (moving the Moon's alpha marker range to `[0.96, 0.978]`, with opaque
      cloud at `0.8` and plume or flame light at `0.875`). Before computing neighbourhood statistics,
      `sky_taa.comp` blends such edge samples toward their world-down neighbour by `1 - e`, giving a 1-px ramp
      on every frame including motion and flashes.
    - **This frame's estimate and neighbourhood.** At 100 % the estimate is the pixel's own sample. When
      upscaling it is a Gaussian (σ = 0.6 output pixels) of the 3 × 3 input samples around the pixel, each at
      its jittered position. Either way the 3 × 3 samples give the YCoCg mean and standard deviation, and the
      mean luma **without the brightest sample** for the flash rule below. Non-finite samples are dropped (read
      as black): one NaN would otherwise spread through the history's Catmull-Rom taps into a growing block.
    - **Reprojection**, exact for a static world: the pixel's *unjittered* ray, its distance from the depth,
      the eye's motion and last frame's camera, all computed on the CPU in double in this frame's ENU. Sky
      pixels (depth 1) reproject by rotation alone.
    - **Disocclusion**: the depth the point should have had must lie within the **range** of the 2 × 2
      history depths around its old position, ± 0.004. At a silhouette the jittered samples alternate between
      sky and ground, so a test against a single texel would reject every edge pixel every frame and
      anti-alias nothing. When nothing moved this frame (below) the range also takes in this frame's 3 × 3
      depths, which hold both surfaces of an edge: a pixel on a crest seen at a low angle hits the ridge in some
      jitter phases and whatever lies beyond it in others, and last frame's 2 × 2 need not hold the depth this
      phase hit. In motion the range is the history's alone; widened by the current spread it would let history
      ghost through cloud edges while climbing.
    - **History**: a 9-tap Catmull-Rom read (bilinear alone blurs a little more every frame).
    - **Variance clip** toward the mean, a box of 1.25 σ, so anything that moves on its own (waves, clouds,
      beams, twinkling lights) cannot ghost. It is skipped when nothing moved (below).
    - **Weight**: the new sample's weight goes from "still" (0.1) to "moving" (0.35) by the larger of two
      ramps: the total reprojection motion over 0.5–4 px, and the **parallax** over 0.1–1 px. Parallax is the
      reprojection's offset from where a pure rotation would put the pixel, i.e. the eye's own movement. A
      rotation reprojects exactly, so it can keep the long history; but every frame of eye motion resamples
      the history at a fractional offset, and at the still weight about ten frames of that resampling stack
      up. Climbing or descending over a city at night the ground moves only 0.1–0.5 px a frame, and without
      the parallax ramp the pixel-sized lights smear into blotches. When the neighbourhood's mean brightens past
      the history (lightning, a sprite) the new frame is taken at once; at weight 0.1 a flash a few frames long
      would come out about ten times dimmer. When upscaling, the weight is then multiplied by the Gaussian weight
      of the nearest input sample: a sample that landed far from the pixel moves it little, and over the 16
      phases every output pixel converges to its own value.
    - **Validity**: history is dropped on a change of field of view or aspect, an eye jump over 20 km, a
      cinematic cut, or a frame that did not use TAA.
3. **Blit** the resolved, full-size image into the swapchain.
4. **Depth restore and post-TAA flash lighting.** The main pass (`renderPassLoad`) opens with
   `taa_depth_restore.frag`, which writes `abs(depth)` back with colour writes off. Stars, planets and
   satellites then draw unjittered, sharp and depth-tested over the anti-aliased background, at any render
   scale. A lightning flash's light on the clouds (`lightning.frag` mode 1) draws **after** Sky TAA from the
   half-res cloud composite, renormalizing bilinear weights over sky-classified texels of `sceneDepthTex` and
   writing `gl_FragDepth` just past the ground texels so the main pass's full-resolution depth clips ridges at
   1 px.

**When nothing moved.** The CPU tells the resolve through `eyeDelta.w` whether the whole camera is stationary:
the eye moved less than 1 cm, the view did not turn, and sim time has advanced by at most 1.5 times the frame's
duration since the last resolve (w = 2, or 3 when sim time has not changed at all; 1 otherwise, 0 without
history). Both tests read the sim time itself rather than the pause flag or the time scale: a cinematic or a
harness `path play` holds the pause flag while it sets the sim time every frame, and that is motion. When still,
the history is **not clipped**, the disocclusion range takes in this frame's depths, and the flash rule compares
against the mean without the brightest sample. A light smaller than a pixel is caught by only
some jitter phases; clipped against an otherwise dark 3 × 3 box, its accumulated light would be thrown away in the
other phases and it would blink on the jitter cycle. A lone glint on a wave facet does not raise the robust mean,
so it does not count as a flash. The decision is per frame, not per pixel: judged from each pixel's own
reprojection motion, slowly moving distant clouds would count as still while the camera climbs, and leave
trails. In motion the resolve behaves as in the steps above.

**The sea.** `sat_sky.frag` marks sea pixels in the colour target's alpha (0.5 × (1 − trail share); 1 elsewhere).
The waves move while the camera is still, so the sea keeps its clip when nothing moved and drops it only when
sim time has not changed since the last resolve (w = 3), when the waves are frozen too. On a rough sea where the
weather map rains, the **trail share** ("Storm sea trails" × a ramp on the sea state × a ramp on the rain there,
× the share not covered by cloud in front) deliberately keeps an unclipped history: the clip is blended toward
none, the weight is held at the still weight, and the flash rule leans toward the robust mean. The crests then
smear into trails like blown spray. The share fades out over 1-4 px of parallax a frame, so in flight the history
does not drag the clouds above the sea across the water. "Storm sea trails" at 0 turns this off. See
[The sea](sea.md#storm-sea-trails).

Two more marks on the sea. A **Sun-glint sparkle** the sea drew on purpose (alpha 0.6) is taken whole rather than
averaged into the history, where a lone flash would come out about ten times dimmer. Any other lone sea spark while
the eye moves (a glint on a sub-pixel wave facet caught by one jitter phase) is capped at the 3 × 3's second-largest
luma, since in motion the history does not average it away.

**Things that move on their own.** Reprojection assumes a static world, and plume or flame light has no motion
vectors. `sat_sky.frag` marks it (alpha 0.875: a composite texel flagged as emissive), and the resolve stores their depth negated so the next frame knows where they were
(`taa_depth_restore.frag` takes the absolute value). Wherever the 3 × 3 or the history's 2 × 2 holds one, the still
view's exemptions (no clip, the widened depth test) are off, so a moving rocket's flame leaves no trail. Satellite,
station and rocket models need no such rule: they are not in this image (see
[Satellite meshes](satellite-meshes.md#rendering-the-scene-meshes)).

**Unjittered city lights.** City lights are pixel-sized points that their inputs switch on and off (the night map
near zero at a city's fringe, the terrain contour, the glitter pattern), so under the jitter a light could be lit
in only one or two phases. Where the unjittered ray meets the ground at more than about 12° (\(|\cos| > 0.2\)),
the city lights read the night map, the terrain contour and their own pattern at the **unjittered** pixel's point
on the hit's tangent plane (`uvTaa0`, `taaDn`). Toward a grazing horizon that point slides kilometres for half a
pixel, so there the lights stay jittered. When upscaling, glitter points are at least one input pixel wide, so
every jitter phase sees each point.

The half-resolution cloud composite is inside this image, so cloud edges are averaged on screen too. Measured
cost at 100 %: about +1.1 ms still and +0.8 ms panning at 1600 × 900. The upscaler costs about 1 ms more than a
plain stretch.

!!! warning "Invariant"
    The main render pass's three variants (clear, load, boot) share one dependency list
    (`mainPassDependencies`). Render-pass compatibility includes dependencies; if they diverge, every draw of a
    load or boot frame is invalid against framebuffers and pipelines made with the clear pass. Run with
    `VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation` after touching any of this.

## The last draw: grain

The resolved picture is a float image, and the screen has 8 bits a channel. A dark sky's gradient would show there as rings. The draw
that puts it on the screen (`taa_restore_colour.frag`, `include/dither.glsl`) adds up to half a step of grain, which depends
on the pixel alone and so stands still. It comes after the temporal resolve, whose history would average it away. Potato's shader
adds its own. At 100% render scale with the TAA off the sky writes the 8-bit image directly, without grain. `display.sky_grain` (on;
`settings.json` only) switches it; off, the picture is copied with a blit.

## Resolution scaling

"Render scale" (50 %-100 %, Display tab) shrinks the background, not the point sources: satellites, stars,
planets, city light sprites, satellite meshes and the UI always render at native resolution. What it scales,
how the presets set it, the measured gains and the **automatic render scale** (`updateDynamicResolution()`,
off by default: 5 % steps that keep the GPU frame under 0.9 × the target frame time) are on
[Weak-hardware tiers](hardware-tiers.md#render-scale). For the sky pass:

- **The compute passes can follow it.** With "Clouds follow render scale" on (off by default; the Low, Medium,
  Planetarium and Potato presets turn it on), `scene_depth.comp`,
  the cloud march targets and the clouds' screen images are sized by `computeHalfExtent()`, half of the
  **scaled** extent, and rebuilt by `recreateComputeScaledTargets()` when it changes. The cloud march keeps
  filtering its noise at the 100 % pixel, so the clouds keep their texture, only softer. The sky pass reads these
  targets by UV or by their own size, so it needs nothing extra.
- **With the sky TAA** the background is upscaled temporally ([Sky TAA](#sky-taa)). `cloud.skyScreenW/H` is the
  input extent the pass renders into, while its detail level (terrain detail and textures, city patterns, the
  pixel footprint) follows the **output** pixel, `cloud.skyLodScreenH`, so most of the full-resolution detail
  survives.
- **Without it** (TAA switched off, or SKY_LITE and Potato), `recordPrePass()` renders the background into an
  offscreen target of the scaled size and blits it (filter chosen per format by
  `VulkanContext::bestBlitFilter()`, since linear blit filtering is an optional feature) into the swapchain
  before the main pass, which then uses `renderPassLoad` so the blit survives. Depth is not blitted
  (depth-format blits are not guaranteed), so the point draws do a manual test against the half-res
  `sceneDepthImg` (`PointDrawPC::manualTerrainTest`) and occlusion by terrain is half-resolution on this path.
- **`gl_FragCoord` is relative to the current target.** Any normalised UV in `sat_sky.frag` derived from
  `gl_FragCoord` divides by `cloud.skyScreenW/H` (the size of whatever target this draw renders into), never
  by an assumed full-resolution constant.

## Shader variants

`sat_sky.frag` is compiled across several variants (`CMakeLists.txt`):

| SPIR-V | Defines | Use |
|---|---|---|
| `sat_sky.frag.spv` / `sat_sky_clip.frag.spv` | none / `TD_CLIPMAP SKY_AP_TEX` | the main view without TAA, and the plain low-res prepass below 100 % render scale |
| `sat_sky_taa.frag.spv` / `sat_sky_taa_clip.frag.spv` | `SKY_TAA` (+ `TD_CLIPMAP SKY_AP_TEX`) | the fallback TAA path (above 1000 km or with `sky_ap` / `sky_ap_limb` off) |
| `sat_sky_taa_only.frag.spv` | `SKY_TAA SKY_ONLY SKY_AP_TEX SKY_AP_ONLY` | stencil bucket 0: pure sky (compiles out per-pixel `N_VIEW` loop, ocean, and terrain) |
| `sat_sky_taa_ocean.frag.spv` | `SKY_TAA SKY_OCEAN_ONLY SKY_AP_TEX SKY_AP_ONLY` | stencil bucket 1: pure open ocean |
| `sat_sky_taa_terrain_clip.frag.spv` | `SKY_TAA TD_CLIPMAP SKY_AP_TEX SKY_AP_ONLY SKY_TERRAIN_ONLY` | stencil bucket 2: pure dry land (compiles out the ocean wave/reflection/glint block) |
| `sat_sky_taa_mixed_clip.frag.spv` | `SKY_TAA TD_CLIPMAP SKY_AP_TEX SKY_AP_ONLY` | stencil bucket 3: mixed coastal/horizon tiles |
| `sat_sky_lite.frag.spv` | `SKY_LITE` | a cut-down sky over a smooth Earth, for no preset (a Custom mask with bit 524288, the cheap background of a photo's scene render): see [Weak-hardware tiers](hardware-tiers.md) |
| the `_nc` variants | `SKY_NO_CLOUDS` | Planetarium: the full sky without the clouds' code |
| `sat_sky_env.frag.spv` | `SKY_ENV` | environment-probe cube faces and the model viewer's background, rendered from a satellite's position |
| `sat_sky_refl.frag.spv` | `SKY_ENV SKY_REFL` | sharp mirror reflections, per mesh instance |
| `sat_sky_minimal.frag.spv` | (own file) | the Potato tier |
| `sat_sky_phone.frag.spv` | (own file) | Planetarium and Full on a phone, and the Lite preset: see [The phone's picture](phone.md) |

**SKY_ENV** renders the sky from another position (`pc.obsECEFDir` = the satellite's direction, w its
altitude). Everything screen-space is cut: the half-res cloud, depth and mesh targets, the sky-glow bins, the
ocean glints, the beam ground spots. The flat cloud layers draw at full weight, the aurora gets a short march
of its own, the Sun disc and lens flare are left out, and the output is pre-exposure HDR. The display-space
terms (Milky Way, zodiacal light, stars) follow the rules of **the view that will show the result**: they are
divided back by that view's exposure and gated by its Sun glare, both packed into `sunDirENU.w`. Stars are drawn
by the shader itself here (`envStars()`, from a binned copy of the catalogue), since the main view's stars are
point sprites no probe would see.

**SKY_REFL** additionally reads the mesh reflection G-buffer and discards every pixel that is not a
mirror-smooth pixel of the current instance; its view direction is the reflected ray stored there. See
[Satellite meshes](satellite-meshes.md#sharp-mirror-reflections).

## Settings

| UI label (tab) | `settings.json` key | Default |
|---|---|---|
| Rayleigh gain (Atmosphere) | `clouds.atmos_rayleigh_gain` | 0.98 |
| Mie/haze gain (Atmosphere) | `clouds.atmos_mie_gain` | 1.0 |
| View samples (min) (Atmosphere) | `clouds.view_samples_min` | 6.5 (6 on Low, Medium and Planetarium) |
| View samples (max) (Atmosphere) | `clouds.view_samples_max` | 160 (96 on Low, Medium and Planetarium) |
| Light samples (Atmosphere) | `clouds.light_samples` | 2.4 |
| Sun size (× real) (Sky) | `clouds.sun_size` | 1.0 (0.25–4) |
| Sunset colour (0 old, 1 measured) (Atmosphere) | `clouds.sunset_colour` | 1 |
| Cirrus self-shadow (Atmosphere) | `clouds.cirrus_self_shadow` | 1 |
| Haze by place (0 same everywhere) (Atmosphere) | `clouds.haze_by_place` | 0 |
| Zodiacal gain (Atmosphere) | `clouds.zodiacal_gain` | 0.0023 |
| Zodiacal width (deg) (Atmosphere) | `clouds.zodiacal_width_deg` | 10 |
| Orbit colour grade (Atmosphere) | `clouds.orbit_grade` | 1.0 |
| Exposure (EV) (Photometry) | `clouds_v2.exposure_ev` | 0.95 |
| Tonemap (0 exponential / 1 AgX) (Photometry) | `clouds_v2.tonemap` | 1 |
| AgX saturation (Photometry) | `clouds_v2.tonemap_saturation` | 1.4 |
| AgX contrast (Photometry) | `clouds_v2.tonemap_contrast` | 1.5 |
| AgX range (Photometry) | `clouds_v2.tonemap_range` | 1.4 |
| Highlight roll-off (Photometry; the exponential curve only) | `clouds_v2.highlight_rolloff` | 0.88 |
| Auto exposure (day) (Photometry / View popup) | `clouds_v2.auto_exposure` | 1.0 |
| Auto exposure target (Photometry / View popup) | `clouds_v2.auto_exposure_target` | 0.40 (0.20–0.60) |
| (no UI) the auto exposure keeps whites below white | `clouds_v2.highlight_protect` | 1 (0–1) |
| White balance (Photometry) | `clouds_v2.white_balance` | 0.6 |
| White balance from the eye (Photometry) | `clouds_v2.white_balance_at_eye` | 1 |
| White balance cloud sun (Photometry) | `clouds_v2.white_balance_cloud_sun` | 0 |
| White balance holds to (deg) (Photometry) | `clouds_v2.white_balance_hold_deg` | 2.5 |
| Extinction (Photometry) | `photometry.extinction_coeff` | 0.18 |
| Skyglow (Light Pollution), x calibrated (Photometry) | `photometry.skyglow_gain` | 1.0 |
| Milky Way gain (ground / space) (Photometry) | `photometry.milky_way_gain_ground` / `_space` | 0.18 / 0.80 |
| Milky Way contrast (space) (Photometry) | `photometry.milky_way_contrast_space` | 1.25 |
| Milky Way night vision / star clouds / zoom detail | `photometry.milky_way_night_vision` / `_star_clouds` / `_zoom_detail` | 0.33 / 1.0 / 0.91 |
| (no UI) photo mode's colours for the eye's night sky | `photometry.eye_photo_colours` | 0 (0–1) |
| Sky model (0 single / 1 multi-scatter + ozone) (Clouds) | `clouds_v2.sky_multiple_scattering` | 1 |
| Ground albedo (sky light) (Clouds) | `clouds_v2.sky_ground_albedo` | 0.19 |
| (no UI) night transmittance volume (Moon / supernova) | `clouds_v2.night_volume` | 1 |
| God rays (Weather) | `clouds_v2.godrays` | 1.0 (0–1) |
| Terrain god rays (0/1) (Weather) | `clouds_v2.terrain_godrays` | 1 |
| Haze near clouds (Weather) | `clouds_v2.haze_aloft` | 1.9 |
| God-ray froxels (0/1) (Weather, Rebuild experiments) | `clouds_v2.godray_froxels` | 1 |
| God ray reads (near, 8 = full) (Weather, Rebuild experiments) | `clouds_v2.godray_reads` | 8 (2–8; 4 saves 0.5–1.1 ms of the sky pass) |
| Aerial perspective volume (0/1) (Weather, Rebuild experiments) | `clouds_v2.sky_ap` | 1 |
| (no UI) orbital/horizon limb AP volume | `clouds_v2.sky_ap_limb` | 1 |
| Aerial perspective horizon band (deg) (Weather, Rebuild experiments) | `clouds_v2.sky_ap_band_deg` | 2 |
| (no UI) the loop's step multiplier inside the band | `clouds_v2.sky_ap_band_steps` | 1 |
| Temporal anti-aliasing (Display) | `display.sky_taa` | on |
| (no UI) | `display.sky_taa_weight` / `display.sky_taa_weight_moving` | 0.1 / 0.35 |
| Render scale (Display) | `display.render_scale` | 1.0 (the preset sets it) |
| Clouds follow render scale (Display) | `display.clouds_follow_render_scale` | off (the lighter presets turn it on) |
| Storm sea trails (Ocean) | `clouds.ocean_storm_trails` | 1.0 |

The graphics presets override the sample counts and render scale; see
[Graphics settings](../using/graphics-settings.md). The automatic render scale's settings are listed on
[Weak-hardware tiers](hardware-tiers.md#settings).

## Where in the code

- `shaders/sat_sky.frag`: `main()`, `skyAgX()`, `evalCloudLayer()`, `lensFlare()`, `solarCoronaAt()`,
  `beamSkyRatio()` and `bvAnySite()` (the beams' sky brightness).
- `shaders/include/sky_atmos.glsl`: `atmHalfAvg3()`, `atmStepAttn()`, `optDepth()`, `sunPathTauExact()`,
  `earthShadowSpan()`, `earthShadowLit()`, `skyZenithSky()`, `cityGlowLum()` (shared by the sky pass and
  `sky_ap.comp`).
- `shaders/include/ozone.glsl` (`atmOzoneBand()`), `src/simulations/SatelliteSimAir.cpp` (`airMieGain()`, haze by place).
- `shaders/sky_ap.comp`, `shaders/include/sky_ap.glsl`: the aerial-perspective + limb 3D LUT (`skyApSlice()`,
  `skyApNorm()`, `skyApRead()`, `skyApLimbCoord()`, `skyApBand()`).
- `shaders/sky_tile_classify.comp`, `shaders/sky_tile.vert`: Sky TAA 32 × 32 stencil bucket classification and
  stencil stamp.
- `shaders/include/cloud_lightning.glsl`: `cv2FroxJitter()`, `cv2GodFroxT()`, `cv2StvTFine()`, `cv2TerrSunTFine()`
  (the god rays), `cv2SkyPsiAt()` (multiple scattering); `shaders/cloud_v2_froxel.comp` fills the froxels and
  `shaders/cloud_v2_sunlut.comp` bakes \(\Psi\).
- `shaders/sky_taa.comp`, `shaders/taa_depth_restore.frag`, `shaders/taa_fullscreen.vert`, `shaders/lightning.frag`.
- `shaders/turb_warp.frag`, `shaders/smoke_layer.comp`, `shaders/nlc_shell.comp`, `shaders/plume_shell.comp`.
- `shaders/include/darksky.glsl` (the sky-brightness model: `darkSkyTwilightMag()`, `darkSkySkyMag()`,
  `darkSkyVis()`), `shaders/include/atmosphere.glsl` (`atmColumn()`, `atmOzoneTau()`),
  `shaders/include/common.glsl` (`atmRayScatK()`).
- The natural night sky and the eye's night colours: the `SKY_NIGHT_VEIL` and `SKY_EYE_PHOTO_COLOURS` blocks of
  `shaders/sat_sky.frag`; the tints are filled from `src/photo/SkySpectrum.cpp` (`photo::cityGlowRgb()`,
  `photo::lampMixAt()`).
- The Milky Way texture: `createMilkyWayBaked()` in `src/simulations/SatelliteSim.cpp`,
  `tools/make_milky_way.py` (the glow file, and `--gaia-level` for `assets/textures/milky_way_gaia.bin`),
  `tools/photo/mw_colour.py` (the colour table).
- `src/simulations/SatelliteSimCloudsV2.cpp`: the froxel and aerial-perspective dispatches in `recordCloudsV2()`,
  `ensureSkyAp()`.
- `src/simulations/SatelliteSimSkyTiles.cpp`, `src/simulations/SatelliteSimTurbulence.cpp`,
  `src/simulations/SatelliteSimTerrainRaster.cpp`, `src/simulations/SatelliteSimSmokeLayer.cpp`,
  `src/simulations/SatelliteSimPlumeShell.cpp`.
- `src/simulations/SatelliteSim.cpp`: `buildSkyDrawPC()`, the `CloudParams` fill in `recordCompute()`,
  `recordPrePass()`, `recordSkyTaa()`, `skyTaaWanted()`, `skyTaaInExtent()`, `computeHalfExtent()`,
  `recreateComputeScaledTargets()`, `updateDynamicResolution()`, `readExposureMeter()`, `skyExposure()`,
  `recordExposureMeter()`, `recordScreenshotCopy()`, `recordPostPreUiDraw()`.
