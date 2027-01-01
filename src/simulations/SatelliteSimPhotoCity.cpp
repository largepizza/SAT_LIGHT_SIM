// SatelliteSimPhotoCity.cpp — the far city lights of an exposure as point sources (2026-12-12, issue_20261212_174412
// "City lights do not show"). docs/subsystems/photo-mode.md "City lights as points".
//
// The eye draws far city lights as point sprites (city_sprites.comp): a lattice whose cell grows with distance, a light
// in a cell with a chance that follows the night map, each standing for its cell's light. The scene render an exposure
// adds holds only the ground's glitter there, which at the horizon is far under a render pixel: the city was a faint
// stepped line. Here the same lattice (city_sprites_sensor.comp.spv, -DCITY_SENSOR: the same cells, the same choice, the
// same hand-off footprint at the render's pixel) is read back once per exposure as records of the PHYSICAL light each
// point stands for, and every light becomes a point source stamped with the PSF in electrons:
//     flux (u sr) = night-map luminance x the ground area it stands for x kCityU / range^2 x the air on its path
//                   x the night x the eye's fade with height x what the render's terrain lets through;
// in band b: pointElectronsPerSec(1.075 - 2.5 log10(flux x arcsec^2 per sr), b) x the Sun's band factor x the lamp's
// daylight-balanced colour (photo::cityLampRgb, the lamp drawn from the place's mix, photo::lampMixAt). The lamps are
// isotropic (a lamp seen from the side keeps its intensity), as the eye's sprites; the render's ground glitter is a
// Lambertian surface. Where the points carry the light the render's ground keeps none of its glitter
// (photoSceneApplyGains sets cityParams for the render), so nothing is counted twice.
// In water (2026-12-22): a render with water in it takes every level, the near lights too, and each record carries the
// light as the water sees it (light.w). Those go through PhotoState::mirrorEmit as the satellites and stars do: facets of
// the waves, x Fresnel. In a city there are tens of thousands: kMirrorKeep of them, drawn with a chance that goes with
// their light and weighted by its inverse, so the sum is every light's.
#include "SatelliteSimPhoto.h"

using namespace satphoto;

namespace
{
constexpr uint32_t kCityCap = 262144u;       // records per exposure (the lattice in a city basin: tens of thousands)
constexpr double kMirrorKeep = 3000.0;       // the lights drawn in water, about
constexpr VkDeviceSize kCityHeader = 16;      // count + 3 pads (city_sprites.comp CitySensorOut)
constexpr double kCityU = 1.25e-5;           // sat_sky.frag kSensorCityU: night map 1.0 = 0.5 cd/m^2 seen from above, in u
constexpr double kAirScaleM = 40000.0;       // city_sprites.comp: 1/e over 40 km of sea-level air (~40 km visibility)
constexpr uint32_t kPotatoBit = 262144u;     // SatelliteSim debugDisableMask: no depth pass, no terrain frame

struct CityRec
{
    glm::vec4 dirRange; // ENU direction from the eye, range (m)
    glm::vec4 shore;    // the last water before it (share of the way), about its share of the waves
    glm::vec4 light;    // luminance x area (m^2), air path (sea-level m), lamp draw, luminance x area as the water sees it
};
static_assert(sizeof(CityRec) == 48, "CityRec must match city_sprites.comp CitySensorRec");

double smooth01(double a, double b, double x)
{
    const double t = std::clamp((x - a) / (b - a), 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}
// The eye's sprite fade with its height (SatelliteSim::citySpriteGainAt without the display gains): gone by 150 km.
double altShareOf(const SatelliteSim &sim, double heightM) { (void)sim; return 1.0 - smooth01(100000.0, 150000.0, heightM); }
glm::dvec3 fromEnuC(const ObsFrame &f, const glm::dvec3 &e) { return f.ex * e.x + f.ey * e.y + f.ez * e.z; }
} // namespace

struct SatelliteSim::PhotoState::City
{
    // GPU: set 0 = the eye's city sprite set (textures, CloudParams, terrain frame), set 1 = the record buffer
    VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VkDescriptorSet set = VK_NULL_HANDLE;
    VkPipelineLayout layout = VK_NULL_HANDLE;
    VkPipeline pipe = VK_NULL_HANDLE;
    VkBuffer out = VK_NULL_HANDLE;
    VmaAllocation outMem = VK_NULL_HANDLE;
    int rb = -1;
    void *rbMap = nullptr;
    bool gpuTried = false, gpuOk = false;

    // The exposure
    enum class St { Off, Want, Dispatched, Ready };
    St st = St::Off;
    uint64_t serial = 0;
    uint32_t slot = 0;
    std::vector<std::vector<double>> backlog; // batches that came before the records
    struct Light
    {
        glm::dvec3 enu;
        double rate[3];
    };
    std::vector<Light> lights;
    struct Mirrored
    {
        glm::dvec3 enu;
        double range, shore, rate[3];
        uint32_t seed;
    };
    std::vector<Mirrored> mirrored;
    uint32_t mirrorSeen = 0; // the records water sees, before the draw
    uint32_t gen = 0;  // PhotoState::layersGen when they were listed (another run: another place, perhaps)
    bool kept = false; // a video's exposure: the last one's lights again, while its scene render is that one's too

    // Its account (`sensor state` -> city)
    std::string status = "off";
    uint32_t records = 0, overflow = 0, hidden = 0, dimmed = 0, clouded = 0;
    double pixAng = 0.0, startM = 0.0, altShare = 0.0, night = 0.0, ePerS[3] = {0, 0, 0}, brightestV = 99.0, nearestM = 0.0;
    uint64_t instances = 0;
    int levels = 0;

    void destroy(VkDevice device, VulkanContext *ctx)
    {
        if (pipe) vkDestroyPipeline(device, pipe, nullptr);
        if (layout) vkDestroyPipelineLayout(device, layout, nullptr);
        if (pool) vkDestroyDescriptorPool(device, pool, nullptr);
        if (setLayout) vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
        if (out) vkDestroyBuffer(device, out, nullptr);
        if (outMem) vmaFreeMem(device, outMem, nullptr);
        if (ctx && rb >= 0) ctx->readbackDestroy(rb);
        pipe = VK_NULL_HANDLE;
        layout = VK_NULL_HANDLE;
        pool = VK_NULL_HANDLE;
        set = VK_NULL_HANDLE;
        setLayout = VK_NULL_HANDLE;
        out = VK_NULL_HANDLE;
        outMem = VK_NULL_HANDLE;
        rb = -1;
        rbMap = nullptr;
        gpuTried = gpuOk = false;
        st = St::Off;
    }

    bool ensureGpu(SatelliteSim &sim, VulkanContext &ctx)
    {
        if (gpuTried) return gpuOk;
        gpuTried = true;
        if (sim.citySpritePipeline == VK_NULL_HANDLE) sim.createCitySprites(ctx); // its set layout and set (lazy in the eye)
        if (sim.citySpriteDescLayout == VK_NULL_HANDLE) return false;
        const VkDevice dev = ctx.device;
        const VkDeviceSize bytes = kCityHeader + (VkDeviceSize)kCityCap * sizeof(CityRec);
        ctx.createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                         VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, out, outMem);
        rb = ctx.readbackCreate(bytes, &rbMap, "sensorCity");
        VkDescriptorSetLayoutBinding b{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 1;
        li.pBindings = &b;
        vkCreateDescriptorSetLayout(dev, &li, nullptr, &setLayout);
        VkDescriptorPoolSize ps{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.poolSizeCount = 1;
        pi.pPoolSizes = &ps;
        pi.maxSets = 1;
        vkCreateDescriptorPool(dev, &pi, nullptr, &pool);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool = pool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &setLayout;
        vkAllocateDescriptorSets(dev, &ai, &set);
        VkDescriptorBufferInfo bi{out, 0, VK_WHOLE_SIZE};
        VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bi, nullptr};
        vkUpdateDescriptorSets(dev, 1, &w, 0, nullptr);
        // (Streamed elevation: the lights stand on the clipmap's ground, set 2, as the eye's do.)
        const bool onClip = SAT_TERRAIN_STREAM && sim.tcSupported;
        const VkDescriptorSetLayout sl[3] = {sim.citySpriteDescLayout, setLayout, sim.tcSetLayout};
        VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CitySpritePC)};
        VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pli.setLayoutCount = onClip ? 3 : 2;
        pli.pSetLayouts = sl;
        pli.pushConstantRangeCount = 1;
        pli.pPushConstantRanges = &pcr;
        vkCreatePipelineLayout(dev, &pli, nullptr, &layout);
        VkShaderModule mod = ctx.loadShader(onClip ? "shaders/city_sprites_sensor_clip.comp.spv" : "shaders/city_sprites_sensor.comp.spv");
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main", nullptr};
        ci.layout = layout;
        gpuOk = mod != VK_NULL_HANDLE && vkCreateComputePipelines(dev, ctx.pipelineCache, 1, &ci, nullptr, &pipe) == VK_SUCCESS;
        if (mod) vkDestroyShaderModule(dev, mod, nullptr);
        if (!gpuOk) pipe = VK_NULL_HANDLE;
        Log::line(gpuOk ? "photo: city lights pipeline" : "photo: city lights pipeline FAILED (no city lights in exposures)");
        return gpuOk;
    }
};

bool SatelliteSim::PhotoState::cityWanted(const SatelliteSim &sim) const
{
    if (!wantCity || !sceneWanted() || sim.cityLightsStrength <= 0.0f || (sim.debugDisableMask & kPotatoBit) != 0u) return false;
    const double night = 1.0 - smooth01(-0.105, 0.02, (double)sim.sunDirENU.w); // sat_sky.frag 1 - twilightFrac
    return night > 0.0 && altShareOf(sim, (double)sim.obsHeightOffset) > 0.0;
}

bool SatelliteSim::photoCityHandOff(float &altShare) const
{
    altShare = 0.0f;
    if (!photo_ || !photo_->sceneRenderingForExposure() || !photo_->city || photo_->city->st == PhotoState::City::St::Off) return false;
    altShare = (float)altShareOf(*this, (double)obsHeightOffset);
    return altShare > 0.0f;
}

void SatelliteSim::PhotoState::cityBegin(SatelliteSim &sim)
{
    if (!city) city = std::make_shared<City>();
    City &C = *city;
    C.backlog.clear();
    C.kept = videoKeep(C.gen) && C.st == City::St::Ready && cityWanted(sim);
    C.gen = layersGen;
    if (C.kept)
    {
        C.serial = serial;
        C.instances = 0;
        return;
    }
    C.lights.clear();
    C.mirrored.clear();
    C.mirrorSeen = 0;
    C.records = C.overflow = C.hidden = C.dimmed = C.clouded = 0;
    C.instances = 0;
    C.levels = 0;
    C.ePerS[0] = C.ePerS[1] = C.ePerS[2] = 0.0;
    C.brightestV = 99.0;
    C.nearestM = 0.0;
    C.pixAng = C.startM = 0.0;
    C.serial = serial;
    C.altShare = altShareOf(sim, (double)sim.obsHeightOffset);
    C.night = 1.0 - smooth01(-0.105, 0.02, (double)sim.sunDirENU.w);
    const bool want = cityWanted(sim);
    C.st = want ? City::St::Want : City::St::Off;
    C.status = want ? "waiting for the scene" : !wantCity ? "off (city=0)" : !sceneWanted() ? "off (no scene in the exposure)"
                                                : sim.cityLightsStrength <= 0.0f ? "off (city street lights off)"
                                                : (sim.debugDisableMask & kPotatoBit) ? "off (Potato)"
                                                : C.night <= 0.0 ? "off (day)" : "off (eye above 150 km)";
}

void SatelliteSim::PhotoState::cityDestroy(VkDevice device, VulkanContext *ctx)
{
    if (city) city->destroy(device, ctx);
}

struct SatelliteSim::PhotoState::CitySource final : SourceProvider
{
    const char *name() const override { return "city"; }
    // The same lights in the water, as the stars' (MirrorSource): up to two parts a batch, each with its own facets.
    static void emitMirrored(PhotoState &P, City &C, const std::vector<double> &tb)
    {
        P.mirrorPrepare();
        if (P.mirrorS2 <= 0.0) return;
        const size_t n = tb.size() - 1, parts = std::min<size_t>(n, 2);
        const uint32_t tick = (uint32_t)(int64_t)std::llround(tb[0] * 16.0);
        const double halfDiag = std::hypot(0.5 * P.tw + std::abs(P.winDx) / P.bin, 0.5 * P.th + std::abs(P.winDy) / P.bin);
        const double cosM = std::cos(std::min(std::acos(P.mirrorCosCull(halfDiag / P.focalPx())) + 0.2, 3.1)); // (+ a lamp's own spread)
        for (size_t k = 0; k < parts; ++k)
        {
            const double t0 = tb[n * k / parts], t1 = tb[n * (k + 1) / parts], tm = 0.5 * (t0 + t1);
            const Basis b0 = P.basisAt(t0), b1 = P.basisAt(t1);
            const ObsFrame f0 = obsFrameAt(P.obsU, P.obsR, t0), f1 = obsFrameAt(P.obsU, P.obsR, t1), fm = obsFrameAt(P.obsU, P.obsR, tm);
            const glm::dmat3 mask = P.sceneMaskAt(tm);
            for (const City::Mirrored &L : C.mirrored)
            {
                // Its mirror image: as far under the water as the light stands over it, H = the eye's height over the water.
                const double H = P.mirrorH, zl = L.enu.z * L.range;
                const glm::dvec3 m = glm::normalize(glm::dvec3(L.enu.x * L.range, L.enu.y * L.range,
                                                               -2.0 * H - zl - (L.range * L.range) / satphot::kEarthRadiusM));
                if (glm::dot(fromEnuC(fm, m), 0.5 * (b0.z + b1.z)) < cosM) continue;
                const double el[3] = {L.rate[0] * (t1 - t0), L.rate[1] * (t1 - t0), L.rate[2] * (t1 - t0)};
                // (in the middle's frame, as the satellites': the ground carries the light with the eye)
                const glm::dvec3 p0 = fm.obsEci + fromEnuC(f0, L.enu) * L.range, p1 = fm.obsEci + fromEnuC(f1, L.enu) * L.range;
                P.mirrorEmit(b0, b1, fm, mask, p0, p1, false, el, t1 - t0, P.extinction ? P.mirrorExtK : 0.0, L.seed + tick * 131u + (uint32_t)k,
                             L.shore);
            }
        }
    }
    // The lights over one batch of sub-step boundaries: ground-fixed, so each light's sensor position follows the
    // observer's frame through the sensor's axes; one splat when it stays put, else one swept segment per sub-step.
    static void emit(PhotoState &P, City &C, const std::vector<double> &tb)
    {
        const size_t n = tb.size() - 1;
        if (n >= 1 && !C.mirrored.empty()) emitMirrored(P, C, tb);
        if (n < 1 || C.lights.empty()) return;
        std::vector<Basis> B(n + 1);
        std::vector<ObsFrame> F(n + 1);
        for (size_t j = 0; j <= n; ++j)
        {
            B[j] = P.basisAt(tb[j]);
            F[j] = obsFrameAt(P.obsU, P.obsR, tb[j]);
        }
        const double f = P.focalPx();
        const double halfDiag = std::hypot(0.5 * P.tw + std::abs(P.winDx) / P.bin, 0.5 * P.th + std::abs(P.winDy) / P.bin);
        const double cosField = std::cos(std::min(std::atan(halfDiag / f) + 0.5 * kRadP, 87.0 * kRadP));
        const double total = tb[n] - tb[0];
        for (const City::Light &L : C.lights)
        {
            const glm::dvec3 e0 = fromEnuC(F[0], L.enu), en = fromEnuC(F[n], L.enu);
            if (glm::dot(e0, B[0].z) < cosField && glm::dot(en, B[n].z) < cosField) continue;
            double xa, ya, xb, yb;
            if (!P.pixelOf(B[0], e0, xa, ya) || !P.pixelOf(B[n], en, xb, yb)) continue;
            const size_t before = P.queue.size();
            if (n == 1 || std::abs(xb - xa) + std::abs(yb - ya) < 0.05)
            {
                const double el[3] = {L.rate[0] * total, L.rate[1] * total, L.rate[2] * total};
                P.pushInst(xa, ya, xb, yb, el, total);
            }
            else
            {
                double x0 = xa, y0 = ya;
                for (size_t j = 0; j < n; ++j)
                {
                    double x1, y1;
                    if (!P.pixelOf(B[j + 1], fromEnuC(F[j + 1], L.enu), x1, y1)) break;
                    const double dt = tb[j + 1] - tb[j];
                    const double el[3] = {L.rate[0] * dt, L.rate[1] * dt, L.rate[2] * dt};
                    P.pushInst(x0, y0, x1, y1, el, dt);
                    x0 = x1;
                    y0 = y1;
                }
            }
            C.instances += P.queue.size() - before;
        }
    }

    void addBatch(SatelliteSim &sim, SourceBatch &b) override
    {
        PhotoState &P = *sim.photo_;
        if (!P.city || P.city->st == City::St::Off) return;
        City &C = *P.city;
        if (!P.sceneOwnsSky())
        {
            C.st = City::St::Off;
            C.status = "off (the scene render did not come)";
            C.backlog.clear();
            return;
        }
        if (C.kept && !P.sceneReused())
        {
            C.lights.clear();
            C.mirrored.clear();
            C.records = C.overflow = C.hidden = C.dimmed = C.clouded = 0;
            C.levels = 0;
            C.st = City::St::Want; // a new render: its terrain and clouds decide again which lights are seen
        }
        C.kept = false;
        P.mirrorExtK = (double)sim.extinctionCoeff;
        if (C.st == City::St::Ready) emit(P, C, b.tb);
        else C.backlog.push_back(b.tb);
    }

    // One dispatch per exposure, at its first batch: the levels of city_sprites.comp's lattice at the render's pixel.
    void recordBatch(SatelliteSim &sim, const std::vector<double> &tb, VkCommandBuffer cmd, VulkanContext &ctx,
                     const SatOrbitPC &livePc) override
    {
        (void)tb, (void)livePc;
        PhotoState &P = *sim.photo_;
        if (!P.city || P.city->st != City::St::Want) return;
        City &C = *P.city;
        if (!C.ensureGpu(sim, ctx) || sim.citySpriteDescSet == VK_NULL_HANDLE)
        {
            C.st = City::St::Off;
            C.status = "off (no pipeline)";
            C.backlog.clear();
            return;
        }
        C.pixAng = P.sceneGroundPixAng();
        if (C.pixAng <= 0.0)
        {
            C.st = City::St::Off;
            C.status = "off (the scene render did not come)";
            C.backlog.clear();
            return;
        }
        vkCmdFillBuffer(cmd, C.out, 0, kCityHeader, 0u);
        VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 1, &mb, 0, nullptr, 0, nullptr);
        const VkDescriptorSet sets[2] = {sim.citySpriteDescSet, C.set};
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, C.pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, C.layout, 0, 2, sets, 0, nullptr);
        if (SAT_TERRAIN_STREAM && sim.tcSupported)
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, C.layout, 2, 1, &sim.tcSet, 0, nullptr);
        CitySpritePC cpc{};
        cpc.obsECEFDir = glm::vec4(glm::vec3(sim.obsDir), 0.0f);
        cpc.gain = 1.0f;
        cpc.nightF = 1.0f;
        cpc.capacity = kCityCap;
        cpc.pixAng = (float)C.pixAng;
        cpc.startFootM = sim.citySpriteStartFootM;
        // The eye's levels (SatelliteSim.cpp, the city_sprites dispatch), at the render's pixel: a level that ends
        // inside 1.5 x the nearest range a light can qualify at is skipped.
        C.startM = std::clamp((double)sim.citySpriteStartFootM / std::max(5.0 * C.pixAng, 1e-6), 500.0, 400000.0);
        double s2 = 0.0, hW = 0.0;
        const bool mir = P.wantMirror && sim.waterPointsOn && P.sceneWaterLand && P.sceneHasWater(s2, hW);
        float prevR = 0.0f, prevAny = 0.0f;
        bool prevOn = false;
        for (int lv = 0; lv < kCitySpriteLevels; ++lv)
        {
            cpc.cellM = 64.0f * float(1 << lv);
            cpc.halfCells = lv == kCitySpriteLevels - 1 ? 250 : 125;
            cpc.radiusM = cpc.cellM * (float)cpc.halfCells;
            const bool on = cpc.radiusM >= 1.5f * (float)C.startM;
            cpc.innerM = prevOn ? prevR : 0.0f;
            prevR = cpc.radiusM;
            prevOn = on;
            if (!on && !mir) continue;
            cpc.lampMix.z = !mir ? 0.0f : on ? 1.0f : 2.0f;
            cpc.lampMix.w = prevAny;
            prevAny = cpc.radiusM;
            ++C.levels;
            vkCmdPushConstants(cmd, C.layout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cpc), &cpc);
            const uint32_t groups = (uint32_t)(2 * cpc.halfCells + 15) / 16;
            vkCmdDispatch(cmd, groups, groups, 1);
        }
        mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        mb.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 1, &mb, 0, nullptr, 0, nullptr);
        VkBufferCopy region{0, 0, kCityHeader + (VkDeviceSize)kCityCap * sizeof(CityRec)};
        vkCmdCopyBuffer(cmd, C.out, ctx.readbackBuffer(C.rb), 1, &region);
        C.slot = ctx.frameSlot;
        C.st = City::St::Dispatched;
        C.status = "dispatched";
    }

    // The records, a frame cycle later: each light's electrons per second per band at the sensor.
    void collect(SatelliteSim &sim, VulkanContext &ctx) override
    {
        PhotoState &P = *sim.photo_;
        if (!P.city || P.city->st != City::St::Dispatched || ctx.frameSlot != P.city->slot) return;
        City &C = *P.city;
        if (C.serial != P.serial || !C.rbMap)
        {
            C.st = City::St::Off;
            return;
        }
        const uint32_t count = *static_cast<const uint32_t *>(C.rbMap);
        const uint32_t nRec = std::min(count, kCityCap);
        C.records = nRec;
        C.overflow = count - nRec;
        const CityRec *recs = reinterpret_cast<const CityRec *>(static_cast<const uint8_t *>(C.rbMap) + kCityHeader);
        const photo::Instrument &I = P.cur();
        const int nb = P.bands();
        P.skyColourRefresh(sim);
        // The lamps: the place's mix (lampMixAt at the observer, as the skyglow's colour), each light one lamp drawn
        // by its share of the light; its colour seen directly, daylight-balanced, luminance 1.
        photo::LampMix mix;
        mix.led = P.skyLampLed;
        mix.cool = P.skyLampCool;
        mix.real = (double)sim.cityLampColour;
        double share[4], lampRgb[4][3];
        photo::cityLampShares(mix, share);
        for (int k = 0; k < 4; ++k) photo::cityLampRgb(k, lampRgb[k]);
        const double gain = C.night * C.altShare;
        C.lights.clear();
        C.lights.reserve(nRec);
        C.mirrored.clear();
        C.mirrorSeen = 0;
        double nearest = 1e30;
        int lamp = 0;
        // A light's rate per band from its luminance x area, x what the path lets through.
        auto rates = [&](const CityRec &r, double carry, double range, double vis, double rate[3]) {
            const double flux = carry * kCityU / (range * range) * std::exp(-(double)r.light.y / kAirScaleM) * gain * vis;
            if (!(flux > 0.0)) return 99.0;
            const double m = SatelliteSim::kPhotoSceneUnitMag - 2.5 * std::log10(flux * kArcsecPerRadP * kArcsecPerRadP);
            lamp = 0; // the first lamp whose cumulative share passes the light's draw
            for (double acc = share[0]; lamp < 3 && (double)r.light.z >= acc; acc += share[++lamp]) {}
            for (int b = 0; b < 3; ++b)
                rate[b] = b < nb ? I.pointElectronsPerSec(m, b) * P.sunFac[b] * (nb >= 3 ? lampRgb[lamp][b] : 1.0) : 0.0;
            return m;
        };
        double mirrorSum = 0.0;
        auto mirrorWeight = [](const CityRec &r) {
            return (double)r.light.w * (double)r.shore.y / ((double)r.dirRange.w * (double)r.dirRange.w) * std::exp(-(double)r.light.y / kAirScaleM);
        };
        for (uint32_t i = 0; i < nRec; ++i)
            if (recs[i].light.w > 0.0f && recs[i].dirRange.w > 0.0f) mirrorSum += mirrorWeight(recs[i]);
        for (uint32_t i = 0; i < nRec; ++i)
        {
            const CityRec &r = recs[i];
            const double range = (double)r.dirRange.w;
            if (!(range > 0.0) || !(r.light.x > 0.0f || r.light.w > 0.0f)) continue;
            const glm::dvec3 enu = glm::normalize(glm::dvec3(r.dirRange.x, r.dirRange.y, r.dirRange.z));
            double cloudT = 1.0;
            double vis = P.sceneGroundVisible(enu, range, &cloudT);
            if (r.light.w > 0.0f && vis * cloudT > 0.0)
            {
                ++C.mirrorSeen;
                uint32_t id; // the light's own: its place in the world is not in the record, its lamp draw is as good
                std::memcpy(&id, &r.light.z, 4);
                id = id * 2654435761u ^ (id >> 15);
                const double keep = std::min(kMirrorKeep * mirrorWeight(r) / mirrorSum, 1.0);
                if (((double)(id >> 8) + 0.5) / 16777216.0 < keep)
                {
                    City::Mirrored M;
                    M.enu = enu;
                    M.range = range;
                    M.shore = std::clamp((double)r.shore.x, 0.0, 1.0);
                    M.seed = id;
                    if (rates(r, (double)r.light.w, range, vis * cloudT / keep, M.rate) < 98.0) C.mirrored.push_back(M);
                }
            }
            if (!(r.light.x > 0.0f)) continue;
            if (vis <= 0.0)
            {
                ++C.hidden;
                continue;
            }
            if (vis < 1.0) ++C.dimmed;
            // The cloud and fog in front of it, as the ground beside it (the points poked through thick cloud).
            if (cloudT < 0.02)
            {
                ++C.clouded;
                continue;
            }
            vis *= cloudT;
            City::Light L;
            L.enu = enu;
            const double m = rates(r, (double)r.light.x, range, vis, L.rate);
            if (m > 98.0) continue;
            for (int b = 0; b < 3; ++b) C.ePerS[b] += L.rate[b];
            C.brightestV = std::min(C.brightestV, m);
            nearest = std::min(nearest, range);
            C.lights.push_back(L);
        }
        C.nearestM = nearest < 1e29 ? nearest : 0.0;
        C.st = City::St::Ready;
        C.status = "ready";
        for (const std::vector<double> &tb : C.backlog) emit(P, C, tb);
        C.backlog.clear();
    }
    bool pending(SatelliteSim &sim) const override
    {
        const PhotoState &P = *sim.photo_;
        return P.city && P.city->st == City::St::Dispatched;
    }
};

void SatelliteSim::PhotoState::registerCitySources()
{
    static bool registered = false;
    if (registered) return;
    registered = true;
    satphoto::registerSourceProvider(std::make_shared<CitySource>());
}

nlohmann::json SatelliteSim::PhotoState::cityJson() const
{
    nlohmann::json j;
    j["want"] = wantCity;
    if (!city)
    {
        j["status"] = "no exposure yet";
        return j;
    }
    const City &C = *city;
    j["status"] = C.status;
    j["records"] = C.records;
    j["overflow"] = C.overflow;
    j["lights"] = C.lights.size();
    j["mirrored"] = C.mirrored.size(); // drawn in water, of mirror_seen it sees
    j["mirror_seen"] = C.mirrorSeen;
    j["behind_terrain"] = C.hidden;
    j["partly_hidden"] = C.dimmed;
    j["behind_cloud"] = C.clouded; // (the clouds let under 2 % of it through)
    j["levels"] = C.levels;
    j["render_rad_per_px"] = C.pixAng;
    j["start_range_m"] = C.startM;
    j["nearest_m"] = C.nearestM;
    j["night"] = C.night;
    j["altitude_share"] = C.altShare;
    j["brightest_mag"] = C.brightestV < 98.0 ? nlohmann::json(C.brightestV) : nlohmann::json(); // in the Sun's colour (V)
    j["e_per_s_all"] = {C.ePerS[0], C.ePerS[1], C.ePerS[2]}; // every light, in the field or not
    j["instances"] = C.instances;
    return j;
}
