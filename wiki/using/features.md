# Features tour

A walk through what you can do in SAT LIGHT SIM: find your way around the screen, pick out satellites, rockets,
stars and planets, inspect one in 3D, plot how bright it gets over a pass, control time, watch launches, storms,
celestial events and the Sun's Fury, inspect satellite light statistics, save places as bookmarks, take pictures,
videos and films, report a problem, and find your way around the settings. The keys are on [Controls](controls.md),
the Missions window on [Missions](missions.md), the Sky events window on [Sky events](sky-events.md), the Weather
window on [Weather](weather.md), and the camera and telescope simulator on [Photo mode](photo-mode.md); how each
thing is computed is linked from each section.

## The screen

Two panels sit along the bottom of the screen; **U** hides them for a clean view, and **Tab** toggles between FPS
look mode (cursor hidden) and menu cursor mode.

| Panel | Contents |
|---|---|
| Bottom left | The UTC clock and speed, the time buttons (slower, pause, faster, reverse) and the picture buttons (Screenshot, HQ photo, Photo mode, Record video) |
| Bottom right | Nearest-place label (when below 100 km MSL and within 500 km), **Look up** magnifier button, latitude, longitude, altitude, **Movement** and **View** popup buttons, the frame rate, the version, and the menu buttons: **Missions**, **Weather**, **Sky events**, **Satellite light statistics**, **Bookmarks**, **Cinematics**, **Issue reports** and **Settings**. A menu button is lit while its window is open |

The icons are solid white silhouettes; hover any button to see its name. On narrow windows, the frame rate and
version (and then the nearest-place label) drop automatically so the panels stay apart.

**Look up a place.** Click the magnifier beside the latitude to search any city of 20,000+ people (`data/cities.tsv`),
reflector site (`reflector_targets.json`), launch site (`launches.json`) or ground-based observatory
(`observatories.json`: 61 optical and radio sites) by name—optionally narrowed after a comma by country, ISO code,
region or region code (`Paris, Texas`, `Portland, OR`). "Mt" and "Mount" are the same word (`Mt. Lemmon` finds Mount
Lemmon). An observatory also answers to its telescopes, surveys and mountain: `Subaru` takes you to Mauna Kea, and
the notice says where you went ("Subaru Telescope (Mauna Kea Observatories)"). Press **Enter** or the arrow button
to go there: 200 m above the ground for a city or a site; at an observatory, 5 m above the summit at the site's real
altitude, so its sky is the one its telescopes see. Clicking outside or pressing **Tab** cancels. Near an
observatory the nearest-place label names it, and its tooltip calls it an "observatory".

**Movement and View popups.** The two buttons beside the altitude open small rounded popups over the bottom-right bar
(click the pin at top right to keep one open and drag it by its title; pinned popups return at the same place on the
next launch):

- **Movement**: **Reference frame** (**Earth**, or **Stars** to hold the view on the stars and, above 100 km, hold
  the eye in space), **Cinematic mode**, and **Altitude gauge** (**MSL** or **AGL**).
- **View**: **Exposure** (-3 to +3 stops with Reset), **Coronagraph** (hides the Sun's disc, glare and bloom
  anywhere), and **Precipitation** (rain and snow particles around the camera).

**Typing a position or a time.** Click the clock, the latitude, the longitude or the altitude and it becomes a
text box (Enter applies, Esc cancels):

| Field | Accepts |
|---|---|
| Clock | `2040-12-08 02:06` or `2040-12-08 02:06:30` (UTC), the ISO form with `T` and `Z`, a date alone, or `HH:MM[:SS]` for that time on the current date. The year must be 1800 to 2200 and the day must exist in its month <!-- history-ok --> |
| Latitude, longitude | Decimal degrees with a sign or a letter (`34.05 N`, `-118.25`, `118.25W`); `lat, lon` typed into either field sets both |
| Altitude | A number in the panel's unit (km or mi), or with a unit (`350 m`, `12 km`, `30000 ft`, `5 mi`); it is above sea level or above the ground according to the MSL / AGL switch |

Text that does not parse shows an amber notice and changes nothing. Moving the observer this way ends follow mode.

## Selecting satellites, rockets and planets

Left-click to select an object: in FPS mode left-click picks at the screen centre crosshair; in menu mode it picks
under the cursor (on a gamepad, **A** picks at the screen centre or under the virtual cursor). Planets (Mercury, Venus,
Mars, Jupiter, Saturn, Uranus) win over satellites when both are under the cursor, and Galilean moons are pickable
when clear of Jupiter on screen (> 8 px from its centre or 4 px outside its disc). Clicking empty sky clears the
selection.

Besides satellites and planets, these can be selected:

- **named stars and bright stars** (stronger than V 4.5) from `assets/stars/star_catalog.bin` (61,816 stars to V 8.5,
  417 with IAU proper names): shows name, spectral type, constellation, magnitude, distance, designations and colour;
- **comets** (the Great Comet of 2041); <!-- history-ok -->
- **the Moon**: click its disc (a small Moon also takes a click within a few pixels of it when nothing else is
  there). The panel reads *Moon*, its phase name with the lit share and the phase angle, its magnitude and its size
  in arcminutes, its distance in km, and its altitude and azimuth; **Track** (or `T`) keeps the camera on it. A
  satellite drawn on the disc, or a Moon-base glint, is picked before the disc itself;
- **Moon-base glints** (click within 8 px of a drawn glint): shows base, magnitude seen / above air, arrays, phase
  angle, glint window and lit rows; **Track** follows it;
- **rocket stages**, from the pad to their re-entry, and Starship's ship on its way home;
- **re-entry fireballs**: a retired satellite or a spent stage burning up, and the re-entries of the
  [Sun's Fury](#the-suns-fury);
- **debris pieces** of the Sun's Fury, which are drawn as 3D pieces close up.

A click picks from what is drawn: an object below your horizon or too faint to show cannot be clicked. Anything
reached by name instead (a row of the [Missions](missions.md) window, a station in the Constellations tab, a
member of the GEO belt's list) is selected whether it is drawn or not, and a rocket stays selected while it is out
of view. A satellite that does not exist at the current date (one not yet launched in the deployment era, or one
destroyed or re-entered in the Sun's Fury) cannot be selected; if the selected satellite is destroyed or re-enters,
the selection is dropped.

A satellite or rocket that is large enough on screen is drawn as a 3D model instead of a point, with no selection
needed. Those are picked by their outline. See [Satellite meshes](../rendering/satellite-meshes.md).

### The selection panel

A small panel follows the selected object, with a reticle around it. Its first line is the object's name: the
constellation and number (`Starlink Gen2 #1234`), a station's or a GEO satellite's own name, or for a rocket its
vehicle, stage and what it is doing (`on the pad, T-9 s`, its burn, T+, altitude and speed). The second line says
what it is:

| Object | Second line |
|---|---|
| A roster satellite | Its satellite type |
| A GEO belt satellite | Its operator and slot (`Intelsat - GEO 27.5 W`) |
| A rocket | `Rocket stage (<model>)` |
| Starship's ship coming home | `Starship ship, entry` |
| A fireball | `Re-entry fireball` |
| A satellite in a train or deorbiting | Its type and phase with its height: `raising to slot, 412/565 km`, `parking orbit`, `in the dispenser`, `deorbiting` |

Then its brightness as an apparent magnitude (for a planet: magnitude, distance and phase). The magnitude is what you
see from the camera's current position—including while you are following the object in **Go to**: *below your
horizon*, *dark* (in the Earth's shadow, or a rocket that is not burning), or the magnitude after the atmosphere's
extinction. For a burning rocket it is its flame's.

A satellite's panel has a row of icon buttons. Hover one to see its name.

| Button | What it does |
|---|---|
| **Info** (an italic *i*, `I`) | Opens the satellite window: a 3D view and the satellite's status, brightness, orbit and mission. Objects with a geometry model only |
| **Go to** (an eye, `G`) | Flies out to the object and rides along with it ([follow mode](controls.md#follow-mode-go-to)); `G` again leaves Go to where the camera is. Objects with a geometry model only (every modelled satellite, rocket and debris piece) |
| **Trace pass** | Plots the satellite's brightness over its current or next pass |
| **Track** (a sight, `T`) | Keeps the camera pointed at the object while you stay where you are; during Go to, aims at the selected object or back at the followed one ([aiming](controls.md#aiming-during-go-to)). Works for everything selectable |

A lit button means the action is active (the eye while following, the reticle while tracking). When the selected
object is off screen, a chip at the top left of the screen, *Selected: name (out of view)*, carries the same
buttons. It shows the name alone (up to its first comma, colon or bracket, so a rocket's T+ or a spacecraft's phase
is left off), and while you are following something it sits below the follow bar.

## The satellite window and the 3D view

**Info** opens a window on the right side of the screen, as tall as the space above the bottom-right panel. At its
top is a rendered view of the real object, where it is right now, lit by the real Sun and the light of the Earth
below it. Drag inside the picture to orbit the camera around it, scroll to zoom. A burning rocket stage is drawn
with its flame and glowing nozzles. A satellite that has been destroyed or has re-entered shows no model: the view
shows the sky where it was, with *Destroyed* or *Re-entered* and the date.

Four icons sit over the picture:

| Chip | Effect |
|---|---|
| **Spin** | The camera slowly circles the object |
| **Observer** | View it from your direction on the ground: this is the side, and the glint, that you see from below |
| **Studio** | A fixed studio light instead of the live Sun, to see the shape clearly |
| **Maximize** | Pop the view out into its own large, resizable window (the small view keeps running) |

The window title shows the object's name and, in its title bar, **Select** (select it in the sky) and **Go to**.
A title too long for the title bar is cut with "..." before those icons.
Under the picture four tiles show its **magnitude** as you see it, its **elevation**, its **range** and the
**phase** angle. For a burning rocket stage the magnitude is its flame's, as you see it from the ground.

**ACTIONS**, always visible, is one row of four buttons. Trace pass, Go to and Track select the viewed object first.

| Button | What it does |
|---|---|
| Trace pass | Plots its brightness over its pass (not for a rocket or a re-entry) |
| Go to | Flies to it and rides along; reads **Leave** while you are following it |
| Track | Keeps the camera on it as it crosses the sky |
| **Explode** (danger colour) | Breaks it up with one click; see [Breaking a satellite up](#breaking-a-satellite-up) |

Below them are collapsible sections, each a list of labels and values; a long value wraps onto more lines. Only
the sections scroll.

| Section | Contents |
|---|---|
| STATUS *(open)* | What it is: constellation, satellite type, and its state (operational, dead and tumbling, destroyed, re-entered, in a launch, a debris piece). For a rocket, a visiting spacecraft, a fairing half or a re-entry: what it is doing, altitude, speed (over the ground below 80 km, inertial from 150 km) and a time row (below) |
| MISSION *(open)* | For a launch object: its timeline and milestones, with buttons to skip between them; see [Missions](missions.md#the-mission-section-in-the-info-window) |
| BRIGHTNESS *(open)* | Magnitude as seen, above the air, the extinction, the magnitude at 1000 km, the phase angle, and for a formation satellite the formation's combined magnitude |
| SKY POSITION *(open)* | Visibility, elevation, azimuth and range from your position |
| ORBIT *(open)* | Altitude, inclination, RAAN, period, and **Power**: for a satellite with a Sun-tracking array, its output as a share of an array facing the Sun ("85% of Sun-facing", "0% (Earth's shadow)"); for a simple satellite type, the power lost to the flare-mitigation tilt. Not shown for a rocket or a re-entry |
| MODEL (TECHNICAL) | Type, model id, size, mesh (triangle and part counts) |
| 3D VIEW | Camera (Free, From you, Toward you), light (Live, Studio), pose (Sunlit, Rest), and switches for Spin, Shadows, Reflections, Surface detail, Glare and Markers (a cyan dot and line toward you; for a mirror, an orange line to the ground site it is aiming at); **Reset view** |
| PHOTOMETRY CHECK | A photometric check: the rendered picture integrated into a magnitude (Render), the brightness model's value (Model) and the difference; **Run check** |

The STATUS time row depends on the object: *Lift-off in* / *Since lift-off* for a rocket, *Glowing for* for a
re-entry, and for a visiting spacecraft its phase: *Since separation*, *Docked since* (or *Berthed since*) with the
UTC time and the number of days, *Since undocking* (or *Since unberthing*), *Since entry interface*. Durations read
`42 s`, `12 m 03 s`, `4 h 12 m` or `116 d 17 h`.

The readouts refer to the camera's current position (including while you are following the object in Go to). An
object that the Earth hides from you reads *Below horizon* in SKY POSITION and BRIGHTNESS.
When the object changes into what continues it (a rocket stack into its upper stage at staging, a stage into its
re-entry fireball, a satellite in a train into its slot on arrival), the window and its 3D view follow it, keeping
the camera's direction. How the brightness is computed is on [Satellite photometry](../simulation/photometry.md).

## Magnitude traces

**Trace pass** opens a plot of the selected satellite's brightness over its current pass, or the next one within
two orbits. The window opens at the bottom left, above the time controls.

- Two rows of tiles summarise it. **Pass**: the peak magnitude, its time, the length of the pass and the highest
  elevation. **Now**: the clock, and the current magnitude, elevation and phase.
- The plot shows the apparent magnitude (after the atmosphere), the magnitude above the atmosphere and the phase
  angle, with a marker at the present moment. The legend and the axis titles share one line above it.
- **Live** (on by default) retraces up to ten times a second when anything that would change the curve changes:
  you move, the selection changes, the pass ends, a relevant setting changes. With Live off, a line says when you
  have moved, and **Retrace** updates by hand (its tooltip shows what one retrace costs).
- **Export CSV** writes the trace to `traces/trace_<model>_<satellite>_<time>.csv` in the user data folder. The
  file header records every input (model and its hash, orbit, observer, settings), so the curve can be reproduced
  exactly with `SatModelTool --replay-trace`; see [SatBench and the accuracy gate](../accuracy/satbench.md).

When a satellite cannot be traced (an old-style type with no geometry model, a mirror whose ground sites did not
load, or no pass within two orbits) the window says why.

## Bulk brightness export

Settings → **Photometry** → *Bulk export* samples brightness over time for a whole constellation or for the
selected satellite, for statistics rather than single passes.

| Row | Choices |
|---|---|
| Source | The selected satellite, or any constellation (click to cycle) |
| Window | Next 24 h or next 7 days from the current sim time |
| Cadence | Every 10, 30 or 60 s |

It keeps every instant at which a satellite is at least 20 degrees up, fully sunlit, and the Sun is in the
twilight window used by the benchmarks. It runs in the background (the button shows progress and cancels) and
writes `exports/samples_<source>_<time>.csv` in the user data folder, in the same format the benchmark tool
writes. See [SatBench and the accuracy gate](../accuracy/satbench.md).

## Time

The panel at the bottom left shows the simulated UTC time and the speed. Its buttons are slower, pause, faster
and **R** (reverse). Speeds run from 1x through 10x, 1 minute, 5 minutes, 1 hour, 1 day, 1 week and 1 month up to
1 year per second. Time can run backwards at any speed, and every satellite, beam, mirror, launch and debris piece
is a function of time, so going back and forth through the same moment gives the same sky.

The program always starts at the same moment, 8 December 2040, 02:06 UTC <!-- history-ok -->, and the clock is
real UTC: the Sun, Moon and planets are where they will really be. To go to another moment, click the clock and
type a date and time (see [The screen](#the-screen)), or use the faster speeds.

With the deployment era on (the default; see [Missions](missions.md#the-deployment-era)), going back in time also
goes back in the constellations' history: at a date before 2041 only the satellites launched by then are in the sky.

### Eclipses

The Moon follows a real lunar theory and the Sun's and Moon's sizes are their true ones, so eclipses happen at
their real times and places. Two fall near the start: the total lunar eclipse of 18 November 2040 (greatest near
19:05 UTC), three weeks before it <!-- history-ok -->, and the total solar eclipse of 30 April 2041, the Great
African Eclipse (totality from Angola to Somalia, greatest at 11:52 UTC), with the Great Comet 1.65 deg from the
eclipsed Sun. <!-- history-ok --> During a solar eclipse the sky darkens, the horizon turns orange and the corona
appears; during a lunar eclipse the Moon goes red. See [Moon and eclipses](../rendering/moon-and-eclipses.md).

## Launches and rockets

The constellations are kept flying by launches. Each orbital plane is refreshed once per design life: a rocket lifts
off from a pad the plane passes over, deploys a train of satellites low, the train climbs over weeks to its slots,
and the satellites it replaces deorbit and re-enter as fireballs. Crews fly to the stations twice a year. Rockets are
bright points, then 3D models as you come close; their exhaust trails across the sky, and at twilight it spreads
into a sunlit bell high above a dark ground. Boosters fly back and land, Starship's ships come home to be caught by
their towers, and every upper stage deorbits. The roar arrives at the speed of sound.

The launch sites are drawn on the ground: graded concrete, flame trenches, towers, tank farms and landing zones,
with floodlights and beacons at night. The [Missions](missions.md) window lists the schedule and what is flying, and
its **Watch** buttons take you to a launch as it lifts off; the settings are in Settings → **Launches**, and each
flight's milestones are in its satellite window. The physics is on
[Launches](../simulation/launches.md), [Rocket flight](../simulation/rockets.md) and
[Crew flights](../simulation/crew-flights.md).

## Weather and storms

The clouds carry real storms: thunderstorms that form, grow, flash with lightning, rain and die over a few hours,
supercells that put down tornadoes, squall lines that sweep across a region, tropical cyclones with names, eyes and
spiral arms that cross whole oceans over days, and
wildfires with their smoke. Each one is fixed when it forms, so going back and forth in time shows the same storms.

The **Weather** button (a cloud, bottom right) or **N** opens the [Weather](weather.md) window: a local rain radar,
the most interesting events happening now or soon (the next tornado, the strongest hurricane, and
so on), the storms near you, the named tropical cyclones with their tracks, and the main storm settings. Every event
has one **Watch** button that takes you to it while it is happening. How the storms work is on
[Weather](../simulation/weather.md).

## Sky events, comets and meteors

The **Sky events** button (a crescent moon, bottom right) or **K** opens the [Sky events](sky-events.md) window with
two tabs:

- **Events**: **ONE-TIME EVENTS** pinned at the top (the Great Comet of 2041, its meteor storm, the Sun's Fury,
  and the Betelgeuse supernova), <!-- history-ok --> **ONGOING** (active events with **Start**, **End** and **Watch** buttons), **NEXT OF
  EACH KIND** (folded), and **UPCOMING** (the next ten events within two years: solar and lunar eclipses, planetary
  and lunar conjunctions, lunar occultations, Moon-base array glints, meteor showers and G3+ solar storms). Every
  event has one **Watch** button that jumps to it in a clear sky at 1x with the subject framed.
- **Space weather**: live auroral ovals for both hemispheres, Kp index, storm scale, oval edge, solar cycle,
  drivers, substorm state, **Watch the aurora** and upcoming storms.

Key scripted events and dynamic sky phenomena include:

- **The Great Comet of 2041** (`C/2041 C1`): a retrograde sungrazer with full 3D dust and ion tails <!-- history-ok -->
  ([Comets](../simulation/comets.md)). It stands beside the Sun at the eclipse of 30 April 2041, reaches perihelion <!-- history-ok -->
  later that day, and passes 560,000 km from the Earth on 29 May 2041 at 02:30 UTC at about magnitude -6, shedding a <!-- history-ok -->
  meteor storm that peaks at the same hour (ZHR 8400), half an hour before the Sun's Fury arrives.
- **Betelgeuse supernova**: a Type II-P supernova starting 25 December 2041 at 03:00 UTC, peaking at magnitude <!-- history-ok -->
  -11.2 a week later (visible in daylight, dimming faint stars and adding ambient light to ground and clouds) before
  fading back after roughly two years.
- **Meteors**: real-time streaks with heads at 1x, time-lapse streaks from 10x up to 1 h/s (with head flare capped at
  the 1x peak via `meteors.timelapse_head_cap`, default on), and hidden past 1 h/s. See [Meteors](../rendering/meteors.md).

## Satellite light statistics

The **Satellite light statistics** button (a satellite icon on the bottom-right bar) opens a compact profiling
window driven by a read-only GPU census:

- **Per-constellation and per-category tables**: visible and sunlit counts, peak / median / P90 magnitudes (both
  physical V and sky-gated), flux share, click-to-highlight, and A/B **Pin Baseline** deltas.
- **Diffuse sky brightening and survey impact**: integrated natural-sky brightening (NSB % over 22.0 mag/arcsec²,
  Δmag/arcsec², μcd/m², unresolved fog share for mag ≥ 6) and expected trails / contamination probability across four
  survey presets (Rubin/LSST, Wide-field Astro, Deep-sky Scope, All-sky Camera).
- **Time curves and distributions**: multi-series curves (**Live tape**, **Night** sunset-to-sunrise, **24h**, **June
  vs December Solstices**) with twilight shading, magnitude CDF/histogram with IAU Mag 7 marker, and self-describing
  CSV / JSON exports to `exports/` in the user data folder. Each file name carries the cut it was taken with
  (magnitude, elevation, physical or sky-gated), so several cuts of one sweep sit side by side.

The census does not apply part occlusion. A surface that only another part hides, such as a coating modelled as
a thin plane over a painted face, is counted as if it were bare, so a model meant for these statistics should
model such a coating as the face itself.

## The Sun's Fury

On 29 May 2041 at 03:00 UTC <!-- history-ok -->, four weeks after the Great African Eclipse and half an
hour after the Great Comet's closest pass, a Carrington-class solar storm arrives. Its aurora reaches the mid-latitudes, it kills a share of the satellites in orbit, and the dead
tumble and collide. Every collision is a cloud of debris that feeds the next: a Kessler cascade, computed at
physical rates. Before the storm nothing differs from the plain sky. There is no mode to switch on: the storm
happens when sim time gets there. The [Sky events](sky-events.md) window counts down to it and its **Watch** goes to
the storm's first night; the [Missions](missions.md#kessler-the-debris-tracker) window's **Kessler** tab tracks the
cascade with counts, a globe of the debris shells and the latest breakups.

The cascade runs identically on every graphics tier (**Potato**, **Planetarium**, and Low–Ultra) from a shipped
prebaked event log (`data/kessler/suns_fury_<hash>.pak`, covering about three years past the storm), so switching presets
mid-cascade changes only what is drawn and Watch is available on every preset (without the aurora on
Potato).

What you can see after it:

- dead satellites tumbling, glinting as they turn;
- debris pieces of a metre and more, drawn close up as torn solar arrays, radiator sections and pieces of bus;
- a glowing dust cloud along each breakup's orbit for about three hours;
- re-entry fireballs as drag brings things down: a glow from about 100 km, a breakup flash, then a train of
  fragments, some tinted by what burns; and, once the cascade runs, many small meteor-like streaks.

The cascade is replayed or computed in the background, a little ahead of sim time. When time runs faster than it can
be prepared, time holds and a banner says "Computing the debris cascade". The results are cached in the user data
folder (`kessler/`), so a second visit is quick. How it all works is on [The Sun's Fury](../simulation/kessler.md).

### Breaking a satellite up

**Explode** in the [satellite window](#the-satellite-window-and-the-3d-view) breaks the viewed satellite or debris
piece up with one click, at any date. The debris is usually there the same frame and time keeps running; the result
shows as a notice. When the cascade's history has to be rebuilt instead (always before the storm, or after time has
been played back a long way), it is rebuilt in the background while the clock holds for a moment under the banner
"Computing the debris cascade: the breakup". A breakup before the storm starts the cascade at that moment (and switches the scenario on if it was
off). Until the storm arrives, working satellites dodge everything, so only the debris, the dead satellites and the
passive junk collide; after it, the **Collision avoidance** setting applies. The debris flies into the satellites
around it in the first half hour: a neighbour in the same formation can lose pieces, go dead or break up in turn, and
each hit is announced as it lands. If time was running in reverse, a breakup turns it forward at the same speed. Going
back in time before the breakup undoes it. A destroyed satellite is gone everywhere: it cannot be selected, and a destroyed station gets no more crew
flights. Explode is disabled for rockets, re-entries and satellites already destroyed. **Undo my breakups** in the
settings below removes all of yours.

### Settings

In Settings → **Launches**, sections THE SUN'S FURY and GRAPHICS: DEBRIS AND RE-ENTRIES:

| UI label | `settings.json` key | Default | Effect |
|---|---|---|---|
| The Sun's Fury (2041-05-29) | `kessler.enabled` | on | The storm and the cascade <!-- history-ok --> |
| Collision rate | `kessler.rate_multiplier` | x1 | x0.1, x1, x10, x100. x1 is physical; higher is faster, not realistic. Re-simulates from the storm |
| Collision avoidance | `kessler.avoidance` | 90% | 0%, 50%, 90%, 99%: the share of encounters a working satellite dodges. Re-simulates |
| Simulate up to | `kessler.horizon_years` | 20 y | 5, 20 or 50 years after the storm |
| Dust cloud brightness | `kessler.dust_gain` | x30 | x1, x10, x30, x100, x1000. At x1 (the physical estimate) a cloud fades below the dark sky within minutes |
| Fireball material colours | `kessler.fireball_colors` | Vivid | Off, Subtle, Vivid: aluminium white, copper green, titanium blue-white, sodium yellow, lithium crimson |
| Small re-entry brightness | `kessler.small_reentry_gain` | x30 | Off, x1, x3, x10, x30, x100 for the small fragments' streaks. x1 is physical, about magnitude +1 from 100 km |

The first four re-simulate the cascade when changed; the last three only change how it looks. **Watch the next
re-entry** jumps to the next dead satellite or large piece burning up over a dark sky, in mid-glow about 35 s before
it breaks up, seen from the ground beside its track on the side with the clearer sky; the fireball is selected and
tracked. Live counts follow (days since the storm, how far the cascade is computed, collisions), with **Open the
Kessler tracker** and, once you have broken something up, the number of your breakups and **Undo my breakups**.

The **Collision debris** row of the Constellations tab shows or hides the debris; its **HLT** tints the pieces
orange and draws each as a visible dot, to see the cloud's pattern.

## Bookmarks

The **Bookmarks** button (bottom right) opens a window that saves places and moments. A bookmark keeps the
observer's position and height, the camera's direction and zoom, the sim time and the cloud map's position (the
clouds drift, so the place and time alone would show different weather).

- Type a name (optional) and press **Add current view**. The next frame without the interface becomes the
  bookmark's 256 × 144 thumbnail.
- Each bookmark is a card: the thumbnail (click it to go there), its name (click to rename), when and where it
  was taken, and **Go**, **Update** (replace it with the current view and a new thumbnail) and **Delete** (click
  twice to confirm).
- **Go** ends follow mode, Track and the Stars reference-frame lock, and jumps straight there. A bookmark taken
  while following a satellite comes back as a free camera at the camera's place.
- **Restore defaults** adds back any of the bookmarks that ship with the sim that are missing from the list. It
  leaves your own bookmarks alone.

Up to 112 bookmarks fit. They are stored in `bookmarks/bookmarks.json` in the user data folder, with the
thumbnails as PNG files beside it.

### The bookmarks that ship with the sim

A first run, with no `bookmarks.json` yet, starts with ten bookmarks. Deleting all of them leaves an empty list,
which stays empty; **Restore defaults** brings them back.

| Bookmark | What it shows |
|---|---|
| Great African Eclipse | The total solar eclipse of 30 April 2041 at greatest eclipse (10.02 S 12.03 E): the corona in a 15° field <!-- history-ok --> |
| Blood Moon from Anchorage | The total lunar eclipse of 31 January 2037, 14:10 UTC, with the reddened Moon about 29° up in the west-southwest over the city <!-- history-ok --> |
| Solar Storm | A strong geomagnetic storm seen from 420 km over Siberia |
| Beam-lit Snow over Antarctica | McMurdo in mid-April twilight at the edge of a snow shower, the camera on the line of Reflect Orbital mirrors: the flakes glitter and halo in the beams. Starts paused |
| Rainbow over Venezuela | Sunrise at the edge of a raining storm on the Falcón coast (11.02 N 68.58 W), looking at the point opposite the Sun: a full double bow, with the drops falling around you. Starts paused |
| Starmind Formation Rings | Beside one of Starmind's ten-satellite formation rings, seen from 561 km. Starts paused |
| The Sun's Fury | Monument Valley on the storm's first night, three and a half hours after it arrives: the aurora overhead |
| Twilight Starship Launch | A Starship lift-off from Starbase Louisiana at twilight, from the ground |
| Starmind Deployment | A sunlit Starship releasing Starmind satellites, seen from 350 km. Starts paused |
| Super Typhoon over Luzon | A Category 4 super typhoon seen from about 885 km straight above its eye, two hours before it comes ashore on Luzon. Starts paused |

A bookmark may also set the clock when you go to it: the shipped ones run at 1x, and those marked above start
paused. The shipped files live in `default_bookmarks/` next to the program.

## Pictures

| Tool | How | Result |
|---|---|---|
| Screenshot | F12, or the camera button in the bottom-left panel | `screenshots/satlight_<date>_<time>.png` at window size, without the interface (unless the setting below is on) |
| Screenshot with UI | F10 | The same, always with the interface |
| HQ photo | F8, or the sparkle-camera button | `screenshots/satlight_hq_<date>_<time>.png` |
| Photo mode | `F`, or the telescope button | Opens the camera and telescope simulator: a real instrument, a shutter time, an exposure as its sensor records it, saved as PNG, JPG or FITS under `exports/photo/` in the user data folder (see [Photo mode](photo-mode.md)) |
| Video | F6, or the video-camera button | Starts and stops a recording: `videos/satlight_<date>_<time>.mp4` in the user data folder (see [Videos](#videos)) |
| Video, every frame | F5 | A recording that keeps every drawn frame, for scenes the computer cannot draw at the video's frame rate (see [Videos](#videos)) |

A screenshot with the interface keeps every window you had open, but never the things that exist only because of
the shot: its own notice, the issue note bar and the Issue reports window. The picture is the frame shown right
after the key press.

**HQ photo** pauses time, renders the scene offscreen at a multiple of the window size and lets it settle for a
number of frames before saving, so the clouds and other temporally accumulated effects are fully converged. All
the detail that depends on pixel size (terrain, city lights) follows the finer pixels, so a photo shows more
detail than the window, not just more pixels. The god rays (the shadows of clouds and mountains on the air) are
traced for every pixel of the photo, so their edges are as sharp as its resolution. At 2× a 1920 × 1009 window it
takes about 6 s.

| Setting (Display tab) | `settings.json` key | Default |
|---|---|---|
| Screenshots (F12) include the UI (*Screenshots*) | `display.screenshot_ui` | off |
| Issue report shots include the UI (*Screenshots*) | `display.report_shot_ui` | off |
| Resolution (x window) (*HQ photo*) | `display.photo_scale` | 1 (1 to 4) |
| Settle frames (*HQ photo*) | `display.photo_frames` | 48 |

[Photo mode](photo-mode.md) is the tool for long exposures: star trails are a long shutter on its tripod, and
satellites streak across the field while the shutter is open. It records the physical light on a simulated sensor,
where the screenshot and the HQ photo save the eye view.

### Videos

**F6** ("Record Video", rebindable) or the video-camera button at the end of the bottom-left panel starts a
recording; the same key or button stops it. While it runs, a **REC** badge at the top left shows the elapsed time,
and a notice names the file when it has been written. The video is an H.264 `.mp4` in `videos/` in the user data
folder.

- By default the video holds the scene alone, while you still see the interface on screen. **Videos include the UI**
  records the interface too.
- The video carries a stereo 48 kHz AAC audio track (`Settings > Display > Video > Sound`: **Everything**,
  **Ambience only** for laying your own music over ambience, or **Off**; independent of master volume so a muted
  app still records sound, and silent in slower-than-real-time cinematic exports).
- The video keeps real time across frame drops and freezes: the recorder measures wall time and fills short gaps with
  the last frame (up to 2 s), keeping sound in sync. While finishing, a top-left badge shows write progress; closing
  the app while recording or writing finishes the file cleanly before exit (closing a second time cancels and deletes
  the partial file).
- Recording costs almost nothing on the frame rate: the frames are copied from the GPU two frames later and encoded on
  a separate thread.
- On Windows the encoder is the one Windows ships (a hardware encoder where the graphics driver provides one); on
  Linux and macOS it is an `ffmpeg` found on the `PATH`. Nothing is bundled.
- A minute of 1080p at 60 fps is about 105 MB with motion and 40 to 50 MB of a still view; about 15 MB at 50% and
  30 fps.

**Recording every frame.** **F5** ("Record Every Frame", rebindable) is for views the computer cannot draw at the
video's frame rate. Every frame drawn goes into the video, however long it took, and the simulation advances by
exactly one video frame each time: the app runs in slow motion while you record, and the video plays at full speed.
The **REC** badge adds the speed the app is running at (`every frame, 0.52x speed`); F5 or F6 stops it. No frame is
dropped (when the encoder falls behind, the app waits for it), the video has no sound, mouse look is scaled to the
slowed clock so a pan keeps its live speed in the video, the frame rate is held at the video's, and the automatic
render scale stays at its ceiling. It uses the Video settings below and cannot start during a cinematic export.

| Setting (Display tab, *Video*) | `settings.json` key | Default |
|---|---|---|
| Videos include the UI | `display.video_ui` | off |
| Frame rate | `display.video_fps` | 60 (30 or 60) |
| Resolution (of the window) | `display.video_scale` | 100% (100, 75 or 50%) |
| Sound | `display.video_sound` | Everything |

## Cinematics

The **Cinematics** button (a clapperboard, bottom right) opens the **Cinematics** window, an editor for camera moves made of keyframes.

- A **cinematic** has a name and one or more **shots**, played in order. Each shot is a list of **keys**: a camera
  position, view direction and zoom at a time, joined by a smooth spline. **+ Key at view** adds the current
  camera as a key after the last one; every key's time can be typed, and dragging a key on the **timeline**
  retimes it. Clicking or dragging on the timeline scrubs.
- **Sim time**: a shot runs the clock from a start time at a chosen rate (0 freezes it), unless its keys set the
  time themselves.
- **Ease in / out** makes a shot start and stop gently (0 = constant speed).
- **Store look** saves the shot's graphics and cloud settings (and the cloud map's position) with it, so a cut to
  that shot applies them. A stored look lasts only while the cinematic plays or exports: when it stops, by its end,
  **Stop** or Esc, your own graphics, cloud, photometry and constellation settings and your cloud map come back, and
  they are what is saved to `settings.json` even if the program closes mid-playback.
- **Follow satellite** turns a shot into a follow shot: the camera rides with the selected satellite, and every
  key stores its position and view in the satellite's own frame, so the framing is kept as the satellite moves.
- **Play shot** / **Play all**, with **Loop**. Esc or **Stop** ends playback. Movement keys are off while a
  cinematic plays.
- **Save** writes `<name>.json` into `cinematics/` in the user data folder; a new name saves a copy. The saved
  list underneath has **Load** and a two-click **Delete**.

**Exporting** writes into `screenshots/cinematics/<name>_<stamp>/`:

| Export | What it does |
|---|---|
| **Export preview** | Renders each frame at window size, at the chosen frames per second, as one PNG per frame |
| **Export video** | The same frames as one `<name>.mp4` (H.264), every frame kept, no motion blur. Falls back to PNG frames when no video encoder is available |
| **Export HQ** | Renders each frame as an HQ photo (resolution and settle frames set in the window), one PNG per frame. The window shows the expected time before it starts |

In an HQ export, each frame's settle frames are averaged evenly, and the previous frame's result counts as one more
frame's worth, so each exported frame is the mean of about twice the settle frames. Fine cloud edges therefore do not
flicker from frame to frame; after a cut between shots the average starts afresh.

**Motion blur (subframes)** renders each exported PNG frame as several subframes across a half-frame shutter and
averages them in linear light. While an export runs, a progress bar with the frame count, the time left and
**Stop** stays on screen.

## Reporting a problem

When something looks wrong, an **issue report** records it with everything needed to reproduce it.

- **F9** (*Save Snapshot*) adds a **shot** to the active issue, and **F7** (*New Issue Snapshot*) starts a new issue.
  A shot is the frame shown right after the key press (with or without the interface, as set above), together with
  the place, camera, time, cloud drift, every setting, recent frame times and the camera's last 12 seconds of
  movement. Nothing is paused or settled for it, so the shot shows exactly what you saw.
- After a shot, a bar at the top asks for a note on it: Enter saves, Esc closes, Shift+Enter is a new line. It never
  takes the keyboard while you are moving. A new issue opens the **Issue reports** window on it instead, for a
  title, a category and a description.
- The **Issue reports** window (the flag button, bottom right) lists the issues as cards. In an issue, a click on a
  shot's frame pins the spot that matters and a drag marks an area. **Go** returns to a shot's place and moment
  (paused); **Go + settings** also switches to its settings, which replace yours.
- **Export zip** writes `report_exports/<id>.zip` in the user data folder: the issue's folder and the end of the
  log, with your folder paths removed. That file is what you send.

When a fix comes back, the issue shows its resolution and is listed in green; set it to Closed after checking, or
to Open again. The format and the developer's side are on [Issue reports](../development/issue-reports.md).

## Settings

The **Settings** button (a gear, bottom right) opens the settings window. A live **Search** box at the top of the
tab strip filters matching settings across every tab. Eight tabs are always shown under four headings; four more
appear when **Show advanced settings** (Display tab) is on.

| Heading | Tab | What it holds |
|---|---|---|
| GENERAL | Display | *Graphics*: preset, render scale, automatic render scale, clouds following the render scale, temporal anti-aliasing, frame limiter, beam pointing rays. *Window*: window mode, text scale, units, altitude gauge, UI theme, window opacity. *Screenshots*. *Video*. *HQ photo*. *Startup*: play the intro on startup, ask for the graphics mode on startup, show hints, replay the intro. *Settings*: show advanced settings, dev mode, reset to defaults |
| | Controls | *Movement* (move speed, horizon auto-level), *Bindings* (each action's key and gamepad button, with Rebind and Bind), *Mouse* (FPS look vs right-drag, zoom, select), *Invert look*, *Help* (the controls overlay); see [Controls](controls.md) |
| | Sound | Volume, music, ambience and the ambience mix; see [Sound](../sound/index.md) |
| SKY | Constellations | The constellations, grouped (below); the planets; a button that opens the Launches tab |
| | Sky | Foldable sections for everything in the natural sky: stars, planets, the Moon, comets, meteors, refraction and mirages, dark-sky gate, Milky Way (and zoomed star clouds), seeing, scattering (orbit colour grade and aerial-perspective volume), airglow, zodiacal light, and aurora (with a live readout of space weather) |
| | Launches | Rocket, exhaust and launch-site graphics, the debris and re-entry graphics, the launch settings and the Sun's Fury; see [Missions](missions.md#settings-the-launches-tab) |
| | Photometry | *Exposure and Moon* (exposure, AgX tonemap range 1.4, auto exposure target 0.40, highlight roll-off, white balance 0.6 held to 6 deg using cloud sunlight, the Moon's drawn size), *Brightness*, *Sky dimming*, *Point sources*, *Bloom and glare*, *Satellite models* (part occlusion, reflections), *Beams* (orbital-mirror beams and cloud light; overlapping ±200 km site boxes sum together), *Bulk export* |
| RENDERING *(advanced)* | Clouds | The volumetric clouds: shape, lighting, quality |
| | Weather | Storm objects, storms, lightning, rain and snow, weather evolution, fog, dust, ice fog, cloud shadows and god rays |
| | Terrain | Relief detail, materials, shadows, close-up textures, plus foldable **Night lights** (city lights, roads, sprites, night sky light) and **Ocean** (waves, sea state, reflections, glints) sections |
| | Performance | The GPU and CPU cost of each part of the frame, *Save snapshot*, the knockout sweep and the knockout switches; see [Profiling](../development/profiling.md) |
| ABOUT | Attributions | Credits for data, imagery, textures and sounds |

Every window and tab is built from the same few parts: sections headed in small capitals over a thin rule,
readouts as a label column and a value column, and switches, choices and buttons as small pills. Every slider's
value can be clicked and typed ([Controls](controls.md#typing-values)). Changing any slider on a rendering tab sets
the graphics preset to **Custom**. See [Graphics settings](graphics-settings.md).

### The Constellations tab

The constellations are grouped by kind: broadband constellations, stations and depots, orbital data centers,
reflectors, the geostationary belt, science, the 2020 benchmark shells, and debris. A group starts folded; click its
name to open it. Its **ON** and **HLT** set every entry in it (**MIX** when they differ). Each entry has:

| Column | Meaning |
|---|---|
| Show (ON / OFF) | Whether its satellites are in the sky |
| HLT | Highlight: draw every satellite of it at least faintly, to see its pattern |
| Actions | **VIEW** for a constellation: select its satellite highest in your sky and open its 3D view. **SEL** and **GO** for a station: select it, or fly to it. **LIST** for the geostationary belt: its satellites by name, searchable and in pages, each with SEL and GO |
| Count | How many satellites it has |

The geostationary belt holds about 400 real geostationary satellites by name at their slots (positions from the
mid-2020s, approximate for 2040). Which groups are open and the list's search are saved.

### Brightness of satellites on screen

Four sliders on the Photometry tab change how satellites are drawn, not how bright they are physically. The first
three are under *Point sources*, the last under *Bloom and glare*.

| UI label | `settings.json` key | Default | Effect |
|---|---|---|---|
| Resolved satellites | `photometry.sat_resolved` | 1 (0 to 1) | A modelled satellite a few pixels across fades from a point into its model's real surface brightness, so the point does not blaze beside a dim model |
| Satellite adaptation | `photometry.sat_adaptation` | 1 (0 to 2) | Bright satellite models filling the view, or a bright Earth seen from orbit, dim the faint points, as an eye adapts (up to 8 magnitudes) |
| Merge formations | `photometry.formation_merge` | 1 (0 to 1) | A formation too small to resolve is drawn as one point with the members' combined light |
| Glare cluster merge | `photometry.glare_cluster_merge` | 0.72 (0 to 1) | Lights glaring close together give up their spikes to a soft shared glow: the brightest keeps most of its star. 0 gives every light its own star |

### Orbital-mirror light on the ground

The ground, clouds and air lit by orbital mirrors are drawn in the eye view on a compressed scale tied to moonlight,
because the physical range is far wider than a screen: one 55 m mirror overhead delivers about 23 full Moons of
light, and a site with 84 mirrors on it about 200 lux. On screen, a site under one mirror is drawn at about 2.2
times the full Moon's light, under 5 mirrors 3.2 times, under 16 mirrors 4.2 times and under 84 mirrors 5.2 times:
ten times the light is 1.78 times brighter on screen. The scale is set once per site from all the mirrors on it, so
cloud shadows and the edges of the lit spots inside a site keep their true contrast.

[Photo mode](photo-mode.md) does not use this scale. An exposure and Live View record the physical light, so a lit
site that looks a few times brighter than moonlight to the eye meters several stops above it on the sensor. The model
is on [Reflectors](../simulation/reflectors.md).

## Where in the code

- `src/simulations/SatelliteSimUI.cpp`: the HUD (`buildUI()`, `buildRightHudPanel()`), the typed fields
  (`setSimTimeFromText()`, `setLatLonFromText()`, `setAltitudeFromText()`), the selection panel
  (`buildSelectedSatPanel()`), the info window (`buildInfoWindow()`), trace window, settings tabs
  (`buildSettingsConstellationsTab()`, `buildSettingsSkyTab()`) and the UI kit (`uiSection()`, `uiKV()`,
  `uiStatTile()`, `uiButton()`, `uiToggleRow()`, `uiChoiceRow()`).
- `src/simulations/SatelliteSim.cpp`: the selection's text (`formatSelectedSatInfo()`), screenshots
  (`requestScreenshot()`), HQ photos (`requestPhoto()`), follow mode (`updateFollow()`), traces and bulk export.
- `src/simulations/SatelliteSimPlaces.cpp`: place look-up and nearest-place readout.
- `src/simulations/SatelliteSimSkyEvents.cpp`, `src/simulations/SatelliteSimSpaceWeather.cpp`: the Sky events window.
- `src/simulations/SatelliteSimSatStats.cpp`: the Satellite light statistics window.
- `src/simulations/SatelliteSimHudPopups.cpp`: the Movement and View HUD popups.
- `src/simulations/SatelliteSimKessler.cpp`: breakups from the window (`kesslerBreakupFromUi()`) and the Sun's Fury
  settings.
- `src/simulations/SatelliteSimBookmarks.cpp`: bookmarks.
- `src/simulations/SatelliteSimReports.cpp`, `src/simulations/SatelliteSimReportsWindow.cpp`: issue reports.
- `src/simulations/SatelliteSimCinematic.cpp`, `src/simulations/Cinematic.cpp`: cinematics.
- `src/simulations/SatelliteSimVideo.cpp` (`videoToggle()`, `videoStart()`), `src/VideoRecorder.cpp`,
  `src/VideoEncoder.cpp`, `src/FrameCapture.cpp`: video recording.
- `src/simulations/SatelliteSimHints.cpp`: first-run and contextual hints.
- `src/simulations/SatelliteSimMoonBases.cpp`: picking the Moon (`pickMoonAt()`, `selectMoon()`) and its panel text
  (`formatSelectedMoonInfo()`).
- `src/simulations/SatelliteSimPhotoWindow.cpp`: photo mode's window, camera bar and frame panel.
- `shaders/include/beam_vol_warp.glsl`: the eye view's display scale for mirror light (`bvDisplayE()`).
