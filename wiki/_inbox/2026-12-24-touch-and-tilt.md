---
pages: [using/controls.md, using/browser.md]
code: [src/simulations/SatelliteSimTouch.cpp, src/Phone.cpp, web/vkwgpu/touch.cpp, web/MOBILE.md]
---
## Now
On a phone: one finger looks (the point under it stays there; a flick coasts a little), a pinch zooms about its middle, two fingers
side by side fly, turned fingers roll the picture above the auto-level height or with auto-level off. A tap selects the brightest object
within a fingertip, another tap on the spot the next one; two quick taps bring back the usual zoom; holding opens a satellite's
details, or names the nearest place on the ground. Beside an object (Go to) a drag goes round it, a pinch changes the distance.
The gyroscope button makes the view follow the phone: near the ground with the compass's north, higher up from the heading the view
had; a drag corrects the heading, two quick taps undo that. Back closes what is open, then leaves the object, then asks once more
before leaving. If the phone sends no attitude for 3 s, the gyroscope button turns itself off and says so. The compass's north is magnetic; the difference to true north is not corrected.
