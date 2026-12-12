---
pages: ["new: rendering/nebula-layers.md", development/tools.md]
code: [assets/dso/nebulae/manifest.json, assets/dso/nebulae/LICENSE.txt, data/dso_nebula_layers.json, tools/photo/make_nebula_layer.py, tools/photo/nebula_layers.py, tools/photo/check_nebula_layers.py, tools/photo/nebula_contact_sheet.py, docs/subsystems/photo-mode.md]
---
## Now
The telescope / photo mode has calibrated emission layers for 28 showpiece nebulae in `assets/dso/nebulae/`
(47.7 MB; the app does not load them yet). 22 come from the Northern Sky Narrowband Survey DR0.2 in three lines
(H-alpha, [OIII] 5007, [SII] 6716+6731) at 6 or 8 arcsec per pixel; the six south of that survey's -16 deg limit
(M8, M20, Helix, Carina, Tarantula, Cat's Paw) are H-alpha only from SHASSA at 48 arcsec. A layer is linear surface
brightness in Rayleighs, stored as a 16-bit logarithmic PNG: value 0 is no data, else
R = c + a (exp(b (v - 1)) - 1) with a, b, c per line in `manifest.json`; each has a TAN WCS (north up, first pixel
the north-east corner) and a 4 x 4 binned overview. 1 R = 0.018704 photons s^-1 m^-2 arcsec^-2.
`tools/photo/nebula_layers.py` is the reference reader (field centre, roll, plate scale, size, line -> Rayleighs,
flux-conserving when minifying) and `tools/photo/check_nebula_layers.py` the gate.

The H-alpha scale comes from the Finkbeiner (2003) all-sky composite by a fit over its linear range (30 - 300 R),
kept only where that composite resolves the field (six fields, slopes 0.90 - 1.33, median 0.99); the other NSNS
objects use NSNS's own WHAM-based scale times that median. Claimed accuracy: H-alpha +-20% outside clipped cores,
[OIII] and [SII] carry the survey's stated +-30%; against published spectra (in energy: a Rayleigh ratio times
1.311 for [OIII]/H-alpha, 0.976 for [SII]/H-alpha) M27's [OIII] and the Veil's and IC 443's [SII] agree, M27's
[SII] reads 4 - 5 times low against one uncertain slit, and M42's inner 3 arcmin is not photometric in any line
(1.29, 2.9 and 8.9 times MUSE's H-alpha, [OIII] and [SII] in a 97 arcsec box on the Trapezium: the survey leaves
the Trapezium's and theta2 Ori's star light in [OIII] and [SII], which explains part of it; the rest is open). Known defects of an object are its `caveat` in
the manifest. Clipped or flat-topped sources are flagged per line (`clips`): M42's
H-alpha core (128 kR over 11.5 arcmin^2), M27, M17, M97, and SHASSA's 9.5 kR ceiling in M8, Carina and the Tarantula.
Stars are removed in two passes (Gaia G < 12 by catalogue; G 12 - 15 by a blind detection that a star position and
the star's own flux must confirm, plus compact holes in [OIII] / [SII] that H-alpha does not share).

Licence: the NSNS-derived files are CC BY-NC-SA 4.0 (non-commercial, share-alike), stated in
`assets/dso/nebulae/LICENSE.txt` and `THIRD_PARTY_NOTICES.txt`.

## History
The 2026-12-11 prototype built one layer (M42, H-alpha) and left the licence open; the decision was that the app is
free, so NSNS-derived layers ship. Found while building the set: the Finkbeiner composite is WHAM's 1 degree beam over
most of the northern sky, so a 6 arcmin fit there is biased low (0.28 - 0.85) and is rejected; NSNS's own
point-source subtraction removes M57 entirely (not built); its continuum image is star-subtracted and cannot confirm
stars; a blind star-removal pass on shape alone takes 14% of M27's [SII]; at 48 arcsec pixels a two-signed star pass
replaced the core of the Trifid, so SHASSA layers refill holes only. H-alpha against radio free-free: M42 0.58,
NGC 281 0.40, W80 0.29, M16 0.11, M17 0.03 of the extinction-free value; Rosette 1.21 of Celnik's (1983) H-alpha.
