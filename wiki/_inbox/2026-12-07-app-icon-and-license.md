---
pages: [index.md]
code: [assets/icon.png, resources/windows/app.ico, tools/make_app_ico.py, LICENSE.md, README.md]
---
## Now
The app icon is `assets/icon.png` (256 px, a black disc with a satellite glint and "SAT LIGHT"). Windows embeds
`resources/windows/app.ico` (16, 24, 32, 48, 64, 128, 256 px) as the exe's GLFW_ICON resource; regenerate it with
`python tools/make_app_ico.py` after changing the PNG, then rebuild. Linux reads `assets/icon.png` at runtime.

The project's own code is MIT (`LICENSE.md`). Bundled third-party content keeps its own terms
(`THIRD_PARTY_NOTICES.txt`), including CC BY-NC-SA for the Seascape-derived ocean functions in `sat_sky.frag` and
the RSSVE city-light textures, so a distributed build stays NonCommercial.

## History
Until 2026-12-07 the public repository had no license file (all rights reserved by default), and `app.ico` was
converted by hand from the earlier icon.
