// A phone's launch plumes (web/MOBILE.md "Launch plumes"; behind phoneProtoPlumes). The exhaust is the desktop's own
// (LaunchImpl::buildParcels, on a worker); how it is drawn is not: a burn's trail is a chain of tapered pieces, each a quad whose
// fragment works out its optical depth along the ray (phone_plume.frag), added up in two small pictures and laid over
// the finished sky and stars at once (phone_plume_lay.frag). At most kMost pieces and kMostTexels texels a frame, each picture in a submit of its own.
#include "SatelliteSimPhonePlumes.h"
#include "SatPhotometry.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <stdexcept>

namespace
{
constexpr double kR = (double)satphot::kEarthRadiusM;
constexpr double kMostTexels = 1.8e6;  // written a frame, both pictures together
constexpr double kLaidTexels = 6.5e5;  // of the picture that is laid over the screen, at most
constexpr double kVacNightBoost = 5.0; // (SatelliteSimLaunches.cpp's)
struct DrawPC // phone_plume.vert / .frag
{
    glm::vec4 right, up, fwd, sun;
    glm::vec4 half; // tangents of half the view across, up; the picture's part in use; the scene depth's texels a texel
};
struct LayPC // phone_plume_lay.frag
{
    glm::vec4 tone, ev[3];
    float expo, wide, high, sky;
    float thins, pad[3];
};

double mixd(double a, double b, double f) { return a + (b - a) * f; }

// The exhaust ice's phase at an angle and its mean colour, by radius (assets/textures/plume_mie.rgba16f at eight angles).
void icePhase(double rUm, double cosT, double &phase, glm::dvec3 &mean)
{
    static const float kPh[12][8] = {
        {1.822f, 1.791f, 1.562f, 1.052f, 0.765f, 0.867f, 1.141f, 1.277f}, {2.189f, 2.146f, 1.837f, 1.158f, 0.756f, 0.765f, 0.938f, 1.024f},
        {3.105f, 3.029f, 2.482f, 1.353f, 0.680f, 0.514f, 0.527f, 0.545f}, {5.250f, 5.059f, 3.764f, 1.465f, 0.393f, 0.135f, 0.120f, 0.136f},
        {9.180f, 8.594f, 5.039f, 0.888f, 0.133f, 0.073f, 0.094f, 0.134f}, {17.31f, 15.18f, 5.191f, 0.308f, 0.102f, 0.062f, 0.060f, 0.112f},
        {32.41f, 24.64f, 2.859f, 0.306f, 0.083f, 0.053f, 0.087f, 0.084f}, {52.94f, 29.17f, 2.355f, 0.315f, 0.092f, 0.074f, 0.111f, 0.049f},
        {71.13f, 16.80f, 3.068f, 0.467f, 0.126f, 0.120f, 0.248f, 0.385f}, {179.8f, 15.54f, 2.027f, 0.401f, 0.095f, 0.086f, 0.248f, 0.777f},
        {330.0f, 9.672f, 2.170f, 0.320f, 0.066f, 0.058f, 0.187f, 0.767f}, {678.0f, 10.49f, 2.275f, 0.282f, 0.046f, 0.048f, 0.152f, 0.424f}};
    static const float kMean[12][3] = {{0.538f, 1.025f, 2.391f}, {0.561f, 1.034f, 2.211f}, {0.621f, 1.038f, 1.961f}, {0.653f, 1.038f, 1.844f},
                                       {0.713f, 1.039f, 1.617f}, {0.781f, 1.036f, 1.399f}, {0.886f, 1.028f, 1.105f}, {1.073f, 0.997f, 0.775f},
                                       {1.159f, 0.953f, 0.931f}, {0.942f, 1.020f, 1.001f}, {1.029f, 0.992f, 0.984f}, {1.012f, 0.998f, 0.985f}};
    static const double kAng[8] = {0, 10, 30, 60, 90, 120, 150, 180};
    const double row = glm::clamp(11.0 * std::log(rUm * 20.0) / std::log(60.0), 0.0, 10.999), fr = row - std::floor(row);
    const int i = (int)row;
    const double a = glm::degrees(std::acos(glm::clamp(cosT, -1.0, 1.0)));
    int k = 0;
    while (k < 6 && a > kAng[k + 1])
        ++k;
    const double fa = glm::clamp((a - kAng[k]) / (kAng[k + 1] - kAng[k]), 0.0, 1.0);
    const auto at = [&](int r) { return mixd(std::log((double)kPh[r][k]), std::log((double)kPh[r][k + 1]), fa); };
    phase = std::min(std::exp(mixd(at(i), at(i + 1), fr)), 12.0); // (the halo right round the Sun is one light, not a trail)
    mean = glm::mix(glm::dvec3(kMean[i][0], kMean[i][1], kMean[i][2]), glm::dvec3(kMean[i + 1][0], kMean[i + 1][1], kMean[i + 1][2]), fr);
}

double iceRadiusUm(double h) // plume_mie.glsl plumeReffUm
{
    static const double kH[7] = {0, 15, 35, 60, 100, 150, 1e9}, kU[7] = {3.0, 3.0, 0.8, 0.25, 0.1, 0.06, 0.06};
    const double k = std::max(h * 0.001, 0.0);
    int i = 0;
    while (i < 5 && k > kH[i + 1])
        ++i;
    return std::exp(mixd(std::log(kU[i]), std::log(kU[i + 1]), std::min((k - kH[i]) / (kH[i + 1] - kH[i]), 1.0)));
}
} // namespace

bool SatelliteSim::phonePlumesDesktop()
{
    static const bool on = [] { const char *e = std::getenv("SATLIGHTSIM_PHONE_PLUMES"); return phone::active() && e && std::strcmp(e, "desktop") == 0; }();
    return on;
}

void SatelliteSim::PhonePlumesDelete::operator()(PhonePlumes *p) const { delete p; }

#ifdef __EMSCRIPTEN__
extern "C" int vkwReady(VkPipeline p); // web/vkwgpu/resources.cpp: made? starts it when nobody has
#endif

PhoneTrail PhoneTrail::from(const std::vector<launch::Parcel> &ps)
{
    PhoneTrail t;
    t.parcels.reserve(ps.size());
    t.states.reserve(ps.size() * kAges);
    double along = 0.0;
    int stream = -1;
    for (const launch::Parcel &q : ps)
    {
        if (q.thin || q.age.empty()) // (a vent's jets: orbital_fx draws the steady one)
            continue;
        if (q.stream != stream)
            along = 0.0, stream = q.stream;
        along += q.len;
        t.parcels.push_back({q.t0, q.c.front(), (float)std::max(q.dt, 1e-3), (float)(q.kappa * q.m), (float)q.albedo, (float)q.len, (float)along, q.maxAge(),
                             q.tint, (int16_t)q.stream, (uint8_t)q.stage, (uint8_t)q.ground, (uint8_t)q.turb});
        t.puffs += q.ground != 0;
        for (int j = 0; j < kAges; ++j)
        {
            glm::dvec3 c = q.c.back();
            double sig = q.sig.back(), cond = 0.0, sweep = q.sweep.back();
            q.at(kA0 * (std::exp2(kStep * j) - 1.0), c, sig, cond, &sweep);
            t.states.push_back({glm::vec3(c - q.c.front()), (float)sig, (float)cond, (float)std::min(sweep, 1e6)});
        }
    }
    return t;
}

void SatelliteSim::phonePlumesBegin()
{
    if (!phonePlumesOn())
        return;
    if (!phonePlumes_)
        phonePlumes_.reset(new PhonePlumes);
    PhonePlumes &p = *phonePlumes_;
    ++p.frame;
    p.views.clear();
    p.visitMs = 0.0;
    for (auto it = p.trails.begin(); it != p.trails.end();) // out of the list for 10 s: its memory back (a job is waited for by nobody)
    {
        const bool busy = it->second.job.valid() && it->second.job.wait_for(std::chrono::seconds(0)) != std::future_status::ready;
        it = !busy && it->second.seen + 300u < p.frame ? p.trails.erase(it) : std::next(it);
    }
}

// The pieces in view, from the launches phonePlumesBegin's frame has listed. After the engine lights are known.
void SatelliteSim::phonePlumesPlan(const VulkanContext &ctx)
{
    if (!phonePlumes_)
        return;
    PhonePlumes &p = *phonePlumes_;
    p.ready = false;
    p.pieces.clear();
    p.fine = 0, p.cover = 0.0f;
    if (!phonePlumesOn() || p.views.empty() || !kDustMapped)
        return;
    const auto clock0 = std::chrono::steady_clock::now();
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay, th = earthRotationAngle(t), ct = std::cos(th), st = std::sin(th);
    const glm::dvec3 eye = obsEyeEcefD(), up = glm::normalize(glm::dvec3(obsDir));
    const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), up)), north = glm::cross(up, east);
    const glm::dvec3 sE = glm::normalize(glm::dvec3(sunDirECI)), sun(ct * sE.x + st * sE.y, -st * sE.x + ct * sE.y, sE.z);
    const glm::dmat3 V(glm::mat3(camera.viewMatrix()));
    const double tY = std::tan(glm::radians((double)camera.fovYDeg) * 0.5), tX = tY * (double)ctx.swapExtent.width / (double)ctx.swapExtent.height;
    const VkExtent2D e = computeHalfExtent(ctx);
    const double texel = 2.0 * tY / (double)std::max(e.height, 1u); // of the fine picture, rad
    const double dayness = glm::clamp(((double)sunDirENU.w + 0.1) / 0.3, 0.0, 1.0);
    const double night = mixd(10.0, 4.0 * glm::pi<double>(), dayness), unit = 4.0 * glm::pi<double>();
    const double kExt = static_cast<const GpuCloudParams *>(cloudParamsMapped)->extinctionCoeff;
    const GpuDustCloud *lights = reinterpret_cast<const GpuDustCloud *>(static_cast<const char *>(kDustMapped) + 16) + kMaxDustClouds;
    const auto toEnu = [&](const glm::dvec3 &v) { return glm::dvec3(glm::dot(v, east), glm::dot(v, north), glm::dot(v, up)); };
    const auto ss = [](double a, double b, double x) { return glm::smoothstep(a, b, x); };

    struct Knot
    {
        glm::dvec3 c;                 // Earth-fixed
        double sig, cond, sweep, age, along;
        const PhoneTrail::Parcel *of;
        double area = 0.0, len = 0.0; // of the piece before it
        glm::vec4 light, round;       // Piece::c0, i0
        double thin = 1.0, flat = 1.0, old = 0.0, streak = 0.0, billow = 0.0;
        glm::vec3 steam, blue;        // the pad's cloud by day: the sunlight on it, grey; the sky's
        glm::dvec3 rel;
    };
    static std::vector<PhoneTrail::State> ps;
    static std::vector<uint8_t> ok;
    static std::vector<Knot> kn;
    std::vector<PhonePlumes::Piece> &out = p.pieces;
    struct Got { float cover; bool wide; };
    static std::vector<Got> got;
    static std::vector<std::pair<glm::vec3, glm::vec3>> steam; // of the puffs: Knot::steam, blue
    got.clear();

    // The light on a knot: the Sun through the air and the ozone, the ice's colour and phase, the blue sky's, the engines' (as
    // launchFillVisuals' addPlume and cloud_march.comp's dustCloudsCS work it out; here once a knot).
    const auto lit = [&](Knot &k) {
        const glm::dvec3 C = k.c;
        const double r = glm::length(C), h = r - kR, ext = atmExtinctionMag(C, sun, 0.0, 1.0);
        glm::dvec3 tr(std::pow(10.0, -0.4 * std::min(0.11 * ext, 30.0)), std::pow(10.0, -0.4 * std::min(0.2 * ext, 30.0)), std::pow(10.0, -0.4 * std::min(0.42 * ext, 30.0)));
        const double cz = glm::dot(C, sun) / r, rO = kR + 25000.0, low = cz < 0.0 ? r * std::sqrt(std::max(1.0 - cz * cz, 0.0)) : r;
        const double sec = std::min(1.0 / std::sqrt(std::max(1.0 - (r / rO) * (r / rO) * (1.0 - cz * cz), 1e-3)), 12.0) * (1.0 - ss(rO, rO + 10000.0, low));
        tr *= glm::dvec3(std::exp(-0.019 * sec), std::exp(-0.027 * sec), std::exp(-0.0016 * sec));
        const double sp = glm::dot(C, sun), shade = sp > 0.0 ? 1.0 : ss(kR * 0.9995, kR * 1.003, glm::length(C - sp * sun));
        const double range = std::max(glm::length(k.rel), 1.0);
        const glm::dvec3 dir = k.rel / range;
        double ph;
        glm::dvec3 ice;
        icePhase(iceRadiusUm(h), glm::dot(dir, sun), ph, ice);
        const double vac = (1.0 - dayness) * ss(70000.0, 130000.0, h);
        const double seen = std::pow(10.0, -0.4 * std::min(atmExtinctionMag(eye, dir, range, kExt), 30.0));
        const glm::dvec3 tint = glm::dvec3(k.of->tint) * ((double)k.of->albedo * mixd(k.of->turb ? 0.5 : 1.0, k.of->ground ? 1.5 : 1.5 - 0.3 * ss(3000.0, 12000.0, h), dayness)); // (by eye, beside the PC's)
        const glm::dvec3 S = tr * ice * tint * (night * (1.0 + (mixd(kVacNightBoost, 1.35, k.old * ss(160.0, 690.0, k.age)) - 1.0) * vac) * shade * (double)launchPlumeBright * seen);
        k.light = glm::vec4(glm::vec3(S * (ph / unit)), (float)(unit / ph));
        const double amb = ss(-0.1, 0.25, cz) * std::exp(-std::max(h, 0.0) / 15000.0);
        glm::dvec3 I = glm::dvec3(0.62, 0.78, 1.0) * tint * (unit * amb * 0.18 * (double)launchPlumeBright);
        k.steam = glm::vec3(tr * glm::dvec3(k.of->tint) * ((double)k.of->albedo * night * shade * (double)launchPlumeBright * seen));
        k.blue = glm::vec3(I * (seen / 1.5));
        if (k.of->ground)
            I *= 1.0 - dayness;       // (in blue)
        const glm::dvec3 q = toEnu(k.rel);
        for (uint32_t i = 0; i < engineLightCount; ++i)
        {
            const glm::dvec3 d = q - glm::dvec3(lights[i].c);
            const double r2 = glm::dot(d, d), R2 = (double)lights[i].col.z * lights[i].col.z;
            if (r2 < R2)
                I += glm::dvec3(lights[i].ia) * (0.6 * (double)k.of->albedo * lights[i].c.w * (1.0 - ss(0.36 * R2, R2, r2)) /
                                                 (r2 + k.sig * k.sig + (double)lights[i].ia.w * lights[i].ia.w));
        }
        // How much of the sky's light comes from in front of it (by day the blue, by night the glow): that stays.
        const double front = (1.0 - seen) / std::max(1.0 - std::pow(10.0, -0.4 * atmExtinctionMag(eye, dir, 0.0, kExt)), 0.02);
        // The eye inside it: thinner round itself. High up at night, exhaust the Sun does not reach would only be a hole in the lit one behind it.
        k.cond *= mixd(0.1, 1.0, ss(1.3, 3.0, glm::length(k.rel + ((k.flat - 1.0) * glm::dot(k.rel, C / r)) * (C / r)) / k.sig)) *
                  mixd(1.0, 0.08 + 0.92 * ss(0.0, 0.1, shade * tr.y), (1.0 - dayness) * ss(25000.0, 50000.0, h));
        // By day thin exhaust scatters as much of the sky toward the eye as it hides (cloud_march.comp's give-back); the pad's cloud has its own light.
        const double back = k.of->ground ? 0.0 : 0.85 * (double)k.of->albedo * dayness, fr = glm::clamp(front, 0.0, 1.0);
        k.round = glm::vec4(glm::vec3(I * seen), (float)(fr + (1.0 - fr) * back));
    };

    // Is a ball behind the Earth?
    const double eyeR = glm::length(eye);
    const auto sunk = [&](const glm::dvec3 &rel, double s) {
        const double d = glm::length(rel), R = kR - 4.0 * s - 9000.0, x = -glm::dot(eye, rel) / d; // (how far along the closest to the centre is)
        return x > 0.0 && x < d && R > 0.0 && eyeR * eyeR - x * x < R * R;
    };
    // A piece's quad on the picture, or false: none of it shows.
    const auto place = [&](PhonePlumes::Piece &q, double reach0, double reach1, Got &g) {
        const glm::dvec3 a = V * glm::dvec3(q.p0), b = V * glm::dvec3(q.p1); // x right, y up, z back
        const double da = -a.z, db = -b.z, ra = reach0 * q.p0.w, rb = reach1 * q.p1.w;
        g.wide = true, g.cover = 1.0f;
        q.q0.w = -1.0f;
        if (std::max(da + ra, db + rb) <= 0.0)
            return false;
        if (da > 1.6 * ra + 1.0 && db > 1.6 * rb + 1.0)
        {
            const glm::dvec2 A(a.x / da, a.y / da), B(b.x / db, b.y / db);
            const double wa = 1.12 * ra / da * (1.0 + glm::dot(A, A)) + 1.5 * texel, wb = 1.12 * rb / db * (1.0 + glm::dot(B, B)) + 1.5 * texel;
            const double x0 = std::max(std::min(A.x - wa, B.x - wb), -tX), x1 = std::min(std::max(A.x + wa, B.x + wb), tX);
            const double y0 = std::max(std::min(A.y - wa, B.y - wb), -tY), y1 = std::min(std::max(A.y + wa, B.y + wb), tY);
            if (x0 >= x1 || y0 >= y1)
                return false;
            q.q0 = glm::vec4((float)A.x, (float)A.y, (float)B.x, (float)wa);
            q.q1.x = (float)B.y, q.q1.y = (float)wb;
            g.cover = (float)(std::min((x1 - x0) * (y1 - y0), (glm::length(B - A) + wa + wb) * (wa + wb)) / (4.0 * tX * tY));
            g.wide = std::min(q.p0.w / da, q.p1.w / db) > 9.0 * texel;
        }
        return true;
    };
    // The least optical depth that counts, in this light: a tenth of a step of the screen (many lie one over another), small by night and
    // larger on a day's sky.
    const double expo = skyExposure(), stepOf = mixd(0.00005, 0.0006, dayness);
    const auto least = [&](const Knot &k) { // (the light it adds, and what it takes of the sky behind)
        const double L = expo * std::max({(double)k.light.x + 0.08 * k.round.x, (double)k.light.y + 0.08 * k.round.y, (double)k.light.z + 0.08 * k.round.z});
        return 1.0 / std::clamp(L / stepOf + 0.35 * (1.0 - k.round.w) / mixd(0.01, 0.0015, dayness), 1.0, 2e5);
    };
    // How far out a piece can be seen, in sigmas, from its optical depth over the least
    const auto reachOf = [](double x) { return glm::clamp(std::sqrt(2.0 * std::log(std::max(x, 1.01))), 1.0, 4.4); };

    std::sort(p.views.begin(), p.views.end(), [](const PhonePlumes::View &a, const PhonePlumes::View &b) { return a.range < b.range; });
    constexpr double kStreakShare = 0.5;
    static const double kShare[4] = {0.4, 0.45, 0.5, 1.0}; // of what the nearer ones left
    const size_t nv = p.views.size();
    size_t shown = 0; // launches with a piece on the picture: the nearest four of them
    for (size_t v = 0; v < nv && v < 10 && shown < 4; ++v)
    {
        const PhonePlumes::View &w = p.views[v];
        PhonePlumes::Trail &T = *w.trail;
        const PhoneTrail &tr = T.t;
        const size_t n = tr.parcels.size(), before = out.size();
        const int most = nv == 1 ? 200 : (int)(kShare[shown] * (double)(PhonePlumes::kMost - before)), puffs = std::min((int)(most * mixd(0.3, 0.5, dayness)), (int)mixd(44.0, 80.0, dayness));
        const double gain = (double)launchPlumeGain * T.appear;
        ps.resize(n), ok.resize(n);
        for (size_t i = 0; i < n; ++i)
        {
            ok[i] = tr.at(i, w.tau - tr.parcels[i].t0, ps[i]);
            ps[i].sig *= launchPlumeWidth;
        }
        const auto at = [&](size_t i) { return tr.parcels[i].p0 + glm::dvec3(ps[i].off); };
        const double streakEnd = std::min((double)launchStreakLengthS * (1.0 + 1.0 / std::max((double)launchStreakDiffusion, 0.05)), 120.0);

        for (int attempt = 0; attempt < 5; ++attempt)
        {
            out.resize(before), got.resize(before);
            const auto finish = [&](size_t first) { // the knots of one burn, oldest first, into pieces
                if (kn.size() < first + 2)
                    return;
                for (size_t i = first; i < kn.size(); ++i)
                {
                    Knot &k = kn[i];
                    k.rel = k.c - eye;
                    const double h = glm::length(k.c) - kR;
                    const bool ascentVac = k.of->stage == 1 && !k.of->ground && !k.of->turb && k.of->t0 < w.t2;
                    // Old exhaust high up lies in layers (SatelliteSimPlumeShell.cpp's heights of them), but for the bell while its streaks show.
                    const double jelly = ascentVac ? ss(100000.0, 110000.0, h) * (1.0 - ss(0.7 * streakEnd, streakEnd, k.age)) : 0.0;
                    const double low = glm::clamp(k.sig, 2600.0, 18000.0), layer = ss(60000.0, 80000.0, h) * ss(150.0, 540.0, k.age);
                    const double high = mixd(mixd(low, glm::clamp(k.sig, 3200.0, 5500.0), layer), glm::clamp(k.sig, 4500.0, 30000.0), ss(92000.0, 108000.0, h));
                    k.old = ss(38000.0, 58000.0, h) * ss(75.0, 180.0, k.age) * (1.0 - jelly);
                    k.flat = std::pow(std::max(k.sig / high, 1.0), k.old);
                    // The PC lays this exhaust in a map of 25 - 40 km a texel: the near of it widens to a dome, the far and widest of it all but goes.
                    const double was = k.cond, wide = mixd(k.sig, std::max(k.sig, 40000.0), k.old * ss(105000.0, 125000.0, h));
                    k.cond *= 1.0 - 0.8 * k.old * ss(70000.0, 130000.0, k.sig);
                    k.flat *= wide / k.sig, k.sig = wide;
                    lit(k);
                    k.thin = was > 0.0 ? k.cond / was : 1.0;
                    k.streak = ascentVac ? ss(95000.0, 140000.0, h) * (1.0 - ss(0.35 * (double)launchStreakLengthS, streakEnd, k.age)) * std::min(1.0, (double)launchStreakBright) * ss(0.5, 2.5, k.sig / (texel * glm::length(k.rel))) : 0.0;
                    k.billow = 0.6 * (double)launchPlumeBillows * (1.0 - ss(45000.0, 90000.0, h)) * ss(0.2, 2.0, k.age) * ss(2.0, 7.0, k.sig / (texel * glm::length(k.rel))); // (too fine for the picture: none)
                }
                for (size_t i = first + 1; i < kn.size(); ++i)
                {
                    const Knot &a = kn[i - 1], &b = kn[i];
                    if (!(b.area > 1.0) || !(b.len > 0.5) || (sunk(a.rel, a.sig) && sunk(b.rel, b.sig)))
                        continue;
                    const auto lam = [&](size_t j) { // at a knot: of the pieces on its two sides together
                        double A = 0.0, L = 0.0;
                        if (j > first && kn[j].len > 0.5) A += kn[j].area, L += kn[j].len;
                        if (j + 1 < kn.size() && kn[j + 1].len > 0.5) A += kn[j + 1].area, L += kn[j + 1].len;
                        return A / std::max(L, 1.0);
                    };
                    PhonePlumes::Piece q{};
                    const double la = lam(i - 1) * a.thin * (1.0 - kStreakShare * a.streak), lb = lam(i) * b.thin * (1.0 - kStreakShare * b.streak);
                    // (never thinner on the picture than most of a texel: the same cross-section, wider)
                    const double sa = std::max(a.sig, 0.7 * texel * glm::length(a.rel)), sb = std::max(b.sig, 0.7 * texel * glm::length(b.rel));
                    q.p0 = glm::vec4(glm::vec3(toEnu(a.rel)), (float)sa), q.p1 = glm::vec4(glm::vec3(toEnu(b.rel)), (float)sb);
                    q.c0 = a.light, q.c1 = b.light, q.i0 = a.round, q.i1 = b.round;
                    q.k = glm::vec4((float)la, (float)lb, (float)a.along, (float)b.along);
                    const glm::dvec3 ax = (b.c - a.c) / b.len;
                    glm::dvec3 side = glm::cross(ax, a.c);
                    side = glm::length(side) > 1e-3 * glm::length(a.c) ? glm::normalize(side) : east;
                    q.b = glm::vec4(glm::vec3(toEnu(side)), 0.0f);
                    q.h = glm::vec4((float)a.billow, (float)b.billow, 0.28f, (float)(0.7 * dayness * (1.0 - ss(3000.0, 12000.0, 0.5 * (glm::length(a.c) + glm::length(b.c)) - kR))));
                    // (end-on the column is the piece's length: seen from there it reaches further out)
                    const glm::dvec3 view = glm::normalize(a.rel + b.rel);
                    const double sine = std::max(glm::length(glm::cross(view, ax)), 0.05);
                    const double flat = std::sqrt(a.flat * b.flat);
                    const glm::dvec3 upP = glm::normalize(a.c + b.c);
                    const double cu = glm::dot(view, upP), fs = flat / std::sqrt(1.0 + (flat * flat - 1.0) * cu * cu);
                    const double xa = fs * la / (2.5 * sa * sine) / least(a), xb = fs * lb / (2.5 * sb * sine) / least(b);
                    if (std::max(xa, xb) < 1.0)
                        continue;
                    const double ra = reachOf(xa), rb = reachOf(xb);
                    Got g;
                    if (!place(q, ra, rb, g))
                        continue;
                    const glm::dvec3 U = toEnu(upP), A = toEnu(a.rel), B = toEnu(b.rel);
                    const glm::dvec3 A1 = A + ((flat - 1.0) * glm::dot(A, U)) * U, B1 = B + ((flat - 1.0) * glm::dot(B, U)) * U;
                    q.p0 = glm::vec4(glm::vec3(A1), q.p0.w), q.p1 = glm::vec4(glm::vec3(B1), q.p1.w);
                    const float shorter = (float)(b.len / std::max(glm::length(B1 - A1), 1.0)); // (the same exhaust on the stretched length)
                    q.k.x *= shorter, q.k.y *= shorter;
                    q.flat = glm::vec4(glm::vec3(U), (float)flat);
                    out.push_back(q), got.push_back(g);
                }
                // The streaks where the engines' plumes meet: threads round the bell, each with its share (launchFillVisuals' numbers).
                const auto side = [&](size_t i, int k) {
                    const glm::dvec3 ax = glm::normalize(kn[std::min(i + 1, kn.size() - 1)].c - kn[i > first ? i - 1 : i].c + glm::dvec3(1e-3, 0, 0));
                    glm::dvec3 r1 = glm::cross(ax, glm::normalize(kn[i].c));
                    r1 = glm::length(r1) > 1e-6 ? glm::normalize(r1) : glm::dvec3(1, 0, 0);
                    const double ang = glm::two_pi<double>() * (launch::hash01(w.seed, 41, 2) + (k + 0.5) / w.streaks);
                    return kn[i].rel + (1.0 + 0.8 * launch::hash01(w.seed, 42 + (uint64_t)k, 3)) * (double)launchStreakSpread * kn[i].sig *
                                           (std::cos(ang) * r1 + std::sin(ang) * glm::cross(ax, r1));
                };
                const auto thread = [&](const Knot &k) { return std::max(0.1 * k.sig * (1.0 + 3.0 * (double)launchStreakDiffusion * k.age / std::max((double)launchStreakLengthS, 1.0)), 60.0); };
                for (size_t i = first + 1; i < kn.size(); ++i)
                {
                    const Knot &a = kn[i - 1], &b = kn[i];
                    if (!(a.streak + b.streak > 0.02) || !(b.area > 1.0) || !(b.len > 0.5))
                        continue;
                    for (int k = 0; k < w.streaks; ++k)
                    {
                        const glm::dvec3 A = side(i - 1, k), B = side(i, k);
                        const double len = std::max(glm::length(B - A), 1.0), each = kStreakShare * b.area / (len * w.streaks);
                        const double sa = std::max(thread(a), 0.7 * texel * glm::length(A)), sb = std::max(thread(b), 0.7 * texel * glm::length(B));
                        PhonePlumes::Piece q{};
                        q.p0 = glm::vec4(glm::vec3(toEnu(A)), (float)sa), q.p1 = glm::vec4(glm::vec3(toEnu(B)), (float)sb);
                        q.c0 = a.light, q.c1 = b.light, q.i0 = a.round, q.i1 = b.round;
                        q.k = glm::vec4((float)(each * a.streak * a.thin), (float)(each * b.streak * b.thin), 0.0f, 0.0f);
                        q.b = glm::vec4(1.0f, 0.0f, 0.0f, 0.0f);
                        q.flat = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
                        const double xa = q.k.x / (2.5 * sa) / least(a), xb = q.k.y / (2.5 * sb) / least(b);
                        Got g;
                        if (std::max(xa, xb) > 1.0 && place(q, reachOf(xa), reachOf(xb), g))
                            out.push_back(q), got.push_back(g);
                    }
                }
                kn.resize(first);
            };
            kn.clear();
            // How long a piece may be: its width, or a small part of the picture.
            const auto level = [&](size_t i) {
                size_t a = i > 0 && ok[i - 1] && tr.parcels[i - 1].stream == tr.parcels[i].stream ? i - 1 : i;
                size_t b = i + 1 < n && ok[i + 1] && tr.parcels[i + 1].stream == tr.parcels[i].stream ? i + 1 : i;
                const double d = b > a ? glm::length(at(b) - at(a)) / (double)(b - a) : tr.parcels[i].len;
                const double want = std::max(0.9 * (double)ps[i].sig, glm::length(at(i) - eye) * tY / 45.0) * T.coarse;
                return glm::clamp(std::log2(want / std::max(d, 1.0)), 0.0, 6.0);
            };
            for (size_t i = 0; i < n;)
            {
                const int s = tr.parcels[i].stream;
                if (s < 0)
                {
                    ++i;
                    continue;
                }
                size_t j = i;
                while (j < n && tr.parcels[j].stream == s)
                    ++j;
                // [i, j): one burn. y = its youngest parcel out, the burn going on if there is a next.
                size_t y = j;
                while (y > i && !(w.tau >= tr.parcels[y - 1].t0))
                    --y;
                const bool burning = y > i && y < j && w.stage >= 0 && tr.parcels[y - 1].stage == w.stage && !tr.parcels[i].turb;
                double sum = 0.0;
                const Knot *last = nullptr;
                const auto add = [&](Knot k) {
                    if (last)
                    {
                        k.len = glm::length(k.c - last->c);
                        k.area = sum * 0.5 * (last->cond + k.cond) * gain;
                    }
                    sum = 0.0;
                    kn.push_back(k);
                    last = &kn.back();
                };
                kn.reserve(j - i + 64);
                for (size_t q = i; q < y; ++q)
                {
                    const PhoneTrail::Parcel &P = tr.parcels[q];
                    const double age = w.tau - P.t0;
                    if (burning && age < PhonePlumes::kYoungAge[PhonePlumes::kYoung - 1])
                        break;
                    if (!ok[q])
                    {
                        last = nullptr, sum = 0.0;
                        if (!kn.empty())
                            finish(0);
                        continue;
                    }
                    sum += P.area;
                    const double lam = level(q);
                    const size_t L = (size_t)lam, dec = (size_t)1 << L, idx = q - i;
                    if (idx % dec != 0 && q + 1 < y)
                        continue;
                    Knot k{at(q), ps[q].sig, ps[q].cond, ps[q].sweep, age, P.along, &P};
                    // (a knot the next level drops slides onto the middle of its neighbours first: nothing jumps when it goes)
                    if (L < 6 && idx % (2 * dec) == dec && q >= i + dec && q + dec < y && ok[q - dec] && ok[q + dec])
                    {
                        const double g = ss(0.4, 1.0, lam - (double)L);
                        k.c = glm::mix(k.c, 0.5 * (at(q - dec) + at(q + dec)), g);
                        k.sig = mixd(k.sig, 0.5 * (ps[q - dec].sig + ps[q + dec].sig), g);
                        k.cond = mixd(k.cond, 0.5 * (ps[q - dec].cond + ps[q + dec].cond), g);
                    }
                    add(k);
                }
                if (burning) // the last seconds, at fixed ages behind the engines: the same at every phase of the parcels
                {
                    const size_t yo = y - 1;
                    double prev = last ? last->age : -1.0;
                    for (int a = PhonePlumes::kYoung - 1; a >= 0; --a)
                    {
                        const double age = PhonePlumes::kYoungAge[a], te = w.tau - age;
                        if (!w.nozzleOk[a] || te < tr.parcels[i].t0 || (prev > 0.0 && age >= prev))
                            continue;
                        size_t lo = yo;
                        while (lo > i && tr.parcels[lo].t0 > te)
                            --lo;
                        const size_t hi = std::min(lo + 1, j - 1);
                        PhoneTrail::State sl, sh;
                        if (!tr.at(lo, age, sl) || !tr.at(hi, age, sh))
                            continue;
                        const PhoneTrail::Parcel &A = tr.parcels[lo], &B = tr.parcels[hi];
                        const double f = B.t0 > A.t0 ? glm::clamp((te - A.t0) / (B.t0 - A.t0), 0.0, 1.0) : 0.0;
                        Knot k{w.nozzle[a] + glm::mix(glm::dvec3(sl.off), glm::dvec3(sh.off), f), mixd(sl.sig, sh.sig, f) * launchPlumeWidth, mixd(sl.cond, sh.cond, f),
                               mixd(sl.sweep, sh.sweep, f), age, mixd(A.along, B.along, f), &A};
                        sum = prev > 0.0 ? mixd(A.area / A.dt, B.area / B.dt, f) * (prev - age) : 0.0;
                        // (those closer together than the picture shows are one)
                        if (a > 0 && last && glm::length(k.c - last->c) < 1.5 * texel * glm::length(k.c - eye) && age < 3.0)
                            continue;
                        add(k);
                        prev = age;
                    }
                }
                finish(0);
                i = j;
            }
            // The pad's cloud, a landing's dust, the staging's burst: puffs, a fixed share of them that stand for all.
            const int step = std::max(1, (tr.puffs + puffs - 1) / puffs);
            const int stepBurst = most < 50 ? 2 : 1; // (the staging's burst: 18 lobes)
            const size_t firstPuff = out.size();
            steam.clear();
            int c = 0, cb = 0;
            for (size_t i = 0; i < n; ++i)
            {
                const PhoneTrail::Parcel &P = tr.parcels[i];
                // (the pad's jets leave six at a time, each its own way: a share that is no third takes others of them each time, else one side is empty)
                if (P.stream >= 0 || (P.ground ? (c + (step == 3 ? 0 : c / 6)) % step : cb % stepBurst))
                {
                    if (P.stream < 0)
                        ++(P.ground ? c : cb);
                    continue;
                }
                ++(P.ground ? c : cb);
                if (!ok[i])
                    continue;
                const double age = w.tau - P.t0, wr = (double)ps[i].sig / std::max((double)P.len, 1.0);
                const double more = std::exp2(glm::clamp(std::min(std::log2(std::max(wr, 1e-6) / 1.5), (age - 20.0) / 4.0), 0.0, 4.0));
                const int m = P.ground ? step : stepBurst;
                Knot k{at(i), ps[i].sig * std::pow((double)m, P.ground ? mixd(0.12, 0.2, dayness) : 0.12), ps[i].cond, 0.0, age, 0.0, &P};
                k.rel = k.c - eye;
                double area = P.area * k.cond * gain * more * m * (P.turb ? (double)launchStagingCloud : P.ground ? (double)launchGroundCloudGain : 1.0);
                const double s = std::max(k.sig, 0.7 * texel * glm::length(k.rel));
                if (!(area > 1.0) || area / (6.2832 * s * s) < 5e-5 || sunk(k.rel, s))
                    continue;
                const double was = k.cond;
                lit(k);
                area *= k.cond / was;
                const double peak = area / (6.2832 * s * s);
                const double x = peak / least(k);
                if (x < 1.0)
                    continue;
                PhonePlumes::Piece q{};
                q.p0 = q.p1 = glm::vec4(glm::vec3(toEnu(k.rel)), (float)s);
                q.c0 = q.c1 = k.light, q.i0 = q.i1 = k.round;
                const double seed = launch::hash01(w.seed ^ (uint64_t)i, 7, 3);
                q.k = glm::vec4((float)area, (float)area, (float)seed, (float)seed);
                q.b = glm::vec4(1.0f, 0.0f, 0.0f, -1.0f);
                q.flat = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
                const float bil = (float)((double)launchPlumeBillows * (P.turb ? 1.4 : P.ground ? mixd(1.0, 0.8, dayness) : 1.0));
                q.h = glm::vec4(bil, bil, P.ground ? (float)mixd(0.28, 0.9, dayness) : 0.28f, P.ground ? (float)(0.8 * dayness) : 0.0f);
                Got g;
                const double r = reachOf(x);
                if (place(q, r, r, g))
                {
                    out.push_back(q), got.push_back(g);
                    steam.push_back({P.ground ? k.steam : glm::vec3(0.0f), k.blue});
                }
            }
            // The cloud's own shadow: what of the others stands between a puff and the Sun, and above it. (44^2 at most.)
            const glm::vec3 sunL(toEnu(sun));
            for (size_t i = firstPuff; i < out.size(); ++i)
            {
                PhonePlumes::Piece &q = out[i];
                float tSun = 0.0f, tUp = 0.0f;
                for (size_t j = firstPuff; j < out.size(); ++j)
                {
                    const PhonePlumes::Piece &o = out[j];
                    const glm::vec3 d = glm::vec3(o.p0) - glm::vec3(q.p0);
                    const float s2 = o.p0.w * o.p0.w, mid = o.k.x / (6.2832f * s2), r2 = glm::dot(d, d);
                    const auto past = [&](const glm::vec3 &to) { // (a ball halfway into its own side: half of it)
                        const float x = glm::dot(d, to);
                        return mid * std::exp(-0.5f * std::max(r2 - x * x, 0.0f) / s2) * glm::smoothstep(-1.0f, 1.0f, x / o.p0.w);
                    };
                    tSun += past(sunL), tUp += past(glm::vec3(0.0f, 0.0f, 1.0f));
                }
                // (half of what a droplet scatters goes on forward: it thins slower than the straight beam, and never to black)
                const float fs = 0.2f + 0.8f * std::exp(-0.25f * tSun), fu = 0.5f + 0.5f * std::exp(-0.15f * tUp);
                q.c0 = q.c1 = glm::vec4(glm::vec3(q.c0) * fs, q.c0.w);
                q.i0 = q.i1 = glm::vec4(glm::vec3(q.i0) * fu, q.i0.w);
                // The pad's cloud by day, as plume_brick.comp lights it: grey droplets, the sunlit ground's light on their shaded side, the sky's.
                const auto &[S, B] = steam[i - firstPuff];
                if (dayness > 0.0 && S.x > 0.0f)
                {
                    const float c = glm::dot(glm::normalize(glm::vec3(q.p0)), sunL), own = q.k.x / (6.2832f * q.p0.w * q.p0.w);
                    const float hg = 0.45f * 0.36f / std::pow(1.64f - 1.6f * c, 1.5f) * 0.0795775f + 0.55f * 0.0795775f;
                    const float ms = 1.0f - std::exp(-0.8f * (tSun + own));
                    const float t = 2.0f * (1.0f - std::exp(-0.5f * tSun)); // (what one sees of it is its lit skin, not its middle)
                    const glm::vec3 L = S * glm::vec3(0.8f, 0.79f, 0.9f) * (hg * std::exp(-t) + ms * (0.17f * std::exp(-0.45f * t) + 0.06f * std::exp(-0.1f * t)) +
                                                                       glm::vec3(1.0f, 0.96f, 0.9f) * (0.055f * std::max(sunL.z, 0.0f))) +
                                        B * (0.32f * fu);
                    q.c0 = q.c1 = glm::mix(q.c0, glm::vec4(L, 0.0f), (float)dayness);
                }
            }
            const size_t made = out.size() - before;
            p.views[v].knots = (int)made;
            if (made <= (size_t)most)
            {
                if (attempt == 0 && made < (size_t)(0.7 * most))
                    T.coarse = std::max(1.0, T.coarse * 0.98);
                break;
            }
            T.coarse = std::min(T.coarse * std::max(1.1, (double)made / (0.95 * most)), 64.0); // (longer pieces, at once)
        }
        if (out.size() > before + (size_t)most) // (still: the puffs at the end of the list go)
            out.resize(before + (size_t)most), got.resize(before + (size_t)most);
        shown += out.size() > before;
        p.views[v].pieces = (int)(out.size() - before);
    }
    if (out.empty())
    {
        p.planMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - clock0).count();
        return;
    }
    // The fine picture for what is thin on it, the wide one for the rest; smaller while they cover too much together.
    const double whole = (double)e.width * e.height;
    const auto texels = [&](float scale) {
        double s = 0.0;
        for (const Got &g : got)
            s += whole * g.cover * (g.wide ? 0.25 * scale * scale : 1.0);
        return s;
    };
    float scale = 1.0f;
    if (texels(scale) > kMostTexels)
        for (Got &g : got)
            g.wide = g.wide || g.cover > 0.05f;
    while (scale > 0.3f && texels(scale) > kMostTexels)
        scale *= 0.8f;
    p.wideScale = scale;
    float x0 = 1.0f, y0 = 1.0f, x1 = -1.0f, y1 = -1.0f;
    static std::vector<PhonePlumes::Piece> all;
    all.clear();
    for (int pass = 0; pass < 2; ++pass)
    {
        for (size_t i = 0; i < out.size(); ++i)
            if ((int)got[i].wide == pass)
                all.push_back(out[i]);
        if (pass == 0)
            p.fine = (uint32_t)all.size();
    }
    for (size_t i = 0; i < out.size(); ++i)
    {
        p.cover += got[i].cover;
        const glm::vec4 q = out[i].q0, r = out[i].q1;
        if (q.w < 0.0f)
        {
            x0 = y0 = -1.0f, x1 = y1 = 1.0f;
            break;
        }
        x0 = std::min({x0, (q.x - q.w) / (float)tX, (q.z - r.y) / (float)tX}), x1 = std::max({x1, (q.x + q.w) / (float)tX, (q.z + r.y) / (float)tX});
        y0 = std::min({y0, (q.y - q.w) / (float)tY, (r.x - r.y) / (float)tY}), y1 = std::max({y1, (q.y + q.w) / (float)tY, (r.x + r.y) / (float)tY});
    }
    out.swap(all);
    const float W = (float)ctx.swapExtent.width, H = (float)ctx.swapExtent.height;
    const int px0 = std::max((int)((x0 * 0.5f + 0.5f) * W) - 4, 0), px1 = std::min((int)((x1 * 0.5f + 0.5f) * W) + 5, (int)W);
    const int py0 = std::max((int)((0.5f - y1 * 0.5f) * H) - 4, 0), py1 = std::min((int)((0.5f - y0 * 0.5f) * H) + 5, (int)H);
    p.rect = {{px0, py0}, {(uint32_t)std::max(px1 - px0, 1), (uint32_t)std::max(py1 - py0, 1)}};
    p.ready = px1 > px0 && py1 > py0 && out.size() <= PhonePlumes::kMost;
    for (const PhonePlumes::Piece &q : out) // (nothing broken reaches a draw)
        for (int i = 0; i < 48; ++i)
            if (!std::isfinite((&q.p0.x)[i]))
                p.ready = false;
    p.planMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - clock0).count();
}

nlohmann::json SatelliteSim::phonePlumesJson() const
{
    if (!phonePlumes_)
        return nullptr;
    const PhonePlumes &p = *phonePlumes_;
    size_t bytes = 0;
    int building = 0;
    double coarse = 1.0;
    for (const auto &[key, T] : p.trails)
        bytes += T.t.states.capacity() * sizeof(PhoneTrail::State) + T.t.parcels.capacity() * sizeof(PhoneTrail::Parcel), building += T.job.valid(), coarse = std::max(coarse, T.coarse);
    nlohmann::json each = nlohmann::json::array();
    for (const PhonePlumes::View &v : p.views)
    {
        int ground = 0, turb = 0, streams = 0, last = -1;
        for (const PhoneTrail::Parcel &q : v.trail->t.parcels)
            ground += q.ground != 0, turb += q.turb != 0, streams += q.stream >= 0 && q.stream != last, last = q.stream;
        each.push_back({{"tau", v.tau}, {"km", v.range * 1e-3}, {"parcels", v.trail->t.parcels.size()}, {"streams", streams}, {"puffs", v.trail->t.puffs},
                        {"ground", ground}, {"turb", turb}, {"coarse", v.trail->coarse}, {"stage", v.stage}, {"pieces", v.pieces}, {"knots", v.knots}});
    }
    return {{"on", phonePlumesOn()}, {"drawn", p.ready}, {"launches", p.views.size()}, {"trails", p.trails.size()}, {"building", building}, {"trail_mb", bytes / 1048576.0},
            {"pieces", p.pieces.size()}, {"fine", p.fine}, {"screens", p.cover}, {"wide_scale", p.wideScale}, {"coarse", coarse}, {"plan_ms", p.planMs}, {"visit_ms", p.visitMs},
            {"each", each}, {"rect", {p.rect.offset.x, p.rect.offset.y, p.rect.extent.width, p.rect.extent.height}}};
}

// ── The graphics side ──────────────────────────────────────────────────────

void SatelliteSim::createPhonePlumes(VulkanContext &ctx)
{
    PhonePlumes &p = *phonePlumes_;
    const VkFormat fmt[2] = {VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16_SFLOAT};
    const VkDescriptorType img = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, buf = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    const VkShaderStageFlags fs = VK_SHADER_STAGE_FRAGMENT_BIT, both = VK_SHADER_STAGE_VERTEX_BIT | fs;
    if (!p.pool)
    {
        const VkDescriptorSetLayoutBinding work[3] = {{0, buf, 1, both, nullptr}, {1, img, 1, fs, nullptr}, {2, img, 1, fs, nullptr}};
        const VkDescriptorSetLayoutBinding lay[5] = {{0, img, 1, fs, nullptr}, {1, img, 1, fs, nullptr}, {2, img, 1, fs, nullptr}, {3, img, 1, fs, nullptr}, {4, img, 1, fs, nullptr}};
        VkDescriptorSetLayoutCreateInfo dl{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        dl.bindingCount = 3, dl.pBindings = work;
        vkCreateDescriptorSetLayout(ctx.device, &dl, nullptr, &p.setLayout[0]);
        dl.bindingCount = 5, dl.pBindings = lay;
        vkCreateDescriptorSetLayout(ctx.device, &dl, nullptr, &p.setLayout[1]);
        const VkDescriptorPoolSize ps[2] = {{buf, 1}, {img, 12}};
        VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        dp.maxSets = 3, dp.poolSizeCount = 2, dp.pPoolSizes = ps;
        vkCreateDescriptorPool(ctx.device, &dp, nullptr, &p.pool);
        VkDescriptorSetAllocateInfo da{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        const VkDescriptorSetLayout of[3] = {p.setLayout[0], p.setLayout[1], p.setLayout[1]}; // (the last two: the sky's two pictures)
        da.descriptorPool = p.pool, da.descriptorSetCount = 3, da.pSetLayouts = of;
        vkAllocateDescriptorSets(ctx.device, &da, p.set);
        p.mapped = createMirrored(ctx, sizeof(PhonePlumes::Piece) * PhonePlumes::kMost, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, p.buf, p.mem, false, "phonePlumes");
        createPhonePlumesNoise(ctx);

        // Both pictures cleared, added to, then read.
        VkAttachmentDescription c[2]{};
        VkAttachmentReference ref[2];
        for (int i = 0; i < 2; ++i)
        {
            c[i].format = fmt[i], c[i].samples = VK_SAMPLE_COUNT_1_BIT;
            c[i].loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR, c[i].storeOp = VK_ATTACHMENT_STORE_OP_STORE;
            c[i].stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE, c[i].stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
            c[i].initialLayout = VK_IMAGE_LAYOUT_UNDEFINED, c[i].finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            ref[i] = {(uint32_t)i, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        }
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 2, sub.pColorAttachments = ref;
        VkSubpassDependency dep[2]{};
        dep[0] = {VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_SHADER_READ_BIT, 0};
        dep[1] = {0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, 0};
        VkRenderPassCreateInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
        rp.attachmentCount = 2, rp.pAttachments = c, rp.subpassCount = 1, rp.pSubpasses = &sub, rp.dependencyCount = 2, rp.pDependencies = dep;
        if (vkCreateRenderPass(ctx.device, &rp, nullptr, &p.pass) != VK_SUCCESS)
            throw std::runtime_error("SatelliteSim: failed to create the plumes' render pass");

        const VkPushConstantRange pcr[2] = {{both, 0, sizeof(DrawPC)}, {fs, 0, sizeof(LayPC)}};
        for (int i = 0; i < 2; ++i)
        {
            VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
            pl.setLayoutCount = 1, pl.pSetLayouts = &p.setLayout[i], pl.pushConstantRangeCount = 1, pl.pPushConstantRanges = &pcr[i];
            vkCreatePipelineLayout(ctx.device, &pl, nullptr, &p.layout[i]);
        }
        // The pieces; the layer onto the screen, into the small picture. (A browser builds of them only what is drawn.)
        const char *vs[3] = {"shaders/phone_plume.vert.spv", "shaders/flare_composite.vert.spv", "shaders/flare_composite.vert.spv"};
        const char *fr[3] = {"shaders/phone_plume.frag.spv", "shaders/phone_plume_lay.frag.spv", "shaders/phone_plume_lay_small.frag.spv"};
        for (int i = 0; i < 3; ++i)
        {
            VkShaderModule vert = ctx.loadShader(vs[i]), frag = ctx.loadShader(fr[i]);
            const VkPipelineShaderStageCreateInfo st[2] = {
                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr},
                {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr}};
            VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
            VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
            ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
            VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
            vps.viewportCount = vps.scissorCount = 1;
            const VkDynamicState dyn[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
            VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
            ds.dynamicStateCount = 2, ds.pDynamicStates = dyn;
            VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
            rs.polygonMode = VK_POLYGON_MODE_FILL, rs.cullMode = VK_CULL_MODE_NONE, rs.lineWidth = 1.0f;
            VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
            ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
            VkPipelineDepthStencilStateCreateInfo de{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
            de.depthTestEnable = VK_TRUE, de.depthCompareOp = VK_COMPARE_OP_LESS_OR_EQUAL; // (behind the models)
            VkPipelineColorBlendAttachmentState ba[2]{};
            ba[0].blendEnable = i < 2;
            ba[0].srcColorBlendFactor = ba[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            // All added; then the light over the picture, of which the alpha says how much stays.
            ba[0].dstColorBlendFactor = i ? VK_BLEND_FACTOR_SRC_ALPHA : VK_BLEND_FACTOR_ONE;
            ba[0].dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
            if (i)
                ba[0].srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            ba[0].colorWriteMask = 0xF;
            ba[1] = ba[0];
            VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
            cb.attachmentCount = i == 1 ? 1u : 2u, cb.pAttachments = ba;
            VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
            ci.stageCount = 2, ci.pStages = st, ci.pVertexInputState = &vi, ci.pInputAssemblyState = &ia, ci.pViewportState = &vps;
            ci.pRasterizationState = &rs, ci.pMultisampleState = &ms, ci.pDepthStencilState = i == 1 ? &de : nullptr, ci.pColorBlendState = &cb, ci.pDynamicState = &ds;
            ci.layout = p.layout[i ? 1 : 0], ci.renderPass = i == 1 ? ctx.renderPass : p.pass;
            const VkResult ok = vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, i ? &p.lay[i - 1] : &p.draw);
            vkDestroyShaderModule(ctx.device, vert, nullptr);
            vkDestroyShaderModule(ctx.device, frag, nullptr);
            if (ok != VK_SUCCESS)
                throw std::runtime_error("SatelliteSim: failed to create the plumes' pipelines");
        }
    }
    if (!p.ready) // (no launch on the picture yet: only the shaders)
        return;
    const VkExtent2D e = computeHalfExtent(ctx);
    if (p.target[0].fb && p.target[0].size.width == e.width && p.target[0].size.height == e.height && p.depthOf == sceneDepthView && p.skyOf == skyTaaHistColorView[0])
        return;
    ctx.drainFrames();
    if (!p.target[0].fb || p.target[0].size.width != e.width || p.target[0].size.height != e.height)
    {
        phonePairMake(ctx, p.target[0], p.pass, e, fmt[1]);
        phonePairMake(ctx, p.target[1], p.pass, {(e.width + 1) / 2, (e.height + 1) / 2}, fmt[1]);
        const float s = std::min(2.0f, (float)std::sqrt(kLaidTexels / ((double)e.width * e.height)));
        phonePairMake(ctx, p.target[2], p.pass, {(uint32_t)((float)e.width * s), (uint32_t)((float)e.height * s)}, fmt[1]);
    }
    const VkImageLayout read = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const VkDescriptorBufferInfo bi{p.buf, 0, VK_WHOLE_SIZE};
    const VkDescriptorImageInfo ii[6] = {{sceneDepthSampler, sceneDepthView, read}, {p.noiseSampler, p.noiseView, read}, {p.smooth, p.target[0].view[0], read}, {p.smooth, p.target[1].view[0], read},
                                         {p.smooth, p.target[0].view[1], read}, {p.smooth, p.target[1].view[1], read}};
    const VkStructureType ty = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    VkWriteDescriptorSet w[13] = {{ty, nullptr, p.set[0], 0, 0, 1, buf, nullptr, &bi, nullptr}, {ty, nullptr, p.set[0], 1, 0, 1, img, &ii[0], nullptr, nullptr}, {ty, nullptr, p.set[0], 2, 0, 1, img, &ii[1], nullptr, nullptr}};
    VkDescriptorImageInfo sky[2];
    for (uint32_t s = 0; s < 2; ++s)
    {
        const VkImageView v = skyTaaHistColorView[s];
        sky[s] = {p.smooth, v ? v : p.target[0].view[0], v ? VK_IMAGE_LAYOUT_GENERAL : read};
        for (uint32_t k = 0; k < 5; ++k)
            w[3 + s * 5 + k] = {ty, nullptr, p.set[1 + s], k, 0, 1, img, k < 4 ? &ii[2 + k] : &sky[s], nullptr, nullptr};
    }
    vkUpdateDescriptorSets(ctx.device, 13, w, 0, nullptr);
    p.depthOf = sceneDepthView, p.skyOf = skyTaaHistColorView[0];
}

// The billows: rounded lumps at three sizes (a cell's distance to its nearest point, turned over), the same on opposite edges. x the lumps,
// mean 0.5; made here, 16 KB.
void SatelliteSim::createPhonePlumesNoise(VulkanContext &ctx)
{
    PhonePlumes &p = *phonePlumes_;
    constexpr int N = 128;
    std::vector<uint8_t> px((size_t)N * N);
    std::vector<float> f((size_t)N * N, 0.0f);
    double sum = 0.0, sum2 = 0.0;
    for (int o = 0; o < 3; ++o)
    {
        const int cells = 6 << o;
        std::vector<glm::dvec2> at((size_t)cells * cells); // (each cell's point once, not nine times a texel: the frame Full's plumes start in)
        for (size_t id = 0; id < at.size(); ++id)
            at[id] = {0.15 + 0.7 * launch::hash01(77 + o, id, 1), 0.15 + 0.7 * launch::hash01(77 + o, id, 2)};
        for (int y = 0; y < N; ++y)
            for (int x = 0; x < N; ++x)
            {
                const double u = (x + 0.5) / N * cells, v = (y + 0.5) / N * cells;
                double best = 9.0;
                for (int j = -1; j <= 1; ++j)
                    for (int i = -1; i <= 1; ++i)
                    {
                        const int cx = (int)std::floor(u) + i, cy = (int)std::floor(v) + j;
                        const glm::dvec2 &a = at[(size_t)(((cy + cells) % cells) * cells + (cx + cells) % cells)];
                        const double dx = cx + a.x - u, dy = cy + a.y - v;
                        best = std::min(best, dx * dx + dy * dy);
                    }
                f[(size_t)y * N + x] += (float)((1.0 - std::min(best * 1.3, 1.0)) * (o == 0 ? 0.55 : o == 1 ? 0.3 : 0.15));
            }
    }
    for (float a : f)
        sum += a, sum2 += (double)a * a;
    const double mean = sum / f.size(), sd = std::sqrt(std::max(sum2 / f.size() - mean * mean, 1e-9));
    for (size_t i = 0; i < f.size(); ++i)
        px[i] = (uint8_t)glm::clamp(127.5 + 255.0 * 0.2 * (f[i] - mean) / sd, 0.0, 255.0);

    VkBuffer stage;
    VmaAllocation stageMem;
    ctx.createBuffer(px.size(), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stage, stageMem);
    void *to;
    vmaMapMem(ctx.device, stageMem, 0, px.size(), 0, &to);
    std::memcpy(to, px.data(), px.size());
    vmaUnmapMem(ctx.device, stageMem);
    ctx.createImage(N, N, VK_FORMAT_R8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, p.noise, p.noiseMem);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    ctx.imageBarrier(cmd, p.noise, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {N, N, 1};
    vkCmdCopyBufferToImage(cmd, stage, p.noise, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    ctx.imageBarrier(cmd, p.noise, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                     VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    ctx.endOneTimeCommands(cmd);
    vkDestroyBuffer(ctx.device, stage, nullptr);
    vmaFreeMem(ctx.device, stageMem, nullptr);
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = p.noise, vci.viewType = VK_IMAGE_VIEW_TYPE_2D, vci.format = VK_FORMAT_R8_UNORM;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCreateImageView(ctx.device, &vci, nullptr, &p.noiseView);
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter = sci.minFilter = VK_FILTER_LINEAR;
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    vkCreateSampler(ctx.device, &sci, nullptr, &p.noiseSampler);
    sci.addressModeU = sci.addressModeV = sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    vkCreateSampler(ctx.device, &sci, nullptr, &p.smooth);
}

// After the scene depth, before the main pass.
void SatelliteSim::recordPhonePlumes(VkCommandBuffer cmd, VulkanContext &ctx)
{
    if (!phonePlumes_)
        return;
    if (!phonePlumesOn())
    {
        for (const auto &[key, T] : phonePlumes_->trails) // (a worker still at one: its end first, in some later frame)
            if (T.job.valid() && T.job.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
                return void(phonePlumes_->ready = false);
        ctx.drainFrames();
        if (phonePlumes_->mapped)
            destroyMirrored(ctx, phonePlumes_->buf, phonePlumes_->mem, phonePlumes_->mapped);
        destroyPhonePlumes(ctx.device);
        return;
    }
    phonePlumesPlan(ctx);
    PhonePlumes &p = *phonePlumes_;
    createPhonePlumes(ctx);
    createPhoneFx(ctx);
#ifdef __EMSCRIPTEN__
    // A browser makes a pipeline at its first draw: started here when the switch goes on, and nothing drawn until both are back.
    const bool made = vkwReady(p.draw), laid = vkwReady(p.lay[phonePlumeCap & 2 ? 1 : 0]), over = !(phonePlumeCap & 2) || vkwReady(phoneFx_.over[1]);
    if (!made || !laid || !over)
    {
        if (p.ready)
            phoneToast(tx(Txt::PhPlumesLoading), false);
        p.ready = false;
    }
#endif
    if (!p.ready)
        return;
    std::memcpy(p.mapped, p.pieces.data(), sizeof(PhonePlumes::Piece) * p.pieces.size());
    ctx.mirrorDirty(p.mapped, 0, sizeof(PhonePlumes::Piece) * p.pieces.size());
    const glm::mat3 toWorld = glm::transpose(glm::mat3(camera.viewMatrix()));
    const float tY = std::tan(glm::radians(camera.fovYDeg) * 0.5f), tX = tY * (float)ctx.swapExtent.width / (float)ctx.swapExtent.height;
    DrawPC pc{};
    pc.right = glm::vec4(toWorld[0], tX), pc.up = glm::vec4(toWorld[1], tY), pc.fwd = glm::vec4(-toWorld[2], 0.0f);
    pc.sun = glm::vec4(glm::normalize(glm::vec3(sunDirENU)), 0.0f);
    phoneSkyCut(cmd);
    for (int i = 0; i < 2; ++i)
    {
        if (i)
            phoneSkyCut(cmd);
        const PhonePair &T = p.target[i];
        const float s = i ? p.wideScale : 1.0f;
        const VkViewport vp{0.0f, 0.0f, std::floor(T.size.width * s), std::floor(T.size.height * s), 0.0f, 1.0f};
        const VkRect2D sc{{0, 0}, {(uint32_t)vp.width, (uint32_t)vp.height}};
        const VkClearValue none[2]{};
        VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
        bi.renderPass = p.pass, bi.framebuffer = T.fb, bi.renderArea = {{0, 0}, T.size}, bi.clearValueCount = 2, bi.pClearValues = none;
        vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
        vkCmdSetViewport(cmd, 0, 1, &vp);
        vkCmdSetScissor(cmd, 0, 1, &sc);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.draw);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout[0], 0, 1, &p.set[0], 0, nullptr);
        pc.half = glm::vec4(vp.width, vp.height, (float)p.target[0].size.width / vp.width, (float)p.target[0].size.height / vp.height);
        vkCmdPushConstants(cmd, p.layout[0], VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
        const uint32_t n = i ? (uint32_t)p.pieces.size() - p.fine : p.fine;
        if (n)
            vkCmdDraw(cmd, 6, n, 0, i ? p.fine : 0);
        vkCmdEndRenderPass(cmd);
    }
    phoneSkyCut(cmd);
}

// Joined and toned beside the finished sky, no finer than the pictures they are made of: after the sky, before the main pass, in a submit of its own.
void SatelliteSim::layPhonePlumes(VkCommandBuffer cmd, VulkanContext &ctx)
{
    if (!phonePlumes_ || !phonePlumes_->ready || !(phonePlumeCap & 2))
        return;
    PhonePlumes &p = *phonePlumes_;
    const PhonePair &T = p.target[2];
    const double kx = (double)T.size.width / ctx.swapExtent.width, ky = (double)T.size.height / ctx.swapExtent.height;
    const int x0 = std::max((int)(p.rect.offset.x * kx) - 2, 0), x1 = std::min((int)((p.rect.offset.x + (double)p.rect.extent.width) * kx) + 3, (int)T.size.width);
    const int y0 = std::max((int)(p.rect.offset.y * ky) - 2, 0), y1 = std::min((int)((p.rect.offset.y + (double)p.rect.extent.height) * ky) + 3, (int)T.size.height);
    phoneSkyCut(cmd);
    VkClearValue none[2]{};
    none[0].color.float32[3] = 1.0f; // (all of what is there stays)
    VkRenderPassBeginInfo bi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    bi.renderPass = p.pass, bi.framebuffer = T.fb, bi.renderArea = {{0, 0}, T.size}, bi.clearValueCount = 2, bi.pClearValues = none;
    vkCmdBeginRenderPass(cmd, &bi, VK_SUBPASS_CONTENTS_INLINE);
    putPhonePlumes(cmd, true, T.size, {{x0, y0}, {(uint32_t)std::max(x1 - x0, 1), (uint32_t)std::max(y1 - y0, 1)}});
    vkCmdEndRenderPass(cmd);
    phoneSkyCut(cmd);
}

void SatelliteSim::drawPhonePlumes(VkCommandBuffer cmd, VulkanContext &ctx)
{
    if (!phonePlumes_ || !phonePlumes_->ready)
        return;
    const PhonePlumes &p = *phonePlumes_;
    if (phonePlumeCap & 2)
        return phoneLayOver(cmd, ctx, 1, p.target[2], p.rect, glm::vec4(0.0f, 0.0f, 1.0f / (float)ctx.swapExtent.width, 1.0f / (float)ctx.swapExtent.height), glm::vec2(1.0f));
    putPhonePlumes(cmd, false, ctx.swapExtent, p.rect);
    const VkRect2D whole{{0, 0}, ctx.swapExtent};
    vkCmdSetScissor(cmd, 0, 1, &whole);
}

void SatelliteSim::putPhonePlumes(VkCommandBuffer cmd, bool joined, VkExtent2D size, const VkRect2D &part)
{
    PhonePlumes &p = *phonePlumes_;
    const PhonePair &T = p.target[1];
    LayPC pc{};
    pc.tone = static_cast<const GpuCloudV2Params *>(cv2ParamsMapped)->tone;
    pc.expo = skyExposure();
    // sky_agx.glsl's curve for a grey, turned round: what light shows as (i / 11)^2, encoded.
    if (p.evOf != pc.tone)
    {
        const auto shown = [&](double ev) {
            double d = ev + 2.473931;
            d += ((double)pc.tone.w - 1.0) * (d < 0.0 ? 1.5 * std::tanh(d / 1.5) : d);
            const double v = (glm::clamp(d - 2.473931, -12.47393, 4.026069) + 12.47393) / 16.5, v2 = v * v, v4 = v2 * v2;
            return std::pow(std::max(15.5 * v4 * v2 - 40.14 * v4 * v + 31.96 * v4 - 6.868 * v2 * v + 0.4298 * v2 + 0.1191 * v - 0.00232, 0.0), (double)pc.tone.z);
        };
        const auto lightOf = [&](double knot) {
            const double want = (knot / 11.0) * (knot / 11.0);
            double a = -12.0, b = 4.0;
            for (int k = 0; k < 24; ++k)
                (shown(0.5 * (a + b)) < want ? a : b) = 0.5 * (a + b);
            return 0.5 * (a + b);
        };
        for (int i = 0; i < 11; ++i)
            p.ev[i / 4][i % 4] = (float)lightOf(i);
        p.ev[2][3] = (float)(2.0 * lightOf(10.5) - lightOf(10.0)); // (no light shows as quite 1: the last piece goes through its middle)
        p.evOf = pc.tone;
    }
    pc.ev[0] = p.ev[0], pc.ev[1] = p.ev[1], pc.ev[2] = p.ev[2];
    pc.sky = skyTaaUsedThisFrame && skyTaaHistColorView[0] ? 1.0f : -(float)mixd(0.004, 0.35, glm::clamp(((double)sunDirENU.w + 0.1) / 0.3, 0.0, 1.0));
    pc.thins = (float)mixd(0.6, 1.0, glm::clamp(((double)sunDirENU.w + 0.1) / 0.3, 0.0, 1.0));
    pc.wide = std::floor(T.size.width * p.wideScale) / (float)T.size.width; // (both sides of it are cut alike, to a texel)
    pc.high = std::floor(T.size.height * p.wideScale) / (float)T.size.height;
    const VkViewport vp{0.0f, 0.0f, (float)size.width, (float)size.height, 0.0f, 1.0f};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.lay[joined ? 1 : 0]);
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &part);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p.layout[1], 0, 1, &p.set[1 + skyTaaHist], 0, nullptr);
    vkCmdPushConstants(cmd, p.layout[1], VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof pc, &pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}

void SatelliteSim::destroyPhonePlumes(VkDevice device)
{
    if (!phonePlumes_)
        return;
    PhonePlumes &p = *phonePlumes_;
    vkDestroyPipeline(device, p.draw, nullptr);
    vkDestroyPipeline(device, p.lay[0], nullptr);
    vkDestroyPipeline(device, p.lay[1], nullptr);
    vkDestroyRenderPass(device, p.pass, nullptr);
    vkDestroyDescriptorPool(device, p.pool, nullptr);
    for (int i = 0; i < 2; ++i)
    {
        vkDestroyPipelineLayout(device, p.layout[i], nullptr);
        vkDestroyDescriptorSetLayout(device, p.setLayout[i], nullptr);
    }
    for (PhonePair &T : p.target)
        phonePairFree(device, T);
    vkDestroySampler(device, p.noiseSampler, nullptr);
    vkDestroySampler(device, p.smooth, nullptr);
    vkDestroyImageView(device, p.noiseView, nullptr);
    if (p.noise)
    {
        vkDestroyImage(device, p.noise, nullptr);
        vmaFreeMem(device, p.noiseMem, nullptr);
    }
    if (p.buf)
    {
        vkDestroyBuffer(device, p.buf, nullptr);
        vmaFreeMem(device, p.mem, nullptr);
    }
    phonePlumes_.reset();
}
