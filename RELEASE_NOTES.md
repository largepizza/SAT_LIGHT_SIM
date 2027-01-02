# SAT LIGHT SIM v1.4.0

Real ground, real streets and simulated storms, two new fleets of satellites, and the app in a browser, on a
computer or a phone.

## In the browser, on a computer or a phone

- **The same app, without a download**: Chrome and Edge, through WebGPU. Clouds, storms, launches, satellite models, photo
  mode and video export are there. It loads once at the start.
- **A phone gets its own interface by itself**: drag to look, pinch to zoom, tap a satellite, tap and hold for details, a stick and
  climb buttons to fly, and a gyroscope mode that turns the screen into a window on the sky. Three modes: Potato, Planetarium
  and Full (clouds, thunderstorms, launch plumes and light beams).
- **The same sky as the desktop app**, phones included: all 50,000 Reflect Orbital mirrors and Starcloud's 88,000 data centers.
- Different from the desktop app: a phone has no photo mode and no Kessler event. The browser draws recorded storms a little softer,
  and its debris cascade grows for 60 days.

## The ground is real

- **Streamed terrain and satellite pictures** (Windows and the browser): survey elevation down to about 10 m and Sentinel-2 images,
  from street level to orbit. False towers and pits in the public data are removed as it arrives.
- **Cities on their real streets**, from OpenStreetMap: lamps in rows along the roads, and cars with headlights and tail lights
  that drive on the right side for the country.
- **True coastlines in the far north**: Greenland, Iceland, Alaska and Scandinavia.
- **Water mirrors what is over it**: satellites, stars, mountains, city lights and clouds, broken up by the waves.
  Bright mirrors, their beams and lit shores stand in the sea as paths of light that move with the waves.

Without a connection the built-in maps stand. All three streams can be turned off in Settings > Terrain.

## Weather

- **Thunderstorms from simulated storms** that grow, merge, spread into anvils and die. Hurricanes have a shield, a clear eye and outflow.
  The **Storm type** setting chooses between recorded storms, groups of growing towers, or a mix.
- **Clouds shade each other at sunrise and sunset**, cloud undersides have structure, cumulus gathers in groups, and sunsets are no
  longer red all over.
- **Clouds cost 10 to 35 % less GPU time**, and **Lite**, a new preset (Windows and the browser), draws clouds and
  weather in a quarter to half of Low's time.
- **Planetarium has the real ground**: it is Low without the clouds and the weather.

## Satellites

- **Starcloud's 88,000 orbital data centers**, authorised by the FCC on 31 December 2026: five rings along the day-night line.
- **Reflect Orbital at 50,000 mirrors**, the fleet the company states for 2035. It has published no orbits, so the three bands are an assumption.
  The 5,000-mirror sky is one click away: Settings > Constellations > Roster.
- **Mirrors hold their site**: each keeps its light on one place for its whole pass, about 8 minutes, then turns dark before the next.
- **Kessler**: clusters drift apart and cascade by their own orbits, and a satellite you explode damages its neighbours.
- **Starship flies safe corridors** on a steady schedule, clear of cities.

## Photo mode

- **Videos straight from the sensor**: growing star trails, time-lapses and real-time tracking shots.
- **The Sun**: a solar filter, sunspots, and the corona and prominences in a total eclipse.

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `SAT_LIGHT_SIM_v1.4.0_Windows.zip` |
| Linux (x64) | `SAT_LIGHT_SIM_v1.4.0_Linux.tar.gz` |
| macOS 11+ (universal: Apple Silicon and Intel) | `SAT_LIGHT_SIM_v1.4.0_macOS_universal.tar.gz` |

Unpack and run the executable inside (on macOS, the `.command` launcher). Requires a Vulkan 1.2 GPU (macOS through
MoltenVK) with 2 GB of video memory or more; the graphics presets in Settings > Display (Potato, Planetarium, Lite on Windows,
Low ... Ultra) cover older hardware. Your settings from v1.3 carry over.

**The first start takes a minute or two** while your graphics driver prepares the shaders. So does the first change of the storm type. Later
starts load in seconds.

Streamed terrain, pictures and streets come from Amazon's open data, EOX (Sentinel-2 cloudless 2016, CC BY 4.0) and OpenFreeMap;
map data (c) OpenStreetMap contributors. On Linux and macOS the built-in maps are used.

## Everything else

The full list of changes is in
[CHANGELOG.md](https://github.com/largepizza/SAT_LIGHT_SIM/blob/v1.4.0/CHANGELOG.md).
