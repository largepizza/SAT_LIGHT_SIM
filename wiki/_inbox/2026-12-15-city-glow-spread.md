---
pages: [rendering/atmosphere-and-sky.md, rendering/clouds/march.md]
code: [shaders/include/sky_atmos.glsl, shaders/sat_sky.frag, shaders/sky_ap.comp]
---
## Now
The air's city glow at each sample reads the night map twice: 75% of the light from an ~80 km blur directly below, 25%
from a 160-310 km blur, so the glow fades out past a city's edge (`cityGlowLum`, `kCityGlowTail`). The tail fades away
between 800 and 3000 km of eye altitude. The part of that glow in front of a cloud is drawn in full from 25 km of cloud
distance and starts at 3 km (eye below 5 km; 40-150 km from 20 km up).

## History
2026-12-15 (issue_20261213_172511, issue_20261213_204920; both the user's decisions): the glow had no lateral spread and
a lit coast ended in a vertical edge (largest step over 25 px 24 -> 13 levels). The front ramp was 12-65 km, which left
clouds at ~35 km with dark caps (38 -> 52-54 against a body of 57). City views about 1% dimmer, dark sites near cities up
to 6% brighter (frame means). No measurable GPU cost.
