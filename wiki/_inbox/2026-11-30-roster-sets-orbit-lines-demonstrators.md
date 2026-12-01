---
pages: [modding/constellations.md, modding/satellite-models.md, simulation/orbits.md, accuracy/validation.md, "new: simulation/demonstrators.md"]
code: [src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSimOrbitLines.cpp, src/simulations/SatModel.cpp, shaders/orbit_line.vert, shaders/sat_orbit.comp, data/constellation_sets/, tools/make_demo_models.py, tools/benchmarks/demo_sphere_check.py]
---
## Now

**Roster sets.** A roster set is a second roster file, `data/constellation_sets/<id>.json` (same schema as
`constellations.json` plus `label`, `note`, `order`), that a player switches to in Settings > Constellations > Roster
or with the harness command `roster set <id>|main`. Three ship: `demo` (Demonstrators, 5,040 satellites),
`mirror_disk` (2,000,000 flat mirrors on a dawn-dusk disk) and `bench_10m` (10,000,000 geometry-model satellites).
Only the active set is flown; the others cost nothing per frame. A switch rebuilds the roster in 0.09 s (demo),
0.4 s (2M), 2.7 s (10M) and 0.9 s (back to the main 1.38M) on an RTX 3070 Ti. The main roster is bit-identical
after a round trip, so the Sun's Fury keeps its shipped precompute there; in any other set the Kessler world is
computed live and never cached. A Disk entry with `align_terminator` takes `ltan_h` (18 = dusk node, 6 = dawn node).

**Demonstrator models** (`demo_*.json`, written by `tools/make_demo_models.py`): a flat mirror with a dark back
(normal 35 degrees from nadir toward the Sun: reflection 20 degrees past nadir on the night side), the same mirror
held at normalize(sun + nadir) (reflection straight down; flares only, no beam), a Lambert white plate edge-on to
the Sun and facing the Earth (earthshine alone), a two-mirror satellite (reflections 15 degrees ahead and behind),
a matte sphere and a polished sphere (5 m, `"subdivisions": 3` = 1280 facets). Checked in the app at
2036-03-02T03:00Z: an observer at the predicted ground point reads magnitude -12.7 from the flat mirror (-2.0 at
30 km), -11.7 from each of the two-lobe mirrors at its own point (+3.8 between them), -13.0 directly below the
45-degree mirror; the white plate reads zero direct sunlight and magnitude 3.4 from earthlight.

**Spheres against the closed form** (`tools/benchmarks/demo_sphere_check.py`): the matte sphere is within 0.008 mag
of the Lambert sphere's phase curve to 120 degrees of phase, 0.013 to 140, 0.028 to 160. The polished sphere
(roughness 0.1) is within 0.09 mag of F r^2 / 4 to 120 degrees. A material with `specular_f0` 0 has no specular
term at all.

**Orbit lines.** Each constellation has an Orbit toggle (the ORB pill, `"orbit_lines"` / `"orbit_color"` in the
roster file, `orbits "<name>" on`) that draws a ring along each of its orbital planes; the Lines row adds the
terminator and the equator (settings.json `orbit_lines`: `terminator`, `equator`, `reference_alt_km`, `width_px`
1.5, `opacity` 0.85). A sun-synchronous entry with its lines on shows its angle off the terminator, and
`orbits next "<name>" align|extreme` jumps to the next date it is smallest or largest. For the 565 km bands in
2036: the dusk-node band is 3.0 degrees off on 1 March and 31.1 degrees on 20 June; the dawn-node band 0.4 degrees
on 9 April and 31.1 degrees on 22 December; a band more than 23.3 degrees off crosses the Earth's shadow (dusk
band 3 May to 9 August, dawn band 4 November to 7 February).

## History

- A 320-facet sphere with the `mirror` preset glints facet by facet (+-1 mag between views): a curved facet's
  intrinsic spread makes each lobe about 0.4 of the facet spacing wide at any subdivision. The demo sphere is
  polished metal (roughness 0.1) for that reason. The mapping itself is unchanged.
- `specular_f0` 0 used to keep Schlick's grazing-angle rise: the matte sphere read 0.17 mag over the Lambert curve
  at 130 degrees of phase and 0.7 at 150. No shipped material had F0 = 0.
- `roster add` stopped at 32 entries (the old mask width) with 30 shipped; it takes 256 now.
- Geostationary members' phases were solved at the build's sim time, so a roster rebuilt later in a session
  differed in float bits from the first one and missed the Kessler prebake; they are solved at the first build's
  time on every build.
