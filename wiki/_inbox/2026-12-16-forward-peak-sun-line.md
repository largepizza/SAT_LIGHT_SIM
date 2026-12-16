---
pages: [rendering/clouds/march.md]
code: [shaders/cloud_v2_march.comp]
---
## Now
Within 5 degrees of the Sun (`kCv2FwdCos`; the Sun as key light, droplet phase on) the march treats the light
march's reads as further positions of the same view step. A light read lies along the Sun's line, which there is
the view ray's to within `s sin(angle)`: a read within `kCv2FwdPix` (4) pixels of the ray carries its own extinction
(the step's opacity at that position) and the reads beyond it (its shadow). No field read is added. The sample's
single scattering (the Mie table's forward peak, 400-1300 at 1.2-1.5 degrees against 1-8 away from the Sun) and its
low orders (Poisson weights of the optical depth, `cv2MicroOrdersQ`) are the mean over the sample and those
positions. Each position counts for at most `CV2_FWD_LONE` (20) x (1 + `CV2_FWD_RISE` (8) x the share of the
positions that are lit), in units of the step's own opacity over the phase: one lit position among dark ones is
limited to the phase's value 5 degrees out, a veil lit at every position keeps up to 180. Positions that would run
no light march of their own (thin ice, faint cloud, rain under a base) count as dark. Past the cone, by the Moon,
without the droplet phase, or where no read is within 4 pixels of the ray (near cloud), a sample is lit as before.

Why: a view step at 300 km is ~3.6 km long and a pixel at a 1.2-degree field ~6 m, so one jittered point of the
step decides what the pixel takes. Steps the march counts as opaque whose light reads happen to be clear (the
sunward skin of a lump) arrive at the full forward peak, and the still view's deposit limit (a sample counts for at
most 1 + 0.3 / w times the history) turns each into a +30% jump of the pixel whatever the weight: the stipple is
the shot noise of those jumps and does not converge with time.

Measured at issue_20261215_192512 shot 3 (RTX 3070 Ti, 1920x1009, time paused, 4 s after a reload): high-pass sd of
the backlit region 3.44 -> 2.65 levels, the part that differs between two captures 2.53 -> 1.54, the part they share
(the scene's own detail) 2.2 -> 2.1; region mean +3.9%, the bright band -4.8%. HQ photo 4.39 -> 3.48. Cloud bucket
+0.16 ms with un-optimised variant SPVs, +0.00 ms with the SPVs the build ships; 255 registers before and after.
Views more than 30 degrees from the Sun differ from the base by what two captures of the base differ by.

## History
Before 2026-12-16 every sample took the forward peak at its one jittered position. Capping the phase instead
(at 20: high-pass sd 2.00) costs 15% of the region's brightness and 16% of the bright band's; averaging the
positions with no limit makes the region 23% brighter (more, smaller jumps pass the deposit limit). The Sun's disc
integrated over the phase (3 taps across 0.38 degrees) changes nothing: the peak is ~2 degrees wide.
