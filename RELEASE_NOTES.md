# SAT LIGHT SIM v1.2.1

A hotfix for macOS. v1.2.0 could stop at the loading screen on some Macs, whatever graphics preset was chosen.
This release fixes that and makes the Planetarium preset faster on older GPUs.

## Fixes

- **macOS: v1.2.0 could stop at the loading screen.** On some Macs (seen on a 2015 MacBook Pro with an AMD GPU) the
  app quit while loading the clouds, with "clouds v2: failed to create pipeline shaders/cloud_v2_resolve.comp.spv"
  in the terminal. A cloud shader asked for more GPU workgroup memory than Metal allows. It now fits, and the
  clouds look the same.

## Performance

- **Planetarium is up to ~17% faster on weak GPUs.** Its sky takes at most 6 steps through the atmosphere instead
  of 10. On a 2015 MacBook Pro it went from 16.5 to 19.3 FPS on the ground at night. The sky looks the same.

## Good to know on older Macs

The first launch after installing can sit on the clouds loading step for a minute or two while macOS compiles the
shaders for your GPU. Later launches skip this and load in seconds.

## Downloads

| Platform | File |
|---|---|
| Windows (x64) | `SAT_LIGHT_SIM_v1.2.1_Windows.zip` |
| Linux (x64) | `SAT_LIGHT_SIM_v1.2.1_Linux.tar.gz` |
| macOS 11+ (universal: Apple Silicon and Intel) | `SAT_LIGHT_SIM_v1.2.1_macOS_universal.tar.gz` |

Unpack and run the executable inside (on macOS, the `.command` launcher). Requires a Vulkan 1.2 GPU (macOS through
MoltenVK) with 2 GB of video memory or more; the graphics presets in Settings > Display (Potato, Planetarium,
Low ... Ultra) cover older hardware. Your settings from v1.2.0 carry over.

## Everything else

Everything new in v1.2 is in the
[v1.2.0 release](https://github.com/largepizza/SAT_LIGHT_SIM/releases/tag/v1.2.0). The full list of changes is in
[CHANGELOG.md](https://github.com/largepizza/SAT_LIGHT_SIM/blob/v1.2.1/CHANGELOG.md).
