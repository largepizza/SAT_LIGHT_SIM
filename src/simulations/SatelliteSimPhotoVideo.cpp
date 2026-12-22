// Photo mode's video export (docs/subsystems/photo-mode.md, "Video"): SatelliteSimPhotoVideo.h is the control surface.
//
//   frame thread   SatelliteSim::photoVideoPoll (photoPoll's place while a run goes): meters once, then starts one
//                  exposure after another, each at its own sim time (the clock is moved to it), and hands every finished
//                  frame to the worker. The target is copied into a host buffer by the frame's own command buffer
//                  (recordPhotoVideo), so nothing waits for the GPU and no truth list is made.
//   worker thread  per exposure: resampled to the video's size in electrons, stacked there (noise-free: a "lighten" stack
//                  of noisy subs climbs with their number), then for a video frame: one exposure's grain, the levels
//                  taken from the first frame and held, the curve, dither, NV12, the encoder.
//
// With source = Eye the pictures are the app's own frames before the UI (recordPreUiCopy), averaged over the shutter, as
// a monochrome or colour camera would film them: everything the app draws is in them (satellite models, debris, flashes).

#include "SatelliteSimPhotoVideo.h"

#include "../FrameCapture.h"
#include "../FrameProfile.h"
#include "../VideoEncoder.h"
#include "SatelliteSimPhoto.h"
#include "SatelliteSimPhotoExport.h"
#include "SatelliteSimPhotoMeter.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>

using namespace satphoto;

namespace
{
using Clock = std::chrono::steady_clock;
double wallS() { return std::chrono::duration<double>(Clock::now().time_since_epoch()).count(); }
int threadsV() { return (int)std::clamp(std::thread::hardware_concurrency(), 2u, 16u) - 1; }

template <class F> void rowsPar(int rows, F &&fn)
{
    const int n = std::clamp(threadsV(), 1, std::max(rows, 1));
    std::vector<std::thread> th;
    for (int t = 1; t < n; ++t)
        th.emplace_back([&fn, rows, n, t] { fn((int)((int64_t)rows * t / n), (int)((int64_t)rows * (t + 1) / n)); });
    fn(0, rows / n);
    for (std::thread &x : th) x.join();
}

double srgbEncV(double l)
{
    l = std::clamp(l, 0.0, 1.0);
    return l < 0.0031308 ? 12.92 * l : 1.055 * std::pow(l, 1.0 / 2.4) - 0.055;
}
double srgbDecV(double e)
{
    e = std::clamp(e, 0.0, 1.0);
    return e < 0.04045 ? e / 12.92 : std::pow((e + 0.055) / 1.055, 2.4);
}
inline uint32_t pcg(uint32_t v)
{
    const uint32_t s = v * 747796405u + 2891336453u;
    const uint32_t w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
    return (w >> 22u) ^ w;
}
// Mean 0, variance 1, bounded at 3 sigma (three uniforms).
inline float unitNoiseV(uint32_t &s)
{
    float u = 0.0f;
    for (int k = 0; k < 3; ++k) s = pcg(s), u += (float)s * (1.0f / 4294967296.0f);
    return (u - 1.5f) * 2.0f;
}

std::string stampV(double tJ2000)
{
    int64_t sec = (int64_t)std::floor(tJ2000 + 946728000.0 + 0.5);
    int64_t day = sec >= 0 ? sec / 86400 : (sec - 86399) / 86400;
    const int64_t in = sec - day * 86400;
    int64_t z = day + 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = (unsigned)(z - era * 146097), yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    const int d = (int)(doy - (153 * mp + 2) / 5 + 1), m = (int)(mp < 10 ? mp + 3 : mp - 9), y = (int)((int64_t)yoe + era * 400) + (m <= 2);
    char b[48];
    std::snprintf(b, sizeof(b), "%04d%02d%02d_%02d%02d%02dZ", y, m, d, (int)(in / 3600), (int)(in / 60 % 60), (int)(in % 60));
    return b;
}

// Source pixels -> the video's, in linear light: a tent one output pixel wide (a source of the same size passes
// unchanged). The source is cut to the output's shape about its centre.
struct Resampler
{
    int sw = 0, sh = 0, w = 0, h = 0;
    double sx = 1.0, sy = 1.0; // source pixels per output pixel
    struct Tap
    {
        int first = 0, n = 0, at = 0;
    };
    std::vector<Tap> tx, ty;
    std::vector<float> wx, wy;
    static void axis(int n, int src, double off, double s, std::vector<Tap> &t, std::vector<float> &w)
    {
        t.resize((size_t)n);
        w.clear();
        const double r = std::max(s, 1.0);
        for (int i = 0; i < n; ++i)
        {
            const double c = off + (i + 0.5) * s;
            const int a = std::clamp((int)std::ceil(c - r - 0.5), 0, src - 1), b = std::clamp((int)std::floor(c + r - 0.5), a, src - 1);
            Tap &p = t[(size_t)i];
            p.first = a, p.at = (int)w.size();
            double sum = 0.0;
            for (int k = a; k <= b; ++k)
            {
                const double v = std::max(0.0, 1.0 - std::abs(k + 0.5 - c) / r);
                w.push_back((float)v);
                sum += v;
            }
            p.n = b - a + 1;
            if (!(sum > 0.0)) w[(size_t)p.at] = 1.0f, sum = 1.0;
            for (int k = 0; k < p.n; ++k) w[(size_t)(p.at + k)] /= (float)sum;
        }
    }
    void setup(int sw_, int sh_, int w_, int h_)
    {
        sw = sw_, sh = sh_, w = w_, h = h_;
        const double s = std::min((double)sw / w, (double)sh / h);
        sx = sy = s;
        axis(w, sw, 0.5 * (sw - s * w), s, tx, wx);
        axis(h, sh, 0.5 * (sh - s * h), s, ty, wy);
    }
    std::vector<float> tmp;
    // row(y, float *dst): the source row y as nb interleaved floats per pixel.
    template <class Row> void run(int nb, Row &&row, std::vector<float> &out)
    {
        tmp.resize((size_t)sh * w * nb);
        out.resize((size_t)h * w * nb);
        const int y0 = ty.front().first, y1 = ty.back().first + ty.back().n;
        rowsPar(y1 - y0, [&](int a, int b) {
            std::vector<float> line((size_t)sw * nb);
            for (int y = y0 + a; y < y0 + b; ++y)
            {
                row(y, line.data());
                float *d = &tmp[(size_t)y * w * nb];
                for (int x = 0; x < w; ++x)
                {
                    const Tap &t = tx[(size_t)x];
                    for (int c = 0; c < nb; ++c)
                    {
                        float v = 0.0f;
                        const float *s = &line[(size_t)t.first * nb + c];
                        for (int k = 0; k < t.n; ++k) v += s[(size_t)k * nb] * wx[(size_t)(t.at + k)];
                        d[(size_t)x * nb + c] = v;
                    }
                }
            }
        });
        rowsPar(h, [&](int a, int b) {
            for (int y = a; y < b; ++y)
            {
                float *d = &out[(size_t)y * w * nb];
                std::fill(d, d + (size_t)w * nb, 0.0f);
                const Tap &t = ty[(size_t)y];
                for (int k = 0; k < t.n; ++k)
                {
                    const float g = wy[(size_t)(t.at + k)];
                    const float *s = &tmp[(size_t)(t.first + k) * w * nb];
                    for (int i = 0; i < w * nb; ++i) d[i] += g * s[i];
                }
            }
        });
    }
};

struct Setup // what the worker needs to know of the sensor (filled on the frame thread before the first job)
{
    PhotoVideoSettings s;
    VideoLevels levels = VideoLevels::Night;
    std::string path;
    int srcW = 0, srcH = 0, bands = 3;
    double wbN[3] = {1, 1, 1};
    double T = 1.0, clipE = 0.0, darkE = 0.0, readE = 0.0;
    double skyE[3] = {0, 0, 0}; // the first exposure's sky, electrons per target pixel (0 = from its picture)
    double beta = 50.0;
    int bin = 1;
    double fNumber = 0.0;
    bool neutral = false;
    DisplayLevels manual;
    photo::Instrument inst;
};

struct Job
{
    int slot = -1;
    int sub = 0;
    bool emit = false, finish = false;
    double skyE[3] = {0, 0, 0};
};

constexpr int kRing = 4;

struct Impl
{
    PhotoVideo api;
    // ── The frame thread's ──
    enum class Phase { Idle, Meter, Run, Drain };
    Phase phase = Phase::Idle;
    bool wantStart = false, wantStop = false;
    Setup u;
    int subs = 0, perFrame = 1, started = 0, grabbed = 0, meterWait = 0, settleWait = -1, clockAhead = -1;
    double settleT = 0.0, aheadT = 0.0;
    uint64_t grabSerial = 0;
    double T0 = 0.0, step = 1.0, wall0 = 0.0, wallRun = 0.0, sceneEvery = 0.0, iso = 0.0;
    glm::dvec3 zEci{0.0}, zEnu{0.0};
    int key[4] = {0, 0, 0, 0};
    std::string note, err;
    struct Saved
    {
        int mode = 0, bin = 1, tracking = 0;
        double winDx = 0, winDy = 0, exposureS = 1, subStepS = 0.5, sceneMaxAgeS = 120, limitFraction = 0.1, gain = 1, az = 0, alt = 0, ra = 0, dec = 0;
        uint32_t cap = 0;
        int settle = 48, expMode = 0;
        bool pointRaDec = false, wantScene = true, viewOn = false, paused = false, live = false;
        int64_t day = 0;
        double sec = 0;
    } sv;
    // The readback ring (sensor): RGBA32F of the target.
    struct Ring
    {
        VkBuffer buf = VK_NULL_HANDLE;
        VmaAllocation mem = VK_NULL_HANDLE;
        const float *map = nullptr;
        uint64_t frame = 0;
        int sub = 0;
        double skyE[3] = {0, 0, 0};
        std::atomic<int> state{0}; // 0 free, 1 on the GPU, 2 the worker's
    } ring[kRing];
    int ringN = 0;
    FrameCapture cap; // (eye)
    bool eyeWant = false, eye = false;
    int eyeNext = 0, eyeWarm = 0;
    // The preview image (what the video holds so far), sRGB.
    VkImage pvImg = VK_NULL_HANDLE;
    VmaAllocation pvMem = VK_NULL_HANDLE;
    VkImageView pvView = VK_NULL_HANDLE;
    VkBuffer pvBuf[VulkanContext::kMaxFramesInFlight] = {};
    VmaAllocation pvBufMem[VulkanContext::kMaxFramesInFlight] = {};
    void *pvMap[VulkanContext::kMaxFramesInFlight] = {};
    VkDescriptorPool pvPool = VK_NULL_HANDLE;
    VkDescriptorSet pvSet = VK_NULL_HANDLE;
    int pvW = 0, pvH = 0;
    bool pvShown = false;

    // ── Shared ──
    std::thread th;
    std::mutex mu;
    std::condition_variable cv;
    std::deque<Job> q;
    bool quit = false;
    std::atomic<bool> closed{false}, failed{false}, cancel{false};
    std::atomic<int> written{0}, processed{0};
    std::string workerErr;       // (mu)
    std::vector<uint8_t> pvPix;  // (mu) RGBA8 sRGB
    int pvPixW = 0, pvPixH = 0;
    uint64_t pvSerial = 0, pvTaken = 0;
    std::vector<float> means;    // (mu) the mean luma of each video frame, 0..255
    double msStack = 0.0, msEncode = 0.0, msDisplay = 0.0;
    DisplayShown shown;          // (mu) the levels in use
    double whiteX = 0.0;         // (mu) night levels: white over the sky
    double skyRef[3] = {0, 0, 0}; // (mu) ... and the sky they were set from, e- per sensor pixel
    std::string encoderName;

    // ── Finished runs ──
    PhotoVideoStatus last;
    nlohmann::json result;
    double msPerSub = 0.0; // the last run's, wall
    double msPerSubPx = 0.0;

    void worker();
};
Impl &impl()
{
    static Impl v;
    return v;
}

// ── The worker ────────────────────────────────────────────────────────────────────────────────────────────────────
struct Maker
{
    Impl &V;
    const Setup &u;
    const int W, H, nb;
    Resampler rs;
    std::vector<float> cur, D, M, enc;
    std::vector<uint8_t> Y, UV;
    std::unique_ptr<VideoEncoder> venc;
    bool haveStack = false, haveLevels = false;
    float bl[3] = {0, 0, 0}, inv[3] = {1, 1, 1};
    std::vector<float> lut;
    static constexpr int kLut = 8192;
    double decay = 1.0;
    int frames = 0, eyeN = 0;
    double whiteX = 0.0, skyRef[3] = {0, 0, 0};
    float dec8[256];

    explicit Maker(Impl &v) : V(v), u(v.u), W(v.u.s.width), H(v.u.s.height), nb(v.u.s.source == VideoSource::Eye ? (v.u.s.mono ? 1 : 3) : v.u.bands)
    {
        rs.setup(u.srcW, u.srcH, W, H);
        if (u.s.tailS > 0.0)
        {
            const double step = u.T + std::max(u.s.gapS, 0.0);
            decay = std::exp(-std::log(50.0) * step / u.s.tailS); // 2 % is left after tailS
        }
        for (int i = 0; i < 256; ++i) dec8[i] = (float)srgbDecV(i / 255.0);
    }

    void fail(const std::string &e)
    {
        std::lock_guard<std::mutex> lk(V.mu);
        if (V.workerErr.empty()) V.workerErr = e;
        V.failed = true;
    }

    double median(int b, const std::vector<float> &im) const
    {
        std::vector<float> s;
        const size_t n = (size_t)W * H, st = std::max<size_t>(1, n / 300000);
        for (size_t i = 0; i < n; i += st) s.push_back(im[i * nb + b]);
        std::nth_element(s.begin(), s.begin() + (ptrdiff_t)(s.size() / 2), s.end());
        return s[s.size() / 2];
    }

    // The levels, once, from the first video frame: a black and a white per band in electrons and one curve.
    void resolveLevels(const double skyE[3])
    {
        haveLevels = true;
        DisplayShown d;
        d.bands = nb, d.clipE = u.clipE, d.beta = u.beta;
        double b0[3] = {0, 0, 0}, w0[3] = {1, 1, 1}, beta = 0.0;
        double sky[3];
        const double cell = (double)u.bin * u.bin; // (a target pixel gathers bin x bin of the sensor's)
        bool given = u.s.skyRefE[0] > 0.0;
        for (int b = 0; b < nb; ++b) given = given && u.s.skyRefE[b] > 0.0;
        for (int b = 0; b < nb; ++b) sky[b] = given ? u.s.skyRefE[b] * cell : (skyE[b] > 0.0 ? skyE[b] : median(b, cur));
        const double unit = u.clipE > 0.0 ? u.clipE : 1.0;
        const double lum[3] = {nb == 3 ? 0.2126 : 1.0, nb == 3 ? 0.7152 : 0.0, nb == 3 ? 0.0722 : 0.0};
        double S = 0.0;
        for (int b = 0; b < nb; ++b) S += lum[b] * sky[b] * u.wbN[b];
        enum { Srgb, Asinh22, AsinhDirect } curve = Srgb;
        double gamma = 1.0;
        if (u.levels == VideoLevels::AsShot)
            for (int b = 0; b < nb; ++b) w0[b] = unit / u.wbN[b] * std::exp2(-u.s.gain);
        else if (u.levels == VideoLevels::Manual)
        {
            const DisplayLevels &L = u.manual;
            for (int b = 0; b < nb; ++b)
            {
                b0[b] = (L.black + L.off[nb == 3 ? b : 0]) * unit / u.wbN[b];
                w0[b] = (std::max(L.white, L.black + 1e-6f) + L.off[nb == 3 ? b : 0]) * unit / u.wbN[b];
            }
            if (!L.asShotCurve) curve = Asinh22, beta = u.beta;
            gamma = std::max((double)L.gamma, 1e-3);
        }
        else if (u.levels == VideoLevels::Auto)
        {
            // PhotoState::autoLevels' rule on the frame.
            float med[3] = {0, 0, 0}, span[3] = {1, 1, 1}, bf[3], wf[3];
            for (int b = 0; b < nb; ++b)
            {
                std::vector<float> s;
                const size_t n = (size_t)W * H, st = std::max<size_t>(1, n / 300000);
                for (size_t i = 0; i < n; i += st) s.push_back(cur[i * nb + b]);
                auto at = [&](double f) {
                    const size_t k = std::min(s.size() - 1, (size_t)(f * (double)s.size()));
                    std::nth_element(s.begin(), s.begin() + (ptrdiff_t)k, s.end());
                    return s[k];
                };
                const float m = at(0.5), p01 = at(0.01), hi = at(0.999);
                med[b] = (m - p01) > 10.0f * std::sqrt(std::max(m, 1.0f)) ? p01 : m;
                span[b] = std::max({4.0f * (hi - med[b]), 200.0f * std::sqrt(std::max(m, 1.0f)), 1e-6f});
            }
            for (int b = 0; b < 3; ++b) bf[b] = med[b], wf[b] = med[b] + span[b];
            if (nb == 3)
            {
                double wb[3];
                photo::daylightBalance(u.inst, wb);
                photo::colourLevels(med, span, wb, bf, wf, u.neutral);
            }
            for (int b = 0; b < nb; ++b) b0[b] = bf[b], w0[b] = bf[b] + (wf[b] - bf[b]) * std::exp2(-u.s.gain);
            curve = Asinh22, beta = u.beta;
        }
        else
        {
            // Night: x = a pixel's balanced electrons in units of the sky's, from the sky at 1. Black at a tenth of the sky, the sky at skyLevel, white at
            // xw, between them an asinh whose softening is solved for the sky's level. xw: where the first frame's brightest
            // thousandth (the satellites' trails, the bright stars) lands at 0.9, so trails keep their shades; or `white`.
            // The unit is the sky itself, or 4 sigma of the grain where the sky is under the noise (a video-rate exposure).
            double noise2 = 0.0;
            for (int b = 0; b < nb; ++b)
                noise2 += lum[b] * u.wbN[b] * u.wbN[b] * (sky[b] + u.darkE + u.readE * u.readE);
            const double U = std::max(S, 4.0 * std::max(u.s.grain, 0.0) * std::sqrt(noise2 / std::max(rs.sx * rs.sy, 1.0)));
            const double xb = 0.1, level = std::clamp(u.s.skyLevel, 0.0, 0.7);
            auto softening = [&](double xw) { // beta: the curve is asinh(beta v) / asinh(beta), v = (x - xb) / (xw - xb)
                double lo = 1e-9, hi = 1e9;
                const double v1 = (1.0 - xb) / (xw - xb);
                for (int i = 0; i < 100; ++i)
                {
                    const double m = std::sqrt(lo * hi);
                    (std::asinh(m * v1) / std::asinh(m) < level ? lo : hi) = m;
                }
                return std::sqrt(lo * hi);
            };
            double xw = u.s.whiteX;
            if (!(xw > 1.5))
            {
                std::vector<float> lv;
                const size_t n = (size_t)W * H;
                lv.reserve(n / 3 + 1);
                for (size_t i = 0; i < n; i += 3)
                {
                    double v = 0.0;
                    for (int b = 0; b < nb; ++b) v += lum[b] * cur[i * nb + b] * u.wbN[b];
                    lv.push_back((float)((v - S) / U + 1.0));
                }
                const size_t k = std::min(lv.size() - 1, (size_t)(0.999 * (double)lv.size()));
                std::nth_element(lv.begin(), lv.begin() + (ptrdiff_t)k, lv.end());
                const double xp = std::clamp((double)lv[k], 20.0, 1e4);
                double lo = xp, hi = 1e7;
                for (int i = 0; i < 60; ++i)
                {
                    const double m = std::sqrt(lo * hi), q = softening(m);
                    (std::asinh(q * (xp - xb) / (m - xb)) / std::asinh(q) > 0.9 ? lo : hi) = m;
                }
                xw = std::sqrt(lo * hi);
            }
            whiteX = xw;
            for (int b = 0; b < nb; ++b) skyRef[b] = sky[b] / cell;
            xw = std::max(xw * std::exp2(-u.s.gain), 1.5);
            beta = softening(xw);
            curve = AsinhDirect;
            for (int b = 0; b < nb; ++b)
            {
                // Neutral: the band's sky brought to the mean by a subtraction (the trails above it keep their colour).
                const double off = u.s.neutralSky && nb == 3 ? sky[b] * u.wbN[b] - S : 0.0;
                b0[b] = (S + (xb - 1.0) * U + off) / u.wbN[b];
                w0[b] = (S + (xw - 1.0) * U + off) / u.wbN[b];
            }
        }
        for (int b = 0; b < nb; ++b)
        {
            bl[b] = (float)b0[b];
            inv[b] = (float)(1.0 / std::max(w0[b] - b0[b], 1e-9));
            d.blackE[b] = (float)b0[b], d.whiteE[b] = (float)w0[b];
        }
        lut.resize((size_t)kLut + 2);
        const double nrm = beta > 0.0 ? std::asinh(beta) : 1.0;
        for (int i = 0; i <= kLut + 1; ++i)
        {
            const double r = std::min((double)i / kLut, 1.0), v = r * r * r; // (the table is dense near black)
            double e = curve == Srgb ? srgbEncV(v) : std::asinh(beta * v) / nrm;
            if (curve == Asinh22) e = srgbEncV(std::pow(e, 2.2));
            if (gamma != 1.0) e = std::pow(e, 1.0 / gamma);
            lut[(size_t)i] = (float)(255.0 * e);
        }
        std::lock_guard<std::mutex> lk(V.mu);
        V.shown = d;
        V.whiteX = whiteX;
        for (int b = 0; b < 3; ++b) V.skyRef[b] = skyRef[b];
    }
    float curveOf(float v) const
    {
        const float r = std::cbrt(std::clamp(v, 0.0f, 1.0f)) * (float)kLut;
        const int i = (int)r;
        return lut[(size_t)i] + (lut[(size_t)i + 1] - lut[(size_t)i]) * (r - (float)i);
    }

    void writeFrame(const std::vector<float> &im)
    {
        const auto t0 = Clock::now();
        if (!venc)
        {
            VideoEncoderConfig c;
            c.path = u.path;
            c.width = W, c.height = H;
            c.fps = u.s.fps;
            c.backend = u.s.backend;
            c.bitrateKbps = u.s.bitrateKbps > 0 ? u.s.bitrateKbps
                                                : (int)std::clamp(0.5 * W * H * u.s.fps / 1000.0, 6000.0, 120000.0);
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::path(u.path).parent_path(), ec);
            std::string e;
            venc = openVideoEncoder(c, e);
            if (!venc) return fail("the encoder did not open: " + e);
            std::lock_guard<std::mutex> lk(V.mu);
            V.encoderName = venc->name();
        }
        Y.resize((size_t)W * H);
        UV.resize((size_t)W * H / 2);
        const float grain = (float)std::max(u.s.grain, 0.0);
        const bool eye = u.s.source == VideoSource::Eye;
        // A video pixel gathers sx x sy target pixels: their noise averages.
        const float area = (float)std::max(rs.sx * rs.sy, 1.0), g = grain / std::sqrt(area);
        const float floorVar = (float)(u.darkE + u.readE * u.readE);
        const uint32_t seed = pcg((uint32_t)u.s.seed * 7919u + (uint32_t)frames * 104729u + 1u);
        const int pk = std::max(1, (W + 1279) / 1280), pw = W / pk, ph = H / pk;
        std::vector<uint8_t> pv((size_t)pw * ph * 4, 255);
        std::vector<double> rowMean((size_t)H, 0.0);
        rowsPar(H / 2, [&](int a, int b) {
            std::vector<float> rgb((size_t)W * 2 * 3);
            for (int hy = a; hy < b; ++hy)
            {
                for (int j = 0; j < 2; ++j)
                {
                    const int y = hy * 2 + j;
                    const float *e = &im[(size_t)y * W * nb];
                    uint32_t rs1 = pcg(seed + (uint32_t)y * 6151u);
                    float *o = &rgb[(size_t)j * W * 3];
                    for (int x = 0; x < W; ++x)
                    {
                        for (int c = 0; c < nb; ++c)
                        {
                            float v = e[(size_t)x * nb + c];
                            if (g > 0.0f) v += g * std::sqrt(std::max(v, 0.0f) + floorVar) * unitNoiseV(rs1);
                            o[x * 3 + c] = curveOf((v - bl[c]) * inv[c]);
                        }
                        if (nb == 1) o[x * 3 + 1] = o[x * 3 + 2] = o[x * 3];
                    }
                    // BT.709 limited range, with a dither of one step so a smooth sky does not band.
                    uint8_t *yy = &Y[(size_t)y * W];
                    double sum = 0.0;
                    for (int x = 0; x < W; ++x)
                    {
                        const float l = 0.2126f * o[x * 3] + 0.7152f * o[x * 3 + 1] + 0.0722f * o[x * 3 + 2];
                        sum += l;
                        rs1 = pcg(rs1);
                        const float dith = (float)rs1 * (1.0f / 4294967296.0f);
                        yy[x] = (uint8_t)std::clamp(16.0f + l * (219.0f / 255.0f) + dith, 16.0f, 235.99f);
                    }
                    rowMean[(size_t)y] = sum / W;
                    if (y % pk == 0 && y / pk < ph)
                        for (int x = 0; x < pw; ++x)
                            for (int c = 0; c < 3; ++c) pv[((size_t)(y / pk) * pw + x) * 4 + c] = (uint8_t)std::clamp(o[(size_t)x * pk * 3 + c] + 0.5f, 0.0f, 255.0f);
                }
                uint8_t *cc = &UV[(size_t)hy * W];
                for (int x = 0; x < W; x += 2)
                {
                    float r = 0.0f, gg = 0.0f, bb = 0.0f;
                    for (int j = 0; j < 2; ++j)
                        for (int i = 0; i < 2; ++i)
                        {
                            const float *o = &rgb[((size_t)j * W + x + i) * 3];
                            r += 0.25f * o[0], gg += 0.25f * o[1], bb += 0.25f * o[2];
                        }
                    const float l = 0.2126f * r + 0.7152f * gg + 0.0722f * bb;
                    cc[x] = (uint8_t)std::clamp(128.5f + (bb - l) * (224.0f / 255.0f / 1.8556f), 16.0f, 240.0f);
                    cc[x + 1] = (uint8_t)std::clamp(128.5f + (r - l) * (224.0f / 255.0f / 1.5748f), 16.0f, 240.0f);
                }
            }
        });
        (void)eye;
        V.msDisplay += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        const auto t1 = Clock::now();
        if (!venc->write(Y.data(), UV.data(), frames)) return fail("the encoder: " + venc->error());
        ++frames;
        V.msEncode += std::chrono::duration<double, std::milli>(Clock::now() - t1).count();
        double m = 0.0;
        for (const double v : rowMean) m += v;
        std::lock_guard<std::mutex> lk(V.mu);
        V.means.push_back((float)(m / H));
        V.pvPix.swap(pv);
        V.pvPixW = pw, V.pvPixH = ph;
        ++V.pvSerial;
        V.written = frames;
    }

    void sub(const float *rgba, const Job &j)
    {
        const auto t0 = Clock::now();
        const int n = nb;
        rs.run(nb, [&](int y, float *d) {
            const float *s = rgba + (size_t)y * u.srcW * 4;
            for (int x = 0; x < u.srcW; ++x)
                for (int c = 0; c < n; ++c)
                {
                    const float v = s[(size_t)x * 4 + c];
                    d[(size_t)x * n + c] = std::isfinite(v) ? std::max(v, 0.0f) : 0.0f;
                }
        }, cur);
        if (!haveLevels) resolveLevels(j.skyE);
        const std::vector<float> *show = &cur;
        if (u.s.mode == VideoMode::Trails)
        {
            const size_t len = cur.size();
            const float d = (float)decay;
            if (!haveStack)
            {
                D = cur;
                if (u.s.add) M = cur, D.assign(len, 0.0f);
                haveStack = true;
            }
            else if (!u.s.add)
                // Lighten, the light above this exposure's own fading: with d = 1 the brighter of the two.
                rowsPar(H, [&](int a, int b) {
                    for (size_t i = (size_t)a * W * n; i < (size_t)b * W * n; ++i) D[i] = cur[i] + std::max(D[i] - cur[i], 0.0f) * d;
                });
            else
                // Add: what each exposure has over the darkest one seen there, on top of it.
                rowsPar(H, [&](int a, int b) {
                    for (size_t i = (size_t)a * W * n; i < (size_t)b * W * n; ++i)
                    {
                        M[i] = std::min(M[i], cur[i]);
                        D[i] = D[i] * d + (cur[i] - M[i]);
                    }
                });
            if (u.s.add && j.emit)
            {
                enc.resize(len);
                rowsPar(H, [&](int a, int b) {
                    for (size_t i = (size_t)a * W * n; i < (size_t)b * W * n; ++i) enc[i] = M[i] + D[i];
                });
                show = &enc;
            }
            else
                show = &D;
        }
        V.msStack += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        if (j.emit) writeFrame(*show);
    }

    // One of the app's frames: decoded to linear light, summed over the shutter.
    void eyeSample(const uint8_t *px, bool bgra, const Job &j)
    {
        const auto t0 = Clock::now();
        const int ri = bgra ? 2 : 0, bi = bgra ? 0 : 2, n = nb;
        rs.run(nb, [&](int y, float *d) {
            const uint8_t *s = px + (size_t)y * u.srcW * 4;
            for (int x = 0; x < u.srcW; ++x, s += 4)
            {
                const float r = dec8[s[ri]], g = dec8[s[1]], b = dec8[s[bi]];
                if (n == 1) d[x] = 0.2126f * r + 0.7152f * g + 0.0722f * b;
                else d[x * 3] = r, d[x * 3 + 1] = g, d[x * 3 + 2] = b;
            }
        }, cur);
        if (eyeN++ == 0) D = cur;
        else
            rowsPar(H, [&](int a, int b) {
                for (size_t i = (size_t)a * W * n; i < (size_t)b * W * n; ++i) D[i] += cur[i];
            });
        if (j.emit)
        {
            // As electrons: white = clipE (what the grain is judged against), the exposure's gain on top.
            const float k = (float)(u.clipE * std::exp2(u.s.eyeGain) / std::max(eyeN, 1));
            rowsPar(H, [&](int a, int b) {
                for (size_t i = (size_t)a * W * n; i < (size_t)b * W * n; ++i) D[i] *= k;
            });
            eyeN = 0;
            if (!haveLevels) resolveLevels(j.skyE);
        }
        V.msStack += std::chrono::duration<double, std::milli>(Clock::now() - t0).count();
        if (j.emit) writeFrame(D);
    }
};

void Impl::worker()
{
    Maker m(*this);
    for (;;)
    {
        Job j;
        {
            std::unique_lock<std::mutex> lk(mu);
            cv.wait(lk, [&] { return quit || !q.empty(); });
            if (q.empty()) break;
            j = q.front();
            q.pop_front();
        }
        if (j.finish) break;
        const bool skip = failed || cancel;
        try
        {
            if (eye)
            {
                if (!skip) m.eyeSample(cap.slot(j.slot).map, cap.bgra(), j);
                cap.release(j.slot);
            }
            else
            {
                if (!skip) m.sub(ring[j.slot].map, j);
                ring[j.slot].state = 0;
            }
        }
        catch (const std::exception &e)
        {
            m.fail(e.what());
            if (eye) cap.release(j.slot);
            else ring[j.slot].state = 0;
        }
        ++processed;
    }
    if (m.venc && !m.venc->close()) m.fail("closing the file: " + m.venc->error());
    m.venc.reset();
    if (cancel)
    {
        std::error_code ec;
        std::filesystem::remove(std::filesystem::path(u.path), ec);
    }
    closed = true;
}

void freeRing(Impl &V, VkDevice dev)
{
    for (Impl::Ring &r : V.ring)
    {
        if (r.map) vmaUnmapMem(dev, r.mem);
        if (r.buf) vkDestroyBuffer(dev, r.buf, nullptr);
        if (r.mem) vmaFreeMem(dev, r.mem, nullptr);
        r.buf = VK_NULL_HANDLE, r.mem = VK_NULL_HANDLE, r.map = nullptr, r.state = 0;
    }
    V.ringN = 0;
}

void freePreview(Impl &V, VkDevice dev)
{
    for (uint32_t i = 0; i < VulkanContext::kMaxFramesInFlight; ++i)
    {
        if (V.pvMap[i]) vmaUnmapMem(dev, V.pvBufMem[i]);
        if (V.pvBuf[i]) vkDestroyBuffer(dev, V.pvBuf[i], nullptr);
        if (V.pvBufMem[i]) vmaFreeMem(dev, V.pvBufMem[i], nullptr);
        V.pvBuf[i] = VK_NULL_HANDLE, V.pvBufMem[i] = VK_NULL_HANDLE, V.pvMap[i] = nullptr;
    }
    if (V.pvView) vkDestroyImageView(dev, V.pvView, nullptr);
    if (V.pvImg) vkDestroyImage(dev, V.pvImg, nullptr);
    if (V.pvMem) vmaFreeMem(dev, V.pvMem, nullptr);
    if (V.pvPool) vkDestroyDescriptorPool(dev, V.pvPool, nullptr);
    V.pvView = VK_NULL_HANDLE, V.pvImg = VK_NULL_HANDLE, V.pvMem = VK_NULL_HANDLE, V.pvPool = VK_NULL_HANDLE, V.pvSet = VK_NULL_HANDLE;
    V.pvW = V.pvH = 0;
    V.pvShown = false;
}
} // namespace

// ── The control surface ───────────────────────────────────────────────────────────────────────────────────────────
PhotoVideo &satphoto::photoVideo() { return impl().api; }
const char *satphoto::videoModeName(VideoMode m) { return m == VideoMode::Trails ? "trails" : m == VideoMode::Lapse ? "lapse" : "realtime"; }
const char *satphoto::videoLevelsName(VideoLevels l)
{
    static const char *n[4] = {"night", "asshot", "auto", "manual"};
    return n[std::clamp((int)l, 0, 3)];
}

void PhotoVideo::start()
{
    if (busy()) return;
    impl().wantStart = true;
    impl().wantStop = false;
}
void PhotoVideo::stop()
{
    Impl &V = impl();
    if (V.phase == Impl::Phase::Idle) V.wantStart = false;
    else V.wantStop = true;
}
bool PhotoVideo::busy() const { return impl().wantStart || impl().phase != Impl::Phase::Idle; }
nlohmann::json PhotoVideo::lastResult() const { return impl().result; }

double PhotoVideo::frameStepS(const PhotoVideoSettings &s)
{
    if (s.mode == VideoMode::Realtime) return s.speed / std::max(s.fps, 1.0);
    const double sub = s.exposureS + std::max(s.gapS, 0.0);
    return s.mode == VideoMode::Trails ? sub * std::max(s.subsPerFrame, 1) : sub;
}

double PhotoVideo::estimateS(const PhotoVideoSettings &s) const
{
    const Impl &V = impl();
    const double subs = (double)s.frames * (s.source == VideoSource::Eye ? std::max(s.samples, 1)
                                                                         : (s.mode == VideoMode::Trails ? std::max(s.subsPerFrame, 1) : 1));
    if (s.source == VideoSource::Eye) return subs * 0.025 + 1.0;
    double ms = V.msPerSub > 0.0 ? V.msPerSub : 250.0;
    if (V.msPerSub > 0.0 && V.last.width > 0) ms *= std::pow((double)s.width * s.height / ((double)V.last.width * V.last.height), 0.7);
    // A render of the scene per frame is about a second.
    const bool every = s.mode != VideoMode::Trails && s.sceneEveryS <= 0.0 && s.mode == VideoMode::Lapse;
    if (every && V.last.phase != "lapse") ms = std::max(ms, 1500.0);
    return subs * ms / 1000.0 + 2.0;
}

PhotoVideoStatus PhotoVideo::status() const
{
    Impl &V = impl();
    PhotoVideoStatus s = V.last;
    s.phase.clear();
    s.active = busy();
    if (!s.active) return s;
    s.finished = false;
    s.error.clear();
    s.note.clear();
    if (V.phase == Impl::Phase::Idle)
    {
        s.phase = "metering";
        return s;
    }
    s.stopping = V.wantStop;
    s.phase = V.phase == Impl::Phase::Meter ? "metering" : V.phase == Impl::Phase::Run ? "exposing" : "writing";
    s.frames = V.u.s.frames;
    s.framesWritten = V.written;
    s.subs = V.subs;
    s.subsDone = V.processed;
    s.elapsedS = wallS() - V.wall0;
    s.path = V.u.path;
    s.width = V.u.s.width, s.height = V.u.s.height;
    s.fps = V.u.s.fps, s.videoS = s.framesWritten / std::max(s.fps, 1.0);
    s.iso = V.iso, s.exposureS = V.u.T;
    const double run = V.wallRun > 0.0 ? wallS() - V.wallRun : 0.0;
    if (s.subsDone > 0)
    {
        s.msPerFrame = 1000.0 * run / std::max(s.framesWritten, 1);
        s.etaS = run / s.subsDone * (s.subs - s.subsDone);
    }
    return s;
}

void PhotoVideo::fromJson(const nlohmann::json &j, PhotoVideoSettings &s)
{
    if (!j.is_object()) return;
    auto num = [&](const char *k, double lo, double hi, double &v) {
        if (j.contains(k) && j[k].is_number()) v = std::clamp(j[k].get<double>(), lo, hi);
    };
    auto integer = [&](const char *k, int lo, int hi, int &v) {
        if (j.contains(k) && j[k].is_number()) v = std::clamp((int)std::lround(std::clamp(j[k].get<double>(), -2.0e9, 2.0e9)), lo, hi);
    };
    auto flag = [&](const char *k, bool &v) {
        if (j.contains(k) && j[k].is_boolean()) v = j[k].get<bool>();
        else if (j.contains(k) && j[k].is_number()) v = j[k].get<double>() != 0.0;
    };
    auto str = [&](const char *k) { return j.contains(k) && j[k].is_string() ? lowerP(j[k].get<std::string>()) : std::string(); };
    const std::string m = str("mode"), l = str("levels"), src = str("source"), st = str("stack");
    if (m == "trails" || m == "lapse" || m == "realtime")
    {
        const VideoMode to = m == "trails" ? VideoMode::Trails : m == "lapse" ? VideoMode::Lapse : VideoMode::Realtime;
        if (to != s.mode)
        {
            // Another mode: the times that suit it (keys given beside `mode` then replace them).
            s.mode = to;
            s.exposureS = to == VideoMode::Trails ? 1.0 : to == VideoMode::Lapse ? 10.0 : 1.0 / 60.0;
            s.gapS = to == VideoMode::Lapse ? 20.0 : 0.0;
            s.grain = to == VideoMode::Trails ? 0.35 : 1.0;
        }
    }
    for (int i = 0; i < 4; ++i)
        if (l == videoLevelsName((VideoLevels)i)) s.levels = (VideoLevels)i;
    if (src == "sensor") s.source = VideoSource::Sensor;
    else if (src == "eye") s.source = VideoSource::Eye;
    if (st == "add") s.add = true;
    else if (st == "lighten") s.add = false;
    num("t", 1e-5, 3600.0, s.exposureS);
    num("gap", 0.0, 86400.0, s.gapS);
    num("speed", 1e-4, 1e5, s.speed);
    integer("subs", 1, 1000, s.subsPerFrame);
    integer("frames", 1, 100000, s.frames);
    num("fps", 1.0, 120.0, s.fps);
    num("tail", 0.0, 1e6, s.tailS);
    integer("w", 64, 4096, s.width);
    integer("h", 64, 4096, s.height);
    s.width &= ~1, s.height &= ~1;
    num("sky", 0.0, 0.9, s.skyLevel);
    num("gain", -8.0, 8.0, s.gain);
    num("white", 0.0, 1e8, s.whiteX);
    flag("neutral", s.neutralSky);
    num("grain", 0.0, 10.0, s.grain);
    flag("autoiso", s.autoIso);
    num("iso", 0.0, 409600.0, s.iso);
    num("scene", 0.0, 1e6, s.sceneEveryS);
    integer("settle", 0, 600, s.settleFrames);
    flag("mono", s.mono);
    integer("samples", 1, 64, s.samples);
    num("eyegain", -10.0, 10.0, s.eyeGain);
    integer("kbps", 0, 400000, s.bitrateKbps);
    flag("keeptime", s.keepTime);
    if (j.contains("skye") && j["skye"].is_array())
        for (size_t b = 0; b < 3; ++b)
            s.skyRefE[b] = b < j["skye"].size() && j["skye"][b].is_number() ? std::max(0.0, j["skye"][b].get<double>()) : 0.0;
    if (j.contains("seed") && j["seed"].is_number()) s.seed = (uint64_t)std::max(0.0, j["seed"].get<double>());
}

nlohmann::json PhotoVideo::toJson(const PhotoVideoSettings &s)
{
    return {{"mode", videoModeName(s.mode)}, {"source", s.source == VideoSource::Eye ? "eye" : "sensor"}, {"t", s.exposureS}, {"gap", s.gapS},
            {"speed", s.speed}, {"subs", s.subsPerFrame}, {"frames", s.frames}, {"fps", s.fps}, {"tail", s.tailS}, {"stack", s.add ? "add" : "lighten"},
            {"w", s.width}, {"h", s.height}, {"levels", videoLevelsName(s.levels)}, {"sky", s.skyLevel}, {"gain", s.gain}, {"white", s.whiteX}, {"skye", {s.skyRefE[0], s.skyRefE[1], s.skyRefE[2]}}, {"neutral", s.neutralSky},
            {"grain", s.grain}, {"autoiso", s.autoIso}, {"iso", s.iso}, {"scene", s.sceneEveryS}, {"settle", s.settleFrames}, {"mono", s.mono},
            {"samples", s.samples}, {"eyegain", s.eyeGain}, {"kbps", s.bitrateKbps}, {"keeptime", s.keepTime}, {"seed", s.seed}};
}

// ── The run (frame thread) ────────────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::photoVideoClock(double t)
{
    const double d = std::floor(t / 86400.0);
    simDayJ2000 = (int64_t)d;
    simSecInDay = t - d * 86400.0;
}

// The eye's source: the clock is set before anything of the frame reads it (buildUI's first lines).
void SatelliteSim::photoVideoFrameBegin()
{
    Impl &V = impl();
    V.eyeWant = false;
    if (V.phase != Impl::Phase::Run || !V.eye || !ctx_) return;
    if (V.wantStop && V.eyeNext % std::max(V.u.s.samples, 1) == 0) return;
    if (V.eyeNext >= V.subs) return;
    const int n = std::max(V.u.s.samples, 1), k = V.eyeNext / n, j = V.eyeNext % n;
    photoVideoClock(V.T0 + V.step * k + V.u.T * (n > 1 ? (double)j / n : 0.0));
    if (V.eyeWarm > 0)
    {
        --V.eyeWarm;
        return;
    }
    if (V.cap.freeSlots() > 0) V.eyeWant = true; // (none free: this moment again on the next frame)
}

float SatelliteSim::photoVideoDt() const
{
    const Impl &V = impl();
    if (V.phase != Impl::Phase::Run || !V.eye) return 0.0f;
    return (float)(1.0 / (std::max(V.u.s.fps, 1.0) * std::max(V.u.s.samples, 1)));
}

bool SatelliteSim::photoVideoBusy() const { return photoVideo().busy(); }
bool SatelliteSim::photoVideoEyeWanted() const { return impl().eyeWant; }
bool SatelliteSim::photoVideoEyeRun() const { return impl().eye && impl().phase == Impl::Phase::Run; }

void SatelliteSim::recordPhotoVideoEye(VkCommandBuffer cmd, VulkanContext &ctx, VkImage image)
{
    Impl &V = impl();
    if (!V.eyeWant || ctx.photoActive) return;
    V.eyeWant = false;
    if (V.cap.record(cmd, ctx, image, ctx.swapExtent, ctx.swapFormat, V.eyeNext) >= 0) ++V.eyeNext;
}

// After recordPhoto's draw: a finished exposure's target into the ring, and the worker's preview into its image.
void SatelliteSim::recordPhotoVideo(VkCommandBuffer cmd, VulkanContext &ctx)
{
    Impl &V = impl();
    if (V.phase == Impl::Phase::Idle || !photo_) return;
    PhotoState &P = *photo_;
    if (V.phase == Impl::Phase::Run && !V.eye && P.done && P.framePending && P.serial == V.grabSerial && P.img)
    {
        for (int i = 0; i < V.ringN; ++i)
        {
            Impl::Ring &r = V.ring[i];
            if (r.state.load() != 0) continue;
            ctx.imageBarrier(cmd, P.img, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                             VK_ACCESS_TRANSFER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {P.imgW, P.imgH, 1};
            vkCmdCopyImageToBuffer(cmd, P.img, VK_IMAGE_LAYOUT_GENERAL, r.buf, 1, &region);
            // (the next exposure's clear waits for the copy)
            ctx.imageBarrier(cmd, P.img, VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                             VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                 VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT);
            VkBufferMemoryBarrier bb{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER};
            bb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            bb.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
            bb.srcQueueFamilyIndex = bb.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            bb.buffer = r.buf;
            bb.size = VK_WHOLE_SIZE;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &bb, 0, nullptr);
            r.frame = ctx.frameIndex;
            r.sub = V.grabbed++;
            for (int b = 0; b < 3; ++b)
                r.skyE[b] = P.skyBgValid ? P.skyBgMedian[b] * P.accS : (P.sceneOwnsSky() ? 0.0 : std::max(P.bgCenter[b], 0.0));
            r.state = 1;
            P.framePending = false;
            break;
        }
    }
    // The preview.
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    {
        std::lock_guard<std::mutex> lk(V.mu);
        if (V.pvSerial != V.pvTaken && !V.pvPix.empty() && (V.pvW == 0 || (V.pvPixW == V.pvW && V.pvPixH == V.pvH)))
        {
            px = V.pvPix;
            w = V.pvPixW, h = V.pvPixH;
            V.pvTaken = V.pvSerial;
        }
    }
    if (px.empty() || !P.viewDescLayout || !P.sampler) return;
    const VkDevice dev = ctx.device;
    const bool fresh = V.pvImg == VK_NULL_HANDLE;
    if (fresh)
    {
        ctx.createImage((uint32_t)w, (uint32_t)h, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, V.pvImg, V.pvMem);
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = VK_FORMAT_R8G8B8A8_SRGB;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vci.image = V.pvImg;
        vkCreateImageView(dev, &vci, nullptr, &V.pvView);
        for (uint32_t i = 0; i < VulkanContext::kMaxFramesInFlight; ++i)
        {
            ctx.createBuffer((VkDeviceSize)w * h * 4, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, V.pvBuf[i], V.pvBufMem[i]);
            if (vmaMapMem(dev, V.pvBufMem[i], 0, VK_WHOLE_SIZE, 0, &V.pvMap[i]) != VK_SUCCESS) V.pvMap[i] = nullptr;
        }
        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.poolSizeCount = 1;
        pi.pPoolSizes = &ps;
        pi.maxSets = 1;
        vkCreateDescriptorPool(dev, &pi, nullptr, &V.pvPool);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = V.pvPool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &P.viewDescLayout;
        vkAllocateDescriptorSets(dev, &ai, &V.pvSet);
        VkDescriptorImageInfo ii{P.sampler, V.pvView, VK_IMAGE_LAYOUT_GENERAL};
        VkWriteDescriptorSet wr{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, V.pvSet, 0, 0, 1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &ii, nullptr, nullptr};
        vkUpdateDescriptorSets(dev, 1, &wr, 0, nullptr); // a new set: no frame in flight uses it
        V.pvW = w, V.pvH = h;
    }
    const uint32_t slot = ctx.frameSlot;
    if (!V.pvMap[slot]) return;
    std::memcpy(V.pvMap[slot], px.data(), px.size());
    ctx.imageBarrier(cmd, V.pvImg, fresh ? 0 : VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT,
                     fresh ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     fresh ? VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT : VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {(uint32_t)w, (uint32_t)h, 1};
    vkCmdCopyBufferToImage(cmd, V.pvBuf[slot], V.pvImg, VK_IMAGE_LAYOUT_GENERAL, 1, &region);
    ctx.imageBarrier(cmd, V.pvImg, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_GENERAL,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    V.pvShown = true;
}

// recordPhotoView: while a run goes the viewfinder shows the video's last frame, not the exposures building.
bool satphoto::photoVideoViewOverride(SensorViewPC &pc, VkDescriptorSet &set, float bx, float by, float w, float h)
{
    const Impl &V = impl();
    if (V.phase == Impl::Phase::Idle || !V.pvShown || !V.pvSet) return false;
    const float k = std::min(w / (float)V.pvW, h / (float)V.pvH);
    const float iw = std::max(1.0f, std::floor(V.pvW * k)), ih = std::max(1.0f, std::floor(V.pvH * k));
    const float x0 = bx + std::floor(0.5f * (w - iw)), y0 = by + std::floor(0.5f * (h - ih));
    pc = SensorViewPC{};
    pc.rect = glm::vec4(x0, y0, x0 + iw, y0 + ih);
    pc.black = glm::vec4(0.0f, 0.0f, 0.0f, 3.0f);
    pc.scale = glm::vec4(1.0f, 1.0f, 1.0f, 0.0f);
    pc.tex = glm::vec4((float)V.pvW, (float)V.pvH, (float)V.pvW / iw, (float)V.pvH / ih);
    pc.curve = glm::vec4(1.0f, 1.0f, 0.0f, 0.0f); // (the texture decodes sRGB, the swapchain encodes it again)
    set = V.pvSet;
    return true;
}

// Every frame, first in photoPoll. True: a run has photo mode, photoPoll does nothing else.
bool SatelliteSim::photoVideoPoll(VulkanContext &ctx)
{
    Impl &V = impl();
    using Phase = Impl::Phase;
    if (V.phase == Phase::Idle && !V.wantStart) return false;
    if (!photo_)
    {
        V.wantStart = false;
        return false;
    }
    PhotoState &P = *photo_;
    Camera &K = satphoto::camera();
    const double simT = (double)simDayJ2000 * 86400.0 + simSecInDay;

    auto refuse = [&](const std::string &e) {
        V.wantStart = false;
        PhotoVideoStatus s;
        s.runs = V.last.runs + 1;
        s.finished = true;
        s.error = e;
        V.last = s;
        V.result = {{"error", e}};
        Log::line("photo video: not started: " + e);
        return true;
    };

    // ── The start ──
    if (V.phase == Phase::Idle)
    {
        if (P.exposing || K.status().sequenceActive || meter().busy()) return refuse("an exposure is running");
        if (video_.busy()) return refuse("a screen recording is running");
        Setup u;
        u.s = V.api.settings;
        PhotoVideoSettings &s = u.s;
        s.width = std::clamp(s.width, 64, 4096) & ~1, s.height = std::clamp(s.height, 64, 4096) & ~1;
        s.fps = std::clamp(s.fps, 1.0, 120.0);
        s.frames = std::clamp(s.frames, 1, 100000);
        s.subsPerFrame = s.mode == VideoMode::Trails ? std::clamp(s.subsPerFrame, 1, 1000) : 1;
        V.eye = s.source == VideoSource::Eye;
        s.samples = V.eye ? std::clamp(s.samples, 1, 64) : 1;
        if (V.eye && !ctx.screenshotSupported) return refuse("the screen cannot be read on this device");
        if (P.liveView) P.liveSet(*this, ctx, false), V.sv.live = true;
        else V.sv.live = false;
        Impl::Saved &sv = V.sv;
        sv.mode = P.mode, sv.bin = P.bin, sv.winDx = P.winDx, sv.winDy = P.winDy, sv.exposureS = P.exposureS, sv.subStepS = P.subStepS;
        sv.sceneMaxAgeS = P.sceneMaxAgeS, sv.limitFraction = P.limitFraction, sv.cap = P.skyStarCap, sv.gain = K.settings.gainScale;
        sv.pointRaDec = P.pointRaDec, sv.az = P.az, sv.alt = P.alt, sv.ra = P.ra, sv.dec = P.dec, sv.settle = P.sceneSettleFrames;
        sv.wantScene = P.wantScene, sv.viewOn = P.viewOn, sv.paused = timePaused, sv.day = simDayJ2000, sv.sec = simSecInDay;
        sv.expMode = harnessExposureMode, sv.tracking = P.tracking;
        // The settings file while the run has photo mode's state: the block as it is now.
        if (photoWin_) photoPrefs_ = photoPrefsJson();
        V.T0 = simT;
        V.perFrame = s.subsPerFrame;
        V.subs = V.eye ? s.frames * s.samples : s.frames * s.subsPerFrame;
        V.step = V.eye || s.mode == VideoMode::Realtime ? s.speed / s.fps : s.exposureS + std::max(s.gapS, 0.0);
        if (V.eye && s.mode != VideoMode::Realtime) V.step = PhotoVideo::frameStepS(s);
        u.T = V.eye || s.mode == VideoMode::Realtime ? std::min(s.exposureS, V.step) : s.exposureS;
        const photo::Instrument &I = P.cur();
        u.inst = I;
        u.levels = s.levels;
        // By day or in bright twilight the night's levels make no sense: as shot.
        const double sunEl = std::asin(std::clamp((double)sunDirENU.z, -1.0, 1.0)) / kRadP;
        if (u.levels == VideoLevels::Night && sunEl > -8.0 && !(s.skyRefE[0] > 0.0)) u.levels = VideoLevels::AsShot;
        u.beta = P.beta;
        u.neutral = neutralSkyLevels().load();
        u.manual = K.manualLevels();
        // The file.
        u.path = s.path;
        if (u.path.empty())
        {
            const std::filesystem::path dir = std::filesystem::path(userDataDir_) / "exports" / "photo";
            const std::string stem = stampV(simT) + "_" + (V.eye ? std::string("eye") : I.id) + "_" + videoModeName(s.mode);
            std::filesystem::path f = dir / (stem + ".mp4");
            std::error_code ec;
            for (int k = 2; std::filesystem::exists(f, ec) && k < 10000; ++k) f = dir / (stem + "_" + std::to_string(k) + ".mp4");
            u.path = f.generic_string();
        }
        V.note.clear(), V.err.clear();
        V.started = V.grabbed = 0;
        V.grabSerial = 0;
        V.clockAhead = -1;
        V.written = 0, V.processed = 0;
        V.closed = false, V.failed = false, V.cancel = false, V.quit = false;
        V.workerErr.clear();
        V.pvPix.clear(), V.pvSerial = V.pvTaken = 0;
        V.means.clear();
        V.msStack = V.msEncode = V.msDisplay = 0.0;
        V.encoderName.clear();
        V.whiteX = 0.0;
        V.q.clear();
        V.wall0 = wallS(), V.wallRun = 0.0;
        V.iso = I.baseIso > 0 ? I.baseIso * K.settings.gainScale : 0.0;
        timePaused = true; // the run sets the clock
        std::string err;
        if (V.eye)
        {
            u.srcW = (int)ctx.swapExtent.width, u.srcH = (int)ctx.swapExtent.height, u.bands = s.mono ? 1 : 3;
            u.levels = VideoLevels::AsShot;
            s.gain = 0.0;
            u.clipE = 3000.0; // the grain's scale: a small tracker's pixel at white
            u.readE = 12.0;
            if (!V.cap.create(ctx, (uint32_t)u.srcW, (uint32_t)u.srcH, 6, err))
            {
                timePaused = sv.paused;
                return refuse(err);
            }
            harnessExposureMode = 1; // the eye's own auto exposure holds its value
            V.eyeNext = 0;
            V.eyeWarm = s.settleFrames > 0 ? s.settleFrames : 30;
            V.u = u;
            V.th = std::thread([] { impl().worker(); });
            V.phase = Phase::Run;
            V.wallRun = wallS();
        }
        else
        {
            // The target in the video's shape, no finer than the video needs (the whole sensor; a crop at native scale stays one).
            P.cropAspect = (double)s.width / s.height;
            if (P.mode == 1)
            {
                const double cw = std::min((double)I.widthPx, I.heightPx * P.cropAspect);
                P.bin = std::max(1, (int)std::floor(cw / s.width + 1e-6));
            }
            else
            {
                const double cw = std::min((double)std::min(I.widthPx, (int)kMaxSide), std::min(I.heightPx, (int)kMaxSide) * P.cropAspect);
                P.windowBin = std::max(1, (int)std::floor(cw / s.width + 1e-6));
            }
            P.exposureS = std::clamp(u.T, PhotoState::kMinExposureS, 86400.0);
            // Sub-steps of at most a second: a satellite's path is straight over one, its flash is not.
            P.subStepS = P.exposureS / std::max(1.0, std::ceil(P.exposureS / 1.0 - 1e-9));
            if (!P.applyTarget(*this, ctx))
            {
                P.cropAspect = 0.0, P.windowBin = 1, P.mode = sv.mode, P.bin = sv.bin, P.exposureS = sv.exposureS, P.subStepS = sv.subStepS;
                timePaused = sv.paused;
                return refuse("this device has no float32 sensor target");
            }
            P.done = false, P.framePending = false;
            P.videoRun = true;
            P.limitFraction = std::max(P.limitFraction, 0.3); // stars far under the noise stay in the diffuse starlight
            P.skyStarCap = std::min(P.skyStarCap, 500000u);
            if (s.settleFrames > 0) P.sceneSettleFrames = s.settleFrames;
            // Several exposures from one render of the scene: trails want a still foreground; a time-lapse its moving clouds.
            V.sceneEvery = s.sceneEveryS > 0.0 ? s.sceneEveryS : s.mode == VideoMode::Trails ? 60.0 : s.mode == VideoMode::Realtime ? 60.0 : 0.0;
            // A narrow field on a satellite leaves every render behind within a frame or two: the sky model instead.
            if (s.mode == VideoMode::Realtime && P.tracking == 3 && s.sceneEveryS <= 0.0) P.wantScene = false;
            u.srcW = (int)P.tw, u.srcH = (int)P.th, u.bands = P.bands();
            u.bin = P.bin, u.fNumber = P.cur().focalRatio();
            if (u.bands == 3)
            {
                double wb[3];
                photo::daylightBalance(I, wb);
                const double m = std::min({wb[0], wb[1], wb[2]});
                for (int b = 0; b < 3; ++b) u.wbN[b] = m > 0.0 ? wb[b] / m : 1.0;
            }
            V.u = u;
            const VkDeviceSize bytes = (VkDeviceSize)P.tw * P.th * 16;
            const int want = bytes > 80u * 1024u * 1024u ? 3 : kRing;
            try
            {
                for (int i = 0; i < want; ++i)
                {
                    Impl::Ring &r = V.ring[i];
                    ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VulkanContext::kHostReadProps, r.buf, r.mem);
                    void *p = nullptr;
                    if (vmaMapMem(ctx.device, r.mem, 0, VK_WHOLE_SIZE, 0, &p) != VK_SUCCESS) throw std::runtime_error("no host memory");
                    r.map = static_cast<const float *>(p);
                    r.state = 0;
                    ++V.ringN;
                }
            }
            catch (const std::exception &e)
            {
                if (V.ringN < 1) V.err = std::string("no memory for the frames: ") + e.what();
            }
            V.key[0] = P.inst, V.key[1] = (int)P.tw, V.key[2] = (int)P.th, V.key[3] = P.bin;
            V.phase = Phase::Meter;
            V.meterWait = 0;
            V.settleWait = -1;
        }
        V.wantStart = false;
        Log::line("photo video: " + std::string(videoModeName(s.mode)) + " " + std::to_string(s.frames) + " frames " + std::to_string(s.width) + "x" +
                  std::to_string(s.height) + " at " + std::to_string(s.fps) + " fps, " + std::to_string(V.subs) + " exposures of " +
                  std::to_string(u.T) + " s every " + std::to_string(V.step) + " s from " + stampV(V.T0) + " -> " + u.path);
        // (fall through)
    }

    const PhotoVideoSettings &s = V.u.s;
    // ── The meter, once ──
    if (V.phase == Phase::Meter)
    {
        const photo::Instrument &I = P.cur();
        const bool body = I.baseIso > 0;
        const bool meterIt = body && s.iso <= 0.0 && s.autoIso && P.sceneWanted();
        // After a jump of the clock the satellites of the launches around it (trains, retiring ones) are still being placed on
        // another thread: a video begun then misses some of its first frames' lights, another run of it does not.
        if (V.settleWait < 0) V.settleWait = 0, V.settleT = wallS();
        if (V.settleWait < 3 && V.err.empty() && !V.wantStop && wallS() - V.settleT < 90.0)
        {
            V.settleWait = launchesSettled() ? V.settleWait + 1 : 0;
            return true;
        }
        bool go = !meterIt || !V.err.empty() || V.wantStop;
        if (meterIt && !go)
        {
            if (V.meterWait++ == 0)
            {
                K.settings.gainScale = 1.0;
                if (!meter().request()) go = true;
            }
            else if (!meter().busy())
            {
                go = true;
                const MeterReading &r = meter().reading();
                // evOffset at base ISO, this exposure time and the lens's stop as it is: the ISO makes up what is missing.
                if (r.valid) K.settings.gainScale = std::clamp(std::exp2(-r.evOffset), 1.0, std::max(1.0, 25600.0 / I.baseIso));
            }
            else if (V.meterWait > 600)
                go = true;
        }
        if (body && s.iso > 0.0) K.settings.gainScale = s.iso / I.baseIso;
        if (!go) return true;
        const double g = std::clamp(K.settings.gainScale, 1.0 / 64.0, 1024.0);
        V.iso = body ? I.baseIso * g : 0.0;
        V.u.clipE = Camera::clipLevelFor(I, P.bin, P.exposureS, g, K.settings.biasAdu);
        const double up = 0.4 * I.readNoiseE, down = std::sqrt(std::max(I.readNoiseE * I.readNoiseE - up * up, 0.0)) / g;
        V.u.readE = (g == 1.0 ? I.readNoiseE : std::sqrt(up * up + down * down)) * P.bin;
        V.u.darkE = I.darkEPerS * P.bin * P.bin * P.exposureS;
        V.th = std::thread([] { impl().worker(); });
        P.layersReset();
        V.phase = Phase::Run;
        V.wallRun = wallS();
    }

    auto post = [&](Job j) {
        {
            std::lock_guard<std::mutex> lk(V.mu);
            V.q.push_back(j);
        }
        V.cv.notify_one();
    };

    // ── Exposures ──
    if (V.phase == Phase::Run || V.phase == Phase::Drain)
    {
        if (V.eye)
            V.cap.collect(ctx, [&](int slot, const FrameCapture::Slot &c) {
                Job j;
                j.slot = slot, j.sub = c.tag, j.emit = (c.tag + 1) % V.u.s.samples == 0;
                post(j);
            });
        else
            for (;;)
            {
                int best = -1;
                for (int i = 0; i < V.ringN; ++i)
                    if (V.ring[i].state.load() == 1 && V.ring[i].frame <= ctx.completedFrame() && (best < 0 || V.ring[i].sub < V.ring[best].sub)) best = i;
                if (best < 0) break;
                Impl::Ring &r = V.ring[best];
                vmaInvalidateMem(ctx.device, r.mem);
                r.state = 2;
                Job j;
                j.slot = best, j.sub = r.sub, j.emit = (r.sub + 1) % V.perFrame == 0;
                for (int b = 0; b < 3; ++b) j.skyE[b] = r.skyE[b];
                post(j);
            }
    }
    if (V.phase == Phase::Run)
    {
        bool end = false;
        if (V.failed || !V.err.empty()) end = true;
        if (V.eye)
        {
            if ((int)ctx.swapExtent.width != V.u.srcW || (int)ctx.swapExtent.height != V.u.srcH) end = true, V.note = "the window was resized";
            if (V.eyeNext >= V.subs || (V.wantStop && V.eyeNext % V.u.s.samples == 0)) end = true;
        }
        else
        {
            const int key[4] = {P.inst, (int)P.tw, (int)P.th, P.bin};
            if (std::memcmp(key, V.key, sizeof(key)) != 0) end = true, V.note = "the camera's setup was changed";
            const bool between = !P.exposing && !P.framePending;
            if (!end && between && (V.started >= V.subs || V.wantStop)) end = true;
            bool room = false;
            for (int i = 0; i < V.ringN; ++i) room = room || V.ring[i].state.load() == 0;
            if (!end && between && room)
            {
                const double t = V.T0 + V.step * V.started;
                photoVideoClock(t);
                // From orbit the observer moves with the clock: its place is computed later in this frame, so the exposure
                // starts on the next one.
                // (The same after a long step: the launches' satellites of the new time are placed first.)
                const bool longStep = V.step > 600.0 && V.started > 0;
                if ((followActive || longStep) && V.clockAhead != V.started)
                    V.clockAhead = V.started, V.aheadT = wallS();
                else if (longStep && !launchesSettled() && wallS() - V.aheadT < 30.0)
                {
                }
                else
                {
                    P.setExposure(V.u.T);
                    P.sceneReuseNext = V.started > 0 && V.sceneEvery > 0.0 && P.sceneAgeS(t) < V.sceneEvery - 1e-6;
                    P.sceneMaxAgeS = std::max(V.sceneEvery, 1.0);
                    if (!P.startExposure(*this, ctx, false))
                        V.err = "an exposure did not start";
                    else
                    {
                        if (V.started == 0)
                        {
                            V.zEci = P.zEci, V.zEnu = P.zEnu;
                            // The mount does not re-point between exposures: from here on the pointing is what the tracking
                            // mode holds, the ground's direction (fixed) or the sky's.
                            if (P.trackingRun == 0) P.pointAtAzAlt(std::atan2(P.zEnu.x, P.zEnu.y) / kRadP, std::asin(std::clamp(P.zEnu.z, -1.0, 1.0)) / kRadP);
                            else if (P.trackingRun != 3) P.pointAtRaDec(std::atan2(P.zEci.y, P.zEci.x) / kRadP, std::asin(std::clamp(P.zEci.z, -1.0, 1.0)) / kRadP);
                        }
                        P.t0 = t, P.tEnd = t + P.exposureS, P.tLast = t;
                        V.grabSerial = P.serial;
                        ++V.started;
                    }
                }
            }
            if (!V.err.empty()) end = true;
        }
        if (end)
        {
            if (!V.eye && P.exposing) P.stopExposure(), P.exposing = false, P.done = false, P.framePending = false;
            V.phase = Phase::Drain;
        }
    }
    if (V.phase == Phase::Meter) return true;
    photoVideoFrameBegin();

    // ── The end: what is on the GPU arrives, the worker finishes the file, everything is given back ──
    if (V.phase == Phase::Drain)
    {
        bool waiting = V.eye ? V.cap.countState(FrameCapture::kGpu) > 0 : false;
        for (int i = 0; i < V.ringN && !V.eye; ++i) waiting = waiting || V.ring[i].state.load() == 1;
        if (waiting) return true;
        if (!V.quit)
        {
            Job j;
            j.finish = true;
            post(j);
            V.quit = true;
            V.cv.notify_one();
            if (!V.eye && photoSceneBusy()) photoSceneFinish();
        }
        if (V.th.joinable() && !V.closed) return true;
        if (V.th.joinable()) V.th.join();
        ctx.drainFrames();
        const int subsDone = V.processed;
        const double run = V.wallRun > 0.0 ? wallS() - V.wallRun : 0.0;
        if (V.eye) V.cap.destroy(ctx);
        freeRing(V, ctx.device);
        freePreview(V, ctx.device);
        // Everything as it was.
        const Impl::Saved &sv = V.sv;
        const bool changed = !V.eye && V.note == "the camera's setup was changed";
        P.videoRun = false;
        P.cropAspect = 0.0, P.windowBin = 1;
        P.sceneMaxAgeS = sv.sceneMaxAgeS, P.limitFraction = sv.limitFraction, P.skyStarCap = sv.cap, P.wantScene = sv.wantScene;
        P.sceneSettleFrames = sv.settle;
        P.exposureS = sv.exposureS, P.subStepS = sv.subStepS;
        K.settings.gainScale = sv.gain;
        if (!V.eye)
        {
            if (!changed)
            {
                P.pointRaDec = sv.pointRaDec, P.az = sv.az, P.alt = sv.alt, P.ra = sv.ra, P.dec = sv.dec;
                P.mode = sv.mode, P.bin = sv.bin, P.winDx = sv.winDx, P.winDy = sv.winDy;
            }
            P.exposing = P.done = P.framePending = false;
            P.applyTarget(*this, ctx);
            P.viewOn = false;
        }
        if (V.sv.live) P.liveSet(*this, ctx, true);
        harnessExposureMode = sv.expMode;
        timePaused = sv.paused;
        if (!s.keepTime) simDayJ2000 = sv.day, simSecInDay = sv.sec;

        PhotoVideoStatus st;
        st.finished = true;
        st.runs = V.last.runs + 1;
        st.frames = s.frames, st.framesWritten = V.written;
        st.subs = V.subs, st.subsDone = subsDone;
        st.width = s.width, st.height = s.height, st.fps = s.fps, st.videoS = V.written / s.fps;
        st.elapsedS = wallS() - V.wall0;
        st.iso = V.iso, st.exposureS = V.u.T;
        st.msPerFrame = V.written > 0 ? 1000.0 * run / V.written : 0.0;
        st.error = !V.workerErr.empty() ? V.workerErr : V.err;
        st.note = V.note.empty() && V.wantStop ? "stopped" : V.note;
        st.path = V.written > 0 && !V.cancel ? V.u.path : std::string();
        V.last = st;
        if (!V.eye && subsDone > 0) V.msPerSub = 1000.0 * run / subsDone;
        nlohmann::json r;
        if (!st.error.empty()) r["error"] = st.error;
        if (!st.note.empty()) r["note"] = st.note;
        r["file"] = st.path;
        r["frames"] = st.framesWritten;
        r["frames_wanted"] = st.frames;
        r["exposures"] = subsDone;
        r["width"] = s.width, r["height"] = s.height, r["fps"] = s.fps, r["video_s"] = st.videoS;
        r["target"] = {V.u.srcW, V.u.srcH};
        r["exposure_s"] = V.u.T, r["step_s"] = V.step, r["iso"] = V.iso;
        r["levels"] = videoLevelsName(V.u.levels);
        r["black_e"] = {V.shown.blackE[0], V.shown.blackE[1], V.shown.blackE[2]};
        r["white_e"] = {V.shown.whiteE[0], V.shown.whiteE[1], V.shown.whiteE[2]};
        if (V.whiteX > 0.0)
        {
            // skye= and white= of another run give it exactly these levels.
            r["white"] = V.whiteX;
            r["skye"] = V.u.bands == 3 ? nlohmann::json{V.skyRef[0], V.skyRef[1], V.skyRef[2]} : nlohmann::json{V.skyRef[0]};
        }
        if (!s.samples || s.source == VideoSource::Sensor) r["f_number"] = V.u.fNumber, r["bin"] = V.u.bin;
        r["encoder"] = V.encoderName;
        r["wall_s"] = st.elapsedS, r["run_s"] = run;
        r["ms_per_exposure"] = subsDone > 0 ? 1000.0 * run / subsDone : 0.0;
        r["ms_per_frame"] = st.msPerFrame;
        r["worker_ms"] = {{"stack", V.msStack / std::max(subsDone, 1)}, {"display", V.msDisplay / std::max((int)V.written, 1)},
                          {"encode", V.msEncode / std::max((int)V.written, 1)}};
        {
            // The mean level of each frame (display value 0..255): what a flicker check reads.
            nlohmann::json m = nlohmann::json::array();
            for (size_t i = 0; i < V.means.size() && i < 4000; ++i) m.push_back(std::round(V.means[i] * 1000.0f) / 1000.0f);
            r["frame_mean"] = m;
        }
        r["settings"] = PhotoVideo::toJson(s);
        V.result = r;
        V.eye = false;
        V.wantStop = false;
        V.phase = Phase::Idle;
        Log::line("photo video: " + (st.error.empty() ? std::string("done, ") : "failed (" + st.error + "), ") + std::to_string(st.framesWritten) +
                  " frames in " + std::to_string(run) + " s -> " + (st.path.empty() ? std::string("no file") : st.path));
        photoVideoFinishedToast();
    }
    return true;
}

// The app is closing (destroyPhoto): the file is closed with what it has.
void SatelliteSim::photoVideoDestroy(VkDevice device)
{
    Impl &V = impl();
    if (V.phase == Impl::Phase::Idle) return;
    if (V.th.joinable())
    {
        {
            std::lock_guard<std::mutex> lk(V.mu);
            V.quit = true;
        }
        V.cv.notify_one();
        V.th.join();
    }
    if (V.eye && ctx_) V.cap.destroy(*ctx_);
    freeRing(V, device);
    freePreview(V, device);
    if (photo_) photo_->videoRun = false;
    V.phase = Impl::Phase::Idle;
    V.eye = false;
}

void SatelliteSim::photoVideoFinishedToast()
{
    if (harnessRunner_) return;
    const PhotoVideoStatus st = photoVideo().status();
    if (!st.error.empty()) std::snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastVideoFailed), st.error.c_str());
    else if (!st.path.empty())
        std::snprintf(screenshotToastText, sizeof(screenshotToastText), tx(Txt::ToastSavedS), std::filesystem::path(st.path).filename().string().c_str(), st.videoS);
    else return;
    screenshotToastTimer = 4.0f;
    screenshotToastWarn = !st.error.empty();
}

// ── Harness: sensor video <start|set|wait|stop|state> ─────────────────────────────────────────────────────────────
harness::Status SatelliteSim::harnessSensorVideo(harness::Active &a)
{
    using harness::Status;
    const harness::Command &c = a.cmd;
    nlohmann::json &r = a.result;
    PhotoState::ensure(*this);
    PhotoVideo &K = photoVideo();
    const std::string sub = c.pos.size() < 2 ? std::string("state") : lowerP(c.pos[1]);
    auto fail = [&](const std::string &m) {
        a.error = m;
        return Status::Error;
    };
    auto stateOf = [&](const PhotoVideoStatus &st) {
        return nlohmann::json{{"active", st.active}, {"phase", st.phase}, {"frames", st.frames}, {"frames_written", st.framesWritten},
                              {"exposures", st.subs}, {"exposures_done", st.subsDone}, {"elapsed_s", st.elapsedS}, {"eta_s", st.etaS},
                              {"ms_per_frame", st.msPerFrame}, {"file", st.path}, {"error", st.error}, {"note", st.note}};
    };
    auto waitForIt = [&]() {
        if (K.busy())
        {
            const PhotoVideoStatus st = K.status();
            a.scratch["progress"] = st.phase + " " + std::to_string(st.framesWritten) + "/" + std::to_string(st.frames) + " frames, " +
                                    std::to_string((int)st.etaS) + " s left";
            return Status::Pending;
        }
        r = K.lastResult();
        if (r.contains("error")) return fail("sensor video: " + r["error"].get<std::string>());
        r["message"] = r.value("file", std::string()) + " (" + std::to_string(r.value("frames", 0)) + " frames, " +
                       std::to_string((int)std::lround(r.value("ms_per_frame", 0.0))) + " ms each)";
        return Status::Done;
    };
    if (sub == "state")
    {
        r["video"] = stateOf(K.status());
        r["settings"] = PhotoVideo::toJson(K.settings);
        if (!K.busy()) r["last"] = K.lastResult();
        return Status::Done;
    }
    if (sub == "stop")
    {
        if (a.frame == 0) K.stop();
        if (c.has("wait") && !c.flag("wait", true)) return Status::Done;
        return waitForIt();
    }
    if (sub == "wait") return waitForIt();
    if (sub != "start" && sub != "set") return fail("sensor video: start|set|wait|stop|state");
    if (a.frame == 0)
    {
        if (K.busy()) return fail("sensor video: a video is being made (sensor video wait | stop)");
        // Every run starts from the defaults (a script's video does not depend on what was set before); set changes what is set.
        PhotoVideoSettings s = sub == "start" && !c.flag("keep", false) ? PhotoVideoSettings{} : K.settings;
        nlohmann::json j = nlohmann::json::object();
        static const char *kText[] = {"mode", "levels", "source", "stack"};
        static const char *kNum[] = {"t", "gap", "speed", "subs", "frames", "fps", "tail", "w", "h", "sky", "gain", "white", "grain", "iso", "scene",
                                     "settle", "samples", "eyegain", "kbps", "seed"};
        static const char *kFlag[] = {"neutral", "autoiso", "mono", "keeptime"};
        for (const char *k : kText)
            if (c.has(k)) j[k] = lowerP(c.str(k));
        for (const char *k : kNum)
            if (c.has(k)) j[k] = c.num(k, 0.0);
        for (const char *k : kFlag)
            if (c.has(k)) j[k] = c.flag(k, true);
        auto oneOf = [&](const char *k, std::initializer_list<const char *> v) {
            if (!j.contains(k)) return true;
            for (const char *x : v)
                if (j[k] == x) return true;
            return false;
        };
        if (!oneOf("mode", {"trails", "lapse", "realtime"})) return fail("sensor video: mode=trails|lapse|realtime");
        if (!oneOf("levels", {"night", "asshot", "auto", "manual"})) return fail("sensor video: levels=night|asshot|auto|manual");
        if (!oneOf("source", {"sensor", "eye"})) return fail("sensor video: source=sensor|eye");
        if (!oneOf("stack", {"lighten", "add"})) return fail("sensor video: stack=lighten|add");
        PhotoVideo::fromJson(j, s);
        if (c.has("skye"))
        {
            // One number per band, as a run reports them (`skye`): r,g,b, or one for a mono sensor.
            double v[3] = {0, 0, 0};
            const int n = std::sscanf(c.str("skye").c_str(), "%lf,%lf,%lf", &v[0], &v[1], &v[2]);
            const int want = photo_->bands();
            if (n != want || !(v[0] > 0.0) || (want == 3 && !(v[1] > 0.0 && v[2] > 0.0)))
                return fail("sensor video: skye=<e- per sensor pixel, one per band, > 0> (this instrument: " + std::to_string(want) + ")");
            for (int b = 0; b < 3; ++b) s.skyRefE[b] = b < n ? v[b] : 0.0;
        }
        if (c.has("iso") && !c.has("autoiso")) s.autoIso = false;
        if (c.has("size"))
        {
            int w = 0, h = 0;
            if (std::sscanf(c.str("size").c_str(), "%dx%d", &w, &h) != 2 || w < 64 || h < 64 || w > 4096 || h > 4096)
                return fail("sensor video: size=<width>x<height>, 64 to 4096");
            s.width = w & ~1, s.height = h & ~1;
        }
        if (c.has("seconds")) s.frames = std::max(1, (int)std::lround(c.num("seconds", 8.0) * s.fps)); // the video's length
        s.path.clear();
        if (c.has("out"))
        {
            std::filesystem::path p(c.str("out"));
            if (p.extension() != ".mp4") p += ".mp4";
            if (!p.is_absolute() && harnessRunner_) p = std::filesystem::path(harnessRunner_->runDir()) / "captures" / p;
            s.path = p.generic_string();
        }
        K.settings = s;
        if (sub == "set")
        {
            r["settings"] = PhotoVideo::toJson(s);
            return Status::Done;
        }
        K.start();
        if (!c.flag("wait", true)) return Status::Done;
        return Status::Pending;
    }
    return waitForIt();
}
