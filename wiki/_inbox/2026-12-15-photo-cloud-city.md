---
pages: [using/index.md, development/architecture.md]
code: [shaders/cloud_v2_march.comp, shaders/include/cv2_far_lit.glsl, src/simulations/SatelliteSimPhotoScene.cpp, shaders/sat_sky.frag]
---
## Now
In a photo mode exposure, city light on clouds is computed inside the cloud march (and the far cloud layer), not added
after compositing. The physical gain set passes the night map's scale (kSensorCityU 1.25e-5 u x the pre-gain G) in
`cloud.sensorSkyTint[1].w`; the march reads the night map's B-spline at mip 3, removes the land/ocean base and a 0.0005
floor, and lights each sample in the local lamp colour with the eye's base-to-top shading, so a thick base seen from
below returns ~0.6 x the map. Each sample is dimmed by the air in front of it. sensor_scene_gate `cloud_city` reads an
implied map value of 0.28 (band 0.05-1), `cloud_dark` 0.13 of the clear zenith.

## History
2026-12-15 (issue_20261215_202659, issue_20261215_203134): the old flat term in sat_sky.frag's sensor tap had an
opacity gate that turned into a cliff near the horizon and no air extinction, so clouds over a city 50-100 km away
drew hard-edged white bands (1.4e-6 u, ~150x the sky). Now the brightest of them are 2.3e-7 u (Bonoua) and 1.3e-7 u
(Warnes), warm amber, with no clipping in the reporter's display (max 184/255, was 255).
