# SAT LIGHT SIM v1.2.2

A patch release. The renderer is faster on every preset and needs about half the video memory, mirrors reflect
the real sky, and a new roster set flies demonstrator satellites that each show one part of the lighting model.
It also includes the macOS fix and faster Planetarium from v1.2.1.

## Highlights

- **Faster on every preset.** Much of the rendering backend was rebuilt, and the image is the same or nearly so.
  On an RTX 3070 Ti at 1600x900, Low over the Alps by day went from 13.5 to 5.1 ms a frame, Medium from 12.3 to
  7.5 ms and High from 18.1 to 11.1 ms. Cities at night, storms over the sea and views from orbit are all faster.
- **About half the video memory, faster loading.** Compressed textures and smarter allocation bring start-up video
  memory from about 2.3-2.9 GB down to about 1.3-1.4 GB, and textures load in about half the time.
- **Mirrors reflect the real sky.** Reflect Orbital's mirrors show the same atmosphere, clouds, beams, rocket plumes,
  stars, Milky Way and street-level city lights as the view itself. 3D models get cleaner glare, and from low orbit
  the clouds in the view now match the ones in a mirror.
- **Roster sets.** Settings > Constellations > Roster swaps the whole sky without a restart: Real sky,
  Demonstrators, Mirror disk 2M and Benchmark 10M.
- **Demonstrator satellites.** A flat mirror, a 45-degree mirror, an edge-on plate lit only by the Earth, a
  two-mirror satellite, a matte sphere and a polished sphere, plus dawn and dusk sun-synchronous bands.
- **Orbit lines.** Draw every orbital plane of a constellation, the terminator and the equator; sun-synchronous
  entries show how far their plane is off the terminator.
- **Starmind brightness mitigation (speculative).** An optional switch that applies Starlink's published measures to
  Starmind: predicted median magnitude 8.0 instead of 3.3.

## Fixes

- Satellites in twilight now fade against the sky exactly as stars of the same brightness do.
- Starmind clusters stay evenly spaced at every date, and Starmind AI1 uses SpaceX's revised figures (75 m wingspan,
  3 t).
- Sun-synchronous orbits keep a fixed mean local time instead of drifting up to 16 minutes with the start date.
- Reflect beams' light shafts no longer show bands that slide along as you move.
- From v1.2.1: macOS no longer stops at the loading screen on some Macs, and Planetarium is up to ~17% faster on
  weak GPUs.

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `SAT_LIGHT_SIM_v1.2.2_Windows.zip` |
| Linux (x64) | `SAT_LIGHT_SIM_v1.2.2_Linux.tar.gz` |
| macOS 11+ (universal: Apple Silicon and Intel) | `SAT_LIGHT_SIM_v1.2.2_macOS_universal.tar.gz` |

Unpack and run the executable inside (on macOS, the `.command` launcher). Requires a Vulkan 1.2 GPU (macOS through
MoltenVK) with 2 GB of video memory or more; the graphics presets in Settings > Display (Potato, Planetarium,
Low ... Ultra) cover older hardware. Your settings from v1.2.0 and v1.2.1 carry over.

On older Macs the first launch after installing can sit on the clouds loading step for a minute or two while macOS
compiles the shaders for your GPU. Later launches load in seconds.

## Everything else

Everything new in v1.2 is in the
[v1.2.0 release](https://github.com/largepizza/SAT_LIGHT_SIM/releases/tag/v1.2.0). The full list of changes is in
[CHANGELOG.md](https://github.com/largepizza/SAT_LIGHT_SIM/blob/v1.2.2/CHANGELOG.md).
