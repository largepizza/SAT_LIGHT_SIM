---
pages: ["new: simulation/photo-mode.md"]
code: [src/simulations/SatelliteSimPhotoLive.cpp, src/simulations/SatelliteSimPhotoMeter.h, src/simulations/SatelliteSimPhotoTargets.cpp, src/simulations/SatelliteSimMoonBases.cpp, docs/subsystems/photo-mode.md]
---
## Now
Live View's light meter reads 768 sample points of the Live View picture (a 32 x 24 grid, each point one small tap of
its cell). It reads the scene only: the background and the Sun's flare. Stars, planets, comet heads and satellites
are drawn over the picture after the meter has read it, so a point that sits on a sample cannot move the reading;
the exposure meter's render holds no points either. A specular sample is left out of the average instead of being
counted at the specular cap (8 u): its weight falls from 1 at half the cap to 0 at the cap, and the samples within
0.75 cells of the Sun's centre are out entirely, fading back in by 1.5 cells. A sample left out stands at the mean
of the others in the average, the centre-weighted reading, the highlights and the clipped share. The guard still
lets go when over 2 to 4 % of the samples are over the cap (the Sun filling a telescope is metered as it is). The
exposure meter keeps the older rule (a point over the cap counts as the cap). The Live View picture is unchanged.

The Target lookup's magnitude for the Moon is the selection panel's: one function, `moonApparentMagnitude` (Allen's
phase law at the observer's phase angle and distance).

## History
Follows issue_20261215_203855 and issue_20261215_194909 (QA wave 20261216, cluster d05). Before: with 84 reflector
mirrors in the frame Live View's meter read up to +5.2 EV over the exposure meter, depending on the pointing
(+0.02 to +0.06 EV now, the same as with satellites off); the core of the Sun's flare crossing a sample stepped the
reading by 0.3 EV (largest change between frames of a slow pan 0.075 EV before, 0.023 now). What the 768 samples
still cannot do: follow a frame whose light sits in thin features (the limb, the glitter path under the Sun). At
issue_20261215_203855 shot 1 a faster pan still moves the reading 0.07 EV between frames with the Sun painted out of
the scene, and the camera's needle moves in thirds of a stop from the highlights guard. An area-mean meter (cap each
pixel, then average) is the open fix. The lookup's Moon magnitude took the Moon's light relative to full for its lit
fraction and read -4.8 for a 7 % crescent; it reads -6.9 as the panel does.
