# Satellite meshes

How satellites, rockets, launch pads and landing ships with a geometry model are drawn as 3D meshes once they
are large enough on screen: the mesh renderer and its lighting, its shadow rays, how the frame decides which
satellites get a mesh and hands each one over from its point sprite, the environment probes and sharp mirror
reflections that give the meshes the full renderer's Earth to reflect, and the model viewer in the satellite info
window. Flames, exhaust and the engine light on clouds are on [Launch visuals](launch-visuals.md). The models themselves (components,
materials, attitude groups) are described in [Satellite models](../modding/satellite-models.md) and
[Satellite photometry](../simulation/photometry.md).

## Two tessellations of one model

Every geometry model is tessellated twice:

| | Photometric | Render |
|---|---|---|
| Built by | `bakeSatLobes()` (`SatModel.cpp`) | `buildSatRenderMesh()` (`SatMesh.cpp`, 48 segments per revolved primitive by default; profiles in facets of about 0.3 m) |
| Purpose | merged facet lobes for millions of satellites in `sat_orbit.comp` | the pixels of one close-up satellite |
| Normals | one per facet, merged | smooth normals on cylinders, cones, spheres and profiles (except across a crease of more than 35°) |
| Extras | none | UVs in metres (for the procedural patterns), the component index, the attitude group, a profile's inside (`inner_material`) |

Both share the rest pose and the body frame, so `evalGroupPoses()` poses the render mesh exactly as it poses the
lobes, and the occluders `buildSatOcclusion()` makes for the photometry line up with the drawn geometry.
`SatMeshRenderer` keeps every model's render mesh in one vertex and index buffer, with its materials, occluders
and per-component data (pivots, stow and fold state, build dates) in storage buffers.

**Stowed, folded and unbuilt parts** are handled in the vertex shader (`sat_mesh.vert`): a part with a `stow` is
scaled toward its root plane by the instance's unfolding progress, a part with a `fold` is turned about its hinge
line after that, and the normals follow by the inverse transpose. A part whose build date (`since`) is later than
the sim time, with the deployment era on, is not drawn. Satellites in the roster's slots are always fully
deployed; see [Satellite models](../modding/satellite-models.md#stowed-for-launch).

## Units and BRDF

The mesh shader (`shaders/sat_mesh.frag`) works in the sky pass's units: **pre-exposure π × radiance per unit
solar irradiance**, so a sunlit white Lambertian face reads albedo × cos, like terrain. Its BRDF is the
photometry's, per pixel:

- Lambert diffuse, or Minnaert where the material sets an exponent (`minnaertFac()`, for the Sun, the Moon,
  the local lights and the earthshine or probe irradiance alike);
- GGX (or Beckmann, per material) × Schlick Fresnel × Smith shadowing (Walter's rational fit for Beckmann); for
  near-perfect mirrors (`rough < 0.005`, `a2 < 2.5e-5`), `specCosMirrorSun()` renders an exact limb-darkened
  0.267° solar disc plus a tight micro-haze in the visual pass (`check` mode and photometry keep GGX), keeping
  sharp mirror reflections free of wide GGX glare fog;
- the Sun's disc folded into the roughness as the photometry's anisotropic pair (`sunA2()`, see
  [Satellite photometry](../simulation/photometry.md#the-suns-disc-as-a-source));
- a material's haze as a second lobe at its own roughness, \((1 - f)\) core + \(f\) haze (`specCosMat()`). The
  haze fraction and roughness ride in the high halves of `GpuSatMeshMaterial`'s `beckmann` and `pattern` words,
  the Minnaert code in bits 1-7 of `beckmann`.

Because the units and BRDF match, summing a render's pixels reproduces the lobe model's radiant intensity; the
[photometric check](#the-photometric-check) measures exactly that.

## Lighting

A phone lights models more cheaply, in 2 × 2 blocks and with shadow maps alone: see [The phone's picture](phone.md#satellites).

| Light | Treatment |
|---|---|
| **Sun** | the instance's Sun direction × `litFactor` (the Earth's umbra and penumbra) × a reddening tint near the shadow edge; shadowed by a [shadow map](#sun-shadow-maps) on the hero models, elsewhere per pixel by rays against the model's own primitives |
| **Transmission** | light on the far side of a translucent blanket (ISS-style Kapton arrays) leaves this side diffusely, \(T \cdot E \cdot (-n\cdot s)_+\), tinted (amber for Kapton) and, with the solar-cell pattern, only through the gaps between cells |
| **Earthshine** | diffuse light from the whole lit Earth cap: an order-4 spherical-harmonic fit of the cap's irradiance on a plane, floored by the exact vector value, \(E(n) = \max(\text{SH}(n),\ E\,(n\cdot d)_+)\), the same table the photometry uses; or, with an environment probe, the probe's SH irradiance |
| **Moonlight** | diffuse, directional, × the Moon's light |
| **Local lights** | up to 8 point lights per frame: a burning engine (just behind its nozzles), and at night each floodlight of a launch pad (about 2·10⁴ cd, a 40° beam aimed at the pad's centre) and of a landing ship (45° at the deck); diffuse and specular, \(E = I/(r^2 + r_s^2)\), a floodlight soft over its beam's outer 10°, no shadow rays; each light is a sphere of radius \(r_s\), so faces turned up to its angular radius past it are still lit |
| **Reflections** | the reflected ray into the sharp-reflection G-buffer, else an environment probe, else the analytic `earth_env.glsl` fallback (see below) |

**Self-shadowing** follows the photometry's rule: **a primitive never shadows its own surface.** Every part is
convex or flat, so this is exact, and without it a faceted cylinder's surface would shadow itself. Open-lattice
parts (trusses) never shadow (their occluder kind is 0xFF), and neither does a part while it is stowed or folded,
since it is not where its shadow shape says. A profile shadows as the exact cone frustum through its end radii, a
fin as its bounding box. The ray test mirrors `rayHitsOccluder()` in `SatModel.cpp` and `sat_orbit.comp`.

**Local lights.** The lights are chosen on the CPU from the previous frame's launch visuals, the most important to
what is near the camera first (intensity over distance² + 50²), lifted at night and scaled by the eye's adaptation
to the engine lights exactly as the light they shed on clouds is (see [Launch visuals](launch-visuals.md)). A
landing booster, a pad's tower and a ship's deck are lit by them. An engine's light (about 10 m behind the
nozzles) reaches the hull above it only at a grazing angle; as a point it would leave a burning rocket's hull
black at night, so its diffuse term wraps by the light's angular radius \(\sin\alpha = r_s/\sqrt{r^2+r_s^2}\):
\((n\cdot l + \sin\alpha)/(1+\sin\alpha)\), clamped to [0, 1].

The lights are culled per instance on the CPU (`meshLightMask()`): a light counts for an instance only if its
largest irradiance anywhere on the instance's bounding sphere, inside its beam, would display brighter than about
1/1000 of white at the frame's exposure. The mask rides in the instance record (`trans[1].w`) and the shader loops
only over its bits, skipping per pixel a light under about 10⁻⁴ of white before its specular lobe. They are not part of the photometric model, so
they seed no bloom.

**Engine bells.** Parts made of the material named `soot` (the inside of every engine bell in the rocket models)
glow while their stage burns: orange at the lip to white-hot up the bell, toward the throat as the view looks
into it. Each colour channel is capped at what displays as orange (the lip) to yellow-white (the throat) at the
frame's exposure, so the glow keeps its colour under the night exposure. The bells are render-only parts, so the
glow seeds no bloom or glare.

### Shadow-ray acceleration

Every shading pixel casts exact rays against the model's primitives: toward the Sun, toward the far side of a
translucent blanket, and along the reflected direction. Testing every primitive of a station per pixel, with its
pose composed per pixel, costs tens of milliseconds when a station fills the screen. So once a frame, per instance,
the CPU (`SatMeshRenderer::writeShadowAccel()`) poses every blocking primitive in world space with a bounding
sphere, and bins their shadows on a 16 × 16 grid on the plane across the Sun (64-bit masks, one bit per occluder:
`kMaxOccluders` is 64). A pixel's Sun ray tests only its cell's primitives, and every ray first rejects a primitive
by its sphere. The reflected ray also tests its facing first (a reflection that leaves below the surface is not
drawn, blocked or not). The image is the same as the brute-force loop.

The accelerated slots are the 64 scene instances largest on screen (radius over distance), the info window's
viewer and the photometric check; the rest keep the per-pixel loop. Measured on an RTX 3070 Ti at 1920 × 1009, a
close-up ISS costs about 1 ms of mesh pass; render-only detail adds only vertex work.
Knockout bit 8388608 (`mesh_shadow_accel_disabled`) restores the per-pixel loop for comparison.

### Sun shadow maps

The rays test only a model's own occluder primitives, so a truss casts no shadow, and one model never shadows
another. Up to four **hero** models a frame (`kMaxShadowHeroes`) take the Sun's direct light through a directional
shadow map instead (`SatMeshRenderer::recordShadowMaps()`, `mesh_shadow.vert/.frag`, `shadowMapSun` in
`mesh_deferred_light.comp`):

- **Heroes** are chosen in `recordMeshScene()`: the followed and the selected craft always, then the largest on
  screen, at least 24 px across (`kMeshShadowMinPx`). Last frame's heroes score 25 % higher, so the choice does not
  flip between two models of similar size.
- **One layer each** of a 1024² depth array, D16_UNORM where the device filters it (8 MB for four layers), else
  D32F. The frustum is an orthographic box round the hero's bounding sphere looking down the Sun's direction. Its
  texel grid is **anchored to the hero's body** (centred on the sphere, turned with the body's axes), so the shadow
  does not swim as the camera or the craft moves. Close in, the layer covers only the part in view; a hero small on
  screen uses fewer texels (128 to 1024).
- **Everything casts.** Every component is drawn, render-only parts and open lattices included (a lattice by its
  mean cover through a 3 × 3 ordered threshold), and so is any neighbour whose sphere reaches into the hero's
  column, at most 16 a layer: a rocket and its tower, a docked capsule and the station shadow each other. A model
  wholly inside a hero's column samples that hero's layer instead of taking one.
- **Filter**: a fixed 3 × 3 grid of bilinear taps one texel apart. It averages the period-3 lattice threshold
  exactly, and needs no per-pixel rotation, which would show: the meshes have no temporal filter to hide it.

The analytic rays remain for light through translucent parts, pixels outside their layer's window, instances
without a layer, every ray that is not the Sun's, and with "Model shadow maps" off. On an ISS close-up the maps
cost less than the rays (1.64 ms of mesh work against 1.86 ms, RTX 3070 Ti at 1920 × 1009) and change less under small
camera steps. Their limits: with the whole station in one layer a texel is about 11 cm, so a shadow edge is 4-5 px
wide at 70 m where the ray-traced one is sharp; a docked vehicle's shadows come at the station's texel size; and a
box truss the light crosses twice shades by one face's cover. The harness `state` reports
`satellites.mesh_shadow_layers` and `mesh_shadow_draws`.

**What the bloom counts.** Only sunlight, transmission and the photometric earthshine are part of the lobe
model. The pixel's alpha carries that **photometric share** of its light alongside the instance slot, and the
bloom and the mesh glare seed only that share. Reflections and moonlight are drawn but not counted: feeding them
to a bloom normalised by the model's intensity would make a satellite edge-on to the Sun (model intensity near
zero, reflections bright) explode into glow. Render-only components (`render_only` in the model file) have a share
of 0 on every pixel (`instCompRenderOnly()`, from a +100 flag on the component's parent index in the components
buffer): they are not in the photometric model at all, so a sunlit fitting on a satellite seen from behind its
arrays would otherwise seed a glow far brighter than the satellite itself.

### Procedural surface detail

A material's `pattern` (`SatSurfacePattern`: none, solar cells, MLI, panel seams, truss, heat-shield tiles; by
default chosen from the preset) adds visible structure that is **photometrically neutral**:

- each pattern scales the diffuse albedo by a factor whose **area-weighted mean is 1**, leaving the specular
  alone (the cover glass over cells is continuous);
- each is an exact box filter (`lineCover()`, `gridCover()`), so it keeps its mean at any distance and fades to
  the plain material when its features drop below a pixel;
- the features are large enough to see with the whole model in frame: 0.4 m array modules with gaps and a
  0.25° tilt per module, cells within them, MLI quilting seams and 12 cm crinkle;
- heat-shield tiles are 0.31 m hexagons in staggered rows with 6 mm gaps showing the lighter felt, each tile a
  little darker or lighter and about 0.6° off the surface, with 1.5 % pale replacement tiles (1.6× the tiles'
  level, darker than the felt so each keeps its outline); they fade to the plain material once a tile is under
  about 3 pixels.

The viewer's "Detail" button toggles the patterns.

### Open lattices

A material with `coverage` below 1 (the `truss` preset) is an open lattice. The photometry counts
coverage × area; the renderer cuts the members out (`latticeCover()`: a bay grid plus alternating diagonals,
member width solved on the CPU for the same area fraction). Sub-pixel members at a distance become the right
fraction of coverage, with the far side's inner faces visible behind them:

- in the scene's G-buffer the cover is **fractional sample coverage**: a pixel keeps that share of its four MSAA
  samples, the mask rotated by a fixed per-pixel hash, and carries the remainder as an opacity, so a truss is the
  same every frame whether it is ground-fixed or ridden (see [Rendering the scene meshes](#rendering-the-scene-meshes));
- in the viewer each pixel is kept against a fixed per-pixel hash threshold;
- in the Sun's shadow maps a lattice casts its mean cover through a 3 × 3 ordered threshold, which the maps'
  3 × 3 filter averages exactly.

A material named `gridfin` is a rocket's grid fin: a square grid of plates with no diagonals. Once a cell is
under 3 to 6 pixels it is drawn solid at the grid's mean look instead of cut out, since a sub-pixel grid of plates
reads as noise. The cut-outs are real geometry: the Detail toggle does not remove them.

## Which satellites get a mesh

Any model satellite whose mesh spans more than about 1.5-3 px on screen is drawn as a mesh, with no selection
needed.

```mermaid
flowchart LR
  O["sat_orbit.comp<br/>meshPx per satellite"] --> F["sat_flare.comp<br/>candidates past nominatePx<br/>(≤ 1024)"]
  F -->|next frame| C["recordMeshScene() (CPU)<br/>sort by size, take ≤ 256,<br/>poses + photometry in double"]
  C --> K["MeshKeepBuf<br/>sprite keep weights"] --> F2["sat_flare.comp<br/>(same frame)"]
  C --> R["SatMeshRenderer::recordScene()"]
```

1. **Size.** `sat_orbit.comp` writes each model satellite's on-screen diameter into the pre-photometry record
   (`meshPx`), from the type's mesh radius and the pixel angle (0 when meshes are off).
2. **Nomination.** `sat_flare.comp` lists every satellite past the CPU's nomination size into
   `GpuSatListHeader::meshCand[1024]` (satellite, size, final effectFlare, sprite size). It lists one however
   faint its point would be: the point's visibility cull (`visThresh`) decides only the sprite. A backlit
   neighbour in a cluster, its reflected flux hovering at the threshold, would otherwise leave the draw list on
   every frame its flux dipped, and the Sun it covers would flash through.
3. **Choice.** The CPU sorts last frame's candidates by size and meshes the largest 256
   (`kMaxMeshInstances`; one slot is kept for the followed satellite). There is one frame of lag in **which**
   satellites are meshed, none in **where** they are.
4. **Adaptive fade size.** `meshFadePx` (minimum 1.5 px) eases toward the size of the 80 %-of-the-cap'th
   largest candidate (rising in about 0.15 s, falling in about 1 s) but never below the cap'th, so no more than
   the cap ever fade in and none is cut off part-way through its fade. It rises by 30 % while the candidate
   list overflows. With a fixed threshold, in the AI ring about 250 satellites are mesh-sized at once, and
   which of them got a mesh would change every frame.
5. **Per instance**, evaluated in parallel on the CPU in double: the pose (`evalGroupPoses()`), the photometry
   (`evalSatPhotometry()`: lit factor, earthshine), the fades, the bloom scale, the glare normalisation and the
   glint direction. Separately, `sat_orbit.comp` lists every satellite within 20 km of the eye so the CPU can
   evaluate the nearest 128 — and always the ridden satellite — in double precision relative to the eye, keeping
   points and models aligned to well under a millimetre.

**The followed satellite** is always meshed, decided on the CPU, even in the Earth's shadow where the GPU never
lists it.

### Launch objects

Rockets, the payload stacks on an upper stage, fairing halves, launch pads and landing ships are not in the GPU's
candidate list. The CPU places them itself, each as a fixed state (position, velocity and body axis, from the
launch model at the frame's time), in reserved instance slots: up to 6 rockets, 16 pads, 48 stacked satellites and
8 ships, each drawn once it is about 1.4 px across, plus a slot for the followed transient and one for the
selection. A station's robotic arm (Canadarm2 on the ISS) takes 8 more slots: its two booms and wrist are posed in
the station's frame by the berthing timeline (see [Crew flights](../simulation/crew-flights.md#berthing)) and drawn
once a boom is about 1.4 px long. A station with its arm resolved, or with a visiting vehicle near it, is placed by
the CPU as the followed satellite is, so it is drawn in the Earth's shadow too. Rocket models' attitude comes from their body axis rather than an attitude law. See
[Rockets](../simulation/rockets.md) and [Launches](../simulation/launches.md).

### The hand-off from sprite to mesh

| | Range (× `meshFadePx`) | Default |
|---|---|---|
| mesh fades in | 1 → 2 | 1.5 → 3 px |
| sprite fades out | 1 → 6.7 | 1.5 → 10 px |

The sprite (the magnitude-based point, bloom and glare) fades over a wider range than the mesh fades in, so
the flare the observer expects stays with the satellite while its model resolves. The CPU writes the sprite
weights to `MeshKeepBuf` (`GpuMeshKeepList`), which `sat_flare.comp` reads **in the same frame**; if the GPU
faded the sprite the frame it nominated it while the mesh arrived a frame later, the satellite would blink out
for a frame.

While handing over, a meshed satellite's sprite is placed **on its glint**: at the Sun's image in its dominant
lobe, weighted by that lobe's specular share, rather than at the model's centre, so the flare does not jump
when the mesh's own glints take over. The image point (where the mirror direction from the camera meets the
lobe's plane, computed on the CPU in double) is clamped to the lobe's extent as a **square** of the lobe's area,
along the group's own in-plane body axes. A circle of half the side would cut off the corners: an 18 m quad-sail
Reflect Orbital mirror seen a few degrees off its beam axis can place the Sun's image near a corner of its
~12 m half-diagonal. It is drawn at 95 % of its range so its own mesh does not depth-hide it across 4–10 px.

**Energy-matched bloom and bright-region glare.** Each instance's `bloomScale` is the bloom seed its sprite
would have put down, \(b(\text{effectFlare}) \times\) the point disc area, per unit of rendered flux
\(\sum L\,\Omega\,r^2/\pi = I\), times the share the sprite has given up. `mesh_bloom.frag` takes the larger of
this energy-matched seed and the pixel's own displayed surface-brightness bloom (scaled by
`photometry.model_glare`), so sprite bloom plus mesh bloom stays continuous and close-up bright models bloom
over their full area. `glareNorm` lets a mesh glint glare as the sprite did: `glare_find.comp` accumulates
full-resolution specular light per instance (`smoothstep(1.2, 6.0, pi*L/E) * roughK`, where `roughK` ramps
from 1 to 0 over roughness 0.04–0.10) into `MeshGlareAccum` using exact 64-bit fixed-point radiance and
bounded centroid weights, and `glare_finalize.comp` emits `GpuGlintList` entries. Sprite glare crossfades
linearly into per-instance bright-region mesh glare over `5 → 10` px (`glare_mesh_scene.vert`). Sunlit solar
panels (`pi*L/E` ~ 4–36), mirrors and OSR radiators glare, while diffuse paint (`<= 1.0`), earthshine
(`<= 0.30`) and rough metal (stainless steel at 0.12) do not. The viewer's glare source applies the same gate,
and scene mesh glints take part in screen-space glare clustering (see [Points, bloom and glare](points-bloom-glare.md)).

**Picking.** Meshed satellites are hit-tested against their model's bounding circle (`meshDrawn`), ahead of
sprites, since they have no sprite left to click.

## Rendering the scene meshes

Scene models (satellites, stations, rockets, pads, ships) are drawn by a deferred pipeline of their own, at the
window's resolution with 4 × MSAA at every preset and render scale. They are not part of the sky pass's image and
never pass through the sky's render scale or its temporal filter: the [sky TAA](atmosphere-and-sky.md#sky-taa)
reprojects a static world and has no history for a model that moves against it, so a mesh inside it shimmered
whenever the camera rode with a satellite or the render scale was below 100 %.

```mermaid
flowchart LR
  G["G-buffer<br/>sat_mesh.frag -DMESH_GBUF_PASS<br/>4x MSAA"] --> S["shadow maps<br/>mesh_shadow.vert/.frag"]
  S --> CL["clouds, sharp reflections"]
  CL --> L["lighting + resolve<br/>mesh_deferred_light.comp"]
  L --> M["mesh_composite.frag<br/>(main pass)"]
  L --> B["mesh_bloom.frag, glare_find.comp"]
```

- **Positions** are camera-relative, from double, in ECEF axes with the origin at the eye. The camera rotation
  is ENU(observer) × `SkyCamera`, the same basis the sky uses.
- **Projection.** Infinite **reverse-Z**: depth = 2 cm / distance, compare GREATER, cleared to 0. Float depth
  then keeps precision from 1 cm to beyond 1000 km.
- **G-buffer** (`SatMeshRenderer::recordScene()`, `sat_mesh.frag -DMESH_GBUF_PASS`, packing in
  `include/mesh_gbuf.glsl`): three RGBA8 targets, one R8 and a D32F reverse-Z depth, 4 samples a pixel, drawn only
  inside the models' screen rectangle. One draw a mesh and no depth pre-pass: the pass does no lighting, so
  overdraw is cheap.
- **An open lattice is fractional sample coverage.** A truss pixel keeps `keep × 4` of its four samples (the mask
  rotated by a per-pixel hash) and carries the rest of its coverage in the ids' spare bits as an opacity, so a truss
  is the same every frame. Solid and translucent materials reuse those bits for their transmission.
- **Lighting and resolve** (`recordLighting()`, `mesh_deferred_light.comp`, the BRDF in
  `include/sat_mesh_light.glsl`) runs after the clouds and the sharp reflections. It lights each distinct sample of
  a pixel and tonemaps **per sample** with the sky's display transform (white balance, tone curve, dark-sky toe):
  an edge resolved before the tonemap aliases at every bright panel. Procedural line patterns (cell gaps, seams,
  truss members) are filtered with a tent two footprints wide, so a sub-pixel line does not step from row to row.
- **Composite.** `mesh_composite.frag` blends the display target over the finished background in the main pass
  (premultiplied), depth-tested at the pixel's nearest sample against terrain, sea and opaque cloud, then writes
  the mesh's depth where it covers half the pixel or more, so the points, stars and planets drawn next hide behind
  it.

The lighting pass writes three targets at the window's extent (`VK_IMAGE_LAYOUT_GENERAL`, cleared inside the
models' rectangle):

| Target | Format | Holds | Read by |
|---|---|---|---|
| display | RGBA16F | premultiplied display colour × coverage | `mesh_composite.frag` |
| HDR | RGBA32F | pre-exposure radiance; alpha = instance slot + 1 + the photometric share | `mesh_bloom.frag` (inside the flare-source pass), `glare_find.comp` |
| distance | R32F | **true** distance from the camera (0 = none; never a half float) | `mesh_composite.frag`, and `sat_sky.frag` at the Sun's place on screen |

The G-buffer is 68 B a pixel, the three outputs 28 B. Measured against the forward renderer the pipeline replaced
(RTX 3070 Ti, 1920 × 1009, GPU frame): the ISS at 70 m 17.3 → 13.6 ms, a Starship launch 18.6 → 16.7 ms, Starmind
at 740 km and a Reflect mirror within about 0.5 ms. The Performance tab's `mesh_scene` bucket (G-buffer and
lighting) reads 0.7-1.7 ms in those views.

!!! warning "Invariant"
    The cloud and depth passes do not stop at a mesh: `scene_depth.comp` holds no mesh, and the sky and clouds
    march behind a model as if it were not there. The lighting pass sorts the model against them, from the data
    below. A pass that needs "what is in front of the model" must read it the same way, not from the scene depth.

### The air and cloud in front of a model

- **Air.** The haze in front of a model is read from the sky's
  [aerial-perspective volume](atmosphere-and-sky.md#the-aerial-perspective-volume) (`airFront`, `sky_ap.glsl`),
  exactly as `sat_sky.frag` reads it in front of terrain. It is not a share of the background's in-scatter: the
  near air is lit by the full Sun and the horizon's is not, so a share reads two to three times too dark on a pad a
  few kilometres away. Where the volume does not run (`SKY_LITE`, the camera above 1000 km) the analytic columns'
  share is the fallback.
- **Cloud and plume.** The cloud targets hold the whole column, so the share nearer than the model comes from the
  cloud march's per-ray opacity profile (`cloudFrontShare`, `cv2Profile[]`): its first-contact, half-opacity and
  last-contact depths, bilinear over the four cloud texels. A texel with no profile (exhaust, smoke, the fog layer)
  uses the light-weighted distance ±15 %, the cloud march's own convention, so fog thinner than that spread and a
  texel mixing plume and cloud are approximate.
- **Bloom.** The HDR target is multiplied by the cloud transmittance in front and zeroed behind terrain, so a
  model behind a cloud or a ridge does not bloom or glint through it. The air's extinction is not applied there:
  the bloom scale and glare normalisation are already normalised on the sprite's light.

### The Sun behind a model

The Sun's veiling glare (glare lobes and corona) is light scattered in the eye or lens, in front of whatever the
Sun is seen past, and the lens flare (glow, rays, ghosts) is drawn after the tonemap; both cover the whole screen.
A model in front of the Sun dims both by the **share of the Sun's drawn disc it covers**, everywhere on screen, in
the sky and over the model alike. The lighting pass repeats the glare and flare over the pixels a model covers
(`include/lens_flare.glsl`), and the sky pass draws them elsewhere; both compute the share with one function
(`sunDiscSeen`) over the same 16 taps across the disc (`include/sun_disc_taps.glsl`, a sunflower spiral of equal
areas). A tap counts as covered when any of the pixel's four samples is (`sat_sky.frag` reads the distance target,
the lighting pass its G-buffer); terrain counts too. With no row or column of taps for an edge to cross at once, a
Sun sliding behind a panel's edge or a truss fades in 1/16 steps instead of switching the whole-screen glow on and
off. Every sky shader variant applies it, the sky TAA's pure-sky tiles included; it costs the sky pass about
0.02 ms.

`SKY_LITE` (no preset) draws the same pipeline with the same hand-off, shadows, bloom and glare. Its reflections
are a lightweight analytic Earth and limb (`fastEarthEnv()`) with no per-pixel reflection occluder loop, and it
draws no environment probes, sharp mirror reflections or launch pad towers and tanks (see
[Weak-hardware tiers](hardware-tiers.md)). Meshes are not drawn under the Potato tier or with knockout bit 2097152.

## Reflections

A reflection takes the first available of three sources:

1. **Sharp reflections** (mirror-smooth pixels of up to four chosen instances);
2. an **environment probe** of the full renderer seen from the satellite;
3. **`earth_env.glsl`**, an analytic fallback: the Potato sky's closed-form atmosphere, the textured ground
   and a flat cloud deck, rewritten in ECEF from any origin and scaled into the scene's units, read at a mip
   matching the reflected footprint on the ground.

The Sun is in none of them: the GGX Sun lobe is the glint.

### Environment probes

`SatEnvProbes` renders `sat_sky.frag -DSKY_ENV` as the six faces of a cube around a point, in pre-exposure HDR
(see [Atmosphere and sky](atmosphere-and-sky.md#shader-variants) for what that variant draws). A probe is:

- an RGBA16F cube: 128² per face for the scene (0.7° per texel, enough for ambient light and rough reflections,
  since a mirror takes the [sharp reflection](#sharp-mirror-reflections) instead), 512² for the model viewer;
- a full box-filtered mip chain: the lighting pass reads the mip whose texel spans about 2α of the lobe, with the
  texel size and the last useful level taken from the bound cube itself;
- an order-2 SH irradiance fit (`env_probe_sh.comp`: 1024 Fibonacci-sphere directions read from a blurred mip),
  used as the diffuse Earth light in place of the photometric earthshine.

A probe inside the atmosphere takes the observer's light-pollution dome for its Milky Way and zodiacal light. Near
the ground the `SKY_ENV` render draws no procedural city, so its ground takes the city lights' close-up mean (a
fraction of the night map until its own pixel footprint reaches the street layout's range, as the main view's
procedural cities average), and it ignores the data that belongs to the main observer's frame (the exact elevation
data near the observer, the launch sites' coast patches and pad grading), which describes another place.

**One probe lights the scene.** Every scene model reads one shared probe (slot 1), anchored at the hero: the
followed craft, else the first model drawn. Every instance within 1000 km of it reads it; the viewer keeps its
own (slot 0, `kLiveProbes` = 2), and the shader's eight-cube array aliases the unused slots to the shared one.
Models near each other see nearly the same sky, and one small probe costs a fraction of the memory of one per
model.

**Refresh** (`renderScheduledEnvProbes()`):

| Event | Faces |
|---|---|
| the probe is new, or sim time jumped more than max(30 min, 10 wall seconds of the current warp) | all six |
| the anchor drifted max(20 km, 2 % of its altitude) from where the cube was made, or the observer's Sun elevation moved 1° | one a frame, until all six are redone |

The recorded position updates after the sixth face, so the refresh costs one face a frame (the `env_probes` bucket
reads about 0.01 ms). A rough surface's reflection steps, rather than slides, as a face refreshes. A jump in time
renders the whole cube at once because a probe made by day would otherwise light a pad's tanks pale blue-white for
seconds after a jump to night.

The viewer's probe is refreshed a face per frame (all six for a new satellite, two per frame while it is over
20 km from where the cube was made). Probes are off under Potato and `SKY_LITE`, with the mesh knockout, or with
"Full-renderer reflections" off.

### Sharp mirror reflections

A probe texel is 0.7°: a membrane mirror filling the screen would magnify each texel over dozens of pixels.
For the mirror-smooth pixels of up to `kMaxSharpReflInstances` = 4 instances (those whose type has a
mirror-smooth material, largest on screen first):

1. `mesh_refl_gbuf.comp` (the lighting shader built with `-DMESH_REFL_GBUF`: the same sample decode and
   reflection rule) writes the bounced rays of the **sharp share** \(1 - \operatorname{smoothstep}(0.004, 0.02, \alpha)\)
   of the reflection into the bounce G-buffer: the `mirror` preset entirely, an OSR radiator about three quarters.
   The rest of the lobe still reads the probe. The bounce G-buffer and the two targets below (40 B a pixel) are
   1 × 1 until a model with a mirror-smooth material is drawn, then stay; on Low and Medium (render scale below
   0.75) they run at half resolution, and the lighting pass filters them bilinearly within each instance's own
   pixels, so a mirror's edge stays at the full 4 × MSAA (a quarter of the memory, about 2.9 × faster).
2. Execution is deferred (`SatelliteSim::recordDeferredReflections()`) until immediately after `recordCloudsV2()`,
   so both passes below consume the current frame's Cloud v2 state, Sun/multiple-scattering LUTs, Reflect Orbital
   beam light volume (`cv2BvLightTex` / `cv2BvGround`), and `kDustBuf` rocket plumes.
3. **Tier 2 (`shaders/cloud_refl.comp`)** runs over 2×2 masked quads (`reflGbuf.w == slotId`) for pixel-sharp
   mirror silhouettes, tracing bounced rays through: an 18-step 3D volumetric Cloud v2 march for low-altitude
   craft (`< 80–220` km) transitioning smoothly (`45–110` km) into the analytic orbital multi-layer cloud field
   (`cv2FarColumn`, six mid/high layers, and beam-lit clouds); 16-step cloud-shadowed Reflect Orbital beam shafts
   and closed-form upper-air columns; and cooperative workgroup bounced-ray cone culling over `kDustBuf` for
   rocket plumes and twilight jellyfish bells (`plumeMieTex` ice optics, self-shadowing, Earth/cloud shadows,
   engine lights, and front/behind-cloud compositing).
4. **Tier 1 (`sat_sky.frag -DSKY_ENV -DSKY_REFL`)** renders once per instance from the instance's own position
   inside its screen rectangle into an `RGBA16F` target, discarding pixels of other instances and shading the
   bounced direction with ozone absorption, multiple scattering, hemispherical twilight terrain ambient, Reflect
   Orbital beam ground-spot illumination (transformed from satellite ENU to main observer ENU), world-locked
   procedural nighttime city lights, full Milky Way look with `satAdaptMag` adaptation and widened 20°–60°
   reflected-Sun glare suppression, adapted reflected stars (`envStars` with a 0.015–0.08 rad sun-suppression
   cone), and the Tier 2 cloud/beam/plume composite. (Satellite-in-mirror reflections are not drawn.)
5. The lighting pass adds the result to the sample's light, rescaling the photometric share, since a reflection
   is not part of the model the bloom is normalised by.

This gives main-view parity for flat mirrors at any zoom at the cost of a bounded sky/cloud reflection render
over the mirror's screen area.

### A Reflect Orbital mirror beside its beam

Away from its beam, a mirror is seen by the light its other surfaces scatter. 26.5 deg off the beam at 495 km it has
magnitude 0.59, and that light splits into two parts:

- **The film's wide scatter**, 54%: a diffuse 0.8% of the sunlight, an estimate.
- **The aluminium booms**, 44%. They stand 0.12 m behind the film in the open slits between the quadrants, so they are
  seen from the front.

"Matte black booms (all Reflect mirrors)" paints the booms black (albedo 0.05, roughness 0.40) on every Reflect mirror.
The same view then reads magnitude 1.15. The beam, the spot on the ground and the orbits are unaffected, and the change is
made in place, without rebuilding the roster (`applyReflectBoomFinish()`).

The film's back is matte black (`film_back`, albedo 0.04). This is an estimate: a black back radiates the film's heat and
keeps the unlit side dark. Seen from behind, a mirror is a median 0.41 mag fainter than with a bare aluminium back, and at
most 0.86.

Wrinkles are not modelled. NASA's measurements of sail film suggest a haze about 5 deg wide (one sigma) around the
reflected beam, which would make a mirror much brighter within 10 deg of its beam.

## The model viewer

The satellite info window and its pop-out 3D view show a real satellite (or a rocket stage) where it is now,
rendered offscreen by `recordModelViewer()` (in `recordCompute()`, whenever either window is open):

- **One target** serves both views, sized to whichever is larger; each view samples a centred sub-rectangle of
  its own aspect, so neither is stretched. 4 × MSAA where the format supports it, resolved into a
  swapchain-format image shown through a `UIImage` (a Clay custom element with its own descriptor set).
- **Position and pose** come from the CPU evaluator in ECEF; the model sits at its real distance from the
  camera.
- **Hand-overs.** When the viewed object hands over to what continues it (a stack to its upper stage at staging, an
  upper stage to its entry, a train member to its roster slot), the view switches model in the same frame,
  keeping the camera's direction and scaling its distance by the two models' sizes (`viewerSyncModel()`). A subject
  with no model (a re-entry fireball) keeps the last model, posed at the fireball's position.
- **Lighting.** "Live" uses the sim's Sun (including the Earth's shadow), the viewer's own probe (slot 0) for
  reflections and diffuse Earth light, and a background rendered by the same `SKY_ENV` pipeline at the viewer's
  camera (`SatEnvProbes::recordViewerBg()`, tonemapped by `sat_mesh_bg.frag`). "Studio" uses a fixed Sun at
  35° and the analytic `earth_env.glsl`.
- **Exposure** follows the sky's rule at the satellite: the same curve on the Sun's elevation in the
  satellite's local sky, so a lit satellite over the twilight Earth is shown under the night exposure, as in the
  main view.
- **Display-space terms** in the background and the slot-0 probe (stars, Milky Way, zodiacal light) are divided
  back by the viewer's exposure and gated by the viewer's Sun glare, so a mirror does not show a Milky Way the
  Sun has washed out.
- **Local lights.** With Live light on a tracked object, the viewer takes the main view's local lights (a burning
  engine, a pad's or a ship's floods) with the same per-instance mask, so a rocket on its pad at night is lit
  there as in the scene.
- **A burning stage** shows its flame: `sat_mesh_marker.frag` draws a glowing capsule from the model's engine exit
  (`rocketEngineGeom()`) along the body axis, widening 2.2 × and fading toward its end, white-hot at the exit and
  orange toward the tail, longer and wider in thin air (between 20 and 80 km up); the nozzles glow as in the main
  view, and the camera's centre moves toward the flame so it is in the frame.
- **A station's arm** is drawn beside the station in the pose the main view draws (`viewerArmParts()`).
- **A destroyed or re-entered roster object** shows no model (every group rotation is zeroed, so nothing
  rasterises): the view shows the sky where it was, labelled "Destroyed <date>" or "Re-entered <date>"
  (`buildViewerGoneLabel()`); glare and the photometric check are skipped.
- **Markers** (`sat_mesh_marker.frag`): a fullscreen pass after the model, depth-tested without depth writes.
  Each line pixel takes the line's own depth there, so the model hides the part of a line behind it; the dots
  are always visible unless the Earth hides them. Segments are clipped in clip space (w ≥ 10⁻³, |x|, |y| ≤ 1.5 w)
  before the divide, so a line passing near or behind the camera does not project to millions of pixels. The
  observer marker shows the active observer — the camera itself while in Follow mode, otherwise the ground
  observer.

### Glare on the viewer's glints

With "Glare" on (Live light, a tracked satellite), `SatMeshRenderer::recordViewerGlare()` draws the main view's
glare on the glints that make the flare the ground observer sees:

1. a half-resolution Sun-only render from the viewer camera, in shading **mode 3** (the check's shading,
   writing the **specular** sunlight as \(L d^2\) and \(\pi L_\text{spec} / E_\text{sun}\));
2. `viewer_glare_find.comp` runs a single-workgroup float32 reduction with the same `smoothstep(1.2, 6.0, pi*L/E)`
   specular gate as the main scene, converts summed flux to effectFlare via the observer's display-adapted
   `flarePerI`, and outputs a bright-region centroid and screen radius `srcRadPx`;
3. `glare_mesh.vert/.frag` draw the glare additively onto the resolved image.

Only specular reflections glare, so a Sun-facing rough array does not. The glints carry the viewer camera's range,
so they take the full proximity glare size. At the "Observer" camera preset the glints carry exactly their share
of the ground flare.

### The photometric check

"Check" renders the model Sun-only into a 512² R32F target, single-sampled, from the viewer's current direction
at 60 model radii (shading mode 1: scalar, no patterns, writing \(L d^2\)). The next frame reads it back and
integrates

\[
I = \sum_\text{pixels} L\,d^2\,\frac{\Omega_\text{px}}{\pi}
\]

which is the radiant intensity per unit irradiance. It is compared, as magnitudes at 1000 km, with
`evalSatLobesPosed()` for the same pose, Sun and direction. With shadows on the two differ by the lobe model's
occlusion sampling error; with shadows off, by render tessellation and smooth normals against baked lobes. The
accepted errors are listed in [Results and known residuals](../accuracy/results.md).

## Follow mode

In follow mode ("Go to", key `G`) the camera rides with a satellite and **is** the active observer: the eye is
satellite + an offset in its along/cross/radial frame, in double, and the sky shaders, selection panel magnitude,
Info window sky position and brightness, and the 3D view's observer marker and Observer preset all describe what
is seen from the camera. Only the last ground position is remembered for Exit and Return and for `settings.json`.
The followed satellite is always meshed (even in shadow), its sprite fade goes through the same keep list, and
the scene projection's reverse-Z keeps a mesh centimetres from the camera precise. The camera and flight logic
belong to [Controls](../using/controls.md).

## Settings

| UI label (tab) | `settings.json` key | Default |
|---|---|---|
| Full-renderer reflections (Photometry) | `photometry.full_renderer_reflections` | on |
| Sharp mirror reflections (Photometry) | `photometry.sharp_mirror_reflections` | on |
| Model glare (Photometry) | `photometry.model_glare` | 4.0 |
| Matte black booms (all Reflect mirrors) (Constellations, Mitigation Lab) | `photometry.reflect_matte_booms` | off |
| Model shadow maps (Photometry) | `photometry.mesh_shadow_maps` | on |
| Satellite part occlusion (Photometry / View popup) | `photometry.sat_part_occlusion` | 1 (`Starmind`; 0 = Off, 2 = All) |

`photometry.sat_part_occlusion` gates GPU point-photometry self-occlusion (using 1-DOF sliced and 2D rigid
octahedral visibility masks plus live fallback passes); close-up rendered meshes always cast exact self-shadows (shadow maps on the heroes, per-pixel rays elsewhere). The mesh pass's knockout bit (2097152) and the shadow acceleration's
(8388608) are profiling switches, not settings.

## Where in the code

- `src/simulations/SatMeshRenderer.h/.cpp`: the renderer (`recordScene()`, `recordShadowMaps()`, `recordLighting()`, `recordBloom()`,
  `recordReflections()`, `recordViewer()`, `recordViewerGlare()`, `recordCheck()`, `writeShadowAccel()`),
  `GpuMeshFrame` (with the local lights and the viewer's flame), `GpuMeshInstance`.
- `src/simulations/SatEnvProbes.h/.cpp`: probes and the viewer background.
- `src/simulations/SatMesh.h/.cpp`: `buildSatRenderMesh()`.
- `src/simulations/SatelliteSim.cpp`: `recordMeshScene()`, `recordDeferredReflections()`,
  `renderScheduledEnvProbes()`, `nearestRenderedProbe()`, `envActive()`, `recordModelViewer()`, `viewerSyncModel()`;
  `src/simulations/SatelliteSimCloudsV2.cpp`: `cloud_refl.comp` setup;
  `src/simulations/SatelliteSimLaunches.cpp`: the launch objects' mesh jobs, `launchArmJobs()`, `viewerArmParts()`,
  `meshLightAdd()`, `meshLightMask()`; `src/simulations/SatelliteSimUI.cpp`:
  `updateViewerView()`, the info window and pop-out, `viewerGoneFate()`, `buildViewerGoneLabel()`;
  `shaders/sat_sky.frag`: the Sun's disc share behind a model (`sunDiscSeen()`) and `SKY_REFL`.
- `shaders/sat_mesh.vert/.frag`, `shaders/include/sat_mesh_common.glsl`, `shaders/include/earth_env.glsl`,
  `shaders/cloud_refl.comp`, `shaders/mesh_bloom.frag`, `shaders/glare_find.comp`, `shaders/glare_finalize.comp`,
  `shaders/mesh_deferred_light.comp` (also built as `mesh_refl_gbuf.comp`), `shaders/mesh_composite.frag`,
  `shaders/mesh_shadow.vert/.frag`, `shaders/include/mesh_gbuf.glsl`, `shaders/include/sat_mesh_light.glsl`,
  `shaders/include/sun_disc_taps.glsl`, `shaders/include/lens_flare.glsl`, `shaders/env_probe_sh.comp`, `shaders/sat_mesh_bg.frag`,
  `shaders/sat_mesh_marker.frag`, `shaders/viewer_glare_find.comp`.
