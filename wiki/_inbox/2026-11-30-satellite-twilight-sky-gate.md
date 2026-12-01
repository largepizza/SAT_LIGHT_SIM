# Satellites take the stars' sky: twilight factor, naked-eye gate, Moon by its light

**Date:** 2026-11-30
**Branch:** `render_pipeline`
**Affects:** photometry / point sources page, satellites page, stars page

- Issue `issue_20261130_173631` "Starmind Magnitude Calibration": a Starmind formation of combined magnitude 3.9 drew
  far brighter than the magnitude-3.7 star Fulu beside it in twilight (Sun 4.4 deg down).
- Satellites (`sat_flare.comp`) now go through the stars' sky chain: the twilight factor `clamp(-sin(sun el) x 5)`
  (held at the old day term's sunset value so the day is unchanged), and the naked-eye limit per direction from
  `updateStars()`'s grid (twilight with its anisotropy, Moon, city glow), shipped in the point-style UBO.
- An unresolved formation (under ~2-6 px) is judged as one point of its combined light; the visibility cull tests a
  merged leader on its merged light.
- The Moon dims satellites by its light relative to full (phase law), not its lit fraction: a crescent no longer
  takes ~1.6 magnitudes off satellites.
- Result at the report's view: Fulu drawn mag 8.89, the ring 8.72 (equal-looking dots); early-twilight frames show
  far fewer faint satellites (923 -> 388 point sources at that view).
- Harness: `state` -> `selection.gpu_record.drawn_mag`, `selection.star_record` (intensity, drawn_mag).
