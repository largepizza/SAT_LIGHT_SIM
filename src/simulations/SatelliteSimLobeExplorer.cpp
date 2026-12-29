// SatelliteSimLobeExplorer.cpp — the lobe explorer window (2026-12-01, .plans/LOBE_EXPLORER_PLAN.md phase 1): for the
// selected model satellite, its brightness map (how bright it looks from every direction around it, for its Sun,
// earthshine and pose now) beside the list of its lobes.
//
// The map (SatLobeMap) is in the satellite's body frame, so it depends on the Sun's direction, the joints and the
// earthshine, not on the observer, who is a dot on it. It is recomputed on a worker thread when those move past a
// threshold; the window colours the finished grid into an RGBA8 image in one of the UI's external-image slots (the
// space-weather / Kessler tracker pattern) and draws the grid lines and markers over it as a UITextBlock.
#include "SatelliteSim.h"
#include "SatLobeMap.h"
#include "SatPhotometry.h"
#include "../Harness.h"
#include "../Log.h"
#include "../UIRenderer.h"
#include "../VulkanContext.h"
#include "UIPalette.h"
#include "UIKitTypes.h"
#include "clay.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <deque>
#include <future>
#include <memory>
#include <unordered_map>

namespace
{
constexpr int kLexLon = 360, kLexLat = 180; // map cells (1 degree) = the texture's texels
constexpr double kPiD = 3.14159265358979323846;
Clay_String cs(const char *s) { return Clay_String{false, (int32_t)strlen(s), s}; }
double wallS() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }

// Lobe colours: a curated dozen, then golden-angle hues. sRGB 0..1.
glm::vec3 lobeColour(int i)
{
    static const glm::vec3 k[12] = {{0.92f, 0.34f, 0.34f}, {0.36f, 0.72f, 0.98f}, {0.98f, 0.79f, 0.30f},
                                    {0.44f, 0.82f, 0.59f}, {0.74f, 0.48f, 0.92f}, {0.95f, 0.60f, 0.29f},
                                    {0.35f, 0.88f, 0.88f}, {0.96f, 0.52f, 0.78f}, {0.70f, 0.86f, 0.36f},
                                    {0.58f, 0.62f, 0.98f}, {0.86f, 0.70f, 0.56f}, {0.62f, 0.90f, 0.74f}};
    if (i >= 0 && i < 12)
        return k[i];
    const float h = std::fmod(0.11f + 0.618034f * (float)i, 1.0f) * 6.0f, s = 0.55f, v = 0.95f;
    const float c = v * s, x = c * (1.0f - std::fabs(std::fmod(h, 2.0f) - 1.0f)), m = v - c;
    glm::vec3 r = h < 1 ? glm::vec3(c, x, 0) : h < 2 ? glm::vec3(x, c, 0) : h < 3 ? glm::vec3(0, c, x)
                : h < 4 ? glm::vec3(0, x, c) : h < 5 ? glm::vec3(x, 0, c) : glm::vec3(c, 0, x);
    return r + glm::vec3(m);
}
Clay_Color clayOf(glm::vec3 c, float a = 255.0f) { return Clay_Color{c.r * 255.0f, c.g * 255.0f, c.b * 255.0f, a}; }

// Magnitude heat scale: black -> violet -> red -> orange -> yellow -> white (t = 0 faint .. 1 bright).
glm::vec3 heat(float t)
{
    static const glm::vec3 k[6] = {{0.02f, 0.02f, 0.05f}, {0.30f, 0.08f, 0.45f}, {0.78f, 0.16f, 0.32f},
                                   {0.98f, 0.50f, 0.12f}, {0.99f, 0.86f, 0.30f}, {1.0f, 1.0f, 0.96f}};
    t = std::clamp(t, 0.0f, 1.0f) * 5.0f;
    const int i = std::min(4, (int)t);
    return glm::mix(k[i], k[i + 1], t - (float)i);
}
uint8_t toByte(float v) { return (uint8_t)std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f); }
} // namespace

// ── State ──────────────────────────────────────────────────────────────────────────────────────────────────────────
struct SatelliteSim::LexState
{
    struct Job
    {
        SatLobeMapScene scene;
        SatLobeMapGrid grid;
        int sat = -1;
    };
    // The satellite shown and the options.
    int sat = -1;
    int colourMode = 0; // 0 by lobe, 1 magnitude, 2 what part occlusion removes (needs useOcc)
    bool useSun = true, useEarth = true;
    // Part occlusion in the map: window-local, started from the global setting when the window first opens.
    bool useOcc = false, occInit = false;
    std::unordered_map<uint32_t, std::shared_ptr<const SatOcclusion>> occOf; // per type (one copy each)
    double lastEvalWall = -1e300;     // You / pointer evaluations with occlusion: at most 10 a second
    glm::dvec2 lastPtrUV{-1.0, -1.0};
    double occCheck = -1.0;           // max |posed - exact| visibility at You over the lobes (harness)
    // The pass trail: the observer's body-frame direction over +-8 min, while the satellite is above their horizon.
    std::vector<glm::dvec3> trail;
    std::vector<double> trailDt;      // s from now, per point
    int trailSat = -1;
    double trailWall = -1e300, trailT = -1e300;
    bool showTrail = true;
    bool showGrid = true, showSun = true, showYou = true, showEarth = true, showGlints = true;
    bool autoRange = false;
    double magBright = -4.0, magFaint = 12.0; // the fixed scale (standard magnitude, 1000 km)
    int pinLobe = -1, hoverLobe = -1;
    bool mapHover = false;
    glm::dvec2 mapUV{0.5, 0.5};
    bool harnessPointer = false; // a `lobex pointer=` sets mapUV and holds it
    // This frame's scene (markers, hover, the list's shares) and the map on screen.
    SatLobeMapScene scene;
    std::shared_ptr<Job> shown;
    std::future<std::shared_ptr<Job>> fut;
    bool busy = false;
    SatLobeMapScene pending; // the scene the running job was given
    int pendingSat = -1;
    double lastLaunchWall = -1e300;
    // Image.
    VkImage img = VK_NULL_HANDLE;
    VmaAllocation mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;
    uint32_t uiId = 0;
    bool failed = false, uploadPending = false, recolour = true;
    std::vector<uint8_t> px; // kLexLon x kLexLat RGBA8 (sRGB)
    int colouredKey = -9999;
    double shownMagBright = -4.0, shownMagFaint = 12.0;
    UIImage el;
    UITextBlock marks, legend;
    std::vector<UITextQuad> quads, legQuads;
    std::vector<UITextRun> runs, legRuns;
    std::deque<std::string> text; // strings handed to Clay this frame
    // Each lobe's share at You and at the pointer.
    std::vector<double> youShare, ptrShare;
    // What each lobe is made of and the 3D view's colour-by-lobe table, per type (satLobeInfo: a re-bake, so once).
    std::unordered_map<uint32_t, SatLobeInfo> infos;
    const SatLobeInfo &info(const SatelliteType &t, uint32_t typeIdx)
    {
        auto it = infos.find(typeIdx);
        if (it == infos.end())
            it = infos.emplace(typeIdx, t.model ? satLobeInfo(*t.model, t.lobeBudget, t.lobes.size()) : SatLobeInfo{}).first;
        return it->second;
    }
    const std::string &label(const SatelliteType &t, uint32_t typeIdx, int li)
    {
        static const std::string none = "-";
        const SatLobeInfo &in = info(t, typeIdx);
        return li >= 0 && li < (int)in.labels.size() ? in.labels[(size_t)li] : none;
    }
    // The 3D view (the Info window's render, shared): colour by lobe, and the type whose table is on the GPU.
    bool tint3d = true;
    int tintUploadedType = -1;
    double youI = 0.0, youSun = 0.0, youEarth = 0.0, ptrI = 0.0, ptrSun = 0.0, ptrEarth = 0.0;
    double parityMag = 0.0, parityRef = 0.0; // map at You vs evalSatPhotometry (occlusion as the window's toggle)
    bool hovList[64] = {};

    const char *keep(std::string s)
    {
        text.push_back(std::move(s));
        return text.back().c_str();
    }
};

namespace
{
bool sceneMoved(const SatLobeMapScene &a, const SatLobeMapScene &b)
{
    if (a.ok != b.ok || a.nLobes != b.nLobes || a.useSun != b.useSun || a.useEarth != b.useEarth ||
        a.useOcc != b.useOcc)
        return true;
    if (!a.ok)
        return false;
    const double cosTol = std::cos(glm::radians(0.05));
    if (glm::dot(a.sunBody, b.sunBody) < cosTol)
        return true;
    for (int i = 0; i < a.nLobes; ++i)
        if (a.lobes[i].albedoD != b.lobes[i].albedoD || a.lobes[i].f0 != b.lobes[i].f0 || // (another boom finish)
            glm::dot(a.nBody[i], b.nBody[i]) < cosTol || std::fabs(a.weight[i] - b.weight[i]) > 1e-3 * std::max(1e-9, b.weight[i]))
            return true;
    if (std::fabs(a.litFactor - b.litFactor) > 1e-3)
        return true;
    if (std::fabs(a.earth.E - b.earth.E) > 0.005 * std::max(1e-6, b.earth.E))
        return true;
    if (a.earth.E > 0.0 && glm::dot(a.earth.dir, b.earth.dir) < std::cos(glm::radians(0.2)))
        return true;
    return false;
}
} // namespace

// ── Scene of the shown satellite, now ──────────────────────────────────────────────────────────────────────────────
static bool lexSatOk(const std::vector<SatOrbit> &orbits, const std::vector<SatelliteType> &types, int sat)
{
    return sat >= 0 && sat < (int)orbits.size() && orbits[sat].typeIdx < types.size() && types[orbits[sat].typeIdx].isModel();
}

void SatelliteSim::lobeExplorerOpen(int sat)
{
    if (!lex_)
        lex_ = std::make_shared<LexState>();
    if (!lexChrome.open)
    {
        viewerAim = 1; // the 3D view starts from the observer's side: the satellite as you see it
        viewerSpin = false;
    }
    lex_->sat = sat;
    lex_->pinLobe = -1;
    lexChrome.open = true;
}

bool SatelliteSim::lobeExplorerScene(int sat, double t, SatLobeMapScene &out, double *refMag)
{
    if (!lexSatOk(satOrbits, satTypes, sat))
        return false;
    const SatOrbit &orb = satOrbits[sat];
    const SatelliteType &type = satTypes[orb.typeIdx];
    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const SatOrbitElems e = orbitElemsOf(orb);
    SatPhotInputs in;
    // Now: the frame's own Sun (what the selection panel uses); another moment (the pass trail): its Sun.
    in.sunDirEci = std::fabs(t - tNow) < 1e-6 ? glm::dvec3(sunDirECI) : sunDirEciAt(t);
    in.obsEci = readoutObsEci(t);
    in.flareTiltRad = glm::radians((double)flareMitigationTiltDeg);
    in.mirrorBoost = mirrorBoost;
    if (attUsesGroundSite(type.groups))
    {
        in.hasSiteIdeal = true;
        in.siteIdeal = satGroundSiteIdeal(groundSiteAim(), e, (uint32_t)sat, t, in.sunDirEci).ideal;
    }
    out = satLobeMapScene(type.groups, type.lobes, e, t, in);
    if (lex_)
    {
        LexState &L = *lex_;
        out.useSun = L.useSun;
        out.useEarth = L.useEarth;
        out.useOcc = L.useOcc && !type.occlusion.lobes.empty();
        if (out.useOcc)
        {
            auto it = L.occOf.find(orb.typeIdx);
            if (it == L.occOf.end())
                it = L.occOf.emplace(orb.typeIdx, std::make_shared<const SatOcclusion>(type.occlusion)).first;
            out.occ = it->second;
        }
    }
    // The parity reference (on request: with occlusion it costs a station's whole sample set): the selection
    // panel's own evaluator, Sun + earthshine, part occlusion as the window's toggle.
    if (refMag)
        *refMag = evalSatPhotometry(type.groups, type.lobes, e, t, in, nullptr, out.useOcc ? &type.occlusion : nullptr)
                      .magnitude1000;
    return out.ok;
}

// ── Image ──────────────────────────────────────────────────────────────────────────────────────────────────────────
bool SatelliteSim::lobeExplorerEnsureImage(UIRenderer &ui)
{
    LexState &L = *lex_;
    if (L.img != VK_NULL_HANDLE)
        return L.uiId != 0;
    if (!ctx_ || L.failed)
        return false;
    VulkanContext &ctx = *ctx_;
    ctx.createImage(kLexLon, kLexLat, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                    L.img, L.mem);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image = L.img;
    vi.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vi.format = VK_FORMAT_R8G8B8A8_SRGB;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCreateImageView(ctx.device, &vi, nullptr, &L.view);
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT; // (longitude wraps)
    si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    vkCreateSampler(ctx.device, &si, nullptr, &L.sampler);
    L.px.assign((size_t)kLexLon * kLexLat * 4, 0);
    VkCommandBuffer cmd = ctx.beginOneTimeCommands();
    ctx.imageBarrier(cmd, L.img, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    const VkClearColorValue clear{{0.01f, 0.012f, 0.02f, 1.0f}};
    const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, L.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
    ctx.imageBarrier(cmd, L.img, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
    ctx.endOneTimeCommands(cmd);
    L.uiId = ui.registerImage(ctx.device, L.view, L.sampler);
    if (L.uiId == 0)
    {
        L.failed = true;
        Log::line("lobe explorer: no free UI image slot for the map");
    }
    return L.uiId != 0;
}

void SatelliteSim::lobeExplorerRecordUpload(VkCommandBuffer cmd)
{
    if (!lex_ || !lex_->uploadPending || lex_->img == VK_NULL_HANDLE || !ctx_)
        return;
    LexState &L = *lex_;
    L.uploadPending = false;
    VulkanContext &c = *ctx_;
    c.imageBarrier(cmd, L.img, VK_ACCESS_SHADER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                   VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
    const VkDeviceSize bytes = (VkDeviceSize)L.px.size();
    const VulkanContext::StagingAlloc st = c.stagingAlloc(bytes);
    std::memcpy(st.ptr, L.px.data(), (size_t)bytes);
    VkBufferImageCopy rg{};
    rg.bufferOffset = st.off;
    rg.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    rg.imageExtent = {(uint32_t)kLexLon, (uint32_t)kLexLat, 1};
    vkCmdCopyBufferToImage(cmd, st.buf, L.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &rg);
    c.imageBarrier(cmd, L.img, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
}

void SatelliteSim::lobeExplorerDestroy(VkDevice device)
{
    if (!lex_)
        return;
    LexState &L = *lex_;
    if (L.fut.valid())
        L.fut.wait();
    if (L.sampler) vkDestroySampler(device, L.sampler, nullptr);
    if (L.view) vkDestroyImageView(device, L.view, nullptr);
    if (L.img) vkDestroyImage(device, L.img, nullptr);
    if (L.mem) vmaFreeMem(device, L.mem, nullptr);
    L.sampler = VK_NULL_HANDLE;
    L.view = VK_NULL_HANDLE;
    L.img = VK_NULL_HANDLE;
    L.mem = VK_NULL_HANDLE;
}

// ── The map job and the colouring ──────────────────────────────────────────────────────────────────────────────────
// Called every frame while the window is open: refreshes the scene, launches a recompute when it moved, takes a
// finished job. Returns whether a map is on screen.
bool SatelliteSim::lobeExplorerTick()
{
    LexState &L = *lex_;
    // Per selected satellite: the window follows the selection while it is a model satellite.
    if (lexSatOk(satOrbits, satTypes, selectedSatIndex) && selectedSatIndex != L.sat)
    {
        L.sat = selectedSatIndex;
        L.pinLobe = -1;
    }
    if (!L.occInit)
    {
        L.occInit = true;
        L.useOcc = lexSatOk(satOrbits, satTypes, L.sat)
                       ? satOcclusionForType(satTypes[satOrbits[L.sat].typeIdx])
                       : satOcclusionActive(); // (then the window's own)
    }
    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    if (!lobeExplorerScene(L.sat, tNow, L.scene))
    {
        L.scene = SatLobeMapScene{};
        return false;
    }
    // The 3D view is the viewer's render: point the viewer at this satellite (without opening the Info window).
    if (viewerSatIndex != L.sat && meshRendererInit)
    {
        const SatOrbit &orb = satOrbits[(size_t)L.sat];
        if (meshRenderer.typeMesh((int)orb.typeIdx))
            openModelViewer((int)orb.typeIdx, satTypes[orb.typeIdx].name.c_str(), orb.altM, L.sat, false, false);
    }
    // You (and the pointer, in the window): exact, part occlusion included. With occlusion a station's evaluation
    // costs milliseconds, so then at most 10 a second.
    if (!L.scene.useOcc || wallS() - L.lastEvalWall > 0.1 || L.youShare.size() != (size_t)L.scene.nLobes)
    {
        L.lastEvalWall = wallS();
        L.youShare.assign((size_t)L.scene.nLobes, 0.0);
        L.youI = satLobeMapEval(L.scene, L.scene.obsBody, L.youShare.data(), &L.youSun, &L.youEarth);
        for (double &v : L.youShare)
            v = L.youI > 0.0 ? v / L.youI : 0.0;
    }
    lobeExplorerTrail();
    // A finished job.
    if (L.busy && L.fut.valid() && L.fut.wait_for(std::chrono::seconds(0)) == std::future_status::ready)
    {
        L.shown = L.fut.get();
        L.busy = false;
        L.recolour = true;
    }
    // Launch when the scene moved (at most 10 a second).
    const bool stale = !L.shown || L.shown->sat != L.sat || sceneMoved(L.scene, L.shown->scene);
    const bool pendingStale = !L.busy || L.pendingSat != L.sat || sceneMoved(L.scene, L.pending);
    if (stale && pendingStale && !L.busy && wallS() - L.lastLaunchWall > 0.1)
    {
        L.pending = L.scene;
        L.pendingSat = L.sat;
        L.busy = true;
        L.lastLaunchWall = wallS();
        const SatLobeMapScene sc = L.scene;
        const int sat = L.sat;
        L.fut = std::async(std::launch::async, [sc, sat]() {
            auto j = std::make_shared<LexState::Job>();
            j->scene = sc;
            j->sat = sat;
            satLobeMapCompute(j->scene, kLexLat, kLexLon, j->grid);
            return j;
        });
    }
    return (bool)L.shown && L.shown->sat == L.sat;
}

// The pass trail: where the observer is in the satellite's body frame over +-8 minutes (every 15 s) while it is above
// their horizon. Each point is that moment's own body frame (the map itself is now's: the Sun drifts over a pass,
// ~4 deg a minute in a nadir-pointing frame). Recomputed when the satellite changes, every 2 s of wall time, or
// when the sim time jumps by more than 15 s.
void SatelliteSim::lobeExplorerTrail()
{
    LexState &L = *lex_;
    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    if (L.trailSat == L.sat && wallS() - L.trailWall < 2.0 && std::fabs(tNow - L.trailT) < 15.0)
        return;
    L.trailSat = L.sat;
    L.trailWall = wallS();
    L.trailT = tNow;
    L.trail.clear();
    L.trailDt.clear();
    if (!L.showTrail)
        return;
    for (double dt = -480.0; dt <= 480.0; dt += 15.0)
    {
        SatLobeMapScene sc;
        if (!lobeExplorerScene(L.sat, tNow + dt, sc))
            continue;
        // Above the observer's horizon: the observer's up and the line of sight (both ECI, at that moment).
        const glm::dvec3 obs = readoutObsEci(tNow + dt);
        const glm::dvec3 los = sc.satEci - obs;
        if (glm::dot(los, glm::normalize(obs)) <= 0.0)
            continue;
        L.trail.push_back(sc.obsBody);
        L.trailDt.push_back(dt);
    }
}

// The 3D view's colour-by-lobe for this frame's viewer render (recordModelViewer): on while the explorer is open with
// its 3D tint and the viewer shows the explorer's satellite. Uploads the type's table when the viewed type changes.
glm::vec4 SatelliteSim::lobeExplorerViewerTint()
{
    const glm::vec4 off(0.0f, -1.0f, 0.0f, 0.0f);
    if (!lex_ || !lexChrome.open || !lex_->tint3d || viewerSatIndex < 0 || viewerSatIndex != lex_->sat ||
        viewerType < 0 || viewerType >= (int)satTypes.size())
        return off;
    LexState &L = *lex_;
    const SatLobeInfo &in = L.info(satTypes[(size_t)viewerType], (uint32_t)viewerType);
    if (in.tint.empty() || in.tint.size() > SatMeshRenderer::kLobeTintCap)
        return off;
    if (L.tintUploadedType != viewerType)
    {
        meshRenderer.setLobeTint(in.tint.data(), (uint32_t)in.tint.size());
        L.tintUploadedType = viewerType;
    }
    const int focus = L.hoverLobe >= 0 ? L.hoverLobe : L.pinLobe;
    return glm::vec4(1.0f, (float)focus, (float)in.components, 0.0f);
}

// Turns the 3D view (the viewer's free camera) to look at the satellite from body-frame direction dBody: the map's
// "look from here". The viewer's yaw / pitch are in the satellite's local east / north / up (ECEF), as `viewer aim=sun`.
void SatelliteSim::lobeExplorerAimViewer(const glm::dvec3 &dBody)
{
    if (!lex_ || !lex_->scene.ok)
        return;
    const double t = (double)simDayJ2000 * 86400.0 + simSecInDay;
    const double th = earthRotationAngle(t), ct = std::cos(th), st = std::sin(th);
    auto toEcef = [&](glm::dvec3 v) { return glm::dvec3(ct * v.x + st * v.y, -st * v.x + ct * v.y, v.z); };
    const glm::dvec3 P = toEcef(lex_->scene.satEci);
    const glm::dvec3 up = glm::normalize(P);
    glm::dvec3 east = glm::cross(glm::dvec3(0.0, 0.0, 1.0), up);
    east = glm::length(east) > 1e-9 ? glm::normalize(east) : glm::dvec3(1.0, 0.0, 0.0);
    const glm::dvec3 north = glm::cross(up, east);
    const glm::dvec3 d = glm::normalize(toEcef(lex_->scene.R0 * dBody));
    viewerAim = 0;
    viewerSpin = false;
    viewerPitchDeg = (float)glm::degrees(std::asin(glm::clamp(glm::dot(d, up), -1.0, 1.0)));
    viewerYawDeg = (float)glm::degrees(std::atan2(glm::dot(d, north), glm::dot(d, east)));
}

// Is the map on screen current (the harness waits for it)?
bool SatelliteSim::lobeExplorerReady() const
{
    if (!lex_ || !lexChrome.open)
        return false;
    const LexState &L = *lex_;
    return L.shown && L.shown->sat == L.sat && !sceneMoved(L.scene, L.shown->scene) && !L.recolour;
}

void SatelliteSim::lobeExplorerColour()
{
    LexState &L = *lex_;
    if (!L.shown || L.px.empty())
        return;
    const SatLobeMapGrid &g = L.shown->grid;
    const int focus = L.hoverLobe >= 0 ? L.hoverLobe : L.pinLobe;
    // The scale.
    double mb = L.magBright, mf = L.magFaint;
    if (L.autoRange)
    {
        float mx = 0.0f;
        for (float v : g.total)
            mx = std::max(mx, v);
        const double m = satLobeMapMag1000(mx);
        mb = std::isfinite(m) ? std::floor(m) : 0.0;
        mf = mb + 14.0;
    }
    const int key = L.colourMode * 100000 + (focus + 1) * 10 + (L.autoRange ? 1 : 0);
    if (!L.recolour && key == L.colouredKey && mb == L.shownMagBright && mf == L.shownMagFaint)
        return;
    L.recolour = false;
    L.colouredKey = key;
    L.shownMagBright = mb;
    L.shownMagFaint = mf;
    const size_t cells = (size_t)g.nLat * g.nLon;
    std::vector<glm::vec3> pal((size_t)std::max(1, g.nLobes));
    for (int i = 0; i < g.nLobes; ++i)
        pal[(size_t)i] = lobeColour(i);
    auto level = [&](double I) -> float {
        const double m = satLobeMapMag1000(I);
        return std::isfinite(m) ? (float)std::clamp((mf - m) / (mf - mb), 0.0, 1.0) : 0.0f;
    };
    for (int r = 0; r < g.nLat; ++r)
        for (int c = 0; c < g.nLon; ++c)
        {
            const size_t cell = (size_t)r * g.nLon + c;
            const float tot = g.total[cell];
            const float v = level(tot);
            glm::vec3 rgb(0.0f);
            if (L.colourMode == 2 && !g.totalNoOcc.empty())
            {
                // What part occlusion removes: 0 to 2 magnitudes on the heat scale, shaded by the unoccluded light so
                // the dark directions stay dark.
                const float no = g.totalNoOcc[cell];
                const float dm = (no > 0.0f && tot > 0.0f) ? 2.5f * std::log10(no / tot) : (no > 0.0f ? 2.0f : 0.0f);
                rgb = no > 0.0f ? heat(std::clamp(dm / 2.0f, 0.0f, 1.0f)) * (0.25f + 0.75f * level(no)) : heat(0.0f);
            }
            else if (L.colourMode == 1 || L.colourMode == 2)
                rgb = tot > 0.0f ? heat(v) : heat(0.0f);
            else if (focus >= 0 && focus < g.nLobes)
            {
                const float Ih = g.I[(size_t)focus * cells + cell];
                rgb = pal[(size_t)focus] * (Ih > 0.0f ? 0.06f + 0.94f * level(Ih) : 0.0f) + glm::vec3(0.16f * v);
            }
            else if (tot > 0.0f)
            {
                glm::vec3 col(0.0f);
                for (int li = 0; li < g.nLobes; ++li)
                    col += pal[(size_t)li] * (g.I[(size_t)li * cells + cell] / tot);
                rgb = col * (0.06f + 0.94f * v);
                // A thin line where the brightest lobe changes.
                const int tp = g.top[cell];
                const int tr = g.top[(size_t)r * g.nLon + (c + 1) % g.nLon];
                const int td = r + 1 < g.nLat ? g.top[(size_t)(r + 1) * g.nLon + c] : tp;
                if (tp != tr || tp != td)
                    rgb *= 0.72f;
            }
            uint8_t *o = &L.px[cell * 4];
            o[0] = toByte(rgb.r);
            o[1] = toByte(rgb.g);
            o[2] = toByte(rgb.b);
            o[3] = 255;
        }
    L.uploadPending = true;
}

// ── The window ─────────────────────────────────────────────────────────────────────────────────────────────────────
void SatelliteSim::buildLobeExplorerWindow(const UIInput &inp, UIRenderer &ui)
{
    if (!lexChrome.open)
        return;
    if (!lex_)
        lex_ = std::make_shared<LexState>();
    LexState &L = *lex_;
    L.text.clear();
    const bool haveMap = lobeExplorerTick();
    const bool haveImg = lobeExplorerEnsureImage(ui);
    if (lexChrome.w <= 0.0f)
    {
        lexChrome.w = std::min(1260.0f, std::max(860.0f, inp.screenW * 0.68f));
        lexChrome.h = std::min(720.0f, std::max(520.0f, inp.screenH * 0.7f));
    }
    const bool satOk = lexSatOk(satOrbits, satTypes, L.sat);
    static char titleBuf[160];
    std::snprintf(titleBuf, sizeof(titleBuf), tx(Txt::FmtLobesTitle), satOk ? satLabel(L.sat).c_str() : "-");
    const SatelliteType *type = satOk ? &satTypes[satOrbits[L.sat].typeIdx] : nullptr;
    const int nLobes = L.scene.ok ? L.scene.nLobes : 0;

    // Pointer over the map (last frame's box).
    const Clay_ElementData md = Clay_GetElementData(CLAY_ID("LexMapImg"));
    if (!L.harnessPointer)
    {
        L.mapHover = false;
        if (md.found && md.boundingBox.width > 4.0f && inp.mouseX >= md.boundingBox.x &&
            inp.mouseX < md.boundingBox.x + md.boundingBox.width && inp.mouseY >= md.boundingBox.y &&
            inp.mouseY < md.boundingBox.y + md.boundingBox.height)
        {
            L.mapHover = true;
            L.mapUV = glm::dvec2((inp.mouseX - md.boundingBox.x) / md.boundingBox.width,
                                 (inp.mouseY - md.boundingBox.y) / md.boundingBox.height);
            // A click: the 3D view looks at the satellite from there.
            if (inp.lmbPressed)
                lobeExplorerAimViewer(satLobeMapDir(L.mapUV.x, L.mapUV.y));
        }
    }
    // (with part occlusion: only when the pointer moved or a quarter second passed: a station's exact evaluation
    // costs milliseconds)
    const bool ptrFresh = !L.scene.useOcc || L.ptrShare.size() != (size_t)nLobes ||
                          glm::length(L.mapUV - L.lastPtrUV) > 1e-3 || wallS() - L.lastEvalWall > 0.25;
    if (!L.mapHover || !L.scene.ok)
    {
        L.ptrShare.assign((size_t)nLobes, 0.0);
        L.ptrI = L.ptrSun = L.ptrEarth = 0.0;
        L.lastPtrUV = glm::dvec2(-1.0);
    }
    else if (ptrFresh)
    {
        L.lastPtrUV = L.mapUV;
        L.ptrShare.assign((size_t)nLobes, 0.0);
        L.ptrI = satLobeMapEval(L.scene, satLobeMapDir(L.mapUV.x, L.mapUV.y), L.ptrShare.data(), &L.ptrSun, &L.ptrEarth);
        for (double &v : L.ptrShare)
            v = L.ptrI > 0.0 ? v / L.ptrI : 0.0;
    }
    if (haveMap)
        lobeExplorerColour();

    auto text = [&](const char *s, Clay_Color c, int size) {
        CLAY_TEXT(cs(s), CLAY_TEXT_CONFIG({.textColor = c, .fontSize = fs(size), .wrapMode = CLAY_TEXT_WRAP_NONE}));
    };
    const float leftW = std::floor(std::max(260.0f, 360.0f * uiScale / 1.5f));

    buildResizableWindow(
        inp, ui, lexChrome, 14, titleBuf, true, hovLexClose, 60.0f, 80.0f, 760.0f, 420.0f, 2200.0f, 1400.0f,
        [&]()
        {
            CLAY(CLAY_ID("LexBody"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                 .padding = {10, 10, 8, 8},
                                                 .childGap = 12,
                                                 .layoutDirection = CLAY_LEFT_TO_RIGHT}})
            {
                // ── Left: the lobes ──
                CLAY(CLAY_ID("LexLeft"), {.layout = {.sizing = {CLAY_SIZING_FIXED(leftW), CLAY_SIZING_GROW(0)},
                                                     .childGap = 4,
                                                     .layoutDirection = CLAY_TOP_TO_BOTTOM}})
                {
                    // ── The 3D view: the Info window's render (shared), coloured by lobe ──
                    const bool viewOk = satOk && viewerSatIndex == L.sat && meshRenderer.viewerRendered();
                    {
                        const float vw = leftW, vh = std::floor(leftW * 0.6f); // (the Info window's 5:3 crop)
                        CLAY(CLAY_ID("LexViewBack"), {.layout = {.sizing = {CLAY_SIZING_FIXED(vw), CLAY_SIZING_FIXED(vh)},
                                                                 .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}},
                                                      .backgroundColor = {0, 0, 0, 255},
                                                      .cornerRadius = CLAY_CORNER_RADIUS(3)})
                        {
                            if (viewOk)
                                CLAY(CLAY_ID("LexViewImg"), {.layout = {.sizing = {CLAY_SIZING_FIXED(vw), CLAY_SIZING_FIXED(vh)}},
                                                             .custom = {.customData = &viewerImageMini}}) {}
                            else
                                text(satOk ? tx(Txt::ValLexComputing) : "", Pal::textDim, 10);
                        }
                        CLAY(CLAY_ID("LexViewCtl"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                                .childGap = 4,
                                                                .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                        {
                            if (uiButton(inp, ui, "LexViewBtn", 0, tx(Txt::BtnLexLobeColours), tx(Txt::TipLexLobeColours), L.tint3d))
                                L.tint3d = !L.tint3d;
                            if (uiButton(inp, ui, "LexViewBtn", 1, tx(Txt::BtnLexFromYou), tx(Txt::TipLexFromYou), viewerAim == 1))
                            {
                                viewerAim = 1;
                                viewerSpin = false;
                            }
                        }
                    }
                    uiSection("LexSecLobes", 0, tx(Txt::SecLobes));
                    if (!satOk)
                        text(tx(Txt::NoteLobesSelectModel), Pal::textDim, 11);
                    else
                    {
                        text(L.keep(uiKitStr(tx(Txt::FmtLobesCount), nLobes, type->lobeBudget)), Pal::textDim, 10);
                        CLAY(CLAY_ID("LexList"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                             .childGap = 2,
                                                             .layoutDirection = CLAY_TOP_TO_BOTTOM},
                                                  .clip = {.vertical = true, .childOffset = Clay_GetScrollOffset()}})
                        {
                            int hov = -1;
                            for (int li = 0; li < nLobes; ++li)
                            {
                                const bool pinned = L.pinLobe == li;
                                const bool rowHov = li < 64 && L.hovList[li];
                                CLAY(CLAY_IDI("LexRow", li),
                                     {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                 .padding = {4, 4, 2, 2},
                                                 .childGap = 6,
                                                 .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                 .layoutDirection = CLAY_LEFT_TO_RIGHT},
                                      .backgroundColor = pinned ? Pal::rowHighlight : rowHov ? Pal::ghostHover : Clay_Color{0, 0, 0, 0},
                                      .cornerRadius = CLAY_CORNER_RADIUS(3)})
                                {
                                    const bool h = Clay_Hovered();
                                    if (li < 64)
                                        L.hovList[li] = uiHovRoll(CLAY_IDI("LexRow", li).id, h);
                                    if (h)
                                    {
                                        hov = li;
                                        if (inp.lmbPressed)
                                        {
                                            L.pinLobe = pinned ? -1 : li;
                                            L.recolour = true;
                                        }
                                    }
                                    CLAY(CLAY_IDI("LexSw", li), {.layout = {.sizing = {CLAY_SIZING_FIXED(10), CLAY_SIZING_FIXED(10)}},
                                                                 .backgroundColor = clayOf(lobeColour(li)),
                                                                 .cornerRadius = CLAY_CORNER_RADIUS(2)}) {}
                                    CLAY(CLAY_IDI("LexRowTxt", li), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                                                .layoutDirection = CLAY_TOP_TO_BOTTOM}})
                                    {
                                        const std::string &lab = L.label(*type, satOrbits[L.sat].typeIdx, li);
                                        // Which way it faces now (body frame): an axis, or its map lon / lat.
                                        const glm::dvec3 &nb = L.scene.nBody[(size_t)li];
                                        const glm::dvec3 an = glm::abs(nb);
                                        const int ax = an.x >= an.y && an.x >= an.z ? 0 : an.y >= an.z ? 1 : 2;
                                        std::string dir;
                                        if (an[ax] > 0.9998)
                                            dir = std::string(nb[ax] > 0.0 ? "+" : "-") + "XYZ"[ax];
                                        else
                                        {
                                            auto deg = [](double r) { const double d = glm::degrees(r); return std::fabs(d) < 0.5 ? 0.0 : d; };
                                            dir = uiKitStr("%+.0f, %+.0f", deg(std::atan2(nb.y, nb.x)),
                                                           deg(std::asin(std::clamp(-nb.z, -1.0, 1.0))));
                                        }
                                        text(L.keep(uiKitStr("L%d  %s  [%s]", li + 1, lab.c_str(), dir.c_str())),
                                             pinned ? Pal::textBright : Pal::textPrimary, 10);
                                        const GpuSatLobe &lb = L.scene.lobes[(size_t)li];
                                        const double sh = L.mapHover ? L.ptrShare[(size_t)li] : L.youShare[(size_t)li];
                                        text(L.keep(uiKitStr(tx(Txt::FmtLobeRow), lb.area, lb.albedoD, lb.f0,
                                                             std::sqrt(std::max(0.0f, lb.alpha2Mat)), 100.0 * sh)),
                                             Pal::textDim, 9);
                                    }
                                }
                            }
                            if (hov != L.hoverLobe)
                            {
                                L.hoverLobe = hov;
                                L.recolour = true;
                            }
                        }
                    }
                }
                // ── Right: the map ──
                CLAY(CLAY_ID("LexRight"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                      .childGap = 6,
                                                      .layoutDirection = CLAY_TOP_TO_BOTTOM}})
                {
                    int tg = 0;
                    auto toggle = [&](const char *label, const char *tip, bool &v) {
                        if (uiButton(inp, ui, "LexTgl", tg++, label, tip, v))
                        {
                            v = !v;
                            L.recolour = true;
                        }
                    };
                    auto choice = [&](const char *label, const char *tip, int &v, int value) {
                        if (uiButton(inp, ui, "LexTgl", tg++, label, tip, v == value))
                        {
                            v = value;
                            L.recolour = true;
                        }
                    };
                    CLAY(CLAY_ID("LexCtl1"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                         .childGap = 4,
                                                         .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                         .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                    {
                        text(tx(Txt::LblLexColour), Pal::volLabel, 10);
                        choice(tx(Txt::BtnLexByLobe), tx(Txt::TipLexByLobe), L.colourMode, 0);
                        choice(tx(Txt::BtnLexMagnitude), tx(Txt::TipLexMagnitude), L.colourMode, 1);
                        // What part occlusion removes: only with occlusion on (and a model that has any).
                        const bool canOcc = type && !type->occlusion.lobes.empty();
                        if (uiButton(inp, ui, "LexTgl", tg++, tx(Txt::BtnLexShadowing),
                                     canOcc ? tx(Txt::TipLexShadowing) : tx(Txt::TipLexNoOccluders), L.colourMode == 2,
                                     canOcc && L.useOcc))
                        {
                            L.colourMode = 2;
                            L.recolour = true;
                        }
                        CLAY(CLAY_ID("LexGap1"), {.layout = {.sizing = {CLAY_SIZING_FIXED(10), CLAY_SIZING_FIXED(1)}}}) {}
                        text(tx(Txt::LblLexLight), Pal::volLabel, 10);
                        toggle(tx(Txt::BtnLexSun), tx(Txt::TipLexSun), L.useSun);
                        toggle(tx(Txt::BtnLexEarthshine), tx(Txt::TipLexEarthshine), L.useEarth);
                        if (uiButton(inp, ui, "LexTgl", tg++, tx(Txt::BtnLexOcclusion),
                                     canOcc ? tx(Txt::TipLexOcclusion) : tx(Txt::TipLexNoOccluders), L.useOcc && canOcc, canOcc))
                        {
                            L.useOcc = !L.useOcc;
                            if (!L.useOcc && L.colourMode == 2)
                                L.colourMode = 1;
                            L.recolour = true;
                        }
                        CLAY(CLAY_ID("LexGap2"), {.layout = {.sizing = {CLAY_SIZING_FIXED(10), CLAY_SIZING_FIXED(1)}}}) {}
                        toggle(tx(Txt::BtnLexAutoRange), tx(Txt::TipLexAutoRange), L.autoRange);
                    }
                    CLAY(CLAY_ID("LexCtl2"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0)},
                                                         .childGap = 4,
                                                         .childAlignment = {.y = CLAY_ALIGN_Y_CENTER},
                                                         .layoutDirection = CLAY_LEFT_TO_RIGHT}})
                    {
                        text(tx(Txt::LblLexShow), Pal::volLabel, 10);
                        toggle(tx(Txt::BtnLexGrid), tx(Txt::TipLexGrid), L.showGrid);
                        toggle(tx(Txt::BtnLexSunMark), tx(Txt::TipLexSunMark), L.showSun);
                        toggle(tx(Txt::BtnLexYou), tx(Txt::TipLexYou), L.showYou);
                        toggle(tx(Txt::BtnLexEarth), tx(Txt::TipLexEarth), L.showEarth);
                        toggle(tx(Txt::BtnLexGlints), tx(Txt::TipLexGlints), L.showGlints);
                        if (uiButton(inp, ui, "LexTgl", tg++, tx(Txt::BtnLexTrail), tx(Txt::TipLexTrail), L.showTrail))
                        {
                            L.showTrail = !L.showTrail;
                            L.trailWall = -1e300; // (recomputed, or cleared, next frame)
                        }
                    }

                    // The map: 2:1, as wide as the column allows and the window's height leaves room for.
                    const float colW = std::max(200.0f, lexChrome.w - leftW - 46.0f);
                    const float roomH = std::max(120.0f, lexChrome.h - (float)fs(12) * 14.5f);
                    const float W = std::floor(std::min(colW, roomH * 2.0f)), H = std::floor(W * 0.5f);
                    buildLobeExplorerMarks(W, H);
                    L.el.imageId = L.uiId;
                    CLAY(CLAY_ID("LexMapBack"), {.layout = {.sizing = {CLAY_SIZING_FIXED(W), CLAY_SIZING_FIXED(H)}},
                                                 .backgroundColor = Pal::insetBg,
                                                 .cornerRadius = CLAY_CORNER_RADIUS(3)})
                    {
                        if (haveImg && haveMap)
                        {
                            CLAY(CLAY_ID("LexMapImg"), {.layout = {.sizing = {CLAY_SIZING_FIXED(W), CLAY_SIZING_FIXED(H)}},
                                                        .custom = {.customData = &L.el}})
                            {
                                CLAY(CLAY_ID("LexMapMarks"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)}},
                                                              .custom = {.customData = &L.marks}}) {}
                            }
                        }
                        else
                            CLAY(CLAY_ID("LexMapWait"), {.layout = {.sizing = {CLAY_SIZING_GROW(0), CLAY_SIZING_GROW(0)},
                                                                    .childAlignment = {.x = CLAY_ALIGN_X_CENTER, .y = CLAY_ALIGN_Y_CENTER}}})
                            {
                                text(satOk ? tx(Txt::ValLexComputing) : tx(Txt::NoteLobesSelectModel), Pal::textDim, 11);
                            }
                    }
                    // The scale.
                    CLAY(CLAY_ID("LexLegend"), {.layout = {.sizing = {CLAY_SIZING_FIXED(W), CLAY_SIZING_FIXED((float)fs(9) * 2.7f + 12.0f)}},
                                                .custom = {.customData = &L.legend}}) {}
                    // Readouts.
                    if (L.scene.ok)
                    {
                        const double youMag = satLobeMapMag1000(L.youI);
                        const double seen = std::isfinite(youMag) ? youMag + 5.0 * std::log10(L.scene.rangeM / 1.0e6) : youMag;
                        const double phase = glm::degrees(std::acos(std::clamp(glm::dot(L.scene.sunBody, L.scene.obsBody), -1.0, 1.0)));
                        auto magStr = [this](double m) -> std::string {
                            return std::isfinite(m) ? uiKitStr("%.2f", m) : uiKitStr("%s", "dark");
                        };
                        std::string ys = magStr(youMag), ss = magStr(seen);
                        UIDataRow lexRows[3]{};
                        lexRows[0] = {tx(Txt::LblLexYou),
                                      L.keep(uiKitStr(tx(Txt::FmtLexYou), ys.c_str(), ss.c_str(), phase,
                                                      L.youI > 0.0 ? 100.0 * L.youSun / L.youI : 0.0,
                                                      L.youI > 0.0 ? 100.0 * L.youEarth / L.youI : 0.0)),
                                      {}, {}, true, true};
                        if (L.mapHover)
                        {
                            const glm::dvec3 d = satLobeMapDir(L.mapUV.x, L.mapUV.y);
                            const double lon = glm::degrees(std::atan2(d.y, d.x)), lat = glm::degrees(std::asin(std::clamp(-d.z, -1.0, 1.0)));
                            std::string ps = magStr(satLobeMapMag1000(L.ptrI));
                            // Its three brightest lobes.
                            std::string top;
                            std::vector<int> idx((size_t)nLobes);
                            for (int i = 0; i < nLobes; ++i)
                                idx[(size_t)i] = i;
                            std::sort(idx.begin(), idx.end(), [&](int a, int b) { return L.ptrShare[(size_t)a] > L.ptrShare[(size_t)b]; });
                            for (int k = 0; k < std::min(3, nLobes); ++k)
                                if (L.ptrShare[(size_t)idx[(size_t)k]] > 0.005)
                                    top += uiKitStr("%sL%d %.0f%%", top.empty() ? "" : ", ", idx[(size_t)k] + 1, 100.0 * L.ptrShare[(size_t)idx[(size_t)k]]);
                            lexRows[1] = {tx(Txt::LblLexPointer),
                                          L.keep(uiKitStr(tx(Txt::FmtLexPointer), lon, lat, ps.c_str(), top.empty() ? "-" : top.c_str())),
                                          {}, {}, true, true};
                        }
                        else
                            lexRows[1] = {tx(Txt::LblLexPointer), tx(Txt::ValLexPointAtMap), Pal::textDim, {}, false, false};
                        const int occStep = L.shown ? L.shown->grid.occStepDeg : 0;
                        std::string occNote = occStep > 0 ? std::string(uiKitStr(tx(Txt::FmtLexOccStep), occStep)) : std::string();
                        lexRows[2] = {tx(Txt::LblLexMap),
                                      L.keep(L.busy ? std::string(tx(Txt::ValLexComputing))
                                                    : uiKitStr(tx(Txt::FmtLexMapInfo), kLexLon, kLexLat, nLobes,
                                                               L.shown ? L.shown->grid.computeMs : 0.0, occNote.c_str())),
                                      Pal::textDim, {}, true, true};
                        uiDataList("LexKV", 0, lexRows, 3);
                    }
                }
            }
        });
}

// The grid, markers and labels over the map, and the scale under it, for a W x H map.
void SatelliteSim::buildLobeExplorerMarks(float W, float H)
{
    LexState &L = *lex_;
    L.quads.clear();
    L.runs.clear();
    L.legQuads.clear();
    L.legRuns.clear();
    const float fsz = (float)fs(9);
    auto label = [&](float x, float y, const char *s) {
        const char *p = L.keep(s);
        L.runs.push_back({p, (int)std::strlen(p), x, y});
    };
    auto at = [&](const glm::dvec3 &d) {
        const glm::dvec2 uv = satLobeMapUV(d);
        return glm::vec2((float)(uv.x * W), (float)(uv.y * H));
    };
    auto ring = [&](glm::vec2 p, float r, float t, glm::vec4 c) {
        L.quads.push_back({p.x - r, p.y - r, 2 * r, t, c});
        L.quads.push_back({p.x - r, p.y + r - t, 2 * r, t, c});
        L.quads.push_back({p.x - r, p.y - r, t, 2 * r, c});
        L.quads.push_back({p.x + r - t, p.y - r, t, 2 * r, c});
    };
    if (L.showGrid)
    {
        for (int k = 0; k <= 12; ++k)
        {
            const float x = std::min(W - 1.0f, std::floor(W * k / 12.0f));
            L.quads.push_back({x, 0.0f, 1.0f, H, glm::vec4(1, 1, 1, k % 3 == 0 ? 0.26f : 0.11f)});
        }
        for (int k = 0; k <= 6; ++k)
        {
            const float y = std::min(H - 1.0f, std::floor(H * k / 6.0f));
            L.quads.push_back({0.0f, y, W, 1.0f, glm::vec4(1, 1, 1, k == 3 ? 0.26f : 0.11f)});
        }
        const float y0 = 0.5f * H + 2.0f;
        label(0.5f * W + 3.0f, y0, "+X");
        label(0.75f * W + 3.0f, y0, "+Y");
        label(0.25f * W + 3.0f, y0, "-Y");
        label(3.0f, y0, "-X");
        label(0.5f * W + 3.0f, 2.0f, "-Z");
        label(0.5f * W + 3.0f, H - fsz - 4.0f, "+Z");
    }
    const SatLobeMapScene &s = L.scene;
    if (s.ok)
    {
        if (L.showEarth)
        {
            // The Earth's disc: the directions in which a ground observer can be.
            const glm::dvec3 n = s.nadirBody;
            glm::dvec3 a = glm::normalize(glm::cross(n, std::fabs(n.x) < 0.9 ? glm::dvec3(1, 0, 0) : glm::dvec3(0, 1, 0)));
            const glm::dvec3 b = glm::cross(n, a);
            const double cr = std::cos(s.earthAngRadius), sr = std::sin(s.earthAngRadius);
            for (int k = 0; k < 120; ++k)
            {
                const double th = 2.0 * kPiD * k / 120.0;
                const glm::vec2 p = at(cr * n + sr * (std::cos(th) * a + std::sin(th) * b));
                L.quads.push_back({p.x - 1.0f, p.y - 1.0f, 2.0f, 2.0f, glm::vec4(0.45f, 0.75f, 1.0f, 0.8f)});
            }
            const glm::vec2 p = at(n);
            ring(p, 4.0f, 1.5f, glm::vec4(0.45f, 0.75f, 1.0f, 1.0f));
            label(p.x + 6.0f, p.y - fsz * 0.6f, tx(Txt::ValLexEarth));
            // Its night side (the Sun 6 deg or more below the ground's horizon: observers there see the satellite
            // against a dark sky), stippled every 4 degrees.
            const double cosDisc = std::cos(s.earthAngRadius);
            for (int r = 0; r < 45; ++r)
                for (int c = 0; c < 90; ++c)
                {
                    const glm::dvec3 d = satLobeMapDir((c + 0.5) / 90.0, (r + 0.5) / 45.0);
                    if (glm::dot(d, n) <= cosDisc || !satLobeMapGroundDark(s, d))
                        continue;
                    const glm::vec2 q = at(d);
                    L.quads.push_back({q.x - 1.0f, q.y - 1.0f, 2.0f, 2.0f, glm::vec4(0.62f, 0.55f, 1.0f, 0.55f)});
                }
        }
        if (L.showGlints && L.shown)
        {
            float mx = 0.0f;
            for (float v : L.shown->grid.total)
                mx = std::max(mx, v);
            for (int li = 0; li < s.nLobes; ++li)
            {
                const GpuSatLobe &lb = s.lobes[(size_t)li];
                const glm::dvec3 &n = s.nBody[(size_t)li];
                const double c = glm::dot(n, s.sunBody);
                if (s.weight[(size_t)li] <= 0.0 || c <= 0.02 || lb.f0 <= 0.0f || !L.useSun)
                    continue;
                const glm::dvec3 r = 2.0 * c * n - s.sunBody;
                const double I = satLobeIntensitySun(n, lb.area, lb.diffArea, lb.albedoD, lb.f0, lb.alpha2Mat, satLobeBeckmann(lb),
                                                     s.sunBody, r, lb.transmission, satLobeMinnaert(lb)) *
                                 s.litFactor * s.weight[(size_t)li];
                if (mx <= 0.0f || I < 1e-3 * mx)
                    continue;
                const glm::vec3 col = lobeColour(li);
                ring(at(r), 5.0f, 1.5f, glm::vec4(col, 1.0f));
            }
        }
        if (L.showSun)
        {
            const glm::vec2 p = at(s.sunBody);
            const float a = s.litFactor > 0.0 ? 1.0f : 0.45f;
            ring(p, 7.0f, 2.0f, glm::vec4(1.0f, 0.85f, 0.25f, a));
            label(p.x + 9.0f, p.y - fsz * 0.6f, tx(Txt::ValLexSun));
        }
        if (L.showTrail && L.trailSat == L.sat)
        {
            // The pass: dim behind you, bright ahead, a larger dot each minute.
            for (size_t k = 0; k < L.trail.size(); ++k)
            {
                const glm::vec2 q = at(L.trail[k]);
                const double dt = L.trailDt[k];
                const bool minute = std::fmod(std::fabs(dt), 60.0) < 1e-6;
                const float hs = minute ? 2.0f : 1.0f;
                L.quads.push_back({q.x - hs, q.y - hs, 2.0f * hs, 2.0f * hs,
                                   glm::vec4(0.35f, 0.9f, 1.0f, dt < 0.0 ? 0.35f : 0.85f)});
            }
        }
        if (L.showYou)
        {
            const glm::vec2 p = at(s.obsBody);
            L.quads.push_back({p.x - 3.5f, p.y - 3.5f, 7.0f, 7.0f, glm::vec4(0.35f, 0.9f, 1.0f, 1.0f)});
            label(p.x + 6.0f, p.y - fsz * 0.6f, tx(Txt::ValLexYou));
        }
    }
    L.marks.runs = L.runs.data();
    L.marks.runCount = (int)L.runs.size();
    L.marks.quads = L.quads.data();
    L.marks.quadCount = (int)L.quads.size();
    L.marks.fontSize = fsz;
    L.marks.color = glm::vec4(0.9f, 0.93f, 0.98f, 1.0f);

    // The scale: a ramp, ticks every 2 magnitudes (bright on the right).
    const float bh = 6.0f;
    const int steps = 96;
    const double mb = L.shownMagBright, mf = L.shownMagFaint;
    const bool shadowing = L.colourMode == 2;
    for (int k = 0; k < steps; ++k)
    {
        const float t = (k + 0.5f) / steps;
        const glm::vec3 c = L.colourMode >= 1 ? heat(t) : glm::vec3(0.06f + 0.94f * t);
        L.legQuads.push_back({W * k / steps, 0.0f, W / steps + 0.5f, bh, glm::vec4(c, 1.0f)});
    }
    auto tick = [&](float x, const char *s) {
        L.legQuads.push_back({std::min(W - 1.0f, x), 0.0f, 1.0f, bh + 3.0f, glm::vec4(1, 1, 1, 0.6f)});
        const char *p = L.keep(s);
        L.legRuns.push_back({p, (int)std::strlen(p), std::clamp(x - 4.0f, 0.0f, W - 22.0f), bh + 3.0f});
    };
    if (shadowing)
        for (int k = 0; k <= 4; ++k) // 0 .. 2 magnitudes removed, more to the right
            tick(W * k / 4.0f, uiKitStr("%.1f", 0.5 * k));
    else
        for (int m = (int)std::ceil(mb); m <= (int)std::floor(mf); ++m)
            if ((m % 2) == 0)
                tick((float)((mf - m) / (mf - mb)) * W, uiKitStr("%d", m));
    {
        // (its own row under the numbers)
        const char *p = L.keep(shadowing ? tx(Txt::ValLexShadowScaleNote) : tx(Txt::ValLexScaleNote));
        L.legRuns.push_back({p, (int)std::strlen(p), 0.0f, bh + 4.0f + fsz * 1.35f});
    }
    L.legend.runs = L.legRuns.data();
    L.legend.runCount = (int)L.legRuns.size();
    L.legend.quads = L.legQuads.data();
    L.legend.quadCount = (int)L.legQuads.size();
    L.legend.fontSize = fsz;
    L.legend.color = glm::vec4(0.75f, 0.8f, 0.88f, 1.0f);
}

// ── Harness ────────────────────────────────────────────────────────────────────────────────────────────────────────
// `lobex [open|close] [sat=<i>|selected] [colour=lobe|mag] [sun=on|off] [earth=on|off] [auto=on|off]
// [range=<bright>,<faint>] [lobe=<n>|none] [pointer=<lon>,<lat>|off] [grid|sunmark|you|earthmark|glints=on|off]`.
// Returns 1 when done, 0 while the map is still computing; `err` set on a bad argument.
int SatelliteSim::lobeExplorerHarness(const harness::Command &c, int frame, nlohmann::json &r, std::string &err)
{
    auto lowerS = [](std::string s) {
        for (char &ch : s)
            ch = (char)std::tolower((unsigned char)ch);
        return s;
    };
    const std::string verb = c.pos.empty() ? std::string() : lowerS(c.pos[0]);
    if (frame == 0)
    {
        if (verb == "close")
        {
            lexChrome.open = false;
            r["open"] = false;
            return 1;
        }
        // The window follows the selection: without sat=, the selected satellite when it has a model, else the
        // window's own.
        int sat = lexSatOk(satOrbits, satTypes, selectedSatIndex) ? selectedSatIndex : (lex_ ? lex_->sat : -1);
        if (c.has("sat"))
        {
            const std::string v = lowerS(c.str("sat"));
            sat = v == "selected" ? selectedSatIndex : (int)c.num("sat", -1);
        }
        if (!lexSatOk(satOrbits, satTypes, sat))
        {
            err = "no model satellite (select one, or pass sat=<index>)";
            return 1;
        }
        if (!lexChrome.open || !lex_ || lex_->sat != sat)
            lobeExplorerOpen(sat);
        if (selectedSatIndex != sat)
            selectSatellite(sat); // (the window follows the selection)
        LexState &L = *lex_;
        auto onOff = [&](const char *key, bool &v) {
            if (!c.has(key))
                return;
            const std::string s = lowerS(c.str(key));
            if (s != "on" && s != "off")
            {
                err = std::string(key) + "=on|off";
                return;
            }
            v = s == "on";
            L.recolour = true;
        };
        if (c.has("colour") || c.has("color"))
        {
            const std::string v = lowerS(c.has("colour") ? c.str("colour") : c.str("color"));
            if (v == "lobe" || v == "lobes")
                L.colourMode = 0;
            else if (v == "mag" || v == "magnitude")
                L.colourMode = 1;
            else if (v == "shadow" || v == "shadowing" || v == "occ")
                L.colourMode = 2; // (meaningful with occ=on)
            else
                err = "colour=lobe|mag|shadow";
            L.recolour = true;
        }
        onOff("sun", L.useSun);
        onOff("earth", L.useEarth);
        if (c.has("occ"))
        {
            L.occInit = true; // (the window's own from now on)
            onOff("occ", L.useOcc);
        }
        if (c.has("tint"))
            onOff("tint", L.tint3d);
        if (c.has("look"))
        {
            // The 3D view's camera: from you (the viewer's Observer aim), from the Sun's side, or a map direction.
            const std::string v = lowerS(c.str("look"));
            double lon = 0.0, lat = 0.0;
            if (v == "you")
            {
                viewerAim = 1;
                viewerSpin = false;
            }
            else if (v == "sun")
            {
                SatLobeMapScene sc;
                if (lobeExplorerScene(sat, (double)simDayJ2000 * 86400.0 + simSecInDay, sc))
                {
                    L.scene = sc;
                    lobeExplorerAimViewer(sc.sunBody);
                }
            }
            else if (std::sscanf(v.c_str(), "%lf,%lf", &lon, &lat) == 2)
            {
                SatLobeMapScene sc;
                if (lobeExplorerScene(sat, (double)simDayJ2000 * 86400.0 + simSecInDay, sc))
                {
                    L.scene = sc;
                    lobeExplorerAimViewer(satLobeMapDir(lon / 360.0 + 0.5, 0.5 - lat / 180.0));
                }
            }
            else
                err = "look=you|sun|<lon>,<lat>";
        }
        if (c.has("trail"))
        {
            onOff("trail", L.showTrail);
            L.trailWall = -1e300;
        }
        onOff("auto", L.autoRange);
        onOff("grid", L.showGrid);
        onOff("sunmark", L.showSun);
        onOff("you", L.showYou);
        onOff("earthmark", L.showEarth);
        onOff("glints", L.showGlints);
        if (c.has("range"))
        {
            double a = 0.0, b = 0.0;
            if (std::sscanf(c.str("range").c_str(), "%lf,%lf", &a, &b) != 2 || !(b > a))
                err = "range=<bright>,<faint> (faint > bright)";
            else
            {
                L.magBright = a;
                L.magFaint = b;
                L.autoRange = false;
                L.recolour = true;
            }
        }
        if (c.has("lobe"))
        {
            const std::string v = lowerS(c.str("lobe"));
            L.pinLobe = (v == "none" || v == "off") ? -1 : (int)c.num("lobe", 0) - 1; // (1-based, as the list)
            L.recolour = true;
        }
        if (c.has("pointer"))
        {
            const std::string v = lowerS(c.str("pointer"));
            double lon = 0.0, lat = 0.0;
            if (v == "off")
                L.harnessPointer = false;
            else if (std::sscanf(v.c_str(), "%lf,%lf", &lon, &lat) == 2)
            {
                L.harnessPointer = true;
                L.mapHover = true;
                L.mapUV = glm::dvec2(lon / 360.0 + 0.5, 0.5 - lat / 180.0);
            }
            else
                err = "pointer=<lon>,<lat>|off (degrees: lon from +X toward +Y, lat toward -Z)";
        }
        if (!err.empty())
            return 1;
    }
    if (!lobeExplorerReady() && frame < 600)
        return 0;
    // Parity, now (on request: with occlusion it is a station's whole sample set, twice): the exact evaluation at
    // You with Sun + earthshine and the window's occlusion, against evalSatPhotometry with the same occlusion.
    {
        LexState &Lm = *lex_;
        double ref = 0.0;
        SatLobeMapScene sc;
        if (lobeExplorerScene(Lm.sat, (double)simDayJ2000 * 86400.0 + simSecInDay, sc, &ref))
        {
            // You, fresh (the window's own is throttled with occlusion): the toggles as set.
            Lm.youShare.assign((size_t)sc.nLobes, 0.0);
            Lm.youI = satLobeMapEval(sc, sc.obsBody, Lm.youShare.data(), &Lm.youSun, &Lm.youEarth);
            for (double &v : Lm.youShare)
                v = Lm.youI > 0.0 ? v / Lm.youI : 0.0;
            sc.useSun = sc.useEarth = true;
            Lm.parityMag = satLobeMapMag1000(satLobeMapEval(sc, sc.obsBody, nullptr));
            Lm.parityRef = ref;
            // The grid's posed occlusion against satLobeVisibility at You, lobe by lobe.
            Lm.occCheck = -1.0;
            if (sc.useOcc && sc.occ)
            {
                const SatOcclusionPosed posed = satPoseOcclusion(*sc.occ, sc.lobes, sc.poses, sc.sunEci);
                const glm::dvec3 ow = sc.R0 * sc.obsBody;
                double worst = 0.0;
                for (int li = 0; li < sc.nLobes && li < (int)sc.occ->lobes.size(); ++li)
                {
                    const int grp = (int)sc.lobes[(size_t)li].group;
                    const glm::dvec2 v = satLobeVisibilityPosed(posed, *sc.occ, li, ow);
                    worst = std::max(worst, std::fabs(v.x - satLobeVisibility(*sc.occ, li, grp, sc.poses, sc.sunEci, true, ow)));
                    worst = std::max(worst, std::fabs(v.y - satLobeVisibility(*sc.occ, li, grp, sc.poses, sc.earthWorld.dir, false, ow)));
                }
                Lm.occCheck = worst;
            }
        }
    }
    const LexState &L = *lex_;
    auto lonLat = [](const glm::dvec3 &d) {
        return nlohmann::json::array({glm::degrees(std::atan2(d.y, d.x)), glm::degrees(std::asin(std::clamp(-d.z, -1.0, 1.0)))});
    };
    r["open"] = lexChrome.open;
    r["sat"] = L.sat;
    r["ready"] = lobeExplorerReady();
    r["colour"] = L.colourMode == 2 ? "shadow" : L.colourMode == 1 ? "mag" : "lobe";
    r["sun"] = L.useSun;
    r["earth"] = L.useEarth;
    r["occ"] = {{"on", L.scene.useOcc},
                {"step_deg", L.shown ? L.shown->grid.occStepDeg : 0},
                {"posed_vs_exact_max", L.occCheck}};
    r["trail_points"] = (int)L.trail.size();
    r["scale"] = {L.shownMagBright, L.shownMagFaint};
    r["pinned_lobe"] = L.pinLobe + 1;
    if (L.shown)
    {
        r["map"] = {{"lon", L.shown->grid.nLon}, {"lat", L.shown->grid.nLat}, {"lobes", L.shown->grid.nLobes},
                    {"compute_ms", L.shown->grid.computeMs}};
        float mx = 0.0f;
        for (float v : L.shown->grid.total)
            mx = std::max(mx, v);
        r["map"]["brightest_mag1000"] = satLobeMapMag1000(mx);
    }
    if (L.scene.ok)
    {
        r["sun_body"] = lonLat(L.scene.sunBody);
        r["you_body"] = lonLat(L.scene.obsBody);
        r["nadir_body"] = lonLat(L.scene.nadirBody);
        r["lit_factor"] = L.scene.litFactor;
        r["earthshine_E"] = L.scene.earth.E;
        const double ym = satLobeMapMag1000(L.youI);
        r["you"] = {{"mag1000", std::isfinite(ym) ? ym : 99.0},
                    {"sun_share", L.youI > 0.0 ? L.youSun / L.youI : 0.0},
                    {"earth_share", L.youI > 0.0 ? L.youEarth / L.youI : 0.0}};
        // Parity: the map's evaluation at You (Sun + earthshine) vs evalSatPhotometry's magnitude.
        r["parity"] = {{"map_mag1000", std::isfinite(L.parityMag) ? L.parityMag : 99.0},
                       {"eval_mag1000", std::isfinite(L.parityRef) ? L.parityRef : 99.0},
                       {"diff", (std::isfinite(L.parityMag) && std::isfinite(L.parityRef)) ? L.parityMag - L.parityRef
                                : (std::isfinite(L.parityMag) == std::isfinite(L.parityRef) ? 0.0 : 99.0)}};
        const SatelliteType &type = satTypes[satOrbits[L.sat].typeIdx];
        nlohmann::json lobes = nlohmann::json::array();
        for (int li = 0; li < L.scene.nLobes; ++li)
        {
            const GpuSatLobe &lb = L.scene.lobes[(size_t)li];
            lobes.push_back({{"lobe", li + 1},
                             {"label", lex_->label(type, satOrbits[L.sat].typeIdx, li)},
                             {"group", lb.group},
                             {"normal_body", {L.scene.nBody[(size_t)li].x, L.scene.nBody[(size_t)li].y, L.scene.nBody[(size_t)li].z}},
                             {"area", lb.area},
                             {"you_share", li < (int)L.youShare.size() ? L.youShare[(size_t)li] : 0.0}});
        }
        r["lobes"] = lobes;
        if (L.mapHover)
        {
            const glm::dvec3 d = satLobeMapDir(L.mapUV.x, L.mapUV.y);
            const double pm = satLobeMapMag1000(L.ptrI);
            nlohmann::json sh = nlohmann::json::array();
            for (double v : L.ptrShare)
                sh.push_back(v);
            r["pointer"] = {{"lonlat", lonLat(d)}, {"mag1000", std::isfinite(pm) ? pm : 99.0}, {"shares", sh}};
        }
    }
    r["message"] = std::string("lobex sat=") + std::to_string(L.sat) + (lobeExplorerReady() ? " ready" : " not ready");
    return 1;
}
