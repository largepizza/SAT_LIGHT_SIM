// The eye's street-lamp colours (2026-12-12, photo/qa3-colour; terrain.md "City lamp colours"). One lamp-mix model for
// the eye's city light: the ground's lamps (sat_sky.frag cityLampColor / cityLampMean / cityGlitterColor), the far
// city sprites (city_sprites.comp) and the light on the clouds (cloud.cityGlowTint) all take the colours of the sky's
// city dome (photo::cityGlowRgb of the place's mix, photo-mode.md "The sky's colour"), so a sodium place is orange in
// its lamps, its dome and its lit cloud bases alike and an LED place white-blue in all three.
//
// Each lamp is cityGlowRgb's basis for that lamp alone (its spectrum x the night air's scatter, through the colour
// lens over the Sun's: daylight balanced), at the luminance of the hand colour it replaced (luminance held per lamp:
// sodium 0.946, warm LED 0.994, cool LED 0.975, metal halide 1.001). The lamps' shares of a place's light are
// photo::cityLampShares (sodium 1 - led; of the LEDs 0.85 (1 - cool) warm, the rest of 0.85 cool, 0.15 halide), so
// at the regional mean the ground's mean colour is the dome's within 1-6 % per ratio (Phoenix 0.99 : 1 : 1.02
// against 0.97 : 1 : 1.06; the dome weights each lamp by its scattered luminance, the ground by its own).
// Regenerate: python tools/harness/sky_spectra.py --lamps (the same spectra as src/photo/SkySpectrum.cpp).
#ifndef CITY_LAMPS_GLSL
#define CITY_LAMPS_GLSL
const vec3 kLampSodium = vec3(1.206, 0.945, 0.190);   // high-pressure sodium   (was 1.28, 0.90, 0.42)
const vec3 kLampLedW   = vec3(0.942, 0.994, 1.154);   // warm-white LED, 4000 K (was 1.04, 0.99, 0.90)
const vec3 kLampLedC   = vec3(0.806, 0.979, 1.430);   // cool-white LED, 5000 K (was 0.90, 0.98, 1.14)
const vec3 kLampHalide = vec3(0.884, 1.015, 1.211);   // metal halide, ~4200 K  (was 1.02, 1.00, 0.96)
#endif
