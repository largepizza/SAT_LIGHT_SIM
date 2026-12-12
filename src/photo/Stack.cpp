#include "Stack.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <thread>

namespace photo
{

namespace
{

void parallelFor(size_t count, int threads, const std::function<void(size_t, size_t)> &body)
{
    const size_t n = std::min<size_t>(static_cast<size_t>(std::max(threads, 1)), std::max<size_t>(count / 4096, 1));
    if (n <= 1)
    {
        body(0, count);
        return;
    }
    std::vector<std::thread> pool;
    pool.reserve(n);
    for (size_t i = 0; i < n; ++i)
        pool.emplace_back(body, count * i / n, count * (i + 1) / n);
    for (std::thread &t : pool)
        t.join();
}

double medianOf(std::vector<double> &v)
{
    const size_t n = v.size();
    const size_t mid = n / 2;
    std::nth_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(mid), v.end());
    double m = v[mid];
    if ((n & 1) == 0)
        m = 0.5 * (m + *std::max_element(v.begin(), v.begin() + static_cast<std::ptrdiff_t>(mid)));
    return m;
}

} // namespace

void stackMean(const float *const *frames, int n, size_t count, float *outMean, int threads)
{
    if (n <= 0 || !frames || !outMean)
        return;
    parallelFor(count, threads, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i)
        {
            double s = 0.0;
            for (int f = 0; f < n; ++f)
                s += frames[f][i];
            outMean[i] = static_cast<float>(s / n);
        }
    });
}

void stackSigmaClip(const float *const *frames, int n, size_t count, const SigmaClipParams &params, float *outMean,
                    float *outRejected, uint16_t *outKept)
{
    if (n <= 0 || !frames || !outMean)
        return;
    const int minKeep = std::max(params.minKeep, 1);
    parallelFor(count, params.threads, [&](size_t begin, size_t end) {
        std::vector<double> vals(static_cast<size_t>(n)), work;
        std::vector<uint8_t> keep(static_cast<size_t>(n));
        work.reserve(static_cast<size_t>(n));
        for (size_t i = begin; i < end; ++i)
        {
            double total = 0.0;
            for (int f = 0; f < n; ++f)
            {
                vals[f] = frames[f][i];
                total += vals[f];
                keep[f] = 1;
            }
            int kept = n;
            double keptSum = total;
            for (int it = 0; it < params.iterations && kept >= 2; ++it)
            {
                double centre = 0.0, sigma = 0.0;
                bool robust = it == 0 && params.robustFirstPass;
                if (robust)
                {
                    work.clear();
                    for (int f = 0; f < n; ++f)
                        if (keep[f])
                            work.push_back(vals[f]);
                    centre = medianOf(work);
                    for (double &w : work)
                        w = std::fabs(w - centre);
                    sigma = 1.4826 * medianOf(work);
                    if (!(sigma > 0.0))
                        robust = false; // more than half the samples are equal: fall back to the standard deviation
                }
                if (!robust)
                {
                    centre = keptSum / kept;
                    double ss = 0.0;
                    for (int f = 0; f < n; ++f)
                        if (keep[f])
                            ss += (vals[f] - centre) * (vals[f] - centre);
                    sigma = std::sqrt(ss / (kept - 1));
                }
                if (!(sigma > 0.0))
                    break;
                // Every sample is tested again, the rejected ones too: the MAD of twenty samples is a noisy sigma and
                // over-rejects, and the survivors' standard deviation lets those samples back in. A streak stays out.
                const double lo = centre - params.kappaLow * sigma, hi = centre + params.kappaHigh * sigma;
                int inside = 0;
                bool changed = false;
                for (int f = 0; f < n; ++f)
                {
                    const bool in = vals[f] >= lo && vals[f] <= hi;
                    inside += in;
                    changed = changed || in != (keep[f] != 0);
                }
                if (!changed || inside < minKeep)
                    break;
                // Re-sum the survivors (subtracting a bright streak from the running sum would lose low bits).
                kept = inside;
                keptSum = 0.0;
                for (int f = 0; f < n; ++f)
                {
                    keep[f] = (vals[f] >= lo && vals[f] <= hi) ? 1 : 0;
                    if (keep[f])
                        keptSum += vals[f];
                }
            }
            const double mean = keptSum / kept;
            outMean[i] = static_cast<float>(mean);
            if (outRejected)
                outRejected[i] = static_cast<float>(total - keptSum - (n - kept) * mean);
            if (outKept)
                outKept[i] = static_cast<uint16_t>(std::min(kept, 65535));
        }
    });
}

// ---- LiveStack ----

void LiveStack::reset(size_t count, const LiveStackParams &params)
{
    m_params = params;
    m_frames = 0;
    m_rejectedSamples = 0;
    m_mean.assign(count, 0.0f);
    m_m2.assign(count, 0.0f);
    m_rejected.assign(count, 0.0f);
    m_n.assign(count, 0);
    // kappa(n) / kappa: the Cornish-Fisher expansion of the t quantile around the normal one, for the mean kappa.
    m_kappaScale.assign(1024, 1.0f);
    const double z = 0.5 * (params.kappaLow + params.kappaHigh);
    if (params.smallSampleCorrection && z > 0.0)
        for (size_t n = 2; n < m_kappaScale.size(); ++n)
        {
            const double nu = static_cast<double>(n - 1);
            const double t = z + (z * z * z + z) / (4.0 * nu) +
                             (5.0 * z * z * z * z * z + 16.0 * z * z * z + 3.0 * z) / (96.0 * nu * nu);
            m_kappaScale[n] = static_cast<float>(t / z);
        }
}

void LiveStack::add(const float *frame)
{
    if (!frame)
        return;
    const size_t count = m_mean.size();
    const double g = m_params.electronsPerUnit > 0.0 ? m_params.electronsPerUnit : 1.0;
    const double read2 = m_params.readNoiseE * m_params.readNoiseE;
    const bool model = m_params.useNoiseModel;
    const int warmup = std::max(m_params.warmupFrames, 2);
    uint64_t rejectedNow = 0;

    for (size_t i = 0; i < count; ++i)
    {
        const double x = frame[i];
        const int n = m_n[i];
        double mean = m_mean[i];
        if (n > 0)
        {
            const double d = x - mean;
            const bool warm = n >= warmup;
            double var = -1.0; // negative: no test
            if (model)
            {
                // The model at the lower of the two levels: the one that is not carrying a streak.
                const double level = std::max(std::min(mean, x), 0.0);
                var = (level * g + read2) / (g * g);
            }
            double kLo = m_params.kappaLow, kHi = m_params.kappaHigh;
            if (warm)
            {
                const double runVar = static_cast<double>(m_m2[i]) / (n - 1);
                if (runVar >= var)
                {
                    // The running variance decides: widen kappa to the Student-t quantile of its n - 1 degrees of
                    // freedom, so few frames do not mean many false rejections.
                    var = runVar;
                    const size_t slot = std::min<size_t>(static_cast<size_t>(n), m_kappaScale.size() - 1);
                    kLo *= m_kappaScale[slot];
                    kHi *= m_kappaScale[slot];
                }
            }
            if (var > 0.0)
            {
                const double sigma = std::sqrt(var * (1.0 + 1.0 / n));
                if (d > kHi * sigma)
                {
                    m_rejected[i] += static_cast<float>(d);
                    ++rejectedNow;
                    continue;
                }
                if (-d > kLo * sigma)
                {
                    if (warm)
                    {
                        m_rejected[i] += static_cast<float>(d);
                        ++rejectedNow;
                        continue;
                    }
                    // Warm-up, low outlier: what is in the running mean was the bright one. Restart from x.
                    m_rejected[i] += static_cast<float>(-d * n);
                    rejectedNow += static_cast<uint64_t>(n);
                    m_mean[i] = static_cast<float>(x);
                    m_m2[i] = 0.0f;
                    m_n[i] = 1;
                    continue;
                }
            }
        }
        if (n >= 65535)
            continue; // the count image is 16-bit: a pixel stops learning after 65535 accepted samples
        // Welford.
        const double d0 = x - mean;
        mean += d0 / (n + 1);
        m_mean[i] = static_cast<float>(mean);
        m_m2[i] += static_cast<float>(d0 * (x - mean));
        m_n[i] = static_cast<uint16_t>(n + 1);
    }
    m_rejectedSamples += rejectedNow;
    ++m_frames;
}

void LiveStack::variance(std::vector<float> &out) const
{
    out.resize(m_mean.size());
    for (size_t i = 0; i < out.size(); ++i)
        out[i] = m_n[i] > 1 ? m_m2[i] / static_cast<float>(m_n[i] - 1) : 0.0f;
}

} // namespace photo
