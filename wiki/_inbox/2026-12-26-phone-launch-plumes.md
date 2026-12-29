---
pages: [using/browser.md, rendering/launches.md]
code: [src/simulations/SatelliteSimPhonePlumes.cpp, shaders/phone_plume.frag, shaders/phone_plume_lay.frag, web/MOBILE.md]
---
## Now
On a phone, View > Prototypes > Launch plumes draws rockets' exhaust in Planetarium: the pad's cloud and the dense trail, the widening plume higher up, and the sunlit bell of a twilight launch.
It is the same exhaust as on a PC (same parcels, winds and light), drawn as at most 384 round pieces with a closed form for their thickness instead of a march through Gaussians.
Off by default; off, it costs nothing. A PC is unchanged.

## History
2026-12-26: a prototype asked for by the owner.
