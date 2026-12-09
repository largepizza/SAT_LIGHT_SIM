---
pages: [rendering/satellite-meshes.md, rendering/hardware-tiers.md, using/graphics-settings.md, rendering/points-bloom-glare.md]
code: [shaders/mesh_deferred_light.comp, shaders/sat_mesh.frag, shaders/mesh_composite.frag, shaders/mesh_shadow.vert, src/simulations/SatMeshRenderer.cpp, src/simulations/SatEnvProbes.cpp, src/simulations/SatelliteSim.cpp]
---
## Now
Scene models (satellites, stations, rockets, pads) are drawn by a deferred pipeline of their own, at the window's
resolution with 4x MSAA at every preset and render scale; they are not part of the sky pass and never pass through the
sky's render scale or temporal filter. A G-buffer pass (`sat_mesh.frag -DMESH_GBUF_PASS`: three RGBA8 + D32F
reverse-Z, 4 samples, inside the models' screen rectangle; an open lattice is fractional sample coverage, and solid /
translucent materials reuse those 5 bits for `transM`) is followed, after the clouds, by `mesh_deferred_light.comp`,
which lights each distinct sample, tonemaps per sample with the sky's display transform and resolves to a premultiplied
display target, an HDR target (bloom and glint source) and a true distance target; `mesh_composite.frag` blends the
display target over the sky in the main pass (after `taa_depth_restore.frag` restores solid terrain/ocean depth only,
followed by opaque-cloud depth restore `LESS` so half-res opaque clouds never hard-clip meshes). The air in front of a
model is read from the sky's aerial-perspective volume, and the cloud in front from the cloud march's per-ray opacity
profile (first contact / half opacity / last contact); exhaust, smoke and fog use the light-weighted distance +-15%.
The bloom / glint source is dimmed by the cloud in front and zeroed behind terrain.

The Sun's shadows on up to four hero models (the followed and selected craft, then the largest on screen, at least
24 px) come from shadow maps: one 1024^2 D16_UNORM (fallback D32F) layer each, an orthographic frustum round the model
looking down the Sun's direction with its texel grid anchored to the model's body, a fixed 3x3 PCF. Trusses and
render-only parts cast shadows and neighbours shadow each other. Setting: Settings -> Photometry "Model shadow maps",
`photometry.mesh_shadow_maps`, default on; off = the analytic shadow rays against each model's occluder primitives.

Reflections and ambient light for every scene model come from ONE shared 128^2 environment probe anchored at the hero
(the followed craft, else the first model), refreshed one face a frame once it has drifted max(20 km, 2% of altitude)
or the Sun's elevation moved 1 degree. The model viewer keeps its own 512^2 probe. Sharp mirror targets are allocated
only once a mirror model is drawn, and run at half resolution with slot-aware 2x2 bilinear filtering on Low/Medium
(`renderScaleNow < 0.75`, 1/4 VRAM and ~2.9x faster `sharp_refl`). Planetarium (`SKY_LITE`) uses lightweight analytic
Earth/limb reflections (`fastEarthEnv`) and skips per-pixel reflection occluder loops (ISS close-up GPU 5.5 -> 3.6 ms).

Performance tab / `perf` buckets: `env_probes`, `mesh_scene`, `sharp_refl`. RTX 3070 Ti, 1920x1009, frame ms before ->
after: Starmind at 740 km 16.3 -> 15.9, ISS at 70 m 17.3 -> 13.6, Reflect mirror 27.0 -> 26.5, Starship launch
18.6 -> 16.7. Planetarium's sky shader is 212,312 B of its 230,400 B budget (the in-sky mesh composite is gone).

## History
Until 2026-12-08 models were shaded forward into a full-resolution target that `sat_sky.frag` composited as the pixel's
surface, so below 100% render scale they were sampled at the sky's resolution and resolved by the sky TAA
(issue_20261208_185855: Starmind panels and trusses shimmering at a 0.80 orbit render scale). The TAA needed a mesh
marker (alpha 0.90625) and a stepped lattice threshold; both are gone. Seven 256^2 scene probes, each following its own
satellite, are replaced by the shared one (-25 MB). A first version of the air in front of a model scaled the
background's in-scatter by the transmittance share; it read 2-3x low (a pad 1.5-12 km away 20-40 levels too dark)
because the near air is lit by the full Sun and the horizon's is not. Mesh vertex / index buffers moved from
host-visible to device-local memory: one draw of the 32k-triangle Starship stack cost ~0.5 ms there. Known limits of
the shadow maps: edges 4-5 px wide on ISS close-ups (an 11 cm texel with the whole station in one layer), and a box
truss the light crosses twice shades by one face's cover.
