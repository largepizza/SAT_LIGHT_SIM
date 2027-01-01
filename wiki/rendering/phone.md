# The phone's picture

How the [phone version](../using/browser.md#on-a-phone) draws its sky, ground, sea, clouds, storms, plumes and beams, and how
its work is cut up so that a phone's graphics chip keeps up with it. A phone runs neither the desktop's big sky
shader nor its cloud march: it has small passes of its own that read the same simulation. The **Lite** preset of the desktop
program draws with the same set (`SatelliteSim::phoneSet()`); the limits, the lists and the short dispatches below are for phones alone
(`phone::active()`). The web layer under it is described on [The browser build](../development/web.md).

## Three modes

| | Potato | Planetarium | Full |
|---|---|---|---|
| sky and ground | `sat_sky_minimal.frag`, a smooth Earth | `sat_sky_phone.frag`, streamed terrain, pictures and streets | as Planetarium |
| clouds, rain, storms, plumes, beam shafts | one flat deck | none | all |
| render scale | 1 | 0.25 to 0.5, automatic | as Planetarium |

Full is not a preset of its own: it is Planetarium with four switches on.

| Switch (Settings → Display) | `settings.json` key | Default |
|---|---|---|
| Clouds | `phone.proto_clouds` | off |
| Thunderstorms (only with the clouds) | `phone.proto_weather` | off |
| Launch plumes | `phone.proto_plumes` | off |
| Light beams | `phone.proto_beams` | off |

A switch that is off has no pass, no memory and no shader. Each switch's pipelines are compiled beside the running picture
(`phoneFullTick()`), and the effect opens when its own are there.

## The sky and the ground

`potato_sky.comp` bakes the full sky's own scattering, exposure and tone curve into a 64 × 198 table whenever the Sun, the place or a
setting moves ([Weak-hardware tiers](hardware-tiers.md#potato-sat_sky_minimalfrag)). `sat_sky_phone.frag` marches nothing: the sky, the
haze, the light on the ground and the sea are reads of that table. The ground's distance comes from the terrain raster; its slope, coast,
colour and streets from the [streamed tiles](streamed-ground.md); the Milky Way, the aurora, street lamps and solar parks are added to it.

The background renders into images of 65% of the screen, where the sky's temporal resolve works, and is stretched to the
screen. Points, glare, models and the interface have every pixel. The automatic render scale compares the median
GPU time of 24 frames with 80% of a 30 fps frame; a single frame over 500 ms drops it to the lowest step at once.

- **Sizes.** A phone's pixel is about 0.6 arc minutes at reading distance, a monitor's about 1.5. Everything that is a size in pixels (points, bloom,
  glare, planets, orbit lines) is multiplied by `pxScale()`, the phone's pixel ratio / 1.2, so a magnitude looks the same. See
  [Points, bloom and glare](points-bloom-glare.md#screen-scale).
- **Field of view** is the shorter side's, so turning the phone keeps every size.
- **The Moon** is the desktop's: the same map and lunar frame, with libration, relief, phase law, eclipses and refraction. It leaves out the shadows
  that mountains cast. One factor for the whole disc keeps a full Moon's seas readable at the night exposure.
- **The air's shimmer** is worked out at the corners of an 8-pixel grid (`turb_warp_grid`) instead of in every pixel.
- **Grain.** Half an 8-bit step of grain lies over the sky in every mode, so a dusk sky shows no rings.
- **Hidden points.** The background's depth is restored over the whole screen, not only the smaller images, so stars and satellites stay behind
  the ground everywhere.

!!! warning "Invariant: no output is trusted to be a number"
    Some phones' drivers turn a part of a large shader into nothing or into no number. After each part of the light the phone's sky falls back to the
    light before it when the colour is no number (`SKY_STAGE`), and the ground to the plain day and night maps. The height under the eye is
    checked where it is written and again where the sky reads it. `phoneGroundCheck()` watches the exposure meter: where
    nine tenths of a lit sky or ground are black for 12 readings, the relief is left out, then Potato's sky is used, and a
    notice says so. `?earthtest=1` in the page's address tests every link from the elevation maps to the picture.

## The sea

The waves are the desktop's five sizes of wave, each read from one small repeating picture of their shape, at its own scale, turn and speed
(`include/phone_sea.glsl`). Near the eye they are displaced, so a crest hides what lies behind it. From 300 m to 1 km up the
displacement fades, and where a pixel holds a whole wave a simple noise takes over. Potato has the noise alone. Lights mirrored in the water
stand where the drawn ground is water, by the streamed heights, not by the coarse water map.

## The clouds

The desktop's march needs indirect dispatches, hundreds of steps and a density clipmap. The phone's
(`SatelliteSimPhoneClouds.cpp`, `phone_cloud_*.comp`) has none of them, but its clouds stand where the desktop's do: cover,
base, top and kind of each column come from the same weather map through the same column function.

1. **Maps.** Five levels round the eye and one of the whole globe, 512 × 512 texels of 128 m to 32 km (the globe's about 50 km), hold the columns. At most a piece or two is baked a
   frame, each in a submit of its own, and a new level fades in by dither over 0.2 s.
2. **March.** At most 54,000 rays a frame, whatever the screen, one density read a step, at most 96 steps. While the view moves, or
   once it stands still, a quarter of the rays is walked.
3. **Resolve.** The past picture is read at the place each cloud had, moved by the eye and the wind.
4. **Occlusion.** The result is written into the two images every point of light already reads, so stars, satellites,
   the Moon, the Sun and glare fade behind a cloud without any change of theirs.

Middle and high clouds are flat layers. The clouds' light uses the desktop's terms, and they shade the ground.

**From 80 km up** (`phone.clouds_far_km`; back at 68 km on the way down) the march gives way to one flat layer at half the screen each way. It is
whole in every frame, so it stays sharp while a view from orbit moves.

**Jumps.** After a jump in time the weather map is made over six frames and the clouds wait for it: two weathers side by side would show a straight border.

### Storms, rain and thunder

The thunderstorms are the simulation's own ([Weather](../simulation/weather.md)): the 16 largest towers and the 16 largest anvils from where the eye is, in a pass of their own before
the march, so that they stand before or behind the clouds by distance. A tower is a solid with the desktop's waist and head, an anvil a thin
frayed sheet. Lightning is a glow inside the tower, without bolts.

One function (`include/phone_rain.glsl`) says how hard it rains at a point, from the storms and the weather map. The grey
curtain under a cloud, the streaks or flakes at the eye and the rain sound all take it from there. A flash within
45 km thunders with the desktop's delay.

A phone does not draw fog, a cyclone's arms or the recorded [storm types](clouds/storms.md): `stormModelNow()` stops at the plain towers.

## Plumes and flames

The exhaust is the desktop's: the same parcels, winds and light ([Launch visuals](launch-visuals.md)). It is drawn as at most 384 round pieces. Along a
ray a piece's optical depth has a closed form, so there is no march. At most 1.8 million texels are shaded a frame; above that the picture
of the wide pieces gets coarser.

Engine flames go into a small picture that never shades more than about 75,000 pixels. A flame beside the
eye, which would fill the screen with a 32-step march, costs no more than one of 270 × 270 pixels: its picture gets coarser instead.

## Light beams

Without the switch the Reflect Orbital beams are thin lines that end at their target's ground. With it they are shafts of lit air: one quad each, the scattered light in closed
form, at most 24 of them (the 12 brightest, and what is left of the nearest two sites' beams gathered by direction). The same beams light the
ground. Without the switch a site has one pool of light, at most 12 sites.

## Satellites

About 1.5 million satellites are too many for a phone to work through in every frame, so two lists come first, both conservative: no satellite comes in late.

- **The near list** (`sat_near.comp`) holds those that can stand above the horizon in the next 15 s, some 5% of the roster.
- **The view list** (`sat_view.comp`) holds those of the near list that can come into the picture, with room for the view to turn and the eye to
  move. Mirrors that light the ground, the selected satellite and the one the eye rides are always in it, and so is whatever can be mirrored
  in the water in view.

The satellites' brightness is the desktop's except for one term: parts of a satellite do not shadow or hide each other (part occlusion is 0 on a phone).

A model is lit in blocks of 2 × 2 pixels, each distinct surface in a block once; edges, albedo and patterns stay per pixel. Shadows come from the
shadow map alone. The sharp picture in a mirror satellite is drawn from the small sky shader: sky, ground, sea, Moon, stars, Milky Way
and city lights, without the aurora, plumes and relief. With no model in the picture none of the model passes run.

## Short pieces of work

!!! warning "Invariant: nothing long in one submit"
    Android's graphics driver ends a program when nothing of it has finished for two seconds, and one long indirect pass over the satellites
    can stand still that long. Every pass over a list runs on a phone as direct dispatches of about 2 ms, each in a submit of its
    own (`phonePieces()`). Points, bloom and glare are drawn in ranges of at most 65,536. A new pass of a phone follows the same rule.

Direct dispatches need their count on the CPU. A list's length is read back with its serial number and the list is used when its length is there; one
needed at once is bounded by an earlier one.

One frame is on the graphics card at a time, and the page sleeps while it waits: a second one in flight only makes frames come in pairs.

## Saving work

- The frame rate is capped at 30, 20 after 8 s without a touch, 10 while time is paused, and nothing is drawn while the page is hidden.
- The satellites' positions are worked out every second frame when a phone is over its time at the lowest render scale, and in a calm view
  where none of them can move a visible step. It is left alone where it would show: an eye above 270 km, a narrow field, a meteor, a rocket that moves in the picture.
- A phone lowers its clocks when it gets warm. The app sees frames stay long and then also works out the aurora every second frame in a
  moving view; after a minute of short frames it returns to normal. No size, colour or count changes. `env=SATLIGHTSIM_PHONE_COOL=0` in the page's address turns this off.
- During a **Go to** the ground is prepared for the flight's end only.

## Where in the code

- `src/Phone.h`, `src/Phone.cpp`: what every part agrees on; `phone::active()`.
- `src/simulations/SatelliteSimPhonePicture.cpp`: the lists, short dispatches, automatic resolution, checks of the picture.
- `SatelliteSimPhoneClouds.cpp`, `SatelliteSimPhoneStorms.cpp`, `SatelliteSimPhoneRain.cpp`, `SatelliteSimPhonePlumes.cpp`, `SatelliteSimPhoneFx.cpp`,
  `SatelliteSimPhoneBeams.cpp`, `SatelliteSimPhoneSea.cpp`: one effect each.
- `SatelliteSimPhoneUI.cpp`, `SatelliteSimTouch.cpp`: the interface, fingers and attitude sensor.
- `shaders/sat_sky_phone.frag`, `shaders/phone_*.comp`, `.vert`, `.frag`, `shaders/include/phone_*.glsl`.
- `web/MOBILE.md`: the measurements on a Galaxy S22 behind these numbers.
