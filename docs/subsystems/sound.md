# Ambient sound and music

The ambience layer table, drivers, synth voices, tonality, music player, offline audio.

Part of the subsystem notes (`docs/subsystems/`, map in `AGENTS.md` §4). Moved verbatim from
`CLAUDE.md` on 2026-11-03. Do not read this file whole: `python tools/outline.py docs/subsystems/sound.md`
lists its sections and topics with line numbers. New notes go next to the section they belong to.

## Subsystem: Ambient sound (2026-09-25)

Location- and context-aware ambience on its own bus under the music (Settings → Sound →
"Ambience", `audio.ambience_vol`). Three layers, app-independent → sim:

| File | Role |
|---|---|
| `src/AmbientSynth.h/.cpp` | procedural voices as miniaudio data sources: `wind`, `surf`, `hum` (noise through resonances), `drone` (harmonic wavetable + phaser + whine + compressor cycle + soft status motifs), `pad` (the glare chorus: up to twelve hollow odd-harmonic voices placed on a ladder of chord/scale/tension roles from pitch-class masks, per-voice pitch warp, a bloom when a voice joins, an FDN reverb), `bass` (the beam-site pedal: a beating pair on 2× the root, its fifth, a sub, drive, a slow downward sag and throb), and the unused-by-default `saw` (the first beam sound, which read as an FPV drone), `chorus` (procedural VLF chorus / whistlers / sferics, flanged — replaced by the recorded `vlf_earth` loop), `beeps` (FSK bursts) and `disk` (seek clicks). `rain` and `thunder` (rolls triggered by the lightning flashes, see *Clouds v2*). Params are atomics set by the main thread, eased per 64-frame block on the audio thread (a `snap` param — a mask — is not eased); seeded xorshift, so a render is deterministic |
| `src/MusicAnalysis.h/.cpp` | the soundtrack's key: per track, the tuning and a tuning CURVE over time, chroma, key (Krumhansl-Kessler), pitch set, a chord timeline; analysed on a worker thread at startup and cached per track in `<user data>/music_analysis/` (see *Tonality* below) |
| `src/AudioSystem.h/.cpp` | the ambience group, voices (sample loop or synth) with per-voice gain, one-shots with pan, the music PLAYER (see below), and **offline mode** |
| `src/simulations/Ambience.h/.cpp` | the layer table: `assets/sound/ambience/ambience.json` → per-layer target gain from named drivers, eased over `fade_s`, voices created lazily, events scheduled |
| `src/simulations/SatelliteSimAmbience.cpp` | the sim's context drivers, computed each frame at the end of the planets block in `recordCompute` |
| `tools/make_ambience.py` | builds the CC0 sample FLACs (fetch, high-pass, crossfaded loop, loudness-normalise) and `CREDITS.txt` |
| `tools/sound_tool/` | `SoundTool` (EXCLUDE_FROM_ALL): `--analyze <tracks>` runs MusicAnalysis and prints key / tuning curve / chords; `--render <synth> --out x.wav name=v\|a:b\|t/v,...` renders one voice with keyframed params — levels and timbre without launching the app |

- **A layer is ramps, never switches.** `gain × group gain × Π when-ramps × max(any-alternatives)`,
  a ramp being `[a, b]` (smooth 0→1, reversed for a > b) or `[a, b, c, d]`. Every transition is a
  crossfade by construction. An unknown driver/param/synth kind is a LOAD error (logged to
  `satlight_log.txt`), not a silently muted layer.
- **Fades are LINEAR slews** (`fade_in_s` / `fade_out_s` per layer, × the Sound tab's global
  multipliers): silent to full in fade_in_s, back in fade_out_s, whatever the distance. The first cut
  eased exponentially — it never finished (a layer 4 s behind was still at −20 dB nine seconds
  later), so a jump from the ground to orbit dragged the crickets and birds up with it. Harness check:
  1.2 s after a jump to 400 km, crickets and ground wind are below 1%.
- **One key for every pitched voice.** A synth param written `{"root": k}` is k × the tonal root
  (which follows the music — see *Tonality*): the comms drone on 2× (110/220/330 Hz), the datacenter hum
  on 1× with its whine on 16× (880), their status motifs on just-intonation ratios (1, 9/8, 5/4, 3/2,
  5/3, 2) of 4× and 3×, the cabin and aurora hums on 1× and 2× — they overlap in LEO and stay
  consonant. The first cut's FSK beeps (2.4 kHz, squared-off) and disk clicks + fan noise read as
  brash and as audio glitches; they were replaced by the two drones.
- **Groups** (`"group"`: wind water nature city space machines beams) each have a gain on the Sound tab. `beams`
  (2026-12-02) holds only `beam_glare` and `beam_site_hum`, so the Reflect beam sound has its own slider ("Reflect
  beams", slot idx 109, default 1.2 = the `space` default it used to ride on).
- **The shore is the one you see (2026-12-19).** Driver `shore_m` = metres inland of the drawn waterline (< 0 at sea):
  `SatelliteSim::shoreInlandM` (SatelliteSimLaunches.cpp, beside the .r8 readers) is the water map's distance field +
  the launch coasts' patches + the CPU copy of `tdShoreOffset`'s coves (+-700 m; change the two together). Read from
  the file (4 bytes) when the camera has moved 15 m, at most 10 times a second, below 20 km. Surf is full to 150 m
  inland and gone at 900 m, gulls at 1800 m; the land and sea winds swap across 200-1500 m offshore. `ocean_near`
  (a 3-km ring on the DEM mask's ~2.7-5 km texels) put surf on towns kilometres inland; it stays for `sea_open`, and
  `ocean_wide` keeps surf off lakes (`shore_m` is any water's shore).
- **Biomes, regions, variety (2026-12-19).** Drivers `grass savanna shrub boreal temperate tropical tundra`: the
  biome map's classes (Biome.h) as shares of the LAND in a 3 x 3 texel tent that moves with the camera (~60 km), so a
  border is a crossfade. Region is `lat_deg` / `lon_deg` ramps (mourning doves and poorwills in North America, tawny
  owls in Europe, three city families). `variety` is value noise over the ground (~150 km) and time (~3 days): two
  recordings of one thing split it ([0.6, 0.4] / [0.4, 0.6]), so places differ and a place changes over days. A pair
  split by it must share its other gates, or a place goes silent. Nature beds stop 50-600 m offshore (`shore_m`): the
  biome shares are of the land around, and a ship off Gabon had a jungle aboard.
- **The shells fall silent with their satellites (2026-12-19).** `<group>_count` / `_near_m` count WORKING satellites
  and `<group>_alive` is the working share near the camera (`ambWorkingShare`: 512 of a range, at most twice a second,
  from `kRosterWords`). Until then only `rosterRangePresentFrac` was asked, which knows launches and retirements, not
  kills: the comms drone and the datacenter hum played over a dead shell. `_alive` is what the layers ramp on, since a
  count stays in the hundreds with three quarters of a shell dead. Both drones also fade with
  `debris_count` (30 to 150 pieces within 300 km): four fifths of the 550-km band still work on day 139 (`_alive` 0.80),
  and the chirps played on through the wreckage. The share is recomputed on a timer, never kept for "the same second":
  the worker writes the deaths after a jump, with the clock paused. Following a dead satellite is `_alive` 0. Driver
  `blackout` (`scriptedStormShape`) also silences both under the storm itself, from minutes after the CME to ~1-2 days.
- **Wreckage has its own voice (2026-12-19):** layer `debris_field`, synth `debris`: a low beating drone on the root
  with a semitone swelling against it, and rattles, each one tumbling piece: a flutter at its own rate striking two
  inharmonic resonators, as loud as a light curve of one to three flashes. Driver `debris_count` (pieces >= 1 m + dead
  satellites within 300 km; `ambDebrisTick`, 4096 of the pool and of the roster sampled 256 a frame, the shells'
  closed-form density per object) sets the rattles' rate, the tension and the level; `sun_limb_deg` (the Sun above the
  camera's own horizon) takes the rattles to 0 in the Earth's shadow, where nothing glints. Strikes are 0.4-ms
  raised-cosine pulses, low-passed and half in a reverb: bare clicks read as audio glitches (the retired `disk`). At 1.1 ms
  the pulse's own null (1.8 kHz) left the rattles 20 dB under the drone. At level 1: drone -24 LUFS, rattles -29.
- **Rain (2026-09-28):** driver `rain` = the cloud field's rain rate at the eye (cloud_v2_march.comp ->
  `terrainFrame.w` -> `terrainFrameMapped[3]`, eased 2 s) — the value the on-screen streaks use; layer
  `rain` (group water) plays synth `rain`: a band-passed hiss, a low rumble for heavy rain and a Poisson
  stream of drop ticks (each its own resonance, level and pan), all scaled by `intensity`. Not yet
  loudness-calibrated against the -24 LUFS convention.
  **A phone** has no such pass: the raw rate is `phoneRain_.rate` (the drawn storms' and cloud map's rain at the eye, one probe point) times the
  liquid share, and its storms' flashes call `phoneThunder` (web/MOBILE.md "The rain"). Everything after the raw value is shared.
  **Gusts (2026-10-23):** drivers `gust` (the gust fronts' envelope the rain and snow particles are blown by,
  SatelliteSimRain.cpp `surfaceWindAt`: 0 calm .. ~1.5), `surface_wind` (its speed / 15 m/s) and `rain_driven` (the
  rain rate pushed up to +60% by a gust; the rain layer's `intensity` reads it). Layer `wind_gust` (synth `wind`,
  gain 0.25, near the ground) swells with `gust` (level, and its band 340 -> 620 Hz), so the roar rises with the gust
  the rain is seen to lean in. Solo ~-47 dBFS against a ~-32 dBFS ambience mix in a storm (measured at gain 0.16: -51): modest, the user's to judge.
- **Glare is answered by the MUSIC while a track plays (2026-09-27, the user's design).** Tuning a
  synth to the soundtrack in real time never fit its rhythm and harmony, so the composer wrote an
  **upwell stem** per track (`assets/sound/music/<track>_upwell.mp3` — a separate layer, not a remix:
  its waveform correlates ~0 with the track). `setAudio` pairs each track with its stem (a
  `*_upwell.*` file is never a track itself, nor analysed); `AudioSystem::loadTrack` opens both and
  `startSynced()` starts them on ONE engine frame (`ma_sound_set_start_time_in_pcm_frames`, 50 ms
  ahead of the mixer live, the current engine time offline); pause/resume re-seeks the stem to the
  track's cursor and restarts both the same way, and `update()` re-seeks it if their read cursors ever
  drift past 50 ms. A stem longer than its track (BIOS and LEO Motif, ~5 s tails) rings out after the
  track ends (`upwellTail_`); a skip cuts both. Its gain is the table's `"music_upwell"` block: a
  piecewise map of `glare_n` (1 → 0, 4 → 0.4, 20 → 0.8, 100 → 1), slewed linearly up over 2 s and down
  over 6 s by `updateAmbience` → `AudioSystem::setUpwellGain`, under the music bus (so the music
  volume and altitude fade apply). Verified in `ambience_beams.satcmd`: 1.0 facing the Reflect ring,
  0 looking away, and in the offline render the track and its stem sit at the same sample offset.
  **The upwell has more sources than the glare (2026-10-21, issue 20261021_002542 "Upwells": launches, firing
  engines, collision dust).** `"music_upwell"` takes `"sources"` (a list of driver maps) + `"combine"` (`max`, or
  `soft_sum` = 1 - prod(1 - g)); the old single-map form still loads. The drivers are equivalent apparent
  MAGNITUDES at the camera (30 = nothing) of what the visuals draw, listed each frame by the drawing code
  (`ambUpwellSource`, SatelliteSim.h; read and cleared next frame in `computeAmbienceContext`): `rocket_mag` burning
  engines (the flame's magnitude at 100 km + distance + extinction, no daylight suppression), `stage_mag` sunlit
  coasting stages / fairing halves (the body before its mesh fade), `fireball_mag` every glowing re-entry fragment
  (`fbDrawReentry`) + the ship / capsule entry glows, `dust_mag` each dust tube piece (K amp / r^2, lit and not behind
  the Earth). Each source counts when on screen (the glare's soft frame edge) or NEAR (full within 8 / 1.5 / 15 / 20
  km for rocket / stage / fireball / dust, none past 6x), so a watched or followed launch rises whichever way the
  camera looks; summed per kind, eased up 0.15 s / down 0.8 s in log flux. Maps: rocket -10 → 1, -8 → 0.85, -5.5 →
  0.4, -3 → 0; stage -13 → 1, -11 → 0.6, -8 → 0; fireball -7 → 1, -5 → 0.8, -3 → 0.4, -1 → 0; dust -8 → 1, -6 → 0.8,
  -4 → 0.4, -2 → 0. Measured (harness_runs/upwell, `audio state` -> `upwell` {sources: driver/value/gain, target}):
  Starship from 12 km beside the pad 0 before ignition, -9.5 → 0.97 at lift-off (gain 0.87 two s later), 1.0 by
  T+40 and still 0.99 looking at the ground; gone ~6 s after T+290; from 150 km (below the horizon, then -1 mag) 0;
  following a Falcon 9 -18 → 1.0; a retiree re-entry from 120 km -3 → -6.4: 0.4 → 0.94; a Starlink breakup seen
  overhead from the ground -6.4 → 0.84 for minutes, followed -16 → 1; a day-21 cascade night sky -1 .. -2 → 0. The
  intro rule and the 2 s / 6 s slews are unchanged. Open: dust and fireballs are not tested against cloud; a caught
  ship in its tower reads stage_mag ~-5 from 12 km (harmless at that map).
  **Standing in a lit beam site raises the upwell (2026-11-24, issue_20261124_190033 "Being in proximity to reflect
  targets needs to play upwell music").** Its beam source was only `glare_n`, the mirrors glaring ON SCREEN: in a site
  the mirrors are overhead and the reporter looked at the lit ground (el -53 deg), so glare_n was ~0 and nothing rose;
  `beam_site` / `beam` drive only the between-track layers. New driver `beam_near` (summed in the beam readback loop
  beside `beam_site`, eased 1.5 s): each converged beam (1 / (1 + (aim / 10 deg)^2)) whose SITE is within 5 km of the
  eye counts 1, smoothstep to 0 at 12 km (3-D distance, so high above a site counts less). Map 0.5 -> 0, 2 -> 0.6,
  6 -> 0.9, 15 -> 1. Not `beam_site`: its 15-km full radius plus 25-km tail reads ~60 on the Topaz site from 50 km,
  more than a dozen-beam site reads standing in it. Measured (the report's shot replayed, time at 1x, a track playing;
  harness_runs 20261124_201911_c04_sound, 20261124_203607_c04_b): glare_n 0 throughout; beam_near 27 at 1 s, 97 at
  9 s (site 31, 106 converged beams, 2.7 km off); target 1.0, the stem's gain 0.24 at 1 s and 1.0 at 9 s. Moved 51 km
  north (500 m up): beam_near 3.8 after 8 s (the 1.5-s ease running out), 0.02 after 20 s, stem gain 0 (beam_site
  still 34 there).
- **The beam layers speak only BETWEEN tracks**, under the `music_gap` driver: 0 while a track plays,
  a triangle over the silent gap (0 at its start, 1 halfway, 0 at its end — a generous swell, never a
  cut when the song ends), 1 when no music is audible (player off or paused, music volume or the
  altitude fade below 3%), slewed 1/4 per second. Both beam layers carry `"music_gap": [0, 1]`.
- **The beam sound is two layers (2026-09-27 rework).** The first cut (`beam_swell`, a saw stack on a
  `beam_view` driver — beams near the camera's line of sight) read as an FPV drone, and flying through
  the atmosphere put you next to beams you were not looking at, so it sounded the same almost
  everywhere. Now:
  - **`beam_glare`** (synth `pad`) is SCREEN-SPACE: its drivers `glare_n` / `glare_sum` count the flares
    actually glaring on screen, with the glare sprites' own test (`b = log2(effectFlare)/2` past
    `glareThreshold`, in the view with a soft frame edge). Source: `sat_flare.comp`'s bright-flare list
    (`oceanGlintBuf`, every satellite at effectFlare ≥ 1 with its ENU direction), copied each frame into
    host-visible `glareReadBuf` at the end of `recordCompute`; `computeAmbienceContext` projects it and
    zeroes the count after reading, so a frame whose flare pass was skipped reads an empty list. Not
    occlusion-tested (the sprite tests that per pixel). Range: **0 to ~470** — facing the Reflect ring
    from a lit site hundreds of mirrors glare at once (0.06 facing away, 0 from 120 km). One flare = two
    hollow voices (the chord's fifth and octave on 8× the root) that bloom and fade; more flares add
    voices down a fixed ladder (root, third, the ninth against the octave, fifth below, seventh, root two
    octaves down, sixth, then the tension tones), so the chord deepens and crowds with seconds; the
    combined strength grows each voice's pitch warp and opens the filter.
  - **`beam_site_hum`** (synth `bass`) is NOT directional: `beam_site` sums converged beams (aim error
    against the same 10° the cloud clustering uses) with a soft proximity to their SITE — 1 each within
    15 km of the camera, 1/(1+(excess/25 km)²) beyond. ~180 on the Topaz site, ~10 from 120 km. It is the
    bottom of the sound: a pedal on the tonic that grows drive, sub, throb and a downward sag with it.
  Both are mapped with multi-point mods (`"in": [0, 1, 3, 10, ...]`), since a linear ramp saturated on
  the first hundred flares. A param that is BOTH a `params` entry and a `mod` target is overwritten by
  the root write every frame (`Ambience::update` applies mods, then root and tonal params).
- **Tonality: the ambience is in the music's key (2026-09-27, `MusicAnalysis`, `updateTonality`).**
  Kept for the pitched beds (LEO cabin, comms and datacenter drones) and the between-track beam pad;
  the glare during a track is the upwell stem, not a synth.
  Every playlist track is analysed once (`music::Library`, worker thread; SYNCHRONOUS in a harness run so
  a script hears the same key every time) and cached as `<user data>/music_analysis/<track>.analysis.json`
  keyed by file size + write time + `kAnalysisVersion` (the exe folder's cache is a read-only fallback,
  which is what a harness run finds warm) — a track dropped into `assets/sound/music` is analysed on its
  first launch. Mono 11025 Hz, 8192-point FFT (1.35 Hz bins), spectral peaks → **tuning** (the circular
  mean of each peak's offset from the semitone grid) and a **tuning curve** (8 s windows, 1 s steps),
  **chroma** with each frame's local tuning removed, **key** (Krumhansl-Kessler on chroma + bass/2), the
  **pitch set** (3-7 strongest pitch classes) and a **chord timeline** (3 s segments, triad / sus / power
  templates). ~1 s for all three tracks. gravity_wave: Ab (1 2 3 4 5, Absus4) with its piano's bend
  visible as a ±30-cent swing of ~50 s period in the curve; fuse: G minor (+6 cents, steady); leo_motif:
  C major (−19 cents). Chroma-template harmony is rough (sus4 and sus2 on different roots are the same
  notes), which is why a chord is only ever used as a SET of pitch classes.
  The runtime: while a track plays the root is its tonic at the curve's pitch where the music is (the
  ambience bends with gravity_wave), the scale its pitch set, the chord its chord at the playback
  position; in the gap between tracks the root glides from the last track's to the next one's tonic over
  `tonality.gap_glide` of the gap (masks switch halfway); the octave is chosen when the SOURCE changes
  (nearest the current root, then kept in `root_range_hz`), so a new track is at most a tritone's glide,
  and nothing moves faster than `slew_semitones_per_s`. Synth params `{"tonal": "scale"|"chord"|
  "tension"}` receive the masks, RELATIVE to the root; `tension` (b2 + #4 by default) is reached only by
  the pad's last voices — the "beautiful but deeply uncomfortable" part, over the music's own notes.
  Off (Sound tab "Key follows the music", `audio.ambience_root_follow_music`), or before the analysis is
  ready, the root is the Tonal root slider and the scale `tonality.fallback_scale` (Aeolian).
- **Drivers are the listener's, i.e. the CAMERA's** (follow mode: the camera, not the parked
  telescope): `alt_m agl_m ground_m` (GPU ground, like harness `state`), `lat_deg lon_deg`,
  `sun_el_deg`, `ocean_near/_wide` (`oceanMaskCpu`: a full-resolution 1-bit mask from the DEM —
  the 18 km/px `earthElevCpu` made every coastal town half ocean), `veg forest desert ice`
  (classified from a 2048×1024 copy of the DAY MAP, so the sound agrees with the ground as drawn;
  the map is a dry-season mosaic, the Great Plains read tan — "not desert, not ice" is the grassland
  test), `urban` (night lights, the dome's response curve), `beam` (the `groundBeams` Gaussians at
  the origin: ~1.8e6 in a lit spot's core), `glare_n` / `glare_sum` / `beam_site` (the beam sound —
  see above), `aurora` (oval band only), `wind` (value noise over
  ECEF direction and sim time — the jet stream and the alpine/desert/ice/sea winds), `cloud` (the 2D
  coverage map's value overhead: bilinear over the 1024×512 `earthCloudsCpu`, drifted by the same
  `cloudPhase` the surface overlay uses and eased over 1.5 s so a Go to cannot step it — `wind_ground`
  follows it, a full bed under cloud and a light breeze in clear air, so the wind is loud in some
  places and quiet in others), `time_scale`, `following`, `intro`, and per shell group
  `<g>_count` / `<g>_near_m`, and `speed_mps` / `eas`: the camera's ECEF speed and its
  equivalent airspeed `v·√(ρ/ρ0)` (8.5 km scale height), eased over 0.3 s. **No layer uses them:** a
  `wind_rush` layer on `eas` was removed at the user's request — it swamped every other layer
  whenever the camera moved and lingered — so don't re-add movement sound without asking. A jump of > 20 km in one
  frame (observer, Go to) counts as no motion, so a teleport never whooshes; time warp alone moves
  nothing in ECEF, and orbital speed in vacuum gives eas ≈ 0.
- **Shell proximity is closed form, not a roster search.** Walker density at latitude φ is
  `N / (2π²R² √(sin²i − sin²φ))`, RandomShell uniform over the band, count within hearing range
  `σ·π·(H² − dr²)`, nearest `√(dr² + (0.5/√σ)²)`. **A Disk is not one plane:** each SSO ring's
  inclination follows its own altitude, so across the AI disk's 1400 km the outer rings are tilted
  hundreds of km from the inner ones at that radius. The code takes the plane of the ring nearest
  the camera (its first satellite, in `initConstellation()`'s ring order). The first cut used one
  plane and read "0 satellites" from inside the disk; a second bug clamped the ring spacing to ≥ 1 km
  when the AI disk's is 0.7 km, which picked the wrong ring. **The deployment era (2026-10-21):** N is only the
  satellites there now — `rosterRangePresentFrac(i0, i1, t)` (each range's sorted born / gone seconds from
  rosterLife, cached until it changes; 1 with the era off) per constellation, and per filed group of a Shells entry
  (Starmind fills its shells one after another): in 2020 the Starlink drone is Gen1's first fills, not the 2036 shell.
- **Offline mode (harness).** A muted harness run initialises the engine with NO device
  (`App::run` → `AudioSystem::init(offline)`): nothing is audible and nothing is mixed until
  `audio record` pulls the graph synchronously (`renderWav`, with a 0.25 s discarded pre-roll and
  per-1/60 s event ticks). Offline renders outrun miniaudio's streamer — the music came out with a
  0.25 s hole every second — so offline, streamed sounds are DECODED instead (music on the first
  recording that asks for it, loops at creation). In the live app loops STREAM. A voice is created
  the first time its layer becomes audible, **on a worker thread** (2026-10-21, `AudioSystem::addAmbienceLoopAsync`
  / `addAmbienceSynthAsync`: the handle at once, the voice silent until made, then it takes the gain set meanwhile;
  `voiceSynth()` is null until then, and `Ambience` resolves the synth's parameter indices once it is up). Made on the
  main thread it was a 5-50 ms hitch each time (~50 ms of the first frame). `renderWav` and `clearAmbience` wait for
  voices still being made, so an offline recording hears every voice asked for before it.
- **In a browser the page's thread neither mixes nor reads** (2026-12-27, `src/WebSound.h`, `web/vkwgpu/sound.cpp`, `web/page/sound.js`;
  the owner on an S22: "incredibly choppy"). *The cause, measured:* miniaudio's device there is a ScriptProcessorNode of 2048 frames (43 ms)
  whose callback runs on the page's thread, which is the app's. Late, it is not silent: Chrome plays its two old buffers again. With frames of
  100-280 ms and one of 700 every 10 s, 37 % of 111 s were such replays (484 of them). *And a second one behind it:* a read of an open file is a call
  to the page's thread. Decoding ran on a worker, but every 16 KB of an MP3 waited for a frame: with the first cause mended and this one left,
  the first track (3.4 MB, scanned whole for its length) had not begun after 50 s. *Now:* the engine has no device; a thread mixes 480 frames at a
  time into a ring, 100 ms ahead (a phone 200; half as much again whenever it ran dry, slowly less when far more than half was never needed),
  and an AudioWorklet plays it. Files lie whole in memory (compressed: 1-8 MB each; the page's own copy goes when the file is closed). A track is
  fetched and opened by a worker and starts when it is there (`adoptTrack`), but the start of the program and Replay Intro wait for it (`cued`): the
  intro is cut to it. The two stems start that much further ahead (`startSynced`): the mixer catches up in bursts. Result under the same load: no
  gap and no replay, also with every core taken; five minutes with places and tracks changing, the same. Mixing costs 9-17 ms a second of sound, on a
  worker; it was 40-78 ms of the page's own thread (slowed 4 x for the test, so about 10-20). A hidden page fades out and its context stops; the
  music goes on from there. While a video records it plays on. Test it with `web/tools/sound_probe.js` (web/README.md, "Test"); `audio state` ->
  `output`, and the log's `sound:` line every 60 s (10 s after a gap), count the gaps.
- **Levels.** At level 1, gain 1 and the default bus volume every synth kind measures ≈ −24 LUFS
  (`ambience_solos.satcmd`); samples are normalised to −24 LUFS. The table's gains then set the mix
  so each tour stop totals ≈ 10 dB under the music (≈ −35 against its ≈ −25 LUFS). No tonal
  "melody" content: hums are noise through resonances, beeps are data bursts.
- **Collision sounds (2026-11-03, issue_20261030_180204; `impactStep` in SatelliteSimAmbience.cpp, `ImpactSynth`
  "impact", layer `impact` in group space, driver `impact`).** Space carries no sound: the hit is the film's
  convention, one per collision drawn up close (kCollVis: pair collisions and, since 2026-11-14, the bright grid hits), sent when the step's sim interval (thunderStep's
  nowP, now] holds the impact (with the flash's impact frame; none across a > 20 s jump, so none at 1 h/s). The
  driver is up from the projectile's approach (45 s) to 6 s after, so the voice exists before the hit. Parameters:
  energy E = 0.5 mT mP / (mT + mP) vrel^2, e01 = (log10 E - 6) / 6; closeness (1 + d / 2 km)^-0.75 in orbit,
  (1 + d / 300 km)^-0.75 with the eye under 100 km; gain (0.35 + e01) x closeness; bass 0.6 e01 + 0.4 (log10 mass - 1)
  / 3.5 (a sine falling an octave onto 80 - 50 bass Hz); orbit: cutoff 1.5-9 kHz, attack 2-30 ms, a 15-ms crack and a
  reverb send 0.6 x closeness, t60 0.4 + 0.8 bass; ground: cutoff ~250 Hz, attack 80 ms, decay 1 + bass s, no crack,
  t60 1.4 + bass. The impact synth is NOT high-passed (its thump is the point); since 2026-11-21 its output limit is bent onto 0.98
  above 0.8 (a big hit close by passed full scale), `impactShape` holds the shape shared with the launches' distant
  booms, and the launches' thumps are hits on this synth ("Rockets have their own layer" below). Measured (`audio record ... solo=impact`,
  the report's Starmind pair, 1.4e11 J, mass 5000 kg): 0.3 km gain 1.09, crack 0.82, cutoff 8.3 kHz, reverb 0.51, LUFS
  -29.5; 256 km gain 0.032, cutoff 1.7 kHz, LUFS -56.6; ground 579 km gain 0.54, cutoff 249 Hz, centroid 52 Hz,
  LUFS -33.8. Harness `kessler state` -> `collision_sounds`, `collision_sound_preview`. Offline (muted harness), a hit
  pushed between recordings waits in the synth's queue and plays at the start of the next `audio record`.
- **Thunder is played by a playhead per flash (2026-11-21, issue_20261121_163317; `thunderStep`, `thunderInsertSource`
  in SatelliteSimAmbience.cpp).** Each flash's channel is a source (`addThunderSource`: its pieces in Earth-fixed axes)
  whose front leaves at the return stroke at 343 m/s of sim time. Per source the step keeps `play`: the path
  difference, in metres behind the channel's nearest piece for the listener NOW, that has been heard. The front is at
  w = 343 (t - t0) - min(the nearest piece's distance, the cap); the roll starts when w reaches 0 by a genuine arrival
  (the front was still ahead on the last step, or the source is new and that close), then `play` follows w: never
  back, and at most 3 x 343 m per sim second. What arrives in a step is the pieces whose path difference `play`
  crossed (length x weight / r^2, more across the line of sight) as power per sim second, eased 15 ms up / 80 ms down;
  level = 270 sqrt(power) x energy, fading out between 20 and 40 km. So a roll whose front reaches the listener is
  heard once and whole at any frame time; a listener flying in faster than sound hears it compressed at most 3x; one
  outrunning it hears it when the front catches up; with time held `play` holds and goes on at release; a jump (> 5 km,
  > 20 s) or a flight in from beyond 45 km behind a front that already passed is silent.
  **Sounds arrive instantly by default (2026-11-24, issue_20261124_192804)**: Sound tab "Sounds arrive instantly"
  (`audio.sound_instant`, on; `soundDelayCapS()` = `kSoundInstantS` 0.15 s, else the 3-s cap below, else unbounded) is
  the one cap every distance-delayed sound reads: the thunder front (`thunderStep`, the harness's `arrives_in_s` and
  `arrive_s`), the rockets' retarded time (`launchSounds`) and their bangs (`launchThumps`). The collisions, the far
  rumble and the far boom were never delayed. A roll still plays over its channel's path differences (its length is
  the channel's shape, not a delay). Why 0.15 s and not 0: the thunder layer opens (0.1-s fade-in) only when a front
  is within 700 m of arriving, so a cap of 0 would start a close strike's snap under the fade, and the roar's
  retarded-time scan needs g(T) < 0 to find a crossing (with 0 it finds none and the roar goes silent). 0.15 s is
  inside the ~0.1-0.2 s audio-visual sync tolerance. With it off, the 3-s toggle shows (Settings hides it while
  instant is on). Measured (one ground stroke spawned 10 km off, nearest piece 9.63 km, the same kept source through
  `lightning thunder sim` in each mode; harness_runs 20261124_201911_c04_sound): first sound 0.16 s after the flash
  (instant), 3.01 s (3-s cap), 28.09 s (full trip); the roll 4.7 s and its energy the same in all three
  (e_pushed 5.82); the layer at 0.9 at the first sound in each. A Starship from 12.7 km (`launch next pad_dist_m=12000`,
  harness_runs 20261124_210431_c04_d): instant, the roar at level 2.04 by T+5 (emitted 0.15 s earlier) and the near
  bang sent; full trip, roar 0 at T+7 (it needs 37 s) with only the undelayed far rumble (0.21); 3-s cap, 2.04 again.
  Switching the setting mid-launch can re-send a bang whose arrival time moves back past the step (harmless).
  **The delay is capped at 3 s when instant is off**: Sound tab "Distant sounds arrive within 3 s" (`audio.sound_quick`, on;
  `kSoundQuickS`): the front counts as arrived after min(distance, 1029 m), so a flash 20 km off rolls from 3 s after
  it, with its distance's level and cutoff; a strike inside 1 km keeps its exact flash-to-bang time. Off = the full
  3 s per km. The same cap is on the rockets' retarded time (`launchSounds`). Why a cap: in the report's storm the
  flashes were ~20 km off (thunder 60-85 s later, weak) and the reporter flew at 1.1-2.1 km/s with time often held,
  so the thunder of a flash was almost never heard near it; with the listener still, the old model dropped nothing
  there. Voices: a flash keeps its voice (8 in the synth), a new one takes a free voice, and with none free it joins
  the voice nearest in distance (powers add): nothing is dropped, no voice changes hands mid-roll. Sources:
  `kThunderMaxSources` 96; at the cap the one that matters least leaves (heard or passed, else the farthest). Layer
  `thunder`: fade-in 0.1 s; its driver is up from ~2 s before a front arrives, through a roll (a hold too), to 4 s
  after. It REPLACED the per-frame zero crossing of g = distance - 343 (t - t0) (2026-10-10): a roll was whatever
  pieces changed sign in a frame, the 48-source list dropped its OLDEST (in a wide storm the far flashes evicted the
  near ones before their sound came), and a new flash took the voice "silent longest" or, with all 8 sounding, was
  dropped for the frame. Measured with the same kept flashes before / after (`lightning thunder sim`): 80 flashes in
  24 s, 0.4-25 km around a still listener: heard 50 of 80 before (19 evicted by the cap unheard, 11 never given a
  voice, 85 voice steals), 80 of 80 after, the same at 30 ms and 8 ms steps, at 100 m/s (80 of 80; before 46) and
  across a 5-s hold; no source delivered under half its energy (before: 22). At the reporter's flying speed (1 km/s)
  the report's storm gave 0.0 s of thunder in 60 s before and 42.6 s after (0.0 s with the full delay). Harness: `lightning thunder log on|off|clear`, `state [name]`, `save <name>` / `load <file>`,
  `sim [name] [dt_ms=] [seconds=] [speed=] [hold_at=] [hold_s=] [jitter=]` (docs/HARNESS.md); with the log off the
  instrument costs nothing.
- **A close strike has a snap, a crackle and a boom (2026-11-21, issue_20261121_163317; `ThunderSynth::startStrike` /
  `strikeTick`; `thunderStep` sends it once, as a roll starts, for a channel whose nearest piece is within 8 km:
  pushEvent [_, energy, km, pan, 2]).** The snap: bright noise (700 Hz to 9 kHz / (1 + km / 0.4)), 0.3 ms up, 12 + 70 ms
  down, level 1 / (1 + km / 0.35), gone by 6 km; the crackle: sharp ticks (1.8-8 kHz), ~400 a second thinning to 25
  over half a second, 1 / (1 + (km / 0.5)^2); the boom: a sine falling 75 -> 34 Hz with brown noise under 240 Hz, attack
  6 ms + 12 ms per km, decay 0.45 s + 0.12 s per km, 1 / (1 + km / 2.5), faded out between 4 and 8 km: so the snap's
  band and level fall fastest with distance and the boom carries, as outdoors. **A loud roll keeps its shape**: per
  voice `pk` follows the roll's largest level (falling back over ~1.5 s) and the whole roll is scaled so that peak
  plays at 2.5 + 0.45 log2(pk / 2.5); a roll that never passes 2.5 (a strike beyond ~10 km) is untouched. Until then
  the level was clamped at 8 and the limiter did the rest: a strike within ~3 km was 6-10 s of noise held flat at the
  limiter, with no onset to hear as a snap and nothing after it to hear as a boom. The thunder and impact synths'
  output limit is x / (1 + |x| / 2) as before up to 0.8 and then bent onto 0.98 (the old ceiling was 2). Measured
  (`lightning thunder sim`, one ground stroke, the same channel before / after; all five distances and the published
  references in qa/waves/20261121/resolutions/c09.md): at 0.3 km the first 250 ms against 1.0-1.25 s later
  -1.9 -> +4.9 dB, the 2-8 kHz band in the first 100 ms against 300-800 ms later +0.3 -> +7.5 dB, the band under 80 Hz
  at its peak in the first 500 ms against 1.5-2.5 s later +1.7 -> +5.3 dB; at 30 km -36.9 -> -37.5 LUFS, bands within
  1.8 dB. How it sounds is the user's to judge.
- **Rockets have their own layer, a far rumble and thumps (2026-11-21, issue_20261121_164722; `rocketStep`,
  `impactStep` in SatelliteSimAmbience.cpp, `launchSounds`, `launchThumps` in SatelliteSimLaunches.cpp).** Layer
  `rocket` (group space, a thunder synth whose voices are rockets, driver `rocket`: up from 3 s before a sound to 6 s
  after) replaces the thunder layer's voices: it is heard from any height (the thunder layer is gated off above
  12-25 km) and never competes with the flashes. One voice a burning stage carries (a) the ROAR through the air: the
  retarded time (travel time capped at 3 s by default), level 9 sqrt(flow / 2500) x 1 km / r capped at 16 (it was 8),
  thinning with the air at the rocket (20-km scale) and at the listener (gone between 12 and 25 km up); in the synth
  brown + pink noise low-passed by distance over a 62-Hz layer and a ~36-Hz band (`rocketTick`: gain 0.0082, sub
  2.4, deep 2.4), Mach-wave crackle, built up over ~3 s when it first arrives; and (b) the FAR RUMBLE of the stage as
  it burns now (no delay: the film's convention, as for the collisions): 2.2 (flow / 2500)^0.25 (1 + r / 300 km)^-0.75
  (the collisions' ground law), faded in between 8 and 40 km (nearer, the air carries the real thing) or wherever
  the listener is above the air, out by 2000 km; brown noise under ~115 Hz in slow swells. Both feed the echo.
  **Thumps**: ignition, staging, and the booster's relights (boostback, entry, landing burn) are each one hit on the
  `impact` synth, the collisions' own: the BANG through the air when its sound arrives (within 150 km; gain (0.20 +
  0.25 k) / (1 + r / 1.5 km), k = log(flow1 / 300) / log(70): Starship 1, Falcon 9 0.51; staging x0.8, a relight
  x0.6; a crack and a bright body up close), and the distant BOOM at the event itself: `impactShape`, the collisions'
  own distance law, cutoff, decay and reverb (from under 100 km the low-passed ground variant) at 0.12 of a
  collision's level with a 30-ms attack, faded in like the rumble. The old "punch" (the roar x3 with a falling thump
  inside the same voice) is gone. Measured (`audio record ... solo=rocket+impact`, a Starship lift-off, master 0.4 /
  ambience 0.7, the layers at their play gain; before = the thunder layer at its play gain): the roar 300 m from the
  pad -21.8 -> -15.0 dBFS RMS (-26.9 -> -19.4 LUFS), under 80 Hz -22.1 -> -15.3 dBFS, true peak -8.6 dBFS; 5 km
  -25.6 -> -23.5; 25 km -39.5 -> -30.9; 100 km -55.2 -> -36.6 dBFS (-60.5 -> -41.2 LUFS, centroid 54 Hz). Ignition at
  300 m: a 50-ms level of -14.5 dBFS out of silence, the roar -15.3 dBFS 2-4 s later; staging heard from the pad's
  5 km: -20.4 dBFS, 11.8 dB over the second before, risen in 8 ms; ignition from 100 km: -21.0 dBFS,
  +36.9 dB in 6 ms. The whole ambience during the lift-off 300 m away totals -19.2 LUFS against the music's
  -30.1 (the levels rule's 10 dB under the music holds from ~100 km out: -28.2 at 5 km, -38.6 at 100 km). Harness:
  `launch state` -> `sounds[]` (`level`, `rumble`), `thumps[]` (kind, far, t_plus_s, dist_km, gain, ...), `thump_soon`.
  `launchSounds` and `launchThumps` walk one list of the launches that can be heard at all (`launchSoundCandidates`:
  lift-off within -30 .. +1500 s, the pad within 3000 km, refreshed once a second): L.live holds thousands of batches
  and the lookups alone were ~0.15 ms a frame for each. CPU of the whole ambience step with both 2026-11-21 changes
  (`hitches threshold 1` / `bysum=1`, mean per frame): updateAmbience 0.241 -> 0.125 ms in the report's storm,
  0.712 -> 0.552 ms with 40 flashes spawned in 12 s (thunderStep, which holds the rockets and the thumps: 0.19 -> 0.06 and
  0.67 -> 0.48 ms).
- **Every synth output is high-passed** (wind 45 Hz, surf 55 Hz, disk 60 Hz, hum 32 Hz, saw 40 Hz, pad
  110 Hz, bass 28 Hz) and the
  sample beds per source in `make_ambience.py`: the first wind was a sub-bass wall (brown noise
  through a gentle band-pass) and its gusts were a linear swing that measured flat — gusts are a
  swing in dB now.
- **Sample hosts (2026-12-19).** `make_ambience.py` takes Freesound (CC0), `"host": "ia"` (archive.org items, mostly
  the radio aporee maps; a `publicdomain` licenseurl) and `"host": "nps"` (National Park Service libraries), refuses
  anything else, and writes `CREDITS.txt`. Freesound's and OpenGameArt's robots.txt disallow AI agents: an agent adds
  sounds from the other two. Loops carry `rate` (24 kHz where nothing lives above 12), `lowpass`, `crest` (holds
  transients); calls carry `cuts`. The windows were chosen by spectrogram (steady, no voices), not by ear.
- **Samples are FLAC** (gapless loops; MP3 encoder padding breaks a loop seam, and miniaudio has no
  Vorbis). Loops at 32 kHz, 36-42 s. Sources are Freesound CC0 previews (128 kbps); a lossless
  original dropped into `build/ambience_cache/<id>.wav` is preferred on the next run.
  **Two are the user's own (FL Studio), not generated — don't normalise or regenerate them:**
  `vlf_earth.flac` (real whistlers, MEO: in over 1500-3000 km, out over 25000-50000 km) and
  `firmament.flac` (a pad on one long ramp from 1000 km to full at 40000 km, 8 s fade-in). Both are
  44.1 kHz, 55.2 s — the length of `leo_motif.mp3`, the music track written alongside them. They are
  not at −24 LUFS (vlf_earth −20, firmament −29): the table's gains (0.16, 0.42) compensate.
  `make_ambience.py` credits them in `CREDITS.txt` (`ORIGINAL_NOTE`).
  The jungle pair is one recordist's Amazonian set — `jungle_day` (676675) and `jungle_night` (868746,
  a night frog and toad chorus), both by felix.blume (2026-09-26); the first jungle day recording
  carried people talking, which is why the day bed and a night twin were re-sourced together.
- **Music player** (`AudioSystem`): the playlist is `assets/sound/music/` in the composer's order —
  `gravity_wave` ALWAYS first (the intro is cut to it; Replay Intro restarts it), then `fuse`,
  `leo_motif`, `BIOS` (`kOrder` in `setAudio`, case-blind) — then any other mp3/flac/wav in
  case-blind name order (`*_upwell.*` excluded: each is its track's stem — see the glare bullet above).
  **The intro belongs to Gravity Wave:** no upwell while `showIntro` (a replay drops it within 1 s),
  and the whole ambience bus at half (`AudioSystem::setAmbienceFade`, `ambIntroFade`, back over 2 s
  when the intro ends). The Sound
  tab's track line shows `+upwell N%` while a stem is up. Between tracks a silent gap (`musicGapS`, 30 s, Sound tab advanced) gives the ambience
  room; pause freezes the gap too. Sound tab: current track + position (or "Next: … in N s"), `<<`
  (restart if > 3 s in, else previous), `||`/`>`, `>>`. `loadTrack` must not call `stopMusic()` — that
  also switches the player off. **Music fades with altitude** (`updateAmbience` →
  `AudioSystem::setMusicFade`, a multiplier under the user's music volume): full to 1500 km, half at
  5000 km, silent from 35786 km (GEO/HEO), linear in log altitude, slewed 1/4 per second — the high
  orbits belong to `vlf_earth` / `firmament`. The intro tops out at 300 km, so it is unaffected.
- **Sound tab**: under "Ambience now", the key line (`tonalityLine()`: key, chord, root, source), and the toggle
  "Distant sounds arrive within 3 s" (`audio.sound_quick`, on: thunder and rocket noise never later than 3 s; off:
  the full speed-of-sound delay; "Thunder is played by a playhead" above).
  **Advanced**: "Key follows the music" (on), music gap, fade in/out multipliers, tonal root (used only
  with the key not following), seven group gains —
  `buildCloudSliderRows(..., marksPreset=false)` at slot idx 99-109 (the slot arrays are 112 now;
  idx 110/111 are the satellite ocean-glint pair below, rendered from the Ocean tab).
- Verification: docs/HARNESS.md "Ambient sound" — `audio state/record/expect/force/music/tonality`,
  `ambience_tour.satcmd` (self-checking), `ambience_beams.satcmd` (the glare drivers read back per
  camera heading and the site hum by distance, then the beam voices recorded), `ambience_tonality.satcmd`
  (the key per track and the glide through a gap — `audio music end` ends a track offline),
  `SoundTool --render/--analyze`, `imgtools.py audio` (spectrograms, LUFS). How it SOUNDS is the user's
  to judge.

---
