---
date: 2026-12-16
slug: smoke-dashes-combine-flag
issue: issue_20261216_222859
branch: qa/20261216c/smoke-sparks
areas:
  - clouds
  - launches
  - lightning (engine lights)
---

# The full-res combine keeps the emissive flag behind opaque lift-off smoke

- With full-resolution clouds, `cloud_v2_combine.comp` rebuilds each pixel's cloud distance and the emissive flag (the
  half float's lowest mantissa bit that tells `lightning.frag` "this distance is a plume's, do not light it as cloud").
- Where the half-res composite texel saw no cloud (flagged) but the full-res pixel holds a thin far-cloud wisp behind
  smoke, the pixel used to lose the flag and take a near split distance; the engine-light pass then lit it as a cloud
  next to the burning engine at the smoke's full opacity: bright 1-3 px tan dashes along far cloud streaks, crawling as
  the eye moved (report: "white artifacts" moving in front of launch smoke with clouds behind).
- Now the pixel keeps the half-res flag when the smoke in front is over 35% opaque, within 20 km and nearer than 0.7 x
  the cloud: the same rule `cloud_march.comp` applies (brickFront) where the half-res march sees the cloud itself.
- Measured on the report's trail: 36-249 dashes per frame -> 0-5 (the rest are the tower's lamps); GPU cost unchanged
  (27.59 -> 27.56 ms total). Thin smoke keeps the old behaviour.
- Not fixed here: a jagged half-res staircase along a far cloud's top edge behind the smoke (a separate mechanism).
