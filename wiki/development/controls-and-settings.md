# Controls and settings plumbing

How input bindings, the gamepad, `settings.json`, the settings window (its tabs, its UI kit and its sliders) and
the graphics presets are wired, and the checklists for adding a control or a setting. The player-facing control list is on
[Controls](../using/controls.md); the presets as a player sees them are on
[Graphics settings](../using/graphics-settings.md).

## Key bindings

Every rebindable action is one entry in the `keybindings` vector (`SatelliteSim.h`), indexed by the `KB` enum.
The Controls tab, the rebinding UI, hover state, key-name display and persistence are all driven from that
vector, so a new entry needs no UI code.

```cpp
struct KeyBinding {
    const char *action;   // display name, also the key in settings.json
    int key;              // GLFW_KEY_*
    int gpButton = -1;    // GLFW_GAMEPAD_BUTTON_*, -1 = none
    bool held = false;    // true = polled every frame, false = an event (pressed once)
    bool listening = false;     // waiting for a new key
    bool listeningPad = false;  // waiting for a new pad button
};
```

The default table is initialised in `SatelliteSim::init()`:

| Index | Action | Key | Pad | Kind |
|---|---|---|---|---|
| `KB_TOGGLE_UI` | Toggle UI | `U` | View (Back) | event |
| `KB_PAUSE` | Pause/Resume | `Space` | X | event |
| `KB_SLOWER` | Slow Down | `,` | D-pad down | event |
| `KB_FASTER` | Speed Up | `.` | D-pad up | event |
| `KB_REVERSE` | Reverse Time | `R` | Y | event |
| `KB_MOVE_BOOST` | Move Fast | `Left Shift` | left stick click | held |
| `KB_MOVE_FINE` | Move Fine | `Left Ctrl` | none | event (toggles fine movement) |
| `KB_CINEMATIC` | Cinematic Pan | `Left Alt` | none | event (toggles camera drift while panning) |
| `KB_RAISE_ELEV` | Raise Elevation | `Q` | right trigger (analog) | held |
| `KB_LOWER_ELEV` | Lower Elevation | `E` | left trigger (analog) | held |
| `KB_RESET_ELEV` | Reset Elevation | `X` | none | event |
| `KB_ZOOM_IN` | Zoom In | `=` | right bumper | held |
| `KB_ZOOM_OUT` | Zoom Out | `-` | left bumper | held |
| `KB_ZOOM_RESET` | Reset Zoom | `0` | right stick click | event |
| `KB_SELECT_SAT` | Select Satellite | none | A | event (centre pick; mouse left click selects) |
| `KB_SCREENSHOT` | Screenshot | `F12` | none | event |
| `KB_TOGGLE_CURSOR` | Toggle Cursor | `Tab` | Start (Menu) | event (FPS mode on keyboard; virtual cursor on gamepad) |
| `KB_PHOTO_MODE` | Photo Mode | `F` | none | event (opens or closes the Photo mode window, `photoWindowToggle()`) |
| `KB_SAVE_SNAPSHOT` | Save Snapshot | `F9` | none | event (a shot into the active issue report) |
| `KB_PHOTO` | HQ Photo | `F8` | none | event |
| `KB_REPORT_NEW` | New Issue Snapshot | `F7` | none | event (a shot that starts a new issue) |
| `KB_SCREENSHOT_UI` | Screenshot with UI | `F10` | none | event |
| `KB_MISSIONS` | Missions | `M` | none | event (the Missions window) |
| `KB_FOLLOW_STAY` | Go To / Leave Here | `G` | none | event (with selection: Go to it; while following: leave Go to where camera is) |
| `KB_FOLLOW_RETURN` | Go To: Return | `H` | none | event (back to the followed object, or follow the last one again) |
| `KB_MILESTONE_NEXT` | Next Mission Milestone | `]` | none | event |
| `KB_MILESTONE_PREV` | Previous Mission Milestone | `[` | none | event |
| `KB_WEATHER` | Weather | `N` | none | event (the Weather window) |
| `KB_VIDEO` | Record Video | `F6` | none | event (start or stop a video recording) |
| `KB_SKY_EVENTS` | Sky Events | `K` | none | event (the Sky events window) |
| `KB_INFO` | Info Window | `I` | none | event (the selected satellite's Info window) |
| `KB_TRACK` | Track | `T` | none | event (toggle Track on/off; during Go to, switches the aim: `trackToggle()`) |
| `KB_ROLL_LEFT` | Roll Left | `Z` | none | held (roll left while the horizon is free) |
| `KB_ROLL_RIGHT` | Roll Right | `C` | none | held (roll right while the horizon is free) |
| `KB_VIDEO_FORCED` | Record Every Frame | `F5` | none | event (start or stop an every-frame video recording, `videoToggle(true)`) |

The table has 35 entries (`static_assert(KB_COUNT == 35)`).

Event actions are dispatched by `dispatchKeyAction()`, shared by `onKey()` (keyboard) and `pollGamepad()`
(gamepad edge detection), so the two input paths cannot drift apart. Held actions are polled each frame in
`recordCompute()` with `glfwGetKey(win, keybindings[KB_X].key)` and `gpHeld(KB_X)`. The triggers for raising
and lowering are read as analog values, not through the binding's button.

### Adding a control

1. Add `KB_NEWNAME` before `KB_COUNT` in the enum.
2. Add one line to the `keybindings` initializer in `init()`: `{"Display Name", GLFW_KEY_X, padButtonOr-1, held, false}`.
   The initializer must stay in enum order.
3. Bump the `static_assert(KB_COUNT == N)` right after it.
4. Wire the action: for an event, a `case KB_NEWNAME:` in `dispatchKeyAction()`; for a held action, a poll in
   `recordCompute()`.

The settings display, rebinding, hover arrays (sized by `KB_COUNT`), the key-name display
(`keyDisplayName()`) and persistence then work without further changes.

Bindings are saved under `controls.keybindings` as a list of `{action, key, gp_button}`, matched by action
name on load; action names stay in code (`SatelliteSim.cpp`) rather than the UI text table so saved bindings remain
stable. An action missing from the file keeps its default. A layout version (`kKeyLayoutVersion`, saved as
`controls.key_layout`, currently 4) handles one-time migrations of older defaults (dropping stale `T` on Select
Satellite and `Tab` on Toggle UI, preserving `"Leave Go To Here"` under `"Go To / Leave Here"`, moving Reset
Elevation from `Z` to `X`, and assigning `Tab` to Toggle Cursor and `U` to Toggle UI). One rename is handled by name
instead of by version: a saved binding whose action is `"Star Trails"` loads into `"Photo Mode"`, which sits in the
same slot of the table, so a player's key for that slot carries over.

While a row is listening (`listening` or `listeningPad`), `onKey()` consumes the next key before any dispatch: Esc
cancels either kind of rebind, any other key becomes the binding of a keyboard row. Esc quits the app only when
`capturesKeyboard()` is false, and that returns true while any row is listening (as it does for the console, a
focused text field, a playing cinematic and the issue note bar). It also returns true while photo mode shows a
frame (`photoFrameShown()`): `onKey()` then gives Esc to `photoBackToSky()`, which puts the frame away.

## The gamepad

`pollGamepad()` runs once per frame from `recordCompute()`. It finds a connected gamepad, edge-detects button
presses, handles pad rebinding, and fills the movement and look values from the sticks.

Before a press reaches the bindings, **`padContextButton()`** gets a chance to consume it. It gives buttons a
meaning that depends on what is on screen:

| State | Button | Meaning |
|---|---|---|
| a satellite is selected | D-pad left / right | move the focus ring over the selection panel's buttons (Info, Go to, Trace pass, Track) |
| a satellite is selected (FPS mode, popup button aimed) | A | press the selection popup button under the screen centre |
| a satellite is selected | A | press the focused selection button, through that button's own click path |
| any | B | go back one layer: close the 3D view, info or trace window, then leave Go to, then release Track, then clear the selection |

The focus ring and a hint line under the selection panel show only while the gamepad was the last input
device. The windows themselves are operated with the virtual cursor (Start toggles it while leaving FPS mode on),
which overrides the mouse for the UI pass (`Simulation::virtualCursor()`). With the virtual cursor visible in FPS
mode, A clicks at the virtual cursor rather than at the screen centre, so pad players can select satellites directly
under the cursor.

The default pad layout has a version number (`kPadLayoutVersion`, saved as `controls.pad_layout`, currently 2). When a
settings file's layout is older, its saved pad buttons are dropped once (keys are kept), so an old binding
does not collide with a button the new layout gives a context meaning.

The harness's `pad <button>` presses a button without a controller, through the same path.

## Mouse, FPS mode, and camera rig

**Camera rig (`SatelliteSimCamera.cpp`).** The canonical camera state is stored in double-precision Earth-fixed
(ECEF) unit vectors (`camEyeDir`, `camFwd`, `camUp`) plus height `obsHeightOffset`. `obsDir`, `obsFacing`, latitude/
longitude, `camera.azDeg`/`elDeg`/`rollDeg`, and the view matrix are derived copies published by `camSync()`. All
movement and turns go through the `cam*` setters; any unconverted write to a mirror copy is adopted by `camSync()` and
counted in `adopted_writes`. Building the view directly from look and up vectors avoids any zenith/nadir azimuth snap.

**Horizon auto-level.** Controlled by *Auto-level the horizon* (`camera.auto_level`, default on) and *Auto-level up
to (km)* (`camera.auto_level_km`, default 1000, range 10 to 2000). Below that altitude when enabled, mouse yaw turns
about local up, pitch stops at +/-89 deg, and roll eases back to level (`tau = 0.3 s`). Above it, or with auto-level
off, the camera rotates freely around its own axes with no pitch limit, and `Z`/`C` roll at 45 deg/s (x2 with boost,
x0.25 with fine movement).

**FPS mode and Menu mode (`SatelliteSimFps.cpp`).** *FPS mode* (`camera.fps_mode`, default on; `Tab` toggles) hides
and captures the OS cursor (using GLFW raw motion when supported) and steers the camera with mouse movement without
holding a button. A left click picks at the window centre (in window coordinates, shared with pad centre-pick) and
flashes a 12 px ring (0.9 s for a lone click, +1 s per subsequent click up to 5 s, then a 0.3 s fade). While a
selection popup (`SelSatPanel`) is drawn in FPS mode, the screen centre acts as its pointer (with a steady 4 px dot,
`kFpsDotDiamPx`, hidden in clean screenshots), while all other HUD elements remain inert: Info and Trace open their
windows (switching to menu mode), while Go to and Track stay in FPS mode. Right-clicking (which does not start a
drag), opening any window, showing the note bar, opening the console or a text field, or losing window focus exits to
Menu mode. *Mouse sensitivity* (Controls > MOUSE, `controls.mouse_sensitivity`, 0.1 to 4, default 1) scales the
0.12 deg/px look rate in both mouse modes (gamepad look is unaffected).

**Cinematic look mode.** In cinematic look mode (Movement popup), the mouse steers only while RMB is held: look rate
follows the mouse rate smoothed over 0.12 s (capped at 360 deg/s). On release, the camera coasts at the smoothed
rate capped at 45 deg/s (releases slower than 0.5 deg/s stop immediately); holding RMB with a stationary mouse stops
the coast in about 0.3 s. Capture changes and mode switches discard mouse deltas for two frames so cursor warps
never cause a sudden spin. Alt pan-drift (RMB + Alt) keeps its impulse model capped at 90 deg/s. All look rates are
per-second and frame-rate independent.

**Go to and observer.** While following an object in Go to, the camera *is* the observer for selection magnitudes, Info
window sky coordinates, the 3D view's "you" marker, and "highest in your sky" picks; only the last ground position is
kept for Exit/Return and `settings.json`. Player movement (WASD, Q/E, or gamepad) past 100 km (`kFollowLeaveM`) from
the target ends Go to at the camera's location. During Go to, `trackToggle()` (`T`, the selection panel's Track and the
ride chip) switches the aim between the selected object, when that is another one, and the followed object. With nothing
else selected it toggles the aim lock. The chip reads "Aim on selection", "Aim locked" or "Aim free".
Loading any recorded view (a bookmark, an issue shot, or a snapshot) clears the star lock.

**Track aims at the frame being drawn.** `buildUI()` runs before the clock advances, so an aim set there would point where
the satellite was a frame ago: 125 m behind in LEO at 1x. Track therefore sets the camera again after sim time has
advanced, at the satellite's double-precision direction. The tracked satellite stays within 0.4 px of the screen's
centre from frame to frame in a half-degree field. Above 100 km the eye the satellites are drawn from is in double precision
too, since float steps are about 0.5 m at those radii.

**Go to moves in free flight's basis.** `updateFollow()` steps the follow offset along the same three directions
free flight uses: W / S along `camFwd`, A / D along the camera's right (`camRightEcef()`, rolled with the camera),
Q / E along `camVertMoveDir()` (the local up while the horizon auto-levels, the camera's up when it is free). The
speed is `clamp(0.6 x distance, 0.5 m/s, 20 km/s)`, x10 with boost and x0.1 in fine mode. With the aim locked the
look is the line to the object, so forward is that line exactly, and a forward step is cut at half the remaining
distance: under about 0.8 m the 0.5 m/s floor would otherwise carry the camera through the object and flip the view.
The harness's `inertial move` feeds the same held input (`harnessMove_`), and movement is ignored while a text field
or the console has the keyboard and while a cinematic plays.

## `settings.json`

### Location and lifetime

`settings.json` lives in the user data folder: next to the executable when that directory is writable,
otherwise `%APPDATA%\SatLightSim` (Windows), `$XDG_DATA_HOME/SatLightSim` or `~/.local/share/SatLightSim`
(Linux), `~/Library/Application Support/SatLightSim` (macOS). It is read once during `init()` and written when
the settings window closes and when the app exits. With no file (a first run), every compiled-in default is
used and the graphics preset is seeded from the device ([First run and startup](#first-run-and-startup)).

The `SatLightSimFresh` build target never reads or writes the file, so every launch is a first run.

### One read path, one write path

| Function | Role |
|---|---|
| `loadSettings()` | reads the file, then calls `applySettingsJson(j, false)` |
| `applySettingsJson(j, isPatch)` | applies every key present; every field reads `member = section.value("key", member)`, so an absent key leaves the member unchanged |
| `buildSettingsJson()` | builds the whole object |
| `saveSettings()` | writes `buildSettingsJson()` |

Because every field is read as "the value in the file, else the current value", a partial object changes only
the keys it contains. The [harness](harness.md)'s `set section.key value` is exactly that: it builds a one-key
patch and calls `applySettingsJson(patch, true)`. A patch skips the schema check, does not re-arm the intro
and does not re-derive a preset unless it names the preset. The harness's `get` reads `buildSettingsJson()`.
`set` refuses a key that `buildSettingsJson()` does not produce, and refuses a non-number for a number.

**Adding a setting:** add a member with its default in `SatelliteSim.h`, read it in `applySettingsJson()` and
write it in `buildSettingsJson()`, under the same section and key. That is all the harness needs: the setting
is immediately scriptable with `set` and `get`, with no harness code.

### Range guards and unbounded values

A few keys are clamped when they are loaded, where an out-of-range value would break something (the cloud
history weights, the god-ray share, the haze, the sea's wave range, the Sun's Fury settings and the
launch gains, the sky TAA weights, among others). Such a guard is written with `settingClamp(v, lo, hi)`, never
`std::clamp`: when `settingsRawImport_` is set it passes the value through unchanged. The harness's `snapshot` and
`report load` set it while they apply a recorded settings object, so a replay runs with exactly the values the
reporter ran with ([Issue reports](issue-reports.md#replay-is-unclamped)); `clamp=on` keeps the guards. Ordinary
`settings.json` loads always clamp.

!!! warning "Invariant"
    A new load-time range guard in `applySettingsJson()` uses `settingClamp()`. A `std::clamp` there silently
    changes replayed reports.

**Dev mode: unbounded values** (Display tab, SETTINGS section, shown only with *Show advanced settings*;
`display.dev_unbounded_values`, default off) lets a number typed into a settings slider's value box be applied as
typed instead of being clamped to the slider's range. It covers the shared slider rows of every advanced tab and the
Sound tab's advanced rows (`numberField(..., devUnbound)`) and the Photometry rows. A value outside its range shows
in amber; the -/+ buttons step it without snapping it back (`sliderStep()`), and dragging the slider returns it to the
range. Nothing downstream is guaranteed to handle such a value. The Display tab's steppers, the volumes and the
Cinematics fields are not covered, and a key with a load-time guard takes its typed value for the session only: it is
clamped again on the next launch (but not in a replay).

| UI label | Key | Default |
|---|---|---|
| Dev mode: unbounded values | `display.dev_unbounded_values` | off |

### Schema version

The file carries `schema_version` (`kSettingsSchemaVersion`), `app_version` and `git_commit`. When the schema
version differs, the graphics-affecting sections (photometry, clouds, render scale) are reset to their
defaults and everything else (camera, audio, key bindings, observer, constellation toggles) is kept. Bump the
version only when stored graphics values would not make sense against the current code.

### The `photo` block

Photo mode's settings are one object, `photo`, owned by the Photo mode window and not by the member list of
`applySettingsJson()`:

| Function | Role |
|---|---|
| `photoPrefsLoad(j["photo"], isPatch)` | called by `applySettingsJson()`. Before the window's first opening it only stores the object (`photoPrefs_`; a patch is merged into it), so loading settings never creates photo mode's state or any GPU resource. Once the window is live it applies the keys present straight to the state (`PhotoWin::applyPrefs()`) |
| `photoPrefsJson()` | called by `buildSettingsJson()`. Returns the live window's state (`PhotoWin::prefs()`) once it has been opened, else the object as loaded; null writes no block |

The first opening (`PhotoWin::adopt()`) builds the defaults (the `landscape` instrument, whole sensor, tripod, auto
exposure on) and applies the stored block over them. A harness `set photo.<key> value` is a patch through the same
path, so every key of the block is scriptable; keys that define the frame (instrument, sensor area, pointing) wait
while an exposure runs. The keys and their defaults are listed in the settings table of [Photo mode](../using/photo-mode.md).

### A cinematic's look is not the player's

A cinematic shot may carry a stored look (graphics, cloud and photometry settings), applied when playback reaches
it. The player's own values are kept apart from it:

- When a cinematic starts, `cineLookSettings()` is saved as `cineSavedLook_`, with the cloud map's drift offset and
  rate. The saved set is the `clouds`, `clouds_v2`, `photometry`, `constellations`, `orbit_lines` and `planets`
  sections and, from `display`, `render_scale`, `sky_taa`, `sky_taa_weight`, `sky_taa_weight_moving`,
  `graphics_preset` and `debug_disable_mask`.
- At every stop (the end, **Stop**, Esc, starting another cinematic, an export finishing or cancelled) the keys
  that differ are patched back with `applySettingsJson(patch, true)` (`cineLookPatch()` builds the difference), the
  cloud drift is restored, and the sky TAA and cloud histories are invalidated. A look key the player changed
  during playback is put back with the rest. A run whose shots store no look patches nothing.
- While a cinematic is active, `saveSettings()` merges `cineSavedLook_` over `buildSettingsJson()`, so a save in
  mid-playback (the app exiting, a hint's save) writes the player's look, never the shot's.

!!! warning "Invariant"
    The look a shot stores (**Store look**) and the look saved and restored around playback are one function,
    `cineLookSettings()`. A setting that belongs to a shot's look is added there and nowhere else: it is then both
    stored with shots and put back for the player.

## Slider slots

Most tuning sliders (the Clouds, Weather, Atmosphere, Terrain, Night lights, Ocean and Beams tabs, the Sound
tab's ambience mix, the Controls tab's move speed, the Display tab's HQ photo rows and the Launches tab's exhaust
sliders) are rows built by
`buildCloudSliderRows()` from `CloudSlider` entries:

```cpp
struct CloudSlider { const char *label; float *val; float vmin, vmax, step; const char *fmt; int idx; };
```

`idx` is the row's **slot**: an index into four per-slider arrays (`hovCloudMinus`, `hovCloudPlus`,
`draggingCloud`, and the value-text buffers `cloudBufs`). All four are sized by one constant,
`kCloudSliderSlots`.

!!! warning "Invariant"
    A new slider takes an unused slot index below `kCloudSliderSlots`; raise the constant when all are taken.
    Two rows on screen at once must never share a slot. An index past the arrays' size writes into the memory
    declared after them (the window-chrome state), which breaks unrelated UI with no error.

A slider's slot and its settings key are independent of which tab shows it, so a slider can move between tabs
without touching anything else. The Photometry tab has its own smaller set of arrays (`hovPhotoMinus`,
`hovPhotoPlus`, `draggingPhoto`), sized for its rows. Its rows are listed in `photoParams` but drawn by display
group (`kGroups` in the Photometry tab: BRIGHTNESS, SKY DIMMING, POINT SOURCES, BLOOM AND GLARE, the dark-sky and
Milky Way groups), each group naming its rows' `idx` values.

!!! warning "Invariant"
    A new Photometry row must be added to a display group as well as to `photoParams`; a row in no group is never
    drawn, and its setting is reachable only through `settings.json`.

Editing a slider on any tab switches the graphics preset label to Custom unless the row passes
`marksPreset = false` (the Sound, Controls, Display and Launches rows do).

## Settings tabs and sections

The tab names are `kSettingsTabNames[]` (`kSettingsTabCount = 17`) in `SatelliteSimUI.cpp`. A tab's **index** is
persisted (`display.active_tab`) and indexes the tab hover array, so a new tab is **appended** to the array. The
strip on screen is a separate list, `kSettingsStrip[]`: visible tab indices in display order, with negative entries
standing for headings (`-1 - i` is `kSettingsStripHeadingText[i]`: GENERAL, SKY, RENDERING, ABOUT). Five legacy
indices have no button in the strip and resolve through `settingsTabCanonical()` to folds inside their current parent
tab, keeping saved `active_tab` values and harness `tab=` names working. The strip is its own vertical scroll view,
so a long strip never stretches a short window.

| Index | Tab | Heading | Advanced | Notes |
|---|---|---|---|---|
| 4 | Display | GENERAL | | |
| 2 | Controls | GENERAL | | |
| 1 | Sound | GENERAL | | |
| 0 | Constellations | SKY | | |
| 16 | Sky | SKY | | stars, planets, Moon, comets, meteors, Moon bases, refraction, Milky Way, scattering, aurora |
| 15 | Launches | SKY | | |
| 5 | Photometry | SKY | | includes Reflect beams |
| 6 | Clouds | RENDERING | yes | |
| 12 | Weather | RENDERING | yes | |
| 8 | Terrain | RENDERING | yes | includes Night lights and Ocean folds |
| 14 | Performance | RENDERING | yes | |
| 11 | Attributions | ABOUT | | |
| 3 | Camera | — | | folds into Controls (*Mouse* section) |
| 7 | Ocean | — | | folds into Terrain (`settingsTabCanonical(7) == 8`) |
| 9 | Atmosphere | — | | folds into Sky (`settingsTabCanonical(9) == 16`) |
| 10 | Beams | — | | folds into Photometry (`settingsTabCanonical(10) == 5`) |
| 13 | Night lights | — | | folds into Terrain (`settingsTabCanonical(13) == 8`) |

`settingsTabIsAdvanced()` is the single test for "shown only with Show advanced settings" (used by the UI, the toggle
and the harness); a heading is drawn only when a tab under it is visible. `settingsTabIndexByName()` finds a tab by
name, case-blind (it also maps `"Aurora"` to Sky, index 16). The Weather window opens directly on its Storms tab
(Storms, Radar, Cyclones, Controls).

Long tabs group their sliders into collapsible sections with `buildCloudSliderSections(..., base)`. Each tab owns a
range of section slots (`cloudSectionOpen[]`, sized `kCloudSectionSlots = 48`): Clouds 0 to 11, Weather 12 to 23,
Atmosphere/Sky 24 to 29, Terrain 30 to 35. Section open state is session state and starts collapsed.

## The UI kit

The settings tabs other than the slider tabs, and the info, trace and Bookmarks windows, are built from a small
set of member functions in `SatelliteSimUI.cpp` (section "UI kit"). Use them for any new window or settings row,
so every window looks and behaves the same:

| Function | Draws |
|---|---|
| `uiSection(key, idx, title)` | a section heading in small capitals over a 1-px rule |
| `uiKV(key, idx, label, value, labelW)` | a readout: a fixed-width label column and a value column; a long value wraps onto more lines |
| `uiStatTile(key, idx, label, value, colour)` | a label over a large value in a dark inset (the info and trace windows' tiles) |
| `uiButton(inp, ui, key, idx, label, tip, on, enabled, grow)` | a 20-px pill button; returns true on click |
| `uiToggleRow(inp, ui, key, idx, label, v, tip, onWord, offWord)` | a label and an On / Off pill (the knockouts use the words Skip / On) |
| `uiChoiceRow(inp, ui, key, idx, label, labels, n, current, tip)` | a label and a row of segmented pills; returns the picked index or -1 |
| `uiDangerButton(inp, ui, key, idx, label, tip, armed, enabled, grow)` | a button in the orange danger colours (`Pal::btnDanger*`), for a destructive action such as the info window's Explode; `armed` draws the second state of a two-click confirmation where one is used |

Element ids are `CLAY_SIDI(key, idx)`, so a harness script clicks a kit element as `Key:index`
(`ui click ReplayIntroBtn:0`). The previous frame's hover state lives in one map (`uiHov_`), so a kit row needs no
hover member of its own. Formatted labels go through `uiKitStr()`, a per-frame ring of buffers: Clay keeps the
string pointers until the frame is recorded, so a label must not live on the stack.

!!! warning "Invariant"
    Never `return` or `break` inside a `CLAY(...)` block. The macro is a loop that closes the element when it
    ends; leaving it early leaves the element open and corrupts the whole layout. Set a flag and act after the
    block.

## Graphics presets

`GraphicsPreset` is `Planetarium, Low, Medium, High, Ultra, Custom, Potato, Lite`. The persisted value is the enum's
integer, which is why Potato and Lite come after Custom: appending kept every existing index stable.
`applyGraphicsPreset()` owns a fixed set of fields, set from one `PresetValues` row per preset:

| Field | What |
|---|---|
| `debugDisableMask` | knockout bits, including the two sky-tier pipeline swaps ([Profiling](profiling.md#knockout-bits)) |
| `renderScale` | background render scale |
| `cloudCoverage` | the legacy 2D cloud coverage |
| `cv2MaxIters`, `cv2LightSteps`, `cv2StepGrowth` | volumetric cloud march budget |
| `viewSamplesMin/Max`, `lightSamples` | the atmosphere march |
| `oceanSeaOctaves`, `oceanDetailOctaves`, `oceanReflSamples` | sea quality |
| `terrainDistFadeStartM/EndM`, `cloudDistFadeStartM/EndM` | reach of terrain and clouds |
| terrain detail, shadow, material and close-up texture strengths | on for every tier but Potato |
| `cv2AdaptiveRate`, `cv2SparseWhenStill`, `computeFollowsRenderScale` | the cloud march's cheap configuration (adaptive rate, sparse when still, the half-resolution passes following the render scale): on for every tier but High and Ultra |
| `cv2FullRes` | full-resolution clouds: on for Medium, High and Ultra |

Planetarium is Low's row with the clouds knocked out, Lite the same with the phone version's clouds (`setLite()`), and Potato the
tier that switches the other effects off. Everything outside this list belongs to the user and is never touched by a preset, including
the automatic render scale, which only moves `renderScale` while it is switched on. Satellite part occlusion,
in particular, is opt-in and no preset or first run turns it on: it multiplies the cost of the orbit pass
several times over at millions of satellites.

**High is the compiled-in defaults.** Its row repeats the member defaults from `SatelliteSim.h`. Change a
default that appears in `PresetValues` and the High row in the same edit.

**Orbit render scale.** Above 30 km of eye altitude (turning off again below 25 km), the frame renders at
`min(render_scale, orbit_render_scale)` and volumetric clouds follow that scale (`display.orbit_render_scale_on`
default on; `display.orbit_render_scale` default 80%, where 100% disables the reduction). When automatic render scale
is enabled, the orbit scale acts as its ceiling above 30 km. The reduction does not apply to HQ photos, Planetarium, Lite
or Potato. From orbit, the cloud sparse march switches to one ray per 4 x 4 block (`clouds_v2.sparse_block_orbit` 4)
and keeps that block rate while the camera moves (`clouds_v2.sparse_block_orbit_moving` 1). Crossing the 30 km
threshold recreates render targets in a single ~80 ms frame.

### Keeping the light tiers light

Two sky shaders are small on purpose: Potato's `sat_sky_minimal.frag`, and `sat_sky_lite.frag.spv`, which is
`sat_sky.frag` compiled with `-DSKY_LITE` and which no preset selects. On the old GPUs they exist for, the
compiled size of the shader is what limits occupancy ([Hardware tiers](../rendering/hardware-tiers.md)). Planetarium draws the
full sky compiled without the clouds' code (`SKY_NO_CLOUDS`). The build fails when either shader passes its SPIR-V budget: 225 KB for SKY_LITE and 46 KB for
the minimal sky (`SKY_LITE_MAX_BYTES` and `SKY_MINIMAL_MAX_BYTES` in `CMakeLists.txt`, checked by
`cmake/CheckSpvSize.cmake`, which deletes the oversized file so the next build checks it again). A runtime knockout
or an `if (false)` still compiles every call into the variant: a new feature must be left out of SKY_LITE with
`#ifndef SKY_LITE` (and out of `sat_sky_minimal.frag`), and its CPU work skipped for those presets. Raise a budget
only with a measurement on the target hardware.

Device limits get the same treatment at startup: `VulkanContext::logDeviceLimits()` logs every limit the app sits
near and refuses to run, naming the limit, on a GPU below one. Per-stage storage images are one of them, at the
guaranteed minimum of 4 (`sat_sky.frag` and `cloud_v2_march.comp` each bind 4), so a fifth storage image in either
needs a merge, not a higher requirement.

## First run and startup

The tier a launch starts on is decided before anything heavy loads.

**The device's recommendation** is `recommendedPresetForDevice()`, deliberately coarse (no table of GPU names):

| Device | Preset |
|---|---|
| MoltenVK (macOS) on a GPU not made by Apple | Potato |
| a discrete GPU with at most about 2 GB (2.25 GiB) of device-local memory | Planetarium |
| a discrete GPU with at least 5.5 GiB of device-local memory | High |
| any other discrete GPU | Medium |
| an integrated, CPU or virtual GPU (Apple silicon included) | Planetarium |

`seedGraphicsPresetFromDevice()` logs that recommendation and applies it when there is no `settings.json`.

**The startup graphics chooser.** Before `init()` loads textures, models or pipelines, `App::runBootChooser()`
shows a choice on the loading screen: *Full graphics*, *Planetarium* or *Potato (very old hardware)*. It takes the
mouse, the keyboard (arrows, Enter) and a gamepad (D-pad, A), and never continues on its own. It is drawn in
the HUD's palette (`UIPalette.h`): near-black cards with the faint border, the red accent for the selection, the
checkbox and Start, and the amber note on the highlight row colour. The sim's half is
`SatelliteSimBootChooser.cpp`: `prepareBootChooser()` reads `settings.json` and the crash sentinel without touching
the GPU and pre-selects the last session's tier, or on a first run the device's recommendation. `applyBootChoice()`
applies the pick after `loadSettings()`: Planetarium and Potato apply their presets; *Full graphics* keeps a full
preset already loaded (Lite, Low, Medium, High, Ultra, or a Custom that draws the full sky), else applies the device's
recommendation when that is a full tier and Lite when it is not. When the chooser was shown, the intro's
frame-time benchmark does not change the preset afterwards.

The chooser is shown when *Ask for graphics mode on startup* is on (Display tab, STARTUP, and the chooser's own
*Ask on every startup* box; `display.ask_graphics_mode`, default on, also on when the key is absent), and always
after a session that did not exit cleanly.

**First-run opening, hints, and benchmark.** On a genuine first launch (`display.tutorial_done` / `firstRunDone` false;
persisted under `display.tutorial_done` for compatibility with older settings files), the opening captions play over
free live camera control while the `HintPopup` system ([UI (Clay)](ui.md#opening-hints-and-event-windows)) teaches
the controls inline. Over the 53.27-s caption period, the UC1 graphics benchmark averages GPU frame time: it steps the
preset down one tier above 33 ms (under ~30 FPS) and up one tier below 4.8 ms, leaving High, Ultra, and Custom
untouched (and skipping the adjustment if the boot chooser was shown or crash recovery stepped the preset down).
Whenever a first-run opening, boot-chooser pick, or crash recovery finishes on Planetarium or Potato,
`GraphicsAutoNotice` displays at top centre for 20 s explaining that light presets omit clouds, and pointing to Low in Settings > Display > Preset.

**After an unclean exit** (the previous session's `session.lock` sentinel is still in the user data folder) the
preset steps down one tier (`crashRecoveryPreset()`): a full tier to Planetarium, Planetarium or Potato to Potato.
With the chooser up, that tier is the pre-selection and the chooser says why; with it off, it is applied with a
notice. Either way that launch skips the intro benchmark.

**A light tier compiles only what it draws.** `init()` defers the three full `sat_sky.frag`
pipelines (the inline sky, the low-resolution prepass and the sky TAA) when the launch starts on
Potato; `ensureFullSkyPipelines()` builds them at the top of the first frame that needs them, that is another preset
or a render scale below 100%. On Planetarium, Lite and Potato the cloud pipelines are deferred the same way (`cloudsDeferred`).

**The boot safety net** (`updateBootSafetyNet()`): after about 2 s of warm-up, if the median of the next 10 frame
times (or of at least 3, once they add up to 5 s) is over 250 ms, the preset drops one tier (a full tier to
Planetarium, Planetarium to Potato), once per launch, with a banner pointing at Settings > Display.

A harness run skips the chooser and the safety net; `run.py --boot-chooser N` and `--boot-safety-ms MS` script them
([Harness](harness.md#the-loading-screen-in-a-run)).

| UI label | Key | Default |
|---|---|---|
| Ask for graphics mode on startup | `display.ask_graphics_mode` | on |
| Play intro on startup | `display.play_intro_on_startup` | on |
| Show hints | `display.hints` | on |

## Defaults

The compiled-in member initialisers in `SatelliteSim.h` are the out-of-box look: a packaged build has no
`settings.json`, so a fresh install is those initialisers plus the first-run preset. They hold the project's tuned
settings, which is also what the High preset applies. Tuned defaults are generally rounded to two significant figures
for legibility (`clouds_v2.ms_side_escape` 0.31, `display.sky_taa_weight` 0.42, `display.sky_taa_weight_moving` 0.49);
six coordinate scales (`shape_period_m` 3099.5476, `detail_period_m` 341.17648, `cirrus_period_m` 23438.914,
`flow_period_km` 6693.213, `mid_field_km` 2470.5884, and `clouds.drift_rate` 3.7104073e-6) stay exact because they
multiply large world coordinates or months of sim time, where rounding shifts cloud placement across the globe.

Several behaviour and rendering switches default in `SatelliteSim.h` without dedicated UI sliders or with paired
controls:

- **Wildfires and smoke:** `clouds_v2.wildfire_rate` defaults to `0` (all wildfire CPU/GPU paths return early);
  wildfire smoke defaults to `wildfire_smoke` 1.1, `wildfire_smoke_brightness` 0.70, `wildfire_smoke_tint` -0.52,
  `wildfire_smoke_spectral` 0.72, spread 1.0.
- **Cloud march and resolve (`settings.json` only):** `clouds_v2.sparse_block` 2, `clouds_v2.sparse_block_orbit` 4,
  `clouds_v2.sparse_block_orbit_moving` 1, `clouds_v2.history_depth_test` 0, `clouds_v2.cdc_base_band` 1.
- **Staging plume bricks (`settings.json` only):** `launches.plume_bricks` true, `launches.plume_brick_lobes` 1,
  `launches.plume_iridescence` 1.
- **Sun, eclipse glasses, and sky events:** `hud.right_panel.eclipse_glasses` off (mutually exclusive with
  coronagraph), `refraction.fury_spot_msh` 12000, `sky_events.windows` on.

`tools/settings_defaults_diff.py [settings.json]` lists every key in a settings file whose value differs from
its compiled-in default. It parses `applySettingsJson()` to find the member behind each key and reads that
member's initialiser. Pointed at a tuned file, it shows which values would have to move into the code for a
first run to look the same; runtime state (camera, observer, window geometry) is expected to differ.

## Movement speed

WASD movement (the W, A, S, D keys are fixed, not part of the binding table; the left stick adds to them) flies in 3D
along the camera's forward and right vectors (`camFwd` and camera right), climbing or descending with view pitch and
sliding along the ground at the floor. At normal speed it is *Move speed (x height per s)* (Controls tab,
`camera.move_speed_per_height`, default 1) times the height above the ground per second, never below 3 m/s and with no
upper cap (so orbital speeds scale proportionally with altitude). Boost multiplies the rate by 6.25 and fine
movement by 1/16; a frame's downward step toward Earth is clamped to at most half the height above the ground so dives
from orbit slow cleanly rather than overshooting the surface. Inertial hold (the Stars frame) moves at the same speed
rule.

Q and E (plus gamepad analog triggers `gpElevRaise` / `gpElevLower`) move at the same setting times
`(10 m/s + 0.5 * height)`, x10 with boost and x0.1 with fine movement, never below the ground. While horizon
auto-level is active (`camera.auto_level` on and eye below `camera.auto_level_km`), they move along the local up;
when auto-level is off or above that height, they move along `camUp` (blending smoothly via `camVertFreeWeight()`
between `auto_level_km` and `1.25 * auto_level_km`). While a text field is focused or a cinematic is playing, movement
keys are ignored.

## Every-frame recording

`KB_VIDEO_FORCED` (F5) and `KB_VIDEO` (F6) both call `videoToggle(forced)`; either key stops a running recording.
An every-frame recording (`videoForced_`) changes the frame clock instead of the recorder:

- `videoForcedStep()` replaces the frame's `dt` with `videoForcedDt_` = 1 / `display.video_fps`, so the simulation,
  the camera and the auto exposure all advance by exactly one video frame per drawn frame, whatever the wall time.
- The frame thread waits there for a free readback buffer, so the encoder never drops a frame. A worker that frees
  none for 3 s has stalled: the recording stops and what is written is kept.
- Mouse look is scaled by step / wall time (`videoLookScale_`, at most 1), which keeps a pan's speed in the video
  equal to its speed live. The eased ratio (`videoForcedSpeed_`) is the badge's `0.52x speed`.
- The frame limiter's cap (`targetFpsCap()`) is the video's frame rate while it runs, and the automatic render scale
  is held at its ceiling.
- No audio track is written, and `videoStart()` refuses the mode during a cinematic export (which has its own fixed
  step, `cineFixedDt_`).

The harness starts one with `video start <name> forced=on`. The player's side is on
[Features tour](../using/features.md#videos).

## Where in the code

| File | What |
|---|---|
| `src/simulations/SatelliteSim.h` | `KeyBinding`, `KB`, `GraphicsPreset`, `CloudSlider`, slot constants, every setting's member and default |
| `src/simulations/SatelliteSim.cpp` | the `keybindings` initializer, `dispatchKeyAction()`, `onKey()`, `pollGamepad()`, `padContextButton()`, `padBack()`, movement & Go to |
| `src/simulations/SatelliteSimCamera.cpp` | `camEyeDir`/`camFwd`/`camUp` rig, `camSync()`, `camVertFreeWeight()`, horizon auto-level |
| `src/simulations/SatelliteSimFps.cpp` | FPS mode (`fpsLive_`), OS cursor capture, centre-pick ring, selection popup centre pointer |
| `src/simulations/SatelliteSimUI.cpp` | `loadSettings()`, `applySettingsJson()`, `settingClamp()` users, `numberField()`, `buildSettingsJson()`, `saveSettings()`, `applyGraphicsPreset()`, `recommendedPresetForDevice()`, `seedGraphicsPresetFromDevice()`, `crashRecoveryPreset()`, `buildCloudSliderRows()`, `buildCloudSliderSections()`, the tab tables (`kSettingsTabNames`, `kSettingsStrip`), the UI kit |
| `src/simulations/SatelliteSimHints.cpp`, `SatelliteSimEventWindows.cpp` | first-run / contextual hints and story event windows |
| `src/simulations/SatelliteSimPhotoWindow.cpp` | `photoPrefsLoad()`, `photoPrefsJson()`, `PhotoWin::adopt()`, `applyPrefs()`, `prefs()`: the `photo` block; `photoWindowToggle()`, `photoBackToSky()` |
| `src/simulations/SatelliteSimCinematic.cpp` | `cineLookSettings()`, `cineLookPatch()`: a cinematic's look and the player's |
| `src/simulations/SatelliteSimVideo.cpp` | `videoToggle()`, `videoStart()`, `videoForcedStep()`: recording, every-frame recording |
| `src/simulations/SatelliteSimBootChooser.cpp` | `prepareBootChooser()`, `applyBootChoice()`, `ensureFullSkyPipelines()`, `updateBootSafetyNet()` |
| `src/App.cpp` | `runBootChooser()`, `buildBootChooserUI()`: the chooser on the loading screen |
| `src/VulkanContext.cpp`, `cmake/CheckSpvSize.cmake` | `logDeviceLimits()`; the light-tier SPIR-V budget check |
| `tools/settings_defaults_diff.py` | defaults diff |
