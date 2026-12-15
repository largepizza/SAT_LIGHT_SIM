---
pages: [rendering/clouds/temporal.md]
code: [shaders/cloud_v2_resolve.comp]
---
## Now
On the sparse march grid the resolve's opaque cloud distance (`outDepth.y`, what the composite tests the ground
against) is a vote of the own-surface-class 3x3 new samples: the mean opaque distance when at least half of them are
opaque, else none. In a still view a pixel keeps its state until the share crosses 0.3 (to clear) or 0.7 (to opaque).

## History
2026-12-14 (wave 20261214 c02, issue_20261213_205219): y had been the block's one sample's, which moves through the
3x3 block every frame; where heavy rain turns opaque at the distance of a far city skyline, whole blocks flipped
between hazed and unhazed city every 2-3 frames. Measured over 12 frames: above-skyline bright pixels 81-479 a frame
before, 143-164 after; temporal sd in the strip 4.0 -> 0.3; cloud_march +0.05 ms.
