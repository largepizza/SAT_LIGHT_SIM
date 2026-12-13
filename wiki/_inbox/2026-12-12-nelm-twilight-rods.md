---
pages: [simulation/visibility.md, rendering/atmosphere-and-sky.md]
code: [src/simulations/SatelliteSim.cpp, tools/harness/sky_spectra.py, tools/harness/sensor_scene_gate.py, docs/subsystems/sky-bodies.md]
---
## Now
The naked-eye limit (updateStars `ilimOf`) is Schaefer's (1990) rod and cone thresholds, the lower winning, plus
`stars.limit_boost` (1.2 mag, a keen dark-adapted eye) faded as the sky brightens. Twilight's own light counts for more
on the rods' side: (1) the rods' background takes the twilight term x 1.45 (`kNelmTwScot`: the twilight sky's
scotopic light per V over the moonlit sky's, from sky_spectra.py's spectra x CIE V'(lambda); the cones take V);
(2) the boost's fade takes it x 6 (`kNelmTwAdapt`: full dark adaptation trails a sky dimming ~0.2 mag a minute, about
the sky 2 deg of Sun earlier; fitted to the Sun -12 point). Twilight here is the ramp's light above its 26.0 floor,
so without twilight nothing changes: pristine 7.82, Mauna Kea moonless 7.80, Phoenix 4.21, Sao Paulo 4.21, Mauna Kea
under the full Moon 82 deg up 4.33. Zenith limit at Mauna Kea (fov 100), Sun -3 / -6 / -9 / -12 / -15 / -18: 1.53 /
3.53 / 4.14 / 5.11 / 7.09 / 7.80 against observers' 0.42 / 2.85 / 4.40 / 4.94 / 5.48 / ~6.0 (Belokrylov et al. 2011).

## History
Before (2026-12-12, after the twilight ramp was refitted to measured sky brightness) the zenith limit at Sun -9 /
-12 / -15 was 4.18 / 5.69 / 7.51 and the -12 failed sensor_scene_gate.py's row (4.94 within 0.6). Any function of the sky's V brightness alone cannot fit the observers:
Mauna Kea's moonlit sky (18.94 mag/arcsec^2, limit 4.97 kept) is brighter than the -12 twilight (19.56) yet must
show more stars, and Phoenix (17.25, 4.21 kept) is darker than -9 (16.99) where observers reach 4.40, beyond the
cones' ceiling (4.30). -6 (3.53 against 2.85) is the cones' branch near its absolute threshold and stays.
