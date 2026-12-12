---
pages: ["new: rendering/photo-mode.md", "new: rendering/deep-star-catalogue.md", development/tools.md, reference/attributions.md]
code: [src/simulations/SatelliteSimPhotoSky.cpp, src/simulations/SatelliteSimPhoto.h, shaders/sensor_image.vert, shaders/sensor_image.frag, shaders/sensor_image.comp, tools/harness/sensor_sky_gate.py, assets/stars/deep/, THIRD_PARTY_NOTICES.txt, docs/subsystems/photo-mode.md]
---
## Now
Photo mode's exposures hold the deep sky. The app ships `assets/stars/deep/star_tiles_g12.bin` (3,088,011 stars,
Gaia DR3 G < 12 with the HYG stars at the bright end, 50.8 MB) and `star_counts.bin` (Gaia's star counts per
HEALPix tile per half magnitude, 7.7 MB), and reads them the first time an exposure wants stars, never at start-up.
An exposure draws every catalogue star of its field at the sim's date (proper motion applied in double), statistical
"fill" stars from G 12 to G 21 that reproduce Gaia's counts tile by tile, and the deep-sky objects of
`dso_catalog.json`: globular clusters as resolved stars plus a smooth remainder, open clusters as stars, galaxies and
planetary nebulae as smooth images. While the tiles are loaded they are the only source of stars (the eye view's HYG
catalogue is a subset of them); without the files photo mode falls back to the HYG stars and says so in
`sensor state` -> `sky.note`. In a tile where a globular or open cluster is drawn the fill is thinned to the count of the
surrounding tiles, because Gaia's counts there include the cluster's own stars and the object model draws them.

Each exposure has a limiting magnitude: a star is skipped when its electrons over the exposure are under 0.1 of the
1-sigma noise (sky, dark current, read noise) inside its own footprint. The list is cut at the brightest of that
limit, the end of the catalogue (G 21) and a cap of 2,000,000 stars; `sensor state` -> `sky.limit` reports the limit,
the 5-sigma point-source limit and which of the three applied. A star that does not move on the sensor is drawn once
per exposure instead of once per batch of sub-steps.

Smooth images are float32 textures in electrons per second, added on the GPU into the sensor target times the
exposure time (`sensor_image` shaders), so the viewfinder, the statistics and the exported frame agree. When the
field moves on the sensor (a fixed mount, alt-az field rotation) each object keeps its own image, added per batch
at the whole-pixel shift of its centre and rastered again only after it has moved 64 px or turned 3 px at its radius.

Harness: `sensor sky [deep= fill= dso=0|1] [frac=] [cap=] [once=0|1]`, `sensor sky stars`, `sensor sky objects`,
`sensor sky reload [dir=]`.
Gate: `python tools/harness/sensor_sky_gate.py` (star lists against `SkyTool field`, photometry of five catalogue
stars, Barnard's Star at the sim's epoch, M13 / M31 / M57 against their catalogue magnitudes, viewfinder against the
dump). Gaia DR3 is credited in `THIRD_PARTY_NOTICES.txt` (CC BY-SA 3.0 IGO, the DPAC acknowledgement); the tile files
are derived databases under the same share-alike terms.

## History
Until this change photo mode drew the 61,816 HYG stars (V < 8.5) at their J2000 positions and nothing else from
the fixed sky, each star once per batch of sub-steps; a provider's smooth image was summed on the CPU into the
readback copy only and never reached the viewfinder. The measured numbers (limits per preset, star counts and
times, the gate's rows) are in `docs/subsystems/photo-mode.md`, "Sky content".
