---
pages: [rendering/aurora-airglow.md]
code: [shaders/cloud_march.comp]
---
## Now
The aurora's sheets are integrated per march step in pieces: a step longer than 20 km (`kAurSheetStepM`) reads the
sheet index at 3 interior points (`auroraSheetIndexLerp`: the sample frame - colatitude, azimuth, oval centre -
interpolated along the step, four sines per point), finds each sheet's first crossing on the 4 linear pieces and sums
the exact erf path length over all of them; shorter steps use one linear piece as before. The crossing's
regula-falsi refinement reads the same interpolated index. From orbit (limb rays, ~80-km steps) this removes the step
lattice's bands that the per-pixel jitter drew as a fine diagonal hatch; at the issue's view the cloud march is
~0.6 ms faster than before (10.84 -> 10.23 ms, RTX 3070 Ti, 1920x1009).

## History
2026-12-16, issue_20261216_225144 ("banding on aurora", 570 km, Fury-day storm): fine diagonal hatching in the red
and magenta curtains that flickered even paused. Cause: with one linear S per ~80-km step the crossings and path
lengths depended on the step offset; the IGN jitter and the user's sky TAA weights (0.42 / 0.49) left it visible.
The hatch crop is ~10% dimmer after the fix (the coarse chord over-credited folds); a 4x denser march agrees.
