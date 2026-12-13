#include "DsoModel.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>
#include <thread>
#include <vector>

// A port of tools/photo/dso_render.py. The star lists use numpy's own generator (SeedSequence -> PCG64, its
// uniform and Poisson draws), so a cluster's stars are the reference's for the same seed.

namespace photo
{

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kRadPerDeg = kPi / 180.0;
constexpr double kDegPerRad = 180.0 / kPi;
constexpr double kArcsecPerRad = 180.0 * 3600.0 / kPi;

// ------------------------------------------------------------------------------------------- numpy's generator
// numpy.random.default_rng(seed) for a seed below 2^32: SeedSequence (O'Neill's seed_seq_fe with a 4-word pool),
// then PCG64 (128-bit LCG, XSL-RR output), then Generator.uniform / .poisson as numpy's C distributions write them.
class NumpyRng
{
  public:
    explicit NumpyRng(uint32_t seed)
    {
        uint32_t pool[4];
        uint32_t hc = 0x43b0d7e5u;
        auto hashmix = [&hc](uint32_t value) {
            value ^= hc;
            hc *= 0x931e8875u;
            value *= hc;
            value ^= value >> 16;
            return value;
        };
        auto mix = [](uint32_t x, uint32_t y) {
            uint32_t r = 0xca01f9ddu * x - 0x4973f715u * y;
            r ^= r >> 16;
            return r;
        };
        for (int i = 0; i < 4; ++i)
            pool[i] = hashmix(i == 0 ? seed : 0u);
        for (int src = 0; src < 4; ++src)
            for (int dst = 0; dst < 4; ++dst)
                if (src != dst)
                    pool[dst] = mix(pool[dst], hashmix(pool[src]));
        uint32_t w[8];
        uint32_t hb = 0x8b51f9ddu;
        for (int i = 0; i < 8; ++i)
        {
            uint32_t d = pool[i % 4];
            d ^= hb;
            hb *= 0x58f38dedu;
            d *= hb;
            d ^= d >> 16;
            w[i] = d;
        }
        auto word = [&w](int k) { return static_cast<uint64_t>(w[2 * k]) | (static_cast<uint64_t>(w[2 * k + 1]) << 32); };
        const uint64_t seedHi = word(0), seedLo = word(1), seqHi = word(2), seqLo = word(3);
        incHi_ = (seqHi << 1) | (seqLo >> 63);
        incLo_ = (seqLo << 1) | 1u;
        hi_ = lo_ = 0;
        step();
        const uint64_t lo = lo_ + seedLo;
        hi_ = hi_ + seedHi + (lo < lo_ ? 1u : 0u);
        lo_ = lo;
        step();
    }

    uint64_t next64()
    {
        step();
        const uint64_t x = hi_ ^ lo_;
        const unsigned rot = static_cast<unsigned>(hi_ >> 58);
        return (x >> rot) | (x << ((64u - rot) & 63u));
    }
    double nextDouble() { return static_cast<double>(next64() >> 11) * (1.0 / 9007199254740992.0); }
    double uniform(double low, double high) { return low + (high - low) * nextDouble(); }

    int64_t poisson(double lam)
    {
        if (lam >= 10.0)
            return poissonPtrs(lam);
        if (lam == 0.0)
            return 0;
        const double enlam = std::exp(-lam);
        int64_t x = 0;
        double prod = 1.0;
        for (;;)
        {
            prod *= nextDouble();
            if (prod > enlam)
                x += 1;
            else
                return x;
        }
    }

  private:
    static void mul64(uint64_t a, uint64_t b, uint64_t &hi, uint64_t &lo)
    {
        const uint64_t a0 = a & 0xffffffffu, a1 = a >> 32, b0 = b & 0xffffffffu, b1 = b >> 32;
        const uint64_t p00 = a0 * b0, p01 = a0 * b1, p10 = a1 * b0, p11 = a1 * b1;
        const uint64_t mid = (p00 >> 32) + (p01 & 0xffffffffu) + (p10 & 0xffffffffu);
        lo = (p00 & 0xffffffffu) | (mid << 32);
        hi = p11 + (p01 >> 32) + (p10 >> 32) + (mid >> 32);
    }
    void step()
    {
        constexpr uint64_t kMulHi = 2549297995355413924ull, kMulLo = 4865540595714422341ull;
        uint64_t hi, lo;
        mul64(lo_, kMulLo, hi, lo);
        hi += hi_ * kMulLo + lo_ * kMulHi;
        const uint64_t lo2 = lo + incLo_;
        hi_ = hi + incHi_ + (lo2 < lo ? 1u : 0u);
        lo_ = lo2;
    }
    static double loggam(double x)
    {
        static const double a[10] = {8.333333333333333e-02, -2.777777777777778e-03, 7.936507936507937e-04,
                                     -5.952380952380952e-04, 8.417508417508418e-04, -1.917526917526918e-03,
                                     6.410256410256410e-03,  -2.955065359477124e-02, 1.796443723688307e-01,
                                     -1.39243221690590e+00};
        if (x == 1.0 || x == 2.0)
            return 0.0;
        const long n = x < 7.0 ? static_cast<long>(7.0 - x) : 0;
        double x0 = x + static_cast<double>(n);
        const double x2 = (1.0 / x0) * (1.0 / x0);
        double gl0 = a[9];
        for (int k = 8; k >= 0; --k)
        {
            gl0 *= x2;
            gl0 += a[k];
        }
        double gl = gl0 / x0 + 0.5 * 1.8378770664093453e+00 + (x0 - 0.5) * std::log(x0) - x0;
        if (x < 7.0)
            for (long k = 1; k <= n; ++k)
            {
                gl -= std::log(x0 - 1.0);
                x0 -= 1.0;
            }
        return gl;
    }
    int64_t poissonPtrs(double lam)
    {
        const double slam = std::sqrt(lam), loglam = std::log(lam);
        const double b = 0.931 + 2.53 * slam;
        const double a = -0.059 + 0.02483 * b;
        const double invalpha = 1.1239 + 1.1328 / (b - 3.4);
        const double vr = 0.9277 - 3.6224 / (b - 2.0);
        for (;;)
        {
            const double u = nextDouble() - 0.5;
            const double v = nextDouble();
            const double us = 0.5 - std::fabs(u);
            const int64_t k = static_cast<int64_t>(std::floor((2.0 * a / us + b) * u + lam + 0.43));
            if (us >= 0.07 && v <= vr)
                return k;
            if (k < 0 || (us < 0.013 && v > us))
                continue;
            if ((std::log(v) + std::log(invalpha) - std::log(a / (us * us) + b)) <=
                (-lam + static_cast<double>(k) * loglam - loggam(static_cast<double>(k + 1))))
                return k;
        }
    }

    uint64_t hi_ = 0, lo_ = 0, incHi_ = 0, incLo_ = 0;
};

uint32_t crc32(const std::string &s)
{
    uint32_t c = 0xffffffffu;
    for (const char ch : s)
    {
        c ^= static_cast<unsigned char>(ch);
        for (int k = 0; k < 8; ++k)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return ~c;
}

// numpy's np.sum of a float array under 128 elements: eight running sums, paired.
double numpySum(const std::vector<double> &a)
{
    const size_t n = a.size();
    if (n < 8)
    {
        double s = 0.0;
        for (const double x : a)
            s += x;
        return s;
    }
    double r[8];
    for (int j = 0; j < 8; ++j)
        r[j] = a[j];
    size_t i = 8;
    for (; i + 8 <= n; i += 8)
        for (int j = 0; j < 8; ++j)
            r[j] += a[i + j];
    double res = ((r[0] + r[1]) + (r[2] + r[3])) + ((r[4] + r[5]) + (r[6] + r[7]));
    for (; i < n; ++i)
        res += a[i];
    return res;
}

// ------------------------------------------------------------------------------------------------ profiles
double sersicB(double n)
{
    return 2.0 * n - 1.0 / 3.0 + 4.0 / (405.0 * n) + 46.0 / (25515.0 * n * n);
}

// Regularised lower incomplete gamma P(a, x).
double gammaP(double a, double x)
{
    if (x <= 0.0)
        return 0.0;
    const double lead = std::exp(-x + a * std::log(x) - std::lgamma(a));
    if (x < a + 1.0)
    {
        double term = 1.0 / a, sum = term;
        for (int n = 1; n < 500; ++n)
        {
            term *= x / (a + n);
            sum += term;
            if (term < sum * 1e-16)
                break;
        }
        return sum * lead;
    }
    double b = x + 1.0 - a, c = 1e300, d = 1.0 / b, h = d;
    for (int i = 1; i < 500; ++i)
    {
        const double an = -i * (i - a);
        b += 2.0;
        d = an * d + b;
        if (std::fabs(d) < 1e-300)
            d = 1e-300;
        c = b + an / c;
        if (std::fabs(c) < 1e-300)
            c = 1e-300;
        d = 1.0 / d;
        const double del = d * c;
        h *= del;
        if (std::fabs(del - 1.0) < 1e-16)
            break;
    }
    return 1.0 - lead * h;
}

double gammaPInv(double a, double p)
{
    double lo = 0.0, hi = a + 1.0;
    while (gammaP(a, hi) < p && hi < 1e6)
        hi *= 2.0;
    for (int i = 0; i < 200; ++i)
    {
        const double mid = 0.5 * (lo + hi);
        if (gammaP(a, mid) < p)
            lo = mid;
        else
            hi = mid;
    }
    return 0.5 * (lo + hi);
}

double sersicRadiusOf(double frac, double re, double n)
{
    return re * std::pow(gammaPInv(2.0 * n, frac) / sersicB(n), n);
}

double kingNorm(double rc, double rt)
{
    const double x = (rt / rc) * (rt / rc);
    return kPi * rc * rc * (std::log(1.0 + x) - 4.0 * (std::sqrt(1.0 + x) - 1.0) / std::sqrt(1.0 + x) + x / (1.0 + x));
}

// The smooth model of one object, prepared once: surface brightness, and how fine a cell must be at a place.
struct Smooth
{
    DsoKind kind = DsoKind::Nebula;
    bool valid = false;
    // globular
    double rc = 0, rt = 0, q = 1, kingScale = 0, kingEdge = 0;
    // galaxy
    bool bulge = false, disc = false;
    double sinPa = 0, cosPa = 1;
    double ieB = 0, bB = 0, invN = 1, reB = 1, qB = 1, i0D = 0, hD = 1, qD = 1;
    double bulgeLo = 0, bulgeHi = 0, discCell = 0;
    // planetary
    double rad = 0, ri = 0, qP = 1, shellScale = 0;
    double support = 0; // arcsec: nothing is drawn farther from the centre

    Smooth(const DsoObject &o, DsoBand band, double cutoffRadii)
    {
        kind = o.kind;
        const double flux = dsoTotalFlux(o, band);
        if (!(flux > 0.0))
            return;
        if (kind == DsoKind::Globular && o.rcArcmin > 0.0 && o.rtArcmin > o.rcArcmin * 1e-6)
        {
            rc = o.rcArcmin * 60.0;
            rt = o.rtArcmin * 60.0;
            q = 1.0 - o.ellipticity;
            kingScale = flux / kingNorm(rc, rt);
            kingEdge = 1.0 / std::sqrt(1.0 + (rt / rc) * (rt / rc));
            support = rt / std::sqrt(q);
            valid = true;
        }
        else if (kind == DsoKind::Galaxy)
        {
            const double pa = o.paDeg * kRadPerDeg;
            sinPa = std::sin(pa);
            cosPa = std::cos(pa);
            const double bt = o.bulgeFraction;
            if (bt > 0.0 && o.reBulgeArcsec > 0.0 && o.sersicN > 0.0)
            {
                bulge = true;
                const double n = o.sersicN;
                bB = sersicB(n);
                invN = 1.0 / n;
                reB = o.reBulgeArcsec;
                qB = o.qBulge;
                ieB = flux * bt / (2.0 * kPi * n * reB * reB * qB * std::exp(bB) * std::pow(bB, -2.0 * n) * std::tgamma(2.0 * n));
                bulgeLo = reB * qB * std::pow(10.0, -0.75 * n);
                bulgeHi = 0.15 * reB * qB * n * n;
            }
            if (bt < 1.0 && o.hDiscArcsec > 0.0)
            {
                disc = true;
                hD = o.hDiscArcsec;
                qD = o.qDisc;
                i0D = flux * (1.0 - bt) / (2.0 * kPi * hD * hD * qD);
                discCell = 0.25 * hD * qD;
            }
            support = cutoffRadii * o.radiusArcsec;
            valid = bulge || disc;
        }
        else if (kind == DsoKind::PlanetaryNebula && o.majArcmin > 0.0)
        {
            const double pa = o.paDeg * kRadPerDeg;
            sinPa = std::sin(pa);
            cosPa = std::cos(pa);
            rad = o.majArcmin * 30.0;
            qP = std::max(0.1, o.minArcmin / o.majArcmin);
            ri = (o.shell ? 0.6 : 0.0) * rad;
            shellScale = flux / ((2.0 * kPi / 3.0) * (rad * rad * rad - ri * ri * ri) * qP);
            support = rad;
            valid = true;
        }
    }

    // flux / arcsec^2 at (east, north) arcsec from the centre
    double sb(double x, double y) const
    {
        if (kind == DsoKind::Globular)
        {
            const double r = std::sqrt(y * y * q + x * x / q); // major axis north (position angle 0)
            if (!(r < rt))
                return 0.0;
            const double s = std::max(1.0 / std::sqrt(1.0 + (r / rc) * (r / rc)) - kingEdge, 0.0);
            return kingScale * s * s;
        }
        const double u = x * sinPa + y * cosPa; // along the major axis
        const double v = x * cosPa - y * sinPa;
        if (kind == DsoKind::Galaxy)
        {
            double out = 0.0;
            if (bulge)
            {
                const double r = std::sqrt(u * u + (v / qB) * (v / qB));
                out += ieB * std::exp(-bB * (std::pow(std::max(r, 1e-9) / reB, invN) - 1.0));
            }
            if (disc)
            {
                const double r = std::sqrt(u * u + (v / qD) * (v / qD));
                out += i0D * std::exp(-r / hD);
            }
            return out;
        }
        const double r2 = u * u + (v / qP) * (v / qP);
        const double los = std::sqrt(std::max(rad * rad - r2, 0.0)) - std::sqrt(std::max(ri * ri - r2, 0.0));
        return shellScale * los;
    }

    // The largest cell (arcsec) that may be taken at its centre value at (x, y), for a cell of size s: a fraction
    // of the distance to the centre on the minor-axis scale, bounded by the profile's own core and scale lengths.
    double cellLimit(double x, double y, double s) const
    {
        if (kind == DsoKind::Globular)
        {
            const double d = std::sqrt(y * y * q * q + x * x); // sqrt(q) x the elliptical radius
            return std::max(0.25 * rc * std::sqrt(q), 0.15 * std::max(d - 0.71 * s, 0.0));
        }
        if (kind == DsoKind::PlanetaryNebula)
            return 0.1 * rad * qP;
        const double u = x * sinPa + y * cosPa;
        const double v = x * cosPa - y * sinPa;
        double lim = 1e300;
        if (bulge)
        {
            const double d = std::sqrt(u * u * qB * qB + v * v);
            lim = std::clamp(0.15 * std::max(d - 0.71 * s, 0.0), bulgeLo, std::max(bulgeLo, bulgeHi));
        }
        if (disc)
        {
            // An exponential has one scale everywhere; past 8 scale lengths (0.3 % of the light) the cells may grow.
            const double d = std::sqrt(u * u * qD * qD + v * v) - 0.71 * s;
            lim = std::min(lim, d < 8.0 * hD * qD ? discCell : std::max(discCell, 0.15 * d));
        }
        return lim;
    }
};

std::string nameKey(const std::string &s)
{
    std::string k;
    for (const char c : s)
        if (c != ' ')
            k.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(c))));
    return k;
}

double fieldRadiusArcsec(const DsoObject &o)
{
    switch (o.kind)
    {
    case DsoKind::Globular:
        return o.rtArcmin * 60.0;
    case DsoKind::Galaxy:
    {
        double r = 1.2 * o.majArcmin * 30.0;
        if (o.bulgeFraction > 0.0 && o.reBulgeArcsec > 0.0 && o.sersicN > 0.0)
            r = std::max(r, sersicRadiusOf(0.997, o.reBulgeArcsec, o.sersicN));
        if (o.bulgeFraction < 1.0 && o.hDiscArcsec > 0.0)
            r = std::max(r, sersicRadiusOf(0.997, o.hDiscArcsec * sersicB(1.0), 1.0));
        return r;
    }
    case DsoKind::OpenCluster:
        return o.diamArcmin * 60.0;
    case DsoKind::PlanetaryNebula:
        return 0.6 * o.majArcmin * 60.0;
    case DsoKind::Nebula:
        return o.majArcmin * 30.0;
    }
    return 0.0;
}

double num(const nlohmann::json &j, const char *key, double fallback, bool *present = nullptr)
{
    const auto it = j.find(key);
    const bool ok = it != j.end() && it->is_number();
    if (present)
        *present = ok;
    return ok ? it->get<double>() : fallback;
}
} // namespace

// ------------------------------------------------------------------------------------------------ catalogue
bool DsoCatalog::loadFile(const std::string &path, std::string *error)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
    {
        if (error)
            *error = path + ": cannot open";
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return loadText(ss.str(), error);
}

bool DsoCatalog::loadText(const std::string &jsonText, std::string *error)
{
    objects_.clear();
    lf_ = DsoGlobularLf{};
    const nlohmann::json j = nlohmann::json::parse(jsonText, nullptr, false, true);
    if (j.is_discarded() || !j.is_object() || !j.contains("objects") || !j["objects"].is_array())
    {
        if (error)
            *error = "dso catalogue: not valid JSON with an objects array";
        return false;
    }
    if (j.contains("gc_lf") && j["gc_lf"].is_object())
    {
        const nlohmann::json &l = j["gc_lf"];
        lf_.mv0 = num(l, "mv0", 0.0);
        lf_.dmv = num(l, "dmv", 0.0);
        if (l.contains("phi") && l["phi"].is_array())
            for (const auto &p : l["phi"])
                lf_.phi.push_back(p.is_number() ? p.get<double>() : 0.0);
        lf_.hbN = num(l, "hb_n", 0.0);
        lf_.hbSigma = num(l, "hb_sigma", 0.15);
        lf_.hbMvRef = num(l, "hb_mv_ref", 0.6);
        lf_.agbN = num(l, "agb_n", 0.0);
        if (l.contains("agb_mv") && l["agb_mv"].is_array() && l["agb_mv"].size() == 2)
        {
            lf_.agbMv0 = l["agb_mv"][0].get<double>();
            lf_.agbMv1 = l["agb_mv"][1].get<double>();
        }
        lf_.mvSun = num(l, "mv_sun", 4.83);
    }
    for (const auto &e : j["objects"])
    {
        if (!e.is_object() || !e.contains("id") || !e["id"].is_string() || !e.contains("kind") || !e["kind"].is_string())
            continue;
        DsoObject o;
        o.id = e["id"].get<std::string>();
        const std::string kind = e["kind"].get<std::string>();
        if (e.contains("names") && e["names"].is_array())
            for (const auto &n : e["names"])
                if (n.is_string())
                    o.names.push_back(n.get<std::string>());
        o.messier = static_cast<int>(num(e, "m", 0.0));
        o.raDeg = num(e, "ra", 0.0);
        o.decDeg = num(e, "dec", 0.0);
        o.v = num(e, "v", std::numeric_limits<double>::quiet_NaN());
        o.bv = num(e, "bv", 0.0, &o.hasBv);
        const nlohmann::json empty = nlohmann::json::object();
        const nlohmann::json &k = e.contains(kind) && e[kind].is_object() ? e[kind] : empty;
        if (kind == "gc")
        {
            o.kind = DsoKind::Globular;
            o.rcArcmin = num(k, "rc", 0.0);
            o.rtArcmin = num(k, "rt", 0.0);
            o.rhArcmin = num(k, "rh", 0.0);
            o.ellipticity = num(k, "ell", 0.0);
            o.distanceModulus = num(k, "dm", 0.0, &o.hasDistanceModulus);
            o.vHb = num(k, "vhb", 0.0, &o.hasVHb);
        }
        else if (kind == "gal")
        {
            o.kind = DsoKind::Galaxy;
            o.majArcmin = num(k, "maj", 0.0);
            o.minArcmin = num(k, "min", 0.0);
            o.paDeg = num(k, "pa", 0.0);
            o.bulgeFraction = num(k, "bt", 0.0);
            o.sersicN = num(k, "n_b", 0.0);
            o.reBulgeArcsec = num(k, "re_b", 0.0);
            o.qBulge = num(k, "q_b", 1.0);
            o.hDiscArcsec = num(k, "h_d", 0.0);
            o.qDisc = num(k, "q_d", 1.0);
        }
        else if (kind == "oc")
        {
            o.kind = DsoKind::OpenCluster;
            o.diamArcmin = num(k, "diam", 0.0);
            o.v1 = num(k, "v1", 0.0);
            o.starCount = static_cast<int>(num(k, "n", 0.0));
        }
        else if (kind == "pn")
        {
            o.kind = DsoKind::PlanetaryNebula;
            o.majArcmin = num(k, "maj", 0.0);
            o.minArcmin = num(k, "min", 0.0);
            o.paDeg = num(k, "pa", 0.0);
            o.shell = k.value("model", std::string()) == "shell";
        }
        else if (kind == "neb")
        {
            o.kind = DsoKind::Nebula;
            o.majArcmin = num(k, "maj", 0.0);
            o.minArcmin = num(k, "min", 0.0);
            o.paDeg = num(k, "pa", 0.0);
        }
        else
            continue;
        o.radiusArcsec = fieldRadiusArcsec(o);
        o.seed = crc32(o.id);
        healpix::unitVector(o.raDeg, o.decDeg, o.unit);
        objects_.push_back(std::move(o));
    }
    return true;
}

const DsoObject *DsoCatalog::find(const std::string &name) const
{
    const std::string key = nameKey(name);
    for (const DsoObject &o : objects_)
    {
        if (nameKey(o.id) == key)
            return &o;
        for (const std::string &n : o.names)
            if (nameKey(n) == key)
                return &o;
    }
    return nullptr;
}

void DsoCatalog::inCone(double raDeg, double decDeg, double radiusDeg, std::vector<int> &out) const
{
    double c[3];
    healpix::unitVector(raDeg, decDeg, c);
    for (size_t i = 0; i < objects_.size(); ++i)
        if (healpix::separationDeg(objects_[i].unit, c) <= radiusDeg + objects_[i].radiusArcsec / 3600.0)
            out.push_back(static_cast<int>(i));
}

void DsoCatalog::inField(const SkyField &f, std::vector<int> &out) const
{
    inCone(f.raDeg, f.decDeg, f.boundingRadiusDeg(), out);
}

double dsoBandMag(const DsoObject &obj, DsoBand band)
{
    if (band == DsoBand::V)
        return obj.v;
    return obj.v + (obj.hasBv ? obj.bv : (obj.kind == DsoKind::OpenCluster ? 0.3 : 0.7));
}

double dsoTotalFlux(const DsoObject &obj, DsoBand band)
{
    const double m = dsoBandMag(obj, band);
    return obj.parametric() && std::isfinite(m) ? std::pow(10.0, -0.4 * m) : 0.0;
}

double dsoKingProfile(double r, double flux, double rc, double rt)
{
    if (!(r < rt))
        return 0.0;
    const double edge = 1.0 / std::sqrt(1.0 + (rt / rc) * (rt / rc));
    const double s = std::max(1.0 / std::sqrt(1.0 + (r / rc) * (r / rc)) - edge, 0.0);
    return flux / kingNorm(rc, rt) * s * s;
}

double dsoKingEnclosed(double r, double rc, double rt)
{
    r = std::min(r, rt);
    const double x = (r / rc) * (r / rc), xt = (rt / rc) * (rt / rc);
    const double part = kPi * rc * rc * (std::log(1.0 + x) - 4.0 * (std::sqrt(1.0 + x) - 1.0) / std::sqrt(1.0 + xt) + x / (1.0 + xt));
    return part / kingNorm(rc, rt);
}

double dsoSurfaceBrightness(const DsoObject &obj, double eastArcsec, double northArcsec, DsoBand band)
{
    const Smooth m(obj, band, 1.5);
    return m.valid ? m.sb(eastArcsec, northArcsec) : 0.0;
}

// --------------------------------------------------------------------------------------------------- stars
namespace
{
// Applies the "not brighter than" cut and closes the flux budget: drawn + skipped + remainder = total.
void finishStarList(DsoStarList &list, std::vector<DsoStar> &all, double notBrighterThanV, bool smoothRemainder)
{
    double starFlux = 0.0;
    for (const DsoStar &s : all)
        starFlux += std::pow(10.0, -0.4 * s.v);
    // A draw that out-shines the catalogue magnitude (a sparse cluster's Poisson excursion) is dimmed onto it;
    // without a smooth component the stars carry the total by construction and are left as generated.
    if (smoothRemainder && starFlux > list.totalFlux && starFlux > 0.0)
    {
        const double dm = 2.5 * std::log10(starFlux / list.totalFlux);
        for (DsoStar &s : all)
            s.v += dm;
    }
    list.stars.clear();
    list.drawnFlux = list.skippedFlux = 0.0;
    list.skippedCount = 0;
    for (const DsoStar &s : all)
    {
        const double f = std::pow(10.0, -0.4 * s.v);
        if (s.v < notBrighterThanV)
        {
            list.skippedFlux += f;
            list.skippedCount += 1;
        }
        else
        {
            list.drawnFlux += f;
            list.stars.push_back(s);
        }
    }
    // The remainder is total - every generated star, summed in generation order: the same whatever the cut.
    starFlux = 0.0;
    for (const DsoStar &s : all)
        starFlux += std::pow(10.0, -0.4 * s.v);
    list.remainderFlux = smoothRemainder ? std::max(0.0, list.totalFlux - starFlux) : 0.0;
}
} // namespace

DsoStarList DsoCatalog::resolveGlobular(const DsoObject &obj, double vLimit, double notBrighterThanV, uint32_t seedSalt) const
{
    DsoStarList list;
    list.totalFlux = dsoTotalFlux(obj, DsoBand::V);
    list.remainderFlux = list.totalFlux;
    list.expectedRemainderFraction = 1.0;
    const size_t nb = lf_.phi.size();
    if (obj.kind != DsoKind::Globular || !obj.hasDistanceModulus || nb == 0 || !(lf_.dmv > 0.0) || !(obj.rcArcmin > 0.0))
        return list;
    const double dm = obj.distanceModulus;
    const double mhb = obj.hasVHb ? obj.vHb - dm : lf_.hbMvRef;
    // The luminosity function: stars per bin, scaled so the bins' light is the cluster's (gc_lf in the reference).
    std::vector<double> lo(nb), hi(nb), perL(nb), lightTerms(nb);
    auto cdf = [&](double m) { return 0.5 * (1.0 + std::erf((m - mhb) / (lf_.hbSigma * std::sqrt(2.0)))); };
    for (size_t i = 0; i < nb; ++i)
    {
        lo[i] = lf_.mv0 + lf_.dmv * static_cast<double>(i);
        hi[i] = lo[i] + lf_.dmv;
        const double hb = lf_.hbN * (cdf(hi[i]) - cdf(lo[i]));
        const double agb = lf_.agbN * std::max(std::min(hi[i], lf_.agbMv1) - std::max(lo[i], lf_.agbMv0), 0.0) /
                           (lf_.agbMv1 - lf_.agbMv0);
        perL[i] = lf_.phi[i] + hb + agb;
        const double mid = 0.5 * (lo[i] + hi[i]);
        lightTerms[i] = perL[i] * std::pow(10.0, -0.4 * (mid - lf_.mvSun));
    }
    const double light = numpySum(lightTerms);
    const double lCluster = std::pow(10.0, -0.4 * ((obj.v - dm) - lf_.mvSun));
    NumpyRng rng((obj.seed + seedSalt) & 0xffffffffu);
    const double mlim = vLimit - dm;
    const double binWidth = hi[0] - lo[0];
    std::vector<DsoStar> all;
    double expectedBright = 0.0;
    for (size_t i = 0; i < nb; ++i)
    {
        const double nExp = perL[i] * lCluster / light;
        const double frac = std::clamp((mlim - lo[i]) / (hi[i] - lo[i]), 0.0, 1.0);
        const double mid = 0.5 * (lo[i] + hi[i]);
        expectedBright += nExp * std::pow(10.0, -0.4 * (mid + dm)) * frac;
        list.expectedCount += nExp * frac;
        const int64_t k = rng.poisson(nExp * frac);
        for (int64_t s = 0; s < k; ++s)
        {
            DsoStar st;
            st.v = lo[i] + rng.uniform(0.0, frac * binWidth) + dm;
            all.push_back(st);
        }
    }
    list.expectedRemainderFraction = list.totalFlux > 0.0 ? 1.0 - expectedBright / list.totalFlux : 1.0;
    // Positions follow the King light profile: inverse CDF on a radius table, then an area-preserving flattening
    // with the major axis north, as the smooth profile has it.
    const double rc = obj.rcArcmin * 60.0, rt = obj.rtArcmin * 60.0, q = 1.0 - obj.ellipticity;
    constexpr int kTable = 2000;
    std::vector<double> rr(kTable + 1), cum(kTable + 1);
    rr[0] = 0.0;
    {
        const double a = std::log10(rc * 1e-3), b = std::log10(rt);
        const double step = (b - a) / static_cast<double>(kTable - 1);
        for (int i = 0; i < kTable; ++i)
            rr[i + 1] = std::pow(10.0, static_cast<double>(i) * step + a);
        rr[1] = rc * 1e-3;
        rr[kTable] = rt;
    }
    for (int i = 0; i <= kTable; ++i)
        cum[i] = dsoKingEnclosed(rr[i], rc, rt);
    std::vector<double> radius(all.size());
    for (double &r : radius)
    {
        const double x = rng.uniform(0.0, 1.0);
        // numpy.interp: the segment with cum[j] <= x < cum[j + 1]
        size_t j = static_cast<size_t>(std::upper_bound(cum.begin(), cum.end(), x) - cum.begin());
        if (j == 0)
            r = rr[0];
        else if (j > static_cast<size_t>(kTable))
            r = rr[kTable];
        else
        {
            --j;
            const double slope = (rr[j + 1] - rr[j]) / (cum[j + 1] - cum[j]);
            r = slope * (x - cum[j]) + rr[j];
        }
    }
    const double sq = std::sqrt(q);
    for (size_t i = 0; i < all.size(); ++i)
    {
        const double th = rng.uniform(0.0, 2.0 * kPi);
        all[i].eastArcsec = radius[i] * std::cos(th) * sq;
        all[i].northArcsec = radius[i] * std::sin(th) / sq;
    }
    finishStarList(list, all, notBrighterThanV, true);
    return list;
}

DsoStarList dsoOpenClusterStars(const DsoObject &obj, double notBrighterThanV)
{
    DsoStarList list;
    list.totalFlux = dsoTotalFlux(obj, DsoBand::V);
    const int n = obj.starCount;
    if (obj.kind != DsoKind::OpenCluster || n <= 0 || !(list.totalFlux > 0.0))
        return list;
    double ratio = std::pow(10.0, 0.4 * (obj.v1 - obj.v)); // total flux / the brightest star's
    ratio = std::min(std::max(ratio, 1.2), static_cast<double>(n));
    std::vector<double> w(static_cast<size_t>(n));
    double lo = 0.0, hi = 8.0, p = 0.0, sum = 0.0;
    for (int it = 0; it < 80; ++it)
    {
        p = 0.5 * (lo + hi);
        sum = 0.0;
        for (int i = 1; i <= n; ++i)
            sum += std::pow(static_cast<double>(i), -p);
        if (sum > ratio)
            lo = p;
        else
            hi = p;
    }
    sum = 0.0;
    for (int i = 1; i <= n; ++i)
    {
        w[static_cast<size_t>(i - 1)] = std::pow(static_cast<double>(i), -p);
        sum += w[static_cast<size_t>(i - 1)];
    }
    NumpyRng rng(obj.seed);
    const double a = 0.3 * obj.diamArcmin * 60.0; // Plummer scale = projected half-number radius
    std::vector<DsoStar> all(static_cast<size_t>(n));
    std::vector<double> radius(static_cast<size_t>(n));
    for (double &r : radius)
    {
        const double u = rng.uniform(0.0, 0.9); // truncated at 3 a
        r = a * std::sqrt(u / (1.0 - u));
    }
    for (size_t i = 0; i < all.size(); ++i)
    {
        const double th = rng.uniform(0.0, 2.0 * kPi);
        all[i].eastArcsec = radius[i] * std::cos(th);
        all[i].northArcsec = radius[i] * std::sin(th);
        all[i].v = -2.5 * std::log10(list.totalFlux * w[i] / sum);
    }
    finishStarList(list, all, notBrighterThanV, false);
    return list;
}

void dsoStarToSky(const DsoObject &obj, const DsoStar &star, double &raDeg, double &decDeg)
{
    const double ra = obj.raDeg * kRadPerDeg, dec = obj.decDeg * kRadPerDeg;
    const double sa = std::sin(ra), ca = std::cos(ra), sd = std::sin(dec), cd = std::cos(dec);
    const double xi = star.eastArcsec / kArcsecPerRad, eta = star.northArcsec / kArcsecPerRad;
    const double x = cd * ca + xi * -sa + eta * -sd * ca;
    const double y = cd * sa + xi * ca + eta * -sd * sa;
    const double z = sd + eta * cd;
    double a = std::atan2(y, x) * kDegPerRad;
    if (a < 0.0)
        a += 360.0;
    raDeg = a;
    decDeg = std::atan2(z, std::hypot(x, y)) * kDegPerRad;
}

// ------------------------------------------------------------------------------------------------- raster
namespace
{
struct RasterMap
{
    double centre[3], right[3], up[3]; // the picture's tangent frame
    double oc[3], oe[3], on[3];        // the object's: centre, east, north
    double scaleRad, halfW, halfH, scaleArcsec;

    // Picture pixel coordinates -> offset from the object (arcsec) and the area factor of the map.
    void toObject(double px, double py, double &x, double &y, double &weight) const
    {
        const double X = (px - halfW) * scaleRad, Y = (halfH - py) * scaleRad;
        const double d[3] = {centre[0] + X * right[0] + Y * up[0], centre[1] + X * right[1] + Y * up[1],
                             centre[2] + X * right[2] + Y * up[2]};
        const double w = d[0] * oc[0] + d[1] * oc[1] + d[2] * oc[2];
        const double inv = w > 1e-6 ? 1.0 / w : 0.0;
        x = (d[0] * oe[0] + d[1] * oe[1] + d[2] * oe[2]) * inv * kArcsecPerRad;
        y = (d[0] * on[0] + d[1] * on[1] + d[2] * on[2]) * inv * kArcsecPerRad;
        weight = inv * inv * inv;
    }
};

// Flux of the square cell of side s (pixels) centred on (px, py).
double integrateCell(const Smooth &m, const RasterMap &map, double px, double py, double s, int depth)
{
    double x, y, w;
    map.toObject(px, py, x, y, w);
    if (w == 0.0)
        return 0.0;
    const double sArc = s * map.scaleArcsec;
    if (std::sqrt(x * x + y * y) - 0.71 * sArc > m.support)
        return 0.0; // wholly outside the model
    if (depth >= 9 || sArc <= m.cellLimit(x, y, sArc))
        return m.sb(x, y) * w * sArc * sArc;
    constexpr int kSplit = 5;
    const double sub = s / kSplit;
    double sum = 0.0;
    for (int j = 0; j < kSplit; ++j)
        for (int i = 0; i < kSplit; ++i)
            sum += integrateCell(m, map, px + (i + 0.5 - 0.5 * kSplit) * sub, py + (j + 0.5 - 0.5 * kSplit) * sub, sub, depth + 1);
    return sum;
}
} // namespace

DsoRasterResult dsoRasterizeSmooth(const DsoObject &obj, const DsoRaster &raster, float *image, DsoBand band,
                                   double fluxScale, double cutoffRadii)
{
    DsoRasterResult res;
    if (!image || raster.width <= 0 || raster.height <= 0 || !(raster.arcsecPerPixel > 0.0) || fluxScale == 0.0)
        return res;
    const Smooth m(obj, band, cutoffRadii);
    if (!m.valid)
        return res;
    SkyField f;
    f.raDeg = raster.raDeg;
    f.decDeg = raster.decDeg;
    f.rollDeg = raster.rollDeg;
    const SkyFieldFrame frame(f);
    RasterMap map;
    for (int i = 0; i < 3; ++i)
    {
        map.centre[i] = frame.centre[i];
        map.right[i] = frame.right[i];
        map.up[i] = frame.up[i];
        map.oc[i] = obj.unit[i];
    }
    {
        const double ra = obj.raDeg * kRadPerDeg, dec = obj.decDeg * kRadPerDeg;
        const double sa = std::sin(ra), ca = std::cos(ra), sd = std::sin(dec), cd = std::cos(dec);
        map.oe[0] = -sa, map.oe[1] = ca, map.oe[2] = 0.0;
        map.on[0] = -sd * ca, map.on[1] = -sd * sa, map.on[2] = cd;
    }
    map.scaleArcsec = raster.arcsecPerPixel;
    map.scaleRad = raster.arcsecPerPixel / kArcsecPerRad;
    map.halfW = std::isnan(raster.boresightX) ? 0.5 * raster.width : raster.boresightX; // the boresight's pixel
    map.halfH = std::isnan(raster.boresightY) ? 0.5 * raster.height : raster.boresightY;

    // The object's place in the picture.
    const double w = obj.unit[0] * frame.centre[0] + obj.unit[1] * frame.centre[1] + obj.unit[2] * frame.centre[2];
    if (w < 0.2)
        return res; // more than 78 deg off the boresight: not a gnomonic picture any more
    const double ox = (obj.unit[0] * frame.right[0] + obj.unit[1] * frame.right[1] + obj.unit[2] * frame.right[2]) / w;
    const double oy = (obj.unit[0] * frame.up[0] + obj.unit[1] * frame.up[1] + obj.unit[2] * frame.up[2]) / w;
    const double pxc = map.halfW + ox / map.scaleRad, pyc = map.halfH - oy / map.scaleRad;
    const double total = dsoTotalFlux(obj, band) * fluxScale;

    if (obj.radiusArcsec / raster.arcsecPerPixel < 0.01)
    {
        // Far below a pixel: a point, split bilinearly between the four pixel centres around it.
        res.point = true;
        const double fx = pxc - 0.5, fy = pyc - 0.5;
        const double x0 = std::floor(fx), y0 = std::floor(fy);
        const double wx = fx - x0, wy = fy - y0;
        const double wgt[4] = {(1 - wx) * (1 - wy), wx * (1 - wy), (1 - wx) * wy, wx * wy};
        res.x0 = static_cast<int>(std::clamp(x0, 0.0, static_cast<double>(raster.width)));
        res.y0 = static_cast<int>(std::clamp(y0, 0.0, static_cast<double>(raster.height)));
        res.x1 = static_cast<int>(std::clamp(x0 + 2.0, 0.0, static_cast<double>(raster.width)));
        res.y1 = static_cast<int>(std::clamp(y0 + 2.0, 0.0, static_cast<double>(raster.height)));
        for (int k = 0; k < 4; ++k)
        {
            const double xi = x0 + (k & 1), yi = y0 + (k >> 1);
            if (xi < 0.0 || yi < 0.0 || xi >= raster.width || yi >= raster.height)
                continue;
            const float add = static_cast<float>(total * wgt[k]);
            image[static_cast<size_t>(yi) * raster.width + static_cast<size_t>(xi)] += add;
            res.fluxAdded += static_cast<double>(add);
        }
        return res;
    }

    // The pixel box that holds the model's support (stretched by the gnomonic scale off-axis), clamped.
    const double reach = m.support / raster.arcsecPerPixel / (w * w) + 2.0;
    res.x0 = static_cast<int>(std::clamp(std::floor(pxc - reach), 0.0, static_cast<double>(raster.width)));
    res.x1 = static_cast<int>(std::clamp(std::ceil(pxc + reach), 0.0, static_cast<double>(raster.width)));
    res.y0 = static_cast<int>(std::clamp(std::floor(pyc - reach), 0.0, static_cast<double>(raster.height)));
    res.y1 = static_cast<int>(std::clamp(std::ceil(pyc + reach), 0.0, static_cast<double>(raster.height)));
    if (!raster.exact && m.support <= kDsoStampSupportPx * raster.arcsecPerPixel)
    {
        // A small object: rings about its own centre in its own tangent plane (no area factor: the samples carry
        // true solid angle), each sample into the pixel it lands in.
        res.stamp = true;
        const int bw = res.x1 - res.x0, bh = res.y1 - res.y0;
        if (bw <= 0 || bh <= 0)
            return res;
        std::vector<double> acc(static_cast<size_t>(bw) * bh, 0.0);
        // `side`: the sample's own size in pixels (at most a quarter): its light goes to the pixels a square of
        // that side covers, by area, so a pixel's flux does not depend on which side of its edge a sample fell.
        auto deposit = [&](double x, double y, double flux, double side) {
            const double xr = x / kArcsecPerRad, yr = y / kArcsecPerRad;
            const double d[3] = {map.oc[0] + xr * map.oe[0] + yr * map.on[0], map.oc[1] + xr * map.oe[1] + yr * map.on[1],
                                 map.oc[2] + xr * map.oe[2] + yr * map.on[2]};
            const double wz = d[0] * map.centre[0] + d[1] * map.centre[1] + d[2] * map.centre[2];
            if (wz < 1e-6)
                return;
            const double px = map.halfW + (d[0] * map.right[0] + d[1] * map.right[1] + d[2] * map.right[2]) / wz / map.scaleRad;
            const double py = map.halfH - (d[0] * map.up[0] + d[1] * map.up[1] + d[2] * map.up[2]) / wz / map.scaleRad;
            const double h = 0.5 * side;
            const double i0 = std::floor(px - h), i1 = std::floor(px + h), j0 = std::floor(py - h), j1 = std::floor(py + h);
            const double wx0 = i1 > i0 ? (i0 + 1.0 - (px - h)) / side : 1.0, wy0 = j1 > j0 ? (j0 + 1.0 - (py - h)) / side : 1.0;
            const double wx[2] = {wx0, 1.0 - wx0}, wy[2] = {wy0, 1.0 - wy0};
            for (int b = 0; b < 2; ++b)
                for (int a = 0; a < 2; ++a)
                {
                    const double fi = i0 + a - res.x0, fj = j0 + b - res.y0, wgt = wx[a] * wy[b];
                    if (wgt <= 0.0 || fi < 0.0 || fj < 0.0 || fi >= bw || fj >= bh)
                        continue;
                    acc[static_cast<size_t>(fj) * bw + static_cast<size_t>(fi)] += flux * wgt;
                }
        };
        const double step = 0.25 * raster.arcsecPerPixel;
        const double radial = std::min(step, m.support / 128.0); // a shell's two edges are square-root kinks
        // From a millionth of the support: a de Vaucouleurs cusp still falls by half between there and a
        // ten-thousandth (M87 keeps 0.6 % of its light inside 1e-4 of its support). Far inside a pixel the rings
        // only have to add up: 8 samples, 10 % apart.
        const double fine = 0.02 * raster.arcsecPerPixel;
        double r = std::min(1e-6 * m.support, 0.01 * raster.arcsecPerPixel);
        deposit(0.0, 0.0, m.sb(0.5 * r, 0.0) * kPi * r * r, 2.0 * r / raster.arcsecPerPixel);
        int ring = 0;
        while (r < m.support)
        {
            const double r1 = std::min(m.support, r + std::min((r < fine ? 0.10 : 0.05) * r, radial));
            const double rm = 0.5 * (r + r1);
            const int nTh = r < fine ? 8 : static_cast<int>(std::clamp(std::ceil(2.0 * kPi * rm / step), 16.0, 512.0));
            const double area = kPi * (r1 * r1 - r * r) / nTh;
            const double phase = std::fmod(0.61803398875 * ring, 1.0); // no two rings line up
            for (int k = 0; k < nTh; ++k)
            {
                const double th = (k + phase) * (2.0 * kPi / nTh);
                const double x = rm * std::cos(th), y = rm * std::sin(th);
                const double v = m.sb(x, y) * area;
                if (v > 0.0)
                    deposit(x, y, v, std::max(r1 - r, 2.0 * kPi * rm / nTh) / raster.arcsecPerPixel);
            }
            r = r1;
            ++ring;
        }
        for (int j = 0; j < bh; ++j)
            for (int i = 0; i < bw; ++i)
            {
                const double v = acc[static_cast<size_t>(j) * bw + i] * fluxScale;
                if (v == 0.0)
                    continue;
                const float add = static_cast<float>(v);
                image[static_cast<size_t>(j + res.y0) * raster.width + static_cast<size_t>(i + res.x0)] += add;
                res.fluxAdded += static_cast<double>(add);
            }
        return res;
    }
    // Pixels are independent, so a large box (M31 on `widefield`: 12 M pixels, 1.5 s on one thread) is cut into
    // rows for the machine's cores. Each row keeps its own sum and the sums are added in row order: the image and
    // the reported flux do not depend on the number of threads.
    const int rows = res.y1 - res.y0, cols = res.x1 - res.x0;
    if (rows <= 0 || cols <= 0)
        return res;
    std::vector<double> rowFlux(static_cast<size_t>(rows), 0.0);
    auto band0 = [&](int jBegin, int jEnd) {
        for (int j = jBegin; j < jEnd; ++j)
        {
            double sum = 0.0;
            for (int i = res.x0; i < res.x1; ++i)
            {
                const double v = integrateCell(m, map, i + 0.5, j + 0.5, 1.0, 0) * fluxScale;
                if (v == 0.0)
                    continue;
                const float add = static_cast<float>(v);
                image[static_cast<size_t>(j) * raster.width + static_cast<size_t>(i)] += add;
                sum += static_cast<double>(add);
            }
            rowFlux[static_cast<size_t>(j - res.y0)] = sum;
        }
    };
    const int workers = static_cast<size_t>(rows) * cols >= kDsoRasterThreadPixels
                            ? std::min(rows, raster.threads > 0 ? raster.threads : static_cast<int>(std::clamp(std::thread::hardware_concurrency(), 1u, 16u)))
                            : 1;
    if (workers <= 1)
        band0(res.y0, res.y1);
    else
    {
        // Rows are handed out a few at a time: the cost is in the rows through the core, not spread evenly.
        std::atomic<int> nextRow{res.y0};
        auto work = [&]() {
            constexpr int kChunk = 8;
            for (;;)
            {
                const int j = nextRow.fetch_add(kChunk);
                if (j >= res.y1)
                    return;
                band0(j, std::min(j + kChunk, res.y1));
            }
        };
        std::vector<std::thread> pool;
        for (int t = 1; t < workers; ++t)
            pool.emplace_back(work);
        work();
        for (std::thread &th : pool)
            th.join();
    }
    for (double v : rowFlux)
        res.fluxAdded += v;
    return res;
}

} // namespace photo
