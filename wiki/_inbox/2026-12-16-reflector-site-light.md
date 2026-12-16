---
pages: [simulation/reflectors.md, using/features.md]
code: [shaders/include/beam_vol_warp.glsl, shaders/cloud_v2_beamvol.comp, shaders/sat_sky.frag, src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSim.h]
---
## Now
A reflector site's light exists in two scales. Physical: Suns (one 55 m mirror overhead ~5.7e-5, about 23 full Moons).
Display, the eye view only: `bvDisplayE(E, gain) = (gain / 280) (E + 0.3269 E^0.25)`, a power law through the eye's
own Moon (a beam of the full Moon's 2.5e-6 Suns is drawn at the "Moonlight" gain 0.013; 10x the light is 1.78x on
screen), applied once per site to its summed unshadowed irradiance (`bvSiteScale`), so cloud shadows and spot edges
stay linear. One mirror is drawn at 0.028 display Suns (2.2x moonlight), 5 mirrors 0.042, 16 mirrors 0.055, 84 mirrors
(1.7e-3 Suns, ~200 lux) 0.068, which after the night exposure is 0.76x noon. Photo mode never sees the display scale:
an exposure bakes the light volume without it, and Live View (which draws inside the eye's frame) divides it out
again: the ground through the scale stored in the volume's ground header, the clouds and shafts through a per-ray
estimate of the beam light's share from the beam list. Live View's meter agrees with the exposure's own to 0.1 EV on
the ground, the shafts and the reporter's framing. Sites beyond the 4 light-volume boxes draw their ground spots from
the beam list at the physical irradiance (A F cos(i) / (pi R^2) x the air x sin(elevation)), x the site's display
scale in the eye view, and appear in exposures.

## History
2026-12-16 (issue_20261215_194909, issue_20261207_195556): the 2026-12-06 curve E + 0.65 E / (E + 0.0010) drew 5
mirrors at 0.137 display Suns (x 20 night exposure = above noon) and went flat past ~17 mirrors. Live View took the
display light as physical: the ground under 2 mirrors read 594x (+9.2 EV) too bright and the shafts 16-40x too dark;
its meter read +0.45 EV where the exposure's read -8.19 EV at 1/30 s f/2.5 ISO 100 (now -8.25). Eye view, ground under
the observer at Kamuthi with 2 / 16 / 84 beams on the site: 2.04e-2 / 8.82e-2 / 1.16e-1 u before, 1.16e-2 / 1.79e-2 /
1.98e-2 u now. The physical render was already right: summed over the spot, the ground's light is within 3 % of the
beams' power (2 and 16 beams). Far sites' ground spots used an old scale with no 1 / (pi R^2) and no sensor gain:
absent from exposures, ~280x dimmer in the eye view than the same site with a box (Copper Mountain). The auto exposure's range was left alone (it
never went under -0.5 EV in these scenes). Noted and not changed: the exposure meter's scene render leaves satellites
out, so with 84 mirrors in the frame Live View reads 3.3 EV above it.
