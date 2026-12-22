// Photo mode, points mirrored in water (2026-12-21): the satellites, stars and planets as the lake or sea in the frame
// shows them. docs/subsystems/photo-mode.md "Points mirrored in water".
//
// A source's light reaches the eye from every wave facet tilted so as to mirror it: an ellipse on the water, 2 sigma high
// and 2 sigma sin(depression) wide for a slope sd sigma. It is drawn as N facet splats whose slopes are drawn from the
// wave field's own distribution (sat_sky.frag's tap gives the slope variance and marks the water, SceneHook), each an
// ordinary Gaussian instance of the exposure: it builds up, saturates and streaks as the direct light does. The splats'
// light sums to the source's x Fresnel, whatever the spread.

#include "SatelliteSimPhoto.h"

using namespace satphoto;

namespace
{
constexpr double kStarLimitV = 5.5;      // fainter ones, spread over the facets, are under the water's own light
constexpr double kFadeLoM = 2.0e4, kFadeHiM = 4.0e4; // the eye's height: above, the sea is rough and curved, nothing shows

double fresnelWater(double c) // unpolarised, n = 1.333
{
    c = std::clamp(c, 0.0, 1.0);
    const double g = std::sqrt(1.333 * 1.333 - 1.0 + c * c);
    const double a = (g - c) / (g + c), b = (c * (g + c) - 1.0) / (c * (g - c) + 1.0);
    return 0.5 * a * a * (1.0 + b * b);
}
// Smith's masking for a Gaussian surface (Walter's rational fit), alpha^2 = the total slope variance.
double smithG1(double c, double s2)
{
    const double a = c / std::sqrt(std::max(s2 * (1.0 - c * c), 1e-12));
    return a < 1.6 ? (3.535 * a + 2.181 * a * a) / (1.0 + 2.276 * a + 2.577 * a * a) : 1.0;
}
struct Rng
{
    uint32_t s;
    double u()
    {
        s = s * 747796405u + 2891336453u;
        uint32_t w = ((s >> ((s >> 28u) + 4u)) ^ s) * 277803737u;
        return ((double)((w >> 22u) ^ w) + 0.5) / 4294967296.0;
    }
};
} // namespace

double SatelliteSim::PhotoState::mirrorCosCull(double tanHalfDiag) const
{
    // The field + 2 sigma of the facets' turn (2 sigma each) at most 25 degrees.
    const double spread = std::min(4.0 * std::sqrt(0.5 * mirrorS2), 25.0 * kRadP);
    return std::cos(std::min(std::atan(tanHalfDiag) + spread, 89.0 * kRadP));
}

void SatelliteSim::PhotoState::mirrorPrepare()
{
    double s2 = 0.0;
    mirrorS2 = (wantMirror && obsR - satphot::kEarthRadiusM < kFadeHiM && sceneHasWater(s2, mirrorH)) ? s2 : 0.0;
}

// One source over one sub-step: at p0 -> p1 (ECI metres; far = unit directions), e = its electrons in it as the eye would
// take them from the sky, b0 / b1 the sensor's axes at the two ends.
void SatelliteSim::PhotoState::mirrorEmit(const Basis &b0, const Basis &b1, const ObsFrame &fr, const glm::dmat3 &mask,
                                          const glm::dvec3 &p0, const glm::dvec3 &p1, bool far, const double e[3], double dt,
                                          double extK, uint32_t seed)
{
    const double h = mirrorH, Rw = glm::length(fr.obsEci) - h; // the water's own sphere (a lake has its own level)
    const double fade = 1.0 - std::clamp((h - kFadeLoM) / (kFadeHiM - kFadeLoM), 0.0, 1.0);
    const double sig = std::sqrt(0.5 * mirrorS2);
    // The view ray whose facet (slopes a along the view, b across) mirrors the source: light from l off a facet of normal n
    // reaches the eye along l - 2 (l.n) n. The local vertical is the water's own there, found by iterating the hit point.
    auto trace = [&](const glm::dvec3 &p, double a, double b, glm::dvec3 &d, glm::dvec3 &l, glm::dvec3 &hit, double &cosI, double &cosV) {
        glm::dvec3 up = fr.ez;
        l = far ? p : glm::normalize(p - fr.obsEci);
        const int its = h < 2000.0 ? 2 : 5;
        for (int i = 0; i < its; ++i)
        {
            glm::dvec3 f = l - up * glm::dot(l, up);
            const double fl = glm::length(f);
            f = fl > 1e-6 ? f / fl : fr.ex;
            const glm::dvec3 n = glm::normalize(up + f * a + glm::cross(up, f) * b);
            cosI = glm::dot(l, n);
            if (cosI <= 1e-4) return false;
            d = l - n * (2.0 * cosI);
            const double od = glm::dot(fr.obsEci, d);
            const double disc = od * od - h * (2.0 * Rw + h);
            if (od >= 0.0 || disc <= 0.0) return false;
            hit = fr.obsEci + d * (-od - std::sqrt(disc));
            up = glm::normalize(hit);
            if (!far) l = glm::normalize(p - hit);
        }
        cosV = -glm::dot(d, up);
        return cosV > 1e-4 && glm::dot(l, up) > 0.0;
    };
    glm::dvec3 d, l, hit;
    double cosI, cosV;
    if (!trace(p0, 0.0, 0.0, d, l, hit, cosI, cosV)) return;
    // What the scene hides of the source as the water sees it (terrain, clouds; outside the render nothing is known).
    // With the land marched (sceneWaterLand) each facet's own water point knows its skyline: more exact than the mask, which
    // is the view from the eye, and there off the frame as well. The mask gives the clouds alone then.
    int cls = 0;
    double tr = sceneTransmitM(mask, l, &cls) * fade;
    if (sceneWaterLand && cls == 1) tr = fade;
    if (tr <= 0.0) return;
    const double sinD = std::max(cosV, 0.05);
    const double fpx = focalPx() / std::max(std::pow(glm::dot(d, glm::normalize(b0.z)), 2.0), 0.2);
    const double wide = 2.0 * sig * sinD * fpx; // the ellipse's sd across, px
    const double kern = std::hypot(std::max(sigmaPx, 0.45), 0.6 * wide);
    // As many images as facets show: one per ~4 m of the column on the water (2 sigma each way), at most 2.5 / sin(depression).
    const double colM = 4.0 * sig * glm::length(hit - fr.obsEci) / sinD;
    const int N = std::clamp((int)std::ceil(std::min(2.5 / sinD, colM / 4.0)), 2, 28);
    Rng g{seed * 0x9E3779B9u + 0x7F4A7C15u};
    g.u();
    for (int k = 0; k < N; ++k)
    {
        const double r = sig * std::sqrt(-2.0 * std::log(g.u())), ph = 2.0 * kPiP * g.u();
        const double a = r * std::cos(ph), b = 0.8 * r * std::sin(ph); // (the kernel is the rest of the width)
        glm::dvec3 d1, l1, hit1;
        double c1, v1;
        if (!trace(p0, a, b, d, l, hit, cosI, cosV) || !trace(p1, a, b, d1, l1, hit1, c1, v1)) continue;
        double landE = 0.0;
        const double w = sceneWater(mask, glm::normalize(d + d1), &landE);
        if (w <= 0.0 || (sceneWaterLand && std::asin(std::clamp(glm::dot(l, glm::normalize(hit)), -1.0, 1.0)) < landE)) continue;
        double x0, y0, x1, y1;
        if (!pixelOf(b0, d, x0, y0) || !pixelOf(b1, d1, x1, y1)) continue;
        const double R = 4.0 * kern + 2.0;
        if (std::max(x0, x1) < -R || std::min(x0, x1) > tw + R || std::max(y0, y1) < -R || std::min(y0, y1) > th + R) continue;
        // The facets' share: Fresnel x their area toward the eye over the surface's, x the waves' masking.
        const double nz = 1.0 / std::sqrt(1.0 + a * a + b * b);
        const double air = std::pow(10.0, -0.4 * atmExtinctionMag(fr.obsEci, d, glm::length(hit - fr.obsEci), extK));
        const double q = tr * w * air * fresnelWater(cosI) * std::min(cosI / (cosV * nz), 4.0) * smithG1(cosV, mirrorS2) / N;
        GpuSensorInst gi;
        gi.seg = glm::vec4((float)x0, (float)y0, (float)x1, (float)y1);
        gi.flux = glm::vec4((float)(e[0] * q), (float)(e[1] * q), (float)(e[2] * q), (float)kern);
        queue.push_back(gi);
        ++mirrorInst;
    }
    (void)dt;
}

// A satellite's image from the sensor pass (sat_orbit.comp SENSOR_MIRROR): xi, eta = its direction mirrored about the
// observer's horizon, so mirroring it again gives the satellite.
void SatelliteSim::PhotoState::mirrorSat(const GpuSensorRec &r0, const GpuSensorRec &r1, double ta, double tb, uint32_t j)
{
    if (mirrorS2 <= 0.0) return;
    const photo::Instrument &I = cur();
    const double tm = 0.5 * (ta + tb), dt = tb - ta;
    const Basis b0 = basisAt(ta), b1 = basisAt(tb);
    const ObsFrame fm = obsFrameAt(obsU, obsR, tm);
    auto posOf = [&](const GpuSensorRec &r, const Basis &b, double t) {
        const ObsFrame f = obsFrameAt(obsU, obsR, t);
        const glm::dvec3 m = glm::normalize(b.z + b.x * (double)r.xi + b.y * (double)r.eta);
        return f.obsEci + (m - f.ez * (2.0 * glm::dot(m, f.ez))) * (double)r.rangeM;
    };
    const double flare = 0.5 * ((double)r0.flare + (double)r1.flare);
    const double vmag = 6.0 - 2.5 * std::log10(std::max(flare, 1e-30) / 0.008);
    double e[3] = {0, 0, 0};
    for (int b = 0; b < bands(); ++b)
        e[b] = I.pointElectronsPerSec(vmag + photo::bandMagFromV(I.bands[(size_t)b].name, 0.0, photo::kSolarBV), b) * dt;
    mirrorEmit(b0, b1, fm, sceneMaskAt(tm), posOf(r0, b0, ta), posOf(r1, b1, tb), false, e, dt, extinction ? mirrorExtK : 0.0,
               (r1.satIdx & ~kMirrorBit) * 31u + j * 7919u + (uint32_t)(int64_t)std::llround(ta * 16.0));
}

// The stars and planets: up to four sub-steps a batch, each with its own facets.
struct SatelliteSim::PhotoState::MirrorSource final : SourceProvider
{
    const char *name() const override { return "mirror"; }
    void addBatch(SatelliteSim &sim, SourceBatch &b) override
    {
        PhotoState &P = *sim.photo_;
        P.mirrorExtK = (double)sim.extinctionCoeff;
        P.mirrorPrepare();
        if (P.mirrorS2 <= 0.0) return;
        const size_t n = b.tb.size() - 1, parts = std::min<size_t>(n, 4);
        const double cosM = P.mirrorCosCull(std::tan(std::min(b.fieldRadiusRad, 1.5)));
        const uint32_t tick = (uint32_t)(int64_t)std::llround(b.tb[0] * 16.0);
        std::vector<glm::dmat3> mask(parts);
        for (size_t k = 0; k < parts; ++k) mask[k] = P.sceneMaskAt(0.5 * (b.tb[n * k / parts] + b.tb[n * (k + 1) / parts]));
        auto add = [&](const glm::dvec3 &e, const double rate[3], uint32_t id) {
            const double up = glm::dot(e, b.obsMid.ez);
            if (up <= 0.0 || glm::dot(e - b.obsMid.ez * (2.0 * up), b.basisMid.z) < cosM) return;
            const double tr = std::pow(10.0, -0.4 * atmExtinctionMag(b.obsMid.obsEci, e, 0.0, b.extinctionCoeff));
            for (size_t k = 0; k < parts; ++k)
            {
                const size_t j0 = n * k / parts, j1 = n * (k + 1) / parts;
                const double dt = b.tb[j1] - b.tb[j0];
                const double el[3] = {rate[0] * tr * dt, rate[1] * tr * dt, rate[2] * tr * dt};
                P.mirrorEmit(b.B[j0], b.B[j1], b.obsMid, mask[k], e, e, true, el, dt, b.extinctionCoeff, id * 131u + tick + (uint32_t)k);
            }
        };
        if (P.wantStars)
            for (size_t i = 0; i < P.starEci.size() && i < sim.starInfo_.size(); ++i)
            {
                if (sim.starInfo_[i].vmag > kStarLimitV) continue;
                const double r[3] = {P.starRate[i][0], P.starRate[i][1], P.starRate[i][2]};
                add(P.starEci[i], r, (uint32_t)i);
            }
        if (P.wantPlanets && sim.showPlanets)
            for (int p = 0; p < kPlanetCount; ++p)
            {
                const PlanetState &ps = sim.planetStates[p];
                const double len = glm::length(ps.geoEci);
                const double v = planetApparentMagnitude((PlanetId)p, ps.sunDistAU, ps.distanceAU, ps.phaseAngleDeg, sim.planetView[p].sinRingB);
                if (len <= 0.0 || v > kStarLimitV) continue;
                double r[3] = {0, 0, 0};
                for (int k = 0; k < b.bands; ++k) r[k] = b.rate(v, 0.85, k);
                add(ps.geoEci / len, r, 0x40000000u + (uint32_t)p);
            }
    }
};

void SatelliteSim::PhotoState::registerMirrorSource()
{
    satphoto::registerSourceProvider(std::make_shared<MirrorSource>());
}
