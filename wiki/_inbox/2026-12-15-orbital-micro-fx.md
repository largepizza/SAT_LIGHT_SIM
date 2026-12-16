# Near-field orbital micro-effects: Starship vent cone + glittering collision debris (2026-12-15)

- **Issues:** `issue_20261215_194025` (Starship venting), `issue_20261215_200902` (Collision plume)
- **Branch:** `qa/20261215/orbital-micro-fx` (`c09`)
- **What changed:**
  - New full-res, post-sky-TAA, D32F hardware-depth-tested graphics pass (`src/simulations/SatelliteSimOrbitalFx.cpp`, `shaders/include/orbital_fx.glsl`, `shaders/orbital_fx.vert`, `shaders/orbital_fx.frag`) drawn right after `meshRenderer.recordComposite()` with a 128-byte `OrbitalFxPC` and 3 KB SSBO (`16` vents + `16` collisions).
  - **Starship orbital vent (`194025`):** analytical ray-cone near-field cone (`0..1800 m`, origin-shifted to `tRef = dot(p0, dir)` to prevent float32 cancellation at `420+ km`, `plumeMiePhase` + `skyAgX`) anchored `2.5 m` aft of `Pnow`, paired with aft-plane `c.clip`, `shellK` disabled on `curVent`, and 24 geometric knots (`1.2..360 s`) in `SatelliteSimLaunches.cpp`.
  - **Kessler collision plume (`200902`):** removed the `0.2 s` `tA` freeze and `30 m` instant-spawn floor (`tA = max(age, 0.005)`, floor `2.5 -> 30 m` over `0.5..5.0 s`), tightened prompt fireball (`0.045 * vrel * age`), and added `2048` procedural instanced tumbling/glittering shards per nearby collision (`age < 60 s`, `range < 150 km`) following the bilateral `DustJet` momentum streams + CW drift, crossfading smoothly into the volumetric dust cloud.
  - **Invariants:** `Kessler.cpp` untouched (`worldHash 439c6f9a1f13a280` prebake loads cleanly).
