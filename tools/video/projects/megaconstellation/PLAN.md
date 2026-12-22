# Megaconstellation video: v4 plan (2026-12-21)

Track: `fuse_upwell_merge.mp3`, 90 BPM, 131 bars, 5:49. A swell every 8 bars from bar 4; the acts change on them.

Rules from the reviews:
- Hard cuts only. No zooms or reframing in the edit: if a shot needs a move, the sim makes it, and it comes to rest before the cut.
- Altitude climbs without jumps over the first shots: ground, low orbit, the whole shell, high orbit.
- The launches start on bar 64, where the track's pulse starts. Neighbouring collision shots come from different kinds of place.
- Clips from after the Sun's Fury never appear before it, and the reverse. No collision recorded before 15 December 23:24 (commit `989a5b3f`).
- Captions are titles in Resolve, never in the footage: narration in the lower third, the year at the top, every line under 540 of 1920 px so a 9:16
  centre crop keeps it. Past tense, no present-tense announcements. Resolve centres a title whatever its Position parameter says and reads
  its transform, so `resolve.py` places them with `adjust-transform`. No camera among city lights; dark skies show the Milky Way.

## The arc

| Bars | Time | Act | Made in the sim |
|---|---|---|---|
| 0-12 | 0:00 | 2040: three still wides of the finished swarm at dusk (the narration), then a narrow still frame of ring dots | ring_dots |
| 12-40 | 0:32 | The clusters: valley to satellite, LEO, once round the Earth, along the rings, one ring to the whole shell, high orbit | street_to_satellite, ring_to_shell |
| 40-64 | 1:47 | Reflect: orbit, air, ground | |
| 64-75 | 2:51 | Launches | launches_west |
| 75-83 | 3:20 | How the sky filled up, 2026 to 2040, one frame | y2026..y2040_lake |
| 83-90.5 | 3:41 | The Sun's Fury, mostly from the ground | |
| 90.5-103 | 4:01 | Collisions, from orbit and from the ground | sky_hits_close, sky_hits_wide, the_hit, second_hit, the_chain |
| 103-114 | 4:35 | Debris field | river_forwards |
| 114-131 | 5:04 | It stays up | after |

## Shots made in the sim

1280x720 drafts in `tools/video/out/megaconstellation/sim_tests/draft_*.mp4`. Every script starts from `base.satcmd` (the usual look), or
the lake's night look leaks into the next shot.

- **intro_evening** (`launches.py`, i_open): the place and evening of the app's intro, turned to the Starship climbing out of the sunset. 10x.
- **y2026 .. y2040_lake, after** (`years.py`): head of Lake Wakatipu, New Zealand (45.02 S, 168.45 E), a June evening, looking ESE: in June the Milky
  Way's core and the front-lit lattice stand there together. Same stars in every year, Moon down, one exposure per year (the glow changes with the
  Sun's depth). `after` = June 2042.
- **trail_2026 .. trail_2040, balanced and unmitigated** (`trail_years.py`): the same lake, every year at Sun -14 degrees with the Moon down, as one
  growing exposure per year from photo mode's `sensor video` (branch feat/photo-video). One-second subs, one per frame, 60 fps; ISO, sky and white
  given, so the years compare. Balanced is in the cut; the unmitigated years are loose clips at the end of `december_library`. A fat trail is a
  Starmind formation (1-2 km across, resolved at 14 mm). Aim 8 degrees up, so the lake mirrors the satellites (feat/water-reflections); filmed from
  branch integration/video-water-range, as `after` (June 2042) was, at the same aim.
- **patch_of_sky** (`sim_shots.py`): 70 degrees narrowing to 11.5; points open into rings.
- **street_to_satellite** (`valley_to_ring.py`): Engadin valley (46.42 N, 9.73 E) to one Starmind, one move.
- **ring_to_shell** (`street_to_shell.py out.json 1 960`): from beside a Starmind to 19,500 km. The move ends at 18 s, then holds 4 s.
- **launches_west, launches_north** (`launches.py`): 20 February 2041, 16 Starships in 38 minutes at dawn, 60x. Needs the 2,048-piece plume list.
- **launches_dawn, launches_inland** (branch feat/range-safety, 2 January 2041): 240x by simadd path keys, plume_cover_max 400, coverage 0.45. dawn: 12:36Z,
  lat 29.0 lon -96.5 alt 12000, az 94 el 19 fov 62, 9 s = 2160 s. inland: 12:12Z, lat 31.6 lon -92.6 alt 8000, az 172 el 22, 12 s = 2880 s. launches_west
  (the old schedule's burst of 16) is out: that dawn no longer exists.
- **the_hit, second_hit, the_chain** (`collisions.py`): staged with `kessler collide`, so the sim's own breakup but not the cascade's own events.
  The first two run in real time (7.5 km/s closing speed), the chain at 0.5x.
- **ring_dots, sky_hits_close, sky_hits_wide** (`sky_shots.py`): the lake again. Rings of ten at a 4.5 degree field; staged hits at dusk five days
  after the storm, 2x and 4x. An impactor is used up by its hit: give every `kessler collide` its own.
- **engineering_hit, tracker_hit** (photo mode video, branch feat/photo-video, 2026-12-21): real time, 1080p60, impact 2.0 s in. Engineering: a mono camera on
  Starmind 415778 looking at 415779, struck by 566211, `source=eye`, fov 9. Tracker: `newt8`, window mode, following 415836 while 415839 is struck by 566230.
  Filmed at 2040-06-08 06:33:54 and 06:34:34 from the lake. In a fresh app fragments reach
  the engineering camera's satellite 4.1 s after the impact: film 6 s, not 8. They replace the_hit and 21_15-10-59 (user: too many hits seen from the next Starmind).
- Out of the cut: intro_evening (a rocket in it), trails (same frame as the year before it), patch_of_sky, launches_north.
- **river_forwards**: recording `07_21-00-09` without its first 320 frames (paused), reversed, because the clock ran backwards.

## Next

1. The launch time-lapse again in 1080p (now 1280x720).
2. Notes, then full renders at 1920x1080, 60 fps, with `display.render_scale 1` and `display.orbit_render_scale_on false`.

## Dates of the recordings

`clip_dates.csv` dates each December clip from the nearest issue shots before and after it, which store the sim date: 139 clips before the Fury, 23
after, 244 not settled. `resolve.py` prints the cut's clips whose era is not proven; collisions, red aurora and debris date themselves by eye.

## Files

- `resolve.py` writes `megaconstellation_v4.fcpxml`, `december_library.fcpxml` (422 clips by era), `captions.srt` and `years.srt` to `tools/video/out/megaconstellation/resolve/`.
- `preview.py` renders the cut with music and captions, 16:9 and the 9:16 centre crop.
- `old/`, `cut.py`: earlier rounds.
