// Photo mode's instrument table and unit functions (Instrument.h).
#include "photo/Instrument.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <sstream>

namespace photo
{
namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kArcsecPerRad = 206264.80624709636;
constexpr double kJyPhotons = 1.51e7; // photons / s / m^2 per Jy per unit dlambda/lambda (1e-26 / h)

// Bessell (1979) as tabulated (checked 2026-12-11 against the Case Western ASTR 620 and CfA Ay145 tables):
// F_nu at magnitude 0 and dlambda/lambda. g, r: AB, 3631 Jy, SDSS widths. L: Vega's photon flux over 400-700 nm
// from the B / V / R values (about 1050 photons/s/cm^2/A mean), approximate.
const BandDef kBands[] = {
    {"U", kJyPhotons * 1810.0 * 0.15, 360.0, false},
    {"B", kJyPhotons * 4260.0 * 0.22, 440.0, false},
    {"V", kJyPhotons * 3640.0 * 0.16, 550.0, false},
    {"R", kJyPhotons * 3080.0 * 0.23, 640.0, false},
    {"I", kJyPhotons * 2550.0 * 0.19, 790.0, false},
    {"G", kJyPhotons * 3640.0 * 0.16, 550.0, false}, // a colour camera's green: taken as V
    {"L", 3.15e10, 550.0, false},
    {"g", kJyPhotons * 3631.0 * 0.29, 477.0, true},
    {"r", kJyPhotons * 3631.0 * 0.22, 623.0, true},
    // Narrowband filters, 7 nm wide: 7 nm of the continuum at the line. H-alpha and [SII] take R's photon flux per
    // nm (7.27e7 at magnitude 0), [OIII] 5007 the value 45 % of the way from V's to B's (1.21e8: Vega at 500 nm).
    {"Ha", kJyPhotons * 3080.0 * 0.23 * 7.0 / (640.0 * 0.23), 656.28, false},
    {"OIII", (kJyPhotons * 3640.0 * 0.16 / (550.0 * 0.16) * 0.55 + kJyPhotons * 4260.0 * 0.22 / (440.0 * 0.22) * 0.45) * 7.0, 500.68, false},
    {"SII", kJyPhotons * 3080.0 * 0.23 * 7.0 / (640.0 * 0.23), 672.4, false},
};

// Response curves, peak 1, linear between knots (bandResponse). ASSUMED shapes: the band table has no curves.
// B, V, R, I: Bessell (1990) Table 2 as remembered, not looked up (their integrals are 96, 89, 159 and 130 nm against
// the zero points' 97, 88, 147 and 150 nm; I's shape is rough and holds none of the three nebular lines). The colour
// sensor's R / G / B: the shape of a Sony colour filter array (IMX571 colour) as remembered from the maker's
// relative-QE plot, representative only, under an IR-cut filter closing at 700 nm (integrals 100, 98, 94 nm).
struct Knot
{
    double nm, t;
};
const Knot kCurveB[] = {{360, 0.0}, {370, 0.030}, {380, 0.134}, {390, 0.567}, {400, 0.920}, {410, 0.978}, {420, 1.000}, {430, 0.978},
                        {440, 0.935}, {450, 0.853}, {460, 0.740}, {470, 0.640}, {480, 0.536}, {490, 0.424}, {500, 0.325}, {510, 0.235},
                        {520, 0.150}, {530, 0.095}, {540, 0.043}, {550, 0.009}, {560, 0.0}};
const Knot kCurveV[] = {{470, 0.0}, {480, 0.030}, {490, 0.163}, {500, 0.458}, {510, 0.780}, {520, 0.967}, {530, 1.000}, {540, 0.973},
                        {550, 0.898}, {560, 0.792}, {570, 0.684}, {580, 0.574}, {590, 0.461}, {600, 0.359}, {610, 0.270}, {620, 0.197},
                        {630, 0.135}, {640, 0.081}, {650, 0.045}, {660, 0.025}, {670, 0.017}, {680, 0.013}, {690, 0.009}, {700, 0.0}};
const Knot kCurveR[] = {{550, 0.0}, {560, 0.23}, {570, 0.74}, {580, 0.91}, {590, 0.98}, {600, 1.00}, {610, 0.98}, {620, 0.96},
                        {630, 0.93}, {640, 0.90}, {650, 0.86}, {660, 0.81}, {670, 0.78}, {680, 0.72}, {690, 0.67}, {700, 0.61},
                        {710, 0.56}, {720, 0.51}, {730, 0.46}, {740, 0.40}, {750, 0.35}, {800, 0.14}, {850, 0.03}, {900, 0.0}};
const Knot kCurveI[] = {{700, 0.0}, {710, 0.024}, {720, 0.232}, {730, 0.555}, {740, 0.785}, {750, 0.910}, {760, 0.965}, {770, 0.985},
                        {780, 0.990}, {790, 1.000}, {800, 0.990}, {810, 0.980}, {820, 0.950}, {830, 0.910}, {840, 0.860}, {850, 0.750},
                        {860, 0.560}, {870, 0.330}, {880, 0.150}, {890, 0.030}, {900, 0.0}};
const Knot kCurveU[] = {{300, 0.0}, {320, 0.25}, {340, 0.80}, {360, 1.00}, {380, 0.70}, {400, 0.10}, {420, 0.0}};
const Knot kCurveL[] = {{399.999, 0.0}, {400, 1.0}, {700, 1.0}, {700.001, 0.0}};
const Knot kCurveg[] = {{385, 0.0}, {405, 0.75}, {470, 1.00}, {530, 0.95}, {545, 0.50}, {560, 0.0}};
const Knot kCurver[] = {{540, 0.0}, {555, 0.50}, {570, 0.95}, {620, 1.00}, {670, 0.95}, {685, 0.50}, {700, 0.0}};
const Knot kCurveHa[] = {{652.779, 0.0}, {652.78, 1.0}, {659.78, 1.0}, {659.781, 0.0}};
const Knot kCurveOiii[] = {{497.179, 0.0}, {497.18, 1.0}, {504.18, 1.0}, {504.181, 0.0}};
const Knot kCurveSii[] = {{668.899, 0.0}, {668.9, 1.0}, {675.9, 1.0}, {675.901, 0.0}};
const Knot kCurveBayerR[] = {{560, 0.0}, {570, 0.05}, {580, 0.40}, {590, 0.85}, {600, 1.00}, {610, 0.98}, {620, 0.95}, {630, 0.92},
                             {640, 0.88}, {650, 0.84}, {660, 0.80}, {670, 0.75}, {680, 0.70}, {690, 0.60}, {700, 0.30}, {710, 0.0}};
const Knot kCurveBayerG[] = {{460, 0.0}, {470, 0.08}, {480, 0.25}, {490, 0.55}, {500, 0.80}, {510, 0.92}, {520, 0.98}, {530, 1.00},
                             {540, 0.98}, {550, 0.93}, {560, 0.85}, {570, 0.72}, {580, 0.55}, {590, 0.35}, {600, 0.20}, {610, 0.12},
                             {620, 0.08}, {650, 0.05}, {690, 0.05}, {700, 0.02}, {710, 0.0}};
const Knot kCurveBayerB[] = {{390, 0.0}, {400, 0.45}, {420, 0.80}, {440, 0.95}, {460, 1.00}, {480, 0.90}, {490, 0.75}, {500, 0.52},
                             {510, 0.30}, {520, 0.15}, {540, 0.05}, {560, 0.0}};
struct Curve
{
    const char *name;
    bool bayer;
    const Knot *k;
    int n;
};
#define PHOTO_CURVE(name, bayer, arr) {name, bayer, arr, (int)(sizeof(arr) / sizeof(arr[0]))}
const Curve kCurves[] = {
    PHOTO_CURVE("R", true, kCurveBayerR), PHOTO_CURVE("G", true, kCurveBayerG), PHOTO_CURVE("B", true, kCurveBayerB),
    PHOTO_CURVE("U", false, kCurveU),     PHOTO_CURVE("B", false, kCurveB),     PHOTO_CURVE("V", false, kCurveV),
    PHOTO_CURVE("G", false, kCurveV),     PHOTO_CURVE("R", false, kCurveR),     PHOTO_CURVE("I", false, kCurveI),
    PHOTO_CURVE("L", false, kCurveL),     PHOTO_CURVE("g", false, kCurveg),     PHOTO_CURVE("r", false, kCurver),
    PHOTO_CURVE("Ha", false, kCurveHa),   PHOTO_CURVE("OIII", false, kCurveOiii), PHOTO_CURVE("SII", false, kCurveSii),
};
#undef PHOTO_CURVE
const Curve *findCurve(const std::string &band, bool bayer)
{
    for (int pass = bayer ? 0 : 1; pass < 2; ++pass)
        for (const Curve &c : kCurves)
            if (c.bayer == (pass == 0) && band == c.name) return &c;
    return nullptr;
}
} // namespace

double bandResponse(const std::string &band, double lambdaNm, bool bayer)
{
    const Curve *c = findCurve(band, bayer);
    if (!c || lambdaNm <= c->k[0].nm || lambdaNm >= c->k[c->n - 1].nm) return 0.0;
    for (int i = 1; i < c->n; ++i)
        if (lambdaNm <= c->k[i].nm)
        {
            const double u = (lambdaNm - c->k[i - 1].nm) / (c->k[i].nm - c->k[i - 1].nm);
            return c->k[i - 1].t + (c->k[i].t - c->k[i - 1].t) * u;
        }
    return 0.0;
}

double bandResponseWidthNm(const std::string &band, bool bayer)
{
    const Curve *c = findCurve(band, bayer);
    double w = 0.0;
    for (int i = 1; c && i < c->n; ++i) w += 0.5 * (c->k[i].t + c->k[i - 1].t) * (c->k[i].nm - c->k[i - 1].nm);
    return w;
}

std::vector<std::string> filterNames()
{
    std::vector<std::string> out;
    for (const BandDef &b : kBands) out.push_back(b.name);
    return out;
}

const BandDef *findBand(const std::string &name)
{
    for (const BandDef &b : kBands)
        if (name == b.name)
            return &b;
    return nullptr;
}

double bandMagFromV(const std::string &band, double v, double bv)
{
    if (band == "B") return v + bv;
    if (band == "U") return v + bv + (bv < 0.0 ? 3.6 * bv : 0.9 * bv - 0.1); // rough (main sequence)
    if (band == "R") return v - 0.58 * bv;  // V - Rc (the Sun: 0.38 against 0.356 measured)
    if (band == "I") return v - 1.08 * bv;  // V - Ic (the Sun: 0.70 against 0.701)
    if (band == "g") return v + 0.60 * bv - 0.12; // Jester et al. 2005
    if (band == "r") return v - 0.42 * bv + 0.11; // Jester et al. 2005
    if (band == "Ha" || band == "SII") return v - 0.58 * bv; // the continuum at the line: as R
    if (band == "OIII") return v + 0.45 * bv;                // 500.7 nm: 45 % of the way from V to B
    return v; // V, G, L
}

const char *mountName(Mount m)
{
    switch (m)
    {
    case Mount::Fixed: return "fixed";
    case Mount::AltAz: return "altaz";
    default: return "equatorial";
    }
}

double Instrument::effectiveAreaM2() const
{
    if (effectiveApertureMm > 0.0)
        return 0.25 * kPi * (effectiveApertureMm * 1e-3) * (effectiveApertureMm * 1e-3);
    const double d = apertureMm * 1e-3;
    return 0.25 * kPi * d * d * (1.0 - obstruction * obstruction);
}

double Instrument::plateScaleArcsec(int bin) const { return kArcsecPerRad * (pixelUm * 1e-3 * bin) / focalMm; }

double Instrument::focalPx(int bin) const { return focalMm / (pixelUm * 1e-3 * bin); }

double Instrument::fieldDeg(double px, int bin) const
{
    return 2.0 * std::atan(0.5 * px / focalPx(bin)) * 180.0 / kPi;
}

double Instrument::pointElectronsPerSec(double mag, int b) const
{
    if (b < 0 || b >= (int)bands.size()) return 0.0;
    const InstrumentBand &bd = bands[(size_t)b];
    return bd.zeroPhotons * std::pow(10.0, -0.4 * mag) * effectiveAreaM2() * throughput * bd.qe;
}

double Instrument::skyElectronsPerPxSec(double magPerArcsec2, int b, int bin) const
{
    const double s = plateScaleArcsec(bin);
    return pointElectronsPerSec(magPerArcsec2, b) * s * s;
}

double Instrument::lineResponse(double lambdaNm, int b) const
{
    if (b < 0 || b >= (int)bands.size()) return 0.0;
    return bandResponse(bands[(size_t)b].name, lambdaNm, bayer && bands.size() == 3);
}

double Instrument::lineElectronsPerPxSec(double rayleighs, double lambdaNm, int b, int bin) const
{
    if (b < 0 || b >= (int)bands.size()) return 0.0;
    const double s = plateScaleArcsec(bin);
    return rayleighs * kRayleighPhotons * s * s * effectiveAreaM2() * throughput * bands[(size_t)b].qe * lineResponse(lambdaNm, b);
}

bool Instrument::setFilter(const std::string &nameIn, std::string *err)
{
    if (bands.size() != 1)
    {
        if (err) *err = id + " is a colour sensor: its filter array stays";
        return false;
    }
    if (baseBands.empty())
    {
        baseBands = bands;
        baseFilter = filter;
    }
    std::string low;
    for (const char c : nameIn) low += (char)std::tolower((unsigned char)c);
    if (low.empty() || low == "none" || low == "default" || low == "auto")
    {
        bands = baseBands;
        filter = baseFilter;
        return true;
    }
    std::string name = nameIn;
    if (low == "ha" || low == "halpha" || low == "h-alpha") name = "Ha";
    else if (low == "oiii" || low == "o3") name = "OIII";
    else if (low == "sii" || low == "s2") name = "SII";
    else if (low == "l" || low == "lum" || low == "clear") name = "L";
    else if (low == "v" || low == "b" || low == "i" || low == "u") name = std::string(1, (char)std::toupper((unsigned char)low[0]));
    const BandDef *bd = findBand(name);
    if (!bd || name == "G")
    {
        if (err) *err = "no filter \"" + nameIn + "\" (B V R I L g r Ha OIII SII | none)";
        return false;
    }
    InstrumentBand ib = baseBands[0];
    ib.name = bd->name;
    ib.zeroPhotons = bd->zeroPhotons;
    ib.lambdaNm = bd->lambdaNm;
    bands.assign(1, ib);
    filter = bd->name;
    return true;
}

bool Instrument::setFNumber(double n, std::string *err)
{
    if (wideApertureMm <= 0.0) wideApertureMm = apertureMm, wideEffectiveApertureMm = effectiveApertureMm;
    const double wide = focalMm / wideApertureMm;
    if (!(n > wide * (1.0 + 1e-6)))
    {
        apertureMm = wideApertureMm;
        effectiveApertureMm = wideEffectiveApertureMm;
        return true;
    }
    if (!hasStop())
    {
        if (err) *err = id + " has no iris: a telescope's aperture is fixed";
        return false;
    }
    const double nn = std::min(n, std::max(fNumberMax, wide));
    apertureMm = focalMm / nn;
    effectiveApertureMm = wideEffectiveApertureMm > 0.0 ? wideEffectiveApertureMm * apertureMm / wideApertureMm : 0.0;
    return true;
}

std::vector<double> Instrument::fStops() const
{
    static const double kNominal[] = {1.0, 1.1, 1.2, 1.4, 1.6, 1.8, 2.0, 2.2, 2.5, 2.8, 3.2, 3.5, 4.0, 4.5, 5.0, 5.6,
                                      6.3, 7.1, 8.0, 9.0, 10.0, 11.0, 13.0, 14.0, 16.0, 18.0, 20.0, 22.0, 25.0, 29.0, 32.0};
    const double wide = fNumberWide();
    std::vector<double> v{wide};
    if (!hasStop()) return v;
    for (const double s : kNominal)
        if (s > wide * 1.03 && s <= fNumberMax * 1.0001) v.push_back(s);
    return v;
}

double Instrument::psfSigmaPx(double seeingFwhmArcsec, int b, int bin) const
{
    const double scale = plateScaleArcsec(bin);
    const double lambdaM = (b >= 0 && b < (int)bands.size() ? bands[(size_t)b].lambdaNm : 550.0) * 1e-9;
    const double sSee = seeingFwhmArcsec / 2.3548200450309493;
    const double sDiff = 0.42 * lambdaM / (apertureMm * 1e-3) * kArcsecPerRad;
    const double sBlur = (blurFwhmUm / 2.3548200450309493) / (pixelUm * bin) * scale;
    return std::sqrt(sSee * sSee + sDiff * sDiff + sBlur * sBlur) / scale;
}

double Instrument::blurFwhmArcsec() const { return blurFwhmUm / pixelUm * plateScaleArcsec(1); }

PsfOptics Instrument::psfOptics() const
{
    PsfOptics o;
    o.apertureMm = apertureMm;
    o.obstruction = obstruction;
    o.vanes.count = spiderVanes;
    o.vanes.widthMm = spiderVanes > 0 ? (vaneWidthMm > 0.0 ? vaneWidthMm : apertureMm / 100.0) : 0.0;
    o.vanes.rotationDeg = vaneRotationDeg;
    o.struts = struts;
    o.mask = mask;
    o.zernike = aberrations;
    if (irisBlades > 2)
    {
        // The stop as a transmission image over the aperture's bounding square: a regular polygon inscribed in the
        // aperture circle, 4 x 4 samples per texel on its edges.
        const int n = 384, ss = 4;
        o.transmission.width = o.transmission.height = n;
        o.transmission.data.assign((size_t)n * n, 0.0f);
        const double apothem = std::cos(kPi / irisBlades);
        std::vector<double> nx((size_t)irisBlades), ny((size_t)irisBlades);
        for (int k = 0; k < irisBlades; ++k)
        {
            const double a = (irisRotationDeg + (k + 0.5) * 360.0 / irisBlades) * kPi / 180.0;
            nx[(size_t)k] = std::cos(a);
            ny[(size_t)k] = std::sin(a);
        }
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i)
            {
                int in = 0;
                for (int sy = 0; sy < ss; ++sy)
                    for (int sx = 0; sx < ss; ++sx)
                    {
                        const double x = ((i + (sx + 0.5) / ss) / n) * 2.0 - 1.0, y = ((j + (sy + 0.5) / ss) / n) * 2.0 - 1.0;
                        bool ok = true;
                        for (int k = 0; k < irisBlades && ok; ++k) ok = x * nx[(size_t)k] + y * ny[(size_t)k] <= apothem;
                        in += ok ? 1 : 0;
                    }
                o.transmission.data[(size_t)j * n + i] = (float)in / (float)(ss * ss);
            }
    }
    return o;
}

bool parseInstruments(const std::string &jsonText, std::vector<Instrument> &out, std::string &err)
{
    out.clear();
    nlohmann::json j = nlohmann::json::parse(jsonText, nullptr, false, true);
    if (j.is_discarded() || !j.is_object() || !j.contains("instruments") || !j["instruments"].is_array())
    {
        err = "instruments.json: not an object with an \"instruments\" array";
        return false;
    }
    for (const auto &e : j["instruments"])
    {
        if (!e.is_object()) continue;
        Instrument in;
        in.id = e.value("id", std::string());
        in.name = e.value("name", in.id);
        in.verified = e.value("verified", std::string());
        if (in.id.empty())
        {
            err = "instruments.json: an instrument without an id";
            return false;
        }
        const nlohmann::json o = e.value("optics", nlohmann::json::object());
        const nlohmann::json s = e.value("sensor", nlohmann::json::object());
        const nlohmann::json m = e.value("mount", nlohmann::json::object());
        in.apertureMm = o.value("aperture_mm", in.apertureMm);
        in.obstruction = o.value("obstruction", 0.0);
        in.focalMm = o.value("focal_mm", in.focalMm);
        in.throughput = o.value("throughput", in.throughput);
        in.spiderVanes = o.value("spider_vanes", 0);
        in.blurFwhmUm = o.value("blur_fwhm_um", 0.0);
        in.effectiveApertureMm = o.value("effective_aperture_mm", 0.0);
        in.vaneWidthMm = o.value("vane_width_mm", 0.0);
        in.vaneRotationDeg = o.value("vane_rotation_deg", 0.0);
        if (o.contains("struts") && o["struts"].is_array())
            for (const auto &st : o["struts"])
                in.struts.push_back({st.value("normal_deg", 0.0), st.value("offset_mm", 0.0), st.value("width_mm", 0.0)});
        if (o.contains("mask") && o["mask"].is_object())
        {
            const auto &mk = o["mask"];
            const std::string kind = mk.value("kind", std::string("none"));
            in.mask.kind = kind == "bahtinov" ? PsfMaskKind::Bahtinov : (kind == "hex" ? PsfMaskKind::HexSegments : PsfMaskKind::None);
            in.mask.rotationDeg = mk.value("rotation_deg", 0.0);
            in.mask.bahtinovPeriodMm = mk.value("period_mm", 0.0);
            in.mask.bahtinovAngleDeg = mk.value("angle_deg", 20.0);
            in.mask.hexFlatMm = mk.value("hex_flat_mm", 0.0);
            in.mask.hexGapMm = mk.value("hex_gap_mm", 0.0);
            in.mask.hexRings = mk.value("hex_rings", 0);
            in.mask.hexOmitCentre = mk.value("hex_omit_centre", false);
        }
        if (o.contains("aberrations") && o["aberrations"].is_object())
        {
            const auto &ab = o["aberrations"];
            PsfZernike &z = in.aberrations;
            z.defocus = ab.value("defocus", 0.0);
            z.astigOblique = ab.value("astig_oblique", 0.0);
            z.astigVertical = ab.value("astig_vertical", 0.0);
            z.comaY = ab.value("coma_y", 0.0);
            z.comaX = ab.value("coma_x", 0.0);
            z.trefoilY = ab.value("trefoil_y", 0.0);
            z.trefoilX = ab.value("trefoil_x", 0.0);
            z.spherical = ab.value("spherical", 0.0);
            z.referenceNm = ab.value("reference_nm", 550.0);
        }
        in.irisBlades = o.value("iris_blades", 0);
        in.irisRotationDeg = o.value("iris_rotation_deg", 0.0);
        in.fNumberMax = std::max(0.0, o.value("f_number_max", 0.0));
        in.widthPx = s.value("width_px", in.widthPx);
        in.heightPx = s.value("height_px", in.heightPx);
        in.pixelUm = s.value("pixel_um", in.pixelUm);
        in.readNoiseE = s.value("read_noise_e", in.readNoiseE);
        in.darkEPerS = s.value("dark_e_per_s", in.darkEPerS);
        in.fullWellE = s.value("full_well_e", in.fullWellE);
        in.hotPixelFraction = s.value("hot_pixel_fraction", in.hotPixelFraction);
        in.hotPixelEPerS = s.value("hot_pixel_e_per_s", in.hotPixelEPerS);
        in.gainEPerAdu = s.value("gain_e_per_adu", in.gainEPerAdu);
        in.bitDepth = s.value("bit_depth", in.bitDepth);
        in.baseIso = std::max(0, s.value("base_iso", 0));
        in.bayer = s.value("bayer", false);
        in.filter = s.value("filter", std::string());
        if (s.contains("bands") && s["bands"].is_array())
            for (const auto &b : s["bands"])
            {
                InstrumentBand ib;
                ib.name = b.value("name", std::string("V"));
                ib.qe = b.value("qe", 0.8);
                const BandDef *bd = findBand(ib.name);
                if (!bd)
                {
                    err = "instruments.json: " + in.id + ": unknown band \"" + ib.name + "\"";
                    return false;
                }
                ib.zeroPhotons = bd->zeroPhotons;
                ib.lambdaNm = bd->lambdaNm;
                in.bands.push_back(ib);
            }
        if (in.bands.size() != 1 && in.bands.size() != 3)
        {
            err = "instruments.json: " + in.id + ": bands must be 1 (mono) or 3 (R, G, B)";
            return false;
        }
        if (!(in.apertureMm > 0.0) || !(in.focalMm > 0.0) || !(in.pixelUm > 0.0) || in.widthPx < 1 || in.heightPx < 1 ||
            in.obstruction < 0.0 || in.obstruction >= 1.0)
        {
            err = "instruments.json: " + in.id + ": aperture, focal length, pixel and size must be positive";
            return false;
        }
        const std::string mt = m.value("type", std::string("equatorial"));
        in.mount = mt == "fixed" ? Mount::Fixed : (mt == "altaz" || mt == "alt-az" ? Mount::AltAz : Mount::Equatorial);
        in.subExposureS = m.value("sub_exposure_s", in.subExposureS);
        in.wideApertureMm = in.apertureMm;
        in.wideEffectiveApertureMm = in.effectiveApertureMm;
        out.push_back(std::move(in));
    }
    if (out.empty())
    {
        err = "instruments.json: no instruments";
        return false;
    }
    return true;
}

bool loadInstruments(const std::string &path, std::vector<Instrument> &out, std::string &err)
{
    std::ifstream f(path, std::ios::binary);
    if (!f)
    {
        err = "cannot open " + path;
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    return parseInstruments(ss.str(), out, err);
}

Instrument defaultInstrument()
{
    Instrument in;
    in.id = "sct8";
    in.name = "Amateur 8-inch SCT f/10, IMX571 mono + V";
    in.apertureMm = 203.2;
    in.obstruction = 0.31;
    in.focalMm = 2032.0;
    in.throughput = 0.8;
    in.widthPx = 6248;
    in.heightPx = 4176;
    in.pixelUm = 3.76;
    const BandDef *v = findBand("V");
    in.bands.push_back({"V", 0.8, v->zeroPhotons, v->lambdaNm});
    in.readNoiseE = 1.5;
    in.darkEPerS = 0.0022;
    in.fullWellE = 50000.0;
    in.gainEPerAdu = 0.76;
    in.filter = "V";
    in.mount = Mount::Equatorial;
    in.subExposureS = 30.0;
    return in;
}

} // namespace photo
