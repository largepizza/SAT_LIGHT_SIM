// SkyTool - the photo mode's sky libraries (src/photo/StarTiles.cpp, DsoModel.cpp) without the app.
//
//   SkyTool selftest <deep-dir> [dso_catalog.json]      the libraries' own checks, with numbers
//   SkyTool time <deep-dir> [dso_catalog.json]          query timings
//   SkyTool mix1                                        the fill's port-check constant, mix(1)
//   SkyTool cone <star_tiles.bin> <ra> <dec> <radius> <limitG> <epoch> <out.bin>
//   SkyTool fill <star_counts.bin> <ra> <dec> <radius> <brightG> <faintG> <out.bin>
//   SkyTool field <star_tiles.bin> <star_counts.bin|-> <ra> <dec> <roll> <widthDeg> <heightDeg> <limitG> <epoch> <out.bin>
//   SkyTool dso-render <catalog.json> <name> <arcsecPerPx> <sizePx> <out.f32> [V|B]
//   SkyTool dso-stars <catalog.json> <name> <vLimit> <notBrighterThanV|-> <seedSalt> <out.txt>
//   SkyTool dso-list <catalog.json> <ra> <dec> <roll> <widthDeg> <heightDeg>
//
// <deep-dir> holds star_tiles_g12.bin and star_counts.bin (tools/make_deep_star_catalog.py; not committed).
// Star dumps are packed little-endian records of 52 bytes: f8 ra, f8 dec, f4 g, v, bv, pmra, pmdec, u2 flags,
// u2 0, i4 tile, i8 index. dso-render writes raw float32, sizePx x sizePx, row 0 at the TOP, the object at the
// centre, north up and west right; dso-stars writes one "east north V" line per star after a '#' summary line.
// tools/photo/check_sky_libs.py compares all of them with the Python references.

#include "../../src/photo/DsoModel.h"
#include "../../src/photo/StarTiles.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <vector>

using namespace photo;

namespace
{
int g_fail = 0;

void check(const char *name, bool ok, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    std::printf("[%s] %-30s %s\n", ok ? "PASS" : "FAIL", name, buf);
    if (!ok)
        ++g_fail;
}

double nowMs()
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

bool writeStars(const char *path, const std::vector<SkyStar> &stars)
{
    FILE *f = std::fopen(path, "wb");
    if (!f)
        return false;
    std::vector<unsigned char> buf(stars.size() * 52);
    unsigned char *p = buf.data();
    for (const SkyStar &s : stars)
    {
        const float fl[5] = {s.g, s.v, s.bv, s.pmRaMas, s.pmDecMas};
        const uint16_t fz[2] = {s.flags, 0};
        std::memcpy(p, &s.raDeg, 8);
        std::memcpy(p + 8, &s.decDeg, 8);
        std::memcpy(p + 16, fl, 20);
        std::memcpy(p + 36, fz, 4);
        std::memcpy(p + 40, &s.tile, 4);
        std::memcpy(p + 44, &s.index, 8);
        p += 52;
    }
    const bool ok = std::fwrite(buf.data(), 1, buf.size(), f) == buf.size();
    std::fclose(f);
    return ok;
}

double sepArcsec(const SkyStar &a, const SkyStar &b)
{
    double u[3], v[3];
    healpix::unitVector(a.raDeg, a.decDeg, u);
    healpix::unitVector(b.raDeg, b.decDeg, v);
    return healpix::separationDeg(u, v) * 3600.0;
}

using StarKey = std::pair<int32_t, int64_t>;
std::map<StarKey, SkyStar> keyed(const std::vector<SkyStar> &v)
{
    std::map<StarKey, SkyStar> m;
    for (const SkyStar &s : v)
        m[{s.tile, s.index}] = s;
    return m;
}

SkyField makeField(double ra, double dec, double roll, double w, double h)
{
    SkyField f;
    f.raDeg = ra;
    f.decDeg = dec;
    f.rollDeg = roll;
    f.widthDeg = w;
    f.heightDeg = h;
    return f;
}

// The three fields of tools/photo/check_star_tiles.py: galactic pole, plane (l = 80), mid latitude.
const double kFields[3][2] = {{192.85948, 27.12825}, {308.9712, 40.6636}, {234.0495, 86.1432}};

double rasterMag(const DsoObject &o, double scale, int n, double *peak = nullptr, double dRa = 0.0, double dDec = 0.0)
{
    std::vector<float> img(static_cast<size_t>(n) * n, 0.0f);
    DsoRaster r;
    r.raDeg = o.raDeg + dRa;
    r.decDeg = o.decDeg + dDec;
    r.arcsecPerPixel = scale;
    r.width = r.height = n;
    dsoRasterizeSmooth(o, r, img.data());
    double sum = 0.0, pk = 0.0;
    for (const float v : img)
    {
        sum += v;
        pk = std::max(pk, static_cast<double>(v));
    }
    if (peak)
        *peak = pk;
    return sum > 0.0 ? -2.5 * std::log10(sum) : 99.0;
}

int selftest(const std::string &deep, const std::string &catPath)
{
    std::string err;
    check("fill mix(1)", StarFill::mix(1) == 0x5692161D100B05E5ull, "%016llX (spec 5692161D100B05E5)",
          static_cast<unsigned long long>(StarFill::mix(1)));
    {
        // tile -> sky -> tile for a grid of points in every level-6 tile
        int bad = 0;
        for (uint32_t t = 0; t < 49152; ++t)
            for (double u : {0.01, 0.5, 0.99})
            {
                double ra, dec;
                healpix::tileToSky(6, t, u, 1.0 - u, ra, dec);
                bad += healpix::skyToTile(6, ra, dec) != t;
            }
        check("healpix round trip", bad == 0, "%d of 147456 points leave their tile", bad);
    }
    StarTiles tiles;
    StarFill fill;
    const bool haveTiles = tiles.open(deep + "/star_tiles_g12.bin", &err);
    check("open star tiles", haveTiles, "%s", haveTiles ? "star_tiles_g12.bin" : err.c_str());
    const bool haveFill = fill.open(deep + "/star_counts.bin", &err);
    check("open count table", haveFill, "%s", haveFill ? "star_counts.bin" : err.c_str());
    if (haveTiles)
    {
        const StarTiles::Header &h = tiles.header();
        check("tile header", h.level == 6 && h.npix == 49152 && h.limitG == 12.0f && h.epoch == 2000.0f,
              "level %u, %u stars, limitG %.1f, epoch %.1f", h.level, h.stars, h.limitG, h.epoch);
        // cone against a scan of every tile
        std::vector<SkyStar> all, viaCone;
        for (uint32_t t = 0; t < h.npix; ++t)
            tiles.tileStars(t, 10.5, all);
        const double ra = kFields[1][0], dec = kFields[1][1], rad = 2.0;
        double c[3];
        healpix::unitVector(ra, dec, c);
        size_t brute = 0;
        for (const SkyStar &s : all)
        {
            double u[3];
            healpix::unitVector(s.raDeg, s.decDeg, u);
            brute += healpix::separationDeg(u, c) <= rad;
        }
        StarQueryStats st;
        tiles.cone(ra, dec, rad, 10.5, 2000.0, viaCone, &st);
        check("cone = full scan", brute == viaCone.size(), "%zu stars by scan of %zu, %zu by cone (%u tiles, %llu records)",
              brute, all.size(), viaCone.size(), st.tiles, static_cast<unsigned long long>(st.records));
        bool sorted = true;
        for (size_t i = 1; i < viaCone.size(); ++i)
            sorted = sorted && (viaCone[i].tile != viaCone[i - 1].tile || viaCone[i].g >= viaCone[i - 1].g);
        check("brightest first per tile", sorted, "");
        // preload gives the same stars
        StarTiles pre;
        std::vector<SkyStar> viaPre;
        pre.open(deep + "/star_tiles_g12.bin", &err, true);
        pre.cone(ra, dec, rad, 10.5, 2040.0, viaPre);
        std::vector<SkyStar> via2040;
        tiles.cone(ra, dec, rad, 10.5, 2040.0, via2040);
        bool same = viaPre.size() == via2040.size();
        for (size_t i = 0; same && i < viaPre.size(); ++i)
            same = viaPre[i].index == via2040[i].index && viaPre[i].raDeg == via2040[i].raDeg;
        check("preload = on demand", same, "%zu stars", viaPre.size());
        // epoch: a star moves by its proper motion x dt
        double worst = 0.0;
        for (size_t i = 0; i < viaCone.size(); ++i)
        {
            const double moved = sepArcsec(viaCone[i], via2040[i]);
            const double want = std::hypot(viaCone[i].pmRaMas, viaCone[i].pmDecMas) * 0.040;
            worst = std::max(worst, std::fabs(moved - want));
        }
        check("epoch 2040 motion", worst < 1e-3, "worst |moved - pm x 40 yr| = %.2e arcsec", worst);
        // a field with roll: every star of the circumscribed cone that projects inside, and no other
        const SkyField f = makeField(ra, dec, 33.0, 0.66, 0.44);
        const SkyFieldFrame frame(f);
        std::vector<SkyStar> inField, inCone;
        tiles.field(f, 12.0, 2000.0, inField);
        tiles.cone(ra, dec, f.boundingRadiusDeg() + 1e-6, 12.0, 2000.0, inCone);
        size_t want = 0;
        for (const SkyStar &s : inCone)
        {
            double x, y;
            want += frame.projectSky(s.raDeg, s.decDeg, x, y) && std::fabs(x) <= 0.33 && std::fabs(y) <= 0.22;
        }
        check("field = cone + rectangle", want == inField.size(), "%zu of %zu cone stars inside 0.66 x 0.44 deg at roll 33",
              inField.size(), inCone.size());
        // roll 0: +x is west, +y is north
        double x, y;
        SkyFieldFrame(makeField(ra, dec, 0.0, 1, 1)).projectSky(ra + 0.01 / std::cos(dec * 3.14159265358979 / 180), dec, x, y);
        const bool west = x < -0.0099 && std::fabs(y) < 1e-4;
        SkyFieldFrame(makeField(ra, dec, 90.0, 1, 1)).projectSky(ra, dec + 0.01, x, y);
        check("field orientation", west && x > 0.0099 && std::fabs(y) < 1e-9, "east is -x at roll 0; north is +x at roll 90");
    }
    if (haveFill)
    {
        // two overlapping cones agree star for star in their intersection
        const double ra = kFields[1][0], dec = kFields[1][1];
        std::vector<SkyStar> a, b;
        fill.cone(ra, dec, 0.30, 12.0, 17.0, a);
        fill.cone(ra + 0.4, dec + 0.2, 0.35, 12.0, 17.0, b);
        const auto kb = keyed(b);
        double c2[3];
        healpix::unitVector(ra + 0.4, dec + 0.2, c2);
        size_t common = 0, missing = 0, differ = 0;
        for (const SkyStar &s : a)
        {
            double u[3];
            healpix::unitVector(s.raDeg, s.decDeg, u);
            if (healpix::separationDeg(u, c2) > 0.35 - 1e-9)
                continue;
            ++common;
            const auto it = kb.find({s.tile, s.index});
            if (it == kb.end())
                ++missing;
            else if (it->second.raDeg != s.raDeg || it->second.decDeg != s.decDeg || it->second.g != s.g)
                ++differ;
        }
        check("fill: overlapping cones", common > 100 && missing == 0 && differ == 0,
              "%zu shared stars, %zu missing, %zu different (cones of %zu and %zu)", common, missing, differ, a.size(), b.size());
        // Gaia's count is the EXPECTED number of a tile: a cone that swallows tiles returns about count[tile][bin]
        // stars of each (the candidates are thinned to a density that integrates to the count), and exactly as
        // many as the candidates that pass star()'s own test.
        const uint32_t tile = healpix::skyToTile(6, ra, dec);
        double tra, tdec;
        healpix::tileToSky(6, tile, 0.5, 0.5, tra, tdec);
        std::vector<SkyStar> whole;
        fill.cone(tra, tdec, 4.0, 14.0, 15.0, whole);
        std::map<int32_t, size_t> perTile;
        for (const SkyStar &s : whole)
            perTile[s.tile] += 1;
        std::vector<uint32_t> inner;
        healpix::queryDisc(6, tra, tdec, 2.0, inner); // these are whole inside the 4 deg cone
        double chi2 = 0.0, sumGot = 0.0, sumWant = 0.0;
        for (const uint32_t t : inner)
        {
            const double want = static_cast<double>(fill.count(t, 12)) + fill.count(t, 13), got = static_cast<double>(perTile[static_cast<int32_t>(t)]);
            chi2 += (got - want) * (got - want) / std::max(want, 1.0);
            sumGot += got, sumWant += want;
        }
        chi2 /= static_cast<double>(std::max<size_t>(inner.size(), 1));
        check("fill: count per tile", inner.size() >= 9 && chi2 < 1.6 && std::fabs(sumGot - sumWant) < 4.0 * std::sqrt(sumWant),
              "%zu tiles, G 14-15: %.0f stars, table %.0f (%+.2f %%), chi2 per tile %.2f (a Poisson draw: 1)", inner.size(), sumGot, sumWant,
              100.0 * (sumGot - sumWant) / sumWant, chi2);
        size_t passed = 0;
        const StarFill::Density den = fill.density(tile, 12);
        SkyStar one;
        bool haveOne = false;
        for (uint32_t i = 0; i < den.candidates; ++i)
        {
            bool is = false;
            const SkyStar c = fill.star(tile, 12, i, &is);
            passed += is;
            if (is && !haveOne && i >= 7)
                one = c, haveOne = true;
        }
        size_t inList = 0;
        bool found = false;
        for (const SkyStar &s : whole)
        {
            inList += s.tile == static_cast<int32_t>(tile) && (s.index >> 32) == 12;
            found = found || (s.tile == one.tile && s.index == one.index && s.raDeg == one.raDeg && s.g == one.g && s.v == one.v);
        }
        check("fill: star(tile, bin, i)", haveOne && found && passed == inList,
              "tile %d bin 12: %zu of %u candidates are stars, %zu in the cone's list (table %u); star %lld found", one.tile, passed,
              den.candidates, inList, fill.count(tile, 12), static_cast<long long>(one.index & 0xffffffffll));
        // No step at a tile border: the density on a shared edge is the same from both sides (the two nodes of the
        // edge are the same numbers in both tiles), for every tile, the four edges, two bins.
        {
            double worst = 0.0;
            size_t edges = 0;
            static const int kEdge[4][4] = {{-1, 0, 0, 2}, {1, 0, 1, 3}, {0, -1, 0, 1}, {0, 1, 2, 3}}; // step, the edge's corners
            static const double kCu[4] = {0, 1, 0, 1}, kCv[4] = {0, 0, 1, 1};
            const uint32_t npix = 12u << 12;
            for (uint32_t t = 0; t < npix; ++t)
                for (const int bin : {8, 18})
                {
                    const StarFill::Density a = fill.density(t, bin);
                    for (const auto &e : kEdge)
                    {
                        const int64_t nb = healpix::neighbour(6, t, e[0], e[1]);
                        if (nb < 0)
                            continue;
                        const StarFill::Density b2 = fill.density(static_cast<uint32_t>(nb), bin);
                        for (int k = 2; k < 4; ++k)
                        {
                            // this corner in the neighbour: the corner of it at the same place on the sky
                            double ra1, dec1, u1[3];
                            healpix::tileToSky(6, t, kCu[e[k]], kCv[e[k]], ra1, dec1);
                            healpix::unitVector(ra1, dec1, u1);
                            double best = 1e9, val = -1.0;
                            for (int c = 0; c < 4; ++c)
                            {
                                double ra2, dec2, u2[3];
                                healpix::tileToSky(6, static_cast<uint32_t>(nb), kCu[c], kCv[c], ra2, dec2);
                                healpix::unitVector(ra2, dec2, u2);
                                const double d = healpix::separationDeg(u1, u2);
                                if (d < best)
                                    best = d, val = b2.at(kCu[c], kCv[c]);
                            }
                            worst = std::max(worst, best < 1e-7 ? std::fabs(val - a.at(kCu[e[k]], kCv[e[k]])) : 1e30);
                        }
                        ++edges;
                    }
                }
            check("fill: continuous at tile borders", worst == 0.0, "%zu edges x 2 corners: largest difference of the density %g", edges, worst);
        }
    }
    if (haveTiles && haveFill)
    {
        const SkyField f = makeField(kFields[0][0], kFields[0][1], 10.0, 0.66, 0.44);
        std::vector<SkyStar> s;
        const StarFieldCounts n = starsInField(tiles, &fill, f, 18.0, 2026.0, s);
        float realMax = -99.0f, fillMin = 99.0f;
        for (const SkyStar &x : s)
            (x.flags & kSkyStarFill) ? fillMin = std::min(fillMin, x.g) : realMax = std::max(realMax, x.g);
        check("combined: no overlap", n.real > 0 && n.fill > 0 && realMax < 12.0f && fillMin >= 12.0f,
              "%zu real (faintest G %.3f) + %zu fill (brightest G %.3f)", n.real, realMax, n.fill, fillMin);
        std::vector<SkyStar> s2;
        const StarFieldCounts n2 = starsInField(tiles, &fill, f, 11.0, 2026.0, s2);
        check("combined: limit above tier", n2.fill == 0 && n2.real > 0 && n2.real < n.real, "%zu real, %zu fill to G 11", n2.real, n2.fill);
    }

    if (catPath.empty())
    {
        std::printf("(no DSO catalogue given: DSO checks skipped)\n");
    }
    else
    {
        DsoCatalog cat;
        const bool ok = cat.loadFile(catPath, &err);
        check("load dso catalogue", ok && cat.objects().size() > 3000, "%zu objects%s%s", cat.objects().size(), ok ? "" : ": ", ok ? "" : err.c_str());
        if (ok)
        {
            size_t counts[5] = {0, 0, 0, 0, 0};
            for (const DsoObject &o : cat.objects())
                counts[static_cast<int>(o.kind)] += 1;
            check("kinds", counts[0] == 155 && counts[1] == 2321 && counts[2] == 486 && counts[3] == 129 && counts[4] == 267,
                  "%zu gc, %zu gal, %zu oc, %zu pn, %zu neb", counts[0], counts[1], counts[2], counts[3], counts[4]);
            double worst = 0.0;
            std::string worstName;
            for (const char *name : {"M13", "NGC104", "M31", "M51", "M87", "M33", "M57", "M27"})
            {
                const DsoObject *o = cat.find(name);
                if (!o)
                {
                    check(name, false, "not found");
                    continue;
                }
                const double scale = 2.0 * o->radiusArcsec / 700.0;
                const double d = rasterMag(*o, scale, 701) - o->v;
                if (std::fabs(d) > std::fabs(worst))
                {
                    worst = d;
                    worstName = name;
                }
            }
            check("raster sums to V", std::fabs(worst) < 0.01, "8 objects at 700 px: worst %+.4f mag (%s)", worst, worstName.c_str());
            // the same flux at any plate scale, down to far below a pixel, on and off the pixel grid
            for (const char *name : {"M13", "M87", "M57", "M51"})
            {
                const DsoObject *o = cat.find(name);
                if (!o)
                    continue;
                double w = 0.0;
                std::string at;
                for (const double pxPerRadius : {30.0, 6.0, 1.5, 0.4, 0.05, 0.002})
                {
                    const double scale = o->radiusArcsec / pxPerRadius;
                    const double d = rasterMag(*o, scale, 2 * static_cast<int>(std::ceil(1.6 * pxPerRadius)) + 9, nullptr,
                                               0.31 * scale / 3600.0, 0.27 * scale / 3600.0) - o->v;
                    if (std::fabs(d) > std::fabs(w))
                    {
                        w = d;
                        at = std::to_string(pxPerRadius);
                    }
                }
                check((std::string("flux at any scale: ") + name).c_str(), std::fabs(w) < 0.01,
                      "radius 30 .. 0.002 px: worst %+.4f mag (at %s px)", w, at.c_str());
            }
            // a small object: the ring stamp against the pixel subdivision (DsoRaster::exact), total and pixels
            {
                double worstTot = 0.0, worstPix = 0.0, msStamp = 0.0, msExact = 0.0;
                std::string at;
                for (const char *name : {"M13", "M87", "M57", "M51", "M31"})
                {
                    const DsoObject *o = cat.find(name);
                    if (!o)
                        continue;
                    for (const double pxPerRadius : {4.0, 1.5, 0.4})
                    {
                        DsoRaster r;
                        r.arcsecPerPixel = o->radiusArcsec / pxPerRadius;
                        r.raDeg = o->raDeg + 0.31 * r.arcsecPerPixel / 3600.0;
                        r.decDeg = o->decDeg + 0.27 * r.arcsecPerPixel / 3600.0;
                        r.width = r.height = 2 * static_cast<int>(std::ceil(1.6 * pxPerRadius)) + 9;
                        std::vector<float> a(static_cast<size_t>(r.width) * r.height, 0.0f), b(a.size(), 0.0f);
                        double t0 = nowMs();
                        const DsoRasterResult ra = dsoRasterizeSmooth(*o, r, a.data());
                        msStamp += nowMs() - t0;
                        r.exact = true;
                        t0 = nowMs();
                        const DsoRasterResult rb = dsoRasterizeSmooth(*o, r, b.data());
                        msExact += nowMs() - t0;
                        if (!ra.stamp || rb.stamp)
                        {
                            worstTot = 1.0;
                            at = std::string(name) + ": the stamp path was not taken";
                            continue;
                        }
                        double peak = 0.0, dmax = 0.0;
                        for (size_t i = 0; i < a.size(); ++i)
                            peak = std::max(peak, static_cast<double>(b[i])), dmax = std::max(dmax, std::fabs(static_cast<double>(a[i]) - b[i]));
                        const double dt = std::fabs(ra.fluxAdded / rb.fluxAdded - 1.0);
                        if (dt > worstTot)
                            worstTot = dt, at = std::string(name) + " at " + std::to_string(pxPerRadius) + " px";
                        worstPix = std::max(worstPix, dmax / peak);
                    }
                }
                check("small objects: stamp = subdivision", worstTot < 0.003 && worstPix < 0.03,
                      "5 objects x radius 4 / 1.5 / 0.4 px: total within %.3f %% (%s), worst pixel %.2f %% of the peak; %.2f ms against %.1f ms",
                      100.0 * worstTot, at.c_str(), 100.0 * worstPix, msStamp, msExact);
            }
            // a window off the axis: the same pixels as the crop of the whole picture (boresightX / Y)
            if (const DsoObject *o = cat.find("M51"))
            {
                DsoRaster whole;
                whole.raDeg = o->raDeg + 1.1;
                whole.decDeg = o->decDeg - 0.9;
                whole.rollDeg = 23.0;
                whole.arcsecPerPixel = 6.0;
                whole.width = whole.height = 2001;
                std::vector<float> a(static_cast<size_t>(2001) * 2001, 0.0f);
                const DsoRasterResult ra = dsoRasterizeSmooth(*o, whole, a.data());
                const int n = 501, x0 = std::max(0, (ra.x0 + ra.x1) / 2 - n / 2), y0 = std::max(0, (ra.y0 + ra.y1) / 2 - n / 2);
                DsoRaster win = whole;
                win.width = win.height = n;
                win.boresightX = 0.5 * whole.width - x0;
                win.boresightY = 0.5 * whole.height - y0;
                std::vector<float> b(static_cast<size_t>(n) * n, 0.0f);
                const DsoRasterResult rb = dsoRasterizeSmooth(*o, win, b.data());
                double dmax = 0.0, peak = 0.0;
                for (int j = 0; j < n && y0 + j < 2001; ++j)
                    for (int i = 0; i < n && x0 + i < 2001; ++i)
                    {
                        const double va = a[static_cast<size_t>(y0 + j) * 2001 + x0 + i], vb = b[static_cast<size_t>(j) * n + i];
                        peak = std::max(peak, va);
                        dmax = std::max(dmax, std::fabs(va - vb));
                    }
                check("raster: window off the axis", rb.fluxAdded > 0.0 && peak > 0.0 && dmax <= 1e-6 * peak && std::fabs(rb.fluxAdded / ra.fluxAdded - 1.0) < 1e-6,
                      "M51 %.2f deg off the boresight, window at (%d, %d): worst pixel %.1e of the peak against the whole picture's crop, flux %.7f of it",
                      std::hypot(1.1 * std::cos(o->decDeg * 0.0174533), 0.9), x0, y0, dmax / std::max(peak, 1e-300), rb.fluxAdded / std::max(ra.fluxAdded, 1e-300));
            }
            // a large object: rows on the machine's cores give the picture one thread gives, bit for bit
            if (const DsoObject *o = cat.find("NGC0224"))
            {
                DsoRaster R;
                R.raDeg = o->raDeg, R.decDeg = o->decDeg, R.arcsecPerPixel = 5.76, R.width = R.height = 2048;
                std::vector<float> a(static_cast<size_t>(R.width) * R.height, 0.0f), b(a.size(), 0.0f);
                R.threads = 1;
                double t0 = nowMs();
                const DsoRasterResult ra = dsoRasterizeSmooth(*o, R, a.data());
                const double msOne = nowMs() - t0;
                R.threads = 0;
                t0 = nowMs();
                const DsoRasterResult rb = dsoRasterizeSmooth(*o, R, b.data());
                const double msAll = nowMs() - t0;
                check("raster: rows in parallel", ra.fluxAdded > 0.0 && a == b && ra.fluxAdded == rb.fluxAdded,
                      "M31 at 5.76 arcsec / px, 2048 px: identical picture and flux; %.0f ms on one thread, %.0f ms on the cores", msOne, msAll);
            }
            const DsoObject *m13 = cat.find("M13");
            if (m13)
            {
                const DsoStarList all = cat.resolveGlobular(*m13, 16.0);
                const DsoStarList cut = cat.resolveGlobular(*m13, 16.0, 13.0);
                const double sumAll = all.drawnFlux + all.skippedFlux + all.remainderFlux;
                const double sumCut = cut.drawnFlux + cut.skippedFlux + cut.remainderFlux;
                check("M13 resolved to V 16", all.stars.size() > 1000 && all.stars.size() < 3000 && std::fabs(sumAll / all.totalFlux - 1.0) < 1e-12,
                      "%zu stars (LF %.0f), stars %.1f %% of the light, stars + remainder - total = %.1e", all.stars.size(),
                      all.expectedCount, 100.0 * all.drawnFlux / all.totalFlux, sumAll / all.totalFlux - 1.0);
                bool faint = true;
                for (const DsoStar &s : cut.stars)
                    faint = faint && s.v >= 13.0;
                check("M13 not brighter than V 13", faint && cut.skippedCount > 0 && cut.stars.size() + cut.skippedCount == all.stars.size() &&
                                                         std::fabs(sumCut / cut.totalFlux - 1.0) < 1e-12 && cut.remainderFlux == all.remainderFlux,
                      "%zu drawn + %zu skipped (%.1f %% of the light), budget error %.1e", cut.stars.size(), cut.skippedCount,
                      100.0 * cut.skippedFlux / cut.totalFlux, sumCut / cut.totalFlux - 1.0);
                // the stars follow the King profile: half of them inside the profile's half-light radius
                const double rc = m13->rcArcmin * 60.0, rt = m13->rtArcmin * 60.0;
                double lo = 0.0, hi = rt;
                for (int i = 0; i < 60; ++i)
                    (dsoKingEnclosed(0.5 * (lo + hi), rc, rt) < 0.5 ? lo : hi) = 0.5 * (lo + hi);
                const double q = 1.0 - m13->ellipticity;
                size_t inside = 0;
                for (const DsoStar &s : all.stars)
                    inside += std::sqrt(s.northArcsec * s.northArcsec * q + s.eastArcsec * s.eastArcsec / q) < lo;
                const double fracIn = static_cast<double>(inside) / static_cast<double>(all.stars.size());
                check("M13 stars follow King", std::fabs(fracIn - 0.5) < 3.0 * 0.5 / std::sqrt(static_cast<double>(all.stars.size())),
                      "%.3f of the stars inside r_h = %.1f arcsec (catalogue %.1f)", fracIn, lo, m13->rhArcmin * 60.0);
            }
            const DsoObject *m45 = cat.find("M45");
            if (m45)
            {
                const DsoStarList all = dsoOpenClusterStars(*m45);
                const DsoStarList cut = dsoOpenClusterStars(*m45, 6.0);
                check("M45 stars", static_cast<int>(all.stars.size()) == m45->starCount && std::fabs(all.drawnFlux / all.totalFlux - 1.0) < 1e-12 &&
                                       std::fabs((cut.drawnFlux + cut.skippedFlux) / cut.totalFlux - 1.0) < 1e-12 && cut.skippedCount > 0 && !cut.stars.empty(),
                      "%zu stars sum to V %+.1e off; fainter than V 6: %zu drawn, %zu left to the catalogue (%.1f %% of the light)",
                      all.stars.size(), -2.5 * std::log10(all.drawnFlux / all.totalFlux), cut.stars.size(), cut.skippedCount,
                      100.0 * cut.skippedFlux / cut.totalFlux);
                double ra, dec;
                DsoStar s;
                s.eastArcsec = 3600.0;
                dsoStarToSky(*m45, s, ra, dec);
                const double want = m45->raDeg + std::atan(3600.0 / 206264.806247096) * 57.29577951308232 / std::cos(m45->decDeg * 0.017453292519943295);
                check("star offset -> sky", std::fabs(ra - want) < 2e-4 && dec < m45->decDeg, "1 deg east of M45: RA %.5f (flat %.5f), Dec %+.5f", ra, want, dec);
            }
            std::vector<int> hit;
            cat.inField(makeField(250.42, 36.46, 0.0, 0.66, 0.44), hit);
            bool hasM13 = false;
            for (const int i : hit)
                hasM13 = hasM13 || cat.objects()[static_cast<size_t>(i)].id == "NGC6205";
            check("lookup: M13 field", hasM13 && hit.size() < 10, "%zu objects touch a 0.66 x 0.44 deg field on M13", hit.size());
        }
    }
    std::printf("%s (%d failed)\n", g_fail ? "FAIL" : "PASS", g_fail);
    return g_fail ? 1 : 0;
}

int timings(const std::string &deep, const std::string &catPath)
{
    std::string err;
    StarTiles tiles;
    StarFill fill;
    if (!tiles.open(deep + "/star_tiles_g12.bin", &err) || !fill.open(deep + "/star_counts.bin", &err))
    {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 1;
    }
    const char *names[2] = {"galactic pole", "galactic plane l=80"};
    for (int k = 0; k < 2; ++k)
    {
        const SkyField f = makeField(kFields[k][0], kFields[k][1], 0.0, 0.66, 0.44);
        std::vector<SkyStar> s;
        double best12 = 1e30, best205 = 1e30;
        StarFieldCounts n12, n205;
        for (int rep = 0; rep < 5; ++rep)
        {
            s.clear();
            double t0 = nowMs();
            n12 = starsInField(tiles, &fill, f, 12.0, 2026.0, s);
            best12 = std::min(best12, nowMs() - t0);
            s.clear();
            t0 = nowMs();
            n205 = starsInField(tiles, &fill, f, 20.5, 2026.0, s);
            best205 = std::min(best205, nowMs() - t0);
        }
        StarQueryStats st;
        s.clear();
        fill.field(f, 12.0, 20.5, s, &st);
        std::printf("0.66 x 0.44 deg, %-20s to G 12: %6zu stars %8.3f ms | to G 20.5: %6zu real + %7zu fill %8.3f ms (%u tiles, %llu fill stars hashed)\n",
                    names[k], n12.real, best12, n205.real, n205.fill, best205, st.tiles, static_cast<unsigned long long>(st.records));
        const SkyField rubin = makeField(kFields[k][0], kFields[k][1], 0.0, 3.5, 3.5);
        double best = 1e30;
        StarQueryStats rs;
        size_t n = 0;
        for (int rep = 0; rep < 5; ++rep)
        {
            s.clear();
            const double t0 = nowMs();
            n = tiles.field(rubin, 12.0, 2026.0, s, &rs);
            best = std::min(best, nowMs() - t0);
        }
        std::printf("3.5 x 3.5 deg (Rubin), %-14s to G 12: %6zu stars %8.3f ms (%u tiles, %llu records read)\n", names[k], n, best,
                    rs.tiles, static_cast<unsigned long long>(rs.records));
    }
    if (!catPath.empty())
    {
        DsoCatalog cat;
        double t0 = nowMs();
        if (!cat.loadFile(catPath, &err))
        {
            std::fprintf(stderr, "%s\n", err.c_str());
            return 1;
        }
        std::printf("dso catalogue load: %zu objects %.1f ms\n", cat.objects().size(), nowMs() - t0);
        std::vector<int> hit;
        t0 = nowMs();
        for (int rep = 0; rep < 1000; ++rep)
        {
            hit.clear();
            cat.inField(makeField(187.7, 12.4, 0.0, 3.5, 3.5), hit);
        }
        std::printf("dso lookup, 3.5 deg field in Virgo: %zu objects, %.4f ms per lookup\n", hit.size(), (nowMs() - t0) / 1000.0);
        const DsoObject *m13 = cat.find("M13");
        if (m13)
        {
            double best = 1e30;
            size_t n = 0;
            for (int rep = 0; rep < 5; ++rep)
            {
                t0 = nowMs();
                n = cat.resolveGlobular(*m13, 16.0).stars.size();
                best = std::min(best, nowMs() - t0);
            }
            std::printf("M13 resolve to V 16: %zu stars %.3f ms", n, best);
            t0 = nowMs();
            n = cat.resolveGlobular(*m13, 22.0).stars.size();
            std::printf(" | to V 22: %zu stars %.2f ms\n", n, nowMs() - t0);
            std::vector<float> img(1024 * 1024, 0.0f);
            DsoRaster r;
            r.raDeg = m13->raDeg;
            r.decDeg = m13->decDeg;
            r.arcsecPerPixel = 2.0;
            r.width = r.height = 1024;
            t0 = nowMs();
            dsoRasterizeSmooth(*m13, r, img.data());
            std::printf("M13 smooth raster, 1024 x 1024 at 2 arcsec/px: %.1f ms\n", nowMs() - t0);
        }
    }
    return 0;
}

int usage()
{
    std::fprintf(stderr, "SkyTool selftest|time <deep-dir> [dso_catalog.json] | mix1 | cone | fill | field | dso-render | dso-stars | dso-list\n"
                         "(arguments: the comment at the top of tools/sky_tool/main.cpp)\n");
    return 2;
}
} // namespace

int main(int argc, char **argv)
{
    if (argc < 2)
        return usage();
    const std::string cmd = argv[1];
    auto num = [&](int i) { return std::atof(argv[i]); };
    std::string err;
    if (cmd == "mix1")
    {
        std::printf("%016llX\n", static_cast<unsigned long long>(StarFill::mix(1)));
        return 0;
    }
    if (cmd == "selftest" && argc >= 3)
        return selftest(argv[2], argc > 3 ? argv[3] : "");
    if (cmd == "time" && argc >= 3)
        return timings(argv[2], argc > 3 ? argv[3] : "");
    if (cmd == "cone" && argc == 9)
    {
        StarTiles t;
        if (!t.open(argv[2], &err))
            return std::fprintf(stderr, "%s\n", err.c_str()), 1;
        std::vector<SkyStar> s;
        StarQueryStats st;
        t.cone(num(3), num(4), num(5), num(6), num(7), s, &st);
        std::printf("%zu stars, %u tiles, %llu records read\n", s.size(), st.tiles, static_cast<unsigned long long>(st.records));
        return writeStars(argv[8], s) ? 0 : 1;
    }
    if (cmd == "fill" && argc == 9)
    {
        StarFill f;
        if (!f.open(argv[2], &err))
            return std::fprintf(stderr, "%s\n", err.c_str()), 1;
        std::vector<SkyStar> s;
        f.cone(num(3), num(4), num(5), num(6), num(7), s);
        std::printf("%zu fill stars\n", s.size());
        return writeStars(argv[8], s) ? 0 : 1;
    }
    if (cmd == "field" && argc == 12)
    {
        StarTiles t;
        StarFill f;
        if (!t.open(argv[2], &err) || (std::strcmp(argv[3], "-") != 0 && !f.open(argv[3], &err)))
            return std::fprintf(stderr, "%s\n", err.c_str()), 1;
        std::vector<SkyStar> s;
        const StarFieldCounts n = starsInField(t, f.isOpen() ? &f : nullptr, makeField(num(4), num(5), num(6), num(7), num(8)), num(9), num(10), s);
        std::printf("%zu real + %zu fill stars\n", n.real, n.fill);
        return writeStars(argv[11], s) ? 0 : 1;
    }
    if (cmd == "dso-render" && argc >= 7)
    {
        DsoCatalog cat;
        if (!cat.loadFile(argv[2], &err))
            return std::fprintf(stderr, "%s\n", err.c_str()), 1;
        const DsoObject *o = cat.find(argv[3]);
        if (!o)
            return std::fprintf(stderr, "%s: not in the catalogue\n", argv[3]), 1;
        const int n = std::atoi(argv[5]);
        if (n <= 0 || n > 16384)
            return usage();
        const DsoBand band = argc > 7 && argv[7][0] == 'B' ? DsoBand::B : DsoBand::V;
        std::vector<float> img(static_cast<size_t>(n) * n, 0.0f);
        DsoRaster r;
        r.raDeg = o->raDeg;
        r.decDeg = o->decDeg;
        r.arcsecPerPixel = num(4);
        r.width = r.height = n;
        r.exact = argc > 8 && std::strcmp(argv[8], "exact") == 0; // the pixel subdivision for a small object too
        const double t0 = nowMs();
        const DsoRasterResult res = dsoRasterizeSmooth(*o, r, img.data(), band);
        std::printf("%s: %d px at %.4f arcsec/px, mag %.5f (catalogue %.3f), %.2f ms%s\n", o->id.c_str(), n, r.arcsecPerPixel,
                    res.fluxAdded > 0.0 ? -2.5 * std::log10(res.fluxAdded) : 99.0, dsoBandMag(*o, band), nowMs() - t0,
                    res.stamp ? " (ring stamp)" : res.point ? " (point)" : "");
        FILE *f = std::fopen(argv[6], "wb");
        if (!f)
            return 1;
        std::fwrite(img.data(), sizeof(float), img.size(), f);
        std::fclose(f);
        return 0;
    }
    if (cmd == "dso-stars" && argc == 8)
    {
        DsoCatalog cat;
        if (!cat.loadFile(argv[2], &err))
            return std::fprintf(stderr, "%s\n", err.c_str()), 1;
        const DsoObject *o = cat.find(argv[3]);
        if (!o)
            return std::fprintf(stderr, "%s: not in the catalogue\n", argv[3]), 1;
        const double cut = std::strcmp(argv[5], "-") == 0 ? -1e300 : num(5);
        DsoStarList l;
        if (o->kind == DsoKind::Globular)
            l = cat.resolveGlobular(*o, num(4), cut, static_cast<uint32_t>(std::atoll(argv[6])));
        else if (o->kind == DsoKind::OpenCluster)
            l = dsoOpenClusterStars(*o, cut);
        else
            return std::fprintf(stderr, "%s has no stars\n", argv[3]), 1;
        FILE *f = std::fopen(argv[7], "w");
        if (!f)
            return 1;
        std::fprintf(f, "# total %.17g drawn %.17g skipped %.17g remainder %.17g skippedCount %zu expectedCount %.17g expectedRemainderFraction %.17g\n",
                     l.totalFlux, l.drawnFlux, l.skippedFlux, l.remainderFlux, l.skippedCount, l.expectedCount, l.expectedRemainderFraction);
        for (const DsoStar &s : l.stars)
            std::fprintf(f, "%.17g %.17g %.17g\n", s.eastArcsec, s.northArcsec, s.v);
        std::fclose(f);
        std::printf("%s: %zu stars, %zu skipped, remainder %.2f %%\n", o->id.c_str(), l.stars.size(), l.skippedCount,
                    100.0 * l.remainderFlux / l.totalFlux);
        return 0;
    }
    if (cmd == "dso-list" && argc == 8)
    {
        DsoCatalog cat;
        if (!cat.loadFile(argv[2], &err))
            return std::fprintf(stderr, "%s\n", err.c_str()), 1;
        std::vector<int> hit;
        cat.inField(makeField(num(3), num(4), num(5), num(6), num(7)), hit);
        static const char *kinds[5] = {"gc", "gal", "oc", "pn", "neb"};
        for (const int i : hit)
        {
            const DsoObject &o = cat.objects()[static_cast<size_t>(i)];
            std::printf("%-12s %-4s ra %10.5f dec %+10.5f V %6.2f radius %8.1f arcsec\n", o.id.c_str(), kinds[static_cast<int>(o.kind)],
                        o.raDeg, o.decDeg, o.v, o.radiusArcsec);
        }
        return 0;
    }
    return usage();
}
