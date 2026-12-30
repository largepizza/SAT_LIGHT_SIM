---
pages: [rendering/clouds/march.md]
code: [shaders/cloud_v2_march.comp]
---
## Now
The sky's light passed on by a cloud depends on the whole optical depth of the view ray. The march stops at 1 % transmittance; the rest is read in five steps, each twice the
last (7.75 km), one cell of the occupancy clipmap's light mean per step, chosen by three independent random numbers over a smooth 27-cell kernel, and the coarse field past the
clipmap's reach. The light behind the cloud includes the high ice (cirrus) at that place. A ray whose cloud opacity is under 1e-4 skips the term (0 / 0 otherwise, and the
resolve drops the haze of a NaN ray). Setting `clouds_v2.sky_light_depth` (default 1; 0 = the depth guessed 1.25 km ahead).

Error of the passed-on share against the traced depth: 0.111 -> -0.004 (issue_20261228_181758 shot 4), 0.190 -> -0.005 (shot 1). Pale outline pixels, shot 4: 7.8 -> 1.5 %.
Known limit: a faint pale outline stays where a neutral cloud stands before blue sky, since low clouds beside the edge are not in the light behind it.

## History
2026-12-29: one look 1.25 km ahead gave a third to a half of the true depth at a cloud's edges.
