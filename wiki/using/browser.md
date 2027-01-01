# In a browser and on a phone

SAT LIGHT SIM also runs in a web browser, with nothing to install. It is the same program as the download: the same
satellites, physics, graphics modes and settings. This page covers what a browser needs, what differs from the
installed program, and how the phone version is laid out and controlled. How it is built is on
[The browser build](../development/web.md).

There is **one page for computers and phones**. It looks at the device when it opens: where a finger is the main way
in, it starts the phone version, with its own interface, touch controls and graphics modes; anywhere else it starts
the computer version. You don't have to choose.

## What you need

- A browser with **WebGPU**, WebAssembly threads and WebAssembly promise integration. Current **Chrome and Edge** have
  all three. A browser that lacks one of them shows a message that names it.
- On a phone, a recent and fairly strong one. The phone version is developed and tested on Chrome for Android.
- A good connection for the first visit: the page fetches about 200 MB in Planetarium, and more when you go to new
  places or pick a heavier mode. The browser keeps the files for the next visit.

## On a computer

Everything on the other pages of this section applies, except for the following.

| Topic | In the browser |
|---|---|
| Loading | One wait at the start: the loading bar covers every shader the chosen mode can need. It takes from about 20 seconds to most of a minute, depending on the mode, the computer and whether the graphics driver has seen the shaders before. It already runs while the start menu is open |
| Picking a heavier mode later | The mode you were in stays on screen, with a countdown, until the new one is ready. The same holds for a [storm type](../rendering/clouds/storms.md) other than the default one |
| Mouse look | A browser hands over the mouse only after a click. When the page says **Click to look around**, click once. **Esc** gives the mouse back and never ends the program |
| Screenshots, photos, tables | Arrive as downloads; a folder (a FITS export) as one `.zip` |
| Videos | Recorded with the browser's own encoder, as `.mp4` (H.264) |
| Photo mode | A frame's longest side is at most 3200 pixels (4096 in the installed program) |
| The Sun's Fury | The debris cascade is computed for 60 days after the solar storm. Later the debris that exists keeps its orbits and nothing new breaks up: a page may use 4 GB of memory at most |
| Recorded storms | Have softer outlines close up: the browser version leaves out their finest level |
| Settings and bookmarks | Kept by the browser for this site, and saved every few seconds. Clearing the site's data clears them |
| Sound | Starts with the first click or touch, and pauses while the tab is hidden |

Close other heavy tabs if the page runs out of memory.

## On a phone

### Graphics modes

The start screen, and Settings → **Display** → *Preset*, offer three modes:

| Mode | What it draws |
|---|---|
| **Potato** | The lightest: a smooth Earth in the colours of the full sky, one flat cloud deck, satellites and stars. It does not load the detailed ground |
| **Planetarium** | Real terrain and satellite pictures of the ground, streets and city lights, waves, the Milky Way, the aurora, 3D satellites and rockets. Recommended for a new visitor |
| **Full** | Planetarium with **Clouds**, **Thunderstorms**, **Launch plumes** and **Light beams**. Needs a fast phone |

The four parts of Full are switches under the preset, in Planetarium and in Full, so you can turn on only some of them
(the preset then reads *custom*). Thunderstorms stand in the clouds, so switching them on also switches the clouds on.
Full's shaders are prepared while the Planetarium picture is already running, with a progress line on the screen; each
part appears when it is ready, the clouds first.

With the clouds on, rain and snow fall where you stand, with their sound, and a lightning flash within about 45 km is
followed by thunder. Fog, the weather radar and a cyclone's spiral arms are not drawn on a phone.

The phone version lowers its resolution by itself to keep the picture moving, and draws less often when nothing is
touched or the phone gets warm. Points of light are drawn larger than on a monitor, so that a star or satellite of a
given magnitude looks the same at a phone's viewing distance.

### The screen

At rest there is a slim bar with the date, the time, play / pause and the speed, a **fly** button and a **menu** button.
The bar and the menu button fade a few seconds after the last touch. A tap on empty sky hides everything or brings it back.

The **menu** is a sheet that slides in from the bottom (from the right when the phone lies on its side). Drag its top
edge to one of three heights, or flick it down to close it.

| Menu entry | What it opens |
|---|---|
| Places | Search for a city, observatory, launch site or coordinates, or pick a landmark |
| Time | Date, time, speed and direction |
| View | Field of view, exposure, reference frame, and looking around by turning the phone |
| Satellites | The constellations: show, highlight, orbit lines. Tap a name to select one of its satellites |
| Sky events, Missions, Bookmarks, Statistics, Settings | The program's windows, full screen, with a back button |
| Weather | Nearby storms and the strongest ones anywhere, each with a **Watch** button. There while Thunderstorms is on |
| Screenshot, HQ photo | A picture of the sky, handed over as a download |

Tap a satellite and the sheet opens low with its name and **Go to**, **Track**, **Info** and **Trace pass**; pull it up
for the rest. The phone's **Back** button closes what is open, then leaves the satellite, and then asks once more before
it leaves the page.

### Touch

| Gesture | Action |
|---|---|
| One finger | Look around: the point under the finger stays under it. A flick coasts a little |
| Pinch | Zoom about the middle of the two fingers |
| Two fingers side by side | Fly, at a speed that follows your height |
| Turn two fingers | Roll the picture, where the horizon is free (high up, or with auto-level off) |
| Tap | Select the brightest object within a fingertip. Tap the same spot again for the next one |
| Two quick taps | Back to the usual zoom |
| Hold | Open a satellite's details, or name the nearest place on the ground |

**Flying.** The fly button shows a stick (lower left) and buttons for climb, descend, boost and the gyroscope (lower
right). Boost climbs 4 times and flies 2.5 times as fast. While these controls are up, a satellite you tap shows only as
its name at the top; tap the name to open its page.

**Beside a satellite.** After **Go to**, the satellite stays in the middle of the picture: a drag goes round it, and a
pinch changes the distance. Switch **Keep it in view** off to look about from where you are.

**Looking by turning the phone.** With the gyroscope button on, the picture follows the phone. Near the ground north is
the compass's north, which is magnetic and not corrected to true north. Higher up the view keeps the heading it had, and turns with the phone
from there. A drag corrects the heading, and two quick taps undo that. During **Go to** the flight moves your position
only, and the phone keeps the direction; on arrival the satellite is in the middle, and turning the phone goes round it.
If the phone sends no motion for 3 seconds, the button turns itself off and says so.

### What a phone leaves out

- The [Sun's Fury](../simulation/kessler.md) and everything of it: no break-ups, debris, tracker, event or bookmark, also
  when the date passes the storm. Every constellation stays, whole.
- [Photo mode](photo-mode.md), cinematics, video export, issue reports and key bindings. **HQ photo** stays.
- Shadows that a satellite's parts cast on each other in its brightness, and the aurora and the relief of the ground in
  the picture a mirror satellite shows.

## When something goes wrong

- **No connection to the server.** If the connection breaks while the program loads, the loading screen says so and goes
  on when it is back. It never starts without a map it needs.
- **The graphics stop.** A browser can take the graphics away from a page in the background, and a phone's graphics can
  stop while it is in use. The page then starts again by itself, at the same place, time, speed and mode. A selection or a
  flight beside a satellite is not kept. On a phone that was running any part of Full, a stop in use brings you back in Planetarium; Full is
  in Settings → Display. If it happens again within a minute, the page shows a **Start again** button instead.
- **The page closed itself during loading.** The next visit shows the step it reached, with **Start**, **Safe start** (Potato, the
  least memory) and **Copy details**. Nothing is sent unless you copy it and send it yourself.
- **Two tabs on a phone.** Only the newest one runs; the older one gives up its memory. Tap the older one to use it instead.
