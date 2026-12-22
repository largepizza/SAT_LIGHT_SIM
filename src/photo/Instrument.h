#pragma once
// Photo mode's instrument table (data/instruments.json) and its unit functions. No Vulkan, no app state: the same
// numbers serve the sensor target (SatelliteSimPhoto.cpp), the gate (tools/harness/sensor_gate.py re-derives them) and
// later the FITS header. docs/subsystems/photo-mode.md, "Units".
//
// Units: lengths in the JSON's own (mm, um), angles in arcsec / degrees as named, areas m^2, flux in photons or
// electrons per second. A magnitude is Vega (B, V, R, I, L) or AB (g, r), as the band table says.

#include "PupilPsf.h"

#include <cmath>
#include <string>
#include <vector>

namespace photo
{

// A photometric band: the photon flux of a magnitude-0 source above the atmosphere, photons / s / m^2.
// Z = 1.51e7 x F_nu[Jy] x dlambda/lambda (Bessell 1979 as tabulated: B 4260 Jy x 0.22, V 3640 x 0.16, R 3080 x 0.23,
// I 2550 x 0.19). g, r are AB (3631 Jy). L is a clear 400-700 nm luminance band (approximate).
struct BandDef
{
    const char *name;
    double zeroPhotons; // photons / s / m^2 at magnitude 0
    double lambdaNm;    // effective wavelength (the diffraction term)
    bool ab;            // AB system (else Vega)
};
const BandDef *findBand(const std::string &name); // case-sensitive ("R" is Cousins R, "r" is Sloan r); null = unknown
// A star's magnitude in `band` from its V and B-V (colour relations, photo-mode.md "Bands"). Unknown band: V.
double bandMagFromV(const std::string &band, double v, double bv);
constexpr double kSolarBV = 0.65; // the Sun's B-V: a satellite reflects a solar spectrum

// ── Emission lines (photo-mode.md, "Nebula layers in exposures") ──
// One Rayleigh, in photons s^-1 m^-2 arcsec^-2, at any wavelength: 1e10 / (4 pi) per steradian.
constexpr double kRayleighPhotons = 0.018704231524287653; // 1e10 / (4 pi) x (pi / 648000)^2
// A band's response at one wavelength, relative to its peak (0..1): what a line's photons are multiplied by where a
// continuum goes through the band's zero point. ASSUMED curves (the band table has none), linear between knots:
// Bessell (1990) B, V, R, I as remembered for a mono camera's filters; a Sony colour filter array's R / G / B when
// `bayer` is true (representative shapes, the IR-cut filter at 700 nm included); L is 1 from 400 to 700 nm; g, r are
// trapezoids; the narrowband filters Ha / OIII / SII are top-hats 7 nm wide. An unknown band: 0.
double bandResponse(const std::string &band, double lambdaNm, bool bayer);
// The integral of that curve, nm: what the band's zero point would use as its width were the two consistent.
double bandResponseWidthNm(const std::string &band, bool bayer);
// The filters a mono instrument takes (Instrument::setFilter): the BandDef names.
std::vector<std::string> filterNames();

enum class Mount
{
    Fixed,
    AltAz,
    Equatorial,
};
const char *mountName(Mount m);

struct InstrumentBand
{
    std::string name;       // a BandDef name
    double qe = 0.8;        // electrons per photon reaching the sensor in this band
    double zeroPhotons = 0; // from the band table (loader)
    double lambdaNm = 550;
};

struct Instrument
{
    std::string id, name, verified;
    // Optics
    double apertureMm = 100.0;
    double obstruction = 0.0;         // fraction of the diameter
    double focalMm = 1000.0;
    double throughput = 0.8;
    // A solar filter over the front of the instrument (2026-12-22): its density, 0 = none. Grey: 10^-solarNd of everything
    // that reaches the sensor (points, the scene, lines, the flare); the diffraction and the noise are the instrument's own.
    double solarNd = 0.0;
    double solarT() const { return solarNd > 0.0 ? std::pow(10.0, -solarNd) : 1.0; }
    int spiderVanes = 0;
    double blurFwhmUm = 0.0;          // the lens's own blur at the focal plane
    double effectiveApertureMm = 0.0; // > 0: the collecting area as an unobstructed diameter
    // The pupil, for the PSF (PupilPsf.h; photo-mode.md "The pupil PSF on the sensor"): spiderVanes radial vanes of
    // vaneWidthMm (0: aperture / 100), the first at vaneRotationDeg; struts that need not pass through the centre
    // (Rubin); an optional mask; aberrations (Zernike, waves RMS). irisBlades > 2 is the polygonal stop of a camera
    // lens: a regular polygon inscribed in the aperture circle, a vertex at irisRotationDeg (its edges throw the
    // "sunstar": 2 spikes per edge, which coincide in pairs for an even blade count).
    double vaneWidthMm = 0.0, vaneRotationDeg = 0.0;
    std::vector<PsfStrut> struts;
    PsfMask mask;
    PsfZernike aberrations;
    int irisBlades = 0;
    double irisRotationDeg = 0.0;
    // A camera lens's stop (f_number_max: the smallest stop it closes to; 0 = a telescope, no control). setFNumber moves
    // apertureMm (= focal / N), so the collecting area, the diffraction, the pupil PSF and the FITS APTDIA follow;
    // wideApertureMm is the table's aperture (wide open: the default, so nothing changes until a stop is set).
    double fNumberMax = 0.0;
    double wideApertureMm = 0.0, wideEffectiveApertureMm = 0.0;
    // Sensor
    int widthPx = 1024, heightPx = 1024;
    double pixelUm = 5.0;
    std::vector<InstrumentBand> bands; // 1 (mono + filter) or 3 (R, G, B)
    double readNoiseE = 2.0, darkEPerS = 0.0, fullWellE = 50000.0, gainEPerAdu = 1.0;
    // Hot pixels, when the camera's switch asks for them (hot_pixel_fraction, hot_pixel_e_per_s; no preset gives its
    // own): representative of an uncooled CMOS sensor, 0.02 % of the pixels at 20 e-/s mean extra dark current.
    double hotPixelFraction = 2e-4, hotPixelEPerS = 20.0;
    int bitDepth = 16;
    // A camera body's base ISO (base_iso; 0 = no ISO control, an astronomy camera): gainEPerAdu is the gain there.
    int baseIso = 0;
    bool bayer = false;
    std::string filter;
    // The bands and the label as the table gave them, kept by the first setFilter (empty until then).
    std::vector<InstrumentBand> baseBands;
    std::string baseFilter;
    // Mount
    Mount mount = Mount::Equatorial;
    double subExposureS = 30.0;

    // The collecting area, m^2: pi/4 D^2 (1 - obstruction^2), or pi/4 Deff^2 when the table gives Deff.
    double effectiveAreaM2() const;
    // The same x the solar filter's transmittance: what a rate metered at one stop and filter scales by at another.
    double lightAreaM2() const { return effectiveAreaM2() * solarT(); }
    // Arcsec per pixel at `bin` x `bin` binning: 206264.806 x pixel / focal length.
    double plateScaleArcsec(int bin = 1) const;
    // Pixels per radian of tangent-plane coordinate (focal length / pixel size).
    double focalPx(int bin = 1) const;
    // The gnomonic field of `px` pixels, degrees: 2 atan(px x pixel / (2 f)).
    double fieldDeg(double px, int bin = 1) const;
    double focalRatio() const { return focalMm / apertureMm; }
    // The stop: wide open (the table's aperture) to fNumberMax. N <= wide open (or 0) = wide open, exactly the table's
    // aperture; above fNumberMax = fNumberMax. False + err: no iris (a telescope) when N is not wide open.
    bool hasStop() const { return fNumberMax > 0.0; }
    double fNumberWide() const { return focalMm / (wideApertureMm > 0.0 ? wideApertureMm : apertureMm); }
    bool setFNumber(double n, std::string *err = nullptr);
    // The stops a UI steps through: wide open (its exact value), then the nominal third stops above it (1.8 2 2.2 2.5
    // 2.8 3.2 3.5 4 4.5 5 5.6 6.3 7.1 8 9 10 11 13 14 16 18 20 22 ...) to fNumberMax. A telescope: its one ratio.
    std::vector<double> fStops() const;
    // Electrons per second from a point source of magnitude `mag` in band index b (above the atmosphere: the caller
    // adds the extinction to the magnitude): Z_b 10^(-0.4 m) A_eff tau QE_b.
    double pointElectronsPerSec(double mag, int b) const;
    // Electrons per pixel per second from a surface brightness of `magPerArcsec2`: the same times the pixel's solid
    // angle in arcsec^2 (bin^2 pixels).
    double skyElectronsPerPxSec(double magPerArcsec2, int b, int bin = 1) const;
    // Band b's response at a wavelength, 0..1 (bandResponse with this sensor's kind of filter).
    double lineResponse(double lambdaNm, int b) const;
    // Electrons per pixel per second from an emission line of surface brightness `rayleighs` at `lambdaNm`:
    // R x kRayleighPhotons x the pixel's arcsec^2 x A_eff x tau x QE_b x lineResponse. A line is not a continuum: no
    // magnitude, no zero point. QE_b is the band's one number, taken as the QE at the line.
    double lineElectronsPerPxSec(double rayleighs, double lambdaNm, int b, int bin = 1) const;
    // Another filter in front of a mono sensor: a BandDef name (B V R I L g r Ha OIII SII; "ha", "oiii", "sii", "lum"
    // in any case), or "" / "none" / "default" for the table's own. The band keeps the table's QE. False + err: a
    // colour sensor, or an unknown name. Stars and the sky follow through the new band's zero point (a 7 nm filter
    // passes 7 nm of the continuum); lines follow through lineResponse.
    bool setFilter(const std::string &name, std::string *err = nullptr);
    // The Gaussian the phase-1 PSF uses, sigma in pixels: seeing (FWHM, arcsec) + diffraction (the Airy core's
    // Gaussian fit, sigma = 0.42 lambda / D; its first null is 1.22 lambda / D) + the lens blur, in quadrature.
    // The pixel itself is NOT in it: the splat integrates the Gaussian over each pixel's square exactly.
    double psfSigmaPx(double seeingFwhmArcsec, int b, int bin = 1) const;
    // The pupil as photo::buildPsf takes it (the iris, if any, as a transmission image).
    PsfOptics psfOptics() const;
    // The lens blur as an angle on the sky, arcsec FWHM (in the pupil PSF it joins the seeing in quadrature).
    double blurFwhmArcsec() const;
};

// Parses the table. False + err on a malformed file; an instrument with an unknown band is an error.
bool parseInstruments(const std::string &jsonText, std::vector<Instrument> &out, std::string &err);
bool loadInstruments(const std::string &path, std::vector<Instrument> &out, std::string &err);
// The compiled-in fallback when the file is missing: the 8-inch SCT of the worked check.
Instrument defaultInstrument();

} // namespace photo
