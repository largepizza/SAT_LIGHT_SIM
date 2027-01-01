# Sound

SAT LIGHT SIM has two kinds of sound: a soundtrack, played by a small music player, and an ambience that
follows where the camera is and what it sees. This page explains how the two fit together and maps the
section. The details are on [Ambience](ambience.md) and [Music and tonality](music.md).

## The three buses

All audio goes through [miniaudio](https://miniaud.io) in `src/AudioSystem.cpp`. Every sound plays on one of
three sub-mixes (buses) under a master volume:

```mermaid
flowchart LR
  M[Master] --> MU[Music bus]
  M --> SF[SFX bus]
  M --> AM[Ambience bus]
  MU --> T[current track]
  MU --> U[its upwell stem]
  SF --> C[UI clicks and rollovers]
  AM --> L[layer voices: samples and synths]
  AM --> O[one-shots: gulls]
  AM --> R[thunder and rockets]
```

| Bus | What plays on it | User volume (Sound tab) | Automatic multiplier |
|---|---|---|---|
| Music | the playing track and its upwell stem | Music (`audio.music_vol`, default 0.7) | the altitude fade |
| SFX | UI button clicks and rollovers (`assets/sound/ui/`) | Effects (`audio.sfx_vol`, default 1.0) | none |
| Ambience | every ambience layer and one-shot, thunder and the rockets' roar | Ambience (`audio.ambience_vol`, default 0.7) | half during the intro |

The master volume (Master, `audio.master_vol`) defaults to 0.4. The automatic multipliers sit under the user's
volume and are not persisted.

## How music and ambience share the space

The ambience is designed to sit underneath the soundtrack, about 10 dB quieter than the music at every
place. Four mechanisms keep the two from fighting:

1. **A silent gap between tracks.** After a track ends, the player waits 30 s (the *Music gap* setting)
   before the next one starts. The ambience has the room to itself during that gap.
2. **The altitude fade.** Music plays at full volume up to 1500 km altitude, at half by 5000 km and is
   silent from 35 786 km (geostationary altitude) up, falling linearly in log altitude in between. The high
   orbits belong to two long ambience beds written for them. The fade moves at most a quarter of full scale
   per second, so a jump of thousands of kilometres fades over about four seconds.
3. **One key.** Every pitched ambience voice is a multiple of a single *tonal root*, and that root follows
   the key of the track that is playing. The soundtrack is analysed once to find its key, tuning and
   chords. See [Music and tonality](music.md#tonality-the-ambience-in-the-musics-key).
4. **Who answers the glare.** When many satellites flare on screen at once, something should respond in the
   sound. While a track plays, the *track itself* responds: each track has a companion *upwell stem*, a
   separate layer the composer wrote, which fades in under the music in proportion to the glare. Between
   tracks, the ambience's own beam sounds take over. The `music_gap` driver is the switch: it is 0 while a
   track plays and rises over the gap, and the beam layers are gated on it.

```mermaid
stateDiagram-v2
  [*] --> Playing
  Playing --> Gap: track ends
  Gap --> Playing: gap elapses
  state Playing {
    [*] --> stem: glare on screen raises the upwell stem
  }
  state Gap {
    [*] --> beams: music_gap 0 to 1 to 0, beam layers audible
  }
```

During the intro cinematic, which is cut to the first track, the whole ambience bus sits at half volume and
the upwell stem stays silent. Both return over about two seconds when the intro ends or is skipped.

## Sound follows the place, the moment and the events

The ambience is the camera's: what it hears depends on where the camera is, not where the parked observer stands.
On the ground it follows the place and the hour: the biomes around, the region, the time of day, the city's
brightness and the distance to the shore choose among 64 layers of recorded and synthesised sound. It also follows
the date and the events of the sky:

- **The satellites present.** The hum of the satellite shells counts only working satellites in orbit at the current
  date, so with the deployment era on, an early sky sounds sparser than the full roster of 2040, and a shell falls
  silent under the Sun's Fury's storm and as its satellites die. Wreckage has its own voice, a beating drone with
  the rattle of tumbling pieces.
- **Thunder** is heard from the lightning drawn on screen, arriving at the speed of sound from where each flash
  happened, as it would at the listener's position now.
- **Rockets** roar from the pad and along their climb, heard as they were a few seconds earlier (the sound's
  travel time), and the boosters coming back too.

Both thunder and rockets are on the ambience bus. Details are on [Ambience](ambience.md#rain-and-thunder).

## Where to go next

| Page | Covers |
|---|---|
| [Ambience](ambience.md) | the layer table (`assets/sound/ambience/ambience.json`) and its format, every context driver, the procedural synth voices, the samples, levels, the beam sounds, rain, thunder and rockets, offline rendering for the harness, `SoundTool` |
| [Music and tonality](music.md) | the playlist and its controls, upwell stems, the soundtrack analysis (`MusicAnalysis`), how the ambience's key follows the music, the Sound tab |

In a browser a worker thread mixes ahead of time and the browser's audio thread plays it, so long frames do not break the
sound ([The browser build](../development/web.md#threads-and-waiting)).

How a change *sounds* is for a person to judge. The [automation harness](../development/harness.md) can
read the layer gains back and render the mix to a WAV file deterministically, which checks that the right
layers are playing at the right levels, but it cannot say whether they sound good.

## Where in the code

| File | Role |
|---|---|
| `src/AudioSystem.h/.cpp` | miniaudio wrapper: the buses, the music player, upwell sync, ambience voices, offline rendering |
| `src/AmbientSynth.h/.cpp` | the procedural synth voices |
| `src/MusicAnalysis.h/.cpp` | the soundtrack analysis and its cache |
| `src/simulations/Ambience.h/.cpp` | the layer table: loading, evaluation, fades, events |
| `src/simulations/SatelliteSimAmbience.cpp` | the sim's side: context drivers, tonality, thunder and rocket voices, the upwell and altitude fades |
| `SatelliteSim::setAudio()` in `src/simulations/SatelliteSim.cpp` | builds the playlist and pairs each track with its stem |
| `assets/sound/` | `music/`, `ambience/` (the table, the samples, `CREDITS.txt`), `ui/` |
