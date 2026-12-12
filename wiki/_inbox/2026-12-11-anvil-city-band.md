---
pages: [rendering/clouds/storms.md, rendering/clouds/march.md]
code: [shaders/include/clouds_v2_layers.glsl, shaders/cloud_v2_march.comp]
---
## Now
An anvil-reaching tower's height fraction (the `hf` the cloud lighting reads: city light from below, ground bounce,
ambient from below) restarts in the tower's head, so the head's underside is lit as a cloud base is. In the storm
geometry used by default (`cv2StormGeom`, storms through the cumulus field) the restart applies only where the head has
flared out past its trunk at that height (weight `smoothstep(0.02 Rc, 0.1 Rc, dF)`, dF the trumpet's added radius,
~0.4-2 km at the default 20 km tower radius). The trunk below the flare keeps the tower's own height fraction, so its
depth to the cloud base is the whole tower and a city does not light it.

## History
2026-12-11, issue_20261211_174239 "Odd nightlight bands across anvil clouds": the restart started at zeta 0.7, under
the flare (which starts at zeta ~0.73-0.77 for a 12-14 km tower at the default anvil hang), so hf was 0 on the trunk
at zeta ~0.63-0.72 and the city light took it as a cloud base: a flat sodium-yellow band right round each tower at
night (reporter's frame: band 72 against 5 below it, 8-bit). Fixed by weighting the restart by the flare.
