// Photo mode's instrument table and unit functions (Instrument.h).
#include "photo/Instrument.h"

#include <nlohmann/json.hpp>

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
};
} // namespace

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
        in.widthPx = s.value("width_px", in.widthPx);
        in.heightPx = s.value("height_px", in.heightPx);
        in.pixelUm = s.value("pixel_um", in.pixelUm);
        in.readNoiseE = s.value("read_noise_e", in.readNoiseE);
        in.darkEPerS = s.value("dark_e_per_s", in.darkEPerS);
        in.fullWellE = s.value("full_well_e", in.fullWellE);
        in.gainEPerAdu = s.value("gain_e_per_adu", in.gainEPerAdu);
        in.bitDepth = s.value("bit_depth", in.bitDepth);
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
