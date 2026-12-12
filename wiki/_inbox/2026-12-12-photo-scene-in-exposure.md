---
pages: ["new: simulation/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoSceneHook.cpp, src/simulations/SatelliteSimPhotoScene.cpp, src/simulations/SatelliteSimPhotoSources.cpp, tools/harness/sensor_scene_gate.py, docs/subsystems/photo-mode.md]
---
## Now
A photo-mode exposure contains the rendered scene. With `scene=1` (the default; `PhotoState::wantScene`, harness
`sensor set scene=0|1`) an exposure first renders the scene at the sensor's field as linear radiance (about 0.9 s,
48 frames; the viewfinder covers the eye's view meanwhile) and adds it to the electron image through image layers:
the air's glow and the sky-brightness model, clouds, terrain, sea, city lights, aurora, the Milky Way's diffuse
light and the zodiacal light. The flat model background is then not drawn, so the sky is counted once; resolved
stars still come from the star catalogues. Under a fixed mount the landscape is still and the sky's light drifts;
under equatorial tracking the landscape smears along its drift and the sky is still: when the two move apart by
more than 24 pixels over the exposure a second render separates the light fixed to the sky (`scenesplit=auto|0|1`).
Stars, planets, satellites and galaxies behind the render's terrain land no light and those behind cloud are dimmed
by its transmittance (`occlude=0|1`). `scenemw` / `scenezod` switch the Milky Way and the zodiacal light; `sensor
state` reports `scene` (status, renders, render_ms, coverage, parts). Measured through `sensor expose` (2026-12-12,
`sensor_scene_gate.py`): dark-site zenith background 46.8 e-/px against the model's 45.6 (-0.03 mag/arcsec^2); a
V = 8 star's flux x 0.990 with the scene on (the cloud march's clear-sky transmittance); the terrain edge within 0.4
px (median) of the scene render's mask; a star behind terrain 0 electrons.

## History
Until 2026-12-12 an exposure held point sources, deep-sky objects and a flat model sky; the scene render was a
separate harness command (`sensorscene`). Found on the way: the ground camera's auto-level turned a rolled scene
render back to level during its settle frames (now held off for the render). Limits kept: the render is at window
resolution (2 to 5 target pixels per render pixel), one instant per exposure, twilight 10 to 30 x too bright,
thick clouds on a moonless night render blue and as bright as the sky.
