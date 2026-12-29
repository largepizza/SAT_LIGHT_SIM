---
pages: [using/browser.md]
code: [web/page/files.js, web/page/boot.js, web/page/again.html, src/simulations/SatelliteSimBookmarks.cpp, web/MOBILE.md]
---
## Now
In the browser:
- **A connection that breaks while the app loads** is waited for: the loading screen says "No connection to the server" and loading goes on when it is
  back. The app never starts without a map it needs.
- **When the browser takes the graphics away** from a page in the background, the page starts again by itself as soon as it is looked at, at the same place,
  time, speed and graphics mode. When a phone's graphics stop while it is in use it does the same and says so. A selection or a flight beside a satellite is not kept. It does this once, and again only after a minute of
  running; otherwise there is the **Start again** button.

## History
2026-12-25: after a start on a Galaxy S22 that lost its connection, went on without the Earth's map and then lost the graphics.
