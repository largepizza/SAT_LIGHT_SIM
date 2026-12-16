---
pages: ["new: simulation/photo-mode.md"]
code: [shaders/sat_sky.frag, docs/subsystems/photo-mode.md]
---
## Now
Live View draws inside the eye's frame and reads the eye's cloud images, which hold one colour per pixel in the eye's
gains: daylight (4 x physical), moonlight (~5000 x) and the night sky's light (~3e5 x) summed. It converts that sum to
physical light by the shares of the three at the cloud, computed in closed form from the same numbers the cloud march
lights by (`liveCloudShares` in `sat_sky.frag`): the sky's light on the cloud from the sky table at the cloud's height
and Sun elevation, the Moon's from its brightness and height, the night sky's from "Night sky light". Light that glows
behind a cloud (the red airglow band, the aurora) keeps the night conversion. There is no setting. Across twilight
(Sun -2 to -12 deg) the viewfinder's clouds are within 0.4 EV of the finished exposure's relative to the ground or sea
in the same frame, moonless, under a bright Moon and from 100 km up; their colour is the eye view's, a little less red
than the exposure's in deep twilight.

## History
2026-12-16 (issue_20261215_203855 shot 4): the conversion was a fixed ramp in the Sun's elevation (day factor from
1.1 deg above the cloud's horizon down to none 4.6 deg under it). With the Sun 3.4 deg down over the Amazon the low
clouds got 0.1 of the day factor although all of their light was still the sky's: Live View drew them 2.6 EV under
the exposure, darker than the water (cloud / water in display levels 0.95; the eye view 2.26, the exposure 1.91; now
1.92). The ramp's error peaked at 3.2 EV at Sun -6 deg. A first version using the day share alone turned the red
airglow band behind thin cloud into a pink veil in 30-s twilight exposures (+8.7 of 255 in red at Sun -12 deg), hence
the split between the cloud's own light and what is behind it. Noted and not changed: Live View as a whole reads
about 0.5 EV under the finished exposure's as-shot display, on every surface.
