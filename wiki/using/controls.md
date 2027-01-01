# Controls

This page lists every control with its default binding, explains how movement speed adapts to your height, and
covers rebinding, follow mode and typing values into the settings. What the buttons in the interface do is on
[Features tour](features.md). Touch controls and the
gyroscope are on [In a browser and on a phone](browser.md#touch).

Most controls can be rebound in Settings → **Controls**. The movement keys **W A S D** cannot; they are fixed.

## Keyboard and mouse

The mouse looks around in two modes, switched with **Tab** (or right-click to exit FPS mode; opening a window or
editing text also switches to menu mode):

- **FPS mode** (on at start): moving the mouse looks directly with the cursor hidden and captured.
- **Menu mode**: the cursor is free to click buttons and windows; hold the right mouse button and drag to look
  around.

### Looking and zooming

| Input | Action |
|---|---|
| Mouse move (FPS mode) / Right mouse button, drag (menu mode) | Look around |
| `Z` / `C` (held) | Roll left / right (45 deg/s; ×2 with boost, ×0.25 in fine mode), when the horizon is free |
| Scroll wheel | Zoom (changes the field of view) |
| `=` / `-` (held) | Zoom in / out |
| `0` | Reset the zoom |
| Left Alt, while dragging with the right button | Toggle **Cinematic Pan**: impulse drift capped at 90 deg/s |

In **Cinematic mode** (the **Movement** popup on the bottom-right bar), dragging with the right mouse button steers
smoothly (smoothed over 0.12 s, up to 360 deg/s) and coasts on release (up to 45 deg/s, with no drag, until you
steer against it or hold the right button at rest for ~0.3 s); `W A S D`, `Q` / `E` and scroll zoom also ease in
smoothly.

### Moving

| Input | Action |
|---|---|
| `W` `A` `S` `D` | Fly forward, left, back, right in 3D along the camera's view direction (look up to climb, look down to descend; slides along the ground at the floor) |
| `Q` (held) | Climb (pure vertical up) |
| `E` (held) | Descend (pure vertical down, never below the ground) |
| `X` | Reset elevation (back down to the ground) |
| Left Shift (held) | Move fast (boost) |
| Left Ctrl | Toggle fine (slow) movement. Pressing boost switches fine mode off |

### Time

| Input | Action |
|---|---|
| Space | Pause / resume |
| `,` | Slower |
| `.` | Faster |
| `R` | Reverse the direction of time |

Time runs at one of nine speeds: 1x, 10x, 1 minute, 5 minutes, 1 hour, 1 day, 1 week, 1 month and 1 year per
second.

### Selecting, pictures, windows and the rest

| Input | Action |
|---|---|
| Left click | In FPS mode, pick at the screen centre crosshair; in menu mode, select the satellite, rocket, fireball, comet, Moon-base glint, the Moon, planet or star under the cursor (planets win over satellites; Galilean moons pick when clear of Jupiter; a satellite drawn on the Moon's disc wins over the Moon) |
| `I` | Open or close the selected object's **Info** window |
| `G` | **Go to** the selected object, or leave Go to and stay where the camera is (**Stay here**) |
| `H` | **Go to: Return** (return to the followed object's default view, or follow the last object again) |
| `T` | **Track** on / off (during Go to, changes what the camera is [aimed at](#aiming-during-go-to)) |
| `F` | Open or close [Photo mode](photo-mode.md): the camera and telescope simulator |
| F12 | Screenshot, without the interface (unless *Screenshots include the UI* is on) |
| F10 | Screenshot with the interface |
| F8 | HQ photo: a supersampled, settled picture (see [Features](features.md#pictures)) |
| F9 | Save a shot into the active issue report (see [Reporting a problem](features.md#reporting-a-problem)) |
| F7 | Start a new issue report with a shot of the current view |
| F6 | Start / stop recording a video (see [Videos](features.md#videos)) |
| F5 | Start / stop recording a video of every drawn frame: the app runs in slow motion, the video plays at full speed, with no sound (see [Videos](features.md#videos)) |
| `M` | Open or close the [Missions](missions.md) window |
| `N` | Open or close the [Weather](weather.md) window |
| `K` | Open or close the [Sky events](sky-events.md) window |
| `]` / `[` | Skip to the next / previous [mission milestone](missions.md#mission-milestones) of the followed or selected launch object |
| Tab | **Toggle Cursor**: switch between FPS look mode and menu cursor mode |
| `U` | **Toggle UI**: hide / show the interface |
| F11 | Fullscreen / windowed (fixed key, works during the intro) |
| Esc | Quit. While a cinematic plays or exports, Esc stops it instead; while a text field is being edited, Esc cancels the edit; while a key or button rebind is waiting, Esc cancels it; while the issue note bar is open, Esc closes it; while photo mode shows a frame, Esc puts the frame away |
| `` ` `` | Developer console (see [Automation harness](../development/harness.md)) |

**Scrolling over the position readout.** Hover the latitude, longitude or altitude at the bottom right and scroll
to change it: 5 degrees per notch for latitude and longitude, 5% of the altitude (at least 10 m) per notch for
altitude. Hold the boost key for five times the step, or the fine key for a fifth of it. Clicking one of them, or
the clock at the bottom left, lets you type a value instead (see [Typing values](#typing-values)). Clicking the
**Look up** magnifier button beside them lets you jump directly to any city, reflector site or launch site by name.

## Gamepad

Any controller that GLFW recognises as a gamepad works (Xbox and PlayStation layouts and most others). Names below use the Xbox layout.

| Control | Action |
|---|---|
| Left stick | Move (adds to `W A S D`) |
| Right stick | Look |
| Right trigger | Climb (pressure sets the speed) |
| Left trigger | Descend |
| A | Select the object nearest the centre; with a selection, press the focused selection button |
| B | Back (see below) |
| X | Pause / resume |
| Y | Reverse time |
| D-pad up / down | Faster / slower |
| D-pad left / right | With a satellite selected, move the focus over its buttons |
| LB / RB | Zoom out / in |
| Right stick click | Reset the zoom |
| Left stick click (held) | Move fast (boost) |
| View (Back) | Hide / show the interface |
| Menu (Start) | Virtual cursor on / off |

**Selection buttons.** With a satellite selected, D-pad left and right move a highlight ring over its buttons
(Info, Go to, Trace pass, Track) and **A** presses the highlighted one, exactly as a click would. A hint line under
the panel shows which is focused. The ring is shown only while the gamepad was the last thing you used.

**B goes back one layer**: it closes the satellite's info window, 3D view or trace window first, then ends Go to,
then releases Track, then clears the selection.

**Virtual cursor.** Menu (Start) turns on a cursor driven by the right stick while keeping FPS mode available for
the left stick and triggers. With the virtual cursor active, **A** clicks and selects where the cursor points;
without it, **A** selects at the screen centre.

**Intro.** During the intro, Menu (Start) skips it.

**Inverting the look axes.** Settings → Controls → *Invert look* has separate switches for the mouse and
the controller, horizontal and vertical.

## Movement speed, horizon auto-level and HUD popups

Near the ground, flying speed is proportional to your height above the ground, so you can approach a cloud, a
ridge or a satellite mesh without overshooting it, and still cross a continent or orbit quickly from high altitude.

| Mode | Forward / sideways speed (`W A S D`) | Vertical speed (`Q`/`E`) |
|---|---|---|
| Normal | *k* × height above ground per second (at least 3 m/s, uncapped) | *k* × (10 m/s + 0.5 × height above ground) |
| Boost | 6.25 × normal | 10 × normal |
| Fine | 1/16 × normal | 0.1 × normal |

*k* is **Move speed (x height per s)** in Settings → Controls (default 1, range 0.05 to 5). A frame's step toward
the Earth covers at most half the height above the ground, so dives from orbit slow smoothly near the surface. You
can climb to 100 000 km above sea level; `X` puts you back on the ground.

**Horizon auto-level.** Below the **Auto-level up to (km)** threshold (Settings → Controls, default 1000 km),
when **Auto-level the horizon** is on, the camera yaws about local up, pitch stops at ±89 deg and any roll eases
back to level over ~0.3 s. Above that height, or with auto-level off, the camera turns freely about its own axes
with no pitch limit and `Z` / `C` roll it.

| Setting | `settings.json` key | Default |
|---|---|---|
| Move speed (x height per s) | `camera.move_speed_per_height` | 1 |
| Auto-level the horizon | `camera.auto_level` | on |
| Auto-level up to (km) | `camera.auto_level_km` | 1000 (10 to 2000) |
| Invert mouse X / Y | `controls.invert_mouse_x` / `invert_mouse_y` | off |
| Invert controller X / Y | `controls.invert_pad_x` / `invert_pad_y` | off |

### Movement and View popups

Two buttons beside the altitude readout on the bottom-right bar open compact popups over the HUD. An unpinned popup
closes on any click outside it; clicking its pin icon (top right) keeps it open and lets you drag it by its title,
saving its position across launches.

- **Movement**: **Reference frame** (**Earth**, or **Stars** for inertial lock—holds the view fixed relative to the
  stars and, above 100 km, holds the eye in space so the Earth rotates beneath, with `W A S D` flying in the
  camera's frame and `Q` / `E` changing altitude at the same speed as Earth-frame flight), **Cinematic mode**, and
  **Altitude gauge** (**MSL** / **AGL**).
- **View**: **Exposure** (a -3 to +3 stop offset with Reset), **Coronagraph** (hides the Sun's disc, glare and bloom
  from anywhere, star-locked or not), and **Precipitation** (rain and snow particles around the camera).

## Follow mode (Go to)

**Go to**, in a selected object's panel or its satellite window (and a **Watch** on a flight, station or train in the
Missions window), flies the camera out
to it and keeps it there, riding along (only for objects with a [geometry model](../modding/satellite-models.md):
modelled satellites, rockets and debris pieces). From the ground the flight takes 0.8 to 2.5 s and arrives on the
line from your ground position to the object, so you see the same side of it, and the same flare, that you saw from
below. When you are already following something, Go to on another object flies straight from where the camera is,
keeping the camera's direction and closing the distance, so it does not pass through the new object. The last hundred
kilometres close by a constant ratio, so the object grows at a steady rate. For one below your horizon the camera lands
behind and above it. Any movement
key during the flight skips to its end.

While following:

- The observer **is the camera**: the selection panel's magnitude, the Info window's sky position and brightness,
  the 3D view's Observer preset and "highest in your sky" picks all describe what is seen from the camera. Only
  your last ground position is remembered for **Exit** and `settings.json`.
- `W A S D`, `Q` and `E` fly the camera where you look, as free flight does. `W` and `S` move along the view
  direction, `A` and `D` to the camera's left and right, and `Q` and `E` up and down (along local up while the
  horizon auto-levels, along the camera's own up when it is free). With **Aim locked**, `W` and `S` move exactly
  along the line to the object, and a `W` step covers at most half the remaining distance, so holding `W` closes in
  without passing through it. The speed is 0.6 × the distance per second (0.5 m/s to 20 km/s), times 10 with boost
  or 0.1 in fine mode. Flying more than **100 km** from the followed object automatically ends Go to (the same as
  pressing **Stay here** / `G`).
- The camera never goes below the ground or the sea: at the ground it slides along it.
- A bar at the top of the screen shows the object, its distance and these buttons:

| Button | Key | What it does |
|---|---|---|
| **Aim locked** / **Aim free** / **Aim on selection** | `T` | What the camera points at; see [below](#aiming-during-go-to) |
| **Return** | `H` | Flies back to the default view of the object: behind it along its motion over the ground (for a slow rocket, its engine end) and above it |
| `<` and **Next: ... >** | `[` / `]` | For a launch object, the previous and next [mission milestone](missions.md#mission-milestones) |
| **Stay here** | `G` | Leaves Go to without flying home: you become a free observer exactly where the camera is, with its view and zoom. Paused, the object stays beside you; with time running it flies on |
| **Exit** | | Flies you back to where you were on the ground |

Pressing **Go to** again (it reads **Leave** in the satellite window), or B on a gamepad, also ends it.

**Following through a mission.** A followed rocket carries on through its flight: at staging the camera stays with
the upper stage, through its burn, coast, deployment and deorbit, and into its re-entry fireball or, for Starship's
ship, its return. A satellite in a train hands over to its slot in the constellation on arrival, and a retiring
satellite or a debris piece to its re-entry fireball. Through every milestone and hand-over (staging, a capsule's
separation, the ship's entry and descent, a catch or a landing) the camera keeps your offset and view relative to the
object: it glides across the hand-over's small jump with its view held in the object's frame, and the object keeps
its place on screen. For a rocket, ship, capsule or fireball the frame's forward direction turns smoothly toward the
direction of travel (at most 1.5 deg per sim second, or 20 deg per real second under time warp) instead of
snapping to it, and a reversal such as a booster's boostback keeps the side you were on. When nothing continues the
object, Go to ends where the camera is, with a notice.

**Following again.** For 30 seconds after you leave Go to, a chip at the top of the screen, **Go to** *name* **again**
(the name alone, without the object's status), follows the same object again, flying from where the camera is; the
`H` key does the same for the rest of the session. A rocket is carried along its mission to the present first, and a
visiting spacecraft (a Progress, a Dragon) that is still flying is followed again too; an object that has since ended
is reported gone. The chip disappears when time jumps by more than ten minutes.

As with any observer, only the latitude and longitude of a free observer are saved: after a restart you start on the
ground below.

**Track** is different: it leaves you where you are and only turns the camera to keep the object centred as it
crosses the sky. You can still walk with `W A S D` and zoom freely; mouse and stick look are ignored while it holds
the camera. Press **Track** again, select something else, or press **Go to** to release it.

### Aiming during Go to

The aim button names what the camera points at while it rides along. Changing the aim never moves the camera.

- **Aim locked**: the followed object stays centred while you move.
- **Aim free**: you look where you like. Looking around switches to this.
- **Aim on selection**: you ride with one object and watch another. Select something else, a satellite, the Moon or a
  Moon base, and press `T`; press `T` again to aim back at the object you follow.

With nothing else selected, `T` switches between locked and free.

## Rebinding

Settings → **Controls** → *Bindings* lists every rebindable action in three columns: the action, its keyboard key
and its gamepad button.

- **Rebind**, then press the new key. Esc cancels (it does not quit while a rebind is waiting).
- **Bind**, then press the new controller button. A button already held when you click is ignored until
  released. Esc cancels this too.

Climb and descend on the gamepad are the analog triggers and are not part of the button bindings; binding a button
to *Raise* or *Lower Elevation* adds it as a full-speed alternative. Bindings are saved in `settings.json`.

The rest of the Controls tab holds *Movement* (move speed and horizon auto-level), *Mouse* (FPS mode vs right-drag, wheel zoom and click to select), *Invert look* (mouse and controller, each axis) and *Help*, whose **Controls overlay** switch opens a small window listing the current bindings, in keyboard or gamepad order depending on which you used last.

## Typing values

Every slider value in the settings, the Photometry rows, the volumes, the fields in the cinematics and bookmarks
windows, and the clock, latitude, longitude and altitude on screen can be typed. Click the value and it becomes a
text box. The formats the clock and the position fields accept are on
[Features tour](features.md#the-screen).

| Key | Action |
|---|---|
| Enter, Tab, or a click elsewhere | Apply |
| Esc | Cancel |
| Left / Right, Home / End | Move the cursor |
| Backspace / Delete | Delete |
| Ctrl+A, Ctrl+C, Ctrl+V | Select all, copy, paste |

A typed number is clamped to the slider's range; a clock, position or altitude that does not parse shows an
amber notice and changes nothing. While a field has the keyboard, movement keys and Esc's quit are off, so you can
type `w` or `q` safely.

## Where in the code

- `src/simulations/SatelliteSim.cpp`: the `keybindings` table in `init()`, `dispatchKeyAction()`, `onKey()`,
  `pollGamepad()`, `padContextButton()`, ground movement in `recordCompute()`; follow mode in `startFollow()`,
  `updateFollow()`, `stopFollowHere()` and `followReturn()`.
- `src/simulations/SatelliteSimCamera.cpp`: the double-precision camera rig (`camEyeDir`, `camFwd`, `camUp`) and
  horizon auto-level.
- `src/simulations/SatelliteSimFps.cpp`: FPS mouse mode vs menu cursor mode.
- `src/simulations/SatelliteSimHudPopups.cpp`: the Movement and View HUD popups.
- `src/simulations/SatelliteSimInertial.cpp`: Stars reference frame and cinematic look mode.
- `src/simulations/SatelliteSimHints.cpp`: first-run and contextual hints.
- `src/simulations/SatelliteSim.h`: the `KB` enum.
- `src/simulations/SatelliteSimUI.cpp`: the Controls tab (`buildSettingsControlsTab()`), the follow bar
  (`buildFollowHud()`), mouse look and picking in `buildUI()`, the text fields (`textField()`, `numberField()`, `inlineTextField()`, `textEditKey()`).
- `src/simulations/SatelliteSimPhotoWindow.cpp`: the Photo Mode key's `photoWindowToggle()` and photo mode's Esc
  (`photoBackToSky()`).
- `src/simulations/SatelliteSimVideo.cpp`: `videoToggle()` for F6 and F5.
- `src/App.cpp`: the Esc-to-quit handler.
- The plumbing behind all of this is on [Controls and settings plumbing](../development/controls-and-settings.md).
