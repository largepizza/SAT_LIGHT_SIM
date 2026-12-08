# SAT LIGHT SIM v1.2.5

A feature and accuracy release introducing the GPU-backed **Satellite Light Statistics** profiling panel, horizon and
Earth-limb Rayleigh reddening on satellite points and flares, exact limb-darkened solar-disc photometry for ultra-sharp
Reflect Orbital mirrors, continuous cloud evolution during timelapses, an explicit MIT source license with a refreshed
app icon, and a full wiki refresh.

## Highlights

- **Satellite Light Statistics profiling panel.** Click the new satellite icon on the bottom-right HUD bar to inspect
  live and time-swept satellite light pollution with zero idle cost:
  - Instant re-slicing across **Physical V** vs. **Sky-Gated** brightness, elevation cutoffs (`>0°`, `>10°`, `>20°`,
    `>30°`), and half-magnitude thresholds (`≤0` to `≤10`), with per-constellation and per-category tables,
    click-to-highlight, and A/B **Pin Baseline** deltas.
  - **Integrated Diffuse Sky Brightening** (NSB % above 22.0 mag/arcsec², Δmag/arcsec², μcd/m², plus unresolved
    `mag ≥ 6` fog) and **Survey & Astrophotography Trail Rate** estimates across Rubin/LSST, Wide-field Astro,
    Deep-sky Scope, and All-sky Camera presets.
  - **Over Time** curves with Civil/Nautical/Astronomical twilight bands, optional Solar-Elevation X-axis, live rolling
    tape, and fast headless GPU sweeps (**Night**, **24h**, and **June vs. December Solstice** comparison), plus a
    **Distribution** CDF/Histogram view and self-describing **CSV** / **JSON** exports into `user_data/exports/`.
- **Horizon & Earth-limb Rayleigh reddening on satellite flares.** Satellites seen low near the horizon or grazing
  Earth's limb now shift smoothly from neutral white overhead through warm yellow to amber-orange across point sprites,
  bloom coronas, and diffraction glares — matching the reddened Reflect Orbital beams and scaling with the Extinction
  slider.
- **MIT source license & refreshed app icon.** Added `LICENSE.md` releasing SAT LIGHT SIM's own source code under MIT
  (while bundled third-party content retains its terms in `THIRD_PARTY_NOTICES.txt`) and updated the application icon
  across Windows and Linux.
- **Full wiki refresh.** Folded 296 pending development notes across 63 wiki pages, added 6 new reference pages (Sky
  events, Comets, Meteor showers, Noctilucent clouds, Lunar bases, and Demonstrators), and updated Design notes and
  Known issues.

## Fixes

- **Continuous cloud evolution during timelapses.** Ground and low-altitude timelapses (`1x`, `10x`, `1 min/s`, forward
  and reverse) now update the visible weather-cube cap continuously instead of freezing for 10 seconds of sim time and
  popping clouds near the coverage threshold in discrete steps.
- **No unphysical off-axis flare tail on Reflect Orbital mirrors.** Ultra-sharp Beckmann mirrors now use an exact
  limb-darkened solar-disc convolution plus a `0.8%` diffuse scatter floor on Reflect Orbital's aluminized film, so 55 m
  mirrors shine brightly inside their real elliptical solar-disc footprint and drop cleanly outside the beam to a
  normal naked-eye sunlit spacecraft (`~mag +0.4` overhead to `+2.1` at `30°` elevation).

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `SAT_LIGHT_SIM_v1.2.5_Windows.zip` |
| Linux (x64) | `SAT_LIGHT_SIM_v1.2.5_Linux.tar.gz` |
| macOS 11+ (universal: Apple Silicon and Intel) | `SAT_LIGHT_SIM_v1.2.5_macOS_universal.tar.gz` |

Unpack and run the executable inside (on macOS, the `.command` launcher). Requires a Vulkan 1.2 GPU (macOS through
MoltenVK) with 2 GB of video memory or more; the graphics presets in Settings > Display (Potato, Planetarium,
Low ... Ultra) cover older hardware. Your settings from v1.2.0 to v1.2.4 carry over.

On older Macs the first launch after installing can sit on the clouds loading step for a minute or two while macOS
compiles the shaders for your GPU. Later launches load in seconds.

## Everything else

Everything new in v1.2 is in the
[v1.2.0 release](https://github.com/largepizza/SAT_LIGHT_SIM/releases/tag/v1.2.0). The full list of changes is in
[CHANGELOG.md](https://github.com/largepizza/SAT_LIGHT_SIM/blob/v1.2.5/CHANGELOG.md).
