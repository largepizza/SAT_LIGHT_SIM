#pragma once
// The deep star catalogue of the telescope / photo mode, CPU side. No Vulkan, no dependency beyond the standard
// library. Format: tools/photo/STAR_TILES_FORMAT.md. This file is a port of the Python references
// tools/photo/star_tiles.py (StarTiles), star_fill.py (StarFill) and healpix.py, and is checked against them star
// for star by tools/photo/check_sky_libs.py (SkyTool).
//
//   StarTiles   the real stars, G < limitG ('SLST' star_tiles_g<limit>.bin): tables in memory, tiles read on demand
//   StarFill    deterministic faint stars from Gaia's per-tile counts ('SLSN' star_counts.bin), G >= a bright limit
//   starsInField  both: the real tier to its limitG, the fill below it, never both for one magnitude range
//
// UNITS. Angles in degrees, magnitudes in mag, proper motions in mas / yr (pmRa = mu_alpha x cos dec), epochs in
// Julian years. Positions are ICRS; the files hold epoch J2000.0.
//
// FIELDS. A SkyField is a rectangle on the tangent plane at (raDeg, decDeg), in the orientation of photo::Wcs: with
// rollDeg = 0 the picture's up is north and its right is WEST (the sky seen looking out); rollDeg is the position
// angle of picture-up, north through east. widthDeg / heightDeg are tangent-plane lengths (pixels x plate scale),
// x to the right and y up, in degrees.
//
// THREADS. Every query is const and may run from several threads at once (tile reads share one file handle behind a
// mutex; preload = true removes even that).
#include <cstdint>
#include <fstream>
#include <mutex>
#include <string>
#include <vector>

namespace photo
{

enum SkyStarFlags : uint16_t
{
    kSkyStarHyg = 1,       // position, V, B-V and proper motion from HYG (Hipparcos)
    kSkyStarVExtrap = 2,   // BP-RP outside the G-V relation's range, clamped
    kSkyStarBvGiant = 4,   // BP-RP > 1.75: B-V calibrated on M giants only
    kSkyStarNoColour = 8,  // no Gaia colour: BP-RP 0.85 assumed
    kSkyStarNoPm = 16,     // no Gaia proper motion: the position is the 2016.0 one
    kSkyStarFill = 32,     // a fill star (StarFill), not a catalogue star
};

struct SkyStar
{
    double raDeg = 0.0;  // at the epoch asked for (fill stars do not move)
    double decDeg = 0.0;
    float g = 0.0f;      // Gaia G
    float v = 0.0f;      // Johnson V
    float bv = 0.0f;     // Johnson B-V
    float pmRaMas = 0.0f; // mas / yr, times cos(dec)
    float pmDecMas = 0.0f;
    uint16_t flags = 0;
    int32_t tile = 0;    // HEALPix nested tile
    int64_t index = 0;   // real: record number in the file; fill: (bin << 32) + i. (tile, index) names a star.
};

struct SkyField
{
    double raDeg = 0.0;
    double decDeg = 0.0;
    double rollDeg = 0.0;   // position angle of picture-up, north through east (photo::Wcs)
    double widthDeg = 0.0;  // tangent-plane extent along picture x
    double heightDeg = 0.0; // tangent-plane extent along picture y

    double boundingRadiusDeg() const; // the angle from the centre to a corner
};

// A field's tangent-plane frame, built once per query. x is to the picture's right, y is up, both in degrees on the
// tangent plane (x = -xi cos(roll) + eta sin(roll), y = xi sin(roll) + eta cos(roll); xi east, eta north).
struct SkyFieldFrame
{
    double centre[3];
    double right[3];
    double up[3];
    double halfW = 0.0;
    double halfH = 0.0;

    explicit SkyFieldFrame(const SkyField &f);
    // False when the direction is 90 deg or more from the centre.
    bool project(const double dir[3], double &xDeg, double &yDeg) const;
    bool projectSky(double raDeg, double decDeg, double &xDeg, double &yDeg) const;
    bool contains(const double dir[3], double marginDeg = 0.0) const;
};

// HEALPix NESTED, the part the tiles need (tools/photo/healpix.py).
namespace healpix
{
void unitVector(double raDeg, double decDeg, double out[3]);
double separationDeg(const double a[3], const double b[3]); // chord form, exact at small angles
// A tile and a position inside it (u, v in [0, 1); 0.5, 0.5 is the centre) -> the sky.
void tileToSky(int level, uint32_t tile, double u, double v, double &raDeg, double &decDeg);
uint32_t skyToTile(int level, double raDeg, double decDeg);
double tileRadiusDeg(int level); // bounding radius of any tile about its centre
// Every tile whose bounding circle meets the cone (a superset of the tiles that hold a point of it), ascending.
void queryDisc(int level, double raDeg, double decDeg, double radiusDeg, std::vector<uint32_t> &tiles);
} // namespace healpix

// Gaia (G, BP-RP) -> Johnson (V, B-V), Gaia DR3 documentation 5.5.1; B-V clamped at 1.70.
void gaiaToJohnson(double g, double bpRp, double &v, double &bv);
// A position moved by proper motion over dtYears on the sphere (no radial velocity). RA comes back in [0, 360).
void propagateStar(double &raDeg, double &decDeg, double pmRaMas, double pmDecMas, double dtYears);

struct StarQueryStats
{
    uint32_t tiles = 0;   // tiles read (real) or generated (fill)
    uint64_t records = 0; // records read (real) or stars hashed (fill)
};

class StarTiles
{
  public:
    struct Header
    {
        uint32_t version = 0, level = 0, npix = 0, stars = 0, recordBytes = 0, indexBins = 0;
        float indexMag0 = 0, indexDmag = 0, limitG = 0, handoverV = 0, epoch = 0, tileRadiusDeg = 0;
        float magOffset = 0, pmUnitMas = 0;
    };

    // Reads the header and the two tables (0.4 + 1.2 MB at level 6). preload = true also reads every record (the
    // G 12 file is 51 MB); otherwise a query reads the prefix it needs of each tile it touches.
    bool open(const std::string &path, std::string *error = nullptr, bool preload = false);
    void close();
    bool isOpen() const { return open_; }
    const Header &header() const { return header_; }
    float limitG() const { return header_.limitG; } // every star with G < limitG is in the file
    uint32_t tileStarCount(uint32_t tile) const;

    // Stars with G < limitMag within radiusDeg of (raDeg, decDeg), selected on their J2000.0 position (as the
    // reference does) and returned at epochYear. Appends to `out`, tiles ascending, brightest first inside a tile;
    // returns the number appended. Only the tiles the cone touches are read, and of each only the prefix brighter
    // than the limit. A caller that needs every star inside a cone AT another epoch pads the radius by the motion.
    size_t cone(double raDeg, double decDeg, double radiusDeg, double limitMag, double epochYear,
                std::vector<SkyStar> &out, StarQueryStats *stats = nullptr) const;
    // Stars with G < limitMag inside a sensor field, selected on their position AT epochYear: the tile search is
    // padded by maxPmArcsecPerYear x |epochYear - 2000| (the fastest star in the G 12 file moves 10.4 arcsec / yr).
    size_t field(const SkyField &f, double limitMag, double epochYear, std::vector<SkyStar> &out,
                 StarQueryStats *stats = nullptr, double maxPmArcsecPerYear = 10.5) const;
    // One tile's stars with G < limitMag at J2000.0, brightest first.
    size_t tileStars(uint32_t tile, double limitMag, std::vector<SkyStar> &out) const;

  private:
    struct Record
    {
        uint16_t x, y, g, v;
        int16_t bv, pmra, pmdec;
        uint16_t flags;
    };
    size_t prefixCount(uint32_t tile, double limitMag) const;
    // The tile's records with G < limitMag; `scratch` is used when the file is not preloaded.
    const Record *readPrefix(uint32_t tile, double limitMag, std::vector<Record> &scratch, size_t &n) const;
    void decode(uint32_t tile, const Record &r, size_t indexInTile, SkyStar &s) const;

    bool open_ = false;
    Header header_;
    std::vector<uint32_t> first_; // npix + 1
    std::vector<uint32_t> cum_;   // npix x indexBins
    std::vector<Record> all_;     // preloaded records, or empty
    uint64_t dataOffset_ = 0;
    mutable std::ifstream file_;
    mutable std::mutex fileMutex_;
};

class StarFill
{
  public:
    static constexpr uint64_t kDefaultSeed = 20261211ull;
    // The splitmix64 finaliser every fill star comes from; mix(1) = 0x5692161D100B05E5 checks a port.
    static uint64_t mix(uint64_t z);

    bool open(const std::string &path, std::string *error = nullptr, uint64_t seed = kDefaultSeed);
    void close();
    bool isOpen() const { return open_; }
    int level() const { return level_; }
    int bins() const { return bins_; }
    double mag0() const { return mag0_; }
    double dmag() const { return dmag_; }
    uint64_t seed() const { return seed_; }
    uint32_t count(uint32_t tile, int bin) const { return count_[static_cast<size_t>(tile) * bins_ + bin]; }

    // Fill stars with brightLimit <= G < faintLimit within radiusDeg of (raDeg, decDeg). A star is a pure function
    // of (seed, tile, bin, i): any two queries agree star for star. Pass the real tier's limitG as brightLimit.
    // Appends, tiles ascending, then bins, then i; returns the number appended.
    size_t cone(double raDeg, double decDeg, double radiusDeg, double brightLimit, double faintLimit,
                std::vector<SkyStar> &out, StarQueryStats *stats = nullptr) const;
    size_t field(const SkyField &f, double brightLimit, double faintLimit, std::vector<SkyStar> &out,
                 StarQueryStats *stats = nullptr) const;
    // Star i of (tile, bin), whatever its magnitude: the definition the queries filter.
    SkyStar star(uint32_t tile, int bin, uint32_t i) const;
    // Gaia's count of sources with brightLimit <= G < faintLimit over the whole tiles a cone touches, per square
    // degree: the density a renderer can use to decide between drawing stars and a smooth glow.
    double densityPerSqDeg(double raDeg, double decDeg, double radiusDeg, double brightLimit,
                           double faintLimit) const;

  private:
    struct Region; // a cone or a field (StarTiles.cpp)
    size_t query(const Region &region, double brightLimit, double faintLimit, std::vector<SkyStar> &out,
                 StarQueryStats *stats) const;
    double slope(uint32_t tile, int bin) const;

    bool open_ = false;
    int level_ = 0, bins_ = 0;
    uint32_t npix_ = 0;
    double mag0_ = 0.0, dmag_ = 0.0;
    uint64_t seed_ = kDefaultSeed;
    std::vector<uint32_t> count_;
    std::vector<uint8_t> colMean_, colSigma_;
};

struct StarFieldCounts
{
    size_t real = 0;
    size_t fill = 0;
};

// Every star in a field with G < limitMag: the real tier to its limitG, the fill from limitG down (when `fill` is
// given and limitMag is fainter than the tier). The tier holds G < limitG and the fill G >= limitG, so no magnitude
// range is drawn twice. Real stars are at epochYear; fill stars have no motion. Appends to `out`.
StarFieldCounts starsInField(const StarTiles &tiles, const StarFill *fill, const SkyField &f, double limitMag,
                             double epochYear, std::vector<SkyStar> &out);

} // namespace photo
