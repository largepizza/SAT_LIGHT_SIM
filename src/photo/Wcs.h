#pragma once
// World coordinates for photo-mode frames (plan 3.7): the gnomonic (TAN) projection in double, with optional SIP
// distortion polynomials. No Vulkan.
//
// PIXEL CONVENTION. Every pixel coordinate here is a FITS pixel coordinate of the written image: 1-based, the centre
// of the bottom-left pixel is (1, 1), x to the right, y UP. rasterToFits / fitsToRaster convert from and to the app's
// top-down raster coordinates (the centre of the top-left pixel is (0.5, 0.5), y down).
//
// ORIENTATION. With roll = 0 and no flips the picture is the sky as seen looking out: north up (+y), east to the
// left (-x). `rollDeg` is the position angle of the picture's up axis, from north through east. flipX / flipY mirror
// the picture about its vertical / horizontal axis after the roll (a star diagonal, a sensor read out mirrored).
//
// The header always carries LONPOLE = 180, so a boresight exactly on a celestial pole reads the same in wcslib /
// astropy as it does here (their default LONPOLE for a zenithal projection flips to 0 at CRVAL2 = +90).
#include <vector>

namespace photo
{

class FitsHeader;

// SIP (Shupe et al. 2005). With u = x - CRPIX1, v = y - CRPIX2, the projected-plane offsets are
// (u + sum A_p_q u^p v^q, v + sum B_p_q u^p v^q) for 2 <= p + q <= order. Coefficients are stored row-major as
// a[p * (order + 1) + q]. order = 0 means no distortion. ap / bp (the inverse polynomials, same layout with
// invOrder) are written to the header when present; skyToPixel always inverts A / B numerically.
struct SipDistortion
{
    int order = 0;
    std::vector<double> a, b;
    int invOrder = 0;
    std::vector<double> ap, bp;

    bool enabled() const;
    void setOrder(int n);                            // sizes a and b, zero-filled
    double &A(int p, int q) { return a[static_cast<size_t>(p) * (order + 1) + q]; }
    double &B(int p, int q) { return b[static_cast<size_t>(p) * (order + 1) + q]; }
    void forward(double u, double v, double &du, double &dv) const; // the polynomial sums
};

struct WcsParams
{
    double raDeg = 0;          // boresight, J2000 / ICRS
    double decDeg = 0;
    double rollDeg = 0;        // position angle of image-up, north through east
    double arcsecPerPixel = 1; // plate scale at the boresight
    int width = 0;
    int height = 0;
    bool flipX = false;
    bool flipY = false;
    // The boresight's pixel. Negative = the image centre ((width + 1) / 2, (height + 1) / 2).
    double crpix1 = -1;
    double crpix2 = -1;
};

struct Wcs
{
    double crval[2] = {0, 0}; // deg
    double crpix[2] = {0, 0}; // FITS px
    double cd[2][2] = {{0, 0}, {0, 0}}; // deg / px: (xi, eta) = cd * (u, v), xi east, eta north
    int width = 0, height = 0;
    SipDistortion sip;

    static Wcs fromBoresight(const WcsParams &p);

    // False when the direction is 90 deg or more from the boresight (no image in a gnomonic projection); x, y are
    // then left alone.
    bool skyToPixel(double raDeg, double decDeg, double &x, double &y) const;
    void pixelToSky(double x, double y, double &raDeg, double &decDeg) const; // RA in [0, 360)

    // The same two in the app's top-down raster coordinates (pixel centres at +0.5); needs `height` set.
    bool skyToRaster(double raDeg, double decDeg, double &rx, double &ry) const
    {
        double fx, fy;
        if (!skyToPixel(raDeg, decDeg, fx, fy))
            return false;
        fitsToRaster(fx, fy, height, rx, ry);
        return true;
    }
    void rasterToSky(double rx, double ry, double &raDeg, double &decDeg) const
    {
        double fx, fy;
        rasterToFits(rx, ry, height, fx, fy);
        pixelToSky(fx, fy, raDeg, decDeg);
    }

    double arcsecPerPixel() const; // sqrt(|det CD|) * 3600
    // CTYPE, CUNIT, CRVAL, CRPIX, CD, LONPOLE, RADESYS, and the SIP cards when enabled.
    void writeCards(FitsHeader &header) const;

    static void rasterToFits(double rx, double ry, int height, double &fx, double &fy)
    {
        fx = rx + 0.5;
        fy = static_cast<double>(height) - ry + 0.5;
    }
    static void fitsToRaster(double fx, double fy, int height, double &rx, double &ry)
    {
        rx = fx - 0.5;
        ry = static_cast<double>(height) - fy + 0.5;
    }
};

// Great-circle separation in degrees (haversine, good at any distance).
double angularSeparationDeg(double ra0Deg, double dec0Deg, double ra1Deg, double dec1Deg);

} // namespace photo
