// A phone's search for the bright spots on the models (glare_find.comp): over the models' part of the screen, the G-buffer's window
// (SatMeshRenderer::fitGbuf), not all of it. The picture it reads is as large as the screen at 16 bytes a pixel, and holds nothing outside
// that window. The window starts at a multiple of 8, so the 4 x 4 blocks, whose sums are rounded, are the same ones.
#include "SatelliteSim.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace
{
constexpr VkDeviceSize kAccum = sizeof(uint32_t) * 16 * 512; // meshGlareAccumBuf: 16 words a slot
}

void SatelliteSim::phoneGlintsWay(int way)
{
    PhoneGlints &g = phoneGlints_;
    g.way = way;
    g.frames = g.differ = g.spots = g.maxSpots = 0;
    std::fill(std::begin(g.valid), std::end(g.valid), false);
    if (way == 3 && !g.buf && ctx_)
        ctx_->slotted(&g.buf, &g.mem, &g.mapped, 2 * kAccum, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VulkanContext::kHostReadProps, "phoneGlints");
}

void SatelliteSim::recordPhoneGlints(VkCommandBuffer cmd, VulkanContext &ctx, const float pc[4])
{
    PhoneGlints &g = phoneGlints_;
    if (g.way < 0) // SATLIGHTSIM_PHONE_GLINTS=0: the whole screen
    {
        const char *e = std::getenv("SATLIGHTSIM_PHONE_GLINTS");
        g.way = e && *e == '0' ? 1 : 2;
    }
    g.groups[0] = g.groups[1] = 0;
    if (g.way == 0)
        return;
    const auto search = [&](bool whole) {
        const glm::uvec4 w = whole ? glm::uvec4(0u, 0u, meshRenderer.sceneWidth(), meshRenderer.sceneHeight()) : meshRenderer.gbufWindow();
        const uint32_t first = w.x | w.y << 16;
        vkCmdPushConstants(cmd, glareFindPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 12, 4, &first);
        g.groups[0] = (w.z + 63) / 64, g.groups[1] = (w.w + 63) / 64;
        vkCmdDispatch(cmd, g.groups[0], g.groups[1], 1); // (a group is 64 x 64 pixels)
    };
    if (g.way == 3 && g.buf)
    {
        // The slot's last frame is done: were the two the same, word for word?
        if (g.valid[ctx.frameSlot])
        {
            const uint32_t *a = static_cast<const uint32_t *>(g.mapped), *b = a + kAccum / 4;
            ++g.frames;
            g.differ += std::memcmp(a, b, kAccum) != 0;
            g.spots = 0;
            for (uint32_t i = 0; i < 512; ++i)
                g.spots += (b[i * 16] | b[i * 16 + 1]) != 0u;
            g.maxSpots = std::max(g.maxSpots, g.spots);
        }
        const auto barrier = [&](VkAccessFlags sa, VkAccessFlags da, VkPipelineStageFlags ss, VkPipelineStageFlags ds) {
            VkMemoryBarrier m{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, sa, da};
            vkCmdPipelineBarrier(cmd, ss, ds, 0, 1, &m, 0, nullptr, 0, nullptr);
        };
        const VkPipelineStageFlags cs = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, tr = VK_PIPELINE_STAGE_TRANSFER_BIT;
        const VkAccessFlags rw = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        const VkBufferCopy part = {0, 0, kAccum}, all = {0, kAccum, kAccum};
        search(false);
        barrier(VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, cs, tr);
        vkCmdCopyBuffer(cmd, meshGlareAccumBuf, g.buf, 1, &part);
        barrier(VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_TRANSFER_WRITE_BIT, tr, tr);
        vkCmdFillBuffer(cmd, meshGlareAccumBuf, 0, kAccum, 0u);
        barrier(VK_ACCESS_TRANSFER_WRITE_BIT, rw, tr, cs);
        search(true);
        barrier(VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, cs, tr);
        vkCmdCopyBuffer(cmd, meshGlareAccumBuf, g.buf, 1, &all);
        g.valid[ctx.frameSlot] = true;
    }
    else
        search(g.way == 1);
    vkCmdPushConstants(cmd, glareFindPipeLayout, VK_SHADER_STAGE_COMPUTE_BIT, 12, 4, pc + 3); // (glare_finalize.comp's own)
}

nlohmann::json SatelliteSim::phoneGlintsJson() const
{
    const PhoneGlints &g = phoneGlints_;
    if (g.way < 0)
        return nullptr;
    nlohmann::json r = {{"way", g.way}, {"groups", {g.groups[0], g.groups[1]}}};
    if (g.way == 3)
        r["check"] = {{"frames", g.frames}, {"differ", g.differ}, {"spots", g.spots}, {"max_spots", g.maxSpots}};
    return r;
}
