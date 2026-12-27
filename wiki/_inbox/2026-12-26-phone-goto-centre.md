---
pages: [using/browser.md]
code: [src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSimTouch.cpp, web/MOBILE.md]
---
## Now
On a phone the object of Go to stays in the middle while the view is turned: a drag, or turning the phone with the gyroscope on, goes round it. "Aim" off looks about from where the eye stands. The flight there ends with the object in the middle, also when it was below the horizon or on the way from one satellite to the next.

## History
2026-12-26: before, the view was eased back onto the object 0.1 s late during a drag, and with the gyroscope on the object left the middle; the last frame of a flight could turn the view by up to 165 degrees.
