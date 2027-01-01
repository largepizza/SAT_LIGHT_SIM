// The public elevation tiles carry false towers and pits: a cone of 3,639 m on a 2,000-m ridge in Colombia, 2,170 m beside -741 m
// in Sydney's suburbs at zoom 12, where zoom 13 is right (issue_20261231_172138, _172344). No neighbour and no other zoom can be
// relied on to know better, so the tile is judged by itself: how far does a point stand over everything a window of 3, 5, 9, 17
// or 33 pixels can be laid on (a morphological opening; for pits the same upside down), against the window's width?
//
// Measured on the steepest ground there is (Matterhorn, Eiger, Nanga Parbat, Fitz Roy, Troll Wall, Devils Tower, K2, Kinabalu):
// up to ~1.6 times the width, with walls of two to three times at the zooms 11 to 13. Zoom 10 and coarser are smooth: under 1.1
// at 700 m, and a needle is blurred there too, so the limit falls with the width.
#include "TerrainNeedles.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace
{
constexpr int kWindows = 5, kPad = 32;      // windows of 3, 5, 9, 17, 33: an opening by the widest reads 32 pixels about
using Plane = std::vector<float>;

// The lowest (LOW) or highest value within d pixels to either side, along x and then y.
template <bool LOW> void spread(Plane &a, Plane &tmp, int n, int d, bool centre)
{
    const auto pick = [](float p, float q) { return LOW ? (p < q ? p : q) : (p > q ? p : q); };
    for (int pass = 0; pass < 2; ++pass)
    {
        const int s = pass == 0 ? d : d * n;
        const float *in = a.data();
        float *out = tmp.data();
        std::copy(a.begin(), a.end(), tmp.begin());     // (the rim, which nobody reads)
        for (int i = s; i < n * n - s; ++i)
            out[i] = pick(in[i - s], in[i + s]);
        if (centre)
            for (int i = s; i < n * n - s; ++i)
                out[i] = pick(out[i], in[i]);
        a.swap(tmp);
    }
}
// The window grows from 2^i + 1 to 2^(i+1) + 1: two of the last one's, moved apart.
template <bool LOW> void step(Plane &a, Plane &tmp, int n, int i) { spread<LOW>(a, tmp, n, i == 0 ? 1 : 1 << (i - 1), i == 0); }

struct Work
{
    int side, n;
    float pixelM;
    bool fine;
    Plane pad, low, top, tmp;
    std::vector<uint8_t> bad;
    std::vector<int> edge, next;

    // Marks what stands over the ground (sign 1) or under it (-1) by more than ratio x the window's width, and `least` metres.
    void mark(const float *h, float sign, float ratio, float least, bool strict)
    {
        // Past the tile's edge the ground goes on as it came (turned over about the edge): mirrored, a wall would be a notch.
        for (int y = 0; y < n; ++y)
            for (int x = 0; x < n; ++x)
            {
                const int px = x - kPad, py = y - kPad;
                const int cx = std::clamp(px, 0, side - 1), cy = std::clamp(py, 0, side - 1);
                const auto turned = [&](int p) { return p < 0 ? -1 - p : p >= side ? 2 * side - 1 - p : p; };
                const int mx = turned(px), my = turned(py);
                // (x first, then y, as two one-dimensional turns)
                const auto row = [&](int yy) { return mx == px ? h[yy * side + px] : 2.0f * h[yy * side + cx] - h[yy * side + mx]; };
                pad[y * n + x] = sign * (my == py ? row(py) : 2.0f * row(cy) - row(my));
            }
        low = pad;
        const auto mm = std::minmax_element(pad.begin(), pad.end());
        const float range = *mm.second - *mm.first;
        for (int k = 0; k < kWindows; ++k)
        {
            const int w = (2 << k) + 1;
            const float wide = (float)w * pixelM;
            const float r = strict && !fine ? ratio * std::clamp(std::sqrt(150.0f / wide), 1.3f / 3.0f, 1.0f) : ratio;
            const float seed = std::max(least, r * wide), skirt = std::max(15.0f, 0.15f * wide);
            if (range <= seed)
                break;      // nothing in the tile is high enough for this window, nor for a wider one
            step<true>(low, tmp, n, k);
            top = low;
            for (int i = 0; i <= k; ++i)
                step<false>(top, tmp, n, i);
            const auto over = [&](int i) { const int p = (i / side + kPad) * n + i % side + kPad; return pad[p] - top[p]; };
            edge.clear();
            for (int i = 0; i < side * side; ++i)
                if (over(i) > seed)
                    bad[i] |= 2, edge.push_back(i);
            // Its foot: what hangs on it, no farther than the window is wide.
            for (int s = 0; s < w && !edge.empty(); ++s)
            {
                next.clear();
                for (int i : edge)
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dx = -1; dx <= 1; ++dx)
                        {
                            const int x = i % side + dx, y = i / side + dy, j = y * side + x;
                            if (x < 0 || y < 0 || x >= side || y >= side || (bad[j] & 2) || over(j) <= skirt)
                                continue;
                            bad[j] |= 2;
                            next.push_back(j);
                        }
                edge.swap(next);
            }
            for (uint8_t &b : bad)
                b = b ? 1 : 0;
        }
    }
    // The marked pixels from the ground round them: inwards, then relaxed.
    bool fill(float *h)
    {
        std::vector<int> all, left;
        for (int i = 0; i < side * side; ++i)
            if (bad[i])
                all.push_back(i);
        if (all.empty() || (int)all.size() == side * side)
            return false;
        std::vector<uint8_t> open(bad);
        left = all;
        std::vector<std::pair<int, float>> got;
        const auto around = [&](int i, auto &&take) {
            const int x = i % side, y = i / side;
            if (x > 0) take(i - 1);
            if (x < side - 1) take(i + 1);
            if (y > 0) take(i - side);
            if (y < side - 1) take(i + side);
        };
        while (!left.empty())
        {
            got.clear();
            next.clear();
            for (int i : left)
            {
                float sum = 0.0f;
                int c = 0;
                around(i, [&](int j) { if (!open[j]) sum += h[j], ++c; });
                if (c) got.push_back({i, sum / (float)c});
                else next.push_back(i);
            }
            for (const auto &g : got)
                h[g.first] = g.second, open[g.first] = 0;
            left.swap(next);
        }
        for (int pass = 0; pass < 60; ++pass)
            for (int i : all)
            {
                float sum = 0.0f;
                int c = 0;
                around(i, [&](int j) { sum += h[j], ++c; });
                h[i] = sum / (float)c;
            }
        return true;
    }
};
}

int terrainDropNeedles(float *h, int side, int zoom, int y)
{
    const size_t count = (size_t)side * side;
    const auto mm = std::minmax_element(h, h + count);
    constexpr float kLeast = 250.0f;
    if (side <= kPad || *mm.second - *mm.first < kLeast)
        return 0;
    const double pi = 3.14159265358979, lat = std::atan(std::sinh(pi * (1.0 - 2.0 * (y + 0.5) / std::exp2((double)zoom))));
    Work w;
    w.side = side, w.n = side + 2 * kPad;
    w.pixelM = (float)(40075016.686 * std::cos(lat) / (side * std::exp2((double)zoom)));
    w.fine = zoom >= 11;
    w.pad.resize((size_t)w.n * w.n), w.tmp.resize(w.pad.size());
    w.bad.assign(count, 0);
    for (float sign : {1.0f, -1.0f})
        w.mark(h, sign, 3.0f, kLeast, true);
    if (!w.fill(h))
        return 0;
    // A tile with one has more, lower ones. On gentle ground (no wall to take for one) they go too.
    std::vector<float> sorted(h, h + count);
    const auto at = [&](double q) { auto it = sorted.begin() + (ptrdiff_t)(q * (double)(count - 1)); std::nth_element(sorted.begin(), it, sorted.end()); return *it; };
    if (at(0.95) - at(0.05) < 200.0f)
    {
        const std::vector<float> was(h, h + count);
        for (float sign : {1.0f, -1.0f})
            w.mark(was.data(), sign, 1.2f, 60.0f, false);
        w.fill(h);
    }
    return (int)std::count(w.bad.begin(), w.bad.end(), (uint8_t)1);
}
