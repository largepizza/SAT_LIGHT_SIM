Event window banners (SatelliteSimEventWindows.cpp; docs/subsystems/sky-events.md "Event windows").

Drop one PNG per event here, named after the event's id. Size: 960 x 320 (3:1). Another size is scaled to
960 x 320 (stretched, not cropped), so keep the 3:1 shape. sRGB, RGBA or RGB. A missing file draws a labelled
placeholder. The folder ships with the app (assets/ is copied next to the exe and packaged whole).

    lunar_eclipse.png           every umbral lunar eclipse (partial and total)
    comet_inner_planets.png     the Great Comet crosses Mars's orbit
    african_eclipse.png         the 2041-04-30 total solar eclipse (the comet beside the Sun)
    comet_perihelion.png        the Great Comet survives perihelion
    comet_passes_earth.png      the Great Comet's closest approach
    comet_meteor_storm.png      the comet's meteor storm ("The Comet's Parting Omen")
    suns_fury.png               the Sun's Fury (the CME's arrival)
    first_collision.png         the first collision of the cascade
    destroyed_10.png            10% of satellites destroyed
    destroyed_50.png            half of all satellites destroyed
    betelgeuse_explodes.png     the supernova's breakout
    betelgeuse_fades.png        the supernova fades below the star it was
    explode_warning.png         the warning before the first breakup before the Sun's Fury

The shipped files are PLACEHOLDERS (2026-11-18): one in-app capture of each event's own scene (HUD hidden), cropped
to its centre 3:1 and scaled to 960 x 320, no text. Replace any of them with art of the same name. To regenerate them
(one harness launch, then the crop):

    python tools/harness/run.py tools/harness/scripts/event_banners.satcmd --quiet --out harness_runs/event_banners
    tools/harness/.venv/Scripts/python tools/make_event_banners.py harness_runs/event_banners

A new file shows the next time that window opens (no rebuild needed in the exe's own assets/events folder; in the
source tree a build copies it there).
