---
pages: [using/browser.md, rendering/launches.md]
code: [src/simulations/SatelliteSimPhoneFx.cpp, shaders/orbital_fx.frag, shaders/phone_over.frag, shaders/phone_flames_over.frag, web/MOBILE.md]
---
## Now
On a phone the engines' flames and the launches' trails are drawn into small pictures and laid over the screen. A flame that fills the screen, beside a burning ship, costs no more than one of about 270 x 270 pixels:
its picture gets coarser instead. A flame smaller than that looks as before. A PC is unchanged.

## History
2026-12-27: beside a burning ship an S22 took 301 ms a frame; the flame's 32 steps a pixel over the whole screen were the reason.
