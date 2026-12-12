#include "Wcs.h"

#include "FitsWriter.h"

#include <cmath>
#include <cstdio>

namespace photo
{

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kDeg = kPi / 180.0;

double polySum(const std::vector<double> &c, int order, double u, double v)
{
    if (order < 2 || c.size() < static_cast<size_t>(order + 1) * (order + 1))
        return 0.0;
    // Powers once, then the triangle 2 <= p + q <= order.
    double up[10], vp[10];
    up[0] = vp[0] = 1.0;
    for (int i = 1; i <= order; ++i)
    {
        up[i] = up[i - 1] * u;
        vp[i] = vp[i - 1] * v;
    }
    double s = 0.0;
    for (int p = 0; p <= order; ++p)
        for (int q = 0; q + p <= order; ++q)
            if (p + q >= 2)
                s += c[static_cast<size_t>(p) * (order + 1) + q] * up[p] * vp[q];
    return s;
}

void writePoly(FitsHeader &h, const char *prefix, const std::vector<double> &c, int order)
{
    for (int p = 0; p <= order; ++p)
        for (int q = 0; q + p <= order; ++q)
        {
            const double v = c[static_cast<size_t>(p) * (order + 1) + q];
            if (v == 0.0)
                continue;
            char key[16];
            std::snprintf(key, sizeof(key), "%s_%d_%d", prefix, p, q);
            h.setReal(key, v);
        }
}
} // namespace

bool SipDistortion::enabled() const
{
    const size_t n = static_cast<size_t>(order + 1) * (order + 1);
    return order >= 2 && order <= 9 && a.size() >= n && b.size() >= n;
}

void SipDistortion::setOrder(int n)
{
    order = n < 0 ? 0 : (n > 9 ? 9 : n);
    a.assign(static_cast<size_t>(order + 1) * (order + 1), 0.0);
    b.assign(static_cast<size_t>(order + 1) * (order + 1), 0.0);
}

void SipDistortion::forward(double u, double v, double &du, double &dv) const
{
    du = polySum(a, order, u, v);
    dv = polySum(b, order, u, v);
}

Wcs Wcs::fromBoresight(const WcsParams &p)
{
    Wcs w;
    w.width = p.width;
    w.height = p.height;
    double ra = std::fmod(p.raDeg, 360.0);
    if (ra < 0)
        ra += 360.0;
    w.crval[0] = ra;
    w.crval[1] = p.decDeg > 90.0 ? 90.0 : (p.decDeg < -90.0 ? -90.0 : p.decDeg);
    w.crpix[0] = p.crpix1 >= 0 ? p.crpix1 : 0.5 * (p.width + 1);
    w.crpix[1] = p.crpix2 >= 0 ? p.crpix2 : 0.5 * (p.height + 1);

    // +y on the sky is north turned by the roll toward east; +x is west turned the same way (east-left picture).
    const double s = p.arcsecPerPixel / 3600.0;
    const double c = std::cos(p.rollDeg * kDeg), sn = std::sin(p.rollDeg * kDeg);
    double xAxis[2] = {-s * c, s * sn}; // (xi, eta) per +1 px in x
    double yAxis[2] = {s * sn, s * c};  // (xi, eta) per +1 px in y
    if (p.flipX)
    {
        xAxis[0] = -xAxis[0];
        xAxis[1] = -xAxis[1];
    }
    if (p.flipY)
    {
        yAxis[0] = -yAxis[0];
        yAxis[1] = -yAxis[1];
    }
    w.cd[0][0] = xAxis[0];
    w.cd[1][0] = xAxis[1];
    w.cd[0][1] = yAxis[0];
    w.cd[1][1] = yAxis[1];
    return w;
}

bool Wcs::skyToPixel(double raDeg, double decDeg, double &x, double &y) const
{
    const double a0 = crval[0] * kDeg, d0 = crval[1] * kDeg;
    const double a = raDeg * kDeg, d = decDeg * kDeg;
    const double da = a - a0;
    const double sd = std::sin(d), cdc = std::cos(d);
    const double sd0 = std::sin(d0), cd0 = std::cos(d0);
    const double cda = std::cos(da), sda = std::sin(da);
    const double cosc = sd0 * sd + cd0 * cdc * cda;
    if (!(cosc > 1e-12))
        return false;
    const double xi = (cdc * sda) / cosc / kDeg;                  // deg, east
    const double eta = (cd0 * sd - sd0 * cdc * cda) / cosc / kDeg; // deg, north

    const double det = cd[0][0] * cd[1][1] - cd[0][1] * cd[1][0];
    if (det == 0.0)
        return false;
    const double U = (cd[1][1] * xi - cd[0][1] * eta) / det;
    const double V = (-cd[1][0] * xi + cd[0][0] * eta) / det;
    double u = U, v = V;
    if (sip.enabled())
    {
        // Solve u + A(u, v) = U, v + B(u, v) = V. The distortion is a small part of the offset, so the fixed point
        // contracts fast; 1e-10 px is far under any use.
        for (int it = 0; it < 50; ++it)
        {
            double du, dv;
            sip.forward(u, v, du, dv);
            const double nu = U - du, nv = V - dv;
            const double step = std::fabs(nu - u) + std::fabs(nv - v);
            u = nu;
            v = nv;
            if (step < 1e-10)
                break;
        }
    }
    x = crpix[0] + u;
    y = crpix[1] + v;
    return true;
}

void Wcs::pixelToSky(double x, double y, double &raDeg, double &decDeg) const
{
    double u = x - crpix[0], v = y - crpix[1];
    if (sip.enabled())
    {
        double du, dv;
        sip.forward(u, v, du, dv);
        u += du;
        v += dv;
    }
    const double xi = (cd[0][0] * u + cd[0][1] * v) * kDeg;
    const double eta = (cd[1][0] * u + cd[1][1] * v) * kDeg;
    const double d0 = crval[1] * kDeg;
    const double sd0 = std::sin(d0), cd0 = std::cos(d0);
    const double den = cd0 - eta * sd0;
    double ra = crval[0] + std::atan2(xi, den) / kDeg;
    const double dec = std::atan2(sd0 + eta * cd0, std::hypot(xi, den)) / kDeg;
    ra = std::fmod(ra, 360.0);
    if (ra < 0)
        ra += 360.0;
    raDeg = ra;
    decDeg = dec;
}

double Wcs::arcsecPerPixel() const
{
    return std::sqrt(std::fabs(cd[0][0] * cd[1][1] - cd[0][1] * cd[1][0])) * 3600.0;
}

void Wcs::writeCards(FitsHeader &h) const
{
    const bool s = sip.enabled();
    h.setInt("WCSAXES", 2);
    h.setString("CTYPE1", s ? "RA---TAN-SIP" : "RA---TAN", "gnomonic projection");
    h.setString("CTYPE2", s ? "DEC--TAN-SIP" : "DEC--TAN");
    h.setString("CUNIT1", "deg");
    h.setString("CUNIT2", "deg");
    h.setReal("CRVAL1", crval[0], "[deg] RA of the reference pixel");
    h.setReal("CRVAL2", crval[1], "[deg] Dec of the reference pixel");
    h.setReal("CRPIX1", crpix[0], "reference pixel, 1-based");
    h.setReal("CRPIX2", crpix[1]);
    h.setReal("CD1_1", cd[0][0], "[deg/px]");
    h.setReal("CD1_2", cd[0][1]);
    h.setReal("CD2_1", cd[1][0]);
    h.setReal("CD2_2", cd[1][1]);
    h.setReal("LONPOLE", 180.0, "explicit: the default flips at CRVAL2 = 90");
    h.setString("RADESYS", "ICRS");
    h.setReal("EQUINOX", 2000.0);
    if (s)
    {
        h.setInt("A_ORDER", sip.order, "SIP distortion");
        writePoly(h, "A", sip.a, sip.order);
        h.setInt("B_ORDER", sip.order);
        writePoly(h, "B", sip.b, sip.order);
        const size_t n = static_cast<size_t>(sip.invOrder + 1) * (sip.invOrder + 1);
        if (sip.invOrder >= 1 && sip.invOrder <= 9 && sip.ap.size() >= n && sip.bp.size() >= n)
        {
            h.setInt("AP_ORDER", sip.invOrder);
            writePoly(h, "AP", sip.ap, sip.invOrder);
            h.setInt("BP_ORDER", sip.invOrder);
            writePoly(h, "BP", sip.bp, sip.invOrder);
        }
    }
}

double angularSeparationDeg(double ra0Deg, double dec0Deg, double ra1Deg, double dec1Deg)
{
    const double d0 = dec0Deg * kDeg, d1 = dec1Deg * kDeg;
    const double sdd = std::sin(0.5 * (d1 - d0)), sda = std::sin(0.5 * (ra1Deg - ra0Deg) * kDeg);
    const double h = sdd * sdd + std::cos(d0) * std::cos(d1) * sda * sda;
    return 2.0 * std::asin(std::sqrt(h > 1.0 ? 1.0 : h)) / kDeg;
}

} // namespace photo
