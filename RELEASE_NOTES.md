# SAT LIGHT SIM v1.2.3

A patch release. You can look up any city or site from the bottom bar, a new lobe explorer shows how bright a
satellite looks from every direction, and part occlusion now runs in real time, so Starmind's mitigation panels
shade its own flares by default.

## Highlights

- **Look up a place.** The magnifier on the bottom bar takes a city, a reflector site or a launch site and flies you
  there ("sao paulo", "Paris, Texas", "Portland, OR"). Below 100 km the bar names the nearest place and how far it
  is ("Lille 3 km"). City names from GeoNames (CC BY 4.0), about 25,700 places of 20,000 people or more.
- **Lobe explorer.** The Info window's "Lobes" button maps how bright the selected satellite looks from every
  direction, for its Sun, earthshine and pose right now, coloured by lobe or by magnitude, with a 3D view, the night
  side of the Earth and your path over the pass. A new demonstrator, "Demo: boxes with wings", is there to learn it on.
- **Part occlusion in real time, on for Starmind.** Parts of a modelled satellite shadow each other, so Starmind's
  mitigation panels now shade its flares. Settings > Photometry > Part occlusion is Off, Starmind (the default) or
  All. On an RTX 3070 Ti it used to cost about 60 ms a frame with stations in view; it now costs under 1 ms.
- **Starmind in clusters of 10.** Each formation ring holds 10 satellites, as SpaceX describes ("10-ish"), and each
  Starship launches one full ring: 996,780 satellites in 99,678 clusters.
- **Reflect Orbital in two sun-synchronous bands.** Its 5,000 mirrors fly 2,500 in the dusk band and 2,500 in the
  dawn band, like Starmind's sun-synchronous satellites.
- **Old launch trails turn to wispy high cloud.** Exhaust a few minutes old high up spreads into a thin, wind-sheared
  sheet of ice cloud instead of a few huge ovals, and it is up to ~5 ms cheaper on busy views.
- **Sharp, right-sized UI on 4K screens.** The interface follows Windows' display scaling for the monitor the window
  is on, so at 150% it is half as big again and keeps its size when you move the window to another monitor. Text
  scale now goes up to 4x. If you had raised Text scale to make up for a high-DPI screen, you may want to lower it.
- **A volume for the beam sound.** Settings > Sound > Ambience mix (advanced) has a "Reflect beams" slider.

## Changed defaults

- **Wildfires are off by default.** Their smoke cost up to a third of the cloud march where a fire burned and cut
  dark holes in the clouds. Weather > Controls > Wildfires turns them back on.
- **The opening starts 350 m up**, above the forest birds that drowned out the music.

## Fixes

- City lights seen at a low angle, especially through a zoomed lens, no longer flicker, and distant lights along the
  horizon no longer blink on Low and Medium with time paused.
- From orbit, the clouds near the horizon are no longer banded or blocky and the Earth's edge is smooth at every
  zoom; views from orbit are 15-21% faster on the GPU.
- Satellite glares no longer jump to a corner of the screen, and flares in dense clusters no longer drop out.
- Launch pads no longer draw bands in the rain and blotches on low cloud at night.
- Typing a longitude far from the current one no longer tilts the view.

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `SAT_LIGHT_SIM_v1.2.3_Windows.zip` |
| Linux (x64) | `SAT_LIGHT_SIM_v1.2.3_Linux.tar.gz` |
| macOS 11+ (universal: Apple Silicon and Intel) | `SAT_LIGHT_SIM_v1.2.3_macOS_universal.tar.gz` |

Unpack and run the executable inside (on macOS, the `.command` launcher). Requires a Vulkan 1.2 GPU (macOS through
MoltenVK) with 2 GB of video memory or more; the graphics presets in Settings > Display (Potato, Planetarium,
Low ... Ultra) cover older hardware. Your settings from v1.2.0 to v1.2.2 carry over; a saved "wildfires on" reads as
off once.

On older Macs the first launch after installing can sit on the clouds loading step for a minute or two while macOS
compiles the shaders for your GPU. Later launches load in seconds.

## Everything else

Everything new in v1.2 is in the
[v1.2.0 release](https://github.com/largepizza/SAT_LIGHT_SIM/releases/tag/v1.2.0). The full list of changes is in
[CHANGELOG.md](https://github.com/largepizza/SAT_LIGHT_SIM/blob/v1.2.3/CHANGELOG.md).
