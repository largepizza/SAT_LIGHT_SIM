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
