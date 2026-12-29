// Orbit lines (2026-11-30): a ring per orbital plane of every constellation whose "Orbits" toggle is on, plus two
// reference circles (the terminator, the equator), drawn in the main pass after the points (orbit_line.vert / .frag).
//
// The rings come from buildOrbits() itself (ConstellationConfig::rings: one per plane, as the satellites were
// placed), so a line cannot disagree with its satellites. A sun-synchronous ring's node advances in the vertex
// shader at kSSOPrecRate from the same anchor the satellites use (the first build's mean Sun), which is what the
// feature is for: over a year the two sun-synchronous bands swing against the terminator circle by the Sun's
// declination, and the line shows it at any time scale.
//
// Cost: nothing while no line is on (no buffer write, no draw). On: one 32-byte instance per ring and one instanced
// line-strip draw; 8192 rings at most (kMaxOrbitRings), a constellation's past that are dropped.
#include "SatelliteSim.h"
#include "SatPhotometry.h"
#include "../Log.h"
#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <stdexcept>

namespace
{
constexpr double kPiD = 3.14159265358979323846;
constexpr double kSsoRate = 2.0 * kPiD / (365.25 * 86400.0); // rad/s: sat_orbit.comp's, SatelliteSim.cpp's kSSOPrecRate

// Distinct, readable on a dark sky; an entry without "orbit_color" takes one by its load order.
const glm::vec3 kRingPalette[] = {
    {1.00f, 0.80f, 0.24f}, {0.35f, 0.86f, 1.00f}, {0.47f, 0.86f, 0.55f}, {0.92f, 0.43f, 1.00f},
    {1.00f, 0.47f, 0.08f}, {0.25f, 0.50f, 0.90f}, {0.90f, 0.90f, 0.92f}, {0.90f, 0.16f, 0.12f},
};

glm::dvec3 ringNormal(double raan, double incl)
{
    return {std::sin(incl) * std::sin(raan), -std::sin(incl) * std::cos(raan), std::cos(incl)};
}
} // namespace

glm::vec3 SatelliteSim::orbitLineColor(const ConstellationConfig &c) const
{
    if (c.orbitColor.x >= 0.0f)
        return c.orbitColor;
    return kRingPalette[c.defIndex % (uint32_t)std::size(kRingPalette)];
}

// The node advance of a sun-synchronous ring at sim time t (seconds from J2000), from the anchor the roster was
// built at.
double SatelliteSim::orbitSsoAdvance(double t) const
{
    const double tAnchor = (double)simInitDayJ2000 * 86400.0 + simInitSecInDay;
    return kSsoRate * (t - tAnchor);
}

// The angle between the entry's first sun-synchronous plane and the terminator plane at sim time t, degrees
// (0 = the orbit rides the terminator; 90 - |beta|). < 0: the entry has no sun-synchronous ring.
double SatelliteSim::orbitOffTerminatorDeg(const ConstellationConfig &c, double t) const
{
    for (const OrbitRing &r : c.rings)
        if (r.sso)
        {
            const glm::dvec3 n = ringNormal((double)r.raan + orbitSsoAdvance(t), (double)r.incl);
            const double sb = std::clamp(std::abs(glm::dot(n, sunDirEciAt(t))), 0.0, 1.0);
            return 90.0 - glm::degrees(std::asin(sb));
        }
    return -1.0;
}

// The next time after t the entry's sun-synchronous plane is nearest to (extreme false) or farthest from (true) the
// terminator: a local turning point of orbitOffTerminatorDeg, found on a 6-hour grid over 400 days and refined.
// Returns < 0 when the entry has no sun-synchronous ring.
double SatelliteSim::orbitNextTerminatorTurn(const ConstellationConfig &c, double t, bool extreme, double *angleDeg) const
{
    if (orbitOffTerminatorDeg(c, t) < 0.0)
        return -1.0;
    const double step = 6.0 * 3600.0, sgn = extreme ? -1.0 : 1.0; // minimise sgn x angle
    auto f = [&](double x) { return sgn * orbitOffTerminatorDeg(c, x); };
    double a = f(t), b = f(t + step);
    for (int k = 2; k < 1600; ++k)
    {
        const double cc = f(t + k * step);
        if (b <= a && b <= cc && k > 2)
        {
            // Golden-section on [t + (k - 2) step, t + k step].
            double lo = t + (k - 2) * step, hi = t + k * step;
            const double g = 0.6180339887498949;
            for (int it = 0; it < 40; ++it)
            {
                const double x1 = hi - g * (hi - lo), x2 = lo + g * (hi - lo);
                if (f(x1) < f(x2))
                    hi = x2;
                else
                    lo = x1;
            }
            const double tm = 0.5 * (lo + hi);
            if (angleDeg)
                *angleDeg = orbitOffTerminatorDeg(c, tm);
            return tm;
        }
        a = b;
        b = cc;
    }
    return -1.0;
}

void SatelliteSim::createOrbitLineResources(VulkanContext &ctx)
{
    if (orbitRingBuf == VK_NULL_HANDLE)
        ctx.slotted(&orbitRingBuf, &orbitRingMem, &orbitRingMap, (VkDeviceSize)kMaxOrbitRings * sizeof(GpuOrbitRing),
                    VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                    VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, "orbitRings");

    VkShaderModule vert = ctx.loadShader("shaders/orbit_line.vert.spv");
    VkShaderModule frag = ctx.loadShader("shaders/orbit_line.frag.spv");
    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vert, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, frag, "main", nullptr};

    VkVertexInputBindingDescription bind{0, sizeof(GpuOrbitRing), VK_VERTEX_INPUT_RATE_INSTANCE};
    VkVertexInputAttributeDescription attrs[2] = {
        {0, 0, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(GpuOrbitRing, ring)},
        {1, 0, VK_FORMAT_R32G32B32A32_SFLOAT, (uint32_t)offsetof(GpuOrbitRing, color)},
    };
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1;
    vi.pVertexBindingDescriptions = &bind;
    vi.vertexAttributeDescriptionCount = 2;
    vi.pVertexAttributeDescriptions = attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    // A dense screen needs a line several pixels wide, which WebGPU has not: a ribbon of triangles there.
    orbitLineRibbon_ = pxScale() > 1.01f;
    ia.topology = orbitLineRibbon_ ? VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP : VK_PRIMITIVE_TOPOLOGY_LINE_STRIP;

    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1;
    vps.scissorCount = 1;
    // Dynamic: the target's size (a resize, the HQ photo target) and the line width (only where the device has
    // wideLines; 1 px elsewhere).
    VkDynamicState dyn[3] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_LINE_WIDTH};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    ds.dynamicStateCount = ctx.wideLinesSupported ? 3u : 2u;
    ds.pDynamicStates = dyn;

    VkPipelineRasterizationStateCreateInfo rast{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rast.polygonMode = VK_POLYGON_MODE_FILL;
    rast.cullMode = VK_CULL_MODE_NONE;
    rast.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rast.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    // No hardware depth test: the fragment shader tests the pixel's true distance against the shared scene depth,
    // which is valid at every render scale and with the sky TAA (the points' manual test, buildPointDrawPC).
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    dss.depthTestEnable = VK_FALSE;
    dss.depthWriteEnable = VK_FALSE;
    dss.depthCompareOp = VK_COMPARE_OP_ALWAYS;

    VkPipelineColorBlendAttachmentState cba{};
    cba.blendEnable = VK_TRUE; // premultiplied alpha
    cba.srcColorBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.colorBlendOp = VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.alphaBlendOp = VK_BLEND_OP_ADD;
    cba.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments = &cba;

    if (orbitLinePipeLayout == VK_NULL_HANDLE)
    {
        // The star draw's set: its cloud target and the shared scene depth are the two images the lines read.
        VkPushConstantRange pcr{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(OrbitLinePC)};
        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        li.setLayoutCount = 1;
        li.pSetLayouts = &starDescLayout;
        li.pushConstantRangeCount = 1;
        li.pPushConstantRanges = &pcr;
        vkCreatePipelineLayout(ctx.device, &li, nullptr, &orbitLinePipeLayout);
    }

    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount = 2;
    ci.pStages = stages;
    ci.pVertexInputState = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState = &vps;
    ci.pRasterizationState = &rast;
    ci.pMultisampleState = &ms;
    ci.pDepthStencilState = &dss;
    ci.pColorBlendState = &cb;
    ci.pDynamicState = &ds;
    ci.layout = orbitLinePipeLayout;
    ci.renderPass = ctx.renderPass;
    ci.subpass = 0;
    if (vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &orbitLinePipeline) != VK_SUCCESS)
        throw std::runtime_error("SatelliteSim: failed to create the orbit line pipeline");
    vkDestroyShaderModule(ctx.device, vert, nullptr);
    vkDestroyShaderModule(ctx.device, frag, nullptr);
}

void SatelliteSim::destroyOrbitLines(VkDevice device)
{
    if (orbitLinePipeline != VK_NULL_HANDLE)
        vkDestroyPipeline(device, orbitLinePipeline, nullptr);
    if (orbitLinePipeLayout != VK_NULL_HANDLE)
        vkDestroyPipelineLayout(device, orbitLinePipeLayout, nullptr);
    orbitLinePipeline = VK_NULL_HANDLE;
    orbitLinePipeLayout = VK_NULL_HANDLE;
    if (ctx_ && orbitRingBuf != VK_NULL_HANDLE)
        ctx_->slottedDestroy(&orbitRingBuf);
    orbitRingBuf = VK_NULL_HANDLE;
}

// In the main pass, after the planets. Fills this slot's instance buffer and draws it.
void SatelliteSim::recordOrbitLines(VkCommandBuffer cmd, VulkanContext &ctx)
{
    orbitRingsDrawn = 0;
    if (orbitLinePipeline == VK_NULL_HANDLE || !orbitRingMap || starDescSet == VK_NULL_HANDLE)
        return;
    bool any = orbitShowTerminator || orbitShowEquator;
    for (const ConstellationConfig &c : constellations)
        any = any || (c.orbitLines && c.enabled && !c.rings.empty());
    if (!any)
        return;
    if (orbitLineRibbon_ != (pxScale() > 1.01f))
    {
        ctx.drainFrames();
        vkDestroyPipeline(ctx.device, orbitLinePipeline, nullptr);
        orbitLinePipeline = VK_NULL_HANDLE;
        createOrbitLineResources(ctx);
    }

    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    GpuOrbitRing *out = static_cast<GpuOrbitRing *>(orbitRingMap);
    uint32_t n = 0;
    auto push = [&](float raan, float incl, float radiusM, bool sso, glm::vec3 col, float alpha) {
        if (n < kMaxOrbitRings)
            out[n++] = {glm::vec4(raan, incl, radiusM, sso ? 1.0f : 0.0f), glm::vec4(col, alpha)};
    };
    // The reference circles first (under the orbits where they cross).
    const float refR = (float)satphot::kEarthRadiusM + std::max(orbitReferenceAltKm, 0.0f) * 1000.0f + 30000.0f; // (clear of the terrain)
    if (orbitShowEquator)
        push(0.0f, 0.0f, refR, false, glm::vec3(0.62f, 0.62f, 0.66f), 0.55f);
    if (orbitShowTerminator)
    {
        // The great circle whose plane faces the Sun: a ring with normal = the Sun's direction.
        const glm::dvec3 s = glm::normalize(glm::dvec3(sunDirECI));
        const double incl = std::acos(std::clamp(s.z, -1.0, 1.0));
        const double raan = std::atan2(s.x, -s.y);
        push((float)raan, (float)incl, refR, false, glm::vec3(1.0f, 1.0f, 1.0f), 0.85f);
    }
    for (const ConstellationConfig &c : constellations)
    {
        if (!c.orbitLines || !c.enabled)
            continue;
        const glm::vec3 col = orbitLineColor(c);
        // Many planes: each fainter, so a 100-plane shell does not fill the sky.
        const float alpha = std::clamp(4.0f / std::sqrt((float)std::max<size_t>(c.rings.size(), 1)), 0.18f, 1.0f);
        for (const OrbitRing &r : c.rings)
            push(r.raan, r.incl, (float)satphot::kEarthRadiusM + r.altM, r.sso, col, alpha);
    }
    if (n == 0)
        return;

    OrbitLinePC pc{};
    {
        // ECI -> ENU (rows = the East / North / Up axes in ECI), then the sky view.
        const glm::mat3 enuFromEci = glm::transpose(glm::mat3(glm::vec3(eci2enuX), glm::vec3(eci2enuY), glm::vec3(eci2enuZ)));
        pc.camFromEci = glm::mat4(glm::mat3(camera.viewMatrix()) * enuFromEci);
    }
    pc.obsEci = glm::vec4(obsECI, (float)std::fmod(orbitSsoAdvance(tNow), 2.0 * kPiD));
    const float w = (float)ctx.swapExtent.width, h = (float)ctx.swapExtent.height;
    pc.proj = glm::vec4(std::tan(glm::radians(camera.fovYDeg) * 0.5f), w / h, w, h);
    // From orbit the far arc of a ring fades a little; on the ground everything is far, so no fade there.
    const float obsR = glm::length(obsECI);
    const bool fade = obsR > (float)satphot::kEarthRadiusM + 150000.0f;
    pc.misc = glm::vec4((float)kOrbitRingSegments, std::clamp(orbitLineOpacity, 0.0f, 1.0f), fade ? obsR * 0.6f : 0.0f,
                        fade ? obsR * 2.2f : 0.0f);
    pc.wide = glm::vec4(orbitLineRibbon_ ? 0.5f * std::max(orbitLineWidthPx * pxScale(), 1.0f) : 0.0f, 0.0f, 0.0f, 0.0f);

    VkViewport vp{0, 0, w, h, 0, 1};
    VkRect2D sc{{0, 0}, ctx.swapExtent};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, orbitLinePipeline);
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &sc);
    if (ctx.wideLinesSupported)
        vkCmdSetLineWidth(cmd, std::clamp(orbitLineWidthPx * h / 1080.0f, ctx.lineWidthRange[0], ctx.lineWidthRange[1]));
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, orbitLinePipeLayout, 0, 1, &starDescSet, 0, nullptr);
    vkCmdPushConstants(cmd, orbitLinePipeLayout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(pc), &pc);
    VkDeviceSize off = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &orbitRingBuf, &off);
    vkCmdDraw(cmd, (kOrbitRingSegments + 1) * (orbitLineRibbon_ ? 2 : 1), n, 0, 0);
    orbitRingsDrawn = n;
}

nlohmann::json SatelliteSim::orbitLinesStateJson() const
{
    const double tNow = (double)simDayJ2000 * 86400.0 + simSecInDay;
    nlohmann::json j;
    j["terminator"] = orbitShowTerminator;
    j["equator"] = orbitShowEquator;
    j["reference_alt_km"] = orbitReferenceAltKm;
    j["width_px"] = orbitLineWidthPx;
    j["opacity"] = orbitLineOpacity;
    j["wide_lines"] = ctx_ ? ctx_->wideLinesSupported : false;
    j["rings_drawn"] = orbitRingsDrawn;
    nlohmann::json cs = nlohmann::json::array();
    for (const ConstellationConfig &c : constellations)
    {
        if (c.rings.empty())
            continue;
        nlohmann::json e = {{"name", c.name}, {"on", c.orbitLines}, {"rings", c.rings.size()}};
        const double off = orbitOffTerminatorDeg(c, tNow);
        if (off >= 0.0)
            e["off_terminator_deg"] = off;
        cs.push_back(e);
    }
    j["constellations"] = cs;
    return j;
}
