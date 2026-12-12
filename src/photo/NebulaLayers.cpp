// Photo mode's nebula emission layers: the manifest, the decode, the resampling (NebulaLayers.h).
#include "photo/NebulaLayers.h"

#include <nlohmann/json.hpp>

#include "stb_image.h" // the implementation lives in UIRenderer.cpp (the app) or in the tool's main.cpp

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <future>
#include <sstream>
#include <thread>

namespace photo
{
namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr double kRad = kPi / 180.0;
constexpr double kArcsec = kPi / 648000.0;
const char *kLineKeys[kNebulaLines] = {"halpha", "oiii", "sii"};

double nowMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
inline double dot3(const double a[3], const double b[3]) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }

// fn(first, last) over [0, n) on up to `threads` threads, in chunks of rows.
template <class F> void parallelRows(int n, int threads, F fn)
{
    if (n <= 0) return;
    int t = threads > 0 ? threads : (int)std::thread::hardware_concurrency();
    t = std::clamp(t, 1, 16);
    t = std::min(t, std::max(1, n / 8));
    if (t <= 1)
    {
        fn(0, n);
        return;
    }
    std::atomic<int> next{0};
    const int chunk = std::max(1, n / (t * 4));
    auto work = [&]() {
        for (;;)
        {
            const int a = next.fetch_add(chunk);
            if (a >= n) return;
            fn(a, std::min(n, a + chunk));
        }
    };
    std::vector<std::thread> pool;
    for (int i = 1; i < t; ++i) pool.emplace_back(work);
    work();
    for (std::thread &th : pool) th.join();
}

// The reference's _bin_nanmean: m x m box means over the pixels that have data (the last row / column padded).
std::shared_ptr<NebulaLayers::Image> binImage(const NebulaLayers::Image &src, int m)
{
    auto out = std::make_shared<NebulaLayers::Image>();
    out->w = (src.w + m - 1) / m;
    out->h = (src.h + m - 1) / m;
    out->v.assign((size_t)out->w * out->h, 0.0f);
    std::vector<uint8_t> good((size_t)out->w * out->h, 1);
    bool whole = true;
    for (int by = 0; by < out->h; ++by)
        for (int bx = 0; bx < out->w; ++bx)
        {
            double sum = 0.0;
            int cnt = 0;
            for (int y = by * m; y < std::min(src.h, by * m + m); ++y)
                for (int x = bx * m; x < std::min(src.w, bx * m + m); ++x)
                {
                    const size_t i = (size_t)y * src.w + x;
                    if (!src.good.empty() && !src.good[i]) continue;
                    sum += src.v[i];
                    ++cnt;
                }
            const size_t o = (size_t)by * out->w + bx;
            if (cnt > 0) out->v[o] = (float)(sum / cnt);
            else good[o] = 0, whole = false;
        }
    if (!whole) out->good = std::move(good);
    return out;
}

inline double smooth01(double t)
{
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// The rectangle [x0, x1) x [y0, y1) of a view cut to a layer's footprint there: a quadrilateral (both grids are
// central projections of the same sphere), so its corners bound it. A corner behind the view leaves the rectangle.
void layerBox(const NebulaLayerInfo &L, const NebulaView &view, int &x0, int &y0, int &x1, int &y1)
{
    const double s = L.scaleArcsec * kArcsec;
    double bx0 = 1e30, by0 = 1e30, bx1 = -1e30, by1 = -1e30;
    // A layer whose four corners all lie behind the view (87 degrees off its axis or more) has nothing in it: its
    // tangent plane is linear in the corners, so no point of it comes forward of that either. (Until 2026-12-12 such a
    // layer kept the whole rectangle: a 147-degree `landscape` frame rendered every layer near its horizon over all
    // 6.6 M pixels, three lines each, to put nothing in: 1.5 s of a 1.9 s composite.) Some corners behind: the whole
    // rectangle, as before (an underlay face straddling the view's edge).
    int behind = 0;
    for (int c = 0; c < 4; ++c)
    {
        const double col = (c & 1) ? L.width - 0.5 : -0.5, row = (c & 2) ? L.height - 0.5 : -0.5;
        const double xi = -(col - (L.width / 2.0 - 1.0)) * s, eta = -(row - L.height / 2.0) * s;
        double d[3];
        for (int i = 0; i < 3; ++i) d[i] = L.centre[i] + L.east[i] * xi + L.north[i] * eta;
        behind += dot3(d, view.fwd) < 0.05 * std::sqrt(dot3(d, d)) ? 1 : 0;
    }
    if (behind == 4)
    {
        x1 = x0, y1 = y0;
        return;
    }
    if (behind > 0) return;
    for (int c = 0; c < 4; ++c)
    {
        const double col = (c & 1) ? L.width - 0.5 : -0.5, row = (c & 2) ? L.height - 0.5 : -0.5;
        const double xi = -(col - (L.width / 2.0 - 1.0)) * s, eta = -(row - L.height / 2.0) * s;
        double d[3];
        for (int i = 0; i < 3; ++i) d[i] = L.centre[i] + L.east[i] * xi + L.north[i] * eta;
        const double cz = dot3(d, view.fwd);
        const double px = view.centreX + view.focalPx * dot3(d, view.right) / cz, py = view.centreY - view.focalPx * dot3(d, view.up) / cz;
        bx0 = std::min(bx0, px), bx1 = std::max(bx1, px), by0 = std::min(by0, py), by1 = std::max(by1, py);
    }
    x0 = std::max(x0, (int)std::floor(std::clamp(bx0, -1e9, 1e9)) - 1);
    y0 = std::max(y0, (int)std::floor(std::clamp(by0, -1e9, 1e9)) - 1);
    x1 = std::min(x1, (int)std::ceil(std::clamp(bx1, -1e9, 1e9)) + 1);
    y1 = std::min(y1, (int)std::ceil(std::clamp(by1, -1e9, 1e9)) + 1);
}
} // namespace

const char *nebulaLineKey(int line) { return line >= 0 && line < kNebulaLines ? kLineKeys[line] : "?"; }

int nebulaLineIndex(const std::string &key)
{
    for (int i = 0; i < kNebulaLines; ++i)
        if (key == kLineKeys[i]) return i;
    return -1;
}

double NebulaLayerInfo::featherPx(double fraction) const
{
    if (underlay) return edgePx;
    if (fraction <= 0.0) return 0.0;
    return std::clamp(fraction * std::min(width, height), 4.0, kNebulaFeatherMaxPx);
}

NebulaView NebulaView::fromRaDecRoll(double raDeg, double decDeg, double rollDeg, double scaleArcsec, int width, int height)
{
    const double a = raDeg * kRad, d = decDeg * kRad, t = rollDeg * kRad;
    const double c[3] = {std::cos(d) * std::cos(a), std::cos(d) * std::sin(a), std::sin(d)};
    const double e[3] = {-std::sin(a), std::cos(a), 0.0};
    const double n[3] = {-std::sin(d) * std::cos(a), -std::sin(d) * std::sin(a), std::cos(d)};
    NebulaView v;
    for (int i = 0; i < 3; ++i)
    {
        v.fwd[i] = c[i];
        v.right[i] = -e[i] * std::cos(t) + n[i] * std::sin(t); // xi = -u cos t + v sin t, eta = u sin t + v cos t
        v.up[i] = e[i] * std::sin(t) + n[i] * std::cos(t);
    }
    v.focalPx = 1.0 / (scaleArcsec * kArcsec);
    v.centreX = 0.5 * width;
    v.centreY = 0.5 * height;
    return v;
}

bool NebulaLayers::open(const std::string &folder, std::string *err)
{
    layers_.clear();
    layerCount_ = 0;
    underlayName_.clear();
    clearCache();
    folder_ = folder;
    std::ifstream f(std::filesystem::path(folder) / "manifest.json", std::ios::binary);
    if (!f)
    {
        if (err) *err = "cannot open " + folder + "/manifest.json";
        return false;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    const nlohmann::json j = nlohmann::json::parse(ss.str(), nullptr, false, true);
    if (j.is_discarded() || !j.is_object() || !j.contains("layers") || !j["layers"].is_array())
    {
        if (err) *err = "manifest.json: not an object with a \"layers\" array";
        return false;
    }
    if (j.contains("lines") && j["lines"].is_object())
        for (int l = 0; l < kNebulaLines; ++l)
            if (j["lines"].contains(kLineKeys[l]) && j["lines"][kLineKeys[l]].is_object())
                wavelengthNm_[l] = j["lines"][kLineKeys[l]].value("wavelength_nm", wavelengthNm_[l]);
    // A layer's entry; a face of the underlay is the same thing with no catalogue ids.
    auto add = [&](const nlohmann::json &e, bool underlay, double edgePx) {
        if (!e.is_object()) return;
        NebulaLayerInfo L;
        L.underlay = underlay;
        L.edgePx = edgePx;
        L.id = e.value("id", std::string());
        L.name = e.value("name", L.id);
        L.source = e.value("source", std::string());
        L.caveat = e.value("caveat", std::string());
        if (e.contains("catalog") && e["catalog"].is_array())
            for (const auto &c : e["catalog"])
                if (c.is_string()) L.catalog.push_back(c.get<std::string>());
        L.raDeg = e.value("ra", 0.0);
        L.decDeg = e.value("dec", 0.0);
        L.width = e.value("width", 0);
        L.height = e.value("height", 0);
        L.scaleArcsec = e.value("scale_arcsec", 0.0);
        if (L.id.empty() || L.width < 2 || L.height < 2 || !(L.scaleArcsec > 0.0) || !e.contains("lines") || !e["lines"].is_object()) return;
        bool any = false;
        for (int l = 0; l < kNebulaLines; ++l)
        {
            if (!e["lines"].contains(kLineKeys[l]) || !e["lines"][kLineKeys[l]].is_object()) continue;
            const auto &ln = e["lines"][kLineKeys[l]];
            NebulaLineInfo &I = L.line[l];
            I.file = ln.value("file", std::string());
            I.overview = ln.value("overview", std::string());
            I.a = ln.value("a", 0.0);
            I.b = ln.value("b", 0.0);
            I.c = ln.value("c", 0.0);
            I.wavelengthNm = ln.value("wavelength_nm", wavelengthNm_[l]);
            I.peakR = ln.value("peak_R", 0.0);
            I.backgroundR = ln.value("background_R", 0.0);
            I.noiseR = ln.value("noise_R", 0.0);
            I.clips = ln.contains("clips") && ln["clips"].is_boolean() && ln["clips"].get<bool>();
            I.plateauArcmin2 = ln.contains("plateau_arcmin2") && ln["plateau_arcmin2"].is_number() ? ln["plateau_arcmin2"].get<double>() : 0.0;
            if (ln.contains("border_match") && ln["border_match"].is_object() && ln["border_match"].contains("surface") &&
                ln["border_match"]["surface"].is_array() && ln["border_match"]["surface"].size() == 4)
            {
                I.hasBorderMatch = true;
                for (int k = 0; k < 4; ++k)
                    I.borderMatch[k] = ln["border_match"]["surface"][(size_t)k].is_number() ? ln["border_match"]["surface"][(size_t)k].get<double>() : 0.0;
            }
            I.present = !I.file.empty() && I.b > 0.0;
            any = any || I.present;
        }
        if (!any) return;
        const double a = L.raDeg * kRad, d = L.decDeg * kRad;
        L.centre[0] = std::cos(d) * std::cos(a), L.centre[1] = std::cos(d) * std::sin(a), L.centre[2] = std::sin(d);
        L.east[0] = -std::sin(a), L.east[1] = std::cos(a), L.east[2] = 0.0;
        L.north[0] = -std::sin(d) * std::cos(a), L.north[1] = -std::sin(d) * std::sin(a), L.north[2] = std::cos(d);
        const double hx = 0.5 * L.width * L.scaleArcsec * kArcsec, hy = 0.5 * L.height * L.scaleArcsec * kArcsec;
        L.halfDiagRad = std::atan(std::sqrt(hx * hx + hy * hy)) + L.scaleArcsec * kArcsec;
        layers_.push_back(std::move(L));
    };
    for (const auto &e : j["layers"]) add(e, false, 0.0);
    layerCount_ = (int)layers_.size();
    if (layerCount_ > 0 && j.contains("underlay") && j["underlay"].is_object() && j["underlay"].contains("faces") && j["underlay"]["faces"].is_array())
    {
        const auto &u = j["underlay"];
        underlayName_ = u.value("name", std::string("underlay"));
        const double edgePx = u.contains("feather_px") && u["feather_px"].is_number() ? std::max(0.0, u["feather_px"].get<double>()) : 0.0;
        for (const auto &e : u["faces"]) add(e, true, edgePx);
    }
    if (layers_.empty())
    {
        if (err) *err = "manifest.json: no usable layers";
        return false;
    }
    return true;
}

int NebulaLayers::find(const std::string &id) const
{
    for (size_t i = 0; i < layers_.size(); ++i)
        if (layers_[i].id == id) return (int)i;
    return -1;
}

int NebulaLayers::findCatalogId(const std::string &catalogId) const
{
    for (size_t i = 0; i < layers_.size(); ++i)
        for (const std::string &c : layers_[i].catalog)
            if (c == catalogId) return (int)i;
    return -1;
}

std::vector<int> NebulaLayers::covering(const double dir[3], double radiusRad, int line) const
{
    std::vector<int> out;
    for (size_t i = 0; i < (size_t)layerCount_; ++i)
    {
        const NebulaLayerInfo &L = layers_[i];
        if (line >= 0 && !L.line[line].present) continue;
        const double sep = std::acos(std::clamp(dot3(dir, L.centre), -1.0, 1.0));
        if (sep <= radiusRad + L.halfDiagRad) out.push_back((int)i);
    }
    std::stable_sort(out.begin(), out.end(), [&](int a, int b) { return layers_[(size_t)a].scaleArcsec < layers_[(size_t)b].scaleArcsec; });
    return out;
}

std::vector<int> NebulaLayers::underlayCovering(const double dir[3], double radiusRad) const
{
    std::vector<int> out;
    for (size_t i = (size_t)layerCount_; i < layers_.size(); ++i)
    {
        const double sep = std::acos(std::clamp(dot3(dir, layers_[i].centre), -1.0, 1.0));
        if (sep <= radiusRad + layers_[i].halfDiagRad) out.push_back((int)i);
    }
    return out;
}

// ── The decoded images ────────────────────────────────────────────────────────────────────────────────────────────
void NebulaLayers::setCacheLimit(size_t bytes)
{
    {
        std::lock_guard<std::mutex> lk(mutex_);
        cacheLimit_ = bytes;
    }
    trim();
}

size_t NebulaLayers::cacheBytes() const
{
    std::lock_guard<std::mutex> lk(mutex_);
    size_t n = 0;
    for (const auto &kv : cache_) n += kv.second.img->bytes();
    return n;
}

void NebulaLayers::clearCache()
{
    std::lock_guard<std::mutex> lk(mutex_);
    cache_.clear();
}

std::shared_ptr<const NebulaLayers::Image> NebulaLayers::cached(uint64_t key)
{
    std::lock_guard<std::mutex> lk(mutex_);
    const auto it = cache_.find(key);
    if (it == cache_.end()) return nullptr;
    it->second.used = ++tick_;
    return it->second.img;
}

void NebulaLayers::store(uint64_t key, std::shared_ptr<const Image> img)
{
    {
        std::lock_guard<std::mutex> lk(mutex_);
        Entry &e = cache_[key];
        e.img = std::move(img);
        e.used = ++tick_;
    }
    trim();
}

// Least recently used first out, while over the limit. An image a render still holds stays.
void NebulaLayers::trim()
{
    std::lock_guard<std::mutex> lk(mutex_);
    size_t total = 0;
    for (const auto &kv : cache_) total += kv.second.img->bytes();
    while (total > cacheLimit_)
    {
        auto victim = cache_.end();
        for (auto it = cache_.begin(); it != cache_.end(); ++it)
            if (it->second.img.use_count() == 1 && (victim == cache_.end() || it->second.used < victim->second.used)) victim = it;
        if (victim == cache_.end()) break;
        total -= victim->second.img->bytes();
        cache_.erase(victim);
    }
}

std::shared_ptr<const NebulaLayers::Image> NebulaLayers::decode(int layer, int line, bool overview, std::string *err)
{
    const NebulaLayerInfo &L = layers_[(size_t)layer];
    const NebulaLineInfo &I = L.line[line];
    const std::string name = overview ? I.overview : I.file;
    const double t0 = nowMs();
    std::vector<unsigned char> bytes;
    {
        std::ifstream f(std::filesystem::path(folder_) / name, std::ios::binary);
        if (f) bytes.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    }
    if (name.empty() || bytes.empty())
    {
        if (err) *err = "cannot read " + folder_ + "/" + name;
        return nullptr;
    }
    int w = 0, h = 0, n = 0;
    stbi_us *px = stbi_load_16_from_memory(bytes.data(), (int)bytes.size(), &w, &h, &n, 1);
    const int wantW = overview ? (L.width + 3) / 4 : L.width, wantH = overview ? (L.height + 3) / 4 : L.height;
    if (!px || w != wantW || h != wantH)
    {
        if (err) *err = name + (px ? ": not the manifest's size" : ": not a PNG stb_image reads");
        if (px) stbi_image_free(px);
        return nullptr;
    }
    // Stored code -> Rayleighs through a table (65,536 values): R = c + a (exp(b (v - 1)) - 1), 0 = no data.
    std::vector<float> lut(65536);
    lut[0] = 0.0f;
    for (int v = 1; v < 65536; ++v) lut[(size_t)v] = (float)(I.c + I.a * std::expm1(I.b * (v - 1.0)));
    auto img = std::make_shared<Image>();
    img->w = w;
    img->h = h;
    const size_t count = (size_t)w * h;
    img->v.resize(count);
    size_t holes = 0;
    for (size_t i = 0; i < count; ++i)
    {
        img->v[i] = lut[px[i]];
        holes += px[i] == 0 ? 1u : 0u;
    }
    if (holes)
    {
        img->good.resize(count);
        for (size_t i = 0; i < count; ++i) img->good[i] = px[i] != 0 ? 1 : 0;
    }
    stbi_image_free(px);
    {
        std::lock_guard<std::mutex> lk(mutex_);
        ++decodes_;
        decodeMs_ += nowMs() - t0;
    }
    return img;
}

std::shared_ptr<const NebulaLayers::Image> NebulaLayers::image(int layer, int line, int bin, std::string *err)
{
    if (layer < 0 || layer >= (int)layers_.size() || line < 0 || line >= kNebulaLines || !layers_[(size_t)layer].line[line].present || bin < 1)
    {
        if (err) *err = "no such layer / line";
        return nullptr;
    }
    auto keyOf = [&](int b) { return ((uint64_t)layer << 32) | ((uint64_t)line << 24) | (uint64_t)b; };
    if (auto hit = cached(keyOf(bin))) return hit;
    const bool overview = bin >= 4;
    const int baseBin = overview ? 4 : 1, extra = overview ? bin / 4 : bin;
    std::shared_ptr<const Image> base = cached(keyOf(baseBin));
    if (!base)
    {
        base = decode(layer, line, overview, err);
        if (!base) return nullptr;
        store(keyOf(baseBin), base);
    }
    if (extra <= 1) return base;
    std::shared_ptr<const Image> binned = binImage(*base, extra);
    store(keyOf(bin), binned);
    return binned;
}

// The reference's choice of source: the integer part of the scale ratio, in whole overview steps from 4 up.
int NebulaLayers::binFor(double ratio)
{
    int m = std::max(1, (int)std::floor(ratio));
    if (m >= 4) m = 4 * (m / 4);
    return m;
}

// ── One layer onto a rectangle ────────────────────────────────────────────────────────────────────────────────────
bool NebulaLayers::renderLayer(int layer, int line, const NebulaView &view, int x0, int y0, int x1, int y1, NebulaRender &out,
                               double featherFraction, std::string *err, bool borderSurface)
{
    out = NebulaRender{};
    if (layer < 0 || layer >= (int)layers_.size() || line < 0 || line >= kNebulaLines || !layers_[(size_t)layer].line[line].present)
    {
        if (err) *err = "no such layer / line";
        return false;
    }
    const NebulaLayerInfo &L = layers_[(size_t)layer];
    const double s = L.scaleArcsec * kArcsec;
    layerBox(L, view, x0, y0, x1, y1);
    out.x0 = x0, out.y0 = y0;
    if (x1 <= x0 || y1 <= y0) return true; // nothing of it in the rectangle
    const double ratio = view.scaleArcsec() / L.scaleArcsec;
    const int m = binFor(ratio);
    const int k = ratio > 1.0 + 1e-9 ? std::clamp((int)std::ceil(2.0 * ratio / m), 1, 8) : 1;
    const std::shared_ptr<const Image> src = image(layer, line, m, err);
    if (!src) return false;
    out.w = x1 - x0, out.h = y1 - y0;
    out.bin = m, out.samples = k;
    out.value.assign((size_t)out.w * out.h, 0.0f);
    out.cover.assign((size_t)out.w * out.h, 0.0f);
    const int sw = src->w, sh = src->h;
    const float *sv = src->v.data();
    const uint8_t *sg = src->good.empty() ? nullptr : src->good.data();
    // A direction d = fwd + right u - up v is linear in the pixel, so are its components along the layer's axes.
    const double f = view.focalPx;
    const double eR = dot3(view.right, L.east) / f, eU = -dot3(view.up, L.east) / f, eF = dot3(view.fwd, L.east);
    const double nR = dot3(view.right, L.north) / f, nU = -dot3(view.up, L.north) / f, nF = dot3(view.fwd, L.north);
    const double cR = dot3(view.right, L.centre) / f, cU = -dot3(view.up, L.centre) / f, cF = dot3(view.fwd, L.centre);
    const double colC = L.width / 2.0 - 1.0, rowC = L.height / 2.0, half = (m - 1) / 2.0;
    const double feather = featherFraction < 0.0 ? 0.0 : L.featherPx(featherFraction);
    const NebulaLineInfo &LI = L.line[line];
    const bool surface = borderSurface && LI.hasBorderMatch;
    if (surface) out.surface.assign((size_t)out.w * out.h, 0.0f);
    const int W = out.w;
    parallelRows(out.h, threads, [&](int ya, int yb) {
        for (int yy = ya; yy < yb; ++yy)
        {
            float *dv = out.value.data() + (size_t)yy * W, *dc = out.cover.data() + (size_t)yy * W;
            for (int xx = 0; xx < W; ++xx)
            {
                double acc = 0.0;
                int cnt = 0;
                for (int sy = 0; sy < k; ++sy)
                {
                    const double Y = (y0 + yy) + (sy + 0.5) / k - view.centreY;
                    for (int sx = 0; sx < k; ++sx)
                    {
                        const double X = (x0 + xx) + (sx + 0.5) / k - view.centreX;
                        const double den = cF + cR * X + cU * Y;
                        if (!(den > 1e-6)) continue;
                        const double xi = (eF + eR * X + eU * Y) / den, eta = (nF + nR * X + nU * Y) / den;
                        const double cb = (colC - xi / s - half) / m, rb = (rowC - eta / s - half) / m;
                        if (rb < -0.5 || rb > sh - 0.5 || cb < -0.5 || cb > sw - 0.5) continue;
                        const double cc = std::clamp(cb, 0.0, sw - 1.0), rc = std::clamp(rb, 0.0, sh - 1.0);
                        const int i0 = std::min((int)cc, sw - 1), j0 = std::min((int)rc, sh - 1);
                        const int i1 = std::min(i0 + 1, sw - 1), j1 = std::min(j0 + 1, sh - 1);
                        const double fx = cc - i0, fy = rc - j0;
                        const size_t a = (size_t)j0 * sw, b = (size_t)j1 * sw;
                        double val = (sv[a + i0] * (1.0 - fx) + sv[a + i1] * fx) * (1.0 - fy) + (sv[b + i0] * (1.0 - fx) + sv[b + i1] * fx) * fy;
                        if (sg)
                        {
                            const double wgt = (sg[a + i0] * (1.0 - fx) + sg[a + i1] * fx) * (1.0 - fy) + (sg[b + i0] * (1.0 - fx) + sg[b + i1] * fx) * fy;
                            if (!(wgt > 0.5)) continue;
                            val /= wgt;
                        }
                        acc += val;
                        ++cnt;
                    }
                }
                if (!cnt) continue;
                dv[xx] = (float)(acc / cnt);
                double cov = (double)cnt / (k * k);
                if (feather > 0.0 || surface)
                {
                    // The layer pixel under the pixel's centre: the distance to the layer's edge, the border surface.
                    const double X = (x0 + xx) + 0.5 - view.centreX, Y = (y0 + yy) + 0.5 - view.centreY;
                    const double den = cF + cR * X + cU * Y;
                    const double col = colC - (eF + eR * X + eU * Y) / den / s, row = rowC - (nF + nR * X + nU * Y) / den / s;
                    if (feather > 0.0)
                    {
                        const double edge = std::min(std::min(col + 0.5, L.width - 0.5 - col), std::min(row + 0.5, L.height - 0.5 - row));
                        cov *= smooth01(edge / feather);
                    }
                    if (surface)
                    {
                        const double u = (col - (L.width - 1) / 2.0) / (L.width / 2.0), v = (row - (L.height - 1) / 2.0) / (L.height / 2.0);
                        out.surface[(size_t)yy * W + xx] = (float)(LI.borderMatch[0] + LI.borderMatch[1] * u + LI.borderMatch[2] * v + LI.borderMatch[3] * u * v);
                    }
                }
                dc[xx] = (float)cov;
            }
        }
    });
    return true;
}

void NebulaLayers::box(int layer, const NebulaView &view, int &x0, int &y0, int &x1, int &y1) const
{
    if (layer < 0 || layer >= (int)layers_.size())
    {
        x1 = x0, y1 = y0;
        return;
    }
    layerBox(layers_[(size_t)layer], view, x0, y0, x1, y1);
}

// ── Every layer, as electrons ─────────────────────────────────────────────────────────────────────────────────────
bool NebulaLayers::composite(const NebulaView &view, const CompositeParams &p, Composite &out, std::string *err)
{
    out = Composite{};
    const int nb = std::clamp(p.bands, 1, 3);
    bool lineOn[kNebulaLines];
    bool anyLine = false;
    for (int l = 0; l < kNebulaLines; ++l)
    {
        lineOn[l] = false;
        for (int b = 0; b < nb; ++b) lineOn[l] = lineOn[l] || p.k[l][b] != 0.0;
        anyLine = anyLine || lineOn[l];
    }
    if (!anyLine || p.use.empty() || p.x1 <= p.x0 || p.y1 <= p.y0) return true;
    // Coarsest first: the finer layer is laid over it.
    struct Item
    {
        int layer;
        double gain;
        NebulaRender box; // geometry only until rendered
    };
    std::vector<Item> items;
    for (size_t i = 0; i < p.use.size(); ++i)
        if (p.use[i] >= 0 && p.use[i] < (int)layers_.size()) items.push_back({p.use[i], i < p.gain.size() ? p.gain[i] : 1.0, {}});
    // ... and the underlay's faces before any of them, in the manifest's order.
    std::stable_sort(items.begin(), items.end(), [&](const Item &a, const Item &b) {
        const NebulaLayerInfo &la = layers_[(size_t)a.layer], &lb = layers_[(size_t)b.layer];
        if (la.underlay != lb.underlay) return la.underlay;
        if (la.underlay) return a.layer < b.layer;
        return la.scaleArcsec != lb.scaleArcsec ? la.scaleArcsec > lb.scaleArcsec : a.layer < b.layer;
    });
    // Decode what the renders will open, in parallel (a layer's three lines are three files).
    const double t0 = nowMs();
    const uint64_t decodes0 = decodes_;
    {
        std::vector<std::future<void>> jobs;
        for (const Item &it : items)
        {
            if (!(it.gain > 0.0)) continue;
            const int m = binFor(view.scaleArcsec() / layers_[(size_t)it.layer].scaleArcsec);
            for (int l = 0; l < kNebulaLines; ++l)
                if (lineOn[l] && layers_[(size_t)it.layer].line[l].present)
                    jobs.push_back(std::async(std::launch::async, [this, layer = it.layer, l, m]() { (void)image(layer, l, m, nullptr); }));
        }
        for (auto &j : jobs) j.get();
    }
    out.decodeMs = nowMs() - t0;
    out.decodes = (int)(decodes_ - decodes0);
    const double t1 = nowMs();
    // The union of the layers' boxes: what the planes cover.
    int ux0 = p.x1, uy0 = p.y1, ux1 = p.x0, uy1 = p.y0;
    out.layers.resize(items.size());
    for (size_t i = 0; i < items.size(); ++i)
    {
        const NebulaLayerInfo &L = layers_[(size_t)items[i].layer];
        CompositeLayer &cl = out.layers[i];
        cl.layer = items[i].layer;
        bool carries = false;
        for (int l = 0; l < kNebulaLines; ++l) carries = carries || (lineOn[l] && L.line[l].present);
        if (!carries || !(items[i].gain > 0.0)) continue;
        int bx0 = p.x0, by0 = p.y0, bx1 = p.x1, by1 = p.y1;
        layerBox(L, view, bx0, by0, bx1, by1);
        if (bx1 <= bx0 || by1 <= by0) continue;
        cl.x0 = bx0, cl.y0 = by0, cl.x1 = bx1, cl.y1 = by1;
        ux0 = std::min(ux0, bx0), uy0 = std::min(uy0, by0), ux1 = std::max(ux1, bx1), uy1 = std::max(uy1, by1);
    }
    if (ux1 <= ux0 || uy1 <= uy0) return true;
    out.x0 = ux0, out.y0 = uy0, out.w = ux1 - ux0, out.h = uy1 - uy0;
    out.planes.assign((size_t)nb * out.w * out.h, 0.0f);
    std::vector<float> buf;
    std::string firstErr;
    for (int l = 0; l < kNebulaLines; ++l)
    {
        if (!lineOn[l]) continue;
        std::vector<NebulaRender> rs(items.size());
        // Is the underlay drawn? Then every line's border surface comes off in place of background_R: an H-alpha
        // edge meets the underlay, an [OIII] or [SII] edge meets zero along its own plane.
        bool under = false;
        for (size_t i = 0; i < items.size(); ++i) under = under || (layers_[(size_t)items[i].layer].underlay && items[i].gain > 0.0);
        for (size_t i = 0; i < items.size(); ++i)
        {
            const NebulaLayerInfo &L = layers_[(size_t)items[i].layer];
            const CompositeLayer &cl = out.layers[i];
            if (!L.line[l].present || cl.x1 <= cl.x0) continue;
            std::string e;
            const double tr0 = nowMs();
            out.layers[i].px = (cl.x1 - cl.x0) * (cl.y1 - cl.y0);
            struct AddMs
            {
                double &ms, t0;
                ~AddMs() { ms += nowMs() - t0; }
            } addMs{out.layers[i].ms, tr0};
            if (!renderLayer(items[i].layer, l, view, cl.x0, cl.y0, cl.x1, cl.y1, rs[i], p.featherFraction, &e,
                             under && p.subtractBackground && !L.underlay))
            {
                if (firstErr.empty()) firstErr = L.id + " " + kLineKeys[l] + ": " + e;
                rs[i] = NebulaRender{};
                continue;
            }
            out.layers[i].bin = rs[i].bin, out.layers[i].samples = rs[i].samples;
        }
        buf.assign((size_t)out.w * out.h, 0.0f);
        const double invF = 1.0 / view.focalPx;
        for (size_t i = 0; i < items.size(); ++i)
        {
            const NebulaRender &r = rs[i];
            if (r.w <= 0) continue;
            const NebulaLayerInfo &L = layers_[(size_t)items[i].layer];
            const double bg = p.subtractBackground && !L.underlay ? L.line[l].backgroundR : 0.0, gain = items[i].gain;
            const float *surf = r.surface.empty() ? nullptr : r.surface.data();
            std::vector<double> rowSum((size_t)r.h, 0.0);
            parallelRows(r.h, threads, [&](int ya, int yb) {
                for (int yy = ya; yy < yb; ++yy)
                {
                    const int ty = r.y0 + yy;
                    if (ty < out.y0 || ty >= out.y0 + out.h) continue;
                    float *dst = buf.data() + (size_t)(ty - out.y0) * out.w;
                    const float *v = r.value.data() + (size_t)yy * r.w, *c = r.cover.data() + (size_t)yy * r.w;
                    const float *sf = surf ? surf + (size_t)yy * r.w : nullptr;
                    const double vy = (ty + 0.5 - view.centreY) * invF;
                    double sum = 0.0;
                    for (int xx = 0; xx < r.w; ++xx)
                    {
                        const int tx = r.x0 + xx;
                        if (tx < out.x0 || tx >= out.x0 + out.w || c[xx] <= 0.0f) continue;
                        const double a = c[xx], val = ((double)v[xx] - (sf ? (double)sf[xx] : bg)) * gain;
                        float &d = dst[tx - out.x0];
                        d = (float)(d * (1.0 - a) + val * a);
                        double w = a * val;
                        if (p.pixelSolidAngle)
                        {
                            const double ux = (tx + 0.5 - view.centreX) * invF;
                            w *= std::pow(1.0 + ux * ux + vy * vy, -1.5);
                        }
                        sum += w;
                    }
                    rowSum[(size_t)yy] = sum;
                }
            });
            double sum = 0.0;
            for (const double v : rowSum) sum += v;
            for (int b = 0; b < nb; ++b) out.layers[i].electrons[b] += sum * p.k[l][b];
        }
        // This line into the bands.
        std::vector<double> rowTot((size_t)out.h * 3, 0.0);
        parallelRows(out.h, threads, [&](int ya, int yb) {
            for (int yy = ya; yy < yb; ++yy)
            {
                const float *src = buf.data() + (size_t)yy * out.w;
                const double vy = (out.y0 + yy + 0.5 - view.centreY) * invF;
                for (int b = 0; b < nb; ++b)
                {
                    const double kk = p.k[l][b];
                    if (kk == 0.0) continue;
                    float *dst = out.planes.data() + ((size_t)b * out.h + yy) * out.w;
                    double tot = 0.0;
                    for (int xx = 0; xx < out.w; ++xx)
                    {
                        if (src[xx] == 0.0f) continue;
                        double e = kk * src[xx];
                        if (p.pixelSolidAngle)
                        {
                            const double ux = (out.x0 + xx + 0.5 - view.centreX) * invF;
                            e *= std::pow(1.0 + ux * ux + vy * vy, -1.5);
                        }
                        dst[xx] += (float)e;
                        tot += e;
                    }
                    rowTot[(size_t)yy * 3 + b] = tot;
                }
            }
        });
        for (int yy = 0; yy < out.h; ++yy)
            for (int b = 0; b < nb; ++b) out.total[b] += rowTot[(size_t)yy * 3 + b];
    }
    out.resampleMs = nowMs() - t1;
    if (!firstErr.empty() && err) *err = firstErr;
    trim();
    return firstErr.empty();
}

} // namespace photo
