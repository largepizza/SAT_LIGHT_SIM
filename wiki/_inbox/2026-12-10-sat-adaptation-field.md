---
pages: [rendering/points-bloom-glare.md, development/harness.md]
code: [src/simulations/SatelliteSim.cpp, src/simulations/SatelliteSimHarness.cpp]
---
## Now
The satellite adaptation's S (points, Milky Way band, zodiacal light and the sea's reflection all lose
2.5 log10(1 + S / 0.003) mag) is the drawn models' light over their adaptation field, CIE 88's L20: the light of
the models within a 20 deg cone on each model (membership eased over 8-12 deg off it; the brightest cone wins),
divided by the cone's pixels, or by the models' own area (bounding disc x meshFill) when they cover more, so S
never exceeds their mean surface brightness. A frame narrower than 20 deg is the field; S is never below the frame
mean. No new setting ("Satellite adaptation", `photometry.sat_adaptation`, still scales it). The above-the-air
meter term (M) needs the exposure meter, which only runs with `clouds_v2.auto_exposure` on.
Harness: `state` -> `exposure.sat_adapt_frame_lum` (the same light over the whole frame); `path play` results carry
`sat_adapt_mag`, the adaptation every frame.

## History
Until 2026-12-10 S was the light over the whole frame. issue_20261210_184158: riding 100 m from a sunlit Starmind
(~4% of a 54 deg frame) cost 0.54 mag and the Milky Way stayed at full strength behind it; with the cone the
numbers are in qa/waves/20261210/resolutions/c06.md.
