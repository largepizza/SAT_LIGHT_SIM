#pragma once
// Satellite mesh renderer (lighting overhaul Phase 4, .plans/SAT_RENDERER_PHASE4.md).
//
// Owns every geometry model's render mesh (SatMesh.h) in one vertex/index buffer, their materials
// and occluders, and the pipelines that draw them. 4b: the model viewer — an offscreen target the
// UI shows through UIImage. 4c adds the scene pass (HDR radiance + distance into the shared depth).
//
// Frame of reference: Earth-fixed ECEF AXES, origin chosen by the caller (the viewer uses the
// satellite's body origin), so every position the GPU sees is small; see sat_mesh_common.glsl.
#define GLFW_INCLUDE_VULKAN
#define GLFW_INCLUDE_NONE
#include <GLFW/glfw3.h>
#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#include <vk_mem_alloc.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif
#include <glm/glm.hpp>

#include "../Phone.h"
#include "SatMesh.h"

#include <algorithm>
#include <functional>
#include <vector>

struct VulkanContext;

// std140 mirror of sat_mesh_common.glsl's MeshFrame.
struct GpuMeshFrame
{
    glm::mat4 viewProj;
    glm::mat4 invViewProj;
    glm::vec4 camPos;      // xyz, w = exposure
    glm::vec4 sunDir;      // xyz, w = draw the sun disc (background)
    glm::vec4 moonDir;     // xyz, w = moonlight irradiance (fraction of sunlight)
    glm::vec4 earthCenter; // xyz, w = Earth rotation angle (cloud drift)
    glm::vec4 params;      // x = self-shadows, y = reflections, z = procedural detail,
                           // w = output mode: 0 viewer (tonemapped), 1 photometric check, 2 scene (HDR + distance),
                           // 3 viewer glare source (check shading; L·d² and L)
    // Model viewer background only (sat_mesh_bg.frag): markers on the Earth, world positions
    // relative to the frame origin; w = 1 to draw. 0 = the observer, 1 = a mirror's ground site.
    glm::vec4 marker0;
    glm::vec4 marker1;
    glm::vec4 bgParams; // x = 1: the HDR background (SatEnvProbes) is valid, y = marker radius (px),
                        // z = viewport height (px)
    // Local point lights (2026-10-21; the scene only): a burning engine's flame, a pad's or a ship's floods at night
    // (SatelliteSim::MeshLocalLight). lightInfo.x = count; lightPos xyz world, w intensity (suns x m^2: irradiance
    // I / (r^2 + rs^2) in suns); lightCol rgb (luminance 1), w the source's soft radius rs (m).
    static constexpr int kLocalLights = 8;
    glm::vec4 lightInfo;
    glm::vec4 lightPos[kLocalLights];
    glm::vec4 lightCol[kLocalLights];
    glm::vec4 lightDir[kLocalLights]; // xyz a floodlight's aim (unit), w the cosine of its beam's edge (-2 = all round)
    // The model viewer's flame (2026-10-21, sat_mesh_marker.frag): flame0 xyz the engines' exit centre, w the exit
    // radius (m); flame1 xyz the flame's axis x its length (m), w brightness (0 = none).
    glm::vec4 flame0;
    glm::vec4 flame1;
    // The lobe explorer's colour-by-lobe (2026-12-01, viewer only, instance 0): x = 1 to tint, y = the lobe to
    // single out (-1 = none), z = the viewed type's component count (the header of setLobeTint's table).
    glm::vec4 tint;
};
static_assert(sizeof(GpuMeshFrame) == 704, "GpuMeshFrame layout (sat_mesh_common.glsl)");

// std430 mirror of sat_mesh_common.glsl's MeshInstance.
struct GpuMeshInstance
{
    glm::vec4 origin;     // xyz body origin, w = fade
    glm::vec4 rot[12];    // group g column c = rot[g*3+c]
    glm::vec4 trans[4];   // xyz group g's translation; [0].w the build-date code, [1].w the local lights' mask, [2].w = 1
                          // moving against the static world, [3].w = its Sun shadow-map layer + 1 (0 = none; the
                          // scene only, written by SatMeshRenderer::recordShadowMaps)
    glm::vec4 sun;        // xyz, w = litFactor
    glm::vec4 sunColor;   // rgb, w = Earth's α² (earthshine lobe width)
    glm::vec4 earthshine; // xyz, w = irradiance (fraction of sunlight)
    uint32_t firstMaterial;
    uint32_t firstOccluder;
    uint32_t occluderCount;
    float bloomScale; // scene: bloom seed per unit of rendered luminance (energy-matched to the sprite)
    uint32_t firstComponent; // Phase 4f: into the per-component pivot buffer (binding 7)
    uint32_t probeSlot;      // environment probe (SatEnvProbes) lighting it, kNoProbe = none (the
                             // analytic earth_env.glsl reflection and the photometric earthshine)
    float glareNorm;         // the sprite's effectFlare per unit of bloom seed: mesh_bloom.frag writes a
                             // glint's light in effectFlare units for glare_find.comp (0 = no glare)
    float glarePoint;        // 1 while the mesh is small enough on screen to be a point (all its light
                             // may glare), 0 once resolved (only sun-like reflections glare)
    // Earthshine as a broad source (SatEarthLight, 2026-09-24): the SH plane-irradiance fit and its
    // frame, world axes. Diffuse light = max(SH(n), earthshine.w·(n·earthshine.xyz)₊).
    glm::vec4 earthX;   // xyz = the Sun's side ⟂ nadir, w = sh0
    glm::vec4 earthZ;   // xyz = nadir, w = sh1
    glm::vec4 earthShA; // sh2..sh5
    glm::vec4 earthShB; // sh6..sh9
    glm::vec4 earthShC; // x = sh10, y = sharp reflections, z = 1 - unfolding, w = engine glow (a burning stage)
};
static_assert(sizeof(GpuMeshInstance) == 432, "GpuMeshInstance layout (sat_mesh_common.glsl; mesh_bloom.frag mirrors the stride)");
struct SatEarthLight;
// Fills the instance's earthshine fields (earthshine, earthX/Z/Sh) from `L`, turning its world
// vectors with `rot` (e.g. ECI → the renderer's ECEF axes).
void setMeshInstanceEarth(GpuMeshInstance &inst, const SatEarthLight &L, const glm::dmat3 &rot);

static constexpr uint32_t kNoProbe = 0xFFFFFFFFu;

class SatMeshRenderer
{
public:
    struct EarthTextures
    {
        VkImageView day = VK_NULL_HANDLE, night = VK_NULL_HANDLE, clouds = VK_NULL_HANDLE;
        VkSampler daySampler = VK_NULL_HANDLE, nightSampler = VK_NULL_HANDLE, cloudsSampler = VK_NULL_HANDLE;
    };
    // One entry per satellite type; `model` null = no geometry (legacy type).
    struct TypeModel
    {
        const SatModel *model = nullptr;
        const SatOcclusion *occlusion = nullptr;
    };
    struct TypeMesh
    {
        bool valid = false;
        uint32_t firstIndex = 0, indexCount = 0;
        int32_t vertexOffset = 0;
        uint32_t firstMaterial = 0, firstOccluder = 0, occluderCount = 0, firstComponent = 0;
        glm::vec3 boundsCenter{0.0f}; // rest pose
        float boundsRadius = 0.0f;
        int triangles = 0;
        bool hasSharp = false; // a material smooth enough for the sharp (per-pixel) reflection pass
    };

    // Environment probes (SatEnvProbes): the layout of pipeline set 1 (one probe's cube, bound per
    // draw) and the buffer of every probe's SH irradiance (set 0, binding 8).
    struct ProbeBindings
    {
        VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
        VkBuffer shBuffer = VK_NULL_HANDLE;
        VkDeviceSize shBytes = 0;
    };
    void init(VulkanContext &ctx, const EarthTextures &earth, const ProbeBindings &probes);
    // The model viewer's HDR background (SatEnvProbes::viewerBgView), sampled by sat_mesh_bg.frag.
    void setViewerBackground(VkImageView view, VkSampler sampler);
    // The lobe explorer's colour-by-lobe table (2026-12-01, binding 11, sat_mesh.frag lobeTintPick): for the viewed
    // type, first one vec4 per component (x = its first entry, y = its entry count), then the entries (xyz = a lobe's
    // rest-pose normal on that component, w = the lobe index). Up to kLobeTintCap vec4s; frame.tint turns it on.
    static constexpr uint32_t kLobeTintCap = 16384;
    void setLobeTint(const glm::vec4 *data, uint32_t count);
    void cleanup(VkDevice device);
    // Builds every type's render mesh and uploads the shared buffers. Call once the roster is loaded.
    void setTypeModels(VulkanContext &ctx, const std::vector<TypeModel> &types);
    // A type's materials again, from a model with the same materials in the same order (outside a render pass): the
    // geometry stays. What this command buffer draws after it has them; frames still in flight keep the old ones.
    void setTypeMaterials(VkCommandBuffer cmd, int typeIdx, const SatModel &model);
    const TypeMesh *typeMesh(int typeIdx) const
    {
        return (typeIdx >= 0 && typeIdx < (int)typeMeshes.size() && typeMeshes[typeIdx].valid)
                   ? &typeMeshes[typeIdx] : nullptr;
    }

    // ── Model viewer target ─────────────────────────────────────────────────────
    // (Re)creates the offscreen target at w×h if the size changed; returns true if it did (the
    // caller then re-points its UIImage). The image is SHADER_READ_ONLY after recordViewer().
    bool ensureViewerTarget(VulkanContext &ctx, uint32_t w, uint32_t h);
    VkImageView viewerView() const { return viewerResolveView; }
    VkSampler viewerSampler() const { return sampler; }
    bool viewerRendered() const { return viewerHasContent; }
    // Records the viewer pass (outside any render pass): background, then `inst` of type `typeIdx`.
    // extra / extraTypes (2026-10-21): up to kViewerExtra more instances in the same frame (a station's arm), at
    // instance slots kMaxInstances.. (past every scene slot).
    void recordViewer(VkCommandBuffer cmd, const GpuMeshFrame &frame, const GpuMeshInstance &inst, int typeIdx,
                      VkDescriptorSet probeSet, const GpuMeshInstance *extra = nullptr, const int *extraTypes = nullptr,
                      int nExtra = 0);
    static constexpr int kViewerExtra = 4;

    // ── Viewer glare (2026-09-26) ───────────────────────────────────────────────────
    // The glints that make the flare the ground observer sees, drawn as the main view's glare. A sun-only
    // render from the viewer camera at half its resolution (sat_mesh.frag mode 3: L·d² and L, RGBA32F),
    // viewer_glare_find.comp listing its specular 5×5 maxima as effectFlare (the texel's intensity ×
    // flarePerI), and glare_mesh.vert/.frag drawing them additively onto the resolved viewer image.
    // Record right after recordViewer() in the same frame: it draws the instance recordViewer() wrote
    // (slot 0) with its own frame UBO. glarePc is SatelliteSim's GlarePC (include/glare.glsl).
    struct ViewerGlare
    {
        float flarePerI = 0.0f; // effectFlare per unit of intensity per unit irradiance (0 = no glare)
        float minFlare = 1.0f;  // exp2(2 × glare threshold), as glare_find.comp
        float tanHalfX = 0.0f, tanHalfY = 0.0f;
        glm::vec3 tint{1.0f};   // the sunlight's colour, max channel 1
        float rangeM = 0.0f;    // the viewer camera to the satellite (m): a resolved model fills the
                                // viewer from metres away, so its glints take the full proximity size
                                // (SatelliteSim sets it from its own viewer distance)
    };
    void recordViewerGlare(VkCommandBuffer cmd, const GpuMeshFrame &frame, int typeIdx, VkDescriptorSet probeSet,
                           const ViewerGlare &g, const void *glarePc, uint32_t glarePcSize);
    // Glints the last completed recordViewerGlare() listed (the list's append count, capped at 64).
    uint32_t viewerGlintCount() const
    {
        return glintMapped ? std::min(*static_cast<const uint32_t *>(glintMapped), 64u) : 0u;
    }

    // ── Photometric check ─────────────────────────────────────────────────────────
    // Renders `inst` (frame.params.w = 1: sun only, scalar, L·d² per pixel) into a kCheckSize² R32F
    // target and copies it to host memory. After the frame that recorded it has completed (the next
    // buildUI), checkPixels() holds the image, row-major, top row first.
    static constexpr uint32_t kCheckSize = 512;
    void recordCheck(VkCommandBuffer cmd, const GpuMeshFrame &frame, const GpuMeshInstance &inst, int typeIdx,
                     VkDescriptorSet probeSet);
    const float *checkPixels() const { return static_cast<const float *>(checkMapped); }

    // ── Scene: the deferred mesh pipeline (2026-12-08) ─────────────────────────────────────────────
    // docs/subsystems/satellites.md "Deferred mesh pipeline". Satellite meshes in the main view, always at the
    // swapchain's resolution whatever the sky's render scale:
    //   recordScene      sat_mesh.frag -DMESH_GBUF_PASS into a 4x MSAA G-buffer (include/mesh_gbuf.glsl), over the
    //                    rectangle the meshes can touch only;
    //   recordLighting   mesh_deferred_light.comp: lit per distinct sample, tonemapped per sample, resolved into
    //                    the display target (premultiplied by coverage), the HDR target (RGBA32F pre-exposure
    //                    radiance, a = slot + 1 + share: mesh_bloom.frag, glare_find.comp) and the distance (R32F,
    //                    true metres to the nearest covered sample, 0 = no mesh);
    //   recordComposite  inside the main render pass, right after the background: the display target blended over
    //                    it, depth-tested against the background's depth (terrain, sea, opaque cloud), then the
    //                    meshes' own depth written for the points / stars / planets drawn after.
    // With no mesh in this frame or the last, none of it runs.
    // `reflDiv`: 0 = mirror-reflection targets stay 1x1 (no mirror drawn); 1 = full-res; 2 = half-res (Low/Medium).
    // Asking for them later or changing divisor re-creates the targets once.
    bool ensureSceneTarget(VulkanContext &ctx, uint32_t w, uint32_t h, uint32_t wantReflDiv = 0); // true if (re)created
    uint32_t reflDivisor() const { return reflDiv; }
    VkPipeline reflPipeline() const { return reflPipe; }
    uint32_t reflWidth() const { return reflW; }
    uint32_t reflHeight() const { return reflH; }
    uint32_t sceneWidth() const { return sceneW; }
    uint32_t sceneHeight() const { return sceneH; }
    VkImageView sceneColorView() const { return sceneColorViewH; }
    VkImageView sceneDistView() const { return sceneDistViewH; }
    VkBuffer instanceBuffer() const { return instanceBuf; }
    // The lighting pass's own inputs (mesh_deferred_light.comp's MeshDeferred): the camera, for a sample's world
    // position from its depth, and the sky's display transform.
    struct DeferredParams
    {
        glm::vec4 camRight; // xyz = the camera's right axis (world) x tan(half the horizontal fov), w = near (m)
        glm::vec4 camUp;    // xyz = its up axis x tan(half the vertical fov), w = 1 / width
        glm::vec4 camFwd;   // xyz = its forward axis, w = 1 / height
        glm::vec4 tone;     // the sky's cv2.tone (x = AgX on)
        glm::vec4 wbDiv;    // xyz = the sky's white-balance divisor, w = its highlight roll-off
        glm::vec4 misc;     // x = the dark-sky toe lift's amount
        glm::vec4 air;      // xyz = BETA_R x H_R (a sea-level vertical column's Rayleigh optical depth), w = the haze's
        // The Sun's veiling light and lens flare over mesh pixels (mesh_deferred_light.comp sunLens):
        glm::vec4 lensSun;  // xyz = the Sun's centre as seen (world axes), w = the corona's sigma (rad)
        glm::vec4 lensA;    // x = visible share x share past the Moon (0 = no veil), y = sunCloudT, z = drawn radius (rad),
                            // w = 1 the full tiers' veil / 0 SKY_LITE's
        glm::vec4 lensCol;  // rgb = the sky's sunCol, w = the lens flare's gain (0 = none)
        glm::vec4 lensTc;   // the air columns at the Sun's centre (GpuRefraction::sunCol)
        glm::vec4 lensB;    // x = the haze near clouds x BETA_M, y = its flat-layer optical depth, zw = the cloud grid's size
        // The sky's aerial-perspective volume (mesh_deferred_light.comp airFront):
        glm::vec4 skyAp{0.0f}; // the clouds' cv2.skyAp this frame (x = 0: no volume): setDeferredAp(), after the clouds
        glm::vec4 frox{0.0f, 0.0f, 0.0f, -1.0f}; // cv2.frox (w = the tiles' jitter phase): setDeferredAp()
        glm::mat4 apEnu{1.0f}; // world (ECEF axes) -> the sky's ENU frame at the eye
        glm::vec4 apSun{0.0f}; // xyz = the Sun's direction (ENU), w = the vertical field of view (rad)
        glm::vec4 apCam{0.0f}; // x = the aspect ratio
        // The Sun's shadow maps (recordShadowMaps fills them: the caller's values are overwritten), per layer:
        glm::mat4 shadowVP[4];   // world (camera-relative) -> the layer's clip space (xy -1..1, z 0 the Sun's side .. 1)
        glm::vec4 shadowInfo[4]; // x = a texel across (m), y = the depth range (m), z = the layer's size in use /
                                 // kShadowMapSize (its top-left corner), w = 1 drawn this frame
    };
    // This frame's aerial-perspective volume, once the clouds have recorded it (after recordScene, before
    // recordLighting): patches the two fields of the params recordScene uploaded.
    void setDeferredAp(const glm::vec4 &skyAp, const glm::vec4 &frox);
    // The volume's 3D texture (binding 19; a placeholder 3D view until it exists: never read while skyAp.x is 0).
    void setSkyAp(VkImageView view, VkSampler smp, VkImageLayout layout);
    // ── The Sun's shadow maps (2026-12-08, mesh rework phase 2) ─────────────────────────────────────────────────
    // Up to kMaxShadowHeroes "hero" instances a frame (the caller's choice: the largest on screen and the followed /
    // selected craft) get the Sun's direct light through a real directional shadow map instead of the analytic rays
    // against their occluder primitives: one layer each of a kShadowMapSize^2 depth array, a tight orthographic frustum
    // round the hero's bounding sphere (x 1.05) looking down the Sun's direction, its texel grid ANCHORED TO THE
    // HERO'S BODY (centred on the sphere, turned about the Sun's axis with the body's axes), so the shadow does not
    // swim as the camera or the craft moves. Close in, the layer covers only the part of the hero in view (half its
    // width over a power of two, on the same grid); far off, it uses fewer texels. Every instance whose sphere reaches
    // into that frustum's column (a rocket on its pad beside the tower) is drawn into the layer too where it samples
    // it or can shadow what does, and one without a layer of its own samples it.
    // mesh_shadow.vert / .frag draw every component (render-only parts, the open lattices by their cover);
    // mesh_deferred_light.comp's shadowMapSun reads it with a 9-tap PCF (GpuMeshInstance::trans[3].w = layer + 1,
    // 0 = none: the analytic rays, which also remain for every ray that is not the Sun's).
    static constexpr int kMaxShadowHeroes = 4;
    static constexpr uint32_t kShadowMapSize = 1024; // = mesh_deferred_light.comp's kShadowMapSize
    static constexpr int kShadowMaxCasters = 16;     // instances drawn into one layer (the hero + its neighbours)
    struct ShadowPlan
    {
        int count = 0;                                      // 0 = no shadow maps this frame
        int hero[kMaxShadowHeroes] = {-1, -1, -1, -1};      // indices into recordScene's insts
    };
    uint32_t shadowLayersLast() const { return shadowLayersUsed; } // layers drawn by the last recordScene
    uint32_t shadowDrawsLast() const { return shadowDrawsUsed; }   // instance draws into them
    glm::uvec2 shadowKeptDrawn() const { return {shadowKeptLayers_, shadowDrawnLayers_}; } // layers kept, layers drawn so far
    void setShadowKeep(bool on) { shadowKeep_ = on; }
    static constexpr int kGbufTargets = 3;
    static constexpr VkSampleCountFlagBits kGbufSamples = VK_SAMPLE_COUNT_4_BIT; // (4x is in every device's limits)
    static constexpr int kProbeCubes = 8; // = SatEnvProbes::kProbes
    // Every env probe's cube, for the lighting pass (an instance's probeSlot indexes them). Null views take view 0.
    void setProbeCubes(const VkImageView *views, int n, VkSampler smp);
    // The clouds' composite targets (sat_sky.frag's cloudTargetA / B), for the cloud in front of a mesh: at init and
    // whenever they are recreated.
    void setCloudTargets(VkImageView a, VkImageView b, VkSampler smp);
    // The cloud march's opacity profile (mesh_deferred_light.comp binding 18; null: the instance buffer stands in
    // and DeferredParams::lensB.zw must be 0).
    void setCloudProfile(VkBuffer buf);
    // The sky's noise texture (the lens flare) and the scene depth (what hides the Sun), for the Sun's veiling light
    // and lens flare over mesh pixels: at init and whenever the scene depth is recreated.
    void setLensTextures(VkImageView noise, VkSampler noiseSmp, VkImageView sceneDepth, VkSampler sceneDepthSmp);
    // `insts[i]` is drawn with the mesh of `types[i]` (at most kMaxInstances - 2 of them). `rect`: the pixels the
    // meshes can touch (conservative); the pass and the lighting are limited to it and to last frame's.
    // `shadows`: the instances that take the Sun's light through a shadow map this frame (count 0 = none).
    void recordScene(VkCommandBuffer cmd, const GpuMeshFrame &frame, const std::vector<GpuMeshInstance> &insts,
                     const std::vector<int> &types, const DeferredParams &dp, VkRect2D rect,
                     const ShadowPlan &shadows, const std::function<void()> &between = {}); // between: a phone's submits, after each shadow map (no default for the plan: GCC rejects ShadowPlan{} inside the enclosing class)
    // The sharp-reflection G-buffer of the mirror instances' rectangles (mesh_refl_gbuf.comp), before cloud_refl.comp
    // and recordReflections() read it.
    void recordReflGbuf(VkCommandBuffer cmd, const std::vector<VkRect2D> &rects);
    void recordLighting(VkCommandBuffer cmd, const std::function<void()> &between = {}); // between a phone's bands
    // mainPass: the swapchain render pass recordComposite() is recorded inside.
    void createCompositePipelines(VulkanContext &ctx, VkRenderPass mainPass);
    void recordComposite(VkCommandBuffer cmd, uint32_t w, uint32_t h);
    // Mesh glints into the flare/bloom source (4c): a fullscreen additive draw, recorded INSIDE the
    // caller's flare-source render pass, turning the over-white part of the scene radiance (times
    // `exposure`, the sky's) into the same log-compressed glow the satellite sprites seed there.
    void createBloomPipeline(VulkanContext &ctx, VkRenderPass flareSourcePass);
    // surfGain: "Model glare" (mesh_bloom.frag: a resolved mesh's over-white pixels seed the bloom themselves, 0 = off).
    void recordBloom(VkCommandBuffer cmd, uint32_t targetW, uint32_t targetH, float exposure, float gain,
                     float surfGain);

    // ── Sharp reflections (2026-09-25) ──────────────────────────────────────────────────────────
    // recordReflGbuf() writes a reflection G-buffer (RGBA32UI, sceneReflGView): for each mirror-smooth
    // pixel of an instance flagged for it (GpuMeshInstance::earthShC.y), the reflected direction, its
    // weight and slot + 1. recordReflections() then draws sat_sky.frag's SKY_REFL variant once per such
    // instance (its own SatDrawPC: the instance's position as the observer, slot + 1 in `aspect`), inside
    // its screen rectangle, into an RGBA16F target, which recordLighting() adds to those pixels.
    // skyLayout: SatelliteSim's skyBgPipeLayout (the pass binds the sky's own set).
    // small: a phone's (sat_sky_phone.frag -DPHONE_REFL, from its own sky's table; pc.skyView[3] = white balance, exposure).
    void createReflPipeline(VulkanContext &ctx, VkPipelineLayout skyLayout, bool small);
    VkImageView sceneReflGView() const { return sceneReflGViewH; }
    VkImageView reflCloudView() const { return reflCloudViewH; }
    struct ReflDraw
    {
        VkRect2D rect;       // its pixels on screen (scissor)
        const void *pc;      // SatDrawPC, pcSize bytes
    };
    // between: a phone draws them in bands of kReflPiecePx pixels at most, a render pass each, and calls it before every one.
    void recordReflections(VkCommandBuffer cmd, VkDescriptorSet skyDescSet, const std::vector<ReflDraw> &draws,
                           uint32_t pcSize, const std::function<void()> &between = {});
    static constexpr uint32_t kReflPiecePx = 160u * 1024u;

    // ── Shadow-ray acceleration (2026-10-20) ────────────────────────────────────────────────────
    // Per drawn instance (the largest kAccelScene on screen, the viewer and the check), the CPU poses its
    // blocking occluders in world space once per frame (bounding sphere, axes, half extents: no per-pixel
    // matrix work) and bins them into a 16x16 grid on the plane across the Sun, so a pixel's sun ray tests
    // only the occluders whose shadow can reach it and a reflection ray rejects the rest by sphere. Off
    // (knockout bit 8388608) = the original per-pixel loop over every occluder: same image, the A/B.
    void setShadowAccelEnabled(bool on) { accelEnabled = on; }
    static constexpr uint32_t kAccelGrid = 16;               // grid cells per side
    static constexpr uint32_t kAccelMaxOcc = 64;             // = kMaxOccluders (64-bit cell masks)
    static constexpr uint32_t kAccelStride = 4 + kAccelMaxOcc * 5 + kAccelGrid * kAccelGrid / 2; // uvec4s
    static constexpr uint32_t kAccelSlots = 66;              // 0 viewer, 1 check, 2.. the scene
    uint32_t accelLastScene() const { return accelSceneUsed; }
    glm::uvec4 gbufWindow() const { return {gbufX, gbufY, gbufW, gbufH}; } // where on the screen, and its size
    uint32_t gbufBuilds() const { return gbufBuilds_; }
    bool sceneInView() const { return sceneLit; } // the last recordScene drew models that touch the picture
    void sceneNone() { sceneRectLit = {}, sceneLit = false; } // a frame without recordScene: nothing to light
    void setGbufWindow(bool on) { gbufWindowOff_ = !on; } // (phones; off = the whole screen)

private:
    VkDevice device_ = VK_NULL_HANDLE;
    VulkanContext *vctx_ = nullptr; // frames in flight: the per-frame buffers are mirrored (ctx.mirrorUpload)
    VkFormat colorFormat = VK_FORMAT_B8G8R8A8_SRGB;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    EarthTextures earth_;
    ProbeBindings probes_;

    // Shared geometry + per-type data (host-visible; small).
    VkBuffer vertexBuf = VK_NULL_HANDLE, indexBuf = VK_NULL_HANDLE;
    VmaAllocation vertexMem = VK_NULL_HANDLE, indexMem = VK_NULL_HANDLE;
    VkBuffer materialBuf = VK_NULL_HANDLE, occluderBuf = VK_NULL_HANDLE;
    VmaAllocation materialMem = VK_NULL_HANDLE, occluderMem = VK_NULL_HANDLE;
    // Per component: xyz = joint pivot (rest frame, from its group hinge), w = parent group (−1 none).
    VkBuffer componentBuf = VK_NULL_HANDLE;
    VmaAllocation componentMem = VK_NULL_HANDLE;
    std::vector<TypeMesh> typeMeshes;
    std::vector<GpuSatMeshOccluder> occsCpu; // CPU copies of occluderBuf / componentBuf (shadow accel)
    std::vector<glm::vec4> compsCpu;
    VkBuffer accelBuf = VK_NULL_HANDLE;
    VmaAllocation accelMem = VK_NULL_HANDLE;
    void *accelMapped = nullptr;
    // The lobe explorer's colour-by-lobe table (binding 11; setLobeTint).
    VkBuffer lobeTintBuf = VK_NULL_HANDLE;
    VmaAllocation lobeTintMem = VK_NULL_HANDLE;
    void *lobeTintMapped = nullptr;
    bool accelEnabled = true;
    uint32_t accelSceneUsed = 0;
    // Builds slot `slot`'s accel from `inst` (its posed groups, Sun) and sets inst.earthShC.w = slot + 1
    // (0 = none: sat_mesh.frag's original loop).
    void writeShadowAccel(uint32_t slot, GpuMeshInstance &inst, int typeIdx);

    // Per-frame data (host-coherent, mapped).
    static constexpr uint32_t kMaxInstances = 4096;
    VkBuffer frameBuf = VK_NULL_HANDLE, instanceBuf = VK_NULL_HANDLE;
    VmaAllocation frameMem = VK_NULL_HANDLE, instanceMem = VK_NULL_HANDLE;
    void *frameMapped = nullptr, *instanceMapped = nullptr;
    VkBuffer checkFrameBuf = VK_NULL_HANDLE;
    VmaAllocation checkFrameMem = VK_NULL_HANDLE;
    void *checkFrameMapped = nullptr;

    VkDescriptorSetLayout descLayout = VK_NULL_HANDLE;
    VkDescriptorPool descPool = VK_NULL_HANDLE;
    VkDescriptorSet descSet = VK_NULL_HANDLE;
    VkDescriptorSet descSetCheck = VK_NULL_HANDLE; // same layout, its own frame UBO (checkFrameBuf)
    VkPipelineLayout pipeLayout = VK_NULL_HANDLE;
    VkSampler sampler = VK_NULL_HANDLE;

    // Viewer pass.
    VkRenderPass viewerPass = VK_NULL_HANDLE;
    VkPipeline viewerMeshPipe = VK_NULL_HANDLE, viewerBgPipe = VK_NULL_HANDLE, viewerMarkerPipe = VK_NULL_HANDLE;
    uint32_t viewerW = 0, viewerH = 0;
    VkImage viewerColorMs = VK_NULL_HANDLE, viewerDepthMs = VK_NULL_HANDLE, viewerResolve = VK_NULL_HANDLE;
    VmaAllocation viewerColorMsMem = VK_NULL_HANDLE, viewerDepthMsMem = VK_NULL_HANDLE,
                   viewerResolveMem = VK_NULL_HANDLE;
    VkImageView viewerColorMsView = VK_NULL_HANDLE, viewerDepthMsView = VK_NULL_HANDLE,
                viewerResolveView = VK_NULL_HANDLE;
    VkFramebuffer viewerFb = VK_NULL_HANDLE;
    bool viewerHasContent = false;

    // Viewer glare: the source render (half res), the glint list, the find and draw pipelines, and a
    // pass that loads the resolved viewer image and adds the glare sprites onto it.
    VkRenderPass glareSrcPass = VK_NULL_HANDLE, glareOverPass = VK_NULL_HANDLE;
    VkPipeline glareSrcMeshPipe = VK_NULL_HANDLE;
    uint32_t glareSrcW = 0, glareSrcH = 0;
    VkImage glareSrc = VK_NULL_HANDLE, glareSrcDepth = VK_NULL_HANDLE;
    VmaAllocation glareSrcMem = VK_NULL_HANDLE, glareSrcDepthMem = VK_NULL_HANDLE;
    VkImageView glareSrcView = VK_NULL_HANDLE, glareSrcDepthView = VK_NULL_HANDLE;
    VkFramebuffer glareSrcFb = VK_NULL_HANDLE, glareOverFb = VK_NULL_HANDLE;
    VkBuffer glareFrameBuf = VK_NULL_HANDLE, glintBuf = VK_NULL_HANDLE;
    VmaAllocation glareFrameMem = VK_NULL_HANDLE, glintMem = VK_NULL_HANDLE;
    void *glareFrameMapped = nullptr, *glintMapped = nullptr;
    VkDescriptorSet descSetGlare = VK_NULL_HANDLE; // descLayout, its own frame UBO (glareFrameBuf)
    VkDescriptorSetLayout glareFindLayout = VK_NULL_HANDLE, glareDrawLayout = VK_NULL_HANDLE;
    VkDescriptorPool glareDescPool = VK_NULL_HANDLE;
    VkDescriptorSet glareFindSet = VK_NULL_HANDLE, glareDrawSet = VK_NULL_HANDLE;
    VkPipelineLayout glareFindPipeLayout = VK_NULL_HANDLE, glareDrawPipeLayout = VK_NULL_HANDLE;
    VkPipeline glareFindPipe = VK_NULL_HANDLE, glareDrawPipe = VK_NULL_HANDLE;
    void createViewerGlare(VulkanContext &ctx);  // passes, buffers, layouts, find + draw pipelines
    void createViewerGlareTargets(VulkanContext &ctx);
    void destroyViewerGlareTargets();

    // Photometric check pass (single-sampled, R32F → host).
    VkRenderPass checkPass = VK_NULL_HANDLE;
    VkPipeline checkMeshPipe = VK_NULL_HANDLE;
    VkImage checkColor = VK_NULL_HANDLE, checkDepth = VK_NULL_HANDLE;
    VmaAllocation checkColorMem = VK_NULL_HANDLE, checkDepthMem = VK_NULL_HANDLE;
    VkImageView checkColorView = VK_NULL_HANDLE, checkDepthView = VK_NULL_HANDLE;
    VkFramebuffer checkFb = VK_NULL_HANDLE;
    VkBuffer checkReadBuf = VK_NULL_HANDLE;
    VmaAllocation checkReadMem = VK_NULL_HANDLE;
    void *checkMapped = nullptr;
    void createCheckPass(VulkanContext &ctx);

    // Scene pass.
    VkRenderPass scenePass = VK_NULL_HANDLE;   // the G-buffer pass
    VkPipeline sceneGbufPipe = VK_NULL_HANDLE; // sat_mesh.frag -DMESH_GBUF_PASS, 4x
    uint32_t sceneW = 0, sceneH = 0;
    uint32_t reflDiv = 0; // 0 = 1x1 placeholder, 1 = full-res mirror targets, 2 = half-res (Low/Medium)
    uint32_t reflW = 0, reflH = 0;
    // The lighting pass's outputs: HDR radiance, distance, display colour x coverage.
    VkImage sceneColor = VK_NULL_HANDLE, sceneDist = VK_NULL_HANDLE, sceneDisplay = VK_NULL_HANDLE;
    VmaAllocation sceneColorMem = VK_NULL_HANDLE, sceneDistMem = VK_NULL_HANDLE, sceneDisplayMem = VK_NULL_HANDLE;
    VkImageView sceneColorViewH = VK_NULL_HANDLE, sceneDistViewH = VK_NULL_HANDLE, sceneDisplayView = VK_NULL_HANDLE;
    VkImage gbuf[kGbufTargets] = {}, gbufDepth = VK_NULL_HANDLE;
    VmaAllocation gbufMem[kGbufTargets] = {}, gbufDepthMem = VK_NULL_HANDLE;
    VkImageView gbufView[kGbufTargets] = {}, gbufDepthView = VK_NULL_HANDLE;
    VkFormat gbufDepthFormat = VK_FORMAT_D32_SFLOAT;
    VkFramebuffer sceneFb = VK_NULL_HANDLE;
    // The G-buffer's size and its first pixel on the screen: the scene's own and 0, or on a phone (fitGbuf) a window over
    // the models.
    uint32_t gbufW = 0, gbufH = 0, gbufX = 0, gbufY = 0;
    const bool gbufWindowed_ = phone::active();
    bool gbufWindowOff_ = false; // (a test: the window is the whole screen)
    uint32_t gbufWantW_ = 0, gbufWantH_ = 0, gbufBuilds_ = 0;
    int gbufFrames_ = 0;
    static constexpr uint32_t kLightPiecePx = 640u * 1024u; // a phone's lighting: pixels a submit at most (its whole screen is 2.5 M)
    void destroyGbuf();
    void makeGbuf(VulkanContext &ctx, VkCommandBuffer cmd, uint32_t w, uint32_t h);
    void fitGbuf(VkCommandBuffer cmd, const VkRect2D &r);
    void writeGbufDescriptors();
    VkSampler nearestSampler = VK_NULL_HANDLE;
    bool sceneFresh = true;      // the G-buffer has never been cleared: the next pass takes the whole frame
    bool sceneLit = false;       // this frame has meshes (recordScene drew them)
    bool reflGDirty = false;     // the reflection G-buffer holds a previous frame's rectangles
    VkRect2D sceneRectPrev{};    // the rectangle this frame's meshes can touch (next frame: to be cleared)
    VkRect2D sceneRectLit{};     // this frame's pass + lighting rectangle (it and last frame's)
    // The lighting pass (mesh_deferred_light.comp; set 0 = descSetScene, set 1 = deferredSet).
    VkDescriptorSetLayout deferredLayout = VK_NULL_HANDLE;
    VkDescriptorPool deferredPool = VK_NULL_HANDLE;
    VkDescriptorSet deferredSet = VK_NULL_HANDLE;
    VkPipelineLayout deferredPipeLayout = VK_NULL_HANDLE;
    VkPipeline lightPipe = VK_NULL_HANDLE, reflGbufPipe = VK_NULL_HANDLE;
    VkBuffer deferredBuf = VK_NULL_HANDLE;
    VmaAllocation deferredMem = VK_NULL_HANDLE;
    void *deferredMapped = nullptr;
    VkImageView probeCubeViews[kProbeCubes] = {};
    VkSampler probeCubeSampler = VK_NULL_HANDLE; // not owned
    VkImageView cloudTargetViews[2] = {};        // not owned
    VkSampler cloudTargetSampler = VK_NULL_HANDLE;
    VkBuffer cloudProfileBuf = VK_NULL_HANDLE; // not owned
    VkImageView skyApViewH = VK_NULL_HANDLE;   // not owned
    VkSampler skyApSmp = VK_NULL_HANDLE;
    VkImageLayout skyApLayout = VK_IMAGE_LAYOUT_GENERAL;
    VkImageView lensViews[2] = {};               // the noise texture, the scene depth (not owned)
    VkSampler lensSamplers[2] = {};
    void createDeferred(VulkanContext &ctx);
    void writeDeferredDescriptors();
    // The Sun's shadow maps: the depth array (D32_SFLOAT where it filters linearly under a comparison sampler, else
    // D16_UNORM), one framebuffer per layer, the depth-only pass and pipeline (mesh_shadow.vert / .frag).
    VkFormat shadowFormat = VK_FORMAT_D32_SFLOAT;
    VkRenderPass shadowPass = VK_NULL_HANDLE;
    VkPipelineLayout shadowPipeLayout = VK_NULL_HANDLE; // set 0 = descLayout + the layer's matrix (push constant)
    VkPipeline shadowPipe = VK_NULL_HANDLE;
    VkSampler shadowSampler = VK_NULL_HANDLE;           // comparison (LESS_OR_EQUAL)
    VkImage shadowImg = VK_NULL_HANDLE;
    VmaAllocation shadowMem = VK_NULL_HANDLE;
    VkImageView shadowArrayView = VK_NULL_HANDLE, shadowLayerView[kMaxShadowHeroes] = {};
    VkFramebuffer shadowFb[kMaxShadowHeroes] = {};
    uint32_t shadowLayersUsed = 0, shadowDrawsUsed = 0;
    // A phone keeps a layer as it is while nothing in it has moved by more than kShadowKeepTexels of its texels, as seen
    // from the hero's body (a satellite's Sun and joints turn 0.06 degrees a second): what it was drawn with.
    static constexpr float kShadowKeepTexels = 0.2f;
    struct ShadowBody // an instance in a layer, its groups' poses in the hero's body frame
    {
        int type = -1;
        glm::vec4 same{0.0f}; // what must be the same: the build date, the unfolding, the materials, the components
        glm::mat3 R[4];
        glm::vec3 t[4];
    };
    struct ShadowKept
    {
        bool valid = false;
        glm::vec3 S{0.0f}, X{0.0f}; // the Sun's direction and the map's own axis, in the hero's body frame
        float W = 0.0f, range = 0.0f;
        glm::vec2 ctr{0.0f};
        uint32_t mapN = 0;
        glm::dmat4 M{1.0};     // the hero's body frame -> the layer's clip space
        std::vector<ShadowBody> bodies; // the hero first
    } shadowKept_[kMaxShadowHeroes];
    uint32_t shadowKeptLayers_ = 0, shadowDrawnLayers_ = 0; // since the start
    bool shadowKeep_ = phone::active();
    void createShadowPass(VulkanContext &ctx);
    void ensureShadowMaps(VulkanContext &ctx); // the 16 MB array, made with the first scene target
    // Plans and draws the frame's layers; sets the sampled layer of each instance (mapped[i].trans[3].w) and
    // d.shadowVP / shadowInfo.
    void recordShadowMaps(VkCommandBuffer cmd, const GpuMeshFrame &frame, GpuMeshInstance *mapped,
                          const std::vector<int> &types, size_t n, const ShadowPlan &plan, DeferredParams &d,
                          const std::function<void()> &between);
    // The composite (mesh_composite.frag) in the main pass.
    VkDescriptorSetLayout compositeLayout = VK_NULL_HANDLE;
    VkDescriptorPool compositePool = VK_NULL_HANDLE;
    VkDescriptorSet compositeSet = VK_NULL_HANDLE;
    VkPipelineLayout compositePipeLayout = VK_NULL_HANDLE;
    VkPipeline compositeColorPipe = VK_NULL_HANDLE, compositeDepthPipe = VK_NULL_HANDLE;
    VkImage sceneReflG = VK_NULL_HANDLE;              // reflection G-buffer (RGBA32UI)
    VmaAllocation sceneReflGMem = VK_NULL_HANDLE;
    VkImageView sceneReflGViewH = VK_NULL_HANDLE;
    VkImage reflCloud = VK_NULL_HANDLE;               // cloud_refl.comp output (RGBA32UI: L/T/dist/slotId)
    VmaAllocation reflCloudMem = VK_NULL_HANDLE;
    VkImageView reflCloudViewH = VK_NULL_HANDLE;
    VkImage reflRad = VK_NULL_HANDLE;                 // the SKY_REFL output (RGBA16F)
    VmaAllocation reflRadMem = VK_NULL_HANDLE;
    VkImageView reflRadView = VK_NULL_HANDLE;
    VkFramebuffer reflFb = VK_NULL_HANDLE;
    VkRenderPass reflPass = VK_NULL_HANDLE;
    VkPipelineLayout skyLayout_ = VK_NULL_HANDLE;     // not owned
    VkPipeline reflPipe = VK_NULL_HANDLE;
    VkBuffer sceneFrameBuf = VK_NULL_HANDLE;
    VmaAllocation sceneFrameMem = VK_NULL_HANDLE;
    void *sceneFrameMapped = nullptr;
    VkDescriptorSet descSetScene = VK_NULL_HANDLE;
    void createScenePass(VulkanContext &ctx);
    void destroySceneTarget();

    // Bloom source.
    VkDescriptorSetLayout bloomDescLayout = VK_NULL_HANDLE;
    VkDescriptorPool bloomDescPool = VK_NULL_HANDLE;
    VkDescriptorSet bloomDescSet = VK_NULL_HANDLE;
    VkPipelineLayout bloomPipeLayout = VK_NULL_HANDLE;
    VkPipeline bloomPipe = VK_NULL_HANDLE;

    void createDescriptors(VulkanContext &ctx);
    void writeGeometryDescriptors();
    void createViewerPass(VulkanContext &ctx);
    void createPipelines(VulkanContext &ctx);
    void destroyViewerTarget();
    void destroyGeometry();
};
