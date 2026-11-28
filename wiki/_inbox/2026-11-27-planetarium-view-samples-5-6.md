---
pages: [rendering/hardware-tiers.md, using/graphics-settings.md, rendering/atmosphere-and-sky.md]
code: [src/simulations/SatelliteSimUI.cpp, shaders/sat_sky.frag]
---
## Now
The Planetarium preset marches the atmosphere with 5-6 view samples (`clouds.view_samples_min` 5,
`clouds.view_samples_max` 6). The step count follows the ray's length, so the cap only touches long rays: the low
sky from the ground and the Earth's limb from orbit. The hardware-tiers table's Planetarium column (it still says
4 / 10) should read 5 / 6.

## History
Was 5-10 (the minimum raised from 4 on 2026-11-22 for rings round the zenith at twilight). Lowered on 2026-11-27
for v1.2.1 after profiling the 2015 MacBook Pro (R9 M370X, MoltenVK). There the atmosphere loop is over half of
Planetarium's ~60 ms frame, and the cap takes 60.6 -> 51.8 ms at night on the ground (16.5 -> 19.3 FPS) and
3.5-4 ms from 400 km. The look moves within 4 levels near the zenith at sunset, ~2.4 levels mean on the twilight limb,
and the day limb's blue line is a touch fainter. Measured and dropped: removing the step integral (`atmStepAttn`,
-7..-10 ms) or the multiple scattering (-3..-4 ms) changed the sky visibly (paler sunset with a ring; a darker, duller
day sky). Details: docs/subsystems/render-pipeline.md "Planetarium on the 2015 MacBook".
