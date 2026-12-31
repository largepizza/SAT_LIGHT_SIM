// RECORDED STORMS (clouds_v2.storm_model 1; docs/subsystems/weather.md "Storm volumes"): the storm library
// (tools/storm_bake -> assets/storms/storms.slib) and the two atlases the cloud shaders read it from (cv2_stormvol.glsl).
//
// A recording is a row of key frames; a frame is a margin volume and a small motion volume at three levels. The coarsest
// level of EVERY frame stays in the atlas, so a storm has its shape at once after any jump in time; the finer two are
// streamed for the frames round "now" of the storms large in the view: a worker reads and unpacks them, a few megabytes a
// frame are copied by the frame's own command buffer. What is drawn is a function of the sim time; which level it is drawn
// from depends on what has arrived. While a picture is being exported the frame waits for its volumes instead.
#include "SatelliteSim.h"

#include "../FrameProfile.h"
#include "../Log.h"
#include "../VulkanContext.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <fstream>
#include <mutex>
#include <nlohmann/json.hpp>
#include <sstream>
#include <thread>
#include <tuple>
#include <unordered_map>

extern "C" int stbi_zlib_decode_buffer(char *obuffer, int olen, const char *ibuffer, int ilen);   // (stb_image, UIRenderer.cpp)

namespace
{
constexpr double kRe = 6371000.0;   // (= common.glsl's R_EARTH as the storm code uses it)
// The atlas: 5 x 5 x 2 cells; a cell holds one full frame, 8 half ones or 64 quarter ones.
#ifdef __EMSCRIPTEN__
constexpr uint32_t kCellsX = 5, kCellsY = 5, kCellsZ = 1, kCells = kCellsX * kCellsY * kCellsZ;   // (no full frames there: web/README.md "Recorded storms")
#else
constexpr uint32_t kCellsX = 5, kCellsY = 5, kCellsZ = 2, kCells = kCellsX * kCellsY * kCellsZ;   // = cv2_stormvol.glsl kCv2VolSlots
#endif
constexpr uint32_t kNX = 192, kNZ = 96, kVX = 48, kVZ = 52;   // = bake.py NX, NZ, NQ, MZ
constexpr uint32_t kL1Cells = 16;                             // 128 half frames
constexpr double kNoiseLife = 120.0;                          // s, = kCv2VolT (cv2_stormvol.glsl)
#ifdef __EMSCRIPTEN__
constexpr VkDeviceSize kStageBytes = 5ull << 20;              // (a full frame fits, should a library have them)
#else
constexpr VkDeviceSize kStageBytes = 12ull << 20;             // copied a frame at most (three full frames)
#endif

uint32_t mBytes(int l) { return (kNX >> l) * (kNX >> l) * (kNZ >> l); }
uint32_t vBytes(int l) { return (kVX >> l) * (kVX >> l) * (kVZ >> l) * 4; }

uint32_t hash32(uint32_t x)
{
    x ^= x >> 16; x *= 0x7FEB352Du; x ^= x >> 15; x *= 0x846CA68Bu; x ^= x >> 16;
    return x;
}
float u01(uint32_t h) { return (float)(h >> 8) * (1.0f / 16777216.0f); }

// THE TRUNK A SUPERCELL'S TORNADO STANDS UNDER, per recording: minute, x, y (the recording's metres from its axis, x downwind). One trunk
// for its whole life: the cluster's recording parts into two at minute ~45 and its axis is clear air from then on; this is the southern
// one, the only one with cloud from base to top through the whole time (docs/subsystems/weather.md "One place for swirl and tornado";
// found by a path of least clear air through the keys, smoothed; 6 m/s at most). Another recording, or a rebaked one, needs its own.
struct TrunkKey { float min, x, y; };
constexpr TrunkKey kMulti250[] = {
    {10, 990, 500},     {14, 890, 520},     {18, 580, 610},     {22, 200, 650},     {26, 110, 90},      {30, -180, -790},   {34, -780, -1500},
    {38, -920, -2070},  {42, -840, -3040},  {46, -520, -4500},  {50, -20, -5750},   {54, 500, -6990},   {58, 1100, -8360},  {62, 1550, -9250},
    {66, 1900, -9830},  {70, 2270, -10190}, {74, 2800, -10410}, {78, 3470, -10490}, {82, 4300, -10440}, {86, 4990, -10250}};
constexpr float kTrunkUp = 6.0f;      // min: the swirl comes and goes over the table's first and last minutes
constexpr float kRainOff = 1.3f;      // the rain's middle at least this many of its radii from the funnel (5 % of it left there)
} // namespace

struct SatelliteSim::StormVol
{
    struct Frame
    {
        float t = 0, cx = 0, cy = 0, half = 1, z0 = 0, z1 = 1, top = 0, rlow = 0, rmax = 0, vig = 0;
        float low[3] = {};     // the trunk low down: its middle, its radius
        bool hasRain = false;
        float rain[4] = {};
        uint64_t off[6] = {};
        uint32_t len[6] = {};
    };
    struct Rec
    {
        std::string name;
        float base = 1000, tropo = 12000, life = 0, topMax = 0;   // (topMax: the highest its cloud gets, m)
        uint32_t first = 0;   // its first frame among all
        std::vector<Frame> fr;
        const TrunkKey *trunk = nullptr;   // (null: the storm's middle is its trunk)
        size_t trunks = 0;
        // Where at t (s), and how much of it stands (0..1).
        glm::dvec2 trunkAt(float tS, float &up) const
        {
            up = 1.0f;
            if (!trunk) return glm::dvec2(0.0);
            const float m = tS / 60.0f, a = trunk[0].min, b = trunk[trunks - 1].min;
            up = glm::smoothstep(a, a + kTrunkUp, m) * (1.0f - glm::smoothstep(b - kTrunkUp, b, m));
            size_t i = 0;
            while (i + 2 < trunks && trunk[i + 1].min <= m) ++i;
            const float s = std::clamp((m - trunk[i].min) / (trunk[i + 1].min - trunk[i].min), 0.0f, 1.0f);
            return glm::mix(glm::dvec2(trunk[i].x, trunk[i].y), glm::dvec2(trunk[i + 1].x, trunk[i + 1].y), (double)s);
        }
        // A supercell's rain falls beside that trunk, pushed off it only as far as the funnel needs to be seen.
        void rainOffTrunk(float tS, float &x, float &y, float r) const
        {
            float up;
            const glm::dvec2 m = trunkAt(tS, up);
            glm::dvec2 v = glm::dvec2(x, y) - m;
            const double l = glm::length(v), need = (double)(kRainOff * r);
            if (l >= need) return;
            v = l > 100.0 ? v / l : glm::dvec2(1.0, 0.0);
            x = (float)(m.x + v.x * need);
            y = (float)(m.y + v.y * need);
        }
    };
    std::vector<Rec> recs;
    std::vector<wx::Recording> kinds;
    std::vector<const Frame *> frames;   // all of them
    std::string path;

    VkImage imgM = VK_NULL_HANDLE, imgV = VK_NULL_HANDLE;
    VmaAllocation memM = VK_NULL_HANDLE, memV = VK_NULL_HANDLE;
    VkImageView viewM = VK_NULL_HANDLE, viewV = VK_NULL_HANDLE;
    VkSampler samp = VK_NULL_HANDLE;
    VkBuffer stage[VulkanContext::kMaxFramesInFlight] = {};
    VmaAllocation stageMem[VulkanContext::kMaxFramesInFlight] = {};
    uint8_t *stageMap[VulkanContext::kMaxFramesInFlight] = {};
    bool live = false;                    // the atlases stand and the library is read

    // Slots of the finer levels (0 full, 1 half): which frame each holds, when it was last drawn.
    struct Slot { int32_t frame = -1; uint64_t used = 0; };
    std::vector<Slot> slots[2];
    std::vector<int32_t> at[3];           // frame -> its slot at a level, -1 not there (level 2: itself, once it has come)
    uint32_t restCells = 0;               // the cells the quarter frames take, at the front
    int finest = 0;                       // the finest level the library holds (1 in the browser, whose copy leaves the full frames out)
    uint64_t tick = 1;
    uint32_t quarters = 0;                // of them there now

    struct Want { uint32_t frame; int level; float pri; };
    std::vector<Want> want;               // this frame's, most wanted first
    uint32_t missing = 0;                 // of `want`, not there yet
    std::unordered_map<uint64_t, std::pair<uint32_t, uint32_t>> drawn, drawnNow;   // each cell in sight: its key frame, its voxel sizes
    uint64_t uploads = 0;                 // total frames copied (harness state)

    // The worker.
    struct Done { uint32_t frame; int level; std::vector<uint8_t> m, v; };
    std::thread th;
    std::mutex mx;
    std::condition_variable cv, cvDone;
    bool quit = false;
    std::deque<std::pair<uint32_t, int>> todo;
    std::vector<uint8_t> asked[3];        // in the queue, being read, or waiting to be copied
    std::deque<Done> done;
    int busy = 0;                         // being read now
    std::string err;

    static constexpr size_t kMaxDone = 8;

    void work()
    {
#ifdef __EMSCRIPTEN__
        // Whole and once: it is fetched when it is opened, and each read of an open file would be a call to the page's thread.
        std::istringstream f([&] {
            std::ifstream g(path, std::ios::binary | std::ios::ate);
            std::string s(g.good() ? (size_t)g.tellg() : 0u, '\0');
            g.seekg(0);
            g.read(s.data(), (std::streamsize)s.size());
            return s;
        }(), std::ios::binary);
#else
        std::ifstream f(path, std::ios::binary);
#endif
        std::vector<char> raw;
        std::vector<uint8_t> pl;
        for (;;)
        {
            std::pair<uint32_t, int> j;
            {
                std::unique_lock<std::mutex> lk(mx);
                cv.wait(lk, [&] { return quit || (!todo.empty() && done.size() < kMaxDone); });
                if (quit) return;
                j = todo.front();
                todo.pop_front();
                ++busy;
            }
            Done d{j.first, j.second, {}, {}};
            const Frame &q = *frames[j.first];
            const int l = j.second;
            bool ok = f.good();
            for (int b = 0; b < 2 && ok; ++b)
            {
                raw.resize(q.len[2 * l + b]);
                f.seekg((std::streamoff)q.off[2 * l + b]);
                f.read(raw.data(), (std::streamsize)raw.size());
                std::vector<uint8_t> &out = b == 0 ? d.m : d.v;
                const uint32_t n = b == 0 ? mBytes(l) : vBytes(l);
                out.resize(n);
                std::vector<uint8_t> &to = b == 0 ? out : pl;
                to.resize(n);
                ok = f.good() && stbi_zlib_decode_buffer((char *)to.data(), (int)n, raw.data(), (int)raw.size()) == (int)n;
                if (!ok) break;
                // Two running sums undo bake.py's deltas (along y, then x).
                const uint32_t w = (b == 0 ? kNX : kVX) >> l, planes = n / (w * w);
                uint8_t *p = to.data();
                for (uint32_t z = 0; z < planes; ++z, p += w * w)
                {
                    for (uint32_t i = w; i < w * w; ++i) p[i] = (uint8_t)(p[i] + p[i - w]);
                    for (uint32_t y = 0; y < w; ++y)
                        for (uint32_t x = 1; x < w; ++x) p[y * w + x] = (uint8_t)(p[y * w + x] + p[y * w + x - 1]);
                }
                if (b == 1)   // the channels lie apart in the file
                {
                    const uint32_t c = n / 4;
                    for (uint32_t i = 0; i < c; ++i)
                        for (uint32_t k = 0; k < 4; ++k) out[4 * i + k] = pl[k * c + i];
                }
            }
            {
                std::lock_guard<std::mutex> lk(mx);
                --busy;
                if (ok) done.push_back(std::move(d));
                else
                {
                    f.clear();
                    if (err.empty()) err = "storm library: frame " + std::to_string(j.first) + " level " + std::to_string(l) + " does not unpack";
                    // (left `asked`: it is not tried again)
                }
            }
            cvDone.notify_all();
        }
    }
    // The place of slot n at a level, in the atlas' smallest slots (x, y, z).
    void place(int level, uint32_t n, uint32_t o[3]) const
    {
        const uint32_t per = level == 2 ? 4u : level == 1 ? 2u : 1u, sz = 4u >> level;
        const uint32_t c = level == 2 ? n / 64u : level == 1 ? restCells + n / 8u : restCells + kL1Cells + n;
        const uint32_t i = level == 0 ? 0u : n % (per * per * per);
        o[0] = 4u * (c % kCellsX) + sz * (i % per);
        o[1] = 4u * ((c / kCellsX) % kCellsY) + sz * ((i / per) % per);
        o[2] = 4u * (c / (kCellsX * kCellsY)) + sz * (i / (per * per));
    }
    uint32_t code(int level, uint32_t n) const
    {
        uint32_t o[3];
        place(level, n, o);
        return o[0] | (o[1] << 5) | (o[2] << 10) | ((uint32_t)level << 14);
    }
};

bool SatelliteSim::stormVolReady() const { return stormVol_ && stormVol_->live; }

// What the cloud shaders draw storms with (specialization constant 4, cv2.stormU.x): 0 the old density functions, 1 the
// margin of towers and shields, 2 the recorded storms, 3 the congestus storms' map (storm_model 2), 4 both
// (storm_model 3).
// (Lite and a phone draw their storms from the towers themselves, phone_storms.glsl; the pipelines keep the desktop's choice.)
bool SatelliteSim::stormCellsOn() const { return stormModelNow() >= 2u && stormVolReady(); }
uint32_t SatelliteSim::stormModelNow() const { return std::min(stormSpecWanted(), phoneSet() ? 1u : 4u); }
bool SatelliteSim::stormRecsOn() const { const uint32_t m = stormModelNow(); return m == 2u || m == 4u; }
bool SatelliteSim::stormMapOn() const { return stormModelNow() >= 3u; }
bool SatelliteSim::stormMixOn() const { return stormModelNow() == 4u; }
float SatelliteSim::stormModelU() const
{
    const uint32_t m = stormModelNow();
    return (float)(m >= 3u ? m + 1u : m) + (stormIceNow() ? 1.0f : 0.0f);
}
// The cloud pipelines' specialization constant 4: the storm model, + 8 with the folds of a storm's shaded flank, + 16 with the
// recorded storms' old ice as a sheet (the other shaders: cv2.stormU.x 3 instead of 2).
bool SatelliteSim::stormIceNow() const { return cv2StormIce > 0.5f && stormRecsOn(); }
uint32_t SatelliteSim::cloudSpecWanted() const
{
    const uint32_t m = stormSpecWanted();
    return m | (cv2StormFlankFolds > 0.5f ? 8u : 0u) | (cv2StormIce > 0.5f && (m == 2u || m == 4u) ? 16u : 0u);
}
uint32_t SatelliteSim::stormSpecWanted() const
{
    if (cv2StormUnified <= 0.5f) return 0u;
    // (Mixed without the recordings: the congestus storms alone; without the map: the recorded storms alone.)
    const float model = stormModelDrawn();
    if (model > 1.5f && stormObjects && stormMapReady()) return model > 2.5f && stormVolReady() ? 4u : 3u;
    return model > 0.5f && stormObjects && stormVolReady() ? 2u : 1u;
}
// The storms' own cumulus and trunk (km): the sliders were set for the old towers ("Tower radius" 20 km, a 12-km cumulus shelf
// 31 km wide); a recorded storm brings its trunk, and only a field of growing towers leads up to it.
float SatelliteSim::stormTowerRadiusKm() const
{
    return stormModelNow() >= 2u ? 6.0f : std::clamp(cv2CbRadiusKm, 1.0f, 20.0f);
}
float SatelliteSim::stormCumulusReachKm() const
{
    const float r = std::clamp(cv2CbCumulusReachKm, 0.0f, 60.0f);
    return stormModelNow() >= 2u ? std::min(r, 12.0f) : r;
}
float SatelliteSim::stormCumulusTopKm() const
{
    const float h = std::clamp(cv2CbCumulusTopKm, 2.0f, 12.0f);
    return stormModelNow() >= 2u ? std::min(h, 4.5f) : h;
}

void SatelliteSim::createStormVol(VulkanContext &ctx)
{
    stormVol_ = std::make_shared<StormVol>();
    StormVol &V = *stormVol_;
    const VkDevice dev = ctx.device;
    // The library. Without it (or on a phone) the atlases are one texel and the old model draws.
    std::string why;
    V.path = "assets/storms/storms.slib";
    if (const char *e = std::getenv("SATLIGHTSIM_STORM_LIBRARY")) V.path = e;
    if (phone::active()) why = "phone";
    VkPhysicalDeviceProperties pr{};
    vkGetPhysicalDeviceProperties(ctx.physicalDevice, &pr);
    if (why.empty() && pr.limits.maxImageDimension3D < kNX * kCellsX) why = "3D textures too small on this device";
    if (why.empty())
    {
#ifdef __EMSCRIPTEN__
        // Its list of storms is a file of its own (web/tools/storm_library.py): the volumes (19 MB) are fetched when a storm is to be drawn.
        std::ifstream f(V.path + ".head", std::ios::binary);
#else
        std::ifstream f(V.path, std::ios::binary);
#endif
        char mg[4] = {};
        uint32_t ver = 0, n = 0;
        f.read(mg, 4); f.read((char *)&ver, 4); f.read((char *)&n, 4);
        if (!f.good() || std::memcmp(mg, "SLIB", 4) != 0 || ver != 1 || n > (64u << 20))
            why = "no library at " + V.path;
        else
        {
            std::string js(n, '\0');
            f.read(js.data(), n);
            try
            {
                const nlohmann::json j = nlohmann::json::parse(js);
                if (j.at("NX").get<uint32_t>() != kNX || j.at("NZ").get<uint32_t>() != kNZ || j.at("MZ").get<uint32_t>() != kVZ)
                    throw std::runtime_error("another grid");
                const uint64_t at0 = 12ull + n;
                uint32_t first = 0;
                for (const auto &s : j.at("storms"))
                {
                    StormVol::Rec R;
                    R.name = s.at("name").get<std::string>();
                    R.base = s.at("base").get<float>();
                    R.tropo = std::max(s.at("tropo").get<float>(), R.base + 3000.0f);
                    R.life = s.at("life").get<float>();
                    R.first = first;
                    const uint64_t d0 = at0 + s.at("data").at(0).get<uint64_t>();
                    float topMax = 0.0f;
                    for (const auto &q : s.at("frames"))
                    {
                        StormVol::Frame F;
                        F.t = q.at("t").get<float>();
                        const auto &b = q.at("box");
                        F.cx = b.at(0); F.cy = b.at(1); F.half = b.at(2); F.z0 = b.at(3); F.z1 = b.at(4);
                        F.top = q.at("top"); F.rlow = q.at("rlow"); F.rmax = q.at("rmax"); F.vig = q.at("vig");
                        for (int k = 0; k < 3; ++k) F.low[k] = q.at("low").at(k).get<float>();
                        if (q.contains("rain") && q["rain"].is_array())
                        {
                            F.hasRain = true;
                            for (int k = 0; k < 4; ++k) F.rain[k] = q["rain"].at(k).get<float>();
                        }
                        for (int k = 0; k < 6; ++k)
                        {
                            F.off[k] = d0 + q.at("blob").at(k).at(0).get<uint64_t>();
                            F.len[k] = q.at("blob").at(k).at(1).get<uint32_t>();
                        }
                        topMax = R.topMax = std::max(topMax, F.top);
                        R.fr.push_back(F);
                    }
                    if (R.fr.size() < 2) continue;
                    if (R.name == "multi250") { R.trunk = kMulti250; R.trunks = std::size(kMulti250); }
                    wx::Recording K;
                    const std::string c = s.at("cls").get<std::string>();
                    K.cls = c == "congestus" ? wx::RecClass::Congestus : c == "multicell" ? wx::RecClass::Multicell
                          : c == "supercell" ? wx::RecClass::Supercell : c == "cap" ? wx::RecClass::Cap : wx::RecClass::Ordinary;
                    K.life = R.life;
                    for (const auto &F : R.fr)
                        if (F.top >= 0.93f * topMax) { K.grown = F.t; break; }
                    first += (uint32_t)R.fr.size();
                    V.kinds.push_back(K);
                    V.recs.push_back(std::move(R));
                }
            }
            catch (const std::exception &e) { why = V.path + ": " + e.what(); V.recs.clear(); V.kinds.clear(); }
            for (const auto &R : V.recs)
                for (const auto &F : R.fr) V.frames.push_back(&F);
            V.restCells = ((uint32_t)V.frames.size() + 63u) / 64u;
            V.finest = !V.frames.empty() && V.frames[0]->len[0] == 0u ? 1 : 0;
            if (why.empty() && (V.frames.empty() || V.restCells + kL1Cells + (V.finest == 0 ? 6u : 0u) > kCells)) why = V.path + ": no storms, or too many frames";
        }
    }
    const bool on = why.empty();
    auto make = [&](uint32_t w, uint32_t h, uint32_t d, VkFormat fmt, VkImage &img, VmaAllocation &mem, VkImageView &view) {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType = VK_IMAGE_TYPE_3D;
        ci.format = fmt;
        ci.extent = {w, h, d};
        ci.mipLevels = 1;
        ci.arrayLayers = 1;
        ci.samples = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling = VK_IMAGE_TILING_OPTIMAL;
        ci.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ctx.createImageEx(ci, img, mem);
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image = img;
        vi.viewType = VK_IMAGE_VIEW_TYPE_3D;
        vi.format = fmt;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(dev, &vi, nullptr, &view) != VK_SUCCESS) throw std::runtime_error("storm volumes: image view");
    };
    make(on ? kNX * kCellsX : 1, on ? kNX * kCellsY : 1, on ? kNZ * kCellsZ : 1, VK_FORMAT_R8_UNORM, V.imgM, V.memM, V.viewM);
    make(on ? kVX * kCellsX : 1, on ? kVX * kCellsY : 1, on ? kVZ * kCellsZ : 1, VK_FORMAT_R8G8B8A8_UNORM, V.imgV, V.memV, V.viewV);
    {
        VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        si.magFilter = si.minFilter = VK_FILTER_LINEAR;
        si.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        vkCreateSampler(dev, &si, nullptr, &V.samp);
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        for (VkImage im : {V.imgM, V.imgV})
        {
            VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
            b.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
            b.newLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = im;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
            VkClearColorValue zero{};
            vkCmdClearColorImage(cmd, im, VK_IMAGE_LAYOUT_GENERAL, &zero, 1, &b.subresourceRange);
            b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
            b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
        }
        ctx.endOneTimeCommands(cmd);
    }
    if (!on)
    {
        Log::line("storm volumes: off (" + why + "): the towers' own shapes");
        return;
    }
    for (uint32_t i = 0; i < std::min(ctx.framesInFlight, (uint32_t)VulkanContext::kMaxFramesInFlight); ++i)
    {
        ctx.createBuffer(kStageBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                         VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, V.stage[i], V.stageMem[i]);
        void *p = nullptr;
        vmaMapMem(dev, V.stageMem[i], 0, kStageBytes, 0, &p);
        V.stageMap[i] = (uint8_t *)p;
    }
    V.slots[0].resize(kCells - kL1Cells - V.restCells);
    V.slots[1].resize(kL1Cells * 8);
    for (int l = 0; l < 3; ++l) { V.at[l].assign(V.frames.size(), -1); V.asked[l].assign(V.frames.size(), 0); }
    for (uint32_t i = 0; i < V.frames.size(); ++i) { V.todo.push_back({i, 2}); V.asked[2][i] = 1; }
    V.live = true;
#ifndef __EMSCRIPTEN__   // (there with the first frame that has clouds: Planetarium does not fetch the volumes)
    V.th = std::thread([&V] { V.work(); });
#endif
    uint64_t bytes = 0;
    for (const auto *F : V.frames) for (uint32_t n : F->len) bytes += n;
    char line[256];
    std::snprintf(line, sizeof line, "storm volumes: %zu recordings, %zu frames, %.1f MB on disk; atlas %.0f MB (%zu full, %zu half slots)", V.recs.size(),
                  V.frames.size(), bytes / 1e6, (mBytes(0) + vBytes(0)) * (double)kCells / 1e6, V.slots[0].size(), V.slots[1].size());
    Log::line(line);
}

void SatelliteSim::destroyStormVol(VkDevice dev)
{
    if (!stormVol_) return;
    StormVol &V = *stormVol_;
    if (V.th.joinable())
    {
        { std::lock_guard<std::mutex> lk(V.mx); V.quit = true; }
        V.cv.notify_all();
        V.th.join();
    }
    for (uint32_t i = 0; i < VulkanContext::kMaxFramesInFlight; ++i)
        if (V.stage[i])
        {
            vmaUnmapMem(dev, V.stageMem[i]);
            vkDestroyBuffer(dev, V.stage[i], nullptr);
            vmaFreeMem(dev, V.stageMem[i], nullptr);
        }
    if (V.samp) vkDestroySampler(dev, V.samp, nullptr);
    for (auto [img, mem, view] : {std::tuple{V.imgM, V.memM, V.viewM}, std::tuple{V.imgV, V.memV, V.viewV}})
    {
        if (view) vkDestroyImageView(dev, view, nullptr);
        if (img) vkDestroyImage(dev, img, nullptr);
        if (mem) vmaFreeMem(dev, mem, nullptr);
    }
    stormVol_.reset();
}

VkDescriptorImageInfo SatelliteSim::stormVolInfo(int which) const
{
    if (which >= 2 && stormMapReady()) return stormMapInfo(which - 2);   // (2, 3: the congestus storms' map; without it anything readable)
    which &= 1;
    const StormVol &V = *stormVol_;
    return {V.samp, which == 0 ? V.viewM : V.viewV, VK_IMAGE_LAYOUT_GENERAL};
}

// Copies what the worker has unpacked into its slots (a frame's staging buffer at most) and hands it this frame's list.
// Before anything of the frame reads the atlas. block: wait for everything asked for (a picture being exported).
void SatelliteSim::stormVolStream(VulkanContext &ctx, VkCommandBuffer cmd, bool block)
{
    if (!stormVolReady()) return;
    FPROF_SCOPE("stormVolStream");
    StormVol &V = *stormVol_;
#ifdef __EMSCRIPTEN__
    if (!stormRecsOn()) return;     // (nor do the congestus storms alone)
    if (!V.th.joinable()) V.th = std::thread([&V] { V.work(); });
#endif
    ++V.tick;
    // The list of last frame's cells (stormVolCells): first the quarter frames still to come, then what is wanted.
    {
        std::lock_guard<std::mutex> lk(V.mx);
        if (V.quarters >= V.frames.size() || block)
        {
            for (const auto &j : V.todo) V.asked[j.second][j.first] = 0;
            V.todo.clear();
            for (const StormVol::Want &w : V.want)
                if (V.at[w.level][w.frame] < 0 && !V.asked[w.level][w.frame])
                {
                    V.asked[w.level][w.frame] = 1;
                    V.todo.push_back({w.frame, w.level});
                }
            for (uint32_t i = 0; i < V.frames.size(); ++i)
                if (V.at[2][i] < 0 && !V.asked[2][i]) { V.asked[2][i] = 1; V.todo.push_back({i, 2}); }
        }
        if (!V.err.empty()) { Log::line(V.err); V.err.clear(); }
    }
    V.cv.notify_all();
    const uint32_t fs = ctx.frameSlot < ctx.framesInFlight ? ctx.frameSlot : 0u;
    VkDeviceSize used = 0;
    std::vector<VkBufferImageCopy> cm, cv;
    const auto t0 = std::chrono::steady_clock::now();
    for (;;)
    {
        StormVol::Done d;
        {
            std::unique_lock<std::mutex> lk(V.mx);
            if (V.done.empty() && block)
                V.cvDone.wait_for(lk, std::chrono::milliseconds(200), [&] { return !V.done.empty() || (V.todo.empty() && V.busy == 0); });
            if (V.done.empty()) break;
            const StormVol::Done &q = V.done.front();
            if (used + q.m.size() + q.v.size() + 32 > kStageBytes) break;
            d = std::move(V.done.front());
            V.done.pop_front();
            V.asked[d.level][d.frame] = 0;
        }
        V.cv.notify_all();
        uint32_t n = d.frame;
        if (d.level < 2)
        {
            if (V.at[d.level][d.frame] >= 0) continue;
            // The slot not drawn for longest; never one of this or the last frame's.
            auto &sl = V.slots[d.level];
            int best = -1;
            for (int i = 0; i < (int)sl.size(); ++i)
                if ((sl[i].frame < 0 || sl[i].used + 2 < V.tick) && (best < 0 || sl[i].used < sl[best].used)) best = i;
            if (best < 0) continue;   // (all in use: asked for again next frame if still wanted)
            if (sl[best].frame >= 0) V.at[d.level][sl[best].frame] = -1;
            sl[best] = {(int32_t)d.frame, V.tick};
            n = (uint32_t)best;
        }
        else ++V.quarters;
        V.at[d.level][d.frame] = (int32_t)n;
        uint32_t o[3];
        V.place(d.level, n, o);
        for (int b = 0; b < 2; ++b)
        {
            const std::vector<uint8_t> &src = b == 0 ? d.m : d.v;
            std::memcpy(V.stageMap[fs] + used, src.data(), src.size());
            const uint32_t w = (b == 0 ? kNX : kVX), h = (b == 0 ? kNZ : kVZ);
            VkBufferImageCopy c{};
            c.bufferOffset = used;
            c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            c.imageOffset = {(int32_t)(o[0] * w / 4), (int32_t)(o[1] * w / 4), (int32_t)(o[2] * h / 4)};
            c.imageExtent = {w >> d.level, w >> d.level, h >> d.level};
            (b == 0 ? cm : cv).push_back(c);
            used += (src.size() + 15) & ~(VkDeviceSize)15;
        }
        ++V.uploads;
        // (Boot: the quarter frames come a few milliseconds' worth at a time.)
        if (!block && std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count() > 1.5) break;
    }
    if (cm.empty()) return;
    VkMemoryBarrier b{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
    b.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
    vkCmdCopyBufferToImage(cmd, V.stage[fs], V.imgM, VK_IMAGE_LAYOUT_GENERAL, (uint32_t)cm.size(), cm.data());
    vkCmdCopyBufferToImage(cmd, V.stage[fs], V.imgV, VK_IMAGE_LAYOUT_GENERAL, (uint32_t)cv.size(), cv.data());
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &b, 0, nullptr, 0, nullptr);
}

// The storm rules of this moment: the recordings, and where the eye is (the catalog's map frame).
void SatelliteSim::stormCellRules(wx::CellRules &r) const
{
    r.recs = stormVol_->kinds;
    r.cellR = stormTowerRadiusKm() * 1000.0f;
    r.pace = std::clamp(std::pow(std::max(stormLifeScale, 0.05f), 0.3f), 0.7f, 1.6f);
    const double ph = cloudDriftPhase();
    const glm::dvec3 e = glm::normalize(glm::dvec3(obsDir));
    r.eye = glm::dvec3(e.x * std::cos(ph) - e.y * std::sin(ph), e.x * std::sin(ph) + e.y * std::cos(ph), e.z);
    // The horizon of a 20-km anvil top from the eye, and a little.
    const double h = std::max((double)std::max(obsTerrainH, obsHeightOffset), 0.0);
    const double hz = kRe * (std::acos(kRe / (kRe + h)) + std::acos(kRe / (kRe + 20000.0)));
    r.farM = hz + 150e3;
    r.mix = stormMixOn();
    if (stormMapOn()) r.nearM = r.farM = 1e9;   // (the congestus storms' map: the same cells wherever the eye is)
}

// How far from its axis a cell changes anything, recorded metres: its cloud, the cumulus that lead up to its trunk (cv2VolWalk's prox)
// and its rain, which trails off on its way down. The storm index lists the cell this far: short of it the cumulus end at a bin's
// straight side.
float SatelliteSim::stormCellReach(const wx::Tower &T, size_t k) const
{
    const StormVol::Rec &R = stormVol_->recs[T.rec];
    const float across = T.across;
    float r = 0.0f;
    for (size_t i = k; i < k + 2; ++i)
    {
        const StormVol::Frame &F = R.fr[i];
        const float lz = std::max(F.low[2], 1200.0f), rr = std::max(F.rain[2], 800.0f);
        float rx = F.rain[0], ry = F.rain[1];
        if (T.kind == wx::StormKind::Supercell) R.rainOffTrunk(F.t, rx, ry, rr);
        r = std::max({r, F.rmax + 1200.0f, std::hypot(F.low[0], F.low[1]) + lz + std::min(stormCumulusReachKm() * 1000.0f, 2.5f * lz) + 500.0f,
                      F.hasRain ? std::hypot(rx, ry) + 1.5f * rr + 2000.0f / std::max(across, 0.05f) : 0.0f});
    }
    return r;
}

// A tower's recording at its moment: vigour, reach, the size of its trunk (drawn metres). For the index and everything that
// reads a tower's strength.
bool SatelliteSim::stormCellState(const wx::Tower &T, float &vig, float &reachM, float &trunkM) const
{
    if (T.rec < 0 || !stormVolReady() || T.rec >= (int)stormVol_->recs.size()) return false;
    const StormVol::Rec &R = stormVol_->recs[T.rec];
    size_t k = 0;
    while (k + 2 < R.fr.size() && R.fr[k + 1].t <= T.recT) ++k;
    const StormVol::Frame &A = R.fr[k], &B = R.fr[k + 1];
    const float s = std::clamp((T.recT - A.t) / std::max(B.t - A.t, 1.0f), 0.0f, 1.0f);
    vig = A.vig + (B.vig - A.vig) * s;
    reachM = stormCellReach(T, k) * T.across + 300.0f;
    trunkM = (A.low[2] + (B.low[2] - A.low[2]) * s) * T.across;
    return true;
}

// Where a recorded cell's rain falls: xy its place and z its radius (recorded metres, the recording's frame), w how hard (0..1).
// Under the trunk's own core; a supercell's beside the trunk its tornado stands under. Both storm models rain here.
glm::vec4 SatelliteSim::stormCellRain(const wx::Tower &T) const
{
    if (T.rec < 0 || !stormVolReady() || T.rec >= (int)stormVol_->recs.size()) return glm::vec4(0.0f);
    const StormVol::Rec &R = stormVol_->recs[T.rec];
    const auto off = [&](glm::vec4 q) {
        if (T.kind == wx::StormKind::Supercell) R.rainOffTrunk(T.recT, q.x, q.y, q.z);
        return q;
    };
    size_t k = 0;
    while (k + 2 < R.fr.size() && R.fr[k + 1].t <= T.recT) ++k;
    const StormVol::Frame &A = R.fr[k], &B = R.fr[k + 1];
    const float s = std::clamp((T.recT - A.t) / std::max(B.t - A.t, 1.0f), 0.0f, 1.0f);
    if (A.hasRain || B.hasRain)
    {
        const StormVol::Frame &Q = !A.hasRain ? B : A, &W = !B.hasRain ? A : B;
        float r[4];
        for (int q = 0; q < 4; ++q) r[q] = Q.rain[q] + (W.rain[q] - Q.rain[q]) * s;
        const float in = r[3] * (!A.hasRain ? s : !B.hasRain ? 1.0f - s : 1.0f);
        return off(glm::vec4(r[0], r[1], std::max(r[2], 800.0f), std::clamp(in / 1.5e-3f, 0.0f, 1.0f) * T.share));
    }
    const auto low = [&](int q) { return A.low[q] + (B.low[q] - A.low[q]) * s; };
    return off(glm::vec4(low(0), low(1), std::max(0.8f * std::max(low(2), 1200.0f), 800.0f),
                         glm::smoothstep(0.35f, 0.8f, A.vig + (B.vig - A.vig) * s) * T.share));
}

// ONE PLACE FOR A SUPERCELL'S SWIRL, WALL CLOUD AND TORNADO (issue_20261230_134647, issue_20261230_134804). updateStorms puts the
// mesocyclone's flow map there, tornadoOf the funnel, stormCellRain keeps the rain off it, the weather bake clears the map's rain there.
glm::dvec3 SatelliteSim::stormCellPoint(const wx::Tower &T, double x, double y) const
{
    const glm::dvec3 d = glm::normalize(T.dir), sh(T.shear), ex = glm::normalize(sh - d * glm::dot(sh, d));
    return glm::normalize(d * kRe + (ex * x + glm::cross(d, ex) * (T.mirror ? -y : y)) * (double)T.across);
}
glm::dvec2 SatelliteSim::stormTrunkAt(const wx::Tower &T, float &up) const
{
    up = 1.0f;
    if (T.rec < 0 || !stormVolReady() || T.rec >= (int)stormVol_->recs.size()) return glm::dvec2(0.0);
    return stormVol_->recs[T.rec].trunkAt(T.recT, up);
}
void SatelliteSim::stormTrunkSpan(const wx::Tower &T, double &r0, double &r1) const
{
    r0 = 0.0; r1 = 0.0;
    if (T.rec < 0 || !stormVolReady() || T.rec >= (int)stormVol_->recs.size()) return;
    const StormVol::Rec &R = stormVol_->recs[T.rec];
    if (R.trunk) { r0 = 60.0 * (R.trunk[0].min + kTrunkUp); r1 = 60.0 * (R.trunk[R.trunks - 1].min - kTrunkUp); return; }
    for (const auto &F : R.fr)   // (no table: while it is vigorous)
        if (F.vig >= 0.5f) { if (r0 <= 0.0) r0 = F.t; r1 = F.t; }
}
glm::dvec3 SatelliteSim::stormTrunkPlace(const wx::Tower &T, double k) const
{
    if (T.rec < 0 || !stormVolReady() || T.rec >= (int)stormVol_->recs.size()) return glm::normalize(T.dir);
    const StormVol::Rec &R = stormVol_->recs[T.rec];
    size_t i = 0;
    while (i + 2 < R.fr.size() && R.fr[i + 1].t <= T.recT) ++i;
    // (Its middle over a dozen keys: from key to key it jumps by a kilometre.)
    glm::dvec3 a(0.0);
    double w = 0.0;
    for (size_t q = i > 6 ? i - 6 : 0; q < std::min(i + 7, R.fr.size()); ++q)
    {
        const StormVol::Frame &F = R.fr[q];
        const double g = (std::max((double)F.low[2] - 500.0, 0.0) + 1.0) * std::exp(-std::pow((F.t - T.recT) / 240.0, 2.0));
        a += g * glm::dvec3(F.low[0], F.low[1], F.low[2]);
        w += g;
    }
    a /= std::max(w, 1e-9);
    return stormCellPoint(T, a.x - k * std::max(a.z, 1200.0), a.y);
}
glm::dvec3 SatelliteSim::stormMeso(const wx::Tower &T, float &up) const
{
    if (T.rec >= 0)
    {
        const glm::dvec2 m = stormTrunkAt(T, up);
        return stormCellPoint(T, m.x, m.y);
    }
    // The old towers (storm_model 0): between tornadoOf's two places, 1.1 and 0.8 radii out, both inside its radius of strongest wind.
    up = 1.0f;
    return stormFlank(glm::normalize(T.dir), glm::dvec3(T.shear), T.size, 0.95);
}
glm::dvec3 SatelliteSim::stormFlank(const glm::dvec3 &a, const glm::dvec3 &shear, float size, double k) const
{
    glm::dvec3 sh = shear - a * glm::dot(shear, a);
    const double l = glm::length(sh);
    if (l < 1e-12) return a;
    sh /= l;
    const glm::dvec3 perp = glm::cross(a, sh) * (a.z >= 0.0 ? -1.0 : 1.0);
    const double Rc = (double)stormTowerRadiusKm() * 1000.0 * (0.7 + 0.6 * (double)size);
    return glm::normalize(a + (-0.65 * sh + 0.7 * perp) * (k * Rc / kRe));
}

bool SatelliteSim::stormCellArea(const wx::Tower &T, StormCellArea &a) const
{
    if (T.rec < 0 || !stormVolReady() || T.rec >= (int)stormVol_->recs.size()) return false;
    const StormVol::Rec &R = stormVol_->recs[T.rec];
    size_t k = 0;
    while (k + 2 < R.fr.size() && R.fr[k + 1].t <= T.recT) ++k;
    const StormVol::Frame &A = R.fr[k];
    a.d = glm::normalize(T.dir);
    const glm::dvec3 sh(T.shear), ex = glm::normalize(sh - a.d * glm::dot(sh, a.d));
    a.scale = std::max((double)T.across, 0.05);
    a.x = ex / a.scale;
    a.y = glm::cross(a.d, ex) * ((T.mirror ? -1.0 : 1.0) / a.scale);
    a.cx = A.cx; a.cy = A.cy; a.half = A.half + 300.0;   // (cv2VolWalk reads both keys inside the last one's box)
    a.discs = 0;
    for (size_t i = k; i < k + 2; ++i)
    {
        const StormVol::Frame &F = R.fr[i];
        const double lz = std::max((double)F.low[2], 1200.0);
        a.disc[a.discs++] = {F.low[0], F.low[1], lz + std::min((double)stormCumulusReachKm() * 1000.0, 2.5 * lz) + 300.0};
        if (F.hasRain)
        {
            const float rr = std::max(F.rain[2], 800.0f);
            float rx = F.rain[0], ry = F.rain[1];
            if (T.kind == wx::StormKind::Supercell) R.rainOffTrunk(F.t, rx, ry, rr);
            a.disc[a.discs++] = {rx, ry, 1.5 * (double)rr + 2000.0};
        }
    }
    // (Round the box, grown for what stands outside it.)
    glm::dvec3 q(a.cx, a.cy, a.half * 1.41422);
    for (int i = 0; i < a.discs; ++i)
    {
        const double dx = a.disc[i].x - q.x, dy = a.disc[i].y - q.y, l = std::hypot(dx, dy), n = std::max(0.5 * (l + q.z + a.disc[i].z), a.disc[i].z);
        if (l + a.disc[i].z <= q.z) continue;
        const double m = l > 0.0 ? std::clamp((n - q.z) / l, 0.0, 1.0) : 0.0;
        q = {q.x + dx * m, q.y + dy * m, n};
    }
    a.at = glm::normalize(a.d * kRe + (a.x * q.x + a.y * q.y) * (a.scale * a.scale));
    a.r = 1.02 * q.z * a.scale + 200.0;
    return true;
}

// The cells' records beside the towers' (GpuStormCell, = cv2_storms.glsl CV2Cell), and what the next frames should have in
// the atlas. Every frame, after updateStorms' towers: the atlas fills while the time stands still.
void SatelliteSim::stormVolCells()
{
    if (!stormMapped) return;
    auto *dst = reinterpret_cast<GpuStormCell *>(static_cast<char *>(stormMapped) + kStormCellsOffset);
    const uint32_t nT = (uint32_t)std::min<size_t>(stormGpuTowers.size(), kStormMaxTowers);
    if (!stormRecsOn()) return;
    FPROF_SCOPE("stormVolCells");
    StormVol &V = *stormVol_;
    V.want.clear();
    V.drawnNow.clear();
    // The eye in the map frame (m), and what a pixel covers at 1 m.
    const double ph = cloudDriftPhase();
    const glm::dvec3 ed = glm::normalize(glm::dvec3(obsDir));
    const double rEye = kRe + std::max((double)std::max(obsTerrainH, obsHeightOffset), 0.0);
    const glm::dvec3 eye = glm::dvec3(ed.x * std::cos(ph) - ed.y * std::sin(ph), ed.x * std::sin(ph) + ed.y * std::cos(ph), ed.z) * rEye;
    const double pix = 2.0 * std::tan(0.5 * glm::radians((double)camera.fovYDeg)) / std::max(1.0, (double)ctx_->swapExtent.height);
    // (Sim seconds a frame: which way the next keys lie, and how soon they are needed.)
    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    if (tNow != stormVolLastT_) stormVolStep_ = std::clamp(tNow - stormVolLastT_, -86400.0, 86400.0);
    stormVolLastT_ = tNow;
    const double rate = stormVolStep_;
    // The Sun, Earth-fixed (as the cloud parameters' sunE).
    const double gE = earthRotationAngle(tNow);
    const glm::dvec3 si(sunDirECI);
    const glm::dvec3 sunE = glm::normalize(glm::dvec3(si.x * std::cos(gE) + si.y * std::sin(gE), -si.x * std::sin(gE) + si.y * std::cos(gE), si.z));
    for (uint32_t i = 0; i < nT; ++i)
    {
        GpuStormCell g{};
        const wx::Tower &T = stormTowers[i];
        if (T.rec < 0) { if (stormMixOn()) stormMapCell(T, g); }   // (mixed storms: one of the map's)
        else if (T.rec < (int)V.recs.size())
        {
            const StormVol::Rec &R = V.recs[T.rec];
            size_t k = 0;
            while (k + 2 < R.fr.size() && R.fr[k + 1].t <= T.recT) ++k;
            const StormVol::Frame &A = R.fr[k], &B = R.fr[k + 1];
            const float dt = std::max(B.t - A.t, 1.0f), s = std::clamp((T.recT - A.t) / dt, 0.0f, 1.0f);
            const uint32_t fa = R.first + (uint32_t)k, fb = fa + 1;
            // What it should be drawn from: a voxel of about a pixel.
            const glm::dvec3 d = glm::normalize(T.dir);
            const double dist = std::max(glm::length(d * (kRe + 6000.0) - eye) - (double)A.half * T.across, 2000.0);
            const double vox = 2.0 * A.half * T.across / kNX;
            const double px = vox / (dist * pix);   // pixels a full-level voxel covers
            const int lv = std::max(px > 0.6 ? 0 : px > 0.3 ? 1 : 2, V.finest);
            if (px > 0.12)
                for (int l = 1; l >= lv; --l)
                {
                    const float pri = (float)(px * (l == 1 ? 2.5 : 1.0));
                    V.want.push_back({fa, l, pri});
                    V.want.push_back({fb, l, pri});
                    // The key after next, once this one is half gone (or soon will be).
                    const size_t kn = rate >= 0.0 ? k + 2 : k - 1;
                    const float togo = (rate >= 0.0 ? 1.0f - s : s) * dt / T.recRate;
                    if (kn < R.fr.size() && (togo < 0.5f * dt || togo < 60.0 * std::fabs(rate)))
                        V.want.push_back({R.first + (uint32_t)kn, l, pri * 0.4f});
                }
            uint32_t code[2] = {0, 0};
            bool have = true;
            const uint32_t f2[2] = {fa, fb};
            for (int q = 0; q < 2; ++q)
            {
                int l = 0;
                while (l < 3 && V.at[l][f2[q]] < 0) ++l;
                if (l == 3) { have = false; break; }
                if (l < 2) V.slots[l][V.at[l][f2[q]]].used = V.tick;
                code[q] = V.code(l, (uint32_t)V.at[l][f2[q]]);
            }
            // The clipmap's cells hold the storms as they were when baked. A storm that comes into sight already grown (the eye has
            // travelled), or whose volume of the same moment is now there in finer voxels, is not in them: with the time standing
            // still they never expire, and the storm stood cut into their blocks.
            if (have && px > 0.12)
            {
                const uint64_t id = T.stormId * 1099511628211ull ^ T.seed ^ ((uint64_t)T.towerIndex << 56);
                const uint32_t lv2 = (code[0] >> 14) * 4u + (code[1] >> 14);
                V.drawnNow[id] = {fa, lv2};
                const auto was = V.drawn.find(id);
                if (was == V.drawn.end() ? T.recT > 300.0f : was->second.first == fa && was->second.second != lv2) stormVolMoved_ = true;
            }
            if (have)
            {
                const glm::dvec3 sh(T.shear);
                const glm::dvec3 ex = glm::normalize(sh - d * glm::dot(sh, d));
                const float inv = 1.0f / std::max(T.across, 0.05f);
                const float rlow = A.rlow + (B.rlow - A.rlow) * s, vig = A.vig + (B.vig - A.vig) * s;
                g.o = glm::vec4(glm::vec3(d), stormCellReach(T, k));
                g.e = glm::vec4(glm::vec3(ex), T.mirror ? -inv : inv);
                // (What its height is measured in: the recording's own tropopause. Under a hurricane's shield, the highest it gets,
                // so its cap comes out of the shield whether or not the recorded storm overshot.)
                const bool cap = T.kind == wx::StormKind::Tropical;
                g.z = glm::vec4(R.base, ((cap ? std::max(R.topMax, R.base + 1000.0f) : R.tropo) - R.base) / std::max(T.up, 0.1f), 0.0f, T.across);
                g.a = glm::vec4(A.cx, A.cy, 0.5f / A.half, cap ? -dt : dt);   // (the sign: under a hurricane's shield)
                g.az = glm::vec4(A.z0, 1.0f / (A.z1 - A.z0), B.z0, 1.0f / (B.z1 - B.z0));
                uint32_t bits = code[0] | (code[1] << 16);
                float bf;
                std::memcpy(&bf, &bits, 4);
                g.b = glm::vec4(B.cx, B.cy, 0.5f / B.half, s);
                g.n = glm::vec4(bf, rlow, std::clamp(4.0f * vig, 0.0f, 1.0f) * T.share, T.flash);
                for (int q = 0; q < 3; ++q) g.l[q] = A.low[q] + (B.low[q] - A.low[q]) * s;
                g.l.z = std::max(g.l.z, 1200.0f);
                // Its base: the condensation level of the country it stands in (cv2BaseShift for a convective cloud at half cover,
                // once for the whole storm: sample by sample it would step at a coast). The dry part x the map's cover, in the shader.
                {
                    const glm::dvec3 de(d.x * std::cos(ph) + d.y * std::sin(ph), -d.x * std::sin(ph) + d.y * std::cos(ph), d.z);
                    const float sea = oceanFraction(std::asin(std::clamp(de.z, -1.0, 1.0)), std::atan2(de.y, de.x), 12000.0, 2);
                    const float day = glm::smoothstep(0.0f, 0.5f, (float)glm::dot(de, sunE)) * (1.0f - sea);
                    const float lcl = std::clamp(cv2BaseLcl, 0.0f, 2.0f);
                    g.l.w = lcl * (300.0f * day - 350.0f * sea);
                    g.z.z = lcl * 1400.0f * day;
                }
                g.r = stormCellRain(T);
                // At the end of its recording what is left sinks into the clear; a cell that comes in by nearness grows out of it.
                const float over = glm::smoothstep(0.85f, 1.0f, T.recT / std::max(R.life, 1.0f));
                g.r2.x = 1000.0f * std::max(over, 1.0f - T.share) * T.across;
                // The noise's two copies: each has a place in the tile of its own per life.
                const double nt = (double)T.recT / kNoiseLife + 1000.0 + u01(hash32(T.seed)), nb = nt + 0.5;
                const uint32_t hA = hash32(T.seed ^ (0x9E37u * (uint32_t)(2 * (int)std::floor(nt)))),
                               hB = hash32(T.seed ^ (0x9E37u * (uint32_t)(2 * (int)std::floor(nb) + 1)));
                g.n2 = glm::vec4(u01(hA), u01(hash32(hA + 1u)), u01(hash32(hA + 2u)), (float)(nt - std::floor(nt)));
                g.r2.y = u01(hB); g.r2.z = u01(hash32(hB + 1u)); g.r2.w = u01(hash32(hB + 2u));
            }
        }
        dst[i] = g;
    }
    std::swap(V.drawn, V.drawnNow);
    ctx_->mirrorDirty(stormMapped, kStormCellsOffset, sizeof(GpuStormCell) * (VkDeviceSize)nT);
    std::sort(V.want.begin(), V.want.end(), [](const StormVol::Want &a, const StormVol::Want &b) {
        return a.pri != b.pri ? a.pri > b.pri : (a.level != b.level ? a.level > b.level : a.frame < b.frame);
    });
    // Each frame once, and no more than there is room for.
    size_t room[2] = {V.slots[0].size(), V.slots[1].size()}, n = 0;
    std::vector<uint8_t> seen(2 * V.frames.size(), 0);
    V.missing = 0;
    for (const StormVol::Want &w : V.want)
    {
        uint8_t &sn = seen[2 * w.frame + w.level];
        if (sn || room[w.level] == 0) continue;
        sn = 1;
        --room[w.level];
        if (V.at[w.level][w.frame] >= 0) V.slots[w.level][V.at[w.level][w.frame]].used = V.tick;
        else ++V.missing;
        V.want[n++] = w;
    }
    V.want.resize(n);
}

// Holds the frame until every volume it wants is there (an export's frame, HQ photos): cells, copy, cells again.
void SatelliteSim::stormVolWait(VulkanContext &ctx)
{
    if (!stormRecsOn()) return;
    StormVol &V = *stormVol_;
    for (int i = 0; i < 40 && (V.missing > 0 || V.quarters < V.frames.size()); ++i)
    {
        const uint32_t before = V.missing;
        const uint64_t up = V.uploads;
        VkCommandBuffer cmd = ctx.beginOneTimeCommands();
        stormVolStream(ctx, cmd, true);
        ctx.endOneTimeCommands(cmd);
        stormVolCells();
        if (V.missing == before && V.uploads == up) break;   // (a frame that does not unpack)
    }
}

nlohmann::json SatelliteSim::stormVolJson() const
{
    nlohmann::json j;
    j["model"] = stormModelNow();
    j["ready"] = stormVolReady();
    j["map"] = stormMapJson();
    if (!stormVolReady()) return j;
    const StormVol &V = *stormVol_;
    j["recordings"] = V.recs.size();
    j["frames"] = V.frames.size();
    j["quarter_frames"] = V.quarters;
    j["wanted"] = V.want.size();
    j["missing"] = V.missing + (uint32_t)(V.frames.size() - V.quarters);
    j["uploads"] = V.uploads;
    int used[2] = {0, 0};
    for (int l = 0; l < 2; ++l) for (const auto &s : V.slots[l]) used[l] += s.used + 2 > V.tick;
    j["full_in_use"] = used[0];
    j["half_in_use"] = used[1];
    int cells = 0;
    for (const wx::Tower &T : stormTowers) cells += T.rec >= 0;
    j["cells"] = cells;
    // The nearest cells: which storm, how far and where, which moment of the recording, how strong.
    const double ph = cloudDriftPhase();
    const glm::dvec3 o = glm::normalize(glm::dvec3(obsDir));
    const glm::dvec3 e(o.x * std::cos(ph) - o.y * std::sin(ph), o.x * std::sin(ph) + o.y * std::cos(ph), o.z);
    std::vector<std::pair<double, const wx::Tower *>> nr;
    for (const wx::Tower &T : stormTowers) nr.push_back({std::acos(std::clamp(glm::dot(glm::normalize(T.dir), e), -1.0, 1.0)) * kRe / 1000.0, &T});
    std::sort(nr.begin(), nr.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    const glm::dvec3 ea = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), e)), no = glm::cross(e, ea);
    for (size_t i = 0; i < std::min<size_t>(nr.size(), 24); ++i)
    {
        const wx::Tower &T = *nr[i].second;
        const double az = std::atan2(glm::dot(glm::dvec3(T.dir), ea), glm::dot(glm::dvec3(T.dir), no)) * 57.29578;
        j["near"].push_back({{"storm", std::to_string(T.stormId)}, {"kind", (int)T.kind}, {"km", std::round(nr[i].first * 10.0) / 10.0},
                             {"az", std::round(az < 0 ? az + 360 : az)}, {"rec", T.rec}, {"min", std::round(T.recT / 6.0f) / 10.0f},
                             {"age_min", std::round(T.age / 6.0f) / 10.0f}, {"lone", T.lone}, {"strength", std::round(T.strength * 100.0f) / 100.0f}});
    }
    return j;
}

// The mixed storms' recorded cells, all of them (harness `storms lone`): where, which recording at which moment, how turned; and how many pairs within
// `km` of each other show the same one within ten minutes, mirrored alike and turned alike to 15 degrees.
nlohmann::json SatelliteSim::stormLoneJson(double km) const
{
    nlohmann::json j;
    const double ph = cloudDriftPhase();
    struct C { const wx::Tower *T; double turn; };
    std::vector<C> c;
    for (const wx::Tower &T : stormTowers)
    {
        if (T.rec < 0 || T.kind == wx::StormKind::Tropical) continue;
        const glm::dvec3 d = glm::normalize(T.dir), e = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), d)), sh(T.shear);
        c.push_back({&T, std::atan2(glm::dot(sh, glm::cross(d, e)), glm::dot(sh, e)) * 57.29578});
        const glm::dvec3 de(d.x * std::cos(ph) + d.y * std::sin(ph), -d.x * std::sin(ph) + d.y * std::cos(ph), d.z);
        const auto r1 = [](double x) { return std::round(x * 100.0) / 100.0; };
        j["cells"].push_back({{"lat", r1(std::asin(de.z) * 57.29578)}, {"lon", r1(std::atan2(de.y, de.x) * 57.29578)}, {"rec", T.rec}, {"kind", (int)T.kind}, {"min", r1(T.recT / 60.0)},
                              {"mirror", T.mirror}, {"turn", std::round(c.back().turn)}, {"across", r1(T.across)}, {"storm", std::to_string(T.stormId)}});
    }
    int same = 0, pairs = 0;
    for (size_t a = 0; a < c.size(); ++a)
        for (size_t b = a + 1; b < c.size(); ++b)
        {
            if (std::acos(std::clamp(glm::dot(glm::normalize(c[a].T->dir), glm::normalize(c[b].T->dir)), -1.0, 1.0)) * kRe / 1000.0 > km) continue;
            ++pairs;
            same += c[a].T->rec == c[b].T->rec && std::fabs(c[a].T->recT - c[b].T->recT) < 600.0f && c[a].T->mirror == c[b].T->mirror
                 && std::fabs(std::remainder(c[a].turn - c[b].turn, 360.0)) < 15.0;
        }
    j["count"] = c.size();
    j["pairs"] = pairs;
    j["pairs_alike"] = same;
    return j;
}
