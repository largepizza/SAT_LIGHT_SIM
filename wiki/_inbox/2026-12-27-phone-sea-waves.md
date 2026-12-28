---
pages: [rendering/sea.md]
code: [shaders/include/phone_sea.glsl, shaders/sat_sky_phone.frag, src/simulations/SatelliteSimPhoneSea.cpp]
---
## Now
A phone's sea (Planetarium and Full) has the desktop's waves. Each of the five sizes of wave is read from one small repeating picture of their
shape instead of being computed, at its own scale, turn and speed. Near the eye the waves are displaced: a crest hides what lies behind it. From
300 m to 1 km up the displacement fades, and where a pixel holds a whole wave a simple noise takes over. Potato keeps the noise alone.

The points of light mirrored in a phone's water stand where the ground drawn is water (the streamed heights), not where the coarse water map says so.

## History
2026-12-27: until then the phone's sea was flat with a noise normal and paler than the desktop's.
