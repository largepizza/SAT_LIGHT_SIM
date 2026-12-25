---
pages: [using/controls.md, using/getting-started.md]
code: [src/simulations/SatelliteSimPhoneUI.cpp, src/UIRenderer.cpp, web/MOBILE.md]
---
## Now
On a phone the browser build has its own interface. At rest: a slim bar (date and time, play / pause, speed), a fly button and a menu button,
which fade 5 s after the last touch; a tap on empty sky hides or brings back everything. The menu is a sheet (at the right in
landscape) with three heights: drag its top edge, flick down to close. Its pages: go to a place, date and speed, exposure
and field of view and reference frame, constellations; sky events, missions, bookmarks and settings open full screen with a back button.
A selected satellite opens the sheet low with Follow, Go to, Info and Trace; pull it up for the rest. The fly button shows
a stick (lower left), climb up / down, boost and the gyroscope button (lower right); while they are up, a tapped satellite shows only as
its name at the top, and a tap on the name opens its page. If the graphics device is lost the page offers "Start again". Key bindings and video export are left out.
