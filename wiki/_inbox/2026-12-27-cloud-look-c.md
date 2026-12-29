# Default look: dark cloud bases

- `clouds_v2.density` 0.5 -> 1.0, `clouds_v2.auto_exposure_target` 0.60 -> 0.40, `clouds_v2.tonemap_range` 0.95 -> 1.4 (chosen by the owner from
  a sheet of four looks, 2026-12-27).
- Why: under large cumulus the base had 0.30 of the lit side's light in the scene but 0.65 on screen: a target of 0.60 pushes both into the flat
  top of the curve. Small cumulus were too thin at 0.5 to have a dark base; more than 1.5 gains nothing.
- Base / lit side, median of 17 clouds in five views: scene 0.62 -> 0.45, screen 0.88 -> 0.74.
- Pages: rendering/atmosphere-and-sky.md (the two tables of defaults), the cloud pages' density default.
