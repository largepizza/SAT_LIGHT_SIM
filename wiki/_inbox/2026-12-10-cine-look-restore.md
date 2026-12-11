---
pages: [using/features.md, development/controls-and-settings.md]
code: [src/simulations/SatelliteSimCinematic.cpp, src/simulations/SatelliteSimUI.cpp]
---
## Now
A cinematic's stored look (the settings "Store look" keeps with a shot: clouds, clouds_v2, photometry, constellations,
orbit lines, planets, render scale / sky TAA / graphics preset) applies only while the cinematic plays or exports.
At its start the player's own look (the same key set) and the cloud map's drift are kept; every way out (Finished,
Stop, Esc, starting another cinematic, loading another file, an export done or cancelled) puts them back, and a
settings save while one runs (the app closing mid-play) writes the player's look, not the shot's. A look changed
during playback is dropped at the stop; scrubbing a shot while nothing plays still applies its look (authoring).

## History
Until 2026-12-10 a stop restored only the paused clock and the HQ export's fields, so playing and stopping the
release tour left its shot's look in place and saved (issue_20261210_185039, "The clouds have disappeared": cloud
coverage 0 and 153 other keys in settings.json). Measured: 154 look keys differed after a stop before the fix, 0
after, for every exit.
