---
date: 2026-12-17
slug: beam-sky-wedge
issue: issue_20261217_181258
branch: qa/20261217/beam-wedge
areas:
  - sky-bodies (Milky Way, zodiacal light, star limit)
  - orbits (Reflect-Orbital beams)
---

# The beams' sector glow dome no longer gates the night sky while the beam light volume is on

- The Milky Way, the zodiacal light and the faint stars' naked-eye limit take the Reflect-Orbital beams as sky
  brightness (`beamSkyRatio` in sat_sky.frag, `SatelliteSim::starSkyLum` / `starSkySplit` on the CPU): a directional
  16-sector glow dome x (0.25 / (el + 0.25))^2, or an isotropic glow near a lit site.
- Nothing draws that dome: with the beam light volume (`clouds_v2.beam_volume`, default on) the beams' light is the
  shafts in their own columns. From a distance the dome's tent over one 22.5-deg sector gated the sky out of a
  hard-edged wedge above the site (Mt. Lemmon, Tucson's site 17 km away: beam ratio ~110 up to 40 deg elevation, the
  band's background 16-17 mag/arcsec^2 against 20.7 beside it) with no light in its place: a "black triangle".
- Now, while the volume holds a site (`bvAnySite()` on the GPU, `cv2BvSites > 0` on the CPU), only the isotropic term
  counts. The sensor's sky already skipped the dome (issue_20261213_005916); the natural veil took only the isotropic
  term since issue_20261216_181409. With the volume off the dome still applies.
- GPU time at the report's view unchanged (26.07 vs 26.07 ms, 6 interleaved reps in one app).
