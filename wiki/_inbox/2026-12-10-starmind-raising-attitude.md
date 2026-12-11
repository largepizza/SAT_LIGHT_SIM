---
pages: [simulation/launches.md, modding/satellite-models.md]
code: [src/simulations/SatelliteSimLaunches.cpp, shaders/sat_orbit.comp, src/simulations/SatModel.cpp, tools/make_starmind_mitigated.py]
---
## Now
A raising train member flies "open book" (every joint at rest) for its whole climb unless its model's `deployment`
block sets `"open_book_below_km"`: then only below that height; above it the joints ease from rest to the model's
on-station attitude law over 3 h (a smoothstep, so the joint never turns faster than its Sun tracking). Launch record
flag bit 27 carries the ease (its progress in the tumble words, as bit 26 carries the unfolding). Only the two
brightness-mitigated Starmind variants set it (500 km: below it the Sun-tracking arrays' drag is more than ~5% of the
climb's thrust). Rubin, raising Starminds brighter than mag 6 above 10 deg: dark 660 -> 71, twilight 1,350 -> 570
Starmind-hours per night; climb array power 30 deg 0.28 -> 0.56, SSO 0.11 -> 0.88 of full. Harness: `launch select
kind=train easing=1`; `state` `selection.photometry.rest_ease`, `rest_ease_t0`.

## History
Until 2026-12-10 (issue_20261210_183859) every raising member flew open book to its slot: a mitigated AI1 at 650 km
was mag 2.6 in full darkness (its array backsheet lit from below the horizon) with none of its mitigation.
