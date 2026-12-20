# Sky events

The **Sky events** window tracks astronomical and space-weather events across the simulated Earth and jumps straight
to them with **Watch**. It also powers the **Space weather** monitor and the modal story-event popups that pause time
at key moments. How the underlying bodies and phenomena are simulated is on
[Sun, Moon and planets](../simulation/sun-moon-planets.md), [Comets](../simulation/comets.md),
[Meteors](../rendering/meteors.md), [Aurora and airglow](../rendering/aurora-airglow.md),
[Kessler syndrome](../simulation/kessler.md) and [Lunar bases](../modding/lunar-bases.md).

## Opening the window

Click the crescent-Moon button beside Weather on the bottom-right HUD panel, or press **K** (*Sky events* in the key
bindings). The window has two tabs, **Events** and **Space weather**.

An amber line below the title reports the outcome of the last **Watch** (and clears after 12 s). A **Details** /
**Compact** button on the Events tab toggles a second line of information on each event row.

## Events tab

Events are grouped into four sections:

1. **ONE-TIME EVENTS**: always shown at any date, each in its own accent colour: the **Great Comet** (`C/2041 C1`), its
   **meteor storm**, **The Sun's Fury** (the May 2041 solar storm and Kessler cascade), and the **Betelgeuse supernova**. <!-- history-ok -->
   When one of these is under way it carries **Watch**, **Start** and **End** buttons; once it is past, **Watch** is
   disabled.
2. **ONGOING**: up to six recurring events currently under way (excluding the one-time events above), sorted by end time.
   Each row offers **Watch**, **Start** (jumps to the event's start) and **End** (jumps just before its end).
3. **NEXT OF EACH KIND**: one fixed-height card for each of the ten event kinds.
4. **UPCOMING (NEXT 2 YEARS)**: ten fixed rows listing the next events of every kind over the coming two years in
   chronological order.

Searches run off the main thread (taking roughly 150 ms across two years) and restart automatically when simulated
time jumps by more than 30 days or moves backward. Every search uses the simulation's own Moon and planet positions,
so what a Watch frames matches the sky as drawn.

### Event kinds

| Kind | What it finds | What Watch frames |
|---|---|---|
| Solar eclipse | Total, annular or partial solar eclipses | Where the Sun is at least 15 deg up under a clear sky (16 deg FOV) |
| Lunar eclipse | Umbral and penumbral lunar eclipses | A dark, clear site seeing the Moon (12 deg FOV) |
| Conjunction | Two of Mercury through Saturn within 2.5 deg, or the Moon and a planet brighter than mag 1.5 within 1.5 deg, both at least 12 deg from the Sun | A dark, clear site framing both bodies (FOV 4× the separation) and selects the planet |
| Occultation | Lunar occultations of Mercury through Saturn | A dark, clear site 1 minute before the planet reappears at the drawn Moon's limb (5 deg FOV), selecting the planet |
| Moon-base glint | Sunlight mirroring off the sun-tracking solar arrays at the lunar south pole bases (ILRS and Artemis Base Camp) brighter than `moon_bases.event_mag_limit` (default 3 mag), occurring within hours of full Moon during eclipse seasons | During the glint at the brightest clear site on Earth, zoomed onto the base (1 deg FOV) |
| Meteor shower | Major annual showers from the IMO working list (Quadrantids, Lyrids, Eta Aquariids, Southern Delta Aquariids, Perseids, Draconids, Orionids, Southern and Northern Taurids, Leonids, Geminids, Ursids), with peak ZHR, Moon lit fraction and quality note | A dark, clear site near the peak with the radiant at least 25 deg up, looking 45 deg from the radiant (75 deg FOV) |
| Comet | The brightest comet under way or within a year: the Great Comet of 2041 (`C/2041 C1`, a retrograde sungrazer at mag -7.9 beside the eclipsed Sun on 30 April 2041, at perihelion later that day, and passing 560 000 km from Earth on 29 May 2041 at about mag -6) or one of about six procedural minor comets per year <!-- history-ok --> | A dark site framing the comet and its tail |
| Supernova | Betelgeuse blazing in Orion on 25 December 2041 and fading thereafter <!-- history-ok --> | A dark site framing Betelgeuse in Orion |
| Geomagnetic storm | Earth-directed CME storms of G3 scale or stronger, plus The Sun's Fury | The storm night (aurora for ordinary storms; the storm night and cascade for The Sun's Fury) |
| Comet meteor storm | The Great Comet's meteor storm around its closest approach on 29 May 2041 (peaking at ZHR 8400 at 02:30 UTC, half an hour before the Sun's Fury arrives, then decaying over the following months) <!-- history-ok --> | A dark, clear site during the storm |

### How Watch behaves

Clicking **Watch** sets the clock inside the event (never before it starts), sets time speed to **1x** and unpauses,
moves you to a suitable site preferring clear sky on the cloud map, aims the camera (holding the target in frame until
you move the camera) and prints a short status message.

On **Planetarium** and **Potato**, Watches that would land on an effect absent from that graphics tier are disabled
with the reason in the tooltip: ordinary geomagnetic storm Watches require **Low** or higher (for the aurora), and
solar and lunar eclipse Watches are off on **Potato**. **The Sun's Fury** Watch stays available on every tier,
showing the dying satellites, collision flashes, debris and re-entries as points (plus dust clouds on Planetarium)
without the aurora.

## Space weather tab

The **Space weather** tab monitors geomagnetic activity in real time:

- **Polar plots** of the northern and southern auroral ovals matching the renderer's own oval.
- **Current conditions**: Kp index, geomagnetic storm scale (G1–G5), equatorward/poleward oval edges, solar cycle
  phase, active driver (CME, high-speed solar wind stream or background solar cycle) and substorm state.
- **Watch the aurora**: jumps to the best dark site under the active auroral oval (disabled on Planetarium and Potato).
- **Next storms**: upcoming Earth-directed geomagnetic storms.

## Story event popups

Twelve story milestones open a modal popup in the centre of the screen with a banner image, UTC date, title, brief
narrative and a continue button:

- Every umbral lunar eclipse (recurring)
- The Great Comet crossing Mars's orbit, 6 hours after perihelion, closest approach to Earth, and its meteor storm peak
- The Great African Eclipse, the total solar eclipse of 30 April 2041 <!-- history-ok -->
- The Sun's Fury (CME arrival), the Kessler cascade's first collision, 10% of pre-CME satellites destroyed, and 50%
  destroyed
- Betelgeuse's supernova breakout and its later fade back below its pre-supernova brightness

### When they trigger

- **Forward crossings and Watch only**: an event popup opens when the running clock crosses its moment moving
  **forward** (at any time rate), or when a **Watch** lands on it. Rewinding (running time backward) or jumping the
  clock past a moment (bookmarks, snapshots, rollbacks, `time set`, or another Watch) never triggers a popup.
- **Clock and 1x lock**: opening a popup snaps the clock to the event's moment, switches time speed to **1x forward**
  and pauses. Speed-up or reverse keys pressed while the card is open do not carry over; clicking the button resumes at
  1x forward.
- **No duplicate firing**: an event shown slightly before its moment (from a Watch or as the second of a queued pair)
  counts as shown for the upcoming forward crossing unless you rewind past it first.
- Popups are suppressed during the opening captions, cinematics, video export and HQ photo capture.

### Pre-CME explosion warning

Clicking **Explode** on a satellite before the CME of 29 May 2041 (when no player-triggered breakup exists before it <!-- history-ok -->
yet) opens a confirmation popup warning that exploding satellites alters the cascade and voids the shipped prebake.
Unlike story popups, this warning pauses without changing your time speed and restores the clock state afterward.

## Tips

- **Inertial camera and coronagraph**: for watching comets, meteors or space weather from orbit, open **Movement**
  (bottom-right HUD) and switch *Reference frame* to **Stars** to hold the camera (and above 100 km, the eye) fixed
  relative to the stars while Earth turns beneath. Open **View** and toggle **Coronagraph** to hide the Sun's disc,
  glare and bloom anywhere.
- **Picking Moon-base glints**: when a lunar base glint is visible on the Moon, click within 8 px of it to select it
  and inspect its magnitude (seen and above the atmosphere), array size and built share, Moon phase angle and glint
  window; **Track** follows it.
- **Selecting the Moon**: click the Moon's disc to select it. Its panel gives the phase and lit share, magnitude,
  size, distance, altitude and azimuth, and **Track** follows it. A glint on the disc is picked before the disc.
- **Photographing an event**: with the Moon, a planet, a comet or a star selected, [Photo mode](photo-mode.md)'s
  **Point at selected** aims its camera or telescope at it, and its **Target** lookup finds the same bodies by name.

## Settings

These controls live under Settings → **Sky** (and **Photometry** for the coronagraph):

| UI label (fold) | `settings.json` key | Default | Effect |
|---|---|---|---|
| Event windows (Events) | `sky_events.windows` | on | Enables the modal story event popups on forward clock crossings |
| Moon-base glints (The Moon) | `moon_bases.enabled` | on | Draws specular glints from the lunar south pole solar arrays |
| Moon-base array errors (x) (The Moon) | `moon_bases.tilt_jitter_scale` | 1 | Scales per-row panel tilt and azimuth pointing errors |
| Moon-base event limit (mag) (The Moon) | `moon_bases.event_mag_limit` | 3 | Brightest magnitude threshold for listing a glint in Sky events |
| Comets (Comets) | `comets.enabled` | on | Enables the Great Comet and procedural minor comets |
| Minor comets (Comets) | `comets.minor` | on | Enables the ~6 hashed minor comets per year |
| Comet tails (Comets) | `comets.tails` | on | Draws 3D dust and ion tails |
| Comet tail brightness (x physical) (Comets) | `comets.tail_gain` | 1 | Physical tail brightness multiplier |
| Comet tail display (x) (Comets) | `comets.display_gain` | 1 | Display gain applied to the tail pass |
| Meteors (Meteors) | `meteors.enabled` | on | Draws sporadic and annual shower meteors (streaks draw up to 2x time warp) |
| Meteor rate (x) (Meteors) | `meteors.rate` | 1 | Scales shower and sporadic meteor rates |
| Fireball rate (x) (Meteors) | `meteors.fireball_rate` | 0.1 | Scales bright fireball and bolide rate |
| Meteor train duration (x) (Meteors) | `meteors.train_duration` | 0.07 | Scales persistent train decay time (1 = physical duration) |

## Where in the code

- `src/simulations/SatelliteSimSkyEvents.cpp`: `buildSkyEventsWindow()`, `kSkyKinds`, event searches and Watches.
- `src/simulations/SatelliteSimSpaceWeather.cpp`: `buildSkySpaceWeatherTab()`, auroral oval plots and space-weather readouts.
- `src/simulations/SatelliteSimEventWindows.cpp`: `kEventWinDefs`, `eventWinAdvance()`, modal popups and pre-CME explode warning.
- `src/simulations/Meteors.h`, `src/simulations/Meteors.cpp`: meteor shower catalog, Koschack–Rendtel flux and Great Comet storm.
- `src/simulations/Comets.h`, `src/simulations/Comets.cpp`: comet catalog, propagation and tail particle builder.
- `src/simulations/LunarBases.h`, `src/simulations/LunarBases.cpp`: lunar base array glint model.
