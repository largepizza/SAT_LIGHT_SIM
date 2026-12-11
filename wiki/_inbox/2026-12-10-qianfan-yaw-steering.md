---
pages: [simulation/attitude.md, modding/satellite-models.md]
code: [data/satellite_models/qianfan.json, src/simulations/SatModel.cpp, shaders/sat_orbit.comp]
---
## Now
Qianfan's bus is yaw-steered: `"secondary": {"axis": [1, 0, 0], "target": "sun"}` with +Z on nadir puts +X on the
Sun's horizontal direction, so the array's +Y hinge stays perpendicular to the Sun and the one-axis joint brings the
array face-on at any beta angle (Starlink V1.5 and the Starmind models fly the same law). A bus yawed along the
velocity instead (`"target": "velocity"`, still Guowang, OneWeb, Iridium, the stations) limits a cross-track one-axis
array to cos(beta): orbit-average 59-70% of full power in 86-89 deg shells (2-6% in a dawn-dusk plane), 74-82% at
50-55 deg. The yaw-steered law is singular at orbit noon in a beta-near-0 plane: the bus turns 180 deg about nadir at
(orbit rate) / tan(beta) deg/s (0.6 deg/s at beta 5, 6.3 at 0.5, at 1160 km); there is no rate cap.

## History
Until 2026-12-10 Qianfan copied Guowang's velocity-yawed bus; issue_20261210_183750 rode beside a Qianfan in the 89 deg
shell at beta ~64 deg and saw the array 64.5 deg off the Sun (43% power). Ground brightness after the change at
Cerro Pachon (no part occlusion, as the app draws Qianfan): the same satellites' median changes by +0.02..+0.08 mag
(fainter); brighter than mag 6 above 10 deg at Sun -12 roughly doubles (CPU evaluator, Mar 20 / Jun 21 / Dec 21:
15 -> 35, 21 -> 45, 21 -> 34; in the app on Jun 21: 34 -> 55), at Sun -25 slightly fewer (in the app 73 -> 69).
