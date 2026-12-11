---
pages: [simulation/reflectors.md]
code: [shaders/sat_orbit.comp, src/simulations/SatPhotometry.cpp]
---
## Now
A Reflect Orbital mirror with no eligible site parks knife-edge to both the Sun and the Earth (`idleStowIdeal()`):
its normal is `normalize(sun x nadir)`, so the film plane holds the Sun line and the vertical. Edge-on to the Sun it
reflects no sunlight; with a horizontal normal, a ray from any ground point (climbing at least the 24 deg horizon dip
at 600 km) leaves the film still climbing, so no observer sees the Earth in it. With the Sun on the nadir line (over the
subsolar point, or in the Earth's shadow) the rule is undefined and the mirror turns about the Sun line there; the
roster's dawn-dusk SSO never comes within 54 deg of that (max 0.076 deg/s along the orbit). What an idle mirror still
shows is its sunlit booms and bus, mag ~4-6 overhead.

Measured over the roster's 5,000 mirrors (CPU evaluator, nights of 2036-03-20 / 06-25 / 12-21, Tokyo-W and Cerro
Pachon, user reflector settings): idle mirror-hours brighter than mag 3 above 10 deg, twilight | dark, 386 | 18 with
the old film-down stow, 0 | 0 now, 407 | 43 Sun-facing.

## History
2026-12-10 (issue_20261210_183029): the 2026-12-06 stow took the nadir projected off the Sun line, i.e. edge-on to the
Sun with the film facing the ground; the sunlit Earth mirrored in 2,819 m^2 of film made idle mirrors mag 0-2 at dusk
(the reported one 1.35, 85% earthshine; now 5.23). The reporter's alternative, facing the Sun, was measured and
dropped: part of each orbit the film still faces the sunlit Earth (more mag < 3 mirrors than before) and it takes the
full sunlight pressure (~0.024 N on 2,819 m^2). The knife-edge stow's own cost, were it real: in the dawn-dusk orbit its
normal is near the velocity, so the sail faces the airflow (orbit-mean |n.v| 0.94 vs 0.07 film-down, ~0.026 N at
600 km at mean solar activity), and the mean slew from tracking to stow is 95 deg (66 film-down, 45 Sun-facing).
A zero-drag alternative was also measured and dropped: edge-on to the airflow, the normal along the orbit normal
tilted 10-15 deg toward the zenith. It reflects the Sun safely into space (>= 8.6 deg above the limb) and shows the
ground only sky, but the Sun-lit film's 0.8% diffuse scatter makes it mag 1-2 (252 | 27 mirror-hours brighter than
mag 3, against 0 | 0 for the knife-edge stow).
