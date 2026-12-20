# SAT LIGHT SIM v1.3.0

The photo mode release. A telescope and camera simulator that counts the light from every star, satellite and sky
glow as photoelectrons on a real sensor, from a 14 mm landscape lens to the Rubin Observatory. The eye view's night
sky now matches what the camera records, and the story runs on the real Starmind schedule to 2041.

## Photo mode

Press **F**, or the telescope button in the bottom-left panel.

- **Eight instruments**: a 14 mm landscape lens, a 135 mm wide field, a smart telescope, an 8-inch SCT, an 8-inch
  Newtonian, a 1 m research telescope, DECam and the Rubin Observatory. Shoot from a fixed tripod, an alt-az or
  equatorial mount, or track a satellite.
- **Real light on a real sensor.** Everything lands in photoelectrons per pixel, so a satellite's streak carries its
  real flux and a star trails at the real rate. The sensor has shot noise, read noise, dark current, hot pixels and
  full well, and each exposure reports its limiting magnitude.
- **What is in a frame**: 3.1 million Gaia stars to magnitude 12 plus faint stars to magnitude 21 that match Gaia's
  counts. Planets, the Moon, the Sun, comets and every satellite. Clusters, galaxies, and 26 fields of real emission
  nebulae (Orion, the Rosette, the Veil, North America, Carina and more) in H-alpha, [OIII] and [SII]. The scene you
  see is there too: terrain, sea, clouds, aurora, airglow, the Milky Way, the zodiacal light, and distant city
  lights as points of light.
- **Optics from each aperture.** Each star image includes the central obstruction, diffraction spikes from the
  spider vanes, seeing, focus, and a Bahtinov mask. A camera lens stopped down draws a sunstar from its iris.
  Monochrome cameras take B, V, R, I, L, g, r and narrowband filters.
- **Live View, a light meter and auto exposure.** A real-time viewfinder shows the camera's field. The meter reads
  the frame (average, centre-weighted or highlights), and auto exposure sets the shutter (down to 1/32000 s), the
  lens's stop (f/1.8 to f/16) and the ISO (50 to 25600).
- **A camera bar under the frame** holds the shutter button, exposure time, stop, ISO, sequence, frame lock, meter
  and auto exposure. The camera follows your view until you lock the frame.
- **Find a target by name** ("M 31", "Andromeda", a named star, a planet, the Moon, a comet) and point at it in one
  click. You can also click the Moon to select it, and "Point at selected" aims at the selected Moon, planet, comet,
  star or satellite.
- **Sequences and stacks**: mean, sigma-clipped or live. Satellite streaks rejected by the clip are kept as their
  own image.
- **See it and save it.** Frames open in a movable panel: *As shot* (a camera body's real exposure), *Auto* stretch,
  or *Manual* levels on a histogram. Save PNG / JPG, or export FITS files with a WCS that a plate solver agrees
  with, plus a list of every satellite streak in the frame. Files go to `exports/photo/` in your user data folder.
- **Star trails are now taken in photo mode**: Landscape lens, fixed tripod, long exposure. The old Star Trails
  overlay is gone; a key bound to it now opens photo mode.
- Photo mode costs nothing until you open it, and hands its video memory back when you close it.

## The night sky

- **A dark site's sky has a sky in it.** The natural sky's own light (airglow, starlight, zodiacal light) is drawn
  behind the clouds at its real brightness, so clouds stand out against it instead of merging with a black ground.
- **The Milky Way in Gaia's colour and brightness**: warm toward the galactic centre, and 2 to 4.5 times brighter
  than before through Scutum, Cygnus, Cassiopeia, Carina and the Southern Cross.
- **Twilight follows measured twilight brightness** (Patat et al. 2006) within half a magnitude. At the end of
  nautical twilight the naked eye reaches about magnitude 5.1, as observers report.
- **City glow takes the colour of the local street lamps**: near-white over LED cities such as Phoenix, orange over
  sodium-lit ones such as São Paulo. The lamps, the glow above them and the clouds they light all agree, and the
  glow fades out past the city's edge instead of ending in a hard wall.
- **Night clouds near a city** are lit from above by the skyglow, and low clouds shade the clouds above them.
- **Green aurora lights the ground**, snow, clouds, sea and sky as strongly as the red does.
- Fast-moving stars (Alpha Centauri, 61 Cygni) sit where they really are.

## Satellites, Starmind and Reflect Orbital

- **The story runs on the real Starmind schedule.** Following the FCC grant, the app starts on 2040-12-08 with the
  constellation complete, and the deployment era builds it from August 2027. The Great Comet reaches perihelion on
  the day of the Great African Eclipse (2041-04-30); one solar rotation later, the Sun's Fury arrives (2041-05-29).
  The default bookmarks follow the new dates.
- **Starlink V3 and the mitigated Starmind match the first V3 measurements** (Mallama, Cole, McNaught and
  Harrington, 9 December 2026). The sim's V3 had been 1.7 magnitudes too faint. The mitigated Starmind uses the same
  mirror film, so a typical sighting is now magnitude 5.8 to 6.7.
- **Mitigation Lab** (Missions window): try Starmind's bus pitch and array tilt, and Reflect Orbital's operating
  limits, and see the trade-off live: how many satellites are visible, the power they cost, the beaming duty.
  Starmind's bus pitch is a setting now (default 12 degrees), and the mitigated design flies a 15-degree array tilt.
- **Starmind formations are rings 3 km across in an orderly lattice.**
- **Reflect Orbital**: idle mirrors stow knife-edge to the Sun and the Earth, so they no longer shine at magnitude
  0 to 2 at dusk. The sky's glow stays on at the site you are at while its mirrors hand over, and sites with 2, 16
  or 80 beams look clearly different. The Trace window catches a mirror's half-second flare.
- **Dead satellites tumble from the attitude they flew.** Qianfan yaw-steers its array to face the Sun.

## Launches, sound and more

- **Lift-off smoke billows out of the flame trench**, lit by the Sun and the engines. Plumes respond to air
  pressure, with shock diamonds at sea level and wide expansion in vacuum, and they stay steady and attached to the
  engines.
- **Many more ambient sounds, by place and hour**: regional dawn choruses, katydids, frogs, owls, coyotes, wolves
  and loons where they live, and city sounds that differ by region. Neighbouring places sound different.
- **The Sun's Fury is heard**: the satellites' chirps and hum fall silent under the storm, and debris tumbling
  through sunlight rattles.
- **61 observatories in Look up**: Mount Lemmon, Kitt Peak, Mauna Kea, Paranal, La Palma and more, found by their
  name, a telescope ("Keck", "Rubin", "VLT") or the mountain. You land at the site's real altitude.
- **Record every frame (F5)**: a steady video of views your machine cannot draw at the video's frame rate.
- **Go to flies where you look**, as free flight does.
- Interactive plots in the Trace, Satellite Light Statistics and Kessler tracker windows.

## Performance

- **Time at 1 year/s no longer stutters** before the Sun's Fury, and jumps in time land without a pause. The fastest
  rate draws about twice as many frames a second.
- **Smooth flight through a late Kessler cascade**, and the shipped cascade replays with brightness mitigation on
  (about 25 seconds instead of minutes).
- **HQ Photo converges on clouds**: every pixel is ray-marched on every frame, so backlit clouds keep their shapes.
  A photo takes about three times as long.

## Fixes

- No more black patches over the sky and terrain with aerial perspective on, seen on some GPUs (thanks to ted505).
- Lightning is drawn as it happens again, hidden by rain and cloud.
- Starships no longer lift off through a landed ship.
- Inland lake shores (Lake Powell, Lake Mead) without spikes or water walls.
- No dark wedge or black pillar in the sky above a distant Reflect Orbital site, and no floating blobs after a pass.
- The red twilight band on the horizon no longer flickers in a wide field of view.
- The aurora seen from orbit no longer shows a fine diagonal hatch.
- No bright boxes around a Sun on the Earth's edge seen from far away.
- No glowing band round storm towers at night over a city.
- Cities no longer shine through overcast from orbit, and city-lit clouds are no longer a grid of squares.
- A cinematic or tour no longer leaves its settings behind when it ends.

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `SAT_LIGHT_SIM_v1.3.0_Windows.zip` |
| Linux (x64) | `SAT_LIGHT_SIM_v1.3.0_Linux.tar.gz` |
| macOS 11+ (universal: Apple Silicon and Intel) | `SAT_LIGHT_SIM_v1.3.0_macOS_universal.tar.gz` |

Unpack and run the executable inside (on macOS, the `.command` launcher). Requires a Vulkan 1.2 GPU (macOS through
MoltenVK) with 2 GB of video memory or more; the graphics presets in Settings > Display (Potato, Planetarium,
Low ... Ultra) cover older hardware. Your settings from v1.2 carry over.

On older Macs the first launch after installing can sit on the clouds loading step for a minute or two while macOS
compiles the shaders for your GPU. Later launches load in seconds.

## Everything else

The full list of changes is in
[CHANGELOG.md](https://github.com/largepizza/SAT_LIGHT_SIM/blob/v1.3.0/CHANGELOG.md).
