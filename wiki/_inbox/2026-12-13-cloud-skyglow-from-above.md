---
pages: [rendering/clouds/march.md, rendering/cities.md]
code: [shaders/cloud_v2_march.comp]
---
## Now
At night a cloud near a city is lit by the city twice: from below, the city's light entering the base and climbing
through the cloud, and from above, the glowing sky over it (the same light-pollution dome the sky draws, sat_sky.frag
`accumCity`). The light from above is the dome's mean radiance over the upper hemisphere at the sample's height,
`cityBrightness(night map, mip 3) x H_R e^(-h / H_R) x 2.2 x 0.758 x 2e-7` (`kCityDomeUp` = 2.67e-3; 2.2 is the
hemisphere's mean air path in scale heights), taken like the sky light (half the sphere x "Sky light gain", through
the cloud above). Over dark land it is the night map's faint base only. Photo mode's physical render takes none (its
background model holds the skyglow).

## History
2026-12-13, issue_20261213_013725 "Does cloud skylight term include skyglow": the march's light from above held only
the natural night sky and the Moon, so thick tops over Tucson were dark silhouettes against a sky that is 83-95% city
dome at the horizon. Top / adjacent sky 0.08 / 0.10 / 0.37 -> 0.14 / 0.21 / 0.46 (target 0.12-0.31 from albedo x
the hemispheric mean). Dark site unchanged, day unchanged, Sun -6 over a city +8 levels on cloud (the sky draws the
dome there too). March 12.62 -> 12.57 ms (A-A 12.71), 255 registers.
