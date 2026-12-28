# Street lamps in rows

- Pages: city lights, real streets, the phone version.
- Close up a phone draws a street's lamps in even rows (sides in turn, the outer edge of a one-way carriageway, fewer on side streets, one colour a square km) and no
  scattered points on the road. `clouds.city_road_lamps` 1 / 0, -1 = on a phone alone; the desktop's default is unchanged.
- Sources: `docs/subsystems/terrain.md` "Real streets", `SatelliteSimStreets.cpp`, `sat_sky_phone.frag` `cityOf`, `sat_sky.frag` `cityLightStreets`.
