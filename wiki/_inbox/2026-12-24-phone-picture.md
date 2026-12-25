---
pages: [using/graphics-settings.md, rendering/points-bloom-glare.md]
code: [src/simulations/SatelliteSimPhonePicture.cpp, shaders/include/point_style.glsl, web/MOBILE.md]
---
## Now
Sizes of points, bloom, glare, planets and orbit lines are in monitor pixels times a screen scale (Settings > Photometry, automatic: 1 on
a desktop, the device's pixel ratio / 1.2 on a phone). On a phone Planetarium renders the background at 40% (25-50%, automatic, 30 fps),
resolves it at 65% of the screen, uses sky shaders without the clouds' part, and the field of view is the shorter side's.
On a phone the satellites' positions are computed for those that can stand above the horizon (a list renewed every 15 s; same visible
count), the aurora, beams, engine lights, city lights only run where they can show, the weather map only for the haze, and Potato renders at full scale.
A phone keeps the mode that was picked (no switch to Potato by the boot check).
