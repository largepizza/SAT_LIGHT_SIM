// Dispersed high-altitude rocket exhaust shell (2026-12-01, issue_20261201_195523, Route A hybrid plume architecture):
// Aged high-altitude launch exhaust (stratospheric/mesospheric trails 38-108 km and dispersed upper-stage vacuum bells
// 92-240 km) hands off smoothly from the 3D Gaussian list (age 75-180 s) into two curved-Earth 2.5D tangent-plane maps
// splatted from the un-decimated wind-sheared parcel polyline. shaders/plume_shell.comp integrates curved rays through
// both bands with exact truncated-Gaussian vertical erf integration, Earth-fixed cirrus/gravity-wave filaments
// (cv2ShapeTex), and ice Mie optics (plumeMieTex), compositing onto targetA / targetB after nlc_shell.comp.
//
// Kept modular around PlumeShellRibbon / splatBand so future multi-altitude dispersed aerosol layers (e.g. wildfire
// pyrocumulus / stratospheric smoke) can share the same 2.5D curved-Earth shell pattern.
// docs/subsystems/launches.md "Dispersed high-altitude plume shell".

#include "SatelliteSim.h"
#include "../VulkanContext.h"
#include "../FrameProfile.h"
#include "../Log.h"
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

namespace
{
constexpr double kRePS = 6371000.0;
constexpr double kPiPS = 3.14159265358979323846;

struct BandSplatCfg
{
    double hMin = 25000.0, hMax = 120000.0;
    double defaultZ = 75000.0, defaultSz = 3000.0;
    double minSz = 1000.0, maxSz = 18000.0;
    double hTopHoriz = 125000.0;
};

struct BandResult
{
    bool active = false;
    float cx = 0.0f, cy = 0.0f, half = 300000.0f;
    float botM = 30000.0f, topM = 115000.0f;
    float maxTau = 0.0f;
    int ribbons = 0;
};

struct PlaneRibbon
{
    glm::dvec2 c, a, b;
    double sA, sB, peak, zM, sZ, ageN;
};
} // namespace

void SatelliteSim::createPlumeShell(VulkanContext &ctx)
{
    const VkDevice dev = ctx.device;
    const VkDeviceSize sz =
        kPlumeShellHeader + (VkDeviceSize)kPlumeShellBands * kPlumeShellRes * kPlumeShellRes * sizeof(glm::vec4);
    plumeShellMapped =
        createMirrored(ctx, sz, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, plumeShellBuf, plumeShellMem, false, "plumeShell");
    if (plumeShellMapped)
        std::memset(plumeShellMapped, 0, (size_t)sz);

    const VkDescriptorType kTypes[6] = {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,         VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
                                        VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,          VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                                        VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER};
    VkDescriptorSetLayoutBinding b[6];
    for (uint32_t i = 0; i < 6; ++i)
        b[i] = {i, kTypes[i], 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 6;
    li.pBindings = b;
    vkCreateDescriptorSetLayout(dev, &li, nullptr, &plumeShellDescLayout);

    VkDescriptorPoolSize ps[3] = {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1},
                                  {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 2},
                                  {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 3}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets = 1;
    pi.poolSizeCount = 3;
    pi.pPoolSizes = ps;
    vkCreateDescriptorPool(dev, &pi, nullptr, &plumeShellDescPool);

    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = plumeShellDescPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts = &plumeShellDescLayout;
    vkAllocateDescriptorSets(dev, &ai, &plumeShellDescSet);

    VkPushConstantRange pcr{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(CloudMarchPC)};
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pli.setLayoutCount = 1;
    pli.pSetLayouts = &plumeShellDescLayout;
    pli.pushConstantRangeCount = 1;
    pli.pPushConstantRanges = &pcr;
    vkCreatePipelineLayout(dev, &pli, nullptr, &plumeShellPipeLayout);

    const std::string err = buildPlumeShellPipeline(ctx, "");
    if (!err.empty())
        Log::line("init: WARNING plume_shell pipeline: " + err + " (dispersed plume shell off)");
    writePlumeShellDescriptors(ctx);
}

std::string SatelliteSim::buildPlumeShellPipeline(VulkanContext &ctx, const std::string &spv)
{
    VkShaderModule mod = VK_NULL_HANDLE;
    try
    {
        mod = ctx.loadShader(spv.empty() ? std::string("shaders/plume_shell.comp.spv") : spv);
    }
    catch (const std::exception &ex)
    {
        return ex.what();
    }
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_COMPUTE_BIT, mod, "main",
                nullptr};
    ci.layout = plumeShellPipeLayout;
    VkPipeline p = VK_NULL_HANDLE;
    const VkResult r = vkCreateComputePipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &p);
    vkDestroyShaderModule(ctx.device, mod, nullptr);
    if (r != VK_SUCCESS)
        return "pipeline creation failed";
    if (plumeShellPipe != VK_NULL_HANDLE)
        vkDestroyPipeline(ctx.device, plumeShellPipe, nullptr);
    plumeShellPipe = p;
    return "";
}

void SatelliteSim::writePlumeShellDescriptors(VulkanContext &ctx)
{
    VkImageView shV = cv2ShapeView ? cv2ShapeView : cv2ShapeActiveView();
    if (!plumeShellDescSet || !cloudMarchTargetAView || !sceneDepthView || !plumeMieView || !shV)
        return;
    VkDescriptorBufferInfo bufI{plumeShellBuf, 0, VK_WHOLE_SIZE};
    VkDescriptorImageInfo tA{VK_NULL_HANDLE, cloudMarchTargetAView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo tB{VK_NULL_HANDLE, cloudMarchTargetBView, VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorImageInfo depth{sceneDepthSampler, sceneDepthView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo mie{cv2ClampSampler, plumeMieView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo shape{cv2RepeatSampler, shV,
                                shV == cv2BvDummyView ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    auto W = [&](uint32_t bind, VkDescriptorType t, const VkDescriptorImageInfo *ii, const VkDescriptorBufferInfo *bi) {
        return VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, plumeShellDescSet, bind, 0, 1, t, ii, bi,
                                    nullptr};
    };
    VkWriteDescriptorSet w[6] = {W(0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &bufI),
                                 W(1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &tA, nullptr),
                                 W(2, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, &tB, nullptr),
                                 W(3, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &depth, nullptr),
                                 W(4, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &mie, nullptr),
                                 W(5, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, &shape, nullptr)};
    frameSafeUpdateDescriptorSets(ctx.device, 6, w, 0, nullptr);
}

void SatelliteSim::plumeShellBegin()
{
    plumeShellRibbons.clear();
}

void SatelliteSim::plumeShellBuild(const glm::dvec3 &upIn, double simTimeS, double dayness, double nightBoost,
                                   double vacNightBoost)
{
    FPROF_SCOPE("plumeShellBuild");
    const auto t0 = std::chrono::steady_clock::now();
    plumeShellAny = false;
    plumeShellBandMask = 0u;
    plumeShellMaxTau[0] = plumeShellMaxTau[1] = 0.0f;
    plumeShellHalfKm[0] = plumeShellHalfKm[1] = 0.0f;
    plumeShellRibbonsDrawn = 0;

    if (!plumeShellMapped)
        return;

    uint32_t *hdr = static_cast<uint32_t *>(plumeShellMapped);
    float *hf = static_cast<float *>(plumeShellMapped);
    constexpr uint32_t kGridRes = 128; // matches kSmokeLayerRes (fast CPU splat < 1 ms; fine detail from shapeTex)
    const int W = (int)kGridRes;
    hdr[0] = kGridRes;
    hdr[1] = kGridRes;
    hdr[2] = 0u;
    hdr[3] = plumeMieActive() ? 1u : 0u;

    const bool on = plumeShellOn && launchesEnabled && launchPlumeGain > 0.0f && launchPlumesDrawn() &&
                    plumeShellPipe != VK_NULL_HANDLE && !plumeShellRibbons.empty();
    if (!on)
    {
        if (ctx_)
            ctx_->mirrorDirty(plumeShellMapped, 0, kPlumeShellHeader);
        plumeShellBuildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        return;
    }

    const glm::dvec3 up = glm::normalize(upIn);
    const glm::dvec3 E = glm::normalize(glm::cross(glm::dvec3(0, 0, 1), up) + glm::dvec3(1e-12, 0, 0));
    const glm::dvec3 N = glm::cross(up, E);
    const double hEye = std::max((double)obsEyeRadiusM() - kRePS, 0.0);

    glm::vec4 *texBase = reinterpret_cast<glm::vec4 *>(static_cast<char *>(plumeShellMapped) + kPlumeShellHeader);
    const size_t bandElems = (size_t)W * W;

    static constexpr BandSplatCfg kBand0Cfg{40000.0, 118000.0, 78000.0, 4200.0, 2600.0, 18000.0, 125000.0};
    static constexpr BandSplatCfg kBand1Cfg{88000.0, 240000.0, 135000.0, 15000.0, 4500.0, 32000.0, 260000.0};

    auto splatBand = [&](int bandIdx, const BandSplatCfg &cfg, glm::vec4 *outTex) -> BandResult {
        BandResult res;
        res.botM = (float)cfg.hMax;
        res.topM = (float)cfg.hMin;

        // Fixed wide horizon cutoff (independent of observer altitude hEye, as smokeLayerBuild:271) so climbing
        // vertically never culls/unculls distant plumes or resizes the map texel footprint.
        constexpr double cosMin = 0.25; // ~75.5 deg arc
        constexpr double rMax = kRePS * 3.87298; // R * tan(acos(0.25))

        static thread_local std::vector<PlaneRibbon> pr;
        pr.clear();
        pr.reserve(plumeShellRibbons.size());

        double minX = 1e30, maxX = -1e30, minY = 1e30, maxY = -1e30;
        for (const PlumeShellRibbon &R : plumeShellRibbons)
        {
            const glm::dvec3 mid = 0.5 * (R.p0 + R.p1);
            const double rMid = glm::length(mid);
            if (rMid < kRePS * 0.5)
                continue;
            const double hM = rMid - kRePS;
            const double band1W = glm::smoothstep(92000.0, 108000.0, hM);
            const double wBand = bandIdx == 0 ? (1.0 - band1W) : band1W;
            const double sigBand = R.Sigma * wBand;
            if (sigBand <= 1.0)
                continue;

            const glm::dvec3 u = mid / rMid;
            const double cu = glm::dot(u, up);
            if (cu < cosMin)
                continue;

            const double r0 = glm::length(R.p0), r1 = glm::length(R.p1);
            const glm::dvec3 u0 = R.p0 / std::max(r0, 1.0);
            const glm::dvec3 u1 = R.p1 / std::max(r1, 1.0);
            const double c0 = std::max(glm::dot(u0, up), 0.15);
            const double c1 = std::max(glm::dot(u1, up), 0.15);
            const glm::dvec2 g0 = glm::dvec2(glm::dot(u0, E), glm::dot(u0, N)) * (kRePS / c0);
            const glm::dvec2 g1 = glm::dvec2(glm::dot(u1, E), glm::dot(u1, N)) * (kRePS / c1);
            const glm::dvec2 gc = 0.5 * (g0 + g1);
            const glm::dvec2 dg = g1 - g0;
            const double dgl = glm::length(dg);

            const glm::dvec3 seg = R.p1 - R.p0;
            const double dh = std::abs(r1 - r0);
            const double horizLen = glm::length(seg - glm::dot(seg, u) * u);
            const double sP = std::max(R.sP, 500.0);
            const double sA_sph = std::sqrt(sP * sP + 0.25 * horizLen * horizLen);
            const double sB_sph = sP;

            const double st = 1.0 / std::max(cu, 0.2);
            const double sA_pl = std::sqrt((sP * st) * (sP * st) + 0.25 * dgl * dgl);
            const double sB_pl = sP * st;

            double sZBase = R.sZ;
            if (bandIdx == 0)
            {
                // Gentle mesospheric stratification (3.2-5.5 km sigma = ~7.5-13 km FWHM) so oblique views read as
                // soft continuous layers rather than thin UFO saucers.
                const double stratW = glm::smoothstep(60000.0, 80000.0, hM) *
                                      (1.0 - glm::smoothstep(98000.0, 118000.0, hM)) *
                                      glm::smoothstep(150.0, 540.0, R.age);
                sZBase = glm::mix(sZBase, std::clamp(sZBase, 3200.0, 5500.0), stratW);
            }
            else
            {
                sZBase = std::clamp(sZBase, 4500.0, 30000.0);
            }
            const double sZ = std::clamp(std::sqrt(sZBase * sZBase + (0.35 * dh) * (0.35 * dh)), cfg.minSz, cfg.maxSz);

            PlaneRibbon q;
            q.c = gc;
            q.a = dgl > 1.0 ? dg / dgl : glm::dvec2(1.0, 0.0);
            q.b = glm::dvec2(-q.a.y, q.a.x);
            q.sA = sA_pl;
            q.sB = sB_pl;
            q.peak = sigBand / (2.0 * kPiPS * sA_sph * sB_sph);
            if (q.peak < 5e-5)
                continue;
            q.zM = std::clamp(hM, cfg.hMin, cfg.hMax);
            q.sZ = sZ;
            q.ageN = glm::clamp((R.age - 60.0) / 840.0, 0.0, 1.0);
            pr.push_back(q);

            const double pad = 4.2 * std::max(q.sA, q.sB);
            minX = std::min(minX, std::max(q.c.x - pad, -rMax));
            maxX = std::max(maxX, std::min(q.c.x + pad, rMax));
            minY = std::min(minY, std::max(q.c.y - pad, -rMax));
            maxY = std::max(maxY, std::min(q.c.y + pad, rMax));
        }

        res.ribbons = (int)pr.size();
        if (pr.empty() || maxX <= minX || maxY <= minY)
        {
            for (int k = 0; k < W * W; ++k)
                outTex[k] = glm::vec4(0.0f, (float)cfg.defaultZ, (float)cfg.defaultSz, 0.0f);
            return res;
        }

        const double cx = 0.5 * (minX + maxX);
        const double cy = 0.5 * (minY + maxY);
        const double half = std::clamp(0.5 * std::max(maxX - minX, maxY - minY), 100e3, rMax);
        const double tx = 2.0 * half / W;

        for (PlaneRibbon &q : pr)
        {
            const double a0 = q.sA, b0 = q.sB;
            q.sA = std::max(q.sA, 1.5 * tx);
            q.sB = std::max(q.sB, 1.5 * tx);
            q.peak *= (a0 * b0) / (q.sA * q.sB);
        }

        static thread_local std::vector<float> sT, sZ1, sZ2, sAge;
        const size_t N2 = (size_t)W * W;
        sT.assign(N2, 0.0f);
        sZ1.assign(N2, 0.0f);
        sZ2.assign(N2, 0.0f);
        sAge.assign(N2, 0.0f);

        const double ox = cx - half, oy = cy - half;
        // 4.0 sigma cutoff on Band 1 (upper vacuum bells) eliminates any visible contour even under night boost;
        // 3.5 sigma on Band 0 keeps CPU splat fast with smooth zero-step tails.
        const double cutSig = bandIdx == 1 ? 4.0 : 3.5;
        const double cutE = 0.5 * cutSig * cutSig;
        const double cutSub = std::exp(-cutE);
        for (const PlaneRibbon &q : pr)
        {
            const double R = cutSig * std::max(q.sA, q.sB);
            const int i0 = std::max(0, (int)std::floor((q.c.x - R - ox) / tx));
            const int i1 = std::min(W - 1, (int)std::ceil((q.c.x + R - ox) / tx));
            const int j0 = std::max(0, (int)std::floor((q.c.y - R - oy) / tx));
            const int j1 = std::min(W - 1, (int)std::ceil((q.c.y + R - oy) / tx));
            if (i0 > i1 || j0 > j1)
                continue;
            const double ia = 1.0 / (q.sA * q.sA), ib = 1.0 / (q.sB * q.sB);
            const double z2 = q.sZ * q.sZ + q.zM * q.zM;
            for (int j = j0; j <= j1; ++j)
            {
                const double py = oy + (j + 0.5) * tx - q.c.y;
                const size_t row = (size_t)j * W;
                for (int i = i0; i <= i1; ++i)
                {
                    const double px = ox + (i + 0.5) * tx - q.c.x;
                    const double u = px * q.a.x + py * q.a.y;
                    const double v = px * q.b.x + py * q.b.y;
                    const double e = 0.5 * (u * u * ia + v * v * ib);
                    if (e > cutE)
                        continue;
                    const double w = q.peak * (std::exp(-e) - cutSub);
                    const size_t k = row + (size_t)i;
                    sT[k] += (float)w;
                    sZ1[k] += (float)(w * q.zM);
                    sZ2[k] += (float)(w * z2);
                    sAge[k] += (float)(w * q.ageN);
                }
            }
        }

        double maxTau = 0.0, bot = cfg.hMax, top = cfg.hMin;
        for (size_t k = 0; k < N2; ++k)
        {
            const double t = sT[k];
            if (!(t > 1e-6))
            {
                outTex[k] = glm::vec4(0.0f, (float)cfg.defaultZ, (float)cfg.defaultSz, 0.0f);
                continue;
            }
            const double zm = std::clamp((double)sZ1[k] / t, cfg.hMin, cfg.hMax);
            const double sz = std::clamp(std::sqrt(std::max((double)sZ2[k] / t - zm * zm, cfg.minSz * cfg.minSz)),
                                         cfg.minSz, cfg.maxSz);
            const double ageN = std::clamp((double)sAge[k] / t, 0.0, 1.0);
            outTex[k] = glm::vec4((float)t, (float)zm, (float)sz, (float)ageN);
            maxTau = std::max(maxTau, t);
            if (t > 1e-5)
            {
                bot = std::min(bot, std::max(zm - 3.2 * sz, 20000.0));
                top = std::max(top, std::min(zm + 3.2 * sz, cfg.hMax + 35000.0));
            }
        }

        res.active = maxTau > 1e-5 && top > bot + 500.0;
        res.cx = (float)cx;
        res.cy = (float)cy;
        res.half = (float)half;
        res.botM = (float)bot;
        res.topM = (float)top;
        res.maxTau = (float)maxTau;
        return res;
    };

    const BandResult r0 = splatBand(0, kBand0Cfg, texBase);
    const BandResult r1 = splatBand(1, kBand1Cfg, texBase + bandElems);

    const uint32_t mask = (r0.active ? 1u : 0u) | (r1.active ? 2u : 0u);
    plumeShellBandMask = mask;
    plumeShellAny = mask != 0u;
    plumeShellMaxTau[0] = r0.maxTau;
    plumeShellMaxTau[1] = r1.maxTau;
    plumeShellHalfKm[0] = r0.half * 0.001f;
    plumeShellHalfKm[1] = r1.half * 0.001f;
    plumeShellRibbonsDrawn = r0.ribbons + r1.ribbons;

    hdr[2] = mask;
    // band0: xy center, z half, w topM
    hf[4] = r0.cx;
    hf[5] = r0.cy;
    hf[6] = r0.half;
    hf[7] = r0.topM;
    // band1: xy center, z half, w topM
    hf[8] = r1.cx;
    hf[9] = r1.cy;
    hf[10] = r1.half;
    hf[11] = r1.topM;
    // altLim: x band0 botM, y band1 botM, z extinctionCoeff, w unused
    hf[12] = r0.botM;
    hf[13] = r1.botM;
    hf[14] = extinctionCoeff;
    hf[15] = 0.0f;
    // opt: x nightBoost, y dayness, z kVacNightBoost, w launchPlumeBright
    hf[16] = (float)nightBoost;
    hf[17] = (float)dayness;
    hf[18] = (float)vacNightBoost;
    hf[19] = std::max(launchPlumeBright, 0.0f);
    // fib: xy wind drift (wrapped at 102400 km, deterministic in simTimeS), z fibreStrength, w iridescence
    auto wrapM = [](double v) { return (float)(v - 1.024e8 * std::floor(v / 1.024e8)); };
    hf[20] = wrapM(28.0 * simTimeS);
    hf[21] = wrapM(7.0 * simTimeS);
    hf[22] = std::max(nlcFibres, 0.0f);
    hf[23] = std::max(plumeIridescence, 0.0f);
    for (int i = 24; i < 32; ++i)
        hf[i] = 0.0f;

    if (ctx_)
    {
        const VkDeviceSize dirty =
            plumeShellAny ? kPlumeShellHeader + (VkDeviceSize)kPlumeShellBands * bandElems * sizeof(glm::vec4)
                          : kPlumeShellHeader;
        ctx_->mirrorDirty(plumeShellMapped, 0, dirty);
    }
    plumeShellBuildMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

void SatelliteSim::recordPlumeShell(VkCommandBuffer cmd, const CloudMarchPC &cpc)
{
    if (!plumeShellPipe || !plumeShellAny || !plumeShellOn || !launchesEnabled || !launchPlumesDrawn())
        return;
    FPROF_SCOPE("plumeShell.record");
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &mb, 0,
                         nullptr, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, plumeShellPipe);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, plumeShellPipeLayout, 0, 1, &plumeShellDescSet, 0,
                            nullptr);
    vkCmdPushConstants(cmd, plumeShellPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(cpc), &cpc);
    vkCmdDispatch(cmd, (computeCloudExtentBuilt.width + 7) / 8, (computeCloudExtentBuilt.height + 7) / 8, 1);
}

void SatelliteSim::destroyPlumeShell(VkDevice dev)
{
    if (plumeShellPipe)
        vkDestroyPipeline(dev, plumeShellPipe, nullptr);
    if (plumeShellPipeLayout)
        vkDestroyPipelineLayout(dev, plumeShellPipeLayout, nullptr);
    if (plumeShellDescPool)
        vkDestroyDescriptorPool(dev, plumeShellDescPool, nullptr);
    if (plumeShellDescLayout)
        vkDestroyDescriptorSetLayout(dev, plumeShellDescLayout, nullptr);
    plumeShellPipe = VK_NULL_HANDLE;
    plumeShellPipeLayout = VK_NULL_HANDLE;
    plumeShellDescPool = VK_NULL_HANDLE;
    plumeShellDescLayout = VK_NULL_HANDLE;
    plumeShellDescSet = VK_NULL_HANDLE;
    if (plumeShellBuf != VK_NULL_HANDLE)
    {
        vkDestroyBuffer(dev, plumeShellBuf, nullptr);
        vmaFreeMem(dev, plumeShellMem, nullptr);
        plumeShellBuf = VK_NULL_HANDLE;
        plumeShellMem = VK_NULL_HANDLE;
        plumeShellMapped = nullptr;
    }
}
