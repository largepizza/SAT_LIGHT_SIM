---
pages: [rendering/clouds/march.md]
code: [shaders/cloud_v2_march.comp, shaders/cloud_v2_sunlut.comp, tools/cloud_sky_reference.py]
---
## Now
Of the sky behind a cloud of optical depth tau, e^-tau passes straight and g(tau) - e^-tau scattered forward (the sky about the view ray, blurred by HG 0.85 to 0.4);
the rest, 1 - g, is the hemispheres' ambient. g = e^-tau + (e^-0.04tau - e^-tau) / 0.96 x e^-(tau/18)^2, fitted to path-traced clouds (rms error 0.28; the ambient alone 0.60).
Setting clouds_v2.sky_light_through, 0-1, default 1.

A deep storm's cloud also takes sky and ground light through the side that faces the camera: `CV2_FACE_SKY` (0.75) x 1 / (1 + 0.11 tau) of the depth from the eye x the half sphere
above / below the horizon, less where an anvil stands over the face. It applies to storm objects and to cloud deeper than 3.5-7 km. `clouds_v2.storm_flank_folds` = 1 takes 1.5 and
reduces it by the cloud 0.5 km out (needs the near cloud map).

Known limit: a pale rim still shows round dark clouds at a low Sun.

## History
2026-12-29: before, the sky's light had no view direction.
