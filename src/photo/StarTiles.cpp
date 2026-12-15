#include "StarTiles.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

// The arithmetic below follows tools/photo/healpix.py, star_tiles.py and star_fill.py operation for operation, in
// the same order: the selection tests (G against a limit, a star against a cone) then come out the same as the
// reference's, and tools/photo/check_sky_libs.py compares the two star for star.

namespace photo
{

static_assert(std::endian::native == std::endian::little, "the star files are little-endian and are read raw");

namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kHalfPi = 0.5 * kPi;
constexpr double kDegPerRad = 180.0 / kPi;
constexpr double kRadPerDeg = kPi / 180.0;
constexpr double kMagScale = 0.001;
constexpr double kSubSteps = 65536.0;
constexpr double kJrll[12] = {2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4};
constexpr double kJpll[12] = {1, 3, 5, 7, 0, 2, 4, 6, 1, 3, 5, 7};
// Bounding radius of a pixel about its centre per level, measured and rounded up (healpix.py TILE_RADIUS_DEG).
constexpr double kTileRadiusDeg[9] = {48.24, 27.62, 14.59, 7.481, 3.787, 1.905, 0.9552, 0.4783, 0.2394};

// A direction as HEALPix gives it: z = sin(dec), s = cos(dec) (kept separately: exact at the poles), phi = RA.
struct Loc
{
    double z, s, phi;
};

Loc fxyToLoc(int face, double fx, double fy)
{
    const double jr = kJrll[face] - fx - fy;
    double nr, z, s;
    if (jr < 1.0)
    {
        nr = jr;
        const double cap = nr * nr / 3.0;
        z = 1.0 - cap;
        s = std::sqrt(std::max(cap * (2.0 - cap), 0.0));
    }
    else if (jr > 3.0)
    {
        nr = 4.0 - jr;
        const double cap = nr * nr / 3.0;
        z = cap - 1.0;
        s = std::sqrt(std::max(cap * (2.0 - cap), 0.0));
    }
    else
    {
        nr = 1.0;
        z = (2.0 - jr) * (2.0 / 3.0);
        s = std::sqrt(std::max(1.0 - z * z, 0.0));
    }
    double t = kJpll[face] * nr + fx - fy;
    if (t < 0.0)
        t += 8.0;
    if (t >= 8.0)
        t -= 8.0;
    const double phi = nr < 1e-15 ? 0.0 : 0.5 * kHalfPi * t / std::max(nr, 1e-300);
    return {z, s, phi};
}

inline void locToSky(const Loc &l, double &raDeg, double &decDeg)
{
    raDeg = l.phi * kDegPerRad;
    decDeg = std::atan2(l.z, l.s) * kDegPerRad;
}

inline void locToUnit(const Loc &l, double out[3])
{
    out[0] = l.s * std::cos(l.phi);
    out[1] = l.s * std::sin(l.phi);
    out[2] = l.z;
}

inline uint32_t squeezeBits(uint32_t v, int level)
{
    uint32_t out = 0;
    for (int b = 0; b < level; ++b)
        out |= ((v >> (2 * b)) & 1u) << b;
    return out;
}

inline uint32_t spreadBits(uint32_t v, int level)
{
    uint32_t out = 0;
    for (int b = 0; b < level; ++b)
        out |= ((v >> b) & 1u) << (2 * b);
    return out;
}

struct TileOrigin
{
    int face;
    double ix, iy, nside;
};

inline TileOrigin tileOrigin(int level, uint32_t tile)
{
    const uint32_t perFace = 1u << (2 * level);
    const uint32_t r = tile % perFace;
    return {static_cast<int>(tile / perFace), static_cast<double>(squeezeBits(r, level)),
            static_cast<double>(squeezeBits(r >> 1, level)), static_cast<double>(1u << level)};
}

inline double dot3(const double a[3], const double b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline double chord2(const double a[3], const double b[3])
{
    const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

inline double gMinusV(double x)
{
    return -0.02704 + x * (0.01424 + x * (-0.2156 + x * 0.01426));
}

inline double gMinusB(double x)
{
    return 0.01448 + x * (-0.6874 + x * (-0.3604 + x * (0.06718 + x * -0.006061)));
}

template <typename T> bool readRaw(std::ifstream &f, T *dst, size_t count)
{
    f.read(reinterpret_cast<char *>(dst), static_cast<std::streamsize>(count * sizeof(T)));
    return static_cast<size_t>(f.gcount()) == count * sizeof(T);
}

bool fail(std::string *error, const std::string &text)
{
    if (error)
        *error = text;
    return false;
}
} // namespace

// ---------------------------------------------------------------------------------------------------- fields
double SkyField::boundingRadiusDeg() const
{
    const double hx = 0.5 * widthDeg * kRadPerDeg, hy = 0.5 * heightDeg * kRadPerDeg;
    return std::atan(std::sqrt(hx * hx + hy * hy)) * kDegPerRad;
}

SkyFieldFrame::SkyFieldFrame(const SkyField &f)
{
    const double ra = f.raDeg * kRadPerDeg, dec = f.decDeg * kRadPerDeg, roll = f.rollDeg * kRadPerDeg;
    const double sa = std::sin(ra), ca = std::cos(ra), sd = std::sin(dec), cd = std::cos(dec);
    const double east[3] = {-sa, ca, 0.0};
    const double north[3] = {-sd * ca, -sd * sa, cd};
    const double sr = std::sin(roll), cr = std::cos(roll);
    centre[0] = cd * ca;
    centre[1] = cd * sa;
    centre[2] = sd;
    for (int i = 0; i < 3; ++i)
    {
        right[i] = -cr * east[i] + sr * north[i];
        up[i] = sr * east[i] + cr * north[i];
    }
    halfW = 0.5 * f.widthDeg;
    halfH = 0.5 * f.heightDeg;
}

bool SkyFieldFrame::project(const double dir[3], double &xDeg, double &yDeg) const
{
    const double w = dot3(dir, centre);
    if (w <= 0.0)
        return false;
    xDeg = dot3(dir, right) / w * kDegPerRad;
    yDeg = dot3(dir, up) / w * kDegPerRad;
    return true;
}

bool SkyFieldFrame::projectSky(double raDeg, double decDeg, double &xDeg, double &yDeg) const
{
    double d[3];
    healpix::unitVector(raDeg, decDeg, d);
    return project(d, xDeg, yDeg);
}

bool SkyFieldFrame::contains(const double dir[3], double marginDeg) const
{
    double x, y;
    return project(dir, x, y) && std::fabs(x) <= halfW + marginDeg && std::fabs(y) <= halfH + marginDeg;
}

// --------------------------------------------------------------------------------------------------- HEALPix
namespace healpix
{
void unitVector(double raDeg, double decDeg, double out[3])
{
    const double ra = raDeg * kRadPerDeg, dec = decDeg * kRadPerDeg;
    const double c = std::cos(dec);
    out[0] = c * std::cos(ra);
    out[1] = c * std::sin(ra);
    out[2] = std::sin(dec);
}

double separationDeg(const double a[3], const double b[3])
{
    const double d = std::sqrt(chord2(a, b));
    return 2.0 * std::asin(std::clamp(0.5 * d, 0.0, 1.0)) * kDegPerRad;
}

void tileToSky(int level, uint32_t tile, double u, double v, double &raDeg, double &decDeg)
{
    const TileOrigin o = tileOrigin(level, tile);
    locToSky(fxyToLoc(o.face, (o.ix + u) / o.nside, (o.iy + v) / o.nside), raDeg, decDeg);
}

uint32_t skyToTile(int level, double raDeg, double decDeg)
{
    double u, v;
    return skyToTileUv(level, raDeg, decDeg, u, v);
}

uint32_t skyToTileUv(int level, double raDeg, double decDeg, double &u, double &v)
{
    const double z = std::sin(decDeg * kRadPerDeg);
    double tt = std::fmod(raDeg * kRadPerDeg, 2.0 * kPi);
    if (tt < 0.0)
        tt += 2.0 * kPi;
    tt /= kHalfPi;
    if (tt >= 4.0)
        tt = 0.0;
    int face;
    double fx, fy;
    if (std::fabs(z) <= 2.0 / 3.0)
    {
        const double t1 = 0.5 + tt, t2 = 0.75 * z;
        const double jp = t1 - t2, jm = t1 + t2;
        const double ifp = std::floor(jp), ifm = std::floor(jm);
        const int fp4 = static_cast<int>(ifp) & 3, fm4 = static_cast<int>(ifm) & 3;
        face = ifp == ifm ? fp4 + 4 : (ifp < ifm ? fp4 : fm4 + 8);
        fx = jm - ifm;
        fy = 1.0 - (jp - ifp);
    }
    else
    {
        const double ntt = std::min(3.0, std::floor(tt));
        const double tp = tt - ntt;
        const double tmp = std::sqrt(6.0) * std::sin(0.5 * (90.0 - std::fabs(decDeg)) * kRadPerDeg);
        const double jp = tp * tmp, jm = (1.0 - tp) * tmp;
        if (z >= 0.0)
        {
            face = static_cast<int>(ntt);
            fx = 1.0 - jm;
            fy = 1.0 - jp;
        }
        else
        {
            face = static_cast<int>(ntt) + 8;
            fx = jp;
            fy = jm;
        }
    }
    const double lim = std::nextafter(1.0, 0.0);
    fx = std::clamp(fx, 0.0, lim);
    fy = std::clamp(fy, 0.0, lim);
    const uint32_t nside = 1u << level;
    const uint32_t ix = std::min(static_cast<uint32_t>(fx * nside), nside - 1);
    const uint32_t iy = std::min(static_cast<uint32_t>(fy * nside), nside - 1);
    u = std::clamp(fx * nside - ix, 0.0, 1.0);
    v = std::clamp(fy * nside - iy, 0.0, 1.0);
    return static_cast<uint32_t>(face) * nside * nside + spreadBits(ix, level) + 2u * spreadBits(iy, level);
}

// The tables of HEALPix's neighbors() (tools/photo/healpix.py, NB_FACE / NB_SWAP).
int64_t neighbour(int level, uint32_t tile, int dx, int dy)
{
    static const int8_t kFace[9][12] = {{8, 9, 10, 11, -1, -1, -1, -1, 10, 11, 8, 9},
                                        {5, 6, 7, 4, 8, 9, 10, 11, 9, 10, 11, 8},
                                        {-1, -1, -1, -1, 5, 6, 7, 4, -1, -1, -1, -1},
                                        {4, 5, 6, 7, 11, 8, 9, 10, 11, 8, 9, 10},
                                        {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11},
                                        {1, 2, 3, 0, 0, 1, 2, 3, 5, 6, 7, 4},
                                        {-1, -1, -1, -1, 7, 4, 5, 6, -1, -1, -1, -1},
                                        {3, 0, 1, 2, 3, 0, 1, 2, 4, 5, 6, 7},
                                        {2, 3, 0, 1, -1, -1, -1, -1, 0, 1, 2, 3}};
    static const int8_t kSwap[9][3] = {{0, 0, 3}, {0, 0, 6}, {0, 0, 0}, {0, 0, 5}, {0, 0, 0}, {5, 0, 0}, {0, 0, 0}, {6, 0, 0}, {3, 0, 0}};
    const int nside = 1 << level;
    const uint32_t perFace = 1u << (2 * level);
    const int face = static_cast<int>(tile / perFace);
    const uint32_t r = tile % perFace;
    int x = static_cast<int>(squeezeBits(r, level)) + dx, y = static_cast<int>(squeezeBits(r >> 1, level)) + dy;
    int k = 4;
    if (x < 0)
        x += nside, k -= 1;
    else if (x >= nside)
        x -= nside, k += 1;
    if (y < 0)
        y += nside, k -= 3;
    else if (y >= nside)
        y -= nside, k += 3;
    const int f = kFace[k][face];
    if (f < 0)
        return -1;
    const int bits = kSwap[k][face >> 2];
    if (bits & 1)
        x = nside - 1 - x;
    if (bits & 2)
        y = nside - 1 - y;
    if (bits & 4)
        std::swap(x, y);
    return static_cast<int64_t>(f) * perFace + spreadBits(static_cast<uint32_t>(x), level) +
           2 * static_cast<int64_t>(spreadBits(static_cast<uint32_t>(y), level));
}

double tileRadiusDeg(int level)
{
    if (level <= 8)
        return kTileRadiusDeg[std::max(level, 0)];
    // Past the measured table the radius halves per level (measured ratios 0.50074, 0.50037 at levels 7, 8).
    return kTileRadiusDeg[8] * std::ldexp(1.0, 8 - level) * 1.002;
}

void queryDisc(int level, double raDeg, double decDeg, double radiusDeg, std::vector<uint32_t> &tiles)
{
    double c[3];
    unitVector(raDeg, decDeg, c);
    std::vector<uint32_t> cur, next;
    for (uint32_t p = 0; p < 12; ++p)
        cur.push_back(p);
    for (int lv = 0; lv <= level; ++lv)
    {
        next.clear();
        const double reach = radiusDeg + tileRadiusDeg(lv);
        for (const uint32_t parent : cur)
            for (uint32_t k = 0; k < (lv > 0 ? 4u : 1u); ++k)
            {
                const uint32_t p = lv > 0 ? parent * 4u + k : parent;
                double ra, dec, u[3];
                tileToSky(lv, p, 0.5, 0.5, ra, dec);
                unitVector(ra, dec, u);
                if (separationDeg(u, c) <= reach)
                    next.push_back(p);
            }
        cur.swap(next);
    }
    tiles.swap(cur);
}
} // namespace healpix

void gaiaToJohnson(double g, double bpRp, double &v, double &bv)
{
    const double xv = std::clamp(bpRp, -0.5, 5.0);
    const double xb = std::clamp(bpRp, -0.5, 4.0);
    v = g - gMinusV(xv);
    bv = std::min(gMinusV(xb) - gMinusB(xb), 1.70);
}

void propagateStar(double &raDeg, double &decDeg, double pmRaMas, double pmDecMas, double dtYears)
{
    const double ra = raDeg * kRadPerDeg, dec = decDeg * kRadPerDeg;
    const double k = (1.0 / 3.6e6) * kRadPerDeg * dtYears;
    const double ma = pmRaMas * k, md = pmDecMas * k;
    const double sa = std::sin(ra), ca = std::cos(ra), sd = std::sin(dec), cd = std::cos(dec);
    const double x = cd * ca + (-sa) * ma + (-sd * ca) * md;
    const double y = cd * sa + ca * ma + (-sd * sa) * md;
    const double z = sd + cd * md;
    double a = std::fmod(std::atan2(y, x) * kDegPerRad, 360.0);
    if (a < 0.0)
        a += 360.0;
    raDeg = a;
    decDeg = std::atan2(z, std::hypot(x, y)) * kDegPerRad;
}

// ------------------------------------------------------------------------------------------------- StarTiles
bool StarTiles::open(const std::string &path, std::string *error, bool preload)
{
    static_assert(sizeof(Record) == 16, "SLST record is 16 bytes");
    close();
    file_.open(path, std::ios::binary);
    if (!file_)
        return fail(error, path + ": cannot open");
    unsigned char h[64];
    if (!readRaw(file_, h, 64) || std::memcmp(h, "SLST", 4) != 0)
    {
        file_.close();
        return fail(error, path + ": not an SLST star-tile file");
    }
    uint32_t u[6];
    float f[8];
    std::memcpy(u, h + 4, sizeof u);
    std::memcpy(f, h + 28, sizeof f);
    header_ = {u[0], u[1], u[2], u[3], u[4], u[5], f[0], f[1], f[2], f[3], f[4], f[5], f[6], f[7]};
    if (header_.version != 1 || header_.recordBytes != sizeof(Record) || header_.level > 12 ||
        header_.npix != (12u << (2 * header_.level)) || header_.indexBins == 0 || header_.indexBins > 64)
    {
        file_.close();
        return fail(error, path + ": unexpected SLST version, record size or tile count");
    }
    first_.resize(static_cast<size_t>(header_.npix) + 1);
    cum_.resize(static_cast<size_t>(header_.npix) * header_.indexBins);
    if (!readRaw(file_, first_.data(), first_.size()) || !readRaw(file_, cum_.data(), cum_.size()) ||
        first_.back() != header_.stars)
    {
        file_.close();
        return fail(error, path + ": truncated SLST tables");
    }
    dataOffset_ = 64ull + 4ull * first_.size() + 4ull * cum_.size();
    if (preload)
    {
        all_.resize(header_.stars);
        if (!readRaw(file_, all_.data(), all_.size()))
        {
            close();
            return fail(error, path + ": truncated SLST records");
        }
        file_.close();
    }
    open_ = true;
    return true;
}

void StarTiles::close()
{
    if (file_.is_open())
        file_.close();
    file_.clear();
    first_.clear();
    cum_.clear();
    all_.clear();
    all_.shrink_to_fit();
    header_ = Header{};
    open_ = false;
}

uint32_t StarTiles::tileStarCount(uint32_t tile) const
{
    return open_ && tile < header_.npix ? first_[tile + 1] - first_[tile] : 0u;
}

size_t StarTiles::prefixCount(uint32_t tile, double limitMag) const
{
    const size_t n = first_[tile + 1] - first_[tile];
    // The first index edge at or above the limit.
    const double kf = std::ceil((limitMag - static_cast<double>(header_.indexMag0)) /
                                    static_cast<double>(header_.indexDmag) - 1e-9);
    if (kf >= static_cast<double>(header_.indexBins))
        return n;
    const size_t k = kf < 0.0 ? 0u : static_cast<size_t>(kf);
    return std::min(n, static_cast<size_t>(cum_[static_cast<size_t>(tile) * header_.indexBins + k]));
}

const StarTiles::Record *StarTiles::readPrefix(uint32_t tile, double limitMag, std::vector<Record> &scratch,
                                               size_t &n) const
{
    n = prefixCount(tile, limitMag);
    if (n == 0)
        return nullptr;
    const Record *rec;
    if (!all_.empty())
        rec = all_.data() + first_[tile];
    else
    {
        scratch.resize(n);
        std::lock_guard<std::mutex> lock(fileMutex_);
        file_.clear();
        file_.seekg(static_cast<std::streamoff>(dataOffset_ + 16ull * first_[tile]));
        if (!readRaw(file_, scratch.data(), n))
        {
            n = 0;
            return nullptr;
        }
        rec = scratch.data();
    }
    // Sorted by g: the stars below the limit are a prefix again.
    const double gq = std::floor((std::min(limitMag, 60.0) - static_cast<double>(header_.magOffset)) / kMagScale + 0.5);
    size_t lo = 0, hi = n;
    while (lo < hi)
    {
        const size_t mid = (lo + hi) / 2;
        if (static_cast<double>(rec[mid].g) < gq)
            lo = mid + 1;
        else
            hi = mid;
    }
    n = lo;
    return rec;
}

void StarTiles::decode(uint32_t tile, const Record &r, size_t indexInTile, SkyStar &s) const
{
    const TileOrigin o = tileOrigin(static_cast<int>(header_.level), tile);
    const double u = (static_cast<double>(r.x) + 0.5) / kSubSteps, v = (static_cast<double>(r.y) + 0.5) / kSubSteps;
    locToSky(fxyToLoc(o.face, (o.ix + u) / o.nside, (o.iy + v) / o.nside), s.raDeg, s.decDeg);
    const double off = static_cast<double>(header_.magOffset);
    s.g = static_cast<float>(r.g * kMagScale + off);
    s.v = static_cast<float>(r.v * kMagScale + off);
    s.bv = static_cast<float>(r.bv * kMagScale);
    s.pmRaMas = static_cast<float>(r.pmra * static_cast<double>(header_.pmUnitMas));
    s.pmDecMas = static_cast<float>(r.pmdec * static_cast<double>(header_.pmUnitMas));
    s.flags = r.flags;
    s.tile = static_cast<int32_t>(tile);
    s.index = static_cast<int64_t>(first_[tile]) + static_cast<int64_t>(indexInTile);
}

size_t StarTiles::tileStars(uint32_t tile, double limitMag, std::vector<SkyStar> &out) const
{
    if (!open_ || tile >= header_.npix)
        return 0;
    std::vector<Record> scratch;
    size_t n = 0;
    const Record *rec = readPrefix(tile, limitMag, scratch, n);
    const size_t base = out.size();
    out.resize(base + n);
    for (size_t i = 0; i < n; ++i)
        decode(tile, rec[i], i, out[base + i]);
    return n;
}

size_t StarTiles::cone(double raDeg, double decDeg, double radiusDeg, double limitMag, double epochYear,
                       std::vector<SkyStar> &out, StarQueryStats *stats) const
{
    if (stats)
        *stats = StarQueryStats{};
    if (!open_)
        return 0;
    std::vector<uint32_t> tiles;
    healpix::queryDisc(static_cast<int>(header_.level), raDeg, decDeg, radiusDeg, tiles);
    double c[3];
    healpix::unitVector(raDeg, decDeg, c);
    const double dt = epochYear - static_cast<double>(header_.epoch);
    const size_t base = out.size();
    std::vector<Record> scratch;
    for (const uint32_t tile : tiles)
    {
        size_t n = 0;
        const size_t asked = prefixCount(tile, limitMag);
        const Record *rec = readPrefix(tile, limitMag, scratch, n);
        if (stats && asked)
        {
            stats->tiles += 1;
            stats->records += asked;
        }
        for (size_t i = 0; i < n; ++i)
        {
            SkyStar s;
            decode(tile, rec[i], i, s);
            double u[3];
            healpix::unitVector(s.raDeg, s.decDeg, u);
            if (healpix::separationDeg(u, c) > radiusDeg)
                continue;
            if (dt != 0.0)
                propagateStar(s.raDeg, s.decDeg, s.pmRaMas, s.pmDecMas, dt);
            out.push_back(s);
        }
    }
    return out.size() - base;
}

size_t StarTiles::field(const SkyField &f, double limitMag, double epochYear, std::vector<SkyStar> &out,
                        StarQueryStats *stats, double maxPmArcsecPerYear) const
{
    if (stats)
        *stats = StarQueryStats{};
    if (!open_)
        return 0;
    const double dt = epochYear - static_cast<double>(header_.epoch);
    const double pad = std::fabs(dt) * maxPmArcsecPerYear / 3600.0;
    std::vector<uint32_t> tiles;
    healpix::queryDisc(static_cast<int>(header_.level), f.raDeg, f.decDeg, f.boundingRadiusDeg() + pad, tiles);
    const SkyFieldFrame frame(f);
    const size_t base = out.size();
    std::vector<Record> scratch;
    for (const uint32_t tile : tiles)
    {
        size_t n = 0;
        const size_t asked = prefixCount(tile, limitMag);
        const Record *rec = readPrefix(tile, limitMag, scratch, n);
        if (stats && asked)
        {
            stats->tiles += 1;
            stats->records += asked;
        }
        for (size_t i = 0; i < n; ++i)
        {
            SkyStar s;
            decode(tile, rec[i], i, s);
            if (dt != 0.0)
                propagateStar(s.raDeg, s.decDeg, s.pmRaMas, s.pmDecMas, dt);
            double u[3];
            healpix::unitVector(s.raDeg, s.decDeg, u);
            if (frame.contains(u))
                out.push_back(s);
        }
    }
    return out.size() - base;
}

// -------------------------------------------------------------------------------------------------- StarFill
namespace
{
constexpr uint64_t kGold = 0x9E3779B97F4A7C15ull;

inline double uniform01(uint64_t cell, uint64_t i, uint64_t channel)
{
    return static_cast<double>(StarFill::mix(cell + kGold * (i * 8ull + channel + 1ull)) >> 11) *
           (1.0 / 9007199254740992.0);
}
} // namespace

uint64_t StarFill::mix(uint64_t z)
{
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

bool StarFill::open(const std::string &path, std::string *error, uint64_t seed)
{
    close();
    std::ifstream f(path, std::ios::binary);
    if (!f)
        return fail(error, path + ": cannot open");
    unsigned char h[32];
    if (!readRaw(f, h, 32) || std::memcmp(h, "SLSN", 4) != 0)
        return fail(error, path + ": not an SLSN count table");
    uint32_t u[4];
    float m[2];
    std::memcpy(u, h + 4, sizeof u);
    std::memcpy(m, h + 20, sizeof m);
    if (u[0] != 1 || u[1] > 12 || u[2] != (12u << (2 * u[1])) || u[3] == 0 || u[3] > 64 || !(m[1] > 0.0f))
        return fail(error, path + ": unexpected SLSN version, tile count or bins");
    const size_t k = static_cast<size_t>(u[2]) * u[3];
    count_.resize(k);
    colMean_.resize(k);
    colSigma_.resize(k);
    if (!readRaw(f, count_.data(), k) || !readRaw(f, colMean_.data(), k) || !readRaw(f, colSigma_.data(), k))
    {
        close();
        return fail(error, path + ": truncated SLSN table");
    }
    level_ = static_cast<int>(u[1]);
    npix_ = u[2];
    bins_ = static_cast<int>(u[3]);
    mag0_ = static_cast<double>(m[0]);
    dmag_ = static_cast<double>(m[1]);
    seed_ = seed;
    // The 3 or 4 tiles that meet at each corner of each tile, corners in the order (u, v) = (0, 0), (1, 0), (0, 1),
    // (1, 1): the tile itself is the fourth; a missing diagonal (a three-face vertex) is kNoTile.
    corner_.resize(static_cast<size_t>(npix_) * 12);
    static const int kStep[4][2] = {{-1, -1}, {1, -1}, {-1, 1}, {1, 1}};
    for (uint32_t t = 0; t < npix_; ++t)
        for (int c = 0; c < 4; ++c)
        {
            uint32_t *o = &corner_[(static_cast<size_t>(t) * 4 + c) * 3];
            const int64_t d = healpix::neighbour(level_, t, kStep[c][0], kStep[c][1]);
            o[0] = static_cast<uint32_t>(healpix::neighbour(level_, t, kStep[c][0], 0));
            o[1] = static_cast<uint32_t>(healpix::neighbour(level_, t, 0, kStep[c][1]));
            o[2] = d < 0 ? kNoTile : static_cast<uint32_t>(d);
        }
    open_ = true;
    return true;
}

void StarFill::close()
{
    count_.clear();
    colMean_.clear();
    colSigma_.clear();
    corner_.clear();
    open_ = false;
}

double StarFill::slope(uint32_t tile, int bin) const
{
    const int lo = std::max(bin - 1, 0), hi = std::min(bin + 1, bins_ - 1);
    if (hi == lo)
        return 0.0;
    const double a = std::log10((count(tile, hi) + 1.0) / (count(tile, lo) + 1.0)) / ((hi - lo) * dmag_);
    return std::clamp(a, -0.5, 1.0);
}

double StarFill::colMean(uint32_t tile, int bin) const
{
    return colMean_[static_cast<size_t>(tile) * bins_ + bin] * 0.02 - 0.5;
}

double StarFill::colSigma(uint32_t tile, int bin) const
{
    return colSigma_[static_cast<size_t>(tile) * bins_ + bin] * 0.01;
}

// A per-tile quantity as a field over the sky: density()'s construction on floats (nodes = the mean of the 3 or 4
// tiles at a corner, never over 1.8 x the least of them; a bump or a dip that vanishes on the border makes the
// tile's integral its own value). Continuous across every border, >= 0 for values >= 0.
void StarFill::smoothAt(const float *perTile, int stride, int comps, uint32_t tile, double u, double v, double *out) const
{
    const double s = (u * (1.0 - u)) * (v * (1.0 - v));
    const double w[4] = {(1.0 - u) * (1.0 - v), u * (1.0 - v), (1.0 - u) * v, u * v};
    for (int k = 0; k < comps; ++k)
    {
        const double n = perTile[static_cast<size_t>(tile) * stride + k];
        double g[4];
        for (int c = 0; c < 4; ++c)
        {
            const uint32_t *o = &corner_[(static_cast<size_t>(tile) * 4 + c) * 3];
            const double a = perTile[static_cast<size_t>(o[0]) * stride + k], b = perTile[static_cast<size_t>(o[1]) * stride + k];
            double total = n + a + b, least = std::min(n, std::min(a, b)), tiles = 3.0;
            if (o[2] != kNoTile)
            {
                const double d = perTile[static_cast<size_t>(o[2]) * stride + k];
                total += d;
                least = std::min(least, d);
                tiles = 4.0;
            }
            g[c] = std::min(total / tiles, 1.8 * least);
        }
        const double gm = (g[0] + g[1] + g[2] + g[3]) * 0.25;
        const double bil = g[0] * w[0] + g[1] * w[1] + g[2] * w[2] + g[3] * w[3];
        if (n >= gm) out[k] = bil + (n - gm) * (36.0 * s);
        else out[k] = bil * (1.0 - std::min(2.25 * (gm - n) / gm, 1.0) * (16.0 * s));
    }
}

// The density of one (tile, bin) in stars per tile over the tile's (u, v): continuous across every tile border and
// integrating to the tile's count (the top of tools/photo/star_fill.py has the construction). The arithmetic is
// the reference's, operation for operation: +, -, *, / on doubles only.
StarFill::Density StarFill::density(uint32_t tile, int bin) const
{
    Density m;
    const uint32_t n = count(tile, bin);
    for (int c = 0; c < 4; ++c)
    {
        const uint32_t *o = &corner_[(static_cast<size_t>(tile) * 4 + c) * 3];
        const uint32_t a = count(o[0], bin), b = count(o[1], bin);
        uint64_t total = static_cast<uint64_t>(n) + a + b;
        uint32_t least = std::min(n, std::min(a, b));
        double tiles = 3.0;
        if (o[2] != kNoTile)
        {
            const uint32_t d = count(o[2], bin);
            total += d;
            least = std::min(least, d);
            tiles = 4.0;
        }
        m.g[c] = std::min(static_cast<double>(total) / tiles, 1.8 * static_cast<double>(least));
    }
    const double gm = (m.g[0] + m.g[1] + m.g[2] + m.g[3]) * 0.25;
    const double gmax = std::max(std::max(m.g[0], m.g[1]), std::max(m.g[2], m.g[3]));
    const double nd = static_cast<double>(n);
    double top;
    if (nd >= gm)
    {
        m.amp = nd - gm;
        m.dip = 0.0;
        top = gmax + m.amp * 2.25;
    }
    else
    {
        m.amp = 0.0;
        m.dip = std::min(2.25 * (gm - nd) / gm, 1.0);
        top = gmax;
    }
    m.candidates = static_cast<uint32_t>(std::ceil(top));
    return m;
}

namespace
{
// Magnitude, colour and photometry of fill star i, from its bin's constants.
struct BinModel
{
    uint64_t cell;
    double t, expm1t, colMean, colSigma, mag0, dmag;
    int bin;

    double g(uint64_t i) const
    {
        const double um = uniform01(cell, i, 2);
        const double frac = std::fabs(t) < 1e-6 ? um : std::log1p(um * expm1t) / t;
        return mag0 + (bin + frac) * dmag;
    }
    void photometry(uint64_t i, double gMag, SkyStar &s) const
    {
        const double z = std::sqrt(-2.0 * std::log(1.0 - uniform01(cell, i, 3))) *
                         std::cos(2.0 * kPi * uniform01(cell, i, 4));
        const double col = std::clamp(colMean + colSigma * z, -0.5, 4.0);
        double v, bv;
        gaiaToJohnson(gMag, col, v, bv);
        s.g = static_cast<float>(gMag);
        s.v = static_cast<float>(v);
        s.bv = static_cast<float>(bv);
        s.pmRaMas = s.pmDecMas = 0.0f;
        s.flags = kSkyStarFill;
        s.index = (static_cast<int64_t>(bin) << 32) + static_cast<int64_t>(i);
    }
};
} // namespace

SkyStar StarFill::star(uint32_t tile, int bin, uint32_t i, bool *exists) const
{
    SkyStar s;
    if (exists)
        *exists = false;
    if (!open_ || tile >= npix_ || bin < 0 || bin >= bins_)
        return s;
    const uint64_t cell = mix(seed_ + kGold * (static_cast<uint64_t>(tile) * 64ull + static_cast<uint64_t>(bin) + 1ull));
    const double t = slope(tile, bin) * dmag_ * std::log(10.0);
    const size_t k = static_cast<size_t>(tile) * bins_ + bin;
    const BinModel m{cell, t, std::expm1(t), colMean_[k] * 0.02 - 0.5, colSigma_[k] * 0.01, mag0_, dmag_, bin};
    const double u = uniform01(cell, i, 0), v = uniform01(cell, i, 1);
    healpix::tileToSky(level_, tile, u, v, s.raDeg, s.decDeg);
    m.photometry(i, m.g(i), s);
    s.tile = static_cast<int32_t>(tile);
    if (exists)
    {
        const Density d = density(tile, bin);
        *exists = i < d.candidates && uniform01(cell, i, 5) * static_cast<double>(d.candidates) < d.at(u, v);
    }
    return s;
}

// What a fill query selects on the sky: a cone (the reference's test, reproduced exactly) or a sensor field.
struct StarFill::Region
{
    double raDeg, decDeg, radiusDeg; // the bounding cone: tiles and sub-cells come from it
    const SkyFieldFrame *frame;      // null: the cone itself is the region
    double centre[3];
    double chord2Lo, chord2Hi;       // squared chord of the radius, just inside / just outside

    Region(double ra, double dec, double radius, const SkyFieldFrame *fr) : raDeg(ra), decDeg(dec), radiusDeg(radius), frame(fr)
    {
        healpix::unitVector(ra, dec, centre);
        const double ch = 2.0 * std::sin(0.5 * std::min(radius, 180.0) * kRadPerDeg);
        chord2Lo = ch * ch * (1.0 - 1e-9);
        chord2Hi = ch * ch * (1.0 + 1e-9);
    }
    // `dir` is the star's direction straight from the tile map; raDeg / decDeg the values handed out.
    bool holds(const double dir[3], double starRaDeg, double starDecDeg) const
    {
        if (frame)
            return frame->contains(dir);
        const double d2 = chord2(dir, centre);
        if (d2 < chord2Lo)
            return true;
        if (d2 > chord2Hi)
            return false;
        // On the rim: decide as the reference does, from the unit vector of the rounded RA / Dec.
        double u[3];
        healpix::unitVector(starRaDeg, starDecDeg, u);
        return healpix::separationDeg(u, centre) <= radiusDeg;
    }
};

size_t StarFill::query(const Region &region, double brightLimit, double faintLimit, std::vector<SkyStar> &out,
                       StarQueryStats *stats) const
{
    if (stats)
        *stats = StarQueryStats{};
    if (!open_ || !(faintLimit > brightLimit))
        return 0;
    // The table starts at mag0: a brighter limit is the real tier's business.
    const int b0 = std::max(0, static_cast<int>(std::floor((brightLimit - mag0_) / dmag_ + 1e-9)));
    const int b1 = std::min(bins_, static_cast<int>(std::ceil((faintLimit - mag0_) / dmag_ - 1e-9)));
    std::vector<uint32_t> tiles;
    healpix::queryDisc(level_, region.raDeg, region.decDeg, region.radiusDeg, tiles);
    const size_t base = out.size();
    const double ln10 = std::log(10.0);
    // A tile is cut into kSub x kSub sub-cells (HEALPix pixels kSubLevels finer); a star whose sub-cell cannot
    // touch the bounding cone is dropped after two hashes, before any trigonometry.
    constexpr int kSubLevels = 3, kSub = 1 << kSubLevels;
    const double subReach = region.radiusDeg + healpix::tileRadiusDeg(level_ + kSubLevels);
    for (const uint32_t tile : tiles)
    {
        const TileOrigin o = tileOrigin(level_, tile);
        uint64_t mask = 0;
        for (int sy = 0; sy < kSub; ++sy)
            for (int sx = 0; sx < kSub; ++sx)
            {
                double u[3];
                locToUnit(fxyToLoc(o.face, (o.ix + (sx + 0.5) / kSub) / o.nside, (o.iy + (sy + 0.5) / kSub) / o.nside), u);
                if (healpix::separationDeg(u, region.centre) <= subReach)
                    mask |= 1ull << (sy * kSub + sx);
            }
        if (!mask)
            continue;
        if (stats)
            stats->tiles += 1;
        for (int b = b0; b < b1; ++b)
        {
            const size_t k = static_cast<size_t>(tile) * bins_ + b;
            const Density den = density(tile, b);
            const uint64_t n = den.candidates;
            if (n == 0)
                continue;
            const double nCand = static_cast<double>(den.candidates);
            if (stats)
                stats->records += n;
            const uint64_t cell = mix(seed_ + kGold * (static_cast<uint64_t>(tile) * 64ull + static_cast<uint64_t>(b) + 1ull));
            const double t = slope(tile, b) * dmag_ * ln10;
            const BinModel m{cell, t, std::expm1(t), colMean_[k] * 0.02 - 0.5, colSigma_[k] * 0.01, mag0_, dmag_, b};
            for (uint64_t i = 0; i < n; ++i)
            {
                const double u = uniform01(cell, i, 0);
                const double v = uniform01(cell, i, 1);
                if (!((mask >> (static_cast<int>(v * kSub) * kSub + static_cast<int>(u * kSub))) & 1ull))
                    continue;
                if (!(uniform01(cell, i, 5) * nCand < den.at(u, v)))
                    continue; // not a star: the candidates are thinned to the tile's density
                const Loc loc = fxyToLoc(o.face, (o.ix + u) / o.nside, (o.iy + v) / o.nside);
                double dir[3];
                locToUnit(loc, dir);
                SkyStar s;
                locToSky(loc, s.raDeg, s.decDeg);
                if (!region.holds(dir, s.raDeg, s.decDeg))
                    continue;
                const double g = m.g(i);
                const double gf = static_cast<double>(static_cast<float>(g)); // the reference compares the float32
                if (!(gf >= brightLimit && gf < faintLimit))
                    continue;
                m.photometry(i, g, s);
                s.tile = static_cast<int32_t>(tile);
                out.push_back(s);
            }
        }
    }
    return out.size() - base;
}

size_t StarFill::cone(double raDeg, double decDeg, double radiusDeg, double brightLimit, double faintLimit,
                      std::vector<SkyStar> &out, StarQueryStats *stats) const
{
    return query(Region(raDeg, decDeg, radiusDeg, nullptr), brightLimit, faintLimit, out, stats);
}

size_t StarFill::field(const SkyField &f, double brightLimit, double faintLimit, std::vector<SkyStar> &out,
                       StarQueryStats *stats) const
{
    const SkyFieldFrame frame(f);
    return query(Region(f.raDeg, f.decDeg, f.boundingRadiusDeg(), &frame), brightLimit, faintLimit, out, stats);
}

double StarFill::densityPerSqDeg(double raDeg, double decDeg, double radiusDeg, double brightLimit,
                                 double faintLimit) const
{
    if (!open_ || !(faintLimit > brightLimit))
        return 0.0;
    const int b0 = std::max(0, static_cast<int>(std::floor((brightLimit - mag0_) / dmag_ + 1e-9)));
    const int b1 = std::min(bins_, static_cast<int>(std::ceil((faintLimit - mag0_) / dmag_ - 1e-9)));
    std::vector<uint32_t> tiles;
    healpix::queryDisc(level_, raDeg, decDeg, radiusDeg, tiles);
    if (tiles.empty())
        return 0.0;
    double total = 0.0;
    for (const uint32_t tile : tiles)
        for (int b = b0; b < b1; ++b)
            total += count(tile, b);
    const double tileArea = 4.0 * kPi * kDegPerRad * kDegPerRad / static_cast<double>(npix_);
    return total / (static_cast<double>(tiles.size()) * tileArea);
}

StarFieldCounts starsInField(const StarTiles &tiles, const StarFill *fill, const SkyField &f, double limitMag,
                             double epochYear, std::vector<SkyStar> &out)
{
    StarFieldCounts n;
    if (!tiles.isOpen())
        return n;
    const double tier = static_cast<double>(tiles.limitG());
    n.real = tiles.field(f, std::min(limitMag, tier), epochYear, out);
    if (fill && fill->isOpen() && limitMag > tier)
        n.fill = fill->field(f, tier, limitMag, out);
    return n;
}

} // namespace photo
