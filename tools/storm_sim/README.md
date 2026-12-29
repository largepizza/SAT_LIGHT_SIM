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
- Trigger: patches of ground heat and vapour flux (`heat x y rx ry H LE from until ramp`), gusty in 1 km blotches.
- Sponges: the top 3 km, and a rim (`edge`) towards the undisturbed air, because the domain is periodic.

## Output
`<out>/storm.json` + `<field>_%04d.f16`, format: storms/FORMAT.md of the wave (qc, qi, qr in kg/m3; u, v, w over the ground in m/s; positions are
in the moving frame, `move` says how fast it goes). `coarsen 2` averages 2x2x2 cells; `fine 1` also writes qc and qi at full resolution to `<out>_fine`.
qr is rain AND falling ice: draw it as rain under the base, never as cloud (it makes a smooth funnel where the trunk was).
`side_*.ppm`, `top_*.ppm`: a quick look; `sheet.sh` makes contact sheets of them.

## Long runs
- `restart_every` (seconds of wall time, 900) writes `<out>/restart.bin`; go on with `restart=last`. `save_at t` writes `branch.bin`; another
  folder with other frame spacing starts from it with `restart=<file> new_frames=1`.
- `refine=<branch.bin>` starts from a run on cells twice as wide: compute the cloudless first 20 minutes coarse.
- `pause.py hold|go <exe>` stops and wakes a run without losing it.
- 6 threads at normal priority (`threads`, `low_priority 1`).

## Adding a storm
Tune at 250 m first (3-5 min): look at `sheet_side.png` beside photographs. Then 125 m with `coarsen 2`, `fine 1`.
