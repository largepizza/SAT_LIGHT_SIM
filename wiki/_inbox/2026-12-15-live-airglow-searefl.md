---
pages: ["new: simulation/photo-mode.md", "rendering/aurora-airglow.md"]
code: [shaders/cloud_march.comp, shaders/sat_sky.frag]
---
## Now
The red (630 nm) airglow band is marched in up to two pieces through its shell (100-500 km): the near piece in front of
everything, and for a ray that crosses the air without meeting the ground the far piece behind the air, which the
composite puts behind that air's clouds. Seen from above 100 km the band continues down to the Earth's limb.

Photo mode's Live View converts the eye's cloud composite into physical units at a point on the ray: the far cloud
layer, the 6-km shell's entry, its exit or the ground (whichever is nearer), or for a ray from above that misses the
shell its lowest point. A ray that stays above 20 km meets no cloud; what it carries (the red airglow band, the aurora)
glows only in night air and takes the night conversion, so the preview's sky above the limb from orbit is dark, as the
exposure is. The sea's reflection in Live View reads the eye's reflection pass through the eye's camera and converts it
like the clouds; its clear reflected sky is in the sensor's units (x G / 4, as the sky).

Open: low clouds in twilight are darker in Live View than in the eye view (the day/night ramp of the cloud conversion).

## History
2026-12-15 (issue_20261215_203855 shots 2-4): from 91-105 km Live View's sky was a red wall (R 120-138/255) ending in
half-res steps on the limb (the sunlit eye's day conversion applied to the eye-gain airglow); now 0.6/255. In the eye view
from 105 km the band had a black gap between the Earth's limb and the air's (the march stopped at the air); now the band
runs on at 2.5-4.8 display levels down to the limb.
