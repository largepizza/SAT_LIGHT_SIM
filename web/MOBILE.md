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
- **Lists.** A drag scrolls the list under the place the finger came down, wherever the finger goes. A box that contains a
  scroll view must not be clipped vertically itself (`PhSheet`): Clay then gives the inner one its full height and nothing scrolls.
  Boxes that only cut their text are taken out of Clay's hit list before a drag (`UIRenderer::beginFrame`), or a row's name would hold its list still.
  `phoneNarrow()` turns rows of a window into columns below 620 px of width.
- **A window closes when a button in it moves the view** (Watch, a bookmark, a place): the view is what was asked for.
- **Not on a phone**: key bindings, video export, photo mode, cinematics, the lobe explorer, issue reports.
- The open keyboard is part of `safeArea().bottom`: over 120 CSS pixels the sheet goes to its full height above it.
