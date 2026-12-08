# SAT LIGHT SIM v1.2.6

A Starmind attitude release. The brightness-mitigated Starmind orbital data centers fly a new solar-array attitude,
chosen by counting how many are brighter than magnitude 6 on a typical night with the Satellite Light Statistics
sweeps.

## Highlights

- **A new attitude for the brightness-mitigated Starmind.** With *Brightness mitigation (speculative)* on (Settings >
  Constellations > Orbital data centers), the arrays follow the Sun but never tilt their cells below a floor above the
  satellite's horizon: 20° in the sun-synchronous planes, 45° in the 30° shells. From Cerro Pachón, the mean number of
  Starmind brighter than magnitude 6 and 10° up in a fully dark sky falls from 4,201 to 43 at the equinox (8,341 to 236
  on June 21, 3,449 to 30 on December 21) against the design as filed. The floor keeps 92% (sun-synchronous) and 84%
  (30°) of the arrays' power.
- **Why not "within 22° of flat"?** That rule, which the 30° shells flew before, lit the arrays' backs from below on
  the 686–1002 km shells, where the Earth's limb dips 26–30° below the horizontal, and showed more satellites in full
  darkness than plain Sun tracking, at 64% of the power.
- **The mitigated Starmind's mirror film is its nadir face.** The bus is built of panels, so no painted face sits
  hidden under the film.
- **Array power in the Info window.** ORBIT → Power shows a modelled satellite's solar-array output as a share of
  facing the Sun, with its attitude limits, the flare-mitigation tilt and the Earth's shadow included.
- **Limb-relative attitude limits for modders.** An attitude joint may set `"limit_ref": "limb"`, so its limit follows
  the Earth's limb at each satellite's altitude (Starlink's "edge-on to the limb" rule at any shell).

## Fixes

- **Satellite Light Statistics exports carry their cut in the file name** (`_m6_e10_phys`), so exporting one sweep at
  several thresholds keeps every file.

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `SAT_LIGHT_SIM_v1.2.6_Windows.zip` |
| Linux (x64) | `SAT_LIGHT_SIM_v1.2.6_Linux.tar.gz` |
| macOS 11+ (universal: Apple Silicon and Intel) | `SAT_LIGHT_SIM_v1.2.6_macOS_universal.tar.gz` |

Unpack and run the executable inside (on macOS, the `.command` launcher). Requires a Vulkan 1.2 GPU (macOS through
MoltenVK) with 2 GB of video memory or more; the graphics presets in Settings > Display (Potato, Planetarium,
Low ... Ultra) cover older hardware. Your settings from v1.2.0 to v1.2.5 carry over.

On older Macs the first launch after installing can sit on the clouds loading step for a minute or two while macOS
compiles the shaders for your GPU. Later launches load in seconds.

## Everything else

Everything new in v1.2 is in the
[v1.2.0 release](https://github.com/largepizza/SAT_LIGHT_SIM/releases/tag/v1.2.0). The full list of changes is in
[CHANGELOG.md](https://github.com/largepizza/SAT_LIGHT_SIM/blob/v1.2.6/CHANGELOG.md).
