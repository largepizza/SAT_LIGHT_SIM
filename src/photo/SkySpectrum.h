#pragma once
// The night sky's spectra, term by term, for photo mode's sensor (docs/subsystems/photo-mode.md, "The sky's colour").
// No Vulkan, no app state. tools/harness/sky_spectra.py is its independent twin (the sensor gate's reference).
//
// SatelliteSim::starSkyLum gives the sky's brightness in V only (10^(-0.4 B), B in V mag/arcsec^2). Each of its terms
// has its own spectrum here; a band's factor is 10^(-0.4 (m_band - m_V)) of that spectrum, each magnitude against the
// band's zero-colour reference (Vega for the Vega bands, a flat f_nu for the AB bands g, r), so that
//     electrons in band b = (the term's V level) x Instrument::skyElectronsPerPxSec(0, b) x factor.
// V's factor is exactly 1: the V levels are starSkyLum's, untouched.

#include "photo/Instrument.h"

#include <string>

namespace photo
{

enum SkyTerm : int
{
    kSkyNatural = 0, // zodiacal light + starlight + airglow (continuum, [OI] 557.7 / 630.0 / 636.4, Na D, OH, O2)
    kSkyCity,        // artificial skyglow: the place's lamp mix (sodium, LEDs, metal halide), scattered by the air
    kSkyTwilight,    // sunlight Rayleigh-scattered high up after a grazing path through the ozone (Chappuis) layer
    kSkyMoon,        // moonlight (the Sun's spectrum reddened by the lunar albedo), scattered by the air
    kSkyBeam,        // the Reflect-Orbital beams: sunlight, scattered by the air
    kSkyTermCount
};
const char *skyTermName(int term);

// A place's street-lamp mix, as the eye view's city lights draw it (sat_sky.frag cityLampColor / cityLampMean): led =
// the LED share of the lamps (the rest high-pressure sodium), cool = the cool-white share of the LEDs (of 0.85 of
// them; 0.15 are metal halide). Shares of the light (luminance), not of the lamp count.
struct LampMix
{
    double led = 0.7, cool = 0.3;
    double real = 0.0; // "City lamp colour" (clouds.city_lamp_colour): 0 = kCityLedShare's blend, 1 = the lamps 2040 will have
};
// The 2040 LED share (2026-12-12, issue_20261212_224459, terrain.md "City lamp colours"): every city light's LED share of
// the light is this x the place's (LampMix::led, the regional styles'), the rest high-pressure sodium. The one blend the
// eye's lamps, sprites, dome and lit clouds and photo mode's lamps all take at LampMix::real = 0 (cityLampShares; city_lamps.glsl
// kCityLedShare holds the same number, sky_spectra.py reads it from there). 1 = the styles' own share.
inline constexpr double kCityLedShare = 0.8;
// At LampMix::real = 1: of the lamps the style still has as sodium this share is left, the rest are LEDs (city_lamps.glsl
// kCityOldLamps, cityLedShare); in between, a line.
inline constexpr double kCityOldLamps = 0.2;
// The mix at a place: sat_sky.frag cityStyleWeights' nine regional styles (kCsLamp x: the LED offset, y: the cool
// share) at the regional mean (density 0.5, the per-district noise at its mean 0.5): led = 0.725 + offset.
LampMix lampMixAt(double latDeg, double lonDeg);

// The term's factor in `band` (a BandDef name; bayer = a colour sensor's filter array). Unknown band / no curve: 1.
double skyBandFactor(int term, const std::string &band, bool bayer, const LampMix &mix);
// The same for sunlight above the air (the scene render's white: 1 u is a white diffuser under the Sun).
double solarBandFactor(const std::string &band, bool bayer);
// The eye view's colour of the skyglow of `mix` (sat_sky.frag's city dome, cloud.cityGlowTint): the colour sensor's
// R / G / B (bayer) factors of the city term over the Sun's, i.e. the daylight-balanced colour a colour frame shows,
// scaled to luminance 1 (Rec. 709 weights). The eye's night white is the Sun above the air, as the sensor's balance.
void cityGlowRgb(const LampMix &mix, double rgb[3]);
// One lamp seen DIRECTLY (photo mode's city lights as points, SatelliteSimPhotoCity.cpp): 0 high-pressure sodium, 1 warm
// LED, 2 cool LED, 3 metal halide, in the same daylight-balanced R / G / B as cityGlowRgb (luminance 1) but without the
// air's scatter(): the skyglow is the lamps' light scattered toward the eye, a lamp on the horizon is the lamp.
void cityLampRgb(int lamp, double rgb[3]);
// Mean colour of `mix` seen DIRECTLY (no scatter(), luminance 1): what lights ground streets, far city sprites, and
// cloud bases directly from below (GpuCloudParams::cityLampTint), as opposed to the Rayleigh-scattered skyglow dome.
void cityLampMixRgb(const LampMix &mix, double rgb[3]);
// The four lamps' shares of a mix's light (luminance), in cityLampRgb's order: the weights cityGlowRgb sums.
void cityLampShares(const LampMix &mix, double w[4]);
// The same daylight-balanced colour lens colour (luminance 1) for the other terms: natural, twilight, Moon, beam (the
// city term's mix-free default: lampMixAt's 0.7 / 0.3). Worked out once per term. The eye's night sky takes them
// (cloud.nightSkyTint / moonSkyTint, sky-bodies.md "The eye's night colours").
void skyTermRgb(int term, double rgb[3]);
// A star of colour `bv` as a daylight-balanced colour frame shows it (the stars' and the Milky Way's starlight in photo
// mode): bandMagFromV's R / G / B (R = V - 0.58 (B-V), G = V, B = V + (B-V)), each over the Sun's colour lens factor
// (solarBandFactor), luminance 1.
void starlightRgb(double bv, double rgb[3]);
// The colour lens's daylight balance for a star's band magnitudes: 1 / solarBandFactor per R / G / B (the eye's Milky
// Way, sat_sky.frag kMwBV x cloud.mwStarlightTint).
void starlightBalance(double inv[3]);
// The Gaia starlight photo mode draws as the Milky Way, within 20 deg of the galactic plane (tools/photo/mw_colour.py
// over star_counts.bin: R : G : B 1.21 : 1 : 0.62, as one star B-V 0.97).
constexpr double kMilkyWayStarlightBV = 0.97;

// A colour sensor's daylight white balance: per band 1 / the electrons a Sun-coloured source of V = 0 gives there (the
// band's zero-colour rate x solarBandFactor), so the Sun's colour displays white, as a camera set to daylight.
void daylightBalance(const Instrument &inst, double wb[3]);
// Hue-keeping auto levels of a colour frame (photo-mode.md "The sky's colour"). med = each band's median (the sky), span
// = the white - black the frame's own statistic asks for in each band, wb = daylightBalance. Black is the same fraction
// k of every band's median and the span one span in balanced units (the largest band's), so the sky keeps its colour
// (its brightest balanced band at kColourSkyShow of the span; k >= 0) instead of going to black band by band. Writes
// black, white. A frame with no sky (every median <= 0) keeps black = median, white = black + span.
// neutral = each band's black at its own median (k = 1): the sky goes neutral grey-black, only what differs from it
// keeps a colour (the "neutral sky" display option).
constexpr double kColourSkyShow = 0.015;
void colourLevels(const float med[3], const float span[3], const double wb[3], float black[3], float white[3], bool neutral = false);

} // namespace photo
