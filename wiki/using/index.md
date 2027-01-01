# Using SAT LIGHT SIM

SAT LIGHT SIM is a real-time view of the night (and day) sky as it would look with the satellite
megaconstellations that are planned or already flying: Starlink, OneWeb, Amazon LEO, Guowang, orbital mirrors
such as Reflect Orbital, a million-satellite orbital data-centre constellation, space stations, the geostationary
belt and debris, kept flying by launches you can watch. You can stand
anywhere on Earth or fly anywhere up to about 100 000 km, at any speed of time, and see every satellite as it
would appear: its real brightness from its shape and attitude, its glint, its flare, its beam on the ground,
through a physically based atmosphere with clouds, terrain, sea, city lights, aurora and the Moon. Rockets lift off
from their pads on a schedule, and in May 2041 a great comet passes the Earth as a solar storm sets off a Kessler
cascade of debris. A photo mode puts a simulated camera or telescope on that sky. <!-- history-ok -->

This section is for players. It explains how to install the program, move around, find things and get good
pictures out of it. It does not explain how anything is computed: the [Simulation](../simulation/index.md) and
[Rendering](../rendering/index.md) sections do that, and [Modding](../modding/index.md) explains how to change
the satellites themselves.

## Who it is for

- **Anyone curious** about what the sky will look like with hundreds of thousands to millions of satellites in it.
- **Astronomers and dark-sky advocates** who want a realistic, magnitude-calibrated sense of how bright a
  constellation is from a given place and time. The brightness model is checked against published observation
  campaigns; see [Accuracy](../accuracy/index.md). [Photo mode](photo-mode.md) exposes a frame as a real
  instrument's sensor records it, from a 14 mm landscape camera to the Rubin Observatory's, with satellite streaks,
  sensor noise and FITS export.
- **Photographers and film makers**: photo mode's cameras with shutter, stop and ISO, an HQ photo of the eye view,
  video recording, and a cinematics editor with keyframes, follow shots and frame export.
- **Modders** who want to add their own constellations or satellite shapes.

## Map of this section

| Page | What it covers |
|---|---|
| [Getting started](getting-started.md) | Download, install, build from source, the first launch, where files are kept |
| [In a browser and on a phone](browser.md) | The version that needs no installation: what it needs and what differs, the phone's modes, screen, touch and gyroscope |
| [Controls](controls.md) | Keyboard, mouse and gamepad, rebinding, movement speed, follow mode, typing values |
| [Features tour](features.md) | Selecting satellites, rockets, stars, planets and the Moon, the satellite window, magnitude traces, time, launches, the Sun's Fury, satellite light statistics, bookmarks, pictures, videos, cinematics, issue reports, the settings tabs |
| [Photo mode](photo-mode.md) | The camera and telescope simulator: instruments, the camera bar (shutter, stop, ISO, light meter), Live View, exposures and stacking, tracking, pointing and the Target lookup, video export, saving PNG, JPG and FITS |
| [Missions](missions.md) | The Missions window: upcoming launches, what is flying, the Kessler tracker, lit reflector sites and the Mitigation Lab, each flight and site with one Watch button |
| [Sky events](sky-events.md) | The Sky events window: eclipses, conjunctions, occultations, the Great Comet, the Sun's Fury, Betelgeuse, meteor showers and space weather |
| [Weather](weather.md) | The Weather window: radar, storm events (tornadoes, hurricanes, wildfires), tropical cyclones, one Watch per event |
| [Graphics settings](graphics-settings.md) | Presets, render scale, temporal anti-aliasing, frame limiter, UI themes, the sliders that cost the most |

## The screen at a glance

```
+--------------------------------------------------------------------+
|                       [follow chip, when following]                |
|                                                                    |
|                    sky, satellites, Earth                          |
|                                                                    |
|            [selection panel next to the selected object]           |
|                                                                    |
| [time bar: UTC time, speed,     ]  [place | search | lat lon alt] |
| [ < || > R  shot HQ photo video ]  [move view | menu buttons     ] |
+--------------------------------------------------------------------+
```

- The **time bar** (bottom left) shows the simulated UTC time and the time speed, with buttons for slower,
  pause, faster, reverse, and the picture buttons: screenshot, HQ photo, [photo mode](photo-mode.md) (a telescope)
  and record video. Click the clock to type a time.
- The **position and menu bar** (bottom right) shows the nearest city or site (when below 100 km MSL and within
  500 km), a **Look up** magnifier button for jumping to a place by name, and the observer's latitude, longitude and
  altitude. Hover any coordinate and scroll to change it, or click to type a value. Beside the altitude sit the
  **Movement** and **View** popup buttons (for reference frame, cinematic mode, MSL / AGL altitude gauge, exposure
  offset, coronagraph and precipitation), followed by the frame rate, version and menu buttons: **Missions** (a
  rocket), **Weather** (a cloud), **Sky events** (a crescent moon), **Satellite light statistics** (a satellite),
  **Bookmarks**, **Cinematics**, **Issue reports** (a flag) and **Settings** (the gear).
- **Tab** switches between FPS look mode (cursor hidden) and menu cursor mode; **U** hides and shows the whole
  interface.
- Every action uses one consistent name across the interface: **Go to** flies out and rides along (where **Track**
  switches what the camera is aimed at), **Track** keeps the camera aimed from where you stand, and **Watch** jumps to an
  event. Loading a recorded view (a bookmark's **Go** or an issue shot's **Go**) ends the star reference-frame
  lock.

!!! tip
    The program starts at a fixed moment in late 2040 and runs on real UTC: the Sun, Moon, planets and eclipses
    are where they really will be at that time. Time speed goes from real time up to one year per second.
