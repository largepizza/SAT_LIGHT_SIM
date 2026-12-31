// Weather events, the sim's side (.plans/WEATHER_EVENTS_PLAN.md, 2026-10-22): the storm catalog (Weather.h) asked
// for the towers alive at the frame's sim time, and the storm buffer the cloud shaders read them from
// (shaders/include/cv2_storms.glsl: tower records + an open-addressed table of cube-face bins over them).
//
// The buffer is device-local + host-visible like the flash buffer (every cloud sample near a storm reads it), and
// rewritten on the CPU whenever sim time or the storm settings moved: positions and strengths change continuously.
// Single frame in flight: the previous frame's GPU work has finished when buildUI/recordCompute run.
#include "../FrameProfile.h"
#include "../PhoneWork.h"
#include "../Phone.h"
#include "SatelliteSim.h"
#include "SatPhotometry.h"
#include "StormClimatology.h"
#include "Weather.h"

#include "Log.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <type_traits>

namespace launchsim { double demElevCpu(double latDeg, double lonDeg); }   // (SatelliteSimLaunches.cpp: the full DEM)

namespace
{
constexpr double kReW = 6371000.0;

// The bin key of a map-frame unit vector, as cv2_storms.glsl's cv2StormBinKey (same face rule, same rounding up to
// float noise at a bin's edge: a tower is listed in every bin its padded reach touches, so a disagreement there
// only ever falls where the tower has faded to nothing).
uint32_t stormBinKey(const glm::dvec3 &wd, uint32_t n, int *faceOut = nullptr)
{
    const glm::dvec3 aw = glm::abs(wd);
    const int fc = (aw.x >= aw.y && aw.x >= aw.z) ? 0 : ((aw.y >= aw.z) ? 1 : 2);
    const double mj = (fc == 0) ? wd.x : ((fc == 1) ? wd.y : wd.z);
    const double ux = (fc == 0) ? wd.y : wd.x, uy = (fc == 2) ? wd.y : wd.z;
    const uint32_t face = (uint32_t)(fc * 2) + (mj < 0.0 ? 1u : 0u);
    const double ax = std::atan(ux / std::abs(mj)), ay = std::atan(uy / std::abs(mj));
    const double s = (double)n / 1.5707963267948966;
    const uint32_t i = (uint32_t)std::clamp(std::floor((ax + 0.7853981633974483) * s), 0.0, (double)(n - 1));
    const uint32_t j = (uint32_t)std::clamp(std::floor((ay + 0.7853981633974483) * s), 0.0, (double)(n - 1));
    if (faceOut) *faceOut = (int)face;
    return 1u + face * n * n + j * n + i;
}

uint32_t stormHash(uint32_t k)
{
    k ^= k >> 16; k *= 0x7FEB352Du; k ^= k >> 15; k *= 0x846CA68Bu; k ^= k >> 16;
    return k;
}

// A face's equal-angle coordinates of a direction (for the bin rectangle around a tower on that face).
// = cv2_storms.glsl cv2StormEnvRadius: how far a tower's storm cloud field reaches (the weather bake's stormStamp).
float stormEnvRadius(float reach)
{
    return reach + std::max(40000.0f, 0.8f * reach);
}

bool faceAngles(const glm::dvec3 &d, int face, double &ax, double &ay)
{
    const int fc = face >> 1;
    const double sg = (face & 1) ? -1.0 : 1.0;
    const double mj = sg * ((fc == 0) ? d.x : ((fc == 1) ? d.y : d.z));
    if (mj <= 1e-3) return false;
    const double ux = (fc == 0) ? d.y : d.x, uy = (fc == 2) ? d.y : d.z;
    ax = std::atan(ux / mj);
    ay = std::atan(uy / mj);
    return true;
}

struct BinEntry { uint32_t key, tower; };   // = SatelliteSim::StormEntry

// The geometry of the equal-angle bins with n per face side (2026-10-27, the tight listing): the tangent of each
// row's / column's centre angle, and each bin's circumradius as a CHORD on the unit sphere (the largest distance from
// its centre direction to a corner). Every face is the same, so (i, j) alone.
struct BinGeom
{
    uint32_t n = 0;
    std::vector<double> tanC;     // n
    std::vector<glm::dvec2> geo;  // n x n: x 1 / |(1, tan, tan)| (the centre's normalisation), y the chord radius
};
BinGeom makeBinGeom(uint32_t n)
{
    BinGeom g;
    const double binA = 1.5707963267948966 / n;
    g.tanC.resize(n);
    std::vector<double> tanE(n + 1);
    for (uint32_t i = 0; i < n; ++i) g.tanC[i] = std::tan(-0.7853981633974483 + (i + 0.5) * binA);
    for (uint32_t i = 0; i <= n; ++i) tanE[i] = std::tan(-0.7853981633974483 + i * binA);
    g.geo.resize((size_t)n * n);
    for (uint32_t j = 0; j < n; ++j)
        for (uint32_t i = 0; i < n; ++i)
        {
            const glm::dvec3 c = glm::normalize(glm::dvec3(1.0, g.tanC[i], g.tanC[j]));
            double r = 0.0;
            for (int cj = 0; cj < 2; ++cj)
                for (int ci = 0; ci < 2; ++ci)
                    r = std::max(r, glm::length(c - glm::normalize(glm::dvec3(1.0, tanE[i + ci], tanE[j + cj]))));
            g.geo[(size_t)j * n + i] = glm::dvec2(1.0 / std::sqrt(1.0 + g.tanC[i] * g.tanC[i] + g.tanC[j] * g.tanC[j]), r);
        }
    g.n = n;
    return g;
}
// The index's two bin sizes, built once (thread-safe static initialisation; no lock on the per-tower path).
const BinGeom &binGeom(uint32_t n)
{
    static const BinGeom g64 = makeBinGeom(64), g128 = makeBinGeom(128), g256 = makeBinGeom(256);
    return n == 64 ? g64 : n == 128 ? g128 : g256;
}

// The centre direction of bin (face, i, j) and its chord circumradius.
inline glm::dvec3 binCentre(const BinGeom &g, int face, uint32_t i, uint32_t j, double &rad)
{
    const glm::dvec2 q = g.geo[(size_t)j * g.n + i];
    rad = q.y;
    const int fc = face >> 1;
    const double sg = (face & 1) ? -1.0 : 1.0, tu = g.tanC[i], tv = g.tanC[j];
    const glm::dvec3 v = (fc == 0) ? glm::dvec3(sg, tu, tv) : (fc == 1) ? glm::dvec3(tu, sg, tv) : glm::dvec3(tu, tv, sg);
    return v * q.x;
}

// A tight test for the bins a listing's rectangle holds (2026-10-27): keep a bin only if some point of it can lie
// within the shape (a disc of `chordR` about d, or a capsule), from its centre and chord circumradius (a bin is the
// spherical rectangle inside that ball; distance to a disc's centre or a segment is 1-Lipschitz). 60 m of slack for the
// GPU's float bin key at an edge.
struct KeepDisc
{
    glm::dvec3 d; double chordR;
    bool operator()(const glm::dvec3 &c, double rad) const
    {
        const glm::dvec3 e = c - d;
        return glm::dot(e, e) <= (chordR + rad) * (chordR + rad);
    }
};
struct KeepCell   // a recorded storm: its cloud's box, its trunk's and its rain's discs (SatelliteSim::stormCellArea)
{
    glm::dvec3 d, x, y; double cx, cy, half; const glm::dvec3 *disc; int discs; double k;   // k: a bin's radius in the recording's metres
    bool operator()(const glm::dvec3 &c, double rad) const
    {
        const glm::dvec3 e = (c - d) * kReW;
        const double px = glm::dot(e, x), py = glm::dot(e, y), r = rad * k + 60.0;
        const double bx = std::max(std::abs(px - cx) - half, 0.0), by = std::max(std::abs(py - cy) - half, 0.0);
        if (bx * bx + by * by <= r * r) return true;
        for (int i = 0; i < discs; ++i)
        {
            const double qx = px - disc[i].x, qy = py - disc[i].y, q = disc[i].z + r;
            if (qx * qx + qy * qy <= q * q) return true;
        }
        return false;
    }
};
struct KeepCapsule   // = cv2ShieldAt's metric: the chord to the clamped spine point, radius mix(ra, rb, t) x k
{
    glm::dvec3 a, ab; double ra, rb, k, pad, invAb2, invDl;
    KeepCapsule(const glm::dvec3 &a_, const glm::dvec3 &b_, double ra_, double rb_, double k_, double pad_)
        : a(a_), ab(b_ - a_), ra(ra_), rb(rb_), k(k_), pad(pad_)
    {
        const double ab2 = std::max(glm::dot(ab, ab), 1e-14);
        invAb2 = 1.0 / ab2;
        invDl = 1.0 / std::sqrt(ab2);
    }
    bool operator()(const glm::dvec3 &c, double rad) const
    {
        const double t = std::clamp(glm::dot(c - a, ab) * invAb2, 0.0, 1.0);
        const double dt = rad * invDl;   // the projection moves at most rad along the spine
        const double r = std::max(ra + (rb - ra) * std::clamp(t - dt, 0.0, 1.0), ra + (rb - ra) * std::clamp(t + dt, 0.0, 1.0));
        const glm::dvec3 e = c - (a + ab * t);
        const double lim = r * k + pad + rad;
        return glm::dot(e, e) <= lim * lim;
    }
};
struct KeepAll { bool operator()(const glm::dvec3 &, double) const { return true; } };

// A row of a listing's rectangle cut to the bins the shape can touch: in from both ends to the first kept bin. A disc's
// or a capsule's bins along a row are one run, and everything between the two ends found is kept (a superset).
template <class Keep>
inline void tightRow(const BinGeom &g, const Keep &keep, int face, int jj, int &lo, int &hi)
{
    auto kept = [&](int ii) {
        double rad = 0.0;
        const glm::dvec3 c = binCentre(g, face, (uint32_t)ii, (uint32_t)jj, rad);   // (sets rad: evaluated first)
        return keep(c, rad);
    };
    while (lo <= hi && !kept(lo)) ++lo;
    while (hi > lo && !kept(hi)) --hi;
}

// Every bin within `radius` of d: on every face the rim touches, the rectangle of bins spanned by 16 points on the
// rim and the centre (equal-angle bins: the rectangle bounds the disc's image).
template <class E, class Keep = KeepAll>
void listStormBins(const glm::dvec3 &d, double radius, uint32_t tower, uint32_t nB, std::vector<E> &out,
                   const Keep &keep = Keep())
{
    constexpr bool kTight = !std::is_same_v<Keep, KeepAll>;
    const BinGeom *bg = kTight ? &binGeom(nB) : nullptr;
    const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), d) + glm::dvec3(1e-12, 0, 0));
    const glm::dvec3 north = glm::cross(d, east);
    const double binA = 1.5707963267948966 / nB;
    const double ang = radius / kReW;
    // Fast path: a small disc well inside its centre's face. A face's equal-angle coordinate ax = atan(u / mj) changes at
    // 1 / sqrt(mj^2 + u^2) per unit of arc (at most sqrt(2) on a face), so with that rate at the centre (+5%, the rate
    // varies little over < 0.05 rad) the rectangle about the centre's coordinates bounds the disc as the rim's sampled
    // one does (4 atans instead of ~68).
    {
        int f0;
        stormBinKey(d, nB, &f0);
        double cx, cy;
        if (ang < 0.05 && faceAngles(d, f0, cx, cy))
        {
            const int fc = f0 >> 1;
            const double mj = std::abs((fc == 0) ? d.x : ((fc == 1) ? d.y : d.z));
            const double ux = (fc == 0) ? d.y : d.x, uy = (fc == 2) ? d.y : d.z;
            const double dAx = 1.05 * ang / std::sqrt(mj * mj + ux * ux) + 1e-5;
            const double dAy = 1.05 * ang / std::sqrt(mj * mj + uy * uy) + 1e-5;
            if (std::abs(cx) + dAx >= 0.785 || std::abs(cy) + dAy >= 0.785) goto rim;
            auto idx = [&](double a) {
                return (int)std::clamp(std::floor((a + 0.7853981633974483) / binA), 0.0, (double)(nB - 1));
            };
            const int i0 = idx(cx - dAx), i1 = idx(cx + dAx), j0 = idx(cy - dAy), j1 = idx(cy + dAy);
            for (int jj = j0; jj <= j1; ++jj)
            {
                int lo = i0, hi = i1;
                if constexpr (kTight)
                    tightRow(*bg, keep, f0, jj, lo, hi);
                for (int ii = lo; ii <= hi; ++ii)
                    out.push_back({1u + (uint32_t)f0 * nB * nB + (uint32_t)jj * nB + (uint32_t)ii, tower});
            }
            return;
        }
    }
rim:
    int faces[17];
    int nf = 0;
    glm::dvec3 rim[17];
    rim[0] = d;
    for (int k = 0; k < 16; ++k)
    {
        const double b = k * (glm::two_pi<double>() / 16.0);
        rim[k + 1] = glm::normalize(d * std::cos(ang) + (east * std::cos(b) + north * std::sin(b)) * std::sin(ang));
    }
    for (int k = 0; k < 17; ++k)
    {
        int f;
        stormBinKey(rim[k], nB, &f);
        bool seen = false;
        for (int q = 0; q < nf; ++q) seen |= faces[q] == f;
        if (!seen) faces[nf++] = f;
    }
    for (int q = 0; q < nf; ++q)
    {
        double lo[2] = {1e9, 1e9}, hi[2] = {-1e9, -1e9};
        for (int k = 0; k < 17; ++k)
        {
            double ax, ay;
            if (!faceAngles(rim[k], faces[q], ax, ay)) continue;
            lo[0] = std::min(lo[0], ax); hi[0] = std::max(hi[0], ax);
            lo[1] = std::min(lo[1], ay); hi[1] = std::max(hi[1], ay);
        }
        if (lo[0] > hi[0]) continue;
        auto idx = [&](double a) {
            return (int)std::clamp(std::floor((a + 0.7853981633974483) / binA), 0.0, (double)(nB - 1));
        };
        const int i0 = idx(lo[0]), i1 = idx(hi[0]), j0 = idx(lo[1]), j1 = idx(hi[1]);
        for (int jj = j0; jj <= j1; ++jj)
        {
            int lo = i0, hi = i1;
            if constexpr (kTight)
                tightRow(*bg, keep, faces[q], jj, lo, hi);
            for (int ii = lo; ii <= hi; ++ii)
                out.push_back({1u + (uint32_t)faces[q] * nB * nB + (uint32_t)jj * nB + (uint32_t)ii, tower});
        }
    }
}

// Counting pass into the open-addressed table, then each bin's start, then the fill (tower order kept: strongest
// first, a bin past maxPerBin keeps its strongest). Load factor <= 0.5: the GPU's probes stay short.
// The list is built in host memory and copied over in one sequential run, the table likewise: both live in
// device-local, host-visible (write-combined) memory, where every scattered 4-byte store is its own bus write (the
// entries' scattered stores were most of the index's cost). `used` lists the slots the last call filled: only those
// are cleared, and the start pass walks the occupied slots in slot order. The result is the same as a full
// build: the slots are taken in the same probe order from an all-empty table, and the list starts handed out in slot
// order (an occupancy bitmap, not a sort). `counts` is all zero between calls.
struct StormIndexStats { uint32_t bins = 0, entries = 0, truncated = 0, lost = 0, used = 0; };
template <class E>
StormIndexStats fillStormIndex(const std::vector<E> &ents, std::vector<glm::uvec2> &table, std::vector<uint32_t> &used,
                               std::vector<uint32_t> &counts, uint32_t tableSize, uint32_t listSize, uint32_t maxPerBin,
                               uint32_t *list, glm::uvec2 *gpuTable)
{
    StormIndexStats st;
    static std::vector<uint32_t> old, hostList;   // main thread only
    if (table.size() != tableSize)
    {
        table.assign(tableSize, glm::uvec2(0u));
        used.clear();
    }
    if (counts.size() < tableSize) counts.resize(tableSize, 0u);
    static std::vector<uint64_t> occ;   // occupied slots; all zero between calls
    const uint32_t nWords = (tableSize + 63u) / 64u;
    if (occ.size() < nWords) occ.resize(nWords, 0ull);
    old.swap(used);
    used.clear();
    for (uint32_t sl : old) table[sl] = glm::uvec2(0u);
    auto slotOf = [&](uint32_t k) -> uint32_t {
        uint32_t h = stormHash(k) & (tableSize - 1u);
        for (uint32_t p = 0; p < 32u; ++p)
        {
            if (table[h].x == k || table[h].x == 0u) return h;
            h = (h + 1u) & (tableSize - 1u);
        }
        return 0xFFFFFFFFu;
    };
    for (const E &e : ents)
    {
        if (st.bins * 2u >= tableSize) { ++st.lost; continue; }
        const uint32_t sl = slotOf(e.key);
        if (sl == 0xFFFFFFFFu) { ++st.lost; continue; }
        if (table[sl].x == 0u) { table[sl].x = e.key; ++st.bins; used.push_back(sl); occ[sl >> 6] |= 1ull << (sl & 63u); }
        ++counts[sl];
    }
    // The occupied slots in slot order from the bitmap (std::sort of ~10-40k slots was 0.4-1.3 ms a call).
    used.clear();
    for (uint32_t w = 0; w < nWords; ++w)
        for (uint64_t b = occ[w]; b; b &= b - 1ull)
            used.push_back(w * 64u + (uint32_t)std::countr_zero(b));
    std::fill(occ.begin(), occ.begin() + nWords, 0ull);
    uint32_t start = 0;
    for (uint32_t sl : used)
    {
        const uint32_t c = std::min(counts[sl], maxPerBin);
        st.truncated += counts[sl] - c;
        if (start + c > listSize) { table[sl] = glm::uvec2(0u); st.lost += c; continue; }
        table[sl].y = (start << 6u) | 0u;   // count filled below (6 bits: cv2_storms.glsl's bins decode y >> 6, y & 63)
        start += c;
    }
    if (hostList.size() < start) hostList.resize(start);
    for (const E &e : ents)
    {
        const uint32_t sl = slotOf(e.key);
        if (sl == 0xFFFFFFFFu || table[sl].x != e.key) continue;
        const uint32_t c = table[sl].y & 63u;
        if (c >= maxPerBin) continue;
        hostList[(table[sl].y >> 6u) + c] = e.tower;
        table[sl].y += 1u;
        ++st.entries;
    }
    for (uint32_t sl : used) counts[sl] = 0u;
    std::memcpy(list, hostList.data(), sizeof(uint32_t) * start);
    std::memcpy(gpuTable, table.data(), sizeof(glm::uvec2) * tableSize);
    st.used = start;
    return st;
}

// body(i, list) for i in [0, n) on the storm catalog's thread pool, in chunks that each append to their own list, the
// lists then joined in chunk order: `out` ends up exactly as a serial loop appending in i order would leave it (the
// envelope index's flowed copies). Main thread only.
// Below minN it runs serially (waking the pool costs more than ~1000 cheap iterations: the per-frame tower and shield
// lists stay serial, the envelope index's flowed copies go parallel).
template <class E, class F>
void parallelEntries(wx::Catalog *cat, uint32_t n, uint32_t minN, std::vector<E> &out, F &&body)
{
    constexpr uint32_t kChunk = 96;
    const uint32_t nc = (n + kChunk - 1) / kChunk;
    if (!cat || nc <= 1 || n < minN)
    {
        for (uint32_t i = 0; i < n; ++i) body(i, out);
        return;
    }
    static std::vector<std::vector<E>> parts;   // kept for their capacity (one instance per entry type)
    if (parts.size() < nc) parts.resize(nc);
    cat->parallelFor(nc, [&](size_t c) {
        std::vector<E> &pc = parts[c];
        pc.clear();
        const uint32_t i1 = std::min<uint32_t>(n, (uint32_t)(c + 1) * kChunk);
        for (uint32_t i = (uint32_t)c * kChunk; i < i1; ++i) body(i, pc);
    });
    size_t tot = out.size();
    for (uint32_t c = 0; c < nc; ++c) tot += parts[c].size();
    out.reserve(tot);
    for (uint32_t c = 0; c < nc; ++c) out.insert(out.end(), parts[c].begin(), parts[c].end());
}
// parallelEntries on threads of its own (a worker that must not touch the storm pool): the same chunks, joined in order.
template <class E, class F>
void ownThreadEntries(uint32_t n, std::vector<E> &out, F &&body)
{
    constexpr uint32_t kChunk = 96;
    const uint32_t nc = (n + kChunk - 1) / kChunk;
    const uint32_t nt = std::min<uint32_t>(nc, std::max(2u, std::thread::hardware_concurrency() / 2u));
    if (nt <= 1)
    {
        for (uint32_t i = 0; i < n; ++i) body(i, out);
        return;
    }
    std::vector<std::vector<E>> parts(nt);
    std::vector<std::future<void>> fs;
    const uint32_t per = (nc + nt - 1) / nt;   // chunks per thread, contiguous: their lists join in i order
    for (uint32_t k = 1; k < nt; ++k)
        fs.push_back(std::async(std::launch::async, [&, k] {
            phone::Working work(phone::Work::Weather);
            const uint32_t i0 = std::min(n, k * per * kChunk), i1 = std::min(n, (k + 1) * per * kChunk);
            for (uint32_t i = i0; i < i1; ++i) body(i, parts[k]);
        }));
    {
        const uint32_t i1 = std::min(n, per * kChunk);
        for (uint32_t i = 0; i < i1; ++i) body(i, parts[0]);
    }
    for (auto &f : fs) f.get();
    size_t tot = out.size();
    for (auto &pp : parts) tot += pp.size();
    out.reserve(tot);
    for (auto &pp : parts) out.insert(out.end(), pp.begin(), pp.end());
}
} // namespace

void SatelliteSim::createStormBuffer(VulkanContext &ctx)
{
    if (ctx.framesInFlight > 1)
    {
        // Frames in flight: device-local, written from a shadow by the ranges its writers mark (ctx.mirrorDirty).
        stormMapped = createMirrored(ctx, kStormBufBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, stormBuf, stormMem, false,
                                     "storms");
        // The device copy zeroed NOW (2026-11-17): the shadow's zeros reach it only with the first frame's mirror
        // flush, and the boot's weather-cube bake (createCloudsV2) reads the storm env table before that. It read
        // whatever an earlier process left in that VRAM: a garbage tower count looped the bake past the 8-s TDR
        // (device lost, "vkQueueSubmit failed" at the next boot frame; five launches in a row on 2026-11-17).
        {
            VkCommandBuffer cmd = ctx.beginOneTimeCommands();
            vkCmdFillBuffer(cmd, stormBuf, 0, VK_WHOLE_SIZE, 0u);
            ctx.endOneTimeCommands(cmd);
        }
        stormTable.assign(kStormTableSize, glm::uvec2(0u));
        stormEnvTable.assign(kStormEnvTableSize, glm::uvec2(0u));
        Log::line(std::string("weather: storm buffer (") + std::to_string(kStormBufBytes >> 10) +
                  " KB) device-local, mirrored");
        return;
    }
    bool done = false;
    try
    {
        ctx.createBuffer(kStormBufBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
                             | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                         stormBuf, stormMem);
        done = true;
    }
    catch (const std::exception &)
    {
        if (stormBuf) vkDestroyBuffer(ctx.device, stormBuf, nullptr);
        stormBuf = VK_NULL_HANDLE;
        stormMem = VK_NULL_HANDLE;
    }
    if (!done)
        ctx.createBuffer(kStormBufBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stormBuf, stormMem);
    vmaMapMem(ctx.device, stormMem, 0, kStormBufBytes, 0, &stormMapped);
    std::memset(stormMapped, 0, kStormBufBytes);   // no towers until the first update
    stormTable.assign(kStormTableSize, glm::uvec2(0u));
    stormEnvTable.assign(kStormEnvTableSize, glm::uvec2(0u));
    Log::line(std::string("weather: storm buffer (") + std::to_string(kStormBufBytes >> 10) + " KB) in "
              + (done ? "device-local host-visible memory" : "host memory"));
}

void SatelliteSim::destroyStormBuffer(VkDevice device)
{
    if (stormEnvJob.valid())
        stormEnvJob.get();   // (a worker may be writing the shadow)
    if (stormMapped && ctx_ && ctx_->framesInFlight > 1)
        ctx_->mirrorForget(stormMapped);
    else if (stormMapped)
        vmaUnmapMem(device, stormMem);
    stormMapped = nullptr;
    if (stormBuf) vkDestroyBuffer(device, stormBuf, nullptr);
    if (stormMem) vmaFreeMem(device, stormMem, nullptr);
    stormBuf = VK_NULL_HANDLE;
    stormMem = VK_NULL_HANDLE;
}

// Everything the catalog's answers depend on besides sim time: the cloud map's drift (storms live in its frame and
// their spawn reads its cover), the coverage remap, and the storm settings.
uint64_t SatelliteSim::stormEnvHash() const
{
    uint64_t h = 1469598103934665603ull;
    auto mixD = [&](double v) { uint64_t b; std::memcpy(&b, &v, 8); h = (h ^ b) * 1099511628211ull; };
    for (double v : {(double)cloudDriftRate, cloudDriftPhaseOffset, (double)cv2Coverage, (double)cv2CoverClear,
                     (double)cv2CoverFull, (double)stormFrequency, (double)stormTowerRadiusKm(), (double)stormLifeScale, (double)stormModelNow(),
                     (double)stormAnvilFormMin, (double)stormAnvilDecayMin, (double)stormSingleAnvils, (double)stormComplexGap, (double)stormTowerRiseMin,
                     (double)stormComplexes, (double)stormCyclones})
        mixD(v);
    return h;
}

void SatelliteSim::updateStorms()
{
    FPROF_SCOPE("updateStorms");
    finishStormEnvIndex();   // (last frame's, if a frame ended before its join)
    if (stormEnvLate)
    {
        stormEnvLate = false;
        stormEnvHoldFrame = true;   // its ranges are uploaded this frame: no new job writes the shadow before that
    }
    if (!stormMapped)
        return;
    const auto t0 = std::chrono::steady_clock::now();
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    if (!stormCatalog)
    {
        stormClim = std::make_unique<wx::StormClimatology>();
        if (stormClim->load("assets/textures/storm_climatology.bin"))
            Log::line("weather: storm climatology loaded (assets/textures/storm_climatology.bin)");
        else
            Log::line("weather: no storm climatology table; using the analytic model");
        stormCatalog = std::make_unique<wx::Catalog>();
        // A persistent pool (the bins after a jump, the per-frame tower index): three quarters of the threads, at most 12.
        // (SATLIGHTSIM_STORM_THREADS overrides it: an A/B of the build cost.)
        int nThreads = std::clamp((int)std::thread::hardware_concurrency() * 3 / 4, 1, 12);
        if (const char *e = std::getenv("SATLIGHTSIM_STORM_THREADS")) nThreads = std::clamp(std::atoi(e), 1, 64);
        stormCatalog->setBuildThreads(nThreads);
    }
    const uint64_t key = stormEnvHash() ^ (stormObjects ? 0x9E3779B97F4A7C15ull : 0ull);
    if (key != stormEnvKey)
    {
        wx::Env env;
        // The map's cover over ~100 km: the CPU's 1024 x 512 copy (~39 km a texel), 3 x 3 texels, remapped like the
        // shaders' coverage (clamp((b x Coverage - clear) / (full - clear))). The image IS the map frame.
        env.moisture = [this](const glm::dvec3 &d) -> float {
            if (earthCloudsCpu.empty()) return 0.5f;
            const double lon = std::atan2(d.y, d.x), lat = std::asin(std::clamp(d.z, -1.0, 1.0));
            const double u = (lon + glm::pi<double>()) / glm::two_pi<double>() * earthCloudsCpuW;
            const double v = (0.5 * glm::pi<double>() - lat) / glm::pi<double>() * earthCloudsCpuH;
            const int cx = (int)std::floor(u), cy = (int)std::floor(v);
            const float span = std::max(cv2CoverFull - cv2CoverClear, 1e-3f);
            float acc = 0.0f;
            for (int j = -1; j <= 1; ++j)
                for (int i = -1; i <= 1; ++i)
                {
                    const int x = ((cx + i) % earthCloudsCpuW + earthCloudsCpuW) % earthCloudsCpuW;
                    const int y = std::clamp(cy + j, 0, earthCloudsCpuH - 1);
                    const float b = earthCloudsCpu[(size_t)y * earthCloudsCpuW + x] / 255.0f;
                    acc += std::clamp((b * cv2Coverage - cv2CoverClear) / span, 0.0f, 1.0f);
                }
            return acc / 9.0f;
        };
        // Map frame -> Earth-fixed: undo the drift (cv2Drift turns Earth-fixed by +phase about the pole).
        const double rate = (double)cloudDriftRate, off = cloudDriftPhaseOffset;
        env.mapToEarth = [rate, off](const glm::dvec3 &d, double tt) -> glm::dvec3 {
            const double ph = rate * (tt - kCloudDriftEpochS) + off;
            const double c = std::cos(ph), s = std::sin(ph);
            return glm::dvec3(d.x * c + d.y * s, -d.x * s + d.y * c, d.z);
        };
        env.land = [this](const glm::dvec3 &e) -> float {
            if (oceanMaskCpu.empty()) return 0.3f;
            const double lat = std::asin(std::clamp(e.z, -1.0, 1.0)), lon = std::atan2(e.y, e.x);
            return 1.0f - oceanFraction(lat, lon, 30000.0, 1);
        };
        env.landAt = [this](double lat, double lon) -> float {   // = env.land at (asin(z), atan2(y, x))
            if (oceanMaskCpu.empty()) return 0.3f;
            return 1.0f - oceanFraction(lat, lon, 30000.0, 1);
        };
        env.sunEarth = [](double tt) -> glm::dvec3 {
            const glm::dvec3 si = sunDirEciAt(tt);
            const double g = earthRotationAngle(tt);
            return glm::normalize(glm::dvec3(si.x * std::cos(g) + si.y * std::sin(g),
                                             -si.x * std::sin(g) + si.y * std::cos(g), si.z));
        };
        wx::Settings s;
        s.frequency = stormObjects ? std::max(stormFrequency, 0.0f) : 0.0f;
        s.towerRadiusM = stormTowerRadiusKm() * 1000.0f;
        if (stormCellsOn())
        {
            wx::CellRules cr;
            stormCellRules(cr);
            for (const wx::Recording &q : cr.recs) s.cellLifeS = std::max(s.cellLifeS, 1.12f * cr.pace * q.life);
            if (cr.mix) s.loneLookS = (float)wx::Catalog::kMaxLifeS;
        }
        s.lifeScale = std::max(stormLifeScale, 0.05f);
        s.anvilFormS = std::clamp(stormAnvilFormMin, 1.0f, 240.0f) * 60.0f;
        s.anvilLingerS = std::clamp(stormAnvilDecayMin, 1.0f, 240.0f) * 60.0f;
        s.singleAnvils = (int)std::lround(std::clamp(stormSingleAnvils, 0.0f, 2.0f));
        s.lineGapBins = (int)std::lround(std::clamp(stormComplexGap, 0.0f, 8.0f));
        s.towerRiseS = std::clamp(stormTowerRiseMin, 0.0f, 120.0f) * 60.0f;
        s.lineFrequency = std::max(stormComplexes, 0.0f);
        s.cycloneFrequency = stormObjects ? std::max(stormCyclones, 0.0f) : 0.0f;
        stormCatalog->configure(env, s, stormClim.get(), key);
        wxScoutEnv = env;          // (the Weather window's forward search runs a second catalog configured alike)
        wxScoutSettings = s;
        wxScoutSettings.loneLookS = 0.0f;   // (it asks for no cells)
        stormEnvKey = key;
        stormUploadedT = -1e300;
    }
    // Time running faster than ~2 h a frame (1 week/s and up): each frame is a new set of storms (dozens of new spawn
    // bins a frame, 17-45 ms of this function in hitch_check's ladder), random from frame to frame at that pace. Hidden
    // while it lasts; a single jump (one big step) still computes them.
    {
        const double step = std::fabs(t - stormLastFrameT);
        stormLastFrameT = t;
        stormFastFrames = step > 7200.0 ? stormFastFrames + 1 : 0;
        if (stormFastFrames >= 2)
        {
            static_cast<uint32_t *>(stormMapped)[0] = 0u;
            reinterpret_cast<uint32_t *>(static_cast<char *>(stormMapped) + kShieldHeadOffset)[0] = 0u;
            reinterpret_cast<uint32_t *>(static_cast<char *>(stormMapped) + kCycHeadOffset)[0] = 0u;
            ctx_->mirrorDirty(stormMapped, 0, 16);
            ctx_->mirrorDirty(stormMapped, kShieldHeadOffset, 16);
            ctx_->mirrorDirty(stormMapped, kCycHeadOffset, 16);
            stormTowers.clear();
            stormShields.clear();
            stormCyclonesNow.clear();
            cv2FlowVortices.clear();
            stormGpuTowers.clear();
            stormGpuShields.clear();
            stormStats.towers = stormStats.shields = stormStats.cyclones = 0;
            stormUploadedT = -1e300;
            return;
        }
    }
    {
        const int idxKey = (stormIndexTight ? 1 : 0) + 2 * stormShieldBinsAB;
        static int lastIdxKey = -1;
        if (idxKey != lastIdxKey) { lastIdxKey = idxKey; stormUploadedT = -1e300; }   // (the index's layout changed)
        // (The cyclones' shape sliders and the arm cirrus change what is uploaded: re-upload while paused too.)
        const float shapeKey[] = {stormCycArms, stormCycTightness, stormCycArmSpeed, stormCycMinorSwirls, stormCycDeckSpiral,
                                  stormCycOutflow, stormCycStreaks, stormCycSpiralAB ? 1.0f : 0.0f, stormArmCirrus,
                                  cv2HurrEyewall, cv2StormMass,   // (the eyewall towers' fade, below)
                                  stormMoat, stormMoatWidthKm, stormMoatFrequency};   // (a moat widens its storm's reach, 2026-11-10)
        static float lastShapeKey[std::size(shapeKey)] = {-1.0f};
        if (std::memcmp(shapeKey, lastShapeKey, sizeof(shapeKey)) != 0)
        {
            std::memcpy(lastShapeKey, shapeKey, sizeof(shapeKey));
            stormUploadedT = -1e300;
        }
    }
    // cellsOn: the storms' cells come from the recordings' timetable (Catalog::cellsAt): where they stand, how strong they are now.
    // The recordings and the congestus storms share it, so a storm stands, rains and flashes at the same places in both.
    // recsOn: they are also drawn from the recordings. mixOn: the lone storms are (Tower::lone), the others by the congestus storms' map.
    const bool cellsOn = stormCellsOn(), recsOn = stormModelNow() == 2u, mixOn = stormMixOn();
    // Which storms are drawn from recordings depends on where the eye is (CellRules::farM): with the time standing still the list
    // is made again once the eye has moved a third of its margin past the horizon, or risen. Without this a storm travelled to
    // while paused was not there.
    bool eyeMoved = false;
    if (recsOn && t == stormUploadedT)
    {
        wx::CellRules cr;
        stormCellRules(cr);
        const double km = std::acos(std::clamp(glm::dot(cr.eye, stormCellEye_), -1.0, 1.0)) * 6371.0;
        eyeMoved = km > 50.0 || std::fabs(cr.farM - stormCellFar_) > 50e3;
        if (km > 300.0)   // (the weather cube holds the storms by their strength, which the recordings set)
            for (double &b : cv2WxBakedT)
                b = -1e30;
    }
    if (t == stormUploadedT && !eyeMoved)
    {
        stormVolCells();   // (the atlas goes on filling, and the eye moves)
        return;            // paused: nothing moved
    }
    // A phone without the volumetric clouds: only the weather map reads the storms, whose texels are kilometres wide.
    if (phone::active() && cloudsV2Off() && (std::fabs(t - stormUploadedT) < 2.0 ||
                                             (std::fabs(t - stormUploadedT) < 900.0 && std::chrono::duration<double>(t0 - stormUploadedWall_).count() < 0.25)))
        return;
    stormUploadedWall_ = t0;
    // The weather cube carries each storm's own cloud (cloud_v2_weather.comp stormStamp) and re-bakes a face at a time
    // as time runs; after a jump (or the first upload: the load-time bake had no towers) every face is stale at once.
    if (std::fabs(t - stormPrevUploadT) > 900.0)
        for (double &b : cv2WxBakedT)
            b = -1e30;
    // (flowmaps, 2026-11-10: the cyclone flow maps' clocks advance by this upload's step; a jump of hours is a jump.)
    const double flowDt = std::clamp(t - stormPrevUploadT, -86400.0, 86400.0);
    stormPrevUploadT = t;
    stormUploadedT = t;
    // Sections of this function (local splits: fprof::mark would move recordCompute's own rc.seg splits).
    auto splitT = std::chrono::steady_clock::now();
    auto split = [&splitT](const char *name) {
        const auto now = std::chrono::steady_clock::now();
        fprof::add(name, std::chrono::duration<float, std::milli>(now - splitT).count());
        splitT = now;
    };
    std::vector<const wx::Storm *> stormsNow;
    stormCatalog->stormsAt(t, stormsNow);
    wx::CellRules cellRules;
    if (cellsOn)
    {
        stormCellRules(cellRules);
        stormCellEye_ = cellRules.eye;
        stormCellFar_ = cellRules.farM;
        stormCatalog->cellsAt(t, stormsNow, cellRules, stormTowers);
    }
    else
    {
        stormCatalog->towersAt(t, stormsNow, stormTowers);
        for (wx::Tower &T : stormTowers) T.body = T.strength * T.heightCap;
    }
    stormSwirls_.clear();
    stormOrganisedNow.clear();
    for (const wx::Storm *S : stormsNow)
        if (S->kind != wx::StormKind::AirMass && S->kind != wx::StormKind::Tropical)
            stormOrganisedNow.push_back({S->id, glm::normalize(S->centreAt(t))});
    // Tropical cyclones: their eyewall and inner-band towers join the list (Earth-fixed tracks, in the map frame now).
    stormCatalog->cyclonesAt(t, stormCyclonesNow);
    const wx::CycloneShape cycShape = cycloneShape();
    wx::applyCycloneShape(stormCyclonesNow, cycShape);   // (arms, tightness, speed: before the band towers stand on them)
    stormCatalog->cycloneTowersAt(t, stormCyclonesNow, stormTowers);
    if (cellsOn)
    {
        if (recsOn) wx::Catalog::cycloneCellsAt(t, cellRules, stormTowers);
        for (wx::Tower &T : stormTowers)
        {
            if (!recsOn && T.kind == wx::StormKind::Tropical)
            {
                T.body = T.strength;
                T.rain = glm::vec4(glm::vec3(T.dir), glm::smoothstep(0.35f, 0.8f, T.strength));
                T.rainR = 600.0f * stormTowerRadiusKm() * (0.7f + 0.6f * T.size);
                continue;
            }
            float vig = 0.0f, reach = 0.0f, trunk = 0.0f;
            if (!stormCellState(T, vig, reach, trunk)) continue;
            // A supercell's swirl, under the trunk its tornado stands under. Where the congestus storms' map draws the cell, its tower
            // stands there too.
            if (T.kind == wx::StormKind::Supercell)
            {
                float up = 0.0f;
                const glm::dvec3 m = stormMeso(T, up);
                stormSwirls_.push_back({m, up, T.size, T.strength * vig * T.share, T.seed});
            }
            if (!recsOn && !(mixOn && T.lone))
            {
                // Its cloud outlives its updraft: it grows with the recording's and sinks over the last half of it.
                const float life = std::max(cellRules.recs[T.rec].life, 1.0f), grown = std::max(cellRules.recs[T.rec].grown, 1.0f);
                T.body = T.strength * T.share * glm::smoothstep(0.0f, 1.0f, T.recT / grown) * (1.0f - glm::smoothstep(0.5f, 0.97f, T.recT / life));
                // Its rain falls where the recorded storm's falls, trailing off downwind of its core on the way down (cv2VolWalk).
                const glm::vec4 r = stormCellRain(T);
                const glm::dvec3 d = glm::normalize(T.dir), sh(T.shear), ex = glm::normalize(sh - d * glm::dot(sh, d));
                const double rx = (r.x - 0.35 * 500.0) * T.across, ry = (T.mirror ? -1.0 : 1.0) * r.y * T.across;
                T.rain = glm::vec4(glm::vec3(glm::normalize(d * 6371000.0 + ex * rx + glm::cross(d, ex) * ry)), r.w);
                T.rainR = r.z * T.across;
                if (mixOn && T.kind == wx::StormKind::AirMass) T.body *= 0.8f;   // (a weak storm by itself beside the recorded ones: a moderate tower)
                if (T.kind == wx::StormKind::Supercell) T.dir = stormSwirls_.back().dir;
                T.rec = -1;
            }
            if (T.kind != wx::StormKind::Tropical) T.strength *= vig * T.share;
            T.heightCap = 1.0f;
        }
        // How often a storm flashes is set per tower of the catalog (cloud_v2_lightning.comp kCv2KindRate, the Weather window's
        // estimate): its cells share what its towers would make now. A line's cells made three times that, a cluster's a half.
        const auto act = [](float s) { return glm::smoothstep(0.35f, 0.75f, s); };
        std::unordered_map<uint64_t, glm::vec2> fl;   // x its towers', y its cells'
        for (const wx::Tower &T : stormTowers)
            if (T.role >= 1.0f && T.kind != wx::StormKind::Tropical) fl[T.stormId].y += act(T.strength);
        for (const wx::Storm *S : stormsNow)
        {
            const auto it = fl.find(S->id);
            if (it == fl.end() || it->second.y <= 0.0f) continue;
            for (int k = 0; k < (int)S->towerCount; ++k)
            {
                float s = 0.0f, age = 0.0f, life = 0.0f, shift = 0.0f;
                uint32_t sd = 0;
                if (S->towers[k].role >= 1.0f && wx::Catalog::towerCycleAt(S->towers[k], t - S->t0, s, age, life, sd, shift)) it->second.x += act(s);
            }
        }
        for (wx::Tower &T : stormTowers)
            if (const auto it = fl.find(T.stormId); it != fl.end() && T.role >= 1.0f && T.kind != wx::StormKind::Tropical)
                T.flash = std::clamp(it->second.x / std::max(it->second.y, 0.05f), 0.0f, 4.0f);
    }
    const auto tCat = std::chrono::steady_clock::now();
    split("storms.catalog");

    // Strongest first: past the buffer's capacity the weakest go, and a crowded bin keeps its strongest.
    // (A recorded cell past its strength still spreads an anvil: it ranks as a weak tower, not as nothing.)
    const auto rank = [](const wx::Tower &a) { return a.rec >= 0 ? std::max(a.strength, 0.25f + 0.1f * a.share) : std::max(a.strength, 0.5f * a.body); };
    std::sort(stormTowers.begin(), stormTowers.end(), [&](const wx::Tower &a, const wx::Tower &b) {
        if (mixOn && (a.rec >= 0) != (b.rec >= 0)) return a.rec >= 0;   // (cv2VolWalk reads a bin's list up to the last recorded one)
        const float ra = rank(a), rb = rank(b);
        if (ra != rb) return ra > rb;
        return a.strength != b.strength ? a.strength > b.strength
                                        : (a.stormId != b.stormId ? a.stormId < b.stormId : a.towerIndex < b.towerIndex);
    });
    // (The congestus storms' map keeps its levels in the last cells' records: SatelliteSim::stormMapCells.)
    const uint32_t nT = (uint32_t)std::min<size_t>(stormTowers.size(), kStormMaxTowers - (stormMapOn() ? 6u : 0u));
    stormRecCells_ = mixOn ? (uint32_t)std::count_if(stormTowers.begin(), stormTowers.begin() + nT, [](const wx::Tower &a) { return a.rec >= 0; }) : 0u;
    split("storms.sort");
    {
        const StormStats prev = stormStats;
        stormStats = {};
        stormStats.envBins = prev.envBins;
        stormStats.envEntries = prev.envEntries;
        stormStats.envTruncated = prev.envTruncated;
        stormStats.envLost = prev.envLost;
        stormStats.lineSystems = stormCatalog->stats().lineSystemsAlive;
    }
    stormStats.dropped = (int)(stormTowers.size() - nT);

    // The reach of a tower (cv2ColumnSigma): its widest head (flare), blown downwind, the lean over the full span,
    // the anvil hang's footprint and the storm cumulus round it, padded 6% for the sampled bin bounds below.
    const double Rb = (double)stormTowerRadiusKm() * 1000.0;
    const double flare = std::max((double)std::clamp(cv2CbFlare, 0.5f, 3.0f), 1.0);
    const double drift = std::clamp((double)cv2CbHeadDriftKm, 0.0, 30.0) * 1000.0;
    const double span = std::max((double)(cv2Types[4].alt.y - cv2Types[4].alt.x), 0.0);
    const double cuReach = (double)stormCumulusReachKm() * 1000.0;

    // The tight listing (2026-10-27, clouds_v2.storm_index_tight): a bin only where the tower's reach / the shield's
    // capsule can touch it, not every bin of the disc's bounding rectangle.
    // (clouds_v2.storm_shield_bins_ab 64: the old shield bins, an A/B; the shaders read the count from the head.)
    const uint32_t shieldBinsN = stormShieldBinsAB == 64 ? 64u : kShieldBinsPerFace;
    const uint32_t towerBinsN = kStormBinsPerFace;
    const bool tight = stormIndexTight;
    if (tight) { binGeom(towerBinsN); binGeom(shieldBinsN); }
    auto *head = static_cast<uint32_t *>(stormMapped);
    auto *dst = reinterpret_cast<GpuStormTower *>(static_cast<char *>(stormMapped) + kStormTowersOffset);
    stormEntries.clear();      // (key, tower) pairs, towers strongest first
    stormGpuTowers.resize(nT);
    // Each cyclone's eyewall share (the storm mass draws its eyewall: its ring of towers leaves the march; below).
    std::vector<std::pair<uint64_t, float>> cycHide;
    for (const wx::CycloneState &c : stormCyclonesNow)
        if (c.c != nullptr && c.eyeR > 0.0f)
            cycHide.push_back({c.c->id, std::clamp(cv2HurrEyewall, 0.0f, 1.0f) * std::clamp(cv2StormMass, 0.0f, 1.0f)
                                            * (float)glm::smoothstep(0.2, 0.6, (double)c.eyeR / (0.45 * std::max((double)c.rmw, 2000.0)))});
    parallelEntries(stormCatalog.get(), nT, tight ? 384u : 4096u, stormEntries, [&](uint32_t i, std::vector<StormEntry> &ents) {
        const wx::Tower &tw = stormTowers[i];
        const glm::dvec3 d = glm::normalize(tw.dir);
        const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), d) + glm::dvec3(1e-12, 0, 0));
        const glm::dvec3 north = glm::cross(d, east);
        const glm::dvec3 sh(tw.shear);
        const double bearing = std::atan2(glm::dot(sh, north), glm::dot(sh, east));
        const double Rc = Rb * (0.7 + 0.6 * tw.size) * (0.75 + 0.25 * tw.role);
        // The anvil grows with the storm (2026-10-22): a young head is narrow and stands over its tower; over the
        // ~45 minutes after the tower has grown it spreads and is blown downwind, an organised storm's (multicell,
        // supercell) furthest. The flared head IS the anvil (cv2ColumnSigma), so this is its size.
        const double mature = glm::smoothstep(0.0, 2700.0, (double)tw.age - (double)tw.growS);
        const double kindK = tw.kind == wx::StormKind::Supercell ? 1.35
                           : (tw.kind == wx::StormKind::Multicell || wx::isLineSystem(tw.kind)) ? 1.1
                           : tw.kind == wx::StormKind::Tropical ? 1.0 : 0.85;
        const double hs = (double)(stormHash(tw.seed ^ 0xA5A5A5A5u) & 0xFFFFu) / 65535.0;   // this storm's own spread
        double anvilK = std::max(1.0 / flare, (0.65 + (0.55 + 0.5 * hs) * mature) * kindK);
        // The head spreads over the "Anvil formation time" from the moment it starts to flare (2026-11-03, issue
        // 20261030_210137): it flared at 0.65+ of its width as the tower's strength crossed 0.42 -> 0.6, ~3 sim min,
        // with the anvil plate under it (cv2ColumnSigma's 'near', sized by the reach that follows anvilK): at 5 min/s
        // the anvil popped in within a frame or two. From 1 / flare (no flare: the head as wide as the tower), on the
        // shield's ramp (wx::Catalog::shieldsAt), so the head and the shield it feeds spread together.
        // The spread rides in the GPU tower's c.z with anvilK (cv2_storms.glsl cv2TowerSpread): it also scales the plate.
        double spread = 1.0;
        {
            const double g = std::clamp((double)tw.flareAge / std::max(60.0, (double)stormAnvilFormMin * 60.0), 0.0, 1.0);
            spread = g * (0.6 + 0.4 * g);
            anvilK = 1.0 / flare + (anvilK - 1.0 / flare) * spread;
        }
        double driftK = (0.25 + (0.9 + 0.8 * hs) * mature) * kindK;
        // A cyclone's towers do not flare: its anvil is the central dense overcast (a shield, cycloneShieldsAt). With
        // flared ~40-km heads every eyewall tower reached across the whole eye and eyewall (reach ~60 km), so every
        // sample there walked a full bin of towers: 16-19 ms of the cloud march from 12 km in the eye at Medium.
        // Measured (Medium, Rosa 2036-09-10, cloud bucket): 12 km in the eye 15.2 -> 12.5 ms, sea level 8.0 -> 6.5.
        if (tw.kind == wx::StormKind::Tropical) { anvilK = 1.0 / flare; driftK = 0.25; spread = 1.0; }
        double reach = 1.06 * std::max(Rc * 1.3 * flare * anvilK + drift * driftK + Rc * 0.6 + 0.25 * (double)cv2Lean * span,
                                       1.1 * Rc + cuReach) + 1000.0;
        // A storm with a MOAT (2026-11-10, issue_20261110_185127; clouds_v2.glsl cv2StormGeom, the same draw: the dominant
        // tower's seed hashed against "Storm moat frequency") reaches past its cumulus by "Storm moat width" too, or the
        // march's walk never sees the ring's outer part and every width was cut at the reach.
        if (stormMoat > 0.0f && tw.role > 0.9f && stormMoatWidthKm > 0.0f && tw.kind != wx::StormKind::Tropical)
        {
            const uint32_t sd = tw.seed * 747796405u + 2891336453u;
            if ((double)(sd >> 8) / 16777216.0 < (double)std::clamp(stormMoatFrequency, 0.0f, 1.0f))
                reach = std::max(reach, 1.06 * (1.15 * Rc + std::max(cuReach, 0.5 * Rc) + std::clamp((double)stormMoatWidthKm, 0.0, 60.0) * 1000.0)
                                        + 1000.0);
        }
        if (float vig, rc, tr; (recsOn || mixOn) && stormCellState(tw, vig, rc, tr))
            reach = 1.02 * std::max((double)rc, (double)tr + cuReach + 500.0) + 500.0;
        // (The congestus storms' map reads a cell as a hill of strength, cloud_v2_stormmap.comp cgStrength: to its foot.)
        else if (cellsOn && tw.kind != wx::StormKind::Tropical)
        {
            reach = 1.9 * (Rb * (1.0 + 0.9 * tw.size) * (0.7 + 0.3 * tw.role) + 1500.0);
            if (tw.rain.w > 0.0f)
                reach = std::max(reach, glm::length(glm::dvec3(glm::vec3(tw.rain)) - d) * 6371000.0 + 1.5 * tw.rainR + 200.0);
        }
        // The storm's KIND rides in the reach (2026-11-22, the lightning-rate request): the reach is rounded UP to a
        // multiple of 8 m and the kind (wx::StormKind, 0..5) added, so int(c.x) & 7 is the kind and the reach is at most
        // 13 m longer (it only has to cover the tower; the bins below are listed with the same number). Only the
        // lightning pass reads it (cloud_v2_lightning.comp: a kind's flash rate and cloud-to-ground share); the cloud
        // shaders take c.x as the reach it is.
        reach = 8.0 * std::ceil(reach / 8.0) + (double)std::min((int)tw.kind, 7);
        GpuStormTower g;
        g.a = glm::vec4(glm::vec3(d), tw.strength);
        // The overshooting top PULSES (issue 20261105_201719): an overshooting core (overshoot > 0.6, cv2StormGeom's swell)
        // pushes its top through the lid and lets it settle back, again and again over its life, each tower on its own
        // 10-20 sim min cycle; between pushes it sits at the lid. Continuous in the tower's age: nothing pops in.
        float overshoot = tw.overshoot;
        if (overshoot > 0.6f)
        {
            const double hp = (double)(stormHash(tw.seed ^ 0x5EED0517u) & 0xFFFFu) / 65535.0;
            const double period = 600.0 + 600.0 * hp;
            const double s = 0.5 - 0.5 * std::cos(6.283185307 * ((double)tw.age / period + hp * 7.0));
            overshoot = 0.6f + (overshoot - 0.6f) * (float)s;
        }
        g.b = glm::vec4(tw.role, tw.size, overshoot, (float)bearing);
        uint32_t seedBits = tw.seed;
        float seedF;
        std::memcpy(&seedF, &seedBits, 4);
        // c.w packs the drawn height cap with driftK (< 4) likewise: driftK + 4 x round((1 - cap) x 1000) (cv2TowerDriftK /
        // cv2TowerHeightCap; a grown tower's c.w is its plain driftK). wx::Tower::heightCap: the top climbs over the
        // "Tower growth time" instead of the ~3 sim min its strength took through the height's smoothstep.
        const double cap = (tw.kind == wx::StormKind::Tropical) ? 1.0 : std::clamp((double)tw.heightCap, 0.0, 1.0);
        g.c = glm::vec4((float)reach, seedF, (float)(std::min(anvilK, 7.99) + 8.0 * std::round((1.0 - spread) * 1000.0)),
                        (float)(std::min(driftK, 3.99) + 4.0 * std::round((1.0 - cap) * 1000.0)));
        stormGpuTowers[i] = g;   // the envelope index's copy is made from these (buildStormEnvIndex)
        // An eyewall tower under the storm mass's own eyewall (2026-11-08, issue_20261108_173906; clouds_v2.glsl cv2LowA "THE
        // EYEWALL", the same ramp on the eye's size): faded out of the march's copy (its column a cylinder standing in the
        // wall), not listed once gone. The bake's envelope copy above keeps it: its rain, the stamp and the lightning stay.
        float hideK = 0.0f;
        if (tw.kind == wx::StormKind::Tropical && tw.role >= 0.99f)
            for (const auto &h : cycHide)
                if (h.first == tw.stormId) hideK = h.second;
        if (hideK > 0.0f) g.a.w = tw.strength * (1.0f - hideK);
        // ...and what is left of it stands UNDER the CDO (2026-11-15, issue_20261115_154546 "Hurricane eyewall cloud poofs"):
        // fading the strength did not lower it (the height saturates at strength 0.6), so at a partial "Hurricane eyewall" x
        // "Storm mass" the ring's heads reached the lid and swelled through the CDO's plate as bright mounds seen from orbit.
        // The march's copy is drawn to kCycWallCap of the Cb's height (cv2StormGeom's hK: no flared head, no overshooting
        // swell; ~3 km under the lid in the tropics); seen from below and inside the eyewall the towers are still there.
        if (tw.kind == wx::StormKind::Tropical && tw.role >= 0.99f)
        {
            constexpr double kCycWallCap = 0.8;
            g.c.w = (float)(std::min(driftK, 3.99) + 4.0 * std::round((1.0 - kCycWallCap) * 1000.0));
        }
        dst[i] = g;
        const bool drawn = tw.rec >= 0 && (recsOn || mixOn);
        if (cellsOn && !recsOn && !drawn && std::max(tw.strength, tw.body) <= 0.004f) return;   // (over, or not begun)
        if (recsOn ? tw.rec < 0 : hideK >= 0.98f) return;   // (recorded storms: a tower past the horizon is not drawn)
        // A recorded cell's anvil stands downwind of its axis: a disc round the axis held up to four times the area its cloud covers,
        // and every sample in a bin walks all of the bin's cells. Kept to where its cloud, trunk and rain stand: 544 bins and 1709
        // entries for 778 and 2557 over lines of storms from orbit (the march 0.1-0.2 ms less, the same picture).
        if (StormCellArea ar; tight && drawn && stormCellArea(tw, ar))
            listStormBins(ar.at, ar.r + 300.0, i, towerBinsN, ents,
                          KeepCell{d, ar.x, ar.y, ar.cx, ar.cy, ar.half, ar.disc, ar.discs, kReW / ar.scale});
        else if (tight)
            listStormBins(d, reach, i, towerBinsN, ents, KeepDisc{d, reach / kReW + 60.0 / kReW});
        else
            listStormBins(d, reach, i, towerBinsN, ents);
    });
    split("storms.towerBins");
    auto *list = reinterpret_cast<uint32_t *>(static_cast<char *>(stormMapped) + kStormListOffset);
    const StormIndexStats ix = fillStormIndex(stormEntries, stormTable, stormTableUsed, stormCounts, kStormTableSize,
                                              kStormListSize, cellsOn ? (recsOn ? 31u : 63u) : kStormMaxPerBin, list,
                                              reinterpret_cast<glm::uvec2 *>(static_cast<char *>(stormMapped) + kStormTableOffset));
    const uint32_t bins = ix.bins, entries = ix.entries, truncated = ix.truncated, lost = ix.lost, start = ix.used;
    head[0] = nT;
    head[1] = bins;
    head[2] = start;
    head[3] = stormRecCells_;
    // (Frames in flight: what changed reaches the GPU at the start of the frame's work.)
    ctx_->mirrorDirty(stormMapped, 0, kStormTowersOffset + 48ull * nT);
    ctx_->mirrorDirty(stormMapped, kStormTableOffset, 8ull * kStormTableSize);
    ctx_->mirrorDirty(stormMapped, kStormListOffset, 4ull * start);
    const auto tIdx = std::chrono::steady_clock::now();
    split("storms.towerIndex");

    // The anvil shields (2026-10-23): one per storm, alive or lingering. Listed in every coarse bin their capsule
    // touches (the disc round the spine's middle that holds it).
    {
        wx::ShieldParams sp;
        sp.headRadiusM = (float)(Rb * flare * 1.15);
        sp.headDriftM = (float)drift;
        stormCatalog->shieldsAt(t, stormsNow, sp, stormShields);
        stormCatalog->cycloneShieldsAt(t, stormCyclonesNow, stormShields, stormArmCirrus, &cycShape);   // their central dense overcast
        std::sort(stormShields.begin(), stormShields.end(), [](const wx::Shield &a, const wx::Shield &b) {
            return a.strength != b.strength ? a.strength > b.strength : a.stormId < b.stormId;
        });
        // (A recorded cell carries its own anvil: a shared shield is left to the line systems and the hurricanes.)
        if (recsOn)
            stormShields.erase(std::remove_if(stormShields.begin(), stormShields.end(), [](const wx::Shield &s) {
                return s.kind != wx::StormKind::Tropical && !wx::isLineSystem(s.kind); }), stormShields.end());
        // (The congestus storms have no anvil: a hurricane's overcast alone. What the others leave in the high air goes to the shaders
        // after the shields, strength -1 - s: cv2OutflowAt thickens the cirrus there. A recorded lone storm has its own ice.)
        std::vector<wx::Shield> outflow;
        if (stormMapOn() && !recsOn)
        {
            std::unordered_set<uint64_t> lone;
            if (mixOn)
                for (const wx::Storm *S : stormsNow)
                    if (stormCatalog->standsAlone(*S)) lone.insert(S->id);
            for (const wx::Shield &s : stormShields)
                if (s.kind != wx::StormKind::Tropical && s.strength > 0.0f && !lone.count(s.stormId)) outflow.push_back(s);
            std::stable_sort(outflow.begin(), outflow.end(), [](const wx::Shield &a, const wx::Shield &b) { return a.strength > b.strength; });   // (cv2OutflowAt stops once full)
        }
        if (!recsOn && stormMapOn())
            stormShields.erase(std::remove_if(stormShields.begin(), stormShields.end(), [](const wx::Shield &s) {
                return s.kind != wx::StormKind::Tropical; }), stormShields.end());
        const size_t nReal = stormShields.size();
        stormShields.insert(stormShields.end(), outflow.begin(), outflow.end());
        const uint32_t nS = (uint32_t)std::min<size_t>(stormShields.size(), kShieldMax);
        auto *sdst = reinterpret_cast<GpuStormShield *>(static_cast<char *>(stormMapped) + kShieldsOffset);
        stormGpuShields.resize(nS);
        shieldEntries.clear();
        parallelEntries(stormCatalog.get(), nS, tight ? 384u : 4096u, shieldEntries, [&](uint32_t i, std::vector<StormEntry> &ents) {
            const wx::Shield &s = stormShields[i];
            GpuStormShield g;
            g.a = glm::vec4(glm::vec3(s.a), s.strength);
            // (b.w's fraction: the storm's seed in 64ths, for the anvil outline's wander (cv2ShieldAtR, storm-above
            // 2026-11-05); the shields are re-sorted by strength every frame, so their index is not an identity.
            // The radius loses < 1 m.)
            g.b = glm::vec4(glm::vec3(s.b), std::floor(s.rB)
                            + ((float)((s.stormId * 0x9E3779B97F4A7C15ull) >> 58) + 0.5f) * (1.0f / 64.0f));
            // (c.w: a line system's rain share + 2 x its bow in whole km: cloud_v2_weather.comp stormStamp unpacks it.)
            g.c = glm::vec4(s.rA, s.thick, s.age01,
                            s.lineK > 0.0f ? std::min(s.rain, 0.999f) + 2.0f * std::round(s.bowM / 1000.0f) : s.rain);
            // The convective line's distance ahead of the spine (line systems: the spine sits 45% of the trail behind
            // it; rA = 0.55 trail + the tower radius).
            const float front = s.lineK > 0.0f ? 0.45f / 0.55f * std::max(s.rA - (float)Rb, 0.0f) : 0.0f;
            g.d = glm::vec4(s.rear, s.kind == wx::StormKind::Tropical ? -std::max(s.eyeR, 1.0f) : front);
            if (s.spiral.w < 0.0f)   // a cyclone's upper deck: c.w < 0 the packed spiral, d.xyz its arms / pitch / phase
            {
                g.c.w = s.spiral.w;
                g.d = glm::vec4(s.spiral.x, s.spiral.y, s.spiral.z, -std::max(s.eyeR, 1.0f));
            }
            if (i >= nReal)   // (no rain, no line, no plate of its own)
            {
                g.a.w = -1.0f - s.strength;
                g.c.w = 0.0f;
                g.d.w = 0.0f;
            }
            sdst[i] = g;
            stormGpuShields[i] = g;
            const glm::dvec3 mid = glm::normalize(s.a + s.b);
            const double half = 0.5 * std::acos(std::clamp(glm::dot(s.a, s.b), -1.0, 1.0)) * kReW;
            // (The shader frays the outline out to 1.6 radii: cv2ShieldAt.)
            if (tight)
                listStormBins(mid, 1.03 * (half + 1.6 * std::max(s.rA, s.rB)) + 2000.0, i, shieldBinsN, ents,
                              KeepCapsule(glm::dvec3(glm::vec3(g.a)), glm::dvec3(glm::vec3(g.b)), (double)g.c.x / kReW,
                                          (double)g.b.w / kReW, 1.6 * 1.02, 1000.0 / kReW));
            else
                listStormBins(mid, 1.03 * (half + 1.6 * std::max(s.rA, s.rB)) + 2000.0, i, shieldBinsN, ents);
        });
        auto *slist = reinterpret_cast<uint32_t *>(static_cast<char *>(stormMapped) + kShieldListOffset);
        const StormIndexStats sx = fillStormIndex(shieldEntries, shieldTable, shieldTableUsed, stormCounts, kShieldTableSize,
                                                  kShieldListSize, kShieldMaxPerBin, slist,
                                                  reinterpret_cast<glm::uvec2 *>(static_cast<char *>(stormMapped) + kShieldTableOffset));
        auto *shead = reinterpret_cast<uint32_t *>(static_cast<char *>(stormMapped) + kShieldHeadOffset);
        shead[0] = nS;
        shead[1] = stormObjects ? shieldBinsN : 0u;   // (non-zero = on: the bins per face side, cv2ShieldAt)
        shead[2] = sx.bins;
        shead[3] = sx.used;
        stormShields.resize(nReal);
        stormStats.shields = (int)nReal;
        // The cyclones' records for the bake (centre where the low cloud reads the cube; the bands turn slowly).
        const uint32_t nC = (uint32_t)std::min<size_t>(stormCyclonesNow.size(), kCycloneMax);
        auto *cdst = reinterpret_cast<GpuStormCyclone *>(static_cast<char *>(stormMapped) + kCyclonesOffset);
        cv2FlowVortices.clear();
        for (uint32_t i = 0; i < nC; ++i)
        {
            const wx::CycloneState &c = stormCyclonesNow[i];
            const glm::dvec3 f = stormFlowedDir(c.map, t);
            GpuStormCyclone g;
            g.a = glm::vec4(glm::vec3(c.map), c.intensity01);
            g.b = glm::vec4(glm::vec3(f), c.c->hemi);
            g.c = glm::vec4(c.eyeR, c.cdoR, c.outerR, (float)c.bandRot);
            // (d.z: over land + 2 x round(1000 x tan pitch), 2026-11-03: the pitch follows "Hurricane arm tightness".)
            g.d = glm::vec4(c.rmw, c.vmax, (c.overLand ? 1.0f : 0.0f) + 2.0f * std::round(1000.0f * c.tanPitch), c.arms);
            // THE FLOW MAP (2026-11-10, flowmaps; clouds_v2.glsl cv2CycFlowAt): x its clock (windows since the session
            // first saw it; mod 1024), y the window (s: the winding "Hurricane flow turns" over the texture's rate at the
            // RMW, 5 min .. 2 h), zw the centre's velocity through the NOISE frame (the map's: Rz(-drift) x its track
            // velocity, less the map's own drift under it), east and north at the centre (m/s): the storm lock's rate.
            {
                const double rate = (double)std::max(cv2HurrRotation, 0.0f) * (double)std::max(c.vmax, 5.0f)
                                  / (double)std::max(c.rmw, 2000.0f);
                const double P = std::clamp(6.2831853 * (double)std::max(cv2HurrFlowTurns, 0.05f) / std::max(rate, 1e-9),
                                            300.0, 7200.0);
                double &phase = cycFlowPhase[c.c ? c.c->seed : (uint32_t)i];
                phase = std::fmod(phase + flowDt / P + 1024.0, 1024.0);
                const double dr = cloudDriftPhase();
                const glm::dvec3 vE = c.motionEarth;
                const glm::dvec3 vM(vE.x * std::cos(dr) - vE.y * std::sin(dr), vE.x * std::sin(dr) + vE.y * std::cos(dr), vE.z);
                const glm::dvec3 a = c.map;
                const double cl = std::max(std::hypot(a.x, a.y), 1e-3);
                const glm::dvec3 eW(-a.y / cl, a.x / cl, 0.0), nW = glm::cross(a, eW);
                // map = Rz(+drift) earth (cv2Drift), so d(map)/dt = Rz(drift) v_earth + drift_rate (z x map): the map's
                // content moves west under the storm, the storm east through it.
                const glm::dvec3 vMap = vM + (double)cloudDriftRate * glm::dvec3(-a.y, a.x, 0.0) * kReW;
                // (x the lock share: as much of the motion as keeps the reach's fade band under ~0.5 of shear; the shader
                // took it per sample until the clean A/B, 2026-11-10.)
                const double lockK = std::min(1.0, 0.25 * (double)std::max(c.outerR, 1000.0f) / std::max(glm::length(vMap) * P, 1.0));
                g.e = glm::vec4((float)phase, (float)P, (float)(glm::dot(vMap, eW) * lockK), (float)(glm::dot(vMap, nW) * lockK));
            }
            cdst[i] = g;
            cv2FlowVortices.push_back({c.earth, c.map, c.motionEarth, c.rmw, c.vmax, c.outerR, c.c->hemi});
        }
        // THE MESOCYCLONES (2026-11-10, flowmaps, the user: "would be great for tornados"): each supercell's dominant tower
        // (where its tornado stands: stormMeso)
        // as a record after the cyclones (cv2CycHead.y counts both; the hurricane consumers read .x): the same flow map
        // on a 2-3 km RMW at 20-35 m/s (~1 turn in 6-10 min, cyclonic in the north), reach 5 RMW, no storm lock (the
        // tower object carries the storm's motion), the nearest to the eye in the records left.
        uint32_t nAll = nC;
        if (cv2HurrRotation > 0.0f && nC < kCycloneMax)
        {
            const double dr = cloudDriftPhase();
            const glm::dvec3 eE = glm::normalize(glm::dvec3(obsDir));
            const glm::dvec3 eyeMap(eE.x * std::cos(dr) - eE.y * std::sin(dr), eE.x * std::sin(dr) + eE.y * std::cos(dr), eE.z);
            if (!cellsOn)
                for (const wx::Tower &T : stormTowers)
                    if (T.kind == wx::StormKind::Supercell && T.role >= 0.99f)
                    {
                        float up = 1.0f;
                        const glm::dvec3 m = stormMeso(T, up);
                        stormSwirls_.push_back({m, up, T.size, T.strength, T.seed});
                    }
            std::vector<std::pair<double, const StormSwirl *>> cands;
            for (const StormSwirl &T : stormSwirls_)
                if (T.strength > 0.1f && T.up > 0.01f)
                    cands.push_back({std::acos(std::clamp(glm::dot(T.dir, eyeMap), -1.0, 1.0)), &T});
            std::sort(cands.begin(), cands.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
            for (const auto &cd : cands)
            {
                if (nAll >= kCycloneMax) break;
                const StormSwirl &T = *cd.second;
                const float rmw = 2500.0f * (0.7f + 0.6f * std::clamp(T.size, 0.0f, 1.0f));
                const float vmax = 20.0f + 15.0f * std::clamp(T.strength, 0.0f, 1.0f);
                const float hemi = T.dir.z >= 0.0 ? 1.0f : -1.0f;
                const double rate = (double)cv2HurrRotation * vmax / rmw;
                const double P = std::clamp(6.2831853 * (double)std::max(cv2HurrFlowTurns, 0.05f) / std::max(rate, 1e-9), 300.0, 7200.0);
                double &phase = cycFlowPhase[T.seed];
                phase = std::fmod(phase + flowDt / P + 1024.0, 1024.0);
                GpuStormCyclone g;
                g.a = glm::vec4(glm::vec3(T.dir), T.up);
                g.b = glm::vec4(glm::vec3(stormFlowedDir(T.dir, t)), hemi);   // (where the weather bake reads its cube for it)
                g.c = glm::vec4(0.0f, 0.0f, 5.0f * rmw, 0.0f);
                g.d = glm::vec4(rmw, vmax * T.up, 0.0f, 0.0f);   // (it winds up as the trunk comes, and down as it goes)
                g.e = glm::vec4((float)phase, (float)P, 0.0f, 0.0f);
                cdst[nAll++] = g;
                const glm::dvec3 earthDir(T.dir.x * std::cos(dr) + T.dir.y * std::sin(dr), -T.dir.x * std::sin(dr) + T.dir.y * std::cos(dr), T.dir.z);
                cv2FlowVortices.push_back({earthDir, T.dir, glm::dvec3(0.0), rmw, vmax * T.up, 5.0f * rmw, hemi});
            }
        }
        if (cycFlowPhase.size() > 64) cycFlowPhase.clear();   // (seasons' worth of dead storms: start the clocks over)
        reinterpret_cast<uint32_t *>(static_cast<char *>(stormMapped) + kCycHeadOffset)[0] = nC;
        reinterpret_cast<uint32_t *>(static_cast<char *>(stormMapped) + kCycHeadOffset)[1] = nAll;
        ctx_->mirrorDirty(stormMapped, kShieldHeadOffset, 16 + 64ull * nS);
        ctx_->mirrorDirty(stormMapped, kShieldTableOffset, 8ull * kShieldTableSize);
        ctx_->mirrorDirty(stormMapped, kShieldListOffset, 4ull * sx.used);
        ctx_->mirrorDirty(stormMapped, kCycHeadOffset, 16 + sizeof(GpuStormCyclone) * nAll);
        stormStats.cyclones = (int)nC;
        stormStats.shieldBins = (int)sx.bins;
        stormStats.shieldEntries = (int)sx.entries;
        stormStats.shieldTruncated = (int)sx.truncated;
    }

    stormVolCells();
    split("storms.shields");
    stormStats.towers = (int)nT;
    stormStats.bins = (int)bins;
    stormStats.entries = (int)entries;
    stormStats.truncated = (int)truncated;
    stormStats.lost = (int)lost;
    const auto tEnd = std::chrono::steady_clock::now();
    stormStats.cpuMs = std::chrono::duration<double, std::milli>(tEnd - t0).count();
    stormStats.msCatalog = std::chrono::duration<double, std::milli>(tCat - t0).count();
    stormStats.msTowerIndex = std::chrono::duration<double, std::milli>(tIdx - tCat).count();
    stormStats.msShields = std::chrono::duration<double, std::milli>(tEnd - tIdx).count();
}

// The ENVELOPE index for the weather bake's storm cloud field (cloud_v2_weather.comp stormStamp): every tower stronger
// than 0.05 listed out to cv2StormEnvRadius round where the low cloud reads the weather cube for it (the flowed map,
// clouds_v2.glsl cv2FlowDisp: the same constants, in double), with its own copy of the towers (a.xyz = that flowed
// axis), so the march's per-frame order cannot make its indices stale. Built only on a frame the bake runs (at most
// every ~45 s of sim time at 1x): ~1-2 ms.
// Where the low cloud reads the weather cube for a map-frame direction (clouds_v2.glsl cv2FlowDisp, the same constants,
// in double): the bake stamps a storm's own cloud there.
glm::dvec3 SatelliteSim::stormFlowedDir(const glm::dvec3 &wd, double t) const
{
    const double flowP = std::clamp((double)cv2FlowPeriodKm, 200.0, 20000.0) * 1000.0;
    const double flowX = std::clamp((double)cv2FlowWarp, 0.0, 0.1) * flowP;
    const double flowPh = (double)cv2WindMps * 0.3 * t / flowP;
    if (flowX <= 0.0) return wd;
    static const double kd[8][3] = {{0.62, 0.48, 0.62}, {-0.71, 0.30, 0.64}, {0.18, -0.93, 0.32}, {0.85, 0.21, -0.48},
                                    {-0.34, -0.55, -0.76}, {0.05, 0.77, -0.64}, {-0.90, -0.40, 0.17}, {0.44, -0.29, 0.85}};
    static const double ks[8] = {1.0, 1.13, 0.87, 1.31, 0.74, 1.52, 0.93, 1.21};
    static const double ph[8] = {0.3, 2.1, 4.4, 1.7, 5.6, 3.2, 0.9, 2.7};
    // The wave directions normalised once (the same expression: bit-identical; this runs for every tower and shield
    // end on each frame the envelope index is built).
    struct KDir
    {
        glm::dvec3 v[8];
        KDir()
        {
            for (int i = 0; i < 8; ++i) v[i] = glm::normalize(glm::dvec3(kd[i][0], kd[i][1], kd[i][2]));
        }
    };
    static const KDir kDir;
    const double k0 = glm::two_pi<double>() * kReW / flowP;
    const double phase = (flowPh - std::floor(flowPh)) * glm::two_pi<double>();
    glm::dvec3 g(0.0);
    for (int i = 0; i < 8; ++i)
    {
        const glm::dvec3 kv = kDir.v[i] * (k0 * ks[i]);
        g += kv * std::cos(glm::dot(kv, wd) + ph[i] + phase) / ks[i];
    }
    const glm::dvec3 v = glm::cross(wd, g) / (k0 * 2.0) * flowX;
    return glm::normalize(wd + v / kReW);
}

void SatelliteSim::buildStormEnvIndex()
{
    FPROF_SCOPE("buildStormEnvIndex");
    if (!stormMapped)
        return;
    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    if (stormEnvAsync && stormEnvJob.valid() && stormEnvJobT == tNow)
        return;   // started earlier this frame (startStormEnvJob)
    finishStormEnvIndex();
    if (stormEnvAsync && stormEnvHoldFrame)
        return;   // this frame uploads the previous (late) job's index; the next frame builds again
    if (stormEnvAsync)
        startStormEnvJob();
    else
    {
        const StormEnvDirty d = buildStormEnvIndexWork(false);
        stormEnvJobT = tNow, stormEnvJobSig = stormEnvSig();
        stormEnvJob = std::async(std::launch::deferred, [d] { return d; });
        finishStormEnvIndex();
    }
}

void SatelliteSim::startStormEnvJob()
{
    if (!stormMapped)
        return;
    finishStormEnvIndex();
    if (stormEnvHoldFrame)
        return;
    stormEnvJobT = (double)simDayJ2000 * 86400.0 + simSecInDay, stormEnvJobSig = stormEnvSig();
    stormEnvJob = std::async(std::launch::async, [this] { phone::Working work(phone::Work::Weather); return buildStormEnvIndexWork(true); });
}

void SatelliteSim::finishStormEnvIndex()
{
    if (!stormEnvJob.valid())
        return;
    FPROF_SCOPE("finishStormEnvIndex");
    const StormEnvDirty d = stormEnvJob.get();
    if (!stormMapped)
        return;
    stormEnvGpuT = stormEnvJobT, stormEnvGpuSig = stormEnvJobSig;
    ctx_->mirrorDirty(stormMapped, kStormEnvTowersOffset, 48ull * d.n);
    ctx_->mirrorDirty(stormMapped, kStormEnvTableOffset, 8ull * kStormEnvTableSize);
    ctx_->mirrorDirty(stormMapped, kStormEnvListOffset, 4ull * d.listUsed);
    ctx_->mirrorDirty(stormMapped, kShieldEnvOffset, 64ull * d.nS);
    ctx_->mirrorDirty(stormMapped, kShieldEnvTableOffset, 8ull * kShieldTableSize);
    ctx_->mirrorDirty(stormMapped, kShieldEnvListOffset, 4ull * d.shieldListUsed);
}

SatelliteSim::StormEnvDirty SatelliteSim::buildStormEnvIndexWork(bool own)
{
    StormEnvDirty dirty;
    const auto jobT0 = std::chrono::steady_clock::now();
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    auto flowed = [&](const glm::dvec3 &wd) -> glm::dvec3 { return stormFlowedDir(wd, t); };
    auto splitT = std::chrono::steady_clock::now();
    auto split = [&splitT](const char *name) {
        const auto now = std::chrono::steady_clock::now();
        fprof::add(name, std::chrono::duration<float, std::milli>(now - splitT).count());
        splitT = now;
    };
    auto *envTowers = reinterpret_cast<GpuStormTower *>(static_cast<char *>(stormMapped) + kStormEnvTowersOffset);
    stormEnvEntries.clear();
    const bool tight = stormIndexTight;
    if (tight) binGeom(kStormBinsPerFace);
    const uint32_t n =(uint32_t)std::min<size_t>(stormGpuTowers.size(), kStormMaxTowers);
    auto towerBody = [&](uint32_t i, std::vector<StormEntry> &ents) {
        GpuStormTower g = stormGpuTowers[i];
        const glm::dvec3 df = flowed(glm::normalize(glm::dvec3(glm::vec3(g.a))));
        g.a = glm::vec4(glm::vec3(df), g.a.w);
        envTowers[i] = g;
        if (g.a.w > 0.05f)
        {
            const double rr = 1.04 * (double)stormEnvRadius(g.c.x);
            if (tight)
                listStormBins(df, rr, i, kStormBinsPerFace, ents, KeepDisc{df, rr / kReW + 60.0 / kReW});
            else
                listStormBins(df, rr, i, kStormBinsPerFace, ents);
        }
    };
    if (own) ownThreadEntries(n, stormEnvEntries, towerBody);
    else parallelEntries(stormCatalog.get(), n, 256u, stormEnvEntries, towerBody);
    split("env.towerBins");
    auto *envList = reinterpret_cast<uint32_t *>(static_cast<char *>(stormMapped) + kStormEnvListOffset);
    const StormIndexStats ex = fillStormIndex(stormEnvEntries, stormEnvTable, stormEnvTableUsed, stormCounts,
                                              kStormEnvTableSize, kStormEnvListSize, kStormMaxPerBin, envList,
                                              reinterpret_cast<glm::uvec2 *>(static_cast<char *>(stormMapped) + kStormEnvTableOffset));
    dirty.n = n;
    dirty.listUsed = ex.used;
    stormStats.envBins = (int)ex.bins;
    stormStats.envEntries = (int)ex.entries;
    stormStats.envTruncated = (int)ex.truncated;
    stormStats.envLost = (int)ex.lost;

    split("env.towerIndex");
    // The shields' flowed copy (the line systems' stratiform rain is stamped where the low cloud reads it).
    auto *envShields = reinterpret_cast<GpuStormShield *>(static_cast<char *>(stormMapped) + kShieldEnvOffset);
    shieldEnvEntries.clear();
    const uint32_t nS = (uint32_t)std::min<size_t>(stormGpuShields.size(), kShieldMax);
    auto shieldBody = [&](uint32_t i, std::vector<StormEntry> &ents) {
        GpuStormShield g = stormGpuShields[i];
        const glm::dvec3 a = flowed(glm::normalize(glm::dvec3(glm::vec3(g.a))));
        const glm::dvec3 b = flowed(glm::normalize(glm::dvec3(glm::vec3(g.b))));
        g.a = glm::vec4(glm::vec3(a), g.a.w);
        g.b = glm::vec4(glm::vec3(b), g.b.w);
        envShields[i] = g;
        if (g.c.w <= 0.0f) return;   // only the raining (line-system) shields are stamped
        const glm::dvec3 mid = glm::normalize(a + b);
        const double half = 0.5 * std::acos(std::clamp(glm::dot(a, b), -1.0, 1.0)) * kReW;
        // + the clear air ahead of the line (100 km past the capsule, stormStamp).
        listStormBins(mid, 1.03 * (half + std::max(g.c.x, g.b.w)) + 100000.0 + 1000.0 * std::floor(0.5 * g.c.w), i,
                      kShieldEnvBinsPerFace, ents);   // (+ the line's bow)
    };
    if (own) ownThreadEntries(nS, shieldEnvEntries, shieldBody);
    else parallelEntries(stormCatalog.get(), nS, 256u, shieldEnvEntries, shieldBody);
    auto *senv = reinterpret_cast<uint32_t *>(static_cast<char *>(stormMapped) + kShieldEnvListOffset);
    const StormIndexStats sx = fillStormIndex(shieldEnvEntries, shieldEnvTable, shieldEnvTableUsed, stormCounts,
                                              kShieldTableSize, kShieldListSize, kShieldMaxPerBin, senv,
                                              reinterpret_cast<glm::uvec2 *>(static_cast<char *>(stormMapped) + kShieldEnvTableOffset));
    dirty.nS = nS;
    dirty.shieldListUsed = sx.used;
    split("env.shields");
    stormEnvJobMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - jobT0).count();
    return dirty;
}

nlohmann::json SatelliteSim::stormNearestJson(int n, float minStrength, float rangeKm, bool dominantOnly) const
{
    nlohmann::json out = nlohmann::json::array();
    const double ph = cloudDriftPhase();
    const double c = std::cos(ph), s = std::sin(ph);
    const glm::dvec3 oe = glm::normalize(glm::dvec3(obsDir));
    const glm::dvec3 oEast = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), oe) + glm::dvec3(1e-12, 0, 0));
    const glm::dvec3 oNorth = glm::cross(oe, oEast);
    struct Row { double dist; size_t i; glm::dvec3 e; };
    std::vector<Row> rows;
    for (size_t i = 0; i < stormTowers.size(); ++i)
    {
        const wx::Tower &tw = stormTowers[i];
        if (tw.strength < minStrength || (dominantOnly && tw.role < 1.0f)) continue;
        const glm::dvec3 d = glm::normalize(tw.dir);
        const glm::dvec3 e(d.x * c + d.y * s, -d.x * s + d.y * c, d.z);   // map frame -> Earth-fixed
        const double dist = std::acos(std::clamp(glm::dot(e, oe), -1.0, 1.0)) * kReW;
        if (dist > rangeKm * 1000.0) continue;
        rows.push_back({dist, i, e});
    }
    std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.dist < b.dist; });
    for (size_t k = 0; k < rows.size() && (int)k < n; ++k)
    {
        const wx::Tower &tw = stormTowers[rows[k].i];
        const glm::dvec3 &e = rows[k].e;
        const glm::dvec3 to = e - oe * glm::dot(e, oe);
        const glm::dvec3 d = glm::normalize(tw.dir);
        const glm::dvec3 east = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), d) + glm::dvec3(1e-12, 0, 0));
        const glm::dvec3 north = glm::cross(d, east);
        const glm::dvec3 sh(tw.shear);
        nlohmann::json r;
        r["lat_deg"] = glm::degrees(std::asin(std::clamp(e.z, -1.0, 1.0)));
        r["lon_deg"] = glm::degrees(std::atan2(e.y, e.x));
        r["dist_km"] = rows[k].dist / 1000.0;
        r["bearing_deg"] = glm::degrees(std::atan2(glm::dot(to, oEast), glm::dot(to, oNorth)));
        r["strength"] = tw.strength;
        r["role"] = tw.role;
        r["size"] = tw.size;
        r["shear_bearing_deg"] = glm::degrees(std::atan2(glm::dot(sh, east), glm::dot(sh, north)));   // from north
        r["storm_id"] = tw.stormId;
        {   // The Sun's elevation there (harness `storms go day=1`).
            const double tt = (double)simDayJ2000 * 86400.0 + simSecInDay;
            const glm::dvec3 si = sunDirEciAt(tt);
            const double g = earthRotationAngle(tt);
            const glm::dvec3 se = glm::normalize(glm::dvec3(si.x * std::cos(g) + si.y * std::sin(g),
                                                            -si.x * std::sin(g) + si.y * std::cos(g), si.z));
            r["sun_el_deg"] = glm::degrees(std::asin(std::clamp(glm::dot(se, e), -1.0, 1.0)));
        }
        r["tower"] = tw.towerIndex;
        if (stormCatalog && tw.kind == wx::StormKind::Tropical)
            if (const wx::Cyclone *cy = stormCatalog->findCyclone(tw.stormId))
            {
                r["kind"] = "tropical cyclone";
                r["name"] = cy->name;
            }
        if (stormCatalog && tw.kind != wx::StormKind::Tropical)
            if (const wx::Storm *st = stormCatalog->find(tw.stormId))
            {
                const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
                r["kind"] = wx::stormKindName(st->kind);
                r["age_min"] = (t - st->t0) / 60.0;
                r["life_min"] = st->life / 60.0;
                r["moisture"] = st->moisture;
            }
        out.push_back(r);
    }
    return out;
}

// ── Tornadoes and waterspouts (2026-10-23) ──────────────────────────────────────────────────────────────────────────
// A storm's tornado is fixed by its id like everything else about it: ~35% of supercells put one down for 5-25 min in
// their mature phase, on the rear flank of the dominant tower; a strong cell over the sea may put down a waterspout.
// Drawn with the plume Gaussians cloud_march.comp already composites (its billows below ~10 km are an Earth-fixed
// field: the funnel's texture): a funnel of stacked Gaussians from the cloud base, lowering to touch down and roping
// out at its end, a lowered wall cloud above it and a debris cloud (spray over water) at its foot. Lit mostly by the sky
// (it stands under the storm's base).
namespace
{
uint64_t tnMix(uint64_t x)
{
    x += 0x9E3779B97F4A7C15ull;
    x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
    x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
    return x ^ (x >> 31);
}
double tnU(uint64_t h) { return (double)(h >> 11) * (1.0 / 9007199254740992.0); }
glm::dvec3 tnMove(const glm::dvec3 &p, const glm::dvec3 &t, double distM)
{
    if (distM <= 0.0) return p;
    const double a = distM / kReW;
    return glm::normalize(p * std::cos(a) + t * std::sin(a));
}
} // namespace

bool SatelliteSim::tornadoOf(const wx::Storm &S, double t, TornadoNow &out) const
{
    out = TornadoNow{};
    if (S.kind != wx::StormKind::Supercell && S.kind != wx::StormKind::AirMass && S.kind != wx::StormKind::Multicell)
        return false;
    const uint64_t h = tnMix(S.id ^ 0x70A2AD0ull);
    const bool super = S.kind == wx::StormKind::Supercell;
    const wx::TowerSpec &ts = S.towers[0];
    double w0, w1;
    if (super)
    {
        if (tnU(h) > 0.35 || ts.anvOff <= ts.anvOn) return false;
        w0 = (double)ts.anvOn + 1200.0;
        w1 = (double)ts.anvOff - 600.0;
    }
    else
    {
        // Waterspouts: strong cells over the sea (the caller checks the sea), ~12%.
        if (tnU(h) > 0.12 || ts.peak < 0.6f) return false;
        w0 = (double)ts.t0 + (double)ts.growS;
        w1 = (double)ts.t0 + 0.75 * (double)ts.life;
        out.spout = true;
    }
    const double dur = (super ? 300.0 + 1200.0 * tnU(tnMix(h ^ 1)) : 240.0 + 600.0 * tnU(tnMix(h ^ 1)));
    if (w1 - w0 < dur) return false;
    out.t0 = S.t0 + w0 + (w1 - w0 - dur) * tnU(tnMix(h ^ 2));
    // Under recorded storms (storm_model 1 to 3) it stands under a cell that is drawn (stormMeso), not at the catalog's tower: the
    // cells drift downwind of that, 15 km in 100 min. One cell and one trunk for its whole life: where the trunk does not last as
    // long, the tornado comes earlier or later.
    const bool cells = stormCellsOn();
    std::vector<wx::Tower> cv;
    wx::CellRules cr;
    wx::Tower host;
    if (cells)
    {
        stormCellRules(cr);
        cr.farM = cr.nearM = 1e9;
        const double ls = std::max(stormLifeScale, 0.05f);
        const auto cellsAt = [&](double at) { cv.clear(); wx::Catalog::stormCells(S, at, cr, ls, false, cv); };
        double best = 1e300, shift = 0.0;
        for (double at = out.t0 - (super ? 9000.0 : 0.0); at <= out.t0 + (super ? 9000.0 : 0.0); at += 1800.0)
        {
            cellsAt(at);
            for (const wx::Tower &T : cv)
            {
                float up = 0.0f, vig = 0.0f, reach = 0.0f, trunk = 0.0f;
                if (!stormCellState(T, vig, reach, trunk)) continue;
                if (!super)
                {
                    if (-(double)vig < best) { best = -(double)vig; host = T; }
                    continue;
                }
                // (The minutes of the recording with the trunk fully there, in sky time.)
                double r0 = 0.0, r1 = 0.0;
                stormTrunkSpan(T, r0, r1);
                const double born = at - (double)T.age, a = born + r0 / T.recRate, b = born + r1 / T.recRate - dur;
                if (b < a) continue;
                const double t0 = std::clamp(out.t0, a, b);
                if (t0 < S.t0 + w0 || t0 + dur > S.t0 + w1 || std::abs(t0 - out.t0) >= best) continue;
                best = std::abs(t0 - out.t0);
                shift = t0 - out.t0;
                host = T;
            }
        }
        if (best > 1e299) return false;
        out.t0 += shift;
        const uint32_t seed = host.seed;
        // Where it is at t (before and after: where it touched down, where it lifted). A spout: held at its place under the cell.
        const auto find = [&](double at) {
            cellsAt(at);
            for (const wx::Tower &T : cv) if (T.seed == seed) { host = T; return true; }
            return false;
        };
        if (!find(std::clamp(t, out.t0 - 600.0, out.t0 + dur + 600.0)) && !find(out.t0)) return false;
        out.cell = seed;
    }
    out.t1 = out.t0 + dur;
    if (!out.spout)
    {
        // (2026-10-26, issue 20261026_191508: a tornado in the Nepal mid-hills) A supercell's tornado needs low, open
        // ground: none where the storm stands, at touchdown, over ground above 1000 m or relief over 400 m within
        // ~20 km (a pure function of the storm: decided at its own t0, not per frame).
        const glm::dvec3 g = weatherMapToEarth(glm::normalize(S.centreAt(out.t0)), out.t0);
        const double lat = glm::degrees(std::asin(glm::clamp(g.z, -1.0, 1.0))), lon = glm::degrees(std::atan2(g.y, g.x));
        const double dLat = 0.18, dLon = 0.18 / std::max(std::cos(glm::radians(lat)), 0.2);
        float hMin = 1e9f, hMax = -1e9f;
        for (int k = 0; k < 5; ++k)
        {
            const double la = lat + (k == 1 ? dLat : k == 2 ? -dLat : 0.0), lo = lon + (k == 3 ? dLon : k == 4 ? -dLon : 0.0);
            const float hh = cpuTerrainHeightM((float)la, (float)lo);
            hMin = std::min(hMin, hh);
            hMax = std::max(hMax, hh);
        }
        if (hMax > 1000.0f || hMax - hMin > 400.0f)
            return false;
    }
    out.seed = (uint32_t)(tnMix(h ^ 3) >> 32);
    out.stormId = S.id;
    out.r0 = (float)(out.spout ? 25.0 + 40.0 * tnU(tnMix(h ^ 4)) : 60.0 + 160.0 * std::pow(tnU(tnMix(h ^ 4)), 1.5));
    // Where: the tower's axis at t (as Catalog::towersAt), then the rear flank (behind and to the right of the motion
    // in the north: across the shear from the forward flank).
    const glm::dvec3 c = S.centreAt(t);
    const glm::dvec3 e = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), c) + glm::dvec3(1e-12, 0, 0));
    const glm::dvec3 n = glm::cross(c, e);
    const glm::dvec3 o = e * (double)ts.offE + n * (double)ts.offN;
    const double ol = glm::length(o);
    const glm::dvec3 axis = ol > 0.0 ? tnMove(c, o / ol, ol) : c;
    if (cells)
    {
        float up = 0.0f;
        const glm::dvec3 d = glm::normalize(host.dir);
        if (out.spout)   // (at the upwind edge of its trunk, out of the rain; the second place further in)
        {
            const glm::dvec3 p = stormTrunkPlace(host, 0.8), q = stormTrunkPlace(host, 0.45);
            out.mapDir = p;
            out.mapDirIn = q;
        }
        else out.mapDir = out.mapDirIn = stormMeso(host, up);
        out.towerKm = (float)(glm::length(out.mapDir - d) * kReW / 1000.0);
        out.towerKmIn = (float)(glm::length(out.mapDirIn - d) * kReW / 1000.0);
        out.rcKm = stormTowerRadiusKm() * (0.7f + 0.6f * host.size);
        out.upwindMap = -glm::normalize(glm::dvec3(host.shear) - d * glm::dot(glm::dvec3(host.shear), d));
        out.active = t >= out.t0 && t < out.t1;
        return true;
    }
    glm::dvec3 sh = glm::dvec3(S.shear) - axis * glm::dot(glm::dvec3(S.shear), axis);
    sh = glm::length(sh) > 1e-12 ? glm::normalize(sh) : e;
    const glm::dvec3 perp = glm::cross(axis, sh) * (axis.z >= 0.0 ? -1.0 : 1.0);
    // The tower's own radius at maturity, as cv2ColumnSigma sizes it (x mix(0.7, 1.3, size)): its rain core reaches 0.9
    // of it (gCv2RainCore). At a fixed 0.8 x "Cb tower radius" a big tower's core (to 1.17 of that) hid the tornado.
    const double Rc = (double)stormTowerRadiusKm() * 1000.0 * (0.7 + 0.6 * (double)ts.size);
    // Two places on the rear flank (-0.65 x the shear + 0.7 across it: 0.955 long). OUTER (mapDir, x 1.1: ~1.05 radii
    // out, just past the rain core): the rain-free base, when the map's low deck reaches past the tower there; it is
    // where every caller frames the funnel. INNER (mapDirIn, x 0.8: ~0.76 radii out): under the tower's own base, just
    // inside its edge, where the rain core has faded to ~5%. weatherFillTornadoes draws the funnel at the outer place
    // while the probe finds a storm base over it, else at the inner one (TornadoProbe::choice). (2026-11-08, issue
    // 20261108_173628 "Where's the tornado here?": the outer place alone stood PAST the drawn tower's base -- its body
    // fades out by ~0.85-0.9 radii, its base rising there -- over clear air; the probe's gate hid the funnel while the
    // Storms tab listed it on the ground. At that storm (Rc 21 km) the probe found no base at 1.1, a 2.65-km base at 0.9,
    // ~1.1 km at 0.75 and in; at 0.7 and in the rain core veils the funnel. At another (2036-11-25, off Brisbane) the
    // outer place had a base 1.1 km up and a clearly drawn funnel, the inner one a funnel lost in the rain: neither
    // place alone works for every storm.) cloud_v2_weather.comp's rain-free patch (centred 1.1, cleared within 0.35 x
    // the radius) covers both.
    const glm::dvec3 dirF = (-0.65 * sh + 0.7 * perp) * (out.spout ? 0.3 : 1.0);
    const glm::dvec3 off = dirF * (1.1 * Rc), offIn = dirF * (0.8 * Rc);
    out.towerKm = (float)(glm::length(off) / 1000.0);
    out.towerKmIn = (float)(glm::length(offIn) / 1000.0);
    out.rcKm = (float)(Rc / 1000.0);
    out.upwindMap = -sh;
    const double offL = glm::length(off), offInL = glm::length(offIn);
    out.mapDir = offL > 0.0 ? tnMove(axis, off / offL, offL) : axis;
    out.mapDirIn = offInL > 0.0 ? tnMove(axis, offIn / offInL, offInL) : axis;
    out.active = t >= out.t0 && t < out.t1;
    return true;
}

void SatelliteSim::weatherFillTornadoes(GpuDustCloud *out, uint32_t &n)
{
    FPROF_SCOPE("weatherFillTornadoes");
    tornadoesNow.clear();
    if (!stormObjects || !stormCatalog || !out) return;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    // (the spin phases' step this fill: 0 on the first, a jump of hours is a jump; entries unseen for an hour are dropped)
    tornadoSpinDt = tornadoSpinPrevT < -1e299 ? 0.0 : std::clamp(t - tornadoSpinPrevT, -3600.0, 3600.0);
    tornadoSpinPrevT = t;
    if (tornadoSpin.size() > 256)
        for (auto it = tornadoSpin.begin(); it != tornadoSpin.end();)
            it = std::abs(t - it->second.seen) > 3600.0 ? tornadoSpin.erase(it) : std::next(it);
    const double ph = cloudDriftPhase(), cph = std::cos(ph), sph = std::sin(ph);
    const glm::dvec3 up = glm::normalize(glm::dvec3(obsDir));
    const glm::dvec3 eye = up * (double)obsEyeRadiusM();
    const glm::dvec3 E = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), up) + glm::dvec3(1e-12, 0, 0));
    const glm::dvec3 N = glm::cross(up, E);
    auto toEnu = [&](const glm::dvec3 &v) { return glm::dvec3(glm::dot(v, E), glm::dot(v, N), glm::dot(v, up)); };
    const glm::dvec3 si = sunDirEciAt(t);
    const double g = earthRotationAngle(t);
    const glm::dvec3 sunE = glm::normalize(glm::dvec3(si.x * std::cos(g) + si.y * std::sin(g),
                                                      -si.x * std::sin(g) + si.y * std::cos(g), si.z));
    // The storms whose dominant tower stands within ~200 km (the tower list: this frame's, map frame).
    std::vector<uint64_t> seen;
    for (const wx::Tower &tw : stormTowers)
    {
        // (A recorded storm's cells count up: with the first over, a storm had no cell 0 and its tornado was listed but not drawn.)
        if ((tw.towerIndex != 0 && !stormCellsOn()) || tw.kind == wx::StormKind::Tropical) continue;
        const glm::dvec3 d = glm::normalize(tw.dir);
        const glm::dvec3 ed(d.x * cph + d.y * sph, -d.x * sph + d.y * cph, d.z);
        if (glm::dot(ed, up) < std::cos(200000.0 / kReW)) continue;
        if (std::find(seen.begin(), seen.end(), tw.stormId) != seen.end()) continue;
        seen.push_back(tw.stormId);
        const wx::Storm *S = stormCatalog->find(tw.stormId);
        if (!S) continue;
        TornadoNow T;
        if (!tornadoOf(*S, t, T) || !T.active) continue;
        const glm::dvec3 md = T.mapDir;
        const glm::dvec3 te(md.x * cph + md.y * sph, -md.x * sph + md.y * cph, md.z);   // Earth-fixed
        const float lat = (float)glm::degrees(std::asin(std::clamp(te.z, -1.0, 1.0)));
        const float lon = (float)glm::degrees(std::atan2(te.y, te.x));
        const bool sea = oceanFraction(glm::radians((double)lat), glm::radians((double)lon), 3000.0, 1) > 0.5f;
        if (T.spout && !sea) continue;   // waterspouts only over water
        T.earthDir = te;
        const glm::dvec3 mi = T.mapDirIn;
        T.earthDirIn = glm::dvec3(mi.x * cph + mi.y * sph, -mi.x * sph + mi.y * cph, mi.z);
        T.sea = sea;
        tornadoesNow.push_back(T);
    }
    // Nearest first (the four probed columns below).
    std::sort(tornadoesNow.begin(), tornadoesNow.end(), [&](const TornadoNow &a, const TornadoNow &b) {
        return glm::dot(a.earthDir, up) > glm::dot(b.earthDir, up);
    });
    // ── The cloud base over each funnel (2026-10-23, issue 20261023_223907): the funnel hung from the Cb TYPE's base, while
    // the cloud drawn over a tornado (the storm's stamped field, the map's own deck, the terrain-relative bases) stood
    // hundreds of metres higher or lower: its top ended in clear air under the cloud. cloud_v2_lightning.comp (threads
    // 2-5) finds the DRAWN cloud's base and the optical depth above it in the columns asked for here (cv2SunProf[8..19]);
    // the answers (cv2RainMisc) are last frame's, eased per storm over ~0.4 s.
    // (2026-11-08) Each tornado has two places (tornadoOf: the outer rain-free base, the inner one under the tower's own
    // base); both are probed (the four columns cover two tornadoes' pairs; more rotate through them a frame at a time).
    //
    // The ground under a place: what is DRAWN there, the streamed tiles' height (issue_20261230_134647: the DEM alone stood 349 m over
    // the plain drawn at 32.3 S 67.5 W, and the whole tornado with it), and the full DEM only while no tile is there. Not the CPU's
    // 18-km DEM copy (in issue 20261025_184550's view 105 m under the drawn ground: the foot buried, the debris cut off along the
    // horizon). When the tile arrives the step between the two is eased out over ~1 s. (The procedural detail on top, tens of metres,
    // is the GPU's alone; the debris cloud covers it.)
    if (tornadoGround.size() > 64) tornadoGround.clear();
    const double groundWall = presentClockS();
    auto groundAt = [&](const TornadoNow &T, int cand) -> double {
        const glm::dvec3 &dir = cand ? T.earthDirIn : T.earthDir;
        TornadoGround &G = tornadoGround[T.stormId ^ (cand ? 0x5bd1e9955bd1e995ull : 0ull)];
        const double lat = glm::degrees(std::asin(std::clamp(dir.z, -1.0, 1.0))), lon = glm::degrees(std::atan2(dir.y, dir.x));
        float tileM = 0.0f;
        bool tile = false;
#if SAT_TERRAIN_STREAM
        tile = terrainStreamHeightM(lat, lon, tileM);
#endif
        double h = 0.0;
        if (tile) h = std::max(0.0, (double)tileM);
        else if (!T.sea)
        {
            if (G.demM <= 0.0 || glm::dot(G.dir, dir) < std::cos(500.0 / kReW))
            {
                G.dir = dir;
                G.demM = std::max(1.0, launchsim::demElevCpu(lat, lon));
            }
            h = G.demM;
        }
        if (G.from >= 0 && G.from != (int)tile) G.stepM = G.lastM - h;
        else G.stepM *= std::exp(-std::clamp(groundWall - G.wall, 0.0, 1.0) / 0.35);
        G.from = (int)tile;
        G.wall = groundWall;
        return G.lastM = h + G.stepM;
    };
    // (2026-10-27, issue 20261027_212628 "Tornado formation under absolutely zero cloud cover") A tornado hangs from a
    // storm's base or not at all. The probe found NO cloud over the column (a supercell 16 km off, the map clear over
    // the rear flank) and the funnel hung from the Cb type's base in clear sky. Now it is drawn (and heard) only
    // while the probe finds a base within kTornadoMaxBaseAglM of the ground with a real storm column above it
    // (kTornadoMinTauAbove), faded in / out over ~0.6 s; never probed (clouds v2 off, no lightning pass): none.
    constexpr double kTornadoMaxBaseAglM = 3500.0, kTornadoMinTauAbove = 3.0;
    {
        const double wallNow = presentClockS(); // (the wall clock; an every-frame recording's own while one runs)
        uint64_t *probeIds = tornadoProbeIdsS[ctx_->frameSlot]; // the columns the slot's frame asked for
        uint8_t *probeCand = tornadoProbeCandS[ctx_->frameSlot];
        if (cv2FlashMapped && tornadoProbeRanS[ctx_->frameSlot])
        {
            uint32_t res[4];
            std::memcpy(res, static_cast<const char *>(cv2FlashMapped) + kCv2RainLightOffset + 48, sizeof res);
            for (int k = 0; k < 4; ++k)
            {
                if (!probeIds[k]) continue;
                TornadoProbe &P = tornadoProbes[probeIds[k]];
                TornadoProbe::Cand &C = P.c[probeCand[k] & 1u];
                const double dtW = std::clamp(wallNow - C.wall, 0.0, 1.0);
                C.wall = P.wall = wallNow;
                const uint32_t b = res[k] & 0xFFFFu;
                C.found = b != 0xFFFFu;
                if (!C.found) continue;   // no cloud found over it: keep the last base (the funnel fades out: `present`)
                const float baseAsl = (float)b, tauA = (float)(res[k] >> 16) * (1.0f / 64.0f);
                if (!C.valid)
                {
                    C.baseAsl = baseAsl;
                    C.tau = tauA;
                    C.valid = true;
                }
                else
                {
                    const float a = (float)(1.0 - std::exp(-dtW / 0.4));
                    C.baseAsl += (baseAsl - C.baseAsl) * a;
                    C.tau += (tauA - C.tau) * a;
                }
            }
        }
        tornadoProbeRanS[ctx_->frameSlot] = false;
        for (auto it = tornadoProbes.begin(); it != tornadoProbes.end();)
            it = (wallNow - it->second.wall > 30.0) ? tornadoProbes.erase(it) : std::next(it);
        // The columns: (tornado, place) pairs, nearest tornado first; over four pairs a window of four rotates.
        const size_t nPairs = 2 * tornadoesNow.size();
        const size_t start = nPairs > 4 ? (size_t)(tornadoProbeRot++ * 4u) % nPairs : 0;
        float req[12] = {};
        for (int k = 0; k < 4; ++k)
        {
            probeIds[k] = 0;
            probeCand[k] = 0;
            if ((size_t)k < nPairs)
            {
                const size_t p = (start + (size_t)k) % nPairs;
                const TornadoNow &T = tornadoesNow[p / 2];
                const int cand = (int)(p & 1u);
                const glm::dvec3 &dir = cand ? T.earthDirIn : T.earthDir;
                probeIds[k] = T.stormId;
                probeCand[k] = (uint8_t)cand;
                req[3 * k] = (float)dir.x;
                req[3 * k + 1] = (float)dir.y;
                req[3 * k + 2] = (float)dir.z;
                TornadoProbe &P = tornadoProbes[T.stormId];
                if (P.wall == 0.0) P.wall = wallNow;
            }
        }
        if (cv2FlashBuf)
            ctx_->uploadPatch(cv2FlashBuf, kCv2RainMapOffset - 80 + 8 * 4, req, sizeof req); // (frame start)
        // The place drawn: the outer one while a storm base stands over it, else the inner one; kept while its base
        // holds (no hopping between the two), and a move fades the funnel in again at its new place.
        for (TornadoNow &T : tornadoesNow)
        {
            const auto it = tornadoProbes.find(T.stormId);
            if (it == tornadoProbes.end()) continue;
            TornadoProbe &P = it->second;
            auto good = [&](int cand) {
                const TornadoProbe::Cand &C = P.c[cand];
                return C.valid && C.found && (double)C.baseAsl - groundAt(T, cand) <= kTornadoMaxBaseAglM
                       && (double)C.tau >= kTornadoMinTauAbove;
            };
            if (P.choice < 0 || !good(P.choice))
            {
                const int nc = good(0) ? 0 : good(1) ? 1 : P.choice;
                if (nc != P.choice && P.choice >= 0) P.present = 0.0f;
                P.choice = nc;
            }
            T.placement = std::max(P.choice, 0);
            if (T.placement == 1) T.earthDir = T.earthDirIn;
        }
    }
    const double kTwoPi15 = 15.749609945722419;
    if (harnessTornadoHidden_) return;   // (harness A/B: listed and probed, not drawn)
    for (TornadoNow &T : tornadoesNow)
    {
        const double ground = groundAt(T, T.placement);
        T.groundM = (float)ground;
        // The funnel's top: the drawn base over it (the probe), else the Cb type's.
        double Hb = std::max(800.0, (double)cv2Types[4].alt.x) * (T.spout ? 0.8 : 1.0);
        double tauAbove = 0.0;
        {
            bool ok = false;
            const auto it = tornadoProbes.find(T.stormId);
            const TornadoProbe::Cand *C = it != tornadoProbes.end() ? &it->second.c[T.placement] : nullptr;
            if (C && C->valid)
            {
                Hb = std::clamp((double)C->baseAsl - ground, 250.0, 5000.0);
                tauAbove = C->tau;
                T.baseProbed = true;
                ok = C->found && (double)C->baseAsl - ground <= kTornadoMaxBaseAglM && tauAbove >= kTornadoMinTauAbove;
            }
            float present = 0.0f;
            if (it != tornadoProbes.end())
            {
                TornadoProbe &P = it->second;
                const double wallNow = presentClockS();
                const double dtW = P.presWall > 0.0 ? std::clamp(wallNow - P.presWall, 0.0, 1.0) : 0.0;
                P.presWall = wallNow;
                const float a = (float)(1.0 - std::exp(-dtW / 0.25));
                P.present += ((ok ? 1.0f : 0.0f) - P.present) * a;
                if (P.present < 0.01f) P.present = ok ? P.present : 0.0f;
                present = P.present;
            }
            T.present = present;
        }
        // The light under the storm, as the cloud march lights the base it hangs from (cloud_v2_march.comp: the sky's
        // light from above x the column's DIFFUSE transmission 1 / (1 + 0.11 tau), plus the ground's and the horizon's
        // from below, 0.35 x (0.3 + 0.7 x it)), relative to clear sky. It was lit as under a clear sky: a white funnel
        // under a dark grey storm base ("Tornados themselves do not seem to abide by lighting").
        const double tdA = 1.0 / (1.0 + 0.11 * tauAbove);
        const double lightK = (tdA + 0.35 * (0.3 + 0.7 * tdA)) / 1.35;
        T.baseAglM = (float)Hb;
        T.tauAbove = (float)tauAbove;
        T.lightK = (float)lightK;
        const glm::dvec3 base = T.earthDir * (kReW + ground);
        const glm::dvec3 rel0 = base - eye;
        if (glm::length(rel0) > 250000.0) continue;
        // The lifecycle: the funnel lowers over the first ~90 s, roping out (thinner, bent) over the last third.
        const double life = T.t1 - T.t0, tau = t - T.t0;
        const double lower = glm::smoothstep(0.0, std::min(90.0, 0.2 * life), tau);
        const double rope = glm::smoothstep(0.66, 1.0, tau / life);
        const double fade = (1.0 - glm::smoothstep(0.92, 1.0, tau / life)) * (double)T.present;
        if (fade <= 0.0) continue;
        const double zBot = (1.0 - lower) * 0.65 * Hb;
        const glm::dvec3 eE = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), T.earthDir) + glm::dvec3(1e-12, 0, 0));
        const glm::dvec3 nE = glm::cross(T.earthDir, eE);
        const double bendAz = 6.2831853 * tnU(tnMix((uint64_t)T.seed ^ 9));
        const glm::dvec3 bendDir = eE * std::cos(bendAz) + nE * std::sin(bendAz);
        const double bend = (0.15 + 0.6 * rope) * Hb;
        const double sinE = glm::dot(T.earthDir, sunE);
        const double amb = glm::smoothstep(-0.1, 0.25, sinE);
        if (amb <= 0.0) continue;                        // (night: unlit; lightning lights it in the shader's flash pass)
        // The spin (2026-10-23): each part turns cyclonically (counter-clockwise from above in the north) as a rigid
        // body at its own rate: the funnel ~35 m/s at its radius, the debris a little slower, the wall cloud a turn in
        // ~5 min. cloud_march.comp reads the billows in cylindrical coordinates turned by this phase (seedK >= 256).
        const double hemi = T.earthDir.z >= 0.0 ? 1.0 : -1.0;
        const double wFun = std::clamp(35.0 / std::max((double)T.r0, 1.0), 0.12, 0.6);
        // THE TIME-LAPSE FADE (2026-11-10, flowmaps round 3): the phase is INTEGRATED per frame and per part (the funnel,
        // the debris, the wall cloud each at its rate) with the rate faded past 4-12 deg of turn a frame (1 min/s: the
        // funnel 14-69 deg a frame), smoothed over ~10 frames: a turn the frame rate cannot resolve is not shown. It was
        // omega x age: at 1 min/s the funnel strobed. Continuous with that on first sight (the same phase).
        int part = 0;
        auto spinK = [&](double omega) {
            TornadoSpin &sp = tornadoSpin[(uint64_t)T.seed * 16ull + (uint64_t)(part++ & 15)];
            if (!sp.live) { sp.live = true; sp.turns = hemi * omega * tau / (2.0 * glm::pi<double>()); sp.fade = 1.0; }
            const double target = 1.0 - glm::smoothstep(4.0, 12.0, glm::degrees(omega * std::abs(tornadoSpinDt)));
            sp.fade = glm::mix(sp.fade, target, 0.1);
            sp.turns += hemi * omega * sp.fade * tornadoSpinDt / (2.0 * glm::pi<double>());
            sp.seen = t;
            const double turns = sp.turns;
            return 256.0 + std::floor((turns - std::floor(turns)) * 3840.0);
        };
        auto emit = [&](const glm::dvec3 &C, const glm::dvec3 &axis, double sA, double sP, double tau0, double albedo,
                        const glm::dvec3 &tint, double sunShare, double omega) {
            if (n >= kMaxDustClouds) return;
            const glm::dvec3 rel = C - eye;
            const double range = std::max(glm::length(rel), 1.0);
            const double Sigma = tau0 * 2.0 * glm::pi<double>() * sP * sA * fade;
            if (Sigma < 1.0) return;
            const glm::dvec3 a = toEnu(axis);
            glm::dvec3 b2 = glm::cross(a, glm::dvec3(0, 0, 1));
            b2 = glm::length(b2) > 1e-6 ? glm::normalize(b2) : glm::dvec3(1, 0, 0);
            const glm::dvec3 c2 = glm::cross(a, b2);
            const double iA = 1.0 / (sA * sA), iP = 1.0 / (sP * sP);
            auto Mx = [&](int p, int q) { return iA * a[p] * a[q] + iP * (b2[p] * b2[q] + c2[p] * c2[q]); };
            GpuDustCloud &d = out[n++];
            const glm::dvec3 re = toEnu(rel);
            d.c = glm::vec4(glm::vec3(re), (float)Sigma);
            d.ia = glm::vec4((float)Mx(0, 0), (float)Mx(1, 1), (float)Mx(2, 2), (float)(1.0 / (kTwoPi15 * sA * sP * sP)));
            // Under the storm's base: mostly the sky's light (isotropic), a little direct Sun (the shader shadows it).
            // (x lightK: the storm's column over it, above)
            // (the sky's blue kept only by the diffuse transmission, as the march's ambHue: under a storm grey-white)
            const glm::dvec3 skyTint = glm::mix(glm::dvec3(0.712), glm::dvec3(0.66, 0.72, 0.82), tdA);
            const glm::dvec3 iso = 4.0 * glm::pi<double>() * amb * 0.06 * lightK * skyTint * albedo * tint;
            const glm::dvec3 sun = 4.0 * glm::pi<double>() * amb * sunShare * lightK * albedo * tint;
            const double lI = iso.x + iso.y + iso.z, lS = sun.x + sun.y + sun.z;
            const double share = std::min(lI / std::max(lI + lS, 1e-9), 0.999);
            const double seedK = spinK(omega);
            d.ib = glm::vec4((float)Mx(0, 1), (float)Mx(0, 2), (float)Mx(1, 2), (float)(4.0 * seedK + 2.0 + share));
            d.col = glm::vec4(glm::vec3(iso + sun), (float)(2.0 + albedo));
            const double R = 5.5 * std::max(sA, sP);
            d.cone = R >= 0.95 * range ? glm::vec4(0.0f, 0.0f, 0.0f, -2.0f)
                                       : glm::vec4(glm::vec3(re / range), (float)std::sqrt(1.0 - (R / range) * (R / range)));
        };
        // The funnel: 10 Gaussians from its bottom up INTO the base (kInto: the cloud in front of its top hides the join,
        // cloud_march.comp's plume composite), wider upward (r0 at the ground to ~5 x), thinner as it ropes out, bent.
        const int kSeg = 10;
        const double kInto = 250.0;
        const double zTop = Hb + kInto;
        const double r0 = (double)T.r0 * (1.0 - 0.6 * rope);
        const glm::vec3 grey(0.78f, 0.78f, 0.80f);
        for (int k = 0; k < kSeg; ++k)
        {
            const double f0 = (double)k / kSeg, f1 = (double)(k + 1) / kSeg;
            const double z0 = zBot + (zTop - zBot) * f0, z1 = zBot + (zTop - zBot) * f1, zm = 0.5 * (z0 + z1);
            const double q = std::min(zm / Hb, 1.0);
            const double rr = r0 * (1.0 + (T.spout ? 3.0 : 2.2) * std::pow(q, 2.2));
            const double lat0 = bend * std::sin(3.14159 * q) * (1.0 - q * 0.3);
            const glm::dvec3 p = T.earthDir * (kReW + ground + zm) + bendDir * lat0;
            const glm::dvec3 axis = glm::normalize(T.earthDir * (z1 - z0) + bendDir * (bend * 3.14159 / Hb *
                                                    std::cos(3.14159 * q) * (z1 - z0)));
            // (Dense and narrow: a Gaussian's visible edge sharpens with its peak optical depth; this puts the edge,
            // tau ~ 1, at ~rr, as a condensation funnel's defined outline. At tau 3.5 and sigma rr it was a soft cone.)
            emit(p, axis, 0.6 * (z1 - z0), rr / 2.6, 40.0, 0.45, glm::dvec3(grey), 0.06, wFun);
        }
        // The wall cloud: a lowered, rotating disc under the base, ~3 km across (+-2 sigma). (tau0 is the optical depth
        // ACROSS a Gaussian's axis: 8 seen from the side, ~2.3 looking straight up through it; a lowered cloud is opaque. At
        // 1 / 160 m the storm's base showed through it from every side, and at sigma 1500 m it was ~9 km wide: from the
        // ground beside the tornado a dark band across half the view, 2026-10-24.)
        emit(T.earthDir * (kReW + ground + Hb - 60.0), T.earthDir, 200.0, (T.spout ? 300.0 : 700.0), 8.0, 0.4,
             glm::dvec3(0.6, 0.62, 0.66), 0.02, 0.021);
        // The debris cloud (land) or the spray ring (sea) once it touches down: dense at its core (optical depth 6 across
        // it, spray 3; it was 2 / 1.2, and with the billows' troughs the ground behind showed through).
        if (zBot < 30.0)
        {
            const bool spray = T.sea;
            emit(T.earthDir * (kReW + ground + (spray ? 40.0 : 90.0)), T.earthDir, spray ? 50.0 : 110.0,
                 r0 * (spray ? 2.2 : 2.8), spray ? 3.0 : 6.0, spray ? 0.8 : 0.45,
                 spray ? glm::dvec3(0.95, 0.97, 1.0) : glm::dvec3(0.62, 0.52, 0.42), 0.15, 0.7 * wFun);
        }
    }
}

// Storm surge (2026-10-23): a cyclone's per-storm parameters for terrain_detail.glsl tdSurgeAt (the GPU's cloud.surge*)
// and its CPU mirror surgeAtDir. The peak rise at the coast follows the wind of the last ~6 h (the sea needs hours to pile
// up and to drain): ~0.5 m for a tropical storm, 1.2 m at Category 1 (33 m/s), 3.3 m at Category 3 (50), 6.4 m at 70 m/s,
// at most 9 m; x (rmw / 40 km)^0.3 (a wide storm pushes more water: Katrina); x "Storm surge" (clouds_v2.storm_surge).
struct SurgeParams
{
    glm::dvec3 centre{0, 0, 1}, motion{1, 0, 0}, side{0, 1, 0};
    double rmw = 40000.0, peak = 0.0, cosReach = 1.0;
};
static SurgeParams surgeParamsOf(const wx::CycloneState &c, double t, float gain)
{
    SurgeParams p;
    p.centre = glm::normalize(c.earth);
    p.rmw = std::max((double)c.rmw, 5000.0);
    const glm::dvec3 up = p.centre;
    glm::dvec3 m = c.motionEarth - up * glm::dot(c.motionEarth, up);
    if (glm::length(m) < 0.5 && c.c)   // a stalled storm: its motion over the last 6 h
    {
        const glm::dvec3 d = c.earth - c.c->earthAt(t - 21600.0);
        m = d - up * glm::dot(d, up);
    }
    if (glm::length(m) < 1e-12) m = glm::cross(glm::dvec3(0, 0, 1), up);   // (no motion at all: toward the east)
    if (glm::length(m) < 1e-12) m = glm::dvec3(1, 0, 0);
    p.motion = glm::normalize(m);
    const double hemi = c.c ? (double)c.c->hemi : (c.earth.z >= 0.0 ? 1.0 : -1.0);
    p.side = hemi * glm::normalize(glm::cross(p.motion, up));   // right of the motion in the north, left in the south
    double v = c.vmax;
    if (c.c) v = std::max({v, 0.85 * (double)c.c->vmaxAt(t - 10800.0), 0.7 * (double)c.c->vmaxAt(t - 21600.0)});
    double H = v > 17.0 ? 1.2 * std::pow((v - 17.0) / 16.0, 1.4) : 0.0;
    H *= std::pow(std::clamp(p.rmw / 40000.0, 0.5, 2.0), 0.3);
    p.peak = std::min(H, 9.0) * std::max(gain, 0.0f);
    p.cosReach = std::cos(std::min(10.0 * p.rmw / kReW, 3.0));
    return p;
}
// The field's value at an Earth-fixed unit direction (tdSurgeAt before its shelf factor, which reads the DEM's mip 5).
static double surgeFieldAt(const SurgeParams &p, const glm::dvec3 &e)
{
    if (p.peak <= 0.0 || glm::dot(e, p.centre) < p.cosReach) return 0.0;
    const glm::dvec3 rel = (e - p.centre) * (kReW / p.rmw);
    const double a = glm::dot(rel, p.motion), x = glm::dot(rel, p.side);
    const double sx = x > 1.0 ? 1.8 : 0.9, sa = a > 0.0 ? 4.0 : 2.5;
    return p.peak * std::exp(-0.5 * ((x - 1.0) * (x - 1.0) / (sx * sx) + a * a / (sa * sa)));
}
double SatelliteSim::surgeAtDir(const glm::dvec3 &earthDir, double *peakOut) const
{
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const glm::dvec3 e = glm::normalize(earthDir);
    double S = 0.0, peak = 0.0;
    if (stormObjects && stormSurge > 0.0f)
        for (const wx::CycloneState &c : stormCyclonesNow)
        {
            const SurgeParams p = surgeParamsOf(c, t, stormSurge);
            const double s = surgeFieldAt(p, e);
            if (s > S) { S = s; peak = p.peak; }
        }
    if (peakOut) *peakOut = peak;
    return S;
}

// The two tropical cyclones nearest the observer, for the sea state (sat_sky.frag oceanSeaState: the waves, whitecaps and
// surf follow the storm's wind field, as the rain and the ambience do through surfaceWindAt) and the storm surge.
void SatelliteSim::weatherFillSeaParams(GpuCloudParams &cp, const glm::vec3 &at)
{
    for (int k = 0; k < 2; ++k) { cp.seaCycA[k] = glm::vec4(0.0f); cp.seaCycB[k] = glm::vec4(0.0f); }
    for (int k = 0; k < 2; ++k) { cp.surgeA[k] = glm::vec4(0.0f); cp.surgeB[k] = glm::vec4(0.0f, 0.0f, 0.0f, 2.0f); }
    cp.surgeInfo = glm::vec4(0.0f);
    if (!stormObjects) return;
    const glm::dvec3 up = glm::normalize(glm::dvec3(at));
    std::vector<std::pair<double, size_t>> near;
    for (size_t i = 0; i < stormCyclonesNow.size(); ++i)
    {
        const wx::CycloneState &c = stormCyclonesNow[i];
        const double reach = (double)c.outerR * 1.5;
        const double d = std::acos(std::clamp(glm::dot(up, c.earth), -1.0, 1.0)) * kReW;
        if (d < reach + 3.0e6) near.push_back({d - reach, i});   // (anything the eye can see the sea of)
    }
    std::sort(near.begin(), near.end());
    for (size_t k = 0; k < near.size() && k < 2; ++k)
    {
        const wx::CycloneState &c = stormCyclonesNow[near[k].second];
        cp.seaCycA[k] = glm::vec4(glm::vec3(c.earth), std::max(c.rmw, 5000.0f));
        cp.seaCycB[k] = glm::vec4(c.vmax, (float)c.outerR * 1.5f, 0.0f, 0.0f);
        const SurgeParams sp = surgeParamsOf(c, (double)simDayJ2000 * 86400.0 + simSecInDay, stormSurge);
        if (sp.peak >= 0.05)
        {
            cp.surgeA[k] = glm::vec4(glm::vec3(sp.motion), (float)sp.peak);
            cp.surgeB[k] = glm::vec4(glm::vec3(sp.side), (float)sp.cosReach);
            cp.surgeInfo.x = 1.0f;
            cp.surgeInfo.y = std::max(cp.surgeInfo.y, (float)sp.peak);
        }
    }
}

