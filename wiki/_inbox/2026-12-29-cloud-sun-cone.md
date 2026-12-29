---
pages: [rendering/clouds/march.md]
code: [shaders/cloud_v2_march.comp]
---
## Now
Within 5 degrees of the Sun the single scattering and the low orders are averaged over the sample and those light-march reads that lie within 4 pixels of the view ray
and within the view step's own length. The average is used alone inside 3.5 degrees and fades to the sample's own light at 5 degrees.

## History
2026-12-28: before, the step's length did not limit it and the cone ended hard, which drew a bright disc over clouds a few to tens of km away.
