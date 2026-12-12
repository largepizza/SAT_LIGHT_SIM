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
        // exactly Gaia's count: a cone that swallows one tile returns count[tile][bin] stars of it
        const uint32_t tile = healpix::skyToTile(6, ra, dec);
        double tra, tdec;
        healpix::tileToSky(6, tile, 0.5, 0.5, tra, tdec);
        std::vector<SkyStar> whole;
        fill.cone(tra, tdec, 1.0, 14.0, 15.0, whole);
        size_t got = 0;
        for (const SkyStar &s : whole)
            got += s.tile == static_cast<int32_t>(tile);
        const size_t wantN = fill.count(tile, 12) + fill.count(tile, 13);
        check("fill: count per tile", got == wantN, "tile %u, G 14-15: %zu stars, table %zu", tile, got, wantN);
        const SkyStar one = fill.star(tile, 12, 7);
        bool found = false;
        for (const SkyStar &s : whole)
            found = found || (s.tile == one.tile && s.index == one.index && s.raDeg == one.raDeg && s.g == one.g && s.v == one.v);
        check("fill: star(tile, bin, i)", found, "star (%d, 12, 7) at %.6f %+.6f G %.3f", one.tile, one.raDeg, one.decDeg, one.g);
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
        const double t0 = nowMs();
        const DsoRasterResult res = dsoRasterizeSmooth(*o, r, img.data(), band);
        std::printf("%s: %d px at %.4f arcsec/px, mag %.4f (catalogue %.3f), %.1f ms\n", o->id.c_str(), n, r.arcsecPerPixel,
                    res.fluxAdded > 0.0 ? -2.5 * std::log10(res.fluxAdded) : 99.0, dsoBandMag(*o, band), nowMs() - t0);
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
