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
// at the regional mean the ground's mean colour is the dome's within 2-6 % per ratio (Phoenix 1.04 : 1 : 0.86
// against 1.02 : 1 : 0.91 at kCityLedShare 0.8; the dome weights each lamp by its scattered luminance, the ground by
// its own, a gap that grows with the sodium share: sensor_gate.py row 7h, 6 %).
// Regenerate: python tools/harness/sky_spectra.py --lamps (the same spectra as src/photo/SkySpectrum.cpp).
#ifndef CITY_LAMPS_GLSL
#define CITY_LAMPS_GLSL
const vec3 kLampSodium = vec3(1.206, 0.945, 0.190);   // high-pressure sodium   (was 1.28, 0.90, 0.42)
const vec3 kLampLedW   = vec3(0.942, 0.994, 1.154);   // warm-white LED, 4000 K (was 1.04, 0.99, 0.90)
const vec3 kLampLedC   = vec3(0.806, 0.979, 1.430);   // cool-white LED, 5000 K (was 0.90, 0.98, 1.14)
const vec3 kLampHalide = vec3(0.884, 1.015, 1.211);   // metal halide, ~4200 K  (was 1.02, 1.00, 0.96)

// The 2040 LED share (2026-12-12, issue_20261212_224459, the user: "our simulation leans too heavily on white leds ...
// a value between our old and new"): every city light's LED share of the light is kCityLedShare x the place's style
// share (sat_sky.frag's density ramp + kCsLamp + noise, the sprites' ramp + the observer's cell), the rest sodium.
// The one blend: photo::kCityLedShare (SkySpectrum.h) holds the same number for the dome, the lit clouds and photo
// mode's lamps (photo::cityLampShares); sky_spectra.py and sensor_gate.py read it from here, so the two drifting apart
// fails sensor_gate.py row 7f. 1 = the styles' own share. 0.8 is about halfway back from 20078bc2's colours toward
// the pre-0e98dfb2 ones (terrain.md "City lamp colours"); 0.75 fails row 7h.
const float kCityLedShare = 0.8;
// The lamps' luminances (Rec. 709), and the shares of the light at a style LED share l (warm share of the LEDs wS):
// sodium, warm LED, cool LED, halide (photo::cityLampShares).
const vec4 kLampLum = vec4(dot(kLampSodium, vec3(0.2126, 0.7152, 0.0722)), dot(kLampLedW, vec3(0.2126, 0.7152, 0.0722)),
                           dot(kLampLedC, vec3(0.2126, 0.7152, 0.0722)), dot(kLampHalide, vec3(0.2126, 0.7152, 0.0722)));
vec4 cityLampShares(float l, float wS) {
    l *= kCityLedShare;
    return vec4(1.0 - l, l * wS, l * (0.85 - wS), l * 0.15);
}
// What keeps a place's mean lamp luminance (lamps of luminance lum) where the styles' own share put it: the blend moves
// the colour, not the brightness (sodium is the dimmest lamp).
float cityLedHold(float l, float wS, vec4 lum) {
    return dot(vec4(1.0 - l, l * wS, l * (0.85 - wS), l * 0.15), lum) / max(dot(cityLampShares(l, wS), lum), 1e-4);
}
#endif
