---
pages: [using/features.md, development/controls-and-settings.md, "new: using/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoWindow.cpp, src/simulations/SatelliteSimPhotoDraw.cpp, src/simulations/SatelliteSimPhotoSky.cpp, docs/subsystems/photo-mode.md]
---
## Now
The photo mode window's Sky content group has a switch for every source an exposure collects, each with a one-line
tooltip: Stars, and under it Deep stars (Gaia), Faint-star fill and Galaxies and clusters; Nebulae, and under it
Diffuse H-alpha; Planets; Satellites; Sky background, and under it the Landscape and sky scene, and under that Milky
Way glow, Zodiacal light and Hide sources behind terrain and cloud; Atmospheric extinction. A switch whose parent is
off is greyed and says what it needs. A "Background" line says where the exposure's background comes from (the
scene render, with the flat sky model as its fallback, or the flat model). All of them are on by default.

The Instrument group shows the filter in use; a mono camera's "Filters" button lists As built, U B V R I L g r and the
7 nm Ha / OIII / SII; a colour camera shows its built-in R G B and explains why it takes no filter.

A new "This frame" group shows, for the last exposure or as an estimate for one started now: the faintest star at 5
sigma per band, where the star list was cut and why, the stars and galaxies drawn, the sky at the centre in
mag/arcsec^2 and electrons per pixel, the extinction at the centre, with the scene the haze / dust layer and the
sources hidden behind terrain or cloud, the star width (FWHM, arcsec and px) with the light inside 1, 2 and 4 FWHM,
and the nebulae in the field with their data caveats.

While an exposure waits for its scene render (about a second) the status reads "Rendering the scene...". With the
viewfinder off the player keeps seeing the last picture of their own view during the render instead of the
sensor's camera.

"Reset photo mode" (two clicks) puts every photo mode choice back to the first-opening defaults. Satellite-rate
tracking is restored next session on the same satellite (saved by constellation and place in it); if that satellite
is gone the window says so and tracks the stars. Hot pixels take the instrument's numbers (`hot_pixel_fraction`,
`hot_pixel_e_per_s` in `data/instruments.json`, default 0.02 % at 20 e-/s).

New `photo` keys in settings.json: `deep_stars`, `faint_fill`, `deep_sky_objects`, `nebulae`, `h_alpha_underlay`,
`scene`, `scene_milky_way`, `scene_zodiacal`, `scene_occlude`, `frame_readout`, `filter`, `track_sat`.

## History
The first window (same day) had only stars, planets, satellites, sky background and extinction, kept no tracked
satellite across sessions, and showed the sensor's camera on the eye view for the ~0.9 s of a scene render when the
viewfinder was off.
