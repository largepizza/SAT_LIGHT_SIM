# Reflect Orbital sites on a phone

- Planetarium on a phone draws the solar parks (the same rows, blocks and glass as the desktop's: `include/solar_parks.glsl`) and the light of
  the mirrors on the ground, as at most 12 pools, one for each site (`SatelliteSim::fillPhonePools`, `sat_sky_phone.frag`). Before, neither was
  in that shader.
- The beams' lines end at the height of their target's ground instead of the sea's level, and are dimmed by the air between the eye and the
  beam only. Before, a line in front of the ground was dimmed by a ray's whole way through the Earth's air, so beams showed against the sky and
  not from the air or from orbit.
- Left out on a phone: panels on city roofs, a pool of light on the sea, the shafts' volume.
