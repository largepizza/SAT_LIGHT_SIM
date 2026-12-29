---
pages: [using/browser.md, rendering/satellites.md]
code: [src/simulations/SatelliteSimPhonePicture.cpp, src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSimSatStats.cpp, src/simulations/SatelliteSimBootChooser.cpp, web/vkwgpu/commands.cpp, web/MOBILE.md]
---
## Now
On a phone (the browser build; a PC is unchanged) the passes over the satellites (their orbits and light, the photometry, the list of those near the sky)
run in short pieces of about 2 ms on a Galaxy S22, each handed to the graphics card by itself. Satellites, brightness and beams are the same as in one long pass.

In fast flight or with a fast clock the number of satellites to work through is taken from the last count with a margin that no satellite can cross in the time.

What follows them (the lights of cities, bloom, glare, lights mirrored in water, the aurora, the sky and its upscaling) goes to the graphics card in parts of its own too, with the same picture.
The glare's grouping and the list of lights mirrored in water are cut by how many satellites are in view, so that each part stays about as long.

The streamed ground is worked out in such parts too: new tiles, the ground's heights at each level of detail, its drawing and its depth. A phone brings in at most about half a level
of detail a frame, coarse before fine; in fast low flight the finest levels wait until the view slows down.

When a phone is still over its time at the lowest resolution, the satellites' positions are worked out every second frame. A rocket or a pad's tower far away does not hold that off;
a rocket that moves in the picture does. So do satellites that pass fast (an eye above 270 km, a narrow field of view) and meteors: their points
would be seen to go in steps.

The points, their bloom and their glare are drawn in ranges of at most 65,536 satellites, with the same picture.

Settings > Performance has no Knockouts group on a phone. Settings saved with Low, Medium, High, Ultra or a Custom mode with clouds start in Planetarium.

The Satellite Light Statistics window on a phone makes its table over about 12 frames, a sweep over a minute or less. Each table is of one moment.

The phone version has two graphics modes, Planetarium and Potato. The volumetric clouds, the weather and the exhaust plumes are not in it.

An engine's flame in view is drawn on a phone inside a rectangle round it; the rest of the sky's picture is made as it is without a launch.

## History
2026-12-25: one long pass could stand still on the S22's graphics card, and the browser then lost the device. In a test page with that pass alone it stopped
26 times in 86 s of running, in pieces never in 181 s.
