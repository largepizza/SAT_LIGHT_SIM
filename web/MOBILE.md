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

### What stays as it was

The owner is content with the phone version (2026-12-31): looks that the computers got after 2026-12-28 stay off there. `SatelliteSim::kNewLook` is 0 on a phone and the default of
those settings: sunset colour, cumulus clustering, cumulus shreds, natural cloud bases, altostratus veil, cirrus self-shadow. They are in includes that the phone's
sky and cloud shaders share, so **a new look in `clouds_v2_low.glsl`, `clouds_v2_layers.glsl` or `ozone.glsl` needs a setting with that default**. The storm types
(`clouds_v2.storm_model`) stop at `stormModelNow()`, the sea's glitter at `PHONE_PIECES`. What does come along: true shores in the far north
(`clouds.shore_mask`) and new satellites. To compare two builds: `run.js --phone 360x780@1`, `time set` in the script, `gpu skip sat_orbit_near,sat_near,sat_view` (four
seconds of each frame on the software adapter), and 300 frames before a picture with clouds.

## Who fills in what

`src/Phone.h` is the contract. The desktop build with `SATLIGHTSIM_PHONE=2.75` in the environment and a window of
`2145x990` or `990x2145` is a phone-sized stand-in. Desktop behaviour without phone mode does not change.

## What a real phone said

Galaxy S22 (SM-S901U, Adreno 7xx, Chrome 159), 2026-12-24, the build before this branch (107f0b34), log `S22_run1_potato_old_build.log`
on the owner's PC:

- BC textures are supported; `float32-filterable` is not. 48 textures and 16 storage buffers a stage, 2D 16384.
- Every pipeline of Potato's and Planetarium's rounds compiled in ~25 s (the big sky shader 25.4 s), except
  `sat_occlusion_heavy.comp`: `VK_ERROR_UNKNOWN`. It needs a stand-in or a smaller form.
- The tab is killed ("Aw, Snap!"), in Potato, three runs of three. Few pipelines or many makes no difference.
- With every step sent at once (`S22_run3_probe.log`): it dies among the satellite models with GPU textures 1321 MB, buffers
  231 MB, wasm 1067 MB and 526 MB of files in JavaScript, about 3.1 GB. On a PC the wasm heap goes from 1067 to 1752 MB just after.
  No sky was drawn.

The same phone with `mobile/boot`'s memory work (ee898a95), log `S22_run4_boot_build.log`:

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

The same phone with this branch at df583f9b, `?earthtest=1&trace=1`, log `phone_2026-12-25T04-49-15-282Z.log` in the same folder:

- **Sky and ground are drawn** in all seven views, and every link from the elevation to the picture is alive (the "day" view's
  ground pictures differ from the PC's numbers because their tiles were still arriving).
- Median frame, settled: Planetarium 92-105 ms, from orbit 200-245, Potato 43-47. Program 1,115 MB. The touch controls have to work
  at ten frames a second, not at 30.
- **Both plain visits after it, same log, lost the graphics device** (`VK_ERROR_DEVICE_LOST` in a submit): one after 100 s of frames of
  1.7-1.8 s in Planetarium, one after 180 s at 180-600 ms, each on a frame of about 2 s. The frame's cost is the open problem.
- The log says a few times that two bindings share a sampler but the app binds two different ones: not looked into.

## Three modes

A phone has **Full**, **Planetarium** and **Potato**, on the start screen (`prepareBootChooser`) and in Settings > Display (`phoneSetMode`, `phoneModeShown`).

- **Full is Planetarium with four switches on**, not a preset of its own: clouds, thunderstorms, launch plumes, light beams (`phoneProtoClouds`, `phoneProtoWeather`, `phoneProtoPlumes`,
  `phoneProtoBeams`; settings `phone.proto_*`, the names they had as prototypes, so old settings keep theirs). The switches stand right under the preset (`phoneSwitchRows`), under
  Planetarium and Full. All on is Full, none Planetarium, some, or an edited render scale, "Preset (custom)" with no button lit. The thunderstorms take the clouds with them, and go with them.
- **Potato has no such rows and draws none of the four**, whatever the settings say. Choosing a mode sets all four.
- **The start screen**: a new visitor's card is what the device gets, never Full. A returning one's is the last mode; with any switch on that is Full, and Full then keeps what was
  chosen by hand, as a desktop's "Full graphics" keeps a Custom. `pick=0` is Full, 1 Planetarium, 2 Potato; `SATLIGHTSIM_PHONE_PROTO=plumes+clouds+beams+weather` (in an
  address `+` or `.` between them: a comma ends the variable) outranks the pick.
- **After a loss, Planetarium** (`phoneProtoStart`): a page that starts anew after graphics lost in view, after a visit that died, or as Safe start sets `SATLIGHTSIM_PHONE_PROTO_LOST=1`; what
  was on (the settings, and `proto` in `SATLIGHTSIM_RETURN`) goes off, is saved so, and one line says so, but for whoever then picks Full again or is in Potato. Graphics taken from a hidden page leave all as it was.
- **Off costs nothing**: no pass, no memory, no shader in the start's warm-up (Full waits for Planetarium's shaders; the rest is made after the start, a word on the screen).
- **Full's own shaders are made beside the running picture** (`phoneFullTick`, `SatelliteSimBootChooser.cpp`): when it is chosen, or once the mode below it runs where a start has it saved. Each switch
  has a round of lines in `boot.js` (`warmList`: clouds, plumes, beams, weather; `vkwWarmSoon`): the files are fetched first, then one line a frame is read and handed to the compiler, no more at once than the
  page compiles anyway. A switch makes and draws nothing until its round is there (`phoneOpen`); one opens every ten frames, clouds first. The clouds' line on the screen counts the round.
  A page that starts with Full saved asks for them 15 s after its picture, so its first seconds compile nothing; the line on the screen stands from the start. The satellites' surroundings
  come after them (`webLateShaders`). A pipeline that is in no round is made at its first use, which may hold a frame: a new shader of the four needs its line there (the
  log's `first use:` with no `pipeline ...` line before it).
- **The first opening's notice** says on Planetarium and Potato what Full adds (`PhFmtLightMode`).
- **No desktop mode**: Low to Ultra march the clouds by indirect dispatches. Settings saved with one of them, or a Custom with a clouds' march in it, start in Planetarium (`phoneLightModeOnly`); Settings >
  Performance has no knockouts there. The harness still sets any (`preset Low`; `preset Full` is the phone's), and `SATLIGHTSIM_PHONE` on a PC does too.

**The desktop has this set too** (`display.lite`, the preset Lite; `docs/subsystems/render-pipeline.md`, "The sky without cloud
code, and Lite"). Code about the picture asks `phoneSet()`; code about the device (interface, memory, watchdogs, short
dispatches) asks `phone::active()`.

## The interface

`SatelliteSimPhoneUI.cpp`, in place of the corner panels, the popups and the selection's panel; the hooks in
`SatelliteSimUI.cpp` are all behind `phone::active()`.

- **Units.** In phone mode Clay lays out in CSS pixels: `UIRenderer::layoutScale()` (= `phone::density()`, 1 elsewhere) is
  applied where quads, glyphs and scissors are recorded. `UIInput`, Clay boxes and the harness's `ui` commands are in layout
  units; `phone::touches()`, `safeArea()` and `UIRenderer::uiAt(x, y)` are framebuffer pixels. `fs()` never goes under 13.
- **Who has a finger.** `uiAt()` asks last frame's layout whether anything pressable, a sheet or a window is there; the
  gesture code marks the touch `ui` from it. `UIRenderer::touchFrame` then turns that finger into Clay's pointer: the press
  is held back until the finger lifts on the spot (a tap), an up-and-down move scrolls, or pulls the sheet that claimed it
  (`touchClaim`), and a sideways move starts on a `TouchZone::Slide` (sliders). `TouchZone::Press` presses at once.
- **Fingers are followed by their events, not by where they are now** (`UiFinger`). At ten frames a second a whole swipe fits
  between two frames: read by position it was a tap where it ended. The frame a finger lands in decides nothing; a finger
  that is gone already stays for the frame or two its movement takes; its speed comes from the events' own times.
- **The stick and the climb, boost, gyroscope buttons** (`phoneHolds`) own their fingers (`touchOwn`), beside a finger that looks.
  What a finger holds is decided once, where it lands, against the controls as they were last drawn, and **the controls stand
  still while one is held**: moved from under a thumb, the stick read a push nobody made. Flying does not call the bar back.
- **The boost button is 0.4 of the boost key** (climb x4, stick x2.5; `touchBoost`): 110 km up after 4 s from the ground, 76 km after 2 s
  with the key. The owner approved the speed on test pages whose clock ran at a third to a half of real time (a fixed 1/60 s a frame,
  up to site_n13); a harness page needs `args=--fixed-dt%2C0` to play in real time.
- **A selection made while flying shows as the name at the top only**, no sheet: its peek would lift the controls. A tap there opens it.
- **At rest** the time bar and the menu button fade 5 s after the last touch. A tap on empty sky closes the sheet, else
  hides or brings back everything: whoever picks in the sky calls `phoneSkyTap(picked)`. It goes by how the bar stood when the
  finger came down (a tap is known 0.3 s late). A tap where the faded bar was brings it back and picks nothing.
- **The sheet** has one page at a time (menu, places, time, view, constellations, selection) and three heights; a flick goes
  to the next one, a downward flick at peek closes it. It is at the bottom in portrait, at the right in landscape. A new
  selection opens its page at peek, its buttons at the top; closing that leaves a chip with the name. At peek the page is at its start again.
- **Windows** (Settings, Missions, ...) cover the screen with a back button; the one opened last is on top
  (`PhoneUi::stack`). `phoneBack()` closes the topmost thing and says whether there was one: the phone's Back button calls it.
  An event's card comes first (`eventWinBack`: a question is answered No).
- **Sizes.** `touchMin(v)` makes a control 44 high; `phoneTarget()` inside an element reports it as pressable, and
  `tools/harness/ui_phone.py` fails anything smaller, overlapping, cut or off the screen, a command that failed, and a
  view without the target it is named for (`SHOWS`): it once passed 502 views of which some showed another page. `--sizes 780x300` is
  Chrome's window on its side.
- **Lists.** A drag scrolls the list under the place the finger came down, wherever the finger goes. A box that contains a
  scroll view must not be clipped vertically itself (`PhSheet`): Clay then gives the inner one its full height and nothing scrolls.
  Boxes that only cut their text are taken out of Clay's hit list before a drag (`UIRenderer::beginFrame`), or a row's name would hold its list still.
  `phoneNarrow()` turns rows of a window into columns below 620 px of width.
- **A window closes when a button in it moves the view** (Watch, a bookmark, a place): the view is what was asked for.
- **Not on a phone**: key bindings, video export, photo mode, cinematics, the lobe explorer, issue reports; and the Sun's Fury with
  everything of it (the owner, 2026-12-25): no breakups or collisions, no tracker, tab, notice, event or bookmark, whatever a settings file says
  (`kesslerEnabled`), so its world is never computed. Every constellation stays, whole. Photo mode opens from nowhere (`photoWindowToggle`);
  the menu's "HQ photo" is a picture of the screen and stays. `kessler_fireballs.comp` stays too: it draws meteors, comets' heads,
  the Moon bases' glints and launches.
- **Weather** is a page of storms (`phonePageWeather`: those near and the strongest anywhere, a button each that takes you to it), there while the storms are
  drawn (`weatherHidden()`). The Weather window (radar, controls) and its Settings tab stay closed on a phone (`weatherSettingsHidden()`): next to nothing in them works there. The menu's tiles are a list of names, so one can be left out.
- **A twilight launch is watched** like any other: beside the pad at lift-off, or from 12 km where a plume is drawn (`twilightWatchS`). The
  desktop's light modes keep the pinned row's Watch disabled.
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
  a wrong sign of the screen angle turns the picture over and fails it. A drag beside it takes the heading from the rolled
  picture (`touchGrab`): a hand holds a phone a few degrees askew, and 10 of them sent the view 30 off. The compass is believed below 20 km over the ground; higher up,
  or without one, the heading the view had is kept and the phone's turns count from there. A drag moves the heading only. The
  filter is slow for noise (0.1 s, longer when zoomed in) and quick for a turn, so the picture is under a degree behind in a slow turn, one or two in a fast one.
  Track wins over the sensor. A sensor silent for 3 s is turned off with a word (`kGyroWaitS`; not
  while iOS asks), or the button would stay lit over a view that no longer turns.
- **Beside an object it stays in the middle, in the same frame** (the owner, 2026-12-26: satellites "lag behind the camera rotation").
  Go to leaves the aim on when it lands on a phone (`followAimLock`; the desktop frees it), and a drag takes the eye round the object. With the
  gyroscope on, the eye goes round to the side from which the object is straight ahead (`gyroRound` in `updateFollow`): the picture's
  direction is the phone's, the place follows from it. The stick then nears it, and sideways, like a drag, goes round it. "Aim"
  off = look about from where the eye stands. Why the aim holds: freed, the view was only eased back onto the object (0.1 s), so it
  trailed the finger for as long as it moved.
- **Go to with the gyroscope on moves the eye and leaves the view's direction to the phone** (the owner, 2026-12-25), out, beside the
  object and home again. The attitude is read against the axes (east, north, up) of the place Go to began from, held on the Earth
  (`touchGyroHold`): under the eye they would turn by up to ~20 degrees on the way to a satellite. The last 20 km of the flight go round to
  the side from which the object is straight ahead (`followGyroFar`), wherever the phone points by then. Beside it, with the aim off, the eye keeps
  its place against the same axes, not in the object's own frame, which turns 4 degrees a minute: so a still phone keeps the object in the
  middle, the Earth goes by below and tilts as it does, and coming home ends on the very axes it began with. Left up there
  ("Stay here") the axes go along with the eye and come level below 20 km. With the gyroscope off, Go to is what it was.
- **Landing on a phone**: the second half of the arc goes by the distance to the object (a constant ratio, easing out) and turns to
  the landing's side over it; an object below the observer's horizon is met from behind and a little above, not on the line through
  the Earth. Measured at 30 frames a second, ground to the ISS on the far side: the eye went round it 165 degrees in the last frame,
  now 6 at most; from one satellite to the next it landed 64 degrees off the middle, now 0.
- **Permissions.** iOS asks for the sensor from a tap: `touchend` asks again if the app's own request came a frame too late. In a
  page inside another page (itch.io) the outer one must allow `accelerometer; gyroscope; magnetometer`.
- **Back** closes what is open, then leaves Go to, Track and the selection, and only then says "Back once more to leave". It takes a
  `CloseWatcher` where there is one, else a history entry; both need a touch first, so Back straight after loading leaves at once.
- **Testing.** Desktop: `SATLIGHTSIM_PHONE=2.75`, the mouse is one finger, and the harness's `touch ...` commands play any
  gesture and any attitude (positions in CSS pixels; `slip_deg` is how far the held point ended from the finger). Browser:
  `node web/tools/run.js --phone 360x780@2.75` with `web/tools/input.js` for real touch events, turns of the screen and tilts.

## Memory

A phone's browser gives a page no error when it uses too much: the tab is gone, with a grey face. The S22 (8 GB) took the
page away at about 3.1 GB of its own account (graphics 1,550, program 1,070, files and JavaScript 530 MB), in the step where
the program's memory jumped by 700 MB. So the peak counts, and the start is where it is.

**What a start holds**, MB. "Page" is the page process's working set in Chrome on Windows, "program" the wasm memory (it never
shrinks: only its peak counts), "graphics" the runtime's own account of textures and buffers. None of it is a phone's
number: Android shares and counts differently.

| | page, peak | program | files + JavaScript, peak | graphics | account: peak, later |
|---|---|---|---|---|---|
| **Software adapter, 990x2145: no streamed terrain** (too few textures) | | | | | |
| Potato, before, no BC | 3,230 | 2,047 | 1,330 | 1,680 | 5,030, 4,400 |
| Planetarium, before, no BC | 3,215 | 2,047 | 1,500 | 1,665 | 4,910, 4,080 |
| Planetarium, before, BC | 2,718 | 1,688 | 1,440 | 1,346 | 4,040, 3,090 |
| Potato, phone | 1,415 | 895 | 330 | 797 | 1,810, 1,750 |
| Planetarium, phone, BC | 1,418 | 895 | 440 | 787 | 1,780, 1,740 |
| Planetarium, phone, ASTC instead | 1,449 | 927 | 380 | 788 | 1,810, 1,760 |
| Planetarium, phone, neither (.jpg) | 1,424 | 995 | 390 | 866 | 1,930, 1,920 |
| Planetarium, phone, BC, 1080x1947, before 2026-12-25 (a file counted once) | 1,170 | 903 | 210 | 705 | 1,620, 1,620 |
| the same, now | 920 | 678 | 160 | 705 | 1,350, 1,350 |
| **A real card, 1080x2126, streamed terrain and streets, a tour of six places** | | | | | |
| Planetarium, before, BC | (not read) | 1,724 | 1,130 | 2,006 | 4,850, 4,110 |
| Planetarium, phone, BC, at the first view | 1,192 | 903 | 290 | 1,027 | 2,020 |
| the same, after the tour, with models seen | 1,705 | 1,032 | 680 | 1,340 | 2,630, 2,500 |
| the same, 10 s after the last model | 1,180 | 1,032 | 40 | 1,145 | 2,210 |
| Los Angeles from 300 m, before 2026-12-25 (a file counted once) | 1,350 | 988 | 70 | 1,038 | 2,060 |
| the same, now | 1,160 | 835 | 30 | 1,038 | 1,810 |

"Account" = program + files + JavaScript + graphics, the sum the phone's own log gives. Aimed at was 1.2 GB
settled and 1.6 at the peak; it is not reached: 2.0 to 2.6 with the streamed terrain. The old build died at 3.1 by the same account.

**What makes it so** (a change that undoes one of these is felt on a phone only):

- `Sat.phone` (`page/diag.js`) is known before the program starts; `phone::active()` reads it. 192 MB of wasm memory at the
  start instead of 768, 22 workers instead of 36 (the first frame asks for 19 at once: with 14 it logged "thread pool is exhausted", and a burst that is
  joined while a worker is missing never ends), 4 threads a burst instead of 8, 2 pipelines compiled at a time.
- **The phone's own maps** (`tools/phone_maps.py`, part of `build.py`; nothing committed): `phone/` lies over the app's files on a
  phone, one mip level smaller (elevation 7,500 wide: the streamed tiles have the detail); `phone.astc/` over that, the
  compressed ones in ASTC 4x4: nearly every phone has it (the S22 has both, and read the BC7 set until 2026-12-25). Decoded, the two differ
  by 0.07 - 1.2 of 255 on average, 42 at most (day map 52 dB, night map 55, the city lights' detail 42). The pack holds no second BC
  set for phones (`pack.py`): one with BC alone takes the app's own full-size files, 3 - 4 times the texture memory of these maps, and
  a device with neither the small `.jpg` ones. The ASTC set needs `pip install astc-encoder-py archspec`; without it `pack.py` stops (`--test`
  packs all the same). Streamed pictures of the ground are packed while running, BC7
  where there is BC, else ASTC (`SatelliteSimGroundImagery.cpp`: `giBc7`, `astcBlock`).
- **Who counts in a map's full size there** (a shader with a fixed level or a texel's size written as a number reads a phone's map one level, twice as wide, too coarse). Only the weather's cloud picture is measured,
  the rest is read from the code, not measured, and left as it is:
  - the weather bake: the cloud picture lacks two levels, and `weatherEvoPC` counts them (one number for the shader's three maps: water and elevation, which lack one, are read one too fine);
  - the city light under the clouds (`phone_cloud_map.comp`): by `textureSize`;
  - too coarse: the Earth in rough mirrors (`earth_env.glsl`, 4,900 m a texel), planet discs close up (`planet_disc.frag`, 1024 x 512), the height of the relief (`tdDemAt`, level 3 of the elevation: over 43 km, not 21), the
    big sky's fixed levels (`sat_sky.frag`, which a phone's Planetarium does not draw). These are the desktop's shaders: to be put right from the C++ side or in a phone's variant;
  - right: the phone's sky (day, night, Milky Way), the terrain's slopes, the water map's scale, the CPU's reads (sizes from the files), the Moon.
- **Reserving is using** in wasm: no memory is only address space. A `reserve()` for the worst case is a leak here (Kessler's
  5 million pieces were 560 MB). `satOrbits`, the pool and the staging buffers grow by what is asked for.
- **A table the shaders read is not kept on the CPU** (occlusion masks: file, map, types, shadow copy were four of them).
- **Uploads go in pieces**: 4 MB in the app (`VulkanContext::uploadBuffer`), 8 MB in `vkwgpu` (`putBuffer`, `putTexture`), and a
  wait for the card every 16 MB, or the graphics process holds a second copy of everything at once.
- **The largest block first** (`rosterReserve`): the satellites' list, 150 MB, is taken before the maps are decoded. Taken after them it fitted none
  of the holes they had left, and the program grew by all of it.
- **No whole copies while loading**: the roads (43 MB) go from the file to the card 4 MB at a time, the Milky Way is worked out row by row and sent the same way
  (it was three copies in one go; its bytes are the same, by a hash over all levels).
- The sample points of the shadows between a satellite's parts (32 MB, 7 more in graphics) and the masks go once the models are loaded: `satOcclusionMode` is 0 on a phone whatever
  the setting says, `satLobeVisibility` answers "nothing hidden" without them, and the shaders' lobes say they have none.
- Buffers for what goes to the card: the frame's ring starts at 2 MB (8 on a desktop), its pieces at 1 (4) and go back after 240 frames without use, Kessler's at 2 (16); the interface's
  start at 12,288 vertices and double when a frame asks for more, up to 65,536 (`UIRenderer::makeBuffers`).
- The plumes' brick atlas (16 MB) is made with the first plume that has a brick and goes 900 frames after the last; the ice crystals' table (11 MB) is not
  loaded: only the desktop's clouds and rain read it, and they have an answer without it.
- **Shader modules are let go** once every pipeline made from them is there (`dropModules`, `vkwgpu/resources.cpp`). While the page holds one, the browser's graphics process
  keeps its parsed program, in 80 KB blocks: 232 MB of its own memory with them, 47 without (PC Chrome, `--memdetail`; 99 and 45 when the browser had the pipelines on disk). Nothing needs one afterwards: a new pipeline
  opens its shader's file itself, as before, and one the app still holds open (`Module::open`) or that makes pipelines while drawing (a bias set there) stays.
  Four go in a frame, not before 10 s without a compile. A slow frame's line in the log says how many were made, read and let go in it (`VKWGPU_KEEP_MODULES=1` keeps them all, to compare).
- **A satellite's record is 76 bytes, not 104** (`SatOrbit`; 43 MB of the list): the four sines and cosines are worked out at the upload, their one reader,
  with the same function from the same angles; the two numbers of a record that lives elsewhere (Kessler, launches) share a place.
- **Launch records go in runs**: a leap of years changes a slot here and there, 16,380 copies of 64 bytes in one submit (245 ms on an S22). Slots up to 33 apart are
  joined, and what has no room in the stage goes with the commands, 64 KB at a time (`vkCmdUpdateBuffer` from the list last sent).
- Files: three at a time, 32 MB in flight, dropped from memory a second after they are closed. Dropped means `transfer(0)`
  (`webFiles.free`), for the pieces a download arrives in too: left to the garbage collector, 84 MB of them stayed for minutes.
- **`v = {}` keeps a vector's memory** (it assigns an empty list): `freeMemory(v)`. The maps' pixels and the 37 MB of masks stayed that way.
- The launches' element rows are made on first use (63 MB as one table), and Kessler's world is not computed before it is
  needed: a week of app time before the storm, or a break-up the visitor asks for (67 MB, and the work).
- The roster and Kessler's world are made once, not twice (`applyConstMitigation` before `buildOrbits`).
- Models at their full-resolution targets (4x MSAA, 200 MB at 1080x2126, of which 130 are the G-buffer's samples: those only where
  the models are, "The models' G-buffer" below): made when the first model is in view, given back
  10 s after the last one drawn is out of view **and** more than 4.5 km away (1.5 x the distance models start at; `meshIdleS`, `meshHeldSat_`): looking away
  from the ISS and back finds them there. A reflector 1.5 pixels wide in the sky counts as one.
- `sat_occlusion_heavy.comp` is not built on a phone: the S22's driver fails on it. Its types take the ordinary shader.
- The launches' first 4,888 batches are built behind the running app, the most urgent first, not during loading.
- The noise volumes are 96^3, the clouds' weather cube 512: a cloud mode chosen on a phone is coarser. Not tested on one.

**Does it go on growing?** (2026-12-27; the S22's test page went from 706 to 1,092 MB.) One page, the same circle again and again: Go to the ISS, a hop, home, Sydney, 230 days there and
back, 1 h/s from 300 km, clouds on and off. A PC as the S22, MB; "in use" is what `malloc` has given out (a counting build), "taken" `sbrk`, "heap" the wasm memory:

| after round | in use | taken | heap | in use, loops streamed | taken | heap |
|---|---|---|---|---|---|---|
| start | 666 | 835 | 848 | 627 | 804 | 836 |
| 1 | 759 | 899 | 995 | 696 | 868 | 964 |
| 2 | 768 | 963 | 995 | 704 | 868 | 964 |
| 3 | 821 | 1,027 | 1,123 | 708 | 868 | 964 |
| 4 | 913 | 1,155 | 1,251 | 721 | 868 | 964 |
| 6 | 952 | 1,284 | 1,380 | 728 | 868 | 964 |
| 7 | 954 | 1,284 | 1,380 | 727 | 868 | 964 |
| 10 | 954 | 1,284 | 1,380 | | | |

It is a high-water mark, not a leak. The large steps were the ambience's loops: a harness page is muted, a muted engine is "offline", and offline each loop is decoded whole when its layer
is first heard, 12 to 21 MB, and kept: some 230 MB after six rounds. **A player's page has always streamed them**, so this was the test page's own growth. A phone's page streams them now in both cases
(`AudioSystem::loopsDecoded`); the files stay open for it, 15 to 66 MB in JavaScript. The rest of the rise is launches (60 MB come and go with a leap in time) and the ground's tiles.
Between "in use" and "taken" lie 130 to 330 MB: mimalloc takes blocks of 16 MB, twice as large after every eighth. Another 96 MB at most, which nothing has touched, are the browser glue's
growing ahead (`MEMORY_GROWTH_GEOMETRIC_CAP`). One first block of 512 MB and steps of 32 MB left 855 taken instead of 868: not done.

**Just after the picture** (2026-12-28, PC Chrome as the phone, Full, one run each before and after). Two things happen, and only one is memory:
- *The number for "taken" steps up by about 100 MB* 2 to 3 s after the picture. That is the glue's growing ahead: the launches' worker (`LaunchImpl::keepRivals`, the first plan of the launches) asks for
  12 MB more than there is, the rule adds a fifth. The step takes 1 to 5 ms, and the page's resident memory rises by 8 MB with it. The plan itself holds some 33 MB and stays. A smaller step would only change the number.
- *The browser compiles a function anew, optimised, after a few calls*, on a worker, and that takes memory by the function's size. A function counts by its length, so a very large one is due after four or
  five calls, however seldom it runs. `harnessExec` (618 KB, every command of a test page) took **199 MB for 1.45 s** beside the first picture, `buildSettingsJson` (252 KB, each player's autosave every 4 s)
  112 MB for 0.46 s about 16 s after it, `harnessStateJson` 103 MB for 0.4 s. Such functions are now in pieces and made small (`SAT_SELDOM`, `SAT_OWN`, `SAT_OWN_JSON` in `SatelliteSim.h`; a new command's block in
  `harnessExec` starts with `return SAT_OWN` and ends with `}();`): the largest left takes 23 MB for 0.09 s (by size `launchFillVisuals` or `recordCompute`, 90 KB each). The page's resident peak in the first 2 s went from 1,022 to 805 MB.
  The PC's times; a phone's were not measured. To see it: Chrome's tracing with `disabled-by-default-v8.turbofan` (`absolute_max_allocated_bytes` in the `V8.TF...` events).

The same tour on the build of 2026-12-27 before these cuts and after them (PC Chrome as the phone, MB; before -> after): the page's resident memory 1,121 -> 955 in Planetarium and
1,081 -> 935 in Full, the program in use 756 -> 644 (taken 766 -> 725), graphics 1,080 -> 1,039 and 1,309 -> 1,268, the graphics process's own allocations 99 -> 45. The median frame is the same 33 ms.
`MIMALLOC_ARENA_RESERVE=0` changes nothing (644 of 725 with and without): not set.

What is left, largest first (graphics, MB): models' targets 201 while one is in view, terrain clipmap 132, screen-sized images ~130,
satellites' orbits 85, streamed heights 63, pictures 48, visible list 51, model buffers 48, streets 43, roads 41, masks 37.
In the program: orbits 116, the types' own copies of the models 47, launches' batches 46. Not done, and what each would take:
the visible list for as many satellites as can be drawn instead of all 1.39 million (it must grow before it is full: no satellite is left out), one model definition for types that share a model (47), the clouds' buffers
not made in Planetarium (about 55). The next lever is the canvas: at 2/3 of the phone's pixels the
screen-sized images are 45% (~180 MB less with a model in view), at the price of sharpness.

**What a later step takes** (real card, 1080x1947, streamed terrain; the program's memory, MB: 739 after the start). It can grow to
4 GB, and the page then stops with "has used all the memory this browser gives a page" and a button to start again (`web_no_memory`,
`vkwgpu/platform.cpp`). A phone ends the tab before that, at about 3.1 GB of program and graphics together, with no message; the next
visit shows the notes. Neither is new: the build before 2026-12-25 grows the same way.
(A phone has neither of the two: "Not on a phone".)
- The Sun's Fury: 1,250 on its day, 2,600 for the 30 days after it, 3,500 for 100, where the replay stands still. Of the 950 the engine
  accounts for at day 30: death buckets 249 (12 if stored sparse), the journal 133, launches' batches 81.
- Photo mode: 2,080 after the first photo (3000 x 2000), 2,470 after the second, 2,610 after one of 3200 x 3200, never given back.

**A file that does not come** (`page/files.js`). A connection that breaks, before the answer or in the middle of the bytes, is asked for again
after 0.5, 1 and 2 s and then every 4 s; what had come of a part is kept, and left out of the next answer. 20 s without a byte count as broken.
From the fourth try on it waits until the page is looked at, and up to 10 s for a connection. **While the app starts it never gives up**, nor
on a file asked for then: the loading screen says "No connection to the server" and goes on when it is back. (An S22's start of 2026-12-25 lost its connection
for a minute, went on without two maps and showed a black Earth.) Later on, the fourth failure ends it, as an answer of 404 always does: the
open fails (EIO), the log has `[files] <name> is missing: ...`, and an open 10 s later asks again. **Except the shaders**: a mode chosen in play opens them then, and the app cannot go on
without (an EIO ended it with "Cannot open shader"), so they are waited for as at the start, with the same words over the picture (`webMust`, `webLate`). Bytes that do not inflate, or too few of
them, are fetched anew past the browser's cache, three times. The page's own files (`need`, boot.js) are waited for in the same way.

**Switches in the address** (each works on a desktop): `phone=0|1`, `nobc=1`, `hide=feature,feature`, `limits=name:number,...`,
`heap=MB`, `workers=N`, `prewarm=N`, `maps=0` (the app's own maps), `diag=0|1`. `run.js --memlog --q "phone=1&nobc=1"` measures.
- **One copy at a time** (`oneCopy`, `web/page/boot.js`): a tab that starts tells the older ones over a BroadcastChannel; they go to
  a small parked page, which gives their memory back, and a tap there takes the app back. An S22 with two tabs at 2 GB each lost
  the new one without an error (2026-12-24). Phones only.

## Frames and the start

What the page's own thread does in a frame, and how it waits. Measured on a PC with that thread 4 times slower
(`run.js --cpu 4`; workers and the graphics card keep their speed), never on a phone. San Francisco, Planetarium, density 3:
own work 26 -> 17 ms a frame, the 99th percentile 135 -> 45 ms (2 s samples). A start: 12.5 -> 7.6 s from "Buffers" to "Starting".

- **One frame on the graphics card** (phones, `vkwgpu/commands.cpp`): the next frame goes over with the last piece of the one before.
  With two in flight the S22 showed them in pairs, 900 ms then 30-60 ms, and the picture answered input two frames old.
- **A wait sleeps** until the browser says the work is done; it does not spin. After 5 s it logs "waiting for the GPU for N s now".
- **The report**: "frames:" every 10 s while the page logs (`phoneReport`): median and worst frame, GPU, wait, own work, the
  sections that cost most, render size, memory, minutes since the start; which composite, the flames' and the engine lights' share of the screen,
  satellites (the visible list's length: those near the picture, or all over the horizon where `view_list`'s last number is 0), models and their share (0 with none in the picture), pieces of the ground. In the browser also the submits a frame and the eight kinds of submits the
  GPU spent most on (named by their first and last pass: ms a frame, how many a frame), and the middle time of one whose work never changes at one
  picture size (`flare_blur_two`, alone in its submit): if that one grows, the phone's clock has dropped. A submit's time runs from the end of the one
  before it to its own, as the browser tells it (`vkw_spent`, `flight.h`). Two numbers a kind, at least - at most: the news reaches the page's own thread, which is
  busy recording the next frame, so the at-most time of a frame's last submits, "(present)" and "(copies only)", holds the program's own work. On the S22 (2026-12-26, 93 lines
  of the log) the present's was 3.6 ms + 0.30 x `app.submit`, whatever the GPU did: its copy to the canvas costs 3.6 ms at the most. (Without the copy, `VKWGPU_DIRECT_PRESENT=1`, that phone flickered.) The browser may tell of several in one moment; the first then has the
  time of all, and the line says how many of a hundred came so. On a PC, whose submits take hundredths of a ms, 60 do and the list means
  little; it is for a GPU that takes milliseconds over one. The same-work time counts only submits that came back alone (0: none did).
  With `trace=` in the address the line ends with the place (`phonePlace`): latitude, longitude, height, view, date, as the harness commands that lead there. So do the
  recorder's lines on slow submits, slow frames and a lost device. Without `trace=` (a public build) no place is written anywhere. A slow submit of the points in water gets a second
  line when that frame's counts are back: how many points it was given, their pixels, how many without a number, and how far the draw went.
- **Launches**: missing batches are always built by the job thread; the walk's result stays while a job runs.
- **Stars** turn in slices: the brightest every frame, a sixth of the others, as long as the sky turns under a quarter pixel in the
  six frames and nothing else that lights them moved. A jump does all of them at once.
- **Storms** with the clouds off (thunder and rain still need them) are updated after 2 s of sim time, not every frame.
- **The interface's buffers**: `vkwHostUsed` tells the layer how much of a mapped buffer holds something; 30 KB are compared, not 5 MB.
- **Heights the CPU asks for** (`rawR8At`: pads, landings) come from `KeptR8`, 16 x 16 blocks of 0-8 bits a texel, exact, 11 of
  35 MB. The page drops a file 1 s after its last reader, so each lookup used to fetch and unpack 28 MB again.
- **The start** works beside the page's thread where it can: the Earthshine tables from `main()` on, the Kessler world after the
  first frame (as after a player's breakup). No pipeline-cache file: its key read every shader, 17 MB, twice.
- **Asking for a pipeline early never waits** (`vkwReady`): it builds beside the page also after the first frame. The satellites'
  surroundings (`SatEnvProbes`) are the warm-up's last round, behind the running app: built on the spot they held the first look at
  a satellite for 2.2-6 s. A phone asks for them once the ground has arrived (`webLateShaders`: 15 s after the picture at the
  earliest, 60 s at the latest, at once when a model is drawn): beside the first arrival their 6.5-10 s on an S22 took part of its frames
  (`env=SATLIGHTSIM_LATE%3D0` in the address: at once, as before). A shader
  in no round counts as there (`webPipelineMade`), so what a phone's mode draws with has to be in one.
- **Every step has a name on the loading screen**; a new slow step in `init` needs its own `bootStatus`.
- `files.js` fetches ahead in the order of `first.json`; two lanes take the small files alone, or 400 of them wait behind the maps.

## Sound

It does not depend on frames: a thread mixes 200 ms ahead and the browser's audio thread plays that (`src/WebSound.h`; why and the numbers:
docs/subsystems/sound.md, "In a browser"). With `test=1` the log has a line every 60 s, 10 s after a gap: `sound: 0 gaps (0 ms) in 60 s, 181 of 200 ms ahead, mixing 13.1
ms a second, the browser's delay 210 ms` (a PC's; a phone's is not known yet). A gap makes it mix further ahead (at most 1.2 s), so "of 300" says that it ran dry once. A tap is heard
that much later: what is ahead, and the browser's delay. A harness page is silent unless its address has `args=--sound`; a player's page needs nothing.
`env=SATLIGHTSIM_WEB_SOUND=old` is the way before, to compare; `=400` begins with 400 ms ahead. Sound starts with the first touch, stops while the page is hidden
and goes on where it was.

## When a start fails: the notes

`page/diag.js` writes each step as it begins to localStorage (step, seconds, memory, the shaders being built, the device and its limits).
If the last visit neither got through nor was left, the next one shows where it stopped before it loads anything, with **Copy
details**, **Start** and **Safe start** (Potato, one session). `?diag=1` always shows the last visit's notes, `?diag=0` never.
Nothing is sent. **Graphics the browser took** (the page is hidden, or was within the last two frames, or the message is "A valid external
Instance reference no longer exists": Chrome's own graphics process went) are no crash: the page starts itself again over `again.html`, which
waits until somebody looks and the server answers, and comes back to its place, time, speed and mode (`startOver`, boot.js; `satWhere` and
`SATLIGHTSIM_RETURN`, SatelliteSimBookmarks.cpp; kept in sessionStorage). What was selected or followed is not kept: the eye stands
where the camera was. **A loss in view** does the same, with "The phone's graphics stopped. Starting again where you were.", but is written down as a crash ('stopped: The graphics device was lost'), and
the next page keeps the lost one's notes below its own instead of asking (`Diag.follows`). Once only, until a page has run well for 60 s: the second one gets the button below.
A second lost graphics device or a full memory shows a page with **Start again**, and the notes then hold 'stopped', which
leaving the page does not overwrite. Tested by crashing a tab (DevTools `Page.crash`) in Chrome on Windows. In
a frame of another site (itch.io) the browser may refuse the copy: the text is then selected, for its own Copy.

**Near misses.** On a phone the flight recorder (web/vkwgpu/flight.h) writes a line for every submit that took more than 250 ms (`VKWGPU_NEAR=<ms>`), once it is done, and for every frame of more than twice that:
`flight: slow: #26954 frame 1240 took 640 ms, 0 more came back with it; 5900 m up, 2100 m/s, 11 bakes, 21 uploads: ...` with what was in it; the frame's line has the program's own time, its three longest submits and what was neither.
"a to b ms (the page was busy)": the news came late, b may be too much. Many that came back with it: the page or the driver held them all, not this one alone. Three lines a second, 400 a visit, in the
page's notes too. Nothing is measured but the end of each submit, which the recorder always had.

**The test log is whole.** With `test=1` a page keeps the lines it cannot send and sends them later, or its successor in the same tab does, as
`A (-12.3 s) ...`: so long before they arrived. `page: hidden`, `visible`, `online`, `offline`, `freeze`, `resume` and `pagehide` are among them.

## Trying it on a phone

On a cable, with USB debugging on: `node web/tools/serve.js`, `adb reverse tcp:8080 tcp:8080`, then `http://127.0.0.1:8080/` in the phone's
Chrome. The server listens to this computer only; an address after the port makes it listen on a network, where a phone would
refuse WebGPU without https. `chrome://inspect` on the computer shows the phone's console. A site online: README.md, "Publish".
With `test=1` the page sends its console and the app's own log lines (marked `A`, with a `frames:` report every 10 s) to the server's log.

## The picture

- **Points of light** are drawn in the eye's pixels. A phone's pixel is ~0.63 arcmin at 30 cm, a monitor's ~1.5 at 60 cm:
  `SatelliteSim::pxScale()` = `phone::density()` / 1.2 in steps of 0.05 (2.3 on an S22), automatic, or set in
  Settings > Photometry ("Point scale (0 = by screen)", `photometry.point_screen_scale`, 0 = automatic). It scales the points' sigmas, the bloom's
  and glare's buffers, the planets' discs, the water's streaks and the orbit lines (quads: WebGPU's lines are 1 px). Peaks
  stay, so a magnitude has its look and its light per solid angle of sight: 54 stars at 2.3 against 1, median ratio
  1.02. Anything new that is a size in pixels takes `pxScale()`.
- **City sprites** would cover the city 2.3^2 times over: 1/2.3 of them stand, each at 1/2.3 of its light
  (`city_sprites.comp`). Los Angeles' ground is then 9% brighter than at scale 1 (57% without).
- **The background** renders at `display.render_scale` (0.25 - 0.5 automatic, from the lowest up; 0.4 with it off) into images of 65%
  of the screen (`skyTaaOutWanted`: 1.5 / 2.3), where the temporal resolve works, and is stretched to the screen; points, glare and the interface have every
  pixel. A step of the scale moves a viewport: nothing is made again.
- **Automatic resolution** (`updatePhoneResolution`): the median GPU time of 24 frames (or of 1.5 s, at least 5) against 80% of the frame at 30 fps.
  Without GPU timers the browser's is the time from a submit to its end, less what waited before it (`vkw_gpu_ms`). A
  step up that has to be taken back doubles the wait before the next try. One frame over 500 ms and it is at the lowest at once: a
  driver ends a job of about two seconds, and the device with it. While frames take over 200 ms, or use new shaders, each pass is
  a job of its own (`web/vkwgpu/commands.cpp`). At the lowest scale and still over: the satellites'
  positions every second frame (`PhoneRes::stagger`; at real time, the eye still, the view turning under 3 degrees a frame). What follows the sky's brightness does not hold that off: with the
  clock running it changes every frame, and until 2026-12-25 the rest never came, wherever one stood. Nor does a model, unless it is in the picture and moves in it (`meshesMove_`, over a
  quarter of a pixel a frame): a pad's tower counted from 1.4 pixels up, in any direction. `state.satellites.second_frame` = [on, frames without the passes, a model holds it off, points
  would be seen to go in steps].
  The points are then in their old places for a frame. That does not show where they move less than a pixel of the page a frame, and otherwise the rest waits (`phoneRestShows`): an eye above 270 km (satellites pass
  it as near as they like), a narrow field, a meteor or a rocket's light that is quick. Filmed on a PC frame by frame (540 x 974 for 360 x 649 of the page), rest forced on and off: from the sea at 30 frames a second points lag
  0.2 px (90 in 100), at 15 frames 0.2 (99 in 100: 0.55); in a turn of 10 degrees a second over San Francisco at night the same number of points in every frame and no difference; with a field of 10 degrees 1.6 px;
  a satellite crossing an eye at 550 km goes 7.8 0 7.3 0 px instead of 3.8 3.7 3.5 3.5. The last two are what the rest now waits for. `SATLIGHTSIM_SECOND_FRAME` in the address / `gpu short second=`: 0 never, -1 over budget
  only (default), 1 with time to spare too, 2 even where it shows. Potato rests too (it has one size, so it is the only thing it can give), and a selected satellite does not hold it off; one the eye rides does.
- **With the clock stopped the city glow does not keep them awake.** It eases out with 2.1 s behind a town, and two frames are alike to the last bit only after some 40 s. Until then every satellite
  was made again in every frame (2026-12-27, an S22 at 14,600 km: 35-37 ms a frame after a fresh start, 55 ms and no rest for 29 s after a town by night). What the naked-eye gate moved by under 0.3% (0.003 mag) since the list was made does not count now
  (`phoneGateStep`), and where only that light eases they rest every second frame, as with the clock running.
- **What keeps them from resting is in the log.** With the clock and the eye still all of them should rest. Where they have not for 60 frames, one line (at most every 10 s) names the condition, or each
  input that differed from frame to frame by the line that hashes it: `phone: clock and eye still, but the satellites did not rest for 60 frames: SatelliteSim.cpp:4311 (4 B) changed 60 times` (`phoneRestSay`).
- **Field of view**: the setting is the SHORTER side's. A turn of the phone keeps the focal length in pixels, so nothing
  changes size; upright, the long side shows more. Every view that sets `camera.fovYDeg` goes through `viewFov()`.
- **Shaders without the clouds** (`-DSKY_NO_CLOUDS`, `skyNoClouds()`): the big sky, the half-size composite. The same picture (block means
  within the noise of two captures of one shader, eight views), 5-22% less sky time on an RTX 3070 Ti; compiling
  takes as long (17-33 s against 19-35 on one PC under load, 3 of each). New cloud code in `sat_sky.frag` or
  `cloud_march.comp` goes inside `#ifndef SKY_NO_CLOUDS`; what is drawn without clouds must not. `boot.js` renames `warm.json`'s and
  `first.json`'s lines.
- **A phone's Planetarium has a sky shader of its own** (`phoneSkyOn`, `sat_sky_phone.frag`: 56 KB as WGSL against 570). It marches
  nothing: the sky, the haze, the light on the ground and the sea are reads of the table Potato has too (`potato_sky.comp`:
  render-pipeline.md, "Potato's table"), the ground is the raster's distance with the streamed heights, pictures and streets.
  No haze volume is made for it and no sky tiles. What `sat_sky.frag` learns to draw has to be added there as well.
  `env=SATLIGHTSIM_PHONE_SKY=0` draws the big one.
- **The beams' lines** (`SatelliteSimPhoneBeams.cpp`, `beam_lines.vert`) are quads onto the half-size composite; `cloud_march.comp` loops
  over the beams in every texel everywhere else. The aurora and the beams in one shader took 105-120 ms on the S22, apart 8 and 9.
  They show with their own slider up or the shafts' at 0 (`phoneBeamsShown`). A line ends at its target's ground, and the air before it is
  counted as far as the beam only: with the whole ray's air no beam showed in front of the ground.
- **The Reflect Orbital sites**: the small sky draws the solar parks with `sat_sky.frag`'s own code (`include/solar_parks.glsl`; the nearest
  of the eight in a pixel), their rows close up and a dark patch from afar. The mirrors' light on the ground is at most 12 pools, one a
  site, gathered on the CPU (`fillPhonePools`, after `sat_sky.frag`'s spots; one direction and one averaged outline for all of a site's
  beams). Both stand in the ground beams' buffer (binding 21) behind what `sat_sky.frag` reads. There are no panels
  on roofs. On water the same pools give a little light in the water and the mirrors' path on it, toward the mean of the mirrors (toward the brightest one all of the light stood in one grey patch).
- **"Light beams"** (`phoneProtoBeams`; Planetarium): the beams as shafts of lit air into the half-size composite, over the lines. `phone_shafts.vert/.frag`:
  one quad a shaft, the light the air scatters in closed form (`cloud_v2_beamvol.comp`'s for sites without a box), no loop. At most 24: the 12 brightest for the eye, and
  what is left of the nearest two sites' beams gathered by direction (8 + 4); the same ones light the ground singly, up to 36 pools then (`fillPhonePools`). Beams drawn together have no edge of their own (a hard one showed as a line across the hills in front). A pass and a submit
  of its own, no target of its own; its one pipeline is made ahead when the switch goes on ("Three modes") and goes with it. `phoneBeamCloud()`
  (`include/phone_beam_cloud.glsl`) is the one place where clouds are to dim a beam: 1 today. Potato would need the composite and the pools read in `sat_sky_minimal.frag`.
- **No shadows between a satellite's parts** (`satOcclusionMode` is 0 on a phone, whatever the setting says; its row is hidden): no queue, no pass, no
  shader, no baked masks (75 MB) and no job list (36 MB) in the graphics memory. Over the start view at dusk 11,000 satellites asked for them on the
  ground and 37,000-39,000 between 111 and 500 km, 1.1 s a frame on an S22 when all were worked out, and it was all of them once a frame
  took a second: turns set in seconds make a slow frame ask for more. Without them 8,625 Starminds brighter than mag 6 on the ground are 0.12 mag
  brighter (median; 95 in 100 under 0.28, the most about 0.5). The panel's magnitude asks the same function. Branch `mobile/occ-limit` has a version with a
  hard limit a frame, not finished.
- **A satellite's model** is drawn from 3 km on (`gpu models <m> [shadowed=<n>]`, `phoneModels_`; its size there is the fade-in size, fully there at half
  the distance), the nearest two with a shadow map; the followed one, rockets and pads as everywhere. Farther out it is the point, which has the object's size.
  Its point goes as the model comes. What the point's shader cannot know is which part of the light is a glint: `evalInstance` works that out for the ones
  bright enough for a star too (`Job::star`), so a glint keeps its star down to about 2 km, and a satellite in plain sunlight does not turn into one at 3 km.
- **What costs a phone** (an S22, `trace=2`, ms a pass, S22_run16): the composite 97-341, the sky 152, the orbit pass 52, the haze volume 45,
  34 for an engine-light pass with no engine in sight, 15 weather dispatches of 7. A pass costs 3-4 ms there whatever it
  does, so a pass first asks whether anything of it can show:
  - The composite (`phoneComposite`): nothing by day away from beams (its targets are cleared once), the aurora and the airglow alone
    (`cloud_march_nc_glow`, a third of the shader) at night; flames and dust in the view are a pass of their own (`phone_flame.frag`).
  - Engine lights: a scissor round the plumes (`phoneLightRect`), no pass with none in the view. City lights: `phoneCityLevel`,
    none by day, from high up, or where the night map is dark that far round. The weather map without clouds
    (`recordHazeWeather`): level 3 alone, every 2 min of sim time or after a jump. Not nothing: the air's haze reads that level
    (`sky_ap.comp`), up to 18 of 255 in the Alps by day. The seeing warp: from 0.3 of a MONITOR's pixel.
  - `knockout +beam_tile_cull_disabled` takes the phone's culls away: the picture must not change (the test of any new one).
    What takes time to show (the weather map) needs a comparison with the older build too: two exes, the same script.
  - Run a change to these through the desktop's phone mode as well (`SATLIGHTSIM_PHONE=2.75`): a real Vulkan driver checks what the
    browser's layer lets pass (shader stage bits of a push constant).
- **The orbit pass runs through a list**, in short pieces ("Short dispatches" below) (`phoneOrbitDispatch`, `sat_near.comp`, `sat_orbit.comp -DSAT_NEAR`): the satellites that can
  stand above the horizon in the next 15 s or within 20 km of travel, some 5% of 1.4 million. The list behind this one is
  filled in 8 slices while this one is in use, and all at once after a jump of the place or the clock. The test is
  conservative and looks at places only; life, brightness and the constellations' switches stay `sat_orbit.comp`'s. A list that
  does not fit (800,000; beside a satellite 525 km up it holds 394,000), an eye above 8000 km or a small roster takes every satellite. The visible count is the same with and without
  (`state.satellites.visible_count`, at 1x to 1 day a second, after jumps, from orbit); `satstats` is no test, it has a pass of its own.
  That number holds the city light sprites too, of which a phone draws 1 in 2.3 (above) and Potato none: at night compare with
  `set clouds.city_sprite_gain 0`, and some seconds after a jump, when the launches' trains are in. Los Angeles at night so: 89,325 on a
  phone and in the desktop browser, the same in each constellation; with the sprites 103,656 and 126,729.
- **Of that list, those that can come into the picture** (`sat_view.comp`, `phoneViewDispatch`): from 730 km up the near list holds 390,000 satellites wherever the eye
  looks, and a third of them or fewer come into the picture. The second list is by place alone, against the picture's four sides at 1.35 of its half width and height (a glare is
  drawn out to 1.3), with room for the view to turn 0.12 rad and the eye and the satellites to go 60 km against each other, or ten frames of the present motion if that is
  more. The next one is made when 40% of the room is spent. It is used once its length is back, as every list here; until then, and whenever the
  view has gone further than the room (a jump of the view, the place or the clock, another selection), the orbit pass takes the near list. So nothing comes in late.
  `sat_orbit.comp -DSAT_NEAR` asks the same of each satellite and launch record itself (`pictureHas`, `phoneViewHeader`), before it works out its light: on a frame without the list
  the visible list, and with it the photometry, the draws and the glare, is still the short one. The test on the bit in `constIdx`, not on the type's groups:
  that read made the whole pass 35% slower on a 3070 Ti.
  - In every list, seen or not: mirrors that light the ground (`kGpuEverywhereBit`: beams, the city light under them), the selected satellite and the one the eye rides,
    a dead formation's members (they drift from their law), and what is within 60 km (a model beside the eye reaches in from outside).
  - **A formation that is one point** (a Starmind ring, ten satellites within 6 km): once the whole of it is no wider than a pixel its first member is drawn with the light of all
    and the others with none (`mergeF`, on every machine). A phone leaves those others out, in `sat_view.comp` and, on frames without its list, in `sat_orbit.comp`: they were
    worked through, judged and drawn three times as nothing. The list is made for a pixel a quarter narrower than now and is made anew when the view zooms in past that, so a ring that
    comes apart (between one and three pixels its members take their light back) has all ten. The selected and the followed member stay. `visible_count` counts them all, `listed` the records. `gpu short merge=0`: all in.
  - **Above 8,000 km**, where the near list would hold nearly everybody, this list is made from the whole roster (`kAllSats`): the four sides, the limb, the formations. Six pieces of a light pass, anew when
    a tenth of a second's motion ten times over or 2% of the height is spent, for 24 pieces of the orbit pass in every frame. `gpu short high=0`: as before.
  - Not used under the big sky (`sat_sky.frag` takes the glow and the glints of all) and with part occlusion or the culls' knockout on.
  - At night below 40 km water mirrors satellites that stand out of the picture. Those are kept (`waterMayShow`, `sat_mirror_view.glsl`): the mirror image in level water stands as deep under the horizontal
    as the satellite over it, or deeper by what the height and the Earth's curve add, and `water_points.comp` drops an image further from the picture than four times the waves' lean.
    `phoneViewWater` works that reach out for the open sea, the roughest water there is, and the eye's height, each up to the next step. Held against the exact mirror in a sphere for 20,000 places of eye, satellite and
    water level: none lies outside. Same number of points in the water both ways in nine places (up to 474); without the test 318 of 473 were left in a narrow view.
    `gpu short water=0`: no lists there, as before.
  - A near list shorter than 16,384 (`kViewLeast`) gets none.
  - What counts satellites has passes of its own (the Statistics window, the site census). `satellites.visible_count` is shorter now: not a number for the old and new way.
  - `phoneListLook` takes a new list, or a picture that turned over 0.01 rad in eight frames, as "the last length says nothing": the draws then go as far as the orbit pass was asked.
  - `gpu short view=0` / `SATLIGHTSIM_ORBIT_VIEW=0`: as before; `2`: the test in the pass alone. `state.satellites.view_list` = [mode, list in use or -1, satellites in it, lists made,
    frames with one, without, the pass's own test on].
  - Checked with the clock standing or going in fixed steps (`time add`), the first frame after a turn of 40 and 180 degrees, a zoom, a roll, ten days, 1,700 km; a drag, a roll and a
    pinch frame by frame, x60 with a turn, a climb: the same satellites in both pictures, the same beams. What differs are city lights (the temporal resolve) and, after a leap of the clock,
    launch records, which differ between two runs of the old way as well (their writing has a time budget).
  - A 3070 Ti, native, 1947 x 1080, ms a frame, the near list / this (three runs each, within 0.02):

    | View | all of the GPU | the orbit pass | photometry, bloom, glare's grid | submits (Chrome) |
    |---|---|---|---|---|
    | 160 m from a Starmind, 730 km up | 1.59 / 1.10 | 0.68 / 0.28 | 0.18 / 0.10 | 48 / 34 |
    | 730 km, no model | 1.43 / 1.02 | 0.59 / 0.26 | 0.12 / 0.04 | 43 / 25 |
    | 5 km by day | 0.71 / 0.50 | 0.37 / 0.19 | 0.04 / 0.01 | |
    | night at sea, the equator, 100 m up (2040-12-21) | 0.55 / 0.47 | 0.095 / 0.071 | 0.15 / 0.14 | orbit pass 7 / 5 |
    | the same, looking 40 degrees up | 0.37 / 0.33 | 0.098 / 0.057 | 0.12 / 0.10 | 7 / 5 |
    | the same, from 5 km | 0.51 / 0.45 | 0.10 / 0.08 | 0.21 / 0.19 | 7 / 5 |
    | Potato, 418 km | 0.89 / 0.59 | 0.44 / 0.21 | 0.10 / 0.04 | |
- **The haze volume is 80 columns wide** there (`SKY_AP_COLS`, a runtime number: `cv2.ciHu2.x` = `skyApCols()`; 160 elsewhere, and where the grid goes round the whole
  horizon). Nine views: no pixel more than 4 of 255 off but for the city lights' twinkle.
- **Streamed ground** is rebaked into its levels one WHOLE level a frame, the coarsest first (`recordTerrainClip`,
  `tcPhoneBake_`): a jump used to rebuild every level in one frame (a pass of 0.4 - 1 s on an S22). A new epoch marks the
  levels as old instead of emptying them; tiles that arrive are taken in in sixths of a level.
- **The boot safety net** is off on a phone (`updateBootSafetyNet`; `SATLIGHTSIM_BOOT_SAFETY_MS` turns it on): its ten frames fall into the
  shaders' compiling. Potato keeps scale 1 and its small sky shader, whatever was set or saved
  (`refreshRenderScaleNow`; its Settings page has no "Render scale" row): a lower scale would take the big one.
- **Heat**: 30 fps by the display's own frames (`vkw_frame_interval`), 20 after 8 s untouched at real time, 10 paused, none
  while the page is hidden. The haze volume is kept up to 7 frames while eye, view and Sun stand still.

- **The Moon** (`phoneMoon`, `sat_sky_phone.frag`) is the desktop's body: the map (`moon_maps.rgba16f`) read in the IAU frame of `cloud.moonPole` / `moonPrime`, relief,
  Lommel-Seeliger light at Allen's phase law, lunar eclipses with the red umbra, the air's lift and flattening (Bennett) for each ray, a limb one pixel of the picture wide. Left
  out: the terrain's cast shadows, colours in the bent rays. Checked against an own calculation (Meeus ch. 47, 48, 53) at full, quarter and waning, 35 N and 35 S, high and low: the
  drawn face is within 2 degrees of it, as the desktop's is. What it adds is `skyAgX(behind + moon) - skyAgX(behind)`, on the sky's own colour: a mix with the round trip through
  `unAgX` made the disc's dark part a black hole in a twilight sky. **One factor for the disc** keeps a full Moon's seas readable (its middle grey at most 1.1 before the curve): the
  night's exposure burns it white, as on the desktop.
- **The air's shimmer** (`turb_warp_grid.vert/.frag` in place of `turb_warp.frag`): the field at the corners of an 8-pixel grid, not in every pixel (six octaves of eight hashes a
  pixel: 28 ms of an S22's frame at 2.1 degrees; the grid evaluates 1/32 as many points, its time on an S22 not measured). Its finest cells are 12 pixels, about 5 of a monitor's to the eye;
  finer ones count as blur, which costs its six reads only from 0.3 px x the screen's scale on. Clouds in front do not weaken it. At 9.8 degrees and wider the pass does not run.

## A phone that has become warm

After about three minutes an S22 lowers its clocks (the graphics chip's to some 70%, the processor's to 50-70%; play_1226_eve_site_n12b): the
same still view went from 53 to 79 ms. A page is told neither that nor the temperature. Two things are done about it.

**At its ease a phone does less** where nobody sees it, since what it works is what warms it: a still view with an aurora or a beam in it is
drawn every second frame ("A still view keeps its sky"), and the satellites' passes rest every second frame where none can move
a pixel of the screen meanwhile (`phoneRestShows` with a third of the page's pixel; before only when over budget).

**A step** (`updatePhoneCool`, `phoneCool_`), from the time between frames alone, a median over 2 s, not from the GPU's:
- Down when frames stay over 1.35 times what they are to be (33 ms, 50 while nothing is touched) for 4 s; back up when they have been within
  1.12 times for a minute. A step up that has to be taken back within a minute doubles that wait, up to 10 minutes.
- Made while the view moves; in a still one only after 20 s more. No step changes a size, a colour or a count.
- **Step 1**: the aurora is marched every second frame in a moving view as well (`phoneAuroraRest`; `aurora_fill.comp` turns the four old
  layers to the view on the others); the satellites rest with a whole page pixel to spare, and also while the eye drifts slower than half a
  pixel of the nearest thing; a still view settles after 16 frames and rests every second frame also where waves move.
- Frames stay even: where the sky rests every second frame, the satellites rest on the other one (`skyKeepMost_`).
- `env=SATLIGHTSIM_PHONE_COOL=0` in the page's address holds it at none, `=1` at the first; the harness: `gpu cool auto|0|1`, and
  `state.satellites.cool` = [step, held at (-1: automatic), changes, marches that rested, median ms between frames]. With the harness it is
  held at 0 unless told. The log's 10-s line ends with "warm step N (most N, changed N times)".

## The clouds (`phoneProtoClouds`)

Volumetric low clouds and flat middle and high layers for a phone's Planetarium, by shaders of their own (`SatelliteSimPhoneClouds.cpp`,
`phone_cloud_*.comp|frag`, `include/phone_cloud_map.glsl`). The desktop's march needs indirect dispatches, hundreds of steps and a clipmap; none
of that is here. Off: no pass, no image, no shader. On: the shaders and images are made with a line on the screen; switched off they are given back.

- **The same weather.** Cover, base, top and kind of every column come from the desktop's weather map through the desktop's own column function
  (`cv2FarColumn`, `CV2_FAR_MARGIN` for its margin and thickness), so a cloud stands where the desktop's does at the same time and place.
- **The maps** (`phone_cloud_map.comp`): five levels round the eye and one of the globe, 512 x 512 texels of 128 m to 32 km, equal-area, in the frame that drifts with the
  weather: they stand still in the clouds. A piece is 32 rows of a level, 8 of the two coarsest (`mapRows`: whole eighths of those took an S22 38 ms). At most one piece (two while a map is missing or long out of date) or one light pass (`phone_cloud_shade.comp`: what comes through toward the
  Sun at four heights of each column) a frame, in a submit of its own. A level is baked into a spare layer when the eye has moved by
  7.5% of its window or the weather has aged, and **fades in over 0.2 s by dither** (`pcl.fade`): swapped at once it jumps at 60x. Neighbouring
  levels mix over the outer 40% of a window; the two finest cut the cover at one edge (`subPix` 0) and leave a pixel its share of it (`pclShare`). From 2 km a texel on, the levels the view from orbit reads, a texel keeps the share the desktop's far layer has there (`gCv2FarOwn`, its own
  coverage bias, edge and width; written as the margin that gives it, `pclShare` backwards). With the fine levels' cut the hollows between the cells were open, and thick decks from 1,000 km were speckled all over. The two coarsest (texels of 8 and 32 km) take the mean of four places at a footprint of
  1 km: one place, or a coarser footprint, lost broken decks past 500 km.
- **What such a texel is too coarse for goes out of it and comes back at the pixel** (`phone_cloud_noise.glsl`: the column's own noises between the texel's footprint and the pixel's, weighted by how narrow the share's edge is
  there, `ownPut`: a flat deck's three times a cumulus field's). The share is kept past 0 and 1 (-6..6): cut off at them, the noises that came back speckled clear sea and tore solid decks. Offline, over the real noises and a simplified column, the pixels' share goes
  with the desktop's at r 0.97 - 0.99 (0.79 - 0.93 where next to nothing stands) with its mean and spread, against 0.7 - 0.95 cut off and with the noises left in the texel.
- **The weather map** is a cube of its own, 1024 a face (`phoneWx_`, 32 MB), made and given back with the clouds; the small one stays for the haze. Its level 0 is the
  desktop's level 1 in every number (`gWxLod`): the bake looks round each texel at a distance of texels, and at 512 an overcast sky of the desktop's was
  scattered cumulus. The cloud picture it is made from is 2048 wide on a phone's page, not 8192 (web/tools/phone_maps.py), and `weatherEvoPC` counts the missing levels (`earthCloudsMips`): read as if it
  were the full one, broken cloud had no variance left, became closed decks, and open sea lay under a smooth veil. With them counted, 2048 gives the full map's pictures (correlation 0.99 and up). It (`recordWeatherEvolution`) is baked for a phone a quarter of a face a frame at most and no more often than a minute of sim time,
  whatever the clock's speed. After a jump all six faces, four pieces a frame (`PhoneWeather::kPiecesAFrame`, a submit each,
  some 5 ms on an S22) over six frames, more of them on a slow phone without a cloud yet (two fifths of its frame), and the clouds' maps wait for them; at once they took it 90 ms a frame. A map made before that is made again (`phoneWx_.rev`).
  After a jump the bake waits for the storms of the new time (a worker's index, 115 ms on an S22) and is begun again if they come later still.
- **A sixth level holds the whole globe** (`kWhole`, 50 km a texel, the window as wide as Lambert's disc): made first after a jump high up, else when nothing is due, made again
  only for its age. So there is a cloud wherever the eye gets to before the other maps do. 4 MB.
- **From nothing** the work goes by time and not by frames: the weather map from the first frame on; one rough level of each of the two noises (32^3, `kRough`, and the levels over it) in one frame; with those the globe's map
  alone, and the clouds are shown; then the noises in full (256 pieces, by the frame's time), and every map made with the rough ones again. At four frames a second the globe has its clouds after 2 s. Near the ground the full noises come first: no map is of use there before.
- **In flight** (boost: 2.5 heights a second sideways, 2 up or down; 5 to 6 frames a second on an S22 with models in view) no map is thrown away: each stays in use for the places it
  holds until its successor has faded in, and where none of the finer ones is, the coarser one stands (`pclFind`; `maps()` in the flat layer mixes them by how far each is there). Maps are baked for where
  the eye will be when they are ready (`ahead`, from `vel`); a level the eye would have left by then is not begun (`outrun`), and one under way is dropped for that, or when a dive has made finer ones due.
  Until this, 200 km between two frames threw all five away: at 14,600 km that is any flight, and the sky stayed empty until the eye rested.
- **Fades go by time**, at least the old number of frames at 60: a new map 0.2 s, the clouds 0.28 s, march to flat layer 0.4 s (0.15 s in a fast climb or dive); at five frames a second twelve frames were two seconds and more.
  While a map is missing a slow phone also bakes more pieces a frame, one for each 22 ms of its frame, 7 at most, and the light pass in the same frame, each a submit of its own as before (some 5 ms on an S22).
- **A jump in time** (over an hour from one frame to the next and not as part of a fast clock, `phoneCloudsJump`): all maps go at once and the sky is
  clear until the new ones are there that the eye can see to (`need`: near the ground three, some 20 frames of three pieces; from high up the globe's alone; the others follow under the clouds), then the clouds fade in.
  Meanwhile neither the march nor the resolve runs (`blank`). Replaced one by one, two weathers stand side by side
  with a straight border. The passes go on meanwhile without a cloud: the points of light would keep the old one before them. **A jump to another place** (`jumped`: over 0.3 of the height and
  20 km in one frame, out of nothing) near the ground does the same, unless a map that serves there holds the place; from high up it keeps the clouds.
- **The march** (`phone_cloud_march.comp`): at most 54,000 rays a frame whatever the screen (`kMarchRays`), in five bands, a submit each. One ray for each 2 x 2 texels of the
  resolved picture. A walk in four states (outside, near, closing in on an edge, inside), at most 96 turns, one density a turn; nothing is read where the lobes cannot
  carry the cloud that far. The lobes and turrets are a short copy of `cv2FieldLow`'s (`body()`); change both.
- **From inside the layer** a level ray has hundreds of kilometres of it before it. There (`within`) the long strides grow by a tenth of the distance instead of a thirteenth, the short
  ones near a cloud are only taken while the turns left are enough for the rest of the way, and columns that end well under the ray count as clear air. With one stride rule for all heights the
  96 turns were spent within a few km: every far cloud was gone at the clouds' own height and back again above it. A 3070 Ti, 1,368 m, every ray: the frame 0.62 ms instead of 0.55 (without clouds 0.29).
- **While the view moves** (over 0.9 march texels between two frames by turn or by flight, until 6 frames under 0.4: a slow device's steps are the large ones, so it is that
  device that saves) the march takes every fourth texel, rows two apart (`pclMarchedX`), another part each frame: each cell of each texel once in 16 frames. The resolve
  counts one of them in each of five rows, with a wide mean (a narrow one shows the pattern as dots in new sky) and holds the past to them by a third only (five that agree by
  chance cut squares into broken cloud). Two submits of the march in place of five. After a jump of the view (60 texels) and when it comes to rest every ray is taken again. Longer strides in place
  of fewer rays were worse at a tenth of the gain: another cover while the view moves. A 3070 Ti says little here: its march is as long as its longest ray (0.35 ms to 0.21).
  `phone.clouds_motion` (a setting without a row): 1 fewer rays, 2 fewer submits, 4 every ray in a view that stands; 3 as shipped, 0 the old way.
- **Once the view stands** (`PhoneClouds::still`: 16 frames with every ray in which the eye moved by under 0.005 texels, the clock no faster than 1x, the exposure within 0.1 EV; the past is scaled by what it does change) the
  march takes the same quarter, but the resolve has a path of its own (`stands()`): a texel changes by its own rays only, one in 16 frames, a running mean of at last eleven,
  and never by its neighbours' mean, so nothing shows which were marched. The mean is some 160 frames long, and near clouds blow half a texel a frame:
  each frame the past is read where the wind had it (`blown`, the same wind as `slide()` and the noises' anchors) with a sharp filter (`past()`;
  a bilinear read each frame blurs). Any larger motion of the view or a faster clock takes every ray, as before.
- **A hand's tremor counts as standing**: a view that turns by at most 0.9 march texels between two frames with the eye in its place (`c.sway`) keeps the quarter and the resolve's path of its own;
  each texel's past is read where the view had it (`pcl.fade.w`: the sway in texels of the joined picture, 0 at rest) with the same sharp filter. `phone.clouds_motion` 16 takes every ray there, to compare.
- **The frames joined** (`phone_cloud_resolve.comp`): the past picture at the place its cloud had, by the cloud's distance, kept within the new samples' range. A clear ray is taken where it ends (the ground), not as
  infinitely far: far off, it keeps the picture's old clouds, a row of dashes behind each in a fast dive or climb. Past the Earth's edge and more than
  25 km up (the highest storm drawn: 15 km) nothing of the past picture is kept.
  New sky at the edge of a turn starts from the mean of the rays round it.
- **Its light** goes by the desktop's own terms, not by a darkening of the phone's. What the cloud behind a point throws back goes by the depth behind it, so a foot gets little. The sky's light falls with the
  cloud that stands over a point up to its head, not with the thin density at an edge: the hollows between heads are darker than the heads. A lobe in the light says little about a way out far longer than its step. A sheet under a low Sun lies in
  its own shadow past the map's reach, and what is under a sheet gets its shadow and its scattered light. The Sun's colour is the one at the cloud's height, and it sets by a cloud's own horizon: rows 6 and 7 of the light's table
  (`phone_cloud_lut.comp`, `sunAt`) hold it at 300 m and 1.5 km, so a deck still has it at -1 degree.
- **The shadow on the ground is joined by the ground's distance**, the cloud beside it by its own (two places in the past picture, only beside a cloud): with one place for both the shadow went along with the cloud, grey bars at the end of a fast dive.
- **A sheet fades over 900 m of height beside it**: a level view just next to one looks through hundreds of km of it, a pale veil with a bright line at the horizon for one frame of a climb.
- **What they hide**: `phone_cloud_occl.comp` writes the two images every point of light already reads (`cloudMarchTargetA`'s alpha and `B`), so stars, satellites,
  Moon, Sun and glare fade without a change of theirs. `phoneCloudAbove(p)` answers for anything else (the beams).
- **One map a ray from far** (footprint over 800 m): a map drawn anew at each step would take cloud from either of the two maps that mix there. Near by
  it is drawn at each step. The flat sheets have no end by distance: one at 900 km was a sharp arc across the view from 500 km.
- **What it costs** (native phone build on a 3070 Ti, 1947 x 1072, march 313 x 172, the normal 30 fps cap, all cloud passes but the last draw; an S22 is
  *estimated* at 55 times that): from the ground 0.31 ms (17), over a full sky 0.35 (19), inside a deck at 2.5 km 0.38 (21), 5 km 0.28 (15), 9 and 30 km 0.35
  (19), 100 km 0.23 (13), 500 km 0.13 (7), 2,000 km 0.09 (5).
  The whole frame's GPU time, off against on, the exposure settled: +0.33 ms from the ground, +0.41 at 2.5 km, +0.20 at 500 km: the passes above, and 0.02 - 0.06
  in the screen's pass (the last draw, `phone_cloud_draw.frag`: where there is no cloud and inside one it reads three texels' worth and no depth). Seven submits more a
  frame. While the exposure still moves (some 50 frames after a jump of the view) a still view does not keep its sky, 0.03 - 0.05 ms more. Without the cap the same work reads 1.6 times as long: compare only capped runs with capped runs. In PC Chrome
  nearly every dispatch is under 5 ms, some 3 of them the measuring. Memory 64 MB of images, some 84 in the browser with the noises it does not
  load otherwise.
- **On the S22** (2026-12-27, before the moving view had its own march; off to on, 25% scale): still, ground 33.5 to 35.9 ms a frame, 2.5 km up 33.5 to 40.6, 500 km 33.6 to 39.7 - 42.8; turning
  15 degrees a second 2.5 km up 33.5 to 66.4 - 67.0 (GPU 34 to 63 - 65).
- **Not there**: fog, a cyclone's arms; without the storms' switch a thunderstorm is a tall cumulus.
- **A cloud hides a beam in front of it**: the beams' light (`phone_shafts.frag`) is in the background when the clouds are drawn over it, with no distance of its own. It needs an image
  for the light before the cloud (each shaft cut at the cloud's distance, `cloudB.x`, and added after `phone_cloud_draw.frag`): not made.
- **Known faults of the look**: scattered small cumuli are missing or stand in clumps (the desktop's come from its 3D lobes on columns just short of the
  edge; raising the margin instead fills whole decks), and inside a deck's top the picture is paler and softer than the desktop's.
- **With the light beams on as well**: a far cloud stands as a dark spot before a site's lit air. `phone_cloud_draw.frag` hides everything behind and before the
  cloud alike, also the beams' light between it and the eye (`phone_shafts`, in `cloudMarchTargetA`'s colour). Nor does a cloud dim the beam below it yet
  (`PHONE_BEAM_CLOUDS` is not set).

### The clouds from high up

- **From 80 km up a flat layer takes the march's place** (`phoneCloudsFarKm`, `phone.clouds_far_km`; going down it gives it back at 68 km): a picture of
  half the screen each way (`phone_cloud_far.comp`, at most `kFarTexels`, one submit), laid over the background with a sharp filter (`phone_cloud_far.frag`). Nothing is joined over frames, so it is whole in its first and
  as sharp in a turn as at rest. From orbit the march's picture (two fifths of the
  screen, a cell of each texel a frame) never came to rest under a view that moves with a satellite.
- **The same clouds**: the same maps (`pclFind`'s levels, mixed instead of dithered: there is no mean over frames). What a texel is too coarse for comes from the noises the maps were made
  with, at the pixel's footprint less at the texel's (`phone_cloud_noise.glsl`: the cells, the imagery's morphology, that four times as fine; each only where the texel does not hold it), and the
  lobes while a pixel is under 900 m. The finest level is picked for a texel of this picture, not of the march.
- **Its light**: the march's on a slab with two samples, the margin a little way toward the Sun for the relief, the map's light for the shadow on the ground, the air by the same tables. The Sun on the high sheet and the anvils
  goes over some 150 km at dusk (`sunHigh`; the light table ends it within 50 km, a straight edge from orbit). An anvil is as thick and as bright as its place asks (a quarter as thick at its edge, and a thin veil scatters little of its light many times): with one thickness and one share it lay as an orange pattern over 400 km of sea.
- **By night the clouds and the storms' towers and anvils give way**, by the Sun's height at the place itself (`byNight`: whole at -3.4 degrees, gone at -7.5), as the march's do past 25 km.
  The glow in the air, the red and green airglow and the towns' light in the air are in the background already and stand before the clouds: a cloud laid over them is a black shape. Flashes stay.
- **A view that stands keeps the picture** (`farFor`): it is made again when the view has moved by a tenth of a texel, the exposure by 0.0025 EV, the wind by a tenth of a texel, while a map fades in, and at
  the latest after 30 frames. `phone.clouds_motion` 4 makes it every frame, to measure. Drawn at every pixel of the screen (as first made) it was dearer than the march: some 25 reads a pixel.
- **The change** takes 20 frames, one draw with both pictures in it (`pc.k`; two draws would show the ground through). Going down the march first has ten frames to itself. A jump changes at once.
- **Then no march, no joining and no storm rays run**; what hides the points of light (`cloudMarchTargetA` / `B`) is wiped once: a rocket under a cloud is seen through it from up here.
- **The storms** (`phone_storm_far.vert` / `.frag`): 68 rectangles in one draw, always, those without a storm outside the picture: the shadows of 16 towers and 16 anvils, the towers (a walk of at
  most 24 turns in the solid of `phone_storms.glsl` and five halvings at its face: without them the picture shows the steps), the anvils (a sheet), four flashes.
- **The walk goes by the height over the round of the head** (`gPstOver`) while it is over one, as fast as that fell since the last place, and by at least a fifth of the margin (800 - 2,500 m) while the lobes are out of reach. By the margin
  alone (over a head that is to a side far below) and 450 m at least, it crept until its turns ran out: slits and holes with the sea in them, worst in a phone's narrow picture from 60 - 150 km; the last of them the neck under a
  head that leans toward the eye by up to 17 km. By the height alone it went through the lip of such a head. A model of the walk with that storm's numbers, 36 places from 60 - 400 km: 0.4% of a storm's rays were holes, 0.01% now. In Chrome
  (that storm from eight directions, three other views): no slit; single pixels of sea at the outline in two of the eleven.
  In motion (a turn and descent 150 - 60 km past it, 15 frames a second): in 159 of 178 frames no sea inside the storm, 1 pixel in the mean (97 with the capsules before). **Open:** at its top edge, seen flat from some 75 km,
  notches of 1 - 4 pixels (one of 15 x 2) and single grey dots on the heads come and go from frame to frame.
- **What the storms cost** (the clouds' pass made every frame, 3070 Ti, 1947 x 1072, three rounds in turn, ms; the capsules of 35fadc9b / these / joined): 82 km 0.228 / 0.166 / 0.227, 400 km 0.195 / 0.155 / 0.175; at 27 degrees,
  a phone's pixel size with the storm filling the picture, 82 km 0.284 / 0.235 / 0.391, 400 km 0.238 / 0.205 / 0.241. Not timed on a phone.
- **Towers that touch are discs over one another**, each with its own wall, where the desktop melts them into one body. Made and not taken (`PST_JOIN`, branch mobile/storm-joined): a tower and up to three it touches in every
  step, the least of their ways, 32 turns. As clean as these, the look a little better, but 0.107 ms over the capsules where a storm fills the picture (0.05 was the limit). Cheaper would be to draw a cluster once: now each of
  its towers draws the whole of it. The furthest is drawn first (the order they are written in).
- Every layer fades over its last rows before its edge against the sky: a row one texel deep is a dotted line there.
- A 3070 Ti, native, 1947 x 1072, the whole frame, ms: off / made every frame / kept / the march with every ray / with a quarter. 100 km 0.21 / 0.31 / 0.24 / 0.38 / 0.33; 500 km 0.27 / 0.37 / 0.31 / 0.38 / 0.31;
  2,000 km 0.31 / 0.39 / 0.34 / 0.45 / 0.35. Over storms, made every frame / the march with every ray: 100 km 0.48 / 0.57, 300 km 0.49 / 0.53.
- **Open against the desktop, from high up** (covered share of the picture, phone / desktop, 3070 Ti, at noon): 200 km 0.81 / 0.90, 400 km 0.51 / 0.38 and 0.49 / 0.44, 600 km 0.41 / 0.49, 980 km 0.36 / 0.33, 1,500 km 0.25 / 0.27.
  The 2 km level is made at a footprint of 819 m. At 400 m the low clouds are the desktop's in both views from 400 km (0.38 in the first), but the 200 km view falls to 0.67 and 600 km to 0.37: one footprint
  does not fit them all. The desktop itself covers 0.90 of that sea from 200 km and 0.38 from 400 km.
- **Missing: a young storm's closed white field.** The second view from 400 km (13.2 N, 112.65 W, 22:30 UTC) has one on the desktop, over the same small low clouds the phone shows. It is not the low deck; most likely it is the
  shield's plate (`cv2ShieldPlateA`), which recedes with the shield's age (gone at 0.6) and which a phone does not draw at any age. Not tried.
- **Open on a storm seen from beside it** (`phone_cloud_storm.comp`): its sunlit side is grey with white outlines where the desktop's is white. Counting the bulk toward the light from the place itself, not from the solid's edge, and
  weaker lobes in its way made the white areas as large as the desktop's (a quarter of the tower), but left the outlines.
- `phone.clouds_motion` 8 keeps the march at any height, to compare.

## The storms (`phoneProtoWeather`, only with the clouds)

- **The simulation's own** (`updateStorms`, which runs on a phone too): the towers and anvils a desktop draws, at their place, size, height and strength, picked on the
  CPU: the 16 largest of each from where the eye is (`recordPhoneStormsPlan`), those beside or over the picture down to a fifth of their size, over some 15 degrees: a cyclone's twenty towers behind the
  eye otherwise took every place. The last few hundredths of the scale fade, so that none comes or goes at once; a quarter of it hid whole lines of equal towers.
- **An anvil is thin ice** over the whole of the storm's shield, as deep as the desktop's (`state` -> `storms.anvil_depth`): the low clouds show through
  it. The desktop's plate of the storm's own cloud hardly shows from over it; as a second sheet it was a white slab. From high up its outline is torn by the billow noise at two scales, steeper upwind and thinned out downwind (`anvilTop`), and
  it is taken five times as thick (over a storm at 200 km the desktop's shield covers about half of what is below, the thin ice alone hardly showed). Its rim is more ragged than the desktop's round disc.
- **A pass of its own before the clouds' march** (`phone_cloud_storm.comp`, `include/phone_storms.glsl`): the same rays, only over the rectangle the storms can be in, at most
  7,000 rays a submit; none when none is in the picture. The march's second version (`PHONE_STORMS`, `phone_cloud_march_storms.comp.spv`) lays the result before or behind
  its own clouds by distance, ends behind an opaque storm, and takes the storms' shade onto clouds and ground. It is used only while a storm is in reach: the switch
  off, or no storm near, the clouds' march is the one they always had. The storms' shade (`pstShade`, a loop over all of them) is asked for twice a ray, after the walk and not inside it, a loop in a loop:
  the march with it was several times as dear as without on an S22, and a tenth on a PC. (That the place of the loop is the reason is a guess until the phone has timed this.)
- **On the S22** (n23, a still view with every ray, clouds alone to clouds with storms, ms a frame): 9 km up 49 to 67 - 80, turning 50 to 59, close under one 40 to 84, where the storms' pass took 32 and
  the march 44 (143 times this PC's, not 55).
- **What each is**: a tower a solid by a margin function (`pstTower`: the desktop's waist, head and rounding, and two and three bulges round its axis with a top that falls toward its edge, by its own seed: without them they are white capsules from over them) with two reads of the billow noise as its lobes, stepped by its own
  distance, at most 48 turns and four towers a ray; an anvil a flat capsule, thick over its storm and frayed at the edge, at most three a ray; the rain under it is the
  curtain of "The rain"; lightning up to four glows inside the towers, on the side the eye is on, on a real-time clock at the desktop's rate for each kind
  of storm (`kCv2KindRate`), none while the time stands: a draw of its own over the clouds' (`phone_storm_flash.frag`, by the joined clouds' distance, only while something flashes),
  for in the march it came late and in squares. No bolts; a flash within 45 km thunders ("The rain").
- **The numbers**: `state` -> phone clouds -> `storms` (towers, anvils, flashes, the rectangle, submits) and `ms.storms`.

## The rain (with `phoneProtoClouds`; under a thunderstorm also `phoneProtoWeather`)

- **How hard it rains at a point is one function** (`include/phone_rain.glsl`), and the far curtain (`phone_cloud_storm.comp`), the streaks and the sound all take it from
  there: `phoneRainStorms` for the towers' cores (`te.x`), `phoneRainMap` for the weather map's rain under ordinary raining clouds. 0..1, 60 x rate^1.5 mm/h, as
  the desktop's. A desktop reads its rain map and its lightning pass for this; a phone has neither (`cloudsV2Off()`), which is why it had been dry and silent.
- **The curtain** under a storm (`phone_cloud_storm.comp`, kind 2) and under the raining clouds (a block of `phone_cloud_march.comp`: five places along the ray below 1,500 m, up to 40 km; where the
  weather map is dry, which is most of the sky, a place is one read). Its depth is the desktop's (0.002 a metre at the full rate: a few km are opaque), in streaks along the fall. No Sun reaches it,
  a twentieth of the sky's light and a tenth of the open country's.
- **Under a storm all is dark** (`pstUnder`: how far a point stands under a tower's foot): the foot itself, the low clouds there, their rain, and the ground and the sea, which have no sky to show. The storms' shade
  (`pstShade`) takes the Sun alone; with only that the sea shone and the clouds overhead were white over the rain. Where towers meet, a place counts as deep
  in the deepest of them: taken from the one with the lowest foot, the sky had bright slabs with straight edges that jumped as the eye moved. By night from over 20 - 60 km the ground's part goes, as the storm itself does there.
- A step of the storms' walk ends where the ray does: a whole step of rain on a ray that meets the sea after a few metres gave each ray a shade of its own, squares of 15 px.
- By night the march's storms give way with the distance from high up, as its clouds do.
- The curtain under ordinary clouds gives itself out as 4 km away at the least: the engine lights take a cloud's distance for a lit wall, and its own is a guess a ray (a coarse grain round a flame).
- `phone_cloud_occl.comp` clears the last bit of the distance it hands on: the engine lights read it as "light of its own" (`cloudAlphaIsEmit`), and left to chance every other texel of a cloud over a flame stayed dark.
- **The probe** (`phone_rain_probe.comp`, `recordPhoneRain`): one work group of one, in the clouds' part of the frame: the rate at the eye and the light a drop there has (sky, Sun
  through the cloud, city glow, a flash). The streaks read its buffer in the same frame; the CPU gets it by the frame slot's readback, a frame or two late, with no
  wait. Every fourth frame while it is dry, none with the eye over 6 km. Nothing falls above the cloud's base.
- **The streaks** (`phone_rain.vert/.frag`, `drawPhoneRain` from `recordRainParticles`): the desktop's boxes of drops (4 m x 2^k), four of them with 3,500 each, one instanced draw in
  the main pass, none while the rate is 0. No depth test (the ground is a plane below the eye: a drop under it is left out), no wake, no pass of its own. A drop
  is brighter than the ground behind it and darker than a day sky, as the lens it is. Snow by the same draw, by the liquid share of the eye's temperature.
- **The sound** needs nothing of its own: driver `rain` = rate x liquid share, eased as on the desktop, and `rain_driven`, `gust`, `surface_wind` from the same gust fronts.
- **The thunder** (`phoneThunder`): each flash of the storms' own clock within 45 km puts a channel into the sound's list, one in three to the ground; the delay by distance and
  the roll are the desktop's.
- **The numbers**: `state` -> `satellites.clouds.rain` (rate, from the storm and from the map, drops, temperature, light, thunder sources) and `storms.rain_nearest`
  (lat, lon, rate, km: where to stand to be rained on).
- **What it costs** (native phone build on a 3070 Ti, 2145 x 990, under a storm, drops on and off three times): no difference in the frame's GPU time (medians within 0.003 ms; the first
  pair, taken while the view still settled, left out). It resolves some 0.01 ms, 1.5 ms of an S22 at 145 times; a phone has not timed it.
- The curtain's cost, same card, native, every ray, the whole frame in ms, before / with it: 10 km from a storm's middle 0.94 / 0.71 (an opaque curtain ends the rays), over a dry sea 0.80 / 0.80.
- **Watch does not put you in the rain**: the page of storms stops some 35 km from the storm; the core is a few km wide under it.

## Where a frame's time goes

`gpu passes` in the harness language (`docs/HARNESS.md`) times every pass by itself, on the phone too; `gpu skip <shader,...>` leaves
passes out, `gpu skip none` brings them back. Each pass is then a submit of its own: an empty one costs 1.5 - 7 ms on an S22, so passes
are compared with each other, and only the frame's own time (`gpu time`) says what was won. The phone's clock moves by a factor of 2.5: read
`flare_blur` ms per pass with every measurement (0.97 at full clock) and compare runs at the same clock only.

**One switch for the picture test**: `knockout +beam_tile_cull_disabled` (`phoneCullsOff()`) takes all of the below back to the old
way; capture with it, without it, and without it again. **Never `knockout none` on a phone**: it turns every pass on, also those that a
phone never compiled; undo with `knockout -<name>`.

- **What stands still is not drawn again** (`depthStill`): `scene_depth_clip.comp` (twice, 5 - 40 ms: at dusk it marches the ground's shadow
  through the whole valley) is skipped while eye, view and settings are the same, the Sun has moved under 0.1 degrees and 10 s have not
  passed; it then waits for a raster with the jitter of the last one, or city lights behind a ridge come and go (`sceneDepthStillPhase`). While the view moves one texel in four marches the shadow and shares it with its neighbours (`SD_WEB` only: `TD_STREAM` is on
  for Windows too, so it does not say "browser"). Above 60 km the depth takes the smooth Earth.
- **A still view keeps its sky** (`skyHold_`): the small sky's colours are a function of eye, view, Sun, exposure and its table. Once the
  upscaler has seen 48 frames of a view, the ground's raster, the sky, the airglow and the upscaler run at least every eighth frame; satellites,
  stars, lights and the interface are drawn over the kept picture every frame. With an aurora or a beam in the view, which change over seconds,
  every second frame is kept. Still is the picture, not only the camera: drawn every
  frame with a clock faster than real, with the gyroscope on, with a plume in the view; at once when a level of the
  ground is done, the table was baked, the Sun moved 3e-4 rad or the exposure 0.1%; and before the waves (6 m/s) have drifted a
  quarter of the nearest sea's pixel, which is every frame near the ground, every second at 900 m and every eighth from about 10 km up.
  `state.sky_kept` counts both. The resolution control leaves the kept frames out. A moving view gains nothing: measure it by itself.
- **The aurora and the airglow** (`cloud_march_nc_glow`): the march's cost is the aurora's, also with none there. `phoneAuroraInView()` asks
  every 20 s of sky time, and whenever the oval or the eye moves, whether the oval (3 degrees wider, plus its ripple) can reach the view
  (0.2 rad wider); without it the pass keeps to the airglow, one march a pixel: marched at 25 corners of a 16 x 16 group in shared
  memory, with a second copy of the march for the groups at an edge, it was slower on the S22 (the pass 139-241 ms against 4-12). Down to
  a Sun of 8 degrees below the horizon there is no pass at all without an aurora.
  Below 40 km on a night under Kp 5 it also has to be bright enough to show (`phoneAuroraShows`, 2026-12-28): along 32 x 12 directions the oval's weight times
  the way through the shell, at six times the curtains' mean, before the city's sky and through the air, by the exposure the picture has. Under half a step of the display it is
  not there: San Francisco and Los Angeles at Kp 4.3, 0.06 steps at most, where the oval's reach alone had it marched and the sky drawn anew every second
  frame instead of every eighth. At the limit (San Francisco, Kp 4.8 and 4.9, five headings) it adds under 0.1 step, so nothing comes or goes in a turn. It is an upper bound: Nebraska at Kp 3 reads a thousand steps and mostly shows nothing. `state.satellites.composite.aurora` = [in reach, shown, the bound in steps].
- **The aurora's march in orbit** (`SatelliteSimPhoneAurora.cpp`, `env=SATLIGHTSIM_PHONE_AURORA=`; 0 = the march as it was, 1 = the first step, 2 = both,
  the default): from 40 km up it was 110-170 of an S22's 180-240 ms a frame (2026-12-25).
  1. *The noises come from a picture* (`aurora_tab.comp`, 512 x 416, `cloud_march.comp -DAURORA_TAB`). Three noises of eight hashed gradients a
     step (coverage, edge ripple, shimmer) hang on two of azimuth, distance from the pole and height, and drift slowly: made again every 1 s
     and 0.25 s of sky time. The red airglow asked for three at each of 16 samples once the eye was above its shell; every 40 s.
     The ends of a ray that are in daylight or outside the oval are left out too, exactly, but that alone is little: at 146 km under the
     oval 84% of the steps are lit. Every variant for a desktop is the same SPIR-V as without this.
     An engine's flame or a breakup's dust in view is added to it by a pass of its own (next section).
  2. *A quarter of the texels a frame*, into four layers in one image (`cmHalfImg[2]`); `aurora_fill.comp` makes the picture out of them, each layer
     turned and moved from where the eye was then, as if the light stood 130 km up. In a still view every texel is its own sample; in a turn the
     samples are mixed wider, or the few at the edge that comes in stand as blots. The four of each 2 x 2 march a quarter of a
     step apart: with one offset for all, the march's steps stood as slanting stripes in the curtains at orbital speed.
  No shared memory, no more than one pass boundary more. Against the old way in the browser on a 3070 Ti (2160 x 3894 at full scale, over
  the timer's floor of ~3 ms): 9 - 17 ms before, 3 - 9 with 1, 0.5 - 1 with 2, and the fill up to 0.5. No S22 has timed it.
- **Flames, streaks and dust** (`SatelliteSimPhoneFlames.cpp`, `phone_flame.frag`, `env=SATLIGHTSIM_PHONE_FLAMES=0` for the old way): Planetarium and Potato draw no
  exhaust (`launchPlumesDrawn`); what a launch puts into the half-size picture is a few Gaussians of the engine's flame, which add light and dim
  nothing. One in view used to take the whole composite (`cloud_march_nc_tab`, barriers and 20 KB of shared memory) at every texel. Now the picture is
  what it is without a launch (the aurora's, the airglow's or nothing), and the Gaussians are added inside rectangles round them, those
  that touch made one, by a plain fragment pass in a submit of its own. A rectangle ends where the ellipsoid's light is under a third of what the tone curve
  shows as black (at most at 6.5 sigma), or at the Gaussian's own cone, so there is no edge to see. The ellipsoid counts, and the
  light: a flame is long and thin. From within a km the eye stands in the wide faint light round it, and the rectangle is the whole view (4 cheap
  Gaussians a texel; on a PC 0.016 ms over the aurora's pass, the old composite 0.011 - 0.020). The whole composite stays for what dims (smoke, bricks), for more than 64 Gaussians in view, and under the culls' knockout.
- **The glare of a rocket** (`glare_phone.vert`, `env=SATLIGHTSIM_PHONE_GLARE=0`): each vertex of a source's glare adds up the grid of neighbours it
  shares its streaks with, up to 25 x 25 tiles, one read after another. The phone's copy reads eight at once and adds them in the same order.
- **The draws go over the lit ones alone** (`phoneLit`, `gpu short lit=0`). Of the 800,000 records of the visible list 14,600 km up some 36,000 have light to draw: the others are in shadow or too faint and
  stay in the list as dark records, which the points, the bloom, the glare and `glare_cluster` each read and turned away. `sat_flare_near`, `city_sprites_phone` and `kessler_fireballs_phone` write a record with light
  a second time behind the list's room (262,144 at most), and those four go over them: a quarter more than came back last and 8,192, in motion three times as many and 24,576; what lies between is cleared, so a
  draw past the end is dark. After a leap of the clock or the eye, a turn of 20 degrees within eight lists, with the exposure up by a stop, with other constellations, at dusk under a fast clock and while they are more than half the room, over the list as before. The light is the
  displayed one, the exposure in it. `state.satellites.lit_list`: the third number, lists longer than was drawn, must be 0. `water_points` still walks the whole list.
- **The size of a glare** (`glare_phone.vert` / `.frag`, the same switch): a bright satellite's is a square up to a few hundred of the eye's pixels wide, on a phone whose target
  is 851 x 393 of them, and most of it is empty: the halo's sigma is a twentieth of the radius, and in a crowd a source keeps no spikes. The phone's is drawn as far as its halo
  adds a 16384th; spikes that would add less than a 2048th are not worked out; the source's visibility (five reads of the pictures, the same for the whole sprite) is found once in
  the vertex shader. The shape is that of the full radius, so nothing moves. A pixel adds up only its own tile's spikes where the neighbours' are over 4 px away.
  Under two mirror trains (2340 x 1080, RTX 3070 Ti, a fixed time): 0.76 to 0.22 ms and 1.18 to 0.30 ms, the picture within 1 - 2 of 255, as two runs of the old one are.
- **The comets** (`phoneCometRect`): a comet's tail cost an S22 the splat of up to 180,000 particles, twice, and a composite of 18 reads a pixel on the whole screen. In the play of
  site_n11 the two submits with them took 7 - 44 and 10 - 28 ms a frame, and 4 - 7 for the second as soon as the tail was gone, with 101,851 satellites in the list: the points beside it
  in that submit were not what cost. Now, on phones:
  - Its passes run only for a tail that is in the picture. As a build of particles is uploaded, their directions are sorted into cones of ~5 degrees (`phoneCometCells`: 97 - 651 of
    them); a frame tests the cones, with their particles' width, against the picture and the horizon. A cone whose light could not show at this exposure, were it a hundred times
    as dense as its mean, is left out. (Before: any comet within 70 degrees of the picture's edge.) `comets state` has `phone`: tails seen, rectangle, cones.
  - The composite is drawn in the rectangle of those cones and the coma, and ends early where the tail's light is under a quarter of a display step (`comet_composite_phone.frag`).
  - The detail field (bands in the dust, a second splat into 32-bit floats and 12 more reads) only below 40 degrees across the shorter side: wider, it changed 0.09% of the pixels, by at most 13 of 255.
  - The splat target is a quarter of the screen instead of half (`env=SATLIGHTSIM_PHONE_COMET=0`), still finer to the eye than a monitor's, and
    a particle goes to the next coarser level at half the width (a quarter of the pixels). On the two views of a comet compared, 12 and 67 degrees high, this softens the rim of a comet's head by a pixel (up to 40 of 255
    on 2 - 3 px); away from the head it is within 4. Each splat is a submit of its own.
  - In milliseconds of an RTX 3070 Ti, all of the GPU: a tail behind the eye 5.79 to 5.21 on the ground and 2.63 to 2.12 in orbit, which is what no tail costs; the submit with the splats, from the smaller target, 0.73 to 0.50 and 0.44 to 0.34 with the tail in view, 1.00 to 0.64 with a hill before it (the test knows the horizon, not the hills).
- **Engine lights** (`SatelliteSimPhoneLights.cpp`, `env=SATLIGHTSIM_PHONE_LIGHTS=0` for the old way): a burning engine lights ground and haze up to
  300 km round it at night. `lightning.frag` works that out at every pixel of the screen (2.5 million on an S22 in landscape), a long shader that
  also gathers the clouds and writes its own depth. A phone does it at the scene depth's texels instead (`phone_lights.comp`, 25 times fewer, only
  those the lights reach) and lays it over the picture with one read a pixel (`phone_lights.frag`, the same screen blend). A model takes only the haze
  in front of it. With clouds drawn, and for lightning's own flashes, the old shader stays. The rectangle ends where the most a light can add is under
  a quarter of a display level (`phoneLightSeen`). The log's "frames:" line says how many engine lights there are and how much of the screen they
  reach; `state.satellites.composite` has the same for one frame, with the Gaussians in view and the flames' rectangles (`flames`: how many, of how
  many Gaussians, their share of the picture).
- **The models' G-buffer** (`SatMeshRenderer::fitGbuf`) holds four samples of 16 bytes: a whole upright screen of it is 128 MB that the GPU
  writes and reads back every frame, however small the model. It is a window over the models instead (4 MB for one 60 pixels long): the
  projection is cropped to it, and three shaders built with `-DMESH_WINDOW` add its first pixel (`marker1.xy`; a multiple of 8, or the
  derivatives and the dither would be others). The lighting writes the same full-size pictures as before, so nothing after it knows.
  Its sides come in steps, up at once, down when half would have done for 90 frames. The rectangle has to be tight for this: each
  model's sphere across and up the screen, those beside the view left out, or the ring around a Starmind satellite makes it the whole
  screen. Models spread over the view still do. `gpu models <m> window=0` is the whole screen; `boot.js` compiles the three ahead by name.
- **The models' light** (`mesh_deferred_light.comp`, `MESH_QUAD`: `-DMESH_WINDOW` without the reflection's G-buffer) took 71 - 75 ms a frame on the S22 with a Starmind close by
  (24 - 43 with the window over two thirds of the screen), 165 times what a 3070 Ti takes where simple passes take about 55 times. The likely reason is `MeshInstance`: 432 bytes, copied to a thread's
  own memory for each pixel and again for each function that takes it. On a phone:
  - One thread lights a block of 2 x 2 pixels, each distinct surface among its 16 samples once (at most 4; the last takes what is left). Same surface = same instance and material, depth within 2%,
    normals within 16 degrees. Coverage, albedo, a blanket's translucency, the mirror's picture and the tonemap stay each pixel's own, so edges and cell patterns are as sharp as before.
    Left out of the comparison are the ids' five spare bits: they vary over a blanket, and with them nearly every block of a solar array had 2 to 4 surfaces.
  - `MeshInstLit` holds the 164 bytes of an instance that the light needs. No array is indexed by what is known only at run time; the G-buffer is read again instead.
  - The Sun's shadow is the shadow map's (a blanket's lit back too, with its normal turned over). A reflection is not hidden by the model's own parts: undersides and radiators look a little brighter.
  - The 32 tests of whether the Sun's disc is hidden are made once a group, one a thread, not once a pixel.
  - A block that is empty now and was empty before is left alone (`outDist` is read for that).
  - It goes in bands of 640 x 1024 pixels at most, each a submit of its own (`kLightPiecePx`): 4 for a whole screen.
  - "100% of the screen" in the log's line is the window, not what the models cover: the spheres round all models in view, a third larger and up to the next step. Three thin masts at a pad give 100%.
  - A 3070 Ti, native, 1947 x 1080, ms, old / this, two runs each within 0.03 (light alone = less the G-buffer and the resolve, measured with an empty shader):

    | View | light alone | all of the GPU |
    |---|---|---|
    | Starmind at 60 m, the Sun behind the eye | 0.45 / 0.18 | 1.02 / 0.74 |
    | Starmind, against the Sun | 0.42 / 0.16 | 1.20 / 0.93 |
    | ISS at 75 m | 1.52 / 0.39 | 2.45 / 1.31 |
    | ISS, against the Sun | 2.14 / 0.45 | 3.10 / 1.39 |
    | a mirror of Reflect Orbital at 60 m | (with the G-buffer) 0.87 / 0.44 | 3.01 / 2.56 |
    | a pad at 250 m | 0.16 / 0.11 | 0.92 / 0.88 |
- **A sharp mirror's picture** (`sat_sky_phone.frag -DPHONE_REFL`, `sat_sky_phone_refl.frag.spv`; `sharpReflActive`, `recordDeferredReflections`). What a Reflect mirror shows was drawn by the
  desktop's sky shader (`sat_sky_refl.frag`, 395 KB of SPIR-V against 40; 14 s to compile, and in no warm round, so the first mirror held the frame) in one submit with the reflection's G-buffer. A phone draws it from the table its
  own sky is drawn from: sky, ground, sea, Moon, Milky Way, stars, city lights. The table's sky is in the display's colours; `unAgX` finds the light that the curve turns into them, for the
  mirror is lit as light and goes through the curve with the rest of the model (`pc.skyView[3]`: the white balance and exposure to take out again).
  - Pieces: the G-buffer's, then bands of 160 K pixels (`kReflPiecePx`), each a submit. Only pixels of the mirror's glass are worked out, in its rectangle on the screen.
  - Not in it: the aurora, launch plumes, the relief of the terrain. The solar parks and the light of beams on the ground are in the shared code (binding 21), placed from the eye's own ground point; no test has looked for them in a mirror. The sea in the mirror has the paler blue of the phone's own sea.
  - `SATLIGHTSIM_PHONE_REFL=0` is the desktop's shader. Without a small sky the probe's blurred reflection stays.
  - A 3070 Ti, native, 1947 x 1080, `sharp_refl`, ms, old / this: a mirror at 40 m, the Sun behind the eye 1.33 / 0.20; at 25 m 1.73 / 0.21; from below 0.89 / 0.19; from above 0.32 / 0.32 and 0.24 / 0.25.
- **The search for bright spots on the models** (`glare_find.comp`, `SatelliteSimPhoneGlints.cpp`) reads the models' lit picture, 16 bytes a pixel,
  40 MB on an S22's whole screen, on every frame that draws any model, a pad's tower of a few pixels too. A phone reads that same window of it
  (`-DGLARE_WINDOW`): its first pixel is a multiple of 8, so the 4 x 4 blocks and their rounded sums are the same ones.
  The models' bloom (`recordBloom`, 16 reads of the same picture a texel) is cut to the lit rectangle on a phone as well.
  `env=SATLIGHTSIM_PHONE_GLINTS=0` or `gpu models glints=whole` is the whole screen; `glints=check` does both and compares every sum.
  On a 3070 Ti at 1600x738 it saves 0.02 of 0.03 ms, and nothing when a model fills the screen.
- **After a model** its lighting went on over its last place until the targets were let go, 10 s later, and a model beside or behind the view kept the composite, the bloom and the
  search for glints going: a frame without one in the picture now has none of them (`sceneNone`, `sceneInView`). (The desktop keeps the first; the picture is the same.) With no model near there is no shadow
  map, no probe and a G-buffer of 1 x 1.
- **A very bright star's neighbours** (`glareClusterKeep`, in `glare.vert` and `glare_mesh_scene.vert`) are up to some 600 buffer reads one after another
  in one vertex: 0.1 ms on a 3070 Ti whenever a burning engine or a Sun glint is in view, whatever the size of the picture. It is a wait, not
  work for many threads. The browser does it six times a star (a point is two triangles there), side by side. Left as it is.
- **A model's shadow map is kept** while nothing in it has moved by more than a fifth of its texels, seen from the satellite's body
  (`shadowKept_`): the Sun and the joints turn 0.06 degrees a second. At 1x one frame in 8 (the model fills the screen) to 15 draws it, with the clock stopped none.
  `gpu models <m> keep=0` draws it every frame.
- **The lamps' cells under the picture** (`city_sprites_phone.comp`, `phoneCityBlocks`, `gpu lamps`): a cell is dropped by its place before any
  texture is read, and the groups that hold no such cell are not dispatched. Over water the wedge is that of the
  picture enlarged by water_points.comp's own `reach`: four slopes of the waves, so a rough sea can need the whole circle.
  All round where the zenith or the nadir is in view.
- **Beams** are drawn as quads round each beam instead of a loop over all beams in every pixel of the sky.
- **The bloom** goes down and across in two steps without copying images. A half-float storage image that a shader reads AND writes needs a
  copy of the whole image in WebGPU before every dispatch; read through a sampler instead.
- **City lights, comets, Kessler's pool**: only toward the view, only while there are any.
- **The sky's upscaler** (`sky_taa_fast.comp`, `-DTAA_FAST`): 5 reads of history for 9, 11 exponentials for 18. Its colour reaches the screen in the
  main pass's first draw together with the depth (`taa_restore_colour.frag`), not in a blit pass: a phone writes its tiles to memory and
  back once less.
- **One main pass.** The exposure meter needs the finished picture without the interface, so the main pass used
  to end, the whole screen went to memory and back, and the interface was drawn in a second pass. A phone takes the meter eight times a
  second and eases the exposure toward its last answer every frame (`meterDue_`). The finished frame is copied to the canvas, as on a
  desktop. Drawing straight into the canvas's own texture (`borrowCanvas`, vkwgpu) saves that copy, but on the S22 the whole screen then
  flickered and showed the picture twice while menus were open, in no screenshot or recording (one user's runs, 2026-12-25; full screen
  came in with the same change, so the cause is likely, not proven). `env=VKWGPU_DIRECT_PRESENT=1` turns it on for a test.
- **The gap between two frames.** Handed over when the last one was quite done, a frame left the GPU idle for 12 ms on the S22: the news of
  the end, this thread's encoding, the browser's copy of the commands. `gpu overlap on` hands it over when only
  the last PIECE of the one before is left (8 passes a piece, `flight.h`), and with `gpu align off` a frame that is late already does not
  wait for the display's next one (36 ms of work took 50 on a 60 Hz screen). Both are off until an S22 has run them long enough: they
  change when work reaches a driver that loses its device now and then.
- **Uploads**: one `writeBuffer` a submit for all small ones (`vkwgpu`'s stage buffer).
- **A pass that takes a phone past ~2 s loses the device.** The layer cuts the sky into bands after a frame over 200 ms (`inBands`), each its own
  submit.
- **Nothing the interface asks for may stop a frame** (the owner's log of 2026-12-25: single frames of 1.5 and 2.4 s on the way to a satellite,
  70 - 150 ms at the first tap that made a sound, 100 - 450 ms at a tap on the sky):
  - *A satellite's mission rows* (the Follow section, the Info window) need the launch that brought it and the one that replaces it, and a
    landing on a tower needs nine days of the other ships' towers. They are planned on the Missions window's own worker thread
    (`missionLaunchesReady`, `LaunchImpl::builtByUpJob`); the panel shows what it has, its two step buttons dimmed, until they are there.
    On the PC the frame fell from 510 - 1220 ms to 8. (`launch.planTower` calls itself, so its sum in a log is far more than the time it took.)
  - *The sounds of the interface* are fetched with the start's small files (`web/page/first.json`) and held decoded (`AudioSystem::keepSfx`):
    the audio library has no threads in a browser and opened the file, over the network, inside the first click.
  - *A tap* needs the list of what is on the screen, which only the GPU has. It is asked for (`pickListAsk`), copied by the next
    frame's commands and read when that frame is done; the tap is then judged with the camera as it was under the finger
    (`t.asked`, `SatelliteSimTouch.cpp`). Before, the program stood still until the GPU had finished everything.
- **The program's own work**: `fprof` reads the clock hundreds of times a frame, and in a browser each read is a call out of wasm; it is silent
  unless the page is traced or `gpu` / `perf` asks (`fprof::quiet`). Ambient voices start two at a time: a dozen at once in the first
  frame took every worker of the thread pool.
- **The app's steps that ran more than they had to** (the S22's log of site_n11, 93 windows; what each is worth on the phone is not measured yet):
  - *Launches* (4.0 ms a frame, 12 - 16 in the slow stretches): the landing ships were looked for three times a frame, and the sounds once, among all ~5300 live batches.
    The walk now leaves a list of the ships that are out (`shipList`) and the liftoff times beside each other in memory (`liveTL`). Past 1 h/s the walk's window
    is good for 0.4 days on a phone, 300 s before (`walkMargin`), so it is not made anew every few frames.
  - *Streets*: their light's gain is solved four times a second at most while tiles stream in (it was solved for every tile that landed).
  - *Meteors* (`meteorsFill`, 14 ms at worst in a time-lapse): every call of `meteors::generate` made the same list of 1-degree cells anew, and worked out the radiant's height
    before a draw that is nearly always empty. The cells are kept until the eye has moved 30 km (`cellsInReach`), and the draw is held against the bin's largest possible rate
    first. The same meteors to the last bit (59.7 million compared, on the desktop too): 4.0 - 4.3 ms to 0.8 from 60 km at 1 h/s, 3.1 to 0.3 from 300 km, on the PC.
  - *Comets*: a tail is built on the worker; after a jump in time the comet is without it for some frames. In a steady time-lapse the last tail stays however far behind it is.
    A Watch builds on the frame, because it frames the tail.
  - *Refraction*: four tables a second at most, on two threads (one followed on the other while the eye rose, on half the cores).
  - `kesslerFillDust` on a phone is not Kessler: it holds the meteors, the comets' heads and the re-entries, and those 15.8 ms were `meteorsFill`.

### Handing a frame over

In the S22's play of site_n11 `vkQueueSubmit` took 18 - 160 ms a frame: 58 % of it was waiting for the GPU, the rest 1.5 ms + 0.24 ms for every submit
(93 windows of 10 s, correlation 0.87), and a frame has 18 - 163 of them, because short submits are what keeps the device ("Short dispatches"). On a PC with
the page's thread slowed to a fifth, a submit's share went to: the news of its end 21 - 26 %, `queue.submit` itself 15 - 25 %, the encoder's three calls 10 - 13 %, buffer writes
8 - 12 %, pipelines, groups, draws and dispatches 8 - 11 %, passes 6 - 8 %, the layer 9 - 12 %. Bind groups are kept already. Three changes, none of which joins or reorders a submit:

- **One call for several submits** (`vkwgpu/stream.h`). A call out of the program costs a crossing, a look-up and its 64-bit numbers as BigInts. The layer now writes a frame's
  commands into a list of 32-bit words and one JavaScript function plays them: 499 - 3154 calls a frame became 12 - 39. The first submit of a frame goes over
  alone and at once, then two, then four together (`VKWGPU_HOLD`), so the GPU has work as early as before; each is still a `queue.submit` of its own. The dispatches' and
  draws' numbers of those submits go in one `writeBuffer`. An upload that has to land between two submits hands over what stands before it first
  (`settle`); whatever is let go while commands are recorded plays them first (`land`), since the list holds handles. Image copies, blits and other rare commands go through `webgpu.h` as before.
- **The news of a finished submit** is written down by the page's own side at that moment (number, time, and when `main()` last slept and woke) and read once a frame
  and while `main()` waits (`flight::collect`). It was a call into the program and a wake-up of `main()` for each. Every submit is still recorded.
- **The clock** (`__wrap_clock_gettime`): `steady_clock` asks the page directly instead of through the system call's emulation.

Old and new in turn within one page (`gpu old all` / `gpu old none`), RTX 3070 Ti, not slowed, ms a frame, middle of three:

| View | own work | of it handing over | GPU |
|---|---|---|---|
| Los Angeles at dusk, 1 km, 10x | 6.99 to 4.91 | 3.51 to 1.49 | 7.44, 7.53 |
| 300 km, 1 h/s | 12.13 to 7.02 | 5.08 to 1.77 | 15.04, 14.66 |
| 77 km, 1x | 3.35 to 2.51 | 1.50 to 0.78 | 4.57, 4.72 |

`env=VKWGPU_OLD=stream.news.clock` (any of them, or `all`) in the address is the way before, from the start. The log's 10-s line has "handing over" and "calls of the browser".

The picture is the same: with the clock stopped and the exposure held (`exposure hold`), 8 frames each of new, old, new, old: Potato to the last bit; Planetarium and the desktop's page
differ between old and new by as much as between two runs of one way (0.01 - 0.02 and 0.06 - 0.08 of 255 in the mean, 7 at most, their jitter). `visible_count` is equal in all.
Compare it only when the launches' schedule is in (`walk_complete`): it grows by some satellites until then.

**Mistakes keep their submit.** A test page's encoders are called `submit #n`, so the browser's own message about a mistake names it, and the log then lists its passes
(`vkw_flight_say`); an exception inside `vkw_play` says the submit, the command and its place in the list. `gpu stand` puts one long submit into a frame to test the recorder:
with 180 ms the old way and the new name the same one; with the page's thread held up for 700 ms after it, both name the submit that waited first and list the long one as not done.
With the device destroyed while it ran (`then=lost`), both say THE DEVICE IS LOST with the oldest open submit's number and list every open one, the long one among them.
A real loss by the driver was not tried.

**A test page is slower than a visitor's**: `trace=` wrapped every call out of the program to name errors (the ones called hundreds of times a frame are left out now), and wrote a log
line for every frame, which was a request to the test's server ten times a second (one line every two seconds now, with every frame's time in it). The page's thread, RTX 3070 Ti, ms a frame, the pages in turn (means of 2 - 4 windows of 90 frames):

| View | public, old | public, new | test page, old | test page, new |
|---|---|---|---|---|
| Los Angeles at dusk, 1 km, 10x | 5.9 | 5.35 | 7.7 | 5.3 |
| 77 km, 1x | 3.9 | 3.4 | 4.6 | 3.6 |

Old and new in turn inside one public page (four windows of 3 s each, no compiler running): 300 km at 1 h/s 12.8 to 9.8, 1 km 5.65 to 4.95, 77 km 3.8 to 3.5.
So a visitor gains 8 - 24 %; the rest of what the first table shows was the test page's own cost.

## What an S22's compiler gets wrong

Its driver (Adreno, Chrome 159) builds some shaders so that they compute something else. No error is logged. Small copies of the same
code are right, so a fault is looked for in the real shader, on the phone, by swapping the text (`Module.vkwReload`, the live link).

### The rings

Rings round the Sun and bands from orbit were holes in the haze volume: the scattered light was exactly 0 in 3772 of 7200 columns.
In `sky_ap.comp` the choice `skyMsOn ? msS : skyShadow * (...)`, both sides sums of the march's loop, came out as neither. Its
half floats, its samplers and its 32-bit numbers were right (within 0.1% of a PC). It is a plain sum now: one term is always 0.
`select()` was right too. Not a rule for every choice: the phone's shaders hold 604 choices between two vectors, and only this
one is known to fail. 392 of them have plain arithmetic on both sides and could be rewritten by the converter as `select()`; not done, as nothing shows
that more of them fail.

### The missing ground

The S22 shows air where Planetarium has land. What it is given is right: scene depth, terrain raster, streamed heights,
pictures and maps, read back there as 32-bit floats, agree with a PC's. Marks in `sat_sky_taa_nc_clip` show that it takes the branch
"ground behind opaque cloud", because the clouds' transmittance reads 0 where the texture holds 1. That read was `texture()` after the terrain
march. The level then comes from the neighbouring pixels, which is undefined where they left the march differently (GLSL and
WGSL say so). So the sky reads level 0 by name, and `level_zero` in `tools/build_shaders.py` does the same in every fragment shader
for the images of `ONE_LEVEL` (those created with a single level). Whether this brings the land back on the phone is **not proven**:
Planetarium there draws `sat_sky_phone.frag` now, which shows it.
Rewriting all 247 `&&` and `||` branches of the shader changed nothing there.

Of the 30 shaders `level_zero` changes, these were drawn with the old and the new text side by side on a PC, no value different: `sat_sky_taa_nc_clip`,
`sat_sky_taa_nc_only`, `flare_composite`, `flare_source`, `sat_point`, `star_point`. The other 24, compared by reading only: `comet_composite`,
`planet_disc` (both drawn, but black), `orbit_line`, `orbital_fx`, `lightning`, `turb_warp`, `rain_particles`, and the skies a phone picks with
clouds, in Potato, for photos or for reflections: `sat_sky` plain, `_clip`, `_env`, `_lite`, `_refl`, `_sensor`, `_sensor_clip`, and `sat_sky_taa` plain, `_clip`, `_mixed_clip`, `_ocean`,
`_only`, `_terrain_clip`, `_nc`, `_nc_mixed_clip`, `_nc_ocean`, `_nc_terrain_clip`.

New shader code for a phone: no `texture()` after a loop or in a branch that differs between pixels; `textureLod` or `textureGrad`
with a level of one's own.

### The haze lab

`?lab=haze&test=1` (`page/hazelab.js`) tests the haze volume: a ramp of half floats stored, loaded and sampled; the real volume's planes; then the
real shader's dispatch replayed with one thing changed at a time. `python web/tools/hazelab.py <log> --ref <a PC's log of the same view>` gives the
verdict; `--probe [view] [variants]` prints it as a script for a page that is already running. `&fault=flush|bit|leak|average` puts a fault in,
to test the lab itself.

## A lost device: the flight recorder

An S22 loses its device after about 2 s in one submit. Seen on 2026-12-24/25: a frame that was too heavy (clouds, first use, 2419 ms), and four
times, in a view left alone at 45-95 ms a frame, one submit of ~2050 ms from nowhere: 126, 209, 240 and 768 s after loading. **The cause is
not known.** With one pass a submit a page stood for 15 minutes, which at one loss in 5-6 minutes is luck in 7 of 100 cases. Not it, or not
needed for it: the big sky (the small one's page was lost too), `potato_sky`, a certain frame number. Numbers written with writeBuffer and read by
the next dispatches as uniforms were right in 44 million checks there.

`vkwgpu/flight.h` names the pass, on a phone: a frame goes over in pieces of 8 passes (`VKWGPU_PER`, 0 = in one, `Module._vkw_per(n)` under
way), and the last 64 submits' passes are kept. When a submit runs for more than a second, or the device is lost, the log gets `flight:` lines, one a
submit: its frame, when it was done or `NOT DONE`, and each pass with its groups or vertices (`?` = the GPU decides). What was not done
goes into the notes of a failed visit too. `VKWGPU_FLIGHT=<ms>` turns it on elsewhere, with that limit.

**What others know of this driver** (searched 2026-12-25; the S22 is an Adreno 730). Nobody describes a rare 2 s submit on it. The fits, best first:

- Android's kernel driver ends a program when nothing of it has finished for **2000 ms** (`adreno_drawobj_timeout` in `adreno_dispatch.c`):
  our 2043-2099 ms. So something stood still, and the kernel ended it; no pass was "slow". Shorter submits restart that clock.
- "A compute pass after a render pass in the same command buffer frequently causes a crash" on Qualcomm (Dawn 1564, 1897; Godot has the same for
  older ones). Our common frame has four such places: `scene_depth_clip`, `glare_cluster`, `flare_blur_two`, `sky_taa`. Chrome 159 splits its command
  buffer there by itself, within one submit. `VKWGPU_PER=1` makes them submits of their own.
- Every indirect dispatch gets another in front of it from Dawn, which checks the counts and writes them into one small buffer that all of them share.
  Four a frame: `sat_orbit_near` x3, `sat_flare`. No report of a hang there; it is what we have and most engines do not.
- Compiler faults (Dawn's list for Qualcomm): loops with nested branches in large shaders (guarded in Chrome 159); large blocks without a branch, large local
  arrays (guarded only in later versions). The large ones here are `sat_orbit_near`, `scene_depth_clip` and the sky; none has a large local array.
- Mesa's list for this chip: draws of no instances may run a stale program (ours have one instance and no vertices); waves are not scheduled fairly, which
  matters to a shader that waits for another invocation in a loop (none here; barriers, in `sat_orbit_near` only, are safe).
- Memory leaks: `vkResetDescriptorPool` in drivers 512.597-512.671 (Godot; Dawn never calls it), a clear after a framebuffer fetch (Unity; not used here).

**What the recorder said** (2026-12-25, seven losses in the orbit view and in San Francisco, three builds). With `VKWGPU_PER=1`, six of six: `sat_orbit_near` x3 was
the first submit not done, twice after compute or drawing of the same frame that was done in 13-21 ms: this pass, not the start of a frame. Its code has no loop
without an end and its count no way to be wrong (`sat_near.comp` writes y = z = 1 and at most the whole roster, 21,700 groups; WebGPU runs writes and
dispatches in the order given); why it stands still is not known. It is the one pass with `barrier()` and shared memory
in every frame. A version without them, with hard limits on lobes and groups (3abab7f1, 474a7cc0, not taken) had the same counts and picture and
lost the device too, twice in the same pass within ten minutes: **no cure**.
After a stop the driver ends everything still waiting as done without running it (about 2 s; 10 s twice, the length of the kernel driver's own limit for a
switch to another program's work): "done after 2051 ms" there means thrown away.

With `VKWGPU_FLIGHT` or `VKWGPU_HANG` in the address (not otherwise) the recorder also copies each count the GPU wrote (indirect dispatches, point draws) aside and reads it back: `flight: counts, frame n: pass(x y z)`, the last four
frames'. Of the pass that hangs itself only with `VKWGPU_PER=1`. Each count carries a number of its own, or it is `(not run)`: the read-back buffers are used again,
last back first out, and without it a hung frame showed the frame before's list backwards. (`_vkw_hang(256)` leaves most copies out, to see that.) `Module._vkw_hang(bits)` / `VKWGPU_HANG`: 1 = one small group in a submit of its own opens each frame; 2 = every
dispatch in its own submit (which of the three stands still); 4 = a dispatch whose count has not changed since it was read back is given it directly, without Dawn's check.

**Lost in the first frame with the sky** (frame 35; three starts on 2026-12-25). `sat_flare` was done, `flare_source` x2 was the first submit not done. The flares
are not too large there: counted on a PC at the phone's size (1080x1947, density 3, the same place), that frame draws 65,269 points, none with a
bad number, none on the screen, 0 pixels, and frames 60-330 are alike (66,440-66,470 points). So there is nothing to cap. All three starts had
`knockout +sat_part_occlusion` answered before that frame: 3 of 6 such starts were lost, 0 of the 18 others of the same memory size (chance 1 in 100; 0 of 34
over all logs). With or without the knockout, sent early or at frame 300, counts and covered pixels are the same, and the starts that passed took as
long in the next frame (342-739 ms against 312-707): it neither draws more nor moves work there. The flares read no occlusion buffer. **Cause not known**;
only starts on a phone can tell whether a build without the occlusion steps has the same risk.
`env=SATLIGHTSIM_FLARES_FROM=<n>` in the address (off without it): the first n sky frames clear the flare and glare targets and draw, sum and blur nothing into them.
With 1, a phone that then stands still at another step says the flares were only the next in line.

Precautions, none shown to matter:

- Every loop in the shaders has a limit of 1048576 turns for the compiler's sake (`LOOP_CAP`); on a phone 16384 (`capLoops`, `VKWGPU_CAP`). The only
  loops over the satellites' lists step by 16384 entries a turn, so none ends early.
- `glare_cluster` and `water_points` step by a constant: `gl_NumWorkGroups` is a uniform here, and 0 would be no step at all.
- The loops over bit masks in the phone's `sat_orbit_near` are counted.
- Push blocks and indirect counts go to one of three buffers in turn (`VKWGPU_RINGS`).

After a loss a visitor gets **Start again**, which goes over `page/again.html`: next to nothing for 6 s (and while offline), so that the old page's
gigabyte is gone first. An S22's tab died 18 s into a start right on top of a lost page.
**`again.html` is served without COOP and COEP**, unlike every other page: a page without them may not share a process with one that has them, so the browser starts
another and ends the old one. With the headers it stayed in the same process, whose program memory outlives its page by minutes (Chrome, a PC): 960 MB settled, 1,592
after a reload, 2,251 after a loss and its restart, 2,863 after one more. Destroying the device and ending the workers in `pagehide` changed nothing, nor did asking for
1.6 GB of buffers. So a reload goes that way too (`ran` in sessionStorage, boot.js), and a tab that leaves its memory to another. With it: 1,009 after a reload, 1,160 after a loss
and its restart, 1,241 after one more (some 80 - 180 MB of each stay, of what is not known). Not tried on an S22.
  - **A host must leave the two headers off `again.html`**, or all of this is lost without a word. To check: `curl -sI <address>/again.html | grep -i cross-origin` prints nothing (or `unsafe-none`),
    and the same for `<address>/index.html` prints both. `serve.js`, `_headers` (`pack.py`; not tried on Cloudflare or Netlify) and `isolate.js` do so.
  - **Not on itch.io.** The app stands in a frame of its page there, which stays in its process whatever the headers, and itch.io sends them with every file: a reload or a restart stacks up as in
    the numbers without the cure (1,592, 2,251, 2,863 MB). Only a fresh tab starts clean there. Expected from how frames work, not measured in such a frame.

### How long a stop lasts

The kernel driver (Google's public tree, not checked against the S22's own) has two clocks. A job of ours may go **2000 ms** without anything finishing.
When a program of higher priority wants the GPU, the driver asks for a switch, stops that clock and starts another of **10000 ms**. So a stop of 10 s
means that a switch was asked for and never came; one of 2 s that none was under way when it ended. Neither says which came first.

### Short dispatches

The satellites' passes on a phone run as **short direct dispatches, each in a submit of its own** (`phonePieces`, `vkwApart`): the orbit pass 512
groups at a time, `sat_flare` 1024, `sat_near` 2048. A visit of 12 minutes on the S22 (2026-12-25, a page with the orbit pass alone, on inputs caught from
the app, Android's "Disable HW overlays" on, which makes the fault come far oftener) says why:

| The pass | stops | running |
|---|---|---|
| one long indirect dispatch, as it was | 16 | 52 s |
| the same, nothing shown on the screen | 10 | 34 s |
| pieces of 640 groups, direct, a submit each | **0** | 181 s |
| plain arithmetic just as long, in its place | **0** | 191 s |

- The same shader, with its shared counters and barriers, is quiet in pieces: the counters are not the cause. Length alone is not either (the
  arithmetic). Which of the two that the pieces change, the length or the indirect call, is not known; the app changes both.
- A piece of 640 groups took 2.4 ms there (median; 4.2 at most), so 512 stay about 2 ms.
- **The count** of a direct dispatch has to be in the program. `sat_near.comp` writes each list's length with its serial number, a readback brings both, and a
  list made in time is used from then on. One needed at once (a jump, a clock or an eye too fast for a list that lasts) is used before its length can be
  back; past the list's end the threads do nothing. Never a wait, never a satellite missed.
- **A list whose length is not back is bounded by an earlier one** (`nearBound`). An eye that goes over 17 km a frame (a Go to from far away, for seconds; at 10 frames a
  second three times as many of its frames as at 30) needs a list for each frame, and each took the whole roster: 46 + 23 pieces on the S22. `sat_near.comp` now also
  counts the satellites within `ring` outside each list. A later list holds only satellites whose direction was within (its cap - the old cap) + the turn of the
  eye + 0.00125 rad/s x (time + longer window) of the old one, slice by slice; if that is less than the old `ring`, the old length + the old ring's count
  is the most it can have. Not to be said (other satellites, a jump, the first two frames of a fast clock): the whole roster. `ring` = 0.04 rad + 6 frames of the present motion.
  At 170 ms a frame a Go to from high up went over 46 + 23 pieces and now 11 - 19 + 5 - 9; 25 steps of 60 - 80 km gave the same satellites and beams either way.
  `SATLIGHTSIM_ORBIT_BOUND=0` / `gpu short bound=0`: the whole roster as before. Each length that comes back later is held against what was worked through:
  `state.satellites.near_room` = [frames with the length known, bounded, whole roster, lists looked at, lists cut short]; the last must be 0.
- `gpu short hold=<ms>` makes no frame shorter than that: a slow phone's lists on a fast PC.
- `sat_flare` gets pieces for all the threads the orbit pass had: the visible list is no longer than that.
- Pieces in a frame: 6 - 12 for the orbit pass and 3 - 6 for `sat_flare` in a settled view up to 500 km, up to 19 and 9 to 2,600 km; 46 and 23 in the frame after a jump
  and above 3,000 km (the whole roster).
- No point draw is indirect any more: the three over the visible list go in direct ranges ("The points' draws"), and so do the points in water:
- **The points in water** (`water_points`). In one play of the S22 (site_n11, 941 s) their draw took 771 - 841 ms ten times, 61 - 73 m over the ground, in single frames
  among others where the same submit took next to nothing. No healthy list can do that: the views measured hold 16 - 94 points on 350 - 3,000 pixels, and the whole
  buffer of 65,536 points at their widest (38 px) covers 95 Mpx, 1.4 ms on a PC. Points with a broken size (infinite, or 1e5) each cover the whole target here, because a
  point is a quad: 2,000 of them take a PC 11.3 ms. Which it was on the phone is not known (broken numbers, or the driver standing still on an indirect draw), so
  none of them is possible now (phones only):
  - `water_points_phone.comp` leaves out a point with a number that is none (tested in integers: a compiler may assume there are none), and adds up the pixels
    of the others in the list's head: past 6 times the target a point is drawn at its narrowest, past 12 not at all. Unlimited, the fullest list was 285 times the target.
  - The draw is direct, 16,384 entries at most in a submit (`recordWaterPointsDraw`), as far as twice the longest of the last eight lengths that came back + 4,096 (the
    whole buffer for the 6 frames after the pass starts or the place jumps); `water_points_phone.vert` puts what stands behind the list's end out of the picture.
  - `state.satellites.water_size`: the pixels asked for, points of no number, points held back; `most` = the most of them (after the points) since `gpu short`; `draw` = entries
    drawn (0 = indirect, `gpu short draws=0`), ranges, lists longer than that, by how much. The log's 10-s line gives the most of the four as "the most in water".
- `SATLIGHTSIM_ORBIT_SHORT=0` in the address or `gpu short off` brings the one long dispatch back; `state.satellites.short` = [on, pieces of
  `sat_near`, of the orbit pass, of `sat_flare`]. Satellites, beams and pictures are the same either way.
- `SATLIGHTSIM_ORBIT_SLOTS` (the pass without shared counters) dispatched directly but all at once, in a submit with seven other passes: the S22 was lost 4 of 4.

**The passes behind them** (`phoneRest`, `phoneCut`). With the above in place the S22 was lost once in ordinary play (2 km over a city at night, 178 s in): every
piece had come back, and the first submit not done held `kessler_fireballs`, 16 dispatches of the city's lamps, both flare draws, `glare_cluster`, `water_points`, the glare
and a blur. Which of them stood is not known. So what adds to the visible list or reads it has a submit without the others,
but for the points themselves (below):

- the lamps: a dispatch each, at most 96 groups of 256 (`kCityPiece`; a dispatch of up to 91 took 2.3 - 3.9 ms on the S22 with an empty submit's 1 - 4 in it), and
  fewer, larger blocks of cells (`phoneCityBlocks`: a dispatch more is worth 30 groups, not 12);
- `glare_cluster` and `water_points` by the length of the visible list (`phoneListLook`, `phoneListPiece`; `-DPHONE_PIECES`: the first group is in the push constants).
  Their 16,384 threads step through the list between them, so a piece's share of the groups is its share of the list. A piece of `water_points` walks 25,000 entries at most (`kWaterWalk`),
  one of `glare_cluster` 65,536 (`kGlareWalk`: what a piece of `sat_flare` has, whose work on each is more). `glare_cluster` only adds whole numbers to its grid, so the pieces' order says
  nothing: the same grid bit for bit. The length is some frames old, an eighth is added; for four frames after a list made at once, a step past the height without lists or a leap of
  500 km it is the longest there can be: 210,000 below 40 km (`kListMost`), above it the threads the orbit pass had;
- the flares' draw, the glare's and the water points' draw: a submit each. The last two share a target, which is stored and read again between them (`vkwCut`
  in a render pass).
- `kessler_fireballs` stays, in the submit before the lamps: it is one group without a loop, and what it draws on a phone is not Kessler's but the launches'
  lights, meteors, comets, the Moon bases' glints and wildfires.
- `SATLIGHTSIM_REST_SHORT=0` in the address or `gpu short rest=0`: together, as before. `state.satellites.rest` = [on, pieces of the lamps, of `glare_cluster`, of
  `water_points`]. A submit costs the S22 about 0.45 ms, and there are 19 - 28 of them where one was (2 km over San Francisco, Tokyo and Milan: 13 - 21 for the lamps).

**The points' draws** (`flare_source`, `glare`, `sat_point`; `phoneListDraw`) go over the visible list in direct draws of at most 65,536 entries, in the list's order: 3 - 4 below 40 km, 7 at 550 km, 9 at 2,000 km.
What is drawn is as in the one indirect draw: the first entry is the draw's own (`firstVertex`), so no shader knows of it, and the colours add up in the same order (all three add; the bloom keeps the
last one's alpha, so the order counts). The length is the one `glare_cluster` goes by, a few frames old and an eighth more. What lies between the list's end and that would be an earlier list's:
`phone_list_tail.comp` puts it out, after the last pass that adds to the list. Where the last list ended stands in the list's own header (`listEnd`), so in most frames there is next to nothing to do, and that dispatch has
no submit of its own; after a jump down it goes in pieces. `state.satellites.draws` = [entries drawn, ranges, pieces of the tail, lists longer than what was drawn (must be 0), by how much, ends that were no number a list can have (must be 0)]. 0 on the PC and in Chrome
with quick turns over Tokyo, Singapore and San Francisco, the lamps being those under the picture alone.
That stored end is the one number the pass believes, and a broken one would mean up to 2^18 steps a thread. So it goes no further than the list's room (85 steps), counts how often it had to be held back,
and the log says so once ("the visible list's end was no number a list can have").
**One stand is unexplained** (S22, site_n13, 2026-12-26, lat -67.0 lon -67.0 at night, 29 s after both passes had run first): the submit `kessler_fireballs` (1 group: the heads of meteors, comets, Moon bases, fires; it has no loop
and does not run without a head) + `phone_list_tail` was 1252 ms from hand-over to its news. The list was of its usual length (5448). The frames had grown from 33 to 73 ms in the two seconds before; at the same
frames, place and time of a second start they stayed at 33. That something outside the app held the graphics is a guess. The heads now have a submit of their own, so the next one names one pass.
**What the long stands have in common** (every submit of 300 ms and more in the four S22 logs of 26 December, sites n11 to n13). *Compiling is one cause, and shown:* in the first frame of the ground a submit of
one 567 KB upload stood 358, 558 and 1081 ms in three of four starts, while five shaders in no warm round were compiled inside that frame; they came back after 319 - 458, 454 - 905 and 1125 - 1307 ms. In the fourth start the
same five took 132 - 433 ms, and nothing stood. They are in the rounds now (`boot.js`, `warmList`), and so is the models' shadow shader, which was listed but passed over because its slope is set while drawing (562 ms at
the first model). *The others share nothing that the log shows:* the two stands over a second after the start (`terrain_raster` x11, 1150 ms, in the middle of a frame with 26 uploads; "(copies only)", 1087 - 1222 ms,
first submit of the frame after a jump, no uploads) had no shader being compiled, and the program's memory was the same before and after. Neither the first submit of a frame, uploads, growing memory nor a picture
read back was there both times.
**A submit of copies says what it copies**: `(copies only)(1) [copy to <buffer> 96 KB x3, ...]`, by the buffers' own names; behind other passes the same list follows them.
**After a jump the draws' length** was the whole roster's, 1.5 million entries for a frame, because the rule for a turning view took all orbit groups. It is no more than 210,000 below 40 km and 600,000 above, both beyond any list
measured there, so no satellite is missing in that frame.
The ranges are in one submit. What is known does not say whether that is enough. The kernel's clock runs per submit, so ranges in one do not restart it; but arithmetic just as long as the orbit pass, in one submit,
never stood still, so a submit's length alone is not the fault. Against it: in the three starts lost in the first frame with the sky the first submit not done was `flare_source` alone, an indirect draw of some
65,000 entries, no more than one range has now. There the ranges change only that the draw is direct. `SATLIGHTSIM_DRAW_RANGES` in the address / `gpu short draws=`: 0 the indirect draw, 1 the ranges (default), 2 a submit for each range of the bloom's and the glare's (their targets
are written out and read back between them; `sat_point` stays in the screen's pass).

**The points' own draw** (`sat_point`) is inside the screen's own pass. A submit ends right before that pass (`recordPrePass`), so
the blurs and the sky are not in the points' submit; between two passes that costs no memory traffic, only the submit. With the points in the pass stay
the restored background, the stars, the planets and the flares' composite. To cut them off too the pass would have to end and begin again, twice: colour and depth of the
whole screen written out and read back, 8 bytes a pixel each way (81 MB a frame at 1080 x 2340), for two draws of three vertices and some thousand stars. Not done.

**The statistics and the rebake.**

- `sat_orbit_stats` (the Statistics window, 23,700 groups: every record, not the list) is **a round over several frames** (`recordSatStatsRound`): 4 pieces of 512 groups a frame,
  8 while a sweep runs; 47 for the live table, so a new one every 12 frames. Everything the shader is told is frozen at the round's first frame
  (`SatStatsState::Round`; the build date too, `EVAL_BUILD_DAYS`), each satellite is counted once by its place in the roster, and the readback waits for the last piece: the
  window never sees part of a round or two mixed. The launches' records are written anew each frame; they are the first pieces, all in the first frame. If a
  fast clock moves the orbits' epoch meanwhile, the round's moment is counted from the new epoch. Other satellites, a constellation switched on or off or another brightness
  begin the round anew (a sweep's samples with it). A finished table is the old one bit for bit: `satstats` -> `live.sum`.
- `sat_rebake` (21,700 groups when the date has moved 7 days) runs in pieces of 2048 in **one** frame: every pass after it counts from the new epoch.
- `state.satellites.stats_rounds` = [rounds complete, begun anew, their pieces in the last frame that had some, the last rebake's pieces]. `gpu short rest=0`: both in one dispatch, as before.

**The streamed ground** (`phoneGround`; SatelliteSimTerrainClip.cpp, SatelliteSimTerrainRaster.cpp). The S22 was lost at 23:42 on 2026-12-25 on the way down from 414 km, 77 s in, 6 km up: the first submit not done
held 21 tile uploads, 11 dispatches of `terrain_clip_bake`, `scene_depth_clip`, the drawn ground (257,472 indices five times) and `scene_depth_clip` again. The bakes write the clipmap's textures, and the passes
behind them read them, in one submit. Which of them stood is not known. Now:

- The tiles' uploads go in submits of six tiles at most, before the bakes (`vkwCutUploads`: a texture upload waits in the queue and goes with the next submit, whatever that holds). A frame of more than 200 ms no longer
  asks for four times as many tiles in the next.
- **The bakes**: a submit each, 2048 groups of 8 x 8 texels at most (`kGroundPiece`, an eighth of a level), about 8192 groups a frame (`kGroundMost`). First what came into the windows of the levels that are in use,
  then the level that is missing, coarse before fine, over two or three frames (`tcBuild_`; its window stays where it was begun, and what the eye moved meanwhile is baked when it is whole). Until then `tcAxU.w` names the next
  coarser one and the readers use that: never a hole. With nothing baked at all, or five levels and more missing (a jump), a whole level a frame, in eight pieces.
- A level the eye crosses more than 64 of its 1024 texels of in a frame is given up, and begun again below 32 (it was 512): the strips of all levels together are then no more than a quarter of a level. Before, a fast
  low flight could bake two whole levels a frame.
- `scene_depth_clip`'s two dispatches and the drawn ground have submits of their own; the ground is drawn in pieces of six wedges (257,472 indices), its target kept over the cut.
- `SATLIGHTSIM_GROUND_SHORT=0` in the address or `gpu short ground=0`: as before. 2: small bakes share a submit, up to 2048 groups in it. `state.satellites.ground` in docs/HARNESS.md.
  The submits cost: 6.3 ms of GPU a frame before, 7.4 now, 7.0 with 2 (Chrome on the PC, a boosted dive from 29 km; two rounds, all alike to 0.1).

What the bake costs: a level is 16,384 groups and 1 - 2 million image writes (one a texel, two from level 3 on), 0.32 ms on an RTX 3070 Ti, 30 - 57 ms on the S22; a piece of 2048 is 0.04 ms there, what a piece of `sat_orbit_near` is (0.037).
In motion every level whose cell changed bakes a strip of at least one group's width, 128 groups, though one texel came in: 10 - 17 bakes and 1,700 - 5,000 groups a frame between 29 km and 300 m. That is normal
and not a level baked twice; a margin of eight texels in the readers would make most of them needless.

**The sky** (`phoneSkyCut`). Every pass of more than about 0.04 ms on the PC has a submit without the others: `potato_sky`, `cloud_march_nc_aurora`, `sat_sky_phone`, `sky_taa_fast`, near a model `mesh_deferred_light`.
Shorter ones share: `aurora_tab` alone before the march in the few frames that make it, `aurora_fill` with `beam_lines`, the two blurs. `SATLIGHTSIM_SKY_SHORT=0` in the address or `gpu short sky=0`: together, as before.

ms on an RTX 3070 Ti (GPU timestamps round each pass, the app as a phone at 25%, 1080 x 1947, 60 moving frames a view, seven views from 550 km to 300 m, aurora in view and not): the median, lowest to highest view, and the highest 95th percentile.

| Pass | Median | p95 |
|---|---|---|
| `cloud_march_nc_aurora` | 0.14 - 0.20 with the aurora, 0.005 - 0.013 without | 0.25 |
| `sat_sky_phone` | 0.04 - 0.10 | 0.11 |
| `sky_taa_fast` | 0.06 - 0.08 | 0.09 |
| `potato_sky` | 0.05 - 0.07 | 0.07 |
| `mesh_deferred_light` | 0.03 | 0.04 |
| `aurora_tab` / `aurora_fill` / `beam_lines` | 0.002 - 0.010 / 0.007 / 0.007 | 0.014 |
| `flare_blur_two` / `flare_blur_two_down` | 0.007 / 0.005 | 0.013 |
| a piece of `city_sprites` / `phone_list_tail` / `kessler_fireballs` | 0.004 - 0.008 / 0.003 / 0.003 | 0.014 |

The march with the aurora in view is the longest pass left in one submit: seven pieces of `sat_orbit_near`.

**Arriving at a model** draws all six faces of the sky's cube around it, their smaller levels, its light, the Sun's shadow maps and the model's own picture. That was one submit of seven kinds of work: 413 ms on the S22 at the
ISS, 203 ms at a Reflect satellite. Each face, the levels, the light, each shadow map and the picture are submits of their own (`recordProbe`, `recordScene`: `between`). In a frame at rest that is one more, for each shadow map drawn anew.

**Submits a frame** (Chrome on the PC as the S22, moving with boost, medians of 6 - 18 frames; a submit costs the S22 about 0.45 ms). "Before" = `gpu short ground=0 sky=0`. The last two counts hold up to 13 baked tiles, most just after a jump.

| View | Before | Ground in parts | Sky too | At 0.45 ms, before -> now |
|---|---|---|---|---|
| 300 m, day, no aurora | 22 | 29 | 41 (12 tiles) | 10 -> 18 |
| 6 km, dusk | 22 | 33 | 45 (13 tiles) | 10 -> 20 |
| coming down at 100 / 29 km with the aurora | 34 / 37 | 51 / 47 | 54 / 55 | 15 / 17 -> 24 / 25 |
| a city at night, 300 m | 36 | 44 | 52 | 16 -> 23 |
| 550 km with the aurora | 39 | 59 | 63 | 18 -> 28 |
| near a model | 31 | 35 | 41 | 14 -> 18 |

The sky's own share is 2 - 6 submits (1 - 3 ms): the upscaling, the sky, the blurs; with the aurora `potato_sky`, the march, the fill; near a model its lighting. The rest of the difference between the last two counts is tiles.

**What still shares a submit on a phone** (2026-12-26; `Module._vkw_flight_frame()` logs what was in each submit of a frame): the short passes above; the screen's pass (the restored background, `sat_point` in up to 7 ranges, the stars, the planets,
`flare_composite`, a model's composite, the UI; 0.15 ms); `flare_source` in 2 - 7 ranges, `glare` in as many; a model's `mesh_shadow` and G-buffer (0.05).

**Everything that walks the visible list or the satellites on a phone.** The list's length, at the equator at dusk: 205,946 from 35 km, 304,000 from 300 km, 355,000 from 550 km, 512,000 from 2,000 km,
596,000 from 3,500 km, 1,117,000 from 100,000 km (sea level: 154,920; at 45 deg 118,877, at 70 deg 94,597). The roster: 1,388,617, and 131,072 launch records.

| Pass | Walks | Most in one dispatch or draw |
|---|---|---|
| `sat_near` | the roster | 131,072 (2048 groups) |
| `sat_view` | the near list | 131,072 (2048) |
| `sat_orbit_near` | the list of those in the picture, the near list or the roster; the launch records | 32,768 (512) |
| `sat_flare` | the visible list | 65,536 (1024) |
| `glare_cluster` | the visible list | 65,536 |
| `water_points` | the visible list, 2048 stars, the lamps for the water | 25,000 |
| the draw of the points in water: direct | their list | 16,384 points a submit, all of them on 12 times the target's pixels at most |
| `sat_orbit_stats` | the roster | 32,768 |
| `sat_rebake` | the roster | 131,072 |
| `sat_orbit_census` (while Missions > Reflectors is open) | the mirrors | 5,000 (79 groups) |
| `flare_source`, `glare`, `sat_point`: direct draws | the visible list | 65,536 a draw, six vertices an entry |
| `phone_list_tail` | what an earlier, longer list left behind the end | 131,072 (two words written an entry, nothing else) |
| a tap's copy of the list | the visible list | all of it, 36 bytes an entry (7 MB at 206,000) |

`kessler_fireballs` and `city_sprites` add to the list and do not walk it. The passes of the satellites' shadows on themselves (`sat_occlusion_*`) do not run on a phone, nor do `sat_slots` (a test's) and photo
mode's. In milliseconds of an RTX 3070 Ti: a piece of `sat_orbit_near` 0.037, of `sat_flare` 0.013, `glare_cluster` over 204,267 entries in one 0.015 (over 929,752: 0.054), the three draws over 204,267
0.016 + 0.012 + 0.006, over 929,752 0.057 + 0.052 + 0.045.

Low, Medium, High and Ultra dispatch the clouds' march indirectly (`cv2TileBuf`, `cv2RayBuf`), and no phone has been cured of that: a phone is not offered them ("Three modes").

### A fast clock

At 1 h/s from 300 km the S22 took 116 ms a frame, 33.5 at real time (n16, 2026-12-27). A satellite goes 26 degrees in such a frame, so no near list lasts: each frame
asks the whole roster for one (`sat_near`, 12 submits), and the orbit pass, `sat_flare`, `glare_cluster` and the draws over the list have room for the longest there
can be, because its length comes back some frames later: 117 submits, of which most hold threads that leave at once. An empty submit is 1.2 ms there. Four
switches (`gpu short`, `state.satellites.fast_clock`); a phone runs `piece=1024 guess=1 lists=1 fast=0` since the S22 has measured them (n20, below):
- **`piece=`** 512 (as it was), 1024 (now), 2048, 4096 groups of the orbit pass in a submit; `sat_flare` twice, `sat_near` four times as many, `glare_cluster` in proportion. By the
  S22's times a full piece is some 6, 13 and 26 ms.
- **`guess=1`** (now): how long the near list and the visible list are is taken from the lengths that came back last (the longest, an eighth, and twice what they differ by: `nearExpect`,
  `PhoneList::expect`). For the compute passes this only says where the small pieces end; the rest of the roster follows in pieces of 8192 groups (`kEmptyPiece`), so nothing can
  be missed. The three draws over the list do end there, as they do at real time with an eighth more: they may only while the last lengths can be trusted (next).
- **`lists=0`**: no list for a single frame, the orbit pass asks the roster itself.
- **`fast=1`**: the satellites' passes every second frame where one goes over a degree a frame. All are drawn in both, at their last place. Uneven, so it stays off.

The S22, 300 km at 1 h/s (n20, A B A B): 117 ms a frame before, 107 with `piece=2048` alone, **82** with `piece=1024 guess=1` (GPU 111 to 73, own work 53 to 40), 82 to 87 with
`piece=2048 guess=1`, 67 to 75 with `fast=1`.

**When the last lengths are trusted** (`phoneListTrust`, before the orbit pass; `PhoneList::doubt`, `dusk`). A list longer than the draws go over loses its last satellites for that
frame, and the first version did lose some in a Go to at 1 h/s. The lengths say something about the next list only while nothing but the clock moves, and that evenly. Else, and for 20 frames
after, the draws take the longest list there can be, as before:
- a satellite is followed or flown to, or the flight home is on;
- the clock leaps, stops, turns round, or takes steps four times as long or as short;
- the view has turned (or its width changed) by 0.05 rad within 8 frames, or the eye has gone 5 km or a tenth of its height;
- constellations are switched, a visibility setting or the roster's size changed;
- a list was longer than the lengths before it said, though it was drawn whole;
- below 100 km no list of the last 16 was counted under a sky as dark as this one (Sun and Moon within 2 degrees of what they were for it): dusk triples a list within
  some frames of 1 h/s. Without this rule two frames of 300 on the ground lost up to 4,642 satellites.

The estimate is the longest of 16 lengths, an eighth, twice what they differ by, and 8192. It stays an estimate, so every frame is checked when its own length is back: `state.satellites.draws`
= [.., lists longer than was drawn (must be 0), by how much, .., frames checked, frames the estimate alone would have cut, frames of doubt left, the last reason].
A PC as the S22: 11,910 frames checked one by one, none cut, 7,904 of them drawn by the estimate; it alone would have cut 41. Go to, hop and the way home at x1, 5 min/s, 1 h/s and 1 d/s;
turns of 3 to 90 degrees a second, other views and widths, other places, leaps, reverse, every speed after another, constellations off and on; 24 stands of 150 to 500 frames from 2 m to
2,000 km at 5 min/s to 1 month/s. The clock stopped at one time: 56,746 visible from 300 km, 44,372 to 44,388 from the ground, old and new.
A stopped clock lets the satellites' passes rest only after the draws are back at the list's own length: before, a pause from a fast clock could leave them at 210,000 to 670,000 places.

On a PC as the S22 (0.1 s a frame, submits a frame by `gpu passes`), 1 h/s from 300 km:

| | sat_near | orbit | sat_flare | glare_cluster | places drawn over | all submits |
|---|---|---|---|---|---|---|
| as before | 12 | 46 | 23 | 11 | 664,000 | 117 |
| `piece=1024` | 6 | 24 | 12 | 6 | 664,000 | |
| `piece=1024 guess=1` | 6 | 9 | 4 | 1 | 104,000 | 45 |
| `piece=2048 guess=1` | 3 | 7 | 4 | 1 | 104,000 | 35 |
| `piece=1024 guess=1 lists=0` | 0 | 24 | 4 | 1 | 104,000 | 52 |

The same satellites (53,293 - 53,306 in the same frame, as far apart as two runs of the old way) and the same number of beams at x1, 1 h/s and 1 d/s, from 300 km and from the ground, also while
the view turns 25 degrees a second; no list cut short in 760 looked at.
From over 60 km the depth image is the smooth Earth's and has no shadows: it is no longer made anew because the Sun has moved (three submits a frame with a fast clock).

### The view in motion

The user's own play (n23, 2026-12-27, 11 minutes at the window's 2340 x 1080 and upright) took 75 - 137 ms a frame where the still views of the test pages take 34 - 50, and 200 - 278 for half a minute
after a flight down. Two causes that a still view does not show, both off with `gpu short moving=0`:

**The satellites' passes.** 10 - 43 ms a frame in motion against 1 - 2 standing still. Their rests and lists were made for an eye that stands.
- **Near lists** (`phoneOrbitDispatch`) were left out from 3,000 km up: 24 pieces, the whole roster, in every frame. Now up to 8,000 km (`listsTo`; `kNearCap` 800,000, 1.6 MB more). A fast flight (18 km a frame
  700 km up) made a list for each frame out of the whole roster; now (`hurry`) one with room for 20 frames is made in four, and begun at a fifth of its room.
- **Rests in motion.** The visible list holds directions and distances from the eye of its own frame. In a rested frame the draws over it (points, bloom, glare and its grid, the glints in water) get the
  eye's way since then in the last column of `skyView` (`phoneListView`), and in the others how far east, north and up have turned with it (left out, everything in the list was 2 of an S22's pixels off in 12 km
  a frame; the mirrored lights in water still leave it out), as `view * (direction, 1 / distance)`: a city lamp is where it is seen from here, a satellite is out by its
  own way in one frame, as in any rested frame. So the eye may go 4% of the way to the nearest thing, and turn 0.09 rad less that, between two passes. They rest up to 0.25 s of clock a frame (it was
  0.12: slower frames never rested), from 2,100 km up too (`phoneSatRoom`: the satellites are then below), and four frames in a row where none goes a third of a pixel meanwhile (`phoneRestMost`).
  Between 270 and 2,050 km they still pass in every frame: satellites are all round the eye.
- **How far off a rested satellite is.** While the eye stands, as before: one pixel of the page (3 of an S22's) in the middle of the picture for a satellite 320 km up, while the frame rate is short of its
  goal, a third of that else; in the corners that is up to three times as much. In motion one pixel anywhere: `phoneSatWay` takes the most one can go meanwhile
  anywhere in the picture and 0.1 rad round it: how near the shell they fly in is along each ray, and what an angle is worth there (three times as much in the corners of a 60 degree picture as in its middle).
  `gpu short check=<n>` measures it, for each n-th satellite in the picture of every rested frame: the place it is drawn at against its orbit at the frame's own time (`satellites.rest_check`).
- **None may be missing.** The list leaves out what stands behind the Earth. When the eye climbs or flies high up, satellites come over the Earth's edge from one frame to the next, and a rested frame did not have
  them: 550 a frame at 3,700 km climbing 12 km a frame, 1,600 at 10,400 km climbing 22, some hardly dimmed by the air. So the satellites rest only while no line of sight can have risen 2 km over the edge since the list was made
  (`phoneRimWay`: the eye's way across that line and the satellite's own). What comes up below 2 km the air dims by 8 magnitudes. Climbs and flights from 700 km up therefore hardly rest any more; standing and turning do.
- Measured 2026-12-27 (`check=4`, frames of 0.06 s at 1x; still, turning, climbing, flying, both; 36 to 10,000 km), in pixels of a picture 1,080 on its short side: 2.3 at most from 36 km looking up, 1.4 at
  150 km, 0.7 at 2,500, 0.6 from 3,500 to 7,000, 0.3 at 10,000; at 700 km and at 5 min/s they never rest. In pictures of one instant with and without rests, 0.1 in the middle of the satellites, and the
  1,985 lamps from 36 km as near to each other as two pictures without. (From 700 km up the lamps are the ground's, not the list's.) Such pictures have to be a multiple of 16 frames apart: the sky's
  and the aurora's parts take turns, and 33 frames apart they differed by more than anything here.
- The desktop's `sat_point.vert`, `flare_source.vert`, `glare.vert`, `glare_cluster.comp` and `water_points.comp` compile to the same bytes as without all this: the phone's have the line behind `PHONE_LIST`
  (`sat_point_phone.vert.spv`, `flare_source_phone.vert.spv`), `GLARE_GRID_EIGHT` and `PHONE_PIECES`.
- Rockets' lights keep them from it only when they are in the picture and move by themselves (`phoneRestShows`); their number changing somewhere no longer does.
- `state.satellites.second_frame` counts what kept each frame from resting, and the `frames:` line says in how many percent of the frames they rested.

A PC as the S22 (0.095 s a frame, turning or flying; pieces a frame of `sat_orbit_near` / submits in all, `gpu passes`):

| | n24 | now |
|---|---|---|
| 36 km, still, dusk | 3.3 / 46 | 2.3 / 38 |
| 7,000 km, turning | 24 / not measured | 5 / 42 |
| climbing past 40,000 km | 24 / 89 | 6 - 12 / 51 - 66 |
| 100,000 km, still / turning | 24 / 60, 24 / 83 | 6 / 46, 6 / 44 |
| 700 km, flying | 8 + 7 of `sat_near` / 60 | 7 + 2 / 50 |
| 700 km, turning | 4 / 36 | the same |

The same satellites with the clock stopped (542,717 at 7,000 km, 65,844 at 60 km, old and new), no list drawn or worked through short of its end.

**What works beside the frame.** The refraction's table was made anew four times a second, on two threads, whenever the eye rose or sank or the Sun stood near the horizon (dusk: where the app starts),
also with nothing moving. On a PC that is 0.5 - 1.9 s of work a second; on an S22, whose cores take two to three times as long, two of them never came to rest, beside the tiles' decoder (0.4 - 0.5 s a
second after a flight), the launches' and the browser's own. The user's half minute of 200 - 278 ms had every part of the program's own work three to five times as long at once, as when the cores are
shared: a conclusion, not a measurement. (With seven times a table's own time between two, 0.34 - 0.38 s a second were left on the PC; eleven has not been measured.) A phone now lets eleven times a table's own time pass before the next, and 2 s where the height has not changed. Each new table also makes the stars' (10 ms of an S22's frame).
The streets' lamps are solved once a second while tiles come in, not four times (17 ms of the S22's frame there).

**Telling a slow phone from a heavy view**, in each `frames:` line: `the clocks: graphics A ms, its memory B, this thread C (longest D); beside it (ms a second): tiles .. launches .. refraction ..`. A and B are fixed
work, an eighth of `gpu_reference_ms`' arithmetic or 12 MB copied, in turn twice a second, at the end of the submit that holds nothing but `flare_blur` (none of its own: `flight.h` `clockDue`, 1.3 ms each on an S22), scaled to
what `gpu time` calls `gpu_reference_ms` and `gpu_memory_ms`: 11.4 and 6.6 on an S22 at its full clock. 0: none came back by itself. C is `core_ms`, 1.2 there, taken once a second: a median
that is higher means a lower clock, only the longest that others have the cores. "beside it" is what the other threads worked (`PhoneWork.h`).

## Launch plumes

`SatelliteSimPhonePlumes.cpp`, `phone_plume.vert/.frag`, `phone_plume_lay.frag`; behind `phoneProtoPlumes`, Planetarium only (`phonePlumesOn`). None of the desktop's plume passes runs:
those march each of up to 256 Gaussians through every pixel, in one long indirect dispatch.

- **The same exhaust as a PC's.** `buildParcels` makes a launch's parcels once on a worker (at most two at a time, none while time runs faster than x3600). `PhoneTrail`
  keeps their paths at 36 ages, 0.5 - 0.7 MB a launch. A trail that is late eases in; one out of the list for 300 frames is dropped.
- **Pieces, not Gaussians.** A burn is a chain of round columns between knots; neighbours share the knot, so there are no beads. Along a ray a column's optical depth has a
  closed form, that of a line of round Gaussians (`erf` along, a Gaussian across; an open end is as round as the column): one evaluation a pixel and piece, no march. The pad's cloud and the burst at
  staging are balls. No hollow shell: its ends were cut straight, a bright box in the bell.
- **Old exhaust high up lies in layers**: kilometres high, far wider. Its pieces are round in a space stretched along their up (`flat_`), with the heights `SatelliteSimPlumeShell.cpp` gives it. Round, the eye
  seemed to stand inside them and they were thinned away: no wide dome. The PC lays that exhaust in a map of 25 - 40 km a texel, which blurs it: so near exhaust above 105 - 125 km
  is at least 40 km wide (the dome over a twilight launch), and what is wider than 70 - 130 km fades to a fifth.
- **The streaks at the ship** are threads of their own round the bell, `launchFillVisuals`' numbers: up to 8, half of the exhaust there.
- **How many**: `kMost` = 384 pieces a frame, shared by the nearest four launches on the picture. Knots are thinned by powers of two, by their width and size on the picture, and slide onto their
  neighbours' middle before they go. A launch with more than its share gets longer pieces (`coarse`, up to x64), at once; it is never left out.
- **How many pixels**: thin pieces go to a picture of the sky's size, wide ones to one of half that. Together at most `kMostTexels` = 1.8 million pixels are shaded; above it more pieces go to the
  wide picture and that one shrinks, down to 0.3 of its width. A piece behind the Earth or fainter than a step of the screen is not drawn.
- **Light, once a knot, on the CPU**: the Sun through air and ozone with the Earth's shadow, the ice's phase and colour by height, the sky, the engine lights. In the shader the
  piece's own shadow and what light scattered often adds. The balls of the pad's cloud shade one another (44 at most, each with each). High up at night, exhaust out of the Sun is thinned: it would only be a dark hole in the lit exhaust behind it.
- **Laid over the sky before the tone curve, not after.** The sky's picture is display light already, so the layer turns the curve round (a 12-step table from the CPU), adds the plume's
  light to the sky's, and takes the difference, the curve of the sky read back weighed with what is left of it: at its full weight look C's steep top, which reads back wrong a channel at a time, dyed a pad's grey smoke olive and red before a bright sky. The curve of the plume's light alone lost everything faint in its foot: no wide dome, and what was left of it deep blue. Tested against the depth of the models. How much of the sky stays behind it depends on how much of that light comes from in front.
- **By day it gives the sky back** (`dayness`; at dusk and by night nothing of this and the next line): what thin exhaust hides of a bright sky it scatters toward the eye again, 0.85 x its albedo, as
  `cloud_march.comp` does. Without it a thick trail loses as much light as it adds: it faded out halfway down. Below 3 - 12 km its faint skirt is cut (`Piece::h.w`), a crisp edge.
- **The pad's cloud by day has its own light** (`plume_brick.comp`'s): grey droplets, not the ice's colours (olive), nothing given back (blue holes), the sunlit ground's light, the sky's, and a Sun's shadow that
  ends at an optical depth of 2, for one sees its skin. The factors are fitted to the PC's pictures at 14, 40 and 100 s, each over its own exposure. The jets leave six at a time, each its own way: every second one is one side of the cloud, so another half is taken each time.
- **A submit for each of the three pictures** (`phoneSkyCut` before, between and after), one direct draw in each. Any number not finite in the list: no draw that frame.
- **Off**: no pass, no memory, not in the warm-up lists. On: the shaders are made ahead ("Three modes"), "Loading the launch plumes" until they are there. Switched off, all is freed (`recordPhonePlumes`).
- `state.satellites.plumes`: pieces, screens covered, each launch's share, `plan_ms`. `SATLIGHTSIM_PHONE_PLUMES=desktop` draws the desktop's plumes on a phone's Planetarium instead (a test; they need the
  volumetric clouds for the trail in the lower air).
- **Cost** (native phone build, 2340x1080, 3070 Ti; whole frame, on less off, two pairs each): 0.12 / 0.14 ms a twilight launch from orbit, 0.20 / 0.12 the bell from 100 km, 0.17 / 0.16 a day launch at 5 km, at the pad by day 0.02 - 0.05 at 14 s, 0.10 / 0.11 at 40 s, 0.13 / 0.14 at 100 s, 0.09 / 0.10 by day
  from orbit. Times 55: 2 - 11 ms on the S22, an estimate, not measured there. Chrome as the S22: the two pictures 1 - 3.6 ms together, a single one at worst 6.1. CPU 0.2 - 0.6 ms a frame on the PC. Graphics memory about 10 MB, trails 2.5 - 6 MB.
- **The ceiling** (`SatelliteSimPhoneFx.cpp`): nothing of the exhaust works out its light a pixel of the screen. On 27 Dec the user stood beside a burning ship 81 km up and the S22 took 301 ms a frame, 70 - 88 of it
  in the main pass.
  - It was the engine's flame, not the trail: `orbital_fx`'s cone goes 32 steps along the ray in every pixel of the screen, and up to 512 wisps of up to 280 pixels lie over it. In the same place the PC's main pass took 4.35 ms with it, 0.45 without;
    the trail's layer, over all of the screen, 0.08 of that.
  - **Flames, wisps, a ship's vents** (`-DOFX_TILE`): into a picture of at most 768x512 round what they cover, in a submit of its own before the main pass. `phoneFxPlan` adds up the pixels their cones cover, and a share for the wisps;
    up to `kFlameWork` = 75,000 the picture has a texel for each pixel (the far view: as before), above it is coarser, so that it never shades more. A wisp is never thinner than a texel, its light spread over it.
  - **The trails' layer** (`-DLAY_SMALL`): at twice the resolution of the pictures it is made of, 936x432 on an S22, after the sky, in a submit of its own.
  - **Laid over the screen** in the main pass: two or three reads a pixel. `phone_over.frag`, the trails: at their mean depth, tested against models and ground. A texel says how much of it is there, so
    that the trail reaches the ground's edge and leaves no pale line along it. `phone_flames_over.frag`, the flames: the second picture has the mean and the spread of the light's distance, and a model hides
    the share that is behind it (its distance: `sceneDistView`). With one depth for all of it the pad's fire drew hard blots on the launch mount.
  - `phone.plume_cap` (for measuring, in no window; default 3): 1 the flames, 2 the trails, 0 straight onto the screen as before. `state.satellites.flames`: `work` in pixels, `scale`, `rect`.
  - The desktop's `orbital_fx` is byte for byte what it was, and a phone does not build it.
- **Weaker than on a PC**: the long thin bands to both sides at dusk (rounder here), the lumps of the pad's cloud (softer), no fibres.
- **Potato** would need `launchFillVisuals` to list the launches there, the scene depth and the engine lights it leaves out.

## The ground

What the S22 showed on 2026-12-24 (Planetarium, 930 ms a frame): no sky, no ground, and a black rectangle over the top left 0.6 x 0.6 of
the screen with no point of light in it. Two faults:

- The rectangle was ours. The sky is resolved into images of `skyTaaOutScale_` (0.6) of the screen, and `taa_depth_restore.frag`'s
  pipelines had that size as their fixed viewport in a pass of the whole screen: outside the corner nothing had a depth, and stars and
  satellites shone through the ground there. They have the screen's viewport now. A pipeline that draws into the main pass takes
  `swapExtent`, never the images' size.
- The black was the sky pass's. Its shader ran (150 ms), and what it left was not 0: the screenshot is (1, 2, 4) of 255 in the sky and on the
  ground alike. Of the faults put into it on a PC, one draws those numbers in both: **an eye height no eye has** (1e30 m). Every
  output 0: (0, 0, 0). An empty half-size composite: (1, 2, 4) on the ground, (3, 2, 7) in the sky. A wrong raster, a wrong first hit:
  a dusk sky or (8, 8, 4). That height is `TerrainFrame`, written by `scene_depth.comp`'s first pass and read by every pass that stands
  on the ground. Which driver fault makes it is not known; no PC shows it. So the picture guards itself and the phone can be asked:
  - **The eye's height**: `scene_depth.comp` writes no ground above 9,500 m and no NaN (sea level instead); the phone's sky takes the
    program's own height when the buffer's is further than that from it.
  - **`SKY_STAGE(k)`** (`sat_sky.frag`, the phone's two sky shaders only: `SKY_GUARD`): after each part of the light a colour that is no number
    falls back to the light before that part, and the pixel's alpha says which part it was (1 + k; `sky_taa.comp` takes anything over 1
    as an ordinary pixel). Ground pixels without a usable colour take the plain day and night maps on a smooth Earth.
  - **No output without a target**: `gl_FragDepth` in a pass without depth becomes `@location(7)` on the web; the phone's sky no
    longer writes it.
  - **`phoneGroundCheck`** reads the exposure meter's copy of the finished frame: sky over a Sun higher than -7 degrees, or ground whose
    Sun is over 6 degrees, black in nine tenths of the samples for 12 readings, is given up: the ground's relief first, then Potato's
    sky. It says so on the screen and in the log ("ground: ..."); `SATLIGHTSIM_GROUND_CHECK=0` turns it off. Every visit logs one line
    "ground under the eye: X m (graphics card), Y m (elevation map)".
- **Potato after another mode**: Potato makes no haze volume, and below 100% it is drawn by the full sky's shader, which went on
  reading the last one: from orbit into Potato, a black sky by day. `skyAp.x` is 0 there, on every machine.
- **Potato holds no streamed ground on a phone** (the owner, 2026-12-25; `groundWanted`), but the eye stands on the real one: `updateEyeGround`
  fetches the heights under it alone (zoom 10, and 13 near the ground or 11 above 500 m; neighbours only near a tile's edge), for the program
  only: 0.1-0.5 MB a place, 128 KB of memory a tile, no picture, nothing for the graphics card. Without them the height came from the 18-km map:
  173 m at San Francisco's shore. A tile that comes in moves the eye by the difference (`keepEyeOverGround`); a look-up's height is
  set anew over it (`lookupOnGround`). Without a connection the 18-km map stays, and the eye is put right when the tiles come (asked for again every 3 s).
- **`?earthtest=1`** (`page/earthtest.js`): the app goes through seven views by itself and logs one line per link, `ok`, `WRONG`,
  `MISSING` or `DIFFERS` (streamed: other tiles than the PC's), with a small picture of each view. First whether the device keeps the
  sky's combination of targets and the resolve's writes at all, then the sky pass's colour and depth, the resolve's, the maps, the
  streamed tiles, the clipmap. `python web/tools/earthtest.py <log>` prints them and writes the pictures. After a change of the
  textures' sizes or formats: `?earthtest=save` on a PC, then `earthtest.py <log> --save`.
  The script holds each view with `wait seconds 3` (`wait seconds=3` returns at once: the next view's textures are read then).
- **Street lamps in rows and cars at night** (2026-12-27; `clouds.city_road_lamps`, `clouds.city_cars`, both on; terrain.md "Real streets", "Cars"):
  the lamps are in the decoded street tiles and cost no pass; the cars are one draw of at most 1,024 x 18 vertices in the main pass, listed by the
  program each frame, to 1.5 km and 1,200 m up. By day, or with the switch off, there is no draw; off, no pipeline and no buffer either.

### The ground during a flight

A Go to, a hop or the way home takes 0.8 - 2.5 s, at up to 1,500 km/s. On the S22 (2026-12-27, site n15c) ground to the ISS drew 5 frames in 2.0 s:
the ground under the eye went on being made, a new anchor every 300 km and with it a whole level in one frame, for places nobody saw. Now
(`groundInFlight`, `GroundFlight`; `gpu flight on|off`):
- **Leaving** (until the eye is 300 km from the anchor): what is there is drawn; nothing is baked, uploaded or asked for.
- **Ahead** (the rest; at once on the way home from further than that): all work is for the flight's END, 1 - 4 pieces a frame so that the levels are
  there when it ends, and a few tiles a frame (`groundTiles`: 2 of the heights; of the pictures and the streets 1 on the way home and none to a
  satellite). Tiles still arriving for the place that was left are dropped before they cost an upload.
- The bakes ahead have a set of their own (`tcBakeSetAhead`): the clipmap's numbers and a copy of `CloudParams` for the flight's end, because the noise anchor, the
  DEM texel, the pads and the coast patches in it are relative to the place (`fillTerrainAnchor`, `launchFillPadParams`, `weatherFillSeaParams` take one).
  The readers have the eye's numbers, and the global maps until they are over levels that lie round them.
- On a PC as the S22 (0.1 s a frame, 24 frames a flight) off / on: ground to the ISS 130 / 73 pieces, ISS to a Starlink 115 / 37, home 138 / 124; tiles 18 / 28, 53 / 28,
  16 / 74. At the landing off had 24 height tiles missing and drew a flat ground 34 m too low, on had them all; whole after the same time. The frame times of a PC
  do not differ.
- **`mesh_shadow` was compiled in the flight** (396 ms): `warm.json` still had its state from before the pipeline named its slope bias. A pipeline whose state
  changes needs its line there changed (`warm_list.py` names it).
- **The launch records** went to the graphics card one copy each, over 500 in a submit. The shared slots' now go in a few runs, what lies between two of
  them sent again from the program's own copy (`LaunchState::sent`).

What each link asks of a device (all of it is there on the S22 by its feature list, unless said):

| Link | Asks |
|---|---|
| Elevation, water map (R8), day and night maps (BC7 with mips) | `texture-compression-bc`; sizes to 8192; a linear sampler |
| Streamed elevation (`r32float` array) | read with `textureLoad` / `textureGather` in an unfilterable binding (`readFloat32ByHand`) |
| Streamed pictures (BC7 array, encoded by the program) | copies of 4 x 4 blocks into layers |
| `terrain_clip_bake.comp` | `r32float` and `rgba16float` array storage, write only; 66 KB of WGSL; nothing past 64 KB in a buffer |
| `terrain_raster.vert` | textures, a sampler and a read-only storage buffer in the VERTEX stage; no far fields |
| `scene_depth_clip.comp` | `rg32float` storage; its first pass writes the eye's ground height (`TerrainFrame`), which the sky and the raster read: one bad number there moves everything |
| The sky (`sat_sky_taa_nc_clip.frag`) | `rgba16float` + `r32float` targets with `stencil8`; 570 KB of WGSL; far fields by index |
| `sky_taa.comp` | `rgba16float` and `rg32float` storage; the sky's size from a push constant (`c2e2.w`, `e2p0.w`): 0 there reads outside the image, black at depth 0 too |
| Exposure | the meter's `rgba16float` copy, read back each frame; no number and infinity count as 0 there |
