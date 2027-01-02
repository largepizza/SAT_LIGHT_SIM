---
pages: [simulation/reflectors.md]
code: [src/simulations/SatPhotometry.cpp, src/simulations/SatelliteSim.cpp, shaders/sat_orbit.comp]
---
## Now
A Reflect Orbital mirror serves one target site for its whole pass: from the moment it climbs over the minimum beam elevation (20 degrees by default) at the site until it drops under it again, about 8 minutes. Where passes over several sites overlap, the mirror takes the one with the highest score (light delivered at the middle of the pass, time of night, size of the solar park, and a fixed liking of its own). Between two sites it is dark for at least 90 seconds (Settings > Clouds, "Mirror dark time between sites"): its light fades out on the site, and it turns edge-on to the Sun and then to the next site without its light crossing the land. The choice is computed from the time alone, so it is the same when time runs backwards.

A real mirror would flash observers on the ground for an instant as it leaves a site; the simulation leaves that out.

## History
Until 2027-01-02 each mirror chose again every 60 seconds (the "target lock window"), and its light was dragged over the land at each change.
