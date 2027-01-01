# Photo mode

Photo mode puts a real camera or telescope in your hands. You pick an instrument, point it, set a shutter time, and
the program exposes a frame the way that sensor would record it: stars to the depth the aperture and the exposure
reach, satellites as streaks or points, the landscape, clouds and city lights under them, noise from the sensor, and
the Sun's flare for that lens. This page is the player's guide: how to open it, what each control does, what it costs
and where the files go. How an exposure is computed is on [Photo mode (simulation)](../simulation/photo-mode.md), and
how the frame is drawn and displayed is on [Photo mode (rendering)](../rendering/photo-mode.md).

Photo mode is separate from the **HQ photo** (F8), which saves the normal eye view at high quality; see
[Features tour](features.md#pictures).

## Opening photo mode

- Click the **telescope** button in the picture group of the time bar (bottom left, between HQ photo and record
  video). The button stays lit while photo mode is open.
- Or press **F** (*Photo Mode* in the key bindings).

Either one opens the **Photo mode** window at the right edge of the screen and, with it, three things over the sky:

| Element | Where | What it is for |
|---|---|---|
| **Photo mode** window | Right edge, movable and resizable | The setup: instrument, pointing, what the sky contains, sensor options, export |
| **Camera bar** | Under the field frame, or bottom centre | The controls of one shot: shutter, time, stop, ISO, meter, Live View |
| **Field frame** | On the sky | A thin rectangle with a cross at its centre and a tick toward the top of the image: what the sensor covers |
| **Frame panel** | Over the sky, movable and resizable | The picture, with its histogram, the display buttons and the save buttons |

Pressing **F** again, or closing the window, leaves photo mode. The window's choices are saved in `settings.json`
when it closes.

The first time it opens, photo mode is set up as a camera on a tripod: the **Landscape 14 mm f/1.8** instrument using
its whole sensor, pointed where you are looking, with auto exposure on. The instrument list is shown so you can pick
another one straight away.

## Taking a picture, step by step

1. Open photo mode and look at what you want in the picture. The field frame follows your view.
2. Press the round **shutter** button at the left of the camera bar. With auto exposure on (the **A** button is lit),
   the camera meters the light first and sets the shutter time (and, on the landscape camera, the stop and the ISO).
3. The status line at the top of the window reports the steps: *Rendering the scene...*, *Metering the light...*,
   *Exposing: x of y s*, *Processing*, then *Done: one exposure*.
4. The picture appears in the frame panel. Press **PNG** or **JPG** in the panel's title bar to save it. Nothing is
   written to disk until you save or export.
5. Press **Esc** or the panel's **X** to put the frame away and return to the sky. The eye button on the camera bar
   (*Show the last frame*) brings it back.

## The camera bar

The camera bar is a dark rounded panel that sits 8 UI pixels under the field frame while the whole frame is on screen
and there is room for it; otherwise it docks at the bottom centre above the time bar, moving aside for the window and
the frame panel. When one row does not fit, it breaks into two rows after the ISO cell. It is drawn only while the
Photo mode window is open and the interface is shown. From left to right:

| Control | What it does |
|---|---|
| **Shutter** (round camera button) | Starts the exposure or the sequence. While one runs it reads **Stop** with the progress, and stops the run |
| **Exposure time** | The shutter time of one sub-exposure. The minus and plus buttons step by a third of a stop through the usual shutter speeds, from 1/32000 s up to 3600 s. Click the value to type one: `1/4000` or a number of seconds |
| **Stop** | The lens's f-number, only on instruments with an iris: f/1.8 to f/16 on the landscape camera, f/2 to f/22 on the wide-field lens. Type `8` or `f/8` |
| **ISO** | Only on the landscape camera: whole stops from ISO 50 to ISO 25600, base ISO 100. Astronomy cameras show a **Gain** read-out in electrons per count |
| **One / Sequence** | One exposure, or a sequence of sub-exposures combined into a stack |
| **Subs** | The number of sub-exposures of a sequence, 1 to 1000 (default 10) |
| **Frame lock** (pin) | Lit when the frame is locked; see [Pointing and the frame lock](#pointing-and-the-frame-lock) |
| **Light meter** | A scale from -3 to +3 EV with a tick per stop and a marker; see below |
| **A** | Auto exposure. On for a new settings file and after **Reset photo mode** |
| **Live** | Live View; see [Live View](#live-view). Off by default |
| **Eye** | *Show the last frame*, present when a finished frame is put away |

### The light meter and auto exposure

Click the meter to take a reading. The marker shows how far the current shutter, stop and ISO are from the exposure
the meter recommends: at the centre the frame is exposed as metered, to the left it is underexposed, to the right
overexposed. An arrow marks a reading past either end. The meter's tooltip gives the recommended shutter, stop and
ISO, the metering mode and the compensation in effect.

The meter says **no reading** until it has measured, **metering...** while it measures, and marks the value **stale**
when the camera has turned by more than 2 deg (or a quarter of the smaller side of the field, if that is larger),
when the simulated clock has moved by more than 120 s, or when the instrument has changed.

With **A** lit, the shutter button meters first and applies the recommendation, so every shot is exposed for the
scene in front of it. With **A** off the bar's values are yours, and the meter only advises.

The **Capture** group of the window sets how the meter weighs the frame (**Metering**: *Average*, *Centre* or
*Highlights*) and a **Compensation (EV)** from -3 to +3 in thirds of a stop.

## Live View

**Live** on the camera bar turns the frame panel into a moving preview of what the instrument sees, at the exposure
set on the bar: the landscape and sky, the Sun and its flare, stars, planets, comet heads and satellites. It runs
inside the normal frame loop, so you keep flying, looking around and running time while it shows. The preview is at
most 960 pixels on its long side; the exposure you take is the full image.

With **A** lit, Live View adjusts the exposure by itself a few times a second, like a camera in an automatic mode:

- On the landscape camera it holds a shutter near 1/30 s, raises the ISO up to 25600 as the scene darkens and then
  lengthens the shutter up to 1/4 s. In daylight it stops the lens down toward f/8 and shortens the shutter.
- On an astronomy camera it changes the shutter only, up to 1 s.

The live meter reads the scene (landscape, sky, clouds), not the stars and satellites drawn over it, so a bright
satellite crossing the frame does not pump the exposure.

Live View pauses while an exposure runs, during an HQ photo and during a cinematic, and it is not available on the
**Potato** graphics tier.

## Exposures and stacking

The **Capture** group's **Shutter** row chooses how an exposure relates to the simulated clock:

| Shutter | What happens |
|---|---|
| **At once** (default) | The whole exposure is computed now, for the span of simulated time that starts at the current moment; the clock does not move |
| **With the clock** | Each sub-exposure builds up as simulated time passes. Speed time up to finish sooner; while time is paused the status line says *Time is paused: the sub builds up once the clock runs* |

A **Sequence** takes the number of **Subs** set on the bar and combines them. With a sequence selected the Capture
group shows a **Gap (s)** between subs (0 to 3600 s), the **Total** (subs x time), and **Show the stack as it builds**.

The **Sensor** group decides how subs are combined:

- **Combine**: *Mean* (the plain average), *Sigma clip* (the default: values far from the others in a pixel are
  rejected, which removes satellite trails from a stack) or *Live* (a running stack).
- **Clip threshold (sigma)**: 1 to 10 in steps of 0.5, default 3.
- **Align subs on**: *The sky* (stars stay put, the default) or *The sensor*.
- **Combine again** recombines the subs already taken after one of these has changed.

The frame panel's **Image** choice (in the **View** group) picks what you look at: *Ideal* (the light with no sensor
noise), *Raw* (the last sub as the sensor records it), *Stack*, *Rejected* (the light the sigma clip threw out: the
satellite trails) or *Live*.

The exposure starts with a render of the scene (landscape, clouds, city lights, the sky's own light) as the sensor
sees it, which takes about a second before the shutter opens.

## Making a video

The **Video** group takes exposures one after another in simulated time and writes them straight into an MP4 in
`exports/photo/`. Set up the instrument, the pointing and the sky as for a single picture, choose a **Mode**, and press
**Export video**. Time runs by itself during the export, and the clock goes back to where it was at the end. **Stop** ends
early and keeps the frames made so far.

| Mode | What it makes | Starting values |
|---|---|---|
| **Trails** (default) | Exposures stacked on top of one another, so satellites and stars draw their trails as the video plays | Exposures of 1 s, one per frame |
| **Time-lapse** | Every frame is an exposure of its own, some time after the last | 10 s exposures with a 20 s gap |
| **Real time** | Short exposures at the video's own pace, or slower or faster (**Speed**) | 1/60 s exposures at 1x |

| Control | What it does |
|---|---|
| **Source** (Real time) | **Sensor** films with the instrument. **App view** films the app's own picture without the interface, wherever the camera looks, tracks or rides, with satellite models, debris, flashes and dust. **Monochrome** (on by default) makes it look like an engineering camera |
| **Exposure (s)**, **Gap (s)** | The length of one exposure, and the time from its end to the start of the next |
| **Exposures per frame** (Trails) | How many exposures join the stack between two video frames |
| **Trail decay (s)** (Trails) | 0 keeps the trails; any other value fades them over that many simulated seconds |
| **Stack** (Trails) | **Lighten** keeps the brighter value of each pixel, so the sky stays as dark as in one exposure. **Add** sums the light, so repeated crossings grow brighter |
| **Duration (s)**, **Frames per second** | The video's length: 8 s at 30 frames per second |
| **Size** | 1080p, 4K, Square (1080 x 1080) or Tall (1080 x 1920) |
| **Levels** | **Night** sets a dark, neutral sky from the first frame; the other three are the display modes of the frame panel. The levels hold for the whole video, so it does not flicker |
| **Brightness (stops)** | Brighter or darker trails at the same sky level |
| **Auto ISO** | The light meter sets the ISO once, before the first frame (cameras with an ISO only) |
| **Grain** | 1 is the noise of a single exposure, 0 none. It does not build up with the number of exposures |

The group shows how much simulated time the video covers and how long the export will take. At 1080p a 1 s exposure of a
sky full of satellites takes about a quarter of a second, and a time-lapse frame about two seconds, because each one
renders its landscape again (RTX 3070).

When satellites collide in view, an exposure shows the approaching satellite as a point and the flash of the impact. The
shapes of satellites and the debris around them are in the **App view** only.

## Instruments

The top of the window names the instrument, with a **Change** button that lists all of them in the **Instrument**
group. Changing the instrument keeps the camera pointed in the same direction and takes that instrument's usual
sub-exposure and mount.

| Instrument | Field of the whole sensor | Sensor | Mount it starts on |
|---|---|---|---|
| Landscape 14 mm f/1.8, full frame | 104 x 81 deg | Colour, 6000 x 4000 | Tripod |
| Wide field 135 mm f/2, IMX571 colour | 9.9 x 6.7 deg | Colour, 6248 x 4176 | Equatorial |
| Smart telescope 50 mm f/5, IMX462 colour | 1.3 x 0.7 deg | Colour, 1920 x 1080 | Alt-az |
| Amateur 8-inch SCT f/10, IMX571 mono + V | 0.66 x 0.44 deg | Mono, 6248 x 4176 | Equatorial |
| Amateur 8-inch Newtonian f/5, IMX571 mono + V | 1.3 x 0.9 deg | Mono, 6248 x 4176 | Equatorial |
| Research 1 m f/8 RC, 4k CCD + V | 0.44 deg square | Mono, 4096 x 4096 | Equatorial |
| DECam on the Blanco 4 m, r | 2.2 deg square | Mono, 30114 pixels a side | Equatorial |
| Rubin Observatory LSSTCam, r | 3.5 deg square | Mono, 63000 pixels a side | Alt-az |

An image is at most 4096 pixels a side. For a sensor larger than that, **Sensor area** chooses between **Whole
sensor** (the full field, with pixels binned together to fit) and **Centre crop** (the middle of the sensor at its
native pixel scale). The group's one-line summary gives the resulting field, pixel scale and image size, and
**Details** unfolds the aperture, focal length, field of view, pixel scale, sensor size and image size.

A mono instrument has a **Filters** button: *As built*, the broadband filters U, B, V, R, I, L, g and r, and the
7 nm narrowband filters H-alpha, OIII and SII. A colour sensor records R, G and B and has no filter choice.

Every instrument takes a **Solar filter**, a dark film over its front; see [Photographing the
Sun](#photographing-the-sun).

## Pointing and the frame lock

The frame has two states, shown by the pin on the camera bar:

- **Unlocked** (the default): the instrument points at the centre of your view, every frame. Look around and the
  field frame comes with you. A running exposure holds the frame until it ends.
- **Locked**: the instrument keeps its pointing while you look elsewhere. On a tripod it holds an azimuth and an
  altitude; on a tracking mount it holds a place among the stars.

Clicking the pin locks and unlocks. The frame also locks by itself when you type a coordinate, follow a satellite,
choose satellite tracking or go to a target. Unlocking starts again from where you are looking.

The **Target and pointing** group holds the rest:

| Control | What it does |
|---|---|
| **Target** lookup | Finds an object by name and points the camera at it; see below |
| RA / Dec and Az / Alt read-outs | Where the instrument points now |
| **Set Az / Alt (deg)**, **Set RA / Dec (deg)** | Type a pointing; this locks the frame |
| **Roll (deg)** | Turns the sensor about its axis, -180 to +180 deg in steps of 5 deg |
| **Point where I am looking** | Moves a locked frame to the centre of your view |
| **Follow selected satellite** | Points at the satellite selected in the sky and tracks it |
| **Point at selected** | The same button when the Moon, a planet, a comet or a star is selected and no satellite is: it points the camera at that body |
| **Tracking** | The mount; see the next table |
| **Field frame on the sky** | Shows or hides the field frame |

### Tracking

| Tracking | What the mount does | What the picture shows |
|---|---|---|
| **Tripod** | Fixed to the ground | Stars trail in a long exposure; the landscape is sharp |
| **Alt-az** | Follows the stars | Stars are sharp; the field slowly rotates over a long sequence |
| **Equatorial** | Follows the stars with no rotation | Stars are sharp |
| **Satellite** | Follows one satellite | That satellite stays sharp and the stars trail |
| **Sun** | Follows the Sun with the ecliptic's north up | The Sun's disc stays centred and upright for days |

Satellite tracking needs a satellite: select one and press **Follow selected satellite**. Without one the status line
says so. If the satellite tracked last time is not in orbit at the current date, the mount tracks the stars instead.

A long exposure on the **Tripod** is how star trails are made: lock the frame, choose a shutter of minutes and
expose.

### The Target lookup

Click the magnifier on the **Target** row and type a name. Up to eight matches appear as you type, each with its
kind, magnitude, size and its altitude now (or *below the horizon*). The lookup knows the deep-sky catalogue
(Messier, NGC, IC and Caldwell objects and their common names), the nebula fields, the named stars, the planets, the
Moon, the Sun and the comets in view. Names are matched without regard to case, spaces or leading zeros: `M 31`,
`m31`, `ngc 224` and `andromeda` all find the same galaxy.

Choosing a match points the instrument at it, locks the frame and turns your view to it. If the mount was following
a satellite it goes back to the instrument's own tracking. A target below the horizon is not pointed at; the status
line gives its altitude. The lookup is disabled while an exposure runs.

## What the sky contains

The **Sky content** group switches the parts of the picture on and off. Everything is on by default. A switch that
depends on another is greyed out while its parent is off.

| Switch | What it adds |
|---|---|
| **Stars** | The catalogue's stars. Off leaves out every star, galaxy and cluster |
| **Deep stars (Gaia)** | Under Stars: stars to magnitude 12 from the Gaia catalogue in place of the bright-star catalogue |
| **Faint-star fill** | Under Deep stars: the countless fainter stars, to magnitude 21, from star counts of each patch of sky |
| **Galaxies and clusters** | Deep-sky objects: galaxies, star clusters and planetary nebulae |
| **Nebulae** | Calibrated emission images of the bright nebulae in hydrogen, oxygen and sulphur light |
| **Diffuse H-alpha** | Under Nebulae: the faint hydrogen glow that fills the sky between the bright nebulae |
| **Planets** | The planets and the Moon's light as points |
| **Satellites** | Every satellite crossing the field, as a trail |
| **Sky background** | The night sky's own glow. With the scene on, the scene's sky takes the place of the flat model |
| **Landscape and sky scene** | Under Sky background: the ground, air, clouds and city light rendered into the exposure |
| **Milky Way glow** | Under the scene: the Milky Way's unresolved light |
| **Zodiacal light** | Under the scene: sunlight scattered by dust along the ecliptic |
| **Hide sources behind terrain and cloud** | Under the scene: stars, planets and satellites behind the ground are hidden, and behind cloud are dimmed |
| **Atmospheric extinction** | Dims everything towards the horizon, as the air does |

A **Background** line under the switches says which background the current frame has: none, the flat sky model, or
the scene render.

The **This frame** group is a read-out of what the frame will contain or contains: the faintest star detectable at
5 sigma, where the star list ends, how many stars and galaxies are drawn, the sky's brightness at the centre in
magnitudes per square arcsecond, the extinction, the star width, and the brightest nebulae in the field.

## Optics, seeing and the sensor

| Control (group) | Range | Default | What it does |
|---|---|---|---|
| **Seeing (arcsec)** (Optics and seeing) | 0 to 10, step 0.1 | 2 | How much the air blurs a star: 1 arcsec is a good night, 3 arcsec a poor one |
| **Focus offset (um)** (Optics and seeing) | -5000 to +5000, step 10 | 0 | Moves the sensor out of focus |
| **Focusing mask** (Optics and seeing) | None, Bahtinov | None | A Bahtinov mask draws three spikes on a bright star; the middle one is centred at best focus |
| **Shot noise**, **Read noise** (Sensor) | on, off | on | The sensor's noise sources |
| **Hot pixels** (Sensor) | on, off | off | A few pixels that glow on their own, the same ones in every sub (a representative 0.02% of the sensor) |

The Sensor group also lists the instrument's read noise, dark current, full well and gain at the chosen ISO.

## The Sun and lens flare

Photo frames and Live View draw the Sun's disc, and each instrument adds the flare its own optics make:

- **The iris star.** A lens with an iris turns the Sun into a star when it is stopped down: 18 arms on the landscape
  camera (nine blades) and 8 arms on the wide-field lens (eight blades). Wide open the barrel is the stop and the
  light is an even halo with no arms. The arms sharpen as the lens stops down, so f/11 or f/16 gives the crispest
  sunstar. The star belongs to the camera body: it keeps its angle in the picture when **Roll** turns the camera.
- **Scatter.** A soft wing around the Sun and, on the two camera lenses, a thin veil over the whole frame.
- **Ghosts.** The two camera lenses (landscape and wide field) show six faint tinted ghost images on the line through
  the centre of the frame. They shrink as the lens stops down and take the outline of the iris. Telescopes have none.
- **Spider vanes.** The Newtonian, the 1 m telescope and DECam carry four vanes in front of the mirror. On a star
  they draw crisp diffraction spikes; on the Sun, whose disc is wide, they are broad faint bands in its halo. Vanes
  belong to the tube, so the spikes turn in the picture with **Roll**.

Whatever hides the Sun's disc (terrain, the Earth's limb, the Moon in an eclipse, overcast) dims the flare by the
same share, and a hidden Sun makes none. A Sun just outside the frame still sends some flare into it.

### Photographing the Sun

1. Choose an instrument and set its **Solar filter** to **ND 5**, which passes 1/100 000 of the light.
2. Set **Tracking** to **Sun**.
3. Leave **A** on and press the shutter. With a solar filter on, the meter exposes the centre of the disc: 1/556 s on the
   8-inch Newtonian.

The disc shows the same sunspot groups as the eye view. A telescope also resolves the threads of their penumbrae and the
granulation between them. **ND 3.8** passes 1/6300 of the light, for shorter exposures at high magnification.

For a **total solar eclipse**, take the filter off (**None**) during totality. The corona is then there to photograph,
with its streamers, and it needs no switch: it shows whenever the sky around it is dark enough. Put the filter back on
before the disc returns.

## The frame panel and display

The frame panel shows the picture over the live sky. Its title bar carries the progress, the save state (*Not saved*,
*Saving...*, *Saved: file*, *Exported as FITS*), the **PNG** and **JPG** buttons, a **Full screen** button and the
**X**. In full screen a top bar offers the same buttons plus **Back to the sky (Esc)** and **In a panel**.

Under the image is a **histogram** of the red, green and blue channels. Its right edge is the level where the sensor
clips. Three handles (black, mid, white) can be dragged, and two read-outs give the share of pixels at black and the
share clipped. Three buttons choose how the frame is displayed:

| Display | What it shows | Default for |
|---|---|---|
| **As shot** | The frame at the exposure you set, as a camera's own screen shows it: too dark or blown out when the exposure is wrong | The landscape camera |
| **Auto** | A stretch fitted to the frame, which brings out faint detail | Astronomy cameras |
| **Manual** | The levels where you leave the handles | |

The display changes only how the picture is shown and saved as PNG or JPG. The exposure's data, and a FITS export,
are the same under all three.

While a frame is shown, **Esc** puts the frame away and does not quit the program.

## Saving and exporting

| What | How | File |
|---|---|---|
| The picture as shown | **PNG** or **JPG** on the frame panel | `exports/photo/<UTC stamp>_<instrument>_<image>.png` or `.jpg`, at the image's full resolution |
| A video | **Export video** in the **Video** group | `exports/photo/<UTC stamp>_<instrument>_<mode>.mp4` (H.264) |
| The data | **Export FITS** in the **Export** group | A folder `exports/photo/<UTC stamp>/` with `stack_mean.fits`, `stack_sigclip.fits` or `stack_live.fits`, `rejected.fits`, the last raw sub, and `truth.json` (the list of what is in the frame) |
| Every sub | **Save each sub as it is taken** in the Export group (off by default) | `sub_NNNN.fits`, 16-bit, in the same folder |

`exports/` is in the user data folder (see [Where files live](getting-started.md#where-files-live)). The UTC stamp is
the simulated time of the exposure, not the time on your computer.

## What it costs

- **Video memory.** The exposure is held as a full-precision image: 256 MB for the largest image (4096 x 4096
  pixels). A running exposure also holds working layers and the scene render, which are dropped when it finishes; the
  largest images take several hundred megabytes while they expose. Closing the Photo mode window with nothing running
  releases all of photo mode's video memory. The last frame is kept and comes back when the window opens again.
- **Time.** The scene render takes about a second, and a meter reading a fraction of a second. An **At once**
  exposure with many stars, a long satellite streak or a large image takes longer; the status line shows the progress
  and **Stop** ends it.
- **Frame rate.** **Live View** renders the scene a second time at reduced size every frame, so it lowers the frame
  rate while it is on. Turn it off when you only want to frame with the field frame.

### Graphics tiers

Photo mode opens on every graphics tier, with these limits on the lightest:

| Tier | Exposures | Live View |
|---|---|---|
| Planetarium and up | Full: scene render, stars, planets, satellites (no clouds on Planetarium) | Yes |
| Potato | Stars, planets and satellites over the flat sky model. This tier has no scene render, so the frame has no landscape, cloud or city lights, and the **Background** line reports the model background | No |

The tiers are described on [Graphics settings](graphics-settings.md).

## Resetting

**Reset photo mode** at the bottom of the window returns every photo setting to its default: the landscape camera on
a tripod, the frame unlocked, auto exposure on. It asks for a second click within 3 s (*Click again to reset*) and is
disabled while an exposure runs.

## Settings

Photo mode's choices live in the `photo` block of `settings.json`, which appears once the window has been opened.
The main keys:

| UI label (where) | `settings.json` key | Default |
|---|---|---|
| Instrument (window top) | `photo.instrument` | `landscape` |
| Sensor area (Instrument) | `photo.mode` | `binned` (Whole sensor) |
| Filters (Instrument) | `photo.filter` | empty (As built) |
| Solar filter (Instrument) | `photo.solar_nd` | 0 (None) |
| Tracking (Target and pointing) | `photo.tracking` | `fixed` (Tripod) |
| Frame lock (camera bar) | `photo.frame_locked` | off |
| Field frame on the sky (Target and pointing) | `photo.field_frame` | on |
| Target (Target and pointing) | `photo.target` | empty |
| Exposure time (camera bar) | `photo.exposure_s` | the instrument's own (20 s for the landscape camera) |
| Stop (camera bar) | `photo.f_number` | wide open |
| ISO (camera bar) | `photo.iso` | 100 |
| One / Sequence (camera bar) | `photo.sequence` | off (One) |
| Subs (camera bar) | `photo.subs` | 10 |
| Gap (s) (Capture) | `photo.gap_s` | 0 |
| Shutter (Capture) | `photo.live` | off (At once) |
| Show the stack as it builds (Capture) | `photo.live_stack` | off |
| Metering (Capture) | `photo.metering` | `average` |
| Compensation (EV) (Capture) | `photo.ev_comp` | 0 |
| A (camera bar) | `photo.auto_exposure` | on |
| Live (camera bar) | `photo.live_view` | off |
| Seeing (arcsec) (Optics and seeing) | `photo.seeing_arcsec` | 2 |
| Focus offset (um) (Optics and seeing) | `photo.focus_offset_um` | 0 |
| Focusing mask (Optics and seeing) | `photo.mask` | none |
| Shot noise, Read noise (Sensor) | `photo.shot_noise`, `photo.read_noise` | on |
| Hot pixels (Sensor) | `photo.hot_pixels` | off |
| Combine (Sensor) | `photo.combine` | `sigclip` |
| Clip threshold (sigma) (Sensor) | `photo.kappa` | 3 |
| Align subs on (Sensor) | `photo.align` | `sky` |
| Viewfinder (View) | `photo.viewfinder` | on |
| Frame in its own panel (View) | `photo.viewfinder_panel` | on |
| Image (View) | `photo.view` | `electrons` (Ideal) |
| As shot / Auto / Manual (frame panel) | `photo.display` | empty (the instrument's own) |
| Save each sub as it is taken (Export) | `photo.save_subs` | off |
| The Video group | `photo.video` | Trails, 1 s exposures, 240 frames at 30 per second, 1920 x 1080 |
| Sky content switches | `photo.stars`, `photo.deep_stars`, `photo.faint_fill`, `photo.deep_sky_objects`, `photo.nebulae`, `photo.h_alpha_underlay`, `photo.planets`, `photo.satellites`, `photo.sky`, `photo.scene`, `photo.scene_milky_way`, `photo.scene_zodiacal`, `photo.scene_occlude`, `photo.extinction` | on |

## Pitfalls

- **A black or white frame with A off.** The bar's values are used as they are. Click the meter and read its tooltip,
  or turn **A** on.
- **The frame does not follow the view.** The frame is locked (the pin is lit). Click the pin, or press **Point where
  I am looking**.
- **A sub that never finishes.** With **Shutter** on *With the clock*, the exposure advances only as simulated time
  runs. Unpause, or choose *At once*.
- **Stars trail on a telescope.** Tracking is on **Tripod**. Choose **Equatorial**.
- **No landscape in the frame.** The graphics tier is Potato, or **Landscape and sky scene** is off.
- **The picture looks different from the eye view.** The eye view adapts like an eye and scales some lights for
  display; the sensor records the physical light. A site lit by orbital mirrors, for example, is far brighter against
  moonlight in a photo than in the eye view (see [Reflectors](../simulation/reflectors.md)).

## Where in the code

- `src/simulations/SatelliteSimPhotoWindow.cpp`: `buildPhotoWindow()`, the camera bar, the frame panel,
  `buildPhotoFieldFrame()`, `photoWindowTick()`, `photoPrefsLoad()` and `photoPrefsJson()` (the `photo` block).
- `src/simulations/SatelliteSimPhotoLive.cpp`: Live View and its auto exposure.
- `src/simulations/SatelliteSimPhotoMeter.cpp`: the light meter.
- `src/simulations/SatelliteSimPhotoTargets.cpp`: the Target lookup and `photoGotoSelected()`.
- `src/simulations/SatelliteSimPhotoScene.cpp`: the scene render behind an exposure.
- `src/simulations/SatelliteSimPhotoExport.cpp`: FITS, PNG and JPG files.
- `src/simulations/SatelliteSimPhotoVideo.cpp`: the Video group's exports.
- `shaders/include/sensor_sun_flare.glsl`: the Sun's flare per instrument.
- `data/instruments.json`: the instruments.
- `src/text/ui_text_en.inc`: every label quoted on this page.
