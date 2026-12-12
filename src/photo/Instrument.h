#pragma once
// Photo mode's instrument table (data/instruments.json) and its unit functions. No Vulkan, no app state: the same
// numbers serve the sensor target (SatelliteSimPhoto.cpp), the gate (tools/harness/sensor_gate.py re-derives them) and
// later the FITS header. docs/subsystems/photo-mode.md, "Units".
//
// Units: lengths in the JSON's own (mm, um), angles in arcsec / degrees as named, areas m^2, flux in photons or
// electrons per second. A magnitude is Vega (B, V, R, I, L) or AB (g, r), as the band table says.

#include "PupilPsf.h"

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
    // Sensor
    int widthPx = 1024, heightPx = 1024;
    double pixelUm = 5.0;
    std::vector<InstrumentBand> bands; // 1 (mono + filter) or 3 (R, G, B)
    double readNoiseE = 2.0, darkEPerS = 0.0, fullWellE = 50000.0, gainEPerAdu = 1.0;
    int bitDepth = 16;
    bool bayer = false;
    std::string filter;
    // Mount
    Mount mount = Mount::Equatorial;
    double subExposureS = 30.0;

    // The collecting area, m^2: pi/4 D^2 (1 - obstruction^2), or pi/4 Deff^2 when the table gives Deff.
    double effectiveAreaM2() const;
    // Arcsec per pixel at `bin` x `bin` binning: 206264.806 x pixel / focal length.
    double plateScaleArcsec(int bin = 1) const;
    // Pixels per radian of tangent-plane coordinate (focal length / pixel size).
    double focalPx(int bin = 1) const;
    // The gnomonic field of `px` pixels, degrees: 2 atan(px x pixel / (2 f)).
    double fieldDeg(double px, int bin = 1) const;
    double focalRatio() const { return focalMm / apertureMm; }
    // Electrons per second from a point source of magnitude `mag` in band index b (above the atmosphere: the caller
    // adds the extinction to the magnitude): Z_b 10^(-0.4 m) A_eff tau QE_b.
    double pointElectronsPerSec(double mag, int b) const;
    // Electrons per pixel per second from a surface brightness of `magPerArcsec2`: the same times the pixel's solid
    // angle in arcsec^2 (bin^2 pixels).
    double skyElectronsPerPxSec(double magPerArcsec2, int b, int bin = 1) const;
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
