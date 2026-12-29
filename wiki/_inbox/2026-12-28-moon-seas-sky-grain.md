---
pages: [rendering/moon-and-eclipses.md, rendering/atmosphere-and-sky.md]
code: [shaders/sat_sky.frag, shaders/taa_restore_colour.frag, src/simulations/SatelliteSim.cpp]
---
## Now
The Moon's disc is limited as a whole so that a full Moon's seas stay readable at the night exposure, on every machine. Crescents, the daytime Moon and
the umbra are untouched, and so is the Moon's light on everything else. Photo mode keeps its own exposure.
The resolved picture is drawn to the 8-bit screen with half a step of grain (`display.sky_grain`), so dark skies show no rings.
Go to eases the last hundred kilometres to a satellite by a constant ratio, and lands behind and above one that is below the horizon.

## History
2026-12-28: all three came from the phone version. Until then a high full Moon was an even white disc on a computer.
