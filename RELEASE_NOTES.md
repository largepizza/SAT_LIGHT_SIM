# SAT LIGHT SIM v1.2.4

A patch release focused on Reflect Orbital accuracy and lighting, night & dark-adaptation auto-exposure (with quick
controls in the View popup), and fixes for sudden bright cloud flashes, hillside city-light streaks, adjacent reflector
sites, and video freeze sync.

## Highlights

- **Reflect Orbital refined against published specs.** Shells fly at 600–625 km dawn–dusk sun-synchronous orbits
  (`±18°` RAAN spread, ~2 h past sunset and before sunrise) with 90% mirror reflectivity (~5.6–5.9 km nadir spot),
  clear-air extinction, warm Rayleigh reddening at low elevations, upper-air cone narrowing, and realistic dusk/dawn
  utility solar-park targeting (idle mirrors now park edge-on to the Sun).
- **Accurate Reflect cloud, terrain, ocean, and air-column lighting.** Clouds under reflector beams now show bright
  lit tops and dark shadowed undersides instead of splotchy undersides or pure-white clipped blobs. Beam columns in the
  air run at 2x finer resolution with smooth 3D reprojection so distant columns glide cleanly as you move, ocean water
  under beams catches wave glitter, and uncovered ground spots shade terrain albedo and slope normals.
- **Night beam stop-down & gentle dark-adaptation auto-exposure.** Auto exposure now steps down at night near bright
  reflector sites so cloud structure stays crisp while stars dim naturally inside blue beam corridors, and gently lifts
  very dark twilight/night skies (up to `+1.5 EV`) so twilight clouds, airglow, skyglow, and the Milky Way stay
  readable.
- **Quick auto-exposure controls in the View popup.** Open **View** on the bottom-right toolbar to toggle **Auto
  exposure** (with live metered EV shown in parentheses) and adjust **Auto target** directly without opening Settings.

## Fixes

- **No more sudden white/golden cloud flashes at night or twilight.** Fixed an empty-slot bug in the beam light volume
  that could flash clouds across the sky (or freeze `7×7` dark blocks while still) whenever a reflector site slot
  vacated during time-warp or normal flight.
- **No jumping vertical void through constellations above reflector sites.** Moving around a reflector site at high
  altitude (`43–59 km`) no longer carves a jumping `22.5°` empty band through overhead constellations like Starmind,
  while ground-level blue beam corridors still dim stars naturally.
- **Hillside city-light streaks and ridge-silhouette strobing.** Mountain ridges at night on Low/Medium terrain no
  longer stretch hillside glitter into vertical "icicles" or strobe city lights behind ridges.
- **Adjacent reflector sites all light the ground.** Nearby solar parks (such as the Mojave cluster) now sum their beam
  light on terrain, sea, and clouds instead of only lighting whichever site claimed the slot first.
- **Video recordings finish cleanly after a freeze.** The video encoder stays locked to the audio clock across momentary
  stalls instead of hanging at the end of a recording.

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `SAT_LIGHT_SIM_v1.2.4_Windows.zip` |
| Linux (x64) | `SAT_LIGHT_SIM_v1.2.4_Linux.tar.gz` |
| macOS 11+ (universal: Apple Silicon and Intel) | `SAT_LIGHT_SIM_v1.2.4_macOS_universal.tar.gz` |

Unpack and run the executable inside (on macOS, the `.command` launcher). Requires a Vulkan 1.2 GPU (macOS through
MoltenVK) with 2 GB of video memory or more; the graphics presets in Settings > Display (Potato, Planetarium,
Low ... Ultra) cover older hardware. Your settings from v1.2.0 to v1.2.3 carry over.

On older Macs the first launch after installing can sit on the clouds loading step for a minute or two while macOS
compiles the shaders for your GPU. Later launches load in seconds.

## Everything else

Everything new in v1.2 is in the
[v1.2.0 release](https://github.com/largepizza/SAT_LIGHT_SIM/releases/tag/v1.2.0). The full list of changes is in
[CHANGELOG.md](https://github.com/largepizza/SAT_LIGHT_SIM/blob/v1.2.4/CHANGELOG.md).
