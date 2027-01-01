// The night sky's spectra per term (SkySpectrum.h; photo-mode.md "The sky's colour"). tools/harness/sky_spectra.py
// computes the same numbers with its own code: change one, change both.
#include "photo/SkySpectrum.h"

#include "photo/Instrument.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace photo
{
namespace
{
constexpr double kJy = 1.51e7; // photons / s / m^2 per Jy per unit dlambda/lambda (Instrument.cpp kJyPhotons)
constexpr int kL0 = 300, kL1 = 1100; // the grid, 1 nm

struct Pt
{
    double x, y;
};
// Linear interpolation, extrapolated with the end segments' slopes. logY: in log(y).
double interp(const Pt *p, int n, double x, bool logY)
{
    int i = 1;
    if (x >= p[n - 1].x) i = n - 1;
    else
        while (i < n - 1 && x > p[i].x) ++i;
    const Pt &a = p[i - 1], &b = p[i];
    const double u = (x - a.x) / (b.x - a.x);
    if (logY) return std::exp(std::log(a.y) + (std::log(b.y) - std::log(a.y)) * u);
    return a.y + (b.y - a.y) * u;
}
// Vega's photon flux per nm at the Bessell (1979) band centres: 1.51e7 x F_nu / lambda (Instrument.cpp kBands).
const Pt kVega[] = {{360.0, kJy * 1810.0 / 360.0}, {440.0, kJy * 4260.0 / 440.0}, {550.0, kJy * 3640.0 / 550.0},
                    {640.0, kJy * 3080.0 / 640.0}, {790.0, kJy * 2550.0 / 790.0}};
double vega(double l) { return interp(kVega, 5, l, true); }
double abFlat(double l) { return kJy * 3631.0 / l; }
// The Sun's colours against Vega (Ramirez et al. 2012, ApJ 752, 5: U-B 0.166, B-V 0.653, V-Rc 0.356, V-Ic 0.702) as
// m_band - m_V at the band centres, linear in wavelength between them.
const Pt kSunColour[] = {{360.0, 0.166 + 0.653}, {440.0, 0.653}, {550.0, 0.0}, {640.0, -0.356}, {790.0, -0.702}};
double sun(double l) { return vega(l) * std::pow(10.0, -0.4 * interp(kSunColour, 5, l, false)); }
double gauss(double l, double c, double s)
{
    const double z = (l - c) / s;
    return std::exp(-0.5 * z * z);
}
// The night air's scattering of a source's light toward the eye: half Rayleigh (lambda^-4), half aerosol (Angstrom
// exponent 1.3) at 550 nm.
double scatter(double l)
{
    const double x = l / 550.0;
    return 0.5 * std::pow(x, -4.0) + 0.5 * std::pow(x, -1.3);
}
constexpr double kRayleighPh = 0.018704231524287653; // Instrument.h kRayleighPhotons

struct Line
{
    double nm, ph;
};
// A term: its continuum on the grid (photons / nm, any unit consistent with its lines) + lines (photons).
struct Spec
{
    std::vector<double> c; // kL1 - kL0 + 1 values
    std::vector<Line> lines;
};
template <class F> Spec onGrid(F f)
{
    Spec s;
    s.c.resize(kL1 - kL0 + 1);
    for (int i = 0; i <= kL1 - kL0; ++i) s.c[(size_t)i] = f((double)(kL0 + i));
    return s;
}

// The moonless natural sky at the zenith (photons s^-1 m^-2 nm^-1 arcsec^-2): zodiacal light + integrated starlight
// as a solar spectrum, ~half of the B and V sky (Noll et al. 2012, A&A 543, A92, Sect. 3.3: 0.10 at 550 nm); the
// airglow continuum (their Table 2: 80 photons s^-1 m^-2 um^-1 arcsec^-2 at 543 nm; its shape elsewhere assumed:
// lower in the blue, rising into the near infrared); the airglow lines at the Table 2 means (solar cycles 19-23):
// [OI] 557.7 nm 190 R, Na I D 43 R, [OI] 630.0 + 636.4 nm 190 R (3:1), O2 b-X(0-1) 864.5 nm 320 R, the OH Meinel bands
// (6-1)..(6-2) 3200 R over 642-858 nm (split by band as assumed below) + (7-3) at 882 nm, each band over ~10 nm.
Spec natural()
{
    static const Pt kCont[] = {{300.0, 0.040}, {400.0, 0.050}, {500.0, 0.070}, {543.0, 0.080},
                               {700.0, 0.080}, {850.0, 0.140}, {1100.0, 0.140}};
    const double zl = 0.10 / sun(550.0);
    Spec s = onGrid([&](double l) { return zl * sun(l) + interp(kCont, 7, l, false); });
    const Line ln[] = {{557.7, 190.0}, {589.0, 21.5}, {589.6, 21.5}, {630.0, 142.5}, {636.4, 47.5}, {864.5, 320.0}};
    for (const Line &x : ln) s.lines.push_back({x.nm, x.ph * kRayleighPh});
    const Line oh[] = {{650.0, 350.0}, {690.0, 300.0}, {728.0, 400.0}, {772.0, 350.0}, {791.0, 600.0}, {834.0, 1200.0}, {882.0, 1100.0}};
    for (const Line &b : oh)
    {
        s.lines.push_back({b.nm - 4.0, b.ph * 0.35 * kRayleighPh});
        s.lines.push_back({b.nm, b.ph * 0.3 * kRayleighPh});
        s.lines.push_back({b.nm + 4.0, b.ph * 0.35 * kRayleighPh});
    }
    return s;
}

// High-pressure sodium, an energy spectrum (the pressure-broadened, self-reversed D band; the 568.8, 615.4, 498.3,
// 466.7 and 819.5 nm Na lines), after published HPS spectra (e.g. Elvidge et al. 2010, Sensors 10, 3961); x lambda
// for photons.
double lampHps(double l)
{
    const double e = 1.0 * gauss(l, 582.0, 7.0) + 0.9 * gauss(l, 597.0, 7.0) + 0.25 * gauss(l, 590.0, 25.0) -
                     0.6 * gauss(l, 589.3, 2.0) + 0.6 * gauss(l, 568.5, 1.5) + 0.45 * gauss(l, 615.7, 1.5) +
                     0.12 * gauss(l, 498.2, 1.5) + 0.06 * gauss(l, 466.7, 1.5) + 0.5 * gauss(l, 819.5, 2.0) +
                     ((l >= 400.0 && l <= 560.0) ? 0.02 : 0.0);
    return std::max(e, 0.0) * l;
}
// Phosphor-converted white LEDs: a 450 nm pump (sigma 10 nm) + a broad phosphor (sigma 75 nm), energy, set so the lamp's
// colour in the colour sensor's bands is the Planckian locus's at its CCT (street LEDs are binned on it, ANSI C78.377):
// warm 4000 K pump 1.1 x the phosphor's peak at 600 nm; cool 5000 K pump 1.6, phosphor at 590 nm.
double lampLedWarm(double l) { return (1.1 * gauss(l, 450.0, 10.0) + gauss(l, 600.0, 75.0)) * l; }
double lampLedCool(double l) { return (1.6 * gauss(l, 450.0, 10.0) + gauss(l, 590.0, 75.0)) * l; }
// Metal halide as a 4200 K continuum, photons.
double planck4200(double l) { return std::pow(l * 1e-9, -4.0) / (std::exp(1.4388e7 / (l * 4200.0)) - 1.0); }

double signal(const Spec &s, const std::string &band, bool bayer)
{
    double sum = 0.0;
    for (int i = 0; i <= kL1 - kL0; ++i) sum += s.c[(size_t)i] * bandResponse(band, (double)(kL0 + i), bayer);
    for (const Line &x : s.lines) sum += x.ph * bandResponse(band, x.nm, bayer);
    return sum;
}

// The skyglow: the lamp mix (each lamp at unit V, weighted by its share of the light) x scatter().
Spec city(const LampMix &m)
{
    double (*const lamps[4])(double) = {lampHps, lampLedWarm, lampLedCool, planck4200};
    double w[4];
    cityLampShares(m, w);
    double k[4];
    for (int j = 0; j < 4; ++j)
    {
        const Spec one = onGrid(lamps[j]);
        k[j] = w[j] / signal(one, "V", false);
    }
    return onGrid([&](double l) {
        double v = 0.0;
        for (int j = 0; j < 4; ++j) v += k[j] * lamps[j](l);
        return scatter(l) * v;
    });
}

// Twilight: sunlight Rayleigh-scattered high up (lambda^-4) after a grazing path through the ozone layer, whose
// Chappuis band (5.2e-21 cm^2 at 602 nm, a Gaussian of sigma 55 nm here) takes yellow-orange out (Hulburt 1953, JOSA 43,
// 113: why the zenith stays blue); 300 DU x an ozone air mass of 10 on the grazing path (assumed).
Spec twilight()
{
    return onGrid([](double l) {
        const double tau = 5.2e-21 * gauss(l, 602.0, 55.0) * 8.07e18 * 10.0;
        return sun(l) * std::pow(l / 550.0, -4.0) * std::exp(-tau);
    });
}
// Moonlight: the Sun's spectrum reddened by the lunar albedo's slope (the Moon's B-V 0.92 against the Sun's 0.65,
// Allen's Astrophysical Quantities), x scatter().
Spec moon()
{
    return onGrid([](double l) { return sun(l) * std::max(1.0 + 0.0022 * (l - 550.0), 0.05) * scatter(l); });
}
Spec beam()
{
    return onGrid([](double l) { return sun(l) * scatter(l); });
}

double reference(const std::string &band, bool bayer)
{
    const BandDef *bd = findBand(band);
    const bool ab = bd && bd->ab;
    const Spec r = ab ? onGrid(abFlat) : onGrid(vega);
    return signal(r, band, bayer);
}

double factorOf(const Spec &s, const std::string &band, bool bayer)
{
    if (!bayer && (band == "V" || band == "G")) return 1.0; // V itself (a mono "G" is V's curve)
    const double refB = reference(band, bayer), refV = reference("V", false);
    const double sv = signal(s, "V", false);
    if (refB <= 0.0 || refV <= 0.0 || sv <= 0.0) return 1.0;
    return signal(s, band, bayer) / refB / (sv / refV);
}
} // namespace

const char *skyTermName(int term)
{
    static const char *k[kSkyTermCount] = {"natural", "city", "twilight", "moon", "beam"};
    return (term >= 0 && term < kSkyTermCount) ? k[term] : "?";
}

LampMix lampMixAt(double latDeg, double lonDeg)
{
    const double kD = 3.14159265358979323846 / 180.0;
    const double ux = std::cos(latDeg * kD) * std::cos(lonDeg * kD), uy = std::cos(latDeg * kD) * std::sin(lonDeg * kD),
                 uz = std::sin(latDeg * kD);
    const double la = std::asin(std::clamp(uz, -1.0, 1.0)) / kD + 2.5 * std::sin(3.1 * ux + 4.3 * uy + 1.1) + 1.5 * std::sin(7.9 * uy - 5.3 * uz);
    const double lo = std::atan2(uy, ux) / kD + 3.0 * std::sin(2.7 * uz + 5.1 * ux + 0.4) + 1.5 * std::sin(8.3 * ux + 6.1 * uz);
    auto ss = [](double a, double b, double x) {
        const double t = std::clamp((x - a) / (b - a), 0.0, 1.0);
        return t * t * (3.0 - 2.0 * t);
    };
    auto box = [&](double a0, double a1, double o0, double o1) {
        const double s = 3.0;
        return ss(a0 - s, a0 + s, la) * (1.0 - ss(a1 - s, a1 + s, la)) * ss(o0 - s, o0 + s, lo) * (1.0 - ss(o1 - s, o1 + s, lo));
    };
    double w[9] = {box(24, 72, -170, -52) + box(-48, -9, 112, 180),
                   box(-56, 24, -118, -34),
                   box(34, 46.5, -10, 42),
                   box(46.5, 72, -25, 30) + 0.5 * box(46.5, 60, 30, 42),
                   box(12, 34, -18, 62) + box(34, 46, 42, 75),
                   box(-36, 12, -20, 52),
                   box(5, 34, 62, 97) + 0.6 * box(-11, 21, 95, 130),
                   box(21, 46, 97, 146) + 0.4 * box(-11, 21, 95, 130),
                   box(46, 75, 42, 180) + 0.5 * box(46.5, 60, 30, 42)};
    double sum = 0.0;
    for (double v : w) sum += v;
    for (double &v : w) v = sum >= 1e-3 ? v / sum : 1.0 / 9.0;
    // sat_sky.frag kCsLamp: x the LED offset, y the cool-white share.
    static const double kLamp[9][2] = {{0.05, 0.3}, {-0.25, 0.3}, {0.0, 0.25}, {0.1, 0.4}, {0.0, 0.5},
                                       {-0.2, 0.3}, {0.0, 0.5},   {0.2, 0.75}, {-0.2, 0.3}};
    double lx = 0.0, ly = 0.0;
    for (int i = 0; i < 9; ++i) lx += w[i] * kLamp[i][0], ly += w[i] * kLamp[i][1];
    LampMix m;
    m.led = std::clamp(0.55 + lx + 0.35 * 0.5, 0.05, 0.95); // mix(0.25, 0.85, 0.5) + offset + 0.35 x the noise's mean
    m.cool = ly;
    return m;
}

double skyBandFactor(int term, const std::string &band, bool bayer, const LampMix &mix)
{
    switch (term)
    {
    case kSkyNatural: { static const Spec s = natural(); return factorOf(s, band, bayer); }
    case kSkyCity: return factorOf(city(mix), band, bayer);
    case kSkyTwilight: { static const Spec s = twilight(); return factorOf(s, band, bayer); }
    case kSkyMoon: { static const Spec s = moon(); return factorOf(s, band, bayer); }
    case kSkyBeam: { static const Spec s = beam(); return factorOf(s, band, bayer); }
    default: return 1.0;
    }
}

double solarBandFactor(const std::string &band, bool bayer)
{
    static const Spec s = onGrid(sun);
    return factorOf(s, band, bayer);
}

void cityGlowRgb(const LampMix &mix, double rgb[3])
{
    // The skyglow is linear in the lamps' shares (city(): each lamp at unit V, x scatter()), so its colour is the shares
    // times each lamp's own, worked out once: a call is a few multiplies (the eye asks on every 0.25-degree cell it
    // enters, which in orbit under time warp is every frame). Same numbers as factorOf(city(mix), band) / the Sun's.
    static const char *kRgb[3] = {"R", "G", "B"};
    struct Basis
    {
        double c[4][3];
        Basis()
        {
            double (*const lamps[4])(double) = {lampHps, lampLedWarm, lampLedCool, planck4200};
            for (int j = 0; j < 4; ++j)
            {
                const Spec one = onGrid(lamps[j]);
                const double v = signal(one, "V", false);
                const Spec sc = onGrid([&](double l) { return scatter(l) * lamps[j](l) / v; });
                for (int b = 0; b < 3; ++b)
                    c[j][b] = signal(sc, kRgb[b], true) / reference(kRgb[b], true) / std::max(solarBandFactor(kRgb[b], true), 1e-12);
            }
        }
    };
    static const Basis B;
    double w[4];
    cityLampShares(mix, w);
    for (int b = 0; b < 3; ++b) rgb[b] = w[0] * B.c[0][b] + w[1] * B.c[1][b] + w[2] * B.c[2][b] + w[3] * B.c[3][b];
    const double y = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2];
    for (int b = 0; b < 3; ++b) rgb[b] = y > 0.0 ? rgb[b] / y : 1.0;
}

void cityLampRgb(int lamp, double rgb[3])
{
    // A lamp seen directly (no scatter()): the same basis as cityGlowRgb's, worked out once.
    static const char *kRgb[3] = {"R", "G", "B"};
    struct Basis
    {
        double c[4][3];
        Basis()
        {
            double (*const lamps[4])(double) = {lampHps, lampLedWarm, lampLedCool, planck4200};
            for (int j = 0; j < 4; ++j)
            {
                const Spec one = onGrid(lamps[j]);
                const double v = signal(one, "V", false);
                double y = 0.0;
                for (int b = 0; b < 3; ++b)
                {
                    c[j][b] = signal(one, kRgb[b], true) / v / reference(kRgb[b], true) / std::max(solarBandFactor(kRgb[b], true), 1e-12);
                    y += (b == 0 ? 0.2126 : b == 1 ? 0.7152 : 0.0722) * c[j][b];
                }
                for (int b = 0; b < 3; ++b) c[j][b] = y > 0.0 ? c[j][b] / y : 1.0;
            }
        }
    };
    static const Basis B;
    const int j = std::clamp(lamp, 0, 3);
    for (int b = 0; b < 3; ++b) rgb[b] = B.c[j][b];
}

void cityLampMixRgb(const LampMix &mix, double rgb[3])
{
    double w[4];
    cityLampShares(mix, w);
    rgb[0] = rgb[1] = rgb[2] = 0.0;
    for (int j = 0; j < 4; ++j)
    {
        double c[3];
        cityLampRgb(j, c);
        for (int b = 0; b < 3; ++b) rgb[b] += w[j] * c[b];
    }
    const double y = 0.2126 * rgb[0] + 0.7152 * rgb[1] + 0.0722 * rgb[2];
    for (int b = 0; b < 3; ++b) rgb[b] = y > 0.0 ? rgb[b] / y : 1.0;
}

void cityLampShares(const LampMix &mix, double w[4])
{
    // The light's LED share: kCityLedShare x the place's, toward the 2040 lamps with mix.real (city_lamps.glsl cityLedShare's, the one blend every city light takes).
    const double led = mix.led * kCityLedShare * (1.0 - mix.real) + (1.0 - kCityOldLamps * (1.0 - mix.led)) * mix.real;
    const double wS = 0.85 * (1.0 - mix.cool);
    w[0] = 1.0 - led;
    w[1] = led * wS;
    w[2] = led * (0.85 - wS);
    w[3] = led * 0.15;
}

void skyTermRgb(int term, double rgb[3])
{
    if (term == kSkyCity) { cityGlowRgb(LampMix{}, rgb); return; }
    static double cache[kSkyTermCount][3];
    static bool done[kSkyTermCount] = {};
    if (term < 0 || term >= kSkyTermCount) { rgb[0] = rgb[1] = rgb[2] = 1.0; return; }
    if (!done[term])
    {
        static const char *kRgb[3] = {"R", "G", "B"};
        double c[3];
        for (int b = 0; b < 3; ++b)
            c[b] = skyBandFactor(term, kRgb[b], true, LampMix{}) / std::max(solarBandFactor(kRgb[b], true), 1e-12);
        const double y = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
        for (int b = 0; b < 3; ++b) cache[term][b] = y > 0.0 ? c[b] / y : 1.0;
        done[term] = true;
    }
    for (int b = 0; b < 3; ++b) rgb[b] = cache[term][b];
}

void starlightBalance(double inv[3])
{
    static const char *kRgb[3] = {"R", "G", "B"};
    for (int b = 0; b < 3; ++b) inv[b] = 1.0 / std::max(solarBandFactor(kRgb[b], true), 1e-12);
}

void starlightRgb(double bv, double rgb[3])
{
    double inv[3];
    starlightBalance(inv);
    static const char *kRgb[3] = {"R", "G", "B"};
    double c[3];
    for (int b = 0; b < 3; ++b) c[b] = std::pow(10.0, -0.4 * bandMagFromV(kRgb[b], 0.0, bv)) * inv[b];
    const double y = 0.2126 * c[0] + 0.7152 * c[1] + 0.0722 * c[2];
    for (int b = 0; b < 3; ++b) rgb[b] = c[b] / y;
}

void daylightBalance(const Instrument &inst, double wb[3])
{
    const bool bayer = inst.bayer && inst.bands.size() == 3;
    for (int b = 0; b < 3; ++b)
    {
        const int bb = b < (int)inst.bands.size() ? b : 0;
        const double e = inst.pointElectronsPerSec(0.0, bb) * solarBandFactor(inst.bands.empty() ? "V" : inst.bands[(size_t)bb].name, bayer);
        wb[b] = e > 0.0 ? 1.0 / e : 1.0;
    }
}

void colourLevels(const float med[3], const float span[3], const double wb[3], float black[3], float white[3], bool neutral)
{
    double mMax = 0.0, sB = 0.0;
    for (int b = 0; b < 3; ++b)
    {
        mMax = std::max(mMax, (double)med[b] * wb[b]);
        sB = std::max(sB, (double)span[b] * wb[b]);
    }
    if (!(mMax > 0.0) || !(sB > 0.0))
    {
        for (int b = 0; b < 3; ++b) black[b] = med[b], white[b] = med[b] + span[b];
        return;
    }
    const double k = neutral ? 1.0 : std::clamp(1.0 - kColourSkyShow * sB / mMax, 0.0, 1.0);
    for (int b = 0; b < 3; ++b)
    {
        black[b] = (float)(k * med[b]);
        white[b] = (float)(black[b] + sB / wb[b]);
    }
}

} // namespace photo
