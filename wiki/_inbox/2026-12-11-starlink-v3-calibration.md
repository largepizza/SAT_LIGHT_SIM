---
pages: [accuracy/validation.md, accuracy/results.md, accuracy/benchmarks.md]
code: [data/benchmarks/mallama2026_starlink_v3.json, tools/benchmarks/v3_replay.py, data/satellite_models/starlink_v3.json, src/simulations/SatModel.cpp, tools/make_starmind_mitigated.py]
---
## Now
The Starlink V3 model is calibrated against Mallama, Cole, McNaught & Harrington 2026 (arXiv:2612.15623): 118
magnitudes of the first Starship-launched V3 batch at 345 km in brightness-mitigation mode. The benchmark file carries
each row's geometry (UTC, satellite elevation / azimuth / height, Sun elevation / azimuth), and
`tools/benchmarks/v3_replay.py` evaluates the model at each observation with `SatModelTool --pass`. The model has the
paper's dimensions (chassis 6.4 x 2.7 m, two arrays 20.2 x 6.36 m, 274 m2) and the `dielectric_mirror_v3` material
preset on its nadir face: GGX alpha 0.10, reflectance 0.90, diffuse 0.003. Residual, model minus observed: mean +0.06
mag over 118 rows; -0.01 and rms 0.48 without one flaring pass (single-measurement accuracy 0.4). Mean at 1000 km: 6.49
against 6.42 observed.

The brightness-mitigated Starmind variants (`photometry.brightness_mitigation`) use the same preset on their nadir
film. Predicted median V on the six shells: 5.8-6.7, with 77-82% of sightings brighter than the IAU limit (as filed
3.3-4.6, 100%). The nadir film is the dominant surface in 66-86% of the sightings over the limit. A bus pitch equal to
the limb dip (23-30 deg) would shade the film: median 8.7-9.3, 26-28% over the limit. The shipped pitch is 4 deg.

## History
Until 2026-12-11 the V3 was a press-report estimate (7.5 x 3.0 m bus, 2 x 28 x 4.2 m arrays) under the gen-2 film
(Beckmann alpha 0.03, fitted to the V2 Mini's 2023 mean of 7.87) and read 1.7 mag too faint against the 118 rows; the
mitigated Starmind read median V 8.5-9.4 with 13-32% over the limit (now quoted as the best case). The fit is one
parameter: a film diffuse floor, the bus paint and an array-leak term fitted alongside it returned to their defaults.
It fits the level, not the phase curve's shape (rows 6.04 / 6.91 / 6.09 at phase 0-20 / 60-80 / 120-140 deg, model
6.62 / 6.62 / 6.52). The same lobe on the V2 Mini reads 6.40 against 7.35 measured, so the V2 family keeps the gen-2
film; an array-back leak of 0.44% closes the V3 mean with a worse rms (0.63) and would make the mitigated Starmind
median V 4.1-5.8. With the calibrated film the 4 deg bus pitch no longer clears the film's lobe: Starminds brighter
than mag 0 return at Rubin on the June night (18 Starmind-hours in darkness; 529 before the pitch, 0 with the gen-2
film). The Kessler prebake was rebaked (the V3's mesh area is in its hash).
