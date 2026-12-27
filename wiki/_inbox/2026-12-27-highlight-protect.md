# The auto exposure protects the whites

- New: beside the frame's mean the meter reads the whole frame's whites, and the darker of the two answers holds. The level that 1% of a 64x36
  copy of the frame exceeds (after a 3x3 erosion, the Sun's disc and the drawn models left out) is held at 0.89 of white.
- Setting: `clouds_v2.highlight_protect` (json only, 0..1, default 1). Off at night on the ground, with the auto exposure off, and in photo mode's sensor.
- Easing: 0.8 s down, 8 s up (1.6 s when the view has turned away), at rest within 0.2 EV.
- Pure white (> 0.95 in every channel), Exposure 0.95: sunset with the Sun at 3 deg 12.0 -> 0.5% (-1.3 EV); terminator from 420 km 13.2 -> 1.0% (-1.0 EV).
  Day, orbit by day, cities at night and the Milky Way are unchanged (within 0.01 EV).
- Pages: rendering/atmosphere-and-sky.md (auto exposure).
