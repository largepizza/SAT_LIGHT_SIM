// SatPhotometry — see SatPhotometry.h for the overview.
#include "SatPhotometry.h"

#include <algorithm>
#include <cmath>

using namespace satphot;

// ── Time and frame helpers ────────────────────────────────────────────────────────────────────
double earthRotationAngle(double tJ2000)
{
    // Split so the large product keeps its precision: whole days rotate by 360.98564736629 deg each.
    const double days = std::floor(tJ2000 / 86400.0), sec = tJ2000 - days * 86400.0;
    const double turns = std::fmod(days * (0.98564736629 / 360.0), 1.0);
    return std::fmod(kGmstJ2000Rad + turns * 2.0 * kPi + kOmegaEarth * sec, 2.0 * kPi);
}

glm::dvec3 sunDirEciAt(double tJ2000)
{
    // Low-accuracy Astronomical Almanac solar position (~0.01°), ecliptic → equatorial.
    const double deg = kPi / 180.0;
    double d = tJ2000 / 86400.0;
    double L = std::fmod(280.46 + 0.9856474 * d, 360.0);
    double g = std::fmod(357.528 + 0.9856003 * d, 360.0) * deg;
    double lambda = (L + 1.915 * std::sin(g) + 0.020 * std::sin(2.0 * g)) * deg;
    double eps = (23.439 - 0.0000004 * d) * deg;
    return glm::normalize(glm::dvec3(std::cos(lambda), std::sin(lambda) * std::cos(eps),
                                     std::sin(lambda) * std::sin(eps)));
}

double sunDistAuAt(double tJ2000)
{
    const double g = std::fmod(357.528 + 0.9856003 * (tJ2000 / 86400.0), 360.0) * (kPi / 180.0);
    return 1.00014 - 0.01671 * std::cos(g) - 0.00014 * std::cos(2.0 * g);
}

glm::dvec3 moonGeoEciAt(double tJ2000)
{
    const double deg = kPi / 180.0;
    const double d = tJ2000 / 86400.0, T = d / 36525.0;
    auto ang = [&](double a0, double rate) { return std::fmod(a0 + rate * T, 360.0) * deg; };
    const double Lp = std::fmod(218.3164477 + 481267.88123421 * T, 360.0);
    const double D = ang(297.8501921, 445267.1114034), M = ang(357.5291092, 35999.0502909);
    const double Mp = ang(134.9633964, 477198.8675055), F = ang(93.2720950, 483202.0175233);
    const double E = 1.0 - 0.002516 * T;
    using std::sin;
    using std::cos;
    const double lon = Lp + 1e-6 * (6288774 * sin(Mp) + 1274027 * sin(2 * D - Mp) + 658314 * sin(2 * D)
        + 213618 * sin(2 * Mp) - 185116 * E * sin(M) - 114332 * sin(2 * F) + 58793 * sin(2 * D - 2 * Mp)
        + 57066 * E * sin(2 * D - M - Mp) + 53322 * sin(2 * D + Mp) + 45758 * E * sin(2 * D - M)
        - 40923 * E * sin(M - Mp) - 34720 * sin(D) - 30383 * E * sin(M + Mp) + 15327 * sin(2 * D - 2 * F));
    const double lat = 1e-6 * (5128122 * sin(F) + 280602 * sin(Mp + F) + 277693 * sin(Mp - F)
        + 173237 * sin(2 * D - F) + 55413 * sin(2 * D - Mp + F) + 46271 * sin(2 * D - Mp - F) + 32573 * sin(2 * D + F));
    const double rKm = 385000.56 + 1e-3 * (-20905355 * cos(Mp) - 3699111 * cos(2 * D - Mp) - 2955968 * cos(2 * D)
        - 569925 * cos(2 * Mp) + 48888 * E * cos(M) - 3149 * cos(2 * F) + 246158 * cos(2 * D - 2 * Mp)
        - 152138 * E * cos(2 * D - M - Mp) - 170733 * cos(2 * D + Mp) - 204586 * E * cos(2 * D - M));
    const double l = lon * deg, b = lat * deg, eps = (23.439 - 0.0000004 * d) * deg;
    const double x = cos(b) * cos(l), y = cos(b) * sin(l), z = sin(b);
    return rKm * 1000.0 * glm::dvec3(x, y * cos(eps) - z * sin(eps), y * sin(eps) + z * cos(eps));
}

glm::dvec3 observerEciAt(glm::dvec3 obsDirEcef, double radiusM, double tJ2000)
{
    // Earth-fixed → ECI is a rotation about Z by the Earth rotation angle.
    glm::dvec3 d = glm::normalize(obsDirEcef);
    double th = earthRotationAngle(tJ2000);
    double c = std::cos(th), s = std::sin(th);
    return radiusM * glm::dvec3(c * d.x - s * d.y, s * d.x + c * d.y, d.z);
}

// ── Orbit (mirror of sat_orbit.comp's satEciAt / processSatellite orbit block) ────────────────
// Keplerian pool record (sat_orbit.comp keplerState): M = M0 + n t, argp and raan linear in t.
static SatOrbitState keplerStateAt(const SatOrbitElems &e, double tJ2000)
{
    const double twoPi = 2.0 * kPi;
    const double M = std::fmod(e.u0 + e.meanMot * tJ2000, twoPi);
    const double w = std::fmod(e.argp + e.argpDot * tJ2000, twoPi);
    const double O = std::fmod(e.raan + e.raanDot * tJ2000, twoPi);
    double E = M + e.ecc * std::sin(M);
    for (int k = 0; k < 8; ++k)
        E -= (E - e.ecc * std::sin(E) - M) / (1.0 - e.ecc * std::cos(E));
    const double cE = std::cos(E), sE = std::sin(E), sq = std::sqrt(std::max(0.0, 1.0 - e.ecc * e.ecc));
    const double a = e.rSatM;
    const double x = a * (cE - e.ecc), y = a * sq * sE;
    const double n0 = std::sqrt(kGM / (a * a * a));
    const double k = a * n0 / (1.0 - e.ecc * cE);
    const double cO = std::cos(O), sO = std::sin(O), cw = std::cos(w), sw = std::sin(w);
    const double ci = std::cos(e.incl), si = std::sin(e.incl);
    const glm::dvec3 P(cw * cO - sw * sO * ci, cw * sO + sw * cO * ci, sw * si);
    const glm::dvec3 Q(-sw * cO - cw * sO * ci, -sw * sO + cw * cO * ci, cw * si);
    SatOrbitState st;
    st.posEci = x * P + y * Q;
    st.velEci = (-k * sE) * P + (k * sq * cE) * Q;
    st.nadir = -glm::normalize(st.posEci);
    st.velocity = glm::normalize(st.velEci);
    st.tumbleAngle = e.tumblePhase + e.tumbleRate * tJ2000;
    return st;
}

SatOrbitState satOrbitStateAt(const SatOrbitElems &e, double tJ2000)
{
    if (e.kepler)
        return keplerStateAt(e, tJ2000);
    if (e.fixedState)
    {
        // Clamped: a stale record must not fly off along its last tangent.
        const double dt = std::clamp(tJ2000 - e.fixT0, -30.0, 30.0);
        SatOrbitState st;
        st.posEci = e.fixPos + e.fixVel * dt + 0.5 * e.fixAcc * dt * dt;
        st.velEci = e.fixVel + e.fixAcc * dt;
        st.nadir = -glm::normalize(st.posEci);
        const double vl = glm::length(st.velEci);
        st.velocity = vl > 1e-6 ? st.velEci / vl : glm::dvec3(1.0, 0.0, 0.0);
        if (glm::length(e.fixAxis) > 0.5)
            st.velocity = glm::normalize(e.fixAxis);
        st.tumbleAngle = e.tumblePhase + e.tumbleRate * tJ2000; // (0 for a transient: no tumble)
        return st;
    }
    const double twoPi = 2.0 * kPi;
    double n = e.meanMot > 0.0 ? e.meanMot : std::sqrt(kGM / (e.rSatM * e.rSatM * e.rSatM));
    double u = std::fmod(e.u0 + n * tJ2000, twoPi);
    double raan = e.sso ? std::fmod(e.raan + kSSOPrecRate * (tJ2000 - e.raanAnchorT), twoPi) : e.raan;
    double cosU = std::cos(u), sinU = std::sin(u);
    double cosR = std::cos(raan), sinR = std::sin(raan);
    double cosI = std::cos(e.incl), sinI = std::sin(e.incl);

    SatOrbitState st;
    st.posEci = e.rSatM * glm::dvec3(cosR * cosU - sinR * sinU * cosI,
                                     sinR * cosU + cosR * sinU * cosI,
                                     sinU * sinI);
    st.nadir = -glm::normalize(st.posEci);
    // d(position)/du — unit length for a circular orbit.
    st.velocity = glm::dvec3(-sinU * cosR - cosU * cosI * sinR,
                             -sinU * sinR + cosU * cosI * cosR,
                             cosU * sinI);
    st.velEci = st.velocity * (n * e.rSatM);
    if (e.formation)
    {
        // Clohessy-Wiltshire relative orbit about the centre (sat_orbit.comp formationOffset). The
        // velocity stays the centre's along-track unit vector, as on the GPU (the relative speed is
        // ~n x rho, < 1 m/s: 1e-4 rad of attitude).
        const glm::dvec3 rHat = st.posEci / e.rSatM;
        const glm::dvec3 hHat(sinI * sinR, -sinI * cosR, cosI);
        const double x = e.formP * cosU - e.formQ * sinU;
        const double y = -2.0 * (e.formP * sinU + e.formQ * cosU);
        st.posEci += x * rHat + y * st.velocity + (e.formK * x) * hHat;
        st.nadir = -glm::normalize(st.posEci);
        // d/dt of the offset (theta' = n): the member's own relative velocity, cm/s to m/s.
        const double xd = -n * (e.formP * sinU + e.formQ * cosU);
        const double yd = -2.0 * n * (e.formP * cosU - e.formQ * sinU);
        st.velEci += xd * rHat + yd * st.velocity + (e.formK * xd) * hHat;
    }
    st.tumbleAngle = e.tumblePhase + e.tumbleRate * tJ2000;
    return st;
}

// ── Earthshine ────────────────────────────────────────────────────────────────────────────────
void earthshineExact(double rOverD, double cosSunZenith, double &irradiance, double &tiltRad, int n, double *sh)
{
    // Units of Earth radii; satellite on +z at r, Sun in the x-z plane at zenith angle Z (as seen from
    // the sub-satellite point). A ground point at colatitude λ (from the sub-satellite point) and
    // azimuth φ: Sun cosine μ0 = a + b·cos φ with a = cos λ cos Z, b = sin λ sin Z; distance d and
    // emission cosine μ depend on λ only. Integrating over φ where μ0 > 0 (|φ| < φ0):
    //   ∫ μ0 dφ = 2(a φ0 + b sin φ0),  ∫ μ0 cos φ dφ = 2a sin φ0 + b(φ0 + sin φ0 cos φ0),
    //   ∫ μ0 cos kφ dφ = 2a sin kφ0 / k + b(sin (k−1)φ0 / (k−1) + sin (k+1)φ0 / (k+1)),  k ≥ 2.
    // As seen from the satellite a ring point's direction has nadir cosine cz = (r − cos λ)/d and
    // sine sz = sin λ / d, at azimuth φ from the Sun's side; the radiance moments over the cap then
    // give the order-4 SH fit of the irradiance function (cosine-convolved: A0 = π, A1 = 2π/3,
    // A2 = π/4, A3 = 0, A4 = −π/24), in the polynomial form SatEarthLight::diffuse() evaluates.
    irradiance = 0.0;
    tiltRad = 0.0;
    if (sh)
        for (int k = 0; k < kEarthShTerms; ++k)
            sh[k] = 0.0;
    rOverD = std::clamp(rOverD, 1e-6, 1.0 - 1e-9);
    const double r = 1.0 / rOverD, lam0 = std::acos(rOverD);
    const double cosZ = std::clamp(cosSunZenith, -1.0, 1.0), sinZ = std::sqrt(1.0 - cosZ * cosZ);
    const double dl = lam0 / n;
    double ez = 0.0, ex = 0.0; // toward Earth's centre; toward the Sun's side
    double m[kEarthShTerms] = {}; // ∫L·P_k over the cap (the polynomials of SatEarthLight::sh)
    for (int i = 0; i < n; ++i)
    {
        const double lam = (i + 0.5) * dl, cl = std::cos(lam), sl = std::sin(lam);
        const double a = cl * cosZ, b = sl * sinZ;
        double phi0;
        if (b < 1e-15)
        {
            if (a <= 0.0)
                continue;
            phi0 = kPi;
        }
        else
        {
            const double c = -a / b;
            if (c >= 1.0)
                continue;
            phi0 = c <= -1.0 ? kPi : std::acos(c);
        }
        const double i0 = 2.0 * (a * phi0 + b * std::sin(phi0));
        const double i1 = 2.0 * a * std::sin(phi0) + b * (phi0 + std::sin(phi0) * std::cos(phi0));
        const double d2 = 1.0 + r * r - 2.0 * r * cl, d = std::sqrt(d2);
        const double mu = (r * cl - 1.0) / d; // emission cosine at the ground
        if (mu <= 0.0)
            continue;
        // (albedo/π)·μ0 radiance × dΩ = sin λ dλ dφ · μ / d², times the unit direction to the point.
        const double w = kEarthAlbedo / kPi * sl * mu / d2 * dl;
        const double cz = (r - cl) / d, sz = sl / d;
        ez += w * i0 * cz;
        ex += w * i1 * sz;
        if (sh)
        {
            auto ik = [&](int k) { // ∫ μ0 cos kφ dφ, k ≥ 2
                return 2.0 * a * std::sin(k * phi0) / k +
                       b * (std::sin((k - 1) * phi0) / (k - 1) + std::sin((k + 1) * phi0) / (k + 1));
            };
            const double i2 = ik(2), i3 = ik(3), i4 = ik(4);
            const double c2 = cz * cz, s2 = sz * sz;
            m[0] += w * i0;
            m[3] += w * i0 * (3.0 * c2 - 1.0);
            m[4] += w * i1 * sz * cz;
            m[5] += w * i2 * s2;
            m[6] += w * i0 * (35.0 * c2 * c2 - 30.0 * c2 + 3.0);
            m[7] += w * i1 * sz * cz * (7.0 * c2 - 3.0);
            m[8] += w * i2 * s2 * (7.0 * c2 - 1.0);
            m[9] += w * i3 * s2 * sz * cz;
            m[10] += w * i4 * s2 * s2;
        }
    }
    irradiance = std::hypot(ez, ex);
    tiltRad = irradiance > 0.0 ? std::atan2(ex, ez) : 0.0;
    if (sh)
    {
        // E(n) = Σ A_l L_lm Y_lm(n) with the real SH constants folded in (A_l·c_lm²): π/(4π) = 1/4,
        // (2π/3)·3/(4π) = 1/2, then for l = 2 5/64, 15/16, 15/64 and for l = 4 (A4 = −π/24)
        // −9/6144, −45/768, −45/1536, −315/768, −315/6144.
        sh[0] = 0.25 * m[0];
        sh[1] = 0.5 * ez;
        sh[2] = 0.5 * ex;
        sh[3] = 5.0 / 64.0 * m[3];
        sh[4] = 15.0 / 16.0 * m[4];
        sh[5] = 15.0 / 64.0 * m[5];
        sh[6] = -9.0 / 6144.0 * m[6];
        sh[7] = -45.0 / 768.0 * m[7];
        sh[8] = -45.0 / 1536.0 * m[8];
        sh[9] = -315.0 / 768.0 * m[9];
        sh[10] = -315.0 / 6144.0 * m[10];
    }
}

namespace
{
struct EarthLutTables
{
    std::vector<glm::vec2> vec;              // (ln irradiance, tilt)
    std::vector<std::array<float, kEarthShTerms>> sh; // SH coefficients / irradiance
};
const EarthLutTables &earthLutTables()
{
    static const EarthLutTables tables = [] {
        EarthLutTables t;
        t.vec.resize((size_t)kEarthLutLambda * kEarthLutCos);
        t.sh.resize(t.vec.size());
        for (int li = 0; li < kEarthLutLambda; ++li)
        {
            const double lamDeg =
                kEarthLutLambdaMinDeg + (kEarthLutLambdaMaxDeg - kEarthLutLambdaMinDeg) * li / (kEarthLutLambda - 1);
            const double rOverD = std::cos(lamDeg * kPi / 180.0);
            for (int ci = 0; ci < kEarthLutCos; ++ci)
            {
                double e, tilt, sh[kEarthShTerms];
                earthshineExact(rOverD, -1.0 + 2.0 * ci / (kEarthLutCos - 1), e, tilt, 512, sh);
                const double ln = e > 0.0 ? std::log(e) : (double)kEarthLutLnFloor;
                const size_t i = (size_t)li * kEarthLutCos + ci;
                t.vec[i] = glm::vec2((float)std::max(ln, (double)kEarthLutLnFloor), (float)tilt);
                for (int k = 0; k < kEarthShTerms; ++k)
                    t.sh[i][k] = e > 0.0 ? (float)(sh[k] / e) : 0.0f;
            }
        }
        return t;
    }();
    return tables;
}
} // namespace

const std::vector<glm::vec2> &earthshineLut()
{
    return earthLutTables().vec;
}

const std::vector<std::array<float, kEarthShTerms>> &earthshineShLut()
{
    return earthLutTables().sh;
}

void earthshineLookup(double rOverD, double cosSunZenith, double &irradiance, double &tiltRad, double *sh)
{
    // Mirror of earthshineAt() in sat_orbit.comp.
    const std::vector<glm::vec2> &t = earthshineLut();
    const double lamDeg = std::acos(std::clamp(rOverD, 0.0, 1.0)) * 180.0 / kPi;
    const double fl = std::clamp((lamDeg - kEarthLutLambdaMinDeg) / (kEarthLutLambdaMaxDeg - kEarthLutLambdaMinDeg) *
                                     (kEarthLutLambda - 1),
                                 0.0, (double)(kEarthLutLambda - 1));
    const double fc = std::clamp((cosSunZenith + 1.0) * 0.5 * (kEarthLutCos - 1), 0.0, (double)(kEarthLutCos - 1));
    const int l0 = std::min((int)fl, kEarthLutLambda - 2), c0 = std::min((int)fc, kEarthLutCos - 2);
    const double tl = fl - l0, tc = fc - c0;
    auto at = [&](int l, int c) { return glm::dvec2(t[(size_t)l * kEarthLutCos + c]); };
    const glm::dvec2 v = glm::mix(glm::mix(at(l0, c0), at(l0, c0 + 1), tc), glm::mix(at(l0 + 1, c0), at(l0 + 1, c0 + 1), tc), tl);
    irradiance = v.x <= kEarthLutLnFloor + 1.0 ? 0.0 : std::exp(v.x);
    tiltRad = v.y;
    if (sh)
    {
        const std::vector<std::array<float, kEarthShTerms>> &s = earthshineShLut();
        auto sa = [&](int l, int c, int k) { return (double)s[(size_t)l * kEarthLutCos + c][k]; };
        for (int k = 0; k < kEarthShTerms; ++k)
            sh[k] = irradiance * ((sa(l0, c0, k) * (1.0 - tc) + sa(l0, c0 + 1, k) * tc) * (1.0 - tl) +
                                   (sa(l0 + 1, c0, k) * (1.0 - tc) + sa(l0 + 1, c0 + 1, k) * tc) * tl);
    }
}

SatEarthLight earthshineLight(glm::dvec3 nadir, glm::dvec3 sun, double rOverD)
{
    SatEarthLight L;
    double tilt = 0.0;
    earthshineLookup(rOverD, glm::dot(-nadir, sun), L.E, tilt, L.sh);
    L.dir = earthshineDirection(nadir, sun, tilt);
    L.ez = nadir;
    const glm::dvec3 perp = sun - glm::dot(sun, nadir) * nadir;
    const double pl = glm::length(perp);
    // With the Sun on the axis the field is symmetric about it and any perpendicular will do.
    L.ex = pl > 1e-9 ? perp / pl : glm::normalize(glm::cross(nadir, std::abs(nadir.z) < 0.9 ? glm::dvec3(0, 0, 1)
                                                                                          : glm::dvec3(1, 0, 0)));
    const double cosRho = std::sqrt(std::max(0.0, 1.0 - rOverD * rOverD));
    const double alphaE = rOverD / (1.0 + cosRho); // tan(ρ/2)
    L.a2 = alphaE * alphaE;
    return L;
}

glm::dvec3 earthshineDirection(glm::dvec3 nadir, glm::dvec3 sun, double tiltRad)
{
    glm::dvec3 perp = sun - glm::dot(sun, nadir) * nadir;
    const double l = glm::length(perp);
    if (l < 1e-9)
        return nadir;
    return std::cos(tiltRad) * nadir + std::sin(tiltRad) * (perp / l);
}

// ── Atmospheric extinction (mirror of atmosphere.glsl) ────────────────────────────────────────
namespace
{
constexpr double kAtmHRay = 8000.0, kAtmHAer = 1200.0, kAtmFRay = 0.6;

double atmErfcx(double y)
{
    return 1.0 / (1.7724539 * (0.6564 * y + 0.3436 * std::sqrt(y * y + 2.6961)));
}

double atmColumnInf(double r, double cosChi, double H)
{
    const double x = r / H;
    const double up = std::exp(-(r - kEarthRadiusM) / H) * std::sqrt(1.5707963 * x) *
                      atmErfcx(std::sqrt(0.5 * x) * std::abs(cosChi));
    if (cosChi >= 0.0)
        return up;
    const double rt = std::max(r * std::sqrt(std::max(0.0, 1.0 - cosChi * cosChi)), kEarthRadiusM);
    return 2.0 * std::exp(-(rt - kEarthRadiusM) / H) * std::sqrt(1.5707963 * rt / H) - up;
}
} // namespace

double atmColumn(glm::dvec3 p, glm::dvec3 d, double L, double H)
{
    const double r = glm::length(p);
    const double cosP = glm::dot(p, d) / r;
    if (L <= 0.0)
        return atmColumnInf(r, cosP, H);
    const glm::dvec3 q = p + d * L;
    const double rq = glm::length(q);
    const double cosQ = glm::dot(q, d) / rq;
    const double c = (cosP >= 0.0 || cosQ > 0.0) ? atmColumnInf(r, cosP, H) - atmColumnInf(rq, cosQ, H)
                                                 : atmColumnInf(rq, -cosQ, H) - atmColumnInf(r, -cosP, H);
    return std::max(c, 0.0);
}

double atmExtinctionMag(glm::dvec3 p, glm::dvec3 d, double L, double k)
{
    return k * (kAtmFRay * atmColumn(p, d, L, kAtmHRay) + (1.0 - kAtmFRay) * atmColumn(p, d, L, kAtmHAer));
}

// ── Photometry ────────────────────────────────────────────────────────────────────────────────
namespace
{
double smoothstep(double e0, double e1, double x)
{
    double t = std::clamp((x - e0) / (e1 - e0), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

double angleBetween(glm::dvec3 a, glm::dvec3 b)
{
    return std::acos(std::clamp(glm::dot(a, b), -1.0, 1.0));
}

// Mirror of sat_orbit.comp's typeUsesGroundSite().
bool usesGroundSite(const std::vector<AttitudeGroup> &groups)
{
    for (const AttitudeGroup &g : groups)
    {
        if (g.law != AttLaw::TwoVector)
            continue;
        if (g.primaryTarget == AttTarget::SunReflectGroundSite || g.secondaryTarget == AttTarget::SunReflectGroundSite)
            return true;
        if ((g.jointMode == JointMode::Track || g.jointMode == JointMode::EdgeOn || g.jointMode == JointMode::EdgeOnContinuous) &&
            g.jointTarget == AttTarget::SunReflectGroundSite)
            return true;
    }
    return false;
}

// Mirror of sat_orbit.comp's legacyFlux(), verbatim in structure, before brightnessScale.
double legacyFlareUnits(const LegacyReflectance &L, glm::dvec3 n0, glm::dvec3 n1, glm::dvec3 sun, glm::dvec3 nadir,
                        glm::dvec3 o, double litFactor, double earthIrr, double distFactor, double mirrorBoost)
{
    auto lobe = [&](glm::dvec3 n, double specExp, double &irr, glm::dvec3 &refl) {
        irr = std::abs(glm::dot(sun, n));
        glm::dvec3 nf = glm::dot(sun, n) >= 0.0 ? n : -n;
        refl = glm::reflect(-sun, nf);
        return irr * (specExp < 0.01 ? std::max(0.0, glm::dot(sun, o))
                                     : std::pow(std::clamp(glm::dot(refl, o), 0.0, 1.0), specExp));
    };
    double irr0, irr1;
    glm::dvec3 refl0, refl1;
    double spec0 = lobe(n0, L.specExp0, irr0, refl0);
    double spec1 = lobe(n1, L.specExp1, irr1, refl1);

    // Mirror spike on the primary surface.
    double mirrorExp = std::max(L.specExp0 * mirrorBoost, 8000.0);
    double mirrorDot = std::clamp(glm::dot(refl0, o), 0.0, 1.0);
    spec0 += irr0 * std::pow(mirrorDot, mirrorExp) * mirrorBoost * L.mirrorFrac;

    // Earthshine from nadir (not eclipse-gated).
    double irrE0 = std::max(0.0, glm::dot(nadir, n0));
    glm::dvec3 nE0 = glm::dot(nadir, n0) >= 0.0 ? n0 : -n0;
    glm::dvec3 reflE0 = glm::reflect(-nadir, nE0);
    double specE0 = irrE0 * (L.specExp0 < 0.01 ? std::max(0.0, glm::dot(nadir, o))
                                                : std::pow(std::max(0.0, glm::dot(reflE0, o)), L.specExp0));
    double specE0b = std::max(0.0, glm::dot(nadir, -n0)) * L.diffuse;
    double specE1 = std::max(0.0, glm::dot(nadir, n1)) * L.w1 * L.diffuse;
    double earthFlare = (specE0 + specE0b + specE1) * earthIrr * distFactor * L.crossSection;

    double solarFlare = (spec0 + spec1 * L.w1 + L.diffuse) * litFactor * distFactor * L.crossSection;
    return solarFlare + earthFlare;
}
} // namespace

double satMagnitudeFromIntensity(double intensity, double rangeM)
{
    if (!(intensity > 0.0) || !(rangeM > 0.0))
        return std::numeric_limits<double>::infinity();
    return kSunMagV - 2.5 * std::log10(intensity / (rangeM * rangeM));
}

// ── Ground-site aim ───────────────────────────────────────────────────────────────────────────
namespace
{
uint32_t groundHashU(uint32_t x) // sat_orbit.comp hashU()
{
    x ^= x >> 16u;
    x *= 0x7feb352du;
    x ^= x >> 15u;
    x *= 0x846ca68bu;
    x ^= x >> 16u;
    return x;
}
float groundPairScore(uint32_t a, uint32_t b) // pairScore(): the GPU's float, so ties and order agree
{
    return float(groundHashU(a * 0x9E3779B9u ^ groundHashU(b))) * (1.0f / 4294967296.0f);
}
glm::dvec3 ecefToEci(const glm::dvec3 &d, double gmst)
{
    const double c = std::cos(gmst), s = std::sin(gmst);
    return {c * d.x - s * d.y, s * d.x + c * d.y, d.z};
}
glm::dvec3 idealTowards(const glm::dvec3 &sat, const glm::dvec3 &target, const glm::dvec3 &sun,
                        const glm::dvec3 &fallback)
{
    const glm::dvec3 n = sun + glm::normalize(target - sat);
    const double len = glm::length(n);
    return len > 1e-5 ? n / len : fallback;
}
// Which sites a mirror serves about now: the CPU mirror of sat_orbit.comp siteSchedule() (the full account stands there).
struct SiteSchedule
{
    int cur = -1, prev = -1, next = -1;
    double curEnd = 0.0, prevEnd = -1e9, nextStart = 1e9; // s from now
};
SiteSchedule siteSchedule(const SatGroundSiteAim &aim, const SatOrbitElems &e, uint32_t satIndex, double tJ2000,
                          const glm::dvec3 &sun)
{
    constexpr int kMax = 24;              // SVC_MAX
    constexpr double kHorizonS = 1500.0;  // SVC_HORIZON
    constexpr double kMinS = 90.0;        // SVC_MIN_S
    struct Pass { int site; double score, a, b; };
    std::vector<Pass> ps;
    ps.reserve(kMax + 1);
    const double twoPi = 2.0 * kPi;
    const double mm = e.meanMot > 0.0 ? e.meanMot : std::sqrt(satphot::kGM / (e.rSatM * e.rSatM * e.rSatM));
    const double u = std::fmod(e.u0 + mm * tJ2000, twoPi);
    const double raan = e.sso ? std::fmod(e.raan + satphot::kSSOPrecRate * (tJ2000 - e.raanAnchorT), twoPi) : e.raan;
    const double cosI = std::cos(e.incl), sinI = std::sin(e.incl);
    const glm::dvec3 oP(std::cos(raan), std::sin(raan), 0.0), oQ(-std::sin(raan) * cosI, std::cos(raan) * cosI, sinI);
    const double sinE = aim.minElevSin, cosE = std::sqrt(std::max(1.0 - sinE * sinE, 0.0));
    const double gmst = earthRotationAngle(tJ2000), rot = 7.2921159e-5; // (K_OMEGA_EARTH)
    for (size_t k = 0; k < aim.targetsEcef.size(); ++k)
    {
        const glm::dvec3 dir(aim.targetsEcef[k]);
        const double rS = aim.targetsEcef[k].w;
        if (glm::dot(ecefToEci(dir, gmst), sun) >= 0.1)
            continue;
        const double cA = rS / e.rSatM * cosE, sA = std::sqrt(std::max(1.0 - cA * cA, 0.0));
        const double cLam = cA * cosE + sA * sinE, sLam = sA * cosE - cA * sinE;
        if (sLam <= 0.0)
            continue;
        glm::dvec3 g(0.0);
        double tc = 0.0, gx = 0.0, gy = 0.0;
        for (int it = 0; it < 3; ++it)
        {
            g = ecefToEci(dir, gmst + rot * tc);
            gx = glm::dot(g, oP);
            gy = glm::dot(g, oQ);
            double du = std::atan2(gy, gx) - u;
            du -= twoPi * std::round((du - mm * tc) / twoPi);
            tc = du / mm;
        }
        const double cM = std::sqrt(gx * gx + gy * gy);
        if (std::abs(tc) > kHorizonS || cM <= cLam)
            continue;
        const double hw = std::acos(std::min(cLam / cM, 1.0)) / mm;
        const double sunDot = glm::dot(g, sun);
        if (2.0 * hw < kMinS || sunDot >= -0.01745)
            continue;
        const glm::dvec3 toSat = (gx * oP + gy * oQ) * (e.rSatM / cM) - rS * g;
        const double slant2 = glm::dot(toSat, toSat), invSl = 1.0 / std::sqrt(slant2);
        const double sinEl = glm::dot(toSat, g) * invSl;
        const double cosInc = std::clamp(0.5 * glm::length(sun - toSat * invSl), 0.0, 1.0);
        const double sCl = std::max(sinEl, 0.05);
        const double am = 1.0 / (sCl + 0.025 * std::exp(-11.0 * sCl));
        const double yield = cosInc * sinEl * std::exp(-0.134 * am) / std::max(slant2 * 1e-12, 0.01);
        const double duskW = 0.35 + 0.65 * smoothstep(-0.65, -0.45, sunDot);
        const double demandW = k < aim.targetWeight.size() ? std::max(aim.targetWeight[k], 0.1) : 1.0;
        const double score = yield * duskW * demandW * (0.55 + 0.45 * (double)groundPairScore(satIndex, (uint32_t)k));
        ps.insert(std::find_if(ps.begin(), ps.end(), [&](const Pass &q) { return q.score < score; }),
                  {(int)k, score, tc - hw, tc + hw});
        if ((int)ps.size() > kMax)
            ps.pop_back();
    }
    SiteSchedule r;
    std::vector<const Pass *> served;
    for (const Pass &q : ps)
    {
        bool isFree = true;
        for (const Pass *s : served)
            isFree = isFree && !(q.a < s->b + aim.gapS && q.b > s->a - aim.gapS);
        if (!isFree)
            continue;
        served.push_back(&q);
        if (q.a > 0.0)
        {
            if (q.a < r.nextStart)
                r.nextStart = q.a, r.next = q.site;
        }
        else if (q.b <= 0.0)
        {
            if (q.b > r.prevEnd)
                r.prevEnd = q.b, r.prev = q.site;
        }
        else
            r.cur = q.site, r.curEnd = q.b;
    }
    return r;
}
// Idle ("off") attitude: knife-edge to the Sun and to the Earth, normal = sun x nadir (matches
// sat_orbit.comp idleStowIdeal; issue_20261210_183029).
glm::dvec3 idleStowIdeal(const glm::dvec3 &sat, const glm::dvec3 &sun)
{
    const glm::dvec3 edge = glm::cross(sun, -glm::normalize(sat));
    const double len = glm::length(edge);
    if (len > 1e-4)
        return edge / len;
    const glm::dvec3 alt = glm::cross(sun, glm::dvec3(0.0, 0.0, 1.0));
    const double alen = glm::length(alt);
    return alen > 1e-4 ? alt / alen : glm::dvec3(1.0, 0.0, 0.0);
}
} // namespace

namespace
{
// The mirror between two sites: sat_orbit.comp siteTurn() (the account stands there). `turnS`: the whole turn, s.
glm::dvec3 siteTurn(const SatGroundSiteAim &aim, const glm::dvec3 &sat, const glm::dvec3 &site, const glm::dvec3 &sun,
                    double t, double room, double *turnS = nullptr)
{
    const glm::dvec3 nadir = -glm::normalize(sat), d = glm::normalize(site - sat);
    const double cN = std::clamp(glm::dot(d, nadir), -1.0, 1.0);
    const glm::dvec3 w = glm::normalize(d - cN * nadir);
    const double th0 = std::acos(cN);
    const double lift = std::max(std::asin(satphot::kEarthRadiusM / glm::length(sat)) + 0.04 - th0, 0.0);
    const double rate = std::max(0.01, aim.maxRateDegPerSec) * kPi / 180.0;
    const double tOff = std::clamp(0.5 * lift / rate, 2.0, 0.4 * aim.gapS);
    const double th = th0 + lift * smoothstep(0.0, tOff, t);
    const glm::dvec3 n = glm::normalize(sun + std::cos(th) * nadir + std::sin(th) * w);
    const glm::dvec3 stow = idleStowIdeal(sat, sun);
    const double tStow = std::clamp(std::acos(std::clamp(glm::dot(n, stow), -1.0, 1.0)) / rate, 1.0, std::max(room - tOff, 1.0));
    if (turnS)
        *turnS = tOff + tStow;
    return glm::normalize(glm::mix(n, stow, smoothstep(0.0, tStow, t - tOff)));
}
} // namespace

glm::dvec3 satGroundSiteIdealOn(const SatGroundSiteAim &aim, const SatOrbitElems &orbit, const SatGroundSiteResult &w,
                                double tJ2000, const glm::dvec3 &sun, double *turnS)
{
    const glm::dvec3 sat = satOrbitStateAt(orbit, tJ2000).posEci;
    const double gmst = earthRotationAngle(tJ2000);
    auto site = [&](int k) { return aim.targetsEcef[(size_t)k].w * ecefToEci(glm::dvec3(aim.targetsEcef[(size_t)k]), gmst); };
    if (w.target >= 0)
        return idealTowards(sat, site(w.target), sun, -glm::normalize(sat));
    const double since = tJ2000 - w.prevEndT, until = w.nextStartT - tJ2000;
    const int k = until < since ? w.nextTarget : w.prevTarget;
    if (k < 0)
        return idleStowIdeal(sat, sun);
    return siteTurn(aim, sat, site(k), sun, std::min(since, until), 0.5 * (w.nextStartT - w.prevEndT), turnS);
}

SatGroundSiteResult satGroundSiteIdeal(const SatGroundSiteAim &aim, const SatOrbitElems &orbit, uint32_t satIndex,
                                       double tJ2000, const glm::dvec3 &sunDirEci)
{
    const SiteSchedule s = siteSchedule(aim, orbit, satIndex, tJ2000, sunDirEci);
    SatGroundSiteResult r;
    r.target = s.cur;
    r.prevTarget = s.prev;
    r.nextTarget = s.next;
    r.targetEndT = tJ2000 + s.curEnd;
    r.prevEndT = tJ2000 + s.prevEnd;
    r.nextStartT = tJ2000 + s.nextStart;
    r.ideal = satGroundSiteIdealOn(aim, orbit, r, tJ2000, sunDirEci);
    return r;
}

double satMagnitudeTo1000km(double mag, double rangeM)
{
    return mag - 5.0 * std::log10(rangeM / 1.0e6);
}

SatPhotGeometry satPhotGeometry(const std::vector<AttitudeGroup> &groups, const SatOrbitElems &orbit, double tJ2000,
                                const SatPhotInputs &in)
{
    SatPhotGeometry g;
    SatPhotResult &r = g.r;
    r.orbit = satOrbitStateAt(orbit, tJ2000);
    const glm::dvec3 sat = r.orbit.posEci;
    const glm::dvec3 sun = glm::normalize(in.sunDirEci);
    const glm::dvec3 nadir = r.orbit.nadir;

    // ── Viewing geometry ────────────────────────────────────────────────────────────────────
    glm::dvec3 rel = sat - in.obsEci;
    r.rangeM = glm::length(rel);
    glm::dvec3 o = -rel / r.rangeM; // satellite → observer
    r.sinElevation = glm::dot(rel, glm::normalize(in.obsEci)) / r.rangeM;
    r.phaseAngleRad = angleBetween(sun, o);
    // Sun's mirror image in a plate facing nadir: reflect the incoming ray (−sun) about nadir.
    r.offSpecularRad = angleBetween(glm::reflect(-sun, nadir), o);

    // ── Soft Earth shadow (umbra/penumbra cones) — as processSatellite() ─────────────────────
    const double tanUmbra = (kSunRadiusM - kEarthRadiusM) / kAuM;
    const double tanPenumbra = (kSunRadiusM + kEarthRadiusM) / kAuM;
    double proj = glm::dot(sat, -sun);
    double perpLen = glm::length(sat - proj * -sun);
    double dShadow = std::max(proj, 0.0);
    double rUmbra = std::max(0.0, kEarthRadiusM - dShadow * tanUmbra);
    double rPenumbra = kEarthRadiusM + dShadow * tanPenumbra;
    r.litFactor = proj > 0.0 ? smoothstep(rUmbra, rPenumbra, perpLen) : 1.0;

    // ── Earthshine: the lit cap of a Lambertian Earth — as modelFlux() ───────────────────────
    const double rOverD = kEarthRadiusM / orbit.rSatM; // sin of Earth's angular radius
    g.rOverD = rOverD;
    r.earth = earthshineLight(nadir, sun, rOverD);
    r.earthIrradiance = r.earth.E;
    r.earthDir = r.earth.dir;
    g.sun = sun;
    g.o = o;

    // ── Attitude ────────────────────────────────────────────────────────────────────────────
    if (usesGroundSite(groups) && !in.hasSiteIdeal && !orbit.forceTumble)
    {
        r.supported = false;
        return g;
    }
    AttGeometry geo;
    geo.nadir = nadir;
    geo.velocity = r.orbit.velocity;
    geo.radiusM = glm::length(r.orbit.posEci);
    geo.sun = sun;
    geo.siteIdeal = in.hasSiteIdeal ? in.siteIdeal : nadir;
    geo.tumbleAngle = r.orbit.tumbleAngle;
    geo.tumbleAxis = orbit.tumbleAxis;
    geo.forceTumble = orbit.forceTumble;
    satDeadAttitude(orbit, tJ2000, geo); // a dead roster satellite: from the pose it died in
    geo.jointsRest = orbit.restJoints;
    geo.restEase = satRestEaseAt(orbit, tJ2000); // (easing out of the open book, launches)
    geo.flareTiltRad = in.flareTiltRad;
    geo.fixW = satAttOverride(orbit, tJ2000, geo.fixR); // (ECI: this evaluator's frame)
    g.poses = evalGroupPoses(groups, geo, false);
    g.unfold = satUnfoldAt(orbit, tJ2000); // a satellite still unfolding (launches)
    // A station built module by module (2026-10-21): only the parts there on this date (SatComponent::sinceDays).
    g.buildDays = orbit.buildByDate ? tJ2000 / 86400.0 : 1e30;
    return g;
}

double satArrayPowerFrac(const std::vector<AttitudeGroup> &groups, const SatPhotGeometry &g)
{
    int trk = -1;
    for (size_t gi = 0; gi < groups.size() && trk < 0; ++gi)
        if (groups[gi].jointMode == JointMode::Track && groups[gi].jointTarget == AttTarget::Sun)
            trk = (int)gi;
    if (trk < 0 || g.poses.size() != groups.size())
        return -1.0;
    int leaf = trk; // the chain below the tracker (Starmind: array_track -> array, the flare-tilt child)
    for (size_t gi = (size_t)trk + 1; gi < groups.size(); ++gi)
        if (groups[gi].parent == leaf)
            leaf = (int)gi;
    // The tracked vector as the joint uses it: perpendicular to the joint axis (toGpuAttGroup's projection).
    const glm::dvec3 axis = glm::normalize(glm::dvec3(groups[trk].jointAxis));
    glm::dvec3 v = glm::dvec3(groups[trk].jointVector);
    v -= glm::dot(v, axis) * axis;
    if (glm::length(v) < 1e-9)
        return -1.0;
    const glm::dvec3 n = g.poses[(size_t)leaf].R * glm::normalize(v);
    return std::max(0.0, glm::dot(n, g.sun)) * g.r.litFactor;
}

SatPhotResult evalSatPhotometry(const std::vector<AttitudeGroup> &groups, const std::vector<GpuSatLobe> &lobes,
                                const SatOrbitElems &orbit, double tJ2000, const SatPhotInputs &in,
                                const LegacyReflectance *legacy, const SatOcclusion *occ)
{
    const SatPhotGeometry g = satPhotGeometry(groups, orbit, tJ2000, in);
    SatPhotResult r = g.r;
    if (!r.supported)
        return r;
    const glm::dvec3 sun = g.sun, o = g.o, nadir = r.orbit.nadir;
    const std::vector<GroupPose> &poses = g.poses;

    // ── Legacy two-surface model (GPU parity only) ──────────────────────────────────────────
    if (lobes.empty() && legacy)
    {
        const double rOverD = g.rOverD;
        const double sinEta = std::sqrt(std::max(0.0, 1.0 - rOverD * rOverD));
        const double illumFrac = std::clamp((glm::dot(-nadir, sun) + sinEta) / (2.0 * sinEta), 0.0, 1.0);
        auto surfaceNormal = [&](int gi, glm::dvec3 n) {
            gi = std::clamp(gi, 0, (int)poses.size() - 1);
            return glm::normalize(poses[gi].R * glm::normalize(n));
        };
        const double refRange = 500000.0; // REF_RANGE
        double distFactor = refRange / std::max(r.rangeM, refRange);
        distFactor *= distFactor;
        // Legacy earthshine: albedo × Earth's share of the upward hemisphere × lit fraction.
        double legacyEarthIrr = kEarthAlbedo * (1.0 - rOverD) * 0.5 * illumFrac;
        r.legacy = true;
        r.flareUnits = legacyFlareUnits(*legacy, surfaceNormal(legacy->surfGroup0, legacy->surfNormal0),
                                        surfaceNormal(legacy->surfGroup1, legacy->surfNormal1), sun, nadir, o,
                                        r.litFactor, legacyEarthIrr, distFactor, in.mirrorBoost);
        return r;
    }

    // ── Lobes ───────────────────────────────────────────────────────────────────────────────
    const double unfold = g.unfold, buildDays = g.buildDays;
    r.intensitySun = evalSatLobesPosed(lobes, groups, poses, sun, o, &r.dominantLobe, occ, true, unfold, buildDays);
    r.intensityEarth =
        r.earth.E > 0.0 ? evalSatLobesEarthPosed(lobes, groups, poses, r.earth, o, occ, unfold, buildDays) : 0.0;
    r.intensitySun *= orbit.areaScale; // a fragment: its share of the debris model's area
    r.intensityEarth *= orbit.areaScale;
    r.intensity = r.intensitySun * r.litFactor + r.intensityEarth;
    if (r.litFactor <= 0.0)
        r.dominantLobe = -1;

    r.magnitude = satMagnitudeFromIntensity(r.intensity, r.rangeM);
    r.magnitude1000 = std::isfinite(r.magnitude) ? satMagnitudeTo1000km(r.magnitude, r.rangeM) : r.magnitude;
    r.flareUnits = kFluxToFlare * r.intensity / (r.rangeM * r.rangeM);
    return r;
}
