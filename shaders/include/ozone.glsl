#ifndef OZONE_GLSL
#define OZONE_GLSL
// Ozone's vertical optical depth in the three bands (300 DU; the Chappuis band), k = "Sunset colour" (2026-12-29,
// sky-bodies.md "The colour of a low Sun"). 0: (0.019, 0.027, 0.0016), read near 680 / 550 / 440 nm. A display's red is not
// at 680 nm but around 610, on the band's peak (5.0e-21 cm^2 at 600 nm: 0.041), so sunlight kept its red on every long path:
// the low Sun, the cloud and land it lights and the twilight sky were 1.3-1.45x too red (R/G) against an integral over the
// spectrum. 1: the red fitted to that integral, for the direct Sun and the sky together.
vec3 atmOzoneBand(float k) { return mix(vec3(0.019, 0.027, 0.0016), vec3(0.039, 0.027, 0.0), k); }
#ifdef CLOUD_PARAMS_GLSL
vec3 atmOzoneBeta() { return atmOzoneBand(cloud.airLook.x); }
#else
vec3 atmOzoneBeta() { return atmOzoneBand(1.0); }
#endif
#endif
