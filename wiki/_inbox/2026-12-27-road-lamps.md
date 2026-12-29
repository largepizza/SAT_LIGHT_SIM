# Street lamps in rows, cars at night

- Pages: city lights, real streets, the phone version, settings (Display).
- Close up a street's lamps stand in even rows (sides in turn, the outer edge of a one-way carriageway, fewer on side streets), white on main roads, amber in some of
  the blocks between them, with a few faint windows on the lots and no scattered points on the road. `clouds.city_road_lamps` (on), "Street lamps in rows".
- Cars by night on the same streets, from the simulated time alone: density by road class and the hour of the Sun's day, side of the road by country, an even stream of
  light from 60x on. `clouds.city_cars` (on), "Cars at night"; `clouds.city_cars_gain`.
- The cars move evenly: placed on the mean of the road's line over 12 m to both sides, on the ground by a series (a GPU's sine is up to a metre off at the Earth's
  radius).
- Sources: `docs/subsystems/terrain.md` "Real streets" and "Cars", `SatelliteSimStreets.cpp`, `SatelliteSimCars.cpp`, `road_cars.vert`, `sat_sky_phone.frag` `cityOf`,
  `sat_sky.frag` `cityLightStreets`.
