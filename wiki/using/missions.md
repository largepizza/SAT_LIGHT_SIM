# Missions

Everything in the sky that comes and goes is gathered in one place: the **Missions** window lists the next
launches, what is flying now, the Kessler debris tracker, lit Reflect Orbital sites and the **Mitigation Lab**, where
you change how the two brightest constellations fly and see what it does to the sky; a launch object's **mission
milestones** let you skip from one event of its flight to the next; and Settings → **Launches** holds the settings
for launches and the Sun's Fury. This page explains all of them. How launches are scheduled and how rockets fly is on
[Launches](../simulation/launches.md), [Rocket flight](../simulation/rockets.md) and
[Crew flights](../simulation/crew-flights.md); the storm and the debris cascade are on
[The Sun's Fury](../simulation/kessler.md). Celestial events (including the Sun's Fury card) are in
[Sky events](sky-events.md), and storms, hurricanes and wildfires have a window of their own on
[Weather](weather.md).

## Opening the window

The rocket button, the first of the menu buttons on the bottom-right panel, or **M** ("Missions" in the key
bindings). The window opens at the right edge of the screen and can be moved and resized. Its top row holds five
tabs—**Upcoming**, **Ongoing**, **Kessler**, **Reflectors** and **Mitigation Lab**—and the current sim time in UTC. A line under the tabs
(amber) reports the result of the last button you pressed, for example what a Watch has put in view or why nothing
was found; it disappears after 12 s. A docking port is named as words (*IDA-2 Harmony forward*, *node port nadir*)
here, in the follow bar and in the milestones.

The rows are refreshed twice a second, and at once after a jump in time; only the countdowns change every frame.

## Watch: one button for every row

Every row of the window has a single button, **Watch**. It lands on the event at a moment when there is something to
see, sets time to 1x and puts the subject in view; the line under the tabs says what you are looking at.

| Watch on | Where it puts you |
|---|---|
| A launch (Upcoming) | 5 s before lift-off, on the ground 5 km from the pad (on land), the camera on the rocket with a 40 degree view. The rocket is selected but the camera is not locked to it: you watch it climb away |
| A twilight launch | The same, 5 s before lift-off, but 12 km from the pad with a 60 degree view, so the exhaust can spread over the sky as it climbs into sunlight |
| A crew flight or a rocket in flight (Ongoing) | Flies out to it and rides along ([follow mode](controls.md#follow-mode-go-to)) |
| A crewed station | Selects it and flies alongside |
| A train of new satellites | Rides along with the nearest of them |
| Retired satellites coming down | The next retired satellite of any program burning up over a dark sky, seen from the ground beside its track (on the side with the clearer sky), in mid-glow about 35 s before it breaks up. The fireball is selected and tracked |
| A breakup (Kessler tab) | 3 s after it, 80 km beside the orbit and 25 km below it, so the debris is seen against space; a piece of it is selected and tracked |
| A reflector site (Reflectors tab) | On the ground 15 km from the site, side-on to its mean beam, looking at the air 1.5 km above it |

## Upcoming

### The next launches

**NEXT LAUNCHES** lists the next five lift-offs over the coming two days. Each card shows:

- tags: **CREWED** (a crew flight), **CARGO** (a supply flight to a station), **TWILIGHT** (lift-off with the Sun
  5 to 10 degrees below the pad's horizon), **BUILD-OUT** (a first fill of an empty plane during the
  [deployment era](#the-deployment-era));
- the vehicle, the program and the number of satellites (for a crew flight: the spacecraft, the station and the
  number of crew);
- the pad, the date and time in UTC and the Sun's elevation at the pad;
- the countdown (`T- 3d 04h`, `T- 12m 03s`, `T- 42 s`) and **Watch**.

When there is nothing to list, the card says why: launches are off (Settings → Launches), none fall in the next two
weeks, or launches have stood down at the Sun's Fury.

### Pinned launches

Under the list, whatever their order, two launches are always shown:

| Section | What it holds |
|---|---|
| NEXT TWILIGHT LAUNCH (JELLYFISH) | The next lift-off within a week with the Sun 5 to 10 degrees below the pad. The exhaust high up is then sunlit while the ground below is already dark, and spreads into a glowing bell. With the Sun lower than that, the bell stays in the Earth's shadow |
| NEXT CREWED LAUNCH | The next crew flight to any station |

The [Sun's Fury](sky-events.md) countdown and Watch live on the **Sky events** window (`K`).

## Ongoing

The Ongoing tab lists what is happening now, in sections, in this order. Each row has a **Watch** (see
[above](#watch-one-button-for-every-row)).

| Section | Rows |
|---|---|
| CREW TRANSFERS | Crew and cargo flights between lift-off and docking: their phase (ascent, phasing, approach, docking in ...) |
| CREWED STATIONS | Every station: altitude, and when the next crew flies (or that a new crew is on its way) |
| SATELLITE LAUNCHES | Rockets in flight: phase (first stage, upper stage, parking orbit, deployment) |
| SATELLITE OPERATIONS | Per program, the trains of new satellites climbing to their slots (count, progress, next arrival) and the retired satellites coming down (next re-entry) |
| BUILD-OUT (DEPLOYMENT ERA) | Deployment era only, last. A summary line, *n of N constellations complete*, with **Show** / **Hide**, then one row per constellation: satellites in place out of the target, the share, launches a day, the date it completes (or completed), with a progress bar. The rows start hidden once every constellation is complete |

A station that has been destroyed or has re-entered (after a breakup in the [Sun's Fury](../simulation/kessler.md) or
one you caused) reads *Destroyed* or *Re-entered* with the date and "no more crew flights", and its Watch is
disabled. A station that has not been launched yet in the deployment era reads *Not launched yet*.

To step through a flight's events, use the [mission milestones](#mission-milestones) of the object you are riding
along with.

## Kessler: the debris tracker

The third tab follows the debris cascade of the Sun's Fury.

- **THE SUN'S FURY**: before the storm, its countdown and three tiles (working satellites, the arrival time, the
  current geomagnetic Kp index); after it, **DAY n**, and how far the cascade has been computed.
- **Counts**, as large tiles: collisions, catastrophic collisions, pieces of a metre and more, fragments of 10 cm and
  more made, dead satellites tumbling, satellites destroyed, satellites re-entered, and satellites still working.
- **DEBRIS SHELLS**: a small globe seen from the equator, with the orbital shells drawn round it like a polar plot:
  distance from the Earth is altitude (exaggerated 1.6 times), the angle is latitude. Blue marks where the working
  satellites fly; the heat colours show the chance a year that a 10 m² satellite there is hit by a tracked object (a
  dead satellite or a piece of a metre or more). Numbered markers show the eight latest significant breakups, your
  position is a cyan dot, and you can drag the globe to turn it. A line names the worst shell.
- **COLLISIONS PER DAY SINCE THE CME**: a plot of all collisions (orange) and the catastrophic ones (red), with the
  peak. Over a long time the bins widen to several days.
- **LATEST BREAKUPS**: the same numbered breakups listed with their kind (yours are marked), the objects involved,
  when and where, the impact speed for a collision, how many satellites the debris of a breakup of yours has hit so
  far, and **Watch**.

With the scenario off, the tab says so and offers **Open the settings**.

## Reflectors: lit sites worldwide

The fourth tab lists every site Reflect Orbital mirrors are beaming sunlight at worldwide at the current moment,
busiest first. A header reports how many live mirrors are beaming and at how many sites; each row shows the site's
kind (`SOLAR`, `FARMLAND` or `POLAR TOWN`), name, count of sunlit mirrors aimed at it, mean beam compass azimuth and
elevation seen from the site, the Sun's elevation there, and **Watch**. The counts come from a full-Earth GPU
census (`sat_orbit.comp` with `-DSAT_CENSUS`) that runs while the tab is open.

## Mitigation Lab

The fifth tab is a workbench for the two constellations that change the sky most: the **SpaceX Starmind** orbital
data centres and the **Reflect Orbital** mirrors. A switcher at the top chooses between them. Each side has a strip
of live numbers for your sky, two views of one spacecraft, a row of presets and the sliders the presets set. Every
change applies to the whole constellation at once, in the sky and in the numbers. A **SPECULATIVE MODEL** banner
says what is assumed: SpaceX has not committed to optical mitigations for Starmind, and for Reflect Orbital the 55 m
mirror and the first shells, at 600 to 625 km, follow published plans, the 50 000 mirrors in three altitude bands are a
guess, and the elevation cutoff, lock window and slew rate are explored here. What the attitude levers do physically is on [Attitude](../simulation/attitude.md), and the mirrors'
targeting is on [Reflectors](../simulation/reflectors.md).

The two views sit side by side: a labelled 2D schematic of the geometry the sliders change, and a 3D view of a real
member of the constellation as it flies now (drag to orbit; chips for a three-quarter, a side and a nadir angle).

### Starmind

| Tile | What it counts |
|---|---|
| **Naked-Eye (<6)** | Starmind satellites brighter than magnitude 6 and more than 20 deg up from where you stand, split between the Sun-synchronous ring and the 30 deg shells |
| **IAU Limit (<7)** | Those brighter than magnitude 7 (the IAU's dark-sky threshold) and more than 20 deg up, with the number sunlit |
| **Brightest** | The V magnitude of the brightest one above the horizon, and the Sun-synchronous ring's median |
| **Fleet Power** | The fleet's solar power as a share of arrays facing the Sun, with the GW delivered and the GW given up. Tilting an array away from the Sun costs the cosine of the tilt |

The schematic is a side profile of the selected shell (*SSO X-RING* or *30 DEG SHELL*) showing the bus **Pitch**, the
array **Tilt** and the **Floor** (the arrays' built-in minimum: 20 deg on the ring, 45 deg on the 30 deg shells),
and whether the array's glint clears the Earth's limb (*GLINT: LIMB CLEAR*) or
lands on the ground (*GLINT -> EARTH*). Under the 3D view, **Lobe Map** opens the Lobe Explorer's brightness map for
the previewed satellite and **Go To** flies the camera alongside it.

**FLEET SCENARIO PRESETS** set the whole configuration in one click:

| Preset | Mitigation | Bus pitch (both shells) | Array tilt, SSO ring | Array tilt, 30 deg shells |
|---|---|---|---|---|
| Unmitigated | off | 0 deg | 0 deg | 0 deg |
| Balanced (Default) | on | 12 deg | 15 deg | 15 deg |
| Aggressive Dark | on | 22 deg | 30 deg | 15 deg |
| Max Tilt (40 deg) | on | 30 deg | 40 deg | 15 deg |

**SHELL PROFILE & ATTITUDE LEVERS** hold the same values one by one. **Editing: SSO X-Ring** / **Editing: 30 deg
Shells** chooses the shell whose two sliders are shown, and **Sync Both** copies that shell's pitch and tilt to the
other (the 30 deg shells' tilt stays capped at 15 deg). Two more buttons, **SSO X-Ring: ON / OFF** and **30 deg
Shells: ON / OFF**, show or hide each shell in the sky. The sliders and Sync Both are disabled while **Brightness
Mitigation** is off.

| UI label | `settings.json` key | Default | Range |
|---|---|---|---|
| Brightness Mitigation (V3 film + dark backsheet, both shells) | `photometry.brightness_mitigation` | on | on, off |
| SSO Bus Pitch | `photometry.starmind_bus_pitch_deg` | 12 deg | 0 to 40 deg |
| SSO Array Tilt | `photometry.starmind_array_tilt_sso_deg` | 15 deg | 0 to 40 deg |
| 30d Bus Pitch | `photometry.starmind_bus_pitch_30_deg` | 12 deg | 0 to 40 deg |
| 30d Array Tilt (max 15) | `photometry.starmind_array_tilt_30_deg` | 15 deg | 0 to 15 deg |

A new settings file flies the mitigated design with the pitch and tilt defaults above. With the switch off (or the
*Unmitigated* preset) the satellites fly the published design and the four values have no effect.

**FLEET POWER & ATTITUDE BREAKDOWN** lists the active fleet (with the count in each shell), each shell's pitch, tilt,
floor and power share, the **Global Floor Override** (the *flare mitigation tilt* of Settings → Photometry; a preset
sets it to 0 so each shell's own tilt applies) and the **Tilt Power Cost** in GW against the fleet's peak.

### Reflect Orbital

| Tile | What it counts |
|---|---|
| **Beaming Now** | Mirrors beaming at a site at this moment, with the share of the fleet |
| **Sites Lit** | Sites receiving a beam worldwide, with the estimated power delivered |
| **Overhead (<6)** | Mirrors brighter than magnitude 6 and more than 20 deg up from where you stand, with the number of glints brighter than magnitude 0 |
| **Brightest** | The V magnitude of the brightest mirror in your sky, with the number of beams active near you |

The schematic is an **ORBITAL BEAM PROFILE**: a mirror's pass over a site with the minimum elevation (**Min El**),
the lock window (**Lock**) and the slew rate (**Slew**). Under the 3D view, **Refresh Mirror** picks the mirror
highest in your sky, **Lobe Map** opens its brightness map, and **Watch Lit Site** stands you near the brightest lit
site.

**OPERATIONAL PRESETS**:

| Preset | Min beam elevation | Target lock window | Mirror max slew rate | Effect |
|---|---|---|---|---|
| Baseline (Default) | 20 deg | 45 s | 0.75 deg/s | The default model |
| High-Yield Grazing | 10 deg | 90 s | 1.50 deg/s | Longer passes and more lit sites, with beams low over the horizon |
| Low-Impact Cutoff | 40 deg | 30 s | 0.75 deg/s | Tighter ground spots and less grazing light, with fewer sites lit at once |
| Slow Sail Slew | 20 deg | 60 s | 0.25 deg/s | Slower retargeting and a lower duty cycle |

**MIRROR & BEAM LEVERS**:

| UI label | `settings.json` key | Default | Range |
|---|---|---|---|
| Reflect Orbital Constellation | the Show switches of its four entries (Constellations tab) | on | on, off |
| Volumetric Beam Shafts | the same setting as Settings → Display → **Beam pointing rays** | on | on, off |
| Min Beam Elevation | `clouds.reflector_min_elev_deg` | 20 deg | 0 to 60 deg |
| Target Lock Window | `clouds.reflector_lock_window_s` | 60 s | 10 to 300 s |
| Mirror Max Slew Rate | `clouds.mirror_max_rate_deg_per_sec` | 0.25 deg/s | 0.05 to 3.00 deg/s |
| Matte black booms (all Reflect mirrors) | `photometry.reflect_matte_booms` | off | on, off |

The last switch paints the booms of every mirror black instead of bare aluminium, which dims a mirror seen away from its
beam. It is also in Settings → Constellations, and no preset changes it.

**MIRROR & SITE DETAILS** lists the mirror's geometry (a 55 m sail), the brightest site worldwide with its mirror
count, the beams and ground spots active near you, the current elevation, slew and lock values, and the reflected
power worldwide.

## Settings: the Launches tab

Settings → **Launches** (under SKY, after Constellations) holds every setting for launches and the Sun's Fury, in four
sections, graphics first. A button at its top opens the Missions window, and the Constellations tab keeps a
**Launches** button that leads here.

### GRAPHICS: ROCKETS AND EXHAUST

| UI label | `settings.json` key | Default | Effect |
|---|---|---|---|
| Launch site graphics | `launches.pad_graphics` | on | The pads on the ground: graded concrete, flame trenches, towers, landing zones, their lights at night; no city lights within about 3 km |
| Plume opacity (x) | `launches.plume_gain` | 0.23 (0 to 5) | How thick the exhaust trails and the high bells are |
| Plume brightness (x) | `launches.plume_brightness` | 0.25 (0 to 5) | How much light the exhaust scatters |
| Plume width (x) | `launches.plume_width` | 0.86 (0.25 to 4) | The width of the exhaust; the same exhaust, so a wider plume is thinner |
| Plume billows (x) | `launches.plume_billows` | 0.99 (0 to 3) | The contrast of the exhaust's billows |
| Plume growth (x) | `launches.plume_growth` | 0.43 (0 to 5) | How fast the exhaust spreads as it mixes with the air. Changing it rebuilds the plumes in view (a short pause) |
| Ground clouds (x) | `launches.ground_cloud_gain` | 1 (0 to 5) | The steam cloud at lift-off and the dust or spray at a landing |
| Flame brightness (x) | `launches.rocket_gain` | 1 (0 to 10) | The rockets' flames |
| Rocket light on clouds (x) | `launches.engine_light_gain` | 0.905 (0 to 10) | At night the engines light the clouds, haze, exhaust and ground around them |

**Reset exhaust to defaults** puts all exhaust and jellyfish-streak sliders back to these tuned defaults.

### GRAPHICS: DEBRIS AND RE-ENTRIES

**Dust cloud brightness**, **Fireball material colours** and **Small re-entry brightness**: see
[The Sun's Fury](features.md#the-suns-fury) on the features page.

### LAUNCHES

| UI label | `settings.json` key | Default | Effect |
|---|---|---|---|
| Launches and retirements | `launches.enabled` | on | Every constellation is kept flying by launches; the satellites they replace deorbit and re-enter |
| Deployment era (2019-2040) | `launches.deployment_era` | on | The constellations are built up by launches up to 2040 (Starlink from 2019, Starmind from 2027 to 2040). Off: the full 2040 roster at every date |
| Satellite design life | `launches.life_scale` | x1 | x0.5, x1, x2, x4 of each program's design life (5 to 7 years). Shorter means more launches and re-entries. Changing it reshuffles the schedule |
| After the Sun's Fury | `launches.after_storm` | Stand down | Stand down: no launches from the storm on. Resume: launches return three weeks after it |

Four buttons follow the same Watch rule as the Missions window:

| Button | Where it takes you |
|---|---|
| Watch the next launch | The next lift-off, 5 s before, from beside the pad |
| Watch a twilight launch | The next lift-off within a week with the Sun 5 to 10 degrees below the pad, 5 s before, from 12 km |
| Watch a Starship catch | The next ship coming home to its tower, in its flip and landing burn 25 s before the catch, 2.5 km from the pad; the ship is selected and tracked |
| Watch a retired satellite re-enter | The next retiree burning up over a dark sky within 48 h, in mid-glow, from beside its track |

Under them, live counts: the next launch, launches in the next 24 h, satellites in trains climbing, and retired
satellites deorbiting.

### THE SUN'S FURY

The scenario, its collision settings, **Watch the next re-entry**, **Open the Kessler tracker** and **Undo my
breakups**; see [The Sun's Fury](features.md#the-suns-fury) on the features page.

### The deployment era

With **Deployment era** on, each constellation is filled by launches from its program's start date (Starlink from
2019, Starmind from August 2027 to November 2040) to its size in 2040. Before that <!-- history-ok --> a constellation has only the satellites launched so far: the others are not
drawn, cannot be selected or broken up, and take no part in the debris cascade. Stations appear on their launch
dates and are built module by module, launch sites come online on their own dates, and the pads show the towers they
had at the time. The 2020 benchmark shells are left out of this sky; **In the deployment era** under BENCHMARK SHELLS
(2020) in the Constellations tab (`launches.era_benchmark_shells`, default off) brings them back.

## Mission milestones

Every launch object carries a timeline of the events of its flight, and you can jump between them. A **launch
object** is anything a launch made: a rocket on its pad or in flight, its booster, a satellite in a train climbing to
its slot, a retired satellite deorbiting, and a satellite in operations (through the launch that put it there).

The milestones are, depending on the object:

- **the rocket**: lift-off, max-Q, MECO and stage separation, fairing separation, SECO (the parking orbit),
  deployment begins and last satellite released, the upper stage's deorbit burn and its re-entry; for Starship's
  ship the entry interface, the belly-flop descent, the flip and landing burn, and the catch by the tower (or a
  splashdown); for a crew or cargo flight the phasing burns, the approach and docking, and later undocking, the
  deorbit burn, entry and splashdown or landing;
- **the booster**: its burns after separation (boostback, entry, landing) and its catch, landing or arrival on a
  droneship;
- **a train member**: its release, the start of raising and its arrival in its slot;
- **a retiree**: the start of its deorbit and its re-entry;
- **a satellite in operations**: the launch that put it in its slot, and when its replacement arrives.

### Skipping

A skip moves the clock to a little before the milestone (10 s, less where milestones crowd together), sets time to
1x and keeps a paused clock paused. The selection and Go to stay on the same object at the new time: the rocket, its
booster, a train member, a retiree. A satellite still in its train before the jump is followed into its slot after
it, and the reverse. While following, the camera keeps its offset and view relative to the object across the skip.

| Control | Action |
|---|---|
| `]` | Next mission milestone (key binding "Next Mission Milestone") |
| `[` | Previous mission milestone ("Previous Mission Milestone") |
| Follow bar: `<` and **Next: ... >** | While following a launch object, the previous and next milestone; the button names the next one |
| Info window, MISSION section | **< Previous**, **Next: ... >**, and a **Skip** (ahead) or **Back** button on every milestone row |

The keys act on the object you are following, or else on the selection. With neither, a notice says to select a
rocket, a train or a satellite first. Both keys can be rebound in Settings → Controls.

### The MISSION section in the Info window

For a launch object, the [satellite window](features.md#the-satellite-window-and-the-3d-view) has a **MISSION**
section right after STATUS, open by default:

- the mission's name, on its own line, and the object (for example the booster, or a member of the train);
- facts: what it is doing now, the climb's progress and arrival, its re-entry; for a satellite in operations, its
  time in its slot, the share of its design life used and when its replacement arrives (or that none is scheduled,
  because launches stand down at the Sun's Fury);
- a progress bar through the milestone list, with the count of milestones passed: each milestone is an equal step,
  and between two milestones the bar moves on in proportion to the time, so the bar and the count agree;
- **< Previous** and **Next: ... >**;
- the milestones, each with its time as T+ from lift-off (for a satellite in operations: "in ..." or "... ago") and
  in UTC. The last one passed is highlighted and marked `>`.

## Where in the code

- `src/simulations/SatelliteSimMissions.cpp`: the window (`buildMissionsWindow()`), the cached rows
  (`missionsRefresh()`), the Sun's Fury card and its Watch (`missionsGoToFury()`), the Ongoing Watches
  (`missionsOngoingAct()`).
- `src/simulations/SatelliteSimKesslerTracker.cpp`: the Kessler tab (`buildKesslerTrackerTab()`), its globe and the
  breakups' Watch (`kesslerWatchEvent()`).
- `src/simulations/SatelliteSimReflectorSites.cpp`: the Reflectors tab (`buildReflectorSitesTab()`,
  `reflectorSiteWatch()`).
- `src/simulations/SatelliteSimMitigationLab.cpp`: the Mitigation Lab tab (`buildMitigationLabTab()`), its presets
  (`kStarmindPresets`, `kReflectPresets`) and its numbers for the harness (`mitigationLabJson()`).
- `src/simulations/SatelliteSimLaunches.cpp`: the schedule queries behind the rows (`launchUpcoming()`), the launch
  Watch (`launchWatchKey()`), the retiree Watch (`launchGoToNextReentry()`), the catch (`launchWatchCatch()`), the
  Launches tab's sections (`buildLaunchGraphicsSection()`, `buildLaunchSettingsSection()`), the milestones
  (`missionBatchMilestones()`, `missionSubjectOfIndex()`) and the skips (`missionJump()`, `missionJumpNow()`,
  `missionAttachAt()`).
- `src/simulations/SatelliteSimUI.cpp`: the Launches tab (`buildSettingsLaunchesTab()`), the MISSION section
  (`buildMissionTimeline()`) and the follow bar (`buildFollowHud()`).
- `src/simulations/SatelliteSimKessler.cpp`: THE SUN'S FURY settings and its graphics (`buildKesslerSettingsSection()`,
  `buildKesslerGraphicsSection()`).
