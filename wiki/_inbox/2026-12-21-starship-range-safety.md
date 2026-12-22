---
pages: [simulation/launches.md]
code: [src/simulations/SatelliteSimLaunches.cpp, data/launch_corridors.json, tools/make_launch_corridors.py, tools/range_safety.py]
---
## Now
Starship launches are planned a day at a time (`manifestOf`). A launch's day follows from its satellites' arrival; its
range, minute, azimuth and pad are chosen together with the rest of the day's launches for the least of: the people under
its impact point (a baked expected-casualty proxy per corridor), the steering, how busy the range is, and how close the
other launches are. Launches from one airspace keep 8 min apart where the window allows; a pad rests 3 h. A returning ship
picks the best pass over any tower within 5 days: clear of people, of lift-offs and of other catches, and north-bound for a
polar orbit so it does not come down across the United States. Everything is a pure function of the simulated time.
Over 42 days of late 2040 (41 Starships a day) 24 % of ascents have an impact point that crosses populated land, for 0.9 s
on average; at most 10 leave in any hour; no pad is reused within 3 h and no tower takes two catches within 35 min.
Default bookmarks: Twilight Starship Launch is 2040-12-09 12:12 UTC, Starmind Deployment 2040-12-08 02:38 UTC.
Other rockets still take the next pass over a pad.

## History
Until 2026-12-21 every launch took the next pass of its orbit over a hashed pad, and every ship the first pass over a tower
in 72 h: 75 % of ascents crossed populated land (3.5 s), 15 left in the busiest hour, some seconds apart from one airspace. Sun-synchronous launches still gather at dawn and dusk, because their planes pass over then.
