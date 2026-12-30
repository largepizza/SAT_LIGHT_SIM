---
pages: [rendering/sea.md]
code: [shaders/sat_sky.frag, shaders/cloud_v2_searefl.comp]
---
## Now
Flares brighter than magnitude -4 to -5 and the Reflect Orbital beams are mirrored on rough water through a 256 x 256 map of the sky, eight facets a pixel round the
drawn wave normal. Calm water (slope deviation under 1.5 degrees) keeps point images. The mean light is within 8 % of a ray-traced sea at 2.5 to 50 degrees below the
horizon. Once beams and flares light the water with more than one full Moon, flares are drawn on the beams' display scale (`bvSiteScale`); a flare outside the frame
takes the clouds of the beam nearest to it. The sea's cloud reflection includes the beams' light on the clouds. Settings: `clouds.ocean_sea_glitter` (1),
`clouds.ocean_lamps_stand` (1), `clouds.ocean_sun_lost_waves` (0).

## History
2026-12-30: satellites were round spots on the sea, placed without the drawn waves.
