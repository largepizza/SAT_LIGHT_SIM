# Weather, rain, lightning, fog

This page covers the weather effects built on the [cloud field](field.md): rain shafts and the precipitation an
observer stands in (rain, sleet, snow and diamond dust as particles in the world, blown by the surface wind),
lightning and the thunder it makes, fog, dust and ice fog, the Sun hidden behind clouds, the clouds' shadows on the
air (god rays), and how the weather cube is re-baked as time runs. The weather map itself (coverage, cloud types,
precipitation, evolution over time) is described in [The cloud field](field.md); the clouds' shadows on each other
in [The cloud march](march.md). Storm objects (towers, anvil shields, cyclones, tornadoes) are on
[Storms in the cloud field](storms.md).

Most of these effects are fed by one compute pass, `cloud_v2_lightning.comp`, which runs before the march each
frame and writes the clouds' flash buffer (`CV2FlashBuf`, `shaders/include/cloud_lightning.glsl`):

```mermaid
flowchart LR
  subgraph LP[cloud_v2_lightning.comp]
    W0[workgroup 0:<br/>flash list, up to 128]
    T1[thread 1:<br/>eye Sun ray, ice fog at eye,<br/>light on a drop at the eye]
    T2[threads 2-5:<br/>tornado column probes]
    W14[workgroups 1-4:<br/>32×32 rain map around the eye]
    WS[workgroups 5 on:<br/>Sun transmittance volume]
    WV[last 4 workgroups:<br/>cloud over the ground]
  end
  W0 --> HB[host: channels, glow emitters,<br/>thunder sources]
  HB --> LD[lightning.vert/.frag]
  T1 --> SC[host: sunCloudT →<br/>Sun disc, glare, bloom]
  T1 --> DR[rain_particles.vert]
  W14 --> DR
  W14 --> RA[host: rain ambience, rain wind]
  T2 --> TN[host: tornado funnels]
  WS --> MA[cloud_v2_march.comp key light,<br/>fog and dust]
  WS --> FX[cloud_v2_froxel.comp → sat_sky.frag god rays]
  WV --> GR[sat_sky.frag: ground light]
```

The flash buffer lives in device-local, host-visible memory when the device offers it (system RAM otherwise;
`SATLIGHTSIM_FLASH_HOSTMEM=1` forces it): every lit cloud sample and the sky pass's god rays read it, and in system
RAM those reads cross the PCIe bus. Lightning and the drops at the eye are drawn in the main render pass after the
sky's temporal AA, at full resolution, so neither the cloud history nor the sky's history smears them.

## Rain shafts

Rain shafts are part of the field: below a cloud's base, where the weather map precipitates and a cloud body is
drawn over the column (`cv2FieldLow()` scales map rain by `smoothstep(0, 0.08, mBase)`, where `mBase` is the
body's margin at its base before lobes; sub-pixel footprints keep the mean), the low layer returns rain curtains
instead of cloud ([The cloud field](field.md)). Heavy rain falls in a core under each dominant storm tower's body
(`gCv2RainCore`), reaching up to the field's drawn base (`gCv2BaseLow`) with no clear gap below the cloud, a little
longer downwind; a storm's forward flank and a squall line's trailing region rain from the stratiform deck the storm
stamps into the weather cube ([Storms](storms.md#the-weather-bakes-storm-stamp)). Lighter, intermittent rain falls
wherever the map's precipitation says; inside a storm's envelope only the storm's own rain falls. Drops at the eye,
the radar and the curtains all read this one field.

In the march a rain sample is cheap (no fine steps, one sample standing for four coarse steps below the cloud base
where `f.rain > 0.9 && f.hf <= 0`, while the 400-m rain floor inside and above thin cloud is marched like cloud so
thin cloud margins over rain are never stepped over) and uses a two-step light march with the rain phase: a
sub-degree diffraction spike plus a broad refracted lobe, with the primary and secondary rainbows
([The cloud march](march.md)). Lit through the cloud above, a shaft is dark under a Cb and bright at its sunlit
edge, which is where rainbows show: at storms near the terminator, with a low Sun behind the observer. A clear bow
needs dense shafts (controlled by "Rain", default 1.0). Where the shafts' air is below freezing they are snow,
which shows ice optics and no bow.

What stands behind a shaft, a cloud or a hill, shows through it by the shaft's transmittance alone, so rain veils the
distance. Rain takes no part in the sky light a thin cloud lets through
([The cloud march](march.md#the-skys-light-through-a-cloud)); counted as thin cloud, a shower would let bright clouds
shine through it.

The Reflect beams light the shafts at night by the same rule (`beamFinish()`). Their phase follows the temperature
of the shafts' air, 500 m above the ground under the eye (`cv2.precip.w` is its liquid share): liquid rain shows the
bow opposite the satellites; snow takes the snow phase, with ice halos from the crystal-optics table (`cv2IceOptics`)
and no bow. Light pillars rising from the beams' ground spots (ice plates reflecting the lit snow below) are not
modelled.

## Precipitation at the eye

Near the observer, rain, sleet, snow and diamond dust are drawn as **particles**: individual drops in the world,
not streaks attached to the camera, so walking moves through the rain. They are one instanced draw
(`rain_particles.vert/.frag`, recorded by `recordRainParticles()`) in the main render pass after everything
else, that is after the sky's temporal AA has resolved the frame. A drop is far smaller than a half-res cloud
texel and moves several pixels a frame; drawn into the cloud composite it would be fattened and smeared by both
histories. The particles are the near part of the rain volume, drawn one particle at a time: beyond their reach the
march's rain shafts carry the rain.

Nothing is stored per particle. Every particle is built in the vertex shader from its instance index and a hash, so
the draw needs no buffers beyond the flash buffer's rain map and lighting terms.

### Temperature: rain, sleet or snow

The air temperature at the eye (`SatelliteSim::cv2EyeTempC`, computed in `fillCloudsV2Params()`) is a simple
climate model:

\[
T = -18 + 45\cos^{1.5}(\text{lat}) + \min(0.25\,|\text{lat}|,\ 15)\cdot s - 6.5\,h_\text{km}
\]

in degrees C, where \(s\) is the season (+1 at local midsummer, from the Sun's declination in that hemisphere)
and \(h\) the eye's altitude. That gives about 27 C at the equator, 9 C at 45 deg and −12 C at 75 deg at sea
level. The **liquid share** is `smoothstep(−1, 2.5, T)`: all snow below −1 C, all rain above 2.5 C, and in
between each particle is a drop or a flake by its own hash (**sleet**). The distant rain curtains stay rain; only
the eye's precipitation changes type.

### The rain map

Workgroups 1 to 4 of the lightning pass fill a 32 × 32 map of 40 m cells (±640 m) around the eye, at the eye's
height: each cell evaluates `cv2Field()` (no erosion) and stores the rain rate,
\( \text{rain} \times \operatorname{clamp}(\sigma / 0.0012, 0, 1) \), from 0 (none) to 1 (a Cb core). Each
workgroup also stores its maximum. On the host, the previous frame's maxima decide whether to draw at all (rain
near the eye, or else diamond dust in sunshine). In the shader every particle reads the map at its own position
(`cv2RainMapAt()`, bilinear), so walking toward a shaft its drops appear in the far boxes before the observer is
inside it. A ~6 s value noise in sim time (`cv2RainBurst()`, 0.35 to 1) makes showers come in bursts. The host copies
the map out of the flash buffer in one block before reading it (single reads of device memory cross the bus).

### Nested world-fixed boxes

The particles live in a local frame fixed to the nearest 0.25 deg point on the ground (`cv2.rainE/N/U`); the eye's
position in it is computed in double and wrapped to 1024 m, which every box size divides. Level k is a box of
side \( L = 4\ \text{m} \times 2^k \) holding \( N_0 \times 2^k \) particles, where \(N_0\) is "Drop particles
(x1000, nearest box)" (16 000). Each particle wraps within its box as it falls and drifts, so the box always
surrounds the eye. Level k is drawn over distances \([L/4, L/2]\) from the eye (level 0 from the eye itself,
fading in from 8 to 25 cm), cross-faded with the next level over \([0.4, 0.5]\,L\). "Drop reach (m)" (33, at
most 64) sets the number of levels, the last one ending at the reach: 5 levels and 496 000 instances at the
defaults, most of them culled in the vertex shader where there is no rain.

Each level holds twice the particles in eight times the volume, so particles thin out with distance by design; each
far particle stands for more real drops (from about a dozen in the nearest box to thousands in the farthest).

### Sizes and fall speeds

| Particle | Size | Fall speed |
|---|---|---|
| raindrop | the **area-weighted** Marshall-Palmer distribution, Gamma(3, Λ), 0.5 to 6 mm | terminal velocity \( v = 9.65 - 10.3\,e^{-0.6 D} \) m/s (Atlas): ~4-7 m/s for the drops seen |
| snowflake | an aggregate of 2 to 8 mm | 0.8 to 1.4 m/s, fluttering ±3 to 9 cm |
| diamond dust | a 0.15 mm ice plate, tumbling | 0.25 to 0.45 m/s |

Every particle carries the same share of the rain's geometric cross-section (below), so a particle's size is drawn
from the distribution of cross-section, \( D^2 e^{-\Lambda D} \), not the number distribution. Λ follows the rain
rate round the eye (`RainDrawPC::dropLambda` \( = 4.1\,R^{-0.21} \)): 2.5 /mm at 10 mm/h, 1.7 at 60 mm/h, so heavier
rain falls faster through its bigger drops.

**Raindrops are redrawn.** Each rain particle is redrawn at a new place every "Drop persistence" (60 ms of sim time),
each at its own phase and faded over its epoch's ends, so the field never pulses. A far particle stands for thousands
of real drops; kept as one body it would creep across the screen as a lump a few pixels a frame. Redrawn, every frame
holds unrelated streaks, as a camera sees rain. Flakes and diamond dust are followed for good (a flake is seen as a
flake) and take 0.35 of the shutter, so a flake in a breeze draws as a flake, not a dash.

### Motion

The fall and the wind are **integrated over sim time on the CPU** (`updateRainMotion()`, in double) and handed
to the shader as phases wrapped to 1024 m (`cv2.rainMotion`, `cv2.rainWind`). A particle's fall offset is its
terminal speed, quantised to 1/64 m/s, times the shared fall phase, so the shader can take the phase modulo its
box exactly. Integrating rather than evaluating \( v\,t \) is what lets the speed and the wind change smoothly:
with \( v\,t \) every change of v or of the wind would move every particle at once. Pausing stops the rain;
reversing time runs it backwards.

- **Fall.** "Drop fall speed (x physical)" (1) × each drop's terminal velocity. Ice particles fall on a phase of
  their own (`cv2.snowMotion`) at that factor capped at 1.5.
- **Wind.** The **surface wind** at the eye (`surfaceWindAt()`, a pure function of place and sim time, eased over
  0.25 s), the sum of:
    - a **mean wind** at eye height, from a slow value noise over place and hours: median about 1.4 m/s, up to about
      6 m/s, any direction ("Surface wind (x)");
    - the **storm towers' outflow** within 60 km, away from each tower, strongest a few km out, by its strength
      (a flanking tower half), capped at 1.5 × "Storm outflow (m/s)";
    - a **tropical cyclone's** wind field: rising linearly to the radius of maximum wind, \( (r_\text{mw}/r)^{0.6} \)
      beyond, cyclonic and turned 20 deg inward, 0.7 of vmax at the eye's height, calm in the eye;
    - **gust fronts**: events hashed per 15 s bin of sim time and 2 deg cell, each a 1-2 s rise to +50-100 percent of
      the wind plus more near storms and in heavy rain (at most +10 m/s), turned 15-40 deg, decaying over 5-20 s. A bin's
      chance is ~0.1 in calm, dry air (a gust every ~2.5 min) to ~0.45 in a downpour by a storm (~30 s apart), faded in
      with the conditions so a change never pops a gust in mid-decay ("Gust fronts");
    - small continuous **turbulence** ("Wind turbulence").
- **Shower outflow.** Rain also blows away from the rain map's rain-weighted centre (the shower's core), at
  0.25 × "Storm outflow" × the rate, 0.3 of that for snow.
- **Snow** drifts with the same wind × "Snow drift (x surface wind)" (0.7), integrated separately; flakes flutter on
  two slow oscillations of their own.

The surface wind also drives the ambience (`gust`, `surface_wind`, `rain_driven`; below) and, near a cyclone, the
sea state ([The sea](../sea.md)).

### Coverage is conserved

A particle is drawn as the **streak** it sweeps over the shutter time "Drop shutter (ms)" (33): its own fall and
drift relative to the eye, including the eye's own velocity (capped at 30 m/s; a jump of more than 2 km/s, such
as a Go to, counts as no motion). The streak's pixels together cover the particle's real cross-section, so each
pixel's alpha is the share of the exposure the particle spent on it, and its drawn width is its real width or one
pixel, whichever is larger.

Each particle carries the rain's real geometric cross-section per m³ divided by the particle density at its
level. For rain the cross-section is Marshall-Palmer's (\( N_0 = 8000\ \text{m}^{-3}\text{mm}^{-1} \),
\( \Lambda = 4.1 R^{-0.21} \)) at a rain rate \( R = 60\,r^{1.5} \) mm/h (a light shower, r = 0.2, is about
5 mm/h; a Cb core, r = 1, 60 mm/h); snow carries four times that; diamond dust half the ice fog's extinction.
Summed along a ray, the particles' coverage is the rain's optical depth. The share of particles drawn is
\( \sqrt{r/0.5} \), each fading in and out over its own hash band as the rate changes, so nothing pops.

Where one particle would carry so much coverage that it draws as a bright dot (far away, heavy rain: alpha 0.12
to 0.35) it fades out, and the rain volume carries that distance alone; real rain there is a haze, not grains. A
streak that would need more than 0.8 coverage widens instead of becoming opaque. "Drops at the eye
(visibility)" (3.1, up to 10) multiplies the alpha: 1 is physical.

### Light

A particle is lit the way the cloud march lights a rain sample at the eye, so the drops and the rain volume beyond
them agree. Thread 1 of the lightning pass computes the terms once per frame:

- `cv2RainKey`: the Sun through the clouds toward it (the eye's Sun ray, [below](#the-sun-behind-clouds)) and
  the Earth's shadow, or at night the Moon dimmed by the column above at its slant; an eclipse dims it.
- `cv2RainAmb`: the zenith sky through the cloud above (two-stream diffuse transmission of the column's optical
  depth, as the march's ambient), plus the ground and horizon, the key light's bounce off the ground, city light
  at night, and the light of every lightning flash at its distance, so a close strike in a downpour lights every
  drop. Its hue is the zenith's only in proportion to the column's diffuse transmission, and at most 60 percent of
  it; the rest arrives white, as light that came down through thick cloud does. Under a Cb the drops are grey, not
  sky-blue.
- `cv2RainKeyDir`: the direction to the key light, and the liquid share.
- `cv2.beamEye`, `cv2.beamEyeDir` (computed on the CPU, in double, from the cloud-light list): the Reflect beams'
  irradiance at the eye in Suns × "Beam light on cloud" × the night share, and its irradiance-weighted direction
  toward the satellites. It is the march's `beamGather()` evaluated at the eye. Standing in a beam, the drops show
  the bow opposite the satellites and flakes and ice crystals glint around them.

Copies of the Sun / sky table's `sunTransmit`, `sunColorAt` and `skyZenithAt` live in `cloud_v2_lightning.comp`
for this and must be kept in step. The terms are divided by the frame's white balance, because the particles are
drawn after it.

Each particle scatters through the volume's own phase function (`shaders/include/cv2_optics.glsl`, shared with the
march):

- **Raindrops** take the rain phase, a diffraction spike plus a broad refracted lobe, and the rainbow optics:
  drops 42 deg from the antisolar point flash the bow's colours, drops toward the Sun glow in its diffraction
  lobe.
- **Snowflakes** take the snow phase (broad lobes, ice optics and the pillar) plus a plate glint: each flake is
  tilted up to about 12 deg from level and turns as it flutters, flashing when its face mirrors the key light into
  the eye.
- **Diamond dust** draws only the glints of plates tumbling in every orientation, with no diffuse light; it does
  not occlude.

For ice halos across cirrus, snow shafts, diamond dust and eye particles, `cv2IceOptics` samples
`assets/textures/ice_optics.rgba8` (a 244 × 277 × 31 RGBA8 table, 8.4 MB, Monte-Carlo ray-traced through hexagonal
ice prisms by `tools/make_ice_optics.py`) across five crystal populations: random columns (22 deg halo), compact
random crystals (46 deg halo), flat plates (sundogs, parhelic circle, circumzenithal and circumhorizon arcs,
subsun, subparhelia), singly oriented columns (tangent, circumscribed, supralateral and infralateral arcs) and
Parry-oriented columns (Parry arcs). The table is indexed by scattering angle, azimuth and light elevation over the
crystals' own vertical (from orbit, the ice sample's vertical; light from below produces the mirror pattern) and
weighted by region habit (`cv2IceHabit`, controlled by "Ice optics: column share" 0.33 and "Ice optics: Parry
share" 0.14). "Ice optics: traced crystal table" (1) switches between the traced table and the analytic lobes (which
also stand in if the asset is absent); the sun pillar stays analytic (wobbling plates).

The fragment shader (`rain_particles.frag`) reads the resolved background from the sky TAA's two history colour
images with one `texelFetch` (bindings 4 and 5; current image bit and availability flag in push-constant
`obsECEFDir.w`), floors each particle's contribution at `kCv2PrecipFloor` (1.3) × the background radiance × its
alpha under a white ceiling (`y + bg (1 - a) <= 1`), applies the sky's tonemap (with its highlight roll-off) and
blends **premultiplied** (`ONE, ONE_MINUS_SRC_ALPHA`). Particles dimmer than their background thus add a subtle
brightening (`bg × (1 + 0.3 alpha)`) instead of subtracting light into black silhouettes against bright clouds; when
the sky TAA did not run that frame or for diamond dust (alpha 0), the floor is skipped. Particles are depth-tested
against the unified scene depth at their range, so terrain, opaque cloud and meshes in front hide them. Below
100 percent render scale with the sky TAA off they test the half-res scene depth instead.

The draw happens only when the lightning pass ran this frame, the eye is below 6 km, and the previous frame's
map held rain (or there is diamond dust in sunshine). It costs about 0.35 ms for rain and 0.2 ms for snow at the
defaults (RTX 3070 Ti, 1600 × 900), about 0.8 ms at a 64 m reach.

!!! note "Known overlap"
    The march's rain volume is not cut at the particles' reach, so the rain within the nearest few tens of
    metres is counted twice (an optical depth of about 0.02 to 0.05).

### Hand-off to sound

The host reads the rain map's central 6 × 6 cells (±120 m), times the liquid share of precipitation from the
eye temperature, eased over 2 s, as the `rain` ambience driver. The surface wind gives three more: `gust` (the gust
fronts' envelope, 0 calm to about 1.5), `surface_wind` (its speed / 15 m/s) and `rain_driven` (the rain rate pushed up
to 60 percent by a gust, read by the rain layer's intensity). The `wind_gust` layer swells with `gust`, so the roar
rises with the gust the rain is seen to lean in. Rain and thunder are both procedural; there are no sample files for
them. See [Ambience](../../sound/ambience.md).

## Lightning

Lightning is split between the GPU and the host. The GPU decides **which** flashes happen, from the storms and
clouds it draws; the host builds what each flash **looks** and **sounds** like from its record; a full-resolution
draw after the sky TAA puts it on screen.

```mermaid
flowchart LR
  LP[cloud_v2_lightning.comp<br/>workgroup 0: flash list] -->|host-visible,<br/>read next frame| UB[updateLightningBolts:<br/>channel tree per new flash]
  UB --> GPU[GpuBoltFlash + GpuBoltSeg buffers]
  UB --> TS[addThunderSource:<br/>the channel as a sound source]
  GPU --> DR[lightning.vert/.frag:<br/>glow, then channels]
  TS --> ST[thunderStep: sound shells<br/>reaching the listener]
  ST --> SY[thunder synth]
  LP --> RA[thread 1: flash light<br/>on the drops at the eye]
```

### Where flashes come from

Workgroup 0 of the lightning pass (256 threads) walks three sources around the observer, out to the horizon of
12 km cloud tops:

- **Storm towers.** The storm buffer's towers ([Storms](storms.md#towers)); only **dominant**, anvil-reaching
  towers flash (around a hurricane eye, the ring of eyewall tower objects still produces flashes even though the
  cloud eyewall is drawn by the storm mass). Their rate is "Lightning rate: Cb towers (/min each)" (3.7) ×
  `smoothstep(0.35, 0.75, strength)` × the storm's kind multiplier (air-mass 1, multicell 2, supercell 12,
  squall line / MCS 3 per tower, tropical cyclone 0.35), capped at 240/min with up to three flashes per tower per
  slot. Each tower's kind rides in the low three bits of its integer reach.
- **Storm regions.** A fixed equal-angle lattice of 64 × 64 regions on each of the six cube faces of the drifted
  sphere, about 156 km across, the same at any eye altitude (only how far out it is walked changes, so climbing
  or descending never reshuffles the flashes). Candidates are drawn at "Lightning rate: storms (/min per 20 km)"
  (3.0, scaled by region area and the storm kind's share: air-mass 0.15, multicell 0.3, supercell / line systems
  1.0) inside a storm's deep cloud away from its dominant towers (flanking towers, thick anvil near the core, line
  cells). Each candidate passes a column probe (`cv2Field()`) and never flashes in clear or storm-free map regions.
- **Heavy-rain lightning zones.** The lightning pass's last 96 workgroups maintain a zone map over 1/16th of the
  globe per frame (full globe in 16 frames) across 6 × 256 × 256 cube-face storm bins (~39 km) within the eye's
  reach. Bins with weather-map rain above 0.08 and air temperature at 500 m AGL at least 2.5 C (skipping snow
  and mixed-precipitation zones) probe up to 4 columns for a continuous raining cloud-and-rain run at least 2 km
  deep containing cloud and topping above 0.25 of Cb height. Passing bins store their base, top and rain rate and
  set a 16-bit mask in their 156 km region. Lattice 2 draws candidates in those zone bins outside any storm tower's
  reach at "Lightning rate: heavy rain (/min per 20 km)" (6.0), taking one midpoint field sample and an ordinary
  storm's cloud-to-ground share. The Weather window's world flash-rate estimate counts towers and storm regions and
  excludes this source because the zone map covers only the eye's reach.

The schedule is hashed from the source and a 2 s slot of **sim time**; the current and the previous slot are
evaluated. It is deterministic and reversible: replaying or reversing time shows the same flashes, and with time
paused a flash stays frozen (harness `time add 0.25` steps through one).

**The column probe.** Each live flash in storm towers and storm regions samples `cv2Field()` at 16 heights from
150 m above the ground to above the tropopause (the Cb type's top + 1.5 km) and takes the lowest and highest heights
holding cloud (density without rain or thin ice above 4e-4 /m) as the base and top of the cloud **actually drawn**
there. With no cloud, or less than 1.5 km of it, there is no flash.

**Kinds.**

| Kind | Share | Where |
|---|---|---|
| cloud-to-ground (1) | "Cloud-to-ground share" (0.30; supercells take 0.4× of this) | origin at 25 to 45 percent of the cloud's depth; ground point 1.5 to 9 km aside |
| spider lightning (3) | 4/7 of remaining non-CG flashes | 150 m under the cloud base, spreading near-level |
| in cloud (0) | 3/7 of remaining non-CG flashes | 30 to 75 percent of the cloud's depth |
| red sprite (2) | "Lightning sprites (chance)" (0.013) per ground stroke | about 75 km up, within about 15 km of the stroke |

**Timing** (`cv2FlashIntensity()`, `include/cloud_lightning.glsl`): a 50 ms stepped leader with no brightness of
its own, then for a ground stroke 1 to 4 return strokes (sharp pulses decaying over 35 ms) over a fading
continuing current, lasting 0.25 to 0.85 s in all; an in-cloud flash flickers through 2 to 6 softer pulses
(60 ms) over 0.35 to 1.15 s. A sprite starts 4 ms after the return stroke, rises over 12 ms and decays over
about 70 ms. Up to 128 flashes are listed (`kCv2FlashMax`), each a 96 B record (`CV2Flash`): origin and ground point
as Earth-fixed direction + altitude (`.e`/`.f`), kind, id, shape seed, age, distance, cloud base and top, strength
and duration.

### The channel

`updateLightningBolts()` reads the previous frame's list, only if the lightning pass wrote it last frame (a stale
list would hang on screen). For each new flash `buildBoltTree()` builds the channel **once** in the flash's
Earth-fixed frame as a pure function of its record (seed, id, kind, cloud base and top, strike point), with no
observer position or distance entering generation, so the same flash at the same sim instant produces the exact same
tree (`lightning` -> `trees[].hash`) from every viewpoint and run. The tree is built at full detail (5–20 m pieces,
up to ~9,000 vertices) as midpoint-displacement paths storing each vertex's subdivision level; each frame the draw
picks, per path, the level whose pieces are ~2.5 px at that path's distance. `BoltTool` runs the generator
standalone.

Paths are fitted to the drawn ground (DEM + procedural detail evaluated on the GPU by `bolt_ground.comp` and read
back two frames later): ground strokes and reaching branches terminate on the ground, streamers root on it, and
near-level sheets stay at least 120 m above relief. "Lightning tendrils" (1.23) scales the branch and tendril counts.

- **Cloud-to-ground.** The main channel wanders inside the cloud from the charge region, leaves the cloud's flank
  or base, and descends **slanted** to the ground point. Stratified stepped-leader branches
  (\(4\text{--}13 \times \sqrt{\text{tendrils}}\)) leave the channel downward 14–48 deg off the channel-to-vertical
  trend, run up to 3 km, end in air, fork again and carry fine tendrils. Two to five short upward streamers rise
  from the ground near the strike.
- **In cloud and spider.** Spider lightning is a forking sheet: 3 to 6 arms spread nearly level for 6 to 30 km,
  shedding side branches and forking at their ends into two or three shorter arms; an in-cloud flash joins two such
  sheets 1.2 to 4.5 km apart by a channel.
- **Sprite.** A head with 20 to 45 tendrils hanging 12 to 35 km, forking and splaying as they fall, and a few
  streamers rising from the head.

Each frame the host uploads the live flashes (`GpuBoltFlash`: frame, intensity, age, state, four glow emitters)
and their visible segments (`GpuBoltSeg`, 32 B; up to 131 072) in this frame's eye-centred frame. The state animates
the tree: during the leader the revealed part works down the channel (faint, its tips brighter); a ground stroke's
branches light with the first return stroke and fade within about 0.1 s while the main channel carries the later
strokes; a spider spreads through its web at 150 km/s, its front brightest.

### Drawing

`recordLightning()` draws in the main pass after the scene and before the rain particles, at full resolution and
after the sky TAA, so a flash lasting a few frames is neither averaged away nor smeared.

**Blending.** Both draws are **screen**-blended, \( \text{out} = s + d(1 - s) \), after applying the sky's
tonemap. For the tonemap \( 1 - e^{-x} \) this is exactly the tonemap of the summed light,
\( T(a + b) = T(a) + T(b)(1 - T(a)) \), so any number of overlapping strokes saturate instead of clipping.

**Flash light volume and glow.** Each of the 16 nearest emitters (flash origin, cloud exit, two descent points on a
ground stroke, spreading spider fronts) holds a small optical-depth volume (32 azimuths × 32 elevations × 16
distances out to 24 km), baked by `cloud_v2_flashvol.comp` when an emitter is new or moves 600 m (at most 4 per
frame, none without a flash). Each distance step reads 6 places with no per-direction jitter and stores optical
depth, transmittance and depth centre. In `lightning.frag` (when `clouds_v2.lightning_light` is 1, default; 0 falls
back to distance-only `boltGlow()`), one full-screen triangle reads the four half-res cloud-composite texels around
each pixel (skipping emissive-volume texels), evaluates `fvOdFine()` (cubic B-spline over directions and eased
inside distance steps, blending optical depths for flashes), and lights clouds with the cloud march's reflector-beam
formula: distance irradiance × `(two-lobe phase × e^-od + diffuse field)` tinted to `(0.68, 0.64, 1.0)` × factor
\(N \le 40\) from the flash's own cloud depth, confining light inside its cloud and blocking light across thick
cloud. On the soft edge of a cloud in front of the storm the flash is lit at both clouds' distances and mixed by their
shares (`boltPlaces()`, [The cloud march](march.md)), since the pixel's mean distance lies in the clear air between them.
A sprite's head draws a flattened red glow about 15 km across through the air. The same pass, in another
mode, lights clouds, haze and ground with burning rocket engines and pad floodlights at night
([Launch visuals](../launch-visuals.md)).

**Channels and stroke colour.** One antialiased quad per segment at its **true luminous width** (3 m main channel,
1.2 m branches, 0.6 m twigs, 0.35 m tendrils; 380 m tapering to 120 m for sprite tendrils), clamped to at least one
pixel wide with energy scaled by true width. "Lightning glow colour" (`lightning_colour`, 1.0, range 0–2) mixes
physical stroke colours (0 = near-white, 2 = more saturated): a `(0.68, 0.62, 1.0)` N II / H-alpha core (~30,000 K
plasma that clips to white on near trunks), a 6 m violet corona sheath (`(0.55, 0.18, 1.0)`, ×0.7 width and ×2.2
energy per branch order, 60% of a leader), and an analytic \(1/r^2\) segment-integral air-scattered glow—indigo
`(0.30, 0.13, 1.0)` in clear air, shifting to the stroke's colour at 2× energy and 3× core width where cloud or
rain stands in front. Sprites keep their red/violet colours. Terrain hides channels through the depth test, and
cloud/rain in front occludes them through `cloudPointVisibilityAt()`; in heavy rain (composite opaque 30–90 m out)
or storm curtains (0.8–2 km out), distant ground strokes are hidden behind the composite and bright flash-lit cloud
further reduces contrast. Scaled by "Lightning bolts" (1.4).

**Air.** Channels and glow are dimmed by the air **column** between the eye and the point (`boltAir()`: 8 km scale
height, optical depth ~0.15 per scale height), with blue absorbed fastest (`0.58 / 0.99 / 2.0` RGB exponents on
channel and flash-lit cloud), so flashes from orbit cross only the air below the eye.

The lightning draw costs about 0.3 ms.

### Thunder

Thunder is **streamed from sound shells**. When a flash's channel is built, `addThunderSource()` keeps it as a
sound source: the positions, directions and lengths of its main channel and branches in Earth-fixed axes (up to
48 flashes, each for 150 s of sim time; sprites make none). Its sound leaves at the return stroke and travels at
343 m/s in **sim time**. A piece at distance d is heard when \( g = d - 343\,(t - t_0) \) crosses zero, so each
frame `thunderStep()` finds the pieces whose g changed sign between the last frame's listener and time and this
frame's, whether time or the listener moved, and sends the synth one level per sounding flash:
\( \sqrt{\text{length} \times \text{weight} / d^2} \) per second of arrivals, with the mean distance and the
bearing (pan).

So the roll is the channel's geometry as heard from where the listener is now. Standing still, near pieces arrive
first: a clap for a channel seen broadside, a long rumble for one running away. Flying toward a storm the sound
arrives sooner and compressed (at most 3×); outrunning it, it never arrives; paused, nothing arrives; time warp
plays it faster; a teleport (more than 5 km) or a jump of more than 20 s of sim time arrives silently. The
`thunder` ambience driver is 1 while a roll is arriving, about to (~2 s) or ended within 4 s, and the layer is
gated on it, so the Sound tab lists thunder only when there is some. The synth's voices are described in
[Ambience](../../sound/ambience.md).

### Harness

`lightning` lists the flashes in progress, their built trees (`trees[].hash`) and drawn segments, and the thunder
sources (age, distance, extent, time to arrival, pieces, whether heard), pending rolls and level; `lightning spawn
kind=cg|ic|spider|sprite dist_km= az= ...` places a flash by hand, which runs through the same channel, glow and
thunder code. `lightning stats on|off|reset` and `lightning stats [name]` count every flash once while sim time runs
(writing `.boltstats.json`); `lightning goto id=|t= [at=]` jumps sim time to a counted flash; `lightning color ...`
tunes stroke hues and widths live, and `lightning color knock=<bits>` isolates occlusion/depth tests.
`audio record` carries the sound shells on its own clock. See [Automation harness](../../development/harness.md).

## Fog, dust and ice fog

`cv2FogDust()` returns three extinctions driven by the weather cube. It is **not** part of `cv2Field()`: any
addition to the march's main loop costs registers ([The cloud march](march.md)), so fog and dust get their own short
march after the clouds'. Heights are measured above the **smoothed** ground (`cv2Ground()`, tens of km), so valleys
fill deeper and ridges stand out.

### Fog

| Kind | Forms where |
|---|---|
| radiation fog | clear or broken nights (burning off as the Sun passes about 12 deg), in valleys below the ~80 km mean ground and on low ground by the sea |
| advection (sea) fog | the coast and the sea, under a stratiform regime, day or night |
| mist | in rain |

Fog is patchy on the cluster field. Its top lies at "Fog depth" (200 m) × (0.5 + presence), undulating with the
low shape noise (a flat sheet reads as a painted plane), and its extinction is "Fog density" (0.0013 /m, about
2.3 km visibility) × presence. "Fog amount" (0.26) sets how readily it forms.

### Dust

Over dry land: the map clear over about 100 km, not sea, not rain. Dust varies gently by region (a value noise on
the direction at roughly 400 to 1300 km) and in plumes on the coarse cluster field, and falls off exponentially
with height (scale "Dust height", 1500 m). Its ground extinction in a full plume is "Dust density"
(0.00025 /m, about 15 km visibility) × "Dust amount" (0.5). Dust is mostly a terrestrial effect, so seen from
above it fades to 8 % between 15 and 60 km of eye altitude; aircraft heights see all of it. From orbit at night
the city-lit dust would otherwise draw a soft tan blob round every desert city.

### Ice fog and diamond dust

Over the ice sheets under a clear sky: Antarctica (everything south of about 72 to 80 deg S, the ice shelves
included, and Antarctic land north of that), Greenland's interior above 800 to 1600 m, and the high Arctic's
land. A thin haze of ice crystals with a 250 m scale height, varying both by ~30 km cluster patches and by large-scale
region (`cv2DirNoise` at ~960 km and ~590 km scales mapped to 0.12–1.0, mean ~0.65), with ground extinction "Ice fog
density" (0.00072 /m) × "Ice fog amount" (1.2) and no global eye-altitude fade. It is lit with halo-rich ice optics
(`cv2IceOptics`) and a **sun pillar**, for the Sun or the Moon; at the eye it sparkles as diamond dust
([particles](#precipitation-at-the-eye)) at a rate of the ice fog's density / 5e-5 per metre.

### The fog march

After the cloud loop, `cloud_v2_march.comp` marches the ray's stretch inside a band of
`max(1.6 × fog depth, 4 × dust height, 6 × 250 m) + 5 km` above sea level, cut at the scene depth (or the
sea-level sphere when there is no surface) and capped at 150 km. When the eye is inside the band the far end is
dropped; from above, the near end, keeping the dense part.

- **20 steps**, jittered, with \(u^2\) spacing crowding toward the dense end: near the eye from inside the band,
  near the ground from above (coarse steps in the dense air draw concentric bands).
- **Exact height integration.** Dust and ice fog are exponential in height, and each step integrates the profile
  exactly, \( H\,|e^{-a_0/H} - e^{-a_1/H}| / |a_1 - a_0| \); one height per step draws the step pattern as rings on
  the ground seen from altitude. Samples below the ground carry no dust or ice fog.
- **Lighting**, once per ray at the band's middle: the Sun colour (from the Sun / sky table) gated by the
  horizon, times the path to the fog's top; the sky (the mean of the upper and lower hemispheres from the Sun / sky
  table with the sky-light model on, the zenith otherwise); the Moon; and at night city light (in proportion to the
  lights) and the moonless sky. Each step's sunlight is shadowed by the clouds through the Sun transmittance volume at
  the sample and by the terrain through the terrain Sun-horizon map, the diffuse share taking 70 percent of that
  shadow, so sunlight through a gap draws a lit shaft in the haze. Phases: fog takes the cloud phase and, with the
  delta-Eddington model on, the clouds' diffuse field for its multiple scattering; dust a forward lobe with a tan
  albedo and a diffuse multiple-scattering term (single scattering alone makes a dusty sky a grey veil); ice fog the
  ice optics. An eclipse dims the Sun and sky terms.
- **Compositing.** Samples nearer than the clouds' mean depth go in front of them, the rest behind:
  \( L = L_\text{near} + T_\text{near}(L_\text{cloud} + T_\text{cloud} L_\text{far}) \).
- **Skipped under opaque cloud.** When the eye is above the band and the ray's cloud transmittance has fallen
  below 0.01, the fog march does not run: everything beneath an opaque cloud is hidden, and the dust above it is
  faint (8 % seen from orbit). In an orbit view of a storm this saves a few ms.

Knockout bit 2048 switches all three off; the Potato preset sets it, and Planetarium has no cloud march to draw them.

## The Sun behind clouds

Thread 1 of the lightning pass marches from the eye toward the Sun, when the Sun is above −5.7 deg (sine −0.1)
and the eye is below the cloud shell's top: 32 quadratically spaced steps over
\( L = \min(h_\text{top} / \max(\sin e, 0.03),\ 400\ \text{km}) \), stopping early at optical depth 8. It writes:

- the Sun disc's cloud transmittance \( e^{-\tau} \), read back by the host and eased over 0.15 s into
  `CloudParams.sunCloudT` (1 when the march is not running);
- the Sun's transmittance at the eye including the horizon, and the ice fog density at the eye (whether diamond
  dust can sparkle);
- the ray length and the two axes across the Sun (`cv2SunProf`), written every frame.

`sunCloudT` multiplies the Sun disc, its corona, glare and lens flare (the minimum with the pixel's own cloud
transmittance), the Sun's bloom seed, and the key light of rain samples near the eye. Without it a storm that
hides a low Sun still shows a Sun-shaped glow from the forward scattering of the haze and rain in front of it.
While the god rays are off it also dims the direct in-scatter of air within about 3 km of the eye's line to the
Sun, within 50 km and below 8 to 14 km (applied to the whole sky, one small cumulus over the Sun would darken
everything); with them on, the air is shadowed by the Sun transmittance volume instead.

Clouds near the eye's line to the Sun are shadowed through the Sun transmittance volume, not by this one ray: a
single ray applied to every cloud near the line would darken all of them when the Sun slips behind one cloud's tip
([The cloud march](march.md)).

## God rays and haze near clouds

**God rays** are the clouds' shadows on the air, drawn by the sky pass (`sat_sky.frag`, under `SKY_SUN_SHADOW`:
every variant but SKY_LITE and the environment probes, whose eye is a satellite). The clouds and the air between
them share **one** Sun shadow, the **Sun transmittance volume** baked by the lightning pass: nested levels of
128 × 128 parallel rays toward the Sun, the finest "Sun shadow cell" (250 m) apart, each holding the transmittance
beyond its point at 48 heights ([The cloud march](march.md) describes it). The terrain's own shadow on the air comes
from the terrain Sun-horizon map ("Terrain god rays").

- **The froxel volume.** `cloud_v2_froxel.comp` fills a 320 × 180 × 64 grid (screen tiles × log-spaced depths, 50 m
  to 400 km) with the product of the two transmittances once a frame, each froxel at a point of its cell that moves
  each frame along a low-discrepancy sequence (`cv2FroxJitter()`), with two depth samples (four at fixed depths
  without the sky TAA), read from the finest level out. The sky pass reconstructs from the same points, so the sky TAA
  averages a tent over each tile: thin shafts do not alias into tile-sized steps. With "God-ray froxels" off the sky
  pass reads the volume directly per pixel; the HQ photo does that for its duration.
- **Per step.** Each step of the sky's single-scattering loop takes eight reads within 30 km of the eye ("God ray
  reads", 8; 4 is cheaper and grainier, left to the TAA), four beyond, weighted along the step by the Rayleigh and
  by the Mie + haze profiles separately (one shadow each). A step wholly above the volume's top under a Sun above its
  horizon takes no reads: nothing up there is shadowed.
- The shadowed share is lit by the sky like the air in the Earth's shadow, or a storm's shadow would be a black
  wedge, and the air in front of a cloud (`airFront`) takes it too. Looking away from a low Sun the shadows converge
  on the antisolar point (anticrepuscular rays). "God rays" (1) is how much of the shadow the air takes, 0 to 1.

See [Atmosphere and sky](../atmosphere-and-sky.md) for the loop they sit in.

**Haze near clouds** ("Haze near clouds", 1.9, 0 to 20) adds aerosol to the sky pass's Mie column below 12 km,
with a 2.5 km scale height, at \( 0.25 + 0.75 \times \) the weather cube's cover (+ 0.6 × its rain) around each
air sample: humid air under and around weather systems. Aerosol is what scatters forward, so with it a sunlit
stretch between cloud shadows glows toward the Sun as a ray, where clean air shows the shadows only as darker
bands. The sky loop integrates its density exactly over each step, like the Rayleigh and Mie columns.

## Re-baking the weather cube

The weather cube (2048 × 2048 a face, ~5 km a texel, 9 mips; [The cloud field](field.md)) is re-baked as sim time
moves, for the map's evolution and for the storms stamped into it ([Storms](storms.md#the-weather-bakes-storm-stamp)).
`SatelliteSim::recordWeatherEvolution()` decides what to bake each frame:

- **Continuous visible-rectangle cadence.** Whenever sim time advances from ground and low-altitude viewpoints
  (where `totalRectShare`, the sum of visible rectangle area shares across in-view faces, is at most 0.25), all
  non-empty visible rectangles (`weatherViewRect`, `weather_rect_bake`) bake together on a 0.15 s sim-time cadence
  (`rectDue`, every frame at 10× and faster, about every 9 frames at 1×). Above `totalRectShare = 0.25`, `rectDue`
  ramps linearly up to `due` ("Weather cube tick", 10 s) over `[0.25, 1.0]` so orbital cost stays low.
- **Full faces and background refresh.** Without storms or rect bakes, a face becomes due once it lags by ~300 m of
  evolution wind drift or by `due`. Outside-rect areas and faces out of view (beyond the eye's horizon cap plus a
  face's half-width) refresh at `4 × due` in four-frame row slices outside fast time warp. `cv2WxRectT[f]` tracks
  each face's last rect write (updated by both rect and full bakes) so lag tracking is symmetric in forward and
  reverse time. A settings change or a jump of more than 15 min makes every face stale; with time held, every face
  re-bakes when uploaded storms change. When the storm index arrives late, the cube is baked once more, paused or not.
- **In time warp** (once six frames of sim time pass a face's due time) faces dispatch with a face mask, at most
  ceil(faces in view × frame step / tick) per frame, most behind first, in view first, plus one out-of-view face
  when quota permits. In-view faces bake levels of 128 texels and up (levels 0–4) over `weatherViewRect`: the
  eye's horizon cap plus 12 deg projected onto the face, padded; coarser levels and rectangles exceeding half the
  face bake whole. Same-time baking keeps every face at one moment so stamped storm clouds move as one body.

Level 0 (2048) computes the coverage and precipitation at its own resolution and takes the cloud type and ground
height from level 1, baked first in the same frame. A full face costs about 0.7–1.3 ms (near storms at 1 h/s about
1.35 ms, of which the storm stamp is ~0.25 ms and cyclone supersampling ~0.12 ms on an RTX 3070 Ti); low-altitude
visible-rectangle updates cost ~0.32 ms across two faces (0.036 ms/frame amortized at 1×).

Settings without UI: `clouds_v2.weather_tick_s` (10), `weather_one_face` (false; true bakes one face a frame, an A/B),
`weather_rect_bake` (true), `weather_rect_levels` (5), `weather_rect_max_share` (0.5), `weather_rect_margin_deg` (12).
Harness `state` → `weather.cube` (`rebakes`, `all_six_bakes`, `face_lag_s`, `rect_lag_s`, `tick_s`, `bake_ms`,
`bake_faces`, `rect_bake`, `rect_bakes`, `env_job_ms`); `shaders reload weather=<spv>` A/Bs a bake variant in one app.

## With the volumetric clouds off

Everything on this page is driven by the volumetric clouds, so it all stops when their march is knocked out
(bit 32768, set by the Planetarium and Potato presets). `recordCloudsV2()` then records nothing of the clouds
except the weather cube's evolution, which the flat stand-in cloud layers still read: no march, resolve or far
layer, and no lightning pass. Without the lightning pass there are no flashes, no rain particles, no thunder, no
rain sound, no tornado probes and no Sun transmittance volume (so no god rays), since all of them key on that pass
having run this frame. Fog, dust and ice fog are part of the march and go with it.

## Settings

Weather tab (keys under `clouds_v2`):

**Lightning**

| Label | Key | Default |
|---|---|---|
| Lightning rate: storms (/min per 20 km) | `lightning_storm_rate_per_area` | 3.0 (0 = off) |
| Lightning rate: Cb towers (/min each) | `lightning_rate` | 3.7 (0 = off) |
| Lightning rate: heavy rain (/min per 20 km) | `lightning_rain_rate` | 6.0 (0 = off) |
| Cloud-to-ground share | `lightning_cg_share` | 0.30 |
| Lightning glow | `lightning_glow` | 0.088 |
| Lightning bolts | `lightning_bolt` | 1.4 |
| Lightning glow colour | `lightning_colour` | 1.0 (0-2) |
| Lightning tendrils | `lightning_tendrils` | 1.23 |
| Lightning sprites (chance) | `lightning_sprites` | 0.01 |

Without UI: `lightning_light` (`1`, 0 = distance-only glow).

**Rain & snow**

| Label | Key | Default |
|---|---|---|
| Rain | `rain_amount` | 1.0 (0 = no shafts, no drops) |
| Drops at the eye (visibility) | `rain_streaks` | 3.1 (1 = physical, up to 10) |
| Drop reach (m) | `drop_reach_m` | 33 (4 to 64) |
| Drop particles (x1000, nearest box) | `rain_particles_k` | 16 |
| Drop shutter (ms) | `rain_shutter_ms` | 33 |
| Drop fall speed (x physical) | `drop_fall_speed` | 1 (0.3 to 5; snow at most 1.5) |
| Drop persistence (ms, 0 = never redrawn) | `drop_persistence_ms` | 60 |
| Surface wind (x) | `surface_wind_gain` | 1 |
| Storm outflow (m/s) | `storm_outflow_mps` | 8 |
| Gust fronts | `gust_fronts` | 1 |
| Wind turbulence | `wind_turbulence` | 0.83 |
| Snow drift (x surface wind) | `snow_drift` | 0.7 |

**Fog, dust & ice fog**

| Label | Key | Default |
|---|---|---|
| Fog amount | `fog_amount` | 0.26 |
| Fog depth (m) | `fog_depth_m` | 200 |
| Fog density (1/m) | `fog_density` | 0.0013 |
| Dust amount | `dust_amount` | 0.5 |
| Dust height (m) | `dust_height_m` | 1500 |
| Dust density (1/m) | `dust_density` | 0.00025 |
| Ice fog amount | `ice_fog_amount` | 1.2 |
| Ice fog density (1/m) | `ice_fog_density` | 0.00072 |

**Cloud shadows & god rays**

| Label | Key | Default |
|---|---|---|
| Sun shadow cell (m) | `shadow_ring1_cell_m` | 250 (the Sun transmittance volume's finest cell) |
| God rays | `godrays` | 1 (0-1) |
| Terrain god rays (0/1) | `terrain_godrays` | 1 |
| Haze near clouds | `haze_aloft` | 1.9 (0-20) |

On the Clouds tab: "Ice optics: traced crystal table" (`ice_optics_table`, 1), "Ice optics: column share"
(`ice_optics_columns`, 0.33), "Ice optics: Parry share" (`ice_optics_parry`, 0.14), and "Optics (halos, rainbows)"
([march](march.md#settings)). In "Rebuild experiments": "God-ray froxels (0/1)" (`godray_froxels`, 1) and "God ray
reads (near, 8 = full)" (`godray_reads`, 8). The storm-object settings are listed on [Storms](storms.md#settings),
the weather-evolution sliders on [the field page](field.md#settings).

## Where in the code

- `shaders/cloud_v2_lightning.comp`: the flash schedule (towers, storm regions, heavy-rain lightning zones) and
  column probe, the eye rain map, the eye Sun ray, the light on a drop at the eye, the tornado probes, the Sun
  transmittance volume and cloud-over-ground bakes.
- `shaders/include/cloud_lightning.glsl`: `CV2FlashBuf` layout, `cv2FlashIntensity()`, `cv2RainMapAt()`,
  `cv2RainBurst()`, the Sun transmittance volume and froxel lookups; mirrored on the host by `kCv2FlashMax`,
  `kCv2RainMapOffset`, `kCv2FlashBufBytes` and the other `kCv2*Offset` constants in `src/simulations/SatelliteSim.h`.
- `shaders/cloud_v2_froxel.comp`: the god-ray froxel volume.
- `shaders/rain_particles.vert/.frag`, `shaders/include/rain_particles.glsl`: the particles (including the
  background radiance floor); `src/simulations/SatelliteSimRain.cpp`: `recordRainParticles()`,
  `updateRainMotion()`, `surfaceWindAt()`.
- `shaders/include/cv2_optics.glsl`, `tools/make_ice_optics.py`, `assets/textures/ice_optics.rgba8`: the rain,
  traced crystal-table ice and pillar optics shared by the march and the particles.
- `src/simulations/SatelliteSimLightning.cpp`, `src/simulations/LightningBolt.cpp/.h`, `tools/bolt_tool/main.cpp`:
  `updateLightningBolts()`, `buildBoltTree()`, `recordLightning()`, `addThunderSource()`; `shaders/bolt_ground.comp`,
  `shaders/cloud_v2_flashvol.comp`, `shaders/include/flash_volume.glsl` (`fvOdFine()`), `shaders/lightning.vert/.frag`,
  `shaders/include/lightning_draw.glsl` (`boltGlow()`, `boltAir()`).
- `src/simulations/SatelliteSimAmbience.cpp`: `updateThunder()`, `thunderStep()`, `thunderRecordTick()`, and the
  rain and wind drivers.
- `shaders/include/clouds_v2.glsl`: `cv2FogDust()`, `cv2DirNoise()`, `cv2PillarOptics()`, the rain branch of
  `cv2FieldLow()`, the rain core in `cv2ColumnSigma()`.
- `shaders/cloud_v2_march.comp`: the fog march.
- `shaders/sat_sky.frag`: the god rays (`SKY_SUN_SHADOW`) and the haze near clouds.
- `shaders/cloud_v2_weather.comp`; `src/simulations/SatelliteSimCloudsV2.cpp`: `recordWeatherEvolution()`,
  `weatherViewRect()`, `fillCloudsV2Params()` (eye temperature, rain frame, fog parameters).
- `src/simulations/SatelliteSim.cpp`: `sunCloudT` easing.
