#include "SensorModel.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <thread>

namespace photo
{

namespace
{

inline uint64_t splitmix64(uint64_t &x)
{
    uint64_t z = (x += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

inline uint64_t mix64(uint64_t v)
{
    uint64_t x = v;
    return splitmix64(x);
}

inline uint64_t rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }

// ln(k!) for the PTRS acceptance test: a table below 10, Stirling's series above (error < 1e-12 there). Written out
// instead of std::lgamma so the value does not depend on the C library.
double logFactorial(double k)
{
    static const double table[10] = {0.0,
                                     0.0,
                                     0.69314718055994530942,
                                     1.79175946922805500081,
                                     3.17805383034794561965,
                                     4.78749174278204599425,
                                     6.57925121201010099506,
                                     8.52516136106541430017,
                                     10.60460290274525022842,
                                     12.80182748008146961121};
    if (k < 10.0)
        return table[static_cast<int>(k)];
    const double x = k + 1.0;
    const double ix = 1.0 / x, ix2 = ix * ix;
    return (x - 0.5) * std::log(x) - x + 0.91893853320467274178 +
           ix * (1.0 / 12.0 - ix2 * (1.0 / 360.0 - ix2 * (1.0 / 1260.0 - ix2 * (1.0 / 1680.0))));
}

// Exact for small means: inversion by sequential search, one uniform per sample.
double poissonInversion(Rng &rng, double mean)
{
    const double u = rng.uniform();
    double p = std::exp(-mean);
    double cdf = p;
    double k = 0.0;
    // The cap only matters for a uniform within rounding of 1.
    while (u > cdf && k < 400.0)
    {
        k += 1.0;
        p *= mean / k;
        cdf += p;
    }
    return k;
}

// Exact for mean >= 10: Hoermann's transformed rejection with squeeze (PTRS, 1993), about 1.1 uniform pairs a sample.
double poissonPtrs(Rng &rng, double mean)
{
    const double slam = std::sqrt(mean);
    const double loglam = std::log(mean);
    const double b = 0.931 + 2.53 * slam;
    const double a = -0.059 + 0.02483 * b;
    const double invalpha = 1.1239 + 1.1328 / (b - 3.4);
    const double vr = 0.9277 - 3.6224 / (b - 2.0);
    for (;;)
    {
        const double U = rng.uniform() - 0.5;
        const double V = rng.uniform();
        const double us = 0.5 - std::fabs(U);
        const double k = std::floor((2.0 * a / us + b) * U + mean + 0.43);
        if (us >= 0.07 && V <= vr)
            return k;
        if (k < 0.0 || (us < 0.013 && V > us))
            continue;
        if (std::log(V) + std::log(invalpha) - std::log(a / (us * us) + b) <= -mean + k * loglam - logFactorial(k))
            return k;
    }
}

struct Chain
{
    double invGain;
    double bias;
    double fullWell;
    double maxAdu;
};

inline uint16_t toAdu(const Chain &c, double e, uint64_t &saturated)
{
    if (e >= c.fullWell)
    {
        e = c.fullWell;
        ++saturated;
    }
    double v = std::floor(c.bias + e * c.invGain + 0.5); // round half up: no dependence on the FP rounding mode
    if (v > c.maxAdu)
    {
        if (e < c.fullWell)
            ++saturated;
        v = c.maxAdu;
    }
    if (!(v > 0.0))
        v = 0.0;
    return static_cast<uint16_t>(v);
}

Chain chainOf(const SensorParams &p)
{
    Chain c;
    c.invGain = 1.0 / p.gainEPerAdu;
    c.bias = p.biasAdu;
    c.fullWell = p.fullWellE;
    c.maxAdu = static_cast<double>((1u << p.bitDepth) - 1u);
    return c;
}

inline double hotRate(uint64_t hotSeed, double fraction, double meanRate, uint64_t pixelIndex)
{
    uint64_t x = hotSeed ^ (pixelIndex * 0xD6E8FEB86659FD93ull);
    const uint64_t h0 = splitmix64(x);
    const double u0 = static_cast<double>(h0 >> 11) * (1.0 / 9007199254740992.0);
    if (u0 >= fraction)
        return 0.0;
    const uint64_t h1 = splitmix64(x);
    const double u1 = (static_cast<double>(h1 >> 11) + 0.5) * (1.0 / 9007199254740992.0);
    return -meanRate * std::log(u1);
}

} // namespace

// ---- Rng ----

Rng::Rng(uint64_t seed, uint64_t a, uint64_t b, uint64_t c)
{
    uint64_t x = seed;
    x = splitmix64(x) ^ (a * 0xA24BAED4963EE407ull);
    x = splitmix64(x) ^ (b * 0x9FB21C651E98DF25ull);
    x = splitmix64(x) ^ (c * 0xC2B2AE3D27D4EB4Full);
    for (uint64_t &v : s)
        v = splitmix64(x);
}

uint64_t Rng::next()
{
    const uint64_t result = rotl(s[1] * 5, 7) * 9;
    const uint64_t t = s[1] << 17;
    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = rotl(s[3], 45);
    return result;
}

double Rng::uniform() { return static_cast<double>(next() >> 11) * (1.0 / 9007199254740992.0); }

double Rng::normal()
{
    if (hasSpare)
    {
        hasSpare = false;
        return spare;
    }
    double u, v, r2;
    do
    {
        u = 2.0 * uniform() - 1.0;
        v = 2.0 * uniform() - 1.0;
        r2 = u * u + v * v;
    } while (r2 >= 1.0 || r2 == 0.0);
    const double f = std::sqrt(-2.0 * std::log(r2) / r2);
    spare = v * f;
    hasSpare = true;
    return u * f;
}

double Rng::poisson(double mean, double gaussianThreshold)
{
    if (!(mean > 0.0))
        return 0.0;
    if (mean >= gaussianThreshold)
    {
        const double k = std::floor(mean + std::sqrt(mean) * normal() + 0.5);
        return k > 0.0 ? k : 0.0;
    }
    return mean < 30.0 ? poissonInversion(*this, mean) : poissonPtrs(*this, mean);
}

// ---- Sensor ----

uint16_t electronsToAdu(const SensorParams &p, double electrons)
{
    uint64_t sat = 0;
    return toAdu(chainOf(p), electrons, sat);
}

double hotPixelRate(const SensorParams &p, int x, int y)
{
    if (!(p.hotPixelFraction > 0.0) || !(p.hotPixelEPerS > 0.0))
        return 0.0;
    return hotRate(p.hotPixelSeed, p.hotPixelFraction, p.hotPixelEPerS,
                   static_cast<uint64_t>(y) * static_cast<uint64_t>(p.width) + static_cast<uint64_t>(x));
}

const char *bayerPatternBottomUp(int height) { return (height % 2) == 0 ? "GBRG" : "RGGB"; }

bool simulateFrame(const SensorParams &p, const float *meanElectrons, uint64_t frameIndex, RawFrame &out)
{
    if (!meanElectrons || p.width <= 0 || p.height <= 0 || (p.bands != 1 && p.bands != 3) || p.bitDepth < 1 ||
        p.bitDepth > 16 || !(p.gainEPerAdu > 0.0) || !(p.exposureS >= 0.0) || (p.bayerRggb && p.bands != 3))
        return false;

    const size_t w = static_cast<size_t>(p.width), h = static_cast<size_t>(p.height);
    const size_t plane = w * h;
    const int outPlanes = (p.bands == 3 && !p.bayerRggb) ? 3 : 1;
    out.width = p.width;
    out.height = p.height;
    out.planes = outPlanes;
    out.bitDepth = p.bitDepth;
    out.adu.assign(plane * static_cast<size_t>(outPlanes), 0);

    const Chain chain = chainOf(p);
    const bool hot = p.hotPixelFraction > 0.0 && p.hotPixelEPerS > 0.0;
    const double t = p.exposureS;
    const double readSigma = (p.readNoise && p.readNoiseE > 0.0) ? p.readNoiseE : 0.0;
    double floorE[3];
    for (int b = 0; b < 3; ++b)
        floorE[b] = (std::max(p.skyEPerS[b], 0.0) + std::max(p.darkEPerS, 0.0)) * t;

    const size_t jobs = h * static_cast<size_t>(outPlanes);
    auto runRows = [&](size_t jobBegin, size_t jobEnd, uint64_t &saturatedOut) {
        uint64_t saturated = 0;
        for (size_t job = jobBegin; job < jobEnd; ++job)
        {
            const size_t op = job / h, y = job % h;
            Rng rng(p.seed, frameIndex, op, y);
            uint16_t *dst = out.adu.data() + op * plane + y * w;
            for (size_t x = 0; x < w; ++x)
            {
                size_t band = op;
                if (p.bayerRggb)
                    band = ((y & 1) == 0) ? ((x & 1) == 0 ? 0 : 1) : ((x & 1) == 0 ? 1 : 2);
                const float sig = meanElectrons[band * plane + y * w + x];
                double mean = (sig > 0.0f ? static_cast<double>(sig) : 0.0) + floorE[band];
                if (hot)
                    mean += hotRate(p.hotPixelSeed, p.hotPixelFraction, p.hotPixelEPerS, y * w + x) * t;
                double e = p.shotNoise ? rng.poisson(mean, p.gaussianThreshold) : mean;
                if (readSigma > 0.0)
                    e += readSigma * rng.normal();
                dst[x] = toAdu(chain, e, saturated);
            }
        }
        saturatedOut = saturated;
    };

    const size_t nThreads = std::min<size_t>(static_cast<size_t>(std::max(p.threads, 1)), jobs);
    std::vector<uint64_t> sat(nThreads, 0);
    if (nThreads <= 1)
        runRows(0, jobs, sat[0]);
    else
    {
        std::vector<std::thread> pool;
        pool.reserve(nThreads);
        for (size_t i = 0; i < nThreads; ++i)
            pool.emplace_back(runRows, jobs * i / nThreads, jobs * (i + 1) / nThreads, std::ref(sat[i]));
        for (std::thread &th : pool)
            th.join();
    }
    out.saturated = 0;
    for (uint64_t s : sat)
        out.saturated += s;
    return true;
}

} // namespace photo
