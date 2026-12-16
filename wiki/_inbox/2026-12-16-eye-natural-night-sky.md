---
pages: [rendering/atmosphere-and-sky.md, rendering/aurora-airglow.md, simulation/sun-moon-planets.md]
code: [shaders/sat_sky.frag, shaders/include/darksky.glsl]
---
## Now
At night the eye view draws the natural sky's own light (airglow, starlight, zodiacal light: 22.0 mag/arcsec^2 at
the zenith) as a neutral veil behind the clouds. Its level comes from the Milky Way's anchors (0.05 on screen is
21.0 mag/arcsec^2, so the natural sky is 0.0199, x "Milky Way gain (ground)" and the exposure), so the band stands
about 2x over the sky beside it, as in a photograph, and the two move together on that slider. The veil is scaled by
the natural sky's share of the zenith sky's light (skyglow, twilight, the Moon at 39.8 natural skies, reflector beams
and a bright satellite's dazzle take it away), brightens toward the horizon as the airglow layer's path lengthens
(van Rhijn on half of it: 1.6x the zenith about 10 degrees up, back to the zenith's level at the horizon), and is
dimmed by the clouds' transmittance, so clouds are silhouettes against it. Its colour is the natural sky as photo
mode sums it, pulled toward the rod-vision grey by "Milky Way night vision". The airglow bands are drawn in that
colour too (their brightness pattern is kept), not in green. Eye view only: photo mode, the Low (planetarium) tier,
reflections and probes do not draw it. At a dark site (sky model 21.4 mag/arcsec^2) the sky reads about 21 / 255
overhead and 27 / 255 low at 0 EV; at +2.7 EV about 50 and 71, blue 0.80-0.92 of green. The veil fades in between
Sun -12 and -17 degrees; through civil and nautical twilight the eye's sky is as it was.

## History
2026-12-16 (issue_20261215_203134): before, the eye drew only the airglow's line emission under the tonemap (R : G : B
1.22 : 1 : 0.41 at the reporter's zenith) plus a flat floor on sky and ground alike: the sky was (4,5,7) / 255 at
0 EV, the floor itself, and olive at +2.7 EV ((29,22,10) to (56,47,11), blue 0.27-0.45 of green). Photo mode's frame
of that sky reads (20,17,17) to (36,33,31). Cost: +0.0 to +0.1 ms of the sky pass at 1920x1009 (RTX 3070 Ti).
Measured and not kept: the Milky Way band in its Gaia starlight colour in the eye view (3 levels of blue for
+0.14-0.17 ms). Not done: re-baking the eye's Milky Way luminance from the Gaia star counts.
