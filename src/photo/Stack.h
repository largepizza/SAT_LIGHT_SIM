#pragma once
// Combining registered frames (plan 3.7): mean, kappa-sigma clip, and a live running stack. No Vulkan.
//
// Frames are float images of the same size in LINEAR units with the bias removed (electrons, or ADU above bias),
// already registered: registration is exact from the WCS and is the caller's job. A multi-plane frame is stacked by
// passing count = planes * width * height.
//
// THE REJECTED-LIGHT MAP is the sum, over the samples a clip threw out, of (sample - the pixel's stacked value):
// the light the clip removed, in frame units summed over frames. It is the satellites' cost in the stack. For the
// batch clip the identity   sum over frames of the pixel = N * stacked + rejected   holds exactly (in double).
#include <cstddef>
#include <cstdint>
#include <vector>

namespace photo
{

// Plain average. `frames` is n pointers to count floats each.
void stackMean(const float *const *frames, int n, size_t count, float *outMean, int threads = 1);

struct SigmaClipParams
{
    double kappaLow = 3.0;       // reject below centre - kappaLow * sigma
    double kappaHigh = 3.0;      // reject above centre + kappaHigh * sigma
    int iterations = 3;          // passes; each recomputes centre and sigma from the survivors and re-tests EVERY
                                 // sample, so a sample a noisy first pass threw out can come back
    bool robustFirstPass = true; // pass 1 uses median and 1.4826 * MAD, so two streaks in twenty frames cannot hide
                                 // behind the sigma they inflate; later passes use the survivors' mean and std dev
    int minKeep = 3;             // a pass that would leave fewer samples than this is not applied
    int threads = 1;
};

// outRejected (the rejected-light map) and outKept (survivors per pixel) may be null.
void stackSigmaClip(const float *const *frames, int n, size_t count, const SigmaClipParams &params, float *outMean,
                    float *outRejected = nullptr, uint16_t *outKept = nullptr);

struct LiveStackParams
{
    double kappaLow = 3.0;
    double kappaHigh = 3.0;
    int warmupFrames = 5; // a pixel's running variance is trusted once it holds this many samples
    // The running variance of n samples is itself uncertain: scale kappa to the Student-t quantile with n - 1
    // degrees of freedom (kappa 3 acts as 6.0 at n = 5, 3.4 at n = 20, 3.0 in the limit). Without it a 3 sigma live
    // clip throws out about 4% of clean samples at n = 5.
    bool smallSampleCorrection = true;
    // Optional noise model, variance = (max(level, 0) * electronsPerUnit + readNoiseE^2) / electronsPerUnit^2 in
    // frame units. With it the clip also works during the warm-up, and afterwards the model is a floor under the
    // running variance (the running estimate from a few frames is noisy and would over-reject).
    bool useNoiseModel = false;
    double electronsPerUnit = 1.0;
    double readNoiseE = 0.0;
};

// The live stack keeps four running images and nothing else (14 bytes a sample): Welford mean and sum of squared
// deviations of the accepted samples, the accepted count, and the rejected light. A new sample is tested against
// the running mean with the prediction variance sigma^2 * (1 + 1/n).
//   - Warm-up without the noise model: every sample is accepted (a streak in the first frames stays in the mean,
//     diluted by 1/n; it cannot be told from the sky yet).
//   - Warm-up with the noise model: a high outlier is rejected; when the new sample is a LOW outlier the running
//     mean is the contaminated one (satellites only add light), so the running mean restarts from the new sample and
//     its excess moves to the rejected map.
class LiveStack
{
public:
    void reset(size_t count, const LiveStackParams &params);
    void add(const float *frame);

    int frames() const { return m_frames; }
    size_t count() const { return m_mean.size(); }
    const std::vector<float> &mean() const { return m_mean; }
    const std::vector<float> &rejected() const { return m_rejected; } // the rejected-light map
    const std::vector<uint16_t> &accepted() const { return m_n; }     // accepted samples per pixel
    void variance(std::vector<float> &out) const;                     // sample variance of the accepted samples
    uint64_t rejectedSamples() const { return m_rejectedSamples; }

private:
    LiveStackParams m_params;
    int m_frames = 0;
    uint64_t m_rejectedSamples = 0;
    std::vector<float> m_mean, m_m2, m_rejected;
    std::vector<uint16_t> m_n;
    std::vector<float> m_kappaScale; // by accepted count
};

} // namespace photo
