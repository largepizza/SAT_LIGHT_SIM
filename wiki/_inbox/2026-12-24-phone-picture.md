---
pages: [using/graphics-settings.md, rendering/points-bloom-glare.md]
code: [src/simulations/SatelliteSimPhonePicture.cpp, shaders/include/point_style.glsl, web/MOBILE.md]
---
## Now
Sizes of points, bloom, glare, planets and orbit lines are in monitor pixels times a screen scale (Settings > Photometry, automatic: 1 on
a desktop, the device's pixel ratio / 1.2 on a phone). On a phone Planetarium renders the background at 40% (25-50%, automatic, 30 fps),
resolves it at 65% of the screen, uses sky shaders without the clouds' part, and the field of view is the shorter side's.
