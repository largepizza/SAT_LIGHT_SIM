// SatelliteSimPhotoMeter.cpp — photo mode's light meter and auto exposure (2026-12-13, issue_20261213_014255).
// docs/subsystems/photo-mode.md "The light meter and auto exposure"; the interface is SatelliteSimPhotoMeter.h.
//
// A reading is the light an exposure started now would collect, before noise: a scene render (SatelliteSimPhotoScene.cpp,
// the same render and the same u -> electrons conversion the exposure's scene hook uses, so the meter cannot disagree
// with the frame), aimed at the target's field as it is now, then sampled on a grid of target pixels by direction:
// rgb (u) x Instrument::skyElectronsPerPxSec(1.075, band) x the Sun's band factor x cos^3 of the field angle, + the
// unresolved starlight (the counts' Milky Way) behind the render's mask, as the hook adds it. Point sources (stars,
// planets, satellites, the far city lights drawn as points) are not in it: a camera's meter is not moved by a star.
// The Sun's disc and its flare ARE in it, as they are in the frame (issue_20261215_203855: sat_sky.frag SKY_SENSOR draws
// the disc, SatelliteSimPhotoSunFlare.cpp adds the instrument's flare to the render read here), behind the specular
// guard (SatelliteSimPhotoMeter.h kMeterSpecularCapU): a few points at 4.6e4 u are metered as a highlight, not averaged.
//
// The render takes the frame for settleFrames (8) + the read: the eye's picture is held over it (eyeHoldRequest), the
// sim's clock is paused for those frames, and it yields at once to an exposure's own render (an exposure that starts
// while a reading renders drops the reading). Nothing on the GPU is made for the meter: the render's target is the one
// exposures use, and the read-back's staging buffer is freed by photoSceneFinish.
#include "SatelliteSimPhoto.h"
#include "SatelliteSimPhotoExport.h"
#include "SatelliteSimPhotoMeter.h"

using namespace satphoto;

namespace
{
constexpr int kMeterGrid = 96;           // points along the target's longer side
constexpr double kMeterCentreWeight = 0.75; // centre-weighted: this share from the middle (half x half), the rest the frame
constexpr double kMeterHighlightPct = 0.99;
constexpr int kMeterRefuseFrames = 60;
constexpr double kMeterDglFraction = 0.20; // SatelliteSimPhotoStarlight.cpp kStarlightDglFraction (the count table's DGL share)
constexpr double kMeterClipGuard = 0.01; // average mode: at most this share of the frame clipped (camera bodies)
constexpr double kMeterMinShutterS = kShutterMinS; // the exposure control's floor (PhotoState::setExposure)
constexpr double kMeterMaxShutterS = 3600.0; // the window's exposure cell's ceiling
constexpr double kMeterIsoCeiling = 6400.0;
constexpr double kMeterTripodRule = 500.0; // the star-trailing limit on a fixed tripod: 500 / focal length (mm) seconds
constexpr double kMeterTrackedLimitS = 30.0, kMeterTrackedCapS = 300.0, kMeterFixedCapS = 30.0;

double meterNowMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
glm::dvec3 toEnuM(const ObsFrame &f, const glm::dvec3 &d) { return glm::dvec3(glm::dot(d, f.ex), glm::dot(d, f.ey), glm::dot(d, f.ez)); }
glm::dvec3 fromEnuM(const ObsFrame &f, const glm::dvec3 &e) { return f.ex * e.x + f.ey * e.y + f.ez * e.z; }

// A camera's third-stop shutter times from 1/32000 s (the control's floor) to 30 s, then 2^(1/3) steps to 2 figures.
const std::vector<double> &shutterSteps()
{
    static const std::vector<double> v = [] {
        std::vector<double> s = {1.0 / 32000, 1.0 / 25000, 1.0 / 20000, 1.0 / 16000, 1.0 / 12800, 1.0 / 10000, 1.0 / 8000,
                                 1.0 / 6400, 1.0 / 5000, 1.0 / 4000, 1.0 / 3200, 1.0 / 2500, 1.0 / 2000, 1.0 / 1600, 1.0 / 1250,
                                 1.0 / 1000, 1.0 / 800, 1.0 / 640, 1.0 / 500, 1.0 / 400, 1.0 / 320, 1.0 / 250, 1.0 / 200, 1.0 / 160,
                                 1.0 / 125,  1.0 / 100, 1.0 / 80,  1.0 / 60,  1.0 / 50,  1.0 / 40,  1.0 / 30,  1.0 / 25,  1.0 / 20,
                                 1.0 / 15,   1.0 / 13,  1.0 / 10,  1.0 / 8,   1.0 / 6,   1.0 / 5,   1.0 / 4,   0.3,       0.4,
                                 0.5,        0.6,       0.8,       1.0,       1.3,       1.6,       2.0,       2.5,       3.2,
                                 4.0,        5.0,       6.0,       8.0,       10.0,      13.0,      15.0,      20.0,      25.0,
                                 30.0};
        for (int k = 1; 30.0 * std::exp2(k / 3.0) <= kMeterMaxShutterS * 1.0001; ++k)
        {
            const double x = 30.0 * std::exp2(k / 3.0), p = std::pow(10.0, std::floor(std::log10(x)) - 1.0);
            s.push_back(std::round(x / p) * p);
        }
        return s;
    }();
    return v;
}
// The ISO's third stops from base: base x 2^(k / 3) to the nominal 1, 1.25, 1.6, 2, 2.5, 3.2, 4, 5, 6.4, 8 x 10^n.
double nominalIso(double x)
{
    static const double kM[] = {1.0, 1.25, 1.6, 2.0, 2.5, 3.2, 4.0, 5.0, 6.4, 8.0, 10.0};
    const double p = std::pow(10.0, std::floor(std::log10(x)));
    double best = kM[0], d = 1e9;
    for (double m : kM)
        if (std::abs(std::log(m * p / x)) < d) d = std::abs(std::log(m * p / x)), best = m;
    return best * p;
}

// The sensor the camera simulates at these settings (SatelliteSimPhotoExport.cpp photoPoll's SensorParams, the same
// rule): its read noise and the calibrated electrons a clipped raw sample reads (Cam::clipE: the ADU ceiling - the
// pedestal, x the gain, - the mean dark).
struct SensorAt
{
    double clipE = 0.0, readNoiseE = 0.0;
};
SensorAt sensorAt(const photo::Instrument &I, int bin, double gainScale, double biasSetting, double t)
{
    SensorAt o;
    const double b2 = (double)bin * bin;
    const double g = std::clamp(gainScale, 1.0 / 64.0, 1024.0);
    const double rnUp = 0.4 * I.readNoiseE, rnDown = std::sqrt(std::max(I.readNoiseE * I.readNoiseE - rnUp * rnUp, 0.0)) / g;
    o.readNoiseE = (g == 1.0 ? I.readNoiseE : std::sqrt(rnUp * rnUp + rnDown * rnDown)) * bin;
    const double fw = I.fullWellE * b2, gain = I.gainEPerAdu * b2 / g;
    const int bits = std::clamp(I.bitDepth, 1, 16);
    const double bias = biasSetting >= 0.0 ? biasSetting : std::max(std::ldexp(1.0, bits) / 128.0, std::ceil(10.0 * o.readNoiseE / gain));
    const double ceil = std::min((double)((1u << bits) - 1u), std::floor(bias + fw / gain + 0.5));
    o.clipE = std::max(0.0, (ceil - bias) * gain - I.darkEPerS * b2 * t);
    return o;
}

struct MeterImpl
{
    enum class Phase
    {
        Idle,
        Render
    };
    Phase phase = Phase::Idle;
    bool want = false;
    uint64_t requested = 0, answered = 0, done = 0;
    bool runBusy = false;
    bool wantApply = false;
    std::string err;
    double tRequestMs = 0.0, tReadingMs = -1.0, lastAutoMs = -1e300;
    int waited = 0;
    struct Shot
    {
        bool pending = false;
        int stage = 0, subs = 1;
        double gap = 0.0;
        bool live = false;
        uint64_t doneAtRequest = 0;
    } shot;
    // The plan of the reading (the target as an exposure started at the request would have it)
    Basis B{};
    ObsFrame F{};
    double tNow = 0.0, f = 1.0, cx = 0.0, cy = 0.0;
    uint32_t tw = 0, th = 0;
    int bin = 1, settle = 8;
    // The reduced points: per point the bands' mean and the brightest band, e-/px/s
    std::vector<float> meanBand, maxBand;
    MeterReading r;
};
MeterImpl &impl()
{
    static MeterImpl m;
    return m;
}

// The verdict on the settings as they are and the program line's recommendation, from the reading's rates.
void evaluate(const auto &P, MeterImpl &m) // (P: the PhotoState, private to SatelliteSim: deduced, not named)
{
    MeterReading &r = m.r;
    if (!r.valid) return;
    const Meter &api = meter();
    const CameraSettings &cs = satphoto::camera().settings;
    const photo::Instrument &I = P.cur();
    const int base = I.baseIso;
    r.cameraBody = base > 0;
    r.mode = meterModeName(api.mode);
    r.evComp = api.evComp;
    r.exposureS = P.exposureS;
    r.gainScale = cs.gainScale;
    r.iso = r.cameraBody ? base * cs.gainScale : 0.0;
    // The rates were metered at readAreaM2: at another stop they scale with the collecting area (a lens: 1 / N^2).
    const double nNow = I.focalRatio();
    r.fNumber = nNow;
    const double kNow = r.readAreaM2 > 0.0 && r.instrument == I.id ? I.lightAreaM2() / r.readAreaM2 : 1.0;
    auto kAt = [&](double n) { return kNow * (nNow / n) * (nNow / n); };
    const double bias = cs.biasAdu, comp = std::exp2(api.evComp);
    const int bin = r.bin;
    // Behind a solar filter the frame is black but for the Sun, whatever share of it that is: every mode exposes the
    // disc's brightest part as highlights (an average over the black sky would put it three stops over the clip).
    const bool hiMode = api.mode == MeterMode::Highlight || I.solarNd > 0.0;
    const double R0 = hiMode ? r.rateHighlight : api.mode == MeterMode::Centre ? r.rateCentre : r.rateAverage; // at the reading's stop
    const double R = R0 * kNow, RHi = r.rateHighlight * kNow; // at the stop now
    // Average mode on a camera body guards the highlights (an evaluative meter's habit): when mid-grey would clip more
    // than kMeterClipGuard of the frame, the target comes down until it does not (recLimit "highlights").
    double guard = 1.0;
    auto targetAt = [&](const SensorAt &s) {
        if (hiMode) return kMeterHighlightTarget * comp;
        if (r.cameraBody) return kMeterMidGrey * comp * guard;
        return s.clipE > 0.0 ? kMeterSkyReadNoiseSq * s.readNoiseE * s.readNoiseE * comp / s.clipE : 0.0;
    };
    auto clippedAt = [&](double t, double clip) { // t: seconds x the area factor against the reading's
        if (m.maxBand.empty() || clip <= 0.0) return 0.0;
        size_t n = 0;
        for (float v : m.maxBand) n += (double)v * t >= clip;
        return (double)n / (double)m.maxBand.size();
    };
    auto ev = [](double level, double target) { return level > 0.0 && target > 0.0 ? std::clamp(std::log2(level / target), -30.0, 30.0) : -30.0; };
    {
        const SensorAt s = sensorAt(I, bin, cs.gainScale, bias, r.exposureS);
        r.clipE = s.clipE;
        r.readNoiseE = s.readNoiseE;
        r.targetFraction = targetAt(s);
        r.level = s.clipE > 0.0 ? R * r.exposureS / s.clipE : 0.0;
        r.highlightLevel = s.clipE > 0.0 ? RHi * r.exposureS / s.clipE : 0.0;
        r.evOffset = ev(r.level, r.targetFraction);
        r.clippedShare = clippedAt(r.exposureS * kNow, s.clipE);
        r.skyE = r.rateAverage * kNow * r.exposureS;
    }
    // ── The program line ──
    const std::vector<double> &steps = shutterSteps();
    auto snapIn = [&](double t, double lo, double hi) { // the nearest step within [lo, hi] (in log)
        double best = std::clamp(t, lo, hi), d = 1e9;
        for (double s : steps)
            if (s >= lo * 0.9999 && s <= hi * 1.0001 && std::abs(std::log(s / t)) < d) d = std::abs(std::log(s / t)), best = s;
        return best;
    };
    double t = r.exposureS, g = cs.gainScale, nRec = nNow;
    r.recLimit.clear();
    if (r.cameraBody)
        for (int pass = 0; pass < 8; ++pass)
    {
        const bool fixed = P.tracking == 0;
        const double tLimit = fixed ? std::clamp(kMeterTripodRule / std::max(I.focalMm, 1.0), kMeterMinShutterS, kMeterFixedCapS) : kMeterTrackedLimitS;
        const double cap = fixed ? kMeterFixedCapS : kMeterTrackedCapS;
        const double isoHi = std::min(kMeterIsoCeiling, base * 256.0);
        // The lens's stops: wide open for everything darker than kMeterStopDownS at base ISO (a night sky wants all
        // the light), then the program line below.
        const std::vector<double> stops = I.fStops();
        const double nWide = I.fNumberWide(), nMax = stops.back();
        const double nSweet = std::clamp(kMeterSweetStop, nWide, nMax);
        auto tFor = [&](double gs, double n) { // the time that puts R on the target at gain gs and stop n (the dark's share iterated)
            const double Rn = R0 * kAt(n);
            double tt = 1.0;
            for (int it = 0; it < 3; ++it)
            {
                const SensorAt s = sensorAt(I, bin, gs, bias, tt);
                tt = Rn > 0.0 ? targetAt(s) * s.clipE / Rn : 1e30;
            }
            return tt;
        };
        auto snapStop = [&](double n, double lo, double hi) { // the nearest of the lens's stops within [lo, hi] (in log)
            double best = std::clamp(n, lo, hi), d = 1e9;
            for (double s : stops)
                if (s >= lo * 0.9999 && s <= hi * 1.0001 && std::abs(std::log(s / n)) < d) d = std::abs(std::log(s / n)), best = s;
            return best;
        };
        g = 1.0;
        nRec = nWide;
        const double t0 = tFor(1.0, nWide);
        if (R0 <= 0.0)
        {
            t = cap, g = isoHi / base;
            r.recLimit = "no light";
        }
        else if (t0 < kMeterStopDownS && nMax > nWide * 1.0001)
        {
            // Bright: (1) wide open down to 1/500 s, (2) stop down to f/8, where the lens's diffraction (FWHM ~1.03 lambda N
            // = 4.5 um) is still under its own blur (8 um landscape, 6 um wide field): the stop costs no sharpness, (3) the
            // shutter to 1/8000 s, (4) the stop to its smallest (diffraction now shows: 9 um at f/16), (5) the shutter to
            // the electronic 1/32000 s. A shorter shutter costs a still scene nothing; it only shortens a satellite's streak.
            const double nNeed1 = nWide * std::sqrt(kMeterStopDownS / t0); // t ~ N^2
            if (nNeed1 <= nSweet * 1.0001) nRec = snapStop(nNeed1, nWide, nSweet);
            else
            {
                const double t1 = tFor(1.0, nSweet);
                if (t1 >= kShutterMechanicalS) nRec = nSweet;
                else
                {
                    const double nNeed2 = nSweet * std::sqrt(kShutterMechanicalS / t1);
                    nRec = nNeed2 <= nMax * 1.0001 ? snapStop(nNeed2, nSweet, nMax) : nMax;
                }
            }
            const double tn = tFor(1.0, nRec);
            t = snapIn(tn, kMeterMinShutterS, tLimit);
            if (tn < kMeterMinShutterS * 0.9999) r.recLimit = "shortest shutter";
        }
        else if (t0 <= tLimit)
        {
            t = snapIn(t0, kMeterMinShutterS, tLimit);
            if (t0 < kMeterMinShutterS) r.recLimit = "shortest shutter";
        }
        else
        {
            // Base ISO cannot reach the target inside the limit: the limit's step, then the ISO in thirds to the ceiling.
            t = snapIn(tLimit, kMeterMinShutterS, tLimit);
            if (t > tLimit * 1.0001) t = tLimit;
            double bestD = 1e9, bestG = 1.0;
            for (int k = 0; base * std::exp2(k / 3.0) <= isoHi * 1.0001; ++k)
            {
                const double iso = k == 0 ? base : nominalIso(base * std::exp2(k / 3.0)), gs = iso / base;
                const SensorAt s = sensorAt(I, bin, gs, bias, t);
                const double d = std::abs(ev(R0 * kAt(nWide) * t / std::max(s.clipE, 1e-30), targetAt(s)));
                if (d < bestD) bestD = d, bestG = gs;
            }
            g = bestG;
            const SensorAt s = sensorAt(I, bin, g, bias, t);
            if (ev(R0 * kAt(nWide) * t / std::max(s.clipE, 1e-30), targetAt(s)) < -1.0 / 6.0)
            {
                // At the ceiling and still under: a longer shutter, to the hard cap.
                const double t1 = tFor(g, nWide);
                t = snapIn(t1, t, cap);
                r.recLimit = t1 > cap * 1.0001 ? "longest shutter" : "iso ceiling";
            }
        }
        if (api.mode != MeterMode::Average || hiMode || R0 <= 0.0) break;
        const SensorAt sg = sensorAt(I, bin, g, bias, t);
        if (clippedAt(t * kAt(nRec), sg.clipE) <= kMeterClipGuard) break;
        // The brightest 1 % to 98 % of the clip (at least a third of a stop per pass: the shutter and the stops snap).
        const double h = sg.clipE > 0.0 ? r.rateHighlight * kAt(nRec) * t / sg.clipE : 0.0;
        guard *= std::min(h > 0.0 ? 0.98 / h : 1.0, std::exp2(-1.0 / 3.0));
        r.recLimit.clear();
    }
    else
    {
        // An astronomy camera: the sub at which the sky's shot noise passes the read noise (sky e- = 10 rn^2), unless
        // the highlights would pass 80 % of the clip first; highlight mode puts the highlights there.
        const SensorAt s1 = sensorAt(I, bin, g, bias, 1.0);
        const double clip = s1.clipE;
        const double tHi = RHi > 0.0 ? kMeterHighlightTarget * (hiMode ? comp : 1.0) * clip / RHi : 1e30;
        double tt = tHi;
        if (!hiMode)
        {
            const double tSky = R > 0.0 ? kMeterSkyReadNoiseSq * s1.readNoiseE * s1.readNoiseE * comp / R : 1e30;
            tt = std::min(tSky, tHi);
            if (tHi < tSky) r.recLimit = "highlights";
        }
        if (R <= 0.0 && RHi <= 0.0) r.recLimit = "no light";
        if (tt < kMeterMinShutterS) r.recLimit = "shortest shutter";
        if (tt > kMeterMaxShutterS) r.recLimit = "longest shutter";
        t = std::clamp(tt, kMeterMinShutterS, kMeterMaxShutterS);
        const double p = std::pow(10.0, std::floor(std::log10(t)) - 1.0); // (2 figures)
        t = std::clamp(std::round(t / p) * p, kMeterMinShutterS, kMeterMaxShutterS);
    }
    r.recExposureS = t;
    r.recGainScale = g;
    r.recFNumber = nRec;
    r.recIso = r.cameraBody ? base * g : 0.0;
    const SensorAt s = sensorAt(I, bin, g, bias, t);
    const double kRec = kAt(nRec);
    r.recLevel = s.clipE > 0.0 ? R0 * kRec * t / s.clipE : 0.0;
    r.recHighlightLevel = s.clipE > 0.0 ? r.rateHighlight * kRec * t / s.clipE : 0.0;
    r.recEvOffset = ev(r.recLevel, targetAt(s));
    if (guard < 1.0)
    {
        // The needle reads against the guarded target (0 = the recommendation's level), the limit says why.
        r.targetFraction = targetAt(sensorAt(I, bin, cs.gainScale, bias, r.exposureS));
        r.evOffset = ev(r.level, r.targetFraction);
        if (r.recLimit.empty()) r.recLimit = "highlights";
    }
    r.recClippedShare = clippedAt(t * kRec, s.clipE);
}
} // namespace

namespace satphoto
{
const char *meterModeName(MeterMode m)
{
    switch (m)
    {
    case MeterMode::Centre: return "centre";
    case MeterMode::Highlight: return "highlight";
    default: return "average";
    }
}
bool meterModeFrom(const std::string &name, MeterMode &out)
{
    const std::string s = lowerP(name);
    if (s == "average" || s == "avg" || s == "evaluative") out = MeterMode::Average;
    else if (s == "centre" || s == "center" || s == "centre-weighted" || s == "center-weighted") out = MeterMode::Centre;
    else if (s == "highlight" || s == "highlights") out = MeterMode::Highlight;
    else return false;
    return true;
}

void Meter::setMode(MeterMode m) { mode = m; }
void Meter::setCompensation(double e) { evComp = std::clamp(std::round(e * 3.0) / 3.0, -3.0, 3.0); }
void Meter::setAuto(bool on) { autoExposure = on; }
bool Meter::request()
{
    MeterImpl &m = impl();
    if (m.want || m.phase != MeterImpl::Phase::Idle) return true;
    if (m.runBusy)
    {
        m.err = "an exposure or a sequence is running";
        return false;
    }
    m.want = true;
    ++m.requested;
    m.tRequestMs = meterNowMs();
    return true;
}
bool Meter::busy() const { return impl().want || impl().phase != MeterImpl::Phase::Idle; }
bool Meter::ready() const { return !busy() && impl().answered >= impl().requested && impl().requested > 0; }
const MeterReading &Meter::reading() const { return impl().r; }
double Meter::ageS() const { return impl().tReadingMs < 0.0 ? 1e30 : (meterNowMs() - impl().tReadingMs) / 1000.0; }
bool Meter::apply()
{
    MeterImpl &m = impl();
    if (!m.r.valid || m.runBusy) return false;
    m.wantApply = true;
    return true;
}
void Meter::shootAuto(int subs, double gapS, bool live)
{
    MeterImpl &m = impl();
    m.shot = MeterImpl::Shot{};
    m.shot.pending = true;
    m.shot.subs = std::max(subs, 1);
    m.shot.gap = std::max(gapS, 0.0);
    m.shot.live = live;
}
bool Meter::shotPending() const { return impl().shot.pending; }
std::string Meter::lastError() const { return impl().err; }
nlohmann::json Meter::json() const
{
    const MeterImpl &m = impl();
    const MeterReading &r = m.r;
    nlohmann::json j;
    j["settings"] = {{"mode", meterModeName(mode)}, {"ev_comp", evComp}, {"auto", autoExposure}, {"continuous_s", continuousS}, {"settle_frames", settleFrames}};
    j["busy"] = busy();
    if (!m.err.empty()) j["error"] = m.err;
    j["valid"] = r.valid;
    if (!r.valid) return j;
    j["serial"] = r.serial;
    j["age_s"] = ageS();
    j["from"] = {{"source", r.source},     {"instrument", r.instrument}, {"bin", r.bin},
                 {"target", {r.width, r.height}}, {"grid", {r.gridW, r.gridH}}, {"sky_share", r.skyShare}, {"starlight", r.starlight},
                 {"sun_in_field", r.sunInField}, {"moon_in_field", r.moonInField}, {"wall_ms", r.wallMs},
                 {"specular_share", r.specularShare}, {"specular_guard", r.specularGuard},
                 {"render_frames", r.renderFrames}, {"render_ms_per_frame", r.renderMsPerFrame}, {"sim_t", r.simTimeJ2000S},
                 {"finish_ms", r.finishMs}, {"copy_ms", r.copyMs}, {"reduce_ms", r.reduceMs}, {"f_number", r.readFNumber}};
    if (!r.note.empty()) j["from"]["note"] = r.note;
    j["rates_e_px_s"] = {{"average", r.rateAverage}, {"centre", r.rateCentre}, {"highlight", r.rateHighlight},
                         {"bands_average", {r.rateBandsAverage[0], r.rateBandsAverage[1], r.rateBandsAverage[2]}}};
    j["now"] = {{"mode", r.mode},
                {"ev_comp", r.evComp},
                {"exposure_s", r.exposureS},
                {"iso", r.iso},
                {"gain_scale", r.gainScale},
                {"f_number", r.fNumber},
                {"shutter", shutterLabel(r.exposureS)},
                {"clip_e", r.clipE},
                {"target_fraction", r.targetFraction},
                {"level", r.level},
                {"highlight_level", r.highlightLevel},
                {"ev_offset", r.evOffset},
                {"clipped_share", r.clippedShare},
                {"sky_e", r.skyE},
                {"read_noise_e", r.readNoiseE}};
    j["recommended"] = {{"exposure_s", r.recExposureS}, {"shutter", shutterLabel(r.recExposureS)}, {"f_number", r.recFNumber},
                        {"f_stop", fStopLabel(r.recFNumber)}, {"iso", r.recIso}, {"gain_scale", r.recGainScale},
                        {"level", r.recLevel},          {"ev_offset", r.recEvOffset}, {"highlight_level", r.recHighlightLevel},
                        {"clipped_share", r.recClippedShare}, {"limit", r.recLimit}};
    return j;
}
Meter &meter()
{
    static Meter m;
    return m;
}
const std::vector<double> &shutterSpeeds() { return shutterSteps(); }
std::string shutterLabel(double t)
{
    char b[32];
    if (!(t > 0.0)) return "-";
    if (t < 0.3 - 1e-9) std::snprintf(b, sizeof(b), "1/%.0f", 1.0 / t);
    else if (t < 10.0 - 1e-9) std::snprintf(b, sizeof(b), "%.2g s", t);
    else std::snprintf(b, sizeof(b), "%.0f s", t);
    return b;
}
std::string fStopLabel(double n)
{
    char b[32];
    if (!(n > 0.0)) return "-";
    std::snprintf(b, sizeof(b), n < 9.95 ? "f/%.2g" : "f/%.0f", n);
    return b;
}
} // namespace satphoto

bool SatelliteSim::PhotoState::meterPending() const
{
    const MeterImpl &m = impl();
    return m.want || m.phase == MeterImpl::Phase::Render;
}

void SatelliteSim::PhotoState::meterFeedLive(SatelliteSim &sim, const std::vector<float> &meanBand, const std::vector<float> &maxBand,
                                             int gw, int gh, double rateAvg, double rateCentre, double rateHi, const double rateBands[3],
                                             double specularShare, double specularGuard)
{
    MeterImpl &m = impl();
    if (m.phase != MeterImpl::Phase::Idle || m.want) return; // do not clobber an explicit HQ meter render in progress
    m.meanBand = meanBand;
    m.maxBand = maxBand;
    MeterReading &r = m.r;
    r.valid = true;
    ++r.serial;
    r.source = "live";
    r.note.clear();
    r.instrument = cur().id;
    r.bin = bin;
    r.width = (int)tw;
    r.height = (int)th;
    r.gridW = gw;
    r.gridH = gh;
    r.simTimeJ2000S = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
    r.readFNumber = cur().focalRatio();
    r.readAreaM2 = cur().lightAreaM2();
    r.rateAverage = rateAvg;
    r.rateCentre = rateCentre;
    r.rateHighlight = rateHi;
    for (int b = 0; b < 3; ++b) r.rateBandsAverage[b] = rateBands[b];
    r.specularShare = specularShare;
    r.specularGuard = specularGuard;
    m.tReadingMs = meterNowMs();
    evaluate(*this, m);
}

// The recommendation into the exposure time and the ISO (the window's ISO is its own state: set through its prefs
// patch when the window exists, and the camera's gain directly, which the window keeps in step from then on).
void SatelliteSim::PhotoState::meterApply(SatelliteSim &sim)
{
    MeterImpl &m = impl();
    m.wantApply = false;
    if (!m.r.valid || exposing || satphoto::camera().status().sequenceActive) return;
    static_assert(PhotoState::kMinExposureS == satphoto::kShutterMinS, "the meter's shutter floor is the control's");
    evaluate(*this, m);
    setExposure(m.r.recExposureS);
    if (cur().hasStop() && m.r.recFNumber > 0.0) setFNumber(m.r.recFNumber);
    if (m.r.cameraBody)
    {
        satphoto::camera().settings.gainScale = m.r.recGainScale;
        if (sim.photoWin_ || sim.photoPrefs_.is_object()) sim.photoPrefsLoad(nlohmann::json{{"iso", m.r.recIso}}, true);
    }
    evaluate(*this, m);
}

void SatelliteSim::PhotoState::meterPoll(SatelliteSim &sim, VulkanContext &ctx)
{
    MeterImpl &m = impl();
    Meter &api = meter();
    const bool seq = satphoto::camera().status().sequenceActive;
    m.runBusy = exposing || seq;
    using Phase = MeterImpl::Phase;
    auto answer = [&](const std::string &e) {
        m.want = false;
        m.phase = Phase::Idle;
        m.answered = m.requested;
        m.err = e;
    };
    // The model reading: what limitPreview gives at the boresight (no cloud, ground or city), flat over the field. For
    // an exposure that would not use the scene this IS the frame's background; otherwise it is the fallback, noted.
    auto modelReading = [&](const std::string &why) {
        if (!why.empty()) m.r.note = m.r.note.empty() ? why : why + "; " + m.r.note;
        const SkyNoise N = limitPreview(sim);
        const int nb = std::min(bands(), 3);
        double mean = 0.0, mx = 0.0;
        for (int b = 0; b < nb; ++b)
        {
            m.r.rateBandsAverage[b] = N.skyRate[b];
            mean += N.skyRate[b] / nb;
            mx = std::max(mx, N.skyRate[b]);
        }
        m.meanBand.assign(1, (float)mean);
        m.maxBand.assign(1, (float)mx);
        m.r.source = "model";
        m.r.gridW = m.r.gridH = 1;
        m.r.skyShare = 1.0;
        m.r.rateAverage = m.r.rateCentre = mean;
        m.r.rateHighlight = mx;
        m.r.valid = true;
        m.r.serial = ++m.done;
        m.r.wallMs = meterNowMs() - m.tRequestMs;
        m.tReadingMs = meterNowMs();
        answer("");
    };

    // 1. An exposure began while a reading renders: the frame goes back at once (its own render starts this frame).
    if (m.phase == Phase::Render && m.runBusy)
    {
        if (sim.photoSceneBusy()) sim.photoSceneFinish();
        answer("an exposure started: the reading was dropped");
    }
    // 2. Continuous readings (a UI's choice) while nothing runs.
    if (api.continuousS > 0.0 && !m.want && m.phase == Phase::Idle && !m.runBusy && !m.shot.pending && !sim.photoSceneBusy() &&
        meterNowMs() - std::max(m.lastAutoMs, m.tReadingMs) >= api.continuousS * 1000.0)
    {
        m.lastAutoMs = meterNowMs();
        api.request();
    }
    // 3. The shutter: a reading first when auto exposure is on.
    if (m.shot.pending && m.shot.stage == 0 && !m.want && m.phase == Phase::Idle)
    {
        if (m.runBusy)
        {
            m.shot.pending = false;
            m.err = "the shutter: an exposure or a sequence is running";
        }
        else if (api.autoExposure)
        {
            m.shot.doneAtRequest = m.done;
            m.shot.stage = api.request() ? 1 : 2;
        }
        else
            m.shot.stage = 2;
    }

    // 4. A reading wanted: plan it, then the render (or the model when the exposure would not use the scene).
    if (m.want && m.phase == Phase::Idle)
    {
        if (m.runBusy)
        {
            answer("an exposure or a sequence is running");
        }
        else if (sim.photoSceneBusy())
        {
            // (somebody else's render, `sensorscene`: wait for it)
        }
        else
        {
            if (tw == 0 || th == 0) sizeTarget();
            m.tNow = (double)sim.simDayJ2000 * 86400.0 + sim.simSecInDay;
            const glm::dvec3 u = glm::normalize(glm::dvec3(sim.obsDir));
            m.F = obsFrameAt(u, sim.followActive ? sim.followRadiusM : (double)sim.obsEyeRadiusM(), m.tNow);
            m.B = basisNow(sim);
            m.f = focalPx();
            m.cx = centreX();
            m.cy = centreY();
            m.tw = tw;
            m.th = th;
            m.bin = bin;
            m.settle = std::clamp(api.settleFrames, 2, 600);
            MeterReading r;
            r.instrument = cur().id;
            r.readFNumber = cur().focalRatio();
            r.readAreaM2 = cur().lightAreaM2();
            r.bin = bin;
            r.width = (int)tw;
            r.height = (int)th;
            r.simTimeJ2000S = m.tNow;
            // The Sun's and the Moon's discs: in the field? (the Moon's is in the render; the Sun's in no frame)
            auto inField = [&](const glm::vec4 &enu) {
                const glm::dvec3 e = fromEnuM(m.F, glm::normalize(glm::dvec3(enu.x, enu.y, enu.z)));
                const double z = glm::dot(e, m.B.z);
                if (z <= 0.0) return false;
                const double x = m.cx + m.f * glm::dot(e, m.B.x) / z, y = m.cy - m.f * glm::dot(e, m.B.y) / z;
                const double rPx = m.f * 0.0047;
                return x > -rPx && y > -rPx && x < tw + rPx && y < th + rPx;
            };
            r.sunInField = inField(sim.sunDirENU);
            r.moonInField = inField(sim.moonDirENU);
            if (r.sunInField) r.note = "the Sun is in the field: where it shows, its disc and flare are metered as a highlight (specular guard)";
            const bool viaScene = sceneWanted();
            bool begun = false;
            if (viaScene)
            {
                // The eye's picture is held over the render when the window asks for it (one frame's wait to copy it).
                if (eyeHoldRequest(ctx)) return;
                // The aim (as the scene hook's, at one instant): the middle of the target's 7 x 5 points, rolled to the
                // sensor's up, with the field that holds every point + 3 %.
                std::vector<glm::dvec3> pts;
                for (int gy = 0; gy <= 4; ++gy)
                    for (int gx = 0; gx <= 6; ++gx)
                    {
                        const double x = tw * gx / 6.0, y = th * gy / 4.0;
                        pts.push_back(toEnuM(m.F, glm::normalize(m.B.z + m.B.x * ((x - m.cx) / m.f) - m.B.y * ((y - m.cy) / m.f))));
                    }
                glm::dvec3 aim(0.0);
                for (const glm::dvec3 &e : pts) aim += e;
                aim = glm::length(aim) > 1e-9 ? glm::normalize(aim) : glm::dvec3(0.0, 0.0, 1.0);
                glm::dvec3 xz = glm::cross(aim, glm::dvec3(0.0, 0.0, 1.0));
                SatelliteSim::PhotoSceneRequest rq;
                rq.azDeg = std::fmod(std::atan2(aim.x, aim.y) / kRadP + 360.0, 360.0);
                rq.altDeg = std::asin(std::clamp(aim.z, -1.0, 1.0)) / kRadP;
                double maxXi = 0.0, maxEta = 0.0;
                if (glm::length(xz) >= 0.05)
                {
                    xz = glm::normalize(xz);
                    const glm::dvec3 yz = glm::cross(xz, aim);
                    const glm::dvec3 bx = toEnuM(m.F, m.B.x);
                    const double roll = std::atan2(glm::dot(bx, yz), glm::dot(bx, xz));
                    rq.rollDeg = roll / kRadP;
                    const double c = std::cos(roll), s = std::sin(roll);
                    const glm::dvec3 xr = xz * c + yz * s, yr = yz * c - xz * s;
                    for (const glm::dvec3 &e : pts)
                    {
                        const double cz = std::max(glm::dot(e, aim), 0.1);
                        maxXi = std::max(maxXi, std::abs(glm::dot(e, xr)) / cz);
                        maxEta = std::max(maxEta, std::abs(glm::dot(e, yr)) / cz);
                    }
                }
                else
                    for (const glm::dvec3 &e : pts)
                    {
                        const double cz = std::max(glm::dot(e, aim), 0.1);
                        maxXi = maxEta = std::max(maxXi, std::sqrt(std::max(0.0, 1.0 - cz * cz)) / cz);
                    }
                rq.fieldWDeg = std::clamp(2.0 * std::atan(maxXi * 1.03) / kRadP, 1e-3, 170.0);
                rq.fieldHDeg = std::clamp(2.0 * std::atan(maxEta * 1.03) / kRadP, 1e-3, 170.0);
                rq.settleFrames = m.settle;
                // The Milky Way as the exposure will have it: the counts' starlight added below, else the panorama.
                const bool mwCounts = sceneMilkyWay && starlightReady();
                r.starlight = !sceneMilkyWay ? "off" : mwCounts ? "counts" : "panorama";
                rq.flags = (sceneMilkyWay ? SatelliteSim::kPhotoSceneMirrorSky : 0u) | ((sceneMilkyWay && !mwCounts) ? 0u : SatelliteSim::kPhotoSceneNoMilkyWay) |
                           (sceneZodiacal ? 0u : SatelliteSim::kPhotoSceneNoZodiacal);
                std::string e;
                begun = sim.photoSceneBegin(rq, &e);
                if (!begun) r.note = "no scene render (" + e + "): the sky model at the boresight";
            }
            else
                r.note = "the exposure would not use the scene (scene=0, bg=0 or a set sky): the sky model at the boresight";
            m.want = false;
            m.r = r;
            m.r.valid = false;
            if (begun)
            {
                m.phase = Phase::Render;
                m.waited = 0;
            }
            else
                modelReading("");
        }
    }

    // 5. The render: wait its frames, read it back, reduce it. A render that does not draw (its frames refused: sky
    //    TAA or a render scale still on, e.g. the orbit render-scale latch) is given up after kMeterRefuseFrames and
    //    the reading falls back to the model, saying so: never an unbounded wait.
    if (m.phase == Phase::Render)
    {
        ++m.waited;
        if (sim.photoSceneFramesDone() < m.settle && sim.photoSceneBusy())
        {
            if (m.waited > m.settle + kMeterRefuseFrames)
            {
                sim.photoSceneFinish();
                m.phase = Phase::Idle;
                modelReading("the scene render did not draw in " + std::to_string(m.waited) +
                             " frames (sky TAA or a render scale held on): the sky model at the boresight");
            }
            return;
        }
        std::string e;
        SatelliteSim::PhotoSceneImage im;
        const double tf0 = meterNowMs();
        const bool finished = sim.photoSceneBusy() && sim.photoSceneFinish(&e);
        const double tf1 = meterNowMs();
        if (!finished || !sim.photoSceneImage(im) || im.width == 0)
        {
            if (sim.photoSceneBusy()) sim.photoSceneFinish();
            m.phase = Phase::Idle;
            modelReading("no scene render came back (" + (e.empty() ? std::string("none") : e) + "): the sky model at the boresight");
            return;
        }
        MeterReading &r = m.r;
        const double tf2 = meterNowMs();
        r.finishMs = tf1 - tf0;
        r.copyMs = tf2 - tf1;
        const photo::Instrument &I = cur();
        const int nb = std::min(bands(), 3);
        skyColourRefresh(sim);
        double rate[3] = {0, 0, 0};
        for (int b = 0; b < nb; ++b) rate[b] = I.skyElectronsPerPxSec(SatelliteSim::kPhotoSceneUnitMag, b, m.bin) * sunFac[b];
        const glm::dmat3 V = glm::dmat3(glm::mat3(im.skyView));
        const double tanY = std::tan(0.5 * (double)im.fovYRad), tanX = tanY * (double)im.aspect;
        const uint32_t W = im.width, H = im.height;
        // The Sun's flare, as the exposure's scene hook adds it to its own render (the meter cannot disagree with the frame).
        if ((im.flags & SatelliteSim::kPhotoSceneEyeGains) == 0u)
            sunFlareAddScene(sim, im.rgba.data(), W, H, V, tanX, tanY, toEnuM(m.F, m.B.x));
        const bool mwCounts = sceneMilkyWay && starlightReady() && (im.flags & SatelliteSim::kPhotoSceneNoMilkyWay);
        const double kExt = extinction ? (double)sim.extinctionCoeff : 0.0;
        const int gw = m.tw >= m.th ? kMeterGrid : std::max(8, (int)std::lround(kMeterGrid * (double)m.tw / m.th));
        const int gh = m.tw >= m.th ? std::max(8, (int)std::lround(kMeterGrid * (double)m.th / m.tw)) : kMeterGrid;
        // The starlight a meter sees: ALL of it, smoothed over the count table's tiles (0.9 deg), not the table's
        // diffuse share (the counts less the stars the LAST exposure drew, which that exposure then draws as points:
        // metered without them, a Milky Way field read 0.5 EV under its frame, issue_20261213_014255 shot 1). From the
        // table's V components (3: every star, 4: the unresolved, 5: the tail; the diffuse galactic light is
        // kMeterDglFraction of all + tail): all / diffuse = (1 + f) (o3 + o5) / ((o4 + o5) + f (o3 + o5)) in each band at
        // the diffuse light's colour, less the galactic poles' share the natural sky already holds (as starlightAt).
        double uScale[3] = {0, 0, 0};
        for (int b = 0; b < nb; ++b) // (u is the Sun's colour, as rate[] above: / the Sun's factor, as starlightAt)
            uScale[b] = 1.0 / (3600.0 * 3600.0 * I.pointElectronsPerSec(SatelliteSim::kPhotoSceneUnitMag, b) * std::max(sunFac[b], 1e-12));
        auto meterStarlight = [&](const glm::dvec3 &dir, double out[3]) {
            out[0] = out[1] = out[2] = 0.0;
            double dif[3], o[16];
            starlightComps(dir, dif, o);
            const double vAll = (double)o[3] + o[5], vDif = (double)o[4] + o[5] + kMeterDglFraction * vAll;
            const double ratio = vDif > 0.0 ? (1.0 + kMeterDglFraction) * vAll / vDif : 1.0;
            for (int b = 0; b < nb; ++b) out[b] = std::max(o[b] * ratio - (o[b] - dif[b]), 0.0) * uScale[b];
            if (nb == 1) out[1] = out[2] = out[0];
        };
        m.meanBand.assign((size_t)gw * gh, 0.0f);
        m.maxBand.assign((size_t)gw * gh, 0.0f);
        std::vector<float> capMean((size_t)gw * gh, 0.0f), capMax((size_t)gw * gh, 0.0f); // the same, each band held to the specular cap
        double sumAll = 0.0, sumC = 0.0, sumB[3] = {0, 0, 0}, sumBCap[3] = {0, 0, 0};
        size_t nC = 0, nSky = 0, nOver = 0;
        for (int gy = 0; gy < gh; ++gy)
            for (int gx = 0; gx < gw; ++gx)
            {
                const double x = m.tw * (gx + 0.5) / gw, y = m.th * (gy + 0.5) / gh;
                const double xi = (x - m.cx) / m.f, eta = (y - m.cy) / m.f;
                const glm::dvec3 d = glm::normalize(m.B.z + m.B.x * xi - m.B.y * eta);
                const glm::dvec3 c = V * toEnuM(m.F, d);
                double rgb[3] = {0, 0, 0};
                float a = 1.0f;
                if (c.z < -1e-9)
                {
                    const double px = ((c.x / -c.z) / tanX * 0.5 + 0.5) * W, py = ((-c.y / -c.z) / tanY * 0.5 + 0.5) * H;
                    if (px >= 0.0 && py >= 0.0 && px <= W && py <= H)
                    {
                        const double fx = px - 0.5, fy = py - 0.5;
                        const int x0 = std::clamp((int)std::floor(fx), 0, (int)W - 1), y0 = std::clamp((int)std::floor(fy), 0, (int)H - 1);
                        const int x1 = std::min(x0 + 1, (int)W - 1), y1 = std::min(y0 + 1, (int)H - 1);
                        const double tx = std::clamp(fx - x0, 0.0, 1.0), ty = std::clamp(fy - y0, 0.0, 1.0);
                        const float *p00 = &im.rgba[((size_t)y0 * W + x0) * 4], *p10 = &im.rgba[((size_t)y0 * W + x1) * 4];
                        const float *p01 = &im.rgba[((size_t)y1 * W + x0) * 4], *p11 = &im.rgba[((size_t)y1 * W + x1) * 4];
                        for (int k = 0; k < 3; ++k)
                        {
                            const double v = (p00[k] * (1 - tx) + p10[k] * tx) * (1 - ty) + (p01[k] * (1 - tx) + p11[k] * tx) * ty;
                            rgb[k] = std::isfinite(v) ? std::max(v, 0.0) : 0.0;
                        }
                        a = (tx < 0.5 ? (ty < 0.5 ? p00 : p01) : (ty < 0.5 ? p10 : p11))[3];
                    }
                }
                const double T = a > 0.0f ? 0.0 : std::clamp(-(double)a, 0.0, 1.0);
                if (a <= 0.0f) ++nSky;
                if (mwCounts && T > 0.0)
                {
                    double su[3];
                    meterStarlight(d, su);
                    const double ext = std::pow(10.0, -0.4 * atmExtinctionMag(m.F.obsEci, d, 0.0, kExt));
                    if (std::isfinite(ext))
                        for (int k = 0; k < 3; ++k) rgb[k] += su[k] * ext * T;
                }
                const double q = 1.0 + xi * xi + eta * eta, cos3 = 1.0 / (q * std::sqrt(q)); // a flat sensor's pixel off the axis
                double mean = 0.0, mx = 0.0, meanCap = 0.0, mxCap = 0.0;
                bool over = false;
                for (int b = 0; b < nb; ++b)
                {
                    const double v = (nb >= 3 ? rgb[b] : 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2]) * rate[b] * cos3;
                    const double cap = kMeterSpecularCapU * rate[b] * cos3, vc = std::min(v, cap);
                    over = over || v > cap;
                    mean += v / nb;
                    mx = std::max(mx, v);
                    sumB[b] += v;
                    meanCap += vc / nb;
                    mxCap = std::max(mxCap, vc);
                    sumBCap[b] += vc;
                }
                const size_t i = (size_t)gy * gw + gx;
                m.meanBand[i] = (float)mean;
                m.maxBand[i] = (float)mx;
                capMean[i] = (float)meanCap;
                capMax[i] = (float)mxCap;
                nOver += over ? 1 : 0;
            }
        const size_t n = (size_t)gw * gh;
        // The specular guard (SatelliteSimPhotoMeter.h): the points over the cap are metered as the cap while they are few.
        r.specularShare = (double)nOver / (double)n;
        r.specularGuard = nOver && I.solarNd <= 0.0 ? meterSpecularGuard(r.specularShare) : 0.0;
        if (r.specularGuard > 0.0)
        {
            const float g = (float)r.specularGuard;
            for (size_t i = 0; i < n; ++i)
            {
                m.meanBand[i] += (capMean[i] - m.meanBand[i]) * g;
                m.maxBand[i] += (capMax[i] - m.maxBand[i]) * g;
            }
            for (int b = 0; b < nb; ++b) sumB[b] += (sumBCap[b] - sumB[b]) * r.specularGuard;
        }
        for (int gy = 0; gy < gh; ++gy)
            for (int gx = 0; gx < gw; ++gx)
            {
                const double x = m.tw * (gx + 0.5) / gw, y = m.th * (gy + 0.5) / gh, mean = m.meanBand[(size_t)gy * gw + gx];
                sumAll += mean;
                if (std::abs(x - 0.5 * m.tw) < 0.25 * m.tw && std::abs(y - 0.5 * m.th) < 0.25 * m.th) sumC += mean, ++nC;
            }
        r.source = "scene";
        r.gridW = gw;
        r.gridH = gh;
        r.skyShare = (double)nSky / (double)n;
        r.rateAverage = sumAll / (double)n;
        r.rateCentre = kMeterCentreWeight * (nC ? sumC / (double)nC : r.rateAverage) + (1.0 - kMeterCentreWeight) * r.rateAverage;
        for (int b = 0; b < nb; ++b) r.rateBandsAverage[b] = sumB[b] / (double)n;
        {
            std::vector<float> hv = m.maxBand;
            const size_t k = std::min(n - 1, (size_t)std::floor(kMeterHighlightPct * (double)(n - 1) + 0.5));
            std::nth_element(hv.begin(), hv.begin() + (ptrdiff_t)k, hv.end());
            r.rateHighlight = hv[k];
            // The solar filter's highlight is the disc's brightest pixel: a wide lens's disc falls between the grid's points.
            if (I.solarNd > 0.0)
            {
                double pk = 0.0;
                for (size_t i = 0, c = (size_t)W * H; i < c; ++i)
                {
                    const float *p = &im.rgba[i * 4];
                    for (int b = 0; b < nb; ++b)
                    {
                        const double v = (nb >= 3 ? p[b] : 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]) * rate[b];
                        if (std::isfinite(v)) pk = std::max(pk, v);
                    }
                }
                r.rateHighlight = std::max(r.rateHighlight, pk);
            }
        }
        r.reduceMs = meterNowMs() - tf2;
        r.renderFrames = im.frames;
        r.renderMsPerFrame = im.msPerFrame;
        r.valid = true;
        r.serial = ++m.done;
        r.wallMs = meterNowMs() - m.tRequestMs;
        m.tReadingMs = meterNowMs();
        answer("");
    }

    // 6. The shutter's reading is in: apply it, then start. (Without a reading the shot goes with the settings as set.)
    if (m.shot.pending && m.shot.stage == 1 && !m.want && m.phase == Phase::Idle)
    {
        if (m.r.valid && m.r.serial > m.shot.doneAtRequest) meterApply(sim);
        else m.err = "auto exposure: no reading (" + m.err + "): the shot uses the settings as they are";
        m.shot.stage = 2;
    }
    if (m.shot.pending && m.shot.stage == 2)
    {
        m.shot.pending = false;
        if (!satphoto::camera().startSequence(m.shot.subs, m.shot.gap, m.shot.live)) m.err = "the shutter: the camera could not start";
    }
    if (m.wantApply) meterApply(sim);
    evaluate(*this, m); // the needle follows the settings as they change
}

// ── Harness: sensor meter [mode=average|centre|highlight] [comp=<EV>] [auto=0|1] [frames=<n>] [every=<s>] [read=0]
//    [apply=1] [shoot=1 [n=] [gap=] [live=1] [wait=0]] ──────────────────────────────────────────────────────────────
harness::Status SatelliteSim::PhotoState::harnessMeter(SatelliteSim &sim, harness::Active &a)
{
    using harness::Status;
    const harness::Command &c = a.cmd;
    Meter &api = meter();
    MeterImpl &m = impl();
    if (a.frame == 0)
    {
        if (c.has("mode"))
        {
            MeterMode mm;
            if (!meterModeFrom(c.str("mode"), mm))
            {
                a.error = "sensor meter: mode=average|centre|highlight";
                return Status::Error;
            }
            api.setMode(mm);
        }
        if (c.has("comp")) api.setCompensation(c.num("comp", 0.0));
        if (c.has("auto")) api.setAuto(c.flag("auto", false));
        if (c.has("frames")) api.settleFrames = std::clamp((int)c.num("frames", 8.0), 2, 600);
        if (c.has("every")) api.continuousS = std::max(0.0, c.num("every", 0.0));
        if (c.flag("shoot", false))
        {
            api.shootAuto((int)c.num("n", 1.0), c.num("gap", 0.0), c.flag("live", false));
            a.scratch["shoot"] = true;
            a.scratch["wait"] = c.flag("wait", true);
        }
        else if (c.flag("read", true))
        {
            if (!api.request())
            {
                a.error = "sensor meter: " + api.lastError();
                return Status::Error;
            }
        }
        a.scratch["t0"] = meterNowMs();
    }
    const bool shoot = a.scratch.value("shoot", false);
    if (api.busy() || api.shotPending())
    {
        a.scratch["progress"] = m.phase == MeterImpl::Phase::Render ? "rendering the scene" : "waiting";
        return Status::Pending;
    }
    if (shoot && a.scratch.value("wait", true) && (exposing || satphoto::camera().status().sequenceActive || !satphoto::camera().idle()))
    {
        a.scratch["progress"] = "the exposure";
        return Status::Pending;
    }
    // check=1 (after a shot): the raw frame by the meter's own weighting, from two `sensor cam stats` rectangles (the
    // whole frame and the middle half x half), against the target and against the meter's prediction.
    if (shoot && c.flag("check", false))
    {
        Camera &C = satphoto::camera();
        if (!a.scratch.contains("jobAll"))
        {
            a.scratch["jobAll"] = C.requestStats(CameraView::Raw, 0, 0, 0, 0);
            a.scratch["jobMid"] = C.requestStats(CameraView::Raw, (int)(tw / 4), (int)(th / 4), (int)(tw / 2), (int)(th / 2));
        }
        // png=<name>: the raw frame as shot, linear from 0 to its own clip level (one mapping for every frame, so two
        // frames compare by exposure), into the run's captures.
        if (c.has("png") && !a.scratch.contains("jobPng") && sim.harnessRunner_)
        {
            evaluate(*this, m);
            const std::string path = sim.harnessRunner_->runDir() + "/captures/" + c.str("png") + ".png";
            a.scratch["jobPng"] = C.requestPng(CameraView::Raw, path, 0.0, m.r.clipE > 0.0 ? m.r.clipE : 1.0, 1e-3, true);
            a.result["png"] = "captures/" + c.str("png") + ".png";
        }
        const uint64_t jA = a.scratch["jobAll"].get<uint64_t>(), jM = a.scratch["jobMid"].get<uint64_t>();
        if (!C.jobDone(jA) || !C.jobDone(jM) || (a.scratch.contains("jobPng") && !C.jobDone(a.scratch["jobPng"].get<uint64_t>())))
        {
            a.scratch["progress"] = "raw statistics";
            return Status::Pending;
        }
        const nlohmann::json all = C.jobResult(jA), mid = C.jobResult(jM);
        if (a.scratch.contains("jobPng")) (void)C.jobResult(a.scratch["jobPng"].get<uint64_t>()); // (dropped: the file is the result)
        evaluate(*this, m);
        const MeterReading &r = m.r;
        if (all.contains("bands") && mid.contains("bands") && r.valid && r.clipE > 0.0)
        {
            double wAll = 0.0, wMid = 0.0;
            const size_t nb = all["bands"].size();
            for (size_t b = 0; b < nb; ++b)
            {
                wAll += all["bands"][b].value("mean", 0.0) / (double)nb;
                wMid += mid["bands"][b].value("mean", 0.0) / (double)nb;
            }
            const double centre = kMeterCentreWeight * wMid + (1.0 - kMeterCentreWeight) * wAll;
            const double frameE = meter().mode == MeterMode::Centre ? centre : wAll; // (highlight: not from two rectangles)
            const double lvl = frameE / r.clipE;
            const uint64_t sat = all.value("saturated", (uint64_t)0);
            const double samples = (double)all.value("width", 0) * all.value("height", 0) * (all.value("bayer", false) ? 1.0 : (double)nb);
            nlohmann::json ck = {{"frame_mean_e", wAll},
                                 {"frame_centre_weighted_e", centre},
                                 {"frame_level", lvl},
                                 {"frame_ev_vs_target", lvl > 0.0 && r.targetFraction > 0.0 ? std::log2(lvl / r.targetFraction) : -30.0},
                                 {"frame_ev_vs_meter", lvl > 0.0 && r.level > 0.0 ? std::log2(lvl / r.level) : -30.0},
                                 {"saturated_share", samples > 0.0 ? (double)sat / samples : 0.0},
                                 {"saturated", sat},
                                 {"clip_e", r.clipE}};
            if (meter().mode == MeterMode::Highlight) ck["note"] = "highlight mode: frame_level is the average";
            // The same weighting on the noise-free target electrons (not clipped: the agreement where the raw clips).
            if (sim.ctx_ && img && !parked && readTarget(*sim.ctx_) && cpuPx && imgW > 0 && imgH > 0)
            {
                const int nbT = std::min(bands(), 3);
                double sA = 0.0, sM = 0.0;
                size_t nM = 0;
                for (uint32_t y = 0; y < imgH; ++y)
                    for (uint32_t x = 0; x < imgW; ++x)
                    {
                        double v = 0.0;
                        for (int b = 0; b < nbT; ++b) v += cpuPx[((size_t)y * imgW + x) * 4 + (size_t)b] / nbT;
                        sA += v;
                        if (x >= imgW / 4 && x < imgW / 4 + imgW / 2 && y >= imgH / 4 && y < imgH / 4 + imgH / 2) sM += v, ++nM;
                    }
                const double tAll = sA / ((double)imgW * imgH), tMid = nM ? sM / (double)nM : tAll;
                const double tE = meter().mode == MeterMode::Centre ? kMeterCentreWeight * tMid + (1.0 - kMeterCentreWeight) * tAll : tAll;
                const double tl = tE / r.clipE;
                ck["target_e"] = tE;
                ck["target_level"] = tl;
                ck["target_ev_vs_meter"] = tl > 0.0 && r.level > 0.0 ? std::log2(tl / r.level) : -30.0;
                ck["target_ev_vs_target"] = tl > 0.0 && r.targetFraction > 0.0 ? std::log2(tl / r.targetFraction) : -30.0;
            }
            a.result["check"] = ck;
        }
        else
            a.result["check"] = {{"error", "no raw statistics"}, {"all", all}, {"mid", mid}};
    }
    if (!shoot && c.flag("apply", false))
    {
        if (!m.r.valid)
        {
            a.error = "sensor meter: no valid reading to apply (" + api.lastError() + ")";
            return Status::Error;
        }
        meterApply(sim);
        a.result["applied"] = true;
    }
    evaluate(*this, m);
    a.result["meter"] = api.json();
    a.result["wall_ms"] = meterNowMs() - a.scratch.value("t0", meterNowMs());
    if (shoot) a.result["shot"] = {{"exposure_s", exposureS}, {"f_number", cur().focalRatio()}, {"gain_scale", satphoto::camera().settings.gainScale}, {"error", api.lastError()}};
    return Status::Done;
}
