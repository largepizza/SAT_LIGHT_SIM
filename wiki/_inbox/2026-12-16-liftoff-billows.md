# Lift-off billows, steady plumes (issue_20261216_204809)

Pages: launches / rocket plumes, rendering (plume bricks).

- The lift-off cloud is a ray-marched volume ("plume brick") near the pad: puffs follow a radial wall jet out of the flame
  diverter's ends (Starship pads) or the trench's mouth, lobes are carried by a flow map, lit by the Sun, sky, ground and
  the burning engine. Within 14 km of the pad; the Gaussian list draws it beyond 20 km. The steam evaporates over 45-60 s.
- Exhaust that hits the pad is no longer also drawn at nozzle height.
- The acoustic ripples and the additive steam ring are REMOVED (the 2026-12-16-rocket-plumes-fx note describes them).
- The young exhaust's position follows its own emission time: the 0.67 Hz pulse near a climbing rocket is gone
  (10.06 -> 0.13 grey levels).
- The near-field plume effects no longer lag the rocket when the observer moves (buffer mirrored per frame in flight).
- Engine light on rocket hulls: a sphere light clipped at the surface's horizon instead of a linear wrap.
- Reference: docs/subsystems/launches.md "The lift-off cloud is a brick".
