---
pages: [rendering/clouds/field.md]
code: [shaders/include/clouds_v2_low.glsl]
---
## Now
Cumulus placement mixes the cell noise with a fractal cluster noise (0.5-64 km); between clusters the cloud margin is lowered, which opens clear lanes.
The effect fades out from 65 % to 95 % cover, so closed decks stay closed. Weak cells are eroded with lumps of 17-340 m. On the altostratus share the mid layer's shaping noise
is reduced to a fifth. Settings clouds_v2.cumulus_clustering, cumulus_shreds, altostratus_veil (default 1). The light tiers keep the earlier shapes.

## History
2026-12-29: before, fair-weather cumulus was spread evenly as separate smooth ovals.
