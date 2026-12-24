# Sat Light Sim on a phone

The browser build (README.md) with a phone's screen, fingers and memory. Branch `mobile-port`. First device: a Galaxy S22
(Android, Chrome).

## What it has to be (the owner, 2026-12-24)

- **Planetarium with its streamed terrain**, not a flat Earth: people compare the satellites with their own cities and with
  landmarks they know. Never fall back to the flat SKY_LITE sky without saying so.
- **Free flight and orbit**, with a complete set of touch controls, and looking around by turning the phone (gyroscope).
- **Menus that tuck away**: the sky has the screen; selecting and handling a satellite works with a thumb.
- Points of light as visible as on a desktop monitor.
- Portrait and landscape (a page cannot turn an iPhone's screen).

## Who fills in what

`src/Phone.h` is the contract. The desktop build with `SATLIGHTSIM_PHONE=2.75` in the environment and a window of
`2145x990` or `990x2145` is a phone-sized stand-in. Desktop behaviour without phone mode does not change.

## What a real phone said

Galaxy S22 (SM-S901U, Adreno 7xx, Chrome 159), 2026-12-24, the build before this branch (107f0b34), log
`E:/mobiletmp/phone/S22_run1_potato_old_build.log` on the owner's PC:

- BC textures are supported; `float32-filterable` is not. 48 textures and 16 storage buffers a stage, 2D 16384.
- Every pipeline of Potato's and Planetarium's rounds compiled in ~25 s (the big sky shader 25.4 s), except
  `sat_occlusion_heavy.comp`: `VK_ERROR_UNKNOWN`. It needs a stand-in or a smaller form.
- The tab is killed ("Aw, Snap!"), in Potato, three runs of three. Few pipelines or many makes no difference.
- With every step sent at once (`S22_run3_probe.log`): it dies among the satellite models with GPU textures 1321 MB, buffers
  231 MB, wasm 1067 MB and 526 MB of files in JavaScript, about 3.1 GB. On a PC the wasm heap goes from 1067 to 1752 MB just after.
  No sky was drawn.

The same phone with `mobile/boot`'s memory work (ee898a95), log `E:/mobiletmp/phone/S22_run4_boot_build.log`:

- **The tab stays alive**: 100 s of Planetarium, then 80 s of Potato. Graphics 1,377 MB (Planetarium) / 1,186 MB (Potato), program
  1,032 MB, JavaScript about 40-100 MB.
- **It drew no sky at all.** Every real frame was refused (`[Invalid CommandBuffer]`): the S22 has no `float32-filterable`, and
  the layer declares every sampled texture as filterable, R32F / RG32F / RGBA32F ones too. The page prints each distinct error
  once, so one line in the log means every frame. On the canvas the swapchain's last three loading frames ("Pipelines",
  "Satellite meshes", "Starting") went round, faster and faster as the frame rate rose. The frame times in that log are of refused
  frames and say nothing about the speed.
- **It reproduces on a PC**: `hide=float32-filterable` in the page's address (`run.js --q "phone=1&hide=float32-filterable"`):
  black captures. **Every phone test has to run with it.** The fix is on `mobile/boot`.
- From picking Planetarium to the first frame: 60 s (constellations 10 s, satellite meshes to "Starting" 27 s with no sign of
  life, of which the launches' prewarm 12.7 s on one thread; the first frame's five shaders 11 s).
- `graphics: recommended preset ...` is logged on every frame (`seedGraphicsPresetFromDevice`, by way of `recommendedFullPreset` /
  `deviceRecommendedBootMode`): find the caller in the interface and cache it.
- "Tried to spawn a new thread, but the thread pool is exhausted", at the first frame.

## The interface

`SatelliteSimPhoneUI.cpp`, in place of the corner panels, the popups and the selection's panel; the hooks in
`SatelliteSimUI.cpp` are all behind `phone::active()`.

- **Units.** In phone mode Clay lays out in CSS pixels: `UIRenderer::layoutScale()` (= `phone::density()`, 1 elsewhere) is
  applied where quads, glyphs and scissors are recorded. `UIInput`, Clay boxes and the harness's `ui` commands are in layout
  units; `phone::touches()`, `safeArea()` and `UIRenderer::uiAt(x, y)` are framebuffer pixels. `fs()` never goes under 13.
- **Who has a finger.** `uiAt()` asks last frame's layout whether anything pressable, a sheet or a window is there; the
  gesture code marks the touch `ui` from it. `UIRenderer::touchFrame` then turns that finger into Clay's pointer: the press
  is held back until the finger lifts on the spot (a tap), an up-and-down move scrolls, or pulls the sheet that claimed it
  (`touchClaim`), and a sideways move starts on a `TouchZone::Slide` (sliders). `TouchZone::Press` presses at once. The
  stick and the climb, boost buttons own their fingers (`touchOwn`), so any number of them work beside a finger that looks.
- **At rest** the time bar and the menu button fade 5 s after the last touch. A tap on empty sky closes the sheet, else
  hides or brings back everything: whoever picks in the sky calls `phoneSkyTap(picked)`.
- **The sheet** has one page at a time (menu, places, time, view, constellations, selection) and three heights; a flick goes
  to the next one, a downward flick at peek closes it. It is at the bottom in portrait, at the right in landscape. A new
  selection opens its page at peek; closing that leaves a chip with the name.
- **Windows** (Settings, Missions, ...) cover the screen with a back button; the one opened last is on top
  (`PhoneUi::stack`). `phoneBack()` closes the topmost thing and says whether there was one: the phone's Back button calls it.
- **Sizes.** `touchMin(v)` makes a control 44 high; `phoneTarget()` inside an element reports it as pressable, and
  `tools/harness/ui_phone.py` fails anything smaller, overlapping, cut or off the screen at the four sizes.
- **Lists.** A drag scrolls the list under the place the finger came down, wherever the finger goes. A box that contains a
  scroll view must not be clipped vertically itself (`PhSheet`): Clay then gives the inner one its full height and nothing scrolls.
  Boxes that only cut their text are taken out of Clay's hit list before a drag (`UIRenderer::beginFrame`), or a row's name would hold its list still.
  `phoneNarrow()` turns rows of a window into columns below 620 px of width.
- **A window closes when a button in it moves the view** (Watch, a bookmark, a place): the view is what was asked for.
- **Not on a phone**: key bindings, video export, photo mode, cinematics, the lobe explorer, issue reports.
- The open keyboard is part of `safeArea().bottom`: over 120 CSS pixels the sheet goes to its full height above it.

## Touch and the gyroscope

`web/vkwgpu/touch.cpp` (the page's listeners) -> `src/Phone.cpp` (one queue, `phone::events()`) -> `SatelliteSimTouch.cpp` (the
view) and `UIRenderer::touchFrame` (the UI). `src/PhoneInput.h` is what those files share.

- **One owner per finger**, decided where it lands (`UIRenderer::uiAt`) and kept until it lifts: the UI's or the view's. A finger
  down and up between two frames still exists for one frame. The page's listeners run before GLFW's and stop the event, or
  GLFW would make a mouse of the first finger; `touchend` goes on, because the sound starts from it.
- **The view.** One finger looks: `touchGrab` solves the heading and the pitch exactly, so the point under the finger stays
  there at any height of the look; only near the zenith is the step limited, where the sky would spin. A pinch zooms about its middle,
  two fingers side by side fly (scaled by height), turned fingers roll the picture only where auto-level is off. Beside an object
  (Go to) a finger goes round it and a pinch changes the distance. A tap picks within 24 CSS px, the same spot again gives the next
  one; twice returns the usual zoom (60 deg over the shorter side) and distance; held: details, or the place on the ground there.
  A tap on empty sky reaches the interface 0.3 s later, when no second one has followed.
- **No FPS mode**: `fpsSet` refuses it while phone mode is on; there is no pointer to capture.
- **The attitude.** `attitudeFrom(alpha, beta, gamma, screen angle)` gives the picture's axes on the ground (x east, y north, z up).
  `phone::checkAttitude` (harness `touch check`) holds 13 cases worked out by hand and all four screen angles over the sphere;
  a wrong sign of the screen angle turns the picture over and fails it. The compass is believed below 20 km over the ground; higher up,
  or without one, the heading the view had is kept and the phone's turns count from there. A drag moves the heading only. The
  filter is slow for noise (0.1 s, longer when zoomed in) and quick for a turn, so the picture is under a degree behind in a slow turn, one or two in a fast one.
  Follow and Go to's hold on their object win over the sensor.
- **Permissions.** iOS asks for the sensor from a tap: `touchend` asks again if the app's own request came a frame too late. In a
  page inside another page (itch.io) the outer one must allow `accelerometer; gyroscope; magnetometer`.
- **Back** closes what is open, then leaves Go to, Track and the selection, and only then says "Back once more to leave". It takes a
  `CloseWatcher` where there is one, else a history entry; both need a touch first, so Back straight after loading leaves at once.
- **Testing.** Desktop: `SATLIGHTSIM_PHONE=2.75`, the mouse is one finger, and the harness's `touch ...` commands play any
  gesture and any attitude (positions in CSS pixels; `slip_deg` is how far the held point ended from the finger). Browser:
  `node web/tools/run.js --phone 360x780@2.75` with `web/tools/input.js` for real touch events, turns of the screen and tilts.
