#pragma once
// The sensor: a float image of MEAN photoelectrons becomes a raw frame in ADU (plan 3.7). No Vulkan.
//
// Per pixel, in this order:
//   mean  = max(signal, 0) + (sky + dark + hot-pixel rate) * t                      [e-]
//   e     = Poisson(mean)                 exact below `gaussianThreshold`, round(mean + sqrt(mean) * N(0,1)) above
//   e    += N(0, readNoise)
//   e     = min(e, fullWell)
//   ADU   = clamp(round(bias + e / gain), 0, 2^bitDepth - 1)
// so the noise variance of an unsaturated pixel is mean + readNoise^2 electrons^2 (plus 1/12 ADU^2 of quantisation).
//
// DETERMINISM. Every row draws from its own xoshiro256** stream keyed by (seed, frame index, plane, row), so a frame
// does not depend on the thread count or on which rows ran first, and frame k can be made without frames 0..k-1.
// No <random> distribution is used (their output differs between standard libraries). The hot-pixel map is a hash of
// (hotPixelSeed, x, y): the same pixels in every frame, as on a real sensor.
#include <cstdint>
#include <vector>

namespace photo
{

struct SensorParams
{
    int width = 0;
    int height = 0;
    int bands = 1;                    // input planes: 1 (mono) or 3 (R, G, B)
    double exposureS = 1.0;           // t
    double skyEPerS[3] = {0, 0, 0};   // uniform sky added to the signal, e-/px/s per band (0 if the signal has it)
    double darkEPerS = 0.0;           // dark current, e-/px/s
    double readNoiseE = 0.0;          // RMS, e-
    double fullWellE = 65535.0;       // e-
    double gainEPerAdu = 1.0;         // e- per ADU
    double biasAdu = 0.0;             // offset added after the gain
    int bitDepth = 16;                // 1..16
    bool bayerRggb = false;           // bands == 3 only: one plane out, R G / G B from the TOP-left pixel
    double hotPixelFraction = 0.0;    // share of pixels that are hot
    double hotPixelEPerS = 0.0;       // mean extra dark rate of a hot pixel (exponentially distributed), e-/s
    uint64_t hotPixelSeed = 1;        // the sensor's identity: fixed across frames
    uint64_t seed = 1;                // the noise seed of the sequence
    bool shotNoise = true;            // false: e = mean exactly (noise-free preview, exact ADU checks)
    bool readNoise = true;            // false: no read noise
    double gaussianThreshold = 1000.0; // Poisson means at or above this use the Gaussian approximation
    int threads = 1;                  // worker threads; the result is identical for any value
};

struct RawFrame
{
    int width = 0;
    int height = 0;
    int planes = 1;            // 1 for mono and Bayer, 3 for three full planes
    int bitDepth = 16;
    std::vector<uint16_t> adu; // planar, top-down, the layout FitsImageView takes
    uint64_t saturated = 0;    // samples clipped at the full well or at the ADC ceiling
};

// meanElectrons: bands * width * height floats, planar, top-down. Returns false on bad parameters.
bool simulateFrame(const SensorParams &p, const float *meanElectrons, uint64_t frameIndex, RawFrame &out);

// The deterministic tail of the chain, exposed for callers and tests: electrons -> ADU with the full-well clip.
uint16_t electronsToAdu(const SensorParams &p, double electrons);
// ADU -> electrons above bias (the calibration a stack applies before combining).
inline double aduToElectrons(const SensorParams &p, double adu) { return (adu - p.biasAdu) * p.gainEPerAdu; }
// Extra dark rate of pixel (x, y) from the hot-pixel map, e-/s (0 for a normal pixel). y is top-down.
double hotPixelRate(const SensorParams &p, int x, int y);
// BAYERPAT as seen in the written FITS file (rows bottom-up): "GBRG" for an even height, "RGGB" for an odd one.
const char *bayerPatternBottomUp(int height);

// The PRNG behind the sensor, public so other photo code can share one generator and stay reproducible.
struct Rng
{
    uint64_t s[4];
    double spare = 0.0;
    bool hasSpare = false;

    explicit Rng(uint64_t seed, uint64_t a = 0, uint64_t b = 0, uint64_t c = 0);
    uint64_t next();              // xoshiro256**
    double uniform();             // [0, 1), 53 bits
    double normal();              // N(0, 1), Marsaglia polar
    double poisson(double mean, double gaussianThreshold = 1000.0); // an integer-valued double, >= 0
};

} // namespace photo
