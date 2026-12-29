# storm_sim: thunderstorms from the equations of motion

An offline program. It integrates moist air on a grid, from the first cumulus over a heated patch of ground to the
dying anvil, and writes the cloud as volumes for the bench (`tools/storm_bench`) and the bake (`tools/storm_bake`).
No part of it ships with the app.

    build.bat                                     (MSVC 2022, no dependencies; build.bat <name> AVX512 for a second exe)
    out\storm_sim.exe cases\tune.txt              (a case file: one "key values" per line, # comment)
    out\storm_sim.exe cases\tune.txt qv0=14 out=out/moist wind... (key=value,value replaces the key)

## What is solved
- Anelastic Euler equations (Lipps and Hemler) on a staggered grid with equal cells. RK3 in time, 5th-order upwind momentum in
  flux form, pressure by a Hartley transform in x and y and a tridiagonal solve in z. Stages 1 and 2 use the last step's
  pressure (`lag_pressure 0` solves all three).
- Scalars (potential temperature, vapour, cloud water, cloud ice, rain, falling ice): one PPM step per direction with
  the Colella-Woodward limiter, sweep order reversed every step, Easter's (1993) mass bookkeeping: a constant stays constant.
- Phase changes: saturation adjustment for cloud water; freezing from -10 C, complete at -38 C; ice grows and sublimates at the
  rate of crystals of one mean mass (`ice_radius`), so thin ice lasts and frays; Kessler rain; one class of falling ice.
- Unresolved mixing: Smagorinsky-Lilly (`smag`); cloudy air mixes as if neutral. The upwind schemes add their own.
- Sounding after Weisman and Klemp (1982), changed by `qv0`, `theta_trop`, `tropopause`, `mixed_layer`, `rh_*`, `cap`; wind by `wind z u v`
  points, seen from a frame that moves with `move`. The first log line gives CAPE, cloud base and neutral level.
  `stable z dtheta depth` adds a stable layer (the storm pauses under it), `rh z fraction` points replace the humidity curve.
- Trigger: patches of ground heat and vapour flux (`heat x y rx ry H LE from until ramp`), gusty in blotches of `heat_blotch` metres that change
  over `heat_period` seconds (`heat_noise` strength), with a cell-by-cell grain (`heat_grain`) that trips the turbulence.
- End: an ordinary storm dies when its patches stop. A supercell does not: `feed_end from tau below fraction` dries the low-level air.
- Sponges: the top 3 km, and a rim (`edge`) towards the undisturbed air, because the domain is periodic.

## Output
`<out>/storm.json` + `<field>_%04d.f16`, format: storms/FORMAT.md of the wave (qc, qi, qr in kg/m3; u, v, w over the ground in m/s; positions are
in the moving frame, `move` says how fast it goes). `coarsen 2` averages 2x2x2 cells; `fine 1` also writes qc and qi at full resolution to `<out>_fine`.
qr is rain AND falling ice: draw it as rain under the base, never as cloud (it makes a smooth funnel where the trunk was).
`side_*.ppm`, `top_*.ppm`: a quick look; `sheet.sh` makes contact sheets of them.

`ex` is water beyond saturation, negative in clear air: its zero crossing is the cloud's edge inside a cell. Make distance fields from it, not from
qc (which jumps from cell to cell and gives stairs).

## Long runs
- `restart_every` (seconds of wall time, 900) writes `<out>/restart.bin`; go on with `restart=last`. `save_at t` writes `branch.bin`; another
  folder with other frame spacing starts from it with `restart=<file> new_frames=1`.
- `refine=<branch.bin>` starts from a run on cells twice as wide: compute the cloudless first 20 minutes coarse.
- `pause.py hold|go <exe>` stops and wakes a run without losing it.
- 6 threads at normal priority (`threads`, `low_priority 1`).

## Adding a storm
Tune at 250 m first (3-5 min): look at `sheet_side.png` beside photographs. Then 125 m with `coarsen 2`, `fine 1`.


## What makes a storm look right (found by trying)
- A warm bubble or a strong steady patch gives one column that climbs in one go at 9 m/s and an anvil on a stalk. Real storms climb in steps
  of 2 to 4 turrets: weak pulses of heat every 10 minutes that wander over 8 km, moderate CAPE (1200-1400), a stable layer to pause under.
- Towers on separate thin legs: too little shared cloud under them. Humid air to 3 km (`rh`), a weak lid at 3 km and one broad patch under
  all pulses give a field of low cumulus first, and one base later.
- `smag` 0.18 (the textbook value) leaves smooth pillars at 250 m; 0.07 at 250 m and 0.04 at 125 m let turrets break up without ripples.
- Humid low air has a price: from about minute 95 the cold outflow lifts it into a ring and a field of new cumulus that never stops. `feed_end`
  from minute 92 prevents it. Run a recipe to its END at 250 m before paying for 125 m, and use `save_at` before every phase that may need another try.
- Keep the storm 10 km from the rim: the sponge cuts an anvil that reaches it into a straight edge.

## Checks
- `cases/closed_box.txt`: water in a box without sponges (error 4e-7 after 70 minutes). `cases/dry_bubble.txt` + `check_bubble.py`: a dry thermal against impulse theory (speed 5.5 m/s, theory 5.4).
- The log's `div` column (divergence left after the pressure solve, relative) and `water err` (rim and top sponges exchange water, so it is not zero in a storm).
- `tools/storm_bench/bench.py all <storm> --out DIR`: shape and evolution against numbers from the literature.

## The storms (6 threads, other programs running)
| case | cells | storm minutes | wall time | usable |
|---|---|---|---|---|
| steps125 (125 m; start: a 250 m run to minute 40) | 384x320x144 | 40-180 | 98 min | whole life; east tip touches the rim at minute 170 |
| steps125 with `n=192,160,72 dx=250 fine=0 coarsen=1 smag=0.07` | 192x160x72 | 0-180 | 8 min | whole life, smaller anvil |
| multi250 | 320x216x72 | 0-180 | 15 min | to frame 115, then the anvil meets the rim |
| shear250 | 192x160x72 | 0-140 | 7 min | whole life |
| superwide250 | 576x384x72 | 0-165 | 57 min | to frame 130, then the plume leaves the box |
| supercell250 | 480x256x72 | 0-175 | about 60 min | to frame 120; use superwide250 |
