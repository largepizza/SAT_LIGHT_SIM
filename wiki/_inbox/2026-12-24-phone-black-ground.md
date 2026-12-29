---
pages: ["new: development/web.md", rendering/atmosphere-and-sky.md]
code: [shaders/sat_sky.frag, src/simulations/SatelliteSimPhonePicture.cpp, src/simulations/SatelliteSim.cpp, web/page/earthtest.js, web/tools/earthtest.py]
---
## Now
On a phone the sky shader checks its own light: after each part (air, city glow, ground, composite, exposure, night sky, Sun and
lens) a colour that is no number falls back to the light before it, and the pixel's alpha records the part. Ground without a usable
colour is drawn from the plain day and night maps on a smooth Earth. The program also reads the exposure meter: where nine tenths of a
lit sky or of sunlit ground are black for 12 readings, the relief is left out, then Potato's sky is used, and a notice says so.

`?earthtest=1` in the page's address walks through seven views and logs, link by link, the textures between the elevation maps and the
finished picture against numbers from a PC; `python web/tools/earthtest.py <log>` prints them with small pictures (web/MOBILE.md, "The
ground").

Stars and satellites behind the ground are hidden on the whole screen where the sky is resolved below the screen's size (a phone).

The height of the ground under the eye, which the sky, the relief and the lamps read from the graphics card, is checked where it is
written (over 9,500 m or no number: sea level) and again in a phone's sky (further than 9.5 km from the program's own height: that
one). Potato on a phone uses no haze volume of the mode before it.
