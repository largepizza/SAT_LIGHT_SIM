# Ambience

The ambience is a set of sound *layers*, each a looping sample, a stream of one-shots or a procedural
synthesiser voice, whose volumes follow the camera's context: altitude, the Sun, the ground underneath (its
biomes, the shore, the city), the rain and wind, nearby satellites and wreckage, the flares on screen. This page
documents the layer table so it can be edited, lists every context value a layer can depend on, and describes the
voices, samples and level conventions.

The music player and the key-following system are on [Music and tonality](music.md); the overview of how the
two relate is on [Sound](index.md).

## How a layer's volume is decided

The table lives at `assets/sound/ambience/ambience.json`. It is moddable: edit it, rebuild (see the warning
below) and the next launch uses it.

Each frame the sim computes a set of named numbers called **drivers** (altitude in metres, Sun elevation in
degrees, the ocean fraction nearby, and so on). Every layer turns those numbers into a target gain:

\[
g_\text{target} = \text{gain} \times g_\text{group} \times \prod_{\text{when}} r_i \times \max_{\text{any}} \Big( \prod r_j \Big)
\]

where each \( r \) is a **ramp**, a smooth step from 0 to 1 over a range of one driver. The layer's actual
gain then slides toward the target at a fixed rate. Because every condition is a ramp and every change is a
slide, nothing in the table ever switches a sound on or off abruptly: every transition is a crossfade.

!!! warning "The table only reaches the app through a build"
    `ambience.json` and the samples are copied next to the executable by the build's runtime-file sync
    (see [Building](../development/building.md#runtime-files-next-to-the-executable)). Edit, build, then run;
    otherwise the old table plays. A broken table is a load error, written to `satlight_log.txt` as an
    `ambience:` line, and the ambience is then silent.

## The table format

The top level has five keys:

| Key | Purpose |
|---|---|
| `version` | 1 |
| `tonality` | how the key is derived from the music ([Music and tonality](music.md#the-tonality-block)) |
| `music_upwell` | the upwell stem's gain from one or more driver maps ([Music and tonality](music.md#upwell-stems)) |
| `shell_groups` | groups of constellations whose proximity becomes drivers ([below](#satellite-shell-drivers)) |
| `layers` | the list of layers |

Keys starting with `_` (`_about`, `_note`) are comments and are ignored.

### A layer

| Field | Type | Meaning |
|---|---|---|
| `id` | string, required | unique name; used by the harness (`audio force`, `audio expect`) and the Sound tab readout |
| `synth` / `loop` / `events` | exactly one | the voice: a synth kind, one sample file to loop, or a list of files to fire as one-shots |
| `group` | string | one of `wind`, `water`, `nature`, `city`, `space`, `machines`, `beams`; each has its own gain on the Sound tab |
| `gain` | number, default 1 | the layer's full-scale gain |
| `fade_in_s` | number, default 1.5 | seconds from silent to full gain (minimum 0.05) |
| `fade_out_s` | number, default 0.8 | seconds from full gain to silent (minimum 0.05) |
| `when` | object `{driver: ramp}` | every ramp multiplies the gain |
| `any` | list of `{driver: ramp}` objects | each object is the product of its ramps; the largest one multiplies the gain (an OR of alternatives) |
| `params` | object | synth parameters (synth layers only): a number, `{"root": k}` or `{"tonal": "scale" \| "chord" \| "tension"}` |
| `mod` | object `{param: mod}` | a parameter driven by a driver every frame (below) |
| `interval_s` | `[min, max]`, default `[6, 18]` | events only: random delay between one-shots |
| `pan` | number, default 0.8 | events only: random pan spread, -pan .. +pan |
| `gain_jitter` | number, default 0.3 | events only: each one-shot is quieter by up to this fraction |

File paths are relative to the table's folder. miniaudio decodes WAV, FLAC and MP3; use FLAC for loops
(see [Samples](#samples)).

### Ramps

A ramp is a list of two or four numbers:

- `[a, b]` rises smoothly from 0 at `a` to 1 at `b` (a smoothstep). If `a > b` it falls instead: 1 at and
  below `b`, 0 at and above `a`.
- `[a, b, c, d]` rises from `a` to `b` and falls from `c` to `d`: a band.

Example, three of the `crickets` layer's gates:

```json
"when": { "agl_m": [300, 30], "sun_el_deg": [-2, -10], "lat_deg": [-58, -50, 50, 58] }
```

Full volume below 30 m above the ground, gone by 300 m; full once the Sun is 10 degrees below the horizon,
silent while it is above -2 degrees; only between about 50 S and 50 N.

### Mods

A mod sets a synth parameter (or, for loop and events layers, `rate`) from a driver, every frame:

```json
"mod": { "level": { "driver": "cloud", "in": [0.2, 0.75], "out": [0.4, 1.0] } }
```

`in` and `out` are breakpoints of a piecewise-linear map, clamped at both ends. They must have the same
length, two or more points, and `in` must be monotonic (a falling list is reversed at load). Use more than
two points for drivers that span orders of magnitude, such as `glare_n`, which runs from 0 to several
hundred.

For a loop or events layer the only modulatable parameter is `rate`: it divides the events' interval (faster
one-shots). A parameter that is both in `params` and a mod target is overwritten by the mod every frame.

### Pitched parameters: `root` and `tonal`

A synth parameter written `{"root": k}` is set to \( k \times \) the **tonal root**, a frequency between
36 and 96 Hz that follows the music's key (see [Music and tonality](music.md)). Every pitched voice in the
table is a multiple of the same root, so voices whose zones overlap stay consonant: the comms drone sits on
2x the root, the datacenter hum on 1x with its whine on 16x, the LEO cabin hum on 1x, the aurora hum on 2x.

A parameter written `{"tonal": "scale"}`, `"chord"` or `"tension"` receives a 12-bit pitch-class mask
*relative to the root* (bit \(k\) is \(k\) semitones above it): the track's pitch set, the chord it is on
now, or the tension tones from the `tonality` block. Only the glare pad uses them.

### Validation

The table is checked when it loads, and any of these is an error that stops the load:

- a driver name nobody registered (a typo in a driver is never a silently muted layer);
- an unknown synth kind, or a parameter or mod that the synth does not have;
- a ramp that is not two or four numbers; a mod with mismatched or non-monotonic breakpoints;
- a duplicate `id`; a layer with none of `synth`, `loop`, `events`;
- an `events` list with no files; a `root_range_hz` that spans less than an octave.

A missing sample file is not a load error. That layer is marked failed (the harness's `audio state` shows
the reason) and the rest play.

## Context drivers

The drivers are computed each frame in `SatelliteSim::computeAmbienceContext()`. They describe the
**listener, which is the camera**: in follow mode the camera rides with a satellite and the drivers follow
it, not the parked ground observer.

### Position and environment

| Driver | Unit | Meaning |
|---|---|---|
| `alt_m` | m | the eye's height above sea level (never below the ground) |
| `agl_m` | m | height above the ground |
| `ground_m` | m | ground height under the camera: the GPU's detailed terrain when the depth pass runs, else the CPU's coarse DEM copy |
| `lat_deg`, `lon_deg` | deg | geocentric latitude and longitude of the camera |
| `sun_el_deg` | deg | the Sun's elevation at the camera |
| `sun_limb_deg` | deg | the Sun's elevation above the camera's own horizon, its dip included: above 0 the camera is in sunlight, at any height |
| `ocean_near` | 0..1 | ocean fraction within about 3 km (a full-resolution land/sea mask built from the DEM) |
| `ocean_wide` | 0..1 | ocean fraction within about 25 km |
| `shore_m` | m | distance inland of the shoreline as the terrain draws it (the sea's or a lake's edge, coves included), negative on the water; clamped to ±19 500 m, and 19 500 from 20 km above the ground up |
| `veg`, `forest`, `desert`, `ice` | 0..1 | land cover under the camera, classified from the colour of the day map averaged over about 60 km |
| `grass`, `savanna`, `shrub`, `boreal`, `temperate`, `tropical`, `tundra` | 0..1 | each class's share of the *land* around the camera on the [biome map](../simulation/wildfires.md#the-biome-map): 3 × 3 texels (about 20 km each) under a tent that moves with the camera, so a border between biomes is a crossfade; water texels do not count |
| `variety` | 0..1 | a slow, smooth pseudo-random field over the ground (features about 150 km across) and sim time (about 3 days): which of two recordings of the same thing a place has |
| `urban` | 0..1 | city brightness from the night-lights map, through the light-pollution dome's response curve |
| `wind` | 0..1 | a smooth pseudo-random wind strength over position (about 500 km cells) and sim time (hours); deterministic for a place and time |
| `cloud` | 0..1 | the 2D cloud coverage map directly overhead, with the same drift the clouds use; eased over 1.5 s; 1 if the map failed to load |
| `rain` | 0..1 | the rain rate around the eye (below), times the liquid share; eased over 2 s |
| `rain_driven` | 0..1.2 | `rain` pushed up by up to 60% in a gust: wind-driven rain lands harder |
| `gust` | 0..2 | the envelope of the gust fronts the rain and snow particles are blown by: 0 in calm air, about 1.5 at a strong gust's peak, rising over 1 to 2 s and decaying over 5 to 20 s ([Weather](../rendering/clouds/weather.md)) |
| `surface_wind` | 0..2 | the surface wind's speed at the eye over 15 m/s: the mean wind, storm outflow, gust fronts and a tropical cyclone's wind field |
| `tornado` | 0..2 | the funnels on the ground near the listener, each \( \sqrt{w / 150\,\text{m}} \times \ell / (1 + (d / 2\,\text{km})^2) \) for a funnel of width \(w\), lifecycle \(\ell\) (rising as it touches down, gone as it ropes out) and distance \(d\) to its nearest point between the ground and its cloud base; a waterspout counts half |
| `thunder` | 0/1 | 1 while thunder is arriving, about to arrive (within about 2 s) or ended less than 4 s ago; 0 otherwise ([below](#rain-and-thunder)) |
| `rocket` | 0/1 | 1 from about 3 s before a rocket roar or rumble arrives to 6 s after the last; 0 otherwise ([below](#rockets)) |
| `impact` | 0/1 | 1 from a nearby collision projectile's approach (45 s) to 6 s after the impact, or when a rocket ignition, staging or relight thump is about to sound ([below](#collisions)) |
| `aurora` | 0..1 | inside the auroral oval (the band only, no curtain noise), 0 when the aurora gain is 0 |

The land-cover classification uses the map as drawn, so the sound agrees with the ground the player sees.
The day map is a dry-season mosaic, which makes grassland such as the Great Plains read tan; "not desert and
not ice" is the coarse test for open grassland. The biome shares are the finer test: the biome map is built from
the same day map plus latitude, elevation and the ocean mask, and separates prairie from savanna, scrub, conifer
forest and tundra, so the shipped table gates its nature layers on them.

`shore_m` is what surf and gulls follow. It is the same signed distance the terrain shader cuts the coast with
(`shoreInlandM()`: the distance to the drawn shoreline, refined by the fine coast patches around launch sites, plus
the shader's cove noise), so a beach sounds where the sand is drawn. It is recomputed at most ten times a second,
and only once the camera has moved 15 m.

### Beams and glare

| Driver | Unit | Meaning |
|---|---|---|
| `beam` | arbitrary | Reflect Orbital light on the ground at the camera: the same Gaussian spots the sky shader draws, summed at the camera's ground point. About 1.8e6 at the centre of a lit spot, 0 outside |
| `glare_n` | count | how many flares are glaring on screen; each counts fully once it is 0.4 past the glare threshold. Eased up in 0.1 s, down in 0.6 s |
| `glare_sum` | arbitrary | their combined strength past the threshold, eased the same way |
| `beam_site` | count | Reflect beams converged on ground sites near the listener: each counts 1 within 15 km, \( 1/(1 + (e/25\,\text{km})^2) \) beyond, where \(e\) is the distance past 15 km. Eased over 1.5 s |
| `beam_near` | count | Reflect beams converged on a ground site within 5 km of the eye (3D distance: full to 5 km, smoothstep to 0 at 12 km; each beam weighted by \( 1 / (1 + (\text{aim error} / 10^\circ)^2) \)). Eased over 1.5 s; drives the music upwell stem inside a lit site ([Music and tonality](music.md#upwell-stems)) |
| `rocket_mag`, `stage_mag`, `fireball_mag`, `dust_mag` | mag | the upwell stem's other sources: burning engines, sunlit coasting stages close by, re-entry fireballs, collision dust clouds, each summed over the sources on screen or near the camera as an equivalent apparent magnitude (30 = none). Eased up in 0.15 s, down in 0.8 s ([Music and tonality](music.md#upwell-stems)) |
| `music_gap` | 0..1 | 0 while a track plays; a triangle over the silent gap between tracks (0, 1 halfway, 0); 1 when no music is audible (player off or paused, music volume or the altitude fade below 3%). Moves at most 1/4 per second |

`glare_n` and `glare_sum` apply the glare sprites' own test: a flare glares when the bloom's log response,
\( b = \tfrac12 \log_2 F \) for an effective flare \(F\), passes the glare threshold. They count only flares
inside the view, with a soft frame edge (full at 95% of the half-extent, none past 115%), so a flare leaving
the frame fades out. They do not test occlusion by terrain or cloud. The input is the flare compute pass's
list of bright flares, read back from the GPU every frame (the result of the frame two frames earlier). Facing the
Reflect Orbital ring from a lit site,
`glare_n` reaches about 470.

`beam_site` is about 180 standing on a busy beam site and about 10 from 120 km away.

### Time, state and motion

| Driver | Unit | Meaning |
|---|---|---|
| `time_scale` | s/s | sim seconds per wall second; time-of-day layers fade out under time warp |
| `following` | 0/1 | follow mode is active |
| `intro` | 0/1 | the intro cinematic is playing |
| `speed_mps` | m/s | the camera's speed in Earth-fixed coordinates (time warp alone moves nothing); eased over 0.3 s |
| `eas` | m/s | equivalent airspeed, \( v \sqrt{\rho / \rho_0} \) with an 8.5 km scale height: large low down, near 0 in orbit |
| `blackout` | 0..1 | the [Sun's Fury](../simulation/kessler.md)'s storm: its scripted shape over sim time, 0 outside it |

A jump of more than 20 km in one frame (teleporting the observer, Go to) counts as no motion, and a median of
three frames rejects a one-frame jump of the eye. No layer in the shipped table uses `speed_mps` or `eas`.

### Satellite shell drivers

Each entry in `shell_groups` registers three more drivers:

```json
"shell_groups": {
  "comms":      { "match": ["starlink*", "oneweb", "amazon_leo", "guowang"], "hearing_m": 500000 },
  "datacenter": { "match": ["spacex_ai_sat"], "hearing_m": 50000 }
}
```

| Driver | Unit | Meaning |
|---|---|---|
| `<group>_count` | count | expected number of the group's *working* satellites within `hearing_m` of the camera |
| `<group>_near_m` | m | expected distance to the nearest working one |
| `<group>_alive` | 0..1 | the share of the group's satellites near the camera that still work: 1 before the [Sun's Fury](../simulation/kessler.md), 1 or 0 while following a working or dead member |

A pattern (only `*` is a wildcard, case-insensitive) matches a constellation whose satellite type has that
model id or type name. Disabled constellations are skipped. With the deployment era on, each constellation (and each
filed group of a Shells constellation) counts only its share deployed at the current date, so a sky of 2020 hums with
the first Starlink launches rather than the shells of 2040.

The values are computed in closed form from each constellation's orbit distribution, not by searching the
roster, so they cost nothing at millions of satellites. For a Walker shell of \(N\) satellites at radius
\(R\) and inclination \(i\), the surface density at latitude \(\varphi\) is

\[
\sigma = \frac{N}{2\pi^2 R^2 \sqrt{\sin^2 i - \sin^2 \varphi}}
\]

(satellites linger near the turning latitudes \(\pm i\)). A random shell spreads \(N\) over the band
\(|\varphi| < i\). With the camera a radial distance \(\Delta r\) from the shell, the count within hearing
range \(H\) is \( \sigma \pi (H^2 - \Delta r^2) \), and the nearest is about
\( \sqrt{\Delta r^2 + (0.5/\sqrt{\sigma})^2} \). A disk constellation (concentric rings in one orbital plane)
uses the plane of the ring nearest the camera's radius, because each sun-synchronous ring's inclination
follows its own altitude and across a deep disk the outer rings are tilted hundreds of kilometres from the
inner ones. A Shells constellation is taken one filed group at a time: a Walker group is one inclined shell
spanning its altitude range, and a sun-synchronous group contributes one band per plane (each node of the
X-ring), oriented by the shell nearest the camera's radius.

Each constellation's (or filed group's) density is scaled by its working share, read from the Kessler history:
up to 512 of its satellites, spread evenly over the range, are tested for being dead at the current second, at most
twice a second (at once after a time jump). The count alone is not enough to silence a shell: with three quarters of
it dead, hundreds of working satellites can still be in hearing range, so the layers gate on `<group>_alive` as well.

### Wreckage

| Driver | Unit | Meaning |
|---|---|---|
| `debris_count` | count | expected number of debris fragments of 1 m and more (the Kessler pool) and dead satellites within 300 km of the camera; eased over about 1 s |

It uses the same closed form as the shells, one sampled object at a time: an object on an orbit of radius \(a\),
eccentricity \(e\) and inclination \(i\) contributes its surface density times \( \pi (H^2 - \Delta r^2) \),
weighted by the share of time its radius, which wanders by \(ae\), spends at the camera's. 4096 objects of the
debris pool and 4096 of the roster are sampled, 256 of each a frame (about 20 µs), then the estimate is published.
It is 0 with Kessler off, before the Fury (unless the player has broken something up), and below 80 km or above
6000 km.

## Fades

A layer's gain moves linearly: from silent to its own full `gain` in `fade_in_s`, back to silent in
`fade_out_s`, however far the target is. A linear slide finishes; an exponential ease never does, and a layer
several seconds behind would still be audible long after the camera left its zone. Both times are multiplied
by the Sound tab's global *Fade in x* and *Fade out x* settings.

Voices are created lazily, the first time a layer becomes audible. A voice at gain 0 is stopped and costs
nothing.

## The procedural voices

The synth voices live in `src/AmbientSynth.cpp`. Each is a miniaudio data source rendering stereo float at
the engine's rate. The main thread writes parameters (atomics); the audio thread reads them once per 64-frame
block and eases toward them, so a parameter change never clicks. A few parameters are marked *snap* and jump
instead: pitch-class masks and the thunder trigger, which must never pass through intermediate values. All
randomness comes from a per-voice seeded generator, so an offline render of the same scene is the same
waveform every time.

There is no melody by design. Pitched material is filtered noise, short data blips, or sustained pitch
classes taken from the music's own key.

| Kind | Sound | Main parameters |
|---|---|---|
| `wind` | band-limited noise whose loudness and pitch rise together in a gust, a little low rumble, a hiss growing with the gust, an optional whistle at gust peaks; high-passed at 45 Hz | `level color center_hz q body body_hz gust gust_rate whistle whistle_hz width hiss hiss_hz flutter` |
| `hum` | pink noise through resonances at f0, 2f0, ... plus broadband air, with slow drift and swell; high-passed at 32 Hz | `level f0 harmonics q drift drift_rate air air_hz wobble wobble_rate width` |
| `drone` | a harmonic series on f0 with a detuned copy for slow beating, through a phaser; optional whine with vibrato, air, a compressor-like on/off cycle, and occasional soft status motifs on consonant ratios; high-passed at 30 Hz | `level f0 harmonics bright odd detune phaser phaser_rate phaser_depth phaser_fb whine whine_ratio whine_wobble air air_hz cycle_s cycle_depth tones tone_ratio tone_ms tone_level swell width` |
| `surf` | breaking waves: two wave trains at incommensurate periods (swell, break, roar, wash) over a distant bed; high-passed at 55 Hz. `distance` 0 is on the beach, 1 open ocean | `level period jitter roar_hz fizz fizz_hz distance bed width crash` |
| `pad` | the glare chorus ([below](#the-beam-sounds)) | `level f0_hz scale_mask chord_mask tension_mask voices hollow bright detune_cents warp_cents warp_rate glide_s attack_s release_s bloom bloom_s shimmer cutoff_hz reverb reverb_s spread hp_hz` |
| `bass` | the beam-site pedal ([below](#the-beam-sounds)) | `level f0_hz fifth sub bright hollow beat_hz throb throb_rate bend_cents bend_rate drive cutoff_hz width hp_hz` |
| `rain` | a band-passed hiss, a low rumble for heavy rain, a Poisson stream of drop ticks each with its own resonance, level and pan | `level intensity drops hiss_hz rumble width` |
| `thunder` | streamed voices for thunder (with close-strike snap, crackle and boom) and for rockets (roar and far rumble), driven by events from the sim ([below](#rain-and-thunder)) | `level trigger distance_km energy pan` |
| `impact` | one-shot hits for close satellite collisions and rocket ignition, staging and relight thumps: a high-passed crack, a low-passed noise body, a falling-octave sine thump and an FDN reverb; not high-passed, soft-limited onto 0.98 above 0.8 ([below](#collisions)) | `level` |
| `debris` | tumbling wreckage: a low harmonic pair on f0 beating against itself, a second pair a semitone up that swells in and out (`tension`), dark noise (`grit`); and *rattles*, up to 12 at once, each one piece tumbling through sunlight: it flutters at its own rate around `flutter_hz` (x0.5 to x2, drifting), striking two inharmonic sheet-metal resonators with soft 0.4 ms pulses, its loudness following a light curve of one to three flashes over a broad facet glint. `density` is rattles started a second, `flash` their level; low-passed at `tone_hz`, half into a reverb, high-passed at 38 Hz | `level f0 drone tension beat_cents grit density flash flutter_hz metal_hz ring_s length_s tone_hz reverb reverb_s width` |
| `beeps` | FSK data bursts (unused by the shipped table) | `level rate carrier_hz spread tone_ms tones_min tones_max gap_ms doppler width bright_hz symbols` |
| `disk` | seek clicks and fan noise (unused) | `level activity whine whine_hz fan fan_hz click_hz seek_ms clicks width` |
| `chorus` | procedural VLF chorus, whistlers and sferics, flanged (unused; a recorded loop is used instead) | `level hiss chorus_rate chorus_hz chorus_rise chorus_ms cluster whistler_rate crackle width flange flange_rate flange_ms flange_fb` |
| `saw` | a detuned saw stack (unused) | `level f0_hz voices detune_cents fall_oct sub bright drive shimmer shimmer_rate lfo_cents lfo_rate_hz spread hp_hz` |

Every voice's output except `impact` (whose sub-bass thump is the point) is high-passed: sub-bass under the
music costs headroom and reads as mud. The wind's gusts swing in decibels, not linearly, so they are audible as
gusts.

## The shipped layers

The shipped table has 64 layers. The ambience follows the place and the hour: what is heard on the ground depends on
the biome shares around, latitude and longitude, the Sun's elevation, city brightness and the distance to the shore.

| Group | Layers |
|---|---|
| wind | `wind_ground` (follows `cloud`), `wind_gust`, `tornado_roar`, `wind_desert`, `wind_alpine`, `wind_glacier`, `sea_wind`, `air_low`, `jetstream` (7 to 22 km), `stratosphere` (15 to 70 km) |
| water | `rain`, `thunder`, `beach_waves`, `sea_open` |
| nature, night | `crickets`, `crickets_warm`, `night_woods`, `frogs_marsh`, `frogs_chorus`, `savanna_night`, `dry_night`, `tropical_night`, `jungle_night`; calls (events): `owl`, `poorwill`, `coyotes`, `wolves`, `loon` |
| nature, dawn | `birds_dawn`, `dawn_woods`, `savanna_dawn`; calls: `doves` |
| nature, day | `birds_forest`, `prairie_day`, `meadow_day`, `savanna_day`, `scrub_day`, `cicadas_day`, `boreal_day`, `tundra_day`, `jungle_day`; calls: `gulls`, `raven` |
| city | `city_day`, `city_rooftop`, `city_birds`, `city_crossing`, `city_dawn`, `city_night`, `city_night_bridge`, `city_night_avenue`, `town_night`; calls: `siren` |
| space | `rocket`, `impact`, `leo_cabin` (80 km to 6000 km), `aurora_hum`, `vlf_earth` (medium orbit), `firmament` (high orbit), `comms_drone`, `debris_field` |
| machines | `datacenter_hum` (inside the AI datacenter disk) |
| beams | `beam_glare`, `beam_site_hum` |

**The coast.** Surf, gulls and the sea wind follow `shore_m`. `beach_waves` is full from 300 m out to sea to
150 m inland and gone 900 m inland (and 2.5 km out); `ocean_wide` keeps it off lakes. `gulls` call from about 1.8 km
inland to 5 km out, by day. Offshore, `sea_open` (the surf synth at its open-ocean distance) fades in from the
shoreline to 1.2 km out and `sea_wind` from 200 m to 1.5 km out. Over the water the nature layers fade out from 50 m
to 600 m past the shoreline, and the ground and desert winds from 200 m to 1.5 km. The open-sea surf grows louder, fizzier and quicker with `surface_wind`: a
storm sea, or a hurricane's.

**Biomes.** Each nature layer is gated on the biome shares around it, most as a ramp from 0.3 to 0.7 of the land:
`savanna_night`, `savanna_dawn` and `savanna_day` on savanna; `prairie_day` and `meadow_day` on grassland;
`scrub_day`, `cicadas_day` and `dry_night` on shrubland (`dry_night` also on desert); `boreal_day` on conifer forest;
`tundra_day` on tundra; the frogs on temperate forest, boreal forest or grassland. The general beds step aside
where a specific one plays: `crickets` fades out in savanna, scrub and desert, and `birds_forest` in grassland,
savanna, conifer forest, tundra and scrub. The jungle and tropical-night beds use the day map's `forest` within
about 25 degrees of the equator.

**Regions.** Where one biome holds different wildlife on different continents, latitude and longitude bands choose
the recording: `night_woods` (cicadas and katydids), `poorwill`, `coyotes`, `doves`, `frogs_chorus` and `loon` in
North America; `frogs_marsh`, `meadow_day` and `dawn_woods` east of about 12 degrees west (Europe and Asia); `owl`
from western Europe to Central Asia; `cicadas_day` around the Mediterranean and the Middle East. `wolves` howl from
46 to 75 degrees north; `tundra_day` and `raven` keep to the north as well.

**Variety.** Where two recordings of the same thing would both fit, `variety` picks one: `crickets` and
`crickets_warm` (within about 40 degrees of the equator; poleward of 42 degrees only the field crickets play),
`city_day` and `city_rooftop`, `city_night` and `city_night_bridge`, and in Europe and Asia `birds_dawn` and
`dawn_woods`.
Each pair crossfades across a narrow band of `variety` (0.38 to 0.62, or 0.4 to 0.6), so neighbouring regions can
sound different and a place changes over days, not seconds. The frog choruses use the extremes of the same field
(`frogs_marsh` above 0.7, `frogs_chorus` below 0.3), so not every marsh croaks.

**Cities.** The city beds are split by region and time of day with the same bands: `city_crossing` and
`city_night_avenue` in South and East Asia, `city_dawn` in South and Southeast Asia, `city_birds` in its own bands,
the others elsewhere. `town_night` is
a band of middling city brightness, the edge of a town at night; `siren` is an occasional far-off call in bright
cities.

The ground wind follows the weather overhead (`cloud`): a full bed under cloud and a light breeze in clear air, so
the wind is loud in some places and quiet in others. The `thunder` layer is up only while `thunder` is (so *Ambience
now* lists it only when there is some) and below about 12 to 25 km above the ground. Rockets play on their own
`rocket` layer (heard from any height; [Rockets](#rockets)), and close satellite collisions plus rocket ignition,
staging and relight thumps play on `impact` ([Collisions](#collisions)). The night insects and frogs, the owl and
the poorwill fall silent in Reflect Orbital light (`beam` from 20 000 to 200 000; the centre of a lit spot is about
1.8e6). Every nature and city layer fades out between 300x and 3600x time warp.

**In orbit.** The comms drone (2x the root, among the broadband shells) and the datacenter hum (inside the AI
datacenter disk) count only working satellites. Both go silent under the Sun's Fury's storm (`blackout` from 0.15
to 0.5), fade out as their shell's working share (`<group>_alive`) falls from 85% to 35%, and fade out as wreckage
gathers (`debris_count` from 30 to 150 pieces within 300 km). Wreckage has its own voice, `debris_field` (synth
`debris`): from 2 pieces in hearing range, full by 25, between 100 km and 5000 km. Its rattles quicken
(`density` 0.2 to 3.5 a second over 2 to 2000 pieces), its semitone tension grows and its level rises with
`debris_count`. In the Earth's shadow (`sun_limb_deg` below about -1.5) nothing glints: the rattles stop and only
the drone is left.

## The beam sounds

Two layers answer the Reflect Orbital mirrors. They live in their own `beams` group (the Sound tab's *Reflect beams*
slider, default 1.2), so setting it to 0 silences both without affecting the rest of `space`. Both are gated on
`music_gap`, so they speak only between tracks; while a track plays, its upwell stem answers the glare and nearby
beam sites instead (see [Music and tonality](music.md#upwell-stems)).

**`beam_glare`** (synth `pad`) is screen-space: it follows `glare_n` and `glare_sum`, the flares actually
glaring in view. One flare is two hollow voices (odd harmonics through a low-pass and a long reverb tail), the
current chord's fifth and octave on 8x the root. More flares add voices down a fixed ladder of roles: the
root below, the third high up, the ninth against the octave, the fifth an octave down, the seventh, the root
two octaves down, the sixth, then the tension tones (by default a minor second and a tritone above the root).
The chord therefore widens downward and fills with seconds as flares gather, and only its last voices leave
the music's notes. A joining voice *blooms*: louder for `bloom_s` with a glassy octave partial. Each voice has
its own slow pitch warp, grown with `glare_sum` so a sky full of mirrors never quite sits in tune. `voices` is
fractional (the last voice crossfades in), and a chord change glides every voice over `glide_s`.

**`beam_site_hum`** (synth `bass`) is not directional: it follows `beam_site`, the beams converging on sites
near the listener. It is a pedal on 2x the root, beating slowly against a slightly sharp copy, with the fifth
above and a sine an octave below, driven into a soft clip and low-passed. As beams concentrate it grows
louder, gains drive and sub, throbs faster and sags further and more slowly in pitch.

## Rain and thunder

Rain, the storm wind, tornadoes, thunder, rockets and satellite collisions are all procedural: there are no sample
files for them.

**Rain.** The cloud renderer keeps a 32 x 32 map of the rain rate around the eye (40 m cells, about 640 m
either side). The `rain` driver is the mean of its central 6 x 6 cells, so what is heard is what falls on
screen and a passing shaft is heard as it arrives. It is multiplied by the liquid share of precipitation at
the eye's temperature (snow is silent) and is 0 above 6 km. The `rain` layer's `intensity` follows the rate:
a drizzle is a thin hiss with a few ticks, a cumulonimbus core a roar. The `intensity` reads `rain_driven`, so a gust
makes the rain land harder.

**Gusts.** The `wind_gust` layer (synth `wind`, gain 0.25, below about 1.5 km above the ground) swells with `gust`:
its level follows the gust's envelope and its band slides from 340 to 620 Hz, so the roar rises as the rain on
screen leans over in the same gust.

**Tornadoes.** The `tornado_roar` layer (synth `wind`, gain 0.5, below about 3 to 6 km above the ground) is a low,
churning rumble on the `tornado` driver: a broad band centred near 130 Hz far away, rising to 360 Hz and widening
close up, with fast gusts and flutter so it never settles into a steady hiss, and debris hiss joining within about a
kilometre. Recorded alone offline it measures about -36 dBFS RMS 1 km from a funnel (the whole ambience there about
-35), -39 at 3 km and -48 at 12 km.

**Thunder is streamed by a playhead per flash.** When a lightning flash first appears, the host builds its channel as
geometry (see [Weather: lightning](../rendering/clouds/weather.md#lightning)), and every flash except a red sprite
becomes an Earth-fixed sound source: the pieces of its main channel and branches (positions, directions and lengths,
branches at half weight). Up to 96 sources are kept (`kThunderMaxSources`); when the list is full, the least relevant
source leaves first (already heard or passed, otherwise the farthest).

The sound front leaves the channel at the return stroke at 343 m/s of sim time. Per source, `thunderStep()` keeps a
**playhead**: the path difference in metres behind the channel's nearest piece (to the listener's current position)
that has already been heard. Once the front reaches the listener, the playhead advances monotonically behind the
front and never faster than 3x sound speed, playing the pieces it crosses in order of path difference. Their power
is each piece's length times its weight over \(d^2\) (stronger sideways to the line of sight), eased 15 ms up and
80 ms down, with level \(270 \sqrt{P}\) times the flash's energy (1 for a ground stroke, 0.6 in cloud) faded out
between 20 and 40 km, and pan from the arrivals' bearing against the camera.

So the roll reflects the channel's geometry as heard from where the listener is:

- standing still, near pieces arrive first: a channel lying across the sky claps, one running away rumbles long
  and low;
- flying toward a storm, the sound arrives sooner and compressed (at most 3x); outrunning it waits until the front
  catches up;
- paused, the playhead holds and resumes when time continues; under time warp it rolls faster;
- a teleport (more than 5 km in a frame) or a jump of more than 20 s of sim time arrives silently.

**Sound travel delay.** Settings > Sound *Sounds arrive instantly* (`audio.sound_instant`, default on) starts
thunder, rocket roars and rocket ignition, staging and relight bangs 0.15 s after their event at any distance (a
thunder roll still lasts as long as its channel's path differences; 0.15 s lets the layer's 0.1 s fade-in open
before a close snap and keeps the retarded-time scan well-defined). With *Sounds arrive instantly* off, those sounds
travel at 343 m/s, either capped at 3 s by *Distant sounds arrive within 3 s* (`audio.sound_quick`, default on, shown
only when instant is off) or uncapped at the full 3 s per km.

**Voices, close strikes and peak scaling.** The `thunder` synth has 8 streamed voices (`AmbientSynth::pushEvent()`, a
lock-free queue). Each flash keeps its own voice; a new flash takes a free voice, or shares the voice nearest in
distance (powers add) when all 8 are busy, so no roll is dropped or stolen mid-roll. Each voice is pink and brown
noise with a ~10 Hz flicker and peals of 0.3 to 1.2 s, low-passed by distance (about 3 kHz at 1 km, 1.1 kHz at 5 km,
650 Hz at 10 km, 350 Hz at 20 km), with ripping crackle within 4 km, feeding a shared 2 s low rumble. A channel
whose nearest piece is within 8 km also triggers one close-strike event as its roll starts: a **snap** (bright noise
under 1 ms up, fading fastest with distance and gone by 6 km), a **crackle** (sharp ticks thinning over half a
second) and a **boom** (a sine falling 75 to 34 Hz with low brown noise, carrying to 8 km; beyond 8 km only the roll
plays). Loud rolls track a decaying peak and scale gently above 2.5 instead of clamping flat at the limiter, keeping
a close strike's bang-and-decay shape. The output soft-limits onto 0.98 above 0.8. The `trigger` parameter starts a
generic roll for `SoundTool`.

Harness `lightning thunder log|state|save|load|sim` captures a session's flashes and replays them on a virtual clock
(configurable frame time, moving listener and pauses) into a WAV.

## Rockets

Rockets play on their own `rocket` layer (group `space`, using a `thunder` synth whose 8 voices are dedicated to
rockets), heard from any height and never competing with lightning voices. Each burning stage has two components:

- **Roar through the air.** `launchSounds()` scans back over 440 s (150 km of sound) for the **retarded time**: the
  latest moment \(\tau\) whose sound reaches the listener now under the active delay setting (0.15 s with *Sounds
  arrive instantly* on, or 343 m/s capped at 3 s / uncapped). Level grows with the square root of the engines' mass
  flow, falls with distance, and thins with air density at the rocket and at the listener (fading out between 12 and
  25 km altitude). The voice layers brown and pink noise low-passed by distance over 62 Hz and ~36 Hz sub-bass bands,
  with Mach-wave crackle within 40 km, building over ~3 s as it first arrives.
- **Far rumble.** The stage as it burns now (undelayed, following the collisions' \((1 + r / 300\,\text{km})^{-0.75}\)
  distance law), faded in between 8 and 40 km or above the atmosphere and reaching 2000 km: low brown noise under
  ~115 Hz in slow swells. Both components feed a 3.4 s FDN echo.

**Ignition, staging and relight thumps.** Ignition, staging and booster relights (boostback, entry, landing burn)
each fire a hit on the `impact` layer (`launchThumps()`): a crisp bang through the air when its sound arrives (within
150 km, delayed by the same travel-time setting) and an undelayed distant boom using the collisions' distance law
and low-pass shaping.

Measured for a Starship lift-off at play gains (master 0.4, ambience 0.7): the roar measures about -15.0 dBFS RMS
300 m from the pad (under 80 Hz -15.3 dBFS), -23.5 at 5 km, -30.9 at 25 km, and -36.6 at 100 km (centroid 54 Hz).

## Collisions

Each satellite collision drawn up close (pair collisions and bright grid hits) fires one hit on the `impact` layer
(group `space`, synth `impact`, `impactStep()`) in the frame whose sim interval holds the impact (skipped across
jumps larger than 20 s). Because space carries no sound, the hit follows a film convention scaled by centre-of-mass
kinetic energy, pair mass and distance:

- **In orbit (listener at or above 100 km):** distance law \((1 + d / 2\,\text{km})^{-0.75}\), cutoff 1.5 to 9 kHz,
  2 to 30 ms attack, a 15 ms high-passed crack and a short FDN reverb.
- **Below 100 km:** distance law \((1 + d / 300\,\text{km})^{-0.75}\), a slow low-passed boom around 250 Hz with an
  80 ms attack, no crack and a long dark reverb tail.

In both cases, bass (a sine thump falling an octave onto 30 to 80 Hz) scales with kinetic energy and pair mass.
Harness `kessler state` reports `collision_sounds` and `collision_sound_preview`.

## Samples

Sample layers are FLAC files: FLAC loops are gapless, while MP3 encoder padding breaks a loop point. Every
recording is CC0 or in the public domain, from three hosts: [Freesound](https://freesound.org), the radio aporee
maps on the [Internet Archive](https://archive.org), and the sound libraries of the US National Park Service.
`assets/sound/ambience/CREDITS.txt` credits each one anyway. The files are written by `tools/make_ambience.py`
from the sources declared in that script:

```bash
tools/harness/.venv/Scripts/python tools/make_ambience.py [name ...] [--audition]
```

For each source it downloads the recording (cached in `build/ambience_cache/`; for Freesound, a lossless
`<id>.wav` placed there by hand is preferred over the 128 kbps preview) and checks its licence: CC0 on the
Freesound page, a public-domain licence URL (CC0 or the Public Domain Mark) in the archive.org item's metadata, or the
park library's own statement that its files are public domain. Anything else is refused. It then high-passes (and
optionally low-passes) the recording. A `loop` source is cut, its tail folded over its start with an equal-power
crossfade, and normalised to -24 LUFS; loops are mostly 30 to 42 s long, written at 32 kHz, or at 24 or 20 kHz where
the recording holds nothing higher. An `events` source is split into its individual calls (or cut at named
times), the loudest kept and each peak-normalised, written at 48 kHz as `<name>_1.flac`, `<name>_2.flac`, ... The
script rewrites `CREDITS.txt` with every source and its licence.

!!! note "Adding a sound"
    Freesound and OpenGameArt ask automated agents not to fetch from them. A source added by an agent comes from
    the Internet Archive or the Park Service, or the person downloads the Freesound file into the cache.

Two files are original to the project and not made by the script: `vlf_earth.flac` (VLF whistlers and chorus, for
medium Earth orbit) and `firmament.flac` (a high-orbit pad). They are 44.1 kHz and 55.2 s long, and are not
at -24 LUFS; their layer gains compensate. Do not normalise or regenerate them.

In the live app, loops stream from disk; in offline mode (below) they are decoded up front.

## Levels

The level convention: at `level` 1, layer gain 1 and the default bus volume, every synth kind measures about
-24 LUFS, and every generated loop is normalised to -24 LUFS (one-shots are peak-normalised). The layer gains
then set the mix so that every place totals about 10 dB under the music (about -35 LUFS against the music's -25). The harness script
`tools/harness/scripts/ambience_tour.satcmd` visits a set of reference places and checks the expected layers
are playing; its last recording is the music reference for comparing loudness.

## Offline rendering for the harness

A muted [harness](../development/harness.md) run initialises the audio engine with **no device**. Nothing is
audible and nothing is mixed until a script asks for a recording: `audio record` then pulls the mix
synchronously into a 16-bit WAV (`AudioSystem::renderWav()`), after a 0.25 s pre-roll that lets volume ramps
and new voices settle. Event layers keep firing during the render through a per-chunk hook (1/60 s chunks).
The result is deterministic and independent of the frame rate. Offline renders outrun miniaudio's streaming,
so in offline mode streamed sounds are decoded instead: music on the first recording that asks for it, loops
when they are created.

Harness commands for sound:

| Command | |
|---|---|
| `audio state [name]` | every driver and every layer's target and current gain, the audible ones loudest first, and the tonality block |
| `audio record <name> [seconds=8] [bus=ambience\|music\|sfx\|all\|music+ambience] [solo=<layer>]` | render the mix to `captures/<name>.wav` and return RMS, peak and per-second RMS |
| `audio expect <layers> [absent=<layers>] [min=0.05]` | fail unless each listed layer is at least `min` and each absent one below it |
| `audio force <layer> <gain\|off>`, `audio force off` | pin a layer's gain anywhere, or release all |

`tools/harness/imgtools.py audio <wav ...> -o spec.png` reports RMS, peak, ungated LUFS, energy per band,
stereo correlation, transients and tonal peaks, and draws a log-frequency spectrogram. Useful scripts:
`ambience_tour.satcmd` (self-checking location tour), `ambience_solos.satcmd` (every layer alone at gain 1,
the calibration run), `ambience_beams.satcmd` (the glare and site drivers and the beam voices).

## SoundTool

`SoundTool` is an offline workbench that needs no window, GPU or audio device:

```bash
cmake --build build --target SoundTool
build/Debug/SoundTool.exe --render pad --out pad.wav --seconds 12 voices=0/0,1/2,6/8,9/0
build/Debug/SoundTool.exe --analyze assets/sound/music/gravity_wave.mp3
```

`--render <kind>` renders one synth voice to a WAV and prints its RMS and peak (`--seconds`, `--rate`,
`--seed`). Each `name=spec` sets a parameter: a constant (`voices=4`), a linear ramp over the render
(`voices=0:12`) or keyframes as `time/value` pairs (`voices=0/0,1/2,4/2,5/0`, linear between, held past the
ends). `--analyze` runs the soundtrack analysis described on [Music and tonality](music.md).

## Settings

| UI label (Sound tab) | `settings.json` key | Default |
|---|---|---|
| Ambience | `audio.ambience_vol` | 0.7 |
| Sounds arrive instantly | `audio.sound_instant` | on |
| Distant sounds arrive within 3 s (shown when instant is off) | `audio.sound_quick` | on |
| Fade in x (advanced) | `audio.ambience_fade_in_scale` | 0.27 |
| Fade out x (advanced) | `audio.ambience_fade_out_scale` | 0.32 |
| Wind & air, Water, Nature, City, Space, Machines, Reflect beams (advanced) | `audio.ambience_groups.<group>` | 0.93, 1.0, 1.0, 1.6, 1.2, 2.0, 1.2 |

The Sound tab also shows *Ambience now*, the audible layers loudest first. It is the quickest way to tell a
wrong layer from a wrong mix while flying around.

## Where in the code

| File | Main functions |
|---|---|
| `src/simulations/Ambience.h/.cpp` | `Ambience::load()`, `evalTarget()`, `update()`, `tickEvents()`, `stateJson()` |
| `src/simulations/SatelliteSimAmbience.cpp` | `initAmbience()` (registers the drivers), `computeAmbienceContext()` (including rain, wind, tornado, `beam_near`, biome, `shore_m` and `variety` drivers), `ambWorkingShare()` (a shell's working share), `ambDebrisTick()` (`debris_count`), `updateAmbience()`, `updateThunder()`, `thunderStep()`, `thunderInsertSource()`, `rocketStep()`, `impactStep()`, `impactShape()` |
| `src/simulations/SatelliteSimLightning.cpp` | `addThunderSource()` (a flash's channel as a sound source) |
| `src/simulations/SatelliteSimRain.cpp` | `surfaceWindAt()`: the surface wind and gust fronts behind `gust`, `surface_wind` and `rain_driven` |
| `src/simulations/SatelliteSimLaunches.cpp` | `launchSounds()`, `launchThumps()` (each rocket's roar, far rumble and ignition/staging/relight thumps); `shoreInlandM()` (behind `shore_m`) |
| `src/simulations/Biome.h/.cpp` | the biome map behind the biome-share drivers |
| `src/AmbientSynth.h/.cpp` | `AmbientSynth::create()`, one class per kind (`ThunderSynth` plays thunder and rockets; `ImpactSynth` plays collisions and rocket thumps; `DebrisSynth` the wreckage) |
| `src/AudioSystem.h/.cpp` | `addAmbienceLoop()`, `addAmbienceSynth()`, `playAmbienceOneShot()`, `renderWav()` |
| `tools/make_ambience.py` | the samples and `CREDITS.txt` |
| `tools/sound_tool/main.cpp` | `SoundTool` |
