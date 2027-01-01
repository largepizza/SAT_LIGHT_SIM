// Kessler syndrome core (see Kessler.h).
#include "Kessler.h"

#include <algorithm>
#include <cmath>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <execution>
#include <limits>
#include <thread>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

#include "SpaceWeather.h"

namespace kessler
{
// ── Elements ──────────────────────────────────────────────────────────────────────────────────────
static double wrap2Pi(double x)
{
    x = std::fmod(x, kTwoPi);
    return x < 0.0 ? x + kTwoPi : x;
}

Elems elemsFromState(const State &s)
{
    Elems el;
    const glm::dvec3 r = s.r, v = s.v;
    const double rm = glm::length(r), v2 = glm::dot(v, v);
    const glm::dvec3 h = glm::cross(r, v);
    const double hm = glm::length(h);
    const glm::dvec3 nVec(-h.y, h.x, 0.0); // node vector z × h
    const double nm = glm::length(nVec);
    const glm::dvec3 eVec = ((v2 - kGM / rm) * r - glm::dot(r, v) * v) / kGM;
    el.e = glm::length(eVec);
    const double energy = 0.5 * v2 - kGM / rm;
    el.a = -kGM / (2.0 * energy);
    el.i = std::acos(std::clamp(h.z / hm, -1.0, 1.0));
    el.raan = nm > 1e-9 ? wrap2Pi(std::atan2(nVec.y, nVec.x)) : 0.0;
    // Argument of latitude u (node -> position) is well defined even for circular orbits.
    const glm::dvec3 nHat = nm > 1e-9 ? nVec / nm : glm::dvec3(1.0, 0.0, 0.0);
    const glm::dvec3 q = glm::cross(h / hm, nHat); // in-plane, 90 deg ahead of the node
    const double u = std::atan2(glm::dot(r, q), glm::dot(r, nHat));
    double nu; // true anomaly
    if (el.e > 1e-9)
    {
        el.argp = wrap2Pi(std::atan2(glm::dot(eVec, q), glm::dot(eVec, nHat)));
        nu = wrap2Pi(u - el.argp);
    }
    else
    {
        el.argp = 0.0;
        nu = wrap2Pi(u);
    }
    // True -> eccentric -> mean anomaly.
    const double E = 2.0 * std::atan2(std::sqrt(std::max(0.0, 1.0 - el.e)) * std::sin(nu * 0.5),
                                      std::sqrt(1.0 + el.e) * std::cos(nu * 0.5));
    el.M = wrap2Pi(E - el.e * std::sin(E));
    return el;
}

State stateFromElems(const Elems &el)
{
    double E = el.M + el.e * std::sin(el.M);
    for (int k = 0; k < 12; ++k)
        E -= (E - el.e * std::sin(E) - el.M) / (1.0 - el.e * std::cos(E));
    const double cE = std::cos(E), sE = std::sin(E), sq = std::sqrt(std::max(0.0, 1.0 - el.e * el.e));
    const double x = el.a * (cE - el.e), y = el.a * sq * sE;
    const double n = std::sqrt(kGM / (el.a * el.a * el.a));
    const double rr = el.a * (1.0 - el.e * cE);
    const double vx = -el.a * n * sE / (1.0 - el.e * cE) * 1.0, vy = el.a * n * sq * cE / (1.0 - el.e * cE);
    (void)rr;
    const double cO = std::cos(el.raan), sO = std::sin(el.raan), cw = std::cos(el.argp), sw = std::sin(el.argp);
    const double ci = std::cos(el.i), si = std::sin(el.i);
    const glm::dvec3 P(cw * cO - sw * sO * ci, cw * sO + sw * cO * ci, sw * si);
    const glm::dvec3 Q(-sw * cO - cw * sO * ci, -sw * sO + cw * cO * ci, cw * si);
    return {x * P + y * Q, vx * P + vy * Q};
}

Secular secularJ2(double a, double e, double incl)
{
    Secular s;
    const double n0 = std::sqrt(kGM / (a * a * a));
    const double p = a * (1.0 - e * e);
    const double k = kJ2 * (kReq / p) * (kReq / p);
    const double ci = std::cos(incl);
    s.raanDot = -1.5 * n0 * k * ci;
    s.argpDot = 0.75 * n0 * k * (5.0 * ci * ci - 1.0);
    s.Mdot = n0 * (1.0 + 0.75 * k * std::sqrt(std::max(0.0, 1.0 - e * e)) * (3.0 * ci * ci - 1.0));
    return s;
}

double profClock()
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ── Hashing ───────────────────────────────────────────────────────────────────────────────────────
static uint64_t mix64(uint64_t h)
{
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdull;
    h ^= h >> 33;
    h *= 0xc4ceb9fe1a85ec53ull;
    h ^= h >> 33;
    return h;
}

double hash01(uint64_t seed, uint64_t index, uint32_t channel)
{
    uint64_t h = mix64(seed * 0x9E3779B97F4A7C15ull ^ mix64(index + 0x632BE59BD9B4E019ull) ^ ((uint64_t)channel << 48));
    return (double)(h >> 11) * (1.0 / 9007199254740992.0);
}

double hashNormal(uint64_t seed, uint64_t index, uint32_t channel)
{
    const double u1 = std::max(hash01(seed, index, channel * 2u + 0x100u), 1e-300);
    const double u2 = hash01(seed, index, channel * 2u + 0x101u);
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(kTwoPi * u2);
}

// ── NASA Standard Breakup Model ───────────────────────────────────────────────────────────────────
// Area-to-mass of a spacecraft fragment (Lc > 11 cm): a bimodal normal in chi = log10(A/m).
static double sampleChi(double Lc, uint64_t seed, uint64_t idx)
{
    const double l = std::log10(Lc);
    const double alpha = l <= -1.95 ? 0.0 : (l >= 0.55 ? 1.0 : 0.3 + 0.4 * (l + 1.2));
    const double mu1 = l <= -1.1 ? -0.6 : (l >= 0.0 ? -0.95 : -0.6 - 0.318 * (l + 1.1));
    const double s1 = l <= -1.3 ? 0.1 : (l >= -0.3 ? 0.3 : 0.1 + 0.2 * (l + 1.3));
    const double mu2 = l <= -0.7 ? -1.2 : (l >= -0.1 ? -2.0 : -1.2 - 1.333 * (l + 0.7));
    const double s2 = l <= -0.5 ? 0.5 : (l >= -0.3 ? 0.3 : 0.5 - (l + 0.5));
    const bool first = hash01(seed, idx, 3) < std::clamp(alpha, 0.0, 1.0);
    const double z = hashNormal(seed, idx, 4);
    return first ? mu1 + s1 * z : mu2 + s2 * z;
}

// One fragment of size Lc: its area, mass (from the bimodal A/m) and ejection velocity.
static Fragment makeFragment(double Lc, bool collision, double sideBShare, uint64_t seed, uint64_t k)
{
    Fragment f;
    f.Lc = Lc;
    const double chi = sampleChi(f.Lc, seed, k);
    const double am = std::pow(10.0, chi);
    f.areaM2 = 0.556945 * std::pow(f.Lc, 2.0047077);
    f.massKg = f.areaM2 / am;
    const double nu = (collision ? 0.9 * chi + 2.9 : 0.2 * chi + 1.85) + 0.4 * hashNormal(seed, k, 5);
    const double dvm = std::pow(10.0, nu);
    const double z = 2.0 * hash01(seed, k, 6) - 1.0;
    const double ph = kTwoPi * hash01(seed, k, 7);
    const double rxy = std::sqrt(std::max(0.0, 1.0 - z * z));
    f.dv = dvm * glm::dvec3(rxy * std::cos(ph), rxy * std::sin(ph), z);
    f.side = hash01(seed, k, 8) < sideBShare ? 1 : 0;
    return f;
}

// The size distribution N(>Lc) ~ Lc^-b, truncated to [LcMin, LcMax], cut at LcRecord: the large pieces as
// records (weight 1 up to maxLarge, and never more mass than maxLargeMass), the small ones as nSmallSamples
// statistical samples carrying the rest.
static void fillFragments(BreakupResult &res, double nReal, const BreakupSizes &sz, bool collision, double sideBShare,
                          uint64_t seed)
{
    res.nReal = nReal;
    if (nReal <= 0.0)
        return;
    const double b = collision ? 1.71 : 1.6;
    const double LcMax = std::max(sz.LcMax, sz.LcMin * 1.5);
    const double LcRec = std::min(sz.LcRecord, LcMax);
    // Complementary CDF of the truncated power law.
    auto ccdf = [&](double L) {
        return (std::pow(L, -b) - std::pow(LcMax, -b)) / (std::pow(sz.LcMin, -b) - std::pow(LcMax, -b));
    };
    auto sampleIn = [&](double lo, double hi, double u) { // inverse CDF on [lo, hi]
        const double a = std::pow(lo, -b), c = std::pow(hi, -b);
        return std::pow(a - u * (a - c), -1.0 / b);
    };
    res.nLarge = LcRec < LcMax ? nReal * ccdf(LcRec) : 0.0;
    // Large: real pieces.
    if (res.nLarge > 0.0 && sz.maxLarge > 0)
    {
        int K = (int)std::floor(res.nLarge);
        if (hash01(seed, 0xFFFFFFFFull, 9) < res.nLarge - (double)K)
            ++K;
        double w = 1.0;
        if (K > sz.maxLarge)
        {
            w = res.nLarge / (double)sz.maxLarge;
            K = sz.maxLarge;
        }
        double mass = 0.0;
        for (int k = 0; k < K; ++k)
        {
            Fragment f = makeFragment(sampleIn(LcRec, LcMax, hash01(seed, (uint64_t)k, 1)), collision, sideBShare, seed,
                                      (uint64_t)k);
            if (mass + f.massKg * w > sz.maxLargeMass)
                continue; // the parent has no more mass to give
            mass += f.massKg * w;
            f.weight = w;
            res.fragments.push_back(f);
        }
    }
    // Small: statistical samples.
    const double nSmall = nReal - res.nLarge;
    if (nSmall > 0.0 && sz.nSmallSamples > 0)
    {
        const int S = std::clamp((int)std::ceil(nSmall / 50.0), std::min(4, sz.nSmallSamples), sz.nSmallSamples); // a few for a handful of fragments
        for (int k = 0; k < S; ++k)
        {
            // Stratified in the size distribution so 16 samples cover it.
            const double u = ((double)k + hash01(seed, (uint64_t)k + 1000, 1)) / (double)S;
            Fragment f = makeFragment(sampleIn(sz.LcMin, LcRec, u), collision, sideBShare, seed, (uint64_t)k + 1000);
            f.weight = nSmall / (double)S;
            res.small.push_back(f);
        }
    }
}

BreakupResult breakupCollision(double mT, double mP, double vRel, const BreakupSizes &sz, uint64_t seed)
{
    BreakupResult res;
    if (mP > mT)
        std::swap(mT, mP);
    const double emr = 0.5 * mP * vRel * vRel / std::max(mT, 1e-3); // J/kg
    res.catastrophic = emr >= 40000.0;
    const double M = res.catastrophic ? (mT + mP) : mP * (vRel * 1e-3) * (vRel * 1e-3);
    res.massKg = res.catastrophic ? M : std::min(M, mT);
    const double nReal = 0.1 * std::pow(M, 0.75) * std::pow(sz.LcMin, -1.71);
    BreakupSizes s = sz;
    if (!res.catastrophic)
        s.maxLargeMass = std::min(s.maxLargeMass, res.massKg); // cratering: only the ejected mass
    fillFragments(res, nReal, s, true, res.catastrophic ? mP / (mT + mP) : 0.0, seed);
    return res;
}

static double explosionScale(double m);
BreakupResult breakupExplosion(double m, const BreakupSizes &sz, uint64_t seed)
{
    BreakupResult res;
    res.catastrophic = true;
    res.massKg = m;
    // The NASA SBM's explosion law is for an upper stage of a few tonnes (scale factor S = 1). A much heavier parent
    // (a 420-t station) breaks into far more pieces: S = (m / 2 t)^0.75, the collision law's mass exponent, never
    // below 1 (2026-10-20: the ISS exploded into 239 pieces over 10 cm, 7 of them over 1 m; now ~13,000 and ~330).
    const double S = explosionScale(m);
    const double nReal = 6.0 * S * std::pow(sz.LcMin, -1.6);
    fillFragments(res, nReal, sz, false, 0.0, seed);
    return res;
}
static double explosionScale(double m) { return std::max(1.0, std::pow(m / 2000.0, 0.75)); }

// ── Drag ──────────────────────────────────────────────────────────────────────────────────────────
// Exponential atmosphere, moderate solar activity (Vallado, Fundamentals of Astrodynamics, table 8-4).
static const double kAtmo[][3] = {
    {0, 1.225, 7.249},          {25, 3.899e-2, 6.349},     {30, 1.774e-2, 6.682},     {40, 3.972e-3, 7.554},
    {50, 1.057e-3, 8.382},      {60, 3.206e-4, 7.714},     {70, 8.770e-5, 6.549},     {80, 1.905e-5, 5.799},
    {90, 3.396e-6, 5.382},      {100, 5.297e-7, 5.877},    {110, 9.661e-8, 7.263},    {120, 2.438e-8, 9.473},
    {130, 8.484e-9, 12.636},    {140, 3.845e-9, 16.149},   {150, 2.070e-9, 22.523},   {180, 5.464e-10, 29.740},
    {200, 2.789e-10, 37.105},   {250, 7.248e-11, 45.546},  {300, 2.418e-11, 53.628},  {350, 9.518e-12, 53.298},
    {400, 3.725e-12, 58.515},   {450, 1.585e-12, 60.828},  {500, 6.967e-13, 63.822},  {600, 1.454e-13, 71.835},
    {700, 3.614e-14, 88.667},   {800, 1.170e-14, 124.64},  {900, 5.245e-15, 181.05},  {1000, 3.019e-15, 268.00}};

double atmosDensity(double hM)
{
    const double h = std::max(0.0, hM * 1e-3);
    const int n = (int)(sizeof(kAtmo) / sizeof(kAtmo[0]));
    int k = 0;
    while (k + 1 < n && h >= kAtmo[k + 1][0])
        ++k;
    return kAtmo[k][1] * std::exp(-(h - kAtmo[k][0]) / kAtmo[k][2]);
}

double decayTime(double tStart, double a, double e, double cdAm, double maxS,
                 const std::function<double(double)> &densityFactor)
{
    const double aEnd = kRMean + 120000.0;
    if (a * (1.0 - e) <= aEnd)
        return 0.0;
    const double e0 = e, a0 = a;
    double t = 0.0;
    for (int it = 0; it < 20000 && t < maxS; ++it)
    {
        // Eccentric orbits lose their apogee first: e shrinks with a, the drag acts near perigee.
        e = e0 * std::clamp((a - aEnd) / std::max(a0 - aEnd, 1.0), 0.0, 1.0);
        const double hp = a * (1.0 - e) - kRMean;
        const double f = densityFactor ? densityFactor(tStart + t) : 1.0;
        const double rho = atmosDensity(hp) * f * (e > 1e-4 ? std::sqrt(1.0 / std::max(e * 50.0, 1.0)) : 1.0);
        const double adot = -rho * cdAm * std::sqrt(kGM * a); // m/s
        if (adot > -1e-12)
        {
            if (f <= 1.0001)
                return maxS * 2.0; // no measurable decay and no storm ahead: outlives the horizon
        }
        double dt = std::clamp(0.01 * (a - aEnd) / std::max(-adot, 1e-15), 600.0, 30.0 * 86400.0);
        if (f > 1.0001)
            dt = std::min(dt, 3600.0); // inside a storm: hour steps
        // Do not step over a storm starting ahead (the factor at the step's end).
        if (densityFactor && densityFactor(tStart + t + dt) > 1.0001 && f <= 1.0001)
            dt = std::min(dt, 3600.0);
        const double da = adot * dt;
        if (a + da <= aEnd)
            return t + (a - aEnd) / std::max(-adot, 1e-15);
        a += da;
        t += dt;
    }
    return t >= maxS ? maxS * 2.0 : t;
}

// ── Engine ────────────────────────────────────────────────────────────────────────────────────────
std::vector<EngineCollision> engineSample(const std::vector<EngineObject> &objs, double dt, const EngineParams &p,
                                          uint64_t seed)
{
    std::vector<EngineCollision> out;
    if (objs.size() < 2)
        return out;
    struct Key
    {
        int64_t k;
        uint32_t i;
    };
    std::vector<Key> keys(objs.size());
    const double inv = 1.0 / p.cubeM;
    for (size_t i = 0; i < objs.size(); ++i)
    {
        const glm::dvec3 &r = objs[i].r;
        const int64_t x = (int64_t)std::floor(r.x * inv) & 0x1FFFFF, y = (int64_t)std::floor(r.y * inv) & 0x1FFFFF,
                      z = (int64_t)std::floor(r.z * inv) & 0x1FFFFF;
        keys[i] = {(x << 42) | (y << 21) | z, (uint32_t)i};
    }
    // Keys are unique (k, i): the order is the same however the sort runs, so it may run in parallel.
    // Apple's libc++ has no parallel algorithms (no std::execution::par): it sorts serially, same order.
    const auto keyLess = [](const Key &a, const Key &b) { return a.k != b.k ? a.k < b.k : a.i < b.i; };
#if defined(__cpp_lib_parallel_algorithm)
    std::sort(std::execution::par, keys.begin(), keys.end(), keyLess);
#else
    std::sort(keys.begin(), keys.end(), keyLess);
#endif
    const double V = p.cubeM * p.cubeM * p.cubeM;
    for (size_t s = 0; s < keys.size();)
    {
        size_t e = s + 1;
        while (e < keys.size() && keys[e].k == keys[s].k)
            ++e;
        if (e - s >= 2)
        {
            bool anyPassive = false;
            for (size_t q = s; q < e && !anyPassive; ++q)
                anyPassive = !objs[keys[q].i].active;
            if (anyPassive)
                for (size_t q1 = s; q1 < e; ++q1)
                    for (size_t q2 = q1 + 1; q2 < e; ++q2)
                    {
                        const EngineObject &A = objs[keys[q1].i], &B = objs[keys[q2].i];
                        if (A.active && B.active)
                            continue;
                        const double vRel = glm::length(A.v - B.v);
                        const double rr = (double)A.radiusM + (double)B.radiusM;
                        double P = vRel * kPi * rr * rr * dt / V * (double)A.weight * (double)B.weight * p.rateMultiplier;
                        if (A.active || B.active)
                            P *= (1.0 - p.avoidance);
                        if (P <= 0.0)
                            continue;
                        const uint32_t lo = std::min(A.id, B.id), hi = std::max(A.id, B.id);
                        const uint64_t pairKey = ((uint64_t)lo << 32) | hi;
                        if (hash01(seed, pairKey, 11) < std::min(P, 1.0))
                            out.push_back({A.id, B.id, vRel});
                    }
        }
        s = e;
    }
    return out;
}
} // namespace kessler

// ══ The world ═════════════════════════════════════════════════════════════════════════════════════
namespace kessler
{
static uint32_t hashU32(uint32_t x) // sat_orbit.comp hashU
{
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}

glm::dvec3 poolTumbleAxis(uint32_t j)
{
    const uint32_t h1 = hashU32(j * 0x9E3779B9u + 0x7F4A7C15u);
    const uint32_t h2 = hashU32(h1 ^ 0x85EBCA6Bu);
    const double z = 1.0 - 2.0 * ((double)(float)h1 * (1.0 / 4294967296.0));
    const double ph = kTwoPi * ((double)(float)h2 * (1.0 / 4294967296.0));
    const double r = std::sqrt(std::max(0.0, 1.0 - z * z));
    return {r * std::cos(ph), r * std::sin(ph), z};
}

SatOrbitElems rosterOrbitElems(const RosterObj &o, double raanAnchorT)
{
    SatOrbitElems e;
    e.raan = o.raan;
    e.incl = o.incl;
    e.u0 = o.u0;
    e.rSatM = o.R;
    e.meanMot = o.n;
    e.sso = o.sso;
    e.raanAnchorT = raanAnchorT;
    e.formation = o.formation;
    e.formP = o.formP;
    e.formQ = o.formQ;
    e.formK = o.formK;
    return e;
}

SatOrbitElems poolOrbitElems(const PoolRec &r, uint32_t j)
{
    SatOrbitElems e;
    e.kepler = true;
    e.u0 = r.M0;
    e.raan = r.raan0;
    e.argp = r.argp0;
    e.meanMot = r.n;
    e.argpDot = r.argpDot;
    e.raanDot = r.raanDot;
    e.rSatM = r.a;
    e.ecc = r.e;
    e.incl = r.incl;
    e.tumbleRate = r.tumbleRate;
    e.tumblePhase = r.tumble0;
    e.tumbleAxis = poolTumbleAxis(j);
    e.forceTumble = (r.flags & kRecDead) != 0;
    e.areaScale = r.flux;
    return e;
}

// The engine's threads run below normal priority: the frame loop wins any contention.
void lowerThreadPriority()
{
#ifdef _WIN32
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif
}

// (2026-10-28) A persistent pool for parallelChunks: it spawned and joined its threads on every call, ~0.3 ms each,
// several calls an engine step (thousands of steps in a replay). Workers take pieces of the range in turn; every caller
// writes results that do not depend on how the range is cut. One caller at a time (others fall back to their own
// threads).
namespace
{
class ChunkPool
{
public:
    explicit ChunkPool(size_t nThreads)
    {
        for (size_t k = 0; k < nThreads; ++k)
            th.emplace_back([this] { loop(); });
    }
    ~ChunkPool()
    {
        {
            std::lock_guard<std::mutex> lk(m);
            quit = true;
        }
        cv.notify_all();
        for (std::thread &t : th)
            t.join();
    }
    size_t size() const { return th.size(); }
    // Runs fn over [0, n) on up to `use` pool threads plus the caller. False if the pool is busy (another caller).
    bool run(size_t n, size_t use, const std::function<void(size_t, size_t)> &fn)
    {
        std::unique_lock<std::mutex> busyLk(busy, std::try_to_lock);
        if (!busyLk.owns_lock())
            return false;
        const size_t workers = std::min(use, th.size());
        const size_t pieces = std::min(n, (workers + 1) * 4);
        {
            std::lock_guard<std::mutex> lk(m);
            job = &fn;
            jobN = n;
            jobPieces = pieces;
            nextPiece = 0;
            piecesDone = 0;
            allowed = workers;
            ++gen;
        }
        cv.notify_all();
        work();
        std::unique_lock<std::mutex> lk(m);
        doneCv.wait(lk, [&] { return piecesDone == jobPieces && active == 0; });
        job = nullptr;
        return true;
    }

private:
    std::vector<std::thread> th;
    std::mutex m, busy;
    std::condition_variable cv, doneCv;
    const std::function<void(size_t, size_t)> *job = nullptr;
    size_t jobN = 0, jobPieces = 0, nextPiece = 0, piecesDone = 0, allowed = 0, active = 0;
    uint64_t gen = 0;
    bool quit = false;

    // Takes pieces until none is left (the caller and the pool threads alike).
    void work()
    {
        for (;;)
        {
            size_t p;
            const std::function<void(size_t, size_t)> *f;
            {
                std::lock_guard<std::mutex> lk(m);
                if (!job || nextPiece >= jobPieces)
                    return;
                p = nextPiece++;
                f = job;
            }
            const size_t a = p * jobN / jobPieces, b = (p + 1) * jobN / jobPieces;
            if (a < b)
                (*f)(a, b);
            {
                std::lock_guard<std::mutex> lk(m);
                ++piecesDone;
            }
            doneCv.notify_all();
        }
    }
    void loop()
    {
        lowerThreadPriority();
        uint64_t seen = 0;
        std::unique_lock<std::mutex> lk(m);
        for (;;)
        {
            cv.wait(lk, [&] { return quit || (gen != seen && allowed > 0); });
            if (quit)
                return;
            seen = gen;
            --allowed;
            ++active;
            lk.unlock();
            work();
            lk.lock();
            --active;
            doneCv.notify_all();
        }
    }
};
} // namespace

// Wide (2026-10-28): every core but one, for a replay the player is waiting for; else half the cores (the cascade runs
// beside the app on its worker thread).
static std::atomic<bool> gWideThreads{false};
void setEngineThreadsWide(bool wide) { gWideThreads = wide; }

static void parallelChunks(size_t n, const std::function<void(size_t, size_t)> &fn, size_t minN = 20000)
{
    const size_t hwAll = std::max<size_t>(2, std::thread::hardware_concurrency());
    const size_t hw = gWideThreads ? hwAll - 1
                                   : std::max<size_t>(1, std::min<size_t>(hwAll / 2 - 1, 12));
    if (n < minN || hw == 1)
    {
        fn(0, n);
        return;
    }
    static ChunkPool pool(hwAll - 2); // the caller works too
    if (pool.run(n, hw - 1, fn))
        return;
    std::vector<std::thread> th;
    const size_t chunk = (n + hw - 1) / hw;
    for (size_t k = 0; k < hw; ++k)
    {
        const size_t a = k * chunk, b = std::min(n, a + chunk);
        if (a < b)
        {
            th.emplace_back([&fn, a, b] {
                lowerThreadPriority();
                fn(a, b);
            });
        }
    }
    for (std::thread &t : th)
        t.join();
}

void deadTumble(uint32_t sat, uint32_t &periodS, double &phase0)
{
    const uint32_t h = hashU32(sat * 0x2C1B3C6Du + 0x297A2D39u);
    periodS = 40u + (h % 560u);                                    // 40 s .. 10 min a turn
    phase0 = kTwoPi * (double)(float)((hashU32(h) >> 8) * (1.0 / 16777216.0));
}

// ── A roster satellite's orbit over time (Kessler.h RosterLaw) ─────────────────────────────────────────────────────────
static std::atomic<double> gStormDragGain{0.0};
void setStormDragGain(double gain) { gStormDragGain = gain; }

void stormDragS(double sec, double &E1, double &E2)
{
    E1 = E2 = 0.0;
    const double gain = gStormDragGain.load(std::memory_order_relaxed);
    if (gain <= 0.0)
        return;
    // scriptedStormShape: up over 0.12 days (mean 0.659), 1 to 0.55 days, then exp(-(d - 0.55) / 0.85).
    constexpr double D = 86400.0, d1 = 0.12, d2 = 0.55, tc = 0.85, m0 = 0.659;
    constexpr double a1 = tc + (d2 - d1), a2 = tc * tc + tc * (d2 - d1) + 0.5 * (d2 - d1) * (d2 - d1);
    const double d = sec / D;
    double i1, i2;
    if (d >= d2)
    {
        const double e = std::exp(-(d - d2) / tc);
        i1 = tc * e;
        i2 = tc * tc * e;
    }
    else if (d >= d1)
    {
        const double L = d2 - d;
        i1 = tc + L;
        i2 = tc * tc + tc * L + 0.5 * L * L;
    }
    else
    {
        const double L = d1 - std::max(d, 0.0);
        i1 = a1 + m0 * L;
        i2 = a2 + a1 * L + 0.5 * m0 * L * L;
        if (d < 0.0)
            i2 += -d * i1;
    }
    E1 = gain * i1 * D;
    E2 = gain * i2 * D * D;
}

uint32_t packDrag(double halfQ, double T)
{
    if (!(halfQ > 0.0) || !(T > 0.0))
        return 0;
    int e = 0;
    const double mq = std::frexp(halfQ, &e); // halfQ = mq 2^e, mq in [0.5, 1): m = mq 2^11, 2^(e - 11) = 2^-(46 + x)
    uint32_t m = (uint32_t)std::lround(mq * 2048.0);
    int x = -(e - 11) - 46;
    if (m == 2048u)
    {
        m = 1024u;
        --x;
    }
    if (x > 31)
        return 0; // (under a metre in ten years)
    x = std::max(x, 0);
    const double mt = std::frexp(std::clamp(T, 1024.0, 4.0e12), &e);
    uint32_t mm = (uint32_t)std::lround(mt * 2048.0);
    int y = e - 11;
    if (mm == 2048u)
    {
        mm = 1024u;
        ++y;
    }
    return m | ((uint32_t)x << 11) | (mm << 16) | ((uint32_t)std::clamp(y, 0, 31) << 27);
}

void unpackDrag(uint32_t w, double &halfQ, double &T)
{
    halfQ = std::ldexp((double)(w & 0x7FFu), -(46 + (int)((w >> 11) & 31u)));
    T = std::ldexp((double)((w >> 16) & 0x7FFu), (int)(w >> 27));
}

// x at the end of a life that begins at height h (its re-entry at 120 km): the share of the law's T the whole fall takes in
// the model atmosphere, every 25 km from 200 km. With it the law's way along the track keeps within 1.2 % of the
// integration over the first three quarters of the life.
double dragEndX(double hM)
{
    static const float kEnd[] = {0.835f, 0.832f, 0.913f, 0.862f, 0.914f, 0.874f, 0.912f, 0.947f, 0.968f, 0.936f, 0.950f,
                                 0.949f, 0.963f, 0.952f, 0.963f, 0.975f, 0.983f, 0.935f, 0.940f, 0.955f, 0.969f, 0.887f,
                                 0.888f, 0.908f, 0.930f, 0.812f, 0.801f, 0.820f, 0.848f, 0.746f, 0.730f, 0.741f, 0.764f,
                                 0.680f, 0.658f, 0.662f, 0.678f, 0.698f, 0.721f, 0.742f, 0.765f};
    const double y = std::clamp((hM * 1e-3 - 200.0) / 25.0, 0.0, 39.999);
    const int k = (int)y;
    return (double)kEnd[k] + (y - k) * ((double)kEnd[k + 1] - (double)kEnd[k]);
}

RosterDrift rosterDriftAt(const RosterLaw &w, double R, double n, double incl, double deadSec, double sec)
{
    RosterDrift d;
    const double tau = sec - deadSec;
    if (!(tau > 0.0))
        return d;
    d.turns = (double)w.kick * tau;
    if (w.drag != 0)
    {
        double hq, T, E1d, E2d, E1n, E2n;
        unpackDrag(w.drag, hq, T);
        stormDragS(deadSec, E1d, E2d);
        stormDragS(sec, E1n, E2n);
        const double xe = dragEndX(R - kRMean);
        const double q = 2.0 * hq, x = std::min((tau + E1d - E1n) / T, xe), l = std::log1p(-x);
        d.turns += hq * tau * tau + q * (tau * E1d - E2d + E2n) + q * T * T * (x + (1.0 - x) * l - 0.5 * x * x);
        // (the plunge at the end of the life, to 120 km: the air thickens faster than the law's one scale height)
        const double p = std::pow(x / xe, 12.0);
        d.fall = (1.0 - p) * q * T * (kTwoPi * R / (1.5 * n)) * -l + p * std::max(R - kRMean - 120000.0, 0.0);
    }
    // A lower orbit's plane turns faster: 7/2 da / a of the J2 rate, against 3/2 da / a of the mean motion along the track.
    d.node = kTwoPi * d.turns * (7.0 / 3.0) * (-1.5 * kJ2 * (kReq / R) * (kReq / R) * std::cos(incl));
    return d;
}

void rosterRingAt(const RosterLaw &w, double sec, double &P, double &Q)
{
    if (w.man0 == 0xFFFFFFFFu)
        return;
    auto done = [&](uint32_t step) {
        if (step == 0xFFFFu)
            return 0.0;
        const double x = std::clamp((sec - (double)step * kManStepS) / kManS, 0.0, 1.0);
        return x * x * (3.0 - 2.0 * x);
    };
    const double p1 = done(w.man0 & 0xFFFFu), p2 = done(w.man0 >> 16);
    const double a1 = (double)(int16_t)(w.man1 & 0xFFFFu) * (kTwoPi / 65536.0), a2 = (double)(int16_t)(w.man1 >> 16) * (kTwoPi / 65536.0);
    double a = a1 * p1;
    a += (a2 - a) * p2;
    const double f = 1.0 + (kSpreadF - 1.0) * p2, c = f * std::cos(a), s = f * std::sin(a);
    const double p = P * c - Q * s, q = P * s + Q * c;
    P = p;
    Q = q;
}

void applyRosterLaw(SatOrbitElems &e, const RosterLaw &w, int32_t dead, double sec)
{
    const bool gone = dead != kNever && sec > (double)dead;
    if (e.formation && w.man0 != 0xFFFFFFFFu)
        rosterRingAt(w, gone ? (double)dead : sec, e.formP, e.formQ);
    if (!gone)
        return;
    const RosterDrift d = rosterDriftAt(w, e.rSatM, e.meanMot, e.incl, (double)dead, sec);
    e.u0 += kTwoPi * d.turns;
    e.rSatM -= d.fall;
    e.raan += d.node;
}

constexpr double kCrossMinCos = 0.9999;  // planes less than 0.8 deg apart: neighbours, the cube test's
constexpr double kCrossMinHalf = 0.02;   // (two orbits almost head-on meet over a long stretch, not at a point)

// ── The small fragments' density grid ─────────────────────────────────────────────────────────────
void DebrisGrid::clear()
{
    cnt.assign((size_t)NR * NL * NH, 0);
    massG.assign((size_t)NR * NL, 0);
}

// The heading bin (8 x 45 deg, clockwise from north) of a horizontal direction (east, north): octant tests, no atan2.
static int headingBin(double e, double nn)
{
    const double ae = std::abs(e), an = std::abs(nn);
    if (e >= 0.0)
        return nn >= 0.0 ? (ae < an ? 0 : 1) : (ae > an ? 2 : 3);
    return nn < 0.0 ? (ae < an ? 4 : 5) : (ae > an ? 6 : 7);
}

void DebrisGrid::depositInto(std::vector<int64_t> &c, std::vector<int64_t> &m, double a, double e, double incl,
                             double argp, double weight, double massKg, uint64_t seed, int sign) const
{
    if (c.empty())
    {
        c.assign((size_t)NR * NL * NH, 0);
        m.assign((size_t)NR * NL, 0);
    }
    // sign -1 takes exactly the same integers back out (the rollback undoes a deposit this way).
    const int64_t q = (int64_t)std::llround(weight * kFix / NS) * sign;
    const int64_t mq = (int64_t)std::llround(weight * massKg * 1000.0 * kFix / NS) * sign;
    if (q == 0)
        return;
    const double ci = std::cos(incl), si = std::sin(incl);
    const double ca = std::cos(argp), sa = std::sin(argp);
    // Argument of latitude u uniform in time (near-circular): NS samples by a rotation recurrence (no trig per sample).
    const double du = kTwoPi / NS, u0 = du * hash01(seed, 0, 77);
    double cu = std::cos(u0), su = std::sin(u0);
    const double cd = std::cos(du), sd = std::sin(du);
    for (int k = 0; k < NS; ++k)
    {
        const double r = a * (1.0 - e * (cu * ca + su * sa)); // radius at true anomaly u - argp
        const int ir = (int)std::floor((r - kRMin) / kDR);
        if (ir >= 0 && ir < NR)
        {
            // Equal-area latitude bands (uniform in sin lat); heading: east = cos i, north = sin i cos u.
            const int il = std::clamp((int)std::floor((si * su + 1.0) * 0.5 * NL), 0, NL - 1);
            const int ih = headingBin(ci, si * cu);
            c[((size_t)ir * NL + il) * NH + ih] += q;
            m[(size_t)ir * NL + il] += mq;
        }
        const double c2 = cu * cd - su * sd;
        su = su * cd + cu * sd;
        cu = c2;
    }
}

void DebrisGrid::deposit(double a, double e, double incl, double argp, double weight, double massKg, uint64_t seed,
                         int sign)
{
    if (cnt.empty())
        clear();
    (void)sign; // removal goes through the death buckets (World::retireParticles)
    depositInto(cnt, massG, a, e, incl, argp, weight, massKg, seed);
}

double DebrisGrid::rate(const glm::dvec3 &r, const glm::dvec3 &v, double pick, double &vRelOut, double &massOut) const
{
    vRelOut = 0.0;
    massOut = 0.1;
    if (cnt.empty())
        return 0.0;
    const double rm = glm::length(r);
    const int ir = (int)std::floor((rm - kRMin) / kDR);
    if (ir < 0 || ir >= NR)
        return 0.0;
    const double sinLat = std::clamp(r.z / rm, -1.0, 1.0);
    const int il = std::clamp((int)std::floor((sinLat + 1.0) * 0.5 * NL), 0, NL - 1);
    const size_t cell = (size_t)ir * NL + il;
    const int64_t *c = &cnt[cell * NH];
    int64_t sum = 0;
    for (int k = 0; k < NH; ++k)
        sum += std::max<int64_t>(c[k], 0);
    if (sum <= 0)
        return 0.0;
    const glm::dvec3 up = r / rm;
    glm::dvec3 east = glm::cross(glm::dvec3(0.0, 0.0, 1.0), up);
    const double el = glm::length(east);
    east = el > 1e-9 ? east / el : glm::dvec3(1.0, 0.0, 0.0);
    const glm::dvec3 north = glm::cross(up, east);
    const double psiT = std::atan2(glm::dot(v, east), glm::dot(v, north));
    const double speed = glm::length(v);
    // The cell is a latitude band of a spherical shell: all longitudes (orbit-averaged).
    const double r1 = kRMin + ir * kDR, r2 = r1 + kDR;
    const double V = kTwoPi / 3.0 * (r2 * r2 * r2 - r1 * r1 * r1) * (2.0 / NL); // equal-area band
    double contrib[NH], tot = 0.0;
    for (int k = 0; k < NH; ++k)
    {
        contrib[k] = 0.0;
        if (c[k] <= 0)
            continue;
        const double n = (double)c[k] / kFix / V;
        const double dpsi = psiT - ((double)k + 0.5) * (kTwoPi / NH);
        const double vh = 2.0 * speed * std::abs(std::sin(0.5 * dpsi));
        const double vrel = std::sqrt(vh * vh + 300.0 * 300.0); // + the eccentricities' radial speeds
        contrib[k] = n * vrel;
        tot += contrib[k];
    }
    double acc = 0.0;
    for (int k = 0; k < NH; ++k)
    {
        acc += contrib[k];
        if (contrib[k] > 0.0 && acc >= pick * tot)
        {
            const double dpsi = psiT - ((double)k + 0.5) * (kTwoPi / NH);
            const double vh = 2.0 * speed * std::abs(std::sin(0.5 * dpsi));
            vRelOut = std::sqrt(vh * vh + 300.0 * 300.0);
            break;
        }
    }
    massOut = std::max(1e-3, (double)massG[cell] / 1000.0 / (double)sum);
    return tot;
}

double DebrisGrid::total() const
{
    int64_t s = 0;
    for (int64_t x : cnt)
        s += x;
    return (double)s / kFix;
}

void World::reset()
{
    rosterDead.assign(roster.size(), kNever);
    rosterEnd.assign(roster.size(), kNever);
    rosterDecay.assign(roster.size(), kNever);
    law.assign(roster.size(), RosterLaw{});
    contacts.clear();
    planeOverS.clear();
    chain.clear();
    clusterStats = {};
    setStormDragGain(s.stormDensityGain * scriptedStormShape(s.epoch + 0.3 * 86400.0));
    buildPlanes();
    pool.clear();
    events.clear();
    events.setParams(s.epoch, s.stepS, s.LcMin, s.LcRecord);
    poolChanges.clear();
    poolGen.clear();
    poolFree.clear();
    releaseHeap.clear();
    recAdded = 0;
    rosterChanged.clear();
    grid.clear();
    deathBuckets.clear();
    smallAlive = 0;
    smallStreams.clear();
    smallStreamsMade = 0;
    frontier = s.startT != 0.0 ? std::min(s.startT, s.epoch) : s.epoch;
    sampleCount = 0;
    journal.clear();
    journalOff = 0;
    journalOn = false;
    checkpoints.clear();
}

// ── Rollback (2026-10-19) ──────────────────────────────────────────────────────────────────────────
void World::checkpoint(double t, size_t pendingNext)
{
    if (!journalOn)
    {
        journal.clear();
        journalOff = 0;
        checkpoints.clear();
        journalOn = true;
    }
    Checkpoint c;
    c.t = t;
    c.journal = journalOff + journal.size();
    c.events = events.size();
    c.pool = pool.size();
    c.recAdded = recAdded;
    c.smallAlive = smallAlive;
    c.smallStreamsMade = smallStreamsMade;
    c.sampleCount = sampleCount;
    c.pendingNext = pendingNext;
    c.planeOverS = planeOverS;
    checkpoints.push_back(std::move(c));
    if (journal.size() > journalCap)
        dropJournal(); // too much since the oldest kept one: no rollback until the next checkpoint
}

// (2026-10-28, the memory audit) The cap holds at every step, not only at the next checkpoint: when the player's time
// jumped ahead of the frontier, the last checkpoint stayed behind and every change since was journaled until the world
// got there (a jump to day 170 journaled ~50M changes: 10.7 GB, freed only at the next checkpoint).
void World::capJournal()
{
    if (journalOn && journal.size() > journalCap)
        dropJournal();
}

void World::dropJournal()
{
    journal.clear();
    journalOff = 0;
    checkpoints.clear();
    journalOn = false;
}

void World::dropCheckpointsBefore(double t)
{
    // Keep the latest checkpoint at or before t (a breakup at t rewinds there) and every later one.
    size_t keep = 0;
    for (size_t k = 0; k < checkpoints.size(); ++k)
        if (checkpoints[k].t <= t)
            keep = k;
    // (2026-10-28) The latest one at or before t is more than a day older than t (time jumped ahead of the frontier):
    // useless for a breakup at the player's time (rewinding there would replay all of it on the main thread), and it
    // would keep everything since journaled. Dropped: the next checkpoint starts afresh.
    if (!checkpoints.empty() && checkpoints[keep].t <= t && checkpoints[keep].t < t - 86400.0 &&
        (keep + 1 >= checkpoints.size()))
    {
        dropJournal();
        return;
    }
    if (keep == 0)
        return;
    const size_t cut = checkpoints[keep].journal - journalOff;
    journal.erase(journal.begin(), journal.begin() + (ptrdiff_t)std::min(cut, journal.size()));
    journalOff += cut;
    checkpoints.erase(checkpoints.begin(), checkpoints.begin() + (ptrdiff_t)keep);
}

int World::checkpointAtOrBefore(double t) const
{
    int best = -1;
    for (size_t k = 0; k < checkpoints.size(); ++k)
        if (checkpoints[k].t <= t)
            best = (int)k;
    return best;
}

size_t World::rollback(int k)
{
    const Checkpoint c = checkpoints[(size_t)k];
    const size_t stop = c.journal - journalOff;
    planeOverS = c.planeOverS;
    // The release heap is a multiset (its pop order is fixed by (sec, slot), whatever its layout): what was pushed
    // since goes, what was popped comes back, then it is re-heaped once.
    std::vector<Release> pushed, popped;
    std::vector<Contact> cPushed, cPopped; // (the contacts likewise)
    while (journal.size() > stop)
    {
        JEntry &e = journal.back();
        switch (e.op)
        {
        case J_POOL:
            pool[e.a] = e.rec;
            break;
        case J_GEN:
            poolGen[e.a] = (uint32_t)e.b;
            break;
        case J_RDEAD:
            rosterDead[e.a] = (int32_t)e.b;
            break;
        case J_REND:
            rosterEnd[e.a] = (int32_t)e.b;
            break;
        case J_RDECAY:
            rosterDecay[e.a] = (int32_t)e.b;
            break;
        case J_FREE_PUSH:
            if (!poolFree.empty())
                poolFree.pop_back();
            break;
        case J_FREE_POP:
            poolFree.push_back(e.a);
            break;
        case J_HEAP_PUSH:
            pushed.push_back({(int32_t)e.b, e.a, e.c});
            break;
        case J_HEAP_POP:
            popped.push_back({(int32_t)e.b, e.a, e.c});
            break;
        case J_LAW:
            law[e.a].man0 = (uint32_t)(uint64_t)e.b;
            law[e.a].man1 = (uint32_t)((uint64_t)e.b >> 32);
            law[e.a].drag = e.c;
            law[e.a].kick = (float)e.d[0];
            break;
        case J_CON_PUSH:
            cPushed.push_back({e.d[0], e.a, e.c});
            break;
        case J_CON_POP:
            cPopped.push_back({e.d[0], e.a, e.c});
            break;
        case J_GRID:
            grid.depositInto(grid.cnt, grid.massG, e.d[0], e.d[1], e.d[2], e.d[3], e.d[4], e.d[5], (uint64_t)e.b, -1);
            break;
        case J_BUCKET:
        {
            DeathBucket &bk = deathBuckets[(int32_t)e.a];
            grid.depositInto(bk.cnt, bk.massG, e.d[0], e.d[1], e.d[2], e.d[3], e.d[4], e.d[5], (uint64_t)e.b, -1);
            break;
        }
        case J_RETIRE:
            if (e.bucket)
            {
                if (!grid.cnt.empty() && !e.bucket->cnt.empty())
                {
                    for (size_t i = 0; i < grid.cnt.size(); ++i)
                        grid.cnt[i] += e.bucket->cnt[i];
                    for (size_t i = 0; i < grid.massG.size(); ++i)
                        grid.massG[i] += e.bucket->massG[i];
                }
                deathBuckets[(int32_t)e.a] = std::move(*e.bucket);
            }
            break;
        }
        journal.pop_back();
    }
    if (!pushed.empty() || !popped.empty())
    {
        auto key = [](const Release &r) { return std::make_tuple(r.sec, r.slot, r.gen); };
        std::map<std::tuple<int32_t, uint32_t, uint32_t>, int> remove;
        for (const Release &r : pushed)
            ++remove[key(r)];
        releaseHeap.insert(releaseHeap.end(), popped.begin(), popped.end());
        std::vector<Release> kept;
        kept.reserve(releaseHeap.size());
        for (const Release &r : releaseHeap)
        {
            auto it = remove.find(key(r));
            if (it != remove.end() && it->second > 0)
            {
                --it->second;
                continue;
            }
            kept.push_back(r);
        }
        releaseHeap.swap(kept);
        std::make_heap(releaseHeap.begin(), releaseHeap.end(), std::greater<>());
    }
    if (!cPushed.empty() || !cPopped.empty())
    {
        contacts.insert(contacts.end(), cPopped.begin(), cPopped.end());
        auto less = [](const Contact &x, const Contact &y) { return y > x; };
        std::sort(contacts.begin(), contacts.end(), less);
        std::sort(cPushed.begin(), cPushed.end(), less);
        std::vector<Contact> kept;
        size_t q = 0;
        for (const Contact &x : contacts)
        {
            while (q < cPushed.size() && less(cPushed[q], x))
                ++q;
            if (q < cPushed.size() && !less(x, cPushed[q]))
                ++q;
            else
                kept.push_back(x);
        }
        contacts.swap(kept);
        std::make_heap(contacts.begin(), contacts.end(), std::greater<>());
    }
    events.resize(c.events);
    pool.resize(c.pool);
    poolGen.resize(c.pool);
    // Free slots past the old end cannot exist (they were appended after the checkpoint).
    recAdded = c.recAdded;
    smallAlive = c.smallAlive;
    smallStreamsMade = c.smallStreamsMade;
    sampleCount = c.sampleCount;
    frontier = c.t;
    poolChanges.clear();
    rosterChanged.clear();
    smallStreams.clear();
    checkpoints.resize((size_t)k);
    if (checkpoints.empty())
    {
        journal.clear();
        journalOff = 0;
        journalOn = false;
    }
    return c.pendingNext;
}


int32_t World::secOf(double t) const
{
    const double d = std::floor(t - s.epoch);
    return (int32_t)std::clamp(d, -2147483000.0, 2147483000.0);
}

State World::stateOf(uint32_t ref, double t) const
{
    SatOrbitState st;
    if (ref & kPoolBit)
    {
        // The pool's Kepler orbit directly (satOrbitStateAt's keplerStateAt without the attitude terms the engine
        // never reads, and with Newton stopping once converged: the engine's largest cost is these positions).
        const PoolRec &r = pool[ref & ~kPoolBit];
        const double M = std::fmod((double)r.M0 + (double)r.n * t, kTwoPi);
        const double w = std::fmod((double)r.argp0 + (double)r.argpDot * t, kTwoPi);
        const double O = std::fmod((double)r.raan0 + (double)r.raanDot * t, kTwoPi);
        const double ecc = r.e;
        double E = M + ecc * std::sin(M);
        for (int it = 0; it < 8; ++it)
        {
            const double dE = (E - ecc * std::sin(E) - M) / (1.0 - ecc * std::cos(E));
            E -= dE;
            if (std::abs(dE) < 1e-12)
                break;
        }
        const double cE = std::cos(E), sE = std::sin(E), sq = std::sqrt(std::max(0.0, 1.0 - ecc * ecc));
        const double a = r.a;
        const double x = a * (cE - ecc), y = a * sq * sE;
        const double kk = a * std::sqrt(kGM / (a * a * a)) / (1.0 - ecc * cE);
        const double cO = std::cos(O), sO = std::sin(O), cw = std::cos(w), sw = std::sin(w);
        const double ci = std::cos(r.incl), si = std::sin(r.incl);
        const glm::dvec3 P(cw * cO - sw * sO * ci, cw * sO + sw * cO * ci, sw * si);
        const glm::dvec3 Q(-sw * cO - cw * sO * ci, -sw * sO + cw * cO * ci, cw * si);
        return {x * P + y * Q, (-kk * sE) * P + (kk * sq * cE) * Q};
    }
    else
    {
        SatOrbitElems e = rosterOrbitElems(roster[ref], s.raanAnchorT);
        if (ref < law.size())
            applyRosterLaw(e, law[ref], rosterDead[ref], t - s.epoch); // (sat_orbit.comp rosterLaw)
        st = satOrbitStateAt(e, t);
    }
    return {st.posEci, st.velEci};
}

bool World::dead(uint32_t ref, double t) const
{
    if (ref & kPoolBit)
        return true;
    return ref < roster.size() && secOf(t) >= rosterDead[ref];
}

bool World::alive(uint32_t ref, double t) const
{
    if (ref == kNoRef)
        return false;
    const int32_t sec = secOf(t);
    if (ref & kPoolBit)
    {
        const uint32_t j = ref & ~kPoolBit;
        return j < pool.size() && sec >= pool[j].bornSec && sec < pool[j].deathSec;
    }
    return ref < roster.size() && sec < rosterEnd[ref];
}

uint32_t World::addRecord(const PoolRec &r)
{
    // Slots whose record has been gone kReleaseDelayS by this one's birth are free (a stale entry: the slot moved on
    // to a later generation, or its record's death changed and a newer entry was pushed).
    while (!releaseHeap.empty() && releaseHeap.front().sec <= r.bornSec)
    {
        std::pop_heap(releaseHeap.begin(), releaseHeap.end(), std::greater<>());
        const Release rel = releaseHeap.back();
        releaseHeap.pop_back();
        jSimple(J_HEAP_POP, rel.slot, rel.sec, rel.gen);
        if (rel.slot < pool.size() && poolGen[rel.slot] == rel.gen && pool[rel.slot].deathSec != kNever &&
            pool[rel.slot].deathSec + kReleaseDelayS == rel.sec && !(pool[rel.slot].flags & kRecFree))
        {
            jPool(rel.slot);
            pool[rel.slot].flags |= kRecFree;
            poolFree.push_back(rel.slot);
            jSimple(J_FREE_PUSH, rel.slot);
        }
    }
    uint32_t slot;
    if (!poolFree.empty())
    {
        slot = poolFree.back();
        poolFree.pop_back();
        jSimple(J_FREE_POP, slot);
        jPool(slot);
        pool[slot] = r;
        jSimple(J_GEN, slot, poolGen[slot]);
        ++poolGen[slot];
    }
    else if (pool.size() < s.poolCapacity)
    {
        slot = (uint32_t)pool.size();
        pool.push_back(r);
        poolGen.push_back(0);
    }
    else
        return kNoRef; // full of live pieces
    ++recAdded;
    if (r.deathSec != kNever)
    {
        releaseHeap.push_back({r.deathSec + kReleaseDelayS, slot, poolGen[slot]});
        std::push_heap(releaseHeap.begin(), releaseHeap.end(), std::greater<>());
        jSimple(J_HEAP_PUSH, slot, r.deathSec + kReleaseDelayS, poolGen[slot]);
    }
    poolChanges.push_back({slot, poolGen[slot], r.deathSec, 1, r});
    return slot;
}

// (issue_20261104_015233 "Odd mirrored debris?") A piece whose perigee is at or below the decay floor (120 km) is
// BALLISTIC: it falls in on its own arc (a head-on pair collision's slower pieces keep only a share of their parent's
// velocity relative to the near-zero centre of mass: perigees thousands of km inside the Earth). It re-enters where
// that arc reaches 100 km (where the fireball's glow starts, SatelliteSimKessler.cpp kFbH0), minutes later and
// hundreds of km downrange, each piece at its own place. Until then decayTime returned 0 for these, so every such
// piece died AT the breakup second and its fireball was drawn at 100 km straight under the breakup point along its
// own heading: a head-on collision's two sides burst out of one point in opposite directions (the report's "two
// mirrored fireballs").
static double ballisticEntryDelay(const PoolRec &r, double t)
{
    const double a = r.a, e = r.e;
    const double rp = a * (1.0 - e);
    const double rT = std::max(kRMean + 100000.0, rp); // a perigee between 100 and 120 km: at perigee
    const double n = r.n > 0.0f ? (double)r.n : std::sqrt(kGM / (a * a * a));
    // Its radius now (M = M0 + n t, recordFromState's convention).
    const double Mnow = wrap2Pi((double)r.M0 + n * t);
    double E = Mnow + e * std::sin(Mnow);
    for (int k = 0; k < 30; ++k)
        E -= (E - e * std::sin(E) - Mnow) / std::max(1.0 - e * std::cos(E), 1e-6);
    if (a * (1.0 - e * std::cos(E)) <= rT + 1.0 || e < 1e-9)
        return 0.0;
    // The descending crossing of rT (true anomaly in (pi, 2 pi)), then its mean anomaly.
    const double cosNu = std::clamp((a * (1.0 - e * e) / rT - 1.0) / e, -1.0, 1.0);
    const double nu = kTwoPi - std::acos(cosNu);
    const double Ei = 2.0 * std::atan2(std::sqrt(1.0 - e) * std::sin(0.5 * nu), std::sqrt(1.0 + e) * std::cos(0.5 * nu));
    const double Mi = wrap2Pi(Ei - e * std::sin(Ei));
    return wrap2Pi(Mi - Mnow) / n;
}

double World::deathTime(const PoolRec &r, double t) const
{
    if (r.a <= 0.0 || r.e >= 1.0)
        return t;
    if (r.a * (1.0 - r.e) <= kRMean + 120000.0)
        return t + ballisticEntryDelay(r, t);
    if (r.e >= 0.99)
        return t;
    return t + lifetime(t, r.a, r.e, r.cdAm);
}

double World::lifetime(double t, double a, double e, double cdAm) const
{
    const double gain = s.stormDensityGain;
    auto exact = [&](double aa, double ee, double cc, double tt) {
        return decayTime(tt, aa, ee, cc, s.horizonS, [gain](double x) { return 1.0 + gain * scriptedStormShape(x); });
    };
    if (t < s.epoch + 12.0 * 86400.0 || e > 0.2)
        return exact(a, e, cdAm, t);
    // The table: height (km) 100..2100 in 10-km steps x log10(cdAm) -4..1 in 0.1 steps, circular orbits at the
    // height h = perigee + 0.3 (apogee - perigee) (an eccentric orbit loses its apogee first; drag acts near perigee).
    constexpr int NH = 201, NC = 51;
    if (lifeTab.empty())
        lifeTab.assign((size_t)NH * NC, std::numeric_limits<float>::quiet_NaN());
    const double hp = a * (1.0 - e) - kRMean, ha = a * (1.0 + e) - kRMean;
    const double h = (hp + 0.3 * (ha - hp)) * 1e-3;
    const double x = std::clamp((h - 100.0) / 10.0, 0.0, (double)(NH - 1) - 1e-9);
    const double y = std::clamp((std::log10(std::max(cdAm, 1e-6)) + 4.0) / 0.1, 0.0, (double)(NC - 1) - 1e-9);
    const int ix = (int)x, iy = (int)y;
    const double fx = x - ix, fy = y - iy;
    auto cell = [&](int i, int j) {
        float &v = lifeTab[(size_t)i * NC + j];
        if (std::isnan(v))
            v = lifeCell(i, j);
        return (double)v;
    };
    const double L = (1 - fx) * (1 - fy) * cell(ix, iy) + fx * (1 - fy) * cell(ix + 1, iy) +
                     (1 - fx) * fy * cell(ix, iy + 1) + fx * fy * cell(ix + 1, iy + 1);
    return std::exp(L);
}

// One cell of the lifetime table (lifetime()): evaluated after the storm (a fixed time past the epoch), where only the
// orbit and cdAm matter.
float World::lifeCell(int i, int j) const
{
    const double gain = s.stormDensityGain;
    const double T = decayTime(s.epoch + 13.0 * 86400.0, kRMean + (100.0 + 10.0 * i) * 1e3, 0.0, std::pow(10.0, -4.0 + 0.1 * j),
                               s.horizonS, [gain](double x) { return 1.0 + gain * scriptedStormShape(x); });
    return (float)std::log(std::max(T, 1.0));
}

// The whole table filled (in parallel) before breakups are prepared on several threads (lifetime() fills it lazily).
void World::ensureLifeTable() const
{
    constexpr int NH = 201, NC = 51;
    if (lifeTabFull)
        return;
    if (lifeTab.empty())
        lifeTab.assign((size_t)NH * NC, std::numeric_limits<float>::quiet_NaN());
    parallelChunks((size_t)NH * NC, [&](size_t a, size_t b) {
        for (size_t q = a; q < b; ++q)
            if (std::isnan(lifeTab[q]))
                lifeTab[q] = lifeCell((int)(q / NC), (int)(q % NC));
    }, 1);
    lifeTabFull = true;
}

PoolRec World::recordFromState(const State &st, double t, uint32_t parentRef, const glm::dvec3 &dv) const
{
    PoolRec r;
    const Elems el = elemsFromState({st.r, st.v + dv});
    // The parent's actual rates, and its J2 rates as a Keplerian orbit: the child keeps the parent's
    // motion plus the J2 DIFFERENCE between them, so a dead satellite with no kick stays exactly on its
    // formation's track and a fragment cloud spreads around its parent's plane (roster orbits have no
    // J2 of their own outside the SSO precession).
    double pa, pe, pi, along, raanDot0, argpDot0;
    if (parentRef & kPoolBit)
    {
        const PoolRec &p = pool[parentRef & ~kPoolBit];
        pa = p.a;
        pe = p.e;
        pi = p.incl;
        along = (double)p.n + (double)p.argpDot;
        raanDot0 = p.raanDot;
        argpDot0 = p.argpDot;
    }
    else
    {
        const RosterObj &o = roster[parentRef];
        pa = o.R;
        pe = 0.0;
        pi = o.incl;
        along = o.n;
        raanDot0 = o.sso ? satphot::kSSOPrecRate : 0.0;
        argpDot0 = secularJ2(pa, pe, pi).argpDot;
    }
    const Secular sc = secularJ2(std::max(el.a, kRMean), std::min(el.e, 0.99), el.i);
    const Secular sp = secularJ2(pa, pe, pi);
    const double raanDot = raanDot0 + sc.raanDot - sp.raanDot;
    const double argpDot = argpDot0 + sc.argpDot - sp.argpDot;
    const double alongC = along + (sc.Mdot + sc.argpDot) - (sp.Mdot + sp.argpDot);
    const double n = alongC - argpDot;
    r.n = (float)n;
    r.argpDot = (float)argpDot;
    r.raanDot = (float)raanDot;
    r.M0 = (float)wrap2Pi(el.M - (double)r.n * t);
    r.argp0 = (float)wrap2Pi(el.argp - (double)r.argpDot * t);
    r.raan0 = (float)wrap2Pi(el.raan - (double)r.raanDot * t);
    r.a = el.a;
    r.e = el.e;
    r.incl = el.i;
    r.parent = parentRef;
    r.bornSec = secOf(t);
    return r;
}

void World::killRoster(uint32_t ref, double t, uint32_t eventIdx, double dv)
{
    (void)eventIdx;
    if ((ref & kPoolBit) || !alive(ref, t) || dead(ref, t))
        return;
    const RosterObj &o = roster[ref];
    const TypeInfo &ty = types[o.type];
    const int32_t sec = secOf(t);
    jSimple(J_RDEAD, ref, rosterDead[ref]);
    rosterDead[ref] = sec;
    // No longer flying against drag: it re-enters when its (circular) orbit decays.
    // (tumbling, its area to the wind is its own, 0.75 .. 1.25 of the mean: an assumption)
    const double R = o.R, cdAm = 2.2 * ty.areaM2 / std::max(ty.massKg, 1.0) * (0.75 + 0.5 * hash01(0x7D4A6ull, ref, 71));
    const double td = t + lifetime(t, R, 0.0, cdAm);
    if (td < s.epoch + s.horizonS * 1.5)
    {
        jSimple(J_RDECAY, ref, rosterDecay[ref]);
        jSimple(J_REND, ref, rosterEnd[ref]);
        rosterDecay[ref] = std::max(sec, secOf(td));
        rosterEnd[ref] = std::min(rosterEnd[ref], rosterDecay[ref]);
    }
    // The way it leaves its slot (RosterLaw): the error of its orbit when its control ended (3 m of semi-major axis, one
    // sigma: about what station keeping holds; an assumption), what the hit gave it along the track, and drag, the law
    // fitted to come down when the integration above does.
    jLaw(ref);
    RosterLaw &w = law[ref];
    const double da = 3.0 * hashNormal(0x7D4A6ull, ref, 72);
    w.kick = (float)((-1.5 * da / R * (double)o.n - 3.0 * dv / R) / kTwoPi);
    w.drag = 0;
    const double h = R - kRMean, rho = atmosDensity(h), c0 = rho * cdAm * std::sqrt(kGM * R); // m/s of height
    if (c0 > 0.0)
    {
        const double H = 2000.0 / std::max(std::log(atmosDensity(h - 1000.0) / std::max(atmosDensity(h + 1000.0), 1e-300)), 1e-3);
        double T = H / c0;
        if (td < s.epoch + s.horizonS * 1.5)
        {
            double a1, b1, a2, b2;
            stormDragS(t - s.epoch, a1, b1);
            stormDragS(td - s.epoch, a2, b2);
            T = std::max(td - t + a1 - a2, 1.0) / dragEndX(h);
        }
        w.drag = packDrag(0.5 * 1.5 * (double)o.n * c0 / (kTwoPi * R), T);
    }
    scheduleContacts(ref, t);
    rosterChanged.push_back(ref);
}

// The kind of large piece a breakup of `ref` leaves: by its surface (arrays, radiators, the rest); a kit piece
// breaks into more of its own kind.
int World::kindOf(uint32_t ref, double h) const
{
    if (ref == kNoRef || ref == kSmallRef)
        return 2;
    const TypeInfo &ty = types[(ref & kPoolBit) ? pool[ref & ~kPoolBit].type : roster[ref].type];
    if (ty.kitKind >= 0)
        return ty.kitKind;
    if (h < ty.arrayShare)
        return 0;
    if (h < ty.arrayShare + ty.radiatorShare)
        return 1;
    return 2;
}

// Where a breakup between refA and refB is cut: the largest piece is a fraction of the larger object's size (a
// 70-m Starmind leaves array sections metres long; a 30-cm fragment nothing over a metre), and the large pieces
// never carry more than 60% of the mass.
BreakupSizes World::sizesFor(uint32_t refA, uint32_t refB, int maxLarge) const
{
    auto sizeOf = [&](uint32_t ref) {
        if (ref == kNoRef || ref == kSmallRef)
            return 0.0;
        if (ref & kPoolBit)
            return 2.0 * (double)pool[ref & ~kPoolBit].radiusM;
        return types[roster[ref].type].sizeM;
    };
    auto massOfRef = [&](uint32_t ref) {
        if (ref == kNoRef || ref == kSmallRef)
            return 0.0;
        if (ref & kPoolBit)
            return (double)pool[ref & ~kPoolBit].massKg;
        return types[roster[ref].type].massKg;
    };
    BreakupSizes sz;
    sz.LcMin = s.LcMin;
    sz.LcRecord = s.LcRecord;
    sz.LcMax = std::clamp(0.15 * std::max(sizeOf(refA), sizeOf(refB)), sz.LcMin * 1.5, 25.0);
    sz.maxLarge = maxLarge;
    sz.maxLargeMass = 0.6 * (massOfRef(refA) + massOfRef(refB));
    sz.nSmallSamples = 16;
    return sz;
}

void World::planFragments(const BreakupResult &br, uint32_t refA, uint32_t refB, const State &sa, const State &sb,
                          double t, uint32_t seed, ApplyPrep &p) const
{
    const bool haveB = refB != kNoRef && refB != kSmallRef;
    p.recs.clear();
    p.recs.reserve(br.fragments.size());
    // Momentum (issue 20261029_213225 "debris do not take the relative velocity of the impact"). A hypervelocity
    // collision does not stop the two bodies at their centre of mass: most of each one's material never meets the
    // other (the overlap is partial, and even head-on the projectile's debris cloud runs on through the target, as
    // in Whipple-shield tests), so each body's pieces keep much of their own velocity, and the material in the contact
    // zone is driven toward the pair's centre-of-mass velocity. Each fragment of a catastrophic pair collision keeps a
    // share beta of its parent's velocity relative to the centre of mass, beta = 1 - 0.8 u^1.5 (u uniform per piece:
    // mean 0.68, from 0.2 to 1), plus the ejecta kick: the debris spreads ALONG the relative velocity between the two
    // parents' directions, two streams continuing each parent's way and a slower middle. Momentum is kept (both sides
    // draw beta from one distribution: the mass-weighted means match), kinetic energy is not (~half of it in the
    // centre-of-mass frame goes into the fragmentation). (2026-10-29 first cut: every piece 0.8 of the way to the
    // centre of mass: one cloud leaving at about half the closing speed, the two parents' debris indistinguishable.)
    //
    // (2026-11-03, issue_20261030_180204 "momentum doesn't appear to be conserved") The shares above keep momentum only
    // on average, over a handful of large pieces drawn at random sides and masses (a Starmind pair's 66 records: the
    // centroid off by tens of percent), so the records are then shifted together to make their mass-weighted mean
    // velocity exactly the centre of mass's; the small population and the dust do the same (planSmall, apply's
    // setWhere): until then both kept the TARGET's velocity, so the glowing dust and the grid's statistical orbits stayed
    // with the target's formation however hard it was hit.
    glm::dvec3 vCom{0.0};
    const bool momentum = br.catastrophic && haveB && p.kind == EV_COLLISION && (p.mT + p.mP) > 0.0;
    if (momentum)
        vCom = (p.mT * sa.v + p.mP * sb.v) / (p.mT + p.mP);
    struct Plan
    {
        glm::dvec3 dv;
        double area, mass;
        int kit;
        bool sideB;
    };
    std::vector<Plan> plan(br.fragments.size());
    glm::dvec3 sumMV(0.0);
    double sumM = 0.0;
    for (size_t k = 0; k < br.fragments.size(); ++k)
    {
        const Fragment &f = br.fragments[k];
        Plan &q = plan[k];
        q.sideB = f.side == 1 && haveB;
        const uint32_t parent = q.sideB ? refB : refA;
        q.dv = f.dv;
        if (momentum)
        {
            const double beta = 1.0 - 0.8 * std::pow(hash01(seed, k, 36), 1.5);
            q.dv += (1.0 - beta) * (vCom - (q.sideB ? sb.v : sa.v));
        }
        q.area = f.areaM2;
        q.mass = f.massKg;
        q.kit = -1;
        // A kit piece of the parent's kind, its area snapped to the nearest size class (flux 1: it can be drawn
        // as a mesh; the A/m, and so the drag, is the fragment's).
        const int kind = f.kind >= 0 ? f.kind : kindOf(parent, hash01(seed, k, 35));
        int best = -1;
        double bestD = 1e30;
        for (int c = 0; c < 3; ++c)
            if (s.kitType[kind][c] >= 0 && s.kitArea[kind][c] > 0.0)
            {
                const double d = std::abs(std::log(q.area / s.kitArea[kind][c]));
                if (d < bestD)
                {
                    bestD = d;
                    best = c;
                }
            }
        if (best >= 0)
        {
            q.mass *= s.kitArea[kind][best] / q.area;
            q.area = s.kitArea[kind][best];
            q.kit = (int)s.kitType[kind][best];
        }
        const double m = q.mass * std::max(f.weight, 0.0);
        sumMV += m * ((q.sideB ? sb.v : sa.v) + q.dv);
        sumM += m;
    }
    const glm::dvec3 shift = (momentum && sumM > 0.0) ? vCom - sumMV / sumM : glm::dvec3(0.0);
    for (size_t k = 0; k < br.fragments.size(); ++k)
    {
        const Fragment &f = br.fragments[k];
        const Plan &q = plan[k];
        const uint32_t parent = q.sideB ? refB : refA;
        PoolRec r = recordFromState(q.sideB ? sb : sa, t, parent, q.dv + shift);
        const double area = q.area, mass = q.mass;
        r.type = (uint16_t)s.debrisType;
        r.flux = (float)std::clamp(area / std::max(s.debrisModelArea, 1e-6), 1e-4, 1e3);
        if (q.kit >= 0)
        {
            r.type = (uint16_t)q.kit;
            r.flux = 1.0f;
        }
        r.constIdx = s.debrisConst;
        r.flags = kRecFragment;
        r.massKg = (float)mass;
        r.radiusM = (float)std::sqrt(area / kPi);
        r.cdAm = (float)std::clamp(2.2 * area / std::max(mass, 1e-6), 1e-4, 10.0);
        r.weight = (float)f.weight;
        // Large pieces tumble slowly (seconds to a couple of minutes a turn): their glints are long flashes.
        r.tumbleRate = (float)((0.05 + 0.75 * hash01(seed, k, 33)) / std::sqrt(std::max(f.Lc, 1.0)));
        r.tumble0 = (float)wrap2Pi(kTwoPi * hash01(seed, k, 34) - (double)r.tumbleRate * t);
        const double td = deathTime(r, t);
        r.deathSec = std::max(r.bornSec, td >= s.epoch + s.horizonS * 1.5 ? kNever : secOf(td));
        r.decaySec = r.deathSec;
        p.recs.push_back(r);
    }
}

void World::commitFragments(ApplyPrep &p, uint32_t eventIdx, std::vector<uint32_t> *slots)
{
    for (PoolRec &r : p.recs)
    {
        r.event = eventIdx;
        const uint32_t slot = addRecord(r);
        if (slots && slot != kNoRef)
            slots->push_back(slot);
    }
}

// A large satellite's appendages shear off whole when it shatters: array sections (2-6) and radiator sections (1-2)
// many metres long, which the size distribution (made for compact bodies) leaves out. Slow (10-50 m/s: they tear off
// rather than being blasted), so they stay near the parent's orbit and tumble: the brightest flashes in the debris.
void World::addStructuralPieces(BreakupResult &br, uint32_t ref, int side, uint32_t seed) const
{
    if (ref == kNoRef || ref == kSmallRef || (ref & kPoolBit))
        return;
    const TypeInfo &ty = types[roster[ref].type];
    if (ty.sizeM < 20.0)
        return;
    auto add = [&](int kind, double Lc, uint64_t k) {
        Fragment f;
        f.Lc = Lc;
        f.areaM2 = 0.556945 * std::pow(Lc, 2.0047077);
        f.massKg = f.areaM2 / 0.15;
        const double dvm = 10.0 + 40.0 * hash01(seed, k, 71);
        const double z = 2.0 * hash01(seed, k, 72) - 1.0, ph = kTwoPi * hash01(seed, k, 73);
        const double rxy = std::sqrt(std::max(0.0, 1.0 - z * z));
        f.dv = dvm * glm::dvec3(rxy * std::cos(ph), rxy * std::sin(ph), z);
        f.side = side;
        f.kind = kind;
        f.weight = 1.0;
        br.fragments.push_back(f);
    };
    const double big = std::min(0.15 * ty.sizeM, 12.0);
    if (ty.arrayShare > 0.2)
    {
        const int n = 2 + (int)(5.0 * hash01(seed, 900, 74));
        for (int k = 0; k < n; ++k)
            add(0, big * (0.6 + 0.4 * hash01(seed, 910 + k, 75)), 910 + k);
    }
    if (ty.radiatorShare > 0.05)
    {
        const int n = 1 + (int)(2.0 * hash01(seed, 920, 76));
        for (int k = 0; k < n; ++k)
            add(1, big * (0.5 + 0.4 * hash01(seed, 930 + k, 77)), 930 + k);
    }
}

// The small fragments: each statistical sample's orbit joins the density grid until drag brings it down. The plan (pure:
// orbits, lifetimes, the re-entry streams) and its commit (the deposits, seeded by the event's index, and the streams).
void World::planSmall(const BreakupResult &br, const State &st, double t, uint32_t seed, ApplyPrep &p) const
{
    double n = 0.0, dv2 = 0.0;
    // (2026-11-03) A catastrophic pair collision's small population keeps momentum as the large pieces do
    // (planFragments): each sample leaves on its side's velocity drawn a share toward the centre of mass, and the
    // samples are shifted together so their mass-weighted mean is the centre of mass's velocity. (It took the target's
    // velocity before: half or more of the broken-up mass stayed on the target's orbit.)
    const bool momentum = br.catastrophic && !p.fromGrid && p.kind == EV_COLLISION && (p.mT + p.mP) > 0.0;
    const glm::dvec3 vCom = momentum ? (p.mT * p.st.v + p.mP * p.sp.v) / (p.mT + p.mP) : st.v;
    std::vector<glm::dvec3> vSmall(br.small.size(), st.v);
    if (momentum)
    {
        glm::dvec3 sumMV(0.0);
        double sumM = 0.0;
        for (size_t k = 0; k < br.small.size(); ++k)
        {
            const Fragment &f = br.small[k];
            const glm::dvec3 vSide = f.side == 1 ? p.sp.v : p.st.v;
            const double beta = 1.0 - 0.8 * std::pow(hash01(seed, k + 1000, 36), 1.5);
            vSmall[k] = vSide + (1.0 - beta) * (vCom - vSide) + f.dv;
            const double m = f.massKg * std::max(f.weight, 0.0);
            sumMV += m * vSmall[k];
            sumM += m;
        }
        const glm::dvec3 shift = sumM > 0.0 ? vCom - sumMV / sumM : glm::dvec3(0.0);
        for (glm::dvec3 &v : vSmall)
            v += shift;
    }
    else
        for (size_t k = 0; k < br.small.size(); ++k)
            vSmall[k] = st.v + br.small[k].dv;
    struct Cand
    {
        double deathT, half, w, m;
        Elems el;
    };
    std::vector<Cand> cands;
    p.smalls.clear();
    p.streams.clear();
    for (size_t k = 0; k < br.small.size(); ++k)
    {
        const Fragment &f = br.small[k];
        n += f.weight;
        dv2 += f.weight * glm::dot(f.dv, f.dv);
        const Elems el = elemsFromState({st.r, vSmall[k]});
        if (el.e >= 0.99 || el.a <= 0.0 || el.a * (1.0 - el.e) <= kRMean + 120000.0)
            continue;
        const double cdAm = std::clamp(2.2 * f.areaM2 / std::max(f.massKg, 1e-6), 1e-4, 10.0);
        const double deathT = t + lifetime(t, el.a, el.e, cdAm);
        ApplyPrep::Small sm;
        sm.k = (uint32_t)k;
        sm.a = el.a;
        sm.e = el.e;
        sm.i = el.i;
        sm.argp = el.argp;
        sm.w = f.weight;
        sm.m = f.massKg;
        sm.bucket = deathT < s.epoch + s.horizonS * 1.5;
        sm.bkey = sm.bucket ? (int32_t)std::floor((deathT - s.epoch) / kDeathBucketS) : 0;
        p.smalls.push_back(sm);
        if (deathT < s.epoch + s.horizonS)
            cands.push_back({deathT, std::clamp(0.15 * (deathT - t), 3600.0, 5.0 * 86400.0), f.weight, f.massKg, el});
    }
    // The re-entry streams: merged by decay time into at most kMaxStreamsPerBreakup (count-weighted means; the window
    // covers the merged ones' windows, up to 5 days).
    std::sort(cands.begin(), cands.end(), [](const Cand &x, const Cand &y) { return x.deathT < y.deathT; });
    const size_t G = std::min<size_t>(cands.size(), SmallStream::kMaxStreamsPerBreakup);
    for (size_t g = 0; g < G; ++g)
    {
        const size_t b0 = g * cands.size() / G, b1 = (g + 1) * cands.size() / G;
        double w = 0.0, dT = 0.0, lm = 0.0, lo = 1e300, hi = -1e300, rd = 0.0;
        for (size_t q = b0; q < b1; ++q)
        {
            const Cand &c = cands[q];
            w += c.w;
            dT += c.w * c.deathT;
            lm += c.w * std::log2(std::max(c.m, 1e-4));
            lo = std::min(lo, c.deathT - c.half);
            hi = std::max(hi, c.deathT + c.half);
            rd += c.w * secularJ2(c.el.a, std::min(c.el.e, 0.99), c.el.i).raanDot;
        }
        if (w <= 0.0)
            continue;
        dT /= w;
        const Elems &el0 = cands[b0].el;
        SmallStream ss;
        ss.deathSec = secOf(dT);
        ss.bornSec = secOf(t);
        ss.halfMin = (uint16_t)std::clamp(std::max(dT - lo, hi - dT) / 60.0, 60.0, 7200.0);
        const double tp = kTwoPi;
        ss.inclQ = (uint16_t)std::clamp(el0.i / tp * 65536.0, 0.0, 65535.0);
        ss.raanQ = (uint16_t)((uint32_t)std::llround(std::fmod(el0.raan + 2.0 * tp, tp) / tp * 65536.0) & 0xFFFFu);
        ss.massQ = (uint16_t)std::clamp((lm / w + 16.0) * 2048.0, 0.0, 65535.0);
        ss.count = (float)w;
        ss.raanDot = (float)(rd / w);
        p.streams.push_back(ss);
    }
    p.nSmall = (float)n;
    p.dvSmall = n > 0.0 ? (float)std::sqrt(dv2 / n) : 0.0f;
}

void World::commitSmall(const ApplyPrep &p, uint32_t seed, Event &ev)
{
    for (const ApplyPrep::Small &sm : p.smalls)
    {
        const uint64_t pseed = ((uint64_t)seed << 8) ^ (uint64_t)sm.k ^ ((uint64_t)events.size() << 32);
        depositSmall(INT32_MIN, sm, pseed);
        jDeposit(J_GRID, 0, sm.a, sm.e, sm.i, sm.argp, sm.w, sm.m, pseed);
        ++smallAlive;
        if (sm.bucket)
        {
            depositSmall(sm.bkey, sm, pseed);
            jDeposit(J_BUCKET, (uint32_t)sm.bkey, sm.a, sm.e, sm.i, sm.argp, sm.w, sm.m, pseed);
        }
    }
    for (const SmallStream &ss : p.streams)
    {
        smallStreams.push_back(ss);
        ++smallStreamsMade;
    }
    ev.nSmall = p.nSmall;
    ev.dvSmall = p.dvSmall;
}

// A small sample's deposit into the grid (key INT32_MIN) or a death bucket: now, or queued (applyBatch) and made in
// parallel by flushDeposits. Integer sums: the order never matters.
void World::depositSmall(int32_t key, const ApplyPrep::Small &sm, uint64_t pseed)
{
    if (deferDeposits)
    {
        depQueue.push_back({sm.a, sm.e, sm.i, sm.argp, sm.w, sm.m, pseed, key});
        return;
    }
    if (key == INT32_MIN)
        grid.deposit(sm.a, sm.e, sm.i, sm.argp, sm.w, sm.m, pseed, +1);
    else
    {
        DeathBucket &bk = deathBuckets[key];
        grid.depositInto(bk.cnt, bk.massG, sm.a, sm.e, sm.i, sm.argp, sm.w, sm.m, pseed);
    }
}

void World::flushDeposits()
{
    if (depQueue.empty())
        return;
    const double q0 = profClock();
    // The grid's deposits split over threads into private grids (summed after), each bucket's deposits on one thread.
    std::vector<size_t> gridIdx;
    std::map<int32_t, std::vector<size_t>> byKey;
    for (size_t i = 0; i < depQueue.size(); ++i)
    {
        if (depQueue[i].key == INT32_MIN)
            gridIdx.push_back(i);
        else
            byKey[depQueue[i].key].push_back(i);
    }
    if (!gridIdx.empty() && grid.cnt.empty())
        grid.clear();
    std::vector<DeathBucket *> bks;
    std::vector<const std::vector<size_t> *> bkIdx;
    for (auto &kv : byKey)
    {
        DeathBucket &bk = deathBuckets[kv.first];
        if (bk.cnt.empty())
        {
            bk.cnt.assign((size_t)DebrisGrid::NR * DebrisGrid::NL * DebrisGrid::NH, 0);
            bk.massG.assign((size_t)DebrisGrid::NR * DebrisGrid::NL, 0);
        }
        bks.push_back(&bk);
        bkIdx.push_back(&kv.second);
    }
    const size_t nGridParts = gridIdx.size() < 2048 ? 1 : 8;
    std::vector<DeathBucket> parts(nGridParts > 1 ? nGridParts : 0);
    const size_t tasks = nGridParts + bks.size();
    parallelChunks(tasks, [&](size_t a, size_t b) {
        for (size_t t = a; t < b; ++t)
        {
            if (t < nGridParts)
            {
                const size_t i0 = t * gridIdx.size() / nGridParts, i1 = (t + 1) * gridIdx.size() / nGridParts;
                std::vector<int64_t> *c = &grid.cnt, *m = &grid.massG;
                if (nGridParts > 1)
                {
                    parts[t].cnt.assign(grid.cnt.size(), 0);
                    parts[t].massG.assign(grid.massG.size(), 0);
                    c = &parts[t].cnt;
                    m = &parts[t].massG;
                }
                for (size_t q = i0; q < i1; ++q)
                {
                    const Deposit &d = depQueue[gridIdx[q]];
                    grid.depositInto(*c, *m, d.a, d.e, d.i, d.argp, d.w, d.m, d.seed);
                }
            }
            else
            {
                const size_t k = t - nGridParts;
                for (size_t i : *bkIdx[k])
                {
                    const Deposit &d = depQueue[i];
                    grid.depositInto(bks[k]->cnt, bks[k]->massG, d.a, d.e, d.i, d.argp, d.w, d.m, d.seed);
                }
            }
        }
    }, 2);
    for (const DeathBucket &pt : parts)
    {
        for (size_t i = 0; i < grid.cnt.size(); ++i)
            grid.cnt[i] += pt.cnt[i];
        for (size_t i = 0; i < grid.massG.size(); ++i)
            grid.massG[i] += pt.massG[i];
    }
    depQueue.clear();
    profFlush += profClock() - q0;
}

void World::retireParticles(double t)
{
    // Every window that has ended leaves the grid (exact: the same integer deposits, subtracted).
    while (!deathBuckets.empty() && s.epoch + (deathBuckets.begin()->first + 1) * kDeathBucketS <= t)
    {
        const DeathBucket &bk = deathBuckets.begin()->second;
        if (!grid.cnt.empty() && !bk.cnt.empty())
        {
            for (size_t i = 0; i < grid.cnt.size(); ++i)
                grid.cnt[i] -= bk.cnt[i];
            for (size_t i = 0; i < grid.massG.size(); ++i)
                grid.massG[i] -= bk.massG[i];
        }
        if (journalOn)
        {
            JEntry e;
            e.op = J_RETIRE;
            e.a = (uint32_t)deathBuckets.begin()->first;
            e.bucket = std::make_shared<DeathBucket>(std::move(deathBuckets.begin()->second));
            journal.push_back(std::move(e));
        }
        deathBuckets.erase(deathBuckets.begin());
    }
}

void endObject(World &w, uint32_t ref, double t, bool keepWeighted)
{
    if (ref == kNoRef || ref == kSmallRef)
        return;
    const int32_t sec = w.secOf(t);
    if (ref & kPoolBit)
    {
        PoolRec &r = w.pool[ref & ~kPoolBit];
        if (keepWeighted && r.weight > 1.5f)
            return; // a representative record: one of its many members was lost
        if (sec < r.deathSec)
        {
            const uint32_t slot = ref & ~kPoolBit;
            w.jPool(slot);
            r.deathSec = std::max(sec, r.bornSec);
            w.poolChanges.push_back({slot, w.poolGen[slot], r.deathSec, 0, {}});
            w.releaseHeap.push_back({r.deathSec + World::kReleaseDelayS, slot, w.poolGen[slot]});
            std::push_heap(w.releaseHeap.begin(), w.releaseHeap.end(), std::greater<>());
            w.jSimple(World::J_HEAP_PUSH, slot, r.deathSec + World::kReleaseDelayS, w.poolGen[slot]);
        }
    }
    else if (sec < w.rosterEnd[ref])
    {
        w.jSimple(World::J_REND, ref, w.rosterEnd[ref]);
        w.rosterEnd[ref] = sec;
        w.rosterChanged.push_back(ref);
    }
}

static double massOf(const World &w, uint32_t ref)
{
    if (ref & kPoolBit)
        return w.pool[ref & ~kPoolBit].massKg;
    return w.types[w.roster[ref].type].massKg;
}

// A breakup's inputs (cheap: who, masses, states) and, from them, its pure outputs (the fragments, their records, the
// small population's plan). apply() makes them itself, or (applyBatch, 2026-10-28) takes those made in parallel ahead
// of it when its own inputs come out bitwise the same: the outputs are a pure function of the inputs, so the history
// is the same either way.
bool World::prepInputs(const Event &ev, int maxRec, ApplyPrep &p) const
{
    p = ApplyPrep{};
    p.kind = ev.kind;
    p.maxRec = maxRec;
    p.t = ev.t;
    const bool cross = ev.kind == EV_COLLISION && ev.origin == ORIGIN_ENGINE && ev.b != kSmallRef &&
                       (ev.pad == kEvCross || ev.pad == kEvChain);
    if (cross)
        p.trim = (double)ev.sampleDt;
    else if (ev.pad == kEvChain && ev.origin == ORIGIN_ENGINE)
        p.trim = curTrim;
    if (ev.kind == EV_COLLISION)
    {
        const bool fromGrid = ev.b == kSmallRef;
        p.fromGrid = fromGrid;
        if (!alive(ev.a, ev.t) || (!fromGrid && !alive(ev.b, ev.t)))
            return false;
        uint32_t tgt = ev.a, prj = ev.b;
        double mT, mP, v;
        State st, sp;
        if (cross && ev.pad == kEvCross)
        {
            // Disabled earlier in this step, one of them is already on its way out of its slot: their orbits meet a moment
            // before or after, or (fallen below the other's) no longer.
            const int32_t s0 = secOf(stepStart(ev.t));
            auto moved = [&](uint32_t r) { return rosterDead[r] >= s0 && rosterDead[r] != kNever; };
            if (moved(ev.a) || moved(ev.b))
            {
                State a, b;
                if (!refineCrossing(ev.a, ev.b, p.t, p.trim, a, b) || std::abs(p.t - ev.t) > 60.0 ||
                    glm::length(a.r - b.r) > types[roster[ev.a].type].radiusM + types[roster[ev.b].type].radiusM + 1.0)
                    return false;
            }
        }
        auto stateHere = [&](uint32_t ref) { return stateTrim(ref, p.t, ref == ev.b || fromGrid ? p.trim : 0.0); };
        if (fromGrid)
        {
            mT = massOf(*this, tgt);
            mP = std::max((double)ev.mProj, 1e-3);
            st = stateHere(tgt);
            sp = st;
            v = ev.vRel;
            if (mP > mT)
            {
                std::swap(mT, mP); // a small fragment heavier than the target (a piece of a piece): it breaks
            }
        }
        else
        {
            if (massOf(*this, prj) > massOf(*this, tgt))
                std::swap(tgt, prj);
            mT = massOf(*this, tgt);
            mP = massOf(*this, prj);
            st = stateHere(tgt);
            if (cross)
                sp = stateHere(prj);
            else if (ev.sampleDt != 0.0f)
            {
                // The engine found the pair together at the step's sample time ts and spread the event's time through
                // the step (no bursts). At ev.t the two are anywhere on their orbits (350-13000 km apart measured,
                // 2026-10-24): the projectile's fragments (and the dust Watch) were built where IT was, far from the
                // target's. The encounter is carried along the target's orbit instead: the relative velocity at ts in
                // the target's local frame (radial, along, normal) is turned into its frame at ev.t, and the projectile
                // is placed on the target. Same impact speed and geometry, one place.
                const double ts = ev.t - (double)ev.sampleDt;
                const State a0 = stateOf(tgt, ts), p0 = stateOf(prj, ts);
                auto frame = [](const State &s, glm::dvec3 &R, glm::dvec3 &A, glm::dvec3 &N) {
                    R = glm::normalize(s.r);
                    N = glm::cross(s.r, s.v);
                    N = glm::length(N) > 1e-9 ? glm::normalize(N) : glm::dvec3(0, 0, 1);
                    A = glm::cross(N, R);
                };
                glm::dvec3 R0, A0, N0, R1, A1, N1;
                frame(a0, R0, A0, N0);
                frame(st, R1, A1, N1);
                const glm::dvec3 vr = p0.v - a0.v;
                sp.r = st.r;
                sp.v = st.v + R1 * glm::dot(vr, R0) + A1 * glm::dot(vr, A0) + N1 * glm::dot(vr, N0);
            }
            else
                sp = stateOf(prj, ev.t);
            v = glm::length(st.v - sp.v);
        }
        const double emr = 0.5 * std::min(mT, mP) * v * v / std::max(std::max(mT, mP), 1e-3);
        p.rec = emr >= 40000.0 ? maxRec : (maxRec > 0 ? std::max(1, maxRec / 8) : 0);
        p.tgt = tgt;
        p.prj = prj;
        p.mT = mT;
        p.mP = mP;
        p.v = v;
        p.st = st;
        p.sp = sp;
        p.sz = sizesFor(tgt, prj, p.rec);
    }
    else if (ev.kind == EV_EXPLOSION || ev.kind == EV_ASAT)
    {
        if (!alive(ev.a, ev.t))
            return false;
        p.tgt = ev.a;
        p.prj = kNoRef;
        p.st = stateOf(ev.a, ev.t);
        p.sp = p.st;
        p.mT = massOf(*this, ev.a);
        p.rec = maxRec;
        p.sz = sizesFor(ev.a, kNoRef, maxRec);
    }
    else
        return false;
    // The pool parents' records as read (the fragments' records take their rates; kindOf their type).
    p.parT = (p.tgt & kPoolBit) && p.tgt != kNoRef ? pool[p.tgt & ~kPoolBit] : PoolRec{};
    p.parP = (p.prj != kNoRef && p.prj != kSmallRef && (p.prj & kPoolBit)) ? pool[p.prj & ~kPoolBit] : PoolRec{};
    p.ok = true;
    return true;
}

static bool sameRec(const PoolRec &a, const PoolRec &b)
{
    return std::memcmp(&a, &b, offsetof(PoolRec, parent) + sizeof(uint32_t)) == 0;
}
static bool sameState(const State &a, const State &b) { return std::memcmp(&a, &b, sizeof(State)) == 0; }
static bool sameSizes(const BreakupSizes &a, const BreakupSizes &b)
{
    return std::memcmp(&a.LcMin, &b.LcMin, 8) == 0 && std::memcmp(&a.LcRecord, &b.LcRecord, 8) == 0 &&
           std::memcmp(&a.LcMax, &b.LcMax, 8) == 0 && a.maxLarge == b.maxLarge &&
           std::memcmp(&a.maxLargeMass, &b.maxLargeMass, 8) == 0 && a.nSmallSamples == b.nSmallSamples;
}

bool sameApplyInputs(const ApplyPrep &a, const ApplyPrep &b)
{
    return a.ok && b.ok && a.kind == b.kind && a.fromGrid == b.fromGrid && a.tgt == b.tgt && a.prj == b.prj &&
           a.rec == b.rec && a.maxRec == b.maxRec && std::memcmp(&a.mT, &b.mT, 8) == 0 &&
           std::memcmp(&a.mP, &b.mP, 8) == 0 && std::memcmp(&a.v, &b.v, 8) == 0 && sameState(a.st, b.st) &&
           std::memcmp(&a.t, &b.t, 8) == 0 && std::memcmp(&a.trim, &b.trim, 8) == 0 && sameState(a.sp, b.sp) && sameSizes(a.sz, b.sz) && sameRec(a.parT, b.parT) && sameRec(a.parP, b.parP);
}

void World::prepOutputs(const Event &evIn, ApplyPrep &p) const
{
    Event ev = evIn;
    ev.t = p.t;
    if (p.kind == EV_COLLISION)
    {
        p.br = breakupCollision(p.mT, p.mP, p.v, p.sz, ev.seed);
        if (p.br.catastrophic && p.rec > 0)
        {
            addStructuralPieces(p.br, p.tgt, 0, ev.seed);
            if (!p.fromGrid)
                addStructuralPieces(p.br, p.prj, 1, ev.seed ^ 0x77u);
        }
        if (ev.pad == kEvBlast && !p.br.catastrophic)
            addTornPieces(p.br, p.tgt, ev.seed);
        planFragments(p.br, p.tgt, p.fromGrid ? kSmallRef : p.prj, p.st, p.sp, ev.t, ev.seed, p);
    }
    else
    {
        p.br = ev.kind == EV_ASAT ? breakupCollision(p.mT, 20.0, 9000.0, p.sz, ev.seed)
                                  : breakupExplosion(p.mT, p.sz, ev.seed);
        if (p.maxRec > 0)
            addStructuralPieces(p.br, p.tgt, 0, ev.seed);
        planFragments(p.br, p.tgt, kNoRef, p.st, p.st, ev.t, ev.seed, p);
    }
    planSmall(p.br, p.st, ev.t, ev.seed, p);
    cascadeHits(ev, p);
    p.outs = true;
}

bool World::apply(Event ev)
{
    const bool chain = s.blast && ev.origin == ORIGIN_USER && ev.pad != kEvBlast &&
                       (ev.kind == EV_COLLISION || ev.kind == EV_EXPLOSION || ev.kind == EV_ASAT);
    if (!chain)
        return applyOne(ev);
    std::vector<uint32_t> slots;
    if (!applyOne(ev, &slots))
        return false;
    blastChain(events.size() - 1, slots);
    return true;
}

bool World::applyOne(Event ev, std::vector<uint32_t> *slots)
{
    const double qa = profClock();
    struct ProfAdd
    {
        double &acc;
        double q;
        ~ProfAdd() { acc += profClock() - q; }
    } profAddAll{profAllApply, qa};
    const uint32_t idx = (uint32_t)events.size();
    const uint64_t added0 = recAdded;
    // Occupancy: live pieces (and the dead ones not yet released) over the capacity.
    const double fill = (double)(pool.size() - poolFree.size()) / std::max<double>(s.poolCapacity, 1.0);
    // Large-piece records: up to maxRecordsPerEvent, fewer as the pool fills (beyond: each stands for several).
    const int maxRec = fill >= 1.0 ? 0
                                   : std::clamp((int)std::ceil(s.maxRecordsPerEvent * (1.0 - fill)), 1,
                                                std::max(s.maxRecordsPerEvent, 1));
    auto setWhere = [&](const State &st) {
        for (int k = 0; k < 3; ++k)
        {
            ev.pos[k] = (float)st.r[k];
            ev.vel[k] = (float)st.v[k];
        }
    };
    // A breakup's prep: made ahead (applyBatch) if its inputs are still these, else here.
    ApplyPrep local;
    ApplyPrep *prep = nullptr;
    if (ev.kind == EV_COLLISION || ev.kind == EV_EXPLOSION || ev.kind == EV_ASAT)
    {
        // Prepared ahead with this budget and nothing of its objects touched since: its inputs are those, as read then.
        const bool untouched = preAhead && preAhead->epoch != 0 && preAhead->maxRec == maxRec &&
                               !touchedSince(ev.a, preAhead->epoch) &&
                               !(ev.kind == EV_COLLISION && touchedSince(ev.b, preAhead->epoch));
        if (untouched && !preAhead->ok)
            return false;
        if (untouched && preAhead->outs)
        {
            prep = preAhead;
            ++prepHits;
        }
        else if (!prepInputs(ev, maxRec, local))
            return false;
        else if (preAhead && preAhead->outs && sameApplyInputs(*preAhead, local))
        {
            prep = preAhead;
            ++prepHits;
        }
        else
        {
            const double q0 = profClock();
            prepOutputs(ev, local);
            profFrag += profClock() - q0;
            prep = &local;
            ++prepMisses;
        }
    }
    if (prep)
    {
        ev.t = prep->t;
        if (ev.pad == kEvCross)
            ev.sampleDt = (float)prep->trim;
        // (its mates as they are now: one touched since the preparation is flown at again)
        if (prep == preAhead && prep->br.catastrophic && ev.origin != ORIGIN_USER)
        {
            bool touched = false;
            for (uint32_t r : {prep->tgt, prep->prj})
                if (!(r & kPoolBit) && r < roster.size() && roster[r].formation)
                    for (uint32_t m = r - roster[r].clusterSlot, k = 0; k < roster[r].clusterSize && m + k < roster.size(); ++k)
                        touched |= touchedSince(m + k, prep->epoch);
            if (touched)
                cascadeHits(ev, *prep);
        }
    }
    switch (ev.kind)
    {
    case EV_KILL:
        if (!alive(ev.a, ev.t) || dead(ev.a, ev.t))
            return false;
        killRoster(ev.a, ev.t, idx);
        break;
    case EV_BUMP:
        // a: the dead member on its way out; b: its neighbour, disabled when the seed said so (catastrophic) and pushed by
        // up to 0.3 m/s along the track.
        if (!alive(ev.b, ev.t) || dead(ev.b, ev.t))
            return false;
        setWhere(stateOf(ev.b, ev.t));
        if (ev.catastrophic)
            killRoster(ev.b, ev.t, idx, 0.6 * (hash01(ev.seed, 5, 83) - 0.5));
        break;
    case EV_COLLISION:
    {
        ApplyPrep &p = *prep;
        const bool fromGrid = p.fromGrid;
        const uint32_t tgt = p.tgt, prj = p.prj;
        const BreakupResult &br = p.br;
        // A hit that changes nothing visible is not an event: a cratering hit that leaves no large piece, by a
        // projectile that survives it (a small fragment, a representative record), on a target it does not kill
        // (millions of these once the debris abounds; recording them would only grow the log).
        // (a player breakup's debris: a hit radiator has lost its coolant, a hit body its electronics; an array half the time)
        const double killP = ev.pad == kEvBlast && !(tgt & kPoolBit) && struckPart(tgt, ev.seed) != 0 ? 1.0 : 0.5;
        const bool kills = !br.catastrophic && !(tgt & kPoolBit) && !dead(tgt, ev.t) && hash01(ev.seed, 7, 41) < killP;
        if (!br.catastrophic && br.fragments.empty() && !kills)
        {
            const bool prjSurvives = fromGrid || ((prj & kPoolBit) && pool[prj & ~kPoolBit].weight > 1.5f);
            if (prjSurvives)
                return false;
        }
        ev.vRel = (float)p.v;
        ev.nReal = (float)br.nReal;
        ev.catastrophic = br.catastrophic ? 1 : 0;
        ev.dustKg = (float)(s.dustShare * br.massKg * (br.catastrophic || ev.pad == kEvBlast ? 1.0 : 0.3));
        // (2026-11-03) The breakup's place, and the velocity its dust cloud (and the tracker's Watch, the bands) carries:
        // the pair's centre of mass for a catastrophic pair collision (the debris' mean, planFragments / planSmall); it
        // was the target's, so the cloud stayed with the target's formation after a head-on hit.
        if (br.catastrophic && !fromGrid && (p.mT + p.mP) > 0.0)
            setWhere({p.st.r, (p.mT * p.st.v + p.mP * p.sp.v) / (p.mT + p.mP)});
        else
            setWhere(p.st);
        {
            const double q1 = profClock();
            commitFragments(p, idx, slots);
            commitSmall(p, ev.seed, ev);
            profSmall += profClock() - q1;
        }
        // The push along the track (of the target): the small fragment's momentum, coming at the angle its speed says
        // (as fast as the target itself, so -v^2 / 2V of its speed is along the track), or the two bodies' own.
        const double vt = std::max(glm::length(p.st.v), 1.0);
        const double push = fromGrid ? -(p.mP / p.mT) * p.v * p.v / (2.0 * vt)
                                     : p.mP / (p.mT + p.mP) * glm::dot(p.sp.v - p.st.v, p.st.v) / vt;
        // Two satellites that do not break each other up (under ~280 m/s: neighbouring planes) both stay whole, each
        // disabled or not.
        if (!fromGrid && (br.catastrophic || (prj & kPoolBit)))
            endObject(*this, prj, ev.t, true);
        else if (!fromGrid && hash01(ev.seed, 7, 42) < 0.5)
            killRoster(prj, ev.t, idx, -push * p.mT / std::max(p.mP, 1e-3));
        if (br.catastrophic)
            endObject(*this, tgt, ev.t, true);
        else if (kills)
            killRoster(tgt, ev.t, idx, push); // damaged: the target dies and tumbles (its fragments came off it)
        break;
    }
    case EV_EXPLOSION:
    case EV_ASAT:
    {
        ApplyPrep &p = *prep;
        const BreakupResult &br = p.br;
        ev.vRel = ev.kind == EV_ASAT ? 9000.0f : 0.0f;
        ev.nReal = (float)br.nReal;
        ev.catastrophic = br.catastrophic ? 1 : 0;
        ev.dustKg = (float)(s.dustShare * br.massKg);
        setWhere(p.st);
        {
            const double q1 = profClock();
            commitFragments(p, idx, slots);
            commitSmall(p, ev.seed, ev);
            profSmall += profClock() - q1;
        }
        endObject(*this, ev.a, ev.t, false);
        break;
    }
    default:
        return false;
    }
    ev.nRec = (uint32_t)(recAdded - added0);
    events.push_back(ev);
    if (inStep && prep && ev.origin == ORIGIN_ENGINE)
    {
        // What follows in the clusters, each at its own time (drainChain). (A step's last second takes what would land after.)
        if (!prep->mates.empty())
            ++clusterStats.cascades;
        for (const ApplyPrep::Mate &m : prep->mates)
        {
            Chain c;
            c.t = std::max(std::min(m.t, chainEnd - 1e-3), ev.t);
            c.a = m.ref;
            c.src = idx;
            c.seed = (uint32_t)mix64(((uint64_t)ev.seed << 32) ^ (uint64_t)m.ref ^ 0xC4A1Full);
            c.v = m.v;
            c.m = m.m;
            c.dv = m.dv;
            // (a mate of the projectile's cluster, or of one broken up in it, is where that cluster was moved to)
            const uint32_t side = ev.b != kSmallRef ? ev.b : ev.a;
            const bool ofB = !(side & kPoolBit) && side < roster.size() &&
                             side - roster[side].clusterSlot == m.ref - roster[m.ref].clusterSlot;
            c.trim = ofB ? prep->trim : 0.0;
            pushChain(c);
        }
        if (ev.pad == kEvCross)
        {
            ++clusterStats.crossings;
            std::vector<Direct> more;
            directPairs(ev.a, ev.b, ev.t, prep->trim, more);
            for (const Direct &q : more)
            {
                Chain c;
                c.t = std::max(std::min(q.t, chainEnd - 1e-3), ev.t);
                c.a = q.a;
                c.b = q.b;
                c.src = idx;
                c.seed = (uint32_t)mix64(((uint64_t)q.a << 32) ^ (uint64_t)q.b ^ (uint64_t)ev.seed);
                c.trim = prep->trim;
                pushChain(c);
            }
        }
    }
    return true;
}

// ── A player breakup's debris against its neighbours (2026-12-29, issue_20261221_194700) ───────────────────────────
// The engine samples encounters once per 6 h, so the minutes in which a fresh cloud crosses the satellites around it were
// never tested; a formation got a flat damageCluster share whatever the distance, and nothing outside it was touched.
// For a breakup the PLAYER causes the fresh debris is flown against every satellite within blastReachM:
//  - the small fragments (blastLcMin .. LcRecord) as a density: kBlastShells shells of one size and speed each (the
//    breakup model's own draws), expanding evenly from the breakup. A satellite meets shell k where
//    |d + w t| = u_k t (d, w: its place and velocity relative to the debris' centre), at a distance rho, and takes
//    n_k A / (4 pi rho^2) x |v_rel| / |v_rel . r| hits of it: 1 / r^2 for a satellite flying along, whatever the speeds.
//    The number is drawn from the Poisson law of the sum, each hit's shell (so its second, size and speed) by its share;
//  - the large pieces (records) singly: the closest approach of each one's own path.
// Each hit is an event of its own at the whole second it lands (the dead words are whole seconds): the struck part (by
// surface) is torn off as pieces, the satellite is disabled or not, a hit on the body can burst it - and a satellite
// that breaks up throws its own debris at the same neighbours, in time order. All a pure function of the breakup's seed
// and the world, applied inside its apply(): a replay or a rollback makes the same events, and only origin USER events
// come here, so the shipped history (and its hash) is untouched.
static constexpr int kBlastShells = 192;

// The part of a satellite a blast hit strikes, by its surface (0 array, 1 radiator, 2 the rest).
int World::struckPart(uint32_t ref, uint32_t seed) const { return kindOf(ref, hash01(seed, 1, 81)); }

// The struck section comes off: one to three metre-size pieces of it, slow (it tears, it is not blasted), and its shards.
void World::addTornPieces(BreakupResult &br, uint32_t ref, uint32_t seed) const
{
    if (ref == kNoRef || ref == kSmallRef || (ref & kPoolBit))
        return;
    const TypeInfo &ty = types[roster[ref].type];
    const int kind = struckPart(ref, seed);
    auto piece = [&](double Lc, double dvm, double weight, uint64_t k) {
        Fragment f;
        f.Lc = Lc;
        f.areaM2 = 0.556945 * std::pow(Lc, 2.0047077);
        f.massKg = f.areaM2 / 0.15; // (addStructuralPieces')
        const double z = 2.0 * hash01(seed, k, 82) - 1.0, ph = kTwoPi * hash01(seed, k, 83);
        const double rxy = std::sqrt(std::max(0.0, 1.0 - z * z));
        f.dv = dvm * glm::dvec3(rxy * std::cos(ph), rxy * std::sin(ph), z);
        f.kind = kind;
        f.weight = weight;
        br.massKg += f.massKg * weight;
        return f;
    };
    const double big = std::min(0.08 * ty.sizeM, 5.0);
    if (big > s.LcRecord)
    {
        const int n = 1 + (int)(3.0 * hash01(seed, 2, 81));
        for (int k = 0; k < n; ++k)
            br.fragments.push_back(piece(s.LcRecord + (big - s.LcRecord) * hash01(seed, 10 + k, 84),
                                         2.0 + 13.0 * hash01(seed, 10 + k, 85), 1.0, 10 + k));
    }
    const double nShards = 20.0 + 40.0 * hash01(seed, 3, 81);
    for (int k = 0; k < 4; ++k)
        br.small.push_back(piece(0.1 + 0.2 * hash01(seed, 20 + k, 84), 10.0 + 50.0 * hash01(seed, 20 + k, 85), nShards / 4.0, 20 + k));
    br.nReal += nShards + (double)br.fragments.size();
}

// The satellites within blastReachM of a place at t, by index.
std::vector<uint32_t> World::blastNear(const State &c, double t, uint32_t except) const
{
    const int32_t sec = secOf(t);
    const double R0 = glm::length(c.r), reach = s.blastReachM;
    std::vector<uint32_t> out;
    std::mutex mx;
    parallelChunks(roster.size(), [&](size_t a, size_t b) {
        std::vector<uint32_t> mine;
        const RosterObj *lastC = nullptr; // the formation whose centre was looked at last, and whether it is in reach
        bool lastIn = false;
        for (size_t i = a; i < b; ++i)
        {
            const RosterObj &o = roster[i];
            // (its shell first, then its plane: most of the roster goes without a position)
            const double slack = reach + (o.formation ? 10000.0 : 0.0);
            if (std::abs((double)o.R - R0) > slack || sec >= rosterEnd[i] || (uint32_t)i == except ||
                !rosterPresent((uint32_t)i, sec))
                continue;
            if (o.formation)
            {
                // (its members share the centre's orbit: one position for all of them, most of the roster)
                if (!lastC || lastC->u0 != o.u0 || lastC->raan != o.raan || lastC->incl != o.incl || lastC->R != o.R)
                {
                    SatOrbitElems e = rosterOrbitElems(o, s.raanAnchorT);
                    e.formation = false;
                    lastIn = glm::length(satOrbitStateAt(e, t).posEci - c.r) <= slack;
                    lastC = &o;
                }
                if (!lastIn)
                    continue;
            }
            else if (!o.sso)
            {
                const double si = std::sin((double)o.incl);
                const glm::dvec3 h(si * std::sin((double)o.raan), -si * std::cos((double)o.raan), std::cos((double)o.incl));
                if (std::abs(glm::dot(h, c.r)) > slack)
                    continue;
            }
            if (glm::length(stateOf((uint32_t)i, t).r - c.r) <= reach)
                mine.push_back((uint32_t)i);
        }
        if (!mine.empty())
        {
            std::lock_guard<std::mutex> lk(mx);
            out.insert(out.end(), mine.begin(), mine.end());
        }
    });
    std::sort(out.begin(), out.end()); // (whatever the threads' order)
    return out;
}

// Breakup evIdx's debris (its large pieces in `slots`) against nearRefs until tEnd: the hits appended to `out`. Returns
// the mean number of small-fragment hits.
double World::blastHits(size_t evIdx, const std::vector<uint32_t> &slots, const std::vector<uint32_t> &nearRefs,
                        double tEnd, std::vector<BlastHit> &out) const
{
    const Event ev = events[evIdx];
    const bool collision = ev.kind != EV_EXPLOSION;
    if (collision && !ev.catastrophic)
        return 0.0;
    // The debris' centres: the breakup, or a collision's two bodies, each side's fragments on its own way (a share of
    // 1 - 0.68 drawn to the centre of mass: planFragments) with its share of the mass.
    struct Centre
    {
        State c;
        double n;
    };
    const State ce{{ev.pos[0], ev.pos[1], ev.pos[2]}, {ev.vel[0], ev.vel[1], ev.vel[2]}};
    const double b = collision ? 1.71 : 1.6;
    const double massT = massOf(*this, ev.a);
    const bool pair = ev.kind == EV_COLLISION && ev.b != kSmallRef && ev.b != kNoRef;
    const double M = massT + (pair ? massOf(*this, ev.b) : ev.kind == EV_ASAT ? 20.0 : (double)ev.mProj);
    const double lo = s.blastLcMin, hi = std::max(s.LcRecord, lo * 1.01);
    double nTot = (collision ? 0.1 * std::pow(M, 0.75) : 6.0 * explosionScale(massT)) * (std::pow(lo, -b) - std::pow(hi, -b));
    struct Shell
    {
        double u, m;
    };
    std::vector<Shell> sh((size_t)kBlastShells);
    const double pa = std::pow(lo, -b), pc = std::pow(hi, -b);
    double mMean = 0.0;
    for (int k = 0; k < kBlastShells; ++k)
    {
        const double q = ((double)k + hash01(ev.seed, (uint64_t)k, 91)) / (double)kBlastShells;
        const Fragment f = makeFragment(std::pow(pa - q * (pa - pc), -1.0 / b), collision, 0.0, ev.seed, 5000ull + (uint64_t)k);
        sh[(size_t)k] = {std::max(glm::length(f.dv), 1e-3), f.massKg};
        mMean += f.massKg / (double)kBlastShells;
    }
    nTot = std::min(nTot, M / std::max(mMean, 1e-9)); // (a piece of a few kg has no thousands of fragments to give)
    std::vector<Centre> centres;
    if (pair)
        for (uint32_t ref : {ev.a, ev.b})
        {
            State st = stateOf(ref, ev.t);
            st.v = ce.v + 0.68 * (st.v - ce.v);
            st.r = ce.r;
            centres.push_back({st, nTot * massOf(*this, ref) / M});
        }
    else
        centres.push_back({ce, nTot});
    std::vector<State> piece(slots.size());
    std::vector<double> pieceR(slots.size());
    for (size_t j = 0; j < slots.size(); ++j)
    {
        piece[j] = stateOf(slots[j] | kPoolBit, ev.t);
        pieceR[j] = pool[slots[j]].radiusM;
    }
    // A hit is at a whole second from the epoch, after the breakup's own.
    auto wholeSec = [&](double t) { return s.epoch + (double)std::max(secOf(t), secOf(ev.t)) + 1.0 + 1e-3; };
    struct Meet
    {
        double lam, t, v, m;
    };
    std::vector<Meet> meet;
    double expected = 0.0;
    for (uint32_t ref : nearRefs)
    {
        if (ref == ev.a || ref == ev.b || !alive(ref, ev.t))
            continue;
        const State st = stateOf(ref, ev.t);
        const TypeInfo &ty = types[roster[ref].type];
        const double A = kPi * ty.radiusM * ty.radiusM;
        meet.clear();
        double lam = 0.0;
        for (const Centre &ct : centres)
        {
            const glm::dvec3 d = st.r - ct.c.r;
            glm::dvec3 w = st.v - ct.c.v;
            const double dd = glm::dot(d, d);
            // A satellite flying along (a formation mate, its shell's next ones: relative speed ~ n x distance) is turned
            // by the orbit as the debris is: at rest, for these minutes. On a straight line of its own the slow shells
            // never caught it (-11 / -25 / -39 % at 8 / 16 / 32 km); at rest the share is the Clohessy-Wiltshire flux's
            // (0.99 / 0.95 / 0.81 of 1 / r^2 there against 0.99 / 0.92 / 0.76, the rest being later than blastDurS).
            if (glm::dot(w, w) < 9.0 * kGM / (glm::length(st.r) * glm::dot(st.r, st.r)) * dd)
                w = glm::dvec3(0.0);
            const double dw = glm::dot(d, w), ww = glm::dot(w, w);
            for (const Shell &k : sh)
            {
                // |d + w t|^2 = u^2 t^2: once for a satellite slower than the shell, twice or never for a faster one.
                const double qa = k.u * k.u - ww, disc = dw * dw + qa * dd;
                if (disc < 0.0)
                    continue;
                const double sq = std::sqrt(disc);
                const double roots[2] = {std::abs(qa) > 1e-9 ? (dw + sq) / qa : -1.0, std::abs(qa) > 1e-9 ? (dw - sq) / qa : -1.0};
                for (double t : roots)
                {
                    if (!(t > 0.0) || ev.t + t > tEnd)
                        continue;
                    const glm::dvec3 at = d + w * t;
                    const double rho2 = std::max(glm::dot(at, at), A / kPi);
                    const glm::dvec3 rh = at / std::sqrt(rho2);
                    const glm::dvec3 vr = k.u * rh - w;
                    const double v = glm::length(vr);
                    const double slant = std::min(v / std::max(std::abs(glm::dot(vr, rh)), 1e-6), 20.0);
                    const double l = ct.n / (double)kBlastShells * std::min(A / (4.0 * kPi * rho2), 1.0) * slant;
                    lam += l;
                    meet.push_back({l, t, v, k.m});
                }
            }
        }
        expected += lam;
        // Poisson(lam): the arrivals of a unit-rate process before lam, each one's place in the sum its shell.
        const uint64_t hs = mix64(((uint64_t)ev.seed << 32) ^ (uint64_t)ref ^ 0xB1A57ull);
        double acc = 0.0, run = 0.0;
        size_t q = 0;
        for (uint32_t k = 0; k < 64 && !meet.empty(); ++k)
        {
            acc += -std::log(std::max(1.0 - hash01(hs, k, 92), 1e-300));
            if (acc >= lam)
                break;
            while (q + 1 < meet.size() && run + meet[q].lam < acc)
                run += meet[q++].lam;
            BlastHit h;
            h.t = wholeSec(ev.t + meet[q].t);
            h.ref = ref;
            h.src = (uint32_t)evIdx;
            h.seed = (uint32_t)mix64(hs + k + 1);
            h.v = (float)meet[q].v;
            h.m = (float)meet[q].m;
            out.push_back(h);
        }
        for (size_t j = 0; j < piece.size(); ++j)
        {
            const glm::dvec3 d = piece[j].r - st.r, w = piece[j].v - st.v;
            const double ww = glm::dot(w, w);
            const double t = ww > 1e-9 ? -glm::dot(d, w) / ww : -1.0;
            if (!(t > 0.0) || ev.t + t > tEnd || glm::length(d + w * t) > ty.radiusM + pieceR[j])
                continue;
            BlastHit h;
            h.t = wholeSec(ev.t + t);
            h.ref = ref;
            h.prj = slots[j] | kPoolBit;
            h.src = (uint32_t)evIdx;
            h.seed = (uint32_t)mix64(hs + 100 + j);
            h.v = (float)std::sqrt(ww);
            h.m = pool[slots[j]].massKg;
            out.push_back(h);
        }
    }
    return expected;
}

void World::blastChain(size_t evIdx, const std::vector<uint32_t> &slots0)
{
    const double q0 = profClock();
    blastStats = {};
    const Event root = events[evIdx];
    const double tEnd = root.t + s.blastDurS;
    const std::vector<uint32_t> nearRefs =
        blastNear({{root.pos[0], root.pos[1], root.pos[2]}, {root.vel[0], root.vel[1], root.vel[2]}}, root.t, root.a);
    blastStats.inReach = (uint32_t)nearRefs.size();
    std::vector<BlastHit> heap; // a min-heap by time: a burst satellite's own hits come after it
    auto spawn = [&](size_t i, const std::vector<uint32_t> &sl) {
        std::vector<BlastHit> h;
        const double ex = blastHits(i, sl, nearRefs, tEnd, h);
        for (const BlastHit &x : h)
        {
            heap.push_back(x);
            std::push_heap(heap.begin(), heap.end(), std::greater<>());
        }
        return ex;
    };
    blastStats.expected = spawn(evIdx, slots0);
    std::vector<uint32_t> slots;
    while (!heap.empty() && (int)blastStats.hits < s.blastMaxEvents)
    {
        std::pop_heap(heap.begin(), heap.end(), std::greater<>());
        const BlastHit h = heap.back();
        heap.pop_back();
        if (!alive(h.ref, h.t))
            continue; // broken up before this one got there
        Event ev;
        ev.t = h.t;
        ev.origin = ORIGIN_USER;
        ev.pad = kEvBlast;
        ev.seed = h.seed;
        ev.a = h.ref;
        const bool wasDead = dead(h.ref, h.t);
        const double mT = massOf(*this, h.ref);
        const bool shatters = 0.5 * (double)h.m * (double)h.v * (double)h.v / std::max(mT, 1e-3) >= 40000.0;
        if (!shatters && struckPart(h.ref, h.seed) == 2 && hash01(h.seed, 4, 81) < s.blastBurstP)
            ev.kind = EV_EXPLOSION;
        else
        {
            ev.kind = EV_COLLISION;
            ev.b = h.prj;
            if (h.prj == kSmallRef)
            {
                ev.vRel = h.v;
                ev.mProj = h.m;
                ev.sampleDt = (float)(events.size() - (size_t)h.src);
            }
        }
        slots.clear();
        if (!applyOne(ev, &slots))
            continue;
        ++blastStats.hits;
        const size_t i = events.size() - 1;
        const bool broke = !alive(h.ref, h.t);
        blastStats.burst += broke ? 1u : 0u;
        blastStats.killed += !broke && !wasDead && dead(h.ref, h.t) ? 1u : 0u;
        if (broke)
            spawn(i, slots);
    }
    blastStats.ms = (profClock() - q0) * 1000.0;
}

// A step's events applied in order, their breakups prepared ahead in parallel (2026-10-28): each event takes its
// prepared outputs only if the inputs it reads when its turn comes are bitwise the ones they were made from (an earlier
// event of the batch ended, killed or replaced one of its objects, or the pool's fill moved its record budget: it makes
// them again itself). Same history as applying them one by one.
void World::applyBatch(const Event *evs, size_t n)
{
    constexpr size_t kParMin = 48;
    if (n < kParMin || !parallelApply)
    {
        for (size_t k = 0; k < n; ++k)
        {
            if (inStep)
                drainChain(evs[k].t);
            apply(evs[k]);
        }
        return;
    }
    ensureLifeTable();
    auto curMaxRec = [&] {
        const double fill = (double)(pool.size() - poolFree.size()) / std::max<double>(s.poolCapacity, 1.0);
        return fill >= 1.0 ? 0
                           : std::clamp((int)std::ceil(s.maxRecordsPerEvent * (1.0 - fill)), 1,
                                        std::max(s.maxRecordsPerEvent, 1));
    };
    std::vector<ApplyPrep> preps(n);
    int prepMax = -1;
    // Prepared in pieces: the pool's fill moves the record budget as the records come in, and an event prepared with
    // another budget would be prepared again (serially) at its turn. A piece ends where the budget changes.
    auto prepFrom = [&](size_t k0) {
        prepMax = curMaxRec();
        const uint32_t ep = ++touchEpoch; // commits from here on mark what they touch with this epoch
        const size_t k1 = std::min(n, k0 + std::max<size_t>(256, (n - k0) / 2));
        const double q0 = profClock();
        parallelChunks(k1 - k0, [&](size_t a, size_t b) {
            for (size_t k = k0 + a; k < k0 + b; ++k)
            {
                if (prepInputs(evs[k], prepMax, preps[k]))
                    prepOutputs(evs[k], preps[k]);
                preps[k].epoch = ep;
            }
        }, 1);
        profPrep += profClock() - q0;
        return k1;
    };
    size_t prepped = 0;
    deferDeposits = deferInBatch;
    for (size_t k = 0; k < n; ++k)
    {
        if (prepAhead && (k >= prepped || curMaxRec() != prepMax))
        {
            for (size_t q = k; q < prepped; ++q)
                preps[q] = ApplyPrep{};
            prepped = prepFrom(k);
        }
        if (inStep)
            drainChain(evs[k].t); // (what earlier breakups of the step do to their clusters by then)
        preAhead = &preps[k];
        apply(evs[k]);
        preAhead = nullptr;
        preps[k] = ApplyPrep{}; // (freed as we go)
    }
    deferDeposits = false;
    flushDeposits();
}

// ══ Clusters (2026-12-30, issue_20261229_212049) ══════════════════════════════════════════════════════════════════════
// How the Starmind clusters come apart. docs/subsystems/kessler.md "Clusters": the rules, their sources and measurements.
//  1. A dead member leaves its slot by its own orbit (RosterLaw): the error of its orbit, the push of what hit it, drag.
//  2. A breakup's fragments are flown at the mates of the clusters it happens in (cascadeHits), each hit at its own second;
//     a mate the hit breaks up throws its own.
//  3. Two clusters whose planes cross meet where their orbits do (crossing), when both are there; every pair of their
//     members that touches is a collision (directPairs).
//  4. The survivors' operator closes ranks once, and spreads the cluster once where the debris has grown (clusterOps).
static double wrapPi(double x) { return x - kTwoPi * std::floor(x / kTwoPi + 0.5); }

static glm::dvec3 orbitNormal(double raan, double incl)
{
    const double si = std::sin(incl);
    return {si * std::sin(raan), -si * std::cos(raan), std::cos(incl)};
}

SatOrbitElems World::elemsAt(uint32_t ref, double t) const
{
    SatOrbitElems e = rosterOrbitElems(roster[ref], s.raanAnchorT);
    applyRosterLaw(e, law[ref], rosterDead[ref], t - s.epoch);
    return e;
}

State World::stateTrim(uint32_t ref, double t, double trim) const
{
    if ((ref & kPoolBit) || trim == 0.0)
        return stateOf(ref, t);
    SatOrbitElems e = elemsAt(ref, t);
    e.u0 += kTwoPi * trim;
    const SatOrbitState st = satOrbitStateAt(e, t);
    return {st.posEci, st.velEci};
}

void World::buildPlanes()
{
    planes.clear();
    planeOf.assign(roster.size(), 0xFFFFu);
    for (uint32_t i = 0; i < (uint32_t)roster.size(); ++i)
    {
        const RosterObj &o = roster[i];
        if (!o.formation || o.clusterSize < 2)
            continue;
        // (a plane's clusters follow each other in the roster: one mean motion, their nodes within the jitter)
        if (planes.empty() || planes.back().i1 != i || planes.back().n != (double)o.n || planes.back().sso != o.sso ||
            std::abs(wrapPi(planes.back().raan - (double)o.raan)) > 0.01)
        {
            if (planes.size() >= 0xFFFEu)
                break;
            Plane p;
            p.i0 = i;
            p.raan = o.raan;
            p.incl = o.incl;
            p.R = o.R;
            p.n = o.n;
            p.sso = o.sso;
            planes.push_back(p);
        }
        Plane &p = planes.back();
        p.i1 = i + 1;
        if (o.clusterSlot == 0)
            p.byPhase.push_back({(float)wrap2Pi((double)o.u0), i});
        planeOf[i] = (uint16_t)(planes.size() - 1);
    }
    for (Plane &p : planes)
        std::sort(p.byPhase.begin(), p.byPhase.end());
    for (double &b : crossBound)
        b = 0.0;
    for (const Plane &a : planes)
    {
        const glm::dvec3 ha = orbitNormal(a.raan, a.incl);
        for (const Plane &b : planes)
        {
            const double c = glm::dot(ha, orbitNormal(b.raan, b.incl));
            if (c > kCrossMinCos)
                continue;
            double &x = crossBound[(a.sso ? 1 : 0) + (b.sso ? 1 : 0)];
            x = std::max(x, 1.1 / std::max(std::sqrt(0.5 * (1.0 + c)), kCrossMinHalf));
        }
    }
}

bool World::crossPair(uint32_t a, uint32_t b) const
{
    if (((a | b) & kPoolBit) || a >= planeOf.size() || b >= planeOf.size() || planeOf[a] == 0xFFFFu || planeOf[b] == 0xFFFFu ||
        planeOf[a] == planeOf[b])
        return false;
    const RosterObj &x = roster[a], &y = roster[b];
    if (x.sso != y.sso)
        return true;
    // (both precess with the Sun or neither does: the angle between their planes stays)
    return glm::dot(orbitNormal(x.raan, x.incl), orbitNormal(y.raan, y.incl)) < kCrossMinCos;
}

// The two places where two orbits' planes cross: each orbit's argument of latitude and radius there.
struct NodeGeom
{
    double argA[2], argB[2], dR[2]; // dR: b's radius less a's
    double cosHalf;                 // of half the angle between their ways
};
bool World::nodeGeom(uint32_t a, uint32_t b, double t, NodeGeom &g) const
{
    const SatOrbitElems ea = elemsAt(a, t), eb = elemsAt(b, t);
    auto node = [&](const SatOrbitElems &e) {
        return e.sso ? e.raan + satphot::kSSOPrecRate * (t - e.raanAnchorT) : e.raan;
    };
    const double Oa = node(ea), Ob = node(eb);
    const glm::dvec3 ha = orbitNormal(Oa, ea.incl), hb = orbitNormal(Ob, eb.incl);
    glm::dvec3 L = glm::cross(ha, hb);
    const double sl = glm::length(L);
    if (sl < 1e-4)
        return false;
    L /= sl;
    g.cosHalf = std::max(std::sqrt(std::max(0.5 * (1.0 + glm::dot(ha, hb)), 0.0)), kCrossMinHalf);
    auto arg = [&](double O, const glm::dvec3 &h) {
        const glm::dvec3 N(std::cos(O), std::sin(O), 0.0);
        return std::atan2(glm::dot(L, glm::cross(h, N)), glm::dot(L, N));
    };
    const double ua = arg(Oa, ha), ub = arg(Ob, hb);
    auto radius = [](const SatOrbitElems &e, double u) { return e.rSatM + e.formP * std::cos(u) - e.formQ * std::sin(u); };
    for (int k = 0; k < 2; ++k)
    {
        g.argA[k] = ua + k * kPi;
        g.argB[k] = ub + k * kPi;
        g.dR[k] = radius(eb, g.argB[k]) - radius(ea, g.argA[k]);
    }
    return true;
}

bool World::refineCrossing(uint32_t a, uint32_t b, double &t, double &trim, State &sa, State &sb) const
{
    for (int it = 0; it < 12; ++it)
    {
        sa = stateOf(a, t);
        sb = stateTrim(b, t, trim);
        const glm::dvec3 d = sb.r - sa.r, rh = glm::normalize(sa.r);
        const double along = glm::dot(d, rh);
        if (glm::length(d - along * rh) < 0.5)
            return true;
        // d + (vb - va) dt + vb ds = 0 across the vertical: the time moves by dt, b ahead on its track by ds seconds.
        const glm::dvec3 c1 = sb.v - sa.v, c2 = sb.v;
        const double det = glm::dot(rh, glm::cross(c1, c2));
        if (std::abs(det) < 1.0)
            return false;
        const double dt = -glm::dot(rh, glm::cross(d, c2)) / det, ds = -glm::dot(rh, glm::cross(c1, d)) / det;
        t += dt;
        trim = (double)(float)(trim + ds * (double)roster[b].n / kTwoPi);
    }
    return glm::length(sb.r - sa.r) < 60.0;
}

bool World::crossing(uint32_t a, uint32_t b, double t0, double t1, double &t, double &trim, State &sa, State &sb) const
{
    const double ts = 0.5 * (t0 + t1), margin = std::min(60.0, 0.1 * (t1 - t0));
    NodeGeom g;
    if (!nodeGeom(a, b, ts, g))
        return false;
    const SatOrbitElems ea = elemsAt(a, ts), eb = elemsAt(b, ts);
    const double na = roster[a].n, nb = roster[b].n;
    const double ua = std::fmod(ea.u0 + na * ts, kTwoPi), ub = std::fmod(eb.u0 + nb * ts, kTwoPi);
    // Of the two nodes only where the radii meet, if they do at one.
    const double rr = types[roster[a].type].radiusM + types[roster[b].type].radiusM;
    const bool in0 = std::abs(g.dR[0]) < rr, in1 = std::abs(g.dR[1]) < rr;
    double best = 1e9;
    for (int k = 0; k < 2; ++k)
    {
        if ((in0 || in1) && !(k == 0 ? in0 : in1))
            continue;
        const double d0 = wrapPi(g.argA[k] - ua);
        for (int m = -32; m <= 32; ++m)
        {
            const double dt = (d0 + m * kTwoPi) / na, tt = ts + dt;
            if (tt < t0 + margin || tt > t1 - margin)
                continue;
            const double x = wrapPi(g.argB[k] - ub - nb * dt) / kTwoPi;
            if (std::abs(x) < std::abs(best))
            {
                best = x;
                t = tt;
            }
        }
    }
    if (best > 1.0)
        return false;
    trim = (double)(float)best;
    return refineCrossing(a, b, t, trim, sa, sb) && t > t0 && t < t1;
}

// Every pair of the two clusters a and b belong to that touches as they pass through each other, each at its own time.
void World::directPairs(uint32_t a, uint32_t b, double t, double trim, std::vector<Direct> &out) const
{
    out.clear();
    std::vector<uint32_t> ma, mb;
    matesNear(a, t, s.cascadeReachM, ma);
    matesNear(b, t, s.cascadeReachM, mb);
    ma.push_back(a);
    mb.push_back(b);
    std::vector<State> sb(mb.size());
    for (size_t j = 0; j < mb.size(); ++j)
        sb[j] = stateTrim(mb[j], t, trim);
    for (uint32_t i : ma)
    {
        const State si = stateOf(i, t);
        for (size_t j = 0; j < mb.size(); ++j)
        {
            if (i == a && mb[j] == b)
                continue;
            const glm::dvec3 d = sb[j].r - si.r, w = sb[j].v - si.v;
            const double ww = std::max(glm::dot(w, w), 1e-6), dt = -glm::dot(d, w) / ww;
            if (std::abs(dt) > 60.0)
                continue;
            if (glm::length(d + w * dt) < types[roster[i].type].radiusM + types[roster[mb[j]].type].radiusM)
                out.push_back({i, mb[j], t + dt});
        }
    }
    std::sort(out.begin(), out.end(), [](const Direct &x, const Direct &y) {
        return x.t != y.t ? x.t < y.t : (x.a != y.a ? x.a < y.a : x.b < y.b);
    });
}

Event World::keyOf(const Event &e) const
{
    if (e.origin != ORIGIN_ENGINE || e.pad != kEvCross)
        return e;
    const double t0 = stepStart(e.t);
    Event k = engineEventOf(t0, t0 + s.stepS, (uint64_t)stepIndex(t0), e.a, e.b);
    return k;
}

void World::matesNear(uint32_t ref, double t, double reachM, std::vector<uint32_t> &out) const
{
    out.clear();
    if ((ref & kPoolBit) || ref >= roster.size())
        return;
    const RosterObj &o = roster[ref];
    if (!o.formation || o.clusterSize < 2)
        return;
    const uint32_t first = ref - o.clusterSlot;
    const glm::dvec3 c = stateOf(ref, t).r;
    for (uint32_t m = first; m < first + o.clusterSize && m < (uint32_t)roster.size(); ++m)
        if (m != ref && alive(m, t) && rosterPresent(m, secOf(t)) && glm::length(stateOf(m, t).r - c) < reachM)
            out.push_back(m);
}

// ── A breakup's fragments against the mates of the clusters it happens in ────────────────────────────────────────────
// The breakup model's fragments of 1 cm (the lethal limit) to 1 m as kCascadeShells shells of one speed each, holding equal
// numbers; each side's share of them flies on its parent's way less (1 - beta) of the way to the centre of mass, beta the
// law of planFragments (kCascadeBeta nodes). The mean number of hits on a mate is blastHits' (a shell expanding past a
// moving satellite); the number drawn is Poisson's. A mate that is hit is disabled; a single hit over 40 J per gram of it
// breaks it up.
static constexpr int kCascadeShells = 48, kCascadeBeta = 8, kCascadeDraws = 6144;
struct CascadeTable
{
    double nPerMass = 0.0;            // fragments a kg^0.75 of broken-up mass gives (an explosion: per scale)
    double mMean = 0.0;
    double u[kCascadeShells] = {};
    std::vector<float> m;             // the fragments' masses, by speed
    // Of shell k, the fragments of at least `kg`: how many (of kCascadeDraws / kCascadeShells).
    int heavier(int k, double kg) const
    {
        constexpr int per = kCascadeDraws / kCascadeShells;
        const auto a = m.begin() + k * per, b = a + per;
        return kg > (double)*(b - 1) ? 0 : (int)(b - std::lower_bound(a, b, (float)kg));
    }
    explicit CascadeTable(bool collision)
    {
        const double b = collision ? 1.71 : 1.6, lo = 0.01, hi = 1.0;
        const double pa = std::pow(lo, -b), pc = std::pow(hi, -b);
        nPerMass = (collision ? 0.1 : 6.0) * (pa - pc);
        std::vector<std::pair<double, float>> f((size_t)kCascadeDraws);
        for (int k = 0; k < kCascadeDraws; ++k)
        {
            const double q = ((double)k + 0.5) / kCascadeDraws;
            const Fragment x = makeFragment(std::pow(pa - q * (pa - pc), -1.0 / b), collision, 0.0, 0xCA5CADEull, (uint64_t)k);
            f[(size_t)k] = {glm::length(x.dv), (float)x.massKg};
            mMean += x.massKg / kCascadeDraws;
        }
        std::sort(f.begin(), f.end());
        constexpr int per = kCascadeDraws / kCascadeShells;
        m.resize(f.size());
        for (int k = 0; k < kCascadeDraws; ++k)
        {
            u[k / per] += f[(size_t)k].first / per;
            m[(size_t)k] = f[(size_t)k].second;
        }
        for (int k = 0; k < kCascadeShells; ++k)
            std::sort(m.begin() + k * per, m.begin() + (k + 1) * per); // (the share of a shell over a mass: heavier)
    }
};
static const CascadeTable &cascadeTable(bool collision)
{
    static const CascadeTable c(true), x(false);
    return collision ? c : x;
}

void World::cascadeHits(const Event &ev, ApplyPrep &p) const
{
    p.mates.clear();
    if (!p.br.catastrophic || ev.origin == ORIGIN_USER)
        return;
    std::vector<uint32_t> mates;
    const bool collision = ev.kind != EV_EXPLOSION;
    const bool pair = ev.kind == EV_COLLISION && !p.fromGrid;
    const CascadeTable &tab = cascadeTable(collision);
    const double M = p.mT + (pair || p.fromGrid ? p.mP : ev.kind == EV_ASAT ? 20.0 : 0.0);
    const double nTot = std::min(tab.nPerMass * (collision ? std::pow(M, 0.75) : explosionScale(p.mT)), M / tab.mMean);
    struct Centre
    {
        glm::dvec3 v;
        double n;
    };
    Centre ct[2 * kCascadeBeta];
    int nc = 0;
    if (pair)
    {
        const glm::dvec3 vCom = (p.mT * p.st.v + p.mP * p.sp.v) / M;
        for (int side = 0; side < 2; ++side)
        {
            const glm::dvec3 v = side ? p.sp.v : p.st.v;
            const double share = nTot * (side ? p.mP : p.mT) / M;
            for (int k = 0; k < kCascadeBeta; ++k)
            {
                const double e0 = (double)(k * k) / (kCascadeBeta * kCascadeBeta),
                             e1 = (double)((k + 1) * (k + 1)) / (kCascadeBeta * kCascadeBeta);
                const double um = 0.5 * (e0 + e1), beta = 1.0 - 0.8 * um * std::sqrt(um);
                ct[nc++] = {v + (1.0 - beta) * (vCom - v), share * (e1 - e0)};
            }
        }
    }
    else
        ct[nc++] = {p.st.v, nTot};
    struct Meet
    {
        double lam, t, v, along;
        int k;
    };
    thread_local std::vector<Meet> meet;
    const double durS = s.cascadeDurS;
    for (int side = 0; side < (pair ? 2 : 1); ++side)
    {
        const uint32_t ref = side ? p.prj : p.tgt;
        const double trim = ref == ev.b || ev.pad == kEvChain ? p.trim : 0.0;
        matesNear(ref, ev.t, s.cascadeReachM, mates);
        const State &so = side ? p.sp : p.st;
        for (uint32_t m : mates)
        {
            if (m == p.tgt || m == p.prj)
                continue;
            const State st = stateTrim(m, ev.t, trim);
            const TypeInfo &ty = types[roster[m].type];
            const double A = kPi * ty.radiusM * ty.radiusM;
            const glm::dvec3 d = st.r - so.r, that = glm::normalize(st.v);
            const double dd = glm::dot(d, d);
            meet.clear();
            double lam = 0.0;
            for (int c = 0; c < nc; ++c)
            {
                glm::dvec3 w = st.v - ct[c].v;
                // (a mate flying along is turned by the orbit as the fragments are: at rest, blastHits)
                if (glm::dot(w, w) < 9.0 * kGM / (glm::length(st.r) * glm::dot(st.r, st.r)) * dd)
                    w = glm::dvec3(0.0);
                const double dw = glm::dot(d, w), ww = glm::dot(w, w);
                for (int k = 0; k < kCascadeShells; ++k)
                {
                    const double u = tab.u[k], qa = u * u - ww, disc = dw * dw + qa * dd;
                    if (disc < 0.0 || std::abs(qa) < 1e-9)
                        continue;
                    const double sq = std::sqrt(disc);
                    for (double t : {(dw + sq) / qa, (dw - sq) / qa})
                    {
                        if (!(t > 0.0) || t > durS)
                            continue;
                        const glm::dvec3 at = d + w * t;
                        const double rho2 = std::max(glm::dot(at, at), A / kPi);
                        const glm::dvec3 rh = at / std::sqrt(rho2), vr = u * rh - w;
                        const double v = glm::length(vr);
                        const double slant = std::min(v / std::max(std::abs(glm::dot(vr, rh)), 1e-6), 50.0);
                        const double l = ct[c].n / kCascadeShells * std::min(A / (4.0 * kPi * rho2), 1.0) * slant;
                        lam += l;
                        meet.push_back({l, t, v, glm::dot(vr, that), k});
                    }
                }
            }
            const uint64_t hs = mix64(((uint64_t)ev.seed << 32) ^ (uint64_t)m ^ 0xCA5C0ull);
            const double mt = types[roster[m].type].massKg;
            ApplyPrep::Mate q;
            double first = 1e30, hard = -1.0, dv = 0.0, acc = 0.0, run = 0.0;
            size_t j = 0;
            constexpr int per = kCascadeDraws / kCascadeShells;
            // The hits that would break it up, in their own right (in line with the other side's stream a mate takes hundreds
            // of hits, more than are drawn one by one).
            double lamS = 0.0;
            for (const Meet &h : meet)
                lamS += h.lam * tab.heavier(h.k, 80000.0 * mt / (h.v * h.v)) / per;
            const bool breaks = lamS > 0.0 && hash01(hs, 0, 94) < 1.0 - std::exp(-lamS);
            if (breaks)
            {
                double pick = hash01(hs, 1, 94) * lamS;
                for (const Meet &h : meet)
                {
                    const int c = tab.heavier(h.k, 80000.0 * mt / (h.v * h.v));
                    if (c == 0)
                        continue;
                    pick -= h.lam * c / per;
                    q.n = 1;
                    first = h.t;
                    q.v = (float)h.v;
                    q.m = std::nextafter(tab.m[(size_t)((h.k + 1) * per - 1 - std::min((int)(hash01(hs, 2, 94) * c), c - 1))], 1e9f);
                    hard = 40000.0 * mt;
                    if (pick < 0.0)
                        break;
                }
            }
            for (uint32_t k = 0; !breaks && k < 64 && !meet.empty(); ++k)
            {
                acc += -std::log(std::max(1.0 - hash01(hs, k, 92), 1e-300));
                if (acc >= lam)
                    break;
                while (j + 1 < meet.size() && run + meet[j].lam < acc)
                    run += meet[j++].lam;
                const Meet &h = meet[j];
                const double mass = tab.m[(size_t)(h.k * per + std::min((int)(hash01(hs, k, 93) * per), per - 1))];
                ++q.n;
                first = std::min(first, h.t);
                dv += mass * h.along / mt;
                if (0.5 * mass * h.v * h.v > hard)
                {
                    hard = 0.5 * mass * h.v * h.v;
                    q.v = (float)h.v;
                    q.m = (float)mass;
                }
            }
            if (q.n == 0 || (dead(m, ev.t) && hard < 40000.0 * mt))
                continue;
            q.ref = m;
            // (at a whole second from the epoch, the dead words' unit, after the breakup's own)
            q.t = s.epoch + (double)secOf(ev.t + first) + 1.0 + 1e-3;
            q.dv = (float)dv;
            p.mates.push_back(q);
        }
    }
}

void World::pushChain(const Chain &c)
{
    chain.push_back(c);
    std::push_heap(chain.begin(), chain.end(), std::greater<>());
}

// ── A dead member's way out of its ring ──────────────────────────────────────────────────────────────────────────────
// It leaves along the track by a few metres to kilometres an orbit. Each mate is once an orbit straight ahead of its slot and
// once straight behind, 2 |dPQ| away: they touch if it is there then (within their radii) and has not yet fallen below the
// ring. Low shells: it is out of reach within hours. High ones: tens of metres an orbit, it rubs along its neighbours.
void World::scheduleContacts(uint32_t ref, double t)
{
    const RosterObj &o = roster[ref];
    if (!o.formation || o.clusterSize < 2 || t < s.epoch)
        return;
    const uint32_t first = ref - o.clusterSlot;
    struct Near
    {
        uint32_t m;
        double dist, u, rr;
    };
    Near mates[64];
    int nm = 0;
    double reachD = 0.0;
    const double sec = t - s.epoch;
    double P0 = o.formP, Q0 = o.formQ;
    rosterRingAt(law[ref], sec, P0, Q0);
    for (uint32_t m = first; m < first + o.clusterSize && m < (uint32_t)roster.size() && nm < 64; ++m)
    {
        if (m == ref || !alive(m, t) || dead(m, t))
            continue;
        double P = roster[m].formP, Q = roster[m].formQ;
        rosterRingAt(law[m], sec, P, Q);
        const double dP = P - P0, dQ = Q - Q0;
        mates[nm] = {m, 2.0 * std::sqrt(dP * dP + dQ * dQ), std::atan2(dP, dQ), types[o.type].radiusM + types[roster[m].type].radiusM};
        reachD = std::max(reachD, mates[nm++].dist);
    }
    if (nm == 0)
        return;
    const double n = o.n, per = kTwoPi / n, dSec = (double)rosterDead[ref];
    const double ut = std::fmod((double)o.u0 + n * t, kTwoPi);
    auto at = [&](double tt) { return rosterDriftAt(law[ref], o.R, n, o.incl, dSec, tt - s.epoch); };
    double s0 = 0.0;
    for (int k = 0; k < 1000 && nm > 0; ++k)
    {
        const double ta = t + k * per;
        const RosterDrift d1 = at(ta + per);
        const double s1 = kTwoPi * o.R * d1.turns;
        const double lo = std::min(std::abs(s0), std::abs(s1)), hi = std::max(std::abs(s0), std::abs(s1));
        for (int q = 0; q < nm; ++q)
        {
            const Near &m = mates[q];
            if (m.dist < lo - m.rr || m.dist > hi + m.rr)
                continue;
            // (its mate straight ahead at u + pi, straight behind at u: the drift's side)
            double du = m.u + (s1 > 0.0 ? kPi : 0.0) - ut;
            du -= kTwoPi * std::floor(du / kTwoPi);
            const double tc = ta + du / n;
            const RosterDrift dc = at(tc);
            const double e = m.dist - std::abs(kTwoPi * o.R * dc.turns);
            if (0.75 * dc.fall * dc.fall + e * e > m.rr * m.rr)
                continue;
            const Contact c{tc, ref, m.m};
            contacts.push_back(c);
            std::push_heap(contacts.begin(), contacts.end(), std::greater<>());
            jContact(J_CON_PUSH, c);
            mates[q--] = mates[--nm];
        }
        if (0.866 * d1.fall > 30.0 || std::abs(s1) > reachD + 60.0 || ta + per > t + 60.0 * 86400.0)
            break;
        s0 = s1;
    }
}

void World::touchContact(const Contact &c)
{
    if (!alive(c.a, c.t) || !alive(c.b, c.t) || dead(c.b, c.t) || !dead(c.a, c.t))
        return;
    const State sa = stateOf(c.a, c.t), sb = stateOf(c.b, c.t);
    if (glm::length(sa.r - sb.r) > 3.0 * types[roster[c.a].type].radiusM + 3.0 * types[roster[c.b].type].radiusM)
        return; // (its mate has been moved since)
    const uint64_t h = mix64(((uint64_t)c.a << 32) ^ c.b ^ 0xB0B0ull);
    // Once its operator is back it steps aside for a dead neighbour as it does for anything tracked.
    if (c.t >= s.epoch + s.stormBlindS && hash01(h, 0, 83) < s.engine.avoidance)
        return;
    Event ev;
    ev.kind = EV_BUMP;
    ev.origin = ORIGIN_ENGINE;
    ev.t = c.t;
    ev.a = c.a;
    ev.b = c.b;
    ev.seed = (uint32_t)h;
    ev.catastrophic = hash01(h, 1, 83) < 0.5 ? 1 : 0;
    ++clusterStats.contacts;
    applyOne(ev);
}

// ── A step's engine events ───────────────────────────────────────────────────────────────────────────────────────────
void World::drainChain(double upTo)
{
    for (;;)
    {
        const bool c = !chain.empty() && chain.front().t <= upTo;
        const bool k = !contacts.empty() && contacts.front().t <= upTo;
        if (!c && !k)
            return;
        if (k && (!c || contacts.front().t < chain.front().t))
        {
            const Contact q = contacts.front();
            std::pop_heap(contacts.begin(), contacts.end(), std::greater<>());
            contacts.pop_back();
            jContact(J_CON_POP, q);
            touchContact(q);
            continue;
        }
        const Chain q = chain.front();
        std::pop_heap(chain.begin(), chain.end(), std::greater<>());
        chain.pop_back();
        Event ev;
        ev.t = q.t;
        ev.kind = EV_COLLISION;
        ev.origin = ORIGIN_ENGINE;
        ev.pad = kEvChain;
        ev.a = q.a;
        ev.b = q.b;
        ev.seed = q.seed;
        if (q.b != kSmallRef)
        {
            ev.sampleDt = (float)q.trim;
            clusterStats.extraPairs += applyOne(ev) ? 1 : 0;
            continue;
        }
        if (!alive(q.a, q.t))
            continue;
        ev.vRel = q.v;
        ev.mProj = q.m;
        ev.sampleDt = (float)(events.size() - (size_t)q.src);
        curTrim = q.trim;
        if (0.5 * (double)q.m * (double)q.v * (double)q.v >= 40000.0 * types[roster[q.a].type].massKg)
            clusterStats.shattered += applyOne(ev) ? 1 : 0;
        else if (!dead(q.a, q.t))
        {
            const State st = stateTrim(q.a, q.t, q.trim);
            for (int x = 0; x < 3; ++x)
            {
                ev.pos[x] = (float)st.r[x];
                ev.vel[x] = (float)st.v[x];
            }
            killRoster(q.a, q.t, (uint32_t)events.size(), q.dv);
            events.push_back(ev);
            ++clusterStats.disabled;
        }
        curTrim = 0.0;
    }
}

void World::stepEvents(std::vector<Event> &evs, double t0, double t1)
{
    // The crossings' places (independent reads of the world as the step found it).
    parallelChunks(evs.size(), [&](size_t a, size_t b) {
        for (size_t k = a; k < b; ++k)
        {
            Event &ev = evs[k];
            if (ev.kind != EV_COLLISION || ev.origin != ORIGIN_ENGINE || !crossPair(ev.a, ev.b))
                continue;
            double t = 0.0, trim = 0.0;
            State sa, sb;
            if (crossing(ev.a, ev.b, t0, t1, t, trim, sa, sb))
            {
                ev.t = t;
                ev.sampleDt = (float)trim;
                ev.pad = kEvCross;
            }
        }
    }, 64);
    std::sort(evs.begin(), evs.end(), [](const Event &x, const Event &y) {
        return x.t != y.t ? x.t < y.t : (x.a != y.a ? x.a < y.a : x.b < y.b);
    });
    chainEnd = t1;
    inStep = true;
    applyBatch(evs.data(), evs.size());
    drainChain(t1);
    inStep = false;
    chain.clear();
}

// ── The operator ─────────────────────────────────────────────────────────────────────────────────────────────────────
// Once a day, from when control is back. Assumptions (no operator has published its rules):
//  - a cluster that lost members closes ranks once: its survivors evenly around the ring again;
//  - a cluster is spread to twice its size, once, when each member can expect spreadHitsPerYear fragment hits a year where it
//    flies: the density grid along its own plane, so by height and inclination. Not while that has dropped below the limit
//    again, and a damaged one only after it has closed ranks;
//  - neither happens at once: each cluster has its own reaction time, operatorReactMinS .. operatorReactMaxS from its index.
// What is remembered between days is the clusters' laws and planeOverS (in checkpoints and snapshots).
void World::stepBegin(double t0)
{
    const int64_t k = stepIndex(t0), perDay = std::max<int64_t>(1, (int64_t)std::llround(86400.0 / s.stepS));
    if (k >= 0 && k % perDay == 0 && t0 >= s.epoch + s.stormBlindS && !planes.empty() && (double)k * s.stepS / kManStepS < 65000.0)
        clusterOps(t0);
}

void World::clusterOps(double t0)
{
    const int32_t sec = secOf(t0);
    const uint32_t step = (uint32_t)std::llround((t0 - s.epoch) / kManStepS);
    const int32_t blind = (int32_t)std::llround(s.stormBlindS), kMoved = (int32_t)std::ceil(kManS / kManStepS);
    std::vector<uint8_t> unsafe(planes.size(), 0);
    if (grid.total() > 0.0)
        parallelChunks(planes.size(), [&](size_t a, size_t b) {
            for (size_t k = a; k < b; ++k)
            {
                const Plane &p = planes[k];
                double r = 0.0;
                for (int q = 0; q < 8; ++q)
                {
                    SatOrbitElems e = rosterOrbitElems(roster[p.i0], s.raanAnchorT);
                    e.formation = false;
                    e.u0 += q * kTwoPi / 8.0;
                    const SatOrbitState st = satOrbitStateAt(e, t0);
                    double v = 0.0, m = 0.0;
                    r += grid.rate(st.posEci, st.velEci, 0.5, v, m) / 8.0;
                }
                const double rr = types[roster[p.i0].type].radiusM + 0.15;
                unsafe[k] = r * kPi * rr * rr * 365.25 * 86400.0 > s.spreadHitsPerYear ? 1 : 0;
            }
        }, 8);
    planeOverS.resize(planes.size(), kNever);
    for (size_t k = 0; k < planes.size(); ++k)
        planeOverS[k] = !unsafe[k] ? kNever : std::min(planeOverS[k], sec);
    struct Slot
    {
        double ang;
        uint32_t i;
    };
    for (size_t pi = 0; pi < planes.size(); ++pi)
        for (const auto &cl : planes[pi].byPhase)
        {
            const uint32_t i0 = cl.second, i1 = std::min<uint32_t>(i0 + roster[i0].clusterSize, (uint32_t)roster.size());
            Slot live[64];
            int nl = 0;
            bool closed = false, spread = false;
            int32_t lost = kNever, closedAt = 0; // the first loss; the step of the closing move
            for (uint32_t i = i0; i < i1 && nl < 64; ++i)
            {
                if ((law[i].man0 & 0xFFFFu) != 0xFFFFu)
                    closed = true, closedAt = std::max(closedAt, (int32_t)(law[i].man0 & 0xFFFFu));
                lost = std::min(lost, std::min(rosterDead[i], rosterEnd[i]));
                spread |= (law[i].man0 >> 16) != 0xFFFFu;
                if (sec < rosterDead[i] && sec < rosterEnd[i] && rosterPresent(i, sec))
                    live[nl++].i = i;
            }
            const int size = (int)(i1 - i0);
            if (spread || nl < 2)
                continue;
            const int32_t react = (int32_t)(s.operatorReactMinS + (s.operatorReactMaxS - s.operatorReactMinS) * hash01(i0, 0, 97));
            const bool wide = planeOverS[pi] != kNever && sec - planeOverS[pi] >= react &&
                              (nl == size || (closed && (int32_t)step - closedAt >= kMoved));
            if (!wide && (closed || lost > sec || sec - std::max(lost, blind) < react))
                continue;
            for (int q = 0; q < nl; ++q)
            {
                double P = roster[live[q].i].formP, Q = roster[live[q].i].formQ;
                rosterRingAt(law[live[q].i], (double)sec, P, Q);
                live[q].ang = std::atan2(Q, P);
            }
            std::sort(live, live + nl, [](const Slot &x, const Slot &y) { return x.ang != y.ang ? x.ang < y.ang : x.i < y.i; });
            // The evenly spaced ring nearest to where they are.
            double off = 0.0;
            for (int q = 0; q < nl; ++q)
                off += (live[q].ang - q * kTwoPi / nl) / nl;
            for (int q = 0; q < nl; ++q)
            {
                const uint32_t i = live[q].i;
                const double own = std::atan2((double)roster[i].formQ, (double)roster[i].formP);
                const uint32_t d = (uint32_t)(int32_t)std::lround(wrapPi(off + q * kTwoPi / nl - own) * (65536.0 / kTwoPi)) & 0xFFFFu;
                jLaw(i);
                if (wide)
                {
                    law[i].man0 = (law[i].man0 & 0xFFFFu) | (step << 16);
                    law[i].man1 = (law[i].man1 & 0xFFFFu) | (d << 16);
                }
                else
                {
                    law[i].man0 = (law[i].man0 & 0xFFFF0000u) | step;
                    law[i].man1 = (law[i].man1 & 0xFFFF0000u) | d;
                }
                rosterChanged.push_back(i);
            }
            ++(wide ? clusterStats.spread : clusterStats.closed);
        }
}

// ── Which clusters meet ──────────────────────────────────────────────────────────────────────────────────────────────
// Members of clusters on crossing planes (the cube test leaves them to this): two orbits meet only at the two nodes of their
// planes, and only where their radii there are within the two satellites' own, so a pair collides with
//   p = 2 sqrt(rr^2 - dR^2) / (cos(alpha / 2) 2 pi R) per node passage (alpha: the angle between their ways),
// the chance that b is there when a passes, its phase being any. Drawn by null collisions: a dead member meets
// Poisson(p_max x those within reach of its height) candidates, each kept with p / p_max. The pair drawn is then one of the
// same two planes and the same kind (working, dead in its cluster, dead adrift) that really passes there together this step.
std::vector<Event> World::sampleCrossings(double t0, double t1, uint64_t stepK, double avoidance)
{
    std::vector<Event> out;
    const double ts = 0.5 * (t0 + t1), dt = t1 - t0;
    const int32_t sec = secOf(ts);
    constexpr double kBin = 250.0, kR0 = kRMean + 100e3;
    constexpr int kBins = 6000;
    struct Obj
    {
        double phase; // argument of latitude at ts
        float R;
        uint32_t ref;
        uint16_t plane;
        uint8_t kind; // 0 working, 1 dead with its cluster, 2 dead adrift
    };
    // (the dead: their phases; the working only need their shell)
    std::vector<Obj> dead_, act;
    bool wide = false;
    double rMax = 0.0;
    for (const Plane &p : planes)
    {
        rMax = std::max(rMax, types[roster[p.i0].type].radiusM);
        for (uint32_t i = p.i0; i < p.i1; ++i)
        {
            if (sec >= rosterEnd[i] || !rosterPresent(i, sec))
                continue;
            wide |= (law[i].man0 >> 16) != 0xFFFFu;
            Obj o{0.0, roster[i].R, i, planeOf[i], 0};
            if (sec >= rosterDead[i])
                dead_.push_back(o);
            else if (avoidance < 1.0)
                act.push_back(o);
        }
    }
    if (dead_.empty())
        return out;
    parallelChunks(dead_.size(), [&](size_t a, size_t b) {
        for (size_t k = a; k < b; ++k)
        {
            Obj &o = dead_[k];
            const RosterObj &q = roster[o.ref];
            const RosterDrift d = rosterDriftAt(law[o.ref], q.R, q.n, q.incl, rosterDead[o.ref], ts - s.epoch);
            o.R = (float)((double)q.R - d.fall);
            o.phase = std::fmod((double)q.u0 + (double)q.n * ts, kTwoPi) + kTwoPi * d.turns;
            o.phase -= kTwoPi * std::floor(o.phase / kTwoPi);
            o.kind = std::abs(d.turns) * kTwoPi * q.R > s.cascadeReachM ? 2 : 1;
        }
    });
    // By height, each class apart.
    struct Shells
    {
        std::vector<uint32_t> start, ref;
    };
    auto shells = [&](const std::vector<Obj> &v, bool sso) {
        Shells h;
        h.start.assign((size_t)kBins + 1, 0);
        auto bin = [&](const Obj &o) { return (size_t)std::clamp((int)(((double)o.R - kR0) / kBin), 0, kBins - 1); };
        for (const Obj &o : v)
            if (planes[o.plane].sso == sso)
                ++h.start[bin(o) + 1];
        for (size_t k = 0; k < (size_t)kBins; ++k)
            h.start[k + 1] += h.start[k];
        h.ref.resize(h.start[(size_t)kBins]);
        std::vector<uint32_t> at(h.start.begin(), h.start.end() - 1);
        for (size_t k = 0; k < v.size(); ++k)
            if (planes[v[k].plane].sso == sso)
                h.ref[at[bin(v[k])]++] = (uint32_t)k;
        return h;
    };
    const Shells D[2] = {shells(dead_, false), shells(dead_, true)}, W[2] = {shells(act, false), shells(act, true)};
    const double reach = (wide ? 3000.0 : 1500.0) + 2.0 * rMax, rrMax = 2.0 * rMax;
    const uint64_t seed = mix64(0xC1055ull ^ stepK);
    struct Hit
    {
        uint32_t ia, b; // dead_ index; the other's reference
        uint8_t kb;
        uint32_t k;
    };
    std::vector<Hit> hits;
    std::mutex mx;
    parallelChunks(dead_.size(), [&](size_t a0, size_t b0) {
        std::vector<Hit> mine;
        for (size_t ia = a0; ia < b0; ++ia)
        {
            const Obj &A = dead_[ia];
            const int ca = planes[A.plane].sso ? 1 : 0;
            const int lo = std::clamp((int)(((double)A.R - reach - kR0) / kBin), 0, kBins - 1),
                      hi = std::clamp((int)(((double)A.R + reach - kR0) / kBin), 0, kBins - 1);
            const double n = roster[A.ref].n;
            for (int cb = 0; cb < 2; ++cb)
            {
                const double bound = crossBound[ca + cb];
                if (bound <= 0.0)
                    continue;
                const uint32_t d0 = D[cb].start[(size_t)lo], d1 = D[cb].start[(size_t)hi + 1], w0 = W[cb].start[(size_t)lo],
                               w1 = W[cb].start[(size_t)hi + 1];
                const double wd = 0.5 * (double)(d1 - d0), ww = (1.0 - avoidance) * (double)(w1 - w0);
                const double pMax = 2.0 * (n * dt / kTwoPi) * 2.0 * rrMax * bound / (kTwoPi * (double)A.R);
                const double lam = pMax * (wd + ww) * s.engine.rateMultiplier;
                const uint64_t hs = mix64(seed ^ ((uint64_t)A.ref << 8) ^ (uint64_t)cb);
                double acc = 0.0;
                for (uint32_t k = 0; k < 4096; ++k)
                {
                    acc += -std::log(std::max(1.0 - hash01(hs, k, 101), 1e-300));
                    if (acc >= lam)
                        break;
                    const double pick = hash01(hs, k, 102) * (wd + ww);
                    Hit h;
                    h.ia = (uint32_t)ia;
                    h.k = k + 4096u * (uint32_t)cb;
                    if (pick < wd)
                    {
                        const Obj &B = dead_[D[cb].ref[std::min(d0 + (uint32_t)(2.0 * pick), d1 - 1)]];
                        h.b = B.ref;
                        h.kb = B.kind;
                    }
                    else
                    {
                        const uint32_t q = w0 + (uint32_t)((pick - wd) / std::max(1.0 - avoidance, 1e-12));
                        h.b = act[W[cb].ref[std::min(q, w1 - 1)]].ref;
                        h.kb = 0;
                    }
                    NodeGeom g;
                    if (h.b == A.ref || !crossPair(A.ref, h.b) || !nodeGeom(A.ref, h.b, ts, g))
                        continue;
                    const double rr = types[roster[A.ref].type].radiusM + types[roster[h.b].type].radiusM;
                    double p = 0.0;
                    for (int q = 0; q < 2; ++q)
                        if (std::abs(g.dR[q]) < rr)
                            p += (n * dt / kTwoPi) * 2.0 * std::sqrt(rr * rr - g.dR[q] * g.dR[q]) / (g.cosHalf * kTwoPi * (double)A.R);
                    if (hash01(hs, k, 103) < p / pMax)
                        mine.push_back(h);
                }
            }
        }
        if (!mine.empty())
        {
            std::lock_guard<std::mutex> lk(mx);
            hits.insert(hits.end(), mine.begin(), mine.end());
        }
    }, 2000);
    if (hits.empty())
        return out;
    std::sort(hits.begin(), hits.end(), [](const Hit &x, const Hit &y) { return x.ia != y.ia ? x.ia < y.ia : x.k < y.k; });
    // Each plane's dead, by phase.
    std::vector<uint32_t> dStart(planes.size() + 1, 0);
    for (const Obj &o : dead_)
        ++dStart[(size_t)o.plane + 1];
    for (size_t k = 0; k < planes.size(); ++k)
        dStart[k + 1] += dStart[k];
    std::vector<uint32_t> dRef(dead_.size());
    {
        std::vector<uint32_t> at(dStart.begin(), dStart.end() - 1);
        for (size_t k = 0; k < dead_.size(); ++k)
            dRef[at[dead_[k].plane]++] = (uint32_t)k;
        parallelChunks(planes.size(), [&](size_t a, size_t b) {
            for (size_t k = a; k < b; ++k)
                std::sort(dRef.begin() + dStart[k], dRef.begin() + dStart[k + 1], [&](uint32_t x, uint32_t y) {
                    return dead_[x].phase != dead_[y].phase ? dead_[x].phase < dead_[y].phase : x < y;
                });
        }, 4);
    }
    std::vector<Event> res(hits.size());
    std::vector<uint8_t> ok(hits.size(), 0);
    parallelChunks(hits.size(), [&](size_t a0, size_t b0) {
        std::vector<Direct> dir;
        for (size_t hi = a0; hi < b0; ++hi)
        {
            const Hit &h = hits[hi];
            const Obj &A = dead_[h.ia];
            const uint64_t hs = mix64(seed ^ ((uint64_t)A.ref << 32) ^ h.b ^ 0x5Aull);
            const uint16_t pa = A.plane, pb = planeOf[h.b];
            uint32_t bestA = A.ref, bestB = h.b;
            double best = 1e9;
            const uint32_t na = dStart[(size_t)pa + 1] - dStart[pa];
            // Whether j meets a at node k, and how reachD off its phase is there when a passes (the nearest passage).
            auto tryPair = [&](uint32_t a, double phA, uint32_t b, double phB) {
                NodeGeom g;
                if (!crossPair(a, b) || !nodeGeom(a, b, ts, g))
                    return;
                const double rr = types[roster[a].type].radiusM + types[roster[b].type].radiusM;
                const double n1 = roster[a].n, n2 = roster[b].n;
                for (int k = 0; k < 2; ++k)
                {
                    if (std::abs(g.dR[k]) >= rr)
                        continue;
                    const double d0 = wrapPi(g.argA[k] - phA);
                    for (int m = -8; m <= 8; ++m)
                    {
                        const double x = (d0 + m * kTwoPi) / n1;
                        if (std::abs(x) > 0.5 * dt - 61.0)
                            continue;
                        const double tr = std::abs(wrapPi(g.argB[k] - phB - n2 * x));
                        if (tr < best)
                        {
                            best = tr;
                            bestA = a;
                            bestB = b;
                        }
                    }
                }
            };
            auto phaseOf = [&](uint32_t ref) {
                const SatOrbitElems e = elemsAt(ref, ts);
                return std::fmod(e.u0 + (double)roster[ref].n * ts, kTwoPi);
            };
            tryPair(A.ref, A.phase, h.b, phaseOf(h.b));
            for (uint32_t q = 0; q < 24; ++q)
            {
                const Obj &a = q == 0 ? A : dead_[dRef[dStart[pa] + std::min((uint32_t)(hash01(hs, q, 104) * na), na - 1)]];
                if (a.kind != A.kind)
                    continue;
                NodeGeom g;
                if (!nodeGeom(a.ref, h.b, ts, g))
                    continue;
                const double n1 = roster[a.ref].n, n2 = roster[h.b].n;
                for (int k = 0; k < 2; ++k)
                    for (int m = -8; m <= 8; ++m)
                    {
                        const double x = (wrapPi(g.argA[k] - a.phase) + m * kTwoPi) / n1;
                        if (std::abs(x) > 0.5 * dt - 61.0)
                            continue;
                        double want = g.argB[k] - n2 * x; // the phase at ts of who is there then
                        want -= kTwoPi * std::floor(want / kTwoPi);
                        if (h.kb == 0)
                        {
                            const auto &bp = planes[pb].byPhase;
                            double u = want - std::fmod(n2 * ts, kTwoPi);
                            u -= kTwoPi * std::floor(u / kTwoPi);
                            const size_t c0 = (size_t)(std::lower_bound(bp.begin(), bp.end(), std::make_pair((float)u, 0u)) - bp.begin());
                            for (size_t c = c0 + bp.size() - 2; c < c0 + bp.size() + 2; ++c)
                            {
                                const uint32_t f = bp[c % bp.size()].second;
                                for (uint32_t j = f; j < f + roster[f].clusterSize && j < planes[pb].i1; ++j)
                                    if (sec < rosterDead[j] && sec < rosterEnd[j] && rosterPresent(j, sec))
                                        tryPair(a.ref, a.phase, j, std::fmod((double)roster[j].u0 + n2 * ts, kTwoPi));
                            }
                        }
                        else
                        {
                            const uint32_t s0 = dStart[pb], s1 = dStart[(size_t)pb + 1], nb = s1 - s0;
                            if (nb == 0)
                                continue;
                            const uint32_t c0 = (uint32_t)(std::lower_bound(dRef.begin() + s0, dRef.begin() + s1, want,
                                                                            [&](uint32_t y, double v) { return dead_[y].phase < v; }) -
                                                           (dRef.begin() + s0));
                            const uint32_t span = std::min<uint32_t>(nb, 24);
                            for (uint32_t c = 0; c < span; ++c)
                            {
                                const Obj &B = dead_[dRef[s0 + (c0 + nb + c - span / 2) % nb]];
                                if (B.kind == h.kb)
                                    tryPair(a.ref, a.phase, B.ref, B.phase);
                            }
                        }
                    }
            }
            // (b is the one moved along its track to be there: the one adrift, if one of them still has its cluster)
            if (A.kind == 2 && h.kb != 2)
                std::swap(bestA, bestB);
            double t = 0.0, trim = 0.0;
            State sa, sb;
            const double rr = types[roster[bestA].type].radiusM + types[roster[bestB].type].radiusM;
            if (!crossing(bestA, bestB, t0, t1, t, trim, sa, sb) || glm::length(sb.r - sa.r) > rr)
                continue;
            // An encounter of several touching pairs is drawn once for each of them: kept once.
            directPairs(bestA, bestB, t, trim, dir);
            std::vector<uint32_t> used{bestA, bestB};
            int touching = 1;
            for (const Direct &q : dir)
                if (std::find(used.begin(), used.end(), q.a) == used.end() && std::find(used.begin(), used.end(), q.b) == used.end())
                {
                    ++touching;
                    used.push_back(q.a);
                    used.push_back(q.b);
                }
            if (touching > 1 && hash01(hs, 0, 105) >= 1.0 / touching)
                continue;
            res[hi] = engineEventOf(t0, t1, stepK, bestA, bestB);
            ok[hi] = 1;
        }
    }, 8);
    std::map<std::pair<uint32_t, uint32_t>, bool> seen;
    for (size_t k = 0; k < hits.size(); ++k)
    {
        if (!ok[k])
            continue;
        const auto key = std::make_pair(std::min(res[k].a, res[k].b), std::max(res[k].a, res[k].b));
        if (seen.emplace(key, true).second)
            out.push_back(res[k]);
        else
            ++clusterStats.crossMiss;
    }
    return out;
}

// ── The engine's draws as pure functions (2026-10-28): shared by the sampling loop and by the replay of the compact
// event log (the shipped prebake), so the two cannot drift apart. ──────────────────────────────────────────────
static uint64_t gridSeedOf(uint64_t stepK) { return mix64(0x6121D5ull ^ stepK); }

// A grid hit's projectile mass: drawn from the small population's size distribution (most hits are by ~10-cm,
// tens-of-gram pieces), not the cell's mean mass: with the mean (~0.5 kg) nearly every hit on a satellite was
// catastrophic. A function of (step, ref) alone.
static float gridProjectileMassL(double lcMin, double lcRecord, uint64_t gseed, uint32_t ref)
{
    const double b = 1.71, lo = lcMin, hi = std::max(lcRecord, lo * 1.5);
    const double u = hash01(gseed, ref, 15);
    const double Lc = std::pow(std::pow(lo, -b) - u * (std::pow(lo, -b) - std::pow(hi, -b)), -1.0 / b);
    const double chi = sampleChi(Lc, gseed ^ (uint64_t)ref, 16);
    return (float)(0.556945 * std::pow(Lc, 2.0047077) / std::pow(10.0, chi));
}
static float gridProjectileMass(const WorldSettings &s, uint64_t gseed, uint32_t ref)
{
    return gridProjectileMassL(s.LcMin, s.LcRecord, gseed, ref);
}

Event engineEventOf(double t0, double t1, uint64_t stepK, uint32_t a, uint32_t b)
{
    const double ts = 0.5 * (t0 + t1), dt = t1 - t0;
    Event ev;
    ev.a = a;
    ev.b = b;
    ev.kind = EV_COLLISION;
    ev.origin = ORIGIN_ENGINE;
    ev.seed = (uint32_t)mix64(((uint64_t)a << 32 | b) ^ (stepK * 0x9E3779B97F4A7C15ull));
    // Each at its own time within the step (all at the midpoint, every collision of 6 h happened in the same
    // second: dust clouds and re-entries in bursts), applied in time order.
    ev.t = t0 + dt * hash01(ev.seed, 0x7135ull, 91);
    if (b != kSmallRef)
        ev.sampleDt = (float)(ev.t - ts); // (apply carries the pair's encounter from ts to ev.t)
    return ev;
}

uint32_t gridHitsCheck(const Event *evs, size_t n)
{
    uint32_t check = 2166136261u;
    for (size_t k = 0; k < n; ++k)
    {
        if (evs[k].b != kSmallRef)
            continue;
        uint32_t bits[2];
        std::memcpy(&bits[0], &evs[k].vRel, 4);
        std::memcpy(&bits[1], &evs[k].mProj, 4);
        for (uint32_t w : bits)
            for (int q = 0; q < 4; ++q)
                check = (check ^ ((w >> (8 * q)) & 255u)) * 16777619u;
    }
    return check;
}

// ── The event log (2026-10-29: compact cores, droppable detail; Kessler.h EventLog) ──────────────────────────────
EventLog::EventLog()
    : cores_(new Core *[kMaxSegs]()), details_(new std::atomic<Detail *>[kMaxSegs]), spill_(new Event *[kMaxSegs]())
{
    for (size_t s = 0; s < kMaxSegs; ++s)
        details_[s].store(nullptr, std::memory_order_relaxed);
}

EventLog::~EventLog()
{
    resize(0);
    reclaim();
}

void EventLog::setParams(double epoch, double stepS, double lcMin, double lcRecord)
{
    epoch_ = epoch;
    stepS_ = stepS;
    lcMin_ = lcMin;
    lcRecord_ = lcRecord;
}

Event EventLog::rebuild(const Core &c, bool withMass) const
{
    const double t0 = epoch_ + (double)c.k * stepS_;
    const bool grid = (c.fl & kGrid) != 0;
    Event r = engineEventOf(t0, t0 + stepS_, (uint64_t)(int64_t)c.k, c.a, grid ? kSmallRef : c.bv);
    r.kind = (uint8_t)(c.kc & 7u);
    r.origin = (uint8_t)((c.kc >> 3) & 3u);
    r.catastrophic = (uint8_t)((c.kc >> 5) & 1u);
    r.nRec = c.nRec;
    std::memcpy(&r.nSmall, &c.nSmall, 4);
    if (grid)
    {
        std::memcpy(&r.vRel, &c.bv, 4);
        if (withMass)
            r.mProj = gridProjectileMassL(lcMin_, lcRecord_, gridSeedOf((uint64_t)(int64_t)c.k), c.a);
    }
    return r;
}

Event EventLog::operator[](size_t i) const
{
    const Core &c = core(i);
    if (c.fl & kSpill)
        return spill(i);
    Event r = rebuild(c, true);
    if (const Detail *d = details_[i >> kBits].load(std::memory_order_acquire))
    {
        const Detail &x = d[i & (kSeg - 1)];
        if (!(c.fl & kGrid))
            r.vRel = x.vRel;
        r.nReal = x.nReal;
        r.dustKg = x.dustKg;
        r.dvSmall = x.dvSmall;
        for (int q = 0; q < 3; ++q)
        {
            r.pos[q] = x.pos[q];
            r.vel[q] = x.vel[q];
        }
    }
    return r;
}

double EventLog::tOf(size_t i) const
{
    const Core &c = core(i);
    if (c.fl & kSpill)
        return spill(i).t;
    const double t0 = epoch_ + (double)c.k * stepS_;
    const uint32_t b = (c.fl & kGrid) ? kSmallRef : c.bv;
    const uint32_t seed = (uint32_t)mix64(((uint64_t)c.a << 32 | b) ^ ((uint64_t)(int64_t)c.k * 0x9E3779B97F4A7C15ull));
    return t0 + stepS_ * hash01(seed, 0x7135ull, 91); // (engineEventOf's time)
}

double EventLog::tUpper(size_t i) const
{
    const Core &c = core(i);
    if (c.fl & kSpill)
        return spill(i).t;
    return epoch_ + (double)c.k * stepS_ + stepS_;
}

double EventLog::tLower(size_t i) const
{
    const Core &c = core(i);
    if (c.fl & kSpill)
        return spill(i).t;
    return epoch_ + (double)c.k * stepS_;
}

bool EventLog::hasDetail(size_t i) const
{
    if (core(i).fl & kSpill)
        return true;
    return details_[i >> kBits].load(std::memory_order_acquire) != nullptr;
}

void EventLog::push_back(const Event &e)
{
    const size_t s = n_ >> kBits, o = n_ & (kSeg - 1);
    if (!cores_[s])
    {
        cores_[s] = new Core[kSeg];
        details_[s].store(new Detail[kSeg], std::memory_order_release);
        if (segMaxT_.size() <= s)
            segMaxT_.resize(s + 1, -1e300);
        segMaxT_[s] = -1e300;
    }
    segMaxT_[s] = std::max(segMaxT_[s], e.t);
    Core c;
    c.a = e.a;
    c.nRec = (uint16_t)std::min<uint32_t>(e.nRec, 0xFFFFu);
    c.kc = (uint8_t)((e.kind & 7u) | ((e.origin & 3u) << 3) | ((e.catastrophic & 1u) << 5));
    std::memcpy(&c.nSmall, &e.nSmall, 4);
    bool compact = false;
    // A catastrophic pair collision stays whole: the tracker's significant breakups (and their Watch) at any age.
    if (e.origin == ORIGIN_ENGINE && e.kind == EV_COLLISION && e.pad == 0 && e.nRec <= 0xFFFFu && e.catastrophic <= 1 &&
        !(e.catastrophic && e.b != kSmallRef) && e.a != kNoRef && e.b != kNoRef)
    {
        const double kd = std::floor((e.t - epoch_) / stepS_);
        if (std::fabs(kd) < 2e9)
        {
            c.k = (int32_t)kd;
            if (e.b == kSmallRef)
            {
                c.fl = kCompact | kGrid;
                std::memcpy(&c.bv, &e.vRel, 4);
            }
            else
            {
                c.fl = kCompact;
                c.bv = e.b;
            }
            // (a grid hit's projectile mass is not recomputed here: every grid hit's comes from gridProjectileMass of its
            // step and target, the function the rebuild calls, and the step is checked through the time; the pow()s
            // were ~2 s of a jump's serial apply)
            Event r = rebuild(c, false);
            if (c.fl & kGrid)
                r.mProj = e.mProj;
            else
                r.vRel = e.vRel;
            r.nReal = e.nReal;
            r.dustKg = e.dustKg;
            r.dvSmall = e.dvSmall;
            for (int q = 0; q < 3; ++q)
            {
                r.pos[q] = e.pos[q];
                r.vel[q] = e.vel[q];
            }
            compact = std::memcmp(&r, &e, sizeof(Event)) == 0;
        }
    }
    if (!compact)
    {
        c.fl = kSpill;
        c.bv = e.b;
        const size_t q = nSpill_;
        if (!spill_[q >> kBits])
            spill_[q >> kBits] = new Event[kSeg];
        spill_[q >> kBits][q & (kSeg - 1)] = e;
        c.k = (int32_t)q;
        ++nSpill_;
    }
    cores_[s][o] = c;
    if (Detail *d = details_[s].load(std::memory_order_relaxed))
    {
        Detail &x = d[o];
        x.vRel = e.vRel;
        x.nReal = e.nReal;
        x.dustKg = e.dustKg;
        x.dvSmall = e.dvSmall;
        for (int q = 0; q < 3; ++q)
        {
            x.pos[q] = e.pos[q];
            x.vel[q] = e.vel[q];
        }
    }
    ++n_;
}

void EventLog::resize(size_t n)
{
    while (n_ < n)
        push_back(Event{});
    if (n >= n_)
        return;
    // The spill store's count: the last spilled event that stays, + 1.
    size_t ns = 0;
    for (size_t i = n; i-- > 0;)
        if (core(i).fl & kSpill)
        {
            ns = (size_t)core(i).k + 1;
            break;
        }
    n_ = n;
    nSpill_ = ns;
    for (size_t s = (n_ + kSeg - 1) >> kBits; s < kMaxSegs && cores_[s]; ++s)
    {
        delete[] cores_[s];
        cores_[s] = nullptr;
        delete[] details_[s].exchange(nullptr);
        if (s < segMaxT_.size())
            segMaxT_[s] = -1e300;
    }
    for (size_t s = (nSpill_ + kSeg - 1) >> kBits; s < kMaxSegs && spill_[s]; ++s)
    {
        delete[] spill_[s];
        spill_[s] = nullptr;
    }
    if (n_ == 0)
    {
        dropSeg_ = 0;
        droppedUntil_ = -1e300;
    }
    else if (dropSeg_ > (n_ >> kBits))
        dropSeg_ = n_ >> kBits; // (the drop never reaches past the kept checkpoints)
}

double EventLog::dropDetails(size_t before, double tBefore)
{
    while (dropSeg_ < kMaxSegs && (dropSeg_ + 1) * kSeg <= std::min(before, n_) && dropSeg_ < segMaxT_.size() &&
           segMaxT_[dropSeg_] < tBefore)
    {
        if (Detail *d = details_[dropSeg_].exchange(nullptr))
        {
            std::lock_guard<std::mutex> lk(retireMx_);
            retired_.push_back(d);
        }
        droppedUntil_ = std::max(droppedUntil_, segMaxT_[dropSeg_]);
        ++dropSeg_;
    }
    return droppedUntil_;
}

void EventLog::reclaim()
{
    std::vector<Detail *> r;
    {
        std::lock_guard<std::mutex> lk(retireMx_);
        r.swap(retired_);
    }
    for (Detail *d : r)
        delete[] d;
}

size_t EventLog::detailSegments() const
{
    size_t k = 0;
    for (size_t s = 0; s < kMaxSegs && cores_[s]; ++s)
        k += details_[s].load(std::memory_order_relaxed) != nullptr;
    return k;
}

size_t EventLog::bytes() const
{
    size_t segs = 0;
    for (size_t s = 0; s < kMaxSegs && cores_[s]; ++s)
        ++segs;
    return segs * kSeg * sizeof(Core) + detailSegments() * kSeg * sizeof(Detail) +
           ((nSpill_ + kSeg - 1) >> kBits) * kSeg * sizeof(Event) +
           kMaxSegs * (2 * sizeof(void *) + sizeof(std::atomic<Detail *>)) + segMaxT_.capacity() * sizeof(double);
}

// ── Snapshots (2026-10-29): the world's state at its frontier, written and read whole ─────────────────────────────
namespace
{
struct SnapW
{
    std::vector<uint8_t> &out; // (built in memory, written to disk on a thread of its own: SatelliteSimKessler.cpp)
    bool ok = true;
    void raw(const void *p, size_t n)
    {
        if (n > 0)
            out.insert(out.end(), (const uint8_t *)p, (const uint8_t *)p + n);
    }
    template <class T> void pod(const T &v) { raw(&v, sizeof(T)); }
    template <class T> void vec(const std::vector<T> &v)
    {
        const uint64_t n = v.size();
        pod(n);
        raw(v.data(), n * sizeof(T));
    }
};
struct SnapR
{
    std::FILE *f;
    bool ok = true;
    void raw(void *p, size_t n)
    {
        if (ok && n > 0 && std::fread(p, 1, n, f) != n)
            ok = false;
    }
    template <class T> void pod(T &v) { raw(&v, sizeof(T)); }
    template <class T> void vec(std::vector<T> &v, uint64_t maxN = (uint64_t)1 << 34)
    {
        uint64_t n = 0;
        pod(n);
        if (!ok || n > maxN)
        {
            ok = false;
            return;
        }
        v.resize((size_t)n);
        raw(v.data(), (size_t)n * sizeof(T));
    }
};
constexpr uint32_t kSnapWorldMagic = 0x57534B53u; // "SKSW"
constexpr uint32_t kSnapWorldVersion = 3; // (2: the clusters' laws and contacts; 3: planeOverS)
} // namespace

bool EventLog::save(std::vector<uint8_t> &out) const
{
    SnapW w{out};
    const uint64_t n = n_, ns = nSpill_, ds = dropSeg_;
    w.pod(n);
    w.pod(ns);
    w.pod(ds);
    w.pod(droppedUntil_);
    w.vec(segMaxT_);
    for (size_t s = 0; s * kSeg < n_; ++s)
    {
        const size_t cnt = std::min(kSeg, n_ - s * kSeg);
        w.raw(cores_[s], cnt * sizeof(Core));
        const Detail *d = details_[s].load(std::memory_order_acquire);
        const uint8_t has = d ? 1 : 0;
        w.pod(has);
        if (d)
            w.raw(d, cnt * sizeof(Detail));
    }
    for (size_t s = 0; s * kSeg < nSpill_; ++s)
        w.raw(spill_[s], std::min(kSeg, nSpill_ - s * kSeg) * sizeof(Event));
    return w.ok;
}

bool EventLog::load(std::FILE *f)
{
    resize(0);
    reclaim();
    SnapR r{f};
    uint64_t n = 0, ns = 0, ds = 0;
    r.pod(n);
    r.pod(ns);
    r.pod(ds);
    r.pod(droppedUntil_);
    r.vec(segMaxT_);
    if (!r.ok || n > kSeg * kMaxSegs || ns > n || ds > kMaxSegs)
        return false;
    for (size_t s = 0; s * kSeg < n && r.ok; ++s)
    {
        const size_t cnt = std::min<size_t>(kSeg, (size_t)n - s * kSeg);
        cores_[s] = new Core[kSeg];
        r.raw(cores_[s], cnt * sizeof(Core));
        uint8_t has = 0;
        r.pod(has);
        if (has)
        {
            Detail *d = new Detail[kSeg];
            r.raw(d, cnt * sizeof(Detail));
            details_[s].store(d, std::memory_order_release);
        }
    }
    for (size_t s = 0; s * kSeg < ns && r.ok; ++s)
    {
        spill_[s] = new Event[kSeg];
        r.raw(spill_[s], std::min<size_t>(kSeg, (size_t)ns - s * kSeg) * sizeof(Event));
    }
    n_ = (size_t)n;
    nSpill_ = (size_t)ns;
    dropSeg_ = (size_t)ds;
    if (segMaxT_.size() < ((n_ + kSeg - 1) >> kBits))
        segMaxT_.resize((n_ + kSeg - 1) >> kBits, -1e300);
    if (!r.ok)
        resize(0);
    return r.ok;
}

bool World::saveState(std::vector<uint8_t> &out) const
{
    out.reserve(out.size() + pool.size() * sizeof(PoolRec) + events.bytes() + grid.cnt.size() * 8 * (deathBuckets.size() + 2) +
                rosterDead.size() * 12 + releaseHeap.size() * sizeof(Release) + poolGen.size() * 8 + (64u << 20));
    SnapW w{out};
    w.pod(kSnapWorldMagic);
    w.pod(kSnapWorldVersion);
    const uint64_t nRoster = roster.size(), poolCap = s.poolCapacity;
    w.pod(nRoster);
    w.pod(poolCap);
    w.pod(s.epoch);
    w.pod(s.startT);
    w.pod(frontier);
    w.pod(recAdded);
    w.pod(smallAlive);
    w.pod(smallStreamsMade);
    w.pod(sampleCount);
    w.vec(rosterDead);
    w.vec(rosterEnd);
    w.vec(rosterDecay);
    w.vec(law);
    w.vec(contacts);
    w.vec(planeOverS);
    w.vec(pool);
    w.vec(poolGen);
    w.vec(poolFree);
    w.vec(releaseHeap);
    w.vec(grid.cnt);
    w.vec(grid.massG);
    const uint64_t nb = deathBuckets.size();
    w.pod(nb);
    for (const auto &kv : deathBuckets)
    {
        w.pod(kv.first);
        w.vec(kv.second.cnt);
        w.vec(kv.second.massG);
    }
    if (!w.ok)
        return false;
    return events.save(out);
}

bool World::loadState(std::FILE *f, std::string &why)
{
    SnapR r{f};
    uint32_t magic = 0, version = 0;
    uint64_t nRoster = 0, poolCap = 0;
    double epoch = 0.0, startT = 0.0;
    r.pod(magic);
    r.pod(version);
    if (!r.ok || magic != kSnapWorldMagic || version != kSnapWorldVersion)
    {
        why = "not a world snapshot of this version";
        return false;
    }
    r.pod(nRoster);
    r.pod(poolCap);
    r.pod(epoch);
    r.pod(startT);
    if (!r.ok || nRoster != roster.size() || poolCap != s.poolCapacity || epoch != s.epoch || startT != s.startT)
    {
        why = "another world (roster, capacity or start)";
        return false;
    }
    r.pod(frontier);
    r.pod(recAdded);
    r.pod(smallAlive);
    r.pod(smallStreamsMade);
    r.pod(sampleCount);
    r.vec(rosterDead, nRoster);
    r.vec(rosterEnd, nRoster);
    r.vec(rosterDecay, nRoster);
    r.vec(law, nRoster);
    r.vec(contacts);
    r.vec(planeOverS);
    r.vec(pool, poolCap);
    r.vec(poolGen, poolCap);
    r.vec(poolFree, poolCap);
    r.vec(releaseHeap);
    r.vec(grid.cnt);
    r.vec(grid.massG);
    uint64_t nb = 0;
    r.pod(nb);
    deathBuckets.clear();
    for (uint64_t k = 0; k < nb && r.ok; ++k)
    {
        int32_t key = 0;
        r.pod(key);
        DeathBucket &bk = deathBuckets[key];
        r.vec(bk.cnt);
        r.vec(bk.massG);
    }
    if (!r.ok || rosterDead.size() != nRoster || rosterEnd.size() != nRoster || rosterDecay.size() != nRoster || law.size() != nRoster ||
        poolGen.size() != pool.size())
    {
        why = "truncated or inconsistent";
        return false;
    }
    if (!events.load(f))
    {
        why = "its event log";
        return false;
    }
    poolChanges.clear();
    rosterChanged.clear();
    smallStreams.clear();
    journal.clear();
    journalOff = 0;
    journalOn = false;
    checkpoints.clear();
    poolTouch.clear();
    rosterTouch.clear();
    return true;
}

uint32_t World::fillGridHits(Event *evs, size_t n, double t0, double t1)
{
    const double ts = 0.5 * (t0 + t1);
    const uint64_t gseed = gridSeedOf((uint64_t)stepIndex(t0));
    // (independent reads of the world: on the engine's threads)
    parallelChunks(n, [&](size_t a, size_t b) {
        for (size_t k = a; k < b; ++k)
        {
            Event &ev = evs[k];
            if (ev.b != kSmallRef || ev.pad != kEvNeedsGridDraw)
                continue;
            // The same draw the sampling step made: the grid's rate at the target's state at the step's sample time,
            // with the same pick (this runs after the step's scripted events and retirement, before its engine events,
            // as sampling does).
            double vr = 0.0, mp = 0.0;
            const State st = stateOf(ev.a, ts);
            grid.rate(st.r, st.v, hash01(gseed, ev.a, 14), vr, mp);
            ev.vRel = (float)vr;
            ev.mProj = gridProjectileMass(s, gseed, ev.a);
            ev.pad = 0;
        }
    }, 4096);
    return gridHitsCheck(evs, n);
}

void World::simulate(double tEnd, std::vector<Event> &pending, size_t &pendingNext, const bool *stop)
{
    std::vector<uint32_t> refs;
    std::vector<EngineObject> objs;
    std::vector<float> hitV, hitM;
    while (frontier < tEnd && !(stop && *stop))
    {
        const double t0 = frontier, t1 = std::min(stepStart(frontier) + s.stepS, tEnd);
        if (t0 == stepStart(t0) && wantCheckpoints && t0 >= checkpointFrom)
            checkpoint(t0, pendingNext);
        capJournal();
        if (t0 == stepStart(t0))
            stepBegin(t0);
        // A step applies its scripted events, then the engine's, then the player's (sortPending's order: a replay of
        // the step from its engine events gives the same history as sampling it).
        while (pendingNext < pending.size() && pending[pendingNext].t <= t1 && pending[pendingNext].origin != ORIGIN_USER)
            apply(pending[pendingNext++]);
        {
            const double ts = 0.5 * (t0 + t1), dt = t1 - t0;
            const int32_t sec = secOf(ts);
            // The step's own index on the grid (seeds): the same at any replay, whenever the step is run.
            const uint64_t stepK = (uint64_t)stepIndex(stepStart(t0));
            // Before the CME every working satellite dodges (avoidance 1): only the dead and the debris can collide,
            // so the working ones are left out altogether (they could not collide; the draws are per pair).
            const bool preStorm = ts < s.epoch;
            EngineParams ep = s.engine;
            if (preStorm)
                ep.avoidance = 1.0;
            else if (ts < s.epoch + s.stormBlindS)
                ep.avoidance = 0.0; // the storm phase: tracking and control are lost, nobody dodges
            auto clk = [] { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); };
            double c0 = clk();
            retireParticles(ts);
            refs.clear();
            for (uint32_t i = 0; i < (uint32_t)roster.size(); ++i)
            {
                if (sec >= rosterEnd[i] || !rosterPresent(i, sec))
                    continue;
                if (!types[roster[i].type].passive && sec < rosterDead[i] &&
                    (preStorm || hash01(stepK, i, 21) >= s.activeSample))
                    continue;
                refs.push_back(i);
            }
            for (uint32_t j = 0; j < (uint32_t)pool.size(); ++j)
                if (sec >= pool[j].bornSec && sec < pool[j].deathSec)
                    refs.push_back(j | kPoolBit);
            double c1 = clk();
            profRefs += c1 - c0;
            objs.resize(refs.size());
            hitV.assign(refs.size(), 0.0f);
            hitM.assign(refs.size(), 0.0f);
            const bool gridOn = grid.total() > 0.0;
            const uint64_t gseed = gridSeedOf(stepK);
            parallelChunks(refs.size(), [&](size_t a, size_t b) {
                for (size_t k = a; k < b; ++k)
                {
                    const uint32_t ref = refs[k];
                    const State st = stateOf(ref, ts);
                    EngineObject &o = objs[k];
                    o.id = ref;
                    o.r = st.r;
                    o.v = st.v;
                    if (ref & kPoolBit)
                    {
                        const PoolRec &p = pool[ref & ~kPoolBit];
                        o.radiusM = p.radiusM;
                        o.weight = p.weight;
                        o.active = false;
                    }
                    else
                    {
                        const TypeInfo &ty = types[roster[ref].type];
                        o.radiusM = (float)ty.radiusM;
                        o.active = !ty.passive && sec < rosterDead[ref];
                        o.weight = o.active ? (float)(1.0 / s.activeSample) : 1.0f;
                    }
                    // The small fragments (the grid): expected hits = flux x cross-section x time.
                    if (gridOn)
                    {
                        double vr = 0.0, mp = 0.0;
                        const double rate = grid.rate(o.r, o.v, hash01(gseed, ref, 14), vr, mp);
                        if (rate > 0.0)
                        {
                            const double rr = (double)o.radiusM + 0.15;
                            double P = rate * kPi * rr * rr * dt * (double)o.weight * s.engine.rateMultiplier;
                            if (o.active)
                                P *= (1.0 - ep.avoidance);
                            if (hash01(gseed, ref, 13) < std::min(P, 1.0))
                            {
                                (void)mp;
                                hitV[k] = (float)vr;
                                hitM[k] = gridProjectileMass(s, gseed, ref);
                            }
                        }
                    }
                }
            });
            double c2 = clk();
            profState += c2 - c1;
            std::vector<EngineCollision> col = engineSample(objs, dt, ep, mix64(0xC0111DEull ^ stepK));
            double c3 = clk();
            profPairs += c3 - c2;
            std::vector<Event> evs;
            evs.reserve(col.size());
            // (engineEventOf: the key, seed, time in the step and sampleDt; the compact event log rebuilds them from it)
            for (const EngineCollision &c : col)
            {
                // (members of crossing clusters meet where their orbits do, sampleCrossings; a cluster's own by contact)
                if (!((c.a | c.b) & kPoolBit) && planeOf[c.a] != 0xFFFFu &&
                    (crossPair(c.a, c.b) || (roster[c.b].formation && c.a - roster[c.a].clusterSlot == c.b - roster[c.b].clusterSlot)))
                    continue;
                evs.push_back(engineEventOf(t0, t1, stepK, c.a, c.b));
            }
            if (!planes.empty())
                for (const Event &e : sampleCrossings(t0, t1, stepK, ep.avoidance))
                    evs.push_back(e);
            for (size_t k = 0; k < refs.size(); ++k)
                if (hitV[k] > 0.0f)
                {
                    Event ev = engineEventOf(t0, t1, stepK, refs[k], kSmallRef);
                    ev.vRel = hitV[k];
                    ev.mProj = hitM[k];
                    evs.push_back(ev);
                }
            stepEvents(evs, t0, t1);
            profApply += clk() - c3;
            ++sampleCount;
        }
        while (pendingNext < pending.size() && pending[pendingNext].t <= t1)
            apply(pending[pendingNext++]);
        frontier = t1;
    }
}

void sortPending(std::vector<Event> &pending, size_t from, const World &w)
{
    auto cls = [](const Event &e) { return e.origin == ORIGIN_USER ? 2 : e.origin == ORIGIN_ENGINE ? 1 : 0; };
    std::stable_sort(pending.begin() + (ptrdiff_t)from, pending.end(), [&](const Event &a, const Event &b) {
        const int64_t sa = w.stepIndex(w.stepStart(a.t)), sb = w.stepIndex(w.stepStart(b.t));
        if (sa != sb)
            return sa < sb;
        if (cls(a) != cls(b))
            return cls(a) < cls(b);
        return a.t < b.t;
    });
}

std::vector<Event> stormSeedEvents(const World &w, double arriveT, uint64_t seed)
{
    std::vector<Event> out;
    for (uint32_t i = 0; i < (uint32_t)w.roster.size(); ++i)
    {
        const RosterObj &o = w.roster[i];
        const TypeInfo &ty = w.types[o.type];
        if (ty.passive || !w.rosterPresent(i, (int32_t)std::floor(arriveT - w.s.epoch)))
            continue;
        const double alt = o.R - kRMean;
        // (2026-11-24, issue_20261124_194453) A sun-reflecting mirror is a 55-m film sail of 500 kg: the storm's
        // thermosphere (x8 at 500 km) puts a drag torque on it that its wheels cannot hold (below), so most go out
        // of control over the main phase whatever their shell. TypeInfo::stormLossP replaces the model for them.
        if (ty.stormLossP > 0.0)
        {
            if (hash01(seed, i, 11) >= ty.stormLossP)
                continue;
            Event ev;
            ev.kind = EV_KILL;
            ev.origin = ORIGIN_SEED;
            ev.a = i;
            // Lost as the density surge builds and holds: front-loaded on the arrival (the wheels saturate within
            // minutes of a face-on pass once the density is up), spread over the ~13-h main phase.
            const double h2 = hash01(seed, i, 12);
            ev.t = arriveT + 3600.0 * (0.5 + 12.5 * h2 * h2);
            ev.seed = (uint32_t)(hash01(seed, i, 13) * 4294967295.0);
            out.push_back(ev);
            continue;
        }
        double p = alt < 650e3 ? 0.015
                   : alt < 1100e3 ? 0.015 + 0.035 * (alt - 650e3) / 450e3
                   : alt < 5000e3 ? 0.08
                                  : 0.12;
        const double si = std::sin(o.incl);
        p *= 0.7 + 0.6 * si * si;
        if (ty.massKg > 10000.0)
            p *= 0.1; // crewed stations: shielded, redundant
        if (hash01(seed, i, 1) >= p)
            continue;
        Event ev;
        ev.kind = EV_KILL;
        ev.origin = ORIGIN_SEED;
        ev.a = i;
        const double h2 = hash01(seed, i, 2);
        ev.t = hash01(seed, i, 3) < 0.85 ? arriveT + 3600.0 * (0.5 + 14.0 * h2 * h2)
                                         : arriveT + 86400.0 * (1.0 + 20.0 * h2); // latent failures
        ev.seed = (uint32_t)(hash01(seed, i, 4) * 4294967295.0);
        out.push_back(ev);
    }
    std::stable_sort(out.begin(), out.end(), [](const Event &a, const Event &b) { return a.t < b.t; });
    return out;
}

// ── The compact engine event log (2026-10-28) ────────────────────────────────────────────────────────────────────
namespace
{
void putVar(std::vector<uint8_t> &o, uint64_t v)
{
    while (v >= 0x80)
    {
        o.push_back((uint8_t)(v | 0x80));
        v >>= 7;
    }
    o.push_back((uint8_t)v);
}
bool getVar(const std::vector<uint8_t> &b, size_t &p, size_t end, uint64_t &v)
{
    v = 0;
    for (int sh = 0; sh < 64; sh += 7)
    {
        if (p >= end)
            return false;
        const uint8_t c = b[p++];
        v |= (uint64_t)(c & 0x7F) << sh;
        if (!(c & 0x80))
            return true;
    }
    return false;
}
uint64_t zig(int64_t v) { return ((uint64_t)v << 1) ^ (uint64_t)(v >> 63); }
int64_t unzig(uint64_t v) { return (int64_t)(v >> 1) ^ -(int64_t)(v & 1); }

// A step's grid-hit targets, sorted: their gaps are close to geometric, so Rice coded (parameter k per step: the
// quotient in unary, k low bits), a quotient of 32 or more escaped to the raw 32-bit value. Byte aligned per step.
struct BitOut
{
    std::vector<uint8_t> &o;
    uint64_t acc = 0;
    int n = 0;
    void put(uint64_t v, int bits)
    {
        for (int b = 0; b < bits; ++b)
        {
            acc |= ((v >> b) & 1ull) << n;
            if (++n == 8)
            {
                o.push_back((uint8_t)acc);
                acc = 0;
                n = 0;
            }
        }
    }
    void flush()
    {
        if (n > 0)
            o.push_back((uint8_t)acc);
        acc = 0;
        n = 0;
    }
};
struct BitIn
{
    const std::vector<uint8_t> &b;
    size_t &p;
    size_t end;
    int n = 0;
    bool bad = false;
    uint64_t get(int bits)
    {
        uint64_t v = 0;
        for (int k = 0; k < bits; ++k)
        {
            if (p >= end)
            {
                bad = true;
                return v;
            }
            v |= (uint64_t)((b[p] >> n) & 1u) << k;
            if (++n == 8)
            {
                n = 0;
                ++p;
            }
        }
        return v;
    }
    void align()
    {
        if (n > 0)
        {
            n = 0;
            ++p;
        }
    }
};
int riceK(const std::vector<uint32_t> &sorted)
{
    if (sorted.empty())
        return 0;
    // The mean gap, leaving out the jump from the roster's references to the pool's (bit 31): escaped anyway.
    double sum = 0.0, n = 0.0;
    uint32_t prev = 0;
    for (uint32_t a : sorted)
    {
        const uint32_t g = a - prev;
        prev = a;
        if (g < (1u << 24))
        {
            sum += g;
            n += 1.0;
        }
    }
    const double mean = n > 0.0 ? sum / n : 1.0;
    int k = 0;
    while (k < 30 && (double)(1ull << (k + 1)) <= mean * 0.69)
        ++k;
    return k;
}
void putRice(BitOut &bo, uint32_t gap, int k)
{
    const uint64_t q = (uint64_t)gap >> k;
    if (q >= 32)
    {
        bo.put(0xFFFFFFFFull, 32);
        bo.put(gap, 32);
        return;
    }
    bo.put((1ull << q) - 1ull, (int)q);
    bo.put(0, 1);
    bo.put(gap & ((1ull << k) - 1ull), k);
}
uint32_t getRice(BitIn &bi, int k)
{
    uint64_t q = 0;
    while (q < 32 && bi.get(1) == 1)
        ++q;
    if (q >= 32)
        return (uint32_t)bi.get(32);
    return (uint32_t)((q << k) | bi.get(k));
}
bool sameBits(const void *a, const void *b, size_t n) { return std::memcmp(a, b, n) == 0; }
bool canonLess(const Event &x, const Event &y) { return x.t != y.t ? x.t < y.t : (x.a != y.a ? x.a < y.a : x.b < y.b); }
} // namespace

bool packEngineEvents(const World &w, const EventLog &events, std::vector<uint8_t> &out, double tBefore)
{
    std::vector<uint8_t> head, grid, pair, raw;
    uint64_t nSteps = 0, nEng = 0;
    int64_t prevK = 0;
    std::vector<uint32_t> ga;
    std::vector<std::pair<uint32_t, uint32_t>> pb;
    // (2026-10-29) Streamed one step's run at a time (the log's events are rebuilt on read: a list of every engine event
    // held ~2.4 GB of copies at day 1100). A run = the consecutive engine events (in log order) of one step.
    std::vector<Event> run;
    auto flush = [&]() {
        if (run.empty())
            return;
        const int64_t K = w.stepIndex(w.stepStart(run[0].t));
        const double t0 = w.s.epoch + (double)K * w.s.stepS, t1 = t0 + w.s.stepS;
        const uint64_t gseed = gridSeedOf((uint64_t)K);
        bool ok = true;
        ga.clear();
        pb.clear();
        for (size_t k = 0; k < run.size() && ok; ++k)
        {
            const Event &e = run[k];
            if (e.kind != EV_COLLISION || e.a == kNoRef || e.b == kNoRef)
            {
                ok = false;
                break;
            }
            const Event r = engineEventOf(t0, t1, (uint64_t)K, e.a, e.b);
            ok = sameBits(&r.t, &e.t, 8) && r.seed == e.seed && sameBits(&r.sampleDt, &e.sampleDt, 4);
            if (ok && e.b == kSmallRef)
            {
                const float m = gridProjectileMass(w.s, gseed, e.a);
                ok = sameBits(&m, &e.mProj, 4);
                ga.push_back(e.a);
            }
            else if (ok)
                pb.push_back({e.a, e.b});
        }
        putVar(head, zig(K - prevK));
        prevK = K;
        if (ok)
        {
            std::sort(ga.begin(), ga.end());
            std::sort(pb.begin(), pb.end());
            putVar(head, ga.size());
            putVar(head, pb.size());
            putVar(head, 0);
            if (!ga.empty())
            {
                const uint32_t c = gridHitsCheck(run.data(), run.size());
                for (int q = 0; q < 4; ++q)
                    head.push_back((uint8_t)(c >> (8 * q)));
                const int k = riceK(ga);
                head.push_back((uint8_t)k);
                BitOut bo{grid};
                uint32_t prevA = 0;
                for (uint32_t a : ga)
                {
                    putRice(bo, a - prevA, k);
                    prevA = a;
                }
                bo.flush();
            }
            uint32_t prev = 0;
            for (const auto &ab : pb)
            {
                putVar(pair, ab.first - prev);
                prev = ab.first;
                putVar(pair, ab.second);
            }
        }
        else
        {
            putVar(head, 0);
            putVar(head, 0);
            putVar(head, run.size());
            for (const Event &e : run)
            {
                const uint8_t *p = (const uint8_t *)&e;
                raw.insert(raw.end(), p, p + sizeof(Event));
            }
        }
        ++nSteps;
        nEng += run.size();
        run.clear();
    };
    int64_t runK = 0;
    for (size_t i = 0; i < events.size(); ++i)
    {
        const EventLog::Core &c = events.core(i);
        if (((c.kc >> 3) & 3u) != ORIGIN_ENGINE)
            continue;
        if ((c.fl & EventLog::kSpill) && World::derived(events.spill(i)))
            continue; // (what followed inside the clusters: every replay makes it again)
        const Event e = w.keyOf(events[i]);
        if (e.t >= tBefore)
            continue;
        const int64_t K = w.stepIndex(w.stepStart(e.t));
        if (!run.empty() && K != runK)
            flush();
        runK = K;
        run.push_back(e);
    }
    flush();
    out.clear();
    auto u64 = [&](uint64_t v) {
        for (int q = 0; q < 8; ++q)
            out.push_back((uint8_t)(v >> (8 * q)));
    };
    u64(nSteps);
    u64(nEng);
    u64(head.size());
    u64(grid.size());
    u64(pair.size());
    u64(raw.size());
    out.insert(out.end(), head.begin(), head.end());
    out.insert(out.end(), grid.begin(), grid.end());
    out.insert(out.end(), pair.begin(), pair.end());
    out.insert(out.end(), raw.begin(), raw.end());
    return true;
}

bool EngineEventReader::open(std::vector<uint8_t> &&rawIn, std::string *why)
{
    buf = std::move(rawIn);
    stepsLeft = 0;
    auto fail = [&](const char *m) {
        if (why)
            *why = m;
        stepsLeft = 0;
        return false;
    };
    if (buf.size() < 48)
        return fail("short header");
    uint64_t v[6];
    for (int k = 0; k < 6; ++k)
    {
        v[k] = 0;
        for (int q = 0; q < 8; ++q)
            v[k] |= (uint64_t)buf[(size_t)k * 8 + q] << (8 * q);
    }
    if (48 + v[2] + v[3] + v[4] + v[5] != buf.size() || v[5] % sizeof(Event) != 0)
        return fail("section sizes");
    pHead = 48;
    pGrid = pHead + v[2];
    pPair = pGrid + v[3];
    pRaw = pPair + v[4];
    stepsLeft = v[0];
    evLeft = v[1];
    nextStep = 0;
    if (stepsLeft > 0 && !readHead())
        return fail("step header");
    return true;
}

bool EngineEventReader::readHead()
{
    uint64_t d = 0;
    if (!getVar(buf, pHead, pGrid, d))
        return false;
    nextStep += unzig(d);
    if (!getVar(buf, pHead, pGrid, curGrid) || !getVar(buf, pHead, pGrid, curPair) || !getVar(buf, pHead, pGrid, curRaw))
        return false;
    curCheck = 0;
    curK = 0;
    if (curGrid > 0)
    {
        if (pHead + 5 > pGrid)
            return false;
        for (int q = 0; q < 4; ++q)
            curCheck |= (uint32_t)buf[pHead++] << (8 * q);
        curK = buf[pHead++];
        if (curK > 31)
            return false;
    }
    return true;
}

void EngineEventReader::next(const World &w, std::vector<Event> &out, uint32_t &check, bool &hasCheck)
{
    out.clear();
    if (stepsLeft == 0)
        return;
    const int64_t K = nextStep;
    const double t0 = w.s.epoch + (double)K * w.s.stepS, t1 = t0 + w.s.stepS;
    uint64_t prev = 0, d = 0;
    {
        BitIn bi{buf, pGrid, pPair};
        for (uint64_t k = 0; k < curGrid && !bi.bad; ++k)
        {
            prev += getRice(bi, curK);
            Event e = engineEventOf(t0, t1, (uint64_t)K, (uint32_t)prev, kSmallRef);
            e.pad = kEvNeedsGridDraw;
            out.push_back(e);
        }
        bi.align();
    }
    prev = 0;
    for (uint64_t k = 0; k < curPair; ++k)
    {
        uint64_t b = 0;
        getVar(buf, pPair, pRaw, d);
        prev += d;
        getVar(buf, pPair, pRaw, b);
        out.push_back(engineEventOf(t0, t1, (uint64_t)K, (uint32_t)prev, (uint32_t)b));
    }
    std::sort(out.begin(), out.end(), canonLess);
    for (uint64_t k = 0; k < curRaw && pRaw + sizeof(Event) <= buf.size(); ++k)
    {
        Event e;
        std::memcpy(&e, buf.data() + pRaw, sizeof(Event));
        pRaw += sizeof(Event);
        out.push_back(e);
    }
    hasCheck = curRaw == 0 && curGrid > 0;
    check = curCheck;
    evLeft -= std::min<uint64_t>(evLeft, out.size());
    --stepsLeft;
    if (stepsLeft > 0 && !readHead())
        stepsLeft = 0;
}

// (2026-10-28) Memory by structure (harness `kessler mem`). Vectors by capacity; maps / deques with a node estimate.
void World::memReport(std::vector<std::pair<std::string, double>> &out) const
{
    auto vb = [](const auto &v) { return (double)v.capacity() * sizeof(v[0]); };
    out.push_back({"world.roster", vb(roster) + vb(types)});
    out.push_back({"world.roster_seconds", vb(rosterDead) + vb(rosterEnd) + vb(rosterDecay) + vb(law) + vb(contacts) + vb(rosterBorn) + vb(rosterGone)});
    out.push_back({"world.pool", vb(pool)});
    out.push_back({"world.pool_gen_free_heap", vb(poolGen) + vb(poolFree) + vb(releaseHeap)});
    out.push_back({"world.events", (double)events.bytes()});
    out.push_back({"world.grid", vb(grid.cnt) + vb(grid.massG)});
    double db = 0.0;
    for (const auto &kv : deathBuckets)
        db += vb(kv.second.cnt) + vb(kv.second.massG) + 64.0;
    out.push_back({"world.death_buckets", db});
    {
        // (what a sparse form would take: 8 B index + 8 B value per non-zero cell)
        double nz = 0.0;
        for (const auto &kv : deathBuckets)
        {
            for (int64_t v : kv.second.cnt)
                nz += v != 0;
            for (int64_t v : kv.second.massG)
                nz += v != 0;
        }
        out.push_back({"world.death_buckets_if_sparse", nz * 16.0});
    }
    out.push_back({"world.outbox", vb(smallStreams) + vb(poolChanges) + vb(rosterChanged)});
    out.push_back({"world.checkpoints", vb(checkpoints)});
    out.push_back({"world.journal", (double)journal.size() * sizeof(JEntry)});
    out.push_back({"world.lifetime_table", vb(lifeTab)});
    out.push_back({"world.touch", vb(poolTouch) + vb(rosterTouch)});
    out.push_back({"world.dep_queue", vb(depQueue)});
}
} // namespace kessler
