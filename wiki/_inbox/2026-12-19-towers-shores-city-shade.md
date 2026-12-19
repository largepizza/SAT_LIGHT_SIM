---
date: 2026-12-19
slug: towers-shores-city-shade
issue: issue_20261219_114215, issue_20261219_124207, issue_20261219_125614
branch: qa/20261219/wave
areas:
  - launches (Starship returns)
  - terrain (lakes, shorelines)
  - clouds (night lighting)
---

# Free towers for returning ships, inland lake shores, and city light shaded by low decks

- A returning Starship is caught only by a tower no launch needs from 45 min after a lift-off (its booster) to 35 min
  before the next, and that no other ship is caught on within 35 min. Ships choose in a fixed order (4-day blocks of
  launches, even blocks first, a hash inside a block), so the schedule stays a pure function of time. Over a week of the
  2040 schedule (280 catches): through a held ship 14 -> 0, onto a booster 25 -> 0, onto another ship 97 -> 0.
- Lakes in rough terrain: on narrow land between two shores the 0.25 m/m shore ramp applies (the raw elevation stood at the
  waterline as spikes up to ~450 m at Lake Powell), and the procedural relief fades in above the lake's own level, not only
  the sea's, so a bank is not dug below the water beside it.
- City light on the underside of a cloud passes through the cloud decks below it first (diffuse transmission from the
  cloud-over-the-ground map, no extra marching), also in water reflections. Bases under 1 km are not shaded.
