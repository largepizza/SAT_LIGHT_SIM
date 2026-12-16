---
pages: [simulation/reflectors.md]
code: [src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSim.h, docs/subsystems/orbits.md]
---
## Now
The beam light volume has four boxes, one per reflector site; a site without a box keeps its ground spot and has no
light in the air below 15.5 km. Sites are ranked by sum(E) x near / (1 + (d / 150 km)^2), with E each beam's
irradiance in Suns, d the eye's distance to the site and near = 1000^(1 - smoothstep(50 km, 100 km, d)): the site
the eye is at holds a box while it has one lit beam, and from 100 km on the ranking is by light and distance alone.
A site keeps its box while among the best 8; one of the best 4 without a box claims the weakest holder's outside
them at 1.25x its rank. A box changes hands as a fade: the holder's light falls to zero over 1 s (air, cloud and
ground together, the site's ground spots taking over the ground's share), the box is baked for the new site, whose
light rises over 0.5 s. A jump of the eye (a bookmark, a report's view) is a cut with no fade. No setting.

## History
Until 2026-12-16 the rank had no `near` term and a box changed hands in one frame. At Solar Star (issue_20261207_195556)
the site 2 km from the eye, down to 4-5 low beams (3.9e-5 Suns), lost its box to a site 329 km away with 4-8 high
beams: the played trail's frame mean went 64 -> 37 of 255 in one frame (now never under 59, largest frame step 4.4
against 26.4). issue_20261203_192945's missing shafts at Ivanpah and Springbok were the same ranking. A preference
for a far site the camera looks at was considered and left out (boxes would change hands as the camera turns).
