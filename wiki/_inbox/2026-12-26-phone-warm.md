---
pages: [using/browser.md]
code: [src/simulations/SatelliteSimPhonePicture.cpp, src/simulations/SatelliteSimPhoneAurora.cpp, shaders/aurora_fill.comp, web/MOBILE.md]
---
## Now
A phone that has become warm lowers its clocks. The app sees that frames stay long and then works out the aurora and the satellites' places every
second frame where that does not show. It returns to normal after a minute of short frames. Nothing changes in size, colour or number.
`SATLIGHTSIM_PHONE_COOL=0` in the page's address turns this off.

## History
2026-12-26: before, everything ran at full rate in a warm phone too.
