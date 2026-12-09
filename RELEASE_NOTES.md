# SAT LIGHT SIM v1.2.7

A model rendering release. Satellites, stations, rockets and launch pads are drawn at the window's full resolution
with 4x anti-aliasing at every graphics preset and render scale, take real shadows from the Sun, and sit correctly in
the air and cloud around them.

## Highlights

- **Sharp, steady models at any render scale.** Models no longer pass through the sky's render scale and temporal
  filter, so panels, trusses and thin parts stay crisp and steady while you ride with a satellite or lower the render
  scale, and clouds and plumes no longer leave a low-resolution fringe round a model.
- **Model shadow maps** (Settings > Photometry, on by default). The Sun's shadows on the four largest models in view,
  and on the one you follow or have selected, come from shadow maps: trusses cast shadows, and neighbours shadow each
  other (a rocket and its tower, a docked capsule and the station). Turning it off restores the built-in shadows.
- **Models sit correctly in the air and cloud.** The haze in front of a distant pad or rocket comes from the sky's own
  air volume, and a cloud or plume covers only the part of a model that is behind it.
- **Faster with models in view**: the ISS filling the frame 17.3 → 13.6 ms a frame, a Starship launch 18.6 → 16.7 ms
  (RTX 3070 Ti, 1920×1009). One shared environment probe lights every model in the scene, using less video memory.
- **Three more GPU buckets** in the Performance tab: environment probes, model scene and sharp reflections.

## Fixes

- **Daytime clouds seen from high orbit are white again**, not blue-grey: the far cloud layer is seen through the air
  in front of it, and under a high Sun it is as thick as the clouds themselves. Zooming out over a cloud deck no longer
  turns it bluer and dimmer where the far layer takes over.
- **The Milky Way washes out under lit Reflect beams as the stars do**, instead of showing through a lit beam column.
  Unchanged under a dark sky.
- **No black rectangle in the Sun's glare behind a model.** The Sun's glare and lens flare fade with the share of its
  disc a model covers, so a Sun passing a panel's edge no longer blinks.
- **A nearby model no longer vanishes for single frames when its dark side faces you** (a backlit Starmind cluster
  neighbour in front of the Sun, riding towards sunset).
- Aliasing and shimmer on models below 100% render scale or while riding with a satellite.
- A model hidden behind a cloud or a ridge no longer blooms or glints through it.

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `SAT_LIGHT_SIM_v1.2.7_Windows.zip` |
| Linux (x64) | `SAT_LIGHT_SIM_v1.2.7_Linux.tar.gz` |
| macOS 11+ (universal: Apple Silicon and Intel) | `SAT_LIGHT_SIM_v1.2.7_macOS_universal.tar.gz` |

Unpack and run the executable inside (on macOS, the `.command` launcher). Requires a Vulkan 1.2 GPU (macOS through
MoltenVK) with 2 GB of video memory or more; the graphics presets in Settings > Display (Potato, Planetarium,
Low ... Ultra) cover older hardware. Your settings from v1.2.0 to v1.2.6 carry over.

On older Macs the first launch after installing can sit on the clouds loading step for a minute or two while macOS
compiles the shaders for your GPU. Later launches load in seconds.

## Everything else

Everything new in v1.2 is in the
[v1.2.0 release](https://github.com/largepizza/SAT_LIGHT_SIM/releases/tag/v1.2.0). The full list of changes is in
[CHANGELOG.md](https://github.com/largepizza/SAT_LIGHT_SIM/blob/v1.2.7/CHANGELOG.md).
