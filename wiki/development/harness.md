# Automation harness

The harness is a small command language that drives the running app: put the observer anywhere, set the time
by the Sun's elevation, change any setting or knockout bit, select or fly to satellites, jump to launches and
re-entries, storms and fires, then capture screenshots (each with a JSON record of the exact state), record videos,
dump the UI layout, sample GPU and CPU timings, render the audio, play camera paths, or expose the photo-mode
sensor and read its electrons back. Scripts are deterministic: running one twice gives
bit-identical images.

It is **the way to launch the app** during development, for people and agents alike. A harness run exits on its
own, runs muted in its own user data folder (it never reads or writes your `settings.json` and cannot trigger
crash recovery on your next launch), and leaves captures, state, layout dumps and timings to check. Use it for
anything that needs the real renderer: shader and terrain changes, image A/B comparisons, performance, UI
layout, camera shots, launch and debris behaviour. Work that does not need the renderer (photometry, orbits,
benchmarks) belongs in [SatModelTool](tools.md#satmodeltool), which is faster and runs in CI.

How a change *feels* (camera motion, input, audio, a menu's ergonomics) is still for a person to judge.

This page explains the harness and summarises its commands by family. `docs/HARNESS.md` is the complete
reference, with every argument and every `state` field; keep it and `kHelp` in step with `harnessExec()`.

## Launch spacing

!!! warning "Invariant"
    Never relaunch the app back-to-back. `run.py` and `live.py start` wait until **30 s have passed since the last
    app launch and the last app exit**, and until fewer than **one** app process is running on the machine
    (`tools/harness/launchgate.py`). The gate's state is machine-wide (`%LOCALAPPDATA%/SatLightSimHarness`), so
    agents in separate git worktrees share it, and the running count comes from the process list, so a person's own
    app counts. Waiting launchers are served first come, first served through ticket files in
    `%LOCALAPPDATA%/SatLightSimHarness/queue/` (refreshed every 2 s; tickets older than 20 s are reaped).
    `run.py --cooldown S` overrides the spacing and should not be set to 0 by habit;
    `SATLIGHT_HARNESS_MAX_APPS` overrides the process cap (default 1). For many small batches, start **one** app with
    `live.py start` and `send` commands to it rather than looping `run.py`. Every launch costs startup time and
    carries some risk to the development machine (`docs/FREEZES.md`).

`tools/run_latest.py` starts the existing `build/Release` executable interactively for a person (no script, the
shared `user_data/` settings) through the same gate, and records its exit so harness runs space themselves after it.

## Quick start

```bash
cmake --build build --config Release --target SatLightSim     # Release: PNG encoding in Debug is very slow
python tools/harness/run.py tools/harness/scripts/smoke.satcmd
python tools/harness/run.py -c "observer lat=46.55 lon=7.98 agl=50; time sun 10 rising; camera az=200 el=5; wait settle; capture alps"
```

`run.py` prints the run folder, one line per command (`ok` and a message, or `ERR` and the reason), the
captures written and a status line. It exits non-zero if the app crashed, timed out, or any command failed.

The Python tools that analyse images and audio need a virtual environment once:

```bash
py -3 -m venv tools/harness/.venv
tools/harness/.venv/Scripts/python -m pip install -r tools/harness/requirements.txt
```

`run.py`, `live.py` and `reports.py` themselves use only the standard library.

## Ways in

| Front end | Use | How |
|---|---|---|
| `tools/harness/run.py <script>` | batch: one script, one process, exits when done | `-c "cmd; cmd"` for inline commands |
| `tools/harness/live.py` | many small batches against one running app (no startup per batch) | `start`, `send "cmds"`, `send -f file`, `status`, `stop` |
| the console in the app | a person typing the same commands | the backtick key toggles it; Enter runs, Up/Down history, Esc closes |
| executable flags | anything else | `SAT_LIGHT_SIM_V_*.exe --script f.satcmd --out dir` |

Executable flags: `--script <file>`, `--live <dir>`, `--out <dir>`, `--window WxH` (default 1600x900),
`--settings <settings.json>` (start from these settings, copied into the run folder), `--user-data` (use the
normal user data folder instead of the run folder), `--fixed-dt <s>` (default 1/60; 0 = real time),
`--timeout <s>` (watchdog), `--stay` (keep running after the script), `--sound` (a real audio device). Unknown
flags are an error, so a typo never silently runs the normal app.

`run.py` adds `--exe`, `--config` (default Release), `--quiet`, `--cooldown`, `--forensics` (records GPU and
CPU telemetry for freeze investigations), `--boot-screen on|off`, `--boot-capture`, `--boot-chooser N` and
`--boot-safety-ms MS` (the last three are described under [The loading screen in a run](#the-loading-screen-in-a-run)).
It runs the **freshest** `build/<config>/SAT_LIGHT_SIM_V_*.exe`; a build in another tree (`build-win-release/`)
is invisible to it unless passed with `--exe`.

Live mode: `live.py start` launches the app with `--live harness_live/`. Each `send` writes one file to
`harness_live/inbox/`; the app polls the inbox and writes `outbox/<same name>.json` with one result per command.
Captures land in the live run folder that `status` prints.

The console, used outside a harness run, writes to `harness_runs/console_<time>/` next to the executable, runs
in real time and never exits by itself.

A harness launch also draws a small run HUD in the top left of the window for anyone watching: the run folder and
script, progress (statements run and known, errors, elapsed wall time, app frame), the executing statement with its
`file:line`, and the last finished statement (red with its error on failure). It is omitted on clean captures,
`capture ui=on` frames, `ui=on` video recording, `ui dump` frames, and while the console is open.

## The run folder

```
harness_runs/<stamp>_<script>/
  results.jsonl                    one line per command: src (file:line), cmd, ok, error, frames, wall_ms, result{}
  summary.json                     status: ok | errors | timeout | script_error | closed; counts; commit; log path
  captures/<name>.png              + <name>.json sidecar: the command, size and the full state at capture time
  captures/<name>.layout.json      `ui dump`
  captures/<name>.state.json       `state <name>`
  captures/<name>.wav              `audio record`
  captures/<name>.f32              `sensor dump` (+ <name>.sensor.json), `sensorscene dump` (+ <name>.scene.json)
  captures/boot_NN.png             `run.py --boot-capture`: the loading screen's frames
  videos/<name>.mp4                `video start` / `video stop`, `path play ... video=<name>`
  perf_profiles/profile_log.jsonl  `perf name=...` samples and `sweep` records
  reports/                         issue reports taken with `report shot`
  satlight_log.txt, settings.json, app_stdout.txt, <script>.satcmd (a copy of what ran)
```

Each run starts from the built-in defaults unless `--settings` is given. A capture's sidecar state is taken in
the frame the capture shows. Captures are the final 8-bit tonemapped image, not HDR buffers.

`python tools/harness/gc.py` (a dry run unless `--apply`) deletes run folders older than `--keep-days` (7)
unless they are pinned (`gc.py --keep <run>` writes a `KEEP` file), named in `CLAUDE.md`, `docs/`, `.plans/` or
the agent memory folder, or the live app's current folder. `--slim` thins old recorded frame sequences to every
30th frame.

## Script syntax

One command per line or separated by `;`. `#` starts a comment. Arguments are positional words or
`key=value`. Double quotes group words with spaces (`select const "Starlink Gen1"`). A backslash is an escape, so
write paths with forward slashes.

```
preset High
observer lat=46.55 lon=7.98 agl=50      # Interlaken, 50 m above the ground
time sun -4 setting                      # dusk: the Sun 4 degrees below the horizon, going down
time pause
camera az=280 el=3 fov=60
wait settle                              # let every eased quantity converge
capture dusk
knockout +terrain_march ; wait settle 10 ; capture dusk_noterrain
```

A failing command is recorded with its reason and the script continues; the run's status is then `errors`.

## Commands by family

### Flow and time

| Command | What it does |
|---|---|
| `wait <frames> [maxs=2]`, `wait seconds <s>` | wait N frames (capped at `maxs` wall-clock seconds, default 2, `0` = exact frame count), or wall-clock seconds |
| `limit [cmd=<s>]` | set the default wall-clock budget for subsequent commands that have no `maxs=` or built-in budget (default 120 s; `0` = none) |
| `wait settle [frames] [maxs=2]` (or `settle`) | hold sim time and run 40 (or N) frames at a 0.5 s step (capped at `maxs` wall-clock seconds), so eased values converge (sky glare, the dark-sky dome, mesh fades, beam-light fades, environment probes); the sky's temporal anti-aliasing restarts with it. Use before every capture that follows a change. From orbit, add `wait 90` after it: a settled view from 400 km draws cloud edges blocky until about 90 ordinary frames have passed |
| `wait settle auto [max=160] [min=40] [thr=0.1] [hold=4] [noise=1.5] [maxs=2]` | the same settle, stopped once the image has stopped changing. Every settle frame is copied at a quarter size before the UI and compared with the frames 8 and 32 before it (mean luminance difference, 0-255). A probe counts as settled when its 32-frame difference is under `thr`, or under `noise` times its 8-frame difference: a view's own flicker does not grow with the lag, while a slow drift (shadows filling in, a running mean converging) does and is waited out. It ends after `hold` settled probes in a row and at least `min` frames, else at `max`. About 50 frames for a cumulus, overcast or clear view; storm views and views from orbit usually run to `max` |
| `time set <ISO>` | e.g. `2036-06-21T04:00:00Z` (UTC) <!-- history-ok --> |
| `time sun <el> [rising\|setting]`, `time sun noon\|midnight` | the time nearest now (within 12 h) when the Sun is at `<el>` degrees for this observer |
| `time add <s>`, `time j2000 <s>` | relative, or absolute in seconds since J2000 |
| `time pause`, `time play`, `time scale <1x\|10x\|1m\|5m\|1h\|1d\|1w\|1mo\|1yr>`, `time reverse on\|off` | |
| `log <text>`, `help`, `quit` | `help` prints the command summary (`kHelp`) |

Every command runs under a wall-clock stall guard in `Runner::tick` (`src/Harness.cpp`): a command still `Pending`
past its budget fails with `budget_exceeded`, `budget_s`, `wall_s` and `progress`, increments `budget_failures` in
`summary.json`, and lets the script continue. Long commands have built-in budgets (`photo` and `video stop` 600 s;
`path play`, `bulkexport` and `sweep` 1800 s; `cine play\|export` 3600 s; `perf` `max(default, 30 + 0.5 * frames)` s);
`maxs=<s>` overrides any command's budget (`maxs=0` disables it). `results.jsonl` records each command's own
`wall_ms`.

### Observer, camera and places

| Command | What it does |
|---|---|
| `observer lat= lon= [agl=\|alt=]` | move the observer, keeping the camera heading; ends follow mode. `alt` is metres above sea level (the eye sits at max(ground, alt) + 2 m); `agl` is above the ground, read back from the GPU's detailed terrain (one extra frame). With the depth pass knocked out it falls back to the CPU's coarse DEM, which is off by hundreds of metres on coasts and in valleys |
| `camera az= el= fov= roll=`, `camera look <sun\|moon\|sel\|planet\|star>`, `camera track <...\|off>` | aim (azimuth 0 north, 90 east; vertical field of view 0.5 to 120 degrees; roll banks right in degrees), aim once at a target, or re-aim every frame |
| `inertial [state]`, `inertial on [hold=1]`, `inertial off`, `inertial look ecl_lon= ecl_lat= [fov=]`, `inertial place ecl_lon= ecl_lat= alt=` (any: `occult=0\|1`) | lock the view to the stars (ECI; `hold=1` holds the eye fixed in ECI too; `occult=1` masks the Sun's disc, glare and bloom like a coronagraph) |
| `inertial drag dx= dy= frames= [warp_x= warp_y=]`, `inertial move [fwd= right= up= roll= boost=1]` | drive the real look-button drag (with release cursor warp) and held movement / roll (`roll=-1\|1` for Z / C) / boost inputs, until the next `inertial move`. The movement goes through the real W A S D / Q E code, so it also drives Go to's movement while riding with an object (measure a step with `follow log on`) |
| `beams [list]`, `beams go [rank=1] [dist_km=0] [bearing=270] [agl=2\|alt=] [look=site\|up\|none]`, `beams sats [site=] [n=]` | where the Reflect Orbital beams land now (only satellites above the observer's horizon make beams, so stand in the region first); `go` puts the observer near the rank-th busiest site; `sats` lists the beams one by one (satellite, target, aim error, miss distance, intensity, spot). Frame beams this way rather than by a guessed time and place |
| `eclipse <solar\|lunar>` | the next eclipse after the current time: greatest eclipse, the observer under the Moon or where the shadow axis meets the Earth, aimed at the Moon |
| `aurora`, `aurora next [<kp>]`, `aurora substorm [min=]`, `aurora kp <v>`, `aurora auto` | the aurora's activity, a pure function of sim time; `next` jumps to the peak of the next storm reaching that Kp. Test from a dark site: a city's skyglow hides the aurora |
| `skyevents [state]`, `skyevents events`, `skyevents list <kind>`, `skyevents watch <kind> [n=<k>]`, `skyevents watch <row>` | the Sky events window (`solar`, `lunar`, `conjunction`, `occultation`, `moonglint`, `meteors`, `comet`, `supernova`; `events` waits for the background searches to finish; `watch` jumps into the event at 1x) |
| `meteors [state]`, `meteors count [minutes=60] [lm=6.5] [shower=]`, `meteors force [kind=meteor\|fireball\|bolide] ...`, `meteors go [shower=]` | meteor showers ([Meteors](../rendering/meteors.md)): `state` reports active showers, dimming and time-lapse draw metrics (`timelapse`, `timelapse_interval_s`, `timelapse_exposure_s`, `draws_estimate`, `band_max`); `count` samples rates deterministically without frames; `force` triggers one meteor/fireball/bolide; `go` watches the next peak |
| `comets [state]`, `comets list [days=400]`, `comets watch [k\|great] [days=] [sun_max=-12] [orbit=1]` | comets ([Comets](../simulation/comets.md)): active catalog, particle build stats, and Watch framing (`comets.particles_sync` forces synchronous particle builds) |
| `moonbase [state]`, `moonbase windows [days=730] [limit=] [jitter=]`, `moonbase check` | lunar-base solar-array glints ([Lunar bases](../modding/lunar-bases.md)): visibility, glint windows, and analytic flux check |
| `events list\|state\|on\|off`, `events fire <id> [total=0\|1]`, `events ack [choice=1\|2\|3] [soft=1]` | story event windows and the pre-CME explode warning (off in a harness run until `events on`; `state` reports `clock_from_moment_s`, `now_utc`, `time_reverse`) |
| `drift [default] [phase=<rad>] [rate=<rad/s>]` | the cloud map's drift, the session state a bookmark or snapshot stores; `phase=` gives that phase at the current sim time (set the time first) |
| `snapshot <profile_log.jsonl> [index=-1] [settings=on\|off] [clamp=on] [drift=intro\|default]` | reproduce a perf snapshot ([Snapshots and issue reports](#snapshots-and-issue-reports)) |
| `report list\|info\|load\|shot\|mark\|export ...` | issue reports ([Issue reports](issue-reports.md#harness-commands)); `load` returns `shot_size`, `window_size`, `window_matches_shot` and warns when the harness window differs from the shot's frame size |
| `refraction [rebuild]` | the refraction table round the eye: the air's profile, the horizon, the Sun's refraction and visible share, samples ([Refraction](../rendering/refraction.md)) |
| `bookmark add [name] [id=] [scale=] [paused=]`, `bookmark go\|update\|delete <n>`, `bookmark rename <n> <name>`, `bookmark restore`, `bookmark list` | the Bookmarks window's actions, numbered from 1. `wait 3` after `add` or `update` for the thumbnail. `id=` replaces a bookmark with that id; `scale=` and `paused=` store the clock a Go sets. A run's list starts as the shipped defaults |

### Satellites and selection

| Command | What it does |
|---|---|
| `select sat <index>`, `select const "<name>" [n=<k>]`, `select planet <name>`, `select star <name>`, `select moonbase [<index>\|<name part>]`, `select moon`, `select none` | by roster index, a constellation's member highest in the sky (or its k-th member), a planet, a star, a lunar base, or the Moon itself (as a click on its disc: `state` -> `selection.moon`, `moon_lines`, `moon_visible`, `moon_screen` and `moon_disc_px`, the drawn disc's centre and radius). A satellite destroyed or re-entered by now is an error |
| `select at <x> <y>`, `select pick <x> <y>` | `at` picks a drawn mesh's bounding circle first, else the nearest sprite; `pick` runs the full click chain (comet, Moon-base glint, planet, star, satellite, and the Moon's disc after a glint or a satellite drawn on it) |
| `satstats [state\|open\|close\|sweep <night\|24h\|solstice\|live>\|pin [clear]\|export <csv\|json>] [mag=<v>] [elev=0\|10\|20\|30] [mode=phys\|sky] [group=const\|cat] [inst=rubin\|wide\|deep\|allsky] [tab=counts\|time\|dist] [metric=counts\|trails\|nsb] [xaxis=time\|sun]` | the Satellite Light Statistics panel (`-DSAT_STATS` read-only GPU histogram pass): current counts, 4-sample/frame window sweeps without moving `simTime`, baseline pin/clear, and CSV/JSON exports to `<user data>/exports/` |
| `const list`, `const "<name>"\|all on\|off [highlight=on\|off]` | constellation visibility |
| `roster list`, `roster remove "<name>"`, `roster add "<name>"` | change the roster at runtime ([Architecture](architecture.md#runtime-roster-changes)). Satellite indices move, so the selection, follow, track and viewer are dropped |
| `follow [sat=<i>] [offset=along,cross,radial] [fly=on]`, `follow off [fly=on]` | ride with a satellite (types with a geometry model); `fly=on` uses the UI's animated Go to and its return |
| `follow log on`, `follow log off [name=followlog] [top=12]` | record Go to's camera against the object every frame (offset, view and camera in the object's along / cross / radial frame, distance, the frame's axis); `off` writes `captures/<name>.followlog.json` and ranks the largest per-frame jumps of each with the object kind before and after. A smooth follow through a mission changes the view by under about 0.1 deg a frame; a handover snap or a frame flip reads degrees |
| `follow stay`, `follow return` | the follow HUD's *Stay here* (a free observer where the camera is) and *Return* (back to the default offset; when not following, follow the last object again) |
| `follow toward=observer\|sun [dist=300] [side=0] [lift=0] [look=observer]`, `follow aim=sat` | place the following camera on the satellite's line to the ground observer or to the Sun, aimed at it (the side and flare the observer sees) |
| `track [on\|off]` | the selection panel's Track lock; released by `select none`, `select planet`, `follow` and any explicit aim |
| `cluster [sat=<i>]` | a formation cluster's members' offsets from a satellite and their centroid, for framing a ring |
| `flares "<constellation>" [window=600] ...` | the CPU photometry over every member in the next window: the brightest flare peaks with time, magnitude, direction and contrast, for framing a flare |
| `trace [refine=0\|1] [at=<t_j2000>] [sweep=<s>] [step=0.02] [above=-5] [export=1 [tag=x]]` | retraces the selection's pass as the Trace window does, and opens it: `rows`, `refined_rows` (the rows added round each turn of a ground-site mirror that brings its reflected Sun near the observer, beyond the 400-row grid), `peak_mag` / `peak_t`, `retrace_ms`; at `at` (default now) the nearest row, the plotted curve and the NOW tile's own evaluation; `sweep=` re-evaluates every `step` seconds over at +- sweep (its peak, and `above_s`, the seconds brighter than `above`); `export=1` writes the CSV. [SatModelTool](tools.md#satmodeltool) `--sweep-trace` runs the same check on an exported trace |
| `joints [sat=<i>] [minutes=200] [step=20]` | each child attitude group's joint angle over time (a flip shows as about 180 deg in one step) |
| `viewer [aim=free\|observer\|toward\|sun] [light=live\|studio] [glare=on\|off] [shadows=on\|off] [dist=<radii>]` | the satellite 3D view's controls, for a `ui open viewer` or `ui open info` capture |

### Launches, missions and the deployment era

These drive the systems on [Launches](../simulation/launches.md), [Rocket flight](../simulation/rockets.md) and
[Crew flights](../simulation/crew-flights.md). The jumps set the clock to a moment, place the observer, and leave
time running at 1x; a later `launch select kind=rocket|booster|upper` takes that launch's stage, drawn or not.

| Command | What it does |
|---|---|
| `launch [state]` | planes, batches, rockets drawn, train and retiree satellites up, plume Gaussians, upper stages' timelines, boosters and ships, engine lights, ground clouds, the `launches` CPU bucket by part (`cpu_split_ms`) |
| `launch list [hours=48]`, `launch why [hours=720]`, `launch padstats [hours=168]` | lift-offs ahead; cached batches by program and reason; launches sharing a pad within 90 min |
| `launch range [hours=168] [tracks=1] [vehicle=<id>] [file=range]` | every launch of the next hours, from the model alone, as JSON for `tools/range_safety.py report <json>`: time, site, azimuth, catches, and with `tracks=1` the impact-point and return tracks |
| `launch next [when=any\|twilight\|day\|night] [vehicle=] [pad_dist_m=] [lead=30] [side=1]` | 30 s before the next lift-off, the observer 60 km behind the pad; `pad_dist_m=` instead on the ground beside the pad (the ground cloud, the low trail) |
| `launch deploy [filter=]`, `launch fairing [filter=]`, `launch deorbit`, `launch reentry`, `launch vent`, `launch ship` | the next sunlit deployment, fairing separation, upper-stage deorbit turn, retiree re-entry, propellant vent, or returning ship's entry glow (`day=1` by day); `min_members=` skips small launches. `launch state` -> `entry_plasma[]` lists the entry emitters, `state` -> `observer.follow.cam_along_motion_m` / `default_side_dot` where the follow camera sits against the motion |
| `launch landing [booster=1\|droneship=1] [lead=90] [dist_m=2500] [day=1]`, `launch droneship [vehicle=] [day=1\|night=1]`, `launch ships` | tower catches and landings at sea; the ships at sea |
| `launch crew [station=] [craft=] [event=dock] [lead=60] [follow=1]` | an event of the next crew or cargo flight (separation, phasing, approach holds, docking, undocking, entry, splashdown) |
| `launch pads`, `launch pad <site> [dist_m=600] [az=200] [h=2]` | launch sites and their pad kind at this date; stand by a pad looking at its tower |
| `launch look [stage=0\|1]`, `launch select [kind=...] [nearest=1] [member=<i>] [easing=1]` | aim at a flying stage; select a train member, retiree, rocket, booster, upper stage, ship, fairing half, crew vehicle or re-entry (the selection is a transient: `state` reports `selection.transient`). `kind=train easing=1` takes only a raising member that is easing out of its open-book attitude now, the nearest wherever it is; `state` -> `selection.photometry.rest_ease` (0 open book to 1 the model's attitude law) and `rest_ease_t0` |
| `launch trace [from=] [days=400] [vehicle=] [program=]`, `launch trace key=`, `launch formation key=`, `launch goto key= [t=] [ground=1]` | the mission-operations traces ([below](#launch-and-mission-checks)) |
| `launch check`, `launch jitter [batches=6]`, `launch legacy on\|off` | self-tests: phasing, release and arrival errors, nose turn rates, step continuity through burns and entry, landings, crew flights; how far a raising train member's record jumps at each rewrite |
| `missions [state]`, `missions launch <i\|twilight\|crew\|fury>`, `missions catch`, `missions go <i\|twilight\|crew\|fury\|fury_night> [watch=1]`, `missions ongoing <row> [go=1]`, `missions tab upcoming\|ongoing\|kessler\|reflectors\|mitigation`, `missions reflectors [row=<i>]`, `missions mitigation [focus=starmind\|reflect] [open=1]`, `missions watch <k>`, `missions watch ev=<i>` | the Missions window's rows and buttons ([Missions](../using/missions.md)): `launch` is a row's Watch, `catch` the Launches tab's *Watch a Starship catch*, `go` the plain jumps; `tab kessler` opens the Kessler tracker and `watch <k>` is its k-th latest breakup's Watch (0 the newest; `ev=<i>` is event i of the log, listed or not, as `kessler poscheck` names it); `tab mitigation` opens the Mitigation Lab and `mitigation` switches its focus and returns the lab's numbers; `reflectors` runs the worldwide reflector-site census (`-DSAT_CENSUS`) and lists lit sites busiest first (or runs row `i`'s Watch). `state` also reports each crewed station's fate and, under `tracker`, the tracker's numbers (they publish over about half a second of frames: `wait 60` after opening the tab) |
| `missions milestone [list\|next\|prev\|<i>] [row=]` | the mission timeline of Go to's object or the selection, and the milestone jumps (the keys `]` and `[`) |
| `deploy [state]`, `deploy stats [from=] [to=] [step=30]` | the deployment era: each cohort's satellites deployed and launch rate now; launch counts per program and year from the schedule alone |

`set launches.deployment_era false` shows the final roster at every date, the A/B for anything the era changes.

### The Sun's Fury

| Command | What it does |
|---|---|
| `kessler [state]` | counts now and at the worker's frontier, pieces by class, `clusters` (whole, damaged, dissolving, gone), `blast_hits` (what the last player breakup's debris hit), the dust clouds drawn (`dust.clouds[]`, with `major_vs_vrel_deg`: the uploaded Gaussians' major axis against the pair's relative velocity), re-entries now and ahead |
| `kessler wait [days=<d>] [done] [maxs=<s>]` | hold the script until the background worker has simulated that far past the storm (sim time holds at the frontier, so do this before a `time set` past it). Reports `prebake_hit`, `world_hash`, `cache_source`, `eta_s`, `live_s_per_day`, and fails immediately after 4 s of live computation if the ETA exceeds the remaining command budget |
| `kessler prebake [require=1]` | check the active `world_hash` against the prebakes in `<exe>/kessler_prebake/` (`require=1` fails on mismatch) |
| `kessler breakup <sat\|sel> [kind=explosion\|asat]`, `kessler collide <a> <b>` | a player breakup or collision at the current time; `asat` exists only for testing |
| `kessler select [k=]`, `kessler select dead [k=] [formation=1]` | a piece of the newest player breakup; a satellite dead now |
| `kessler reentry [watch=1]` | the Launches tab's *Watch the next re-entry* |
| `kessler poscheck [n=6] [ev=] [pair=1 [vmax=<m/s>]] [kind=explosion]` | for the latest breakups that made records, the recorded place against where their pieces are: a check that a breakup's dust, tracker marker and Watch sit on its debris. `axes` gives the relative velocity, the drawn pieces' principal axis and the drawn dust's major axis with their angles and screen projections; `pair=1` keeps catastrophic pair collisions (no faster than `vmax`), `kind=explosion` explosions |
| `kessler crossings [hours=24] [n=20] [mates=<n>]` | the collisions of two clusters in the next hours as they will be drawn: how close the two centres pass, how far the projectile's cluster is moved, and the mates hit |
| `kessler fingerprint`, `kessler savecache [out=<dir or file>]`, `kessler mem` | hashes of the mirror's pool, roster deaths and events at the current second (prebake vs live parity); save the event cache; memory breakdown by structure |

See [The Sun's Fury](../simulation/kessler.md).

### Weather, storms and fires

Storms, tropical cyclones, tornadoes and wildfires are pure functions of sim time
([Weather](../simulation/weather.md)), so these commands find an event and set the clock to it.

| Command | What it does |
|---|---|
| `weather [state]` | the Weather window's rows: the featured events, the storms near the observer (`near_slots`) and worldwide, with each row's milestones (`tornado_in_min`, `passage_in_min`) |
| `weather events`, `weather event <tornado\|hurricane\|supercell\|line\|waterspout\|wildfire> [act=0-3]` | run the featured-event search to its end; act on one card (act 0 is its Watch, the others the alternative framings) |
| `weather watch <k>`, `weather go <k> [list=near\|world]`, `weather tornado\|passage [k] [list=world]` | a storm row's Watch (the event already happening, at 1x, in frame); the plain placement; the moment of its tornado or of a line's passage over the observer |
| `weather radar [range=50\|150\|400] [clouds=] [labels=] [loop=]`, `weather tab radar\|storms\|cyclones\|controls` | open the window on the radar and report the last radar frame read back |
| `weather cyclones [basin=0-5]`, `weather cyclone <name\|id\|k\|strongest> [go=near\|orbit\|eye\|landfall] [watch=1] [milestone=]` | the named tropical cyclones: the active ones, a basin's season, the next genesis per basin; framings of one, or a jump to one of its milestones |
| `storms [state]`, `storms list [kind=] [n=]` | the storm objects alive now: kind, place, age, life, towers |
| `storms go storm=<id>\|kind=squall\|mcs\|super [day=1]`, `storms go cyclone=<name\|id\|strongest> [dist_km=] [alt=]` | stand by a storm or a cyclone (`day=1`: the Sun above 20 deg there) |
| `storms cyclones`, `storms season basin=<0-5> year=<y> [track=1]` | the cyclones now; a season's systems, with their tracks every 6 h |
| `storms tornado [spout=1] [dist_km=] [alt=] [el=] [az_from=] [draw=0\|1]` | the next daylit tornado (or waterspout) among the storms alive over the next 12 h, the clock set into it, the observer on its inflow side; `draw=0` hides the funnels for an A/B of what shows through them |
| `fires [world=1]`, `fires go [k] [view=side\|under\|orbit] [dist_km=] [alt=] ...`, `fires look [k] [what=head\|plume] [age_h=]` | the wildfires in reach (`embers`, `near_smoke`, `flame_near_scale`, `flame_max_sub`, `flame_band_nearest`, `points_nearest_m`, `smoke_gaussians`, ground snap); stand by the k-th nearest; aim at its head or its smoke (run `look` a frame after `go`) |
| `biome [<lat> <lon>] [export=<name>]` | the land-cover map at a place (biome, fuel, dust, the season's dryness); `export=` writes the map as a PNG |

`state` reports the weather under `weather`: the storms alive and the towers, shields and index bins uploaded (with
`cpu_ms` and its split), `weather [state]` row `flashes_per_min` and `world_flashes`, `tornado_list` (each funnel's cloud base and the
light it is lit with), the weather cube's re-bake schedule and GPU time (`cube`: `rebakes`, `all_six_bakes`,
`face_lag_s`, `tick_s`, `bake_ms`, `bake_faces`, `rect_bake`, `rect_bakes`, `env_job_ms`), the storm surge at the eye,
and `gpu_hash` / `env_hash`: a checksum of everything the storm buffer gives the GPU, for checking that a change to the
catalog or its indices leaves it unchanged. `clouds_v2.weather_one_face` (no UI) restores the one-face-a-frame bake
schedule as an A/B.

### Settings and rendering

| Command | What it does |
|---|---|
| `get [section[.key]]` | any persisted setting; `get` alone lists them all (the keys are `settings.json`'s) |
| `set <section.key> <value>` (or several `key=value`) | change settings through the same code path `settings.json` loads through ([Controls and settings](controls-and-settings.md#one-read-path-one-write-path)); unknown keys and wrong types are errors; the preset label is unchanged |
| `expect <key\|cine.<path>\|state.<path>> <value> [tol=1e-4]` | fail unless a setting, the open cinematic's JSON or the `state` JSON matches |
| `preset <Planetarium\|Low\|Medium\|High\|Ultra\|Potato\|Custom>` | apply a graphics preset (overwrites knockouts and quality sliders) |
| `vram [replace=0\|1] [margin_mb=<MB>] [rebuild=1]` | the process's video memory: `usage_mb` / `budget_mb` (the OS's budget, which moves with other apps), `vma_alloc_mb`, `pressured` (the frame-size targets were last built within `margin_mb`, 512, of the budget) and `scaled_targets_rebuilt`; `replace=0` switches the automatic re-placement off for an A/B, `rebuild=1` rebuilds the targets now ([GPU conventions](gpu-conventions.md#video-memory-budget)). `state` -> `vram` carries the usage, budget and rebuild count |
| `knockout none\|<mask>\|+key\|-key\|key ...`, `knockout list` | knockout bits by stable key ([Profiling](profiling.md#knockout-bits)), plus `potato_sky` and `lite_sky`; sets the preset to Custom |
| `debugview <name\|off>` | replace terrain, sea or cloud-composite pixels with a debug channel (below) |
| `probe <x> <y>` | what the terrain march does for one pixel's ray: the seed, the seeded march and a march from the eye, the heights at the hit, a 64-sample profile along the ray |
| `exposure [auto\|hold\|fast]` | auto exposure controller: `fast` settles the metered offset deterministically (~45 frames), `hold` freezes it, `auto` uses the wall-time controller |
| `lightning`, `lightning spawn ...`, `lightning stats on\|off\|reset\|[name]`, `lightning goto id=\|t= [at=]`, `lightning map ...`, `lightning color ...`, `lightning ground ...`, `lightning light ...`, `lightning check\|rebuild` | flashes in progress (`trees[].hash`) and thunder sources; manual flash spawn; per-flash rate/budget counting (`captures/<name>.boltstats.json`) and jump to a stroke (`goto`); strike-map counts (`map [minutes=5] [range=<km>] [open=1] [strikes=0\|1]`); live tuning for the stroke's colours and its glow through rain and cloud (`color ... [wet=] [wet_share=] [wet_wide=] [reset=1]`), terrain flash light (`ground level= line= point= rain=`), cloud light (`light`), ground-fit check, and cache rebuild |
| `shaders reload [march=] [resolve=] [lightning=] [composite=] [cdc=] [brick=] [nlc=] [smoke_layer=] [bolt=] [depth=] [sky=] [sky_taa=] [sky_lite=] [weather=] [wg=<X>x<Y>]` | rebuild compute/draw pipelines from SPIR-V on disk (`cdc` occupancy clipmap, `brick` plume bricks, `nlc` noctilucent clouds, `smoke_layer` wildfire smoke, `bolt` lightning draw, `depth` scene depth, `sky_lite` Planetarium SKY_LITE) and report driver Register Count, Binary Size and spill memory (`stats`, `sky_stats`); a bare reload restores the shipped SPIR-V ([Profiling](profiling.md#ab-testing-a-shader-change)) |

Debug views (`debugview`): `normals`, `detail`, `steps` (march steps, blue few to red the budget), `albedo`,
`shadow`, `rough`, `elevzebra` and `distzebra` (stripes every 25 m of elevation and 100 m of distance: broken
stripes mean height or convergence jitter), `erosion`; the terrain lighting term by term (`terms`, `direct`,
`skyamb`, `night`, `moon`, `aurora`, `gates`, `factors`, `skyambraw`, `suntint`, `aofactors`, `day`, `nightmap`,
`geodot`, `sunvis`, `nightsky`, `citylights`), `solar` (solar parks), `pads` (launch pads: ground cover, city
exclusion, lamps); the sea (`oceanrefl`, `oceanfresnel`, `oceanstate`, `oceansurf`, `oceannormal`, `oceanshore`,
`oceanshadow`); the cloud composite (`cloudairsplit`, `cloudtrans`, `cloudrad`, `cloudalpha`); and `mwskymag`, the
sky background the Milky Way is gated on (city glow, twilight, the Moon and the Reflect beams' glow), written as
linear values on the sRGB target (decode a capture with the sRGB curve). `stars skymag [az= el=]` reports the sky
brightness the faint stars' naked-eye limit takes in one direction; the two agree within 0.02 mag. They are not
persisted. The lighting term views write linear radiance (x100) straight into the frame, bypassing exposure and
tonemapping, so `tools/harness/lightscan.py` can decode a pixel back to a number and a hue.

### Captures, state and timing

| Command | What it does |
|---|---|
| `capture <name> [ui=on] [crop=x,y,w,h] [scale=s] [wait=1]` | PNG of the frame (no UI unless `ui=on`), cropped then scaled: `scale<1` box-filters down, `scale>1` enlarges with nearest neighbour for pixel inspection. Writes the state sidecar. The command is done once the frame is read back; the PNG encodes on its thread while the script goes on (the next capture waits for it), and `wait=1` waits for the encode too. The player's screenshot settings do not affect it |
| `video start [name] [fps=] [scale=] [ui=on] [forced=on] [sound=all\|ambience\|off] [encoder=auto\|mf\|ffmpeg] [bitrate=<Mbps>]`, `video stop`, `video state` | record the frames as shown into `videos/<name>.mp4` (H.264). `fps` defaults to the run's fixed step (60), so each app frame is one video frame of sim-real time however slowly the app renders; `scale` of the window; no UI unless `ui=on`. Nothing waits: a frame with no free readback buffer is dropped and the next one repeated. `forced=on` is the player's every-frame recording instead: each frame drawn is exactly one video frame, the frame step is 1 / `fps` whatever the frame took, and the frame thread waits for a readback buffer, so `stop` reports no drops and no repeats. `sound` adds an audio track of every bus (the default) or of the ambience alone. `stop` reports frames, drops, repeats, the encode cost and the file size ([Architecture](architecture.md#video-recording)) |
| `photo <name> [scale=1-4] [frames=N]` | the HQ photo: rendered at `scale` x the window offscreen, clouds at full rate, time paused, settled over `frames` frames; no UI, no sidecar |
| `state [name] [sun_volume=1]` | the full state as the result, and a file if named: time, observer and follow, camera (including `roll_deg`, `cinematic`, `fps_mode`, `fps_live`, `observer.eye_dir_ecef` and `camera_rig`), selection (with the CPU photometry by lobe, the formation's combined magnitude, the mesh glare data, and `gpu_record`: the GPU's display flare, sprite size, glare flare and raw flux), clouds (with `pass_ms`, `eval_count`, `sun_volume.key` and `orbit_gate`, [Profiling](profiling.md#measuring-with-the-harness)), satellites (including `meshes_drawn`), the Moon (with its libration, pole position angle and sub-lunar point), aurora, weather, `sky_quality` (zenith and low-elevation mag/arcsec^2, NELM, ratio), exposure and point adaptation (`exposure.sat_adapt_mag`, with `sat_adapt_lum`, the drawn models' light over their 20 deg adaptation cone, and `sat_adapt_frame_lum`, the same light over the whole frame), `vram`, refraction, launches, Kessler, hints, events, ambience. `sun_volume=1` adds the clouds' Sun transmittance volume, a readback after a drain that costs about half a second and is left out of every other `state` and of the capture sidecars |
| `perf [frames=60] [name=]` | average raw GPU timestamp buckets and CPU buckets over N frames, with GPU total and wall frame-time distributions and the `frames_in_flight` block (uploads, drains, descriptor writes per frame); `name=` also appends to the run's perf log |
| `hitches [top=8] [list=25] [bysum=1]`, `hitches clear`, `hitches threshold <ms>` | the frame-time distribution since the last clear and every frame over the threshold with its largest main-thread sections ([Profiling](profiling.md#frame-profile-and-hitches)); frame times are net of the harness's own work (the `harnessTick` section), so a command's result write never reads as a hitch |
| `sweep` | the automated knockout sweep (about 15 s); returns the whole record |

### Photo mode

Photo mode ([the player's guide](../using/photo-mode.md), [the physical model](../simulation/photo-mode.md),
[the GPU side](../rendering/photo-mode.md)) is a second output beside the eye view: a float32 target holding
photoelectrons per pixel and band. The `sensor` family is its whole control surface, the same state the Photo mode
window edits (`ui open photo`). A stepped exposure is deterministic and does not move sim time (up to 15 sub-steps a
frame, so a 30 s exposure takes a few frames); an ordinary `capture` records the viewfinder.

| Command | What it does |
|---|---|
| `sensor [state]`, `sensor list`, `sensor use <id> [mode=window\|binned] [bin=N] [dx= dy=] [filter=<name>]`, `sensor off` | the instruments of `data/instruments.json`; `use` picks one and sizes the target (at most 4096 px on the long side: a crop at native scale, or the whole sensor at the smallest binning that fits) and turns the viewfinder on; `off` leaves photo mode |
| `sensor point [az= alt=] \| [ra= dec=] \| [sat=<index>\|best lead=<s>] [roll=]` | the boresight (degrees; RA / Dec J2000), or where a roster satellite will be in `lead` seconds; returned both ways |
| `sensor set [track=fixed\|altaz\|equatorial\|sat\|sun] [solar=nd5\|nd3.8\|none] [t=<s>] [fnum=<N>\|wide] [substep=<s>] [seeing=<arcsec>] [sky=<mag>\|model] [stars= planets= sats= bg= nebulae=0\|1] [scene=0\|1] [sunflare=0\|1] [accum=auto\|compute] ...` | tracking, the solar filter, the exposure time (1/32000 s to 86400 s), a camera lens's stop, the sub-step (0.5 s), the seeing, and which sources draw. `scene=1` (the default) renders the scene at the sensor's field and adds it to the exposure; `sunflare=0` leaves the instrument's Sun flare out (the disc stays; `sensor state` -> `sun_flare`); `accum=compute` takes the path of a device without float32 blending |
| `sensor star ...`, `sensor expose [t=<s>] [live=1] [wait=1]`, `sensor clear` | a test source at a position or at the boresight; a stepped exposure (returns when complete), or with `live=1` one that accumulates while sim time runs |
| `sensor stats [x= y= \| ra= dec=] [r=<px>]`, `sensor sats [n=20]`, `sensor dump [file=]`, `sensor png`, `sensor stretch`, `sensor view on\|off` | the target read back (background median against the analytic sky, total, an aperture's electrons and centroid); the truth list of satellite streaks; `captures/<file>.f32` (little-endian float32 electrons, row 0 at the top) with `<file>.sensor.json`; the stretched view and its levels |
| `sensor psf [model=pupil\|gaussian] [defocus=] [focus_um=] [mask=] [vanes=] [blades=] [floor=] [budget=] [far=0\|1] [smooth=0\|1] [ee=<r_px,..>]` | the point-spread function ([Telescope PSF](../rendering/telescope-psf.md)): the pupil model or the Gaussian A/B, focus and masks, the tier floor and budget, and `ee`, the encircled energy inside each radius (an aperture correction is 1 / that fraction) |
| `sensor sky [deep= fill= dso=0\|1] [frac=] [cap=] [once=0\|1]`, `sensor sky stars\|objects`, `sensor sky reload [dir=]` | the deep star tiles, the faint-star fill and the deep-sky objects of an exposure ([Deep star catalogue](../rendering/deep-star-catalogue.md)), its limiting magnitude (`sky.limit`), the star list it drew and the objects in the field |
| `sensor nebula [on\|off\|list] [underlay=0\|1] [feather=] [cache=<MB>]` | the emission-nebula layers and the all-sky H-alpha underlay ([Nebula layers](../rendering/nebula-layers.md)) |
| `sensor cam [state]\|on\|off\|set\|seq n=<subs>\|stop\|wait\|recombine\|view\|export\|stats\|png\|display\|hist\|save\|bench` | the camera: finished exposures become simulated raw frames (shot, dark and read noise, full well, gain, a Bayer mosaic), registered stacks and FITS files under `<user data>/exports/photo/`, on a worker thread; `display` and `hist` are how the frame is shown |
| `sensor meter [mode=average\|centre\|highlight] [comp=<EV>] [auto=0\|1] [apply=1] [shoot=1]` | the light meter: a scene render at the target's field sampled into electrons per pixel per second, its verdict on the current exposure and its recommendation |
| `sensor live [on\|off]` | Live View, the viewfinder redrawn every frame on the GPU (`live_view`: `enabled`, `ready`, `size`, `frames`, `star_count`) |
| `sensor video start [mode=trails\|lapse\|realtime] [source=sensor\|eye] [t=] [gap=] [frames=] [size=<w>x<h>] ...`, `sensor video set\|wait\|stop\|[state]` | photo mode's video export into an MP4, waiting for the file; every `start` begins from the defaults unless `keep=1`. `frame_mean` in the result is the mean level of each frame (the flicker check) |
| `sensor target find <text>`, `sensor target goto <text> [force=1]`, `sensor target [state]` | the target lookup: deep-sky objects, nebula fields, named stars, planets, the Moon, the Sun and comets by name; `goto` points the instrument at the first hit |
| `sensorscene [state]\|render\|probe\|dump\|png\|off` | the extended scene alone as linear radiance in a float32 image (the unit u: a white diffuser under the Sun above the air), with a probe in mag/arcsec^2 and cd/m^2 |

Each gate is a fixed script run through `run.py`, measured from the raw dumps against hand formulas or the
stand-alone libraries, never against the app's own code:

| Gate (`tools/harness/`) | Checks |
|---|---|
| `sensor_gate.py [--accum compute]` | star and sky electrons, trail lengths, satellite streaks, the sky's colours |
| `sensor_scene_gate.py` | the rendered zenith against the sky model within 0.2 mag (dark site, full Moon, twilight, city), cloud and city light, the Moon's disc |
| `sensor_psf_gate.py` | the image against the PSF library's kernels, flux, sub-pixel centroids, spike angles, the tiers' encircled energy |
| `sensor_sky_gate.py` | star lists against `SkyTool field`, catalogue-star photometry, proper motion at the sim's date, deep-sky objects against their catalogue magnitudes |
| `sensor_export_gate.py` | exported FITS files, WCS, noise and stacks, read with astropy (`build/photo_venv`) |
| `sensor_nebula_gate.py` | nebula electrons and positions against the reference reader (`build/dso_venv`) |
| `sensor_light_gate.py` | the sum of an exposure's light: stars drawn plus diffuse starlight against Gaia's counts |

### UI and input

| Command | What it does |
|---|---|
| `ui show\|hide`, `ui scale <0.75-4> [auto=0\|1] [dpi=<x>]`, `ui reset <window\|all>` | HUD visibility and the UI scale setting (`auto=` the window-height factor; `dpi=` pins the monitor scaling factor; `state` -> `render.ui_scale` is the effective value); `ui reset` forgets a window's position and size, so it opens next at its default for the current window size |
| `ui open <settings [tab=Name]\|viewcontrols\|trace\|info\|viewer\|cine\|bookmarks\|reports\|missions [tab=]\|weather [tab=]\|skyevents\|satstats [tab=counts\|time\|dist]\|photo\|console>`, `ui close <name\|all>` | windows (`info`, `viewer` and `trace` need a selected satellite); an advanced tab turns on advanced settings; `close all` includes the Issue reports, Missions and Satellite Light Statistics windows |
| `ui click <ElementId>[:index] [fx=0.5] [fy=0.5] [to_fx= to_fy=] [hold=N]` | move a scripted pointer onto the element (last frame's layout) and click through the real hover and click path; with `to_fx`/`to_fy` it is a drag. A UI-kit element is `Key:index`. The click can also reach the sky picker: re-`select` before opening a window that needs the selection |
| `ui hover <ElementId>[:index] [fx=] [fy=]`, `ui hover off` | rest the scripted pointer over an element without pressing, until `ui hover off` or the next `ui click`: tooltips show in a capture |
| `ui type <text>`, `ui key <enter\|esc\|tab\|backspace\|delete\|left\|right\|up\|down\|space\|.\|,\|home\|end\|w\|]\|[\|f7\|f8\|f9\|f10\|f12>` | keyboard input into the focused text field, else the game; the F-keys take a player's shot (screenshot, screenshot with UI, issue shots, HQ photo) |
| `ui dump [name]` | every drawn rectangle, text, image and layout-only `box` (such as `CineCaption`) with its box and element id, plus checks for clipped, off-window and overlapping text |
| `fps on\|off\|state` | FPS camera mode (starts in menu mode in a harness run; never captures the OS cursor; loaded settings/snapshots keep it off; `state` reports `centre_popup` and `centre_dot`) |
| `mouse move dx= dy= [frames=1]`, `mouse click left\|right [x= y=]`, `mouse aim <ElementId>[:index] [tol=2] [frames=120]`, `mouse scroll dy=<notches>` | FPS look motion, real button clicks (at screen centre in FPS mode, or scripted pointer `x,y` in menu mode; the real OS cursor is ignored via `uiPointerInert`), aiming the FPS crosshair onto a selection popup button, and wheel zoom |
| `pad <a\|b\|x\|y\|lb\|rb\|start\|view\|ls\|rs\|up\|down\|left\|right> [x= y=]` | a gamepad press without a controller, through the context meaning first, else the binding (`start` toggles the virtual cursor; `a` with the cursor up clicks where it points in either FPS mode) |
| `hints on\|off\|reset\|state`, `hints set <gate> [0\|1]`, `hints force <n>`, `hints gap [s=30]` | first-run and contextual hints (off in a harness run until `hints on`; `state.hints` reports `seen`, `log` and `saved`; `pad=0\|1` chooses keyboard or pad labels) |
| `intro [state]`, `intro play [at=<s>] [bench=1] [first=1]`, `intro skip`, `intro notice off` | replay or inspect the opening scene, caption clock, UC1 graphics benchmark (`bench=1`), and light-preset notice (`first=1`) |
| `window <W>x<H>` | resize the window and wait for the new swapchain |
| `overlay text <id> "<text>" ...`, `overlay label <id> "<text>" target=<sel\|sun\|moon\|planet>`, `overlay clear [id]` | screen text, drawn even with the HUD hidden |

### Camera paths and cinematics

| Command | What it does |
|---|---|
| `path clear`, `path key <t> [lat= lon= alt= az= el= fov= sim=<ISO>\|simadd=<s>]` | keyframes at path time `t` (seconds); channels left out inherit from the previous key |
| `path goto <t>` | jump to the path's pose at `t` |
| `path play [fps=30] [record=<name>] [frames=i,j,...] [ui=on] [scale=s] [video=<name>] [vscale=s]` | play the path at a fixed frame rate; `record` captures every frame as a PNG (`frames=` only those frames; the others render at full speed); `video` writes every frame into `videos/<name>.mp4`, lossless, with no PNGs (a 2.5-s 1080p60 path in about 4 s, against 30 to 40 s with `record`). The result carries `gpu_ms_mean` (the cost while moving), `gpu_total_ms_p90`, `gpu_total_ms_max`, the worst frame's buckets and `sat_adapt_mag`, the satellite adaptation of every frame (pumping shows there) |
| `cine new\|name\|shot\|key\|play\|export\|preview\|save\|load\|state\|stop ...` | the cinematic: shots, keys, looks, follow shots, playback and preview or HQ export |

The harness's camera path **is** the current cinematic shot, so a path authored in a script appears in the
in-app Cinematics window and the reverse. Between keys each channel (latitude, longitude, azimuth, elevation,
log altitude, log field of view) follows a cubic Hermite spline with Catmull-Rom tangents; azimuth and longitude
are unwrapped so the path turns the short way. In a follow shot a key holds the camera's offset, its look (`view_sat`) and
its up (`up_sat`) in the satellite's frame, all on one Catmull-Rom spline, so the turn neither stops at a key nor spins
when it passes straight down. A key without `up_sat` plays level. Playback is offline: every frame is exactly 1/fps of path time
and of frame time whatever the real frame rate, and a recording renders exactly one app frame per recorded
frame, so a recording shows the temporal behaviour a player sees. With time paused, `path play` holds sim time
too: `time play` first to measure a sky that moves. `path play ... video=<name>` writes the path straight into an
`.mp4`, and `video start` / `video stop` record whatever the script does between them (a long `wait` in a storm, a
time warp); `ffmpeg -i videos/<name>.mp4 -vf "select=eq(n\,120)" -vframes 1 f.png` pulls one frame out to inspect.
`tools/harness/frames2video.py <dir>/<name> -o out.mp4 --fps 30` assembles `record=` frames with ffmpeg.

`cine` subcommands: `new [name]`, `name <n>`; `shot add [name]`, `shot del`, `shot <n>`, `shot look [clear]`,
`shot follow <sel|index|off>`, `shot ease <0-1>`, `shot simrate <x>`, `shot simnow`; `key [t=]`; `play [shot]`;
`preview <file> [shot=N] [scale=0.5] [fps=30]` (records an `.mp4` preview in motion at `1/fps`, no settling or motion
blur, into one file or `<name>_shotN.mp4` for checking framing before HQ export);
`export preview|hq [fps=] [scale=] [frames=] [blur=] [shot]`; `save [file]`, `load <file>`; `state`, `stop`. A cut
to the next shot resets the sky's and the clouds' temporal history. `tools/harness/scripts/tour.satcmd` is the
worked example, and `tools/cinematics/tour_v1_2.json` is the v1.2 tour cinematic (shot list in
`tools/cinematics/tour_v1_2_shots.md`).

### Sound

| Command | What it does |
|---|---|
| `audio [state [name]]` | every ambience driver and layer gain, the audible layers, the tonality |
| `audio record <name> [seconds=8] [bus=ambience\|music\|sfx\|all\|music+ambience] [solo=<layer>]` | render the mix offline to a WAV; needs the default muted run |
| `audio expect <layer,...> [absent=<layer,...>] [min=0.05]` | fail unless the listed layers are audible and the absent ones are not |
| `audio force <layer> <gain\|off>`, `audio force off` | pin a layer's gain |
| `audio music [next\|prev\|pause\|play\|end\|state]` | the music player; `end` ends the track so the gap is reachable offline |
| `audio tonality [wait]` | the key the ambience is in; `wait` holds until every track is analysed |

A muted run has an audio engine with no device; see [Ambience](../sound/ambience.md#offline-rendering-for-the-harness).
`audio record` carries the thunder's sound shells on its own clock, so a thunder test is `audio force thunder 1`,
`lightning spawn ...`, `wait 3`, then `audio record <name> seconds=<arrival + roll> solo=thunder`, with
`time add 200` between tests to retire the previous source.

## Determinism

What makes two runs identical:

- **A fixed frame step.** The sim receives `--fixed-dt` (1/60 s) each frame, not wall time. At a time warp the
  sim time per frame is therefore the real one at 60 fps.
- **`wait settle` before a capture.** Many values ease toward their targets over seconds; a settle holds sim time
  and steps 0.5 s per frame (`wait settle auto` stops as soon as the image is still). The HUD's frame rate during a
  settle is meaningless.
- **An explicit preset.** A fresh run folder seeds the preset from the device; put `preset <name>` first.
- **`time pause`** unless the script is about motion.
- The same window size and the same build.

`time sun` is relative to the current clock: each one moves to the nearest matching moment within 12 hours, so
splitting, reordering or inserting views silently moves the later ones in time, sometimes to another date (a
different Moon). For an A/B across two runs keep the command sequence identical, and check that the sidecars
agree on `state.time.utc`.

The cloud map drifts with sim time, so a cloudy place is tied to a moment: `tools/harness/find_cloud_spots.py
<ISO time>` lists cloudy benchmark locations for one. Weather-dependent views (the shipped storm bookmarks among
them) also depend on the cloud defaults: a change of coverage, flow, weather evolution or storm shape can move or
dissolve the storm a view frames. After such a change, re-check each default bookmark
(`bookmark go N; wait settle; wait 30; capture`) and re-frame from `scripts/default_bookmarks.satcmd`.

## Snapshots and issue reports

A player hands a problem over as an **issue report**: F7 starts an issue, F9 adds a shot. Each shot holds the
view, the settings, the timings and the frame the player saw. [Issue reports](issue-reports.md) describes the
format and the triage loop; `report load "<issue dir>" shot=N` stands in a shot's view.

Every shot also appends a record to `perf_profiles/profile_log.jsonl`. `snapshot <file> [index=-1]` restores
such a record: its settings, sim time (paused), the exact observer direction and height, the camera and the cloud
map's drift phase (session state that latitude, longitude and time alone do not reproduce: the same place and
time would frame other clouds). `index` counts snapshot records only, from the end when negative. Records
without settings or a drift phase need `--settings` set to the user's `settings.json`; `drift=intro` (the
default) reconstructs the phase as a session that played the intro, `drift=default` uses the compiled default.
Both `snapshot` and `report load` apply the settings as saved, past the load-time range guards; `clamp=on`
restores them.

## Analysis tools

`tools/harness/imgtools.py` (Pillow and numpy) prints JSON first, so numbers can be checked before looking at
pictures:

| Subcommand | |
|---|---|
| `sheet <pngs or run dir> -o out.png [--cols 3] [--width 480]` | a labelled contact sheet of many variants |
| `diff a.png b.png [-o heat.png]` | mean, max and RMS difference, PSNR, changed fraction and its bounding box, an amplified heat map |
| `stats a.png` | luminance percentiles, clipped fractions, a 4 x 4 grid of mean luminance |
| `crop a.png x y w h --scale 4 -o out.png` | pixel-exact enlargement |
| `seams a.png` | rows and columns whose mean luminance jumps against their neighbours (bands, tile seams) |
| `audio a.wav [b.wav ...] [-o spec.png]` | levels, ungated LUFS, bands, correlation, transients and a spectrogram per WAV |

A model looking at a large image sees it downscaled, so a one-pixel feature can vanish: use
`capture ... crop=... scale=4` or `imgtools crop` for small things, and `sheet` to compare variants.

Motion and consistency tools, each with `gen` (write a script), a run with `run.py`, then `score` or `compare`:

| Tool | Measures |
|---|---|
| `tools/harness/tstab.py` | **temporal stability**: how far the image seen while moving is from the image the same view settles to (ghosting, smears, blocks, grain). It generates player-speed scenarios from a snapshot's height above the ground (`walk`, `boost`, `strafe`, `pan90`, `pan240`, `walkpan`, `rise`, `boostrise`, `pitch`, `boostpan`, `flick`, `chaos`, 2.5 s each at 60 fps), records each, revisits five poses and settles them for reference, and reports mean, p95 and p99 luminance difference and the share past 16 levels, per scenario and per horizontal band. A `floor` scenario gives the noise floor. Yaw-only pans hide row-aligned errors; `pitch` catches them. Run it over clouds, and only the scenarios that isolate the question (`--only rise,boostrise`). Only the five scored frames per scenario are written, and references settle with `wait settle auto` (`--settle N` for a fixed settle, `--video` for an `.mp4` of each path) |
| `tools/harness/matrix_suite.py` | **the matrix suite**: altitude rows (on the ground, 100 m, 1 km at the cloud base, 3 and 15 km, 100, 500, 1000 and 5000 km over one flat, cloudy place) and context rows (a storm from the ground and from 15 km, the sea, a night city, Reflect beams from beside and under a site, the aurora from the ground and from orbit, the ISS and a Starmind formation in follow mode, a launch, an eclipse), crossed with motion columns at the player's speeds for that height (`still` with `perf`, `noise` and `live` flicker over 16 frames paused and at 1x, `walk`, `strafe`, `fast`, `look`, `rise`, `descend`). Each motion cell is the difference from a settled reference after a 3x3 median (point sources removed; `raw_*` keep them), as mean / share past 16 levels / signed mean (negative: content lost in motion; positive: blur or lag). `gen [--quick] [--only ...] [--fragment]`, `score [--sheet N]`, `compare` (exit 1 on a regression). Every cell starts from an absolute state and the settings it changes are restored at the end. About 13 min with `--quick`, 22 full. **Run it first for anything that moves or changes with altitude** |
| `tools/harness/cloud_suite.py` | **the cloud regression suite**: eleven daytime cloud scenes at ordinary angles (cumulus from the ground, 3 km and cloud height, broken and overcast decks, the sea, tropical towers, cumulus shadows on land), each settled with `perf`, paused for 600 frames (drift of the mean: anything that changes while nothing moves), at 1x, and along five motion paths. `gen`, `score`, `compare`; about 25 min |
| `tools/harness/frame_bench.py` | **wall-clock frame time** with uncapped present in the matrix scenes: a still, time at 1x / 1 min/s / 1 h/s, the follow cells and every motion path. `gen`, `compare <base runs> <new runs>` (several runs a side; it flags a row outside both spreads). The benchmark for how CPU and GPU overlap ([Profiling](profiling.md#benchmarks)) |
| `tools/harness/cloudsky_matrix.py` | **the clouds-and-sky matrix**: 9 sites crossed with 6 altitudes (`gen`, `score`, `compare`, `jumpscore`; `--settings user_data/settings.json` is mandatory; meters exposure per cell via `exposure fast` / `exposure hold`) |
| `tools/harness/flicker.py` | **still-view flicker**: per-pixel temporal statistics of a recorded still sequence (mean and p99 per-pixel standard deviation, the share of pixels past 8 levels, an optional heat map) |
| `tools/harness/climb.py` | **climb consistency**: climbs straight up from a snapshot through 15 altitudes (8 to 2500 km) and correlates the cloud detail of each frame, reprojected and filtered, with the next and with fixed references. Every level of detail should be a filtered version of the one below it, not a different placement |

Sample before committing to a benchmark: one launch that loads each candidate view, captures it still and records a
few seconds of the motion in question, then keep only the candidates where the problem is on screen. The harness
is bit-deterministic run to run, so one scored run per build is enough.

`tools/harness/ui_lowres.py run [--sizes 1024x768,...]` is the **low-resolution UI check**: one app, `window WxH`
per size, every window opened alone at its default (`ui reset all`), including `intro_caption` / `intro_caption_menu`
and `CineCaption`, then `ui dump` and a capture. It fails when a window leaves the screen or covers too much of it,
when text is cut sideways, off screen or overlapping, or when the HUD's panels and chips overlap. `check <run dir>`
re-checks a finished run, `sheets <run dir>` makes contact sheets per size.

`tools/harness/glare_track.py <captures dir> <prefix> [--plot out.png]` follows a mesh glare over a sequence of
captures and compares it with where the CPU puts the Sun's image in the selected satellite's mirror (from the
sidecars' `selection.glints` and `selection.mesh.sprite_px`). `tools/harness/lightscan.py` decodes the terrain
lighting debug views. `tools/harness/res.py [run|live|name part]` reads harness results without dumping whole JSON
payloads (`-g` dotted paths with fnmatch keys, `--keys` shapes, `--perf` / `--ab` tables grouped by
`perf name=<view>_<variant>_r<k>`, `--base` against another run), `tools/harness/hdoc.py <cmd>` looks up
`docs/HARNESS.md`, `tools/harness/shader_variant.py <slot> --tag t -s "OLD=>NEW"` builds text-substituted SPIR-V
variants and prints their `shaders reload` line, and `tools/outline.py` / `tools/doc_budget.py` inspect code/doc
outlines and the always-loaded instruction budget.

### Launch and mission checks

`tools/harness/mission_ops.py run [--captures] [--vehicle ...] [--epochs ...]` traces the next launch of every
(vehicle, program) pair in `data/launches.json` at three epochs (the default start, a date in the deployment era's
build-out and an early one) through its phases: pad, climb, max-Q, staging, booster recovery, fairing, insertion,
coast, deployment, raising, arrival, retirees, the upper stage's deorbit and entry, the ship's catch, docking. It uses
`launch trace` (no frames are rendered for the numbers), judges each phase against one threshold table
(`THRESHOLDS`: PASS, FAIL, WARN for a part another owner's physics governs, INFO, SKIP, N/A, NOT FOUND), checks the
formation trains' ring shape with `launch formation`, judges every cached crew and cargo flight with `launch check`
(`VISIT_THRESHOLDS`), and writes `report.json`, `.md` and `.html` under `harness_runs/mission_ops/<stamp>/`. With
`--captures` it adds a contact sheet per pair (a tile per milestone). `mission_ops.py report <run>` re-judges stored
traces without the app; `selftest.py -k mission_ops` runs the numeric half.

The visit checks include when a crew or cargo flight reaches its station: `docking.hours_after_launch` must fall
between 2 and 120 hours after lift-off (phasing takes hours to days, and a berthed cargo ship such as HTV-X is
captured by the station's arm about four days after launch).

`tools/harness/launch_bench.py run | compare <a.json> <b.json>` times fixed launch scenes (the Twilight Starship
Launch bookmark at 1x, 1 h/s and 1 d/s, a busy deployment-era day, a night launch followed from close, a droneship
landing), each with launches on and off, so the difference is the system's cost. `compare` flags a metric more than
10% and 0.25 ms slower. Make your own baseline on your own machine.

## Worked recipes

**Performance, no images:**

```
preset Medium
observer lat=61.2 lon=-149.9 agl=10      # Anchorage, a beam-heavy view
time sun -12
camera az=0 el=20 fov=80
wait settle
perf frames=120 name=anchorage_medium
sweep
```

**Hitches across time rates:** `tools/harness/scripts/hitch_ladder.satcmd` steps through every time rate from 1x
to 1 yr/s right after load, `time scale X; hitches clear; wait 180; hitches` per rate, after a first step of its own
for the load (`wait 6`: the first 6 frames after the loading screen). `python
tools/harness/hitch_check.py` runs that ladder in four scenarios (after load, with a user's settings, in 2031, after
the Sun's Fury) and fails when a rate's p99 or max, the load step's frames or the boot time exceed
`tools/harness/hitch_thresholds.json`; it waits to have the GPU to itself and reports CONTENDED (exit code 3) when
another app shared it ([Profiling](profiling.md#the-hitch-check)).

**Shader A/B at fixed views:** capture a baseline, change the code or a setting, capture again, then
`imgtools.py diff before.png after.png -o heat.png`. Within one run, toggle with `set` or `knockout` and
`wait settle` between captures. A `set` that touches the clouds resets the cloud history, so knock the volumetric
clouds out first when A/B testing something else in one launch.

**Debugging a rendering artefact:** capture it at a fixed view; make a `sheet` with each feature toggled to see
which removes it; `debugview` the suspect channel; `probe` a pixel on the artefact and one beside it; rerun with
the validation layer (`VK_INSTANCE_LAYERS=VK_LAYER_KHRONOS_validation`, messages in `app_stdout.txt`) for a crash
or device loss; `perf` with features toggled to attribute cost.

**A launch:** `launch next when=twilight`, `wait 60`, `launch select kind=upper`, `follow offset=0,-300,50`,
`capture stage`. Scripts in `tools/harness/scripts/` cover the main scenes: `pad_smoke`, `fairing_sep`,
`starmind_deploy`, `deploy_jitter`, `droneship`, `crew_rendezvous`, `visiting_vehicles`, `station_loss`,
`mission_milestones`, `era_build_up`, `engine_light_adapt`, `follow_visuals`.

**UI check:** `ui scale 2.0; ui open settings tab=Controls; wait 3; ui dump controls; capture controls ui=on`,
then read the dump's text-overlap checks before the picture. `tools/harness/scripts/ui_windows.satcmd` walks the
info, trace and Bookmarks windows and the HUD's typed fields this way, checking each result with `expect state.`.

**Rebuilding the shipped bookmarks:** the bookmarks that ship with the sim (`data/bookmarks/`, copied next to the
executable as `default_bookmarks/`) are produced by `tools/harness/scripts/default_bookmarks.satcmd`. Each view is
set up, settled and added with `bookmark add <name> id=<fixed id> scale= paused=`, which replaces the shipped
bookmark of that id; storm views set the cloud map with `drift phase= rate=` first, the rest use `drift default`.
Run it with `--out harness_runs/default_bookmarks`, then copy that run's `bookmarks/` folder over `data/bookmarks/`.
Adding launch sites or vehicles reshuffles every launch's pad, so the launch bookmarks need re-shooting then too.

## Gotchas

- **Build Release.** A Debug build takes tens of seconds to encode each 1600 x 900 PNG.
- **The first launch after a shader change is slower** while the driver compiles pipelines; do not read timings
  from it.
- **The window must stay visible** (not minimised), or the swapchain stops presenting. It opens without taking
  focus.
- `get` returns floats (`0.2` reads back as `0.20000000298`); a later `preset` overwrites `set` sliders.
- `ambience.json`, samples and other runtime files reach the executable only through a build.
- The commit stamp in the log's first line is written at configure time, not per build.
- `report load` pauses time; with time paused `path play` holds sim time.
- `report load` and `snapshot` restore only the keys the record saved: a setting `set` earlier in the run that the
  record predates stays as set, so A/B variants after one should run in separate launches or in a fixed order.
- Time anything only with the GPU to yourself, and not in the first 150 or so frames after a `shaders reload`, a
  `report load` or a time jump, while the clouds' caches refill ([Profiling](profiling.md#what-measurement-has-established)).
- Jumps past the Sun's Fury find no launches: launches stand down after it by default.

## The loading screen in a run

Every launch, harness runs included, shows the loading screen. Its frames all come before `init()` returns,
before the script's first command, so scripts are unaffected. `run.py --boot-capture` writes each loading frame
to `captures/boot_NN.png`, `--boot-screen off` launches without it, and `satlight_log.txt` has a
`boot: <step> (<ms since launch>)` line per step.

The **startup graphics chooser** (described on [Controls and settings](controls-and-settings.md#first-run-and-startup))
is skipped in a harness run, because a run never waits for input. `run.py --boot-chooser N` shows it scripted (it
sets `SATLIGHTSIM_BOOT_CHOOSER=pick=N`): two frames on the pre-selected option, two on option N (0 Full,
1 Planetarium, 2 Potato), then it starts. `state` reports the pick and whether the full sky pipelines were deferred
(`render.boot_choice`, `full_sky_deferred`, `full_sky_pipeline`, `ask_graphics_mode`);
`tools/harness/scripts/boot_chooser.satcmd` checks them.

The **boot safety net** (one tier down when the first frames after loading take over 250 ms each) is off in a
harness run. `run.py --boot-safety-ms MS` arms it at that threshold (`tools/harness/scripts/boot_safety.satcmd`).

## Architecture

The harness has two halves:

| Half | Files | Role |
|---|---|---|
| app-independent | `src/Harness.h/.cpp` | command-line options, the statement parser, the `Runner` (one command at a time across frames, `results.jsonl`, `summary.json`, the live inbox, the status file), the watchdog |
| the commands | `src/simulations/SatelliteSimHarness.cpp`, `SatelliteSimPhotoHarness.cpp` | `harnessExec()` (what each command does), `harnessStateJson()` (the capture sidecar), the console's key handling; `harnessSensor()` (the `sensor` family) |

**Where it runs.** `harnessTick()` is called near the top of `buildUI()`, after the CPU frame timing starts and
before the camera and `recordCompute()`. A command's effect is therefore in the frame it ran in, and a
`capture` after it records that frame. Time, observer and follow commands also re-run `updatePositions()` at
once, so a `state` or sidecar in the same frame is not one frame stale.

**Commands across frames.** `harnessExec()` returns `Status::Done`, `Status::Error` (through `fail()`) or
`Status::Pending`; a pending command is called again next frame, with `a.frame` counting its calls and
`a.scratch` holding its state. Results go into `a.result`, whose `"message"` is the one-line summary.

**Hooks it uses:**

- `Simulation::frameDt()`: the fixed step (0.5 s during `wait settle`, which also holds sim time; a cinematic
  export or `path play` sets its own).
- `Simulation::wantsQuit()`: leave the main loop when the script ends.
- `onChar()` and `capturesKeyboard()`: the console.
- `Paths::setUserDataDirOverride()`: `main.cpp` points the user data folder at the run folder before the log
  starts.
- `wantsCleanScreenshot()` honouring `ui=on`, the crop and scale in `finalizeScreenshot()`, and
  `UIRenderer::requestLayoutDump()`.
- `wantsPreUiCopy()`: the quarter-size copy of every frame of a `wait settle auto`, and a `video` without the UI.
- Settings go through `applySettingsJson()` and `buildSettingsJson()`, so every persisted setting is scriptable
  with no per-setting code.

Outside a harness run (and before the console's first use) the runner is null and every hook is a no-op. In a
run, the startup graphics chooser, the boot safety net, the intro, the first-run and contextual hints, event
windows, first-run notices and the preset seed notice are suppressed, FPS mode starts off (menu mode, no OS cursor
capture, and `uiPointerInert` ignores the real OS cursor), the music is started on a device-less engine, and the
soundtrack analysis runs synchronously.

**Adding a command:** match on `c.name` in `harnessExec()`, read `c.pos` and `c.kv` (`c.num()`, `c.flag()`,
`c.str()`), put results in `a.result`, `fail()` on bad input. Update `kHelp`, `docs/HARNESS.md` and this page's
tables together.

**Testing the harness:** `python tools/harness/selftest.py` runs real scripts and checks capture sizes and
sidecars, bit-identical determinism, knockouts changing and restoring the image, settings round trips, error
reporting, parse errors, `wait settle` holding time, `time sun` accuracy, perf and sweep numbers, selection,
follow and `ui dump`, `probe`, `debugview`, a recorded camera path, Track, the watchdog and live mode. Run it
after changing `src/Harness.*` or `SatelliteSimHarness.cpp`; it launches the app many times, so it takes several
minutes with launch spacing. `-k <name>` runs one test.

## Where in the code

| File | What |
|---|---|
| `src/Harness.h/.cpp` | options, parser, `Runner`, live inbox, watchdog |
| `src/simulations/SatelliteSimHarness.cpp` | `harnessInit()`, `harnessTick()`, `harnessExec()`, `harnessStateJson()`, `kHelp` |
| `tools/harness/run.py`, `live.py`, `launchgate.py` | drivers and launch spacing |
| `tools/harness/imgtools.py`, `tstab.py`, `flicker.py`, `climb.py`, `glare_track.py`, `lightscan.py`, `frames2video.py`, `res.py`, `hdoc.py`, `shader_variant.py`, `gc.py`, `selftest.py` | analysis, variant building and maintenance |
| `tools/harness/matrix_suite.py`, `cloud_suite.py`, `cloudsky_matrix.py`, `frame_bench.py` | the matrix, cloud, clouds-and-sky and frame-time benchmarks |
| `src/simulations/SatelliteSimVideo.cpp`, `src/VideoRecorder.*` | `video`, `path play video=`, the probe behind `wait settle auto` |
| `tools/harness/mission_ops.py`, `launch_bench.py` | launch and mission checks, launch cost benchmark |
| `tools/harness/hitch_check.py`, `hitch_thresholds.json` | the hitch regression check |
| `src/simulations/SatelliteSimPhotoHarness.cpp`, `tools/harness/sensor_*gate.py` | the `sensor` commands and photo mode's gates |
| `tools/harness/reports.py` | issue report triage ([Issue reports](issue-reports.md)) |
| `tools/harness/scripts/` | worked scripts (`smoke`, `determinism`, `terrain_views`, `ambience_tour`, `tour`, `track`, `text_fields`, `ui_windows`, `opening`, `opening_sky_bench`, `hints_players`, `fps_mode`, `cinematic_look`, `event_windows`, `moon_glints`, `boot_chooser`, `boot_safety`, `low_tiers`, `default_bookmarks`, `hitch_ladder` (and `_2031`, `_cme`), the launch scripts above, ...) |
| `docs/HARNESS.md` | the complete command reference |
