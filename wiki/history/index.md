# History

This section is the dated record of SAT LIGHT SIM: versions, decisions, alternatives that were tried and
dropped, bugs whose lessons shaped the code, and problems still open. It is the only part of the wiki where
dates, review numbers and "it used to be..." are allowed.

## What lives here, and what doesn't

Every other page describes the system **as it is now**, in the present tense, as if it had always been that
way (see the [style guide](../development/style-guide.md)). A main page may explain *why* the design is
right ("the depth buffer is R32F because a half float tops out at 65 504"); the story of *how that was
learnt* (the bug, the date, the reversal) belongs here.

| Page | What it holds |
|---|---|
| [Changelog](changelog.md) | the user-facing release notes, included verbatim from `CHANGELOG.md` |
| [Design notes](design-notes.md) | why the design is the way it is: dated decisions, alternatives dropped, measured before/after, bugs that became invariants, by subsystem |
| [Known issues](known-issues.md) | open problems, suspected bugs and documentation drift, each with the date it was recorded |

This section is not a commit log. `git log` has every change; these pages keep the ones a future developer
would want to know about before touching the code.

## How entries arrive

Entries are added during **wiki passes**, not alongside code changes (see
[Working on this wiki](../development/wiki.md)). During development a contributor writes a short note in
`wiki/_inbox/`; a note may end with an optional `## History` part. At the next pass:

1. The note's present-tense part is folded into the main pages it names.
2. Its `## History` part becomes a dated bullet in [Design notes](design-notes.md), under the subsystem
   heading of the page it concerns, in chronological order (oldest first), linking that page.
3. An open problem goes to [Known issues](known-issues.md); when a pass finds a known issue resolved, it
   moves the item to Design notes as a dated entry and deletes it from Known issues.
4. Drift between a source note (`CLAUDE.md`, a plan) and the code goes to Known issues, "Documentation
   drift", until the source is corrected.

An entry is one to three sentences: the date, what was decided or learnt, and the reason. Measured numbers
are welcome; long narratives are not.

## Versions

| Version | Date | Git tag | Notes |
|---|---|---|---|
| 1.0 | 2026-04-18 | `v1_0` | first release: the satellite flare visualizer, Reflect Orbital mirrors, Moon, cinematic mode |
| 1.1.0 | 2026-08-15 | `v1.1.0` | terrain, volumetric clouds (v1), aurora, airglow, planets, controller support, the intro cinematic; no `CHANGELOG.md` section of its own |
| 1.1.1 | 2026-09-08 (tag 2026-09-10) | `v1.1.1` | zodiacal light, weak-hardware tiers (Potato / Planetarium), the 128-byte push-constant trim, cross-platform release CI |
| 1.2.0 | 2026-11-26 | `v1.2.0` | geometry-model satellites and photometric benchmarking, satellite meshes, clouds v2, storm objects, terrain detail, cities, the sea, Moon and eclipses, Sky events (comets, meteors, supernova, lunar bases), Kessler syndrome (The Sun's Fury), sound, automation harness |
| 1.2.1 | 2026-11-28 | `v1.2.1` | macOS / MoltenVK hotfix: clouds v2 resolve fits Metal's 32 KB threadgroup memory ceiling (28,416 B); Planetarium atmosphere 5–6 view samples |
| 1.2.2 | 2026-12-01 | `v1.2.2` | render-backend rework (stencil-bucketed sky passes, true-surface raster terrain, hardware-filtered `sky_ap` LUT, BC7/BC4 textures, VMA), mirror reflections of the real sky, model glare revamp, roster sets & demonstrators, Starmind audit |
| 1.2.3 | 2026-12-03 | `v1.2.3` | place look-up on the bottom bar, lobe explorer, real-time part occlusion (on for Starmind), Starmind clusters of 10, Reflect Orbital dawn/dusk bands, wispy launch trails, city-light flicker & horizon-cloud fixes |
| 1.2.4 | 2026-12-06 | `v1.2.4` | Reflect Orbital beam audit & linear cloud/terrain/ocean/air-column lighting, night beam stop-down & dark-adaptation auto-exposure (with View popup controls), empty-slot cloud flash fix, hillside city-light streak fix, video freeze sync |
| 1.2.5 | 2026-12-07 | `v1.2.5` | Satellite Light Statistics profiling panel, horizon & limb Rayleigh reddening on satellite flares, exact limb-darkened solar-disc Beckmann mirror photometry, continuous weather-cube timelapse evolution, MIT license & refreshed app icon |
| 1.2.6 | 2026-12-07 | `v1.2.6` | Starmind attitude release: a Sun-tracking floor for the brightness-mitigated Starmind benchmarked with the Satellite Light Statistics sweeps, the mirror film as the bus's nadir face, array power in the Info window, attitude joints limited against the Earth's limb |
| 1.2.7 | 2026-12-09 | `v1.2.7` | model rendering release: satellites, stations, rockets and pads at full resolution with 4x anti-aliasing and shadow maps, sorted against clouds and air by real depth; white daytime clouds from high orbit |
| 1.3.0 | 2026-12-20 | `v1.3.0` | photo mode: a telescope and camera simulator counting electrons on a sensor (instruments, exposures, stacks, tracking, Live View, light meter and auto exposure, target look-up, the Sun and per-camera flare); the eye view's natural night sky and a Gaia-coloured, Gaia-levelled Milky Way; Reflect Orbital site light that holds through mirror handovers; the story on the real Starmind schedule to 2041; lift-off billows and full-resolution near-field plumes; ambience that follows the place and the hour, with a voice for Kessler wreckage; observatories in the place look-up |
| 1.4.0 | 2026-12-31 | `v1.4.0` | the browser and phone versions; streamed real ground near the observer; simulated storms with their own types, towers and light; Starcloud's 88 000 orbital data centres; Reflect Orbital's 50 000 mirrors in three altitude bands |

Dates are the tag's commit date from `git log`; the 1.1.1 changelog heading gives the release day. The
project began on 2026-03-11 as a general shader playground ("Shader_Fun"); the satellite simulation started
on 2026-03-17 and became the only active simulation.
