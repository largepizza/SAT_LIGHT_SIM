---
date: 2026-12-19
slug: lightning-kessler-city-sun
issue: issue_20261219_190406, issue_20261219_185732, issue_20261219_193137, issue_20261219_194209
branch: qa/20261219b/wave
areas:
  - weather (lightning)
  - harness commands
  - kessler (performance)
  - meteors
  - photo mode (city lights)
  - clouds (temporal resolve)
---

# Lightning as it happens, a faster Kessler cascade, city lights behind cloud, no boxes round the Sun

- Lightning: the 0.3 s hold of each flash above 30x and the 0.35 floor for a channel seen through rain are removed
  (simulation/weather.md and development/harness.md describe both). Rain and cloud hide a channel by the cloud
  composite's transmittance alone. Harness: `lightning hold`, `lightning color rain_floor= rain_above_m=` and
  `lightning stats` -> `frames_channel_held` no longer exist.
- Kessler: the dust clouds' events are unpacked once into a cache and ranked in parallel. At day 1544 the fill takes
  3.2 ms (was 12.9) standing still and 4.4 ms (was 17.6) boosting; what is drawn is unchanged.
- Meteors: while the eye moves more than 30 km in a frame only fireballs and bolides are drawn.
- Photo mode: a city light drawn as a point is multiplied by the transmittance of the cloud and fog in front of it, and
  not drawn under 2 %. `sensor state` -> `city.behind_cloud`.
- Clouds: clear sky's transmittance in the temporal history returns to exactly 1 (it could stay 0.5-2 % short after a pan
  or zoom, which showed as bright boxes in the Sun's aureole).
