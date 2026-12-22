// Photo mode, the nebula emission layers in an exposure (docs/subsystems/photo-mode.md, "Nebula layers in
// exposures"): the 28 calibrated layers of assets/dso/nebulae (H-alpha, [OIII], [SII] in Rayleighs) as smooth light.
//
//   - photo::NebulaLayers (src/photo/NebulaLayers.cpp) reads the manifest, decodes a line when a field first needs
//     it and resamples it onto the target's own grid;
//   - photo::Instrument::lineElectronsPerPxSec turns each line's Rayleighs into electrons per pixel per second in
//     each band (collecting area, throughput, QE and the band's response AT the line: no magnitudes);
//   - the result is an image layer (PhotoState::layerCreate / layerAdd): one raster x the exposure when the field
//     does not move on the sensor, shifted stamps of a raster with a margin when it does;
//   - `sensor set nebulae=0|1`, `sensor nebula`, `sensor use / set filter=`.
//
// Nothing here runs at start-up: the manifest is read by the first exposure with nebulae on, a PNG by the first
// exposure whose field holds its layer. No PSF is applied (smooth light has none yet: the layers are 10 arcsec
// sharp at best, coarser than every preset's star images but the sct8's and the research telescopes').

#include "SatelliteSimPhoto.h"

#include "photo/NebulaLayers.h"

using namespace satphoto;

namespace
{
double nowMsNeb()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
photo::NebulaView viewOf(const Basis &B, double focalPx, double cx, double cy)
{
    photo::NebulaView v;
    for (int i = 0; i < 3; ++i) v.right[i] = B.x[i], v.up[i] = B.y[i], v.fwd[i] = B.z[i];
    v.focalPx = focalPx;
    v.centreX = cx;
    v.centreY = cy;
    return v;
}
} // namespace

struct SatelliteSim::PhotoState::Nebula
{
    // ── The files ──
    bool tried = false;
    photo::NebulaLayers lib;
    std::string dir, note;
    double loadMs = 0.0;

    // ── The exposure ──
    uint64_t serial = 0;
    bool built = false;
    int batches = 0;
    bool fieldStatic = true;
    std::vector<int> hit;            // the layers the field touches at its start, middle or end, then the underlay's faces
    int underlayFaces = 0;           // ... how many of them are faces (0: the underlay is off, absent or has no response)
    double underlayGain = 0.0;       // the transmission the first raster gave the underlay (at the field's centre)
    double k[photo::kNebulaLines][3] = {}; // electrons / px / s per Rayleigh: [line][band]
    bool anyResponse = false;
    // The raster in use: its box in target pixels when it was made (it may reach outside the target: the margin of
    // a moving field) and the GPU layers that hold it (tiles no larger than the target).
    struct Tile
    {
        int id = -1, ox = 0, oy = 0, w = 0, h = 0; // its place in the box
    };
    std::vector<Tile> tiles;
    bool kept = false; // a video's exposure: the last one's raster again (PhotoState::videoRun)
    int bx = 0, by = 0, bw = 0, bh = 0;
    bool haveRaster = false;
    Basis anchor{};                  // a moving field: the axes the raster was made through
    glm::dvec3 refDir{0.0, 0.0, 1.0}; // ... and the sky direction at the target's centre then
    int margin = 0;
    uint32_t rasters = 0, stamps = 0, layersFailed = 0;
    double rasterMs = 0.0, decodeMs = 0.0, resampleMs = 0.0, firstRasterMs = 0.0;
    int decodes = 0;
    double rateTotal[3] = {0, 0, 0}; // electrons per second the first raster holds inside the target, per band
    struct Used
    {
        int layer = -1;
        double electrons[3] = {0, 0, 0}; // per second, on its own (before a finer layer covered part of it)
        double transmission = 1.0;
        int bin = 1, samples = 1;
        bool inTarget = false;
        double ms = 0.0; // the first raster's renders of it
        int px = 0;      // ... over this many pixels per line
    };
    std::vector<Used> used;
    std::string error;
    uint32_t gen = 0;                  // PhotoState::layersGen when it was made
    glm::dvec3 keepDir{0.0, 0.0, 1.0}; // the sky at the target's centre when `hit` was listed

    void load(SatelliteSim &sim);
    void releaseTiles(PhotoState &P);
    bool raster(SatelliteSim &sim, PhotoState &P, const Basis &B, const ObsFrame &obs, double kExt, int marginPx);
    bool rasterSplit(PhotoState &P, const Basis &B, const photo::NebulaLayers::CompositeParams &cp, int s, double r0);
    int nodeScale = 1;     // the last raster's node spacing for the underlay (1 = at full resolution)
    double nodeMs = 0.0;   // ... the time its nodes took
    double looseProbe = -1.0; // the underlay's brightest node x 2 x the exposure over a pixel's noise (-1: not probed)
};

// A face pixel of the underlay is cut into at least 12 node spacings (s <= a twelfth of its 4.6 arcmin). The faces
// are bilinear between face pixels, with a kink at each face pixel's centre that the nodes' own blend rounds off by
// up to a quarter of the slope's jump x s: at a quarter of a face pixel the lambda Orionis ring's worst pixel was off
// by 1.07 % of the brightest (sensor_nebula_gate, limit 0.5 %).
constexpr double kUnderlayNodeFrac = 1.0 / 12.0;
// ... or, where the underlay is under kUnderlayLooseSigma of a pixel's noise everywhere, nodes 4 px apart whatever
// the scale.
constexpr int kUnderlayLooseNodePx = 4;
constexpr double kUnderlayLooseSigma = 0.2;

void SatelliteSim::PhotoState::Nebula::load(SatelliteSim &sim)
{
    if (tried) return;
    tried = true;
    const double t0 = nowMsNeb();
    dir = (std::filesystem::path(sim.exeDir_) / "assets" / "dso" / "nebulae").string();
    std::string err;
    note.clear();
    if (!lib.open(dir, &err)) note = "nebula layers: " + err + " (no emission nebulae in exposures)";
    loadMs = nowMsNeb() - t0;
    Log::line("photo: nebula manifest read in " + std::to_string(loadMs) + " ms, " + std::to_string(lib.layers().size()) + " layers" +
              (note.empty() ? "" : " (" + note + ")"));
}

// raster(), the underlay at nodes s target pixels apart (see there). The box is cp's rectangle; tiles hold one scaled
// layer (the nodes, the whole box) and the layers' residual at full resolution, cut no larger than the target.
bool SatelliteSim::PhotoState::Nebula::rasterSplit(PhotoState &P, const Basis &B, const photo::NebulaLayers::CompositeParams &cp, int s, double r0)
{
    const int nb = P.bands();
    const int W = (int)P.tw, H = (int)P.th;
    const int bw0 = cp.x1 - cp.x0, bh0 = cp.y1 - cp.y0;
    const int nx = (bw0 - 1) / s + 2, ny = (bh0 - 1) / s + 2;
    const double f = P.focalPx(), cx = P.centreX(), cy = P.centreY();
    const photo::NebulaView full = viewOf(B, f, cx, cy);
    // The nodes: node (i, j) is target pixel (x0 + i s, y0 + j s), a coarse view whose pixel centres land there.
    const photo::NebulaView coarse = viewOf(B, f / s, 0.5 + (cx - cp.x0 - 0.5) / s, 0.5 + (cy - cp.y0 - 0.5) / s);
    photo::NebulaLayers::CompositeParams cu = cp;
    cu.use.clear();
    cu.gain.clear();
    for (size_t i = 0; i < cp.use.size(); ++i)
        if (lib.layers()[(size_t)cp.use[i]].underlay) cu.use.push_back(cp.use[i]), cu.gain.push_back(cp.gain[i]);
    cu.x0 = 0, cu.y0 = 0, cu.x1 = nx, cu.y1 = ny;
    photo::NebulaLayers::Composite cn;
    std::string err;
    const double n0 = nowMsNeb();
    if (!lib.composite(coarse, cu, cn, &err)) error = err;
    std::vector<float> nodes((size_t)nb * nx * ny, 0.0f);
    for (int b = 0; b < nb && cn.w > 0; ++b)
        for (int y = 0; y < cn.h; ++y)
            std::memcpy(nodes.data() + ((size_t)b * ny + (size_t)(cn.y0 + y)) * nx + cn.x0, cn.planes.data() + ((size_t)b * cn.h + y) * cn.w,
                        (size_t)cn.w * sizeof(float));
    nodeMs = nowMsNeb() - n0;
    nodeScale = s;
    // The layers' own boxes (each cut to the rectangle).
    int fx0 = cp.x1, fy0 = cp.y1, fx1 = cp.x0, fy1 = cp.y0;
    for (size_t i = 0; i < cp.use.size(); ++i)
    {
        if (lib.layers()[(size_t)cp.use[i]].underlay || !(cp.gain[i] > 0.0)) continue;
        int a0 = cp.x0, b0 = cp.y0, a1 = cp.x1, b1 = cp.y1;
        lib.box(cp.use[i], full, a0, b0, a1, b1);
        if (a1 <= a0 || b1 <= b0) continue;
        fx0 = std::min(fx0, a0), fy0 = std::min(fy0, b0), fx1 = std::max(fx1, a1), fy1 = std::max(fy1, b1);
    }
    photo::NebulaLayers::Composite cf;
    if (fx1 > fx0 && fy1 > fy0)
    {
        photo::NebulaLayers::CompositeParams cl = cp;
        cl.x0 = fx0, cl.y0 = fy0, cl.x1 = fx1, cl.y1 = fy1;
        if (!lib.composite(full, cl, cf, &err) && error.empty()) error = err;
        // Less the nodes' blend there (the GPU's weights), so nodes + residual = the full composite.
        for (int b = 0; b < nb && cf.w > 0; ++b)
            for (int y = 0; y < cf.h; ++y)
            {
                const int ty = cf.y0 + y - cp.y0, j = ty / s;
                const float fy = (float)(ty - j * s) / (float)s;
                const float *r0n = nodes.data() + ((size_t)b * ny + (size_t)std::min(j, ny - 1)) * nx;
                const float *r1n = nodes.data() + ((size_t)b * ny + (size_t)std::min(j + 1, ny - 1)) * nx;
                float *dst = cf.planes.data() + ((size_t)b * cf.h + y) * cf.w;
                for (int x = 0; x < cf.w; ++x)
                {
                    const int tx = cf.x0 + x - cp.x0, i = tx / s, i0 = std::min(i, nx - 1), i1 = std::min(i + 1, nx - 1);
                    const float fx = (float)(tx - i * s) / (float)s;
                    const float a = r0n[i0] + (r0n[i1] - r0n[i0]) * fx, c = r1n[i0] + (r1n[i1] - r1n[i0]) * fx;
                    dst[x] -= a + (c - a) * fy;
                }
            }
    }
    decodeMs += cn.decodeMs + cf.decodeMs;
    resampleMs += cn.resampleMs + cf.resampleMs;
    decodes += cn.decodes + cf.decodes;
    if (rasters++ == 0)
    {
        used.clear();
        auto addUsed = [&](const photo::NebulaLayers::Composite &c, const photo::NebulaLayers::CompositeParams &q, bool faces, double scale) {
            for (const auto &l : c.layers)
            {
                if (lib.layers()[(size_t)l.layer].underlay != faces) continue;
                Used u;
                u.layer = l.layer;
                for (int b = 0; b < 3; ++b) u.electrons[b] = l.electrons[b] * scale;
                for (size_t i = 0; i < q.use.size(); ++i)
                    if (q.use[i] == l.layer) u.transmission = q.gain[i];
                u.bin = l.bin, u.samples = l.samples;
                u.ms = l.ms, u.px = l.px;
                // The box in target pixels (the nodes' box scaled back).
                const int x0 = faces ? cp.x0 + l.x0 * s : l.x0, y0 = faces ? cp.y0 + l.y0 * s : l.y0;
                const int x1 = faces ? cp.x0 + l.x1 * s : l.x1, y1 = faces ? cp.y0 + l.y1 * s : l.y1;
                u.inTarget = x1 > std::max(x0, 0) && y1 > std::max(y0, 0) && x0 < W && y0 < H;
                used.push_back(u);
            }
        };
        addUsed(cn, cu, true, (double)s * s); // a node stands for s x s target pixels
        addUsed(cf, cp, false, 1.0);
        // What the raster holds inside the target itself: the nodes' blend there plus the residual there.
        double in[3] = {0, 0, 0};
        layerScaledSum(nodes.data(), nx, ny, -cp.x0, -cp.y0, W, H, s, nb, in);
        for (int b = 0; b < nb; ++b)
        {
            double sum = in[b];
            for (int y = std::max(cf.y0, 0); y < std::min(cf.y0 + cf.h, H) && cf.w > 0; ++y)
            {
                const float *row = cf.planes.data() + ((size_t)b * cf.h + (size_t)(y - cf.y0)) * cf.w;
                for (int x = std::max(cf.x0, 0); x < std::min(cf.x0 + cf.w, W); ++x) sum += row[x - cf.x0];
            }
            rateTotal[b] = sum;
        }
    }
    bx = cp.x0, by = cp.y0, bw = bw0, bh = bh0;
    // The nodes: one scaled layer over the whole box.
    {
        Tile t;
        t.ox = 0, t.oy = 0, t.w = bw0, t.h = bh0;
        t.id = P.layerCreateScaled(nodes.data(), nx, ny, 0, 0, bw0, bh0, s);
        if (t.id < 0) ++layersFailed;
        else tiles.push_back(t);
    }
    // The residual: tiles no larger than the target, placed relative to the box.
    std::vector<float> tile;
    for (int oy = 0; oy < cf.h; oy += H)
        for (int ox = 0; ox < cf.w; ox += W)
        {
            Tile t;
            t.ox = cf.x0 - cp.x0 + ox, t.oy = cf.y0 - cp.y0 + oy, t.w = std::min(W, cf.w - ox), t.h = std::min(H, cf.h - oy);
            tile.resize((size_t)nb * t.w * t.h);
            for (int b = 0; b < nb; ++b)
                for (int y = 0; y < t.h; ++y)
                    std::memcpy(tile.data() + ((size_t)b * t.h + y) * t.w, cf.planes.data() + ((size_t)b * cf.h + (size_t)(oy + y)) * cf.w + ox,
                                (size_t)t.w * sizeof(float));
            t.id = P.layerCreate(tile.data(), 0, 0, t.w, t.h);
            if (t.id < 0) ++layersFailed;
            else tiles.push_back(t);
        }
    haveRaster = !tiles.empty();
    rasterMs += nowMsNeb() - r0;
    return haveRaster;
}

void SatelliteSim::PhotoState::Nebula::releaseTiles(PhotoState &P)
{
    for (const Tile &t : tiles)
        if (t.id >= 0) P.layerRelease(t.id);
    tiles.clear();
    haveRaster = false;
}

// The layers of the field through axes B as electrons per second, over the target grown by marginPx, uploaded as
// image layers (tiles no larger than the target). False: nothing to add.
bool SatelliteSim::PhotoState::Nebula::raster(SatelliteSim &sim, PhotoState &P, const Basis &B, const ObsFrame &obs, double kExt, int marginPx)
{
    (void)sim;
    const double r0 = nowMsNeb();
    releaseTiles(P);
    const int nb = P.bands();
    const int W = (int)P.tw, H = (int)P.th;
    photo::NebulaLayers::CompositeParams cp;
    cp.x0 = -marginPx, cp.y0 = -marginPx, cp.x1 = W + marginPx, cp.y1 = H + marginPx;
    cp.bands = nb;
    for (int l = 0; l < photo::kNebulaLines; ++l)
        for (int b = 0; b < 3; ++b) cp.k[l][b] = k[l][b];
    cp.featherFraction = P.nebulaFeather;
    // Extinction at each layer's centre, frozen for this raster; a layer under the horizon is left out. The
    // underlay has no centre of its own: the field's (one value for the frame, as a layer has one for its field).
    const double sinLimb = -std::sqrt(std::max(0.0, 1.0 - std::pow(satphot::kEarthRadiusM / std::max(P.obsR, satphot::kEarthRadiusM), 2.0)));
    for (const int li : hit)
    {
        const photo::NebulaLayerInfo &L = lib.layers()[(size_t)li];
        const glm::dvec3 d = L.underlay ? glm::normalize(B.z) : glm::dvec3(L.centre[0], L.centre[1], L.centre[2]);
        double g = 0.0;
        if (glm::dot(d, obs.ez) >= sinLimb) g = std::pow(10.0, -0.4 * atmExtinctionMag(obs.obsEci, d, 0.0, kExt));
        cp.use.push_back(li);
        cp.gain.push_back(g);
        if (L.underlay && rasters == 0) underlayGain = g;
    }
    // The underlay at nodes: its faces are 4.6 arcmin a pixel, so where a target pixel is far finer the faces are
    // sampled at nodes `s` target pixels apart (a twelfth of a face pixel at most) and the image-add pass blends them
    // bilinearly (layerCreateScaled); the layers are composited at full resolution over their own boxes only, as the
    // full composite there less the nodes' blend, so the sum is the full composite exactly inside them.
    int s = 1;
    if (P.nebulaUnderlayNodes)
    {
        double under = 1e30;
        bool any = false;
        for (size_t i = 0; i < cp.use.size(); ++i)
        {
            const photo::NebulaLayerInfo &L = lib.layers()[(size_t)cp.use[i]];
            if (L.underlay && cp.gain[i] > 0.0) under = std::min(under, L.scaleArcsec), any = true;
        }
        if (any) s = std::clamp((int)std::floor(kUnderlayNodeFrac * under / P.cur().plateScaleArcsec(P.bin)), 1, 64);
        // Where the underlay is faint against the frame's noise (a wide field: `landscape` puts 177 arcsec in a pixel,
        // so a face pixel is only 1.6 target pixels), nodes kUnderlayLooseNodePx apart: its brightest node x 2 x the
        // exposure is under kUnderlayLooseSigma of a pixel's noise, so all of its structure between nodes is less.
        const double sig = P.skyPixelSigma();
        if (any && s < kUnderlayLooseNodePx && sig > 0.0)
        {
            const int sp = 8, bw0 = cp.x1 - cp.x0, bh0 = cp.y1 - cp.y0;
            photo::NebulaLayers::CompositeParams cq = cp;
            cq.use.clear();
            cq.gain.clear();
            for (size_t i = 0; i < cp.use.size(); ++i)
                if (lib.layers()[(size_t)cp.use[i]].underlay) cq.use.push_back(cp.use[i]), cq.gain.push_back(cp.gain[i]);
            cq.x0 = 0, cq.y0 = 0, cq.x1 = (bw0 - 1) / sp + 2, cq.y1 = (bh0 - 1) / sp + 2;
            const double f = P.focalPx();
            photo::NebulaLayers::Composite cn;
            lib.composite(viewOf(B, f / sp, 0.5 + (P.centreX() - cp.x0 - 0.5) / sp, 0.5 + (P.centreY() - cp.y0 - 0.5) / sp), cq, cn, nullptr);
            float peak = 0.0f;
            for (const float v : cn.planes) peak = std::max(peak, v);
            looseProbe = (double)peak * 2.0 * (P.tEnd - P.t0) / sig;
            if (looseProbe < kUnderlayLooseSigma) s = kUnderlayLooseNodePx;
        }
    }
    if (s >= 2) return rasterSplit(P, B, cp, s, r0);
    photo::NebulaLayers::Composite c;
    std::string err;
    if (!lib.composite(viewOf(B, P.focalPx(), P.centreX(), P.centreY()), cp, c, &err)) error = err;
    decodeMs += c.decodeMs;
    resampleMs += c.resampleMs;
    decodes += c.decodes;
    if (rasters++ == 0)
    {
        used.clear();
        for (const auto &cl : c.layers)
        {
            Used u;
            u.layer = cl.layer;
            for (int b = 0; b < 3; ++b) u.electrons[b] = cl.electrons[b];
            for (size_t i = 0; i < cp.use.size(); ++i)
                if (cp.use[i] == cl.layer) u.transmission = cp.gain[i];
            u.bin = cl.bin, u.samples = cl.samples;
            u.ms = cl.ms, u.px = cl.px;
            u.inTarget = cl.x1 > std::max(cl.x0, 0) && cl.y1 > std::max(cl.y0, 0) && cl.x0 < W && cl.y0 < H;
            used.push_back(u);
        }
        // What the raster holds inside the target itself (the margin is other sky).
        for (int b = 0; b < nb; ++b)
        {
            double sum = 0.0;
            for (int y = std::max(c.y0, 0); y < std::min(c.y0 + c.h, H); ++y)
            {
                const float *row = c.planes.data() + ((size_t)b * c.h + (size_t)(y - c.y0)) * c.w;
                for (int x = std::max(c.x0, 0); x < std::min(c.x0 + c.w, W); ++x) sum += row[x - c.x0];
            }
            rateTotal[b] = sum;
        }
    }
    bx = c.x0, by = c.y0, bw = c.w, bh = c.h;
    if (c.w <= 0 || c.h <= 0)
    {
        rasterMs += nowMsNeb() - r0;
        return false;
    }
    // Tiles no larger than the target (an image layer is cut to it when it is made).
    std::vector<float> tile;
    for (int oy = 0; oy < c.h; oy += H)
        for (int ox = 0; ox < c.w; ox += W)
        {
            Tile t;
            t.ox = ox, t.oy = oy, t.w = std::min(W, c.w - ox), t.h = std::min(H, c.h - oy);
            const float *src = c.planes.data();
            if (t.w != c.w || t.h != c.h)
            {
                tile.resize((size_t)nb * t.w * t.h);
                for (int b = 0; b < nb; ++b)
                    for (int y = 0; y < t.h; ++y)
                        std::memcpy(tile.data() + ((size_t)b * t.h + y) * t.w, c.planes.data() + ((size_t)b * c.h + (size_t)(oy + y)) * c.w + ox,
                                    (size_t)t.w * sizeof(float));
                src = tile.data();
            }
            t.id = P.layerCreate(src, 0, 0, t.w, t.h);
            if (t.id < 0) ++layersFailed;
            else tiles.push_back(t);
        }
    haveRaster = !tiles.empty();
    rasterMs += nowMsNeb() - r0;
    return haveRaster;
}

// The layers this exposure's field touches. Called from begin() before skyBegin: t0, the tracking and the target
// are set. Nothing is decoded here.
void SatelliteSim::PhotoState::nebulaBegin(SatelliteSim &sim)
{
    if (!nebula) nebula = std::make_shared<Nebula>();
    Nebula &N = *nebula;
    N.serial = serial;
    if (videoKeep(N.gen) && N.built && wantNebulae)
    {
        // The last exposure's raster while it still holds: a field at rest on the sky within a quarter pixel, a moving
        // one by addBatch's own rule (inside the margin, turned under 3 px at the corner).
        const Basis Bn = basisAt(t0 + 0.5 * exposureS), Be = basisAt(tEnd);
        const double fN = focalPx(), cxN = 0.5 * tw, cyN = 0.5 * th;
        bool ok = N.haveRaster || N.hit.empty();
        const glm::dvec3 ref = N.haveRaster ? N.refDir : N.keepDir;
        double x = 0.0, y = 0.0;
        if (ok && pixelOf(Be, ref, x, y))
        {
            const double limit = N.haveRaster ? (N.fieldStatic ? 0.25 : (double)N.margin) : 0.02 * fN;
            const double rot = std::acos(std::clamp(glm::dot(N.anchor.x, Bn.x), -1.0, 1.0));
            ok = std::abs(x - cxN) <= limit && std::abs(y - cyN) <= limit &&
                 rot * 0.5 * std::hypot((double)tw, (double)th) <= (N.haveRaster && N.fieldStatic ? 0.25 : 3.0);
        }
        else
            ok = false;
        if (ok)
        {
            N.kept = true;
            N.batches = 0;
            return;
        }
        N.releaseTiles(*this);
    }
    N.kept = false;
    N.gen = layersGen;
    N.built = false;
    N.batches = 0;
    N.hit.clear();
    N.underlayFaces = 0;
    N.underlayGain = 0.0;
    N.tiles.clear(); // begin() dropped every image layer (layersReset)
    N.haveRaster = false;
    N.rasters = N.stamps = N.layersFailed = 0;
    N.rasterMs = N.decodeMs = N.resampleMs = N.firstRasterMs = 0.0;
    N.nodeScale = 1;
    N.nodeMs = 0.0;
    N.looseProbe = -1.0;
    N.decodes = 0;
    N.margin = 0;
    N.used.clear();
    N.error.clear();
    for (double &v : N.rateTotal) v = 0.0;
    if (!wantNebulae) return;
    N.load(sim);
    if (!N.lib.isOpen()) return;

    // Each line into each band of this instrument.
    const photo::Instrument &I = cur();
    N.anyResponse = false;
    for (int l = 0; l < photo::kNebulaLines; ++l)
        for (int b = 0; b < 3; ++b)
        {
            N.k[l][b] = b < bands() ? I.lineElectronsPerPxSec(1.0, N.lib.wavelengthNm(l), b, bin) : 0.0;
            N.anyResponse = N.anyResponse || N.k[l][b] > 0.0;
        }

    // The field: static on the sky when the target's corners stay within 0.05 px over the exposure (the sky
    // provider's test), and its bounding cone at the start, the middle and the end.
    const double tMid = t0 + 0.5 * exposureS;
    const Basis B0 = basisAt(t0), Bm = basisAt(tMid), B1 = basisAt(tEnd);
    const double f = focalPx();
    auto dirOfPx = [&](const Basis &b, double x, double y) {
        return glm::normalize(b.z + b.x * ((x - centreX()) / f) + b.y * (-(y - centreY()) / f));
    };
    const double cornersX[5] = {0.0, (double)tw, 0.0, (double)tw, 0.5 * tw}, cornersY[5] = {0.0, 0.0, (double)th, (double)th, 0.5 * th};
    N.fieldStatic = true;
    for (int c = 0; c < 5; ++c)
    {
        const glm::dvec3 d = dirOfPx(B0, cornersX[c], cornersY[c]);
        double x, y;
        for (const Basis *b : {&Bm, &B1})
            if (!pixelOf(*b, d, x, y) || std::abs(x - cornersX[c]) + std::abs(y - cornersY[c]) >= 0.05) N.fieldStatic = false;
    }
    // The underlay's faces too (they follow the layers in the library's list). They are listed even when H-alpha
    // reaches no band (an [OIII] filter): the composite then opens none of them, and the layers' other lines still
    // take their border surfaces, as they do in every other filter.
    const bool under = nebulaUnderlay && N.lib.hasUnderlay();
    std::vector<char> in(N.lib.layers().size(), 0);
    for (const Basis *b : {&B0, &Bm, &B1})
    {
        const glm::dvec3 c = dirOfPx(*b, 0.5 * tw, 0.5 * th);
        double rad = 0.0;
        for (int k = 0; k < 4; ++k) rad = std::max(rad, std::acos(std::clamp(glm::dot(c, dirOfPx(*b, cornersX[k], cornersY[k])), -1.0, 1.0)));
        const double cd[3] = {c.x, c.y, c.z};
        for (const int li : N.lib.covering(cd, rad + 1024.0 / f)) in[(size_t)li] = 1;
        if (under)
            for (const int li : N.lib.underlayCovering(cd, rad + 1024.0 / f)) in[(size_t)li] = 1;
    }
    for (size_t i = 0; i < in.size(); ++i)
        if (in[i])
        {
            N.hit.push_back((int)i);
            N.underlayFaces += N.lib.layers()[i].underlay ? 1 : 0;
        }
    N.built = true;
    N.keepDir = dirOfPx(Bm, 0.5 * tw, 0.5 * th);
    if (N.fieldStatic || N.hit.empty())
    {
        N.refDir = N.keepDir;
        N.anchor = Bm;
    }
}

bool SatelliteSim::PhotoState::nebulaOwns(const std::string &catalogId) const
{
    if (!wantNebulae || !nebula || !nebula->built || nebula->serial != serial || !nebula->anyResponse) return false;
    const int li = nebula->lib.findCatalogId(catalogId);
    return li >= 0 && std::find(nebula->hit.begin(), nebula->hit.end(), li) != nebula->hit.end();
}

// The provider. A field that does not move on the sensor: one raster, added once x the exposure (a live exposure:
// x each batch's time). A field that moves (a fixed mount, alt-az rotation, satellite tracking): a raster through
// the batch's middle axes over the target plus a margin, added per batch as stamps along the path of the sky under
// the target's centre, each with its share of the batch's time; remade when that path leaves the margin or the
// field has turned 3 px at the target's corner.
struct SatelliteSim::PhotoState::NebulaSource final : SourceProvider
{
    const char *name() const override { return "nebulae"; }
    void addBatch(SatelliteSim &sim, SourceBatch &b) override
    {
        PhotoState &P = *sim.photo_;
        if (!P.wantNebulae || !P.nebula || !P.nebula->built || P.nebula->serial != P.serial) return;
        Nebula &N = *P.nebula;
        if (N.hit.empty() || !N.anyResponse) return;
        const bool first = N.batches++ == 0;
        const size_t n = b.tb.size() - 1;
        if (N.fieldStatic)
        {
            if (first)
            {
                const double tMid = 0.5 * (P.t0 + P.tEnd);
                if (!N.kept) N.raster(sim, P, P.basisAt(P.t0), obsFrameAt(P.obsU, P.obsR, tMid), b.extinctionCoeff, 0);
                N.firstRasterMs = N.rasterMs;
                if (!P.live)
                    for (const Nebula::Tile &t : N.tiles) P.layerAddRect(t.id, P.tEnd - P.t0, 0, 0, t.w, t.h, N.bx + t.ox, N.by + t.oy);
            }
            if (P.live)
                for (const Nebula::Tile &t : N.tiles) P.layerAddRect(t.id, b.total, 0, 0, t.w, t.h, N.bx + t.ox, N.by + t.oy);
            return;
        }
        // A moving field.
        const double f = P.focalPx(), cx0 = 0.5 * P.tw, cy0 = 0.5 * P.th;
        auto pix = [&](const Basis &B, const glm::dvec3 &d, double &x, double &y) {
            const double cz = glm::dot(d, B.z);
            if (cz < 0.2) return false;
            x = P.centreX() + f * glm::dot(d, B.x) / cz;
            y = P.centreY() - f * glm::dot(d, B.y) / cz;
            return true;
        };
        auto dirOfPx = [&](const Basis &B, double x, double y) {
            return glm::normalize(B.z + B.x * ((x - P.centreX()) / f) + B.y * (-(y - P.centreY()) / f));
        };
        double xa = 0, ya = 0, xb = 0, yb = 0;
        bool remake = !N.haveRaster && (first || N.rasters == 0);
        if (!remake)
        {
            const bool ok = pix(b.B[0], N.refDir, xa, ya) && pix(b.B[n], N.refDir, xb, yb);
            const double reach = std::max(std::max(std::abs(xa - cx0), std::abs(ya - cy0)), std::max(std::abs(xb - cx0), std::abs(yb - cy0)));
            const double rot = std::acos(std::clamp(glm::dot(N.anchor.x, b.basisMid.x), -1.0, 1.0));
            remake = !ok || reach > N.margin || rot * 0.5 * std::hypot((double)P.tw, (double)P.th) > 3.0;
        }
        if (remake)
        {
            // The margin holds this batch's own drift either side of its middle, and a few batches more when the
            // drift is slow: at least 64 px, at most 768.
            const glm::dvec3 ref = dirOfPx(b.basisMid, cx0, cy0);
            double drift = 0.0;
            if (pix(b.B[0], ref, xa, ya) && pix(b.B[n], ref, xb, yb)) drift = std::max(std::abs(xb - xa), std::abs(yb - ya));
            N.margin = (int)std::clamp(std::ceil(drift) + 16.0, 64.0, 768.0);
            N.anchor = b.basisMid;
            N.refDir = ref;
            const double before = N.rasterMs;
            N.raster(sim, P, b.basisMid, b.obsMid, b.extinctionCoeff, N.margin);
            if (N.rasters == 1) N.firstRasterMs = N.rasterMs - before;
        }
        if (!N.haveRaster || !pix(b.B[0], N.refDir, xa, ya) || !pix(b.B[n], N.refDir, xb, yb)) return;
        // Stamps a pixel apart along the path, or half a layer pixel apart where the layers are coarser than the
        // target (a 6 arcsec layer on a 0.4 arcsec pixel is smooth over 8 px): at most 256.
        double finest = 1e30;
        for (const int li : N.hit) finest = std::min(finest, N.lib.layers()[(size_t)li].scaleArcsec * (N.lib.layers()[(size_t)li].underlay ? 0.25 : 1.0));
        const double spacing = std::max(1.0, 0.5 * finest / P.cur().plateScaleArcsec(P.bin));
        const int m = (int)std::clamp(std::ceil(std::max(std::abs(xb - xa), std::abs(yb - ya)) / spacing), 1.0, 256.0);
        for (int j = 0; j < m; ++j)
        {
            const double u = (j + 0.5) / m;
            const int dx = (int)std::lround(xa + (xb - xa) * u - cx0), dy = (int)std::lround(ya + (yb - ya) * u - cy0);
            for (const Nebula::Tile &t : N.tiles) P.layerAddRect(t.id, b.total / m, 0, 0, t.w, t.h, N.bx + t.ox + dx, N.by + t.oy + dy);
        }
        N.stamps += (uint32_t)m;
    }
};

void SatelliteSim::PhotoState::registerNebulaSources()
{
    static bool registered = false;
    if (registered) return;
    registered = true;
    satphoto::registerSourceProvider(std::make_shared<NebulaSource>());
}

bool SatelliteSim::PhotoState::setFilter(const std::string &name, std::string *err)
{
    if (exposing)
    {
        if (err) *err = "an exposure is running";
        return false;
    }
    if (!instruments[(size_t)inst].setFilter(name, err)) return false;
    starRateInst = -1; // the stars' rates are per band
    refreshPsf();
    return true;
}

bool SatelliteSim::PhotoState::setSolar(double nd, std::string *err)
{
    if (exposing)
    {
        if (err) *err = "an exposure is running";
        return false;
    }
    for (photo::Instrument &I : instruments) I.solarNd = std::clamp(nd, 0.0, 9.0);
    starRateInst = -1; // the stars' rates follow the light
    refreshPsf();
    return true;
}

double SatelliteSim::PhotoState::solarNdFrom(const std::string &name)
{
    std::string s;
    for (const char c : name) s += (char)std::tolower((unsigned char)c);
    if (s.empty() || s == "none" || s == "off" || s == "0" || s == "false") return 0.0;
    if (s == "on" || s == "1" || s == "true") return 5.0;
    if (s.rfind("nd", 0) == 0) s = s.substr(2);
    char *end = nullptr;
    const double v = std::strtod(s.c_str(), &end);
    return end && *end == 0 && end != s.c_str() && v >= 0.0 && v <= 9.0 ? v : -1.0;
}

nlohmann::json SatelliteSim::PhotoState::nebulaJson() const
{
    nlohmann::json j;
    j["enabled"] = wantNebulae;
    j["feather"] = nebulaFeather;
    j["underlay"] = nebulaUnderlay;
    const photo::Instrument &I = cur();
    // The conversion, whether or not anything is loaded: each line through each band of this instrument.
    static const double kLambda[photo::kNebulaLines] = {656.28, 500.68, 672.4};
    nlohmann::json lines = nlohmann::json::object();
    for (int l = 0; l < photo::kNebulaLines; ++l)
    {
        const double lam = nebula && nebula->lib.isOpen() ? nebula->lib.wavelengthNm(l) : kLambda[l];
        nlohmann::json resp = nlohmann::json::array(), rate = nlohmann::json::array();
        for (int b = 0; b < bands(); ++b)
        {
            resp.push_back(I.lineResponse(lam, b));
            rate.push_back(I.lineElectronsPerPxSec(1.0, lam, b, bin));
        }
        lines[photo::nebulaLineKey(l)] = {{"wavelength_nm", lam}, {"band_response", resp}, {"e_per_px_s_per_R", rate}};
    }
    j["lines"] = lines;
    j["rayleigh_photons_s_m2_arcsec2"] = photo::kRayleighPhotons;
    if (!nebula)
    {
        j["loaded"] = false;
        return j;
    }
    const Nebula &N = *nebula;
    j["loaded"] = N.lib.isOpen();
    j["dir"] = N.dir;
    j["layers"] = N.lib.layerCount();
    j["underlay_loaded"] = N.lib.hasUnderlay();
    if (N.lib.hasUnderlay()) j["underlay_name"] = N.lib.underlayName();
    j["manifest_ms"] = N.loadMs;
    if (!N.note.empty()) j["note"] = N.note;
    j["cache"] = {{"bytes", N.lib.cacheBytes()}, {"limit_bytes", N.lib.cacheLimit()}, {"decodes", N.lib.decodes()}, {"decode_ms_total", N.lib.decodeMsTotal()}};
    nlohmann::json e;
    e["current"] = N.serial == serial && N.built;
    e["field_static"] = N.fieldStatic;
    e["rasters"] = N.rasters;
    e["stamps"] = N.stamps;
    e["tiles"] = N.tiles.size();
    e["margin_px"] = N.margin;
    e["layers_failed"] = N.layersFailed;
    e["raster_ms"] = N.rasterMs;
    e["first_raster_ms"] = N.firstRasterMs;
    e["decode_ms"] = N.decodeMs;
    e["resample_ms"] = N.resampleMs;
    e["underlay_node_px"] = N.nodeScale; // the underlay at nodes this many target pixels apart (1: full resolution)
    e["underlay_node_ms"] = N.nodeMs;
    e["underlay_peak_sigma"] = N.looseProbe; // < 0.2: nodes 4 px apart (see raster)
    e["decodes"] = N.decodes;
    e["box"] = {N.bx, N.by, N.bw, N.bh};
    e["e_per_s"] = {N.rateTotal[0], N.rateTotal[1], N.rateTotal[2]};
    if (!N.error.empty()) e["error"] = N.error;
    // The underlay in this exposure: how many of its faces the field touches, what they put in, their transmission.
    {
        double ue[3] = {0, 0, 0};
        for (const Nebula::Used &u : N.used)
            if (u.layer >= N.lib.layerCount())
                for (int b = 0; b < 3; ++b) ue[b] += u.electrons[b];
        e["underlay"] = {{"faces", N.underlayFaces}, {"transmission", N.underlayGain}, {"e_per_s", {ue[0], ue[1], ue[2]}}};
    }
    // The layers in the field, with what the data cannot claim (the manifest's caveat, the lines that clip).
    nlohmann::json arr = nlohmann::json::array();
    for (const int li : N.hit)
    {
        const photo::NebulaLayerInfo &L = N.lib.layers()[(size_t)li];
        if (L.underlay) continue;
        nlohmann::json o = {{"id", L.id}, {"name", L.name}, {"source", L.source}, {"scale_arcsec", L.scaleArcsec},
                            {"size_px", {L.width, L.height}}, {"ra", L.raDeg}, {"dec", L.decDeg}, {"catalog", L.catalog}};
        if (!L.caveat.empty()) o["caveat"] = L.caveat;
        nlohmann::json ln = nlohmann::json::object(), clips = nlohmann::json::array();
        for (int l = 0; l < photo::kNebulaLines; ++l)
        {
            if (!L.line[l].present) continue;
            ln[photo::nebulaLineKey(l)] = {{"peak_R", L.line[l].peakR}, {"background_R", L.line[l].backgroundR}, {"noise_R", L.line[l].noiseR},
                                           {"clips", L.line[l].clips}, {"plateau_arcmin2", L.line[l].plateauArcmin2}};
            if (L.line[l].clips) clips.push_back(photo::nebulaLineKey(l));
        }
        o["lines"] = ln;
        o["clips"] = clips; // flat-topped in the source: the core is a lower limit
        for (const Nebula::Used &u : N.used)
            if (u.layer == li)
            {
                o["e_per_s"] = {u.electrons[0], u.electrons[1], u.electrons[2]};
                o["transmission"] = u.transmission;
                o["bin"] = u.bin;
                o["samples"] = u.samples;
                o["in_target"] = u.inTarget;
                o["render_ms"] = u.ms;
                o["box_px"] = u.px;
            }
        arr.push_back(o);
    }
    e["in_field"] = arr;
    j["exposure"] = e;
    return j;
}

// ── Harness: sensor nebula [on|off|list] [underlay=0|1] [nodes=0|1] [feather=] [cache=<MB>] [flush=1] ────────────────────────────────────────
harness::Status SatelliteSim::PhotoState::harnessNebula(SatelliteSim &sim, harness::Active &a)
{
    using harness::Status;
    const harness::Command &c = a.cmd;
    if (!nebula) nebula = std::make_shared<Nebula>();
    Nebula &N = *nebula;
    const std::string what = c.pos.size() >= 2 ? lowerP(c.pos[1]) : std::string();
    if (what == "on" || what == "1") wantNebulae = true;
    else if (what == "off" || what == "0") wantNebulae = false;
    else if (!what.empty() && what != "list" && what != "state")
    {
        a.error = "sensor nebula: [on|off|list] [underlay=0|1] [nodes=0|1] [feather=<0..0.5>] [cache=<MB>] [flush=1]";
        return Status::Error;
    }
    if (c.has("feather")) nebulaFeather = std::clamp(c.num("feather", 0.05), 0.0, 0.5);
    if (c.has("underlay")) nebulaUnderlay = c.flag("underlay", true);
    if (c.has("nodes")) nebulaUnderlayNodes = c.flag("nodes", true);
    if (c.has("cache")) N.lib.setCacheLimit((size_t)(std::clamp(c.num("cache", 256.0), 0.0, 8192.0) * 1048576.0));
    if (c.flag("flush", false)) N.lib.clearCache();
    if (what == "list")
    {
        N.load(sim);
        nlohmann::json arr = nlohmann::json::array();
        for (const photo::NebulaLayerInfo &L : N.lib.layers())
        {
            if (L.underlay) continue;
            nlohmann::json lines = nlohmann::json::array();
            for (int l = 0; l < photo::kNebulaLines; ++l)
                if (L.line[l].present) lines.push_back(photo::nebulaLineKey(l));
            nlohmann::json o = {{"id", L.id}, {"name", L.name}, {"ra", L.raDeg}, {"dec", L.decDeg}, {"scale_arcsec", L.scaleArcsec},
                                {"field_deg", {L.width * L.scaleArcsec / 3600.0, L.height * L.scaleArcsec / 3600.0}}, {"lines", lines},
                                {"source", L.source}, {"catalog", L.catalog}};
            if (!L.caveat.empty()) o["caveat"] = L.caveat;
            arr.push_back(o);
        }
        a.result["layers"] = arr;
    }
    a.result["nebulae"] = nebulaJson();
    return Status::Done;
}
