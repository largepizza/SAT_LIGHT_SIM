#pragma once
// Deep-sky objects for the telescope / photo mode, CPU side: data/dso_catalog.json as physical emission. A port of
// the reference tools/photo/dso_render.py, checked against it by tools/photo/check_sky_libs.py (SkyTool). No Vulkan.
//
// UNITS. Flux is in units of a magnitude-0 source in the chosen band: an object of magnitude m has flux 10^(-0.4 m),
// a surface brightness is flux / arcsec^2 (mu = -2.5 log10 of it), an image holds flux per pixel. Photo mode turns
// that into electrons with the band's zero point.
//
// OBJECT FRAME. Offsets from an object's centre are (east, north) in arcsec on the tangent plane AT THE OBJECT;
// position angles run from north through east. The reference's "x right, y up" is (east, north) here.
//
// RASTER. An image is row-major and TOP-DOWN (row 0 is the top of the picture), in the orientation of photo::Wcs and
// SkyField: roll 0 has north up and WEST to the right; the boresight sits at pixel coordinate (width / 2,
// height / 2), pixel (i, j) covering [i, i+1) x [j, j+1).
#include "StarTiles.h"

#include <cstdint>
#include <limits>
#include <string>
#include <vector>

namespace photo
{

enum class DsoKind
{
    Globular,
    Galaxy,
    OpenCluster,
    PlanetaryNebula,
    Nebula, // position and extent only: its light is an emission layer, there is no parametric model
};

enum class DsoBand
{
    V,
    B,
};

struct DsoObject
{
    std::string id;
    std::vector<std::string> names;
    int messier = 0; // 0 = none
    DsoKind kind = DsoKind::Nebula;
    double raDeg = 0.0, decDeg = 0.0;
    double v = std::numeric_limits<double>::quiet_NaN(); // integrated V; nebulae have none
    double bv = 0.0;
    bool hasBv = false;

    // Globular: analytic King (1962) profile. Arcmin, as in the catalogue.
    double rcArcmin = 0.0, rtArcmin = 0.0, rhArcmin = 0.0, ellipticity = 0.0;
    double distanceModulus = 0.0, vHb = 0.0; // apparent V distance modulus; V of the horizontal branch
    bool hasDistanceModulus = false, hasVHb = false;
    // Galaxy: Sersic bulge + exponential disc. maj / min are the catalogue's full axes (arcmin).
    double majArcmin = 0.0, minArcmin = 0.0, paDeg = 0.0;
    double bulgeFraction = 0.0, sersicN = 0.0, reBulgeArcsec = 0.0, qBulge = 1.0, hDiscArcsec = 0.0, qDisc = 1.0;
    // Open cluster: n stars, the brightest of magnitude v1, in a Plummer cloud of diameter diamArcmin.
    double diamArcmin = 0.0, v1 = 0.0;
    int starCount = 0;
    // Planetary nebula (maj / min / pa above): a thin shell (inner radius 0.6) or a filled disc.
    bool shell = false;

    double radiusArcsec = 0.0; // the field a full-flux render needs (99.7 % of the light); nebulae: the half extent
    uint32_t seed = 0;         // crc32 of the id: the seed of the object's stars
    double unit[3] = {0, 0, 0};

    bool parametric() const { return kind != DsoKind::Nebula; }
    bool hasSmoothModel() const { return kind == DsoKind::Globular || kind == DsoKind::Galaxy || kind == DsoKind::PlanetaryNebula; }
};

struct DsoStar
{
    double eastArcsec = 0.0; // offset from the object's centre, on its tangent plane
    double northArcsec = 0.0;
    double v = 0.0;          // V magnitude
};

// A cluster's stars and what is left of its light. Fluxes are V, mag-0 units:
//     drawnFlux + skippedFlux + remainderFlux = totalFlux = 10^(-0.4 V)   (exactly)
// `stars` are the generated stars not brighter than the caller's cut; skippedFlux is the light of the generated
// stars above the cut, which the real star catalogue supplies. For another band scale every term by
// 10^(-0.4 (B-V)).
struct DsoStarList
{
    std::vector<DsoStar> stars;
    double totalFlux = 0.0;
    double drawnFlux = 0.0;
    double skippedFlux = 0.0;
    double remainderFlux = 0.0; // the smooth component: scale the object's raster by remainderFlux / totalFlux
    size_t skippedCount = 0;
    double expectedCount = 0.0;             // globulars: the luminosity function's star count to the limit
    double expectedRemainderFraction = 0.0; // globulars: the LF's light fainter than the limit
};

// The globular luminosity function of the catalogue header ("gc_lf").
struct DsoGlobularLf
{
    double mv0 = 0.0, dmv = 0.0;
    std::vector<double> phi;
    double hbN = 0.0, hbSigma = 0.0, hbMvRef = 0.0, agbN = 0.0, agbMv0 = 0.0, agbMv1 = 0.0, mvSun = 0.0;
};

class DsoCatalog
{
  public:
    bool loadFile(const std::string &path, std::string *error = nullptr);
    bool loadText(const std::string &jsonText, std::string *error = nullptr);
    const std::vector<DsoObject> &objects() const { return objects_; }
    const DsoGlobularLf &globularLf() const { return lf_; }
    // By id or any name, spaces and case ignored ("M13", "ngc 6205", "Andromeda Galaxy"). Null when absent.
    const DsoObject *find(const std::string &name) const;

    // Indices of the objects whose disc (radiusArcsec) touches a cone / the bounding cone of a field.
    void inCone(double raDeg, double decDeg, double radiusDeg, std::vector<int> &out) const;
    void inField(const SkyField &f, std::vector<int> &out) const;

    // A globular resolved into stars brighter than vLimit, with the smooth remainder. Stars brighter than
    // notBrighterThanV are generated but not returned (they are in the real star catalogue; pass its limit in V).
    // The list is the reference's for the same seed (numpy's PCG64 stream is reproduced). Needs a distance modulus:
    // without one the list is empty and the remainder is the whole cluster.
    DsoStarList resolveGlobular(const DsoObject &obj, double vLimit,
                                double notBrighterThanV = -std::numeric_limits<double>::infinity(),
                                uint32_t seedSalt = 0) const;

  private:
    std::vector<DsoObject> objects_;
    DsoGlobularLf lf_;
};

double dsoBandMag(const DsoObject &obj, DsoBand band);   // B = V + (B-V), default colours as the reference
double dsoTotalFlux(const DsoObject &obj, DsoBand band); // 10^(-0.4 m); 0 for a nebula

// The smooth model's surface brightness (flux / arcsec^2) at an offset from the centre, normalised to the WHOLE
// catalogue magnitude: King profile (globular), Sersic bulge + exponential disc (galaxy), projected shell
// (planetary). 0 for an open cluster or a nebula.
double dsoSurfaceBrightness(const DsoObject &obj, double eastArcsec, double northArcsec, DsoBand band = DsoBand::V);
// The King profile alone (flux / arcmin^2 for rc, rt in arcmin) and the fraction of its light inside r.
double dsoKingProfile(double r, double flux, double rc, double rt);
double dsoKingEnclosed(double r, double rc, double rt);

// An open cluster's stars: fluxes f_1 i^-p summing to V, positions in a Plummer cloud. The same list as the
// reference; stars brighter than notBrighterThanV are generated but not returned. remainderFlux is 0.
DsoStarList dsoOpenClusterStars(const DsoObject &obj, double notBrighterThanV = -std::numeric_limits<double>::infinity());

// A star's offset -> ICRS (the inverse gnomonic projection at the object).
void dsoStarToSky(const DsoObject &obj, const DsoStar &star, double &raDeg, double &decDeg);

struct DsoRaster
{
    double raDeg = 0.0, decDeg = 0.0; // boresight: the tangent point of the picture's gnomonic grid
    double rollDeg = 0.0;             // position angle of picture-up, north through east
    double arcsecPerPixel = 1.0;      // at the boresight
    int width = 0, height = 0;
    // The boresight's pixel coordinate. NaN (the default): the picture's centre, (width / 2, height / 2). A window
    // off the optical axis gives its own: the tangent point may lie outside the picture.
    double boresightX = std::numeric_limits<double>::quiet_NaN(), boresightY = std::numeric_limits<double>::quiet_NaN();
    bool exact = false; // true: every object by pixel subdivision, the small ones too (the reference of the stamp)
    int threads = 0;    // rows of a large pixel box in parallel: 0 = the machine's cores (at most 16), 1 = none
};

struct DsoRasterResult
{
    double fluxAdded = 0.0; // what this call put into the image
    bool point = false;     // the object was far below a pixel and went in as a point
    bool stamp = false;     // a small object: integrated on rings about its own centre (kDsoStampSupportPx)
    int x0 = 0, y0 = 0, x1 = 0, y1 = 0; // the pixel box touched, [x0, x1) x [y0, y1)
};

// ADDS the object's smooth component, times fluxScale, to a float image (width x height) as flux per pixel: the CPU
// reference a GPU path is checked against. Each pixel is integrated by subdividing towards the centre until a cell
// is small against the profile's own scale there, so a core or a whole object below a pixel still lands with its
// flux; an object under 0.02 px across goes in as a bilinear point. Pixels are weighted by their true solid angle
// (cos^3 of the field angle). Globulars and planetaries are drawn out to their edge, galaxies to a circle of
// cutoffRadii x radiusArcsec. Open clusters and nebulae add nothing.
// An object whose support is at most kDsoStampSupportPx pixels is integrated in its own tangent plane instead, on
// rings about its centre (5 % apart, at most a quarter pixel, the samples a quarter pixel apart along a ring), each
// sample shared by area among the pixels its own small square covers: a few thousand profile evaluations instead
// of the subdivision's 5 x 5 cells nine levels deep (SkyTool selftest "small objects" has the agreement and time).
constexpr double kDsoStampSupportPx = 8.0;
// A pixel box of at least this many pixels is rasterised on the machine's cores (rows in parallel).
constexpr size_t kDsoRasterThreadPixels = 65536;
DsoRasterResult dsoRasterizeSmooth(const DsoObject &obj, const DsoRaster &raster, float *image,
                                   DsoBand band = DsoBand::V, double fluxScale = 1.0, double cutoffRadii = 1.5);

} // namespace photo
