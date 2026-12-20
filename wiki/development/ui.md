# UI (Clay)

The app's UI is built with [Clay](https://github.com/nicbarker/clay), a single-header immediate-mode layout
library, and drawn by `UIRenderer` as Vulkan quads. This page lists the rules that Clay and this renderer
impose, and describes the icon atlas, the distance-field font, embedded images and plots, the readout kit, text
fields and long text, hit-testing, window stacking and the colour themes. Which windows and panels exist is player-facing and covered in [Using](../using/index.md).

## How a frame of UI is built

1. `App` calls `UIRenderer::beginFrame()` with the mouse, buttons, scroll and window size. That resets Clay
   and saves last frame's "mouse over UI" result.
2. `SatelliteSim::buildUI()` declares the layout with the `CLAY(...)` and `CLAY_TEXT(...)` macros, reading
   input from `ui.input()` (`UIInput`: mouse position and delta, button down/pressed/released,
   `lmbDoubleClicked`, `scrollY` positive for scrolling up and `scrollX`, `shiftDown` and `ctrlDown`, window
   size, `dt`).
3. After `recordDraw()`, `App` calls `UIRenderer::record()`, which ends the Clay layout and turns its render
   commands into vertices: one vertex format (`UIVertex`) with a `mode` of 0 for a solid rounded rectangle
   (an SDF in the fragment shader), 1 for a text glyph, 2 for an icon or image, 3 for a rounded border ring and
   4 for an anti-aliased line segment at any angle, optionally dashed along its length.

Scene interaction (picking satellites, dragging the camera) must not happen through UI panels.
`ui.addMouseCaptureRect(x, y, w, h)` registers each visible panel; `ui.mouseOverUI()` reports whether the
mouse was over one **last frame**, and scene input is gated on it.

## Clay rules

!!! warning "Invariant"
    Never `return` or `break` inside a `CLAY(...)` block. The macro is a `for` loop that closes the element at its
    end; leaving it early leaves the element open and corrupts the rest of the layout. Set a flag and act after
    the block.

- **`CLAY_IMPLEMENTATION` is defined only in `UIRenderer.cpp`.** Every other file includes `clay.h` without it.
- **Designated initialisers in declaration order.** MSVC requires C++20 designators in the order the members
  are declared: `Clay_LayoutConfig` is `sizing`, `padding`, `childGap`, `childAlignment`, `layoutDirection`;
  `Clay_ElementDeclaration` is `layout`, `backgroundColor`, `cornerRadius`, `aspectRatio`, `image`,
  `floating`, `custom`, `clip`, `border`, `userData`; `Clay_FloatingElementConfig` is `offset`, `zIndex`,
  `pointerCaptureMode`, `attachTo`.
- **Hover lags one frame.** `Clay_Hovered()` is valid only inside an element's body, not in its configuration.
  Store it in a member bool and use that bool for the element's colour next frame. Two elements must not share
  one hover bool, or they fight over it.
- **Strings.** `CLAY_STRING(x)` needs a string literal. A runtime string is
  `Clay_String{false, (int32_t)strlen(buf), buf}`, and `buf` must outlive `buildUI()` (a member or `static`
  buffer): Clay keeps the raw pointer until `record()`.
- **No `.clip` on a floating container that also has a `backgroundColor`.** The scissor starts before the
  rectangle is drawn and hides the background. Put the clip on a child.
- **Pointer capture.** A floating element with no explicit `pointerCaptureMode` captures the pointer: Clay's
  hit test stops at the first floating element under the mouse. That is right for a panel, and fatal for any
  purely visual floating element drawn *at the pointer* (a cursor dot, a drag ghost, a custom tooltip), which
  then blocks hover and clicks on everything beneath it. Such elements must set
  `.pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH`.
- **Scrollable containers** use `.clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}` on the
  content element, and call `ui.scrollbar(CLAY_ID("<that container>"))` right after it closes. The scrollbar is
  a thin thumb along the right edge; without it a long panel looks as if it simply ends at the window edge.
- **Clips nest.** `UIRenderer::record()` keeps a scissor stack: a clip inside a clipped scroll view is
  intersected with it, and its end restores the parent's scissor.
- **Single-line labels** (window titles, button labels) use `CLAY_TEXT_WRAP_NONE` inside a horizontally
  clipped box, or a large UI scale wraps them out of their bar.
- **Text sizes** go through `fs(base)` (`SatelliteSim.h`), which multiplies by the UI scale and never returns
  less than 8 px.

## Windows

`buildResizableWindow()` (in `SatelliteSimUI.cpp`) draws a movable, resizable window with a title bar.
`UIRenderer::updateWindowChrome()` applies drag and resize to a `WindowChrome` (position, size, drag state):
call it once per window before building its tree. It arms edge and corner resizing itself (a plain rectangle
test against the edges, with OS resize cursors) and keeps drags anchored to where they started, so the cursor
and the window edge do not drift apart after a clamp. The title bar's drag is armed by the caller when its
title bar is pressed, and is skipped when the press is on a title-bar icon.

**Stacking.** Every window is a floating root at `zIndex` 10, and Clay sorts roots stably, so the window declared
later in `buildUI()` is drawn on top. A window's own floating children (chips over an image, plot tick labels,
marker labels) must use the **same** `zIndex` as the window; a higher one draws them over any later window that
covers their parent.

**Low resolutions and display scaling.** Every builder reads `uiScale`, the effective scale computed once per frame at
the top of `buildUI()` (`updateUiScale()`):

\[
\text{uiScaleOwn} = \text{uiScaleUser} \times \text{uiDpiScale}, \qquad
\text{uiScale} = \text{uiScaleOwn} \times \text{uiAutoScaleFactor}\!\left(\frac{\text{screenH}}{\text{uiDpiScale}}\right)
\]

where `uiScaleUser` is *Text scale* (`display.ui_scale`, range 0.75 to 4, default 1.5), `uiDpiScale` is the monitor's
content scale from `glfwGetWindowContentScale()` (clamped 0.5 to 4; 1 on macOS where the framebuffer is already in
points), and `uiAutoScaleFactor(h) = clamp(h / 1000, 0.7, 1)` when *Scale with window* (`display.ui_auto_scale`,
default on) is enabled. Because the window-height factor divides by `uiDpiScale` first, a 4K display at 150% Windows
scaling lays out like a 1440p display at 100%, rendered at 1.5× the pixels. `fs()` never lets the automatic factor
take text below 12 px (`kAutoFontFloorPx`), or below the player's own size (`uiScaleOwn`) where that is already
smaller. Window sizes and minimums are capped at the screen less 8 px every frame (`buildResizableWindow()`), and
windows are kept on screen after a resolution change. A window's default size is its 1080p size where it fits and a
share of the screen otherwise, so give a new window a share-based default rather than a fixed pixel size.
`tools/harness/ui_lowres.py run` opens every window alone at its default and checks it, and the HUD, at
1024 x 768, 1280 x 720, 1366 x 768, 1600 x 900 and 1920 x 1009 ([Harness](harness.md#analysis-tools)).

**Opacity.** A window's panel alpha is *Window opacity* (Display tab, `display.window_opacity`, 60 to 100%,
default 100% = opaque), applied in `buildResizableWindow()`.

## Hit-testing outside Clay

Clay does not expose element positions while the layout is being declared. Two patterns are used:

- **Last frame's laid-out box.** `Clay_GetElementData()` returns an element's bounding box from the previous
  frame. Mouse-capture rectangles for panels whose size depends on their content come from these real boxes
  (`captureLaidOut()`), not from size estimates: a click on part of a panel outside an estimated rectangle
  would fall through to the scene.
- **Computed positions.** Where a position must be known in the same frame, compute it from the same
  constants as the Clay sizing declarations, and wrap labels in `CLAY_SIZING_FIXED` containers so the laid-out
  width matches the arithmetic.

## Icons

Icons are white glyphs with an alpha channel, 48 x 48 px, drawn at about 16 px. They are **generated, not
hand-drawn**: `tools/make_icons.py` holds each icon as a list of shapes (small predicates over a point in the
48 x 48 box) and writes `assets/icons/ui/pixel--<name>.png` with 3x supersampled edges. It prints a 48 px preview
and a box-filtered 16 px one, the size actually drawn, which is the preview to judge.

```bash
python tools/make_icons.py              # every icon
python tools/make_icons.py spin studio  # only these
```

Do not retouch the PNGs by hand: the next run of the script overwrites them.

To add an icon:

1. Add its `build_*` function and its `ICONS` entry in `tools/make_icons.py`; run it and check the 16 px
   preview.
2. Append its path to the `iconPaths[]` list in `buildUI()`'s lazy-load block (`SatelliteSimUI.cpp`). The count
   is computed from the array.
3. Add a `kIcon*` index constant at the top of `SatelliteSimUI.cpp`.
4. Build: the runtime-file sync copies the new PNG next to the executable.

The icons the plot widget and the readout kit share (zoom in, zoom out, reset view, export, retrace, and the two
chevrons of a collapsible group) keep their indices as `kUiIcon*` constants in `SatelliteSim.h`, because code
outside `SatelliteSimUI.cpp` draws them.

`UIRenderer::loadIcons()` packs the PNGs into one atlas on the first frame and returns how many loaded; a
missing file becomes a 1 x 1 magenta placeholder. The sim logs `UI: <n>/<count> icons loaded (...)` to
`satlight_log.txt`, which is the first thing to check when a new icon does not appear. An icon is drawn with
`.image = {.imageData = (void*)(intptr_t)iconIdx}`. The renderer draws icons untinted, so contrast against the
background is the caller's problem (see the translucent chip colours in the palette).

## The font

The font is a **signed distance field**. `UIRenderer::loadFont()` bakes ASCII 32 to 126 once at startup with
stb_truetype's `stbtt_GetCodepointSDF` at 48 px, with 8 texels of padding, into a 1024 x 1024 single-channel atlas:
128 on the glyph's outline and 16 per texel of distance. The UI fragment shader (`shaders/ui.frag`) turns the
distance into coverage over one screen pixel, taking the texels per pixel from the UV derivatives, and emboldens
slightly (up to 0.1 px) only below 13 px. So one atlas draws crisp text at every size, from about 9 px to the
intro's 100 px titles, with no rasterisation per size. The metrics (advances, glyph origins) are stb_truetype's,
and they set the layout. Because small text stays clean, the automatic window-height scale may take text down to
12 px, and the loading screen scales down to 0.8 on a short window.

The atlas is ASCII only: there are no media symbols or arrows, so UI text uses ASCII stand-ins (`<<`, `||`,
`>>`, `+`/`-` section headers).

**Tabular digits.** The renderer exposes two Clay font ids over the same atlas: 0 is the proportional font, and
`ui.tabularFontId()` (1) gives every digit the widest digit's advance. A number that changes every frame, a table
column or an axis tick uses font 1 so its digits stay in place instead of shifting sideways as they change;
`textAdvance(..., tabular = true)` measures it.

## Images and plots

Clay *custom elements* draw what Clay cannot: point the element's `.custom.customData` at one of the structs
below, and keep the struct and every array it points at alive until `record()`.

**`UIImage`** draws a texture the caller owns (an offscreen render, such as the satellite 3D view) over the
element's box. `UIRenderer::registerImage(device, view, sampler)` returns an id, or 0 when all
`kMaxExternalImages` (8) slots are taken. A slot is taken on first use by each of the 3D view, the Bookmarks
atlas, the Issue reports atlas, the story event banner, the Kessler tracker's globe, the Lobe Explorer's view,
the Space Weather image, the Weather radar and the cyclone-track map, so a new window with many images packs
them into one atlas and shows sub-rectangles rather than taking slots. `updateImage()` re-points an id after the
owner recreates the image. The image must be in
`SHADER_READ_ONLY_OPTIMAL` whenever the UI pass runs and hold display-ready values in the swapchain's format
family. `u0, v0, u1, v1` select a sub-rectangle, so one render can be shown in two elements of different aspect
without stretching.

!!! warning "Invariant"
    Never give a `UIImage` element its own `backgroundColor`. Clay emits the custom element before that element's
    rectangle, which then covers the image. Put the backing colour on a parent.

**`UILines`** draws anti-aliased line segments the caller places in pixels relative to the element's box, in one
colour and thickness: an overlay on a view, such as photo mode's field frame.

**`UIPlotCanvas`** (`src/UIPlot.h`) is the plot. The caller hands it data in data units and the renderer does the
rest inside `record()`: it maps the series through the x axis and up to two y axes (left and right, either
inverted, as a magnitude axis is), picks round tick values and formats them (`UIPlotTickFmt`: plain numbers,
integers, magnitudes, degrees, percentages, UTC time, local solar time, elapsed days), and clips everything to
the plot area with a hardware scissor so a zoomed series cannot spill over the axes. A series
(`UIPlotSeriesV2`) is a line, a step line, bars or scatter points, with optional dashes and a gradient fill
under it. The canvas also draws shaded bands (twilight, a limit), reference lines with a label written on the
line, a box-zoom marquee, and a crosshair with a readout card that names each series' value under the cursor.
Curves are mode-4 line segments, so they are anti-aliased at any slope with no separate line pipeline. Its
colours come from the palette (`plotBg`, `plotGrid`, `plotAxis`, `plotCrosshair`, the `plotOverlay*` tokens), so
a plot follows the theme.

A window does not fill a `UIPlotCanvas` by hand. **The plot widget** (`src/simulations/UIPlotWidget.h`) wraps it:
the window keeps one `PlotViewState` per plot, fills a `PlotWidgetConfig` each frame (the full data domain, the
axes, series, bands and reference lines, the size) and calls `buildPlotWidget()`. The widget owns the
interaction, the same in every plot:

| Input | Effect |
|---|---|
| mouse wheel | zoom about the cursor (`allowZoomX`, `allowZoomY` choose the axes) |
| left drag | pan, once zoomed |
| right drag, or Shift + left drag | box zoom (a box under 10 px on an axis leaves that axis alone) |
| double click | back to the full domain |
| drag a reference line marked `draggable` | moves it; the window's callback receives the new data value |
| legend entry (`showLegend`) | click to hide or show a series; hover to dim the others |
| corner buttons | zoom in, zoom out, reset, plus the window's own actions (`PlotCornerAction`: export, retrace, ...) |

A change of `domainSignature` (a hash of whatever defines the data: the mode, the pass) resets the zoom, so a
view zoomed on one dataset is not applied to another. While the cursor is over the plot the widget calls
`ui.holdWheelScroll()`, which stops the enclosing scroll container from scrolling on the same wheel movement.
The Trace window's magnitude plot, the Satellite Light Statistics plots and the Kessler Tracker's plot of counts
against elapsed days all use the widget. `UIPlot` / `UIPlotSeries`, the bare line plot with arrays normalised to the box, is still drawn
by the renderer but no window uses it; a new plot uses the widget.

## The readout kit

Numbers, tables and tab bars are built from shared helpers (`SatelliteSimUIKit.cpp`, types in `UIKitTypes.h`),
so every window reads the same way and a restyle happens in one place:

| Helper | Draws |
|---|---|
| `uiMetricStrip()` | a borderless row of label-over-value metrics (`UIMetricItem`: value, optional quiet sub-value, series dot, tooltip); an `interactive` item acts as a dropdown and the call returns its index when clicked |
| `uiTabs()` | an underline tab bar with optional content right-aligned on the same row; returns the clicked tab |
| `uiSegmented()` | one track of mutually exclusive choices, each with a tooltip; returns the clicked one |
| `uiTableHeader()` / `uiTableRow()` | a table: columns (`UITableColumn`: fixed or growing width, right alignment, tabular digits, sortable) declared once and shared by the header and every row; a cell (`UITableCell`) can carry a colour and a thin proportional bar, a row a colour swatch, a structured tooltip and a trailing control |
| `uiDataList()` | a key-value sheet with right-aligned tabular values, optionally paired into two columns |
| `uiGroup()` | a collapsible group: a hairline, a chevron and a title, with the body as a callback |

`UIRenderer::tooltipKV()` is the matching tooltip: a title line and rows of label and right-aligned value.

Strings these helpers format at runtime go through `uiKitStr()`, a ring of 1024 static buffers, so they outlive
the layout as Clay requires ([Clay rules](#clay-rules)). The ring wraps: a frame that formats more than 1024 kit
strings overwrites its own earliest ones before they are drawn, so a long table builds only its visible rows.

## Text fields

`textField()` edits a string; `numberField()` and `numberFieldD()` show a value as text that becomes an edit
box when clicked. Every shared slider row's value, the Photometry rows, the volumes and the Cinematics window
use them.

- One field at a time has the keyboard (`textEdit_`). Enter, Tab or a click elsewhere commits; Esc cancels;
  Ctrl+A, Ctrl+C and Ctrl+V work. Typed numbers are clamped to the slider's range.
- A commit is applied when the field is **next drawn**: the field sees that its edit ended and returns true,
  so no callbacks are needed. A field that is not drawn in a frame (its window closed, its section collapsed)
  loses focus. `textEditEndFrame()` runs at the end of every `buildUI()` path through a scope guard.
- While a field is focused, `onKey()` sends every key to it before anything else, `onChar()` types into it,
  the polled movement keys (WASD, Q/E, zoom) are ignored, and Esc does not close the app
  (`capturesKeyboard()`).
- Display strings live in `textFieldBufs_`, because Clay keeps the pointers until `record()`.

**Range.** A slider row's typed value is clamped to the slider's range, unless *Dev mode: unbounded values* is on
and the row allows it ([Controls and settings](controls-and-settings.md#range-guards-and-unbounded-values)).

The harness drives them with `ui click`, `ui type` and `ui key` (see
`tools/harness/scripts/text_fields.satcmd`).

### Long and user-edited text

Anything long, or typed by the user, is drawn as a **`UITextBlock`**, not a `CLAY_TEXT`. Clay measures every text
element through a word cache (`Clay_SetMaxMeasureTextCacheWordCount`, 65 536 words here); each distinct string is
an entry holding one item per word, so text that changes with every key press fills it and Clay stops laying out
text. A `UITextBlock` is a custom element holding runs of text at given positions and coloured quads under them;
the caller wraps the text itself (`UIRenderer::textAdvance()` gives a run's width) and passes only the visible
lines. The block, its arrays and its strings must stay alive until `record()`.

`textArea()` is the multi-line box built on it (the issue reports' description and notes, the note bar). It
grows from `minLines` to `maxLines`, then becomes a Clay scroll container with a scrollbar thumb, and follows the
caret. A click places the caret (it never selects all), a drag or Shift with the arrows selects, a double click
takes a word; Up and Down move by wrapped line, Ctrl+Left and Right by word; Ctrl+A, C, X and V work. Enter is a new
line and Ctrl+Enter, Tab or a click elsewhere commits; `enterCommits` swaps Enter and Shift+Enter. With a
`readOnlyColor` it shows a long text the same way without a frame. `maxLen` is enforced on typing, paste and Enter.

!!! warning "Invariant"
    A drag inside a scroll view (a text selection, a rubber band over an image) calls `ui.holdDragScroll()` every
    frame of the drag. Clay's drag-scrolling is on, and without the hold the view under the pointer moves with the
    drag.

Clay's error handler prints each kind of error once, so a capacity error in the log appears a single time however
often it recurs.

## Tooltips

`ui.tooltip(inp, hovered, text, fontSize)` draws a small floating box near the cursor, flipping left or up at
the screen edges. Call it right after computing the element's hover bool. Icon-only buttons use the action's
**name** as the tooltip, never a sentence.

## The palette and themes

`src/simulations/UIPalette.h` holds every UI colour as one row of the `UI_PALETTE` X-macro, with one column per
theme: **Classic** (near-black panels, the red accent), **Navy** (blue-black panels, a deep azure accent), **Night
red** and **Midnight** (Classic's colours on darker, more opaque panels; the default). The `Pal::` names (panel and
title-bar backgrounds, button states including the orange danger pills, text tiers, the speed indicator, the amber
selection reticle, the translucent chips over the 3D view) are ordinary globals that `applyUiTheme()` rewrites, so
call sites read `Pal::btnAccent` and follow the theme. `Style::borderColor` follows `Pal::windowBorder`.

The theme is `display.ui_theme` (`classic`, `navy`, `night`, `midnight`; Display tab *UI theme*). `syncUiTheme()`,
called in `buildUI()` after the harness, applies a change in the frame it was made; the startup graphics chooser
reads the setting before `init()` so it is themed too. Night red also turns on `UIRenderer::setColorFilter()`, which
maps every colour the renderer draws (icons, images, the 3D view, thumbnails, any literal colour) to red at its
brightest channel, so that column only has to order colours by brightness. The theme colours the interface only,
not the sky.

!!! warning "Invariant"
    A new UI colour goes in the `UI_PALETTE` table with a value for every theme, never as a `Clay_Color{...}`
    literal at the call site, or it ignores the theme. The swapchain is sRGB: a palette value of 12 shows as about
    61, so dark tints look much more saturated on screen than their numbers suggest.

## Inspecting a layout

The harness's `ui dump [name]` records every drawn rectangle, text, image and scissor with its box and element
id (plus layout-only targets such as `CineCaption` as kind `box`), and checks for text cut by its scissor, text off
the window, and overlapping text under the same scissor (`UIRenderer::requestLayoutDump()`). Read those checks before
looking at a screenshot. Element ids are what `ui click` targets. For saved cinematics, `cine preview` renders a fast
motion `.mp4` preview at reduced resolution before an HQ export. See [Automation harness](harness.md).

## Player-facing text

All player-facing UI strings live in one table, `src/text/ui_text_en.inc`, with one `UI_TEXT(Id, "text")` entry per
string, read in code via `tx(Txt::Id)` or `txc(Txt::Id)` (`src/UiText.h`, `src/UiText.cpp`, `src/UiTextClay.h`).
This covers window titles, buttons, tooltips, settings labels and notes, section headings, toasts, opening captions,
hints, the boot chooser, loading-screen steps, and the feature windows. Formatted strings keep their `printf`
placeholders in the table. Settings keys, harness messages, log lines, persisted keybinding action names (in
`SatelliteSim.cpp`), and data names stay in code. `docs/UI_TEXT.md` documents the text rules, and
`tools/ui_text_check.py` verifies the table against the codebase for unknown or unused ids, non-ASCII characters, and
format argument counts.

## HUD kit, caption band, and place lookup

Four shared HUD helpers keep panels, overlays, and prompts consistent (`SatelliteSimUI.cpp`):

- `uiHudPanel(fl, childGap)` draws the dark rounded HUD panel (`Pal::panelBg`, `Style::panelCornerRadius`, padding
  `10/10/8/8`), shared by `LeftPanel`, `SelSatPanel`, and the Movement and View popups.
- `uiKeycap(...)` renders a keyboard keycap or gamepad button glyph (amber pulsing for expected input, green when held).
- `actionLabel(kb[, gamepad])` returns a `KB_*` binding's current key or pad-button label by value (`"-"` when unbound),
  following the last-used input device when no flag is specified.
- `uiBottomClearance(screenH)` computes the vertical offset needed for a bottom-centred card to clear both corner
  toolbars.

The opening caption band (`CineCaption`, reading `NoteIntro*` entries) caps its width at `min(W - 24, fs(19) * 40)`,
wraps by word, takes no input, and sits 90 px up or above `uiBottomClearance()`. `ui_lowres.py` tests both
`intro_caption` and `intro_caption_menu` views.

The bottom-right bar hosts a Look up magnifier and a nearest-place label (`SatelliteSimPlaces.cpp`). The index
holds four kinds of place (`PlaceKind`): cities from `data/cities.tsv` (GeoNames `cities15000` filtered to >= 20,000
residents, 25,680 rows baked by `tools/make_cities.py`), the loaded `reflector_targets.json` sites, the
`launches.json` sites, and the ground-based observatories of `observatories.json` (next to the exe; 61 entries in
`data/observatories.json`, each with `aliases`: its telescopes, surveys and mountain). It is built on first use
(`placesEnsure()`).

Typing a name and pressing Enter moves the observer there; clicking outside the panel or pressing Tab cancels. A
city, reflector or launch site puts the observer `kLookupAglM` (200 m) above the CPU DEM, then re-bases onto the GPU
terrain 4 frames later. An observatory puts the observer `kObservatoryAglM` (5 m) above max(ground, the entry's
`elev_m`), on the CPU DEM and again on the GPU ground: the DEM (~18 km/px, smoothed) sits hundreds of metres under a
summit, and the site's real altitude is what sets its sky (air mass, aerosol, how far below the city glow lies).

Matching folds both the query and every name (`placeFold()`): case, Latin accents and punctuation go, and the
whole word "mt" reads as "mount", so `Mt. Lemmon` and `Mount Lemmon` fold alike. It ranks an exact match above a
name prefix above a word prefix, breaks ties by population (a site counts as 1M people), and narrows cities on text after a comma
(country, ISO code, region, or region code). An observatory alias counts only where it ranks above the entry's own
name; the toast then reads "Alias (Site)" ("Subaru Telescope (Mauna Kea Observatories)"), unless the site's name
already starts with the alias. The nearest-place readout shows below 100 km MSL within 500 km when not following,
shortening a city's distance by `10 m * sqrt(population)` and a site's (observatories included) by 2 km, so the
place you stand in beats the next suburb; its tooltip names the kind (`LblPlaceObservatory`: "observatory").

## Settings search

The search box above the Settings tab strip filters rows across all tabs case-insensitively: every query word must
appear in the row's label or in its section title (which includes the entire section). Matches render in-place with
working controls under a link to their tab and section heading. Hidden advanced tabs are still searched and counted
(`N more in the advanced tabs`) with a button to reveal them. Clicking a tab or Clear exits search.

Rows built from the UI kit and `buildCloudSliderRows()` register automatically; custom hand-built rows call
`searchRow(id, label[, tip])` (wrapping sub-controls in `SearchRowScope`), and non-row decorative text skips drawing
while `searchActive()` is true.

## Opening, hints, and event windows

**The opening.** When `display.play_intro_on_startup` is on (or *Replay Intro* is triggered), the session begins at
2040-11-09 23:26:01 UTC with cloud phase 2.356 rad and the observer at 33.564 N, 91.289 W at 350 m MSL (~295 m AGL, <!-- history-ok -->
above the forest/dawn bird ambience ceiling so music is unobstructed), facing north up Starmind's train (az 3.19,
el 18.25, FOV 46.5) with FPS mode active and the clock running at 1x. Nothing drives the camera or clock; seven
`CineCaption` beats play on a frame-time clock at 7.61 s per songbeat (`"SAT LIGHT SIM"` at 45.66 s, ending at 53.27 s).
Corner toolbars and popups stay hidden until the player first enters menu mode or the captions end. Over the 53.27-s
caption window, the first-run UC1 graphics benchmark averages GPU frame time (12 ms target): it steps the preset down
one tier above 33 ms and up one tier below 4.8 ms, leaving High, Ultra, and Custom unchanged. When a first-run opening,
boot chooser pick, or crash recovery lands on Planetarium or Potato, `GraphicsAutoNotice` displays for 20 s once per
session explaining how to switch to Low.

**Hints (`SatelliteSimHints.cpp`).** A single bottom-centred `HintPopup` handles all onboarding and contextual prompts
(`display.hints`, default on; `display.tutorial_done` persists completion of the first-run pass). During the first-run
pass (first launch or *Replay Intro*), hints 1–10 teach look, WASD, Shift boost (ordered ahead of Q/E once 1 s of
movement is satisfied), Q/E vertical travel, zoom, cursor (`Tab`/RMB, triggered immediately by two quick FPS clicks within
5 s), satellite selection, time controls, menu buttons (outlining toolbars), and returning to FPS mode. Hints never
appear before the third opening caption (15.22 s), space 3 s apart with 0.3 s fades, vanish 2 s after their gate is
met, and rest 30 s after 20 s ignored (up to two offers; cursor, selection, and final hints never time out).
Contextual hints 11–19 run in every session until satisfied or offered twice (`display.hint_gates`,
`display.hint_offers`), covering the first menu-mode RMB drag, `Z`/`C` roll above auto-level, `G` go-to on selection,
the View coronagraph after 4 s near the Sun, Movement star lock above 35,786 km, and music-gap prompts (every 240 s if
silent) for Sky events, Missions, Weather, and `F12`/`F8`.

**Event windows (`SatelliteSimEventWindows.cpp`).** Twelve story milestones in `kEventWinDefs` open a centred modal
card (960 x 320 banner from `assets/events/<id>.png`, UTC timestamp, title, short text, and resume button) and pause
sim time when the running clock crosses them or a Watch lands on them (`sky_events.windows`, default on). Jumping the
clock directly past an event via bookmark, snapshot, rollback, or `time set` does not trigger a window, and windows are
suppressed during opening captions, cinematics, video export, and HQ photos. Triggering an explosion before the Sun's
Fury CME shows a confirmation dialog first because a pre-CME player breakup voids the shipped Kessler prebake.

## Satellite Light Statistics panel

The Satellite Light Statistics window (`winId = 15`, `SatelliteSimSatStats.cpp`) opens from `TimeSatStatsBtn` on the
bottom-right HUD bar (`assets/icons/ui/pixel--satstats.png`, generated by `tools/make_icons.py satstats`). A read-only
compute variant of `shaders/sat_orbit.comp` compiled with `-DSAT_STATS` (`sat_orbit_stats.comp.spv`, mirroring
`SAT_CENSUS`) writes into a 5-slot buffer (`GpuSatStatsSlot`, 84,544 B/slot indexed by `SatOrbitPC::padMask0`): slot 0
collects live telemetry even while paused, and slots 1–4 run 4-sample-per-frame headless GPU time-window sweeps without
modifying live render buffers or `simTime`.

Each slot records 64 constellations x 5 elevation bands x 32 half-mag bins (-3.5 to +11.5) for both Physical V and
Sky-Gated magnitudes, summed linear flux (total and `mag >= 6` unresolved fog), and summed transverse angular speed
(`v_perp / range`). The panel slices this data on the CPU into per-constellation and per-category tables (with
click-to-highlight and Pin Baseline A/B deltas), integrated diffuse sky brightening (NSB % over 22.0 mag/arcsec^2,
`Delta mag/arcsec^2`, `ucd/m^2`, unresolved fog share), survey exposure-contamination estimates across four presets
(Rubin/LSST, Wide-field Astro, Deep-sky Scope, All-sky Camera), multi-series twilight-shaded time curves (Live tape,
Night, 24h, June vs December Solstices), a magnitude CDF/histogram plot (the [plot widget](#images-and-plots)), and self-describing CSV
(`sat-light-sim-stats-curve/1`) and JSON (`sat-light-sim-stats/1`) exports under `user_data/exports/`, named
`satstats_<series>_<stamp>_m<mag>_e<elev>_<phys|sky>` so exports of different cuts do not overwrite each other. The
pass runs without part occlusion.

## Where in the code

| File | What |
|---|---|
| `src/UIRenderer.h/.cpp` | Clay setup, `beginFrame()`, `record()`, `loadFont()`, `loadIcons()`, `registerImage()`, `UITextBlock`, `textAdvance()`, `setColorFilter()`, `holdDragScroll()`, `updateWindowChrome()`, `tooltip()`, `scrollbar()`, layout dump |
| `src/UIPlot.h` | `UIPlotCanvas`, its series, bands, reference lines and axes; `UITooltipRow` |
| `src/simulations/UIPlotWidget.h/.cpp` | `PlotViewState`, `PlotWidgetConfig`, `buildPlotWidget()`: the interactive plot |
| `src/simulations/UIKitTypes.h`, `SatelliteSimUIKit.cpp` | the readout kit (`uiMetricStrip()`, `uiTabs()`, `uiSegmented()`, `uiTableHeader()`, `uiTableRow()`, `uiDataList()`, `uiGroup()`), `uiKitStr()` |
| `src/simulations/SatelliteSimUI.cpp` | panels and windows, `buildResizableWindow()`, text fields and `textArea()`, slider rows, HUD kit, settings search, `syncUiTheme()` |
| `src/simulations/SatelliteSimHints.cpp` | first-run onboarding pass (`HintPopup`) and contextual hints |
| `src/simulations/SatelliteSimEventWindows.cpp` | modal story event windows (`kEventWinDefs`) and pre-CME explosion warning |
| `src/simulations/SatelliteSimPlaces.cpp` | bottom-right place lookup and nearest-place readout (`data/cities.tsv`, `data/observatories.json`) |
| `src/simulations/SatelliteSimSatStats.cpp` | Satellite Light Statistics panel (`winId = 15`), GPU sweep scheduling, CSV/JSON export |
| `src/simulations/UIPalette.h` | `UI_PALETTE`, `applyUiTheme()`, the theme names |
| `src/text/ui_text_en.inc`, `src/UiText.h/.cpp`, `src/UiTextClay.h` | centralized UI text table and `tx()` / `txc()` lookups |
| `tools/make_icons.py`, `tools/make_cities.py`, `tools/ui_text_check.py` | icon geometry, city gazetteer bake, UI text table validation |
| `shaders/ui.vert`, `shaders/ui.frag` | the UI shaders |
