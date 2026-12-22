// SatelliteSimPhotoScene.cpp — photo mode's EXTENDED scene as linear radiance (workstream S, phase 2; 2026-12-12).
// docs/subsystems/photo-mode.md "The extended scene".
//
// The air, twilight, clouds, terrain, sea, city lights, aurora, airglow, the sky's background, the Milky Way and the
// zodiacal light, rendered at a sensor's field (its own boresight, roll and field) into a float32 image in u:
//     1 u = the radiance of a white diffuser under the Sun above the air = E_sun / pi = 1.075 mag/arcsec^2 (V)
//         = 4.0e4 cd/m^2 with the 10.8e4 x 10^(-0.4 B) convention; e-/px/s = u x Instrument::skyElectronsPerPxSec(1.075, b).
//
// How: for its frames the render TAKES THE FRAME. The camera goes to the sensor's boresight and roll with a field of
// view that covers the sensor's field at the window's aspect; the CloudParams gains become a physical set x one
// pre-gain G (photoSceneApplyGains: the half-float cloud targets cannot hold 4e-9 u); the clouds march every pixel;
// the sky TAA, the render scale and the auto exposure are held off; and each frame sat_sky.frag -DSKY_SENSOR draws
// into this file's R32G32B32A32_SFLOAT target with the frame's own descriptor set (same screen-space inputs as the
// eye's sky pass: scene depth, the cloud targets, the clipmap). After the settle frames the target is read back and
// everything is restored. The eye's own picture during those frames is drawn with the sensor's gains: garbage, and
// nobody is meant to look at it (the harness is the only caller so far).
//
// Nothing here touches SatelliteSimPhoto.cpp: the hook-up into `sensor expose` reads photoSceneResample().
#include "../Harness.h"
#include "../Log.h"
#include "../VulkanContext.h"
#include "SatelliteSim.h"
#include "photo/Instrument.h"

#include "stb_image_write.h" // the implementation lives in UIRenderer.cpp

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{
constexpr double kPiS = 3.14159265358979323846;
constexpr double kRadS = kPiS / 180.0;
constexpr VkFormat kSceneFormat = VK_FORMAT_R32G32B32A32_SFLOAT; // never a half-float: a dark sky is 4e-9 u
constexpr float kHalfMax = 65504.0f;

// ── The physical gain set (ratios to the Sun = 1; photo-mode.md has the sources and the measurements) ──
constexpr float kMoonOverSun = 2.5e-6f;      // full Moon / Sun illuminance (0.32 lx / 1.28e5 lx); the eye's moonGain is 0.013
constexpr float kNightSkyOfFullMoon = 0.003f; // moonless sky light on the ground / the full Moon's (~1 mlx / 0.32 lx); eye 0.2
// Aurora: the app's own anchor says a composited luminance of 0.02 at the default gain (0.1) is 19.5 mag/arcsec^2
// (cloud_march.comp kAuroraRefLum / kAuroraRefMag) = 4.27e-8 u.
constexpr float kAuroraEyeGain = 0.1f;
constexpr float kAuroraPhysPerEye = 4.27e-8f / 0.02f;
// City light on the ground: sat_sky.frag kSensorCityU (night map 1.0 = 0.5 cd/m^2) against the eye's 0.12, set in the
// variant. City light under the clouds: the eye's (kCityUpwellStrength x cloud.ambientGain, through a compressive curve
// of the map with its blue base) is OFF in the gain set (ambientGain 0, which also keeps the fog / dust from the city);
// the march takes the sensor's linear model instead (cloud_v2_march.comp "CITY LIGHT FROM BELOW", cv2_far_lit.glsl)
// from sensorSkyTint[1].w = kSensorCityU x G, so the clouds keep their 3D shading, thin edges and the air in front
// (issue_20261215_202659: a flat share added after the composite drew hard, unextinguished white bands at the horizon).
constexpr float kSensorCityU = 1.25e-5f; // (== sat_sky.frag kSensorCityU)
// Airglow: the eye's gain 0.77 renders this luminance (u) at the zenith of a moonless dark site (measured with
// `sensorscene render gains=eye`, 2026-12-12; photo-mode.md). The sensor renders it at half the natural zenith sky on request.
constexpr float kAirglowEyeGain = 0.77f;
constexpr float kAirglowEyeZenithU = 1.81e-4f; // Mauna Kea, 2026-12-09 10:30 UTC: 2.65e-4 u with the airglow, 0.84e-4 without
constexpr float kNaturalSkyU = 4.2658e-9f; // 22.0 mag/arcsec^2 in u
// The last frames of a render march the air in fine steps (flag 32, sat_sky.frag SKY_SENSOR; ~2.5 x the frame's cost):
// the read-back takes the last frame drawn, so two cover it with a frame of slack.
constexpr int kPhotoSceneFineFrames = 2;

double lumOf(const float *p) { return 0.2126 * p[0] + 0.7152 * p[1] + 0.0722 * p[2]; }
double magOfU(double u) { return u > 0.0 ? 1.075 - 2.5 * std::log10(u) : 99.0; }
std::string lowerS(std::string s)
{
    for (char &ch : s) ch = (char)std::tolower((unsigned char)ch);
    return s;
}
double nowMs()
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
} // namespace

struct SatelliteSim::PhotoSceneState
{
    // GPU
    VkRenderPass rp = VK_NULL_HANDLE;
    VkFramebuffer fb = VK_NULL_HANDLE;
    VkImage img = VK_NULL_HANDLE;
    VmaAllocation mem = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkExtent2D extent{0, 0};
    bool builtClip = false;
    bool formatOk = false, formatChecked = false;

    // The run
    bool active = false;
    PhotoSceneRequest rq;
    float G = 1.0f;
    int gK = 0;            // G = 10^(gK / 4)
    int framesDone = 0;
    double tFirst = 0.0, tLast = 0.0;
    // What the run took from the eye
    float savAz = 0, savEl = 0, savFov = 0, savScale = 1, savFullRate = 0, savSparse = 0;
    double savRoll = 0;
    bool savPaused = false, savTaa = false, savLevel = false;
    int savExpMode = 0, savTrack = 0;

    // The last render (CPU copy)
    bool have = false;
    uint32_t W = 0, H = 0;
    std::vector<float> px; // W x H x 4, row 0 at the top
    glm::mat4 skyView{1.0f};
    float fovYRad = 1.0f, aspect = 1.0f;
    float lastG = 1.0f;
    uint32_t lastFlags = 0;
    PhotoSceneRequest lastRq;
    int lastFrames = 0;
    double msPerFrame = 0.0, readMs = 0.0;
    float sunElDeg = 0.0f;

    std::vector<photo::Instrument> instruments;
    bool instLoaded = false;

    bool ensureGpu(VulkanContext &ctx, bool clip, VkPipelineLayout layout, std::string &err);
    // Photo mode closed (photoWindowTick): the target goes, the pipeline stays (its first build takes seconds).
    void releaseImage(VkDevice device)
    {
        if (fb) vkDestroyFramebuffer(device, fb, nullptr);
        if (view) vkDestroyImageView(device, view, nullptr);
        if (img) vkDestroyImage(device, img, nullptr);
        if (mem) vmaFreeMem(device, mem, nullptr);
        fb = VK_NULL_HANDLE;
        view = VK_NULL_HANDLE;
        img = VK_NULL_HANDLE;
        mem = VK_NULL_HANDLE;
    }
    void destroyGpu(VkDevice device)
    {
        if (pipe) vkDestroyPipeline(device, pipe, nullptr);
        if (fb) vkDestroyFramebuffer(device, fb, nullptr);
        if (view) vkDestroyImageView(device, view, nullptr);
        if (img) vkDestroyImage(device, img, nullptr);
        if (mem) vmaFreeMem(device, mem, nullptr);
        if (rp) vkDestroyRenderPass(device, rp, nullptr);
        pipe = VK_NULL_HANDLE;
        fb = VK_NULL_HANDLE;
        view = VK_NULL_HANDLE;
        img = VK_NULL_HANDLE;
        mem = VK_NULL_HANDLE;
        rp = VK_NULL_HANDLE;
        extent = {0, 0};
    }

    // Image px (centre of pixel i = i + 0.5) of an ENU direction in the last render; false behind the camera.
    bool project(const glm::dvec3 &enu, double &x, double &y) const
    {
        const glm::vec3 c = glm::mat3(skyView) * glm::vec3(enu);
        if (c.z >= -1e-6f) return false;
        const double th = std::tan(0.5 * (double)fovYRad);
        const double nx = ((double)c.x / -(double)c.z) / (th * (double)aspect), ny = -((double)c.y / -(double)c.z) / th;
        x = (nx * 0.5 + 0.5) * W;
        y = (ny * 0.5 + 0.5) * H;
        return true;
    }
    // Bilinear sample at image px; false outside.
    bool sample(double x, double y, float out[4]) const
    {
        const double fx = x - 0.5, fy = y - 0.5;
        if (fx < -0.5 || fy < -0.5 || fx > W - 0.5 || fy > H - 0.5) return false;
        const int x0 = std::clamp((int)std::floor(fx), 0, (int)W - 1), y0 = std::clamp((int)std::floor(fy), 0, (int)H - 1);
        const int x1 = std::min(x0 + 1, (int)W - 1), y1 = std::min(y0 + 1, (int)H - 1);
        const float tx = (float)std::clamp(fx - x0, 0.0, 1.0), ty = (float)std::clamp(fy - y0, 0.0, 1.0);
        const float *a = &px[((size_t)y0 * W + x0) * 4], *b = &px[((size_t)y0 * W + x1) * 4];
        const float *c = &px[((size_t)y1 * W + x0) * 4], *d = &px[((size_t)y1 * W + x1) * 4];
        for (int k = 0; k < 3; ++k)
            out[k] = (a[k] * (1 - tx) + b[k] * tx) * (1 - ty) + (c[k] * (1 - tx) + d[k] * tx) * ty;
        // (alpha is a distance or a transmittance code: the nearest texel's, never a blend of the two)
        out[3] = (tx < 0.5f ? (ty < 0.5f ? a : c) : (ty < 0.5f ? b : d))[3];
        return true;
    }
};

bool SatelliteSim::photoSceneBusy() const
{
    return photoScene_ && photoScene_->active;
}

// ── GPU objects: the float32 target at the sky pass's own size, and sat_sky.frag -DSKY_SENSOR on it ─────────────────
bool SatelliteSim::PhotoSceneState::ensureGpu(VulkanContext &ctx, bool clip, VkPipelineLayout layout, std::string &err)
{
    PhotoSceneState &S = *this;
    if (!S.formatChecked)
    {
        VkFormatProperties fp{};
        vkGetPhysicalDeviceFormatProperties(ctx.physicalDevice, kSceneFormat, &fp);
        S.formatOk = (fp.optimalTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT) != 0;
        S.formatChecked = true;
    }
    if (!S.formatOk)
    {
        err = "this device cannot render to R32G32B32A32_SFLOAT";
        return false;
    }
    const VkExtent2D e = ctx.swapExtent;
    // The target, its view and framebuffer (also alone: releaseImage keeps the pipeline and render pass).
    auto makeImage = [&]() -> bool
    {
        ctx.createImage(e.width, e.height, kSceneFormat, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                        S.img, S.mem);
        ctx.setAllocationPriority(S.mem, 0.25f); // (SatelliteSimPhoto.h kPhotoVramPriority)
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = S.img;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = kSceneFormat;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCreateImageView(ctx.device, &vci, nullptr, &S.view);
        VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        fci.renderPass = S.rp;
        fci.attachmentCount = 1;
        fci.pAttachments = &S.view;
        fci.width = e.width;
        fci.height = e.height;
        fci.layers = 1;
        if (vkCreateFramebuffer(ctx.device, &fci, nullptr, &S.fb) != VK_SUCCESS)
        {
            err = "framebuffer creation failed";
            return false;
        }
        return true;
    };
    if (S.pipe && S.extent.width == e.width && S.extent.height == e.height && S.builtClip == clip)
    {
        if (S.img) return true;
        if (makeImage()) return true; // (after releaseImage)
        S.destroyGpu(ctx.device);
        return false;
    }
    ctx.drainFrames();
    S.destroyGpu(ctx.device);
    S.extent = e;
    S.builtClip = clip;

    VkAttachmentDescription color{};
    color.format = kSceneFormat;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color.finalLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &colorRef;
    VkRenderPassCreateInfo rpci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    rpci.attachmentCount = 1;
    rpci.pAttachments = &color;
    rpci.subpassCount = 1;
    rpci.pSubpasses = &sub;
    if (vkCreateRenderPass(ctx.device, &rpci, nullptr, &S.rp) != VK_SUCCESS)
    {
        err = "render pass creation failed";
        return false;
    }
    if (!makeImage())
    {
        S.destroyGpu(ctx.device);
        return false;
    }

    // The pipeline: createSkyBgPipeline's state on this render pass, no depth attachment (the shader's gl_FragDepth
    // goes nowhere), the sensor variant of the fragment shader.
    VkShaderModule vert = ctx.loadShader("shaders/sat_sky.vert.spv");
    VkShaderModule frag = ctx.loadShader(clip ? "shaders/sat_sky_sensor_clip.frag.spv" : "shaders/sat_sky_sensor.frag.spv");
    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1;
    vps.scissorCount = 1;
    VkDynamicState dynStates[2] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynCi{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynCi.dynamicStateCount = 2;
    dynCi.pDynamicStates = dynStates;
    VkPipelineRasterizationStateCreateInfo rast{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rast.polygonMode = VK_POLYGON_MODE_FILL;
    rast.cullMode = VK_CULL_MODE_NONE;
    rast.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rast.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState cba{};
    cba.blendEnable = VK_FALSE;
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;
    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = 2;
    ci.pStages = stages;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vps;
    ci.pDynamicState = &dynCi;
    ci.pRasterizationState = &rast;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &ds;
    ci.pColorBlendState = &cb;
    ci.layout = layout;
    ci.renderPass = S.rp;
    ci.subpass = 0;
    const double t0 = nowMs();
    const VkResult res = vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &S.pipe);
    vkDestroyShaderModule(ctx.device, vert, nullptr);
    vkDestroyShaderModule(ctx.device, frag, nullptr);
    if (res != VK_SUCCESS)
    {
        err = "pipeline creation failed";
        S.destroyGpu(ctx.device);
        return false;
    }
    char b[160];
    snprintf(b, sizeof(b), "photo scene: SKY_SENSOR pipeline (%s) %ux%u built in %.0f ms", clip ? "clipmap" : "procedural",
             e.width, e.height, nowMs() - t0);
    Log::line(b);
    return true;
}

bool SatelliteSim::photoSceneBegin(const PhotoSceneRequest &rq, std::string *err)
{
    auto fail = [&](const std::string &m) {
        if (err) *err = m;
        return false;
    };
    if (!ctx_) return fail("no Vulkan context");
    if (!photoScene_) photoScene_ = std::make_shared<PhotoSceneState>();
    PhotoSceneState &S = *photoScene_;
    if (S.active) return fail("a scene render is running");
    if (photoState != 0 || cineActive()) return fail("an HQ photo or a cinematic export owns the frame");
    if (debugDisableMask & (262144u | 524288u)) return fail("the Potato / Planetarium sky tiers have no sensor variant");
    if (fullSkyDeferred || skyBgPipeLayout == VK_NULL_HANDLE) return fail("the full sky pipelines are not built yet");
    std::string e;
    if (!S.ensureGpu(*ctx_, terrainClipActive(), skyBgPipeLayout, e)) return fail(e);

    S.rq = rq;
    S.rq.settleFrames = std::clamp(rq.settleFrames, 1, 600);
    // G: the pre-gain every term of the render carries into the half-float cloud targets (the night gain set x G; the
    // Sun's light x G through the Sun / sky table, photoSceneLutGain, and the air's in-scatter in the variant). Auto: a
    // decade per 2 degrees of Sun depression past 2 degrees, 1e6 from Sun -14 down (moonless ground 4e-3, moonlit cloud
    // ~1, limit 6.5e-2 u). The twilight it lifts is 1e-6 to 1e-8 u (Sun -10 to -16 at the zenith), subnormal in a half
    // float at G = 1 (steps of 6e-8: green / magenta contours across the sky, issue 20261212_174412); the Sun lights no
    // cloud below 15 km past -4 degrees, so the brightest Sun-lit value stays far under the half float's 65,504.
    const float sunEl = glm::degrees(std::asin(std::clamp(sunDirENU.w, -1.0f, 1.0f)));
    float G = rq.preGain > 0.0f ? rq.preGain
                                : (float)std::pow(10.0, std::clamp(0.5 * (-(double)sunEl - 2.0), 0.0, 6.0));
    if (rq.flags & kPhotoSceneEyeGains) G = 1.0f;
    S.gK = std::clamp((int)std::lround(4.0 * std::log10((double)std::max(G, 1.0f))), 0, 63); // (the shader's packing)
    S.G = (float)std::pow(10.0, 0.25 * S.gK);
    S.sunElDeg = sunEl;

    // Take the frame (as requestPhoto does for an HQ photo).
    S.savAz = camera.azDeg;
    S.savEl = camera.elDeg;
    S.savFov = camera.fovYDeg;
    S.savRoll = camRollDeg();
    S.savPaused = timePaused;
    S.savTaa = skyTaaEnabled;
    S.savScale = renderScale;
    S.savFullRate = cv2FullRateAboveKm;
    S.savSparse = cv2SparseWhenStill;
    S.savExpMode = harnessExposureMode;
    S.savTrack = harnessTrack_;
    timePaused = true;           // one instant: the clouds' history converges on it
    skyTaaEnabled = false;       // the plain sky path: this pass's screen-space inputs are the swap extent's
    renderScale = 1.0f;
    refreshRenderScaleNow();
    cv2FullRateAboveKm = 0.0f;   // every half-res cloud pixel marched every frame
    cv2SparseWhenStill = 0.0f;   // (and no tile cull on the eye's exposure, cloud_v2_tiles.comp)
    harnessExposureMode = 1;     // the auto exposure meters the displayed frame: held
    harnessTrack_ = 0;
    stopTrack();
    // The ground camera levels itself (camLevelTick): left on, a rolled render loses its roll over the settle frames.
    S.savLevel = camLevelEnabled;
    camLevelEnabled = false;
    aimCameraAzEl((float)rq.azDeg, (float)std::clamp(rq.altDeg, -90.0, 90.0));
    camSetRoll(-rq.rollDeg);     // the image's up anticlockwise = the camera banked left
    {
        // The vertical field of view that covers fieldW x fieldH at the window's aspect (gnomonic both).
        const double A = (double)ctx_->swapExtent.width / (double)std::max(ctx_->swapExtent.height, 1u);
        const double fh = std::clamp(rq.fieldHDeg, 1e-4, 170.0), fw = std::clamp(rq.fieldWDeg, 1e-4, 170.0);
        const double fy = std::max(fh, 2.0 * std::atan(std::tan(0.5 * fw * kRadS) / A) / kRadS);
        camera.fovYDeg = (float)std::clamp(fy, 1e-4, (double)SkyCamera::kMaxFovDeg); // (below kMinFovDeg on purpose)
    }
    // The clouds' temporal history holds radiance at the eye's gains (and, after a sensor frame, at G's): restart it.
    // Left alone it decays as a running mean, and a G = 1 render after a G = 1e6 one read 3.8e-5 u at a dark zenith.
    cv2HistoryValid = false;
    S.framesDone = 0;
    S.tFirst = S.tLast = 0.0;
    S.active = true;
    return true;
}

// The sensor's gain set, written over the eye's in this frame's CloudParams (every cloud / sky shader reads this UBO).
void SatelliteSim::photoSceneApplyGains(GpuCloudParams &cp)
{
    if (!photoScene_ || !photoScene_->active) return;
    const PhotoSceneState &S = *photoScene_;
    cp.whiteBalance = 0.0f;
    cp.taaJitter.x = cp.taaJitter.y = cp.taaJitter.z = 0.0f; // no jitter, no orbit grade (w: the Sun's radius, kept)
    photoSceneSkyTint(cp.sensorSkyTint); // the background's colour per term in the instrument's bands
    if (S.rq.flags & kPhotoSceneEyeGains) return;
    // The march's marker for the physical gain set (cloud_v2_march.comp: the fog and dust take no sky light by night,
    // the sensor's background holds it). 0 in the eye's frames (the CloudParams fill starts from zero).
    cp.sensorSkyTint[0].w = 2.0f;
    const float G = S.G;
    cp.cityGlowTint.w = photoSceneLutGain(); // the Sun's light x G too, and into u (the Sun / sky table, photoSceneLutGain)
    // The terrain's sky light at its physical level (sat_sky.frag: 0.4 x this x the table's cosine mean / 3.2 = the
    // hemisphere's irradiance at 8, the default of "Terrain sky light", a look slider for the eye).
    cp.terrainErosion.w = 8.0f;
    cp.moonGain = kMoonOverSun * G;
    cp.terrainErosion.z = kNightSkyOfFullMoon;
    // Off unless asked for (kPhotoSceneAirglow): then at HALF the natural zenith sky, and the variant's background
    // gives that half up. One site's calibration: the airglow's own patchiness and latitude terms move it.
    cp.airglowGain = (S.rq.flags & kPhotoSceneAirglow) ? kAirglowEyeGain * (0.5f * kNaturalSkyU / kAirglowEyeZenithU) * G : 0.0f;
    // The aurora's eye dims (cloud_march.comp auroraMarchCS): the Moon's (1 - 0.85 moonBright) is a frame constant,
    // divided out here; darkSkyVis is 1 under a natural sky and its twilight share is off below, so only the skyglow's
    // part of it is left (a faint arc over a city is still dimmed: open).
    {
        const float tm = glm::clamp(moonDirENU.z / 0.5f, 0.0f, 1.0f);
        const float moonDim = 1.0f - tm * tm * moonDirENU.w * 0.85f;
        cp.auroraGain = kAuroraEyeGain * kAuroraPhysPerEye * G / std::max(moonDim, 0.15f);
    }
    cp.ambientGain = 0.0f; // the eye's city light on clouds, fog, dust and rain (the background holds the skyglow)
    cp.sensorSkyTint[1].w = kSensorCityU * G; // the march's city light on the clouds in u x G (night map 1.0 = kSensorCityU)
    // The twilight ramp of the sky model off (darkSkyTwilightMag -> 1000 mag): twilight is the rendered scatter, and
    // the background the sensor variant adds is the natural sky, the skyglow, the Moon and the beams.
    cp.darkSkyTwilightMag0 = 1000.0f;
    cp.darkSkyTwilightEndDeg = 1.0e9f;
    cp.darkSkyTwilightAniso = 0.0f;
    // The far city lights (SatelliteSimPhotoCity.cpp): when the exposure this render is for draws them as points, the
    // ground hands ALL of its glitter to them past the sprites' start footprint (the eye keeps a share, a display choice:
    // a point's display saturates), out to their reach, with the eye's fade over its height. Else the eye's values stand.
    float a = 0.0f;
    if (photoCityHandOff(a))
    {
        cp.cityParams.y = 1.0f - a;
        cp.cityParams.z = a > 0.0f ? 64.0f * float(1 << (kCitySpriteLevels - 1)) * 250.0f : 0.0f;
        cp.cityParams.w = citySpriteStartFootM;
    }
}

// The Sun / sky table's pre-gain (cloud_v2_sunlut.comp, cloud.cityGlowTint.w): G / 4 while a physical render runs, else 1.
// The table is baked again when it changes (cv2SunLutKey[4]): once as a render starts, once as it ends.
// x 1/4 into u (2026-12-13, issue_20261213_014255), as the air's in-scatter (sat_sky.frag SKY_SENSOR): the table's sky
// radiances (layers 1-3, the ground's sky light) are 4 pi L / E_sun, and what the march makes of its Sun's colour (layer
// 0) with the droplets' phase (mean 1) is too, where u is E_sun / pi. Read as u, the clouds, the fog and dust and the
// ground's sky light were 4 x by day: opaque cloud 60-90 deg from a 35-degree Sun 1.9 u, twice a white sheet facing it.
float SatelliteSim::photoSceneLutGain() const
{
    if (!photoScene_ || !photoScene_->active || (photoScene_->rq.flags & kPhotoSceneEyeGains)) return 1.0f;
    return photoScene_->G * 0.25f;
}

float SatelliteSim::photoSceneBeamGain() const
{
    if (!photoScene_ || !photoScene_->active || (photoScene_->rq.flags & kPhotoSceneEyeGains)) return -1.0f;
    return photoScene_->G * 0.25f;
}

bool SatelliteSim::photoSceneEnsurePipe(VkPipeline &outPipe)
{
    outPipe = VK_NULL_HANDLE;
    if (!ctx_ || fullSkyDeferred || skyBgPipeLayout == VK_NULL_HANDLE) return false;
    if (debugDisableMask & (262144u | 524288u)) return false;
    if (!photoScene_) photoScene_ = std::make_shared<PhotoSceneState>();
    std::string err;
    if (!photoScene_->ensureGpu(*ctx_, terrainClipActive(), skyBgPipeLayout, err)) return false;
    outPipe = photoScene_->pipe;
    return outPipe != VK_NULL_HANDLE;
}

void SatelliteSim::photoSceneReleaseImage()
{
    if (!photoScene_ || photoScene_->active || !ctx_) return;
    ctx_->drainFrames();
    photoScene_->releaseImage(ctx_->device);
}

void SatelliteSim::recordPhotoScene(VkCommandBuffer cmd, VulkanContext &ctx)
{
    if (!photoScene_ || !photoScene_->active) return;
    PhotoSceneState &S = *photoScene_;
    if (!S.pipe || !S.img || S.extent.width != ctx.swapExtent.width || S.extent.height != ctx.swapExtent.height) return;
    if (skyTaaUsedThisFrame || renderScaleNow < 0.999f || S.builtClip != terrainClipActive()) return; // not this frame's inputs yet
    SatDrawPC pc = buildSkyDrawPC(ctx);
    // Flag 32 (the shader's own): the frames that can be read back march the air in fine steps (sat_sky.frag SKY_SENSOR:
    // at the eye's step a twilight sky has contours of constant elevation); the settle frames before them are for the
    // clouds' history and keep the eye's cost.
    const uint32_t fine = (S.framesDone + kPhotoSceneFineFrames >= S.rq.settleFrames) ? 32u : 0u;
    pc.sunDirENU.w = (float)((S.rq.flags & (31u | kPhotoSceneMirrorSky)) | fine) + (float)S.gK / 64.0f; // sat_sky.frag SKY_SENSOR: flags + log10(G) / 16
    VkClearValue clear{};
    VkRenderPassBeginInfo rbi{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    rbi.renderPass = S.rp;
    rbi.framebuffer = S.fb;
    rbi.renderArea = {{0, 0}, S.extent};
    rbi.clearValueCount = 1;
    rbi.pClearValues = &clear;
    vkCmdBeginRenderPass(cmd, &rbi, VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{0.0f, 0.0f, (float)S.extent.width, (float)S.extent.height, 0.0f, 1.0f};
    VkRect2D sc{{0, 0}, S.extent};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, S.pipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyBgPipeLayout, 0, 1, &skyDescSet, 0, nullptr);
    if (tcSupported)
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyBgPipeLayout, 1, 1, &tcSet, 0, nullptr);
    vkCmdPushConstants(cmd, skyBgPipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    vkCmdDraw(cmd, 3, 1, 0, 0);
    // Physical comet comae & dust/ion tails (issue_20261213_231603): additive RGB in physical u (alpha untouched).
    if ((S.rq.flags & kPhotoSceneEyeGains) == 0u && (S.rq.flags & kPhotoSceneNoBackground) == 0u)
        cometsRecordPhotoDraw(cmd, ctx, S.rp, S.extent.width, S.extent.height, glm::vec3(1, 0, 0), glm::vec3(0, 1, 0),
                              glm::vec3(0, 0, -1), 1.0f, 1.0f, false, true);
    vkCmdEndRenderPass(cmd);
    S.skyView = pc.skyView;
    S.fovYRad = pc.fovYRad;
    S.aspect = pc.aspect;
    const double t = nowMs();
    if (S.framesDone == 0) S.tFirst = t;
    S.tLast = t;
    ++S.framesDone;
}

bool SatelliteSim::photoSceneFinish(std::string *err)
{
    if (!photoScene_ || !photoScene_->active)
    {
        if (err) *err = "no scene render is running";
        return false;
    }
    PhotoSceneState &S = *photoScene_;
    bool ok = S.framesDone > 0 && S.img != VK_NULL_HANDLE && ctx_;
    if (ok)
    {
        VulkanContext &ctx = *ctx_;
        const double t0 = nowMs();
        ctx.drainFrames();
        const uint32_t W = S.extent.width, H = S.extent.height;
        const VkDeviceSize bytes = (VkDeviceSize)W * H * 16;
        VkBuffer buf = VK_NULL_HANDLE;
        VmaAllocation bmem = VK_NULL_HANDLE;
        ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VulkanContext::kHostReadProps, buf, bmem);
        void *p = nullptr;
        if (vmaMapMem(ctx.device, bmem, 0, bytes, 0, &p) == VK_SUCCESS)
        {
            auto cmd = ctx.beginOneTimeCommands();
            VkBufferImageCopy region{};
            region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
            region.imageExtent = {W, H, 1};
            vkCmdCopyImageToBuffer(cmd, S.img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &region);
            ctx.endOneTimeCommands(cmd);
            vmaInvalidateMem(ctx.device, bmem);
            S.px.resize((size_t)W * H * 4);
            std::memcpy(S.px.data(), p, (size_t)bytes);
            vmaUnmapMem(ctx.device, bmem);
            S.W = W;
            S.H = H;
            S.have = true;
            S.lastG = S.G;
            S.lastFlags = S.rq.flags;
            S.lastRq = S.rq;
            S.lastFrames = S.framesDone;
            S.msPerFrame = S.framesDone > 1 ? (S.tLast - S.tFirst) / (double)(S.framesDone - 1) : 0.0;
        }
        else
            ok = false;
        vkDestroyBuffer(ctx.device, buf, nullptr);
        vmaFreeMem(ctx.device, bmem, nullptr);
        S.readMs = nowMs() - t0;
    }
    if (!ok && err) *err = S.framesDone > 0 ? "could not read the target back" : "no frame was rendered";
    // Give the frame back (not active first: refreshRenderScaleNow ignores the orbit cap while a render runs).
    S.active = false;
    timePaused = S.savPaused;
    skyTaaEnabled = S.savTaa;
    renderScale = S.savScale;
    refreshRenderScaleNow();
    cv2FullRateAboveKm = S.savFullRate;
    cv2SparseWhenStill = S.savSparse;
    harnessExposureMode = S.savExpMode;
    harnessTrack_ = S.savTrack;
    aimCameraAzEl(S.savAz, S.savEl);
    camSetRoll(S.savRoll);
    camLevelEnabled = S.savLevel;
    camera.fovYDeg = S.savFov;
    cv2HistoryValid = false; // (the eye's clouds restart from its own gains)
    return ok;
}

bool SatelliteSim::photoSceneResample(int outW, int outH, double fieldWDeg, double fieldHDeg, std::vector<float> &rgba) const
{
    if (!photoScene_ || !photoScene_->have || outW <= 0 || outH <= 0) return false;
    const PhotoSceneState &S = *photoScene_;
    rgba.assign((size_t)outW * outH * 4, 0.0f);
    // Both images are gnomonic about the same boresight with the same roll: a scale and a crop.
    const double tw = std::tan(0.5 * fieldWDeg * kRadS), th = std::tan(0.5 * fieldHDeg * kRadS);
    const double rth = std::tan(0.5 * (double)S.fovYRad), rtw = rth * (double)S.aspect;
    for (int j = 0; j < outH; ++j)
        for (int i = 0; i < outW; ++i)
        {
            const double xi = ((i + 0.5) / outW * 2.0 - 1.0) * tw, eta = ((j + 0.5) / outH * 2.0 - 1.0) * th; // eta down
            S.sample((xi / rtw * 0.5 + 0.5) * S.W, (eta / rth * 0.5 + 0.5) * S.H, &rgba[((size_t)j * outW + i) * 4]);
        }
    return true;
}

bool SatelliteSim::photoSceneImage(PhotoSceneImage &out) const
{
    if (!photoScene_ || !photoScene_->have) return false;
    const PhotoSceneState &S = *photoScene_;
    out.width = S.W;
    out.height = S.H;
    out.rgba = S.px;
    out.skyView = S.skyView;
    out.fovYRad = S.fovYRad;
    out.aspect = S.aspect;
    out.preGain = S.lastG;
    out.flags = S.lastFlags;
    out.frames = S.lastFrames;
    out.msPerFrame = S.msPerFrame;
    out.readMs = S.readMs;
    return true;
}

int SatelliteSim::photoSceneFramesDone() const
{
    return photoScene_ && photoScene_->active ? photoScene_->framesDone : 0;
}


void SatelliteSim::destroyPhotoScene(VkDevice device)
{
    if (photoScene_) photoScene_->destroyGpu(device);
    photoScene_.reset();
}

// ── Harness: `sensorscene ...` (docs/HARNESS.md) ────────────────────────────────────────────────────────────────────
harness::Status SatelliteSim::harnessSensorScene(harness::Active &a)
{
    using harness::Status;
    const harness::Command &c = a.cmd;
    nlohmann::json &r = a.result;
    auto fail = [&](const std::string &m) {
        a.error = m;
        return Status::Error;
    };
    if (!ctx_) return fail("sensorscene: no Vulkan context");
    if (!photoScene_) photoScene_ = std::make_shared<PhotoSceneState>();
    PhotoSceneState &S = *photoScene_;
    if (!S.instLoaded)
    {
        S.instLoaded = true;
        std::string e;
        if (!photo::loadInstruments((std::filesystem::path(exeDir_) / "instruments.json").string(), S.instruments, e))
            S.instruments.assign(1, photo::defaultInstrument());
    }
    auto instOf = [&](const std::string &id) -> const photo::Instrument * {
        for (const photo::Instrument &I : S.instruments)
            if (I.id == id) return &I;
        return nullptr;
    };
    const std::string sub = c.pos.empty() ? std::string("state") : lowerS(c.pos[0]);
    auto describe = [&](nlohmann::json &j) {
        j["have"] = S.have;
        j["active"] = S.active;
        if (!S.have) return;
        j["width"] = S.W;
        j["height"] = S.H;
        j["fov_y_deg"] = glm::degrees(S.fovYRad);
        j["fov_x_deg"] = 2.0 * std::atan(std::tan(0.5 * (double)S.fovYRad) * (double)S.aspect) / kRadS;
        j["arcsec_per_px"] = 2.0 * std::tan(0.5 * (double)S.fovYRad) / S.H * 206264.806;
        j["boresight"] = {{"az_deg", S.lastRq.azDeg}, {"alt_deg", S.lastRq.altDeg}, {"roll_deg", S.lastRq.rollDeg}};
        j["field_deg"] = {S.lastRq.fieldWDeg, S.lastRq.fieldHDeg};
        j["pre_gain"] = S.lastG;
        j["gains"] = (S.lastFlags & kPhotoSceneEyeGains) ? "eye" : "physical";
        j["flags"] = S.lastFlags;
        j["frames"] = S.lastFrames;
        j["ms_per_frame"] = S.msPerFrame;
        j["read_ms"] = S.readMs;
        j["sun_el_deg"] = S.sunElDeg;
        j["unit"] = "u: 1 u = E_sun/pi = 1.075 mag/arcsec^2 (V) = 4.01e4 cd/m^2";
    };
    // The mean over a disc of radius rad px about (x, y): rgb in u, the luminance, the alpha code of the centre.
    auto measure = [&](double x, double y, double rad, nlohmann::json &j) -> bool {
        float ctr[4];
        if (!S.sample(x, y, ctr)) return false;
        double sum[3] = {0, 0, 0}, mn = 1e300, mx = -1e300;
        size_t n = 0, bad = 0;
        const int R = (int)std::ceil(std::max(rad, 0.0));
        for (int dy = -R; dy <= R; ++dy)
            for (int dx = -R; dx <= R; ++dx)
            {
                if ((double)dx * dx + (double)dy * dy > rad * rad + 1e-9) continue;
                const int xi = (int)std::floor(x) + dx, yi = (int)std::floor(y) + dy;
                if (xi < 0 || yi < 0 || xi >= (int)S.W || yi >= (int)S.H) continue;
                const float *p = &S.px[((size_t)yi * S.W + xi) * 4];
                if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
                {
                    ++bad;
                    continue;
                }
                for (int k = 0; k < 3; ++k) sum[k] += p[k];
                const double l = lumOf(p);
                mn = std::min(mn, l);
                mx = std::max(mx, l);
                ++n;
            }
        if (!n) return false;
        const float m[3] = {(float)(sum[0] / n), (float)(sum[1] / n), (float)(sum[2] / n)};
        const double l = lumOf(m);
        j["x"] = x;
        j["y"] = y;
        j["n_px"] = n;
        if (bad) j["non_finite_px"] = bad;
        j["rgb_u"] = {m[0], m[1], m[2]};
        j["lum_u"] = l;
        j["lum_min_u"] = mn;
        j["lum_max_u"] = mx;
        j["mag_arcsec2"] = magOfU(l);
        j["cd_m2"] = l * 4.012e4;
        j["times_g"] = l * (double)S.lastG; // what the half-float cloud targets had to hold, were it cloud light
        if (ctr[3] > 0.0f)
            j["surface_m"] = ctr[3];
        else
            j["cloud_transmittance"] = -ctr[3];
        return true;
    };

    if (sub == "state")
    {
        describe(r);
        nlohmann::json ids = nlohmann::json::array();
        for (const photo::Instrument &I : S.instruments) ids.push_back(I.id);
        r["instruments"] = ids;
        return Status::Done;
    }
    if (sub == "render")
    {
        if (a.frame == 0)
        {
            PhotoSceneRequest rq;
            rq.azDeg = c.num("az", camera.azDeg);
            rq.altDeg = c.num("alt", c.num("el", camera.elDeg));
            rq.rollDeg = c.num("roll", 0.0);
            if (c.has("id"))
            {
                const photo::Instrument *I = instOf(c.str("id"));
                if (!I) return fail("sensorscene render: unknown instrument '" + c.str("id") + "' (sensor list)");
                rq.fieldWDeg = I->fieldDeg(I->widthPx);
                rq.fieldHDeg = I->fieldDeg(I->heightPx);
            }
            rq.fieldWDeg = c.num("fw", rq.fieldWDeg);
            rq.fieldHDeg = c.num("fh", rq.fieldHDeg);
            const std::string g = lowerS(c.str("g", "auto"));
            rq.preGain = g == "auto" ? 0.0f : (float)c.num("g", 0.0);
            const std::string gains = lowerS(c.str("gains", "physical"));
            if (gains != "physical" && gains != "eye") return fail("sensorscene render: gains=physical|eye");
            if (gains == "eye") rq.flags |= kPhotoSceneEyeGains;
            if (!c.flag("bg", true)) rq.flags |= kPhotoSceneNoBackground;
            rq.flags |= c.flag("mw", true) ? kPhotoSceneMirrorSky : kPhotoSceneNoMilkyWay;
            if (!c.flag("zod", true)) rq.flags |= kPhotoSceneNoZodiacal;
            if (c.flag("airglow", false)) rq.flags |= kPhotoSceneAirglow;
            rq.settleFrames = (int)c.num("frames", 48);
            std::string e;
            if (!photoSceneBegin(rq, &e)) return fail("sensorscene render: " + e);
            return Status::Pending;
        }
        if (!S.active) return fail("sensorscene render: the render was stopped");
        if (S.framesDone < S.rq.settleFrames)
        {
            a.scratch["progress"] = "frame " + std::to_string(S.framesDone) + "/" + std::to_string(S.rq.settleFrames);
            // (a frame that could not draw yet — the sky TAA's last frame, a render-scale rebuild — is not counted)
            if (a.frame > S.rq.settleFrames + 240)
            {
                photoSceneFinish();
                return fail("sensorscene render: the sensor pass did not draw (sky TAA / render scale still on?)");
            }
            return Status::Pending;
        }
        std::string e;
        if (!photoSceneFinish(&e)) return fail("sensorscene render: " + e);
        describe(r);
        // The centre, the whole frame's range, and what G did to the half-float intermediates.
        nlohmann::json ctr;
        if (measure(0.5 * S.W, 0.5 * S.H, c.num("r", 8.0), ctr)) r["centre"] = ctr;
        double mx = 0.0, mn = 1e300;
        size_t bad = 0, sat = 0;
        for (size_t i = 0; i < (size_t)S.W * S.H; ++i)
        {
            const float *p = &S.px[i * 4];
            if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
            {
                ++bad;
                continue;
            }
            const double l = lumOf(p);
            mx = std::max(mx, l);
            mn = std::min(mn, l);
            if (std::max({p[0], p[1], p[2]}) * S.lastG >= 0.99f * kHalfMax) ++sat;
        }
        r["lum_max_u"] = mx;
        r["lum_min_u"] = mn;
        r["non_finite_px"] = bad;
        r["half_float_ceiling_px"] = sat; // pixels at or past 65504 / G: a cloud-target term there has clipped
        char b[200];
        snprintf(b, sizeof(b), "%ux%u fov %.3f x %.3f deg, G %.3g, centre %.3e u = %.2f mag/arcsec^2, %.1f ms/frame", S.W, S.H,
                 r["fov_x_deg"].get<double>(), r["fov_y_deg"].get<double>(), (double)S.lastG,
                 ctr.is_object() ? ctr["lum_u"].get<double>() : 0.0, ctr.is_object() ? ctr["mag_arcsec2"].get<double>() : 99.0,
                 S.msPerFrame);
        r["message"] = b;
        return Status::Done;
    }
    if (S.active) return fail("sensorscene: a render is running");
    if (sub == "off")
    {
        ctx_->drainFrames();
        S.destroyGpu(ctx_->device);
        S.px.clear();
        S.px.shrink_to_fit();
        S.have = false;
        return Status::Done;
    }
    if (!S.have) return fail("sensorscene " + sub + ": no render yet (sensorscene render)");
    if (sub == "probe")
    {
        double x = c.num("x", 0.5 * S.W), y = c.num("y", 0.5 * S.H);
        if (c.has("az") || c.has("alt"))
        {
            const double az = c.num("az", S.lastRq.azDeg) * kRadS, alt = c.num("alt", S.lastRq.altDeg) * kRadS;
            if (!S.project(glm::dvec3(std::sin(az) * std::cos(alt), std::cos(az) * std::cos(alt), std::sin(alt)), x, y))
                return fail("sensorscene probe: that direction is behind the sensor");
            r["az_deg"] = az / kRadS;
            r["alt_deg"] = alt / kRadS;
        }
        if (!measure(x, y, c.num("r", 4.0), r)) return fail("sensorscene probe: outside the render");
        r["pre_gain"] = S.lastG;
        r["gains"] = (S.lastFlags & kPhotoSceneEyeGains) ? "eye" : "physical";
        if (c.has("id"))
        {
            // The conversion the exposure takes: e-/px/s per band = u x skyElectronsPerPxSec(1.075). Three bands read
            // R, G, B; one band reads the luminance.
            const photo::Instrument *I = instOf(c.str("id"));
            if (!I) return fail("sensorscene probe: unknown instrument '" + c.str("id") + "'");
            nlohmann::json e = nlohmann::json::array();
            const size_t nb = I->bands.size();
            for (size_t b = 0; b < nb; ++b)
            {
                const double u = nb >= 3 ? r["rgb_u"][b].get<double>() : r["lum_u"].get<double>();
                e.push_back(u * I->skyElectronsPerPxSec(kPhotoSceneUnitMag, (int)b));
            }
            r["e_per_px_s"] = e;
            r["instrument"] = I->id;
        }
        char b[200];
        snprintf(b, sizeof(b), "(%.1f, %.1f): %.4e u = %.3f mag/arcsec^2 = %.3e cd/m^2", x, y, r["lum_u"].get<double>(),
                 r["mag_arcsec2"].get<double>(), r["cd_m2"].get<double>());
        r["message"] = b;
        return Status::Done;
    }
    const std::string dir = harnessRunner_ ? harnessRunner_->runDir() + "/captures/" : std::string();
    if (sub == "dump")
    {
        // The raw render: height x width x 4 little-endian float32 (rgb in u, a = the surface / cloud code), row 0 at the top.
        const std::string name = c.str("file", "sensorscene");
        std::ofstream f(dir + name + ".f32", std::ios::binary);
        if (!f) return fail("sensorscene dump: cannot write " + dir + name + ".f32");
        f.write((const char *)S.px.data(), (std::streamsize)(S.px.size() * sizeof(float)));
        nlohmann::json side;
        describe(side);
        side["channels"] = 4;
        side["layout"] = "height x width x 4 float32 LE, row 0 top; rgb in u, a = surface distance m (> 0) or -(cloud transmittance)";
        std::ofstream(dir + name + ".scene.json") << side.dump(1);
        r["file"] = "captures/" + name + ".f32";
        r["sidecar"] = "captures/" + name + ".scene.json";
        r["width"] = S.W;
        r["height"] = S.H;
        return Status::Done;
    }
    if (sub == "png")
    {
        // A stretched view: asinh(beta v) / asinh(beta) of v = (u - black) / (white - black), display gamma 2.2.
        // Default levels: black 0, white = 4 x the 99.5th percentile of the luminance.
        const std::string name = c.str("file", "sensorscene");
        const size_t n = (size_t)S.W * S.H;
        double white = c.num("white", 0.0);
        const double black = c.num("black", 0.0), beta = c.num("beta", 30.0);
        if (white <= 0.0)
        {
            std::vector<float> l;
            l.reserve(n / 16 + 1);
            for (size_t i = 0; i < n; i += 16)
                if (std::isfinite(S.px[i * 4])) l.push_back((float)lumOf(&S.px[i * 4]));
            if (l.empty()) return fail("sensorscene png: nothing finite to stretch");
            const size_t k = std::min(l.size() - 1, (size_t)(0.995 * l.size()));
            std::nth_element(l.begin(), l.begin() + (std::ptrdiff_t)k, l.end());
            white = std::max(4.0 * (double)l[k], 1e-12);
        }
        std::vector<uint8_t> out(n * 3);
        const double ab = std::asinh(beta);
        for (size_t i = 0; i < n; ++i)
            for (int k = 0; k < 3; ++k)
            {
                double v = ((double)S.px[i * 4 + k] - black) / std::max(white - black, 1e-30);
                v = std::isfinite(v) ? std::clamp(std::asinh(beta * std::max(v, 0.0)) / ab, 0.0, 1.0) : 1.0;
                out[i * 3 + k] = (uint8_t)std::lround(255.0 * std::pow(v, 1.0 / 2.2));
            }
        const std::string path = dir + name + ".png";
        stbi_write_png_compression_level = 4;
        if (!stbi_write_png(path.c_str(), (int)S.W, (int)S.H, 3, out.data(), (int)S.W * 3))
            return fail("sensorscene png: cannot write " + path);
        r["file"] = "captures/" + name + ".png";
        r["width"] = S.W;
        r["height"] = S.H;
        r["stretch"] = {{"black_u", black}, {"white_u", white}, {"beta", beta}};
        return Status::Done;
    }
    return fail("sensorscene: unknown subcommand '" + sub + "' (state, render, probe, dump, png, off)");
}
