# Megaconstellation video: v5 plan (2026-12-22)

Track: `fuse_upwell_merge.mp3`, 90 BPM, 131 bars, 5:49. A swell every 8 bars from bar 4; the acts change on them.

Rules from the reviews:
- Hard cuts only. No zooms or reframing in the edit: if a shot needs a move, the sim makes it, and it comes to rest before the cut.
- Altitude climbs without jumps over the first shots: ground, low orbit, the whole shell, high orbit.
- The launches start on bar 64, where the track's pulse starts. Neighbouring collision shots come from different kinds of place.
- Clips from after the Sun's Fury never appear before it, and the reverse. No collision recorded before 15 December 23:24 (commit `989a5b3f`).
- Captions are titles in Resolve, never in the footage: narration in the lower third, the year at the top, every line under 540 of 1920 px so a 9:16
  centre crop keeps it. Past tense, no present-tense announcements. Resolve centres a title whatever its Position parameter says and reads
  its transform, so `resolve.py` places them with `adjust-transform`. No camera among city lights; dark skies show the Milky Way.

- No shot may pause or run backwards inside the cut. Recordings hold paused stretches, stutters and reversed clocks: check the exact range used.
- Show, don't tell: each picture shows the thing its caption names, and a caption never lies on something bright (sunlit Earth, the solar disc, flames).

## The arc

| Bars | Time | Act | What the pictures explain |
|---|---|---|---|
| 0-12 | 0:00 | 2040: three still wides of the finished swarm at dusk, then a narrow still frame | the dots are rings of ten |
| 12-36 | 0:32 | Starmind: valley to one satellite, its ring, one lap, the whole shell | what one is, and how many there are |
| 36-64 | 1:36 | Reflect: a mirror, down its beam to a site by day at midnight, the site from outside, one exposure of the mirrors arriving, a mirror turning away, its flash from orbit and from the ground, then the brightest skies | how a beam lights a place, and why there are flashes |
| 64-71 | 2:51 | Launches | what it takes to keep them flying |
| 71-78 | 3:09 | How the sky filled up, 2026 to 2040, one frame (photo mode) | |
| 78-84 | 3:28 | The Sun: totality, the comet beside it, the sunspot group (photo mode) | where the storm comes from |
| 84-91 | 3:44 | The Sun's Fury | satellites adrift |
| 91-103.5 | 4:03 | Collisions, from orbit, the ground, an engineering camera and a telescope | |
| 103.5-116 | 4:36 | Debris field | |
| 116-131 | 5:09 | It stays up: August 2041, then June 2042 | |

`photo_mode` is a second timeline (147 beats, the track from bar 64): the photo-mode shots of the cut and others made for it (`photo_shots.py`).

Where the captions' numbers come from: 996,780 Starminds and 5,000 mirrors are the app's roster at full deployment; 105 minutes is the shells' period; a
mirror at best is magnitude -16.5 to -16.7, the full Moon -12.7; 264 Starships is the launch schedule's count for the week from 2 January 2041; the
eclipse is the sim's own (30 April 2041, 11:52 UTC); the first collision is 21.5 minutes after the storm (03:00 and 03:21:32 on 29 May 2041);
48,498 satellites are dead at day 7; 50 % of them are destroyed on 17 August 2041;
on 14 June 2042 3,549,794 pieces over a meter are in orbit (`kessler state`, now.fragments_real), none bright enough for the last shot.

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

### New in v5 (1920x1080, 60 fps)

- **mirror_to_site** (`mirror_to_site.py`): beside one mirror on its lit side, then down its own beam to the Gobi site (42.79 N, 93.45 E); lands on bar 44.
- **mirror_turn** (`mirror_turn.py`, `mirror_pass.json`): a mirror slewing from one site to the next.
- **eclipse_wide, eclipse_comet, sunspot_turn, sunspot_close** (`tools/video/photo_sun/`, branch feat/photo-sun): photo mode with the solar filter. The mount is
  fixed for the eclipse, so the sky drifts; on a tracking mount totality looks like a paused clip. sunspot_turn is moved up 120 px on its black sky
  (`raw_sunspot_turn.mp4` is the original), so its caption stands under the disc.
- **sunrise_shell, last_sun** (`sun_shots.py`): 17 August 2041, when the dust shell is brightest. `kessler wait` first, or there is no dust.
- **debris_lake, sky_hits_close, sky_hits_wide** (`lake_shots.py`; its `aurora_lake` is not used: the storm had faded over every lake scouted); **orion, rubin, moon_ring, climb, ship, deploy, orbit_trails, earth_hit** (`photo_shots.py`).
- `finals.py` films the older drafts again at 1080p.

## Dates of the recordings

`clip_dates.csv` dates each December clip from the nearest issue shots before and after it, which store the sim date: 139 clips before the Fury, 23
after, 244 not settled. `resolve.py` prints the cut's clips whose era is not proven; collisions, red aurora and debris date themselves by eye.

## Files

- `resolve.py` writes `megaconstellation_v5.fcpxml`, `photo_mode.fcpxml`, `december_library.fcpxml` (422 clips by era), `captions.srt` and `years.srt` to `tools/video/out/megaconstellation/resolve/`.
- `preview.py` renders the cut (`photo`: the second timeline) with music and captions, 16:9 and the 9:16 centre crop; a grey slate stands for a shot not filmed yet.
- `old/`, `cut.py`: earlier rounds.
