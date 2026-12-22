# Megaconstellation video: v3 plan (2026-12-21)

Track: `fuse_upwell_merge.mp3`, 90 BPM, 131 bars, 5:49. A swell every 8 bars from bar 4; the acts change on them.

Rules from the reviews:
- Hard cuts only. No zooms or reframing in the edit: if a shot needs a move, the sim makes it, and it comes to rest before the cut.
- Altitude climbs without jumps over the first shots: ground, low orbit, the whole shell, high orbit.
- Clips from after the Sun's Fury never appear before it, and the reverse. No collision recorded before 15 December 23:24 (commit `989a5b3f`).
- Captions are titles in Resolve, never in the footage. No camera among city lights; dark skies show the Milky Way.

## The arc

| Bars | Time | Act | Made in the sim |
|---|---|---|---|
| 0-20 | 0:00 | "2040", then how it got there: the intro's evening, the swarm at dusk, 2026 to 2040 from one place, the same frame as trails, into one patch of sky | intro_evening, y2026..y2040_lake, trails, patch_of_sky |
| 20-38 | 0:53 | Up: valley to satellite, LEO, one ring to the whole shell, high orbit | street_to_satellite, ring_to_shell |
| 38-44 | 1:41 | Reflect | |
| 44-62 | 1:57 | Launches, then a ship dispensing satellites | launches_west, launches_north |
| 62-68 | 2:45 | The brightest Reflect sites | |
| 68-75.5 | 3:01 | The Sun's Fury | |
| 75.5-89 | 3:21 | Collisions | the_hit, second_hit, the_chain |
| 89-100 | 3:57 | Debris field | |
| 100-131 | 4:27 | It comes down, and it stays up | after |

## Shots made in the sim

1280x720 drafts in `tools/video/out/megaconstellation/sim_tests/draft_*.mp4`. Every script starts from `base.satcmd` (the usual look), or
the lake's night look leaks into the next shot.

- **intro_evening** (`launches.py`, i_open): the place and evening of the app's intro, turned to the Starship climbing out of the sunset. 10x.
- **y2026 .. y2040_lake, after** (`years.py`): head of Lake Wakatipu, New Zealand (45.02 S, 168.45 E), a June evening, looking ESE: in June the Milky
  Way's core and the front-lit lattice stand there together. Same stars in every year, Moon down, one exposure per year (the glow changes with the
  Sun's depth). `after` = June 2042.
- **trails** (`trails.satcmd`, then `trails.py`): the 2040 frame as one growing exposure, from photo mode. 190 one-second subs, 14 mm f/1.8, each
  trail keeping its brightest value. The meter must raise the ISO first: at ISO 100 the dark sky bands.
- **patch_of_sky** (`sim_shots.py`): 70 degrees narrowing to 11.5; points open into rings.
- **street_to_satellite** (`valley_to_ring.py`): Engadin valley (46.42 N, 9.73 E) to one Starmind, one move.
- **ring_to_shell** (`street_to_shell.py out.json 1 960`): from beside a Starmind to 19,500 km. The move ends at 18 s, then holds 4 s.
- **launches_west, launches_north** (`launches.py`): 20 February 2041, 16 Starships in 38 minutes at dawn, 60x. Needs the 2,048-piece plume list.
- **the_hit, second_hit, the_chain** (`collisions.py`): staged with `kessler collide`, so the sim's own breakup but not the cascade's own events.
  The first two run in real time (7.5 km/s closing speed), the chain at 0.5x.
- **river_forwards**: recording `07_21-00-09` without its first 320 frames (paused), reversed, because the clock ran backwards.

## Next

1. Notes on this round.
2. Full renders at 1920x1080, 60 fps, with `display.render_scale 1` and `display.orbit_render_scale_on false`. Photo trails: `bin=2`.

## Dates of the recordings

`clip_dates.csv` dates each December clip from the nearest issue shots before and after it, which store the sim date: 139 clips before the Fury, 23
after, 244 not settled. `resolve.py` prints the cut's clips whose era is not proven; collisions, red aurora and debris date themselves by eye.

## Files

- `resolve.py` writes `megaconstellation_v3.fcpxml`, `december_library.fcpxml` (398 clips by era) and `captions.srt` to `tools/video/out/megaconstellation/resolve/`.
- `old/`, `cut.py`: earlier rounds.
