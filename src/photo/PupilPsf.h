#pragma once
// PupilPsf — the telescope / photo mode's optical point-spread function, from the pupil (photo mode plan 3.6).
//
//   PSF = sum over the band of |FFT(pupil)|^2, convolved with Moffat seeing, integrated over sensor pixels.
//
// CPU only, no Vulkan, no dependency beyond the standard library. One build costs tens to hundreds of
// milliseconds: it is run when the instrument changes, never per frame.
//
// Conventions
//   - Angles on the sky / sensor are arcseconds. Lengths in the pupil are millimetres. Wavelengths are nm.
//   - A kernel is row-major, data[row * size + col]; +x is increasing col, +y is increasing row. Angles
//     (vane rotation, spike direction) are degrees from +x towards +y.
//   - "Energy" is the fraction of the light the pupil transmits: the whole PSF, out to infinity, sums to 1.
//   - Zernike coefficients are Noll-normalised (RMS 1 over the unobstructed disc), in waves RMS at
//     PsfZernike::referenceNm; the optical path error is fixed, so the phase scales as referenceNm / lambda.

#include <vector>

namespace photo
{

// Radial spider vanes: `count` vanes from the centre to the edge, evenly spaced, the first at rotationDeg.
// A vane at angle a throws a spike pair at a + 90 and a + 270 degrees (4 vanes: 4 spikes, 3 vanes: 6).
struct PsfVanes
{
    int count = 0;
    double widthMm = 0.0;
    double rotationDeg = 0.0;
};

// A straight strut across the whole pupil that need not pass through the centre (Rubin's top-end supports):
// the line of points p with dot(p, n) = offsetMm, n = (cos, sin)(normalDeg). Its spikes lie along +-n.
struct PsfStrut
{
    double normalDeg = 0.0;
    double offsetMm = 0.0;
    double widthMm = 0.0;
};

enum class PsfMaskKind
{
    None,
    Bahtinov,    // three gratings: half the aperture at 0, two quadrants at +- bahtinovAngleDeg
    HexSegments, // a hexagonal segment tiling (flat-top), clipped by the aperture circle
};

struct PsfMask
{
    PsfMaskKind kind = PsfMaskKind::None;
    double rotationDeg = 0.0;
    double bahtinovPeriodMm = 0.0; // slit + bar; the slits are half the period wide
    double bahtinovAngleDeg = 20.0;
    double hexFlatMm = 0.0; // segment flat-to-flat
    double hexGapMm = 0.0;  // gap between neighbouring segments
    int hexRings = 0;       // > 0: keep only segments up to this ring around the centre
    bool hexOmitCentre = false;
};

// An arbitrary transmission mask (0..1), row-major, stretched over the aperture's bounding square
// [-D/2, +D/2]^2 (row 0 at -y) and sampled bilinearly. Empty: no mask.
struct PsfTransmissionImage
{
    int width = 0;
    int height = 0;
    std::vector<float> data;
};

// Wavefront error, Noll 4..11, waves RMS at referenceNm.
struct PsfZernike
{
    double defocus = 0.0;      // Z4
    double astigOblique = 0.0; // Z5  sin 2t
    double astigVertical = 0.0; // Z6  cos 2t
    double comaY = 0.0;        // Z7  sin t
    double comaX = 0.0;        // Z8  cos t
    double trefoilY = 0.0;     // Z9  sin 3t
    double trefoilX = 0.0;     // Z10 cos 3t
    double spherical = 0.0;    // Z11
    double referenceNm = 550.0;
};

struct PsfOptics
{
    double apertureMm = 100.0;
    double obstruction = 0.0; // central obstruction, fraction of the diameter
    PsfVanes vanes;
    std::vector<PsfStrut> struts;
    PsfMask mask;
    PsfTransmissionImage transmission;
    PsfZernike zernike;
};

// The band as discrete wavelengths with weights (energy weights; they are normalised to sum 1).
struct PsfBand
{
    std::vector<double> wavelengthNm;
    std::vector<double> weight;
    static PsfBand mono(double nm);
    static PsfBand flat(double loNm, double hiNm, int count); // equal weights at the centres of `count` slices
};

struct PsfSeeing
{
    double fwhmArcsec = 0.0; // 0: no atmosphere
    double moffatBeta = 4.765; // Trujillo et al. 2001: the Moffat that best fits Kolmogorov turbulence
};

struct PsfBuildParams
{
    PsfOptics optics;
    PsfBand band = PsfBand::mono(550.0);
    PsfSeeing seeing;
    double plateScaleArcsec = 1.0; // per sensor pixel
    int gridSize = 1024;           // internal FFT grid, a power of two
    double coreEnergy = 0.90;      // the core kernel grows until it holds this fraction ...
    int maxCoreSize = 31;          // ... or reaches this size (odd)
    int coreSize = 0;              // > 0: force the core size (odd)
    int wideSize = 129;            // wide-wing kernel size (odd); clamped to the trusted 65% of the grid. 0: no wide tier
    int oversample = 1;            // kernel samples per pixel per axis (odd, <= 15): sub-pixel phases, see PsfKernel
    bool describeWings = true;     // spike search + radial profile (PsfWings)
    double wingMaxRadiusArcsec = 0.0; // radial profile reach; 0: 4096 sensor pixels
};

// A pixel-integrated kernel. With oversample = 1, data[row * size + col] is the fraction of a star's light in the
// pixel (col - size/2, row - size/2) away from the pixel the star is centred in, and the kernel sums to 1.
// With oversample = os > 1 the same integral (still over one whole pixel) is given every 1 / os pixel:
// sample (x, y) is the pixel centred ((x - size/2) / os, (y - size/2) / os) pixels from the star. A star at a
// sub-pixel offset reads the samples at stride os starting at its phase; the centred phase sums to 1 and the
// other phases to within the kernel's edge loss of it. (Bilinear-shifting an os = 1 kernel instead blurs a
// sampled PSF; it is exact only when the core is far below a pixel.)
struct PsfKernel
{
    int size = 0;       // array dimension, odd: (pixels - 1) * oversample + 1
    int pixels = 0;     // footprint in sensor pixels, odd
    int oversample = 1;
    std::vector<float> data; // size * size
    double plateScaleArcsec = 0.0; // per sensor pixel (the sample pitch is plateScaleArcsec / oversample)
    double halfExtentArcsec = 0.0; // centre to the edge of the footprint
    double energyFraction = 0.0;   // of the whole PSF's energy inside this kernel's footprint (centred phase)
};

struct PsfSpike
{
    double angleDeg = 0.0;
    // Energy per arcsec of length along the spike, above the halo (PsfWings::radial), at PsfWings::radiusArcsec.
    // A star of flux F adds F * lineDensity(r) * dr to the pixels a length dr of the spike crosses.
    std::vector<float> lineDensity;
};

// The PSF far beyond any kernel: enough to draw a bright star's halo and spikes analytically.
struct PsfWings
{
    std::vector<float> radiusArcsec; // log-spaced, out to wingMaxRadiusArcsec
    std::vector<float> radial;       // the halo: azimuthal average between the spikes, energy per arcsec^2
    double measuredRadiusArcsec = 0.0; // samples beyond this are extrapolated (see the exponents)
    double radialExponent = -3.0;    // the asymptote of a hard-edged aperture
    // Line density along a spike beyond the measured radius: from a vane or strut of width w it follows the
    // band-averaged sinc^2(w r / lambda) (flat inside lambda / w, then this exponent on average); a mask's spike
    // (no single width) is extrapolated with the exponent alone.
    double spikeExponent = -2.0;
    std::vector<double> spikeSourceWidthMm; // per spike: the vane / strut width, 0 if it has none
    double spikeWidthArcsec = 0.0;   // transverse width of a spike (about 2 lambda / D)
    std::vector<PsfSpike> spikes;
    double energyBeyondGrid = 0.0;   // fraction of the PSF's energy outside the internal grid (extrapolated)
};

struct PsfResult
{
    bool ok = false;
    const char *error = "";
    PsfKernel core;    // for every star
    PsfKernel wide;    // wings only (zero where the core kernel is; its energyFraction is wingFraction); for
                       // stars above a flux threshold. Empty (size 0) when the grid has no room beyond the core
    double coreFraction = 0.0; // true energy fractions of the whole PSF
    double wingFraction = 0.0;
    double coreWeight = 1.0;   // renormalised so coreWeight + wingWeight = 1: draw F * coreWeight * core +
    double wingWeight = 0.0;   // F * wingWeight * wide for a bright star, F * core for a faint one
    double wingPeak = 0.0;     // largest value of wide.data
    PsfWings wings;
    double strehl = 1.0;       // band-weighted |<exp(i phi)>|^2 over the pupil
    double fwhmArcsec = 0.0;   // optics + seeing, before pixel integration
    // Diagnostics
    int gridSize = 0;
    int subSamples = 0;        // seeing-grid samples per pixel (odd)
    int fineFactor = 0;        // diffraction-grid samples per seeing-grid sample (odd)
    double fineScaleArcsec = 0.0;
    double minPupilSamples = 0.0; // pupil diameter in grid samples at the longest wavelength
    double buildMs = 0.0;
};

// The flux (in the renderer's units) above which a star's brightest wing pixel exceeds `floorPerPixel`.
inline double psfWingFluxThreshold(const PsfResult &r, double floorPerPixel)
{
    const double perUnitFlux = r.wingWeight * r.wingPeak;
    return perUnitFlux > 0.0 ? floorPerPixel / perUnitFlux : 1e300;
}

PsfResult buildPsf(const PsfBuildParams &params);

// Off-axis growth of the aberrations, in waves RMS at the edge of the field (normalised field radius h = 1):
// coma grows as h and points along the field direction, astigmatism and defocus (field curvature) as h^2.
struct PsfFieldAberration
{
    double comaWaves = 0.0;
    double astigWaves = 0.0;
    double defocusWaves = 0.0;
};

struct PsfFieldSet
{
    int gridN = 0;                 // gridN x gridN positions, row-major
    std::vector<double> fieldX;    // normalised, -1..+1 across the sensor's half-diagonal circle
    std::vector<double> fieldY;
    std::vector<PsfResult> psf;
};

// The same build at gridN x gridN field positions spanning halfWidth x halfHeight (normalised so the corner
// is at h = 1). Every position shares one core size (the on-axis one unless params.coreSize is set).
PsfFieldSet buildPsfFieldSet(const PsfBuildParams &params, const PsfFieldAberration &field, int gridN,
                             double aspect = 1.5);

// ---- Lower level, for tools and tests ----

// Pupil transmission (0..1) at (xMm, yMm), antialiased over a square sample of side sampleMm.
double psfPupilTransmission(const PsfOptics &optics, double xMm, double yMm, double sampleMm);
// Wavefront error in waves at referenceNm, at the point (xMm, yMm) of the pupil.
double psfWavefrontWaves(const PsfOptics &optics, double xMm, double yMm);

// The diffraction-only PSF on the internal fine grid: n * n doubles, centred on sample (n/2, n/2), as fractions
// of the energy through the pupil (the grid sums to a little under or over 1: the wings beyond its field are
// missing, the part of them the sampling folds back is not). Trust it out to ~0.65 of its half-width.
struct PsfFineGrid
{
    int n = 0;
    double scaleArcsec = 0.0;
    std::vector<double> data;
    double strehl = 1.0;
    double minPupilSamples = 0.0;
};
PsfFineGrid psfDiffractionGrid(const PsfOptics &optics, const PsfBand &band, double scaleArcsec, int n);

// Spike directions (degrees, 0..360) found in a fine grid's angular energy distribution.
std::vector<double> psfFindSpikes(const PsfFineGrid &grid);

} // namespace photo
