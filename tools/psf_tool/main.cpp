// PsfTool — the pupil PSF (src/photo/PupilPsf.cpp) without the app.
//
//   PsfTool selftest
//   PsfTool render out=<prefix> [key=value ...]
//
// render writes <prefix>.png (log stretch, +y up), <prefix>.f32 (raw little-endian float32, size x size,
// row-major, row 0 at -y) and <prefix>.json (sizes, energy split, wings, spikes); pupil=1 adds <prefix>_pupil.png.
// Keys (defaults in brackets):
//   aperture=mm [203]  obstruction=frac [0]  vanes=n [0]  vanewidth=mm [0]  vanerot=deg [0]
//   strut=normalDeg:offsetMm:widthMm (repeatable)
//   mask=none|bahtinov|hex  maskrot=deg  period=mm  bangle=deg [20]  hexflat=mm  hexgap=mm  hexrings=n  hexomit=0|1
//   defocus= astig5= astig6= coma7= coma8= tref9= tref10= sph=   (waves RMS at zref=nm [550])
//   lambda=nm [550]  or  band=loNm:hiNm:count
//   seeing=arcsec [0]  beta= [4.765]  scale=arcsec/px [1]  grid=N [1024]
//   core=size  coreenergy= [0.9]  maxcore= [31]  wide=size [129]  oversample=n [1] (kernel samples per pixel)
//   kernel=full|core|wide [full: coreWeight * core + wingWeight * wide over the wide extent]
//   decades= [6] (PNG range below the peak)  zoom= (PNG pixels per kernel pixel; default fits ~768 px)

#include "../../src/photo/PupilPsf.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#ifdef _MSC_VER
#pragma warning(pop)
#endif

using namespace photo;

namespace
{

constexpr double kPi = 3.14159265358979323846;
constexpr double kArcsecPerRad = 206264.806247096;

int g_fail = 0;

void check(const char *name, bool ok, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::printf("[%s] %-28s %s\n", ok ? "PASS" : "FAIL", name, buf);
    if (!ok)
        ++g_fail;
}

double angDiff(double a, double b)
{
    double d = std::fmod(std::fabs(a - b), 360.0);
    return d > 180.0 ? 360.0 - d : d;
}

// First minimum of the grid along one axis direction, refined with a parabola (the intensity is quadratic at a null).
double firstNullSamples(const PsfFineGrid &g, int dx, int dy)
{
    const int n = g.n, c = n / 2;
    auto at = [&](int k) { return g.data[static_cast<size_t>(c + dy * k) * n + (c + dx * k)]; };
    for (int k = 1; k < n / 2 - 2; ++k)
    {
        if (at(k) < at(k - 1) && at(k) <= at(k + 1))
        {
            const double a = at(k - 1), b = at(k), d = at(k + 1);
            const double den = a - 2.0 * b + d;
            return k + (den != 0.0 ? 0.5 * (a - d) / den : 0.0);
        }
    }
    return 0.0;
}

void testAiry()
{
    PsfOptics o;
    o.apertureMm = 100.0;
    const double lam = 550.0;
    const double lamOverD = lam * 1e-6 / o.apertureMm * kArcsecPerRad;
    const int q = 16, n = 2048;
    const PsfFineGrid g = psfDiffractionGrid(o, PsfBand::mono(lam), lamOverD / q, n);
    double r0 = 0.0;
    const int dirs[4][2] = {{1, 0}, {-1, 0}, {0, 1}, {0, -1}};
    for (const auto &d : dirs)
        r0 += 0.25 * firstNullSamples(g, d[0], d[1]);
    const double nullLamD = r0 / q;
    check("airy first null", std::fabs(nullLamD / 1.21967 - 1.0) < 0.01, "%.5f lambda/D (expect 1.21967, err %+.3f%%), pupil %.0f samples",
          nullLamD, (nullLamD / 1.21967 - 1.0) * 100.0, g.minPupilSamples);
    double ee = 0.0, sum = 0.0;
    const int c = n / 2;
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i)
        {
            const double v = g.data[static_cast<size_t>(j) * n + i];
            sum += v;
            if (std::hypot(double(i - c), double(j - c)) < r0)
                ee += v;
        }
    check("airy encircled energy", std::fabs(ee - 0.8378) < 0.005, "%.4f inside the first null (expect 0.8378), grid sum %.6f", ee, sum);
}

void testVanes(int count, double rot, int expectSpikes, double firstSpike, double stepDeg)
{
    PsfOptics o;
    o.apertureMm = 200.0;
    o.obstruction = 0.25;
    o.vanes.count = count;
    o.vanes.widthMm = 2.0;
    o.vanes.rotationDeg = rot;
    const double lam = 550.0;
    const double lamOverD = lam * 1e-6 / o.apertureMm * kArcsecPerRad;
    const PsfFineGrid g = psfDiffractionGrid(o, PsfBand::mono(lam), lamOverD / 2.0, 1024);
    const std::vector<double> spikes = psfFindSpikes(g);
    double worst = 0.0;
    std::string list;
    for (double a : spikes)
    {
        double best = 1e9;
        for (int k = 0; k < expectSpikes; ++k)
            best = std::min(best, angDiff(a, firstSpike + k * stepDeg));
        worst = std::max(worst, best);
        char b[32];
        std::snprintf(b, sizeof(b), "%.2f ", a);
        list += b;
    }
    char name[64];
    std::snprintf(name, sizeof(name), "%d vanes -> %d spikes", count, expectSpikes);
    check(name, static_cast<int>(spikes.size()) == expectSpikes && worst < 1.0, "found %d at [%s], worst angle error %.2f deg",
          static_cast<int>(spikes.size()), list.c_str(), worst);
}

void testStrehl()
{
    const double sigma = 0.05;
    const double marechal = std::exp(-std::pow(2.0 * kPi * sigma, 2.0));
    PsfOptics o;
    o.apertureMm = 100.0;
    const double lamOverD = 550.0 * 1e-6 / o.apertureMm * kArcsecPerRad;
    const PsfFineGrid ref = psfDiffractionGrid(o, PsfBand::mono(550.0), lamOverD / 4.0, 1024);
    const size_t centre = static_cast<size_t>(512) * 1024 + 512;
    struct Case
    {
        const char *name;
        PsfZernike z;
    };
    Case cases[3];
    cases[0].name = "strehl spherical 0.05";
    cases[0].z.spherical = sigma;
    cases[1].name = "strehl coma+astig 0.05";
    cases[1].z.comaX = 0.03;
    cases[1].z.astigOblique = 0.04;
    cases[2].name = "strehl defocus 0.05";
    cases[2].z.defocus = sigma;
    for (const Case &cs : cases)
    {
        PsfOptics a = o;
        a.zernike = cs.z;
        const PsfFineGrid g = psfDiffractionGrid(a, PsfBand::mono(550.0), lamOverD / 4.0, 1024);
        const double peakRatio = g.data[centre] / ref.data[centre];
        check(cs.name, std::fabs(peakRatio / marechal - 1.0) < 0.02, "peak ratio %.4f, pupil strehl %.4f, Marechal %.4f (err %+.2f%%)",
              peakRatio, g.strehl, marechal, (peakRatio / marechal - 1.0) * 100.0);
    }
}

// A spike's line density against Babinet: a vane of width w and length L scatters w^2 L / (lambda A) sinc^2(w t /
// lambda) per radian along each of its two spikes (A: open pupil area); opposite vanes share a spike pair.
void testSpikeLine()
{
    PsfBuildParams p;
    p.optics.apertureMm = 200.0;
    p.optics.obstruction = 0.25;
    p.optics.vanes.count = 4;
    p.optics.vanes.widthMm = 2.0;
    p.band = PsfBand::flat(500.0, 600.0, 5);
    p.plateScaleArcsec = 0.25;
    p.wingMaxRadiusArcsec = 3600.0;
    const PsfResult r = buildPsf(p);
    const double R = 100.0, L = R * (1.0 - 0.25), w = 2.0;
    const double area = kPi * R * R * (1.0 - 0.25 * 0.25) - 4.0 * w * L;
    const double lamOverD = 550e-6 / 200.0 * kArcsecPerRad;
    const double knee = 550e-6 / w * kArcsecPerRad; // lambda / w: the first null of the envelope
    const double rMeasured = 0.65 * (r.gridSize / 2 - 1) * r.fineScaleArcsec;
    std::vector<double> in, out;
    for (size_t i = 0; r.ok && !r.wings.spikes.empty() && i < r.wings.radiusArcsec.size(); ++i)
    {
        const double rr = r.wings.radiusArcsec[i];
        if (rr < 16.0 * lamOverD)
            continue;
        double expect = 0.0;
        for (int k = 0; k < 5; ++k)
        {
            const double lam = (500.0 + 100.0 * (k + 0.5) / 5.0) * 1e-6;
            double env = 0.0;
            for (int j = 0; j < 16; ++j)
            {
                const double x = w * (rr / kArcsecPerRad) / lam * (1.0 / 1.1 + (1.1 - 1.0 / 1.1) * (j + 0.5) / 16.0);
                env += std::pow(std::sin(kPi * x) / (kPi * x), 2.0) / 16.0;
            }
            expect += 2.0 * w * w * L / (lam * area) * env / kArcsecPerRad / 5.0;
        }
        for (const PsfSpike &sp : r.wings.spikes)
        {
            if (rr <= 0.7 * knee)
                in.push_back(sp.lineDensity[i] / expect);
            else if (rr > rMeasured)
                out.push_back(sp.lineDensity[i] / expect);
        }
    }
    auto stats = [](std::vector<double> &v, double &lo, double &med, double &hi) {
        std::sort(v.begin(), v.end());
        lo = v.empty() ? 0.0 : v.front();
        hi = v.empty() ? 0.0 : v.back();
        med = v.empty() ? 0.0 : v[v.size() / 2];
    };
    double inLo, inMed, inHi, outLo, outMed, outHi;
    stats(in, inLo, inMed, inHi);
    stats(out, outLo, outMed, outHi);
    check("spike line density", r.ok && r.wings.spikes.size() == 4 && in.size() > 8 && out.size() > 8 && inLo > 0.8 && inHi < 1.2 && outLo > 0.75 && outHi < 1.25 &&
                                    std::fabs(outMed - 1.0) < 0.15,
          "4 vanes of 2 mm, ratio to Babinet: measured part (16 lambda/D to 0.7 lambda/w) %.2f..%.2f median %.2f; extrapolated (%.0f\" to %.0f\") %.2f..%.2f median %.2f",
          inLo, inHi, inMed, rMeasured, r.ok ? r.wings.radiusArcsec.back() : 0.0, outLo, outHi, outMed);
}

void testMasks()
{
    // Hexagonal segments (flat-top): spikes across the segment edges, at 30 + 60 k degrees.
    PsfOptics o;
    o.apertureMm = 6600.0;
    o.mask.kind = PsfMaskKind::HexSegments;
    o.mask.hexFlatMm = 1320.0;
    o.mask.hexGapMm = 7.0;
    o.mask.hexRings = 2;
    o.mask.hexOmitCentre = true;
    const double lamOverD = 2000.0 * 1e-6 / o.apertureMm * kArcsecPerRad;
    const std::vector<double> spikes = psfFindSpikes(psfDiffractionGrid(o, PsfBand::mono(2000.0), lamOverD / 2.0, 1024));
    double worst = 0.0;
    for (double a : spikes)
    {
        double best = 1e9;
        for (int k = 0; k < 6; ++k)
            best = std::min(best, angDiff(a, 30.0 + 60.0 * k));
        worst = std::max(worst, best);
    }
    check("hex segments -> 6 spikes", spikes.size() == 6 && worst < 1.0, "found %d, worst angle error %.2f deg", static_cast<int>(spikes.size()), worst);

    // Transmission image: uniform grey changes nothing but the throughput; a disc of half the diameter doubles the FWHM.
    PsfBuildParams p;
    p.optics.apertureMm = 100.0;
    p.plateScaleArcsec = 0.1;
    p.wideSize = 0;
    p.describeWings = false;
    p.coreSize = 31;
    const PsfResult clear = buildPsf(p);
    PsfBuildParams g = p;
    g.optics.transmission.width = g.optics.transmission.height = 8;
    g.optics.transmission.data.assign(64, 0.5f);
    const PsfResult grey = buildPsf(g);
    double diff = 0.0;
    for (size_t i = 0; clear.ok && grey.ok && i < clear.core.data.size(); ++i)
        diff = std::max(diff, static_cast<double>(std::fabs(clear.core.data[i] - grey.core.data[i])));
    PsfBuildParams d = p;
    const int n = 400;
    d.optics.transmission.width = d.optics.transmission.height = n;
    d.optics.transmission.data.assign(static_cast<size_t>(n) * n, 0.0f);
    for (int j = 0; j < n; ++j)
        for (int i = 0; i < n; ++i)
            if (std::hypot(i - (n - 1) * 0.5, j - (n - 1) * 0.5) < 0.25 * n)
                d.optics.transmission.data[static_cast<size_t>(j) * n + i] = 1.0f;
    const PsfResult half = buildPsf(d);
    check("transmission image", clear.ok && grey.ok && half.ok && diff < 1e-6 && std::fabs(half.fwhmArcsec / (2.0 * clear.fwhmArcsec) - 1.0) < 0.03,
          "uniform 0.5 grey: max kernel diff %.1e; half-diameter disc: FWHM %.4f\" vs 2 x %.4f\" (err %+.2f%%)", diff, half.fwhmArcsec,
          clear.fwhmArcsec, (half.fwhmArcsec / (2.0 * clear.fwhmArcsec) - 1.0) * 100.0);
}

PsfBuildParams sct(double seeing)
{
    PsfBuildParams p;
    p.optics.apertureMm = 203.0;
    p.optics.obstruction = 0.31;
    p.plateScaleArcsec = 0.382;
    p.seeing.fwhmArcsec = seeing;
    return p;
}

void testKernels()
{
    PsfBuildParams p = sct(2.0);
    p.band = PsfBand::flat(450.0, 650.0, 5);
    const PsfResult r = buildPsf(p);
    double sc = 0.0, sw = 0.0;
    for (float v : r.core.data)
        sc += v;
    for (float v : r.wide.data)
        sw += v;
    check("kernel sums", r.ok && std::fabs(sc - 1.0) < 1e-5 && std::fabs(sw - 1.0) < 1e-5 && std::fabs(r.coreWeight + r.wingWeight - 1.0) < 1e-12,
          "core %dx%d sum %.7f (energy %.4f), wide %dx%d sum %.7f (energy %.4f), weights %.4f + %.4f, beyond grid %.2e", r.core.size, r.core.size,
          sc, r.coreFraction, r.wide.size, r.wide.size, sw, r.wingFraction, r.coreWeight, r.wingWeight, r.wings.energyBeyondGrid);
    check("energy accounted", r.coreFraction + r.wingFraction <= 1.0 + 1e-9 && r.coreFraction + r.wingFraction > 0.98,
          "core + wing = %.5f of the whole PSF", r.coreFraction + r.wingFraction);
}

// Oversampled kernels: the centred phase is the plain kernel, every phase holds the star's light, and a phase's
// centroid sits where the star is.
void testOversample()
{
    PsfBuildParams p = sct(0.0);
    p.coreSize = 15;
    p.wideSize = 0;
    p.describeWings = false;
    const PsfResult a = buildPsf(p);
    p.oversample = 3;
    const PsfResult b = buildPsf(p);
    bool ok = a.ok && b.ok && b.core.oversample == 3 && b.core.pixels == 15 && b.core.size == 43 && a.subSamples == b.subSamples;
    double diff = 0.0, sumLo = 1e9, sumHi = 0.0, worstCentroid = 0.0;
    if (ok)
    {
        const int os = 3, hk = b.core.size / 2;
        for (int y = 0; y < 15; ++y)
            for (int x = 0; x < 15; ++x)
                diff = std::max(diff, static_cast<double>(std::fabs(a.core.data[static_cast<size_t>(y) * 15 + x] -
                                                                    b.core.data[static_cast<size_t>(y * os) * b.core.size + x * os])));
        for (int py = -1; py <= 1; ++py)
            for (int px = -1; px <= 1; ++px)
            {
                // The pixels centred (px / 3 + j, py / 3 + k) pixels from the star, for whole j, k.
                double sum = 0.0, mx = 0.0, my = 0.0;
                for (int k = -6; k <= 6; ++k)
                    for (int j = -6; j <= 6; ++j)
                    {
                        const double v = b.core.data[static_cast<size_t>(hk + py + k * os) * b.core.size + (hk + px + j * os)];
                        sum += v;
                        mx += v * (px / 3.0 + j);
                        my += v * (py / 3.0 + k);
                    }
                sumLo = std::min(sumLo, sum);
                sumHi = std::max(sumHi, sum);
                worstCentroid = std::max({worstCentroid, std::fabs(mx / sum), std::fabs(my / sum)});
            }
    }
    check("oversampled kernel", ok && diff < 1e-6 && sumLo > 0.98 && sumHi < 1.02 && worstCentroid < 0.02,
          "3x: centred phase vs plain kernel max diff %.1e; the 9 phases sum to %.4f..%.4f over 13x13 px; centroid within %.4f px of the star", diff,
          sumLo, sumHi, worstCentroid);
}

void testSeeing()
{
    // Moffat alone: an aperture whose diffraction core is 60x under the seeing.
    {
        PsfBuildParams p;
        p.optics.apertureMm = 8000.0;
        p.plateScaleArcsec = 0.2;
        p.seeing.fwhmArcsec = 0.8;
        const PsfResult r = buildPsf(p);
        check("moffat FWHM", r.ok && std::fabs(r.fwhmArcsec / 0.8 - 1.0) < 0.01, "%.4f\" for 0.8\" seeing on an 8 m unobstructed aperture (err %+.2f%%)",
              r.fwhmArcsec, (r.fwhmArcsec / 0.8 - 1.0) * 100.0);
    }
    // Seeing-dominated: quadrature of the seeing FWHM and the diffraction-only FWHM.
    struct Case
    {
        const char *name;
        double apertureMm, obstruction, scale, seeing;
        bool gate;
    };
    // The diffraction pattern's r^-3 wings widen the result by more than its core FWHM suggests (the excess over
    // quadrature is ~0.2 (lambda / D) / (seeing (1 - obstruction))), so only strongly seeing-dominated cases are
    // gated at 3%; the rest are printed. tools/photo/psf_reference.py reproduces all of them to 0.01%.
    const Case cases[] = {
        {"seeing 2\" on 1 m RC", 1000.0, 0.40, 0.39, 2.0, true},
        {"seeing 5\" on 203 mm clear", 203.0, 0.0, 0.382, 5.0, true},
        {"seeing 8\" on 8-inch SCT", 203.0, 0.31, 0.382, 8.0, true},
        {"seeing 3\" on 203 mm clear", 203.0, 0.0, 0.382, 3.0, false},
        {"seeing 4\" on 8-inch SCT", 203.0, 0.31, 0.382, 4.0, false},
        {"seeing 3\" on 8-inch SCT", 203.0, 0.31, 0.382, 3.0, false},
        {"seeing 2\" on 8-inch SCT", 203.0, 0.31, 0.382, 2.0, false},
    };
    for (const Case &cs : cases)
    {
        PsfBuildParams p;
        p.optics.apertureMm = cs.apertureMm;
        p.optics.obstruction = cs.obstruction;
        p.plateScaleArcsec = cs.scale;
        const PsfResult d = buildPsf(p);
        p.seeing.fwhmArcsec = cs.seeing;
        const PsfResult r = buildPsf(p);
        const double expect = std::sqrt(cs.seeing * cs.seeing + d.fwhmArcsec * d.fwhmArcsec);
        const double err = r.fwhmArcsec / expect - 1.0;
        if (cs.gate)
            check(cs.name, r.ok && std::fabs(err) < 0.03, "%.4f\" vs quadrature %.4f\" (diffraction %.4f\", err %+.2f%%), S=%d M=%d", r.fwhmArcsec,
                  expect, d.fwhmArcsec, err * 100.0, r.subSamples, r.fineFactor);
        else
            std::printf("[INFO] %-28s %.4f\" vs quadrature %.4f\" (diffraction %.4f\", err %+.2f%%): not gated (diffraction wings)\n", cs.name,
                        r.fwhmArcsec, expect, d.fwhmArcsec, err * 100.0);
    }
}

// The halo far outside the grid against the asymptote of the Airy pattern, p(r) = (lambda / D) / (pi^3 r^3).
void testWingAsymptote()
{
    PsfBuildParams p;
    p.optics.apertureMm = 7.78;
    p.plateScaleArcsec = 88.0;
    const double lamOverD = 550.0 * 1e-6 / p.optics.apertureMm * kArcsecPerRad;
    const PsfResult r = buildPsf(p);
    double worst = 0.0, atR = 0.0;
    int count = 0;
    for (size_t i = 0; r.ok && i < r.wings.radiusArcsec.size(); ++i)
    {
        const double rr = r.wings.radiusArcsec[i];
        if (rr < 30.0 * lamOverD)
            continue;
        const double expect = lamOverD / (kPi * kPi * kPi * rr * rr * rr);
        const double e = r.wings.radial[i] / expect - 1.0;
        ++count;
        if (std::fabs(e) > std::fabs(worst))
        {
            worst = e;
            atR = rr / lamOverD;
        }
    }
    check("halo vs Airy asymptote", r.ok && count > 10 && std::fabs(worst) < 0.15,
          "radial profile from 30 lambda/D to %.0f lambda/D: worst %+.1f%% at %.0f lambda/D (%d radii; measured to %.0f lambda/D)",
          r.ok ? r.wings.radiusArcsec.back() / lamOverD : 0.0, worst * 100.0, atR, count, r.wings.measuredRadiusArcsec / lamOverD);
}

void testRegimes()
{
    // Rubin-like: 0.2"/px, the diffraction core is 30x under the seeing.
    PsfBuildParams rubin;
    rubin.optics.apertureMm = 8360.0;
    rubin.optics.obstruction = 0.612;
    rubin.plateScaleArcsec = 0.2;
    rubin.seeing.fwhmArcsec = 0.7;
    rubin.band = PsfBand::flat(550.0, 690.0, 3);
    const PsfResult a = buildPsf(rubin);
    check("0.2\"/px regime", a.ok && a.core.size >= 5 && std::fabs(a.fwhmArcsec / 0.7 - 1.0) < 0.05,
          "%s core %d, fwhm %.3f\", S=%d M=%d, core %.4f wing %.4f, wide %d px, %.0f ms", a.error, a.core.size, a.fwhmArcsec, a.subSamples,
          a.fineFactor, a.coreFraction, a.wingFraction, a.wide.size, a.buildMs);
    // Landscape lens: 14 mm f/1.8, 88"/px, 4 "vanes" standing in for nothing real: only the wings matter.
    PsfBuildParams land;
    land.optics.apertureMm = 7.78;
    land.optics.vanes.count = 4;
    land.optics.vanes.widthMm = 0.08;
    land.plateScaleArcsec = 88.0;
    land.seeing.fwhmArcsec = 3.0;
    land.band = PsfBand::flat(450.0, 650.0, 5);
    const PsfResult b = buildPsf(land);
    const float centre = b.ok ? b.core.data[static_cast<size_t>(b.core.size / 2) * b.core.size + b.core.size / 2] : 0.0f;
    const size_t nr = b.wings.radiusArcsec.size();
    check("88\"/px regime", b.ok && centre > 0.5f && b.wings.spikes.size() == 4 && nr > 0 && b.wings.radiusArcsec[nr - 1] >= 88.0f * 4000.0f,
          "%s core %d (centre pixel %.4f), S=%d M=%d, wide %d px, spikes %d, profile to %.0f\" (measured to %.0f\"), %.0f ms", b.error, b.core.size,
          centre, b.subSamples, b.fineFactor, b.wide.size, static_cast<int>(b.wings.spikes.size()), nr ? b.wings.radiusArcsec[nr - 1] : 0.0f,
          b.wings.measuredRadiusArcsec, b.buildMs);
    // Past any real instrument: an 8 m aperture at 88"/px. The core is 1e4 times under a pixel; the build still answers.
    PsfBuildParams absurd = rubin;
    absurd.plateScaleArcsec = 88.0;
    const PsfResult z = buildPsf(absurd);
    const float zc = z.ok ? z.core.data[static_cast<size_t>(z.core.size / 2) * z.core.size + z.core.size / 2] : 0.0f;
    check("degenerate scale", z.ok && zc > 0.99f, "%s 8.36 m at 88\"/px: core %d, centre pixel %.5f, S=%d M=%d, %.0f ms", z.error, z.core.size, zc,
          z.subSamples, z.fineFactor, z.buildMs);
    if (b.ok && nr > 0)
    {
        // The radial profile integrates to ~1 and falls monotonically in the extrapolated part.
        double e = 0.0;
        for (size_t i = 1; i < nr; ++i)
        {
            const double r0 = b.wings.radiusArcsec[i - 1], r1 = b.wings.radiusArcsec[i];
            e += 0.5 * (b.wings.radial[i - 1] * r0 + b.wings.radial[i] * r1) * 2.0 * kPi * (r1 - r0);
        }
        e += b.wings.radial[0] * kPi * b.wings.radiusArcsec[0] * b.wings.radiusArcsec[0];
        double sp = 0.0;
        for (const PsfSpike &s : b.wings.spikes)
            for (size_t i = 1; i < nr; ++i)
                sp += 0.5 * (s.lineDensity[i - 1] + s.lineDensity[i]) * (b.wings.radiusArcsec[i] - b.wings.radiusArcsec[i - 1]);
        check("wing description integral", std::fabs(e + sp - 1.0) < 0.02, "halo %.4f + spikes %.4f = %.4f of the energy (trapezoid on 96 log radii)", e, sp, e + sp);
    }
}

void testFieldSet()
{
    PsfBuildParams p = sct(0.0);
    p.wideSize = 0;
    p.describeWings = false;
    p.gridSize = 512;
    PsfFieldAberration f;
    f.comaWaves = 0.15;
    f.astigWaves = 0.10;
    f.defocusWaves = 0.10;
    const PsfFieldSet s = buildPsfFieldSet(p, f, 3);
    bool ok = s.psf.size() == 9;
    for (const PsfResult &r : s.psf)
        ok = ok && r.ok && r.core.size == s.psf[0].core.size;
    const double sC = ok ? s.psf[4].strehl : 0.0, sK = ok ? s.psf[0].strehl : 0.0, sE = ok ? s.psf[3].strehl : 0.0;
    check("field set 3x3", ok && sC > 0.999 && sK < sE && sE < sC, "strehl centre %.4f, edge %.4f, corner %.4f, core %d px everywhere", sC, sE, sK,
          ok ? s.psf[0].core.size : 0);
}

void testTiming()
{
    PsfBuildParams p = sct(2.0);
    p.optics.vanes.count = 4;
    p.optics.vanes.widthMm = 1.5;
    p.band = PsfBand::flat(450.0, 650.0, 5);
    for (int n : {1024, 2048})
    {
        p.gridSize = n;
        double best = 1e300;
        for (int k = 0; k < 3; ++k)
            best = std::min(best, buildPsf(p).buildMs);
        std::printf("[TIME] 8-inch SCT, 5 wavelengths, 2\" seeing, grid %d: %.0f ms (best of 3)\n", n, best);
    }
    p.gridSize = 1024;
    {
        PsfBuildParams f = p;
        f.wideSize = 0;
        f.describeWings = false;
        PsfFieldAberration fa;
        fa.comaWaves = 0.1;
        fa.astigWaves = 0.1;
        const auto t0 = std::chrono::steady_clock::now();
        const PsfFieldSet fs = buildPsfFieldSet(f, fa, 3);
        std::printf("[TIME] same, 3x3 field set (core kernels only), grid 1024: %.0f ms for %d builds + 1\n",
                    std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), static_cast<int>(fs.psf.size()));
    }
    p.band = PsfBand::mono(550.0);
    std::printf("[TIME] same, monochromatic, grid 1024: %.0f ms\n", buildPsf(p).buildMs);
}

int selftest()
{
    testAiry();
    testVanes(4, 10.0, 4, 10.0, 90.0);
    testVanes(3, 10.0, 6, 40.0, 60.0);
    testVanes(4, 33.0, 4, 33.0, 90.0);
    testStrehl();
    testKernels();
    testOversample();
    testSeeing();
    testWingAsymptote();
    testSpikeLine();
    testMasks();
    testRegimes();
    testFieldSet();
    testTiming();
    std::printf("%s (%d failed)\n", g_fail ? "SELFTEST FAILED" : "SELFTEST OK", g_fail);
    return g_fail ? 1 : 0;
}

// ---- render ----

bool writePng(const std::string &path, const std::vector<float> &img, int size, double decades, int zoom)
{
    float peak = 0.0f;
    for (float v : img)
        peak = std::max(peak, v);
    if (peak <= 0.0f)
        peak = 1.0f;
    if (zoom <= 0)
        zoom = std::max(1, 768 / size);
    const int w = size * zoom;
    std::vector<unsigned char> px(static_cast<size_t>(w) * w);
    for (int y = 0; y < w; ++y)
    {
        const int sy = size - 1 - y / zoom; // +y up
        for (int x = 0; x < w; ++x)
        {
            const double v = img[static_cast<size_t>(sy) * size + x / zoom] / peak;
            const double l = v > 0.0 ? 1.0 + std::log10(v) / decades : 0.0;
            px[static_cast<size_t>(y) * w + x] = static_cast<unsigned char>(std::clamp(l, 0.0, 1.0) * 255.0 + 0.5);
        }
    }
    return stbi_write_png(path.c_str(), w, w, 1, px.data(), w) != 0;
}

void jsonArray(FILE *f, const char *name, const std::vector<float> &v, const char *tail)
{
    std::fprintf(f, "\"%s\": [", name);
    for (size_t i = 0; i < v.size(); ++i)
        std::fprintf(f, "%s%.6g", i ? ", " : "", static_cast<double>(v[i]));
    std::fprintf(f, "]%s", tail);
}

int render(int argc, char **argv)
{
    PsfBuildParams p;
    p.optics.apertureMm = 203.0;
    std::string out = "psf", kernel = "full";
    double decades = 6.0;
    int zoom = 0;
    bool pupil = false;
    for (int i = 2; i < argc; ++i)
    {
        const std::string a = argv[i];
        const size_t eq = a.find('=');
        if (eq == std::string::npos)
        {
            std::fprintf(stderr, "expected key=value, got '%s'\n", a.c_str());
            return 2;
        }
        const std::string k = a.substr(0, eq), v = a.substr(eq + 1);
        const double d = std::atof(v.c_str());
        PsfZernike &z = p.optics.zernike;
        if (k == "out") out = v;
        else if (k == "kernel") kernel = v;
        else if (k == "aperture") p.optics.apertureMm = d;
        else if (k == "obstruction") p.optics.obstruction = d;
        else if (k == "vanes") p.optics.vanes.count = static_cast<int>(d);
        else if (k == "vanewidth") p.optics.vanes.widthMm = d;
        else if (k == "vanerot") p.optics.vanes.rotationDeg = d;
        else if (k == "strut")
        {
            PsfStrut s;
            if (std::sscanf(v.c_str(), "%lf:%lf:%lf", &s.normalDeg, &s.offsetMm, &s.widthMm) != 3)
            {
                std::fprintf(stderr, "strut=normalDeg:offsetMm:widthMm\n");
                return 2;
            }
            p.optics.struts.push_back(s);
        }
        else if (k == "mask")
            p.optics.mask.kind = v == "bahtinov" ? PsfMaskKind::Bahtinov : (v == "hex" ? PsfMaskKind::HexSegments : PsfMaskKind::None);
        else if (k == "maskrot") p.optics.mask.rotationDeg = d;
        else if (k == "period") p.optics.mask.bahtinovPeriodMm = d;
        else if (k == "bangle") p.optics.mask.bahtinovAngleDeg = d;
        else if (k == "hexflat") p.optics.mask.hexFlatMm = d;
        else if (k == "hexgap") p.optics.mask.hexGapMm = d;
        else if (k == "hexrings") p.optics.mask.hexRings = static_cast<int>(d);
        else if (k == "hexomit") p.optics.mask.hexOmitCentre = d != 0.0;
        else if (k == "defocus") z.defocus = d;
        else if (k == "astig5") z.astigOblique = d;
        else if (k == "astig6") z.astigVertical = d;
        else if (k == "coma7") z.comaY = d;
        else if (k == "coma8") z.comaX = d;
        else if (k == "tref9") z.trefoilY = d;
        else if (k == "tref10") z.trefoilX = d;
        else if (k == "sph") z.spherical = d;
        else if (k == "zref") z.referenceNm = d;
        else if (k == "lambda") p.band = PsfBand::mono(d);
        else if (k == "band")
        {
            double lo = 0.0, hi = 0.0;
            int cnt = 0;
            if (std::sscanf(v.c_str(), "%lf:%lf:%d", &lo, &hi, &cnt) != 3)
            {
                std::fprintf(stderr, "band=loNm:hiNm:count\n");
                return 2;
            }
            p.band = PsfBand::flat(lo, hi, cnt);
        }
        else if (k == "seeing") p.seeing.fwhmArcsec = d;
        else if (k == "beta") p.seeing.moffatBeta = d;
        else if (k == "scale") p.plateScaleArcsec = d;
        else if (k == "grid") p.gridSize = static_cast<int>(d);
        else if (k == "core") p.coreSize = static_cast<int>(d);
        else if (k == "coreenergy") p.coreEnergy = d;
        else if (k == "maxcore") p.maxCoreSize = static_cast<int>(d);
        else if (k == "wide") p.wideSize = static_cast<int>(d);
        else if (k == "oversample") p.oversample = static_cast<int>(d);
        else if (k == "decades") decades = d;
        else if (k == "zoom") zoom = static_cast<int>(d);
        else if (k == "pupil") pupil = d != 0.0;
        else
        {
            std::fprintf(stderr, "unknown key '%s'\n", k.c_str());
            return 2;
        }
    }
    const PsfResult r = buildPsf(p);
    if (!r.ok)
    {
        std::fprintf(stderr, "buildPsf failed: %s\n", r.error);
        return 1;
    }
    std::vector<float> img;
    int size = 0;
    if (kernel == "core" || r.wide.size == 0)
    {
        img = r.core.data;
        size = r.core.size;
    }
    else if (kernel == "wide")
    {
        img = r.wide.data;
        size = r.wide.size;
    }
    else
    {
        size = r.wide.size;
        img.resize(r.wide.data.size());
        for (size_t i = 0; i < img.size(); ++i)
            img[i] = static_cast<float>(r.wingWeight) * r.wide.data[i];
        const int off = (r.wide.size - r.core.size) / 2;
        for (int y = 0; y < r.core.size; ++y)
            for (int x = 0; x < r.core.size; ++x)
                img[static_cast<size_t>(y + off) * size + (x + off)] +=
                    static_cast<float>(r.coreWeight) * r.core.data[static_cast<size_t>(y) * r.core.size + x];
    }
    if (!writePng(out + ".png", img, size, decades, zoom))
    {
        std::fprintf(stderr, "cannot write %s.png\n", out.c_str());
        return 1;
    }
    if (FILE *f = std::fopen((out + ".f32").c_str(), "wb"))
    {
        std::fwrite(img.data(), sizeof(float), img.size(), f);
        std::fclose(f);
    }
    if (FILE *f = std::fopen((out + ".json").c_str(), "w"))
    {
        std::fprintf(f, "{\n\"kernel\": \"%s\", \"size\": %d, \"oversample\": %d, \"plateScaleArcsec\": %.9g,\n", kernel.c_str(), size, r.core.oversample,
                     p.plateScaleArcsec);
        std::fprintf(f, "\"coreSize\": %d, \"wideSize\": %d, \"coreFraction\": %.9g, \"wingFraction\": %.9g,\n", r.core.pixels, r.wide.pixels,
                     r.coreFraction, r.wingFraction);
        std::fprintf(f, "\"coreWeight\": %.9g, \"wingWeight\": %.9g, \"wingPeak\": %.9g,\n", r.coreWeight, r.wingWeight, r.wingPeak);
        std::fprintf(f, "\"strehl\": %.9g, \"fwhmArcsec\": %.9g, \"gridSize\": %d, \"subSamples\": %d, \"fineFactor\": %d,\n", r.strehl, r.fwhmArcsec,
                     r.gridSize, r.subSamples, r.fineFactor);
        std::fprintf(f, "\"fineScaleArcsec\": %.9g, \"minPupilSamples\": %.6g, \"buildMs\": %.4g,\n", r.fineScaleArcsec, r.minPupilSamples, r.buildMs);
        std::fprintf(f, "\"wings\": {\"measuredRadiusArcsec\": %.9g, \"radialExponent\": %.3g, \"spikeExponent\": %.3g, \"spikeWidthArcsec\": %.6g, "
                        "\"energyBeyondGrid\": %.6g,\n",
                     r.wings.measuredRadiusArcsec, r.wings.radialExponent, r.wings.spikeExponent, r.wings.spikeWidthArcsec, r.wings.energyBeyondGrid);
        jsonArray(f, "radiusArcsec", r.wings.radiusArcsec, ",\n");
        jsonArray(f, "radial", r.wings.radial, ",\n");
        std::fprintf(f, "\"spikes\": [");
        for (size_t s = 0; s < r.wings.spikes.size(); ++s)
        {
            std::fprintf(f, "%s\n{\"angleDeg\": %.4f, ", s ? "," : "", r.wings.spikes[s].angleDeg);
            jsonArray(f, "lineDensity", r.wings.spikes[s].lineDensity, "}");
        }
        std::fprintf(f, "]}\n}\n");
        std::fclose(f);
    }
    if (pupil)
    {
        const int n = 512;
        std::vector<float> pimg(static_cast<size_t>(n) * n);
        const double dx = p.optics.apertureMm * 1.04 / n;
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i)
                pimg[static_cast<size_t>(j) * n + i] =
                    static_cast<float>(psfPupilTransmission(p.optics, (i - n / 2 + 0.5) * dx, (j - n / 2 + 0.5) * dx, dx));
        std::vector<unsigned char> px(pimg.size());
        for (int j = 0; j < n; ++j)
            for (int i = 0; i < n; ++i)
                px[static_cast<size_t>(n - 1 - j) * n + i] = static_cast<unsigned char>(pimg[static_cast<size_t>(j) * n + i] * 255.0f + 0.5f);
        stbi_write_png((out + "_pupil.png").c_str(), n, n, 1, px.data(), n);
    }
    std::printf("%s: %s kernel %dx%d at %.4g\"/px | core %d (%.4f) wide %d (%.4f) | strehl %.4f fwhm %.4f\" | S=%d M=%d pupil %.0f samples | "
                "%d spikes | %.0f ms\n",
                out.c_str(), kernel.c_str(), size, size, p.plateScaleArcsec, r.core.pixels, r.coreFraction, r.wide.pixels, r.wingFraction, r.strehl,
                r.fwhmArcsec, r.subSamples, r.fineFactor, r.minPupilSamples, static_cast<int>(r.wings.spikes.size()), r.buildMs);
    return 0;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc >= 2 && std::strcmp(argv[1], "selftest") == 0)
        return selftest();
    if (argc >= 2 && std::strcmp(argv[1], "render") == 0)
        return render(argc, argv);
    std::fprintf(stderr, "usage: PsfTool selftest | PsfTool render out=<prefix> [key=value ...]   (keys: see tools/psf_tool/main.cpp)\n");
    return 2;
}
