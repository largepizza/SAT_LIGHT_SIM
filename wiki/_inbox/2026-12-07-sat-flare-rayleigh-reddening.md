---
pages: [simulation/photometry.md, simulation/visibility.md, simulation/reflectors.md]
code: [shaders/include/atmosphere.glsl, shaders/sat_flare.comp]
---
## Now
`sat_flare.comp` applies peak-normalized Rayleigh reddening (`atmRayleighTint(colRay, pc.extinctionCoeff)` in `shaders/include/atmosphere.glsl`) along the observer-to-satellite line of sight for all non-highlighted satellites. It reuses the exact curved-Earth molecular column `colRay = atmColumn(pc.obsECI, losECI, range, ATM_H_RAY)` already computed for scalar extinction, using excess column above 1 sea-level zenith airmass (`ex = max(colRay - 1.0, 0.0) * max(k * 4.0, 0.0)`) and `common.glsl`'s Rayleigh optical-depth differences (`exp(-0.06155 * ex)` green, `exp(-0.21823 * ex)` blue, red = 1.0 so channels stay in `(0, 1]` for `packUnorm4x8`). Overhead and above-atmosphere satellites remain neutral white, while low-elevation and limb-grazing flares shift warm yellow to amber-orange consistently across point sprites (`sat_point`), bloom/coronas (`flare_source`), and diffraction glares (`glare`), matching `bvAirTint` on Reflect Orbital beams without altering reported photometric magnitudes.
