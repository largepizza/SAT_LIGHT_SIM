// PhotoTool: the photo-mode sensor library (src/photo: FitsWriter, Wcs, SensorModel, Stack) without the app.
//   cmake --build build --config Release --target PhotoTool
//   build/Release/PhotoTool.exe selftest            the library's own checks, with numbers; exit code = failures
//   build/Release/PhotoTool.exe demo <folder>       example FITS files + manifest.json (what each file must hold)
//   build/Release/PhotoTool.exe bench               timings at real frame sizes
// tools/photo/check_photo_tool.py runs both and checks the demo files in astropy.
#include "photo/FitsWriter.h"
#include "photo/SensorModel.h"
#include "photo/Stack.h"
#include "photo/Wcs.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

using namespace photo;

namespace
{

constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

int g_checks = 0, g_failures = 0;

void check(bool ok, const char *fmt, ...)
{
    char msg[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    std::printf("  %s  %s\n", ok ? "PASS" : "FAIL", msg);
    ++g_checks;
    if (!ok)
        ++g_failures;
}

// ---------------------------------------------------------------------------------------------------------------
// Shared scenes
// ---------------------------------------------------------------------------------------------------------------

struct WcsCase
{
    const char *name;
    WcsParams p;
    bool sip;
};

std::vector<WcsCase> wcsCases()
{
    auto mk = [](const char *name, double ra, double dec, double roll, double scale, int w, int h, bool fx, bool fy,
                 bool sip) {
        WcsCase c;
        c.name = name;
        c.p.raDeg = ra;
        c.p.decDeg = dec;
        c.p.rollDeg = roll;
        c.p.arcsecPerPixel = scale;
        c.p.width = w;
        c.p.height = h;
        c.p.flipX = fx;
        c.p.flipY = fy;
        c.sip = sip;
        return c;
    };
    std::vector<WcsCase> v;
    // 0.2 arcsec/px (Rubin-like), one 4096 x 4096 window.
    v.push_back(mk("fine_field", 150.1, 2.2, 33.0, 0.2, 4096, 4096, false, false, false));
    v.push_back(mk("fine_north_pole", 40.0, 90.0, 10.0, 0.2, 4096, 4096, false, false, false));
    v.push_back(mk("fine_near_south_pole", 200.0, -89.999, -75.0, 0.2, 4096, 4096, false, false, false));
    v.push_back(mk("fine_across_ra0", 359.99, 20.0, 0.0, 0.2, 4096, 4096, false, false, false));
    v.push_back(mk("fine_flip_y", 12.5, -45.0, 200.0, 0.2, 4096, 4096, false, true, false));
    // 88 arcsec/px (14 mm landscape), 6000 x 4000: 104 x 81 degrees.
    v.push_back(mk("wide_field", 83.0, -5.0, -120.0, 88.0, 6000, 4000, false, false, false));
    v.push_back(mk("wide_north_pole", 0.0, 90.0, 0.0, 88.0, 6000, 4000, false, false, false));
    v.push_back(mk("wide_south_pole", 123.0, -90.0, 47.0, 88.0, 6000, 4000, false, false, false));
    v.push_back(mk("wide_across_ra0", 0.5, 35.0, 15.0, 88.0, 6000, 4000, true, false, false));
    // SIP: an 8-inch SCT scale with third-order distortion of a few pixels at the corners.
    v.push_back(mk("sip_sct", 281.0, 33.0, 5.0, 0.38, 6248, 4176, false, false, true));
    return v;
}

Wcs wcsOf(const WcsCase &c)
{
    Wcs w = Wcs::fromBoresight(c.p);
    if (c.sip)
    {
        w.sip.setOrder(3);
        w.sip.A(2, 0) = 2.1e-7;
        w.sip.A(1, 1) = -1.3e-7;
        w.sip.A(0, 2) = 0.9e-7;
        w.sip.A(3, 0) = 3.0e-11;
        w.sip.A(1, 2) = 2.4e-11;
        w.sip.B(2, 0) = -0.7e-7;
        w.sip.B(1, 1) = 1.9e-7;
        w.sip.B(0, 2) = 1.1e-7;
        w.sip.B(0, 3) = 3.1e-11;
        w.sip.B(2, 1) = 2.2e-11;
    }
    return w;
}

// A Gaussian-profile streak (sigma px across) along a segment, in raster coordinates, added to img. ePerPx is the
// electrons per pixel of length.
void drawStreak(std::vector<float> &img, int w, int h, double x0, double y0, double x1, double y1, double ePerPx,
                double sigma)
{
    const double dx = x1 - x0, dy = y1 - y0;
    const double len2 = dx * dx + dy * dy;
    const double peak = ePerPx / (std::sqrt(2.0 * kPi) * sigma);
    const double reach = 6.0 * sigma;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            const double px = x + 0.5 - x0, py = y + 0.5 - y0;
            double t = len2 > 0 ? (px * dx + py * dy) / len2 : 0.0;
            t = t < 0 ? 0 : (t > 1 ? 1 : t);
            const double ex = px - t * dx, ey = py - t * dy;
            const double d2 = ex * ex + ey * ey;
            if (d2 > reach * reach)
                continue;
            img[static_cast<size_t>(y) * w + x] += static_cast<float>(peak * std::exp(-0.5 * d2 / (sigma * sigma)));
        }
}

void drawStar(std::vector<float> &img, int w, int h, double cx, double cy, double electrons, double sigma)
{
    const double peak = electrons / (2.0 * kPi * sigma * sigma);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
        {
            const double ex = x + 0.5 - cx, ey = y + 0.5 - cy;
            const double d2 = ex * ex + ey * ey;
            if (d2 > 36.0 * sigma * sigma)
                continue;
            img[static_cast<size_t>(y) * w + x] += static_cast<float>(peak * std::exp(-0.5 * d2 / (sigma * sigma)));
        }
}

// Twenty 512 x 512 subs of a 400 e- sky with a few stars; frames 7 and 13 each carry one satellite streak.
struct StackScene
{
    int w = 512, h = 512, n = 20;
    int streakFrame[2] = {7, 13};
    double seg[2][4] = {{-20.0, 100.0, 540.0, 380.0}, {400.0, -10.0, 150.0, 530.0}}; // raster px
    double streakEPerPx = 0.0, streakSigma = 1.3;
    SensorParams sp;
    std::vector<float> stars;                // mean e-, every frame
    std::vector<float> streak[2];            // mean e- of each streak
    std::vector<float> background;           // sky + dark + stars, mean e-
    std::vector<RawFrame> raws;              // the subs, ADU
    std::vector<std::vector<float>> framesE; // the subs in electrons above bias
    double sigmaModel = 0.0;                 // single-frame background noise, e-
    double starX[4] = {100.3, 380.7, 250.0, 61.2};
    double starY[4] = {90.6, 140.2, 400.5, 455.9};
    double starE[4] = {60000.0, 25000.0, 9000.0, 3000.0};
};

void buildStackScene(StackScene &s)
{
    const size_t count = static_cast<size_t>(s.w) * s.h;
    s.sp.width = s.w;
    s.sp.height = s.h;
    s.sp.bands = 1;
    s.sp.exposureS = 10.0;
    s.sp.skyEPerS[0] = 39.8;
    s.sp.darkEPerS = 0.2;
    s.sp.readNoiseE = 5.0;
    s.sp.fullWellE = 30000.0;
    s.sp.gainEPerAdu = 0.5;
    s.sp.biasAdu = 1000.0;
    s.sp.bitDepth = 16;
    s.sp.seed = 20261211;
    s.sp.threads = 4;
    const double skyE = (s.sp.skyEPerS[0] + s.sp.darkEPerS) * s.sp.exposureS; // 400 e-
    s.sigmaModel = std::sqrt(skyE + s.sp.readNoiseE * s.sp.readNoiseE + s.sp.gainEPerAdu * s.sp.gainEPerAdu / 12.0);
    // A streak peaking near 100 sigma of the background.
    s.streakEPerPx = 2000.0 * std::sqrt(2.0 * kPi) * s.streakSigma;

    s.stars.assign(count, 0.0f);
    for (int i = 0; i < 4; ++i)
        drawStar(s.stars, s.w, s.h, s.starX[i], s.starY[i], s.starE[i], 1.6);
    s.background.resize(count);
    for (size_t i = 0; i < count; ++i)
        s.background[i] = static_cast<float>(skyE) + s.stars[i];
    for (int k = 0; k < 2; ++k)
    {
        s.streak[k].assign(count, 0.0f);
        drawStreak(s.streak[k], s.w, s.h, s.seg[k][0], s.seg[k][1], s.seg[k][2], s.seg[k][3], s.streakEPerPx,
                   s.streakSigma);
    }
    s.raws.resize(static_cast<size_t>(s.n));
    s.framesE.resize(static_cast<size_t>(s.n));
    std::vector<float> signal(count);
    for (int f = 0; f < s.n; ++f)
    {
        signal = s.stars;
        for (int k = 0; k < 2; ++k)
            if (f == s.streakFrame[k])
                for (size_t i = 0; i < count; ++i)
                    signal[i] += s.streak[k][i];
        simulateFrame(s.sp, signal.data(), static_cast<uint64_t>(f), s.raws[f]);
        s.framesE[f].resize(count);
        for (size_t i = 0; i < count; ++i)
            s.framesE[f][i] = static_cast<float>(aduToElectrons(s.sp, s.raws[f].adu[i]));
    }
}

struct StackMetrics
{
    double truthFlux = 0;       // electrons in the two streaks (whole image)
    double sigmaFrame = 0;      // measured single-frame background noise, e-
    double sigmaStack = 0;      // measured noise of the stack away from stars and streaks, e-
    double peakResidual = 0;    // max |stack - background| over the streak footprint, e-
    double meanResidual = 0;    // mean (stack - background) over the footprint, e-
    double rejectedFlux = 0;    // sum of the rejected map over the footprint
    double rejectedFluxAll = 0; // sum of the rejected map over the image
    size_t footprint = 0;
};

StackMetrics measureStack(const StackScene &s, const float *stack, const float *rejected)
{
    StackMetrics m;
    const size_t count = static_cast<size_t>(s.w) * s.h;
    // Frame 0 has no streak: its difference from the truth, away from the stars, is the frame noise.
    double sf = 0, ss = 0, sm = 0;
    size_t nf = 0;
    double peak = 0, sumRes = 0;
    for (size_t i = 0; i < count; ++i)
    {
        const double streak = static_cast<double>(s.streak[0][i]) + s.streak[1][i];
        m.truthFlux += streak;
        if (rejected)
            m.rejectedFluxAll += rejected[i];
        const double res = static_cast<double>(stack[i]) - s.background[i];
        if (streak > 1.0)
        {
            ++m.footprint;
            sumRes += res;
            peak = std::max(peak, std::fabs(res));
            if (rejected)
                m.rejectedFlux += rejected[i];
        }
        else if (s.stars[i] < 0.01f && streak < 1e-6)
        {
            const double d = static_cast<double>(s.framesE[0][i]) - s.background[i];
            sf += d * d;
            ss += res * res;
            sm += res;
            ++nf;
        }
    }
    m.sigmaFrame = std::sqrt(sf / nf);
    m.sigmaStack = std::sqrt(ss / nf - (sm / nf) * (sm / nf));
    m.peakResidual = peak;
    m.meanResidual = m.footprint ? sumRes / m.footprint : 0.0;
    return m;
}

struct StackResults
{
    std::vector<float> mean, clip, clipRejected, live, liveRejected, liveModel, liveModelRejected;
    std::vector<uint16_t> clipKept;
    StackMetrics mMean, mClip, mLive, mLiveModel;
    uint64_t liveRejectedSamples = 0, liveModelRejectedSamples = 0;
};

void runStacks(const StackScene &s, StackResults &r)
{
    const size_t count = static_cast<size_t>(s.w) * s.h;
    std::vector<const float *> ptrs;
    for (const std::vector<float> &f : s.framesE)
        ptrs.push_back(f.data());

    r.mean.resize(count);
    stackMean(ptrs.data(), s.n, count, r.mean.data(), 4);
    r.mMean = measureStack(s, r.mean.data(), nullptr);

    SigmaClipParams cp;
    cp.threads = 4;
    r.clip.resize(count);
    r.clipRejected.resize(count);
    r.clipKept.resize(count);
    stackSigmaClip(ptrs.data(), s.n, count, cp, r.clip.data(), r.clipRejected.data(), r.clipKept.data());
    r.mClip = measureStack(s, r.clip.data(), r.clipRejected.data());

    // Live, running statistics only: streaks arrive in frames 7 and 13, after the warm-up.
    LiveStack live;
    live.reset(count, LiveStackParams());
    for (int f = 0; f < s.n; ++f)
        live.add(ptrs[f]);
    r.live = live.mean();
    r.liveRejected = live.rejected();
    r.liveRejectedSamples = live.rejectedSamples();
    r.mLive = measureStack(s, r.live.data(), r.liveRejected.data());

    // Live with the noise model, the hard order: a streak in the very first frame and another in the third.
    LiveStackParams lp;
    lp.useNoiseModel = true;
    lp.electronsPerUnit = 1.0;
    lp.readNoiseE = s.sp.readNoiseE;
    LiveStack liveModel;
    liveModel.reset(count, lp);
    liveModel.add(ptrs[s.streakFrame[0]]);
    liveModel.add(ptrs[0]);
    liveModel.add(ptrs[s.streakFrame[1]]);
    for (int f = 1; f < s.n; ++f)
        if (f != s.streakFrame[0] && f != s.streakFrame[1])
            liveModel.add(ptrs[f]);
    r.liveModel = liveModel.mean();
    r.liveModelRejected = liveModel.rejected();
    r.liveModelRejectedSamples = liveModel.rejectedSamples();
    r.mLiveModel = measureStack(s, r.liveModel.data(), r.liveModelRejected.data());
}

// ---------------------------------------------------------------------------------------------------------------
// selftest
// ---------------------------------------------------------------------------------------------------------------

std::string cardAt(const std::vector<uint8_t> &file, size_t index)
{
    return std::string(reinterpret_cast<const char *>(file.data()) + index * 80, 80);
}

// The card whose keyword is `key`, or empty.
std::string findCard(const std::vector<uint8_t> &file, const char *key)
{
    std::string k = key;
    k.resize(8, ' ');
    for (size_t i = 0; (i + 1) * 80 <= file.size(); ++i)
    {
        const std::string c = cardAt(file, i);
        if (c.compare(0, 8, k) == 0)
            return c;
        if (c.compare(0, 8, "END     ") == 0)
            break;
    }
    return {};
}

void testFits()
{
    std::printf("FITS writer\n");
    // 5 x 3 unsigned image, raster rows top-down: value = 1000 * row + column, plus the extremes.
    const int w = 5, h = 3;
    std::vector<uint16_t> img(static_cast<size_t>(w) * h);
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x)
            img[static_cast<size_t>(y) * w + x] = static_cast<uint16_t>(1000 * y + x);
    img[0] = 0;                              // top-left
    img[static_cast<size_t>(w) - 1] = 65535; // top-right
    img[static_cast<size_t>(2) * w] = 32768; // bottom-left

    FitsHeader hd;
    hd.setString("OBJECT", "it's a test", "quote doubled");
    hd.setReal("EXPTIME", 12.5, "[s]");
    hd.setReal("GAIN", 0.1);
    hd.setInt("NFRAMES", -42);
    hd.setBool("TRACKING", true);
    hd.setBool("FLIPPED", false);
    hd.setReal("TINY", 2.0e-8);
    hd.setReal("WHOLE", 3.0);
    hd.setInt("NFRAMES", 20, "replaced");
    hd.setInt("NAXIS1", 999); // reserved: must be ignored
    hd.addComment(std::string(100, 'c'));
    hd.addHistory("made by PhotoTool selftest");

    FitsImageView v;
    v.data = img.data();
    v.type = FitsPixelType::U16;
    v.width = w;
    v.height = h;
    std::vector<uint8_t> file;
    std::string err;
    const bool ok = fitsEncode(v, hd, file, &err);
    check(ok && file.size() == 2880 * 2, "u16 5x3: encoded, %zu bytes (2 blocks of 2880)", file.size());
    if (!ok || file.size() != 2880 * 2)
        return;
    check(cardAt(file, 0).compare(0, 30, "SIMPLE  =                    T") == 0, "card 1 is SIMPLE = T, T in column 30");
    check(cardAt(file, 1).compare(0, 30, "BITPIX  =                   16") == 0, "card 2 is BITPIX = 16");
    check(cardAt(file, 2).compare(0, 30, "NAXIS   =                    2") == 0, "card 3 is NAXIS = 2");
    check(cardAt(file, 3).compare(0, 30, "NAXIS1  =                    5") == 0 &&
              cardAt(file, 4).compare(0, 30, "NAXIS2  =                    3") == 0,
          "NAXIS1 = 5, NAXIS2 = 3 (the user's NAXIS1 card was ignored)");
    check(findCard(file, "BZERO").compare(0, 30, "BZERO   =                32768") == 0, "BZERO = 32768");
    check(findCard(file, "OBJECT").compare(0, 26, "OBJECT  = 'it''s a test' /") == 0, "string card: %s",
          findCard(file, "OBJECT").substr(0, 40).c_str());
    check(findCard(file, "TRACKING").compare(0, 30, "TRACKING=                    T") == 0 &&
              findCard(file, "FLIPPED").compare(0, 30, "FLIPPED =                    F") == 0,
          "logical cards T / F in column 30");
    check(findCard(file, "NFRAMES").compare(0, 30, "NFRAMES =                   20") == 0, "set twice keeps one card: 20");
    const std::string tiny = findCard(file, "TINY");
    check(std::strtod(tiny.c_str() + 10, nullptr) == 2.0e-8, "real card reads back exactly: '%s'",
          tiny.substr(0, 30).c_str());
    check(findCard(file, "WHOLE").substr(10, 20).find('.') != std::string::npos, "a whole real keeps its point: '%s'",
          findCard(file, "WHOLE").substr(0, 30).c_str());
    int comments = 0, ends = 0, history = 0;
    bool allPrintable = true;
    for (size_t i = 0; i < 36; ++i)
    {
        const std::string c = cardAt(file, i);
        comments += c.compare(0, 8, "COMMENT ") == 0;
        history += c.compare(0, 8, "HISTORY ") == 0;
        ends += c.compare(0, 8, "END     ") == 0;
        for (char ch : c)
            allPrintable = allPrintable && ch >= 0x20 && ch <= 0x7E;
    }
    check(comments == 2 && history == 1 && ends == 1 && allPrintable,
          "100-character COMMENT wraps to %d cards, %d HISTORY, %d END, header is printable ASCII", comments, history,
          ends);
    // Data: the first stored row is the raster's BOTTOM row; big-endian; value - 32768.
    auto stored = [&](size_t i) { return static_cast<int>(static_cast<int16_t>((file[2880 + 2 * i] << 8) | file[2880 + 2 * i + 1])); };
    check(stored(0) + 32768 == 32768 && stored(1) + 32768 == 2001, "first stored row is the raster's bottom row (%d, %d)",
          stored(0) + 32768, stored(1) + 32768);
    check(stored(2 * w) + 32768 == 0 && stored(2 * w + 4) + 32768 == 65535,
          "last stored row is the raster's top row; 0 and 65535 survive (%d, %d)", stored(2 * w) + 32768,
          stored(2 * w + 4) + 32768);
    bool padZero = true;
    for (size_t i = 2880 + static_cast<size_t>(w) * h * 2; i < file.size(); ++i)
        padZero = padZero && file[i] == 0;
    check(padZero, "data block padded with zeros");

    // Float, 3 planes.
    std::vector<float> f3(static_cast<size_t>(4) * 2 * 3);
    for (size_t i = 0; i < f3.size(); ++i)
        f3[i] = static_cast<float>(i) + 0.5f;
    f3[4] = 1.5f; // plane 0, bottom row (row 1 of 2), column 0
    FitsImageView vf;
    vf.data = f3.data();
    vf.type = FitsPixelType::F32;
    vf.width = 4;
    vf.height = 2;
    vf.planes = 3;
    std::vector<uint8_t> ff;
    fitsEncode(vf, FitsHeader(), ff, &err);
    check(ff.size() == 2880 * 2 && cardAt(ff, 1).compare(0, 30, "BITPIX  =                  -32") == 0 &&
              cardAt(ff, 2).compare(0, 30, "NAXIS   =                    3") == 0 &&
              cardAt(ff, 5).compare(0, 30, "NAXIS3  =                    3") == 0,
          "f32 4x2x3: BITPIX -32, NAXIS 3, NAXIS3 3");
    check(ff.size() >= 2884 && ff[2880] == 0x3F && ff[2881] == 0xC0 && ff[2882] == 0x00 && ff[2883] == 0x00,
          "float 1.5 is stored big-endian 3F C0 00 00 at the first data byte");

    // The truth sidecar is plain JSON with every field.
    TruthSidecar t;
    t.instrument = "test \"scope\"";
    t.frames.resize(1);
    t.frames[0].streaks.resize(1);
    t.frames[0].streaks[0].id = "44713";
    t.frames[0].stars.resize(1);
    const std::string js = truthToJson(t);
    check(js.find("\"test \\\"scope\\\"\"") != std::string::npos && js.find("\"rate_arcsec_s\"") != std::string::npos &&
              js.find("\"radec_deg\"") != std::string::npos,
          "truth JSON escapes strings and carries streak fields (%zu bytes)", js.size());
}

// The same projection by unit vectors: an independent route to the tangent-plane coordinates.
void tangentByVectors(const WcsParams &p, double ra, double dec, double &xi, double &eta)
{
    const double a0 = p.raDeg * kDeg, d0 = p.decDeg * kDeg, a = ra * kDeg, d = dec * kDeg;
    const double fwd[3] = {std::cos(d0) * std::cos(a0), std::cos(d0) * std::sin(a0), std::sin(d0)};
    const double east[3] = {-std::sin(a0), std::cos(a0), 0.0};
    const double north[3] = {-std::sin(d0) * std::cos(a0), -std::sin(d0) * std::sin(a0), std::cos(d0)};
    const double v[3] = {std::cos(d) * std::cos(a), std::cos(d) * std::sin(a), std::sin(d)};
    const double f = v[0] * fwd[0] + v[1] * fwd[1] + v[2] * fwd[2];
    xi = (v[0] * east[0] + v[1] * east[1] + v[2] * east[2]) / f / kDeg;
    eta = (v[0] * north[0] + v[1] * north[1] + v[2] * north[2]) / f / kDeg;
}

void testWcs()
{
    std::printf("WCS\n");
    for (const WcsCase &c : wcsCases())
    {
        const Wcs w = wcsOf(c);
        double worstRound = 0, worstVec = 0;
        const int n = 17;
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i)
            {
                const double x = 0.5 + c.p.width * (i / (n - 1.0)), y = 0.5 + c.p.height * (j / (n - 1.0));
                double ra, dec, bx = 0, by = 0;
                w.pixelToSky(x, y, ra, dec);
                const bool ok = w.skyToPixel(ra, dec, bx, by);
                worstRound = std::max(worstRound, ok ? std::hypot(bx - x, by - y) : 1e9);
                if (!c.sip)
                {
                    double xi, eta;
                    tangentByVectors(c.p, ra, dec, xi, eta);
                    const double det = w.cd[0][0] * w.cd[1][1] - w.cd[0][1] * w.cd[1][0];
                    const double vx = w.crpix[0] + (w.cd[1][1] * xi - w.cd[0][1] * eta) / det;
                    const double vy = w.crpix[1] + (-w.cd[1][0] * xi + w.cd[0][0] * eta) / det;
                    worstVec = std::max(worstVec, std::hypot(vx - x, vy - y));
                }
            }
        check(worstRound < 1e-6 && worstVec < 1e-6,
              "%-22s %5.1f\"/px  round trip %.2e px, vector route %.2e px over the field", c.name, c.p.arcsecPerPixel,
              worstRound, worstVec);
    }
    // Orientation and scale.
    WcsParams p;
    p.raDeg = 100.0;
    p.decDeg = 30.0;
    p.arcsecPerPixel = 2.0;
    p.width = 1001;
    p.height = 801;
    Wcs w = Wcs::fromBoresight(p);
    double ra, dec, ra2, dec2;
    w.pixelToSky(501.0, 401.0, ra, dec);
    check(std::fabs(ra - 100.0) < 1e-12 && std::fabs(dec - 30.0) < 1e-12, "the centre pixel is the boresight (%.12f, %.12f)",
          ra, dec);
    w.pixelToSky(501.0, 411.0, ra, dec);
    w.pixelToSky(491.0, 401.0, ra2, dec2);
    check(dec > 30.0 && std::fabs(ra - 100.0) < 1e-9 && ra2 > 100.0 && std::fabs((dec - 30.0) * 3600.0 - 20.0) < 1e-6,
          "roll 0: +y is north (10 px = %.6f\"), -x is east (dRA %+.6f deg)", (dec - 30.0) * 3600.0, ra2 - 100.0);
    check(std::fabs(angularSeparationDeg(100.0, 30.0, ra2, dec2) * 3600.0 - 20.0) < 1e-6 &&
              std::fabs(w.arcsecPerPixel() - 2.0) < 1e-12,
          "plate scale: 10 px = %.9f\" at 2\"/px", angularSeparationDeg(100.0, 30.0, ra2, dec2) * 3600.0);
    p.rollDeg = 90.0;
    w = Wcs::fromBoresight(p);
    w.pixelToSky(501.0, 411.0, ra, dec);
    check(ra > 100.0 && std::fabs(dec - 30.0) < 1e-6, "roll 90: +y is east (dRA %+.6f deg, dDec %+.2e)", ra - 100.0,
          dec - 30.0);
    p.rollDeg = 0.0;
    p.flipX = true;
    w = Wcs::fromBoresight(p);
    w.pixelToSky(511.0, 401.0, ra, dec);
    check(ra > 100.0, "flipX: +x is east (dRA %+.6f deg)", ra - 100.0);
    double x = -1, y = -1;
    check(!w.skyToPixel(280.0, -30.0, x, y) && x == -1 && !w.skyToPixel(190.0, 0.0, x, y),
          "directions 90 deg or more off the boresight have no pixel");
    double rx, ry, fx, fy;
    Wcs::rasterToFits(0.5, 0.5, 801, fx, fy);
    Wcs::fitsToRaster(fx, fy, 801, rx, ry);
    check(fx == 1.0 && fy == 801.0 && rx == 0.5 && ry == 0.5, "raster top-left pixel centre (0.5, 0.5) is FITS (1, %g)", fy);
    w.rasterToSky(500.5, 400.5, ra, dec);
    const bool back = w.skyToRaster(ra, dec, rx, ry);
    check(back && std::fabs(ra - 100.0) < 1e-12 && std::fabs(dec - 30.0) < 1e-12 && std::fabs(rx - 500.5) < 1e-9 &&
              std::fabs(ry - 400.5) < 1e-9,
          "rasterToSky / skyToRaster: the raster centre (500.5, 400.5) of 1001 x 801 is the boresight and comes back");
}

struct Moments
{
    double mean = 0, var = 0;
    size_t n = 0;
};

Moments momentsE(const RawFrame &f, const SensorParams &p)
{
    Moments m;
    m.n = f.adu.size();
    double s = 0;
    for (uint16_t a : f.adu)
        s += aduToElectrons(p, a);
    m.mean = s / m.n;
    double ss = 0;
    for (uint16_t a : f.adu)
    {
        const double d = aduToElectrons(p, a) - m.mean;
        ss += d * d;
    }
    m.var = ss / (m.n - 1);
    return m;
}

// Pearson chi-square of the sensor's raw counts (read noise off, gain 1) against the Poisson pmf.
void poissonChiSquare(double lambda, double threshold, const char *label)
{
    SensorParams p;
    p.width = 2048;
    p.height = 1024;
    p.fullWellE = 60000.0;
    p.readNoise = false;
    p.gaussianThreshold = threshold;
    p.seed = 77;
    p.threads = 4;
    std::vector<float> flat(static_cast<size_t>(p.width) * p.height, static_cast<float>(lambda));
    RawFrame f;
    simulateFrame(p, flat.data(), 0, f);
    const int kMax = static_cast<int>(lambda + 12.0 * std::sqrt(lambda) + 20.0);
    std::vector<double> hist(static_cast<size_t>(kMax) + 1, 0.0), expect(static_cast<size_t>(kMax) + 1, 0.0);
    for (uint16_t a : f.adu)
        hist[std::min<int>(a, kMax)] += 1.0;
    const double N = static_cast<double>(f.adu.size());
    double cum = 0;
    for (int k = 0; k < kMax; ++k)
    {
        expect[k] = N * std::exp(k * std::log(lambda) - lambda - std::lgamma(k + 1.0));
        cum += expect[k];
    }
    expect[kMax] = std::max(N - cum, 0.0);
    // Merge bins from both ends until each holds at least 10 expected.
    double chi = 0;
    int dof = -1;
    double eAcc = 0, oAcc = 0;
    for (int k = 0; k <= kMax; ++k)
    {
        eAcc += expect[k];
        oAcc += hist[k];
        double rest = 0;
        for (int j = k + 1; j <= kMax && rest < 10.0; ++j)
            rest += expect[j];
        if (eAcc >= 10.0 && (rest >= 10.0 || k == kMax))
        {
            chi += (oAcc - eAcc) * (oAcc - eAcc) / eAcc;
            ++dof;
            eAcc = oAcc = 0;
        }
    }
    if (eAcc > 0)
    {
        chi += (oAcc - eAcc) * (oAcc - eAcc) / eAcc;
        ++dof;
    }
    const double limit = dof + 4.0 * std::sqrt(2.0 * dof);
    check(chi < limit, "%s: chi-square %.1f for %d degrees of freedom (limit %.1f) over %.0f pixels", label, chi, dof,
          limit, N);
}

void noiseCase(double signalE, double readE, double gain, const char *label)
{
    SensorParams p;
    p.width = 2048;
    p.height = 1024;
    p.exposureS = 10.0;
    p.darkEPerS = 0.05;
    p.readNoiseE = readE;
    p.gainEPerAdu = gain;
    p.biasAdu = 500.0;
    p.fullWellE = 50000.0;
    p.seed = 12345;
    p.threads = 4;
    std::vector<float> flat(static_cast<size_t>(p.width) * p.height, static_cast<float>(signalE));
    RawFrame f;
    const auto t0 = std::chrono::steady_clock::now();
    simulateFrame(p, flat.data(), 3, f);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    const Moments m = momentsE(f, p);
    const double lambda = signalE + p.darkEPerS * p.exposureS;
    const bool gaussian = lambda >= p.gaussianThreshold;
    // Model: shot + read, plus the two rounding terms the chain really has (1/12 ADU^2 from the quantiser, and
    // 1/12 e-^2 from rounding the Gaussian approximation to whole electrons).
    const double var = lambda + readE * readE + gain * gain / 12.0 + (gaussian ? 1.0 / 12.0 : 0.0);
    const double N = static_cast<double>(m.n);
    const double seMean = std::sqrt(var / N);
    const double seVar = std::sqrt((2.0 * var * var + lambda) / N); // fourth cumulant of a Poisson is lambda
    const double zMean = (m.mean - lambda) / seMean, zVar = (m.var - var) / seVar;
    check(std::fabs(zMean) < 4.0 && std::fabs(zVar) < 4.0,
          "%s: N %.0f  mean %.5f e- (model %.5f, %+.2f sigma)  variance %.5f e-^2 (model %.5f = %.2f + %.2f^2 + rounding, "
          "%+.2f sigma)  [%s, %.0f ms, 4 threads]",
          label, N, m.mean, lambda, zMean, m.var, var, lambda, readE, zVar, gaussian ? "Gaussian branch" : "exact Poisson",
          ms);
}

void testSensor()
{
    std::printf("Sensor model\n");
    noiseCase(2.0, 1.5, 0.1, "flat 2 e-");
    noiseCase(200.0, 1.5, 0.25, "flat 200 e-");
    noiseCase(20000.0, 3.0, 1.0, "flat 20000 e-");
    poissonChiSquare(2.5, 1000.0, "Poisson(2.5), inversion");
    poissonChiSquare(29.5, 1000.0, "Poisson(29.5), inversion");
    poissonChiSquare(30.5, 1000.0, "Poisson(30.5), PTRS");
    poissonChiSquare(200.0, 1000.0, "Poisson(200), PTRS");
    poissonChiSquare(999.0, 1000.0, "Poisson(999), PTRS");

    // The deterministic tail: noise off, a ramp through the full well and through the ADC ceiling.
    for (int pass = 0; pass < 2; ++pass)
    {
        SensorParams p;
        p.width = 4096;
        p.height = 4;
        p.fullWellE = 8000.0;
        p.gainEPerAdu = pass == 0 ? 2.2 : 1.5;
        p.biasAdu = 100.0;
        p.bitDepth = 12;
        p.shotNoise = false;
        p.readNoise = false;
        p.readNoiseE = 7.0;
        std::vector<float> ramp(static_cast<size_t>(p.width) * p.height);
        for (int y = 0; y < p.height; ++y)
            for (int x = 0; x < p.width; ++x)
                ramp[static_cast<size_t>(y) * p.width + x] = 2.5f * x + 0.25f * y;
        RawFrame f;
        simulateFrame(p, ramp.data(), 0, f);
        size_t bad = 0, atWell = 0, atCeil = 0;
        int maxAdu = 0;
        for (size_t i = 0; i < ramp.size(); ++i)
        {
            const double e = std::min(static_cast<double>(ramp[i]), 8000.0);
            double want = std::floor(100.0 + e * (1.0 / p.gainEPerAdu) + 0.5);
            want = std::min(want, 4095.0);
            bad += f.adu[i] != static_cast<uint16_t>(want);
            atWell += ramp[i] >= 8000.0f;
            atCeil += f.adu[i] == 4095;
            maxAdu = std::max<int>(maxAdu, f.adu[i]);
        }
        const int wellAdu = static_cast<int>(std::min(std::floor(100.0 + 8000.0 / p.gainEPerAdu + 0.5), 4095.0));
        check(bad == 0 && maxAdu == wellAdu && f.saturated >= atWell,
              "ramp, gain %.1f e-/ADU, 12 bit: %zu of %zu pixels differ from floor(bias + min(e, FW)/gain + 0.5); max ADU %d "
              "(expected %d), %zu px at the well, %zu at 4095, saturated counter %llu",
              p.gainEPerAdu, bad, ramp.size(), maxAdu, wellAdu, atWell, atCeil,
              static_cast<unsigned long long>(f.saturated));
    }
    {
        // With the noise ON, a pixel far over the full well still reads exactly the clipped value.
        SensorParams p;
        p.width = 256;
        p.height = 256;
        p.fullWellE = 51000.0;
        p.gainEPerAdu = 0.8;
        p.biasAdu = 300.0;
        p.readNoiseE = 4.0;
        std::vector<float> flat(static_cast<size_t>(p.width) * p.height, 2.0e5f);
        RawFrame f;
        simulateFrame(p, flat.data(), 0, f);
        size_t bad = 0;
        for (uint16_t a : f.adu)
            bad += a != 64050; // 300 + 51000 / 0.8
        check(bad == 0 && f.saturated == f.adu.size() && electronsToAdu(p, 1e9) == 64050 && electronsToAdu(p, 0.0) == 300 &&
                  electronsToAdu(p, -1e9) == 0,
              "saturated flat with noise on: every pixel = 64050 ADU = 300 + 51000/0.8 (%zu differ), counter %llu of %zu",
              bad, static_cast<unsigned long long>(f.saturated), f.adu.size());
    }
    {
        // Determinism, the Bayer mosaic and the hot-pixel map.
        SensorParams p;
        p.width = 640;
        p.height = 480;
        p.bands = 3;
        p.bayerRggb = true;
        p.exposureS = 30.0;
        p.darkEPerS = 0.02;
        p.readNoiseE = 1.2;
        p.gainEPerAdu = 0.25;
        p.biasAdu = 256.0;
        p.fullWellE = 15000.0;
        p.hotPixelFraction = 1e-3;
        p.hotPixelEPerS = 40.0;
        p.seed = 99;
        const size_t plane = static_cast<size_t>(p.width) * p.height;
        std::vector<float> rgb(plane * 3);
        for (size_t i = 0; i < plane; ++i)
        {
            rgb[i] = 1000.0f;
            rgb[plane + i] = 2000.0f;
            rgb[2 * plane + i] = 3000.0f;
        }
        RawFrame a, b, c4, other, next;
        simulateFrame(p, rgb.data(), 5, a);
        simulateFrame(p, rgb.data(), 5, b);
        p.threads = 4;
        simulateFrame(p, rgb.data(), 5, c4);
        simulateFrame(p, rgb.data(), 6, next);
        p.seed = 100;
        simulateFrame(p, rgb.data(), 5, other);
        p.seed = 99;
        size_t diffSeed = 0, diffFrame = 0;
        for (size_t i = 0; i < plane; ++i)
        {
            diffSeed += a.adu[i] != other.adu[i];
            diffFrame += a.adu[i] != next.adu[i];
        }
        FitsImageView v;
        v.data = a.adu.data();
        v.width = p.width;
        v.height = p.height;
        std::vector<uint8_t> fa, fb;
        fitsEncode(v, FitsHeader(), fa);
        v.data = b.adu.data();
        fitsEncode(v, FitsHeader(), fb);
        check(a.adu == b.adu && fa == fb && a.adu == c4.adu,
              "same seed and frame: identical frame and identical FITS bytes (%zu), also with 4 threads", fa.size());
        check(diffSeed > plane / 2 && diffFrame > plane / 2,
              "another seed changes %.1f%% of the pixels, the next frame index %.1f%%", 100.0 * diffSeed / plane,
              100.0 * diffFrame / plane);
        // Bayer: the mean of each colour site, in electrons, away from hot pixels.
        double sum[4] = {0, 0, 0, 0};
        size_t cnt[4] = {0, 0, 0, 0}, hot = 0;
        double hotExcess = 0;
        for (int y = 0; y < p.height; ++y)
            for (int x = 0; x < p.width; ++x)
            {
                const double e = aduToElectrons(p, a.adu[static_cast<size_t>(y) * p.width + x]);
                const double rate = hotPixelRate(p, x, y);
                const int site = (y & 1) * 2 + (x & 1);
                if (rate > 0)
                {
                    ++hot;
                    hotExcess += e - (site == 0 ? 1000.0 : (site == 3 ? 3000.0 : 2000.0));
                    continue;
                }
                sum[site] += e;
                ++cnt[site];
            }
        const double dark = p.darkEPerS * p.exposureS;
        check(std::fabs(sum[0] / cnt[0] - 1000.0 - dark) < 1.0 && std::fabs(sum[1] / cnt[1] - 2000.0 - dark) < 1.0 &&
                  std::fabs(sum[2] / cnt[2] - 2000.0 - dark) < 1.0 && std::fabs(sum[3] / cnt[3] - 3000.0 - dark) < 1.0,
              "RGGB mosaic site means (e-): R %.2f  G %.2f  G %.2f  B %.2f  (planes 1000 / 2000 / 3000 + %.1f dark)",
              sum[0] / cnt[0], sum[1] / cnt[1], sum[2] / cnt[2], sum[3] / cnt[3], dark);
        const double hotShare = static_cast<double>(hot) / plane;
        check(hot > 0 && std::fabs(hotShare - 1e-3) < 4.0 * std::sqrt(1e-3 / plane) &&
                  std::fabs(hotExcess / hot - 40.0 * 30.0) < 4.0 * 1200.0 / std::sqrt(static_cast<double>(hot)),
              "hot pixels: %zu of %zu (%.3e, asked 1e-3), mean excess %.0f e- (model %.0f = 40 e-/s x 30 s, clipped at the well)",
              hot, plane, hotShare, hotExcess / hot, 1200.0);
        // Three full planes (no mosaic): each plane carries its own band.
        p.bayerRggb = false;
        p.hotPixelFraction = 0.0;
        RawFrame full;
        simulateFrame(p, rgb.data(), 5, full);
        double pm[3] = {0, 0, 0};
        for (int b = 0; b < 3; ++b)
        {
            for (size_t i = 0; i < plane; ++i)
                pm[b] += aduToElectrons(p, full.adu[b * plane + i]);
            pm[b] /= static_cast<double>(plane);
        }
        check(full.planes == 3 && full.adu.size() == 3 * plane && std::fabs(pm[0] - 1000.0 - dark) < 0.5 &&
                  std::fabs(pm[1] - 2000.0 - dark) < 0.5 && std::fabs(pm[2] - 3000.0 - dark) < 0.5,
              "3 bands without a mosaic: 3 planes out, means %.2f / %.2f / %.2f e-", pm[0], pm[1], pm[2]);
        check(std::strcmp(bayerPatternBottomUp(480), "GBRG") == 0 && std::strcmp(bayerPatternBottomUp(481), "RGGB") == 0,
              "BAYERPAT as stored bottom-up: GBRG for an even height, RGGB for an odd one");
    }
}

void printStackMetrics(const char *name, const StackMetrics &m)
{
    std::printf("    %-26s peak |residual| %8.2f e- = %6.2f sigma_frame   mean residual %+7.3f e-   stack noise %.3f e-\n",
                name, m.peakResidual, m.peakResidual / m.sigmaFrame, m.meanResidual, m.sigmaStack);
}

void testStack()
{
    std::printf("Stack\n");
    StackScene s;
    buildStackScene(s);
    StackResults r;
    runStacks(s, r);
    const double sf = r.mMean.sigmaFrame;
    std::printf("    20 frames 512 x 512, sky 400 e-, streak peak 2000 e- in frames 7 and 13; frame noise %.3f e- "
                "(model %.3f), streak flux %.0f e-, footprint %zu px\n",
                sf, s.sigmaModel, r.mMean.truthFlux, r.mMean.footprint);
    printStackMetrics("plain mean", r.mMean);
    printStackMetrics("kappa-sigma clip", r.mClip);
    printStackMetrics("live stack", r.mLive);
    printStackMetrics("live + noise model", r.mLiveModel);
    check(std::fabs(sf / s.sigmaModel - 1.0) < 0.01, "frame background noise %.3f e- matches the sensor model %.3f e-", sf,
          s.sigmaModel);
    check(r.mMean.peakResidual > 3.0 * sf, "plain mean keeps the streak: peak residual %.1f e- = %.2f sigma_frame (> 3)",
          r.mMean.peakResidual, r.mMean.peakResidual / sf);
    check(r.mClip.peakResidual < 3.0 * sf && std::fabs(r.mClip.meanResidual) < 3.0 * r.mClip.sigmaStack,
          "sigma clip removes it: peak residual %.1f e- = %.2f sigma_frame (< 3), mean residual on the streak %+.3f e- = "
          "%+.2f sigma_stack",
          r.mClip.peakResidual, r.mClip.peakResidual / sf, r.mClip.meanResidual, r.mClip.meanResidual / r.mClip.sigmaStack);
    const double ratio = r.mClip.rejectedFlux / r.mClip.truthFlux;
    check(std::fabs(ratio - 1.0) < 0.05,
          "rejected-light map holds the streak flux: %.0f of %.0f e- on the footprint = %.4f (whole image %.4f)",
          r.mClip.rejectedFlux, r.mClip.truthFlux, ratio, r.mClip.rejectedFluxAll / r.mClip.truthFlux);
    // The identity sum(frames) = N * stack + rejected, per pixel.
    double worstIdentity = 0;
    size_t clippedSamples = 0;
    const size_t count = static_cast<size_t>(s.w) * s.h;
    for (size_t i = 0; i < count; ++i)
    {
        double tot = 0;
        for (int f = 0; f < s.n; ++f)
            tot += s.framesE[f][i];
        worstIdentity = std::max(worstIdentity, std::fabs(tot - s.n * static_cast<double>(r.clip[i]) - r.clipRejected[i]));
        clippedSamples += static_cast<size_t>(s.n - r.clipKept[i]);
    }
    check(worstIdentity < 0.05, "sum of frames = N x stack + rejected per pixel, worst %.4f e- (float storage); %.3f%% of "
                                "all samples clipped",
          worstIdentity, 100.0 * clippedSamples / (static_cast<double>(count) * s.n));
    check(r.mClip.sigmaStack < 1.05 * sf / std::sqrt(static_cast<double>(s.n)),
          "clipped stack noise %.3f e- vs ideal %.3f e- (frame / sqrt(20))", r.mClip.sigmaStack,
          sf / std::sqrt(static_cast<double>(s.n)));
    const double liveRatio = r.mLive.rejectedFlux / r.mLive.truthFlux;
    check(r.mLive.peakResidual < 3.0 * sf && std::fabs(liveRatio - 1.0) < 0.05,
          "live stack (running mean + variance only): peak residual %.2f sigma_frame, rejected flux ratio %.4f, %llu samples "
          "rejected",
          r.mLive.peakResidual / sf, liveRatio, static_cast<unsigned long long>(r.liveRejectedSamples));
    const double modelRatio = r.mLiveModel.rejectedFlux / r.mLiveModel.truthFlux;
    check(r.mLiveModel.peakResidual < 3.0 * sf && std::fabs(modelRatio - 1.0) < 0.05,
          "live stack + noise model, streaks in frames 1 and 3 of the feed: peak residual %.2f sigma_frame, rejected flux "
          "ratio %.4f",
          r.mLiveModel.peakResidual / sf, modelRatio);
}

int selftest()
{
    testFits();
    testWcs();
    testSensor();
    testStack();
    std::printf("%d checks, %d failed\n", g_checks, g_failures);
    return g_failures;
}

// ---------------------------------------------------------------------------------------------------------------
// demo
// ---------------------------------------------------------------------------------------------------------------

bool g_demoOk = true;

void writeU16(const std::filesystem::path &path, const std::vector<uint16_t> &img, int w, int h, int planes,
              const FitsHeader &hd)
{
    std::string err;
    if (!fitsWriteU16(path, img.data(), w, h, planes, hd, &err))
    {
        std::fprintf(stderr, "%s\n", err.c_str());
        g_demoOk = false;
    }
}

void writeF32(const std::filesystem::path &path, const std::vector<float> &img, int w, int h, int planes,
              const FitsHeader &hd)
{
    std::string err;
    if (!fitsWriteF32(path, img.data(), w, h, planes, hd, &err))
    {
        std::fprintf(stderr, "%s\n", err.c_str());
        g_demoOk = false;
    }
}

void sensorCards(FitsHeader &hd, const SensorParams &p)
{
    hd.setString("BUNIT", "adu");
    hd.setReal("EXPTIME", p.exposureS, "[s]");
    hd.setReal("GAIN", p.gainEPerAdu, "[e-/adu]");
    hd.setReal("RDNOISE", p.readNoiseE, "[e-]");
    hd.setReal("DARKCUR", p.darkEPerS, "[e-/px/s]");
    hd.setReal("FULLWELL", p.fullWellE, "[e-]");
    hd.setReal("PEDESTAL", p.biasAdu, "[adu] bias offset");
    hd.setInt("BITDEPTH", p.bitDepth);
    hd.setInt("SEED", static_cast<long long>(p.seed));
}

FILE *openForWrite(const std::filesystem::path &path)
{
#ifdef _WIN32
    FILE *f = nullptr;
    return _wfopen_s(&f, path.wstring().c_str(), L"wb") == 0 ? f : nullptr;
#else
    return std::fopen(path.string().c_str(), "wb");
#endif
}

int demo(const std::filesystem::path &dir)
{
    std::error_code ec;
    std::filesystem::create_directories(dir / "subs", ec);
    FILE *mf = openForWrite(dir / "manifest.json");
    if (!mf)
    {
        std::fprintf(stderr, "cannot write into %s\n", dir.string().c_str());
        return 2;
    }
    std::fprintf(mf, "{\n");

    // ---- Test patterns: every pixel known ----
    {
        const int w = 37, h = 23;
        std::vector<uint16_t> img(static_cast<size_t>(w) * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                img[static_cast<size_t>(y) * w + x] = static_cast<uint16_t>((x * 1771 + y * 2851) & 0xFFFF);
        img[0] = 0;
        img[static_cast<size_t>(w) - 1] = 65535;
        img[static_cast<size_t>(h - 1) * w] = 32768;
        img[static_cast<size_t>(h) * w - 1] = 32767;
        FitsHeader hd;
        hd.setString("OBJECT", "it's a test", "a quote in a string");
        hd.setString("INSTRUME", "PhotoTool demo");
        hd.setReal("EXPTIME", 12.5, "[s]");
        hd.setReal("GAIN", 0.25, "[e-/adu]");
        hd.setReal("SKYRATE", 2.0e-8);
        hd.setReal("BIGNUM", -1.234567890123456e+25);
        hd.setInt("NFRAMES", 20);
        hd.setInt("NEGINT", -123456789012LL);
        hd.setBool("TRACKING", true);
        hd.setBool("FLIPPED", false);
        hd.setString("DATE-OBS", "2040-12-08T03:14:15.926");
        hd.setString("EMPTY", "");
        hd.addComment("Raster rows are written bottom-up: FITS row 1 is the bottom of the picture. This comment is long "
                      "enough to need a second card.");
        hd.addHistory("PhotoTool demo pattern");
        writeU16(dir / "pattern_u16.fits", img, w, h, 1, hd);
        std::fprintf(mf,
                     "  \"pattern_u16\": {\"file\": \"pattern_u16.fits\", \"width\": %d, \"height\": %d, \"mul_x\": 1771, "
                     "\"mul_y\": 2851,\n    \"corners_raster\": {\"top_left\": 0, \"top_right\": 65535, \"bottom_left\": 32768, "
                     "\"bottom_right\": 32767},\n    \"header\": {\"OBJECT\": \"it's a test\", \"INSTRUME\": \"PhotoTool demo\", "
                     "\"EXPTIME\": 12.5, \"GAIN\": 0.25, \"SKYRATE\": 2.0e-8, \"BIGNUM\": -1.234567890123456e+25, "
                     "\"NFRAMES\": 20, \"NEGINT\": -123456789012, \"TRACKING\": true, \"FLIPPED\": false, "
                     "\"DATE-OBS\": \"2040-12-08T03:14:15.926\", \"EMPTY\": \"\"}},\n",
                     w, h);

        // Signed 16-bit, no BZERO.
        std::vector<uint16_t> simg(static_cast<size_t>(w) * h);
        for (int y = 0; y < h; ++y)
            for (int x = 0; x < w; ++x)
                simg[static_cast<size_t>(y) * w + x] = static_cast<uint16_t>(static_cast<int16_t>(x * 100 - y * 1000));
        FitsImageView sv;
        sv.data = simg.data();
        sv.type = FitsPixelType::I16;
        sv.width = w;
        sv.height = h;
        std::string err;
        g_demoOk = fitsWrite(dir / "pattern_i16.fits", sv, FitsHeader(), &err) && g_demoOk;
        std::fprintf(mf, "  \"pattern_i16\": {\"file\": \"pattern_i16.fits\", \"width\": %d, \"height\": %d},\n", w, h);
    }
    {
        const int w = 31, h = 17;
        const size_t plane = static_cast<size_t>(w) * h;
        std::vector<float> img(plane * 3);
        for (int p = 0; p < 3; ++p)
            for (int y = 0; y < h; ++y)
                for (int x = 0; x < w; ++x)
                    img[p * plane + static_cast<size_t>(y) * w + x] = 1000.0f * p + 10.0f * y + 0.25f * x;
        img[0] = 2.0e-8f;         // plane 0, top-left: under a half-float's smallest value
        img[plane + 1] = -3.5f;   // plane 1, top row, second column
        img[2 * plane + plane - 1] = 1.0e30f; // plane 2, bottom-right
        FitsHeader hd;
        hd.setString("BUNIT", "electron");
        hd.setString("CSPACE", "RGB");
        writeF32(dir / "pattern_f32_rgb.fits", img, w, h, 3, hd);
        std::fprintf(mf,
                     "  \"pattern_f32_rgb\": {\"file\": \"pattern_f32_rgb.fits\", \"width\": %d, \"height\": %d, \"planes\": 3,\n"
                     "    \"specials_raster\": [[0, 0, 0, 2.0e-8], [1, 1, 0, -3.5], [2, %d, %d, 1.0e30]]},\n",
                     w, h, w - 1, h - 1);
    }

    // ---- WCS cases ----
    std::fprintf(mf, "  \"wcs\": [\n");
    {
        const std::vector<WcsCase> cases = wcsCases();
        for (size_t ci = 0; ci < cases.size(); ++ci)
        {
            const WcsCase &c = cases[ci];
            const Wcs w = wcsOf(c);
            FitsHeader hd;
            w.writeCards(hd);
            hd.setInt("IMGW", c.p.width, "the frame this WCS describes");
            hd.setInt("IMGH", c.p.height);
            const std::vector<uint16_t> stub(16, 0);
            const std::string file = std::string("wcs_") + c.name + ".fits";
            writeU16(dir / file, stub, 4, 4, 1, hd);
            std::fprintf(mf,
                         "    {\"name\": \"%s\", \"file\": \"%s\", \"arcsec_per_px\": %.6f, \"width\": %d, \"height\": %d, "
                         "\"sip\": %s, \"ra\": %.6f, \"dec\": %.6f,\n     \"points\": [",
                         c.name, file.c_str(), c.p.arcsecPerPixel, c.p.width, c.p.height, c.sip ? "true" : "false",
                         c.p.raDeg, c.p.decDeg);
            const int n = 9;
            bool first = true;
            for (int j = 0; j < n; ++j)
                for (int i = 0; i < n; ++i)
                {
                    // Pixel edges to pixel edges, plus points off the grid's symmetry.
                    const double gx = 0.5 + c.p.width * (i / (n - 1.0)) + (i > 0 && i < n - 1 ? 0.137 * j : 0.0);
                    const double gy = 0.5 + c.p.height * (j / (n - 1.0)) - (j > 0 && j < n - 1 ? 0.291 * i : 0.0);
                    double ra, dec, x = 0, y = 0;
                    w.pixelToSky(gx, gy, ra, dec);
                    // The table holds skyToPixel of the PRINTED sky position, so the reader has the same input.
                    char buf[80];
                    std::snprintf(buf, sizeof(buf), "%.15f %.15f", ra, dec);
                    char *endp = nullptr;
                    const double raP = std::strtod(buf, &endp);
                    const double decP = std::strtod(endp, nullptr);
                    if (!w.skyToPixel(raP, decP, x, y))
                        continue;
                    std::fprintf(mf, "%s[%.15f, %.15f, %.9f, %.9f, %.9f, %.9f]", first ? "" : ", ", raP, decP, x, y, gx,
                                 gy);
                    first = false;
                }
            std::fprintf(mf, "]}%s\n", ci + 1 < cases.size() ? "," : "");
        }
    }
    std::fprintf(mf, "  ],\n");

    // ---- Flat fields for the noise statistics ----
    std::fprintf(mf, "  \"noise\": [\n");
    {
        const double signal[3] = {2.0, 200.0, 20000.0};
        const double read[3] = {1.5, 1.5, 3.0};
        const double gain[3] = {0.1, 0.25, 1.0};
        const char *names[3] = {"flat_2e.fits", "flat_200e.fits", "flat_20000e.fits"};
        for (int k = 0; k < 3; ++k)
        {
            SensorParams p;
            p.width = 2048;
            p.height = 1024;
            p.exposureS = 10.0;
            p.darkEPerS = 0.05;
            p.readNoiseE = read[k];
            p.gainEPerAdu = gain[k];
            p.biasAdu = 500.0;
            p.fullWellE = 50000.0;
            p.seed = 4242 + k;
            p.threads = 4;
            std::vector<float> flat(static_cast<size_t>(p.width) * p.height, static_cast<float>(signal[k]));
            RawFrame f;
            simulateFrame(p, flat.data(), 0, f);
            FitsHeader hd;
            sensorCards(hd, p);
            hd.setReal("SIGNAL", signal[k], "[e-] mean signal of the flat");
            writeU16(dir / names[k], f.adu, p.width, p.height, 1, hd);
            const double lambda = signal[k] + p.darkEPerS * p.exposureS;
            std::fprintf(mf,
                         "    {\"file\": \"%s\", \"signal_e\": %.1f, \"dark_e_per_s\": %.3f, \"exposure_s\": %.1f, \"read_e\": %.2f, "
                         "\"gain\": %.3f, \"bias\": %.1f, \"gaussian_branch\": %s, \"pixels\": %d}%s\n",
                         names[k], signal[k], p.darkEPerS, p.exposureS, read[k], gain[k], p.biasAdu,
                         lambda >= p.gaussianThreshold ? "true" : "false", p.width * p.height, k < 2 ? "," : "");
        }
    }
    std::fprintf(mf, "  ],\n");

    // ---- Noise-free ramps: the clip and the ADU conversion, exact ----
    std::fprintf(mf, "  \"ramps\": [\n");
    for (int pass = 0; pass < 2; ++pass)
    {
        SensorParams p;
        p.width = 4096;
        p.height = 4;
        p.fullWellE = 8000.0;
        p.gainEPerAdu = pass == 0 ? 2.2 : 1.5;
        p.biasAdu = 100.0;
        p.bitDepth = 12;
        p.shotNoise = false;
        p.readNoise = false;
        std::vector<float> ramp(static_cast<size_t>(p.width) * p.height);
        for (int y = 0; y < p.height; ++y)
            for (int x = 0; x < p.width; ++x)
                ramp[static_cast<size_t>(y) * p.width + x] = 2.5f * x + 0.25f * y;
        RawFrame f;
        simulateFrame(p, ramp.data(), 0, f);
        FitsHeader hd;
        sensorCards(hd, p);
        const char *name = pass == 0 ? "ramp_gain2p2.fits" : "ramp_gain1p5.fits";
        writeU16(dir / name, f.adu, p.width, p.height, 1, hd);
        std::fprintf(mf,
                     "    {\"file\": \"%s\", \"width\": %d, \"height\": %d, \"e_per_x\": 2.5, \"e_per_raster_y\": 0.25, "
                     "\"full_well_e\": %.1f, \"gain\": %.17g, \"bias\": %.1f, \"bit_depth\": %d}%s\n",
                     name, p.width, p.height, p.fullWellE, p.gainEPerAdu, p.biasAdu, p.bitDepth, pass == 0 ? "," : "");
    }
    std::fprintf(mf, "  ],\n");

    // ---- Bayer, noise-free: which plane each raster site reads ----
    {
        SensorParams p;
        p.width = 64;
        p.height = 48;
        p.bands = 3;
        p.bayerRggb = true;
        p.shotNoise = false;
        p.readNoise = false;
        const size_t plane = static_cast<size_t>(p.width) * p.height;
        std::vector<float> rgb(plane * 3);
        for (int b = 0; b < 3; ++b)
            for (int y = 0; y < p.height; ++y)
                for (int x = 0; x < p.width; ++x)
                    rgb[b * plane + static_cast<size_t>(y) * p.width + x] = 1000.0f * (b + 1) + x + 10.0f * y;
        RawFrame f;
        simulateFrame(p, rgb.data(), 0, f);
        FitsHeader hd;
        sensorCards(hd, p);
        hd.setString("BAYERPAT", bayerPatternBottomUp(p.height), "as stored: FITS row 1 (the bottom) first");
        hd.setString("ROWORDER", "BOTTOM-UP");
        writeU16(dir / "bayer_noiseless.fits", f.adu, p.width, p.height, 1, hd);
        std::fprintf(mf,
                     "  \"bayer\": {\"file\": \"bayer_noiseless.fits\", \"width\": %d, \"height\": %d, \"bayerpat\": \"%s\"},\n",
                     p.width, p.height, bayerPatternBottomUp(p.height));
    }

    // ---- A colour sub as three 16-bit planes ----
    {
        SensorParams p;
        p.width = 96;
        p.height = 64;
        p.bands = 3;
        p.exposureS = 5.0;
        p.readNoiseE = 2.0;
        p.gainEPerAdu = 0.5;
        p.biasAdu = 200.0;
        p.seed = 7;
        const size_t plane = static_cast<size_t>(p.width) * p.height;
        std::vector<float> rgb(plane * 3);
        for (int b = 0; b < 3; ++b)
            for (size_t i = 0; i < plane; ++i)
                rgb[b * plane + i] = 1000.0f * (b + 1);
        RawFrame f;
        simulateFrame(p, rgb.data(), 0, f);
        FitsHeader hd;
        sensorCards(hd, p);
        writeU16(dir / "sub_rgb_u16.fits", f.adu, p.width, p.height, f.planes, hd);
        std::fprintf(mf,
                     "  \"rgb_u16\": {\"file\": \"sub_rgb_u16.fits\", \"width\": %d, \"height\": %d, \"gain\": %.2f, "
                     "\"bias\": %.1f, \"plane_means_e\": [1000.0, 2000.0, 3000.0]},\n",
                     p.width, p.height, p.gainEPerAdu, p.biasAdu);
    }

    // ---- The stack scene: 20 subs with WCS, the stacks, the rejected light, the truth sidecar ----
    {
        StackScene s;
        buildStackScene(s);
        StackResults r;
        runStacks(s, r);

        WcsParams wp;
        wp.raDeg = 83.82;
        wp.decDeg = -5.39;
        wp.rollDeg = 12.0;
        wp.arcsecPerPixel = 2.4;
        wp.width = s.w;
        wp.height = s.h;
        const Wcs wcs = Wcs::fromBoresight(wp);

        TruthSidecar truth;
        truth.instrument = "Smart telescope 50 mm f/5 (demo)";
        truth.band = "V";
        truth.width = s.w;
        truth.height = s.h;
        truth.starMagLimit = 12.0;
        const char *ids[2] = {"STARLINK-31001", "ONEWEB-0457"};
        const char *groups[2] = {"Starlink", "OneWeb"};
        for (int f = 0; f < s.n; ++f)
        {
            char name[64], date[64];
            std::snprintf(name, sizeof(name), "subs/sub_%02d.fits", f);
            std::snprintf(date, sizeof(date), "2040-12-08T03:%02d:%02d.000", 10 + (f * 10) / 60, (f * 10) % 60);
            FitsHeader hd;
            sensorCards(hd, s.sp);
            hd.setString("DATE-OBS", date, "UTC start of the exposure");
            hd.setString("INSTRUME", truth.instrument);
            hd.setString("FILTER", "V");
            hd.setString("IMAGETYP", "LIGHT");
            hd.setString("SIMMODE", "window", "window or binned (plan 3.2)");
            hd.setInt("FRAME", f);
            wcs.writeCards(hd);
            hd.addHistory("Simulated by Sat Light Sim photo mode (PhotoTool demo)");
            writeU16(dir / name, s.raws[f].adu, s.w, s.h, 1, hd);

            TruthFrame tf;
            tf.index = f;
            tf.file = name;
            tf.dateObs = date;
            tf.exposureS = s.sp.exposureS;
            for (int k = 0; k < 2; ++k)
                if (f == s.streakFrame[k])
                {
                    TruthStreak st;
                    st.id = ids[k];
                    st.constellation = groups[k];
                    Wcs::rasterToFits(s.seg[k][0], s.seg[k][1], s.h, st.x0, st.y0);
                    Wcs::rasterToFits(s.seg[k][2], s.seg[k][3], s.h, st.x1, st.y1);
                    wcs.pixelToSky(st.x0, st.y0, st.ra0, st.dec0);
                    wcs.pixelToSky(st.x1, st.y1, st.ra1, st.dec1);
                    st.rateArcsecPerS = angularSeparationDeg(st.ra0, st.dec0, st.ra1, st.dec1) * 3600.0 / s.sp.exposureS;
                    st.mag = 6.5 + k;
                    double e = 0;
                    for (float v : s.streak[k])
                        e += v;
                    st.electrons = e;
                    tf.streaks.push_back(st);
                }
            for (int i = 0; i < 4; ++i)
            {
                TruthStar star;
                star.id = "DEMO-" + std::to_string(i + 1);
                Wcs::rasterToFits(s.starX[i], s.starY[i], s.h, star.x, star.y);
                wcs.pixelToSky(star.x, star.y, star.ra, star.dec);
                star.mag = 8.0 - 2.5 * std::log10(s.starE[i] / s.starE[0]);
                tf.stars.push_back(star);
            }
            truth.frames.push_back(tf);
        }
        std::string err;
        if (!truthWriteJson(dir / "truth.json", truth, &err))
        {
            std::fprintf(stderr, "%s\n", err.c_str());
            g_demoOk = false;
        }

        FitsHeader sh;
        sh.setString("BUNIT", "electron");
        sh.setInt("NCOMBINE", s.n);
        sh.setReal("EXPTIME", s.sp.exposureS * s.n, "[s] total");
        wcs.writeCards(sh);
        FitsHeader h1 = sh;
        h1.setString("STACKALG", "mean");
        writeF32(dir / "stack_mean.fits", r.mean, s.w, s.h, 1, h1);
        h1.setString("STACKALG", "kappa-sigma", "3 sigma, 3 passes, robust first pass");
        writeF32(dir / "stack_sigclip.fits", r.clip, s.w, s.h, 1, h1);
        h1.addComment("Rejected light: sum over the clipped samples of (sample - stacked value), electrons.");
        writeF32(dir / "stack_sigclip_rejected.fits", r.clipRejected, s.w, s.h, 1, h1);
        FitsHeader h2 = sh;
        h2.setString("STACKALG", "live", "running mean + variance, 3 sigma");
        writeF32(dir / "stack_live.fits", r.live, s.w, s.h, 1, h2);
        writeF32(dir / "stack_live_rejected.fits", r.liveRejected, s.w, s.h, 1, h2);
        FitsHeader h3;
        h3.setString("BUNIT", "electron");
        writeF32(dir / "truth_background.fits", s.background, s.w, s.h, 1, h3);
        std::vector<float> both(s.streak[0]);
        for (size_t i = 0; i < both.size(); ++i)
            both[i] += s.streak[1][i];
        writeF32(dir / "truth_streaks.fits", both, s.w, s.h, 1, h3);

        std::fprintf(mf,
                     "  \"stack\": {\"frames\": %d, \"width\": %d, \"height\": %d, \"streak_frames\": [%d, %d], \"gain\": %.3f, "
                     "\"bias\": %.1f, \"sigma_frame_model\": %.6f,\n    \"cpp\": {\"truth_flux\": %.3f, \"sigma_frame\": %.6f, "
                     "\"mean_peak_residual\": %.4f, \"clip_peak_residual\": %.4f, \"clip_rejected_flux\": %.3f, "
                     "\"live_peak_residual\": %.4f, \"live_rejected_flux\": %.3f},\n    \"streak_px_fits\": [[%.4f, %.4f, %.4f, %.4f], "
                     "[%.4f, %.4f, %.4f, %.4f]]}\n",
                     s.n, s.w, s.h, s.streakFrame[0], s.streakFrame[1], s.sp.gainEPerAdu, s.sp.biasAdu, s.sigmaModel,
                     r.mClip.truthFlux, r.mClip.sigmaFrame, r.mMean.peakResidual, r.mClip.peakResidual, r.mClip.rejectedFlux,
                     r.mLive.peakResidual, r.mLive.rejectedFlux, truth.frames[7].streaks[0].x0, truth.frames[7].streaks[0].y0,
                     truth.frames[7].streaks[0].x1, truth.frames[7].streaks[0].y1, truth.frames[13].streaks[0].x0,
                     truth.frames[13].streaks[0].y0, truth.frames[13].streaks[0].x1, truth.frames[13].streaks[0].y1);
    }
    std::fprintf(mf, "}\n");
    std::fclose(mf);
    std::printf("demo: wrote FITS files, truth.json and manifest.json into %s (%s)\n", dir.string().c_str(),
                g_demoOk ? "ok" : "WITH ERRORS");
    return g_demoOk ? 0 : 1;
}

// Timings at real frame sizes, for sizing the app side.
int bench()
{
    using clock = std::chrono::steady_clock;
    auto ms = [](clock::time_point t0) { return std::chrono::duration<double, std::milli>(clock::now() - t0).count(); };
    const unsigned hw = std::max(std::thread::hardware_concurrency(), 1u);
    SensorParams p;
    p.width = 6248;
    p.height = 4176;
    p.exposureS = 10.0;
    p.darkEPerS = 0.05;
    p.readNoiseE = 1.5;
    p.gainEPerAdu = 0.25;
    p.biasAdu = 500.0;
    const size_t count = static_cast<size_t>(p.width) * p.height;
    const double levels[3] = {5.0, 300.0, 5000.0};
    for (double level : levels)
        for (int threads : {1, static_cast<int>(hw)})
        {
            std::vector<float> flat(count, static_cast<float>(level));
            RawFrame f;
            p.threads = threads;
            const auto t0 = clock::now();
            simulateFrame(p, flat.data(), 0, f);
            const double t = ms(t0);
            std::printf("simulateFrame 6248 x 4176 (26.1 Mpx), %6.0f e-, %2d thread(s): %7.1f ms  (%.0f Mpx/s)\n", level,
                        threads, t, count / 1e6 / (t / 1e3));
        }
    {
        const int w = 2048, h = 2048, n = 20;
        const size_t c = static_cast<size_t>(w) * h;
        std::vector<std::vector<float>> frames(n, std::vector<float>(c));
        Rng rng(5);
        for (std::vector<float> &fr : frames)
            for (float &v : fr)
                v = static_cast<float>(400.0 + 20.0 * rng.normal());
        std::vector<const float *> ptrs;
        for (const std::vector<float> &fr : frames)
            ptrs.push_back(fr.data());
        std::vector<float> out(c), rej(c);
        for (int threads : {1, static_cast<int>(hw)})
        {
            auto t0 = clock::now();
            stackMean(ptrs.data(), n, c, out.data(), threads);
            const double tMean = ms(t0);
            SigmaClipParams cp;
            cp.threads = threads;
            t0 = clock::now();
            stackSigmaClip(ptrs.data(), n, c, cp, out.data(), rej.data());
            std::printf("20 x 2048 x 2048 (4.2 Mpx), %2d thread(s): stackMean %6.1f ms, stackSigmaClip %7.1f ms\n", threads,
                        tMean, ms(t0));
        }
        LiveStack live;
        live.reset(c, LiveStackParams());
        const auto t0 = clock::now();
        for (int f = 0; f < n; ++f)
            live.add(ptrs[f]);
        std::printf("LiveStack::add 2048 x 2048, 1 thread: %.1f ms a frame\n", ms(t0) / n);
        std::vector<uint16_t> raw(c, 1234);
        std::vector<uint8_t> bytes;
        FitsImageView v;
        v.data = raw.data();
        v.width = w;
        v.height = h;
        const auto t1 = clock::now();
        fitsEncode(v, FitsHeader(), bytes);
        std::printf("fitsEncode u16 2048 x 2048: %.1f ms, %.1f MB\n", ms(t1), bytes.size() / 1e6);
    }
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc >= 2 && !std::strcmp(argv[1], "bench"))
        return bench();
    if (argc >= 2 && !std::strcmp(argv[1], "selftest"))
        return selftest();
    if (argc >= 3 && !std::strcmp(argv[1], "demo"))
        return demo(std::filesystem::path(argv[2]));
    std::fprintf(stderr, "usage: PhotoTool selftest\n       PhotoTool demo <folder>\n       PhotoTool bench\n");
    return 2;
}
