# Phone version: clouds from high up

- Pages: the phone version's clouds.
- From 80 km up the phone draws its clouds as one flat layer at half the screen's resolution each way (sharpened, whole in every frame) instead of marching them; it hands back at 68 km on the way down, over 20 frames. The clouds are
  the same ones, at the same places, with finer detail; storms are drawn over them with their shadows.
- Sources: `web/MOBILE.md` "The clouds from high up", `shaders/phone_cloud_far.comp`, `shaders/phone_storm_far.frag`.
