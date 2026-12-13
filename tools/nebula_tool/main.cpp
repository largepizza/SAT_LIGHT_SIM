// NebulaTool - photo mode's nebula layer loader (src/photo/NebulaLayers.cpp) without the app.
//
//   NebulaTool list <folder>
//   NebulaTool render-one <folder> <id> <line> <ra> <dec> <roll> <arcsecPerPx> <w> <h> <out.f32>
//       one layer, one line, as the reference reader's render_one(): two float32 planes, w x h each, row 0 at the
//       top: Rayleighs (NaN where the layer has no data) and coverage.
//   NebulaTool composite <folder> <ra> <dec> <roll> <arcsecPerPx> <w> <h> <out.f32> [feather=0.05] [background=1] [underlay=1]
//       every layer on the field over the all-sky H-alpha underlay, backgrounds subtracted (the border surface where
//       the underlay is drawn), edges feathered, the finer over the coarser: three float32 planes (H-alpha, [OIII],
//       [SII]) in Rayleighs, w x h each. No solid-angle term.
//   NebulaTool time <folder> <ra> <dec> <roll> <arcsecPerPx> <w> <h> [underlay=1]
//       decode and resample timings of a composite, cold and warm.
//
// <folder> is assets/dso/nebulae. tools/photo/check_nebula_loader.py compares the dumps with
// tools/photo/nebula_layers.py.

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include "stb_image.h"

#include "../../src/photo/NebulaLayers.h"

#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace photo;

namespace
{
bool writeFloats(const char *path, const std::vector<float> &v)
{
    FILE *f = std::fopen(path, "wb");
    if (!f) return false;
    const bool ok = std::fwrite(v.data(), sizeof(float), v.size(), f) == v.size();
    std::fclose(f);
    return ok;
}
double nowMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "NebulaTool list | render-one | composite | time  (see tools/nebula_tool/main.cpp)\n");
        return 2;
    }
    const std::string cmd = argv[1];
    NebulaLayers lib;
    std::string err;
    if (!lib.open(argv[2], &err))
    {
        std::fprintf(stderr, "NebulaTool: %s\n", err.c_str());
        return 1;
    }
    if (cmd == "list")
    {
        for (const NebulaLayerInfo &L : lib.layers())
        {
            if (L.underlay) std::printf("(underlay) ");
            std::printf("%-14s ra %8.3f dec %7.3f %4d x %4d at %6.3f\"  lines", L.id.c_str(), L.raDeg, L.decDeg, L.width, L.height, L.scaleArcsec);
            for (int l = 0; l < kNebulaLines; ++l)
                if (L.line[l].present) std::printf(" %s(bg %.1f R, peak %.0f R%s)", nebulaLineKey(l), L.line[l].backgroundR, L.line[l].peakR, L.line[l].clips ? ", clips" : "");
            std::printf("\n");
        }
        return 0;
    }
    if (cmd == "render-one" && argc >= 12)
    {
        const int layer = lib.find(argv[3]), line = nebulaLineIndex(argv[4]);
        const int w = std::atoi(argv[9]), h = std::atoi(argv[10]);
        const NebulaView view = NebulaView::fromRaDecRoll(std::atof(argv[5]), std::atof(argv[6]), std::atof(argv[7]), std::atof(argv[8]), w, h);
        NebulaRender r;
        if (layer < 0 || line < 0 || !lib.renderLayer(layer, line, view, 0, 0, w, h, r, -1.0, &err))
        {
            std::fprintf(stderr, "NebulaTool: %s\n", err.empty() ? "no such layer / line" : err.c_str());
            return 1;
        }
        std::vector<float> out((size_t)2 * w * h, 0.0f);
        std::fill(out.begin(), out.begin() + (ptrdiff_t)((size_t)w * h), std::numeric_limits<float>::quiet_NaN());
        for (int y = 0; y < r.h; ++y)
            for (int x = 0; x < r.w; ++x)
            {
                const size_t s = (size_t)y * r.w + x, d = (size_t)(r.y0 + y) * w + (r.x0 + x);
                if (r.cover[s] <= 0.0f) continue;
                out[d] = r.value[s];
                out[(size_t)w * h + d] = r.cover[s];
            }
        std::printf("bin %d samples %d box %d %d %d %d\n", r.bin, r.samples, r.x0, r.y0, r.w, r.h);
        return writeFloats(argv[11], out) ? 0 : 1;
    }
    if ((cmd == "composite" && argc >= 10) || (cmd == "time" && argc >= 9))
    {
        const int w = std::atoi(argv[7]), h = std::atoi(argv[8]);
        const NebulaView view = NebulaView::fromRaDecRoll(std::atof(argv[3]), std::atof(argv[4]), std::atof(argv[5]), std::atof(argv[6]), w, h);
        NebulaLayers::CompositeParams p;
        p.x0 = 0, p.y0 = 0, p.x1 = w, p.y1 = h;
        p.bands = 3;
        for (int l = 0; l < kNebulaLines; ++l) p.k[l][l] = 1.0;
        p.pixelSolidAngle = false;
        if (cmd == "composite" && argc >= 11) p.featherFraction = std::atof(argv[10]);
        if (cmd == "composite" && argc >= 12) p.subtractBackground = std::atoi(argv[11]) != 0;
        const double radius = std::atan(0.5 * std::hypot((double)w, (double)h) / view.focalPx);
        p.use = lib.covering(view.fwd, radius);
        const bool underlay = cmd == "composite" ? (argc < 13 || std::atoi(argv[12]) != 0) : (argc < 10 || std::atoi(argv[9]) != 0);
        if (underlay)
            for (const int f : lib.underlayCovering(view.fwd, radius)) p.use.push_back(f);
        NebulaLayers::Composite c;
        const double t0 = nowMs();
        if (!lib.composite(view, p, c, &err))
        {
            std::fprintf(stderr, "NebulaTool: %s\n", err.c_str());
            return 1;
        }
        const double t1 = nowMs();
        if (cmd == "time")
        {
            NebulaLayers::Composite c2;
            lib.composite(view, p, c2, &err);
            const double t2 = nowMs();
            std::printf("layers %zu, box %d x %d: cold %.1f ms (decode %.1f ms for %d files, resample %.1f ms), warm %.1f ms, cache %.1f MB\n",
                        c.layers.size(), c.w, c.h, t1 - t0, c.decodeMs, c.decodes, c.resampleMs, t2 - t1, lib.cacheBytes() / 1048576.0);
            return 0;
        }
        std::vector<float> out((size_t)3 * w * h, 0.0f);
        for (int b = 0; b < 3; ++b)
            for (int y = 0; y < c.h; ++y)
                std::memcpy(out.data() + ((size_t)b * h + (c.y0 + y)) * w + c.x0, c.planes.data() + ((size_t)b * c.h + y) * c.w, (size_t)c.w * sizeof(float));
        for (const NebulaLayers::CompositeLayer &cl : c.layers)
            std::printf("%s box %d %d %d %d bin %d samples %d sum %.6g %.6g %.6g\n", lib.layers()[(size_t)cl.layer].id.c_str(), cl.x0, cl.y0, cl.x1, cl.y1,
                        cl.bin, cl.samples, cl.electrons[0], cl.electrons[1], cl.electrons[2]);
        return writeFloats(argv[9], out) ? 0 : 1;
    }
    std::fprintf(stderr, "NebulaTool: unknown command or too few arguments\n");
    return 2;
}
