# Changelog

## v1.4.0 — 2027-01-01

### Added

- **Reflect Orbital flies its stated 2035 fleet, 50,000 mirrors**, in three bands: 600-650, 880-900 and 1,245-1,270 km. The first 5,000 are up by 2032 and the
  rest by the end of 2035, 25 to a Starship. The company has published no orbits, so the bands are an assumption. For the old sky: Settings > Constellations > Roster, "5k mirrors".
- **A crowd of very bright mirrors stays a crowd of points**: under a lit site their halos added up to one white sheet. They now narrow where many stand together
  (Photometry > Bloom and glare > "Glare crowd shrink"; 0 = as before).
- **Sites served by hundreds of mirrors are lit in full**, their neighbours too, and standing in such beams takes less than half the frame time.
- **Starcloud's 88,000 orbital data centers**, authorised by the FCC on 31 December 2026: five rings along the day-night line, one satellite every 2.5 km. Each is a
  flat plate 220 m from tip to tip, with its solar wings and mirror radiators upright and facing the Sun. They fly 50 to a Starship from 2028 to 2040 and unfold 1.5 hours after release. At dusk and before dawn the rings show as five bright arcs. The radiators' size and place are an estimate.
- **Storm type** in the Weather settings (Storm objects): Recorded (as before), Towers (storms as groups of growing cumulus towers, no ice
  shields, about half the cloud time close to a storm line), Simple, Mixed (single large storms with their ice shield, lines and clusters as
  towers). The first switch to a type takes up to two minutes.
- **Standing under a lit site in Planetarium shows a blue sky again**, not a white one: with 50,000 mirrors a thousand beams added up over the eye.
- **The browser version flies the same sky as the Windows one**, phones included: all 50,000 Reflect Orbital mirrors (it had 5,000) and Starcloud's 88,000 data centers.
- **The browser version has this month's storms, sea and coasts too** (Chrome and Edge on a computer): recorded storms, Towers and Mixed, low Sun shadows, sea
  glitter, northern shores, the new Kessler history. A storm type other than Recorded compiles for some seconds behind the picture. Recorded storms are
  softer than in the Windows version: their finest detail would not fit into the download. The Kessler cascade grows for 60 days after the Sun's Fury
  there; after that the debris only orbits, because a page may use 4 GB.
- **Wisps of high cloud round clusters of towers**, and broader tall towers (Storm type Towers and Mixed).
- **Clouds shade each other at sunrise and sunset**: undersides and flanks behind a storm are dark instead of glowing red, and the sea in their shadow is darker.
  Settings > Clouds: "Low Sun cloud shadows", 0 = as before.
- **Large storms as towering congestus clouds** (`clouds_v2.storm_model` 2): one body of separate, billowing towers in place of overlapping recordings, at less than half
  the frame time close to a storm.
- **Kessler: satellite clusters drift apart, dissolve and cascade by their own orbits.** What hits a cluster is the real satellite with the company it still has, fragments hit
  the neighbours one by one, and the info panel tells the state of a satellite's cluster. The scenario's history is computed anew: the first collision comes 75 seconds after
  the storm's arrival, a tenth of the satellites is destroyed by 2041-07-25 (was 07-10) and half by 2041-09-16 (was 08-17).
- **Satellites, mirror beams and city lights are mirrored by the waves you see**, in place of round spots: trains of mirrors break into glints on the near waves and run together into bright paths
  toward the horizon, and a lit shore stands in the water as long paths of light. They move with the waves and the camera and no longer flicker. Under many mirrors the frame is faster too (Anchorage: 61 to
  50 ms on an RTX 3070 Ti). The Planetarium, Lite and Potato presets keep the simple spots. Clouds lit by the beams are mirrored as well. Settings > Clouds: "Sea glitter (satellites)", "Sun glitter from far waves" (off).
- **Reflect Orbital mirrors stay on one site for their whole pass**, about 8 minutes, then go dark before the next. They used to choose again every minute and dragged
  their light over the land each time; of some 500 such lights around a busy site 48 were drawn, so they flashed in and out, worst in the browser. The sites get as much light as
  before. Settings > Clouds: "Mirror dark time between sites" (was "Target lock window").
- **True coastlines in the far north** (Greenland, Iceland, Alaska, Scandinavia): the sea and its shores come from OpenStreetMap. No more false land,
  spikes and cliffs in the water at Nuuk, Reykjavik or Helsinki. Tidal flats, as at Anchorage, are drawn as water.
- **Cloud undersides are no longer smooth plates**: bases sit at slightly different heights, and decks and rain clouds hang in waves and folds. Strongest on
  thick cloud at sunrise and sunset; midday clouds change little. Settings > Clouds: "Natural cloud bases".
- **Fibrous storm anvils**: anvils and arms are thin ice sheets with torn edges instead of smooth lobes; rising towers keep their billows.
- **Thunderstorms drawn from simulated storms**: they grow, billow, merge, spread into anvils and die, in one body and one light with the clouds round
  them. Hurricanes have their shield, a clear eye and outflow streaks from orbit too. Near a storm a frame takes about 2 ms longer (RTX 3070 Ti).
- **Exploding a satellite damages the satellites around it**: its debris hits them with a chance that falls with the square of the distance, tears
  pieces off, disables them and can make one burst in turn. A message says when a hit lands, and the Kessler tab counts them.
- **Finer city lights from orbit**, which hold together over a zoom, and a **City lamp colour** setting from amber to the LED mix of 2040.
- **Matte black booms**: a switch for the Reflect mirrors in Missions > Mitigation Lab, off by default. A mirror seen from beside its beam is about
  half a magnitude fainter.
- **Folds in a storm's shaded side**: a clouds setting, off by default.
- **Lite, a new graphics preset between Planetarium and Low** (Windows and the browser): clouds, thunderstorms, rain, rocket plumes and mirror beams drawn the light way
  the phone version draws them, in a quarter to half of Low's time. Weak graphics cards that ask for full graphics start with it.
- **Planetarium is faster**: its sky no longer carries the clouds' code (3 to 15 % of the frame).
- **Planetarium's mirror beams reach the ground**: they faded out on the way down.
- **A full Moon shows its seas**: at night it was an even white disc. Its light on the land, the clouds and the sea is the same.
- **No rings in dark skies**: the screen's 256 steps no longer show as bands around the horizon's glow (below 100% render scale, and in Potato).
- **Faster near the ground**: only the satellites that can stand above your horizon are worked out, and on Low every second frame while you stand still.
- **Faster under many glints**: a glare is drawn only as far as it adds light, and a comet's tail costs nothing while it is out of the picture.
- **Go to lands gently on any computer**: the last hundred kilometres to a satellite ease out instead of passing in a few frames, and one below
  the horizon is reached without a swing round it at the end.
- **Phones: real waves on the sea** (Planetarium and Full): the desktop's waves, displaced near the eye, in the colour of the desktop's
  sea, with the Sun's glitter on their faces. Lakes and sheltered water are calmer.
- **Phones: satellites are mirrored in water only**: they stood on the paving of some quays, and were missing from the middle of
  narrow bays (San Francisco).
- **Satellites, stars and planets mirrored in water stand still**: their glints twinkle in place on the waves and stretch smoothly into a
  broken column toward the horizon. They used to swing up and down the column.
- **The line between day and night is smooth from high orbit** on a phone and in Potato: it had saw teeth as large as a country.
- **A phone's own interface** (browser): the sky has the whole screen, with a slim time bar and a menu button that fade away.
  One sheet slides up for places, time, view, constellations and the selected satellite; Settings, Missions and the other
  windows open full screen with a back button. A stick and climb buttons for flying, shown when you want them. Portrait and
  landscape.
- **Touch and tilt controls** (browser on a phone): drag to look, pinch to zoom, two fingers to fly, tap a satellite to select
  it (tap again for the one behind it), hold for details or the name of a place, tap twice for the usual zoom. Beside a satellite
  a drag goes round it and a pinch changes the distance. The gyroscope button turns the screen into a window on the sky: hold the
  phone up and it shows what is there. Back closes what is open.
- **Go to with the gyroscope on** (a phone): the view flies to the satellite and rides beside it, and keeps looking where you hold the
  phone. The satellite is in the middle of the picture when you arrive; turn the phone and you look around from there.
- **Less memory on a phone** in every mode, with the same picture. A mode chosen while the connection is away waits for it, with a note on
  the screen; it stopped the app before.
- **Browser: no short memory peak after the start**: the browser needed about 110 MB more for a moment some 16 s after the first picture.
- **Choosing Full on a phone no longer stops the picture**: what it adds is prepared while the old picture runs, then the clouds come on, and the plumes and beams after them.
- **The browser version waits for its connection** instead of starting without a map, and when the browser takes the graphics away from a page in
  the background it starts again by itself, at the same place and time. So it does once when a phone's graphics stop.
- **Faster beside a satellite and in orbit on a phone**: only the satellites that can come into the picture are worked out. None is left out.
- **Satellite models take a third of the time to light on a phone**, with the same shapes, edges and shadows.
- **Solar parks and the mirrors' light on the ground on a phone** (Planetarium): the Reflect Orbital sites have their panels, up close and
  from afar, and the ground under the beams is lit. The beams end on the ground and also show from the air and from orbit.
- **What a mirror satellite reflects costs a phone far less in most views**, and goes to its graphics chip in short pieces.
- **A phone that has become warm keeps its pace better**: it draws the aurora's changes less often and lets the satellites' places rest where that does
  not show, and does less from the start while the view stands still.
- **Faster nights by the sea on a phone**: only the satellites in the picture, or in its water, are worked out.
- **Music and ambience without stutter in the browser**, on a phone too: they no longer wait for the picture. They stop while the page is hidden and go
  on where they were.
- **Street lamps in rows**: close over a city the lights stand along its streets as lamps do, evenly and in turn on either side, white on the
  main roads and amber in some of the blocks between them, fewer on side streets, in place of dots scattered over the road. "Street lamps in rows" under
  Settings > Display.
- **Cars at night**: headlights and tail lights on the real streets round you, more on motorways than in side streets, more in the evening rush than at
  3 am, on the left where they drive on the left. They follow the simulated time; at 60x and faster they become an even stream of light. "Cars at night",
  same place. They drive smoothly, round bends too, with no jerks in their lights.
- **Steadier first moments on a phone**: what the ground and the first satellite need is made ready on the loading screen, and coming
  up to a satellite or jumping to a place no longer hands the graphics chip one long piece of work.
- **Full graphics on a phone**: a third mode above Planetarium, on the start screen and in Settings > Display, with volumetric clouds, thunderstorms,
  launch plumes and light beams. Each also has its own switch under the preset. The clouds and storms are a computer's, at the same place and
  time. If the graphics stop, the app comes back in Planetarium.
- **On a phone there is no Kessler event and no photo mode**: both need more than a phone has. Every constellation stays, whole. Potato
  draws its plain ground and no longer loads satellite pictures and terrain it does not show.
- **Watch keeps its zoom on an upright phone**: an eclipse, a comet or a meeting in the sky no longer opened out to a white picture.
- **Rain falls on you on a phone** (in Full): streaks at the eye, snow in the cold, the sound of
  rain and gusts as hard as it rains there, and thunder that comes later the farther the flash was. Dry and quiet away from it.
- **Twilight launches can be watched on a phone**, from beside the pad. Weather is in a phone's menu while its thunderstorms are on.
- **Photo mode makes videos**: a Video group in the photo mode window writes an MP4 straight from the sensor. Star and
  satellite trails that grow as they play (or fade behind like a comet's tail), time-lapses of long exposures, and real-time
  or slow-motion video, also of the app's own view as a monochrome tracking camera would film it. Exposure and brightness
  hold still through the video.
- **Photo mode sees satellite collisions**: the approaching satellite and the flash of the impact are on the sensor.
- **Photo mode photographs the Sun**: a solar filter for every instrument, a tracking mode that holds the Sun steady for
  days, and sunspots with their threads and the grain of the Sun's surface through a telescope. In a total eclipse the
  corona, the prominences and a comet beside the Sun come out at their real brightness against a properly dark sky.
- **Satellites, stars and planets are reflected in water**, broken up by the waves: long dim columns on a rough sea, near
  mirror images on a lake on a still night. Photo mode's exposures collect them like any other light.
- **Mountains and shores are reflected in water**, by day and by night: a mirror image on a calm lake, smeared into
  columns by waves. "Land reflections" in the ocean settings; off on the Low preset.
- **City lights are reflected in water**: shore towns stand on streaks of light in a calm lake or harbour, broken up by
  waves, in photo mode's exposures and videos too. They fade out between 300 m and 1 km over the water.
- **Real terrain and real ground, streamed** (Windows and the browser): around you the elevation comes from public survey tiles
  (down to ~10 m) and the ground's colour from Sentinel-2 satellite pictures (10 m), from street level to orbit. Both can be turned off in Settings > Terrain ("Real elevation, streamed", "Satellite imagery, streamed");
  without a connection the built-in maps stand. Tiles come from Amazon's open data and EOX, and up to 1 GB of them is
  kept on disk.
- **Cities stand on their real streets** (Windows and the browser): by night the lamps line OpenStreetMap's roads, from street level to
  orbit, and no longer spill onto the mountains beside a city; by day the roads run where they really do. "Real streets, streamed"
  in Settings > Terrain. Map data (c) OpenStreetMap contributors, from OpenFreeMap.

- **Drawn for a phone's screen** (the browser): stars, satellites, glare and orbit lines are as large to the eye as on a monitor, the ground's
  resolution follows what the phone can hold at 30 frames a second, turning the phone keeps the size of everything, and a view nobody
  moves is drawn less often to stay cool. "Point scale (0 = by screen)" in Settings > Photometry sets the first by hand.
- **Planetarium on a phone shows the land** (the browser): the streamed terrain, satellite pictures, streets, city lights and sea
  under the right sky, from a small shader made for phones, in a tenth of the time the desktop's took there.
- **A quicker, steadier phone** (the browser): less work between two pictures, a shorter start, and every step of it named on the screen.

### Changed

- **Cumulus clouds gather in groups** of unlike sizes with clear sky between them, small ones are ragged instead of round, and altostratus is a smooth
  veil. Settings > Clouds: "Cumulus clustering", "Cumulus shreds", "Altostratus veil"; 0 brings the old shapes back.
- **Sky light through clouds**: a thin cloud passes on the colour of the sky behind it, and city light on cloud bases follows the streets below. "Sky light
  through thin cloud" at 0 gives the old look.
- **The shaded side of a thunderstorm** is lit by the sky beside it and the sunlit ground, and is no longer as dark and blue as the sea behind it.
- **Every Reflect mirror has its own halo and sundogs** in thin ice cloud, and they move with it. The back of the mirrors is matte black.
- **Track (T) during Go to** aims at the other satellite, Moon or Moon base you have selected and keeps it centred; press again to look back at the one
  you follow.
- **Clouds have dark undersides**: the picture is exposed a little darker with more room for highlights, and clouds are denser. White tops stay white and
  the sky is a deeper blue. (Defaults: density 1.0, auto exposure target 0.40, AgX range 1.4; your own saved settings are kept.)
- **Sunsets and the day's edge from orbit no longer wash out**: the auto exposure steps down when more than about 1% of the picture would be
  pure white. City lights, stars, flames and satellites do not count, and other views look as before.
- **Planetarium has the real ground**: it is now the Low preset without the clouds, with streamed terrain and satellite imagery,
  cities on their streets, waves, the aurora, the Milky Way and reflector beams, where it used to be a flat map. Low adds the clouds,
  the weather and the rocket plumes. It costs up to 0.9 ms more a frame on an RTX 3070 Ti (2.3-3.7 ms -> 3.0-3.9).
- **Potato has the colours of the other modes**: its sky, haze, sea and daylight now follow the full atmosphere for every time and
  place, twilight and orbit included, at the lowest cost of all modes. Its clouds glow towards a low Sun and in moonlight as theirs do,
  and stand where their low clouds are: a clear night is clear in Potato too.
- **New default look**: a fainter, finer Milky Way, slower and finer star shimmer, softer rocket plumes, clouds and exposure
  as tuned over the last weeks. Settings you changed yourself stay.
- **Starship flies safe corridors on a steady schedule**: each day's launches are planned together, so rockets leave one
  after another instead of in bursts, steer around cities on the way up, and share the pads. Returning ships wait for a
  pass that keeps them clear of cities, and come in one at a time.
- **Lakes lie calm at night**, unless a storm is over them, and by day carry small waves instead of the open sea's. Harbours, sounds and fjords calm down at night too.
- **The night sky's green is gone by default**: airglow is a third as strong, and Planetarium shows the natural night sky in
  the same neutral colour as the other modes. A saved setting at the old default moves with it.
- **Clouds cost much less to draw, and look the same**: a frame with clouds in view takes 10 to 35% less GPU time (a hurricane from
  orbit 31 ms -> 21 on an RTX 3070 Ti, inside rain 18 -> 13, a cloudy city night 17 -> 13).
- **Faster in orbit and at dusk**: satellites out of sight no longer have the shadows between their own parts worked out. A day
  view from orbit takes a fifth less GPU time (14.8 ms -> 11.8), dusk on the ground a tenth.
- **The frame rate holds when another program fills the graphics card's memory** (a video editor, a browser with many
  tabs): what every frame needs now stays on the card, and big maps leave it first.

### Fixed

- **No more false towers and pits in the streamed ground** (`issue_20261231_172138`, `issue_20261231_172344`): spikes of up to 2 km in Sydney, at Ciudad Bolivar in
  Colombia and elsewhere were errors in the public elevation data. They are taken out as the map arrives; real peaks and walls stay.
- **No dark outline round clouds in front of a storm** (`issue_20261230_140141`, `issue_20261229_194728`), and no thick bright outline round them when
  lightning strikes behind (`issue_20261229_210055`).
- **Hurricanes at sunrise and sunset**: the golden scraps in the shield are down to faint traces, the white discs are gone, and so is the dark area with a straight edge (`issue_20261230_143204`).
- **The low clouds under a storm are lighter** (`issue_20261230_135023`).
- **Storm clouds lit by the Sun are no longer dark blue** (`issue_20261230_135513`), and their shaded folds differ from each other. The low clouds
  under a storm are grey-blue in place of navy (`issue_20261230_135023`).
- **No stripes of shadow in the air over level ground** (`issue_20261230_135350`), and no pale wedges beside rain (`issue_20261229_191228`).
- **Towers have no flat tops and no dark line near the top** (`issue_20261230_140141`), and none appears or vanishes at once in time-lapse.
- **Tornadoes stand on the ground, under the rotating part of their own storm** (`issue_20261230_134647`, `issue_20261230_134804`).
- **Hurricanes**: the shield no longer breaks up into round disks, and storms round the eye show no plates with straight edges (`issue_20261230_143204`).
- **Chukotka, Wrangel Island and Fiji**: no pale strip along the date line where the satellite pictures have a gap, and no straight cliffs in the
  ground beside it (`issue_20261230_134324`).
- **No small light and dark blocks along cloud edges while zooming or turning** (`issue_20261230_144834`).
- **Exporting an issue report leaves the game in front** (`issue_20261230_135253`): "Open folder" is the button for the folder. Watching a breakup
  leaves the camera free (`issue_20261230_142953`).
- **Breakers run in towards the shore**, in broken lines and only on coasts open to the swell (`issue_20261229_190028`): no more loops
  and dark rings in the water near the shore, by day or by night.
- **The first view after the start, with time paused, is the right one** (`issue_20261229_194728`): no storm clouds in shreds, and no golden
  sea under a storm that was dark on the next visit.
- **Sunsets are no longer red all over**: sunlight and the twilight sky were too red, and cirrus now shades itself at a low Sun. New sliders "Sunset colour",
  "Cirrus self-shadow" and "Haze by place" (off).
- **Pale rims on clouds at dusk**: the sky's light no longer shines through the thick inside of a cloud's edge. "Sky light by cloud depth" at 0 gives the old look.
- **Thin blue lines in a hazy sky** near cirrus are gone.
- **No grey-blue patches on hurricanes and weather fronts** seen from orbit: a cloud above another cloud no longer darkens it.
- **No circle round the Sun on clouds**: at sunrise and sunset the clouds within 5 degrees of the Sun were drawn too bright, with a sharp round edge.
- **No dark squares when falling fast through clouds**, and **no dark strips in HQ photos** of cloudy skies.
- **City lights, fires and cars no longer shine through** rockets, satellites and ships in front of them, nor do lights mirrored in water.
- **Photo mode's Live View** no longer draws Reflect beams as solid red or white columns; they are soft bluish shafts, as in the photo.
- **Explode while time runs in reverse** turns the clock forward, so the satellite no longer comes back at once.
- **Mitigation Lab**: the diagram stays inside its window when scrolled, and nothing overlaps or is cut in a small window.
- **The Moon on a phone shows its real face**, the right way up for your place and time, with a sharp edge, craters along the shadow line and lunar
  eclipses. The whole map, far side included, was pressed into the disc, and the edge was blurred. Zoomed in on it, the shimmer of the air costs a phone far less.
- **City streets arrive at once** (Windows and the browser): after a start, and near coasts, deserts and ice, a city could stay without its
  streets for up to a minute, because empty map tiles were taken for a server that refuses. On Windows
  the satellite pictures of the ground stopped loading there for the same reason. After a real failure the app asks again
  after a few seconds.
- **The sea reflects the clouds over it again**: under a grey sky the water is grey, not deep blue. This and Low's cheaper
  cloud rate had been off since v1.2.6.
- **Track holds a satellite still when you zoom in**: the aim was one frame behind the satellite, so at a narrow field of
  view it sat off centre and shook.
- **Flying up close to a satellite no longer shakes it**, in free flight high above the Earth.
- **The Milky Way is no longer yellow in water**: the sea and lakes mirror the night sky in its own colour and brightness,
  and dark mountains stand in the reflection.
- **Plumes no longer vanish when many rockets fly at once**: the sky holds twice as many pieces of exhaust and smoke.
- **Cinematics that ride with a satellite turn smoothly**: the view no longer pauses at every key, and it no longer spins
  when the camera looks straight down. Keys now keep the camera's roll.

## v1.3.0 — 2026-12-20

The photo mode release: a telescope and camera simulator that counts electrons on a sensor (instruments, exposures,
stacks, tracking, a Live View viewfinder, a light meter and auto exposure, target look-up, the Sun and each camera's
flare), and the eye view's night sky brought in line with it (a natural night sky behind the clouds, the Milky Way
in Gaia's colour and brightness). Reflect Orbital sites keep their light in the air as their mirrors hand over, and
meter the real light. The story runs on the real Starmind schedule to 2041, Starlink V3 and the mitigated Starmind
follow the first V3 measurements, and launches throw billowing smoke from the flame trench. Ambient sound knows many
more places and hours, and the Sun's Fury is heard. Star trails are now taken with Photo mode, and time at 1 year/s
no longer stalls before the Sun's Fury.

### Changed

- **Lightning is drawn as it happens again** (`issue_20261219_190406`): bolts no longer linger for a third of a second at
  fast time rates (they stood still while the clouds moved past), and rain and cloud hide them as they hide anything else.
- **Smooth flight through a late Kessler cascade** (`issue_20261219_185732`): the debris clouds' bookkeeping takes a
  fraction of the processor time it did with tens of thousands of collisions a day. At extreme speed in orbit (over
  30 km a frame) faint meteors wait until you slow down; fireballs stay.
- **Photo mode: clouds hide the city lights behind them** (`issue_20261219_193137`), and thin cloud and fog dim them.
- **No more bright boxes around a Sun on the Earth's edge seen from far away** (`issue_20261219_194209`).
- **Many more ambient sounds, by place and hour**: mourning doves at dawn in North America, a dense dawn chorus in
  Eurasia, dawns of their own for the savanna and for south Asia's cities; nights of katydids, marsh frogs, savanna toads
  and dry scrub, with owls, coyotes, wolves, loons and poorwills calling where they live; days for prairie, meadow,
  savanna, scrub, cicada country, conifer forest and tundra; cities that differ by region, with a far siren now and then.
  Neighbouring places differ, and one place changes over the days. Surf and gulls stay at the shoreline you see instead
  of reaching kilometres inland.
- **The Sun's Fury silences the satellites, and the wreckage is heard**: the LEO chirps and the datacenter hum stop under
  the storm and fade as their shells die and the wreckage builds up. In their place, a low uneasy drone with fluttering rattles, one for each piece
  tumbling through the sunlight: more of them where there is more debris, none in the Earth's shadow.
- **Lift-off smoke billows out of the flame diverter, and plumes stay steady and attached** (`issue_20261216_204809`): a
  launch now throws large, churning clouds out of the sides of the pad (the trench's mouth on trench pads), shaded by the
  Sun and lit by the engines at night, which hide what is behind them, drift and clear in a minute or two. They replace
  the thin haze and the acoustic rings. The plume near a climbing rocket no longer pulses every 1.5 seconds, its flame no
  longer slides off the engines while you move, and the plume's light on the rocket falls off toward the nose.
- **Rocket plumes: air-pressure-responsive plume cones, Mach shock diamonds, flame diverter & point-skirt orbital vent**
  (`issue_20261216_183909`): nearby burning rocket stages now render crisp full-resolution, depth-tested plume cones and
  procedural particles in the post-TAA `orbital_fx` pass that respond continuously to ambient air pressure — tight
  collimated Mach shock diamonds at sea level, curved under-expanded barrel shocks and Mach discs during high-altitude
  ascent, and wide Prandtl-Meyer expansion fans with multi-nozzle filaments in vacuum. Liftoff near the launch pad adds
  twin fiery flame-diverter exhaust jets and flying sparks (while fixing a twilight engine-light adaptation bug that washed out the pad to white). Side-on
  ascent and vacuum views no longer show a hard cut line across the sky at the engine skirt, and Starship's orbital vent
  now condenses cleanly into a point relief port on the aft skirt with zero dark hole and zero jitter at orbital speed.
- **Reflect Orbital: no black pillar through the night sky or floating blue blobs after a pass**
  (`issue_20261216_181409`): the natural night-sky veil (`SKY_NIGHT_VEIL`) now uses only the isotropic zenith beam sky
  brightness instead of the 16-sector directional dome, eliminating the 22.5-degree black trapezoid cut out of the sky
  toward a distant reflector site. Dying beams below full-Moon irradiance now roll off linearly to zero in the eye's
  display mapping (`kBvEyeKnee = 2.5e-6` Suns), stale cluster lights are retired when a site's light-volume box closes
  so dead beams no longer pop back on as detached 15.5-km floating puffs after a pass ends, and unboxed upper-air shafts
  feather smoothly above 15.5 km. Also trimmed beam-volume compute cost (`sun_horizon` -0.17 to -0.19 ms at 1920x1009).
- **Green aurora now illuminates the ground, snow, clouds, sea, and night sky** (`issue_20261216_181946`,
  `issue_20261207_204202`): the aurora's overhead light (`auroraSkyLightCpu`) previously weighted 557.7 nm green
  lower than 630 nm red (`0.008` vs `0.012`, a 3.8x per-channel bias toward red) and cut green by 60% across the
  entire oval in big storms, so even blazing overhead green coronas cast dull reddish-brown light on snowy mountains
  and ordinary Kp 5 green substorms were invisible over the moonless ambient. Green now keeps its full strength in
  the poleward/core discrete oval (shifting to red in the equatorward storm zone and red skirt, matching
  `auroraDiscreteShare`), with photopically balanced weights (`0.032` green / `0.012` red). Overhead aurora light
  also scatters through the lower atmosphere (Rayleigh + Mie, split around clouds) and lights the sea's subsurface,
  reflected sky, surf, and whitecaps. Mid-latitude equatorward red storms remain strongly red-dominant, and
  non-aurora dark skies are unchanged.
- **The Milky Way has its real colour in the normal view** (`issue_20261215_203134`): the band now carries the
  colour of the starlight Gaia measured there, as photo mode shows it: warm toward the galactic centre, paler along
  the outer band. The night sky's veil and "Milky Way night vision" are as they were. The colour is worked into the
  texture once at startup, so it costs nothing per frame.
- **The Milky Way's band is as bright as Gaia measured it, all the way round** (`issue_20261215_203134`): the
  panorama it is drawn from is a stretched photograph, bright at the galactic centre and far too faint elsewhere.
  Through Scutum, Cygnus, Cassiopeia, Carina and the Southern Cross the band's glow is now 2 to 4.5 times what it
  was (2 to 7 levels on screen over the night sky), as photo mode shows it; the galactic centre is slightly dimmer.
  The sky away from the band and the Magellanic Clouds are unchanged. From orbit the band is brighter too.
- **Live View shows twilight clouds as bright as the photo will** (`issue_20261215_203855`): with the Sun a few
  degrees down, the viewfinder drew low clouds up to 3 EV too dark, darker than the water under them, while the eye
  view and the finished exposure had them bright. They now follow the exposure within 0.4 EV from sunset to the end
  of nautical twilight, with or without the Moon, and from orbit over the terminator.
- **The night sky has a sky in it** (`issue_20261215_203134`): at a dark site the eye view's sky was the same
  near-black as the ground (5,5,7 of 255), so clouds had nothing to stand against, and raising the exposure turned it
  olive green. The natural sky's own light (airglow, starlight, zodiacal light) is now drawn as a neutral veil behind
  the clouds, brighter toward the horizon, at its real brightness next to the Milky Way: about 21 of 255 overhead
  and 27 low in the reporter's view, where photo mode's frame of the same sky reads 17-27 and 31-33. At +2.7 EV the
  sky is a warm grey (blue 0.80-0.92 of green, was 0.27-0.45). The airglow bands take the same colour instead of
  green. The veil follows "Milky Way gain (ground)" and "Milky Way night vision", and stands down under city
  skyglow, the Moon, reflector beams and twilight; day and civil twilight are unchanged. Photo mode is unchanged.
- **Reflect Orbital sites: Live View meters the real light, and the eye view tells 2 mirrors from 80**
  (`issue_20261215_194909`): photo mode's Live View drew a reflector site's ground with the
  eye view's display boost (about +9 EV under one or two mirrors) and its beam shafts 4 to 5 stops too dark, so its
  meter read +0.4 EV where an exposure's own read -8.2 EV (1/30 s, f/2.5, ISO 100). Live View now shows the ground,
  the clouds and the shafts at their physical brightness, within 0.1 EV of the exposure. In the eye view a site's
  brightness follows a power law of its light (a beam of the full Moon's light is drawn as moonlight, 10x the light
  is 1.8x on screen) instead of a curve that put five mirrors above noon and went flat past ~17: sites with 2, 16
  and 84 beams read clearly apart and a few mirrors no longer look like hazy daylight (the ground under 84 beams is
  2.6 stops dimmer on screen than it was, under 2 beams 0.8). Sites too far away for a light volume draw their
  ground spots at the same scale as near ones, and now appear in exposures. (The sky glow that dropped out when a
  site's beams thinned out, `issue_20261207_195556`, is the next entry.)
- **Reflect Orbital sites: the sky's glow stays on at the site you are at** (`issue_20261207_195556`,
  `issue_20261203_192945`): only four sites at a time carry their light through the air (the blue shafts and fill, the
  lit clouds), picked by their summed beam light over a distance weight, so the site right under you could lose its
  place to a busy one 300 km away when its own beams thinned out: the sky went dark in one frame while the ground
  stayed lit (Solar Star with the time scrubbed: 64 to 37 of 255 in a frame, now never under 59). A site within 50 km
  of you keeps its place while it has one lit beam (the preference tapers off by 100 km), which also brings back the
  shafts over Ivanpah and Springbok seen from a few km up. When a place does change hands between far sites, the old
  site's air light fades out over about a second and the new one's fades in, instead of both popping.
- **Photo mode: the Sun and its flare, per camera** (`issue_20261215_203855`): the Sun's disc is now in Live View and
  in exposures (it was missing from both), hidden by the Earth, terrain, the Moon and thick cloud as it should be, and
  each instrument adds its own flare to it. A camera lens draws a sunstar from its iris that is absent wide open and
  sharpens as you stop down (the 9-blade landscape lens: 18 points, the 8-blade wide-field lens: 8), with a soft glow
  and a few faint ghosts across the frame; a reflecting telescope draws a tight halo and no ghosts. The light meter
  treats the disc as a highlight, so the Sun in the frame does not darken the rest of the picture.

- **Sharp Starship orbital vent cone and glittering near-field collision debris** (`issue_20261215_194025`,
  `issue_20261215_200902`): added a full-resolution, post-TAA, hardware-depth-tested near-field orbital effects pass
  (`orbital_fx.vert/.frag`). Starship's orbital vent now forms one continuous sharp cone anchored cleanly at the aft
  skirt (no two-lobe split or hull overlap) crossfading into a smooth geometric-knotted volumetric tail. Kessler
  collision plumes now expand smoothly from parent scale at `t = 0` (removing the `0.2 s` frozen-size spawn pop) and
  burst into thousands of tumbling, sunlit metallic and solar-panel shards that flicker like glitter for nearby
  observers as they crossfade into the expanding volumetric dust cloud.

- **Photo mode: city light on clouds is soft again** (`issue_20261215_202659`, `issue_20261215_203134`): clouds lit
  from below by a city are now lit inside the cloud renderer, with their own shading, soft thin edges and the haze in
  front, instead of a flat glow pasted on afterwards. The hard-edged white bands along the horizon are gone; distant
  city-lit clouds are dim and amber. Clouds within ~80 km of a big city glow faintly above the sky, as they do in the
  sim view.

- **Photo mode Live View: no more blood-red sky from high altitude** (`issue_20261215_203855`): from 90-130 km the
  live preview drew the red airglow band at the eye's display brightness, a solid red wall over the limb at ISO 5000; the
  preview now shows the dark sky the exposure records. The red airglow band also no longer has a black gap just above the
  Earth's limb when seen from above 100 km, in the eye view as well. Low clouds over water in twilight read a little less
  black in Live View (still darker than the eye view shows them).

- **Photo mode Live View shows Venus, stars and satellites again** (`issue_20261215_203855`): the live preview's star
  and satellite pass could read the scene image before it was drawn (a missing GPU barrier), which read as "opaque
  ground" and hid every point source while the sky behind them looked right. Venus now shows in Centre crop and Whole
  sensor; stars still stop at the horizon.

- **City glow fades out past the edge of a city** (`issue_20261213_172511`): a quarter of a city's light now reaches the
  air 80-300 km around it, so the glow over a lit coast no longer ends in a hard vertical edge. Cities are about 1%
  dimmer and their surroundings slightly brighter.
- **Far night clouds blend into the city haze** (`issue_20261213_204920`): the glowing air in front of a cloud builds up
  over 3-25 km instead of 12-65 km, so distant cloud tops stand out much less as dark caps. Night clouds near a city look
  hazier.
- **Photo mode: the Milky Way's diffuse light has its own colour again** (`issue_20261214_200333`). The unresolved
  starlight was added to the scene in the wrong colour unit (the Sun's colour factor applied twice), so a colour
  camera showed the band orange-brown at 2.2x its red-to-blue ratio; and each half-magnitude bin's light was taken at
  its mean colour, which made it about 0.1 in B-V redder than its own stars. The band now has the colour of the same
  stars drawn as points (B-V about 0.8, mildly warm), and the limit's reported sky background has the right colour.

- **No more horizontal bands in high rocket plumes seen from 90-130 km** (`issue_20261213_123117`,
  `issue_20261214_195320`): the dispersed plume shell now integrates each march step against the map where the ray
  actually crosses the sheet, instead of at the step's midpoint, so the regular stripes are gone; seen from 90-240 km
  the upper plume no longer shows dark straight-edged patches or vertical seams (the pass costs ~1 ms more).
- **No flickering square blocks along a far night skyline in rain** (`issue_20261213_205219`): the clouds' resolve takes
  the opaque-rain distance from a vote of the nearby samples (with hysteresis when still) instead of one sample that
  moved every frame, so the city's top rows no longer flip between hazed and unhazed blocks.

- **Fixed QA night cloud/rain horizon artifacts, orbital hurricane glow in Live View, and missing comets in Photo Mode.**
  - Removed the black blotches on distant night clouds (`issue_20261213_204920`) by switching
    `cityGlowFront` in `sat_sky.frag` from the 4-texel minimum distance (`tCloudFrontM`) to the smooth opacity-weighted
    cloud distance (`tAirFrontM`) with a low-altitude `12–65 km` ramp, and matched `sat_sky.frag`'s joint-bilateral sky
    depth to the cloud-shell exit distance (`cv2LogSurf`). The skyline blocks in rain (`issue_20261213_205219`) had
    another cause: see the resolve entry above.
  - Added physical **comets** (heads, analytic comae, and 3D dust/ion tails with synchronic bands via `comet_composite.frag`
    physical-`u` mode + `CometSource`) to both **HQ Photo Mode** and **Live View** (`issue_20261213_231603`), plus live
    **planets** and EMA-damped Live View auto-exposure to eliminate exposure jitter.
  - Fixed night hurricanes glowing white in Live View from orbit (`issue_20261213_230951`) by converting eye-gain clouds
    in `gSensorLive` using each cloud point's local solar/lunar elevation rather than the sunlit spacecraft's `sunDirENU.w`.

- **Mitigation Lab tab in Missions (`Missions → Mitigation Lab`) for SpaceX Starmind and Reflect Orbital.** Surfaced the
  Starmind and Reflect Orbital operational/mitigation levers out of Settings into a dedicated interactive workbench with
  explicit speculative-model notices, **two fixed, unstretched, annotated views** (live side-profile angle/glint/beam
  vector schematic beside an aspect-matched fixed-angle 3D spacecraft preview), **independent SSO X-Ring and 30° shell
  bus pitch & array tilt profiles** (persisted live with zero roster rebuild), one-click presets, and real-time trade-off
  readouts (overhead `< 6` and `< 7` visibility, Starmind GW power cost, and Reflect beaming duty cycle & reflected MW).

- **Photo Mode Live Viewfinder, peak-preserving PiP streaks, and physical Reflect-Orbital beams.** Added a real-time
  GPU-resident **Live** viewfinder toggle on the Photo Mode camera bar (`sensor live on|off`), rendering the camera's
  exact FOV, stars, clouds/terrain, and swept satellite streaks at 30–60 fps without hijacking the eye camera, pausing
  time, or resetting cloud history. Live View feeds a continuous 32×24 GPU meter into the camera bar and, with Auto
  Exposure (`A`) enabled, smoothly adjusts aperture (`f/1.8`–`f/16`), ISO (up to 25600 at night), and fast shutter
  (`1/32000 s`–`1/4 s`) so satellites expose crisply at night and daylight stops down cleanly. Also upgraded the PiP
  viewfinder's 4×4 downsampler (`sensor_view.frag`) with asymmetry-gated peak preservation so 1-px satellite streaks no
  longer vanish in the preview panel, and switched Photo Mode Reflect-Orbital columns (`issue_20261213_005916`) from the
  coarse 16-sector horizon model to the physical per-beam volumetric shafts.

- **Fixed auto-exposure metering of the Photo Mode viewfinder and lifted default night exposure by +1.0 EV.**
  Photo Mode's viewfinder now draws after the pre-UI copy pass (`Simulation::recordPostPreUiDraw`), so opening the
  Photo Mode panel no longer gets metered by auto-exposure (or warped by atmospheric turbulence). The exposure meter
  image now uses 16-bit float (`R16G16B16A16_SFLOAT` when supported) instead of 8-bit linear UNORM, eliminating
  3-level quantization at night. Night baseline exposure (`EXPOSURE_NIGHT`) is raised from 10.0 to 20.0 (+1.0 EV at
  night, blending smoothly to unchanged 1.8 by day) with gentler dark-adaptation lift (up to +0.5 EV, 2–8% clip gate),
  so default `0.0 EV` matches the brighter night and twilight look previously requiring manual `+1.0 EV`.

- **Restored the eye view's night sky colours and fixed blue-shifted LED street lamps.** `photometry.eye_photo_colours`
  now defaults to off (`0`), restoring the eye view's natural scotopic night sky, cloud contrast, and Milky Way night-vision
  slider instead of painting daylight-balanced camera-sensor red airglow (`1.35 : 1 : 0.80`) onto the eye view. When
  enabled, it now applies to clear sky rays only (fixing the magenta/purple Earth haze while descending in
  `issue_20261213_172511`) and preserves AgX contrast on clouds. Direct street lamps, far city sprites, and direct
  cloud-base lighting (`city_lamps.glsl`, `cloud.cityLampTint`) now use unscattered lamp spectra (`photo::cityLampRgb`)
  instead of Rayleigh-scattered skyglow-dome colours, removing the blue tint from white LEDs while keeping Rayleigh
  scattering on the skyglow dome and cloud-top dome light.

- **The mitigated Starmind tilts its arrays 15 degrees on its own.** The design now carries the flare-mitigation tilt
  itself, so "Flare mitigation tilt" at 0 describes the design as filed and the mitigated Starmind still flies 15
  degrees; the slider only acts on it above 15 (sun-synchronous planes, up to 40). At a pre-dawn sky over Tucson that
  is about 4,200 Starminds brighter than magnitude 6 above 20 degrees instead of about 7,400 with no tilt, for 3.4 %
  of array power. A selected satellite's power readout shows the tilt it actually flies.

- **The mitigated Starmind's bus pitch is a live setting, and it is now 12 degrees.** Settings > Photometry has
  "Starmind bus pitch (deg)" (0-40; it acts on the mitigated design). The bus leans its mirror-film underside away from the Sun, which
  shades the film: at 4 degrees (the old value) a pre-dawn sky over Tucson held about 14,800 Starminds brighter than
  magnitude 6 above 20 degrees, at 12 degrees about 4,300, at 20 degrees about 3,000. The change is immediate: no
  rebuild of the sky, and the Kessler world is untouched. The "Flare mitigation tilt" can no longer undo the
  mitigation: on the 30 degree shells it stops at 15 degrees and on the sun-synchronous planes at 40, past which the
  dark array backs would catch the Sun (issue_20261213_013924).

- **Photo mode: a camera bar under the frame, and a tidier photo window.** The shutter, the exposure time, the lens's
  stop (the camera lenses), the ISO (or an astronomy camera's gain), one exposure or a sequence with its subs, the
  frame lock, the light meter, auto exposure ("A") and "Show the last frame" are now on a dark rounded bar centred
  under the field frame on the sky (at the bottom of the screen when the frame is off screen or wider than the view;
  in two rows when one does not fit). The exposure time steps through the camera's shutter speeds in thirds of a stop
  (type "1/4000" or seconds) and the stop through f/1.8 ... f/16. The meter shows where the current settings land on
  a -3 ... +3 EV scale, says "no reading" until you click it and "stale" once the camera has turned or time has moved;
  its tooltip gives the recommended shutter, stop and ISO. Auto exposure is on for a new settings file: the shutter
  meters first, then shoots. The metering mode and the compensation are in the Capture section. The photo window is
  the setup: its top is just the instrument with Change and one status line, the instrument's details fold under a
  one-line summary, a new Capture section holds the shutter's clock and a sequence's gap, "This frame" lists the five
  brightest nebulae with "+ N more", the Export section says that nothing is saved until you export, and the window
  remembers which sections are open.

- **Photo mode shows a camera body's frame as the camera would ("As shot"), with a histogram, levels and picture
  saving.** The frame's panel has three renderings: As shot (black = no light, white = the sensor's clip at the ISO in
  use: a short night exposure is dark, twice the exposure is twice as bright; the default for the camera bodies), Auto
  (the auto stretch; the default for the astronomy cameras) and Manual (drag the black, mid and white handles on the
  histogram under the image). Clipped highlights are always white (a clipped twilight horizon showed grey). Save PNG /
  Save JPG in the panel's title bar write the frame as shown, at full resolution, to exports/photo, and the title bar
  says whether the frame shown has been saved (issue_20261213_014255, issue_20261213_004124).

- **The naked eye now sees a satellite formation as one point only when it is small enough to blur together.** A
  tight group of satellites (a Starmind ring) was judged against the naked-eye limit as one point whenever it fit in a
  few screen pixels, so how many rings showed depended on the window size and the field of view. It is now judged by
  the eye's own resolution: in twilight a ring more than a few arcminutes wide is seen as its separate satellites, each
  measured against the limit. Zoomed views show fewer faint rings in twilight; the night is unchanged at the default
  field of view.
- **Photo mode is easier to drive.** Start, Stop, the progress, the sub-exposure and (on the landscape camera) ISO now
  sit at the top of the Photo mode window, always in view above the scrolling sections. A finished frame or stack
  now opens in its own panel that you can move and resize, with the live sky around it; "Full screen" shows it over
  the whole view as before. "Back to the sky", the panel's X, or Esc put the frame away (Esc no longer quits the app
  while a frame is shown), and "Show the frame" brings it back. Auto stretch is on by default.
- **ISO for the landscape camera.** ISO 50 to 25600 in whole stops (or typed): higher ISO lowers the camera's gain, so
  bright parts clip sooner and the read noise falls, as on a real body.
- **The night and twilight sky now has Photo mode's colours.** The natural sky glow, airglow, the Milky Way, the
  moonlit sky, the city glow and twilight take the same colours Photo mode's camera records, so a dark site's sky is
  a warm grey, the Milky Way is gold toward the galactic centre, and the twilight sky is a deep blue. Brightness, the
  stars you can see and the daytime sky are unchanged. `photometry.eye_photo_colours` sets how much of it applies;
  it now defaults to 0, the eye's own night palette (see "Restored the eye view's night sky colours" above).
- **The city light-pollution glow takes the colour of the local street lamps.** It was one sodium orange everywhere;
  now an LED city such as Phoenix glows near-white and a sodium-heavy one warm, with the same hue Photo mode's
  colour cameras show for that place. Its brightness is unchanged.
- **City lights and the clouds they light now match the city glow's colour.** The street lights on the ground, the
  far lights on the horizon, and the light cities throw onto cloud bases, fog and haze now take the same local lamp
  mix as the glow over the city: a sodium-heavy city such as Sao Paulo is orange in its lamps, its glow and its lit
  clouds alike, and an LED city such as Phoenix white-blue in all three. Lamps still vary one to the next; their
  brightness is unchanged.
- **City lights are warmer again: more sodium-yellow lamps among the white LEDs.** Every city now has a fifth fewer
  LED lamps than its regional style gave it, the rest yellow sodium, about halfway back toward the warmer look the
  lights had before the change above. The lamps, the far lights seen from orbit, the glow over the city, the clouds
  it lights and Photo mode's colours all move together; brightness is unchanged.
- **Star trails are now taken with Photo mode.** The Star Trails overlay and its two settings under Settings >
  Photometry are gone: it never built up real trails. For star trails, open Photo mode (F, or the telescope
  button) with the Landscape instrument on a fixed tripod and take a long exposure. A custom key that was bound to
  Star Trails now opens Photo mode.
- **Starlink V3 and the mitigated Starmind now follow the first measurements of a V3.** Mallama, Cole, McNaught and
  Harrington (9 December 2026) published 118 brightness measurements of the first Starlink V3 satellites, the first
  Starship-class SpaceX satellite to be measured. The sim's V3 was 1.7 magnitudes too faint against them. It now
  carries the dimensions SpaceX gave the authors (a 6.4 x 2.7 m bus and two 20.2 x 6.36 m arrays, where it had a
  7.5 m bus and 28 m arrays) and a nadir mirror film that scatters as those measurements say: the model matches
  their mean to 0.1 magnitude. The brightness-mitigated Starmind uses the same film, so it is brighter too: a
  typical sighting is magnitude 5.8 to 6.7 where it was 8.5 to 9.4, and "Brightness mitigation" now removes about
  half of the Starminds brighter than magnitude 6 from a dark sky instead of nearly all of them (at Rubin on a June
  night it leaves 4,500 in full darkness where the old film left 100; unmitigated, 8,650). The Starlink V2 family
  is unchanged.

- **The story now runs on the real Starmind schedule, and ends in 2041.** After the FCC's grant (first launch in
  2027, half the constellation by late 2038, all of it by 2040-11-25) the app starts on 2040-12-08 with the
  constellation complete, and the deployment era builds it from August 2027: a slow first year (about 300 Starmind
  launches in 2027, 900 in 2028, 1,700 in 2029), a peak of about 21,000 a year in 2035-36, at most 74 launches on
  one day (107 before). The Starship pads open over twice as many years. Setting: "Deployment era (2019-2040)".
- **The comet, the eclipse and the Sun's Fury now belong to one story.** The Great Comet (now C/2041 C1) reaches
  perihelion on the day of the real total solar eclipse of 2041-04-30, the "Great African Eclipse": at totality
  it hangs beside the black Sun, and the sunspot group that will flare is already on the disc. One solar rotation
  later, on 2041-05-29, the comet passes the Earth, its meteor storm peaks, and half an hour afterwards the
  storm from the Sun arrives. Betelgeuse explodes on Christmas Day 2041. The comet and its tail show during a
  solar eclipse (they used to be hidden whenever the Sun was up).
- **Starmind's formations are rings 3 km across** (1.5 km in radius; 700 m before) **in an orderly lattice**: the
  planes of a shell are phased against each other and the clusters keep much closer to their slots. New
  constellations.json field `walker_phasing`; new launches.json deployment field `midpoint`.
- Five default bookmarks moved to the new dates (Great African Eclipse, Starmind Formation Rings, The Sun's Fury,
  Twilight Starship Launch, Starmind Deployment); the opening plays on 2040-11-09.
- **Go to flies where you look, as free flight does.** Riding with an object, W / S move along the view and A / D along the screen's right (rolled with the camera), so looking down and pressing W descends; Q / E follow the same rule as free flight (straight up / down while the horizon auto-levels, along the screen's up when it is free). With the view locked on the object (T), W flies straight at it and S backs away. The speed, the 100 km "Go to ends" distance and the ground floor are unchanged.
- **A large lit satellite in view now dims the stars and the Milky Way as an eye adapting to it would.** The satellite adaptation measures the model's light over the 20-degree field around it (the field an eye adapts to), not over the whole frame: riding 100 m from a sunlit Starmind, the stars and the band lose ~2.9 magnitudes instead of ~0.5, while a model a few pixels across, one in the Earth's shadow, or one off screen still costs nothing.
- **Idle Reflect Orbital mirrors stow knife-edge to both the Sun and the Earth** (`issue_20261210_183029`). A mirror
  with no site to light used to park edge-on to the Sun but with its film facing the ground, so everyone under it saw
  the sunlit Earth mirrored in 2,819 m² of film: idle mirrors shone at mag 0-2 at dusk (the reported one 1.35, 85% of
  it earthshine). The film now stands vertical, edge-on to the Sun and to the ground: that mirror is mag 5.2, and over
  three twilights (an equinox and both solstices) at the reporter's site, idle mirrors brighter than mag 3 drop from
  275 mirror-hours to none. What still shows is the sunlit booms and bus (mag 4-6). The cost, were it real: in the
  dawn-dusk orbit the sail then faces the airflow, about 14 times the drag of the old stow.
- **Brightness-mitigated Starminds keep their mitigation while they climb.** A raising train still flies "open book" (arrays flat, the low-drag pose) in its parking orbit and below 500 km, where the drag of Sun-facing arrays would eat the climb; above 500 km each satellite eases into its on-station attitude over 3 hours. The reporter's raising Starmind at 650 km goes from mag 2.6 to mag 10; raising Starminds bright enough to see in full darkness at Rubin fall about 9x. Starlink and the as-filed Starmind are unchanged.
- **Brightness-mitigated Starminds no longer flash near twilight.** Their flat underside acted as a mirror whenever the Sun sat just above the Earth's edge as seen from the satellite: one Starmind reached mag -2, a formation of 10 mag -5.6. The mitigated body now flies tilted 4 degrees so the mirror's reflection always misses the Earth; its solar arrays point exactly as before, so it costs no power. The reported flash is now mag 6.8, and on-station Starminds brighter than mag 0 at Rubin drop from 529 satellite-hours on the June solstice night to none.

### Added

- **Observatories in Look up**: the bottom bar's magnifier finds 61 ground-based observatories, optical and radio
  (Mount Lemmon, the Catalina Sky Survey, Kitt Peak, Mauna Kea, Paranal, La Palma, Siding Spring and more), by their own
  name, a telescope or survey there ("Keck", "Rubin", "VLT", "Pan-STARRS") or the mountain ("Mt. Lemmon"). You land on
  the site at its real altitude rather than 200 m over the ground, and near one the place label names it.

- **Click the Moon to select it** (`issue_20261215_203855`): a click on the Moon's disc selects it, like a satellite. You
  get brackets round the disc, a panel with its phase, the share that is lit, magnitude, size, distance and alt / az,
  and a Track button that keeps the camera on it. A Moon-base glint on the disc is still selected first. In photo
  mode, "Point at selected" aims the instrument at the selected Moon, planet, comet or star in one click.

- **Photo mode: look up a target by name and point at it.** The Pointing section of the photo window starts with a
  "Target" row and a magnifier. It opens a search box (like the bottom bar's Look up) that lists the matches as you
  type: deep-sky objects ("M 31", "NGC 224", "Andromeda"), nebula fields, named stars, the planets, the Moon, the Sun
  and comets in view, each with its kind, magnitude, size and altitude now. Enter or a click on a match points the
  camera at it, locks the frame and turns your view to it; a target below the horizon is listed but not pointed at.

- **Photo mode: a light meter and auto exposure.** Photo mode can now meter the scene before you shoot: it renders what
  the frame would collect and reads it three ways (average, centre-weighted, highlights), says how many stops over
  or under mid-grey the current shutter and ISO land, and recommends a shutter and ISO (a camera body) or a sub
  length (an astronomy camera). With auto exposure on, the shutter meters, sets them, then shoots. Exposure
  compensation in thirds of a stop. (On the camera bar: see "a camera bar under the frame".)
- **Photo mode: daylight shots no longer blow out.** Exposures now go down to 1/32000 s (from 1/1000 s), and the camera
  lenses (the 14 mm landscape lens and the 135 mm wide-field lens) can be stopped down, to f/16 and f/22. Stopping down
  dims the picture by the square of the f-number and softens stars a little through diffraction, as a real lens does.
  Auto exposure uses both by day: wide open to 1/500 s, then down to f/8, then a faster shutter. In average mode it also
  keeps no more than 1 % of the frame clipped.
- **Photo mode: the camera follows your view until you lock the frame.** With the photo window open the camera points
  where you look; "Lock frame" holds it (tripod or tracking as set), and an exposure holds it while it runs. The top
  of the window now has everything to take a picture: a shutter button, Stop, one exposure or a sequence, the frame
  lock and a grid of the exposure time, ISO, and a sequence's subs and gap; the separate Exposure section is gone.

- **Photo mode: clipped highlights go white, twilight frames keep their darker sky.** A pixel the camera clipped now
  shows neutral (as a raw converter does) instead of the colour of the channels that did not clip, so raising the
  ISO in twilight no longer turns the sky green. In a frame whose sky brightens towards the horizon, the auto stretch
  now starts at the darkest part of the sky rather than its middle, so the upper sky and the satellite streaks on it
  are no longer cut to black. New display options (`sensor stretch linked=1` / `neutral=1`) give a colour-linked
  stretch and a neutral sky background.

- **Interactive plotting and cleaner data readouts across analysis windows.** The Trace, Satellite Light Statistics, and Kessler Tracker plots now draw anti-aliased curves, dashed overlays, subtle area fills, and rounded histogram bars with live crosshair inspection, scroll-wheel zoom, drag-pan, box-zoom, double-click reset, clickable legends, and translucent corner controls (`+`/`-`, Reset, Export, Live/Retrace). In Satellite Light Statistics, the magnitude cutoff line can be dragged directly on the distribution chart, and readouts across Trace, Satellite Light Statistics, Satellite Info, Kessler Tracker, Space Weather, and the Performance tab now use borderless metric strips, underline tabs, segmented filters, tabular-aligned numeric tables, and multi-line hover tooltips.
- **Photo mode: a telescope and camera simulator.** The telescope button in the bottom-left panel, or F, opens it.
  Pick an instrument (a 14 mm landscape lens, a 135 mm wide field, a smart telescope, an 8-inch SCT or Newtonian, a
  1 m research telescope, DECam, the Rubin Observatory), point it where you are looking, by coordinates or at the
  selected satellite, choose a fixed tripod, alt-az, equatorial or satellite-rate tracking, and take one exposure
  or a sequence. The camera's field is drawn on the sky as a thin frame. Everything lands on the sensor in
  photoelectrons per pixel, so a satellite's streak carries its real flux and a star trails at the real rate.
  - **What is in a frame.** 3.1 million Gaia stars to magnitude 12 at their positions for the sim's date, and
    statistical faint stars to magnitude 21 that match Gaia's counts; planets; every satellite; globular and open
    clusters as stars, galaxies and planetary nebulae as smooth images; 26 fields of real emission nebulae (Orion,
    the Rosette, the Veil, North America, Carina, M27 and more) at their measured brightness in H-alpha, [OIII] and
    [SII], over an all-sky H-alpha map; and the scene you see: terrain, sea, city lights, clouds, aurora, air glow,
    the Milky Way's glow and the zodiacal light. Stars and satellites are hidden behind terrain and dimmed by
    clouds. The Milky Way's glow in a frame is the light of the stars it does not draw (Gaia's counts less the
    drawn stars, plus the faint tail and dust-scattered light), so no star is counted twice. Each exposure reports
    its limiting magnitude, worked out from the frame's actual background and the telescope's real star image.
  - **Optics.** Each instrument's star image comes from its aperture: central obstruction, spider vanes and their
    diffraction spikes (which turn with the camera's roll), seeing, focus, and a Bahtinov mask. Faint and bright
    stars share one profile, so aperture photometry reads the same fraction of every star. Monochrome instruments
    take a filter: B, V, R, I, L, g, r, or 7 nm H-alpha, [OIII] and [SII].
  - **Sensor and stacking.** Shot noise, read noise, dark current, hot pixels, full well and the ADC; a sequence
    stacks as a mean, a sigma-clipped stack or a live stack, and the light the clip rejected (the satellite
    streaks) is kept as its own image.
  - **Export.** FITS files with a WCS a plate solver agrees with, plus a truth list of every satellite streak in
    the frame (which satellite, where, how many electrons). The header records which light sources were on, the
    background level and the limiting magnitude. They go to `exports/photo/` in the user data folder.
  - On a tracking mount the landscape smears across a long exposure while the sky stays sharp; on a tripod the
    landscape is sharp and the stars trail. A star's trail is drawn from its whole path, so a 30 s landscape frame
    takes about 3 s and a 600 s one about 15 s; nebulae behind a wide-angle camera cost nothing.
  - **The window.** Every source in a frame has its own switch (deep stars, faint-star fill, galaxies and clusters,
    nebulae, the diffuse H-alpha, the landscape and sky scene, the Milky Way's glow, the zodiacal light, hiding
    sources behind terrain and cloud); a switch that needs another is greyed while that one is off. Monochrome
    cameras pick their filter. "This frame" shows the faintest star the exposure reaches, where the star list stops
    and why, the sky's brightness, the extinction, the star width and the nebulae in the field, with an estimate
    before the first exposure. While the scene renders (about a second) your own view stays on screen.
  - Photo mode's choices are remembered between sessions, including the satellite being tracked, and "Reset photo
    mode" (two clicks) puts them back. It costs nothing until it is opened. The same
    controls are in the console as `sensor`.
- **Record every frame (F5).** A second way to record video, for views your machine cannot draw at the video's frame
  rate (High settings at 30 fps into a 60-fps video). Every frame drawn goes into the file, however long it took, so
  the video is perfectly steady and shows the sky's own motion: no repeated frames. While you record, the app runs
  in slow motion and the mouse turns the view more slowly, so a pan plays back at the speed your hand moved. The
  video uses the frame rate, resolution and UI choices under Settings > Display > VIDEO and has no sound. F5 again
  (or F6, or the record button) stops it. The key can be rebound under Controls ("Record Every Frame").

### Fixed

- **No more black patches over the sky and terrain with aerial perspective on** (contributed by ted505, PR #8): on
  some GPUs the shader compiler regrouped a product in the atmosphere's Sun-column scaling so that it overflowed, and
  the bad values spread through the aerial-perspective volume as black voids (seen over Western Downs, and on an
  orbital limb). The scaling is now one bounded exponential of the height difference.
- **Starships no longer lift off through a landed ship** (`issue_20261219_114215`): a returning ship picks a tower that no
  launch needs around its catch and that no other ship is hanging from.
- **Inland lake shores** (`issue_20261219_124207`): no more spikes and water walls where a lake winds through canyons (Lake
  Powell, Lake Mead).
- **Low clouds shade the city's light from the clouds above them** (`issue_20261219_125614`), in reflections too.
- **No more dark triangle over Reflect Orbital sites** (`issue_20261217_181258`): from a distance, a lit site on the
  horizon cut a hard-edged dark wedge up the sky above it, taking out the Milky Way, the zodiacal light and the faint
  stars with nothing bright in their place. The beams' glow now dims the night sky only where it is drawn (their
  light columns, and an even glow close to a site); the beams themselves are unchanged.

- **The red twilight band on the horizon no longer flickers** (`issue_20261216_224002`): with a wide field of view
  (about 60 degrees and up) the glow along the horizon at dawn and dusk pulsed about ten times a second, most from high
  altitude. The air just above the horizon is now taken from the finer horizon layer of the sky's lighting over a
  band sized to the screen, so it holds still; its colour is unchanged.
- **No more bright dashes in a lift-off cloud with clouds behind it** (`issue_20261216_222859`): moving past the smoke
  of a launch at dusk or night, thin far clouds behind it showed as scattered bright tan dashes, lit by the rocket's
  engine as if they stood right beside it. The smoke now hides them.
- **The aurora seen from orbit no longer shows a fine diagonal hatch** (`issue_20261216_225144`): the curtains
  along the Earth's limb were crossed by a shimmering pattern of fine diagonal stripes, worst in the red and magenta
  curtains, that flickered even with time stopped. The curtains are now smooth with their vertical rays intact, a little
  dimmer only where the stripes were, and the clouds-and-sky pass is about 0.6 ms faster in that view.
- **Time at 1 year/s no longer stutters before the Sun's Fury, and jumps in time land without a pause**: at the
  fastest time rate about one frame in three stalled, for up to 0.18 s (over a second in the early 2030s), and a
  jump to another date could hold its first frame for about 0.1 s. The launches behind the noctilucent clouds'
  water vapour were being worked out in the middle of a frame; they are now prepared in the background, with the
  same launches and the same clouds. While time runs at 1 year/s the clouds shown are about a third of a year
  behind the clock (they were about 18 days behind), and they catch up as time slows or stops. The fastest rate
  draws about twice as many frames a second, and the first
  frame after the loading screen is 40 to 110 ms shorter. After the Sun's Fury, 1 year/s still stutters while the
  debris cascade is at its busiest.
- **Photo mode: Live View's light meter holds still with satellites or the Sun in the frame; the Moon's magnitude
  in the Target lookup** (follows `issue_20261215_203855`, `issue_20261215_194909`). Live View's meter reads 768 sample
  points of its picture. A satellite or a reflector's mirror that sat on one moved the reading by stops (up to +5.2 EV
  over the exposure meter with 84 beams in the frame; now within 0.06 EV, the same as with satellites off), and the
  core of the Sun's flare crossing one stepped it by 0.3 EV (a slow pan across the Sun now moves it 0.02 EV a frame).
  The meter now reads the scene before stars, planets and satellites are drawn over it, and leaves a sample on the
  Sun or over the specular cap out of the average. The picture is unchanged. The Target lookup shows the Moon at the
  selection panel's magnitude (-6.9 for a 7 % crescent; it read -4.8).
- **Backlit clouds next to a low Sun lose their red-orange blobs in a zoomed view** (`issue_20261215_192512`): at a
  1.2-degree field with the Sun just outside the frame, cloud silhouettes 300 km away were covered in ring- and
  square-shaped specks that never settled. Their grain is a quarter lower (high-pass sd 3.44 -> 2.65 levels, the
  part that flickers 2.5 -> 1.5) and reads as cloud shapes; the region is 4% brighter and the brightest band 5%
  less bright. An HQ photo of the same view: 4.39 -> 3.48. Clouds more than 5 degrees from the Sun, and moonlit
  clouds, are unchanged.
- **HQ Photo now converges on clouds; sunset horizon clouds lose their dot grid** (`issue_20261215_192512`). An HQ
  photo marched only one cloud ray per 2 x 2 to 4 x 4 pixels a frame and blended its frames with a short memory, so
  48 "settle frames" were 4 to 12 noisy rays a pixel: backlit clouds near a setting Sun came out as rings and squares,
  grainier than the window itself. Every photo frame now marches every pixel, and the frames are averaged with equal
  weight, so "HQ photo settle frames" is the number of rays in each pixel. Distant backlit clouds show their shapes
  instead of rings and blocks (some small clumps of grain remain). A photo takes about three times as long (about
  10 s instead of 3.4 s at 3840x2018 and 48 frames on an RTX 3070 Ti). In the window, a still zoomed view of bright
  sunlit cloud near the Sun shows far less of the grid of dots at the sparse sampling pitch, and its red-orange
  stipple is a little calmer (about 17% at the reported view); the grain that is left there is the lighting's own
  sampling noise and is not fixed yet.
- **Satellites killed by a nearby collision no longer snap to a new attitude** (`issue_20261215_200601`). A dead
  satellite now starts tumbling from the attitude it flew, with its solar arrays frozen where they were, and spins up
  over 30 s; formation mates the breakup damages start tumbling as the debris reaches them (3-10 s after the impact)
  instead of all at the impact. Rewinding past a satellite's death now also takes "(dead)" off its name in the follow
  bar and the selection panel.
- **Photo mode by day: clouds and sunlit ground no longer outshine the sky.** In a daylight photo the clouds were four
  times too bright and the sunlit ground about twice, so the blue sky came out a dark navy between blown-out clouds
  over a bright ground. Clouds, haze and the ground's skylight now share the sky's units, and the ground is lit as a
  matte surface is. A clear day's photo now shows a blue sky with clouds that keep their shading. The eye view is
  unchanged.
- **Photo mode high up: a photo once you have been above 30 km shows the Earth again.** After a climb past 30 km,
  photos taken between 25 and 30 km showed only a blue gradient, or a blue frame with a flat grey half-disc. The
  scene (ground, horizon, limb, clouds, cities) was never rendered, so the frame fell back to a plain sky model in
  every direction. The scene now renders at any height.

- **Night cloud tops near a city are lit by the city's skyglow above them.** Over a lit city at night the tops of
  thick clouds were near-black silhouettes against the glowing sky behind them: they took the city's light only from
  below, through the cloud. They now also take the glowing sky over them, the same glow the sky draws (tops over
  Tucson about 1.7-2x brighter, still darker than the bright horizon sky beside them). Dark sites, day and the photo
  mode's physical render are unchanged.
- **City-lit clouds seen from orbit are no longer a grid of squares, and cities no longer shine through overcast.**
  From orbit at night the cloud layer over lit land was a blocky grid of soft squares tens of km wide (the city-light
  map's texels); the light under the cloud is now read through a smooth filter, with the same brightness. And from
  ~40 km up, the far city lights were drawn on top of an overcast that hid them from lower down, so a city under
  cloud looked clear from 50 km and the cloud "appeared" on the way down.

- **The sky no longer slows to 15 fps after a photo-mode sequence.** A finished exposure now frees the ~800 MB of
  working images it held until the next one, and when video memory runs short (other apps on the GPU) the sky's
  own render targets are rebuilt in video memory once room returns. Before, the eye view could stay 4x slower after
  photo mode, whether it was open or closed. Closing photo mode now also hands back its video memory (the last
  frame is kept and shown again when it reopens). On GPUs that allow it, the driver may now also move video memory
  back after a short squeeze, and photo mode's images are the first to leave it. The eye view keeps its speed while
  the photo window stays open with the finished frame on screen.

- **Fewer stars at the end of nautical twilight, as observers see.** With the Sun 12 degrees down the naked eye now
  reaches about magnitude 5.1 at the zenith of a dark site instead of 5.7 (observers report 4.9): the eye's rods see
  the blue twilight sky as brighter than its V brightness says, and a keen eye's full dark adaptation lags the
  darkening sky. Night skies (dark sites, cities, moonlight) are unchanged.

- **Photo mode: smooth twilight skies, and no black corners on a wide twilight frame.** A twilight sky in a frame
  showed contour bands: the scene render now traces the air in fine steps for the frame it hands to the sensor. The
  auto stretch put a gradient sky's darker half under black, so a 14 mm twilight frame showed as a bright oval with
  black corners; a frame whose lower half is a gradient now sets black at its darkest percent instead of its median
  (star fields keep the sky at black as before). The twilight sky the naked-eye star limit, the Milky Way and the
  zodiacal light are judged against follows the finer render: up to 0.4 mag darker in nautical twilight, as measured.
- **Photo mode: distant city lights show as points of light.** A night landscape from Huntsville showed the towns
  on the horizon as a faint stepped band where the eye sees a field of lamps. Past a few hundred metres the
  exposure now takes the same lights the eye's sprites draw (from the night-lights map, behind the terrain where
  the terrain hides them, coloured by each place's mix of lamps, dimmed by the air) as point sources on the
  sensor, and the scene's render gives up the ground glitter they replace, so nothing is counted twice. Wide,
  bright "striped" streaks are not a drawing fault: they are Starmind's formations of ten satellites a few
  kilometres apart, each drawn as its own streak.
- **Photo mode: no red / teal split and no grain in night frames.** A deep-sky frame under a thin cloud (M31 from
  Huntsville in evening twilight) was split by a sharp edge into a dark-red and a teal half, with a coarse grain
  that a stack smeared into streaks along the rows. The haze layer in the scene's render was lit a second time by
  the sky's light, the reddened light of a Sun 12 degrees down, noisy pixel to pixel. By night the haze now takes no
  sky light in an exposure (the sensor's own sky background already holds it): the render's grain fell from 30 % to
  0.4 % of the sky's level, and the frame and its stack are clean.
- **Photo mode: twilight frames have a smooth sky.** A frame taken in twilight (the Sun 2 to 18 degrees down) showed
  green and magenta blotches and a fine grid across the sky: the haze and cloud light the scene render carries was
  too faint for the half-precision buffers it passes through. The render now lifts the Sun's light by the same gain
  as the night's, rising through twilight, so the sky comes out smooth.
- **Photo mode: a fixed stretch starts from levels that suit the frame.** The fixed black and white points stayed at
  whatever an earlier frame needed (a 600 s deep-sky frame's 32,000 electrons on a 1 s landscape frame: all black).
  When the exposure time, instrument or binning changes, the first frame sets them from its own sky; you adjust
  from there, and levels you set stay while the setup does.
- **Photo mode: the night sky has its real colours.** The sensor drew every part of the sky background (the natural
  sky, a city's skyglow, twilight, moonlight) in one white. Each now has its own spectrum: the natural sky's green,
  sodium and red airglow lines and its zodiacal light make it warm; a city's skyglow takes the place's mix of sodium
  and LED street lights (orange where sodium still dominates, near-neutral in LED-lit cities); moonlight and
  twilight are blue. Colour frames are shown with a daylight white balance that keeps the sky's colour instead of
  greying it out, filtered telescopes see the sky at the right brightness in each filter, and each exposure's
  limiting magnitude uses it. The rendered scene's colours (twilight, moonlit ground) are now taken in the Sun's
  colour rather than a white star's.
- **Twilight looks like real twilight.** The sky after sunset now follows measured twilight brightness (Patat et al. 2006) within half a magnitude from the end of civil twilight to astronomical night: it was up to 3 magnitudes too bright in photo mode and banded in a stretched frame, while the stars' sky model was too dark at dusk. Stars now come out on time: about magnitude 3.5 at the end of civil twilight and 5.3 at the end of nautical twilight at a dark site, where the Milky Way showed fully before. A bright sky (twilight, a city) uses the eye's daylight threshold, so city skies show a little more (Phoenix 3.4 -> 4.2). Rings of constant height in the twilight sky are gone. The three twilight settings were redefined and their saved values reset.
- **Fast-moving stars sit where they really are.** The star catalogue's right ascensions carried an error for stars with large proper motion (up to 16 arcseconds: Alpha Centauri, Epsilon Indi, 61 Cygni). 350 stars move by more than an arcsecond. Invisible to the eye, but it matters once you look through a telescope.
- **A head-on collision's dust now streams the same way as its debris** (`issue_20261211_185501`). When two
  satellites met head-on, the two lobes of the glowing dust were drawn almost at right angles to the line the pieces
  fly along. Both now run along the direction of the collision; slower collisions were off by a few degrees and are
  now exact too.
- **No more glowing band across storm towers at night** (`issue_20261211_174239`). Over a lit city, a bright yellow
  (or dim red-brown) stripe ran right round each anvil-reaching tower at the height where it meets its anvil, as if
  the city lit a cloud base there. The city's light now reaches only the anvil's overhang, which is open to the ground
  below; the tower's body stays dark.
- **The Sun's Fury no longer computes from scratch when brightness mitigation is on** (`issue_20261211_121804`). The
  shipped cascade is now used with either setting: a jump to Betelgeuse's explosion replays it in about 25 seconds
  where it used to compute for minutes.
- **Halos at night form around the Moon or Betelgeuse, not between them** (`issue_20261211_122049`). With both in
  the sky at similar brightness, the cirrus halo and corona were drawn around a point of empty sky halfway between
  the two. They now form around the brighter of the two.
- **The Trace window shows a Reflect mirror's brief flare** (`issue_20261211_182627`). When a mirror turns from one
  target to the next, its reflected Sun sweeps across the ground, and a place it crosses sees a flash of about half
  a second (the reported one reached magnitude -14 for 0.6 s). The trace sampled the pass every 1.8 s and stepped
  over it: its curve and PASS peak said 2.4 while the NOW tile said -14. The trace now adds rows around every such
  crossing, so the spike is on the curve and in the exported CSV.
- **Qianfan satellites now turn their solar array face-on to the Sun in every orbit.** The bus yaws about the vertical so the array's hinge stays square to the Sun (yaw steering); before, it stayed lined up with the direction of flight and the array could only follow the Sun within the orbit's plane, so in the near-polar shells it was often far off the Sun (43% of full power in the reported frame, under 2% in dawn-dusk planes). Seen from the ground the typical Qianfan is unchanged (under 0.1 mag in the median), but in twilight more of them pass brighter than magnitude 6 (at Rubin on June 21, 34 -> 55 above 10 deg at Sun -12; 73 -> 69 at Sun -25).
- Playing a cinematic no longer replaces your own look: stopping it, letting it finish, starting another, an export,
  or quitting while one plays puts back the clouds, photometry, rosters and render settings you had before it
  started. A stopped tour used to leave its shot's settings in place and saved (cloud coverage 0: "the clouds have
  disappeared").

## v1.2.7 — 2026-12-09

A model rendering release: satellites, stations, rockets and pads are drawn at the window's full resolution with 4x
anti-aliasing at every preset and render scale, with shadow maps, and are sorted against clouds and air by their real
depth. Daytime clouds from high orbit are white again, and the Milky Way washes out under lit Reflect beams as the
stars do.

### Changed

- **Models are drawn at full resolution with 4x anti-aliasing, whatever the render scale.** They no longer pass through the sky's render scale and temporal filter: panels, trusses and thin parts stay crisp and steady while you ride with a satellite or lower the render scale, and clouds and plumes no longer leave a low-resolution fringe round a model.
- **Models sit correctly in the air and cloud.** The haze in front of a distant pad or rocket comes from the sky's own air volume, and a cloud or plume covers only the part of a model that is behind it.
- **One shared environment probe lights every model in the scene** (reflections and ambient light), refreshed one face a frame. Less video memory, the same picture.
- Faster with models in view: the ISS filling the frame 17.3 -> 13.6 ms a frame, a Starship launch 18.6 -> 16.7 ms (RTX 3070 Ti, 1920x1009).

### Added

- **Model shadow maps** (Settings -> Photometry, `photometry.mesh_shadow_maps`, on by default). The Sun's shadows on the four largest models in view, and on the one you follow or have selected, come from shadow maps: trusses cast shadows, and neighbours shadow each other (a rocket and its tower, a docked capsule and the station). Shadow edges are softer than before on station close-ups; turning it off restores the built-in shadows.
- Performance tab: three more GPU buckets (environment probes, model scene, sharp reflections).

### Fixed

- **A nearby model no longer vanishes for single frames when its dark side faces you.** Riding with a Starmind
  satellite towards sunset, a cluster neighbour in front of the Sun dropped out on some frames and the Sun flashed
  through it.
- **Aliasing and shimmer on models** when the render scale is below 100% or the camera rides with a satellite.
- A model hidden behind a cloud or a ridge no longer blooms or glints through it.
- Daytime clouds seen from high orbit are white again, not blue-grey: the far cloud layer (drawn from a few hundred km up) is now seen through the air in front of it, as the nearer clouds are, and under a high Sun it is as thick as the clouds themselves (its "Far cloud layer density" setting now applies under a low Sun, where it stands in for the tops' shadows). Zooming out over a cloud deck no longer turns it bluer and dimmer where the far layer takes over.
- **The Milky Way washes out under lit Reflect beams as the stars do.** Near a lit site the band (and the zodiacal light, and the band's reflection in the sea) is gated by the same sky brightness that hides the faint stars, instead of a separate dimming that let it show through a beam column. Unchanged under a dark sky with no beams.
- With the Sun behind a model, the Sun's lens flare glow no longer shows round it in parts of the sky, which left a black rectangle in the glare. The Sun's glare and flare now fade with the share of its disc a model covers, so a Sun passing a panel's edge no longer blinks.

## v1.2.6 — 2026-12-07

A Starmind attitude release: the brightness-mitigated Starmind fly a Sun-tracking floor benchmarked with the
Satellite Light Statistics sweeps, their mirror film becomes the bus's nadir face, the Info window shows array power,
attitude joints can be limited relative to the Earth's limb, and statistics exports no longer overwrite each other.

### Changed

- **Brightness-mitigated Starmind fly a new array attitude.** With *Brightness mitigation (speculative)* on, the arrays follow the Sun but never tilt their cells below a floor above the satellite's horizon: 20° in the sun-synchronous planes, 45° in the 30° shells (was: tracking in the sun-synchronous planes, within 22° of flat in the 30° shells). Measured with the Satellite Light Statistics sweeps at Rubin Observatory, the mean number of Starminds brighter than mag 6 above 10° in full darkness falls from 4,201 to 43 at the equinox (8,341 to 236 on June 21) against the design as filed. The 22° rule lit the arrays' backs from below on the higher shells and showed more satellites in full darkness than plain Sun tracking; the floor keeps 92% (sun-synchronous) and 84% (30°) of the arrays' power, against 64% for the old rule.
- **The mitigated Starmind's mirror film is its nadir face.** Its bus is now built of panels, so no painted face sits hidden under the film (that face glinted in the Satellite Light Statistics counts, which do not model part occlusion).

### Added

- **Array power in the satellite Info window.** ORBIT → Power shows a modelled satellite's solar-array output now, as a share of facing the Sun (its attitude limits, the flare-mitigation tilt and the Earth's shadow included).
- **Attitude joints can be limited relative to the Earth's limb** (`"limit_ref": "limb"`): the clamp follows the limb's dip at each satellite's altitude.

### Fixed

- Satellite Light Statistics exports carry their cut in the file name (`_m6_e10_phys`), so exporting one sweep at several thresholds no longer overwrites the previous file.

## v1.2.5 — 2026-12-07

A feature and accuracy release introducing the GPU-backed Satellite Light Statistics profiling panel, horizon & limb
Rayleigh reddening on satellite flares, exact limb-darkened solar-disc photometry for ultra-sharp Reflect Orbital
mirrors, continuous cloud evolution during timelapses, an explicit MIT license for the project's source code with a
refreshed app icon, and a full wiki refresh.

### Added

- **Satellite Light Statistics profiling panel.** Accessible from a new Hubble-style satellite icon on the bottom-right HUD bar (`TimeSatStatsBtn`, `winId = 15`), backed by a zero-idle-cost GPU compute variant of `sat_orbit.comp` (`-DSAT_STATS` → `sat_orbit_stats.comp.spv`). Supports instant re-slicing across **Physical V** vs **Sky-Gated** brightness, elevation cutoffs (`>0°`, `>10°`, `>20°`, `>30°`), and 0.5-mag thresholds (`≤0`..`≤10` presets + steppers); per-constellation and per-category tables with click-to-highlight and A/B **Pin Baseline** deltas; **Integrated Diffuse Sky Brightening** (NSB % over 22.0 mag/arcsec², Δmag/arcsec², μcd/m², plus unresolved `mag ≥ 6` fog); **Survey & Astrophotography Trail Rate** (expected trails/exposure and contamination probability across Rubin/LSST, Wide-field Astro, Deep-sky Scope, and All-sky Camera presets); **Over Time** curves with Civil/Nautical/Astronomical twilight shading, Solar-Elevation X-axis toggle, live rolling tape, and fast headless GPU sweeps (**Night**, **24h**, and **June vs. December Solstice** comparison); **Distribution** CDF/Histogram and 3-zone elevation breakdown; and self-describing **CSV** and **JSON** exports into `user_data/exports/`.
- **Horizon & limb Rayleigh reddening on satellite points and flares.** `sat_flare.comp` now tints non-highlighted
  satellites along the observer→satellite line of sight using its curved-Earth molecular column (`atmRayleighTint` in
  `atmosphere.glsl`, matching `common.glsl`'s Rayleigh optical depths and scaling with the Extinction slider). Overhead
  and deep-space satellites stay neutral white while low-elevation and Earth-limb flares shift smoothly through warm
  yellow to amber-orange across point sprites, bloom coronas, and diffraction glares — matching the reddened Reflect
  Orbital beams.
- **MIT source license & refreshed app icon.** Added `LICENSE.md` releasing SAT LIGHT SIM's own source code under the
  MIT License (while third-party assets and adapted shaders retain their notices in `THIRD_PARTY_NOTICES.txt`), updated
  `assets/icon.png` and `resources/windows/app.ico`, and added `tools/make_app_ico.py` to regenerate the multi-size
  Windows icon.

### Fixed

- **Continuous cloud evolution during timelapses.** `SatelliteSim::recordWeatherEvolution` previously held the weather
  cube frozen for `weather_tick_s` (`10 s` of sim time, or `37.5 s` with storms off) at `1x`, `10x`, and `1 min/s`
  before re-baking a full 2048 face across 4 row slices, causing clouds near the coverage threshold to pop, thin out,
  or reshape in chunky 10-second steps. From ground and low-altitude viewpoints where the visible cap fits in small
  `weatherViewRect` patches (~8–15% of a face), all visible patches now re-bake together continuously (`~0.15 s`
  sim-time cadence — every frame at `10x` and faster, ~0.32 ms GPU, and every ~9 frames at `1x`), with background full
  faces still sliced at `4× due` and orbital views keeping their existing cadence. Also fixed reverse-time visible-rect
  lag tracking (`REV 10x`, etc.) where `std::max(cv2WxRectT, cv2WxBakedT)` previously pinned lag to the older full-face
  timestamp.
- **Reflect Orbital off-axis mirror flare tail.** Switched the `"mirror"` material preset from GGX to Beckmann with an
  exact limb-darkened solar-disc convolution for ultra-sharp Beckmann mirrors (`α < 0.00158`) across CPU photometry,
  GPU photometry, and mesh parity checks, eliminating the unphysical GGX `1/θ⁴` tail that kept 55 m reflectors flaring
  around mag `−5` tens of kilometers outside their target spot. Added a realistic `0.8%` diffuse scatter floor to
  Reflect Orbital's aluminized film so mirrors drop cleanly past the real elliptical solar-disc footprint to a normal
  naked-eye sunlit spacecraft (`~mag +0.4` overhead to `+2.1` at `30°` elevation) outside the beam.

## v1.2.4 — 2026-12-06

A patch focused on Reflect Orbital lighting accuracy (orbits, targeting, linear cloud/terrain/ocean shadows, smooth
volumetric air columns, and skyglow attenuation), night & dark-adaptation auto-exposure with quick View popup controls,
and fixes for sudden bright cloud flashes, hillside city-light streaks, adjacent reflector sites, and video freeze sync.

### Added

- **Auto-exposure controls in the bottom-right View popup.** Right below the Exposure slider, the View popup now
  includes an **Auto exposure** toggle (showing the live metered EV in parentheses while active, and remembering your
  last strength when toggled off and back on) and an **Auto target** slider (`0.20–0.60`, default `0.40`, with Reset)
  when enabled.

### Changed

- **Reflect Orbital beams refined against published specs.** Reflect Orbital shells now fly at 600–625 km dawn–dusk
  SSO (`±18°` RAAN spread covering ~2 h post-sunset / pre-sunrise) with 90% mirror reflectivity (yielding the published
  ~5.6–5.9 km nadir beam spot). Beams pick up clear-air atmospheric extinction, warm Rayleigh reddening at lower
  elevations, upper-air cone narrowing, a flatter limb-darkened solar disk profile (with true `1/sin(elevation)` ground
  ellipses on uncovered sites too), non-linear night-to-day brightness compression (so single mirrors read clearly above
  moonlight while 100+ mirrors stay below noon daylight), and summed skyglow suppression in `beamGlowDome`. Targeting
  prioritizes overhead, dusk/dawn utility solar parks by capacity above 20° elevation (defaults updated: min elevation
  10° → 20°, lock window 90 → 45 s, mirror max slew rate 0.001 → 0.75°/s, slider up to 3.0°/s), and idle mirrors park
  edge-on to the Sun instead of pre-aiming at a night site.
- **Linear Reflect cloud, terrain, ocean, and upper-air beam lighting (`issue_20261206_150644`, `issue_20261206_205648`,
  `issue_20261206_214435`).** Beam display compression now scales once per reflector site against its unshadowed
  irradiance instead of compressing shadowed samples, keeping cloud shadows and beam-spot edges strictly linear across
  clouds, terrain, sea, and `15.5–60 km` upper-air shafts. Cloud beam lighting uses a finer `600 m` near-shadow handoff
  backed by full-column optical depth (eliminating bright, splotchy cloud undersides), adds subtle beam-lit Rayleigh air
  fill and ground bounce, upgrades the beam shaft volume to `320×180×64` with true 3D reprojection depth so distant
  columns glide smoothly as you move, culls below-horizon sites from the active volume slots, adds Beckmann wave glitter
  on ocean water under beams, and shades terrain albedo and slope normals on uncovered ground spots.
- **Night beam stop-down and dark-adaptation auto-exposure (`issue_20261206_205648`, `issue_20261206_215137`).** Auto
  exposure (renamed from "Auto exposure (day)" to "Auto exposure" in Settings → Photometry) now stops down at night near
  active reflector sites so bright beam-lit cloud tops hold their detail under AgX instead of clipping to pure white,
  and gently adapts upward (up to `+1.5 EV`) in very dark twilight and night skies (below `40–100 km`, when no bright
  satellite or clipping is present), lifting twilight sky, airglow, skyglow, Milky Way, and stars cohesively through
  global exposure.

### Fixed

- **Jumping vertical void cutting through constellations above reflector sites (`issue_20261206_221629`).** Moving
  around a reflector site from high altitude (`43–59 km`) could carve a `22.5°`-wide empty vertical chasm through
  overhead constellations such as Starmind. `beamGlowDome` now splits each beam's skyglow linearly across adjacent
  azimuth sectors instead of jumping between discrete `22.5°` buckets, fades tropospheric beam scatter out over
  `10–25 km` observer altitude with horizon-hugging elevation falloff, and no longer double-counts `skyGateGrid` on
  satellites — keeping stratospheric/orbital constellations unbroken while still attenuating stars inside ground-level
  blue beam corridors.
- **Sudden bright white/golden cloud flashes across the sky (`issue_20261124_190819`, `issue_20261206_120756`,
  `issue_20261206_151438`, `issue_20261206_160320`).** At night or twilight — whether stargazing still, scrubbing time,
  or viewing Earth from orbit — clouds anywhere on the globe could flash pure white or golden-orange for a frame (or
  freeze in place with dark `7×7` blocks while stationary). The beam light volume's `bvInBox()` bounds check did not
  skip empty site slots (`o.w == 0`, zeroed axes), so whenever a lower Reflect Orbital slot vacated on an odd gather
  frame while a higher slot stayed occupied, every cloud sample on Earth matched the vacated slot's stale center texel
  and divided by a zero direction vector. Empty slots are now skipped in `bvInBox()`, slot handovers bake all z-blocks
  of the gather volume in one frame, direction normalization is guarded against zero vectors, and `cloud_v2_resolve.comp`
  sanitizes non-finite samples and releases single-frame spikes immediately.
- **City light vertical streaks on hillsides and ridge-silhouette sprite strobing (`issue_20261203_193906`).** Looking
  across mountain ridges at night (Changwon from 304 m, Medium/Low true-surface raster terrain), hillside city glitter
  stretched into 14–16 px vertical "icicles" (from the coarse 2-texel DEM normal averaging opposite ridge slopes toward
  flat plus unprojected cube-face anisotropy near cube corners) and city sprites behind ridges strobed every frame as
  the TAA-jittered raster depth shifted half-res silhouettes. The ground footprint is now capped by the rendered
  terrain's screen-space quad step and projected into cube-face coordinates, `scene_depth.comp` holds static terrain
  depth while the camera is still in true-surface raster modes, and `sky_taa.comp` converges silhouette depth to the
  sample closest to each pixel's centre. Severe flicker pixels over the reported Changwon crop: 1,092 -> 5 (218x drop);
  vertical streaks eliminated without regressing Lille grazing-angle stability.
- **No beam light on the ground at some reflector sites (`issue_20261203_192945`).** Where reflector sites sit close
  together (the Mojave's solar parks, 10-200 km apart), the ground under one site's beams could stay dark while a
  neighbour's was lit, depending on which site the app had picked up first. Each busy site's light covers 200 km
  around it, and a spot inside two sites' areas read only the first site's light. It now adds up every site's light
  there, on the ground, the sea and the clouds alike.
- **A video recording that never finished after the app froze for a moment.** A freeze of over a second while
  recording (taking an issue-report shot with many issues in the bin is one) cost the video that time but not the
  sound, so the sound ran seconds ahead for the rest of the recording and the file took minutes to finish writing,
  or never finished. The video now keeps the sound's clock through a freeze, and the file finishes in a fraction
  of a second.

## v1.2.3 — 2026-12-03

A patch with place look-up on the bottom bar, the lobe explorer, real-time part occlusion (on for Starmind by
default), Starmind in clusters of 10, Reflect Orbital in dawn and dusk bands, wispy old launch trails, and fixes to
flickering city lights, horizon clouds from orbit and jumping satellite glares.

### Added

- **Look up a place, and see where you are.** The bottom bar has a magnifier left of the latitude: click it,
  type a city, a reflector site or a launch site in the panel that opens and press Enter (or the arrow) to go there,
  200 m above the ground; clicking away cancels. Case, accents
  and punctuation don't matter ("sao paulo", "new york"), the bigger city wins ("Paris"), and "Paris, Texas" or
  "Portland, OR" narrows it; an unknown name reads "Not found". Left of the field, below 100 km, the bar names the
  nearest city, reflector site or launch site and how far it is ("Lille 3 km"). City names: GeoNames (CC BY 4.0),
  about 25,700 places of 20,000 people or more.
- **Lobe explorer.** The Info window's new "Lobes" button opens a window for the selected satellite: a map of how
  bright it looks from every direction around it, for its Sun, earthshine and pose right now, beside the list of its
  lobes. Colour the map by lobe or by magnitude; point at it to read the brightness and which lobes it comes from;
  point at a lobe to see its light alone. The map shows the Sun, your direction, the Earth's disc and each lobe's
  glint. A new demonstrator, "Demo: boxes with wings" (Demonstrators roster), is a box with two Sun-tracking wings to
  learn it on.
  The window also shows the satellite in 3D coloured by lobe (click the map to look from there), can turn on part
  occlusion for itself and show how much it takes away ("Shadowing"), marks the night side of the Earth, where
  observers see the satellite against a dark sky, and draws your path across the map over the pass.

### Changed

- **The interface follows Windows' display scaling.** On a 4K (or any high-DPI) screen the UI is drawn at Text
  scale times the monitor's display scaling, so at 150% it is half as big again and stays the same size on screen
  when the window moves to a monitor with another setting. Text scale now goes up to 4x (it stopped at 2x).
- **The skyglow slider says what it is.** Settings → Photometry → Sky dimming's "Skyglow (Light Pollution), x
  calibrated" (was "Skyglow (x calibrated)"), so searching Settings for "light pollution" finds it.
- **The Reflect beam sound has its own volume.** Settings → Sound → Ambience mix (advanced) has a "Reflect beams"
  slider for the beam glare chord and the beam-site hum, which used to share the "Space" slider. Its default is the
  old Space default, so the mix sounds the same until you move it; 0 silences the beams.
- **Starmind flies in clusters of 10.** SpaceX describes each Starmind cluster as "10-ish satellites", so the
  formation rings now hold 10 satellites instead of 8, and each Starship launches one full ring. The constellation
  is still counted in satellites: 996,780 satellites in 99,678 clusters, against the 1,000,000 cap.
- **Satellite part occlusion runs in real time, and is on for Starmind.** Parts of a modelled satellite shadow
  and hide each other, so Starmind's mitigation panels now shade its own flares. Part occlusion (Settings →
  Photometry, and the View popup) is now Off, Starmind or All; the default is Starmind. It moved into passes of its
  own with shadowing worked out ahead of time per model (cached in `model_bake_cache.bin`). On an RTX 3070 Ti
  (Medium), turning it on for the main roster with stations in view used to cost about 60 ms a frame and now costs
  under 1 ms; on the ten-million-satellite benchmark roster it costs under 2 ms instead of 41-52 ms, and that roster
  is about 30 ms faster with it off too.

- **Reflect Orbital flies two sun-synchronous bands, like Starmind.** Its 5,000 mirrors were one ring in the dusk
  plane. They now form the same X as Starmind's sun-synchronous satellites: 2,500 in the dusk band and 2,500 in the
  dawn band, in 5 shells between 490 and 510 km, each plane's node spread up to 10 deg off the terminator.

- **Old launch trails dissolve into wispy high-altitude cloud (`issue_20261201_195523`).** Exhaust a few minutes old
  above ~40 km was drawn as a few huge separate ovals, some with bright diagonal needle cores and rim sprites that
  turned with the camera. It now spreads into a continuous, wind-sheared sheet of thin ice cloud (and a soft upper
  veil from the vacuum bell) that looks the same from the ground, beside it and from above, and evolves without
  popping or stacking into bands as you move (`issue_20261202_002804`). The young plume, the jellyfish and the
  staging billow are unchanged. It is cheaper too: up to ~5 ms of GPU
  saved on the report's busiest views. `launches.plume_shell` false brings back the old Gaussians.

- **Wildfires and their smoke are off by default (`issue_20261201_201332`).** The smoke's path into the cloud layer
  cost up to a third of the cloud march where a fire burned (shot 1: GPU 29.4 -> 20.4 ms at 1600x900) and cut dark
  blocky holes in the clouds. They stay off until the plume rework. The setting was renamed (`clouds_v2.wildfire_rate`),
  so a saved "on" from an older version also reads as off once; Weather > Controls > Wildfires turns them back on.
- **The opening starts 350 m up (`issue_20261201_203017`).** It started on the ground, where the forest birds drowned
  out the music and the camera felt glued down. At ~295 m above the delta the birds are silent and the train is framed
  as before.

### Fixed

- **Distant city lights flickering on the ground (`issue_20261202_183246`, `issue_20261202_183434`).** Seen at a low,
  grazing angle (a city from a few hundred metres up, worst through a zoomed lens), whole roads and the city's glitter
  flashed from frame to frame even with time paused. The ground's street lights, major roads and glitter were blurred
  for a pixel's width across the view but not for its much longer reach along it, so each light was a sliver thinner
  than a pixel that the frame-to-frame jitter hit or missed. They are now blurred by the pixel's true footprint in
  each direction. Flickering pixels over the reported Lille view: 1.8% -> 0.04%. Far lights near the horizon read as
  a softer glow with fewer, taller points than before; views from 3 km and 30 km are unchanged.
- **Typing a longitude far from the current one no longer tilts the view.** A big jump in longitude (the typed
  field, the new Look up) left the camera banked by up to ~100 degrees; the view now stays level.
- **The horizon from orbit: banded, blocky clouds and a stepped edge (`issue_20261201_202332`,
  `issue_20261201_201332` shot 2).** Seen from orbit, the clouds near the horizon showed thin horizontal bands and
  coarse blocks, sometimes a doubled horizon, and the Earth's edge was drawn in rectangular steps with bright
  hairlines and bands through a zoomed lens. The clouds now blend smoothly into the far horizon and the atmosphere's
  edge is smooth at every zoom. Views from orbit are also 15-21% faster on the GPU.
- **Satellite flare glares jumping around (`issue_20261201_184001`).** A distant satellite's starburst sometimes
  jumped to a corner of the screen or into empty sky, a rounding error in where its glare was centred. In dense
  clusters flares also dropped out or swapped from frame to frame because only 64 glints fit in a frame; 512 fit now.
- **Banded rain and cloud light over launch pads (`issue_20261201_194841`).** Launch pads no longer light the clouds,
  fog and rain around them at night. That light drew concentric bands in the rain over the Gulf pads and grey blotches
  on the low cloud that swam in motion. The pads keep their floodlights, beacons and lit apron, and a burning engine
  still lights the clouds.
- **Far city lights blinking with time paused (`issue_20261201_195336`).** On Low and Medium the distant lights along
  the horizon switched on and off from frame to frame, because their test against the ground used a depth that
  shifted slightly every frame. They now hold steady; lights behind a ridge stay hidden.

## v1.2.2 — 2026-12-01

A patch with a faster renderer on every preset and about half the video memory, mirrors that reflect the real sky,
roster sets with demonstrator satellites and orbit lines, and fixes to Starmind and sun-synchronous orbits. It also
carries v1.2.1's macOS fix and faster Planetarium, which shipped from a separate branch.

### Added

- **Roster sets.** Settings > Constellations has a Roster row: Real sky, Demonstrators, Mirror disk 2M and Benchmark
  10M. Picking one swaps the whole roster without a restart (about a tenth of a second for the demonstrators, under
  three seconds for ten million satellites). Sets that are not flown cost nothing. The Sun's Fury keeps its
  precomputed history in the real sky and is computed live in the other sets, so exploding a demonstrator works.
- **Demonstrator satellites.** Six bare shapes that each show one part of the lighting model: a flat mirror with a
  dark back, the same mirror held at 45 degrees so its reflection lands straight below, a white plate edge-on to the
  Sun that only the Earth lights, a satellite with two mirrors whose reflections land at two places on the ground, a
  matte sphere and a polished sphere. The demonstrator set also flies two sun-synchronous bands of matte spheres, one
  at the dusk node and one at the dawn node.
- **Orbit lines.** Each constellation has an Orbit toggle that draws a line along every one of its orbital planes,
  and the Lines row adds the terminator and the equator. A sun-synchronous entry with its lines on shows how many
  degrees its plane is off the terminator right now.
- **Starmind brightness mitigation (speculative).** Settings > Constellations > Orbital data centers has a new
  switch, off by default. SpaceX has announced no brightness mitigation for Starmind, so this applies Starlink's
  published measures: a black bus with mirror film underneath and dark array backs. The 30-degree shells also keep
  their arrays within 22 degrees of flat, as Starlink does. The sun-synchronous satellites keep their arrays facing
  the Sun, because holding them flat in a dawn-dusk orbit would cost most of their power.

  Predicted brightness in twilight and at night, satellites at least 20 degrees up:

  | | As published | Mitigated |
  |---|---|---|
  | 30-degree shells (median) | magnitude 3.3 | magnitude 8.0, about as faint as a mitigated Starlink |
  | Sun-synchronous, 565 km (median) | magnitude 3.4 | magnitude 8.0 |

  The sun-synchronous satellites are still bright in about a quarter of sightings, at magnitude 1.5 to 3.5. Those
  are the times their huge Sun-facing arrays face the observer. Only turning the arrays away from the Sun for much
  of the orbit would prevent it.

### Performance

- **A faster renderer on every preset.** Much of the rendering backend was rebuilt, and the image is the same or
  nearly so. Frame times at 1600x900 on an RTX 3070 Ti:

  | View | v1.2.0 | v1.2.2 |
  |---|---|---|
  | Low, over the Alps by day | 13.5 ms | 5.1 ms |
  | Low, a city at night | 9.8 ms | 5.8 ms |
  | Low, a storm over the ocean | 12.2 ms | 5.6 ms |
  | Low, from orbit (420 km) | 9.8 ms | 6.0 ms |
  | Medium, over the Alps by day | 12.3 ms | 7.5 ms |
  | High, over the Alps by day | 18.1 ms | 11.1 ms |

  The sky is now drawn in separate passes for open sky, sea, land and mixed areas, so each runs only the code it
  needs, and the shaders are about a quarter smaller. Below 30 km a rasterized terrain mesh gives the terrain its
  starting point (Medium and High take the surface straight from it; Ultra still marches it in full), and the air in
  front of the scene comes from a smaller, hardware-filtered table.
- **The Low preset was rebalanced.** It keeps every effect on (volumetric clouds, detailed terrain and shadows, waves,
  aurora, beams, fog, god rays) with fewer cloud steps, and fades terrain out at 400 km and clouds at 160 km (was
  600 km and 200 km).
- **About half the video memory, and faster loading.** The Earth, city and planet textures ship block-compressed,
  GPU memory is sub-allocated, and large buffers are only created when a feature that needs them is on. At start-up
  the app takes about 1.3 GB of video memory on Low and 1.4 GB on High, down from about 2.3-2.9 GB. Textures load in
  about half the time, and baked satellite models are cached on disk between launches.

### Fixes

- **Clouds from low orbit match what mirrors show.** From orbit a mirror showed sharper clouds than the view itself:
  mirrors draw the detailed full-resolution far cloud layer, while the view drew the softer volumetric clouds until
  600 km. The far layer now fades in from 200 km and is complete at 600 km, so the view looks like the reflection.
  Thunderstorm towers and anvils stay volumetric at every height. At 1500 km a frame is about 7 ms faster than before.
  The far cloud layer is now lit the same way as the volumetric clouds (the same sunlight and sky, droplet scattering
  and sunset colours), so climbing from the ground to orbit blends from one to the other without a visible change,
  cirrus included. Its seven Settings sliders now have a visible effect, and their defaults were fitted to the
  volumetric clouds. The far layer no longer draws over satellite models either (from close up it put a dark band
  across a mirror).
- **Mirrors reflect the real sky.** Sharp mirrors such as Reflect Orbital's now reflect the same sky the view draws:
  the full atmosphere with its twilight colours, the volumetric clouds, the beams with their ground spots, lit clouds
  and light shafts, rocket plumes and wildfire smoke, sharp stars, the Milky Way as the view shows it, and city lights
  down to the street instead of blocky yellow patches from the night map. Planetarium now draws those detailed city
  lights too, from orbit down to street level.
- **Glare on 3D models.** Sunlit solar arrays (such as Starmind AI1's) and Reflect Orbital mirrors now carry one lens
  flare centred on their bright part, without starbursts along the edges and without the model hiding its own glare
  up close. The Model glare slider (`photometry.model_glare`) sets its strength. A mirror reflects a sharp solar disc
  instead of a broad wash, so the stars and the Earth's limb stay crisp in it. Grey and Earth-lit satellites no longer
  grow white bloom balls beside the model or brighten suddenly when you zoom out.
- **Satellites in twilight now look like stars of the same brightness.** A Starmind formation of combined magnitude
  3.9 drew much brighter than the magnitude-3.7 star Fulu beside it after sunset. Satellites now fade against the
  twilight, moonlit and city sky exactly as the stars do: the twilight dimming and the naked-eye limit in each
  direction. Close formations count as one point of their combined light, and a crescent Moon dims satellites by its
  actual light instead of its lit fraction (a 22% Moon took 1.6 magnitudes off satellites and almost none off stars).
  Expect noticeably fewer faint satellites in early twilight; daytime flares and dark-sky nights are unchanged.
- **Starmind clusters stay evenly spaced.** Each Starmind cluster sits a little above or below its shell, and that
  offset used to change its orbital period too. Over the years before 2036 the clusters drifted out of their slots,
  so a plane's clusters bunched up at random, some within a few hundred metres of each other. Clusters now keep
  their shell's period, as station-kept satellites do, and the even spacing holds at every date. The random scatter
  in their positions along the orbit is also smaller, at 5% of the gap instead of 25%.
- **Sun-synchronous orbits follow the mean Sun.** Their local time used to be off by up to 16 minutes, depending on
  the date you started the sim. They now keep a fixed mean local time, as real sun-synchronous orbits do.
- **Starmind AI1 updated to SpaceX's revised figures.** The wingspan is now 75 m instead of 70 m, the radiators are
  30 m tall instead of 20 m, and the mass is 3 t instead of 2.5 t. Eight still fit in a Starship.
- **Reflect beams no longer show bands.** The light shafts of the Reflect beams were crossed by soft bands at
  fixed distances from the eye that slid along as you moved, most visible looking down on a beam from high up.
  The shafts now build up smoothly toward the ground. No change in frame time.

## v1.2.1 — 2026-11-28

A hotfix for macOS: v1.2.0 could not start on some Macs. Planetarium is also faster on weak GPUs.

### Fixes

- **macOS: v1.2.0 could stop at the loading screen** (seen on a 2015 MacBook Pro's AMD GPU: "clouds v2: failed to create pipeline
  shaders/cloud_v2_resolve.comp.spv"). The cloud resolve pass asked for 35 KB of workgroup memory, more than
  Metal's 32 KB, so it failed to compile under MoltenVK, in every quality preset including Potato. It now uses
  28 KB and produces the same image.

### Performance

- **Planetarium is up to ~17% faster on weak GPUs.** Its sky takes at most 6 steps through the atmosphere instead of 10
  (the lowest part of the sky and the Earth's limb from orbit took the most). On a 2015 MacBook Pro: 16.5 → 19.3 FPS
  on the ground at night. The sky looks the same to within a few levels; the near-zenith banding fix stays.

## v1.2.0 — 2026-11-26

The biggest update yet. The constellations now have a life cycle: rockets launch them, trains of new satellites
climb to their slots, crews and cargo fly to the stations, old satellites re-enter, and from the late 2010s to
2036 the sky fills up launch by launch. A scripted solar superstorm in July 2037 can set off a Kessler cascade.
Around them: a new weather system with storms, hurricanes, tornadoes, haboobs and wildfires; a night sky with the
real stars, resolved planets, comets, meteor showers and a supernova; a living Earth from the ground to orbit;
satellites you can fly up to and inspect as real 3D models; and a sim clock that runs on real UTC. Accepted photometric error is listed in
`data/benchmarks/KNOWN_RESIDUALS.md`; the full reference is the project wiki (`wiki/`).

### Highlights

The short version of everything below:

- **Launches.** Rockets keep the constellations flying: Falcon 9, Starship, New Glenn, Vulcan, Ariane 6, the
  Long March family, H3 and more, as 3D models on their real pads, flown in full from lift-off through staging,
  deployment, the satellites' climb to their slots and the boosters' landings, with physically lit exhaust,
  billowing staging clouds and launch-made noctilucent clouds. Every launch has milestones you can skip between.
- **Crew and cargo.** Crews rotate to every station twice a year (Crew Dragon, Shenzhou, Soyuz, Gaganyaan) and
  cargo ships resupply them, docking included.
- **The deployment era.** From 2019 to 2036 the sky fills up launch by launch: go back in time and only the
  satellites launched by then are up.
- **The Sun's Fury.** A scripted Carrington-class solar storm on 15 July 2037 brings aurora to the mid-latitudes,
  kills a share of the satellites, takes nineteen in twenty Reflect Orbital mirrors out of control, and can set off a
  Kessler cascade of collisions and debris. The default cascade ships precomputed, so you can jump straight to it.
- **Clouds, rebuilt.** One volumetric cloud field from the ground to orbit, from cumulus with billowing sides to
  stratus decks, cirrus and lenticular clouds on the mountains, lit with physical multiple scattering and the real
  droplet phase function, by the Sun, the Moon, city light, lightning, aurora and the reflector beams.
- **Weather.** Storms as objects with a life (cells, supercells, squall lines), hurricanes with a real eye and
  eyewall that rotate, tornadoes and waterspouts, haboobs, wildfires with smoke; rain, snow, sleet and diamond dust;
  lightning and thunder that lights the clouds and the ground; rainbows and ray-traced ice halos; a Weather window.
- **The night sky.** The real stars (about 62,000), resolved planets (Saturn's rings, Jupiter's moons), comets,
  meteor showers at their real rates, the Moon's real surface, Betelgeuse going supernova on 25 December 2037, a
  physical light-pollution model, refraction, mirages and seeing; a Sky events window with one Watch per event.
- **Real time, real eclipses.** The sim clock is real UTC: eclipses happen when and where they really do, from the
  total lunar eclipse of 31 January 2037 to the total solar eclipse over Australia on 13 July 2037, with eclipse
  glasses.
- **A living Earth.** True 3D terrain with erosion detail, snow and rock; a sea with seamless waves, surf and real
  reflections; procedural cities with streets, lamps and regional styles; farmland and solar parks.
- **Satellites as real 3D models**, with physically computed brightness validated against observation campaigns;
  398 real geostationary satellites by name; SpaceX Starmind orbital data centers.
- **Reflect Orbital beams light the world:** every beam lights the ground, the sea, the clouds and the air with its
  own cloud shadows; Missions > Reflectors lists every lit site with a Watch.
- **Controls and UI.** FPS mouse look (Tab), fly where you look, roll in space; a playable opening; Missions, Sky
  events and Weather windows; Settings search; first-run hints; UI themes.
- **Capture.** Video recording to MP4 with sound, cinematics with a camera-path editor, HQ photos, bookmarks with
  ten defaults, and in-app issue reports.
- **Sound.** Location-aware ambient sound in the music's key, lightning cracks and booms, launches that sound like
  launches, and new music.
- **Performance.** Two frames in flight, temporal anti-aliasing and upscaling, an aerial-perspective volume, a
  rebuilt cloud march that is much faster from orbit and in storms, and the light Potato and Planetarium presets.
- **Platforms.** Windows, Linux and macOS (one universal arm64 + x86_64 build) from the same release workflow.

### Launches and rockets

- **Launches keep the constellations flying.** Each orbital plane is refreshed once per design life: a rocket
  lifts off from a pad the plane passes over (real launch sites, plus a few fictional offshore
  platforms for the busiest years), deploys a train of satellites low, the train climbs over
  weeks to its slots, and the satellites it replaces deorbit and re-enter as fireballs. Everything is a function
  of sim time, so time warp, reverse playback and bookmarks show the same launches.
- **Real vehicles and pads.** Falcon 9, Starship (including Starbase Louisiana's ten pads), New Glenn, Vulcan,
  Ariane 6, Long March 2F / 5B / 6A / 7 / 8A / 12, Zhuque-3, Tianlong-3, Pallas-1, Soyuz-2, LVM3 / HLVM3 and H3, each with its own 3D model
  (ogive noses, fins and flaps, Starship's tiled heat shield, every engine bell), from the launch sites they fly
  from. Pads are drawn on the ground: graded concrete, flame trenches, catch towers and service structures, tank
  farms, landing zones, floodlights and beacons at night, with no city grid around them.
- **Full flights.** Staging, max-Q, fairing halves that tumble away, payload stacks released one by one (Starship
  releases its satellites through its payload door), satellites that unfold their arrays and radiators after
  release, and raising trains flying "open book" (bright, as real fresh trains are). Every upper stage deorbits.
- **Recovery.** Boosters fly back to their pad or landing zone, land on droneships (A Shortfall of Gravitas, Just
  Read the Instructions, Of Course I Still Love You, Jacklyn) that then steam home, or are caught by the tower.
  Starship's ship re-enters as an eight-minute plasma glow, belly-flops, flips and is caught by a tower.
- **Exhaust and light.** Trails that billow, twist in the winds aloft and spread at twilight into huge sunlit
  bells high above a dark ground; steam and exhaust clouds rolling off the pad at lift-off; dust or spray at
  landing; engine-sized flames; fuel-dump spirals. At night the engines light the clouds, haze, exhaust, sea and
  ground around them. The rockets' roar arrives at the speed of sound.
- **A rocket's light is shaped by the clouds it shines through.** At night a burning stage, a pad's floodlights
  and a wildfire's glow light the clouds through the cloud around them, the way lightning does: the lobes turned
  to the flame are lit, the ones behind them and the hollows between stay dark, a rocket under a thick deck no
  longer lights the tops above it as if nothing were between, and a rocket inside a deck glows through it like a
  lantern. The light follows the rocket smoothly as it climbs.
- **Billowing staging clouds.** A rocket's staging cloud is a dense, compact billow drawn as a volume with the same
  cauliflower lobes as the cumulus clouds, each lobe lit and shaded through its own mass (white where sunlit, gold
  where the light is reddened); seen toward a twilight Sun its thin edges show pastel iridescence.
- **Rocket exhaust ice scatters light physically.** Plumes use Mie optics for ice particles whose size follows height
  and density: the high exhaust's tiny ice glows blue, the dense young cloud is whiter, and the low trail's larger ice
  is unchanged. Setting `launches.plume_mie` (on).
- **Staging clouds keep their detail from every angle.** Circling a hot-staging cloud no longer swaps its lobed volume
  for the smooth fallback as the view turns, up to four staging clouds show the detail at once, and a cloud that gains
  or loses it cross-fades. Its outline bulges like a cumulus instead of ending in a clean circle.
- **More of the distant plumes are drawn.** With several launches in view, far plumes that cover only a few pixels no
  longer crowd each other out; near a large plume the drawing and its cost are unchanged.
- **Noctilucent clouds, natural and launch-made.** Ice forms at 83 km wherever the air is colder than the frost point
  of its water vapour: the natural polar summer clouds, plus every launch's exhaust water, carried toward the summer
  pole over days. Near the launch sites the air is too warm, so the clouds appear downwind: north of the Gulf pads in
  July, over Antarctica in November. Old high trails flatten into thin sheets. Setting `launches.nlc` (on).
- **Smooth exhaust at the engines.** A rocket's fresh exhaust flows continuously out of its engines instead of
  arriving in puffs every second or so, no exhaust glow wraps the hull above the engines at night, and a plume that
  comes into view after a jump fades in instead of appearing at once.
- **Starship vents the whole time it is in orbit.** From the ground at twilight a sunlit Starship drags a fan of
  ice opening from the ship, through its satellite deployment until its deorbit burn, as in photos of real
  deployments. Its density has a slider: Settings > Launches, "Starship orbital vent (x)".
- **A Starship's satellites spread out ahead of it.** The train drifts ahead of the ship and its gaps grow with
  time, so an hour or more after deployment it is an evenly spaced string of separate dots leading the venting ship,
  instead of one blob.
- **Selectable rockets and fireballs.** Rocket stages, a ship coming home and every re-entry fireball can be
  selected, tracked and followed (Go to rides a rocket through staging, deployment and re-entry).
- **Mission milestones.** Every launch, train, retiree and slot satellite has a timeline (lift-off, max-Q,
  staging, fairing, SECO, deployment, deorbit, landing, docking ...): the Info window's MISSION section (with a
  progress bar by milestone), the follow HUD and the `]` / `[` keys skip to the next or previous one.
- New programs: **Qianfan (Spacesail)** in the roster (11,664 satellites), Chinese commercial launchers for
  Guowang and Qianfan.

### Crew and cargo flights

- **Every station is visited.** Crews rotate twice a year: Crew Dragon (ISS and the commercial stations),
  Shenzhou (Tiangong), Soyuz MS (the Russian station), Gaganyaan (Bharatiya Antariksh Station).
- **Cargo ships.** Progress, Tianzhou and Cargo Dragon resupply the stations; Cygnus, HTV-X and Dream Chaser are
  captured by the ISS's Canadarm2 and berthed, then released. The arm also shows in the Info window's 3D view.
- **Dream Chaser** flies once a year on Vulcan Centaur from SLC-41. Coming home it jettisons its cargo module (which
  burns up behind it), glides to Kennedy's Shuttle Landing Facility, touches down on the centreline and rolls to a
  stop on the runway.
- **The flights are flown.** Spacecraft are their own objects: phasing burns, approach and docking at real ports
  (fast-track rendezvous of a few hours for Soyuz, Progress, Shenzhou and Tianzhou), time docked, undocking, entry
  glow, parachutes and landing or splashdown; Progress and Tianzhou burn up.
- A destroyed station gets no more flights; a flight on its way calls off its rendezvous.

### The deployment era (2019-2036)

- **The constellations are built up over time** (on by default). Each fills by launches from its program's start
  (Starlink from 2019) along an S-curve through its 2026 count to its 2036 size. Go back in time and only the
  satellites launched by then are in the sky.
- Stations appear on their launch dates and are built module by module; launch sites come online on their own
  dates and the pads show the towers they had at the time; early Starlink flies on Falcon 9 before Starship.
- The Missions window's BUILD-OUT rows show each constellation's progress and launches a day (the build-up peaks
  around 2032 at roughly a hundred launches a day). Off: the full 2036 roster at every date.

### The Sun's Fury (Kessler syndrome)

- **A scripted Carrington-class solar storm** arrives on 15 July 2037 at 03:00 UTC, two days after the Great
  Australian Eclipse. Its aurora reaches the mid-latitudes, it kills a share of the satellites, and the dead
  tumble, drift out of their formations and collide. Each collision is a cloud of debris feeding the next: a
  Kessler cascade computed at physical rates with the NASA Standard Breakup Model, up to 50 years ahead, in the
  background and cached. Before the storm nothing differs from the plain sky.
- **What you see:** dead satellites tumbling and glinting; debris pieces drawn close up as torn solar arrays,
  radiator sections and pieces of bus, appearing at the impact's own instant (not a fraction of a second early,
  converging on the impact point); a glowing dust cloud along each breakup's orbit, which from half an hour to
  half a day old disperses into a dust band around the parent's orbit (a chain of clumps covering part of the
  orbit, a whole ring once it has wrapped) instead of staying a round cloud, and then stays a dust RING around
  the Earth for days to weeks, fading and widening across its orbit as the fragments' planes drift apart (in a
  late cascade the rings of a shell overlap into a faint band of dust across the sky); re-entry fireballs with a
  breakup flash, fragment trains and material colours (aluminium white, copper green, sodium yellow, lithium
  crimson); and once the cascade runs, many small meteor-like streaks.
- **The storm's sunspot group is abnormally large:** about 12,000 millionths of the solar hemisphere (twice the
  largest group on record, April 1947), a complex of five umbrae in one ragged penumbra with large followers.
  It rotates onto the Sun's east limb on 7 July 2037, is near the disc's centre during the 13 July eclipse and
  at the flare, and leaves over the west limb on 21 July. Plain to see through the new eclipse glasses, and
  by eye whenever the Sun is dim enough near the horizon. The size is `refraction.fury_spot_msh` in settings.json.
- **Collisions up close:** the projectile flies in on its real approach line and can be selected; the satellites a
  collision kills stay whole in their own attitude until the instant of impact; the impact is a flash at its peak in
  the frame that holds it at any time warp (white-hot and brief: it no longer lingers as a brown glow over a nearby
  camera), with a sound (energy, mass and distance shape it: a fast crack and a short
  reverb up close, a low-passed boom from the ground); and the debris, its dust and its small fragments carry the
  pair's momentum (a head-on hit sends the cloud along the impactor's path instead of leaving it with the
  formation).
- **The storm cripples the orbital mirrors.** Reflect Orbital's huge, light film sails cannot hold their attitude
  against the storm-heated upper atmosphere: nineteen in twenty go out of control over the storm's first night.
  Their sites lose most of their beams (the arc of light over a site becomes a few scattered flares), the lost mirrors
  tumble and flash as loose glints, and drag brings them down within weeks.
- **A collision's dust is no longer a round puff:** it streams out along the collision's relative velocity, each
  body's debris running on its own way (the lighter impactor's side faster), in a cone that narrows the harder the
  hit, with a smaller glowing core where they met. Explosions still burst evenly.
- A satellite shattered by one of the small, untracked fragments now flashes and sounds up close too (it used to
  break up in silence: only collisions between two tracked objects had the flash and the hit).
- **Explode** (Info window) breaks any satellite or debris piece up with one click, at any date; the debris is
  there the same frame. A breakup before the storm starts the cascade then (computed in the background while the
  clock holds briefly); going back in time undoes it. A second click while that runs is queued, not waited for.
- Settings: collision rate, collision avoidance, horizon, dust and small re-entry brightness, fireball colours;
  "Watch the next re-entry". Launches stand down after the storm (or resume three weeks later).
- **The default cascade ships prebaked** (three years after the storm), so jumping into it is quick instead of
  minutes of "Computing the debris cascade". A player's own breakups are computed live.
- **The same on every graphics preset.** A preset changes what is drawn, never what is simulated: the storm, its
  collisions and the prebaked cascade are the same on Potato and Planetarium as on the full presets, and switching presets
  restarts nothing. The Sun's Fury's Watch and its bookmark are offered on the two light presets too (they show the
  storm night without the aurora); only what lands on the aurora alone stays off there.
- **A warning before the first Explode before the storm**: a breakup then means the whole cascade is computed live,
  so the satellite window asks first (Yes, No, or PRAISE BE TO THE SUN, which takes you to the Sun's Fury).
- **The Kessler tab** of the Missions window: live counts, a globe of the debris shells with the collision risk,
  collisions per day and the latest breakups, each with Watch.

### GEO belt

- **398 real geostationary satellites** by name at their slots (mid-2020s positions), with operator, mission
  and slot in the selection panel, on four new GEO models. The Constellations tab's LIST finds them by name.
- The Constellations tab is grouped by kind (broadband, stations, data centers, reflectors, GEO, science,
  benchmark shells, debris), folding, with group-wide ON / HLT.

### Clouds and weather

- **Clouds settle sooner after a jump.** After a view change (a report, a bookmark, an event's Watch) the cloud
  occupancy map used to wait a second before rebuilding itself, and the frame ran slow until it had; it now starts a
  quarter of a second after the eye stops, and the rebuild itself costs less per frame (from orbit it read every point
  twice).
- **White tops on small cumulus.** Under a high Sun, shallow fair-weather cumulus now have bright sunlit tops instead of
  grey-blue, see-through ones, and their sides no longer brighten again toward the base.
- **No clouds left on hillsides after moving.** Flying low over a ridge and dropping into a valley, the clouds that had
  been above the ridge no longer stay painted on the hill as blobs and striped bands until the view settles.
- **Fewer shadow trails in time-lapse.** At 1 min/s and faster, storm shadows no longer trail behind growing towers as grey blobs.
- **Storms keep their shadow in time-lapse.** At 1 min/s and faster the Sun no longer shines through a storm: the
  ground under it and its underside stay dark as they are at 1x, instead of lighting up orange until time is paused.
- **Billows in time-lapse.** At 1 min/s and faster, a cloud deck keeps its billows instead of turning into a flat,
  grainy sheet until time is paused.
- **Billowy storms.** Thunderstorm towers are big rounded billows instead of a pitted, eroded crust.
- **Hurricanes without the painted lid.** A hurricane's central overcast is now built from the clouds themselves: a
  mass of storm towers under a smooth, lumpy ice sheet with a ragged edge and a clean eye, instead of a flat plate with
  a spiral cut into it. The old plate is gone, which also made every cloud view 1-2.5 ms faster.
- **Mountains shape the weather.** Windward slopes of mountain ranges gather more cloud and the lee side clears
  (the foehn gap), following the prevailing winds.
- **Flat cloud bases.** Cumulus bottoms are flat with crisp edges instead of rounding downward, and storm clouds
  no longer bulge down into their rain below the base of the clouds around them.
- **Hurricanes filled, with a real eyewall.** The central dense overcast is solid cloud up to its icy top instead of
  low flat mesas under an empty sky, the eyewall is the storm cloud itself rising round a stadium-shaped eye with
  fluted walls, and the top sheet follows the spiral arms out, frays into streaks at its edge and carries a faint
  swirl ripple (Clouds > Hurricane sheet swirl / Hurricane eyewall).
- **Hurricane low cloud smoother and fuller, the eye a bowl.** Under the central overcast the low cloud is one deep,
  calm mass rising toward the eyewall to meet the top sheet, instead of cut-up columns under an empty gap; erosion is
  turned down within a hurricane's reach only; the eye's wall slopes out like a stadium instead of standing in slabs.
  Also cheaper: ~10 ms less GPU under and over the core (Clouds > Hurricane fill / Hurricane smoothing).
- **Hurricanes rotate.** The cloud texture round a tropical cyclone turns about its eye with the circulation (faster
  inside the radius of maximum wind, slower outward, counter-clockwise in the north) and rides with the storm instead of
  sliding through it with the global cloud drift; the spiral bands stay as the storm's quasi-stationary envelope and the
  clouds stream along them. A two-phase flow map like the cirrus fibres', so nothing winds up or jumps; the history
  reprojects the turn. Arms no longer re-cut themselves as the storm moves, and a storm keeps one arm count through its
  life (both were "arms teleporting" in time-lapse). The top sheet's lumps scale with the storm and show the turn from
  above (Clouds > Hurricane rotation / Hurricane flow winding / Hurricane flow blend).
- **A hurricane's eye can be clear, and its cirrus is a canopy, not rings.** New "Hurricane eye cloud" (Clouds;
  1 = the broken low deck that fills many real eyes, as before; 0 = a clear eye with the sea showing, the stadium wall
  unchanged). The cirrus deck round the central overcast no longer draws its minor swirls as tight, sharp spirals that
  read from orbit as evenly spaced concentric rings with the sea between them: the outflow cirrus is now one thin
  canopy fanning out anticyclonically in nearly radial streaks with a lobed, frayed edge ("Hurricane outflow cirrus" /
  "Hurricane outflow streaks"). The minor swirls stay in the low cloud.
- **No eyewall towers poking through a hurricane's top.** With "Hurricane eyewall" below 1, the eyewall's storm
  towers no longer rise through the central dense overcast as big bright mounds round the eye seen from orbit: they
  stand under the overcast, and from inside the eye or below they are still there.
- **Small cumulus are heaps, not pucks.** Shallow fair-weather cumulus rise from their flat base in a dome instead of
  standing as wide, flat-walled discs with a cap on top, and are a little deeper (Clouds > Shallow cumulus heaps / depth).
- **No bright ring in distant clouds.** Seen from altitude over a deep overcast, clouds beyond a few tens of km no
  longer light up brighter than the ones near you; the lighting is consistent out to the horizon.
- **Cirrus rides the wind.** High-cloud streaks now follow the jet stream and its eddies instead of all sliding east
  together, and slowly re-form every couple of hours (Weather > Cirrus flow window; 0 turns it off).
- **Anvils that last.** Thunderstorm anvils now come mostly from organised storm systems, spaced apart, and live for
  hours: they form once, hold while their storm feeds them, and thin away slowly. Ordinary storms no longer leave their
  own anvils behind (Weather > Storm objects > "Single-storm anvils"; 2 restores them), so the grey speckled discs seen
  from orbit are gone. An anvil's top is a continuous smooth sheet instead of a holed, mottled one.
- **Anvil timing sliders mean what they say.** "Anvil formation time" sets how long an anvil takes to spread and
  "Anvil decay time" how long it lingers (x1.3 for multicells, x1.7 for supercells), for squall lines and MCSs too. Before,
  a long formation time drew the same anvil as a short one, and the decay slider lingered anvils up to ~3x its value.
  Neighbouring storms' anvils at the same height now merge smoothly instead of meeting in a seam, and the inside of a storm
  is grey cloud rather than a flat deep-navy volume.
- **No more cloud rows from orbit.** Near the equator the cumulus field no longer lies in straight north-south streaks
  and a grid when seen from space.
- **Cumulus turrets.** Cumulus and stratocumulus fields are no longer one smooth dome per cell: a 3D field of towers
  of varied height, taller than wide and leaning with the wind, rises out of every cloud with a convective share,
  so a shower field from an aircraft shows turrets standing over a lower mass instead of a sheet of gumdrops.
  Settings > Clouds: "Cumulus turrets" (1.0; 0 = the old shape), "Turret stretch", "Turret lean", "Turret skew".
- **Clouds stay white longer as the Sun sets.** The white balance now adapts to the Sun's colour 2 km up wherever
  the camera is, so it no longer had to be faded out from 11.5 degrees of Sun: sunlit clouds stay white-gold down to
  about 6 degrees (they went beige-khaki from about 10), turn orange only in the last few degrees, and a sea of cloud
  seen from an aircraft or from 45 km is adapted like the view from the ground. Settings > Photometry: "White balance
  holds to" (6 deg; 11.5 = before), "White balance from the eye" (0; 1 = the old reference).
- **Sunlit clouds read brilliant, shadows deeper.** The tonemap gains "AgX range" (1.4): more contrast between lit and
  shaded cloud without darkening the sunlit faces or crushing dark ground, and the day's auto exposure aims a little
  brighter ("Auto exposure target", 0.40; was 0.32), so it no longer stops sky-and-cloud frames down until lit cloud is
  grey. AgX saturation is now 1.35. A cumulus at a 5-degree Sun: lit faces about 25% brighter, lit/shaded 4:1 -> 5-6:1.
  The white balance now uses the clouds' own sunlight colour ("Cloud sunlight Rayleigh" and ozone), so high cloud
  seen from above no longer reads lavender. Settings > Photometry: "AgX range" (1 = before), "Auto exposure target",
  "White balance from cloud sunlight" (0 = before).
- **Deeper shaded sides on towering clouds.** The light that has scattered through a lumpy cloud now escapes through
  its valleys before it reaches the far side (fitted to a path tracer), so the shaded faces and crevices of storm
  towers are darker and bluer while the sunlit tops stay as they were; and the sky's light keeps its colour inside a
  cloud. Settings > Clouds: "Multi-scatter side escape" (0.11; 0.05 = before), "Sky light keeps its colour" (1; 0 = before).
- **Showers fall from the big clouds.** In a region of scattered showers the rain now falls as shafts under the strong
  cells only, instead of a thin curtain under every cloud base that wrapped the whole field in grainy haze; the
  cumulus there now have crisp outlines. Settings > Clouds: "Showers from cores" (1.0; 0 = rain under every cloud).
- **Cumulus are built from bubbles.** A cumulus is now a cluster of rising thermal bubbles of very different sizes
  instead of one dome per cell: sub-cells stacked at different heights, heads wider than their stems, creases and
  hollows between them, clouds that merge into irregular masses or break into fragments, from the ground, at cloud
  level and from above. Settings > Clouds: "Cumulus bubbles" (3; 0 = the dome as before), "Bubble relief" (0.2);
  "Turret stretch" is now 0.2 (was 0.5).
- **Cumulus bubbles at two scales, sized by the cloud.** The big bubbles now carry small ones on their faces (cauliflower
  on the cauliflower), small clouds are built of small bubbles instead of being one smooth oval, the bubbles meet in
  rounded fillets instead of hard creases, and they fade toward the base so a dense field stands on a flatter base
  with separate towers above. Whole clouds come in a wider, long-tailed range of sizes (rare large masses, more small
  ones). Settings > Clouds: "Bubble hierarchy" (1), "Bubbles follow cloud size" (1), "Bubble base flatness" (0.6);
  "Cumulus turrets" 0 no longer turns the bubbles off.
- **Cumulus clouds of many heights.** Within one cloud mass, towers kilometres tall now rise beside low shoulders, so
  a big cumulus reads as a skyline of separate heads instead of one dome with a single top. Settings > Clouds:
  "Cumulus tower spread" (0.75; 0 = one top per cloud, as before). "Cumulus core" (0.5) keeps the bubbles and turrets
  from cutting a big cloud through into fragments: they shape its surface, and the mass stays whole. "Cumulus bubble
  warp" (150 m) turns the bubbles from perfect spheres into lumpy ones (no rings or polka dots from below), and "Cumulus
  head width" (0.5) gives towers heads wider than their stems.
- **Volumetric clouds, rebuilt (clouds v2).** One 3D cloud field from the ground to orbit, driven by a weather
  map: cumulus with lobed, cauliflower sides and flatter bases, stratus decks with textured undersides,
  altocumulus and altostratus, cirrus streaks, veils and cirrocumulus, all lit by the Sun or the Moon through
  the clouds above them, with sunset colours, silver linings and soft cloud shadows on the ground (long streaks
  at sunset), far cloud shadows and god rays, and mid / high layer shadows at any distance.
- **Fibrous cirrus.** Cirrus is drawn as tufts of thin bright filaments with clear sky between them, with denser
  heads and fall streaks that hook away below them, instead of a smooth marbled veil. Settings > Clouds: "Cirrus
  fibres", "Cirrus hooks".
- **Cloud bases vary, and mountains wear lenticular clouds.** Low cloud bases now sit at different heights from
  region to region and cloud to cloud: lower over the sea and in rain, high over dry land on a sunny afternoon. Thin
  wisps drift between the cumulus tops and the altocumulus, and smooth
  lenticular clouds form over and downwind of mountain ridges, where the mid-level cloud rides the air's standing
  waves over the relief (Fuji, the Alps, the Himalaya), fixed to the ground while the weather drifts past, and low cloud
  parts around high massifs instead of cutting through them. Lenticulars come and go: they need a moist, stable
  "wave-cloud day" that passes over a region every few days, they form as separate almonds along a crest rather than
  one ribbon down a whole range, and they are lit like the clouds around them.
  Settings > Clouds: "Cloud base condensation level", "Cloud base cell spread (m)", "Cloud base regional spread",
  "Mid-level wisps", "Orographic clouds", "Ridge wind (m/s, 0 = auto)", "Ridge wind from (deg, -1 = auto)".
- **Billowier cumulus.** The cauliflower lobes on cumulus sides and tops come from a new "billow" noise matched
  against a production cumulus model (the Disney WDAS cloud): round lobes of many sizes meeting in sharp creases,
  instead of pointed bumps over broad valleys, down to the fine erosion detail. Settings > Weather, "Lobe noise (0 cones, 1 caps, 2 billows)";
  billows are the default. Same cost per frame.
- **Storms.** Cumulonimbus towers grouped into storm cells (a dominant tower and a flanking line), flared anvil
  heads under the tropopause, overshooting domes, rain shafts under the towers, cumulus that rises around storms.
- **The weather moves and evolves.** The cloud map drifts, is advected by a slow wind, and storms grow and decay
  over hours; over land, afternoon convection builds storms that die back after dark.
- **Rain, snow, sleet and diamond dust** drawn as real particles at your eye: drops sized and falling like real
  rain, flakes that flutter, blown by the wind, gusts and a storm's outflow, lit by the sky, by lightning and by
  the Reflect Orbital beams. The precipitation type follows the air temperature. Each particle takes its light
  from the scene it is in front of: it can no longer be darker than the sky or cloud behind it (snow under a
  thick deck used to read as near-black dashes over sunlit cloud), and it keeps its own brighter-than-the-scene
  look where it has one - rain against dark cloud or sea renders exactly as before.
- **Lightning and thunder.** Whole storms flash: cloud-to-ground strokes with branches and tendrils, in-cloud
  flashes, spider lightning and rare red sprites. Clouds glow around each flash; thunder rolls in from the
  channel's shape, delayed by distance. A flash is the same bolt from wherever you look at it: hold time, fly to
  it, and the channel you saw from afar is the one you find, drawn finer as you close in. Ground strokes end on
  the terrain, and no channel runs through a hillside. Strokes carry the branches of their stepped leader,
  heading down and forking as they go; spider lightning crawls and forks under the cloud base. A flash lights
  the clouds through the cloud around it: a flash inside a storm glows through its thin sides and edges, a
  stroke under the base lights the base and the rain, and a flash behind a tower no longer lights the side you see.
  The light on the cloud is smooth (no faceted patches or starburst round a spider's fronts), and flying fast at a
  storm no longer shows a black disc at the screen centre during a flash.
  Lightning lights the ground: a strike lights the land and the sea around it, brightest near the bolt and flickering
  with its strokes, and a flash inside the cloud lights the ground under the storm more faintly. The light is not
  blocked by hills (a slope just behind a ridge from a strike is lit as if open).
  Strokes have the colours of a photograph: a core that is white only where it is brightest, a violet sheath that
  makes branches and leaders purple, an indigo glow in the air around the channel, and far strokes warmed by the
  air between. "Lightning glow colour" (Settings > Weather > Lightning) runs from the earlier near-white stroke (0)
  through the physical colours (1) to stronger ones (2).
  Storms flash as often as real ones of their kind: an ordinary cell a few times a minute, a multicell cluster
  about ten, a supercell thirty-odd, a squall line or a storm complex tens across the whole system (every tower
  used to flash about once a minute whatever its storm). About 30% of an ordinary storm's flashes reach the
  ground, 12% of a supercell's (still several strokes a minute): "Cloud-to-ground share" (Settings > Weather >
  Lightning) sets it. Flashes away from the towers are back (the "Lightning rate: storms" slider had stopped
  doing anything). The two rate sliders now default to 3.0 and 1.0; if yours were raised to see more lightning,
  set them back there.
  Lightning also flashes in heavy rain away from the storms (embedded thunderstorms in monsoon and tropical rain),
  wherever the raining cloud is deep enough, with no extra storm or cloud to draw: "Lightning rate: heavy rain"
  (Settings > Weather > Lightning; 0 turns it off). The places it can flash are now found ahead of time, a slice
  of the globe each frame, so it costs far less: it defaults to 6, about twice the lightning the storms alone
  make, most of it over the tropical Andes and the eastern Pacific. Only where it rains: none where the radar
  shows snow or a mix. If yours is set lower, raise it to 6 to see this.
- **Lightning on the radar.** The Weather window's radar marks the lightning of the last five minutes: a yellow
  cross where a stroke reached the ground, a small blue dot where a flash stayed in the cloud, fading with age, with
  the count under the radar ("ground 23 / in cloud 61"). The "Strikes" button hides them. Works at every range.
  Some ground strokes now come down from a storm's anvil, out in its forward flank or a squall line's trailing
  rain, as real ones do, instead of all striking inside the heaviest rain round the tower.
- **Rainbows, halos and ice optics** for the Sun or the Moon: rainbows at storms, 22-degree halos, sundogs, the
  circumzenithal arc, sun pillars.
- **Ice halos are ray-traced through real crystals.** The halos of cirrus, snow and diamond dust come from a table
  traced through hexagonal ice prisms (random, plate, column and Parry orientations), so every arc sits where the
  crystals send the light for the Sun's elevation: the 22 and 46 degree halos, sundogs that drift outward as the Sun
  climbs, the circumzenithal arc below 32 degrees of Sun and the circumhorizon arc above 58, upper and lower tangent
  arcs closing into the circumscribed halo, supralateral and Parry arcs, the parhelic circle, and from above a cloud
  deck the subsun and subparhelia instead of sundogs. Settings: "Ice optics: traced crystal table", "column share",
  "Parry share" (Clouds tab).
- **Fog, dust and ice fog.** Radiation fog in valleys at night, sea fog on coasts, dust plumes over dry land,
  diamond-dust ice fog over Antarctica and Greenland, patchy by region the way the dust is.
- **Physical light.** Multiple scattering in the clouds (dark wisps, bright cores), the sky's light on clouds and
  ground from the whole dome, multiple scattering and ozone in the sky (blue-violet twilight), the ground under an
  overcast lit by what the clouds let through, and an AgX tone map that keeps the hue of bright highlights.
- **Droplet phase.** Clouds scatter light by their droplets' size: small droplets at a cumulus base, larger ones high in
  a storm tower, ice in anvils and Cb heads. Thin wisps keep the droplets' peaky forward phase (dark outlines from the
  side, a bright silver lining toward the Sun) while light that scatters deeper turns isotropic, so thick cores are
  bright. Settings: "Droplet phase", "Droplet size", "Droplet multi-scatter gain" (Clouds tab).
- **Clouds from orbit.** Satellite-imagery morphology (closed and open cells, cloud streets, popcorn cumulus from
  MODIS scenes) shapes clouds seen from space; from high orbit a full-resolution far layer takes over. The clouds
  stay the same clouds as you climb.

### Storms, hurricanes and wildfires

- **Storm towers billow.** Thunderstorm towers and a tropical storm's mass carry stacked cauliflower heads instead of
  smooth, peaked "mountains" with a fine grain. New "Storm billow lobes" (2.0) sets how strongly the cumulus-scale
  lobes ride on a storm's big ones, Settings > Weather.
- **Storm moats you can tune.** Storms no longer stand in a dark ring when "Storm clear moat" is off (the cloud deck
  around them was being cut away out to the reach of their anvils). The moat, when on, is a clear ring past the storm's
  own cumulus with its own "Storm moat width (km)", "Storm moat feathering" and "Storm moat frequency" (the share of
  storms that have one), Settings > Weather > Storm objects.
- **Controls for the inside of a storm.** "Storm tower height", "Storm fullness", "Storm overhang" and "Storm
  puffiness" shape the cloud inside a storm and a tropical storm's mass, and "Storm cumulus top" no longer cuts the
  towers of a tropical storm short or sets the height of the cumulus among a storm's towers.
- **Storms are objects with a life.** Air-mass cells, multicells, supercells, squall lines and mesoscale complexes
  form at a thunderstorm climatology, grow, mature and decay over hours, each with its towers, anvil shield
  (lingering as cirrus after the storm), rain core, cloud field and lightning. A pure function of sim time.
- **Anvils spread and fade slowly.** A thunderstorm's anvil now spreads over about an hour after its tower reaches
  the top of the troposphere (the tower stands flat-topped first) and lingers one to four hours after it dies, instead
  of popping in and out within a few minutes in time warp. Settings > Weather: "Anvil formation time (min)" (60) and
  "Anvil decay time (min)" (70). Thunderstorm towers climb to the anvil over a "Tower growth time (min)" (30) instead
  of standing up in a couple of minutes.
- **Hurricane shape.** A hurricane now shows two main spiral arms by default with minor swirls between them; its arms
  narrow and break along their length instead of being cut off square; the central dense overcast winds out into the
  arms instead of sitting on top as a round glob; and the cirrus over the arms and the outflow cirrus follow the same
  spirals (the outflow in thin streaks curving the other way). Settings > Weather > Storm objects: "Hurricane main arms",
  "arm tightness", "arm speed", "minor swirls", "deck spiral", "outflow cirrus", "outflow streaks".
- **Hurricane tops are a smooth swirl.** The central dense overcast is a smooth, bright sheet with fine streaks
  running along the swirl and an edge that frays into streaks, instead of a grey sheet of cumulus lumps and pits.
  Settings > Weather > Storm objects: "Hurricane top smoothing", "Hurricane top streaks (m)", "Hurricane top density (x)".
- **Tropical cyclones.** About 80 a year across six basins, named from the WMO lists, following climatological
  tracks with landfalls and recurvature: an eyewall, a clear eye, spiral rain bands, outflow cirrus, a whipped-up
  sea, wind that drives the rain and the ambience, and a storm surge that floods low coasts.
- **Tornadoes and waterspouts** under supercells and strong storms at sea, hanging from the storm's real base,
  spinning, with a wall cloud, debris cloud and roar. A supercell's tornado touches down under the tower's own base when
  no rain-free base stands past it (it could stand over clear air and not be drawn while the Weather window listed it), and the radar
  marks tornadoes on the ground with a red triangle.
- **Haboobs.** A storm's gust front over dry land raises a towering wall of dust, drawn as beige billowing cloud.
- **Wildfires.** Fires start by biome, season and dryness and spread with a coherent wind: a ragged flaming front
  with embers, smoke that follows real trajectories into a regional pall, burn scars, and their glow at night.
- **The Weather window** (the cloud button, or N): featured events (the next tornado, the strongest hurricane, a
  haboob, a supercell, a squall line, a waterspout, the biggest wildfire), storms near you, a local precipitation
  radar with a loop, and the named storms with track maps and milestones. One **Watch** button per event lands on
  it as it happens.

### The night sky

- **Sky events window** (the crescent button, or K): solar and lunar eclipses, planetary conjunctions, lunar
  occultations, Moon-base glints, meteor showers and comets for the next two years, each with one Watch that puts
  you where and when to see it.
- **Event windows.** The story's events open a window in the centre with a banner, a short text and a button, and
  pause time: every lunar eclipse, the Great Comet entering the inner planets, surviving perihelion, passing the
  Earth and its meteor storm, the Great Australasian Eclipse, the Sun's Fury, the cascade's first collision, 10% and
  half of the satellites destroyed, and Betelgeuse exploding and fading. They open when time runs forward into the
  event at any speed, or when a Watch takes you there; jumping or rewinding past one shows nothing (time can be
  rewound back past an event, and its window shows when time next runs forward through it). Continue runs the clock
  on at 1x. A window sets the clock to 1x the moment it opens, with the clock at the event's own moment
  (also the 10% and 50% windows, which used to open days to months late at fast speeds), and shows once per crossing.
  A sound plays as one opens. Settings > Sky > Events turns them off. Each event has a placeholder banner (a
  screenshot of its scene) in `assets/events/` (960 x 320 PNGs, one per event) until the art replaces it.
- **Real stars.** The HYG catalogue to magnitude 8.5 (about 62,000 stars, 417 with names): faint stars appear only
  under dark skies, stars are selectable with name, type, distance and colour, and twinkle with the air's real
  scintillation.
- **Betelgeuse goes supernova** on 25 December 2037: near magnitude -11 at its peak, visible by day, lighting the
  night landscape like a second Moon, and fading over two years.
- **Resolved planets.** Zoomed in, Mars, Jupiter and Saturn show their surfaces, Saturn its rings, Venus its
  phase and forward-scattering rim, Jupiter its four Galilean moons (with transits and shadows). Planets keep their
  true colours.
- **Comets.** The Great Comet of 2037 (a sungrazer in February, 560,000 km from the Earth in March) and a few
  minor comets a year, with dust and ion tails drawn as 3D particles.
- **Meteor showers.** The annual showers and the sporadic background at their real rates, with fireballs,
  fragments and glowing trains; a time-lapse view under time warp.
- **The Moon's real surface.** LROC colour and LOLA relief with true libration and mountain shadows along the
  terminator; lunar south-pole bases whose solar arrays mirror the Sun to Earth near full Moon.
- **The Milky Way** stays crisp zoomed in (star clouds, dust lanes, Andromeda), with a ground look and a space look.
- **Light pollution, physically.** One skyglow model, calibrated against measured sites, now dims the Milky Way,
  zodiacal light, aurora, comets and the faint stars alike.
- **Refraction, mirages and seeing.** A ray-traced atmosphere flattens and lifts the setting Sun and Moon, draws
  inferior mirages and green rims, and makes the image boil near the horizon. The Sun has sunspots and, at totality
  or behind the new occulter, a dynamic corona with streamers and CMEs.
- **Seeing that follows the air.** Zoomed in, the turbulence moves the picture by its physical amount at the
  right scale: fine shimmer and a slight softening (a sea horizon at sunset moves ~3 arcsec rms) instead of big
  chunky wobbles. It is tied to the sim clock (pausing freezes it, time warp speeds it up) and to the air in front of
  you (it stays on the scene as you turn, and changes when you move). Stars twinkle in brightness, more toward the
  horizon. Three sliders under Sky > Seeing: Turbulence strength, cell size and speed (they replace "Star twinkle
  rate" and "Turbulence warp").
- **Inertial camera lock:** keep the view fixed on the stars while the Earth turns beneath, with a Sun occulter.
- **Eclipse glasses** (View popup, under Coronagraph): the Sun's disc at its true size as through a solar filter,
  with its sunspots, its darker edge and the Moon's bite during an eclipse, and no glare or lens flare. Only the
  Sun is filtered: the sky, clouds, ground, satellites and stars keep their exposure. A low Sun stays flattened and
  red; the corona still shows at totality. Switching it on turns the coronagraph off, and the other way round.

### Sky, sea, terrain and cities

- **Aurora driven by space weather.** The auroral oval is a ring fixed to the Sun; its size and brightness follow
  a Kp index from a model of the solar cycle, recurrent streams, CME storms and substorms. Curtains are thin
  folded sheets with sharp lower borders, rays and red tops; big storms add arc systems, red glow, magenta borders
  and rare blue rays. The aurora now dims under real skyglow (it vanished near towns before). "AURORA NOW" shows
  the activity; Kp can be set by hand.
- **Real time, real eclipses.** The sim clock is real UTC and the Moon follows the standard lunar series (true
  position, size, phase, tidally locked). Eclipses happen when and where they really do (total lunar eclipse
  31 Jan 2037, total solar eclipse 13 Jul 2037 over Australia); at totality the Moon's shadow darkens air, ground
  and clouds point by point, the horizon turns orange and a fibrous corona with prominences appears.
- **Terrain detail.** A true 3D surface with metre-scale relief and branching erosion gullies, soft terrain
  shadows, snow and rock, close-up ground textures; lakes at their own level and 10 m coastlines, beaches; the
  night side lit by the Moon and the night sky.
- **The sea.** Seamless waves however far you travel, a sea state that follows the weather, whitecaps, breaking
  surf, a physical Sun glitter path, sky and cloud reflections, a rougher, darker sea toward the horizon. The clouds in
  the sea are found by following each reflected ray up through the clouds, so storms and rain reflect as soft dark
  patches under their clouds (no banded strips with hard outlines that reshape as you move), including clouds off
  screen or hidden behind nearer ones.
- **Procedural cities.** Street grids, lamp posts in sodium and LED colours, signs and traffic lights, real major
  roads, rooftops, yards and tree crowns by day, nine regional styles; distant cities glitter as fields of crisp
  points; cities stop at the foot of the mountains. **Farmland** in regional styles and **solar parks** at the
  Reflect Orbital target sites (glinting the Sun and the beams).
- **The opening's beam lands on a solar park.** The Mississippi Delta site, the beam on the eastern horizon in the
  opening, is now drawn as a 6 km² park of panels instead of plain farmland.
- **Smoother mountain silhouettes.** With the sky TAA on, a ridge against the sky or a farther ridge is anti-aliased
  from the terrain's own geometry on every frame, also while moving, turning or during a lightning flash (before, the
  edges only smoothed once the view had been still for a moment). Costs ~0.2 ms.
- **No dark dashes on the horizon in heavy rain.** Standing in a downpour with the sky TAA on, a broken line of dark
  1-px dashes no longer runs along the far horizon: the rain in front of it is drawn there like everywhere else.

### Satellites and photometry

- **Satellites as real 3D models.** Every type has a geometry model (ISS, Tiangong, Hubble, Starlink v1.0 /
  VisorSat / v1.5 / v2 Mini / Direct-to-Cell / v3, OneWeb, Amazon LEO, Guowang, Qianfan, Starmind AI1, Reflect
  Orbital mirrors, the Starship depot, the GEO satellites, debris). The commercial and national stations (Haven-1/2,
  Axiom, Orbital Reef, ROS, Bharatiya Antariksh Station, Starlab) were redrawn from their operators' concept art,
  and the ISS and Tiangong gained visiting vehicles, arms and detail. Any satellite big enough on screen is drawn
  as a mesh reflecting the sky and Earth, with a seamless hand-off from its point of light.
- **Physical brightness.** Magnitudes come from the models (microfacet reflection, earthshine from the whole lit
  Earth, backlit translucent arrays, optional shadowing between parts) and are validated against published
  observation campaigns. Resolved satellites fade from a point into their surface brightness, formations merge
  into one point, and glares clustered together share a soft glow instead of a sea-urchin of spikes.
- **Info window and 3D view** (live or studio light, pops out into its own window), **Trace pass** with CSV
  export, **Go to** (with Stay here, Return and follow again), **Track**, and **bulk export** of simulated
  observations.
- **Reflect Orbital's quad-sail mirror** in the layout of its published deployed configuration, at the 2036-era
  55 m size: four triangular film quadrants (2,819 m^2) with scalloped edges on two crossed telescoping booms and a
  central bus, replacing the single plate. After release the booms telescope out and the sails unfurl over 15
  minutes. Reflect Orbital launches on Starship only, 25 mirrors a ship (a stowed mirror is a 5.4 m cross of
  telescoped booms 0.8 m thick: 25 fill the payload bay), released through the payload door 2.5 minutes apart so
  the 78 m sails never unfold near each other, about 40 launches a year once the constellation is up.
- **SpaceX Starmind orbital data centers** per SpaceX's May 2026 FCC filing: about 990,000 satellites in
  sun-synchronous and 30-degree shells, flying in passive formation rings of eight that turn once per orbit.

### UI

- **Missions > Reflectors lists every site the Reflect Orbital mirrors are lighting right now**, anywhere on Earth,
  busiest first: how many mirrors, where the beams come from, and the Sun at the site. Each row's Watch stands you
  on the ground beside the site at 1x, looking at its beams.
- **Mouse look without holding a button (FPS mode, Tab).** Tab hides the cursor and the mouse turns the view
  directly; a left click selects what is at the centre of the screen (a ring flashes there) and keeps you looking.
  Tab or a right click brings the cursor back (at the centre of the window), and so does opening a window, the
  console or a text entry, or switching to another program. FPS mode is on by default and remembered; hold right
  mouse and drag to look, as before, with the cursor showing. **Toggle UI moves from Tab to U** (a saved Tab moves
  with it). New "Mouse sensitivity" slider in Settings > Controls (both ways of looking). The gamepad is unchanged.
- **Satellite actions in FPS mode.** The Info, Go to, Trace and Track buttons by a selected satellite work without
  leaving FPS mode: turn the view so the centre of the screen is on one (it lights up, and a small dot marks the
  centre while the panel is showing) and click. Go to and Track keep you in FPS mode; Info and Trace open their
  window and bring the cursor back. The rest of the HUD stays out of the way of the centre, as before.
- **W flies where you look.** WASD moves along the camera's own forward and right at any angle: look up and W
  climbs, look down and it descends (sliding along the ground when you reach it); Q / E still go straight up and down.
  It used to walk at a constant height whatever the camera pointed at.
- **Q / E move along the screen's up in space.** Wherever the camera turns freely (above "Auto-level up to (km)",
  1000 km by default, or with "Auto-level the horizon" off), Q / E (and the gamepad triggers) move along the camera's
  own up, so from orbit looking down they slide you toward the top of the screen; below it they still go straight up
  and down. The direction turns smoothly over the first quarter of the height above the auto-level limit.
- **Camera: look straight down without a jolt, and roll in space.** Looking past 88 deg down (or up) no longer turns
  the whole view round. Below 1000 km the horizon stays level as before ("Auto-level the horizon" and "Auto-level up
  to (km)" in Settings > Controls); above it, or with auto-level off, the camera turns freely: look past straight
  down, and roll with Z / C. Reset Elevation moved from Z to X.
- **A playable opening.** The first launch starts you on the ground in the Mississippi delta at twilight, 2036-11-25 under a first-quarter
  Moon, looking up Starmind's trains, with Reflect mirrors flaring, a beam on the eastern horizon and a Starship
  climbing out of Starbase to the south. The intro's captions and title play over the first minute while you are
  already in control: look with the mouse (FPS mode is on), fly anywhere (all the way to orbit), click what you see,
  pause with Space. The corner toolbars appear the first time you bring the cursor back (Tab or right click), or
  when the captions end. There is nothing to skip; "Play intro on startup" (Settings > Display) turns it off and
  "Replay Intro" plays it again from that moment and place. The first-run graphics check now measures while you play.
- **Missions window** (the rocket button, or M): the next launches, pinned twilight and crewed launches, the Sun's
  Fury countdown; what is flying now (crew transfers, stations, launches, trains, retirees, build-out); and the
  Kessler tab. Every row has one **Watch** button that lands on the event as it happens.
- **Settings search** across every tab, a new **Sky** tab, and every control that changes the look has a row in
  Settings.
- **Video recording** (F6, or the record button) to MP4, with or without the UI; cinematics export video too.
  Videos carry the sound (Settings > Display > VIDEO > Sound): **Everything** you hear, **Ambience only** (no music
  and no UI sounds, to lay your own track over), or **Off**. The master volume is not applied, so a muted app still
  records its sound. Cinematic exports are silent.
- **Issue reports.** F9 adds a shot (frame, place, camera, time, weather, settings, frame times, the last 12 s
  of camera motion) to an issue, F7 starts a new one; the Issue reports window adds notes, pins and areas, and
  exports a zip to send.
- **Bookmarks** with thumbnails; **ten default bookmarks** (the Great Australian Eclipse, the Anchorage blood
  moon, a solar storm from orbit, beam-lit snow at McMurdo, a rainbow over Venezuela, Starmind formation rings,
  The Sun's Fury, a twilight Starship launch, a Starmind deployment, a super typhoon over Luzon).
- **Cinematics.** A camera-path editor with shots, follow shots, a timeline, saved files and frame export
  (preview, or supersampled HQ frames with motion blur).
- **HQ photo** (F8), screenshots with or without the UI (F10 always with), star trails.
- **UI themes** (Classic, Navy, Night red, Midnight by default) and window opacity; one shared style for every
  window and settings tab; grouped settings tabs with advanced ones behind "Show advanced settings".
- **First-run hints.** One short hint at a time teaches the controls while you play, picked from what you have
  not done yet: look, move, go faster (right after your first move), rise and descend, zoom, the cursor (Tab or
  right click), dragging with the right mouse button to look, clicking a satellite, the time controls and the menu
  buttons (each outlined), and Tab to look around again. A hint goes away a moment after you do what it says, never
  shows for something you already did, and the labels follow your key bindings or the gamepad. Later, in any
  session, a hint comes when it fits: roll with Z / C once the horizon is free, G to go to a selected satellite, the
  coronagraph after you stare at the Sun, locking the view to the stars past GEO, and, in the quiet between two
  music tracks, the Sky events, Missions and Weather windows and the screenshot / HQ photo keys. Each is offered at
  most twice and never again once used. Settings > Display "Show hints" turns them off; Replay Intro runs them all
  again. The hints are the only teaching: the old card tutorial (and Settings > Display > Replay Tutorial) is gone.
  A first run that ends its opening on Planetarium or Potato is told what that preset leaves out (no clouds, a
  simpler terrain, sky and sea) and that Settings > Display > Preset has Low, which brings them back.
- A **loading screen** with progress, and a **startup graphics
  chooser** (Full graphics, Planetarium or Potato) before anything heavy loads, stepping down a tier on its own if
  the first frames are very slow.
- **Type instead of drag** for slider values, the clock, latitude, longitude and altitude; **gamepad layout 2**;
  movement that scales with height.

### Sound

- **Ambient sound.** Location-aware ambience under the music: winds, surf and gulls, crickets and birds, jungle
  day and night, city traffic, rain, thunder, rocket roar, and drones and pads in orbit, all in the music's key.
- **Close lightning cracks and booms.** A strike within a few kilometres opens with a sharp snap and crackle and
  a low boom, then rolls away; the snap fades fastest with distance and the boom carries. Distant rolls are unchanged.
- **Launches sound like launches** (issue_20261121_164722). Up close the roar is louder and has more bass. Far
  away, and from high above the air, a burning rocket is a low rumble. Ignition, staging and the booster's relights
  are distinct thumps: a bang through the air nearby, a distant boom like a satellite collision's from far off.
- **Distant sounds arrive within 3 s** (Settings > Sound, on by default). Thunder and rocket noise still take
  their distance at the speed of sound to reach you, but never longer than 3 seconds, so a flash 20 km away is heard
  while you are still looking at it. Turn it off for the full delay (3 s per km).
- **Sounds arrive instantly** (Settings > Sound, on by default; issue_20261124_192804). Thunder, a rocket's roar and
  its thumps are heard as they happen at any distance: the speed of sound is ignored (a roll still lasts as long as
  its channel). Off: the delay above.
- **The music swells in a beam site** (issue_20261124_190033). Standing among the ground spots of a lit Reflect
  Orbital site raises the track's upwell stem, whichever way you look; it fades as you leave the site.
- **Music.** A player with previous / pause / next and a gap between tracks; new tracks LEO Motif and BIOS, each
  with an "upwell" stem that rises when Reflect Orbital flares fill the screen. The music fades out toward
  geostationary altitude.

### Performance

- **Clouds no longer crawl on older GPUs and drivers.** Where the driver offers no GPU memory the CPU can also
  write to (seen on a GTX 970M with a 2019 driver), the clouds' Sun-shadow data fell back to system RAM, and every
  lit cloud sample read it across PCIe: Low ran at 1-2 fps there. It now stays in GPU memory everywhere; on
  machines that already had it there nothing changes.
- **About 3 ms faster beside a venting Starship in orbit.** Up close, the vent's fan no longer draws the edge
  Gaussians that only matter from far away; the fan looks the same (Starmind deploy view 21.9 -> 19.1 ms).
- **Faster from high orbit over the night side.** Picking which lightning flashes happen walked every storm region
  on the visible half of the Earth, storms or not; it now skips the regions with no storm (the same flashes): ~3.5 ms
  less at 3780 km, ~2 ms at 540 km. Moonlit clouds' lighting runs in step across neighbouring pixels: ~2.5 ms less at
  3780 km over a moonlit night side, the image unchanged. 3780 km night view 49.7 -> 43.6 ms.
- **Mountains shadow clouds at sunrise and sunset.** Clouds behind a ridge from a low Sun no longer catch sunlight
  the mountains block. Below 20 degrees of Sun only; no cost with the Sun higher.
- **City light lights clouds from below.** City-lit cloud is brightest at its base and fades up through the cloud,
  glows through when seen from above, and changes with the angle you see it from, instead of a flat orange wash on
  every cloud's lower half. Same overall level, same cost.
- **No more boxes around reflector beams.** The beams' light no longer ends at a square around each site: low beams
  carry on across the sky and the cloud deck to where they really go (the box reaches 200 km, its cells finest at the
  site). Clouds toward the satellites now get a bright silver lining from each mirror's own direction, instead of
  one averaged glow over the whole deck.
- **Under a reflector beam it looks like day, and beams cost less.** The ground and the sea under the beams are lit
  as the Sun lights them: the terrain's own colours and relief, blue water with its waves and a lit shoreline, instead
  of a flat grey added on top. Every beam casts its own cloud shadows, on the clouds, on the ground and in the air,
  and mountain ranges shadow low beams. A site is lit by 100-200 mirrors from all over the sky, so the shadows they add
  up to are soft, as under a bright overcast, not crisp like the Sun's. About 2-2.5 ms faster in the busiest beam views
  (33.5 -> 31.3 and 36.7 -> 34.2 ms in the bench report), 2.6 ms from orbit over the beam sites, daytime unchanged.
  `clouds_v2.beam_volume` 0 restores the old beams.
- **A reflector site you come back to lights up again.** After visiting other beam sites (or warping time past
  them), the site you return to could keep only a faint spot of its beams' light on the ground and in the air, while
  four sites far away held its place (issue_20261124_185832). The nearest, busiest sites now always win it back.
- **Reflector beams and lightning light clouds the way the Sun does.** Beam-lit and flash-lit cloud scatter with the
  same droplet phase as sunlit and moonlit cloud: lobes under a beam get bright cores and dark edges instead of a flat
  wash, and beam-lit decks are brighter. Costs ~1 ms only where beams light cloud.
- **Moonlit clouds cast real shadows, and cost less.** At night the clouds' long-range shadow volume, which only the
  Sun had, follows the Moon (or the 2037 supernova when it outshines the Moon): clouds shade moonlit clouds beyond
  their own few kilometres, and their shadows fall on moonlit ground. Moonlit thin haze and rain now take the same
  shortcuts sunlit ones do: ~2 ms less at night (22.4 -> 20.3 ms under a moonlit deck from 1.3 km, 37.9 -> 35.7 ms at
  3780 km over the night side), daytime unchanged. `clouds_v2.night_volume` 0 turns it off.
- **About 2 ms faster from low orbit above ~900 km.** The far cloud layer (the flat layer that takes over from the
  volumetric clouds from high orbit) now starts at ~1450 km instead of ~905: below that its share of the image was under
  a level while its pass cost ~2 ms (35.4 -> 33.5 ms at 1037 km, the image unchanged).
- **Less cloud upkeep from orbit while time runs.** The cloud occupancy map re-checked its finest cells every second or
  so even where a whole cell is a fraction of a pixel; from afar they now wait until the clouds could have moved half a
  pixel: its share halves from 1000 km (0.8 -> 0.4 ms), ~0.25 ms less at 420 km, the image unchanged.
- **Faster in hurricanes:** the cloud march is back to its fast register budget on NVIDIA (128, was 255), and a sample
  deep inside an opaque cloud reuses the light path of the sample in front of it instead of marching its own. Over a
  hurricane's eye from 24 km the clouds cost ~20-23% less (67 -> 52 ms still; 63-65 -> 48 ms flying the reporter's path at
  1 min/s), orbit ~1 ms less, the image unchanged. An optional earlier ray stop ("opacity_stop_t", off) saves a few ms
  more (issue_20261111_164105).
- **Faster inside rain and snow:** rain shafts and the ragged scud under a raining base are lit from the storm's sun-shadow
  volume instead of a light march of their own. Inside a snowing deck the cloud march went 24 -> 15 ms (19 -> 15 ms a
  few hundred metres lower), with the curtains' look kept (issue_20261110_181505).
- **Still views march fewer cloud rays:** once the camera has been still for about a second (below 30 km), the clouds
  are marched one pixel in nine a frame instead of one in four, with the same settled image; any movement switches back.
  A sunset anvil deck overhead: cloud march 31 -> 21 ms; cumulus views about 20% less (issue_20261108_172846).
- **Clouds from orbit render about twice as fast when the view is still or time is running:** the four orbit views of one
  report went from 46-70 ms to 30-38 ms of GPU frame (RTX 3070 Ti, 1920x1009). The cloud layer is drawn from one pixel in
  nine while nothing moves, the sky's horizon band is cheaper, and haze-thin cloud is marched in longer steps. Views below
  about 30 km changed little.
- **Looking around from orbit no longer costs the fast cloud grid:** touching the mouse in the first-person camera
  dropped the clouds back to the slower grid for 64 frames (almost 4 s at 17 fps). Slow turns, nudges and small flicks
  now keep it, and after a fast pan it is back in under a second. A low-orbit view on High with the mouse resting in
  the hand: 62 -> 48 ms of GPU frame (RTX 3070 Ti, 1920x1009), the same as with the mouse untouched; on Medium
  35 -> 28 ms. After a jump to another place the wait is unchanged. "clouds_v2.orbit_gate" 0 in settings.json is the
  old rule (issue_20261122_114811).
- **Climbing in orbit no longer leaves the clouds on the slow grid for seconds after you stop:** every frame of a
  boosted climb counts as a jump, and the fast cloud grid waited 64 frames after one, almost 4 s at 17 fps. It now
  waits 1 s (or the 64 frames, if sooner). The first ~4 s after a climb stops, on High: 54 -> 45 ms of GPU frame at
  540 km, 53 -> 49 ms at 1517 km; Medium 32 -> 27 and 31 -> 28 (RTX 3070 Ti, 1920x1009). The clouds sharpen a little
  more slowly in those seconds. "clouds_v2.orbit_jump_s" 0 in settings.json is the old rule
  (issue_20261122_213304, issue_20261122_190752).
- **Ground views render 5-7 ms faster a frame:** the terrain's fine relief is baked into textures round the observer
  instead of being computed again at every step of three ray marches a frame (clear desert 21 -> 16 ms, the Alps from
  the ground 29 -> 21 ms of GPU frame, RTX 3070 Ti, 1920x1009). The terrain looks the same; "clouds.terrain_clipmap" 0
  in settings.json turns it off.
- **Two frames in flight:** the CPU prepares the next frame while the GPU draws this one (frames about 5-10% faster).
- An **aerial-perspective volume** computes the sky's atmosphere once per screen tile (about a quarter off the sky pass).
- **Temporal anti-aliasing** of the terrain, sky and sea, which is also a **temporal upscaler** below 100%
  render scale; render scale can scale the clouds too; optional automatic render scale.
- **Presets:** Potato and Planetarium (the light v1.1 skies, with the 1.2 ground features compiled out and no
  volumetric clouds), Low, Medium, High and Ultra. First runs start on High for discrete GPUs with 6 GB or more,
  Planetarium on integrated GPUs, Potato on old Macs. Planetarium draws the 3D models of satellites, stations and
  rockets up close like the full presets (without their sky reflections); Potato keeps them as points.
- **Planetarium's airglow matches the full sky's:** a thin olive line at the night limb and a sky that stays dark
  from the ground, instead of a thick green band and a green night sky.
- **Planetarium's sky is lit like the full sky:** the same tonemap (AgX), ozone and multiple scattering, so
  twilight is the blue hour over an orange horizon instead of grey-green, at the same frame time.
- **No wildfire smoke on Planetarium or Potato:** those presets draw the fire itself (its front, flames and glow)
  and no smoke haze or trails.
- **Planetarium's twilight sky matches the full sky high up, with fainter rings round the zenith:** 30 degrees up
  it was 24% too red against Medium and is within 2% now, and the brightness steps that ringed the zenith at twilight
  are a third as strong (the preset's sky step minimum is 5, was 4). It costs 0.3-0.5 ms at twilight and about 0.1 ms
  or less elsewhere.
- **No rocket plumes on Planetarium or Potato:** a launch there is the rocket itself (its point, and on Planetarium
  its 3D model), its engine flame and its light. The exhaust trail, the staging cloud, the twilight "jellyfish" and
  the launch-made noctilucent clouds are drawn from Low up. Near a twilight launch Planetarium's plume pass was
  about 10 ms of a 13.5 ms frame; it is 0.4 ms now. Settings > Launches says so on those presets, and the Missions
  window's twilight-launch Watch (which frames the plume) is off there.
- **Planetarium draws night cities as light points over a dim glow:** the tiled street-pattern texture is no longer
  blended in at night (by day it still is); the ground under the points keeps a faint, smooth glow of the
  night-lights map. From orbit the cities are unchanged.
- **Planetarium has no cloud layer at all:** its preset never drew one, and its sky shader no longer carries the flat
  layer; Settings > Clouds says that no cloud setting draws anything there.
- **Potato draws the cities as the night-lights map alone:** the tiled city detail texture (squares of street
  pattern with soft halos from the air) is no longer blended in.
- Large performance work across the cloud march, the sky pass, the terrain depth pyramid, the satellite pipeline
  (about 1.4 million satellites in the default roster), the launch system (plume builds and batch builds off the
  main thread, culled exhaust), close-up station shadows (from 30-60 ms to about 1 ms) and frame hitches after
  loading and at high time rates.
- **Hitches.** The first frame no longer stalls (boot about 9-10 s on a warm cache, models baked in parallel);
  ambience voices load asynchronously; the debris pool grows, uploads deaths and frees old buffers without stalls
  even at 1 year/s; launch batches build within a per-frame budget, and after a time jump (a bookmark, a typed time,
  a Missions Go to) or at fast warps the bulk builds on a background thread, so a jump to a busy year fills in about
  a second. Pad-deconfliction lists are built in parallel. `hitch_check.py` gates frame hitches.
- **Flying through storms.** Below 6 km the clouds' empty-space map now stays on while you fly (it used to switch
  off above ~2.4 km/s, so every step through a storm's layers paid for the full cloud), and a storm's smooth
  altostratus sheet is shaded at half the samples. Between a storm's decks at 4.8 km: about 22 -> 17 ms of cloud
  standing still and about 50 -> 28 ms flying at 5 km/s (RTX 3070 Ti, 1080p, High). Since then at any height inside
  the cloud layers too, and at up to 5 km a frame: flying over storm tops at 12 km about 54 -> 45 ms of cloud, walking
  an anvil top at 11 km about 75 -> 67 ms (RTX 3070 Ti, 1600x900, High), and the moving frames are closer to the
  settled ones than before.
- **Storms are made of the same cloud as the cumulus.** Thunderstorm towers, their anvil heads and the anvil
  plate (and a hurricane's eyewall and dense overcast) are now shaped by the cumulus layer's own billowing lobes and
  erosion instead of a separate noise of their own, and an anvil's thin outer veil is drawn as ice at half the
  samples. Inside an anvil at 11 km the cloud time drops by about 40% (49 -> 29 ms standing still, 58 -> 37 ms
  flying; RTX 3070 Ti, 1080p, High); storms seen from above cost about the same as before. Setting (no UI):
  `clouds_v2.storm_unified` (1; 0 = the previous storm drawing).
- **Anvils, polished.** Neighbouring storms' anvils merge into one plate (a dark channel no longer cuts across an
  anvil where a smaller storm's shield overlaps a bigger one), the plate's edge thins out instead of standing as a
  cliff of billows, overshooting tops stand out of the anvil again as domes (the dark dots seen from orbit), and the
  billows of storm towers rise up the column again.
- **No more mushrooms on anvils.** A thin stem with a round cap no longer grows out of the top of a thunderstorm's
  anvil. An overshooting top is now a broad, low swell of the tower's head pushing up through the anvil's lid,
  rising and settling back over 10-20 minutes, instead of a smooth dome standing on the anvil.
- **Anvils are made of the same cloud as the cumulus.** A thunderstorm's towers and anvil now take the cumulus'
  density, lighting, billows and bubbles; only their shape is the storm's. The anvil plate is no longer a thin ice
  sheet of its own density, and it meets the cumulus around it without a dark seam.
- **Anvils are fibrous ice, not eroded slabs.** An anvil's plate no longer has holes punched through it: its billows
  only bulge (gentle domes on top, pouches underneath), its erosion is mostly gone, and its ice is combed into
  fibres along the wind that open into wisps toward its edges; the thin veil around it frays into the same fibres.
  Thunderstorm towers take the cumulus bubbles and turrets, so they read as the same cauliflower cloud as the
  cumulus at storm scale. Inside an anvil at 11 km the cloud time drops by a further ~25% (22 -> 16 ms, RTX 3070 Ti, High); an anvil seen from
  high above costs a little more (~+2 ms). Settings:
  "Anvil fibres" (`clouds_v2.anvil_fibres`, 1), "Anvil erosion" (`anvil_erosion`, 0.2), "Storm bubbles"
  (`storm_bubbles`, 1); no UI: `anvil_fibre_along_km` (15), `anvil_fibre_across_m` (1500), `anvil_lid_lobes` (0.25),
  `anvil_under_lobes` (0.7).
- **Storms seen from above lose their craters.** From orbit and 30 km at sunset an anvil was a capsule with a bright
  halo, a dark ring round it and a dark inside: the thin ice veil round the plate was lit through its whole depth
  under a grazing Sun (now it shades itself along the slant path to its top, as the plate does), and it ended
  before the plate's edge had any density, leaving a dark gap. Anvil outlines are less capsule-like: a sharper,
  flatter upwind edge and a wandering outline that keeps its shape as the storm drifts. A hurricane's central dense
  overcast is opaque ice ("Hurricane top density" `clouds_v2.storm_cyc_top_density` 3 -> 12, range now 1-20): at 3
  the low cloud under it showed through as a whiter, raised plateau beside the eye. Overshooting tops in the tropics
  are no longer cut flat by the top of the cloud volume (black blots from overhead).
- **Cloud ray budget.** The full-resolution clouds march one pixel in four each frame and rebuild the rest from
  history; a settings key (`clouds_v2.sparse_block`: 2, the default, or 3 / 4 for one pixel in 9 / 16) trades
  sharpness in motion for speed in dense storms and anvils (an anvil top at 11 km, flying: about 121 -> 68 ms of
  cloud at 3, 47 at 4; standing still 49 -> 36 / 29).
- **Cheaper clouds while flying.** Smooth stretches of cloud and clear sky are now marched at reduced density while
  the camera moves too, not only once it has stood still for a second: in motion the clouds traced 1.6-2.3x the
  rays than standing still. About 8-20% less cloud time while flying over anvils and storm tops (anvil at 11 km,
  10 fps: 77 -> 72 ms; storm trail at 12 km, 60 fps: 36 -> 32.5), the image within the run-to-run noise. Setting (no
  UI): `clouds_v2.smooth_moving` (0.5; 0 = the previous behaviour, 1 = more savings, slightly blockier edges at low
  frame rates).
- **Faster from orbit.** Above 30 km the view renders at 80% resolution with the clouds following it, and the clouds'
  sparse march takes one ray in 16 instead of 9, in motion too: the first climb to orbit runs about 40% faster (1517
  km 48.6 -> 29.8 ms, 540 km 46.0 -> 28.8; RTX 3070 Ti, 1920x1009, High), slightly softer clouds from orbit. The
  ground view keeps your render scale. Settings > Display "Lower render scale in orbit" and "Orbit render scale"
  (80%).
- **Clouds skip absent layers.** The empty-space map also records which cloud layers (storm towers, low, mid,
  high, anvils) each cell can hold, and the cloud march computes only those there: about 10% less cloud time in
  storms and over cumulus (storm at 4.8 km 14.2 -> 12.6 ms, flying through it 21.4 -> 19.1, cumulus 9.3 -> 8.4;
  RTX 3070 Ti, 1600x900, High), the image unchanged.

### Tools

- **Automation harness** (`tools/harness/`, `docs/HARNESS.md`): scripted and live runs, captures with state
  sidecars, perf and knockout sweeps, frame-hitch reports, UI layout dumps, camera paths, temporal-stability and
  climb benchmarks, offline audio rendering, issue-report triage (`reports.py`).
- **Mission-operations suite** (`mission_ops.py`): every launch vehicle and program traced phase by phase
  (accelerations, staging, insertion, release, arrival, docking, landing) with PASS / FAIL thresholds, and a
  launch-system cost benchmark (`launch_bench.py`).
- **SatModelTool** (bake, validate, OBJ export, self-tests, SatBench benchmark runs, trace replay) with nine
  published photometry datasets and a photometric accuracy gate in CI.
- Generators for rocket, crew vehicle, ship, pad, station, GEO and debris models, the launch-site coasts, the
  GEO belt, icons, ambience, water map, roads, terrain materials and cloud morphology.
- **Project wiki** (`wiki/`, MkDocs) as the maintained reference.
- **Harness stall guard.** Every harness command has a wall-clock budget (120 s, `maxs=` on the command, `limit cmd=`
  for a script; longer own defaults for photos, videos, paths, cinematics, sweeps and perf): one that is still waiting
  past it fails, naming itself and its progress, instead of stalling the run. `kessler wait` estimates a live
  computation and refuses one it cannot finish in time, and `kessler prebake` / the self-test catch a shipped
  Sun's Fury prebake that no longer matches the world (rebuilt for the current roster).

### Changed defaults and behaviour

- Defaults are the author's tuned look (clouds, sea, aurora, extinction 0.18); automatic render scale is off by
  default; HQ photos at 1x the window; rain amount 3, rain fall speed 5x. The Milky Way, the launch exhaust and the
  meteors carry the author's tuned settings too: a dimmer band whose star clouds are in at nearly every field of view,
  plume opacity 0.3 with a long, wide jellyfish, fireballs at a tenth the old rate and trains at 7% of their decay time.
- The cloud defaults are the author's 2026-11-10 tune (shapes, lighting, tonemap, storms, sky TAA weights): darker
  cloud bases from "Multi-scatter side escape" 0.31 (was 0.11), the light that leaves a cloud through its sides no
  longer reaching its base.
- The cloud coverage and lighting defaults are the author's 2026-11-15 tune: density 0.5 (was 1.6) for white, puffy
  clouds that still darken under storms; coverage 0.75 / overcast at 0.54; multi-scatter side escape 0.33, strength
  0.34, extinction 0.13, diffuse gain 1.4; ground bounce 1.8; sky light 2.3; ambient 1.5; phase g 0.37.
- The defaults are the author's 2026-11-25 tune: Sun's Fury dust clouds x1000 (was x100); beam light on cloud 280
  (was 29) with less beam haze; satellite glare much softer and wider (gain 0.11, size 57 px); brighter moonlight;
  rain amount 1 (was 3); storms that live 5x longer, with lower towers, thin anvils and no clear moat; hurricanes'
  arm count follows their strength; a calmer sea (no far ripple, waves out to 45 km); thinner launch plumes with
  shorter jellyfish trails; the cloud map drifts at 6.5e-6 again.
- Scattered cumulus seen from above no longer have thinned, see-through skirts with dark contour lines round them at
  low cloud densities: the march no longer strides over thin cloud sheets when looking steeply down.
- Saved times now show a different local time of day (the clock is real UTC; about 5 h 15 min earlier for the
  same timestamp). The start time moved so the intro is unchanged.
- "Storm strength" for the aurora is replaced by Kp (automatic by default).
- Glare defaults are the distance-tuned values; glare grows when the camera is close to a satellite.
- The menu buttons (Issue reports, Missions, Weather, Sky events, Bookmarks, Cinematics, Settings) are on the
  bottom-right panel; the Camera settings tab is now the Controls tab's Mouse section; launch and Sun's Fury
  settings are in Settings > Launches.
- Go to moves you: magnitudes and sky positions are read from where the camera is. With a satellite selected,
  I opens its Info window, G is Go to and T is Track.
- Flying more than 100 km away from the object you went to ends Go to where you are, as pressing G would.
- Wildfire smoke defaults to a denser, dimmer, blue-grey look (smoke x1.1, brightness 0.70, tint -0.52,
  spectral 0.72).
- "Moon size" defaults to 1 (the true size).
- **The Sun is drawn at its true size by default**, like the Moon: a new "Sun size (x real)" slider (Settings > Sky >
  Refraction and mirages, 0.25-4, key `clouds.sun_size`) sets it; 1.5 is the old, larger disc. On every graphics
  tier, Potato included (its disc was ~2.6x). Near the Moon the disc is always its true size, so eclipses are unchanged.
- Exposure, auto exposure, highlight roll-off, white balance and the Moon's size are in a new **Exposure and
  Moon** section of the Photometry tab (settings keys unchanged). The "City light blur LOD" slider is gone.
- The disabled legacy-lighting Starlink Gen2 comparison shell was removed from the roster.
- **Ultra keeps the light shafts under time warp.** At Ultra the clouds' light shafts and shadows stay on at any time
  rate (they switched off from 10x up); the other graphics tiers keep the faster time-lapse lighting.
- **Rockets no longer show see-through cloud patches.** A rocket inside its own exhaust (a Starship high up at sunset)
  showed dark, blocky, cloud-shaped patches that slid over the hull as you moved: the clouds behind it leaking through.
- **No green clouds near sunset.** With the Sun a few degrees up, the white balance turned cloud and ambient light
  green-yellow (it corrected red and green fully but blue only partly); it now corrects along the sunlight's own colour.
- **Airglow is visible again, and changes through the night.** The airglow defaults are ~12x brighter, and the Milky
  Way's night-vision default is lower. The red band is brightest in the hours after dusk (strongest in the arcs
  ~15 deg either side of the magnetic equator) and fades towards midnight. The green band fades more gently, then
  rises again a little after midnight. The sodium band is brighter in winter. The patterns drift slowly with the
  upper-atmosphere winds instead of sweeping past, and no longer jump at midnight UTC. With the Sun in view from
  orbit the airglow is hidden by its glare, like the stars and the Milky Way.
- **A mirror's flare keeps its glare when you zoom in.** Tracking a Reflect mirror's flare from a distance, its
  glare faded away as the mirror grew on screen and turned white: now the Sun's image in it glares at full strength
  at any size.
- **Close-up models glow and glare.** A sunlit model that clips to white now blooms by its own brightness and size
  (Settings > Photometry > Bloom and glare, "Model glare", 1.0; 0 = the old look), and a mirror filled with the
  Sun's reflection throws its starburst from its edges instead of hiding it behind the white mirror. Dark and
  shadowed models are unchanged.

### Fixed

- **A solar eclipse darkens overcast skies too.** At totality under a cloud deck (the 2037 Great Australasian Eclipse
  can be rainy) the clouds were lit like full daylight above black ground: the sunlight the deck lets through to the
  clouds beneath it ignored the Moon's shadow. The overcast now goes dark blue-grey with the rest of the eclipse.
- During a lunar eclipse the Moon's light now fades and turns red with its disc. The clouds, ground, sea and the
  moonlit sky were still lit grey-white as by a full Moon under a blood-red disc; at totality the night is now dark
  with the stars out, the clouds faintly lit red (the eclipsed Moon's light never drops below 4% of a full Moon,
  settings key `clouds.moon_eclipse_floor`). The disc's red is now brightest at the umbra's edge and darkest at its
  centre, as in a real eclipse (it was the other way round).
- **The aurora lights the night.** On a great storm night (the Sun's Fury) the clouds and the ground take a faint
  red-orange light from the aurora overhead; under an ordinary overhead green aurora at high latitudes the light is a
  subtle green, and an aurora low on the horizon adds next to nothing. Settings key `clouds.aurora_light` (1).
- Looking down at the sea from high altitude (tens of km) no longer shows broad concentric rings of lighter and
  darker haze round the point below you (issue_20261124_185624). The cloud and terrain shadows on the air were sampled
  partly inside the Earth past the sea surface, which darkened the haze in steps with distance.
- Moving from orbit no longer draws a thin orange line along the bottom and right edges of the screen
  (issue_20261124_195458). The clouds' smoothing in motion read a few samples just outside the part of the image
  the cloud march fills at its coarsest rate, left there from an earlier view.
- Changing the graphics preset or the Render scale right after turning Temporal anti-aliasing back on (with a
  render scale below 100%) no longer can close the app without a message. The old low-resolution sky target was
  freed while the previous frame was still drawing with it.
- A lightning flash behind a mountain no longer draws a jagged, blocky edge where the lit clouds meet the ridge.
  The flash's light on the clouds was spread from a half-resolution image over the ridge line; it now stops at the
  ridge's own full-resolution outline.
- Standing in the rain under a storm by day, the cloud base above no longer shows bright white cauliflower patches
  (issue_20261124_184831). Dense patches of rain and scud under the base were lit as if they were the inside of the
  storm cloud itself, soaking up its diffused sunlight; rain under a base is now shaded by the cloud over it.
- A storm's underside is dark at sunrise and sunset, no longer lit flat orange (issue_20261122_214014). Seen from
  the rain under a storm, the clouds took the low Sun's light as if it soaked down through the cloud from its top at
  full strength. A Sun on the horizon puts very little light on a cloud's top, so that light is now scaled by how
  high the Sun stands (unchanged with the Sun above about 40 degrees). Rain also blocks the Sun at its real
  strength now, not 15% of it.
- No more slab of clear air between a storm tower's base and the top of its rain (issue_20261122_154502). The heavy
  rain under a tower stopped at the storm type's nominal base, while the tower's cloud is drawn on the base of the
  clouds around it, which sits hundreds of metres higher over land by day: from just under the base you looked
  through the gap at the sunlit clouds beyond. The rain now reaches the base it falls from, for under 1 ms more
  with your eye in it, and the storm's base seen from outside stays as dark as before.
- No more band of dark, blocky purple-grey streaks just under the Earth's limb from orbit (issue_20261121_154506).
  The haze drawn in front of a cloud was placed by an estimate that took the air to thicken evenly along the line
  of sight. That holds near the ground; from orbit nearly all the air on a line to the limb lies in its last
  200 km, so clouds spread along such a line got the haze of a point hundreds of km short of them, almost none,
  and showed dark in blocks the size of the cloud rendering's pixels. The air to each part of a cloud now follows
  the curved path through the atmosphere, and the haze in front is placed where that air matches; clouds at the
  limb sit in the same haze as the clear horizon beside them. Views from the ground are unchanged. The row of white
  dashes along the limb that the dark band partly covered is gone too: the clouds' temporal filter kept the sea at
  the limb and the sky above it apart as it does a ridge against the sky, and each side filled in from its own
  side only, in steps three pixels tall. From orbit the two hold the same clouds and are filtered together.
- Thunder no longer goes missing or comes in bursts (issue_20261121_163317). Each flash's roll is now played from
  its start to its end once its sound has reached you, however fast you fly and whatever the frame rate; pausing
  holds it and it carries on afterwards. A busy storm no longer drops flashes: in a test of 80 flashes in 24 seconds
  50 were heard before and all 80 now. Flying at 1 km/s past the report's storm used to give no thunder at all.
- WASD is no longer slow high above the Earth (issue_20261121_120639). Its speed follows the height above the ground
  at every height now (Move speed x height per second, boost x6.25): it used to stop growing at 510 km/s (3,200 km/s
  boosted) above 510 km, so at 50,000 km Q/E climbed 50-80 times faster than W flew. A dive from orbit still slows
  toward the ground and cannot overshoot it, and the Stars frame's held flight moves at the same speed.
- No more pale band with a hard edge on the horizon across clouds in wildfire haze (issue_20261118_210334). The haze
  hidden behind a cloud was still counted in how much air the sky put in front of it, and behind a cloud the view
  ends at the sea below the horizon but runs on through the haze above it: the cloud changed brightness in a straight
  line along the horizon. A cloud now gets only the haze in front of it (and the haze behind as far as it shows
  through); the clear sky, the horizon haze band and the reddened Sun are unchanged.
- No more dark seam along the terrain's silhouette in the Reflect beams (issue_20261118_181806). Where a ridge met a
  sky lit by the beams, the clouds' temporal filter mixed the crest's samples (a few km of lit haze) into the sky's
  (tens of km), drawing a dark, stair-stepped line along the ridge, deepest just after moving. The filter now keeps
  the two sides apart; the ridge meets the sky cleanly, still or moving.
- No more black specks on the Earth and along the limb from orbit over the summer pole (issue_20261117_200907).
  Where the noctilucent cloud layer was only just forming, a size average fell below the smallest number the GPU
  keeps, and the layer's brightness came out as not-a-number, drawn as black 1x2-pixel dots that stayed put. The
  average is now taken in units that cannot underflow; the layer looks the same everywhere else.
- Wildfire smoke no longer vanishes and pops back between near-identical views when a rocket launch is in sight
  (issue_20261117_195951). The launches' plumes and the weather share one list of smoke and exhaust puffs; since the
  plumes' budget grew with screen coverage they could fill it before the smoke's turn, and the smoke then got no
  room at all. The launches now leave what the weather asked for, and the smoke is no longer held to the list's
  first half.
- Wildfire smoke diffuses into a broad grey haze LAYER over the region (issue_20261117_195951): the fresh column
  over the fire stays as billowing smoke, and within an hour or two its trail spreads into a haze that lies on the
  curved Earth for hundreds of km downwind (it was a chain of oval puffs for half a day, then one big oval). The
  haze thickens into a deep band toward the horizon, greys the sky, dims and reddens the Sun, its glare and the
  sunset seen through it, and shades the ground below.
- Wildfire flames close up no longer flicker into a new shape every frame at 1x (issue_20261115_133156). Each
  flame's height, sway and flicker pulsed at a rate that followed the fire's heat. That rate drifted very slightly
  with time, and multiplied by the sim clock it jumped the animation many cycles per frame. The rate now comes from
  the flame's size at full strength, so the flames rise, sway and shed puffs at about 0.3-2 Hz. At time-lapse speeds
  they still change from frame to frame.
- Crowds of flaring satellites no longer glare in stepped rings with a grey rim (issue_20261115_131830). The glare
  sprites were added to the screen one at a time, each rounded to the screen's 8 bits, so where dozens overlapped
  (a fresh launch train) their faint outer halos summed in steps. The glare is now summed in full precision and
  added once: one continuous glow.
- No more pale, flat-topped "clumps" floating under a storm's base when you fly level with it or above it
  (issue_20261115_132950). They were the ragged scud band under a raining base, cut off by its 3-7 km fade ring and
  seen from the side or from above. Scud now shows only where it is seen from below (more than ~0-5 degrees up), as
  it was meant to; the rain curtains under the storm now reach the ground unbroken.
- The red airglow no longer shows in front of nearby clouds (issue_20261115_015559). At dusk under a raining deck
  a red band with a hard bottom edge lay over the opaque cloud: the 630-nm band, 90-500 km up, was added after the
  clouds without their transmittance. Seen from under it, it is now hidden by the clouds in front as the aurora is.
- The near sea no longer flickers bright and dark in motion under broken cloud (issue_20261115_014814). Each wave
  facet read the reflected clouds exactly where it pointed, and from low over the sea every pixel's facet changes from
  one frame to the next, so each pixel showed cloud one frame and a gap the next. The sea now reflects the clouds where
  its facets point on average, softened to their spread; the waves still show through their own glints and the
  reflected sky.
- An overcast seen from inside the rain under it no longer shows huge lit areas with straight edges and steps at
  sunset (issue_20261114_234423). The rain at your eye was taken for the inside of the cloud, so every part of the deck
  you saw through unbroken rain was lit like the inside of a cloud and every part seen through a gap in the rain like
  its underside: the lit area followed the rain's outline. The deck's underside is now lit as an underside everywhere.
- City lights along a coast no longer flicker (issue_20261114_162442, most visible from orbit in the intro's last
  shot). Each frame the temporal anti-aliasing samples a slightly different point inside every pixel, and a light
  within half a pixel of the shore was drawn whenever that point fell on land and replaced by the sea whenever it fell
  on the water. The lights now decide land or sea at the pixel's centre, as the rest of the city pattern already did.
- Walking slowly near the ground now goes where you face, at the speed set. The observer's position was a
  single-precision vector: under ~10 m/s a step rounded away (2 m above the sea, holding W for 3 s moved 0.2 m of
  9), and up to ~30 m/s the rounding, not the heading, picked the direction (34 m on a bearing of 2.7 deg whether
  facing north or north-east). The camera now keeps its position and direction in double precision.
- At night a cloud no longer shows a line at the horizon's height with the sky's glow over its upper half
  (issue_20261114_150555). The moonlit sky and the Moon's glow were added on top of everything, clouds included, and
  the glow stops at the horizon; they now show only through a cloud's thin parts and in the air in front of it.
- No more concentric rings overhead when standing in rain under an overcast (the default harness start, -67, -67).
  A ray starting in rain stepped through it on a lattice its random offset covered only half of, so it met the cloud
  base at a bias that changed with the angle from the zenith: bright and dark rings round the zenith, at sunset and
  at midday. The first stride is now randomized too.
- Clouds reflected in the far sea no longer have hard, stair-stepped outlines (issue_20261114_112348). Whether a
  sea point's reflected ray met a cloud was a yes/no test on one texel, and near the horizon the grazing reflection
  magnified those texels into blocky steps with flat-cut edges; the test now blends the neighbouring texels and
  ramps at its edges, so a reflected cloud's outline follows its shape.
- Clouds no longer switch on and off over a clear region as sim time moves (issue_20261114_112011). Where the cloud
  map is nearly clear, its coverage hovered at zero, and any coverage above zero drew a full field of fair-weather
  cumulus: as the weather evolution moved the map by a few kilometres, the whole sky flipped between cumulus and
  clear every two or three sim minutes. Cloud now grows from nothing as the coverage rises from zero, so such a region
  stays clear (`clouds_v2.zero_cover_fade`, 0 = the old behaviour).
- Clouds under a reflector's beam light the way moonlit clouds do (issue_20261113_183043). The beams still lit
  clouds with the older multiple-scattering model the Sun and Moon had left, so a deck under a beam, seen from
  above, was a flat blue wash, brightest only when looking toward the satellites. Its tops now come back white,
  with their relief, at no measured cost.
- The thin dark line where hazy sky or clouds meet the terrain's silhouette is gone (issue_20261112_215754). The
  clouds' composite dropped the dust and fog in front of a ridge's edge as if it lay behind the ridge (its distance was
  averaged with the sky's beside it). That drop is meant for rockets and satellites passing in front of clouds, and
  now applies to them only.
- Clouds reflected in the sea now sit under the clouds that cast them, and stay put as you move or turn
  (issue_20261112_220250, issue_20261112_220359). The reflection was looked up where the camera sees the reflected
  direction, as if every cloud were infinitely far: nearby cumulus drew bright blobs in a band below the horizon
  where no cloud was, which slid and changed shape with the camera. Each sea point's reflected ray is now followed
  up through the cloud layers to the cloud it actually meets.
- A rocket's exhaust bell (the twilight "jellyfish") now fades out smoothly instead of in chunks
  (issue_20261114_183827). Its streaks dropped whole segments as the exhaust aged and pulsed as exhaust moved between
  segments, and the plume budget dimmed the bell's widest parts in single steps whenever another part of the plume came
  or went; all of these now fade continuously, at no extra cost.
- A high upper stage's exhaust no longer blinks when seen up close (issue_20261121_120035). The streaks fanning out
  of the engines (the jellyfish's chevron) only reached the stage for about half a second after each puff of exhaust
  was released, about once a second, and started a few kilometres behind it the rest of the time, so riding beside
  the stage the chevron flashed on and off. They now leave the engines continuously, at the old average brightness.
- 3D models no longer jitter while you ride along with them (issue_20261121_154126). Below 100% render scale every
  model shifted by up to a pixel from frame to frame, and an open truss (the ISS's, a grid fin) redrew its
  members' edges every frame; both came from temporal AA, which has nothing to average for a model that moves with
  the camera. Models now hold still, at any render scale, with the clock running or paused.
- A satellite you fly right up to no longer jumps around the screen (issue_20261121_160405). Close to the camera a
  satellite's point was placed with about a metre of rounding that changed every frame: invisible from the ground,
  but tens of pixels at ten metres, most obvious wherever a point is drawn instead of a 3D model (the Potato preset,
  or Planetarium before it drew models). The satellite you ride with and those within 20 km are now placed exactly.
- Rocket plumes no longer vanish for the rest of a session after you jump between launches or fly away from one
  (issue_20261111_211610). Plume builds for launches that left view kept their worker slots, and after four of them
  no plume was built again; finished builds nobody collects are now dropped and rebuilt when needed.
- Tornadoes seen from close range no longer show black rectangles along the horizon, a rectangular notch in the
  funnel or a dark line under the storm (issue_20261111_171327, issue_20261111_171428). The horizon haze behind the
  funnel, its debris and its wall cloud was drawn through them wherever a near rain shaft or cloud lobe stood in the
  way; the funnel now hides the air behind it, and joins the cloud base as one column.
- The thin dark line along the Earth's limb seen from orbit toward a low Sun is gone (issue_20261111_170539). The
  sky's horizon volume extended its first two sky rows into the last row above the limb, where the cloud tops sit,
  and that extrapolation went dark there; it now holds the first row.
- The subsun and subparhelia seen on a cloud deck below you (the vertical streaks under a low Sun and its sundogs)
  no longer stretch by up to ~40% and pulse as the Sun rises (issue_20261111_164656). They are real plate-crystal
  reflections, elongated vertically by the crystals' wobble; the halo table now has 1-degree steps of Sun elevation
  below 20 degrees (2.5 before), so they keep their traced length at every Sun height.
- Hurricane walls are no longer built of rectangular blocks with stippled, smeared fill (issue_20261111_165715). The
  turning cloud texture round a hurricane was evaluated once per kilometre of each view ray, so the march drew clouds
  from the wrong place and the empty-air skip map cut them at its cells. It is now evaluated at every step: the walls
  are solid and sharp, at no extra cost.
- Clouds no longer show a field of square tiles after a jump of the sim clock (issue_20261107_163510). A jump of a
  whole multiple of 20 s (a report, a bookmark, a time set, a scrub) kept parts of the empty-air skip map from before
  it, and with time paused the cloud they hid never came back. Any clock jump of 10 s or more now starts the map
  over, and a jump of more than 30 s also restarts the clouds' screen history.
- The thin bright line along the horizon is gone, from the sea surface to orbit (issue_20261110_180445). The sky's
  horizon volume blended the air of rays that end on the sea with rays that cross the whole atmosphere in the one row
  of pixels between them.
- Low clouds no longer come out as pixelated, stair-stepped blocks with isolated square puffs (issue_20261110_182715).
  The empty-air skip map missed clouds thinner than its 160-m height spacing (flat cumulus margins, thin cumulus
  fields) and cut them off along its cells; it now also checks just above each cloud base. The same clouds no
  longer show concentric rings round the point below you: the march's coarse steps are now independently random.
- An issue report's frame times no longer count the HQ photo's frames: a shot taken after a photo showed its
  slow offscreen frames as 300-ms hitches of the view (issue_20261108_172846).
- Wildfire smoke on the horizon BEHIND a cloud gets the haze of its own distance: standing in a rain curtain, the
  row of jagged light and dark blocks along the horizon is gone (issue_20261108_172203), and from an aircraft the thin
  dark line where a high veil met the horizon is gone (issue_20261108_171841). Both were a distant smoke pall that took
  the haze of the rain or veil in front of it. Each part of a cloud also gets the haze of its own distance.
- The Milky Way and the zodiacal light now wash out under light pollution as they do in reality: a brighter sky
  takes away their contrast, not only their faintest parts. ~55 km from Mexico City (about 20.5 mag/arcsec^2) the
  band's core went from +286% over the sky to +57%; dark sites are unchanged (issue_20261108_174856).
- Auto exposure no longer brightens the whole picture while a window is open: it meters the frame without the UI.
  With the Settings window open the clouds came out ~1.4x brighter (+0.5 EV) than with it closed, so cloud bases
  looked too bright while you were tuning them (issue_20261105_181849).
- Shaded cloud no longer shows a pattern of rings and cells repeating every 64 pixels, in motion or standing still
  (issue_20261105_181702).
- The shaded grey-blue lobes and crevices of cumulus now show on every cloud: past ~20 km, under time warp and right
  after it, not only on nearby clouds in a still view (issue_20261105_202810, issue_20261105_203119).
- Flying across certain places no longer changes the shape of every cloud in view in one frame: the cumulus lobes'
  noise frame now cross-fades over about a second and a half (issue_20261105_202810 shot 3).
- Clouds no longer lose whole masses for a moment after you fly across certain places: the clouds' empty-space map
  now starts over when the cumulus lobes' noise frame changes under you (it changes at fixed lines on the globe).
- Raining cloud fields seen from above no longer show a thin dark line, like a contour, running just inside the
  edge of every clear gap: the clouds' thin margins over rain are drawn whole instead of half see-through
  (issue_20261105_180442).
- Rain falls only from clouds: rain curtains and the drops at the eye no longer hang under the clear gaps between a
  storm's clouds (issue_20261104_020642).
- Meteors are no longer drawn past 1 hour/s: at 1 day/s and faster the Earth's nightside no longer sparkles with
  one-frame spiked flashes. 1 hour/s and slower are unchanged (issue_20261030_175604).
- Far city lights no longer blink at low angles under temporal AA; the sea no longer shows a fine white static
  under broken cloud; waves no longer leave trails in cinematic playback; climbing over a city at night no longer
  smears the lights.
- Night-side cities seen from orbit are no longer grey, cloud-shaped blobs.
- The aurora is no longer invisible from rural sites near towns, nor cut off along a hard line toward a town.
- The glare on a mirror's glint follows the Sun's image smoothly; render-only satellite parts no longer seed
  bloom or glare; rough metal edges no longer glare.
- Beam-lit snow shafts no longer show a rainbow; snowflakes no longer fall at the rain's speed; a mirror in the
  Earth's shadow no longer beams.
- The weather bookmarks (Venezuela rainbow, Antarctic snow) frame their storms again with the new cloud defaults.
- HQ photos (F8) no longer veil the clouds in a light blue-grey haze at sunset and under storms: the photo now
  lights the air in front of the clouds the way the window does (issue_20261104_020521).
- The sky's per-pixel atmosphere (the band along the horizon, and "Aerial perspective volume" off) no longer lays a
  light blue-grey haze over clouds at sunset: it over-lit the air in front of them toward a low Sun. It now matches a
  512-step reference within ~2 levels at the reported storm (it was up to ~27 too blue).
- The sky glow around satellites sums bright flares, so one tumbling piece of debris no longer lights half the sky.
- The rain no longer keeps pointing at the sky's freed anti-aliasing images after they are rebuilt (switching from
  Planetarium or Potato to a full graphics tier; the harness's `shaders reload sky=`, where it killed the app in a
  storm).
- Ice fog is no longer one uniform white film over the ice sheets and the Southern Ocean: it now comes in regions
  of ~600-1000 km (one stretch hazes, the next is nearly clear), and it no longer whitens the open ocean south of
  the Antarctic coast at high amounts.
- Many fixes from QA of launches and missions: no plume pulsing, no train jitter in time warp, smooth handovers
  in the Info window, no "?" under a selection, the camera never goes underground following a rocket.
- The Attributions tab lists every bundled asset.
- Narrow fjords and sea channels (southern Chile, Norway's Sognefjord, the Zeeland estuaries) are water again
  instead of flat blue sea-level land, sea-level ground the satellite map shows as sea is water, and steep shores
  (fjord walls, cliffs) keep their height instead of being shaved into flat shelves.
- QA fixes: the Sun's lens-flare ghosts no longer wash out a backlit satellite's earthlit side; the selection
  panel's magnitude follows the Info window's rule; the Info window's 3D view shows a burning stage's flame and
  destroyed objects; long durations read in days / hours / minutes and visiting spacecraft by phase ("Docked
  since"); the Ongoing tab lists build-out last; long window titles are ellipsized instead of clipped;
  Planetarium shows the green airglow only at the limb; engine light reaches the hull above it; the Beam-lit Snow
  bookmark frames its snow shower again.
- A head-on collision's slow debris no longer bursts out of one point under the breakup as two mirrored
  fireball clusters: pieces knocked onto falling arcs now fly on and re-enter where their own arcs reach the
  atmosphere, minutes later and hundreds to thousands of km downrange (issue_20261104_015233).
- A video recorded with sound no longer sticks on "Writing the video..." (up to minutes, or for good) after an HQ
  photo was taken during it; the badge now shows how far the writing is (percent and frames, then "finishing the
  file"), and closing the app while a video is written waits for it with the badge showing (close again to cancel
  and delete the partial file) instead of freezing and being killed (issue_20261124_190229).

### Technical and modding

- **Satellite types as data.** Rigid attitude groups (`attitude_groups`) replace the attitude enum; geometry
  models (`satellite_models/<id>.json`) with primitives (including profiles, fins and flat polygons), materials,
  kinematic trees, stowed (along an axis or radially) and folding parts, docking ports, render-only parts, open lattices and provenance blocks. See
  `docs/CONSTELLATION_MODDING.md`.
- **New roster features.** `"distribution": "Shells"` with a `groups` table, `List` constellations of named
  satellites, formation clusters (line or ring, `cluster_relative_orbit`), per-cluster scatter and per-plane node
  spread.
- **`data/launches.json`**: sites, vehicles, programs, stacks, crew and cargo blocks, station arms, deployment
  history. **`data/geo_satellites.json`**, **`data/launch_coasts.json`**.
- **Reflector targets** carry a `"kind"` (`solar`, `agriculture`, `daylight`); solar sites become parks.
- Unified log-distance scene depth written by every surface; one magnitude-to-sprite model for satellites, stars
  and planets; line-of-sight Chapman extinction at any altitude; exact GPU orbit phase; the orbit rebake runs on
  the GPU; the roster can be rebuilt at runtime.
- Large textures ship pre-decoded (`.r8`, `tools/make_raw_textures.py`); the app keeps its own pipeline cache.

### Build / packaging

- **An app icon.** The exe, the window and the taskbar show the SAT LIGHT SIM icon on Windows (embedded in the
  exe), and the window does on Linux under X11 (`assets/icon.png`).
- **macOS builds again.** The Kessler engine's parallel sort falls back to a serial sort where the standard
  library has no parallel algorithms (Apple's libc++), with the identical result; the release workflow's macOS
  job runs on `macos-15` (GitHub retired the `macos-14` image it was pinned to), and the bundle carries only the
  Vulkan loader and MoltenVK (the newer SDK's arm64-only KosmicKrisp driver broke the universal build).
- **Linux builds again.** The Kessler cache reader seeks with a portable 64-bit `fseeko` off Windows (it used the
  MSVC-only `_fseeki64`).
- The GitHub release page carries `RELEASE_NOTES.md` (the highlights) above the generated notes; this file is
  the full list.
- `SatModelTool` target, the `linux-accuracy-gate` preset and the accuracy gate in CI; `PackageRelease.cmake`
  ships `satellite_models/`, `launches.json`, `geo_satellites.json`, `launch_coasts.json`, `lunar_bases.json`, the
  default bookmarks and the prebaked Sun's Fury (`kessler_prebake/`). Runtime files re-sync next to the exe when they change; user screenshots and user data (settings,
  reports, bookmarks) live outside the build tree in a development checkout.

## v1.1.1 — 2026-09-08

### Added
- **Zodiacal light** — sunlight scattered by interplanetary dust rendered as a faint warm
  cone along the ecliptic, with a dim gegenschein patch opposite the sun. New Settings ›
  Clouds sliders: *Zodiacal gain*, *Zodiacal width*, *Zodiacal outer fade*.
- **Dark-sky exposure model** (`darksky.glsl`) — per-direction, per-sample sky-brightness
  gate shared by the Milky Way, zodiacal light and their ocean reflections, so skyglow and
  twilight thin faint features instead of just dimming them uniformly. New Settings ›
  Photometry sliders: *City sky mag*, *Twilight sky mag*, *Twilight end*, *Twilight aniso*.
- **Milky Way ocean reflection** with its own *Ocean MW refl* gain slider.
- **Minimal constellation preset** (`data/custom/constellations_minimal.json`, ~124k
  satellites) alongside the full default set.
- **Invert look axes** — Settings › Controls toggles for Mouse X/Y and Controller X/Y,
  persisted in `settings.json`.

### Changed
- Default constellation set expanded to ~1.38M satellites (larger Starlink Gen2, Guowang,
  SpaceX AI and debris populations).
- Vertical (raise/lower elevation) speed no longer approaches the terrain exponentially — it
  now keeps a brisk fixed floor speed near the surface, so pushing into the ground and
  climbing back out take a normal amount of time instead of feeling stuck.
- Holding sprint (Move Fast) now cancels fine/slow movement mode instead of being overridden
  by it.
- New Milky Way skybox: ESO's "The Milky Way panorama" (eso0932a, credit ESO/S. Brunier,
  CC BY 4.0), replacing the previous Solar System Scope star texture.
- Fine-movement key (stick-click / Ctrl) is now a latching toggle instead of a held modifier.
- Milky Way sun-glare suppression only applies while the sun is above the horizon, so the
  band no longer dims toward an Earth-occluded sun.
- Controls reference window is now opened from a button in Settings › Controls (replacing
  the "show on startup" toggle); intro captions restyled.
- App now anchors its working directory to the executable location, fixing asset loading
  when launched from Finder or another directory.
- Cloud *Ambient* gain default raised to 1.0.
- *City sky mag* (Photometry) default lowered to 13.0 and its slider now goes down to 1.0,
  below the real-world range, for stronger artistic washout of dark-sky features under city glow.

### Build / packaging
- New `SatLightSimFresh` build target (exe `SatLightSim_FRESH`) — same binary compiled with
  `SAT_FRESH_SETTINGS` so it never reads or writes `settings.json`, for testing the out-of-box
  first-run experience. Ships with its own VS Code build task and debug launch configs.
- Cross-platform CMake presets (`CMakePresets.json`) and a single `package-release` target
  (`cmake/PackageRelease.cmake`) driving CI and `release.bat`.
- macOS release is now a universal (arm64 + x86_64) binary with a fixed deployment target.
- Machine-specific absolute paths scrubbed from committed config; `CMAKE_POLICY_VERSION_MINIMUM`
  set so the project configures under CMake 4.
- Device limits and required features are logged and validated at startup.
- CI Windows job builds with Ninja + MSVC (`windows-ci` preset) instead of a hardcoded
  Visual Studio generator version, so a GitHub runner-image toolchain bump no longer breaks
  the release build. Release workflow also runs on pushes/PRs to `main`, not only on tags.
- Fixed a `float`→`int` narrowing conversion in a settings-slider table that MSVC accepted
  but GCC/Clang reject, which broke the Linux and macOS release builds.

### Fixed
- Satellite/star terrain occlusion at render scale < 100% (low-res sky prepass writes no
  depth) now matches the full-res path, including correct behaviour in orbital views.
