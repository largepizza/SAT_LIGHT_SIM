// The eye's street-lamp colours (2026-12-13; terrain.md "City lamp colours"). One lamp-mix model for the eye's direct
// city light: the ground's lamps (sat_sky.frag cityLampColor / cityLampMean / cityGlitterColor), the far city sprites
// (city_sprites.comp) and the direct upward lighting on cloud bases (cloud.cityLampTint) all take the unscattered
// lamp spectra (photo::cityLampRgb, daylight balanced, no Rayleigh scatter() blue-shift), matching photo mode's own
// direct lamps (SatelliteSimPhotoCity.cpp). The atmospheric skyglow dome (cloud.cityGlowTint) keeps Rayleigh scattering.
//
// Each lamp is photo::cityLampRgb's basis for that lamp alone (its spectrum directly through the colour lens over the
// Sun's: daylight balanced, no scatter()), at the luminance of the hand colour it replaced (luminance held per lamp:
// sodium 0.946, warm LED 0.994, cool LED 0.975, metal halide 1.001). The lamps' shares of a place's light are
// photo::cityLampShares (sodium 1 - led; of the LEDs 0.85 (1 - cool) warm, the rest of 0.85 cool, 0.15 halide).
// Regenerate: python tools/harness/sky_spectra.py --lamps (the same spectra as src/photo/SkySpectrum.cpp).
#ifndef CITY_LAMPS_GLSL
#define CITY_LAMPS_GLSL
const vec3 kLampSodium = vec3(1.307, 0.924, 0.102);   // high-pressure sodium   (direct, unscattered)
// The sodium lamp near the eye (the lamps in rows, 2026-12-27): 2,050 K at the same luminance. The display curve turns an orange toward yellow as it gets brighter
// (skyAgX: from dim to bright this one comes out at 28, 44, 58 degrees of hue, the one above at 45, 51, 60, a lemon), so an amber has to go in redder than it is to come out.
const vec3 kLampAmber  = vec3(2.000, 0.720, 0.060);
const vec3 kLampLedW   = vec3(1.258, 0.948, 0.672);   // warm-white LED, 4000 K (direct, unscattered)
const vec3 kLampLedC   = vec3(1.100, 0.950, 0.848);   // cool-white LED, 5000 K (direct, unscattered)
const vec3 kLampHalide = vec3(1.241, 0.959, 0.712);   // metal halide, ~4200 K  (direct, unscattered)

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
