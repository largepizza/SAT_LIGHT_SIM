# Meteors

How meteor showers, the sporadic background, and the Great Comet's meteor storm are generated as a pure
function of sim time and drawn in real time and time-lapse warp. Finding and watching showers in the UI belongs to
[Sky events](../using/sky-events.md); the Great Comet's orbit is on [Comets](../simulation/comets.md).

## Showers and the sporadic background

`Meteors.cpp` models three sources of meteoroids:

- **Annual showers (12).** Quadrantids, Lyrids, Eta Aquariids, Southern Delta Aquariids, Perseids, Draconids, Orionids,
  Southern Taurids, Northern Taurids, Leonids, Geminids, and Ursids, parameterized from the IMO working list: peak solar
  longitude \(\lambda_0\), peak ZHR (and optional broad component), pre/post-peak activity slopes
  \(\text{ZHR}\cdot 10^{-B|\Delta\lambda|}\), faint-end population index \(r\) (mag 2 to 6.5) and bright-end index
  \(r_b\) (brighter than mag 2, e.g. fireball-rich Taurids), entry speed (20-71 km/s), and radiant with daily drift.
- **Sporadic background (`kSporadic`, row 13).** Constant ZHR 10 with radiants drawn per meteor from the apex, helion,
  and antihelion sources, making pre-dawn hours richer. Its generator seed keeps its original row index so sporadic
  events stay invariant when showers are inserted.
- **The Great Comet's meteor storm (`kGreatComet`, row 12, id `comet_2041`, "C/2041 C1 meteors").** Driven by sim <!-- history-ok -->
  time rather than solar longitude, as Earth passes through the compact cloud of large grains shed near the comet's
  sungrazing perihelion (2041-04-30 <!-- history-ok -->) around closest approach (2041-05-29 02:30 UTC <!-- history-ok -->,
  560,000 km; `kStormPeakT`). Earth is within 3 million km of the cloud from about 21 h before the closest approach to
  16 h after it, and within 1 million km from 6 h before to 5 h after. Peak ZHR reaches 8400 (an 8000 spike with slopes
  \(10^{-5|d|}\) before and \(10^{-4\,d}\) after, \(d\) in days, over a 400 residual that rises with the spike and
  decays with a 75-day e-folding time): about 2000 three hours before the peak, half the peak 1.4 h before and 1.8 h
  after it, about 7000 half an hour after it, when the coronal mass ejection of the
  [Kessler scenario](../simulation/kessler.md) arrives, about 265 a month later, and under 10 after 280 days. ZHR
  \(\ge 10\) begins 14 h before the peak (2041-05-28 12:27 UTC <!-- history-ok -->). The radiant and the entry speed
  come from the orbit geometry (`radiantEciAtTime()`, `speedKmsAtTime()`: the comet's velocity at its closest approach
  less the Earth's). The storm is fireball-rich (population index 2.2, 1.5 brighter than mag 2).

## Deterministic generation and flux

The physical meteoroid flux brighter than absolute magnitude +6.5 follows Koschack & Rendtel (1990):

\[
\Phi(\text{ZHR}, r) = \frac{\text{ZHR}\,(13.1\,r - 16.5)\,(r - 1.3)^{0.748}}{37\,200}\;\sin e_\text{rad}
\quad [\text{km}^{-2}\,\text{h}^{-1}]
\]

where \(e_\text{rad}\) is the radiant's elevation. Magnitudes follow \(r\) fainter than mag 2 and \(r_b\) brighter than
mag 2 (`magFrac()`).

`meteors::generate()` partitions meteors into six absolute-magnitude bands (`kBands = 6`, edges
`-14, -8, -4, -1, 2, 4.5, 6.5` mag, time bins `120, 30, 8, 2, 2, 2` s, max ages `240, 60, 16, 8, 8, 8` s). Counts per
`(shower, band, 1° Earth-fixed cell, time bin)` are Poisson-drawn from deterministic hashes and cached in
`meteorBinCache_` while the eye stays within 30 km (`kMeteorCacheRadiusM`). Time warp, reverse playback, and bookmarks
all produce identical meteors. An eye that moves more than those 30 km in one frame (boosting in orbit) would
generate every bin again each frame, several milliseconds for faint meteors each seen for a single frame, so then
only the two brightest bands (fireballs and bolides, \(M \le -4\)) are drawn; the fainter bands return as the eye
slows.

## Trajectory, light curve, fragments and trains

- **Path.** Each meteor starts at \(80 + 0.55\,v\) km altitude and ends at \(65 + 0.35\,v + 2.5\,M\) km (\(v\) in km/s),
  travelling straight from the radiant over 0.2-1 s and peaking in brightness at 2/3 of its path.
- **Flares, fragmentation and bursts.** Meteors with \(M \le -1\) flare; fireballs (\(M \le -4\)) shed fragments with
  their own heads and short streaks; bolides (\(M \le -8\)) end in a terminal burst.
- **Persistent trains.** Bolides with \(M \le -5.5\) leave glowing trains along the 78-108 km portion of their path:
  green then dim orange, drifting and twisting with height in a hashed upper-atmosphere wind (`trainWind()`) over
  seconds to ~1 minute (scaled by `meteors.train_duration`).
- **Colour and visibility.** Fast bright meteors render white-green and slow ones orange-yellow. Apparent brightness is
  attenuated by line-of-sight air and `meteorSkySuppress()` (the stars' day/night gate with a 9-mag daylight floor, the
  light-pollution dome, and the Moon), then gated by the point renderer's limiting magnitude so cities and bright moons
  hide faint meteors.

## Rendering and time-lapse warp

`SatelliteSim::meteorsFill()` populates heads into `kFireBuf` (rendered with point bloom and glare via
`kessler_fireballs.comp`) and streaks/trains into the shared dust-cloud list (before launches and weather):

- **Real time (\(\le 2\times\)).** Each active meteor draws a head point and a 3-Gaussian streak covering the eye's
  0.1 s persistence (`kPersistS`), capped at 96 Gaussians (`kMeteorGaussMax`, always staying under
  `kMaxDustClouds - 200`).
- **Time-lapse (\(2\times\) to 1 h/s, `meteors.timelapse` true).** Every meteor that burned during the frame's sim-time
  slice appears as the streak swept over that slice (its full path at 1 min/s and faster). Its light curve is integrated
  in closed form (`meteors::lightIntegral()`, including flares and terminal bursts) and divided by
  `min(interval, timelapse_exposure_s)` (clamped \(\ge 0.1\text{ s}\)) so surface brightness matches 1×. Streaks use 1-4
  emissive Gaussians by screen length (up to 192 total, `kMeteorGaussMaxLapse`), putting 30% of the light into a head
  point capped at the 1× peak (`meteors.timelapse_head_cap`). If the Gaussian budget fills, remaining streaks are skipped
  rather than drawn as lone points. Faintest bands are dropped only if the estimated Poisson draw count exceeds
  350,000 draws per frame (all six bands fit at 1 h/s).
- **High warp (\(> 1\text{ h/s}\)).** Meteors are disabled above 1 hour/s (`warp_off: true`, or above 1 min/s when
  `meteors.timelapse` is false).

CPU cost (RTX 3070 Ti, 1600×900) runs ~0.05-0.07 ms/frame at 1×, 0.2 ms at 1 min/s, 0.55 ms at 5 min/s, and
2.7-3.9 ms at 1 h/s (generated on the storm catalog's thread pool); GPU cost is within noise.

## Sky events and harness

In the Sky events window, each shower lists its peak, ZHR, lunar illumination fraction, and a quality note; **Watch**
places the observer at a dark clear site near the peak with the radiant \(\ge 25^\circ\) up at 1×, looking 45° from
the radiant at 75° FOV.

Harness `meteors [state]|count [minutes=] [lm=]|force [kind=meteor|fireball|bolide] ...|go [shower=]` inspects counts,
time-lapse parameters (`timelapse`, `timelapse_interval_s`, `timelapse_exposure_s`, `draws_estimate`, `band_max`,
`warp_off`), and forces test meteors. See [Automation harness](../development/harness.md).

## Settings

Under Sky > Meteors and `settings.json` (`meteors`):

| UI label | Key | Default |
|---|---|---|
| Meteors | `meteors.enabled` | true |
| Meteor rate (x) | `meteors.rate` | 1 (0-20) |
| Fireball rate (x) | `meteors.fireball_rate` | 0.1 (0-20) |
| Meteor train duration (x) | `meteors.train_duration` | 0.07 (0-2) |
| — | `meteors.timelapse` | true |
| — | `meteors.timelapse_exposure_s` | 0.1 |
| — | `meteors.timelapse_head_cap` | true |

## Where in the code

| File | What |
|---|---|
| `src/simulations/Meteors.h`, `Meteors.cpp` | IMO shower table, Great Comet storm curve, Koschack-Rendtel flux, `generate()`, `lightCurve()`, `lightIntegral()`, `fragmentAt()`, `trainWind()` |
| `src/simulations/SatelliteSimMeteors.cpp` | `meteorsFill()`, `meteorSkySuppress()`, `meteorBinCache_`, time-lapse budgeting and harness commands |
| `src/simulations/SatelliteSimSkyEvents.cpp` | `skySearchMeteorShowers()` and Sky events Watch preset |
| `src/simulations/SatelliteSimUI.cpp` | Sky > Meteors controls and `settings.json` serialization |
