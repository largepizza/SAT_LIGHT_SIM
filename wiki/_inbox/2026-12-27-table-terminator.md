---
pages: [rendering/atmosphere-and-sky.md, rendering/hardware-tiers.md]
code: [shaders/potato_sky.comp, shaders/include/potato_sky.glsl]
---
## Now
On a phone and in Potato the air's light comes from a small table. The table holds it divided by the light of a column of air at the local Sun's
height, and each pixel multiplies its own back, so the line between day and night is smooth from any height.

## History
2026-12-27: from 1,000 km and higher the line had saw teeth, one for each column of the table.
