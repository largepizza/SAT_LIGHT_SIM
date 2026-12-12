---
pages: [new: photo/nebula-layers.md]
code: [tools/photo/make_nebula_layer.py, tools/photo/nebula_layers.py, src/photo/NebulaLayers.cpp, src/simulations/SatelliteSimPhotoNebula.cpp, assets/dso/nebulae/manifest.json, docs/subsystems/photo-mode.md]
---
## Now
Photo-mode exposures hold an all-sky H-alpha underlay beneath the nebula layers: Finkbeiner's (2003) composite of
WHAM, VTSS and SHASSA, in its own Rayleighs, stored as six cube faces (TAN, 92 degrees, 1536 px, 9.7 MB, ODbL-1.0)
in the layers' own format and read by the same loader. It is on by default (`sensor nebula underlay=0|1`, `sensor
set underlay=`, `PhotoState::nebulaUnderlay`). With it drawn, a layer's line no longer loses the scalar
`background_R` but its `border_match` surface: a bilinear surface (four numbers in the manifest) fitted to what the
line reads along the layer's border above the underlay (H-alpha) or above zero ([OIII], [SII]), so an edge fades
into its surroundings without a step. Orion is one 5.2 degree layer at 6 arcsec (`orion`: M42, M43, the Running Man,
the Flame, the Horsehead, IC 434), the Lagoon and the Trifid are one 4 degree field (`m8`), Carina is 5.2 degrees;
26 layers, 68.0 MB with the underlay (cap 80). `check_nebula_layers.py` prints a border table (per layer, line and
side, flagged past 3 x the line's noise) and checks the underlay's faces; `nebula_edge_check.py` measures the step
across each border in a frame.

## History
Before: 28 layers, each minus one `background_R`, fading to zero over at most 64 pixels; the Horsehead cut's south
side stood 127 R above its background (IC 434 ran off the 2 degree field) and showed as a rectangle. In the evidence
frames 60 of 106 borders stepped by more than 3 x noise (worst 173 R); now 15 of 64 (worst 23 R in H-alpha). Nine
H-alpha fields stay flagged in the border table: those where the composite is WHAM's 1 degree beam (Flaming Star,
Crescent, Heart, Bubble, North America, California, IC 1396, Jellyfish, Cave). A bilinear fit lowers the border's rms
by under 20 % against a plain level in all but one field, and a tilt over 15 R is dropped for the level alone.
hips2fits returns the Dec = +90 face turned 180 degrees (FITS's default LONPOLE at the pole): it is labelled
(180, +90) in the manifest, measured against the per-field cutouts (r = -0.10 the other way, 0.9999 this way).
Cost: with the underlay on every exposure rasters the whole frame (a 4096 x 4096 frame pays 0.5 - 0.8 s, where a field
with no layer paid nothing), and a narrowband sky is the continuum plus the underlay's H-alpha. The wider Carina cut
holds a CCD bleed trail of p Carinae (about 30 arcmin, up to 4700 R) that the builder does not patch.
