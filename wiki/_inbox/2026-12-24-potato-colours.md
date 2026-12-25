---
pages: [using/graphics-settings.md, rendering/atmosphere-and-sky.md, rendering/hardware-tiers.md]
code: [shaders/potato_sky.comp, shaders/sat_sky_minimal.frag, shaders/sat_sky_phone.frag, shaders/include/potato_draw.glsl]
---
## Now
Potato's sky, haze, sea and ground light come from a 64 x 198 table baked with the full sky's own scattering, exposure and tone curve
whenever the Sun, the place or a setting moves. Mean colour difference from the full sky without clouds over 512 views (CIE76): sky 0.7,
ground 6.6. Close to the ground Potato has the day map's coarse colours instead of materials, streets and relief. No Milky Way, aurora
or volumetric clouds there.
In a phone's browser Planetarium is drawn by a small shader of its own from the same table: streamed terrain with its slopes and shadows, the
satellite pictures, street asphalt, street lamps, waves, the Milky Way and the aurora. Desktop modes do not use it.
In a phone's browser every mode puts half an 8-bit step of grain over the sky, so a night or dusk sky has no rings; the desktop's pictures and videos have none.
Potato's flat cloud deck is lit like the other modes' distant cloud (forward glow towards a low Sun, the Moon by night), and its airglow
has their patterns and heights. The deck stands where the other modes have their low cloud (same map, drift, flow and cells), thin at its edges; Potato has
no middle or high cloud.
## Changed because
Potato's sky was a closed formula of its own (mean difference 22, up to 43 at sunrise); the desktop's sky shader took 80-96 ms a frame on a
Galaxy S22 and drew no land.
