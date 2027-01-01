// UIRenderer.cpp
// Implements Clay UI layout + stb_truetype font rendering over the Vulkan swapchain.

// ── Single-header library implementations (one TU only) ──────────────────────
#define CLAY_IMPLEMENTATION
#include "clay.h"

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#define STB_IMAGE_IMPLEMENTATION
#include "stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h" // UC6: screenshot PNG encoding (used from SatelliteSim.cpp)

// ── Standard includes ─────────────────────────────────────────────────────────
#include "UIRenderer.h"
#include "PhoneInput.h"
#include <array>
#include "VulkanContext.h"

#include <stdexcept>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <cstdio>

const uint32_t UIRenderer::MAX_VERTS = phone::active() ? 65536 : 131072;
const uint32_t UIRenderer::MAX_INDICES = UIRenderer::MAX_VERTS * 3;
#include <cstdlib>
#include <vector>
#include <string>

// An element declared in the frame being built gets generation = context generation + 1 (Clay__OpenElement); one
// not declared yet this frame keeps an older one. The box is the last layout's (this frame's is computed at the end).
bool UIRenderer::declaredThisFrame(Clay_ElementId id, Clay_BoundingBox* lastBox) {
    const Clay_LayoutElementHashMapItem* m = Clay__GetHashMapItem(id.id);
    if (m == &Clay_LayoutElementHashMapItem_DEFAULT || m->generation <= Clay_GetCurrentContext()->generation)
        return false;
    if (lastBox)
        *lastBox = m->boundingBox;
    return true;
}

// ─────────────────────────────────────────────────────────────────────────────
// init
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::init(VulkanContext& ctx, GLFWwindow* window, VkRenderPass pass) {
    // Which render pass the pipeline binds to: the caller's, or the app's normal one (the
    // pre-existing behaviour, and what a null handle means). See the header for the boot-screen case.
    pipelinePass_ = (pass != VK_NULL_HANDLE) ? pass : ctx.renderPass;

    window_ = window;
    cursorEW   = glfwCreateStandardCursor(GLFW_RESIZE_EW_CURSOR);
    cursorNS   = glfwCreateStandardCursor(GLFW_RESIZE_NS_CURSOR);
    cursorNWSE = glfwCreateStandardCursor(GLFW_RESIZE_NWSE_CURSOR);
    cursorNESW = glfwCreateStandardCursor(GLFW_RESIZE_NESW_CURSOR);

    // ── Clay memory ──────────────────────────────────────────────────────────
    // Four times the default text-measurement cache (16384 words): every distinct string Clay lays out holds an
    // entry until a later lookup happens to walk its hash bucket. Text the user edits never goes through it
    // (UITextBlock); this is headroom for everything else.
    Clay_SetMaxMeasureTextCacheWordCount(65536);
    clayMemorySize = std::max<uint32_t>(8u * 1024u * 1024u, Clay_MinMemorySize() + 1024u * 1024u);
    clayMemory     = new uint8_t[clayMemorySize];

    Clay_Arena arena = Clay_CreateArenaWithCapacityAndMemory(clayMemorySize, clayMemory);

    Clay_ErrorHandler errHandler{};
    errHandler.errorHandlerFunction = [](Clay_ErrorData errorData) {
        // Each kind once: Clay repeats a capacity error every frame it holds.
        static uint32_t seen = 0;
        const uint32_t bit = 1u << ((uint32_t)errorData.errorType & 31u);
        if (seen & bit) return;
        seen |= bit;
        fprintf(stderr, "[Clay] error %d: %.*s\n",
                (int)errorData.errorType,
                errorData.errorText.length, errorData.errorText.chars);
    };

    Clay_Initialize(arena,
                    Clay_Dimensions{ frameW, frameH },
                    errHandler);

    // Register measure-text callback.
    // The actual signature is:
    //   Clay_Dimensions fn(Clay_StringSlice, Clay_TextElementConfig*, void*)
    // We store a lambda wrapper that calls our static helper.
    Clay_SetMeasureTextFunction(
        [](Clay_StringSlice text, Clay_TextElementConfig* cfg, void* ud) -> Clay_Dimensions {
            UIRenderer* self = reinterpret_cast<UIRenderer*>(ud);
            stbtt_fontinfo* fi = reinterpret_cast<stbtt_fontinfo*>(self->font.fontInfo);

            // xadvance in stbtt_bakedchar is in baked-size pixels.
            // Scale to the requested fontSize by simple ratio, not by font design-unit scale.
            float renderScale = (float)cfg->fontSize / self->font.bakedSize;

            stbtt_bakedchar* bc = reinterpret_cast<stbtt_bakedchar*>(self->font.charData.data());
            const bool tabular = (cfg->fontId == 1);
            const float tabAdv = self->font.tabularDigitAdv;
            float totalW = 0.0f;
            for (int i = 0; i < text.length; ++i) {
                unsigned char c = (unsigned char)text.chars[i];
                if (c < 32 || c > 126) continue;
                const bool isTab = tabular && ((c >= '0' && c <= '9') || c == '+' || c == '-');
                totalW += (isTab ? tabAdv : bc[c - 32].xadvance) * renderScale;
            }

            // Height uses the font's design-unit metrics (correct — these are not in baked pixels)
            int ascent, descent, lineGap;
            stbtt_GetFontVMetrics(fi, &ascent, &descent, &lineGap);
            float fontScale = stbtt_ScaleForPixelHeight(fi, (float)cfg->fontSize);
            float height = (float)(ascent - descent + lineGap) * fontScale;

            return Clay_Dimensions{ totalW, height };
        },
        this);

    // ── Font ─────────────────────────────────────────────────────────────────
    loadFont(ctx);

    // ── GPU geometry buffers ─────────────────────────────────────────────────
    makeBuffers(ctx, phone::active() ? 12288 : MAX_VERTS);

    // ── Icon placeholder (1×1 white RGBA) — must exist before descriptor writes ──
    createIconPlaceholder(ctx);

    // ── Descriptor set layout: binding 0 = font atlas, binding 1 = icon atlas ──
    {
        VkDescriptorSetLayoutBinding bindings[2] = {};
        bindings[0].binding         = 0;
        bindings[0].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[0].descriptorCount = 1;
        bindings[0].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
        bindings[1].binding         = 1;
        bindings[1].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        bindings[1].descriptorCount = 1;
        bindings[1].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;

        VkDescriptorSetLayoutCreateInfo ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        ci.bindingCount = 2;
        ci.pBindings    = bindings;
        if (vkCreateDescriptorSetLayout(ctx.device, &ci, nullptr, &descLayout) != VK_SUCCESS)
            throw std::runtime_error("UIRenderer: vkCreateDescriptorSetLayout failed.");
    }

    // ── Descriptor pool + set ─────────────────────────────────────────────────
    {
        // + kMaxExternalImages sets for UIImage (registerImage), each with the same two bindings.
        VkDescriptorPoolSize ps{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * (1 + kMaxExternalImages) };
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.poolSizeCount = 1;
        pi.pPoolSizes    = &ps;
        pi.maxSets       = 1 + kMaxExternalImages;
        if (vkCreateDescriptorPool(ctx.device, &pi, nullptr, &descPool) != VK_SUCCESS)
            throw std::runtime_error("UIRenderer: vkCreateDescriptorPool failed.");

        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool     = descPool;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts        = &descLayout;
        if (vkAllocateDescriptorSets(ctx.device, &ai, &descSet) != VK_SUCCESS)
            throw std::runtime_error("UIRenderer: vkAllocateDescriptorSets failed.");

        VkDescriptorImageInfo fontInfo{ font.sampler, font.view,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkDescriptorImageInfo iconInfo{ iconSampler, iconView,
                                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
        VkWriteDescriptorSet writes[2] = {};
        writes[0].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet          = descSet;
        writes[0].dstBinding      = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[0].pImageInfo      = &fontInfo;
        writes[1].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[1].dstSet          = descSet;
        writes[1].dstBinding      = 1;
        writes[1].descriptorCount = 1;
        writes[1].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[1].pImageInfo      = &iconInfo;
        frameSafeUpdateDescriptorSets(ctx.device, 2, writes, 0, nullptr);
    }

    // ── Pipeline ─────────────────────────────────────────────────────────────
    createPipeline(ctx);
}

// ─────────────────────────────────────────────────────────────────────────────
// loadFont
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::loadFont(VulkanContext& ctx) {
    // System font search paths, in order of preference, per platform. First readable file wins;
    // missing paths just fail the fopen() below, so listing every platform here is harmless.
    const char* candidates[] = {
#if defined(__EMSCRIPTEN__)
        "fonts/ui.ttf", // a runtime file (web/tools/files.py): a page cannot read the visitor's fonts
#elif defined(_WIN32)
        "C:/Windows/Fonts/segoeui.ttf",
        "C:/Windows/Fonts/arial.ttf",
        "C:/Windows/Fonts/consola.ttf",
#elif defined(__APPLE__)
        // .ttf only — stbtt_BakeFontBitmap() below is called with byte-offset 0, which is
        // wrong for a .ttc collection (Helvetica.ttc etc.), so those are deliberately excluded.
        // stbtt_InitFont() does go through stbtt_GetFontOffsetForIndex() and would handle a .ttc,
        // which is why this only breaks at bake time, silently, with garbage glyphs.
        "/System/Library/Fonts/SFNS.ttf",
        "/System/Library/Fonts/Supplemental/Arial.ttf",
        "/System/Library/Fonts/Geneva.ttf",
        "/Library/Fonts/Arial.ttf",
#else // Linux / other
        // Distro layouts differ (Fedora, Ubuntu/Debian, Arch all package these differently).
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation-sans-fonts/LiberationSans-Regular.ttf",
        "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
        "/usr/share/fonts/truetype/noto/NotoSans-Regular.ttf",
        "/usr/share/fonts/noto-sans/NotoSans-Regular.ttf",
#endif
    };

    std::vector<uint8_t> ttfData;
    bool found = false;
    for (const char* path : candidates) {
        FILE* f = fopen(path, "rb");
        if (!f) continue;
        fseek(f, 0, SEEK_END);
        long sz = ftell(f);
        fseek(f, 0, SEEK_SET);
        if (sz <= 0) { fclose(f); continue; }
        ttfData.resize((size_t)sz);
        fread(ttfData.data(), 1, (size_t)sz, f);
        fclose(f);
        found = true;
        break;
    }
    if (!found) {
        std::string tried;
        for (const char* path : candidates) { tried += path; tried += ", "; }
        throw std::runtime_error(
            "UIRenderer: Could not find a system TTF font for this platform. Tried: " + tried +
            "Install one of these, or add a valid path to the candidates[] list in "
            "UIRenderer.cpp::loadFont().");
    }

    font.fileData = std::move(ttfData);

    // Allocate and initialise stbtt_fontinfo
    font.fontInfo = new stbtt_fontinfo();
    stbtt_fontinfo* fi = reinterpret_cast<stbtt_fontinfo*>(font.fontInfo);
    if (!stbtt_InitFont(fi, font.fileData.data(),
                        stbtt_GetFontOffsetForIndex(font.fileData.data(), 0)))
        throw std::runtime_error("UIRenderer: stbtt_InitFont failed.");

    // Metrics: stbtt_BakeFontBitmap at bakedSize into a scratch bitmap that is thrown away. Its
    // stbtt_bakedchar table (xadvance) is what Clay's measurement, pushText and textAdvance use,
    // exactly as before the SDF atlas (2026-10-21), so no layout moves.
    font.charData.resize(96 * sizeof(stbtt_bakedchar));
    {
        std::vector<uint8_t> scratch(768 * 768);
        const int bakeResult = stbtt_BakeFontBitmap(font.fileData.data(), 0, font.bakedSize, scratch.data(), 768, 768,
                                                    32, 96, reinterpret_cast<stbtt_bakedchar*>(font.charData.data()));
        if (bakeResult <= 0)
            fprintf(stderr, "[UIRenderer] stbtt_BakeFontBitmap (metrics): only %d of 96 glyphs fit.\n", -bakeResult);
        const stbtt_bakedchar* bc = reinterpret_cast<const stbtt_bakedchar*>(font.charData.data());
        float maxDigit = 0.0f;
        for (int d = '0'; d <= '9'; ++d)
            maxDigit = std::max(maxDigit, bc[d - 32].xadvance);
        font.tabularDigitAdv = maxDigit;
    }

    // The atlas is a SIGNED DISTANCE FIELD (2026-10-21): each glyph baked once by stbtt_GetCodepointSDF at
    // bakedSize, padded by kSdfPad texels, the distance stored as kSdfOnEdge + texels x kSdfDistScale (inside
    // brighter). ui.frag (mode 1) turns it back into coverage over one SCREEN pixel, so text is crisp from ~9 px
    // to 100+ px titles. (The bitmap atlas was minified without mips below ~16 px — strokes broke up — and went
    // blocky scaled up for titles.) ui.frag's kSdfOnEdge / kSdfDistScale must match these.
    const float sdfScale = stbtt_ScaleForPixelHeight(fi, font.bakedSize);
    std::vector<uint8_t> pixels((size_t)font.atlasW * font.atlasH, 0);
    font.sdf.assign(96, FontAtlas::SdfGlyph{});
    {
        int penX = 1, penY = 1, rowH = 0, placed = 0;
        for (int i = 0; i < 96; ++i)
        {
            int w = 0, h = 0, xo = 0, yo = 0;
            unsigned char* bm = stbtt_GetCodepointSDF(fi, sdfScale, 32 + i, kSdfPad, (unsigned char)kSdfOnEdge,
                                                      kSdfDistScale, &w, &h, &xo, &yo);
            if (!bm || w <= 0 || h <= 0)
            {
                if (bm)
                    stbtt_FreeSDF(bm, nullptr);
                ++placed; // no outline (the space): no quad
                continue;
            }
            if (penX + w + 1 > font.atlasW)
            {
                penX = 1;
                penY += rowH + 1;
                rowH = 0;
            }
            if (penY + h + 1 > font.atlasH)
            {
                stbtt_FreeSDF(bm, nullptr);
                break;
            }
            for (int y = 0; y < h; ++y)
                memcpy(&pixels[(size_t)(penY + y) * font.atlasW + penX], bm + (size_t)y * w, (size_t)w);
            FontAtlas::SdfGlyph& g = font.sdf[i];
            g.x0 = penX;
            g.y0 = penY;
            g.x1 = penX + w;
            g.y1 = penY + h;
            g.xoff = (float)xo;
            g.yoff = (float)yo;
            penX += w + 1;
            rowH = std::max(rowH, h);
            stbtt_FreeSDF(bm, nullptr);
            ++placed;
        }
        if (placed < 96)
            fprintf(stderr, "[UIRenderer] SDF font atlas %dx%d too small: only %d of 96 glyphs fit.\n", font.atlasW,
                    font.atlasH, placed);
    }

    // ── Upload atlas as VK_FORMAT_R8_UNORM ────────────────────────────────
    VkDeviceSize atlasBytes = (VkDeviceSize)(font.atlasW * font.atlasH);

    // Create staging buffer
    VkBuffer stagingBuf; VmaAllocation stagingMem;
    ctx.createBuffer(atlasBytes,
        VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
        stagingBuf, stagingMem);
    void* mapped;
    vmaMapMem(ctx.device, stagingMem, 0, atlasBytes, 0, &mapped);
    memcpy(mapped, pixels.data(), (size_t)atlasBytes);
    vmaUnmapMem(ctx.device, stagingMem);

    // Create atlas image
    {
        VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ci.imageType     = VK_IMAGE_TYPE_2D;
        ci.format        = VK_FORMAT_R8_UNORM;
        ci.extent        = { (uint32_t)font.atlasW, (uint32_t)font.atlasH, 1 };
        ci.mipLevels     = 1;
        ci.arrayLayers   = 1;
        ci.samples       = VK_SAMPLE_COUNT_1_BIT;
        ci.tiling        = VK_IMAGE_TILING_OPTIMAL;
        ci.usage         = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        ctx.createImageEx(ci, font.image, font.memory);
    }

    // Upload via one-time command buffer
    {
        auto cmd = ctx.beginOneTimeCommands();

        // UNDEFINED → TRANSFER_DST
        ctx.imageBarrier(cmd, font.image,
            0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);

        VkBufferImageCopy region{};
        region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.imageExtent      = { (uint32_t)font.atlasW, (uint32_t)font.atlasH, 1 };
        vkCmdCopyBufferToImage(cmd, stagingBuf, font.image,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        // TRANSFER_DST → SHADER_READ_ONLY_OPTIMAL (stays here permanently)
        ctx.imageBarrier(cmd, font.image,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);

        ctx.endOneTimeCommands(cmd);
    }

    vkDestroyBuffer(ctx.device, stagingBuf, nullptr);
    vmaFreeMem(ctx.device, stagingMem, nullptr);

    // ── Image view ───────────────────────────────────────────────────────────
    {
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image    = font.image;
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format   = VK_FORMAT_R8_UNORM;
        vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        if (vkCreateImageView(ctx.device, &vci, nullptr, &font.view) != VK_SUCCESS)
            throw std::runtime_error("UIRenderer: vkCreateImageView (font atlas) failed.");
    }

    // ── Sampler ──────────────────────────────────────────────────────────────
    {
        VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sci.magFilter  = VK_FILTER_LINEAR;
        sci.minFilter  = VK_FILTER_LINEAR;
        sci.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(ctx.device, &sci, nullptr, &font.sampler) != VK_SUCCESS)
            throw std::runtime_error("UIRenderer: vkCreateSampler (font atlas) failed.");
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// createPipeline
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::createPipeline(VulkanContext& ctx) {
    auto vert = ctx.loadShader("shaders/ui.vert.spv");
    auto frag = ctx.loadShader("shaders/ui.frag.spv");

    VkPipelineShaderStageCreateInfo stages[2] = {};
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName  = "main";
    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName  = "main";

    // Vertex input: one binding, interleaved UIVertex
    VkVertexInputBindingDescription vbd{};
    vbd.binding   = 0;
    vbd.stride    = sizeof(UIVertex);
    vbd.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;

    VkVertexInputAttributeDescription vad[7] = {};
    // location 0: pos (vec2)
    vad[0].location = 0;
    vad[0].binding  = 0;
    vad[0].format   = VK_FORMAT_R32G32_SFLOAT;
    vad[0].offset   = offsetof(UIVertex, pos);
    // location 1: uv (vec2)
    vad[1].location = 1;
    vad[1].binding  = 0;
    vad[1].format   = VK_FORMAT_R32G32_SFLOAT;
    vad[1].offset   = offsetof(UIVertex, uv);
    // location 2: color (vec4)
    vad[2].location = 2;
    vad[2].binding  = 0;
    vad[2].format   = VK_FORMAT_R32G32B32A32_SFLOAT;
    vad[2].offset   = offsetof(UIVertex, color);
    // location 3: mode (float)
    vad[3].location = 3;
    vad[3].binding  = 0;
    vad[3].format   = VK_FORMAT_R32_SFLOAT;
    vad[3].offset   = offsetof(UIVertex, mode);
    // location 4: localPos (vec2) — rounded-rect SDF input
    vad[4].location = 4;
    vad[4].binding  = 0;
    vad[4].format   = VK_FORMAT_R32G32_SFLOAT;
    vad[4].offset   = offsetof(UIVertex, localPos);
    // location 5: halfSize (vec2)
    vad[5].location = 5;
    vad[5].binding  = 0;
    vad[5].format   = VK_FORMAT_R32G32_SFLOAT;
    vad[5].offset   = offsetof(UIVertex, halfSize);
    // location 6: cornerRadius (vec4)
    vad[6].location = 6;
    vad[6].binding  = 0;
    vad[6].format   = VK_FORMAT_R32G32B32A32_SFLOAT;
    vad[6].offset   = offsetof(UIVertex, cornerRadius);

    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount   = 1;
    vi.pVertexBindingDescriptions      = &vbd;
    vi.vertexAttributeDescriptionCount = 7;
    vi.pVertexAttributeDescriptions    = vad;

    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;

    // Viewport baked in; scissor is dynamic
    VkViewport vp{ 0, 0,
                   (float)ctx.swapExtent.width, (float)ctx.swapExtent.height,
                   0.0f, 1.0f };
    VkPipelineViewportStateCreateInfo vps{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vps.viewportCount = 1;
    vps.pViewports    = &vp;
    vps.scissorCount  = 1;
    vps.pScissors     = nullptr; // dynamic

    VkPipelineRasterizationStateCreateInfo rast{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rast.polygonMode = VK_POLYGON_MODE_FILL;
    rast.cullMode    = VK_CULL_MODE_NONE;
    rast.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    rast.lineWidth   = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    // Standard alpha blending
    VkPipelineColorBlendAttachmentState cba{};
    cba.blendEnable         = VK_TRUE;
    cba.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
    cba.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.colorBlendOp        = VK_BLEND_OP_ADD;
    cba.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
    cba.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    cba.alphaBlendOp        = VK_BLEND_OP_ADD;
    cba.colorWriteMask      = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT
                            | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;

    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1;
    cb.pAttachments    = &cba;

    // Dynamic state: scissor only (viewport is baked)
    VkDynamicState dynStates[] = { VK_DYNAMIC_STATE_SCISSOR };
    VkPipelineDynamicStateCreateInfo dyn{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dyn.dynamicStateCount = 1;
    dyn.pDynamicStates    = dynStates;

    // Pipeline layout: push constants + descriptor set
    if (pipeLayout == VK_NULL_HANDLE) {
        VkPushConstantRange pcr{};
        pcr.stageFlags = VK_SHADER_STAGE_VERTEX_BIT;
        pcr.offset     = 0;
        pcr.size       = sizeof(UIPushConstants);

        VkPipelineLayoutCreateInfo li{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        li.setLayoutCount         = 1;
        li.pSetLayouts            = &descLayout;
        li.pushConstantRangeCount = 1;
        li.pPushConstantRanges    = &pcr;
        if (vkCreatePipelineLayout(ctx.device, &li, nullptr, &pipeLayout) != VK_SUCCESS)
            throw std::runtime_error("UIRenderer: vkCreatePipelineLayout failed.");
    }

    // Depth test off — UI always draws on top.
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable  = VK_FALSE;
    ds.depthWriteEnable = VK_FALSE;

    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.stageCount          = 2;
    ci.pStages             = stages;
    ci.pVertexInputState   = &vi;
    ci.pInputAssemblyState = &ia;
    ci.pViewportState      = &vps;
    ci.pRasterizationState = &rast;
    ci.pMultisampleState   = &ms;
    ci.pDepthStencilState  = &ds;
    ci.pColorBlendState    = &cb;
    ci.pDynamicState       = &dyn;
    ci.layout              = pipeLayout;
    // pipelinePass_, not ctx.renderPass: the UI draws into either the app's normal pass or the boot
    // pass (see init/rebuildPipeline). A pass whose attachments have the same formats as the one the
    // pipeline was created for is NOT interchangeable — the pipeline is created for one exact pass.
    ci.renderPass          = (pipelinePass_ != VK_NULL_HANDLE) ? pipelinePass_ : ctx.renderPass;
    ci.subpass             = 0;

    if (vkCreateGraphicsPipelines(ctx.device, ctx.pipelineCache, 1, &ci, nullptr, &pipeline) != VK_SUCCESS)
        throw std::runtime_error("UIRenderer: vkCreateGraphicsPipelines failed.");

    vkDestroyShaderModule(ctx.device, vert, nullptr);
    vkDestroyShaderModule(ctx.device, frag, nullptr);
}

// ─────────────────────────────────────────────────────────────────────────────
// destroyPipeline
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::destroyPipeline(VkDevice device) {
    if (pipeline != VK_NULL_HANDLE) {
        vkDestroyPipeline(device, pipeline, nullptr);
        pipeline = VK_NULL_HANDLE;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// rebuildPipeline — re-point the UI pipeline at a different render pass
// ─────────────────────────────────────────────────────────────────────────────
// The boot-screen handover (BOOT_LOADER_PLAN.md §3.3): everything except pipeLayout/pipeline is
// deliberately left alone — no font reload, no Clay re-init, no descriptor reset, no iconCount
// reset, because the boot screen and the running app are the same UIRenderer. The pass handle must
// already be valid (App calls it with ctx.renderPass after ctx.init()).
void UIRenderer::rebuildPipeline(VulkanContext& ctx, VkRenderPass pass) {
    destroyPipeline(ctx.device);
    pipelinePass_ = (pass != VK_NULL_HANDLE) ? pass : ctx.renderPass;
    createPipeline(ctx); // reuses the existing pipeLayout (it is pass-independent)
}

// ─────────────────────────────────────────────────────────────────────────────
// onResize
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::onResize(VulkanContext& ctx) {
    destroyPipeline(ctx.device);
    createPipeline(ctx);
}

// ─────────────────────────────────────────────────────────────────────────────
// cleanup
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::cleanup(VkDevice device) {
    destroyPipeline(device);

    if (pipeLayout != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(device, pipeLayout, nullptr);
        pipeLayout = VK_NULL_HANDLE;
    }
    if (descPool != VK_NULL_HANDLE) {
        vkDestroyDescriptorPool(device, descPool, nullptr);
        descPool = VK_NULL_HANDLE;
    }
    if (descLayout != VK_NULL_HANDLE) {
        vkDestroyDescriptorSetLayout(device, descLayout, nullptr);
        descLayout = VK_NULL_HANDLE;
    }
    // Slotted (every slot's copy is freed by the context).
    if (idxBuf != VK_NULL_HANDLE && VulkanContext::sFrameCtx)
        VulkanContext::sFrameCtx->slottedDestroy(&idxBuf);
    if (vertBuf != VK_NULL_HANDLE && VulkanContext::sFrameCtx)
        VulkanContext::sFrameCtx->slottedDestroy(&vertBuf);
    if (font.sampler != VK_NULL_HANDLE) {
        vkDestroySampler(device, font.sampler, nullptr);
        font.sampler = VK_NULL_HANDLE;
    }
    if (font.view != VK_NULL_HANDLE) {
        vkDestroyImageView(device, font.view, nullptr);
        font.view = VK_NULL_HANDLE;
    }
    if (font.image != VK_NULL_HANDLE) {
        vkDestroyImage(device, font.image, nullptr);
        font.image = VK_NULL_HANDLE;
    }
    if (font.memory != VK_NULL_HANDLE) {
        vmaFreeMem(device, font.memory, nullptr);
        font.memory = VK_NULL_HANDLE;
    }
    if (font.fontInfo) {
        delete reinterpret_cast<stbtt_fontinfo*>(font.fontInfo);
        font.fontInfo = nullptr;
    }

    if (iconSampler != VK_NULL_HANDLE) { vkDestroySampler(device, iconSampler, nullptr); iconSampler = VK_NULL_HANDLE; }
    if (iconView    != VK_NULL_HANDLE) { vkDestroyImageView(device, iconView, nullptr);   iconView    = VK_NULL_HANDLE; }
    if (iconImage   != VK_NULL_HANDLE) { vkDestroyImage(device, iconImage, nullptr);      iconImage   = VK_NULL_HANDLE; }
    if (iconMemory  != VK_NULL_HANDLE) { vmaFreeMem(device, iconMemory, nullptr);       iconMemory  = VK_NULL_HANDLE; }

    if (cursorEW   != nullptr) { glfwDestroyCursor(cursorEW);   cursorEW   = nullptr; }
    if (cursorNS   != nullptr) { glfwDestroyCursor(cursorNS);   cursorNS   = nullptr; }
    if (cursorNWSE != nullptr) { glfwDestroyCursor(cursorNWSE); cursorNWSE = nullptr; }
    if (cursorNESW != nullptr) { glfwDestroyCursor(cursorNESW); cursorNESW = nullptr; }
    if (window_) glfwSetCursor(window_, nullptr);

    delete[] reinterpret_cast<uint8_t*>(clayMemory);
    clayMemory = nullptr;
}

// ─────────────────────────────────────────────────────────────────────────────
// createIconPlaceholder — 1×1 white RGBA pixel so binding 1 is always valid
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::createIconPlaceholder(VulkanContext& ctx) {
    std::vector<uint8_t> pixel = { 255, 255, 255, 255 };
    uploadIconAtlas(ctx, pixel, 1, 1);
}

// ─────────────────────────────────────────────────────────────────────────────
// uploadIconAtlas — create/replace the icon GPU image
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::uploadIconAtlas(VulkanContext& ctx, const std::vector<uint8_t>& rgba, int w, int h) {
    // Destroy existing icon image (safe if VK_NULL_HANDLE)
    if (iconSampler != VK_NULL_HANDLE) { vkDestroySampler(ctx.device, iconSampler, nullptr); iconSampler = VK_NULL_HANDLE; }
    if (iconView    != VK_NULL_HANDLE) { vkDestroyImageView(ctx.device, iconView, nullptr);   iconView    = VK_NULL_HANDLE; }
    if (iconImage   != VK_NULL_HANDLE) { vkDestroyImage(ctx.device, iconImage, nullptr);      iconImage   = VK_NULL_HANDLE; }
    if (iconMemory  != VK_NULL_HANDLE) { vmaFreeMem(ctx.device, iconMemory, nullptr);       iconMemory  = VK_NULL_HANDLE; }

    VkDeviceSize bytes = (VkDeviceSize)(w * h * 4);

    // Staging buffer
    VkBuffer stagingBuf; VmaAllocation stagingMem;
    ctx.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
        stagingBuf, stagingMem);
    void* mapped;
    vmaMapMem(ctx.device, stagingMem, 0, bytes, 0, &mapped);
    memcpy(mapped, rgba.data(), (size_t)bytes);
    vmaUnmapMem(ctx.device, stagingMem);

    // Image
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType   = VK_IMAGE_TYPE_2D;
    ci.format      = VK_FORMAT_R8G8B8A8_UNORM;
    ci.extent      = { (uint32_t)w, (uint32_t)h, 1 };
    ci.mipLevels   = 1;
    ci.arrayLayers = 1;
    ci.samples     = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ci.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    ctx.createImageEx(ci, iconImage, iconMemory);

    // Upload via one-time command buffer
    {
        auto cmd = ctx.beginOneTimeCommands();
        ctx.imageBarrier(cmd, iconImage,
            0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy region{};
        region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        region.imageExtent      = { (uint32_t)w, (uint32_t)h, 1 };
        vkCmdCopyBufferToImage(cmd, stagingBuf, iconImage,
                               VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        ctx.imageBarrier(cmd, iconImage,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        ctx.endOneTimeCommands(cmd);
    }
    vkDestroyBuffer(ctx.device, stagingBuf, nullptr);
    vmaFreeMem(ctx.device, stagingMem, nullptr);

    // Image view
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image    = iconImage;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format   = VK_FORMAT_R8G8B8A8_UNORM;
    vci.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    if (vkCreateImageView(ctx.device, &vci, nullptr, &iconView) != VK_SUCCESS)
        throw std::runtime_error("UIRenderer: vkCreateImageView (icon atlas) failed.");

    // Sampler — NEAREST (not LINEAR) so pixel-art icons render crisp with hard edges instead of
    // blended/blurry ones. Icons are now stored close to their actual display size (48x48, see
    // CLAUDE.md/RELEASE_v1_1_PLAN.md — they used to ship at 512x512, an unnecessary 100x+
    // oversample that LINEAR minification without mipmaps turned into blur+aliasing on top of
    // each other, the worst of both worlds), so NEAREST at typical ~16-32px UI sizes reads as
    // clean pixel art rather than the jagged mess NEAREST would be minifying straight from 512x512.
    VkSamplerCreateInfo sci{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sci.magFilter    = VK_FILTER_NEAREST;
    sci.minFilter    = VK_FILTER_NEAREST;
    sci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    sci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    if (vkCreateSampler(ctx.device, &sci, nullptr, &iconSampler) != VK_SUCCESS)
        throw std::runtime_error("UIRenderer: vkCreateSampler (icon atlas) failed.");
}

// ─────────────────────────────────────────────────────────────────────────────
// rebindIconDescriptor — update binding 1 after loadIcons replaces the atlas
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::rebindIconDescriptor(VkDevice device) {
    VkDescriptorImageInfo imgInfo{ iconSampler, iconView,
                                   VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet w{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    w.sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
    w.dstSet          = descSet;
    w.dstBinding      = 1;
    w.descriptorCount = 1;
    w.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    w.pImageInfo      = &imgInfo;
    frameSafeUpdateDescriptorSets(device, 1, &w, 0, nullptr);
}

// ─────────────────────────────────────────────────────────────────────────────
// loadIcons — load PNG files, pack into horizontal atlas, upload to GPU
// ─────────────────────────────────────────────────────────────────────────────
int UIRenderer::loadIcons(VulkanContext& ctx, const char* const* paths, int count) {
    if (count <= 0) return 0;

    struct RawIcon { uint8_t* data; int w, h; };
    std::vector<RawIcon> icons(count);
    int totalW = 0, maxH = 0;

    for (int i = 0; i < count; ++i) {
        int nc = 0;
        icons[i].data = stbi_load(paths[i], &icons[i].w, &icons[i].h, &nc, 4);
        if (!icons[i].data) {
            // Fallback: 1×1 magenta so a missing icon is obvious
            icons[i].data = (uint8_t*)malloc(4);
            icons[i].data[0] = 255; icons[i].data[1] = 0;
            icons[i].data[2] = 255; icons[i].data[3] = 255;
            icons[i].w = icons[i].h = 1;
            fprintf(stderr, "[UIRenderer] Warning: could not load icon '%s'\n", paths[i]);
        }
        totalW += icons[i].w;
        if (icons[i].h > maxH) maxH = icons[i].h;
    }

    // Pack horizontally into an RGBA atlas
    std::vector<uint8_t> atlas((size_t)(totalW * maxH * 4), 0);
    iconEntries.resize(count);
    int x = 0;
    int loaded = 0;
    for (int i = 0; i < count; ++i) {
        if (icons[i].w > 1) // the 1x1 magenta fallback above is exactly how a failure is marked
            ++loaded;
        for (int row = 0; row < icons[i].h; ++row) {
            memcpy(&atlas[((size_t)(row * totalW + x)) * 4],
                   &icons[i].data[(size_t)(row * icons[i].w) * 4],
                   (size_t)icons[i].w * 4);
        }
        iconEntries[i].u0 = (float)x           / (float)totalW;
        iconEntries[i].u1 = (float)(x + icons[i].w) / (float)totalW;
        iconEntries[i].v0 = 0.0f;
        iconEntries[i].v1 = (float)icons[i].h  / (float)maxH;
        x += icons[i].w;
        stbi_image_free(icons[i].data);
    }

    uploadIconAtlas(ctx, atlas, totalW, maxH);
    rebindIconDescriptor(ctx.device);
    // The number that actually loaded, not the number asked for (the header has always documented it
    // that way): the caller logs "n/count icons" in the startup log, which is how a wrong working
    // directory or a stale assets/ tree next to the exe becomes visible — a failed icon otherwise
    // just draws as a 1x1 magenta speck with no clue where it came from.
    return loaded;
}

// ─────────────────────────────────────────────────────────────────────────────
// beginFrame
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::beginFrame(float width, float height,
                             float mouseX, float mouseY, bool lmbDown, bool rmbDown,
                             float scrollDeltaX, float scrollDeltaY,
                             float dt,
                             bool shiftDown, bool ctrlDown) {
    // Phone mode: App hands over layout units; the finger becomes a pointer that taps, drags or scrolls (touchFrame).
    const bool phoneMode = phone::active();
    bool scrollDown = lmbDown;
    float rawX = mouseX, rawY = mouseY;
    if (phoneMode) {
        touchFrame(mouseX, mouseY, lmbDown, scrollDown, dt);
        rawX = touch_.x; rawY = touch_.y;
        rmbDown = false;
    }
    capRectsPrev_.swap(capRects_);
    capRects_.clear();
    targets_.clear();
    frameW = width;
    frameH = height;
    elapsedSec_ += (double)std::max(0.0f, dt);

    // Compute per-frame input state; simulations read this in buildUI().
    frameInput.screenW     = width;
    frameInput.screenH     = height;
    frameInput.mouseX      = mouseX;
    frameInput.mouseY      = mouseY;
    frameInput.dMouseX     = mouseX - prevMx;
    frameInput.dMouseY     = mouseY - prevMy;
    if (phone::active() && (lmbDown != prevLmb || mouseX < 0.0f || prevMx < 0.0f))
        frameInput.dMouseX = frameInput.dMouseY = 0.0f; // a finger comes down somewhere else: that is not a drag
    frameInput.lmbDown     = lmbDown;
    frameInput.lmbPressed  = lmbDown && !prevLmb;
    frameInput.lmbReleased = !lmbDown && prevLmb;
    frameInput.rmbDown     = rmbDown;
    frameInput.rmbPressed  = rmbDown && !prevRmb;
    frameInput.rmbReleased = !rmbDown && prevRmb;
    frameInput.scrollX     = scrollDeltaX;
    frameInput.scrollY     = scrollDeltaY;
    frameInput.shiftDown   = shiftDown;
    frameInput.ctrlDown    = ctrlDown;
    frameInput.lmbDoubleClicked = false;
    if (frameInput.lmbPressed) {
        const float dx = mouseX - lastClickX_;
        const float dy = mouseY - lastClickY_;
        if ((elapsedSec_ - lastClickSec_) <= 0.32 && (dx * dx + dy * dy) <= 36.0f) {
            frameInput.lmbDoubleClicked = true;
            lastClickSec_ = -10.0;
        } else {
            lastClickSec_ = elapsedSec_;
            lastClickX_ = mouseX;
            lastClickY_ = mouseY;
        }
    }
    frameInput.dt          = dt;
    frameInput.tap         = phoneMode && touch_.mode == TouchMode::TapUp && lmbDown;
    frameInput.longPress   = phoneMode && touch_.mode == TouchMode::Long;

    prevMx  = mouseX;
    prevMy  = mouseY;
    prevLmb = lmbDown;
    prevRmb = rmbDown;

    // Save last frame's capture result, then reset for this frame's registrations.
    prevMouseOverUI = mouseIsOverUI;
    mouseIsOverUI = false;
    tooltipSeq = 0;
    pendingCursorShape = -1;

    Clay_SetLayoutDimensions(Clay_Dimensions{ width, height });
    if (phoneMode) {
        // The list under the place the finger came down is the one that scrolls, from there on and wherever the finger goes: Clay
        // would take where the finger is now, which loses the start of a flick and stops at the list's edge.
        static bool scrolling = false;
        const bool first = scrollDown && !scrolling;
        scrolling = scrollDown;
        Clay_SetPointerState(scrollDown ? Clay_Vector2{ touch_.sx, touch_.sy } : Clay_Vector2{ rawX, rawY }, scrollDown);
        Clay_Context* c = Clay_GetCurrentContext();
        if (scrollDown && !first) c->pointerInfo.position = Clay_Vector2{ rawX, rawY };
        // A box that only cuts its text (a row's name) is a scroll container to Clay too, and would take the drag from its list.
        for (int32_t i = 0; scrollDown && i < c->scrollContainerDatas.length; ++i) {
            const Clay__ScrollContainerDataInternal& s = c->scrollContainerDatas.internalArray[i];
            if (!s.openThisFrame || !s.layoutElement) continue;
            const Clay_ClipElementConfig& clip = s.layoutElement->config.clip;
            const Clay_Dimensions size = s.layoutElement->dimensions;
            if (clip.vertical && (s.contentSize.height > size.height || (clip.horizontal && s.contentSize.width > size.width))) continue;
            for (int32_t j = c->pointerOverIds.length - 1; j >= 0; --j)
                if (c->pointerOverIds.internalArray[j].id == s.layoutElement->id)
                    c->pointerOverIds.internalArray[j] = c->pointerOverIds.internalArray[--c->pointerOverIds.length];
        }
    }
    else           Clay_SetPointerState(Clay_Vector2{ mouseX, mouseY }, lmbDown);
    const bool dragScroll = phoneMode || !holdDragScroll_;
    const bool wheelScroll = !holdWheelScroll_;
    holdDragScroll_ = false;
    holdWheelScroll_ = false;
    Clay_UpdateScrollContainers(dragScroll,
                                wheelScroll ? Clay_Vector2{ scrollDeltaX, scrollDeltaY } : Clay_Vector2{ 0.0f, 0.0f },
                                dt);
    if (phoneMode) Clay_SetPointerState(Clay_Vector2{ mouseX, mouseY }, scrollDown); // what the widgets see hovered
    Clay_BeginLayout();
}

float UIRenderer::layoutScale() { return phone::active() ? std::max(phone::density(), 0.5f) : 1.0f; }

void UIRenderer::touchZone(TouchZone z, const Clay_ElementData& d) {
    if (d.found) touchZone(z, d.boundingBox.x, d.boundingBox.y, d.boundingBox.width, d.boundingBox.height);
}

bool UIRenderer::uiAt(float fbX, float fbY) const {
    const float s = layoutScale(), x = fbX / s, y = fbY / s;
    for (const std::vector<CapRect>* v : {&capRectsPrev_, &capRects_})
        for (const CapRect& r : *v)
            if (x >= r.x && x < r.x + r.w && y >= r.y && y < r.y + r.h) return true;
    return false;
}

// ─────────────────────────────────────────────────────────────────────────────
// touchFrame — one finger as the UI's pointer (phone mode). The app's widgets act on a press; a finger that lands on a list
// must be able to scroll it first. So a press is held back until the finger says what it is: up again on the spot = a tap
// (pressed this frame, released the next); sideways on a slider = pressed where it went down, then dragged; any other movement
// = the list's (or a sheet's, touchClaim), and no widget ever sees it. With no finger down the pointer is off the screen, so
// nothing stays lit.
//
// At ten frames a second a whole swipe fits between two frames. So the fingers are followed by their events, not by where they
// are now, and played to the widgets a step a frame: down where it landed, moved, lifted (a finger already gone stays for
// the frame or two that takes). A second tap that arrives with the first one's end waits its turn.
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::touchFrame(float& mx, float& my, bool& lmb, bool& scrollDown, float dt) {
    constexpr float kSlop = 9.0f, kLongS = 0.45f, kOff = -1e5f;
    auto& t = touch_;
    // The finger: the page's (or the harness's) where there is one, else the mouse (the desktop stand-in, a harness click).
    bool down = lmb;
    float x = mx, y = my;
    // Those that turned out to be the stick's go (it had them last frame, so before this frame's: a new finger may have the same id).
    for (int id : touchOwned_)
        for (size_t i = fingers_.size(); i-- > 0;)
            if (fingers_[i].id == id && fingers_[i].down) {
                if (i == 0 && t.follow) t.follow = t.wasDown = false, t.mode = TouchMode::Idle; // no tap
                fingers_.erase(fingers_.begin() + (ptrdiff_t)i);
            }
    const float inv = 1.0f / layoutScale();
    for (const phone::Event& e : phone::events()) {
        if (!e.ui) continue;
        const float ex = e.pos.x * inv, ey = e.pos.y * inv;
        size_t i = fingers_.size();
        while (i-- > 0 && !(fingers_[i].id == e.id && fingers_[i].down)) {}
        if (e.kind == phone::Event::Down) {
            if (i < fingers_.size()) fingers_[i].down = false, fingers_[i].cancelled = true;
            fingers_.push_back({e.id, ex, ey, ex, ey, true, false, {{e.t, ey}}});
            continue;
        }
        if (i >= fingers_.size()) continue;
        UiFinger& f = fingers_[i];
        f.x = ex; f.y = ey;
        f.trail.push_back({e.t, ey});
        if (f.trail.size() > 32) f.trail.erase(f.trail.begin());
        if (e.kind == phone::Event::Move) continue;
        f.down = false;
        f.cancelled = e.kind == phone::Event::Cancel; // the system took it: no tap
        if (i > 0 && fingers_[0].down) fingers_.erase(fingers_.begin() + (ptrdiff_t)i); // beside another one: the UI follows one at a time
    }
    const auto alive = [&](int id) {
        for (const phone::Touch& q : phone::touches()) if (q.id == id) return true;
        return false;
    };
    for (UiFinger& f : fingers_) if (f.down && !alive(f.id)) f.down = false, f.cancelled = true; // (its end was never seen)
    const auto moved = [&](const UiFinger& f) { return (f.x - f.sx) * (f.x - f.sx) + (f.y - f.sy) * (f.y - f.sy) > kSlop * kSlop; };
    float vy = 0.0f;
    if (!fingers_.empty()) {
        const UiFinger& f = fingers_.front();
        const bool fresh = !t.follow;
        t.follow = true;
        t.id = f.id;
        x = f.x; y = f.y;
        // Lifted, but not all of it seen yet: still down for this frame.
        const bool unseen = fresh || ((t.mode == TouchMode::Pending || t.mode == TouchMode::Long) && moved(f)) ||
                            (t.mode == TouchMode::Press && std::fabs(x - t.px) + std::fabs(y - t.py) > 0.5f) ||
                            (t.mode == TouchMode::Claimed && std::fabs(y - t.y) > 0.5f);
        down = f.down || (!f.cancelled && unseen);
        if (f.cancelled) t.mode = TouchMode::Idle;
        // Its speed over its last twentieth of a second (longer where the events are further apart), by the events' own times.
        for (size_t i = f.trail.size(); i-- > 0;) {
            const double s = f.trail.back().first - f.trail[i].first;
            if (s > 0.008) vy = (float)((f.trail.back().second - f.trail[i].second) / s);
            if (s >= 0.05) break;
        }
    } else if (!phone::touches().empty()) {
        down = false; x = t.x; y = t.y;
    } else {
        if (!down && t.wasDown) { x = t.x; y = t.y; }
        if (down && t.wasDown && std::find(touchOwned_.begin(), touchOwned_.end(), -1) != touchOwned_.end()) {
            // the mouse, standing in for the finger on the stick (touchOwn(-1))
            t.x = x; t.y = y; t.mode = TouchMode::Idle;
            touchOwned_.clear(); touchZones_.clear();
            mx = my = kOff; lmb = scrollDown = false;
            return;
        }
    }
    touchOwned_.clear();
    const auto inZone = [&](TouchZone z) {
        for (const ZoneRect& r : touchZones_)
            if (r.z == z && t.sx >= r.x && t.sx < r.x + r.w && t.sy >= r.y && t.sy < r.y + r.h) return true;
        return false;
    };
    t.released = false;
    const float py = t.y;
    if (down || t.follow) { t.x = x; t.y = y; }
    if (t.mode == TouchMode::TapUp) t.mode = TouchMode::Idle; // (the release frame was the last one's)
    // The frame it lands decides nothing, however far it has come: a sheet makes its claim (touchClaim) from what it sees then.
    const bool landed = down && !t.wasDown;
    if (landed) {
        t.sx = t.follow ? fingers_.front().sx : x;
        t.sy = t.follow ? fingers_.front().sy : y;
        t.vy = 0; t.t = 0; t.claimUp = t.claimDown = false;
        t.mode = inZone(TouchZone::Press) ? TouchMode::Press : TouchMode::Pending;
    } else if (down) {
        t.t += dt;
        if (dt > 1e-4f && !t.follow) t.vy += ((y - py) / dt - t.vy) * std::min(1.0f, dt * 18.0f);
    }
    if (t.follow) t.vy = vy;
    const bool lifted = !down && t.wasDown;
    t.wasDown = t.down = down;
    float px = kOff, py2 = kOff;
    lmb = scrollDown = false;
    switch (t.mode) {
    case TouchMode::Pending:
    case TouchMode::Long: {
        const float dx = t.x - t.sx, dy = t.y - t.sy;
        px = t.sx; py2 = t.sy;
        if (landed) break;
        if (lifted) {
            if (t.mode == TouchMode::Long) { t.mode = TouchMode::Idle; px = py2 = kOff; break; }
            t.mode = TouchMode::TapUp;
            lmb = true;
        } else if (dx * dx + dy * dy > kSlop * kSlop) {
            if (std::fabs(dx) > std::fabs(dy) && inZone(TouchZone::Slide)) { t.mode = TouchMode::Press; lmb = true; }
            else {
                t.mode = (dy < 0.0f ? t.claimUp : t.claimDown) && std::fabs(dy) > std::fabs(dx) ? TouchMode::Claimed : TouchMode::Scroll;
                px = py2 = kOff;
                scrollDown = t.mode == TouchMode::Scroll;
            }
        } else if (t.t > kLongS) t.mode = TouchMode::Long;
        break;
    }
    case TouchMode::Press:
        px = landed ? t.sx : t.x; py2 = landed ? t.sy : t.y;
        lmb = down;
        if (lifted) t.mode = TouchMode::Idle;
        break;
    case TouchMode::Scroll:
        scrollDown = true; // (the frame it lifts too: a flick on a slow phone is two frames long)
        if (lifted) t.mode = TouchMode::Idle;
        break;
    case TouchMode::Claimed:
        if (lifted) { t.released = true; t.mode = TouchMode::Idle; }
        break;
    default:
        // The frame after a tap: the pointer is still there, so a widget that acts on the release sees one.
        if (prevLmb) { px = t.sx; py2 = t.sy; }
        break;
    }
    t.px = px; t.py = py2;
    if (!down && t.follow) { fingers_.erase(fingers_.begin()); t.follow = false; }
    if (!down && !lifted && !prevLmb) { t.x = t.y = kOff; t.id = -1; }
    touchZones_.clear();
    mx = px;
    my = py2;
}

void UIRenderer::addMouseCaptureRect(float x, float y, float w, float h) {
    if (phone::active()) capRects_.push_back({x, y, w, h});
    if (frameInput.mouseX >= x && frameInput.mouseX < x + w &&
        frameInput.mouseY >= y && frameInput.mouseY < y + h)
        mouseIsOverUI = true;
}

// ─────────────────────────────────────────────────────────────────────────────
// cursorShapeForEdge — maps a resize-edge bitmask to a GLFW resize cursor shape
// ─────────────────────────────────────────────────────────────────────────────
static int cursorShapeForEdge(uint8_t edge) {
    bool l = edge & kResizeLeft, r = edge & kResizeRight;
    bool t = edge & kResizeTop,  b = edge & kResizeBottom;
    if ((l && t) || (r && b)) return GLFW_RESIZE_NWSE_CURSOR;
    if ((r && t) || (l && b)) return GLFW_RESIZE_NESW_CURSOR;
    if (l || r) return GLFW_RESIZE_EW_CURSOR;
    if (t || b) return GLFW_RESIZE_NS_CURSOR;
    return 0;
}

// ─────────────────────────────────────────────────────────────────────────────
// updateWindowChrome — apply drag/resize deltas, clamp to screen, arm resize.
// Full 8-direction (4 edges + 4 corners) hit test, each edge anchored so the
// opposite edge stays fixed while dragging (matches standard OS window resize).
//
// Tracking is ABSOLUTE (anchored to the mouse position + window rect at the
// moment the drag/resize began), not per-frame deltas accumulated onto the
// current size. With per-frame deltas, once minW/maxW (or the screen-edge
// clamp) caps the window for even one frame while the mouse keeps moving, a
// permanent gap opens between the cursor and the window edge — the edge keeps
// moving at the mouse's rate but never re-syncs, even after the mouse comes
// back within range. Recomputing fresh from the anchor every frame is
// self-correcting: as soon as the candidate size/position falls back inside
// the clamp, it exactly matches the cursor again with zero residual drift.
// ─────────────────────────────────────────────────────────────────────────────
bool UIRenderer::updateWindowChrome(WindowChrome& c, const UIInput& inp,
                                     float minW, float minH, float maxW, float maxH) {
    if (!inp.lmbDown) {
        c.dragging = false;
        c.resizeEdge = kResizeNone;
    }
    if (!c.dragging) c.dragAnchored_ = false;
    if (c.resizeEdge == kResizeNone) c.resizeAnchored_ = false;

    if (c.dragging && !c.dragAnchored_) {
        c.dragStartMouseX_ = inp.mouseX;
        c.dragStartMouseY_ = inp.mouseY;
        c.dragStartX_ = c.x;
        c.dragStartY_ = c.y;
        c.dragAnchored_ = true;
    }
    if (c.dragging) {
        c.x = c.dragStartX_ + (inp.mouseX - c.dragStartMouseX_);
        c.y = c.dragStartY_ + (inp.mouseY - c.dragStartMouseY_);
    }

    if (c.resizeEdge != kResizeNone && !c.resizeAnchored_) {
        c.resizeStartMouseX_ = inp.mouseX;
        c.resizeStartMouseY_ = inp.mouseY;
        c.resizeStartX_ = c.x;
        c.resizeStartY_ = c.y;
        c.resizeStartW_ = c.w;
        c.resizeStartH_ = c.h;
        c.resizeAnchored_ = true;
    }
    if (c.resizeEdge != kResizeNone) {
        float totalDX = inp.mouseX - c.resizeStartMouseX_;
        float totalDY = inp.mouseY - c.resizeStartMouseY_;
        if (c.resizeEdge & kResizeLeft) {
            float right = c.resizeStartX_ + c.resizeStartW_;
            c.w = glm::clamp(c.resizeStartW_ - totalDX, minW, maxW);
            c.x = right - c.w;
        }
        if (c.resizeEdge & kResizeRight) {
            c.w = glm::clamp(c.resizeStartW_ + totalDX, minW, maxW);
        }
        if (c.resizeEdge & kResizeTop) {
            float bottom = c.resizeStartY_ + c.resizeStartH_;
            c.h = glm::clamp(c.resizeStartH_ - totalDY, minH, maxH);
            c.y = bottom - c.h;
        }
        if (c.resizeEdge & kResizeBottom) {
            c.h = glm::clamp(c.resizeStartH_ + totalDY, minH, maxH);
        }
    }

    c.x = glm::clamp(c.x, 0.0f, std::max(0.0f, inp.screenW - c.w));
    c.y = glm::clamp(c.y, 0.0f, std::max(0.0f, inp.screenH - c.h));

    // Edge/corner hit test: plain mouse-rect math (not Clay_Hovered()) so this can
    // run before the window's CLAY() tree is declared, same idiom as the
    // slider-track hit test. Skipped while already dragging the title bar.
    if (!c.dragging) {
        const float kMargin = 6.0f;
        bool nearLeft   = fabsf(inp.mouseX - c.x)         <= kMargin && inp.mouseY >= c.y - kMargin && inp.mouseY <= c.y + c.h + kMargin;
        bool nearRight  = fabsf(inp.mouseX - (c.x + c.w)) <= kMargin && inp.mouseY >= c.y - kMargin && inp.mouseY <= c.y + c.h + kMargin;
        bool nearTop    = fabsf(inp.mouseY - c.y)         <= kMargin && inp.mouseX >= c.x - kMargin && inp.mouseX <= c.x + c.w + kMargin;
        bool nearBottom = fabsf(inp.mouseY - (c.y + c.h)) <= kMargin && inp.mouseX >= c.x - kMargin && inp.mouseX <= c.x + c.w + kMargin;

        uint8_t hoverEdge = kResizeNone;
        if (nearLeft)   hoverEdge |= kResizeLeft;
        if (nearRight)  hoverEdge |= kResizeRight;
        if (nearTop)    hoverEdge |= kResizeTop;
        if (nearBottom) hoverEdge |= kResizeBottom;

        if (hoverEdge != kResizeNone) {
            requestCursor(cursorShapeForEdge(hoverEdge));
            if (inp.lmbPressed && c.resizeEdge == kResizeNone)
                c.resizeEdge = hoverEdge;
        }
    }
    if (c.resizeEdge != kResizeNone)
        requestCursor(cursorShapeForEdge(c.resizeEdge));

    return c.dragging || c.resizeEdge != kResizeNone;
}

// ─────────────────────────────────────────────────────────────────────────────
// applyCursor — sets the OS cursor requested this frame by updateWindowChrome
// (or resets to the default arrow if nothing requested one). Called once at
// the end of record() so multiple windows' requests within a frame collapse
// into a single glfwSetCursor call.
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::applyCursor() {
    if (!window_) return;
    GLFWcursor* target = nullptr;
    switch (pendingCursorShape) {
    case GLFW_RESIZE_EW_CURSOR:   target = cursorEW;   break;
    case GLFW_RESIZE_NS_CURSOR:   target = cursorNS;   break;
    case GLFW_RESIZE_NWSE_CURSOR: target = cursorNWSE; break;
    case GLFW_RESIZE_NESW_CURSOR: target = cursorNESW; break;
    default: target = nullptr; break;
    }
    glfwSetCursor(window_, target);
}

// ─────────────────────────────────────────────────────────────────────────────
// tooltip — small floating text box near the cursor, shown while `show` is true.
// Flips to the opposite side of the cursor when the default placement would
// clip off the right or bottom screen edge (estimated size — no post-layout
// query available yet — just needs to be close enough to decide which side
// has room, not pixel-exact).
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::tooltip(const UIInput& inp, bool show, const char* text, uint16_t fontSize) {
    if (!show || !text || !*text) return;
    if (phone::active() && !inp.longPress) return; // (a finger does not hover)

    // Default: the tooltip's BOTTOM-RIGHT corner sits on the cursor (it grows
    // up-and-left), matching the common bottom-right-of-screen usage (settings
    // gear, etc.) — only flip a side away from that default when it's actually
    // needed, i.e. the cursor is close enough to the LEFT or TOP screen edge that
    // growing left/up would run off-screen. There's no equivalent check against
    // the right/bottom edges: growing left/up from anywhere on screen can't
    // overflow those edges by construction. Thresholds are generous fixed
    // estimates of a tooltip's max width/height (no post-layout size query is
    // available yet — see the CORNER-anchor comment below for why that's fine).
    bool flipX = inp.mouseX < 220.0f; // too close to the left edge to grow left
    bool flipY = inp.mouseY < 60.0f;  // too close to the top edge to grow up

    // Which CORNER of the tooltip is anchored to the offset point (via
    // attachPoints) is what's flipped — Clay then positions it using the actual
    // measured size after layout, so no width/height estimate is needed for the
    // positioning itself, only for the flip decision above.
    Clay_FloatingAttachPointType elemAnchor;
    if (!flipX && !flipY) elemAnchor = CLAY_ATTACH_POINT_RIGHT_BOTTOM;
    else if (flipX && !flipY) elemAnchor = CLAY_ATTACH_POINT_LEFT_BOTTOM;
    else if (!flipX && flipY) elemAnchor = CLAY_ATTACH_POINT_RIGHT_TOP;
    else elemAnchor = CLAY_ATTACH_POINT_LEFT_TOP;

    // Anchored exactly at the cursor position — no gap. Which corner of the
    // tooltip sits there (picked above) is what keeps it from ever overlapping
    // the cursor itself: e.g. bottom-right of screen anchors the tooltip's own
    // bottom-right corner at the cursor, so the box grows up-and-left from it.
    float tx = inp.mouseX;
    float ty = inp.mouseY;
    // (2026-10-21, low resolutions) A long tooltip ran off the LEFT edge from a cursor further in than the fixed
    // 220-px estimate (a 550-px tip at x 360 started at -190). With the text's real width: anchor its left edge,
    // placed where the box fits on screen.
    {
        const float w = textAdvance(text, (int)strlen(text), (float)fontSize) + 16.0f;
        if (!flipX && inp.mouseX - w < 0.0f)
        {
            elemAnchor = flipY ? CLAY_ATTACH_POINT_LEFT_TOP : CLAY_ATTACH_POINT_LEFT_BOTTOM;
            tx = std::max(0.0f, std::min(inp.mouseX, inp.screenW - w));
        }
        else if (flipX && inp.mouseX + w > inp.screenW)
            tx = std::max(0.0f, inp.screenW - w);
    }

    Clay_String s{ false, (int32_t)strlen(text), text };
    CLAY(CLAY_IDI("UITooltip", tooltipSeq++), {
        .layout = {
            .sizing  = { CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0) },
            .padding = { 7, 7, 5, 5 } },
        .backgroundColor = { 18, 18, 20, 235 },
        .cornerRadius = CLAY_CORNER_RADIUS(4),
        .floating = {
            .offset = { tx, ty },
            .zIndex = 100,
            .attachPoints = { .element = elemAnchor, .parent = CLAY_ATTACH_POINT_LEFT_TOP },
            // PASSTHROUGH is required now that the tooltip is anchored exactly on the
            // cursor: without it, the tooltip (topmost, zIndex 100) becomes the element
            // Clay considers "hovered" the instant it appears, which un-hovers the
            // button underneath, which hides the tooltip, which re-hovers the button —
            // an every-other-frame flicker/oscillation on anything with a tooltip.
            .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
            .attachTo = CLAY_ATTACH_TO_ROOT },
        .border = { .color = {255, 255, 255, 40}, .width = CLAY_BORDER_ALL(1) } })
    {
        CLAY_TEXT(s, CLAY_TEXT_CONFIG({ .textColor = {225, 225, 230, 255}, .fontSize = fontSize }));
    }
}

void UIRenderer::tooltipKV(const UIInput& inp, bool show, const char* title,
                           const UITooltipRow* rows, int rowCount, uint16_t fontSize) {
    if (!show || ((!title || !*title) && rowCount <= 0)) return;
    if (phone::active() && !inp.longPress) return;

    float estW = 0.0f;
    if (title && *title)
        estW = std::max(estW, textAdvance(title, (int)strlen(title), (float)fontSize));
    for (int i = 0; i < rowCount; ++i) {
        const float lw = rows[i].label ? textAdvance(rows[i].label, (int)strlen(rows[i].label), (float)fontSize) : 0.0f;
        const float vw = rows[i].value ? textAdvance(rows[i].value, (int)strlen(rows[i].value), (float)fontSize, true) : 0.0f;
        estW = std::max(estW, lw + vw + 18.0f);
    }
    estW += 18.0f;
    const float estH = (float)((title && *title ? 1 : 0) + rowCount) * ((float)fontSize * 1.45f) + 14.0f;

    bool flipX = inp.mouseX < estW + 12.0f;
    bool flipY = inp.mouseY < estH + 12.0f;
    Clay_FloatingAttachPointType elemAnchor =
        (!flipX && !flipY) ? CLAY_ATTACH_POINT_RIGHT_BOTTOM :
        (flipX && !flipY)  ? CLAY_ATTACH_POINT_LEFT_BOTTOM :
        (!flipX && flipY)  ? CLAY_ATTACH_POINT_RIGHT_TOP : CLAY_ATTACH_POINT_LEFT_TOP;

    float tx = inp.mouseX;
    float ty = inp.mouseY;
    if (flipX && tx + estW > inp.screenW)
        tx = std::max(0.0f, inp.screenW - estW);
    if (!flipX && tx - estW < 0.0f) {
        elemAnchor = flipY ? CLAY_ATTACH_POINT_LEFT_TOP : CLAY_ATTACH_POINT_LEFT_BOTTOM;
        tx = std::max(0.0f, std::min(inp.mouseX, inp.screenW - estW));
    }

    const int tipBase = tooltipSeq++;
    CLAY(CLAY_IDI("UITooltipKV", tipBase), {
        .layout = {
            .sizing = { CLAY_SIZING_FIT(0), CLAY_SIZING_FIT(0) },
            .padding = { 9, 9, 6, 7 },
            .childGap = 3,
            .layoutDirection = CLAY_TOP_TO_BOTTOM },
        .backgroundColor = { 12, 13, 16, 242 },
        .cornerRadius = CLAY_CORNER_RADIUS(5),
        .floating = {
            .offset = { tx, ty },
            .zIndex = 100,
            .attachPoints = { .element = elemAnchor, .parent = CLAY_ATTACH_POINT_LEFT_TOP },
            .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
            .attachTo = CLAY_ATTACH_TO_ROOT },
        .border = { .color = {255, 255, 255, 38}, .width = CLAY_BORDER_ALL(1) } })
    {
        if (title && *title) {
            Clay_String ts{ false, (int32_t)strlen(title), title };
            CLAY(CLAY_IDI("UITipKVT", tipBase), {
                .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) }, .padding = { 0, 0, 0, 3 } },
                .border = { .color = {255, 255, 255, 22}, .width = { .bottom = 1 } } })
            {
                CLAY_TEXT(ts, CLAY_TEXT_CONFIG({ .textColor = {240, 242, 248, 255}, .fontSize = fontSize, .wrapMode = CLAY_TEXT_WRAP_NONE }));
            }
        }
        for (int i = 0; i < rowCount; ++i) {
            CLAY(CLAY_IDI("UITipKVR", tipBase * 32 + i), {
                .layout = {
                    .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIT(0) },
                    .childGap = 14,
                    .childAlignment = { .y = CLAY_ALIGN_Y_CENTER },
                    .layoutDirection = CLAY_LEFT_TO_RIGHT } })
            {
                if (rows[i].label && *rows[i].label) {
                    Clay_String ls{ false, (int32_t)strlen(rows[i].label), rows[i].label };
                    CLAY_TEXT(ls, CLAY_TEXT_CONFIG({ .textColor = {145, 148, 158, 230}, .fontSize = fontSize, .wrapMode = CLAY_TEXT_WRAP_NONE }));
                }
                CLAY(CLAY_IDI("UITipKVS", tipBase * 32 + i), { .layout = { .sizing = { CLAY_SIZING_GROW(0), CLAY_SIZING_FIXED(1) } } }) {}
                if (rows[i].value && *rows[i].value) {
                    Clay_String vs{ false, (int32_t)strlen(rows[i].value), rows[i].value };
                    Clay_Color vc = rows[i].useCustomColor
                        ? Clay_Color{ rows[i].valueColor.r * 255.0f, rows[i].valueColor.g * 255.0f,
                                      rows[i].valueColor.b * 255.0f, rows[i].valueColor.a * 255.0f }
                        : Clay_Color{ 225, 228, 236, 255 };
                    CLAY_TEXT(vs, CLAY_TEXT_CONFIG({ .textColor = vc, .fontId = tabularFontId(), .fontSize = fontSize, .wrapMode = CLAY_TEXT_WRAP_NONE }));
                }
            }
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// scrollbar — thin vertical thumb along the right edge of a scroll container,
// sized/positioned from Clay_GetScrollContainerData (viewport vs content height,
// current scroll offset). No-op if the container isn't found or doesn't overflow.
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::scrollbar(Clay_ElementId containerId, int16_t zIndex) {
    Clay_ScrollContainerData data = Clay_GetScrollContainerData(containerId);
    if (!data.found) return;

    float viewH = data.scrollContainerDimensions.height;
    float contentH = data.contentDimensions.height;
    float maxScroll = contentH - viewH;
    if (maxScroll <= 1.0f) return; // content fits — nothing to indicate

    float trackH = viewH;
    float thumbH = std::max(24.0f, trackH * (viewH / contentH));
    // Clay's scroll position is negative as content scrolls down (child offset
    // shifts content up), so negate to get a positive [0, maxScroll] progress.
    float scrolled = data.scrollPosition ? glm::clamp(-data.scrollPosition->y, 0.0f, maxScroll) : 0.0f;
    float thumbY = (scrolled / maxScroll) * (trackH - thumbH);

    CLAY(CLAY_IDI("UIScrollThumb", (int)containerId.id), {
        .layout = {
            .sizing = { CLAY_SIZING_FIXED(4), CLAY_SIZING_FIXED(thumbH) } },
        .backgroundColor = { 255, 255, 255, 55 },
        .cornerRadius = CLAY_CORNER_RADIUS(2),
        .floating = {
            .offset = { -3.0f, thumbY },
            .parentId = containerId.id,
            .zIndex = zIndex, // = its window's: a window over this one hides the thumb
            .attachPoints = { .element = CLAY_ATTACH_POINT_RIGHT_TOP, .parent = CLAY_ATTACH_POINT_RIGHT_TOP },
            .pointerCaptureMode = CLAY_POINTER_CAPTURE_MODE_PASSTHROUGH,
            .attachTo = CLAY_ATTACH_TO_ELEMENT_WITH_ID } }) {}
}

// ─────────────────────────────────────────────────────────────────────────────
// pushPlot — line series as axis-aligned quads. Each segment is cut into pieces no wider than the
// line thickness, each covering its own x span and the y span it crosses, so a steep or shallow
// segment both draw as a line of that thickness (a staircase at worst, invisible at plot density).
void UIRenderer::pushPlot(float bx, float by, float bw, float bh, const UIPlot& plot)
{
    for (int si = 0; si < plot.seriesCount; ++si)
    {
        const UIPlotSeries& ser = plot.series[si];
        const float t = std::max(ser.thickness, 1.0f);
        for (int i = 0; i + 1 < ser.count; ++i)
        {
            const float y0n = ser.y[i], y1n = ser.y[i + 1];
            if (std::isnan(y0n) || std::isnan(y1n))
                continue;
            const float x0 = bx + std::clamp(ser.x[i], 0.0f, 1.0f) * bw;
            const float x1 = bx + std::clamp(ser.x[i + 1], 0.0f, 1.0f) * bw;
            const float y0 = by + (1.0f - std::clamp(y0n, 0.0f, 1.0f)) * bh;
            const float y1 = by + (1.0f - std::clamp(y1n, 0.0f, 1.0f)) * bh;
            const int pieces = std::max(1, (int)std::ceil(std::abs(x1 - x0) / t));
            for (int k = 0; k < pieces; ++k)
            {
                const float a = (float)k / pieces, b = (float)(k + 1) / pieces;
                const float xa = x0 + (x1 - x0) * a, xb = x0 + (x1 - x0) * b;
                const float ya = y0 + (y1 - y0) * a, yb = y0 + (y1 - y0) * b;
                const float left = std::min(xa, xb) - 0.5f * t, top = std::min(ya, yb) - 0.5f * t;
                pushQuad(left, top, std::abs(xb - xa) + t, std::abs(yb - ya) + t, 0, 0, 1, 1, ser.color, 0.0f);
            }
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// pushQuadGradV — trapezoid/quad from (x0,y0Top)..(x1,y1Top) down to yBase with
// vertical color interpolation (used for subtle gradient fills under plot curves).
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::pushQuadGradV(float x0, float y0Top, float x1, float y1Top, float yBase,
                               glm::vec4 topColor, glm::vec4 botColor) {
    if (batchVertOffset + vertices.size() + 4 > MAX_VERTS)   return;
    if (batchIdxOffset  + indices.size()  + 6 > MAX_INDICES) return;

    if (s_nightFilter) {
        topColor = glm::vec4(std::max(topColor.r, std::max(topColor.g, topColor.b)), 0.0f, 0.0f, topColor.a);
        botColor = glm::vec4(std::max(botColor.r, std::max(botColor.g, botColor.b)), 0.0f, 0.0f, botColor.a);
    }

    uint32_t base = (uint32_t)vertices.size();
    // Mode 0 with zero cornerRadius and localPos=(0,0), halfSize=(1e4,1e4) -> always full coverage inside quad.
    const glm::vec2 inside{0.0f, 0.0f};
    const glm::vec2 bigHalf{10000.0f, 10000.0f};
    const glm::vec4 zeroR{0.0f};
    vertices.push_back({ {x0, y0Top}, {0.0f, 0.0f}, topColor, 0.0f, inside, bigHalf, zeroR });
    vertices.push_back({ {x1, y1Top}, {1.0f, 0.0f}, topColor, 0.0f, inside, bigHalf, zeroR });
    vertices.push_back({ {x1, yBase}, {1.0f, 1.0f}, botColor, 0.0f, inside, bigHalf, zeroR });
    vertices.push_back({ {x0, yBase}, {0.0f, 1.0f}, botColor, 0.0f, inside, bigHalf, zeroR });

    indices.push_back(base + 0);
    indices.push_back(base + 1);
    indices.push_back(base + 2);
    indices.push_back(base + 0);
    indices.push_back(base + 2);
    indices.push_back(base + 3);
}

// ─────────────────────────────────────────────────────────────────────────────
// pushLineSegment — subpixel anti-aliased oriented capsule segment (ui.frag mode 4)
// with optional periodic dash pattern.
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::pushLineSegment(float x0, float y0, float x1, float y1,
                                 float thickness, glm::vec4 color,
                                 float arcStartPx, float dashPeriodPx, float dashDuty) {
    if (batchVertOffset + vertices.size() + 4 > MAX_VERTS)   return;
    if (batchIdxOffset  + indices.size()  + 6 > MAX_INDICES) return;

    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float len = std::hypot(dx, dy);
    if (len < 1e-4f) return;

    if (s_nightFilter)
        color = glm::vec4(std::max(color.r, std::max(color.g, color.b)), 0.0f, 0.0f, color.a);

    const float hw = std::max(0.45f, thickness * 0.5f);
    const float pad = 1.25f;
    const float ext = hw + pad;
    const float halfLen = len * 0.5f;
    const glm::vec2 dir{ dx / len, dy / len };
    const glm::vec2 nrm{ -dir.y, dir.x };
    const glm::vec2 mid{ (x0 + x1) * 0.5f, (y0 + y1) * 0.5f };

    const float alongExt = halfLen + ext;
    const glm::vec2 p00 = mid - dir * alongExt - nrm * ext;
    const glm::vec2 p10 = mid + dir * alongExt - nrm * ext;
    const glm::vec2 p11 = mid + dir * alongExt + nrm * ext;
    const glm::vec2 p01 = mid - dir * alongExt + nrm * ext;

    const glm::vec2 hs{ halfLen, hw };
    const glm::vec4 dashCfg{ dashDuty, 0.0f, 0.0f, 0.0f };
    const float ls = layoutScale(); // (the fragment shader's distances are screen pixels)
    const float arc0 = (arcStartPx - ext) * ls;
    const float arc1 = (arcStartPx + len + ext) * ls;
    dashPeriodPx *= ls;

    uint32_t base = (uint32_t)vertices.size();
    vertices.push_back({ p00, {arc0, dashPeriodPx}, color, 4.0f, glm::vec2(-alongExt, -ext) * ls, hs * ls, dashCfg });
    vertices.push_back({ p10, {arc1, dashPeriodPx}, color, 4.0f, glm::vec2( alongExt, -ext) * ls, hs * ls, dashCfg });
    vertices.push_back({ p11, {arc1, dashPeriodPx}, color, 4.0f, glm::vec2( alongExt,  ext) * ls, hs * ls, dashCfg });
    vertices.push_back({ p01, {arc0, dashPeriodPx}, color, 4.0f, glm::vec2(-alongExt,  ext) * ls, hs * ls, dashCfg });

    indices.push_back(base + 0);
    indices.push_back(base + 1);
    indices.push_back(base + 2);
    indices.push_back(base + 0);
    indices.push_back(base + 2);
    indices.push_back(base + 3);
}

void UIRenderer::pushCircle(float cx, float cy, float radius, glm::vec4 color) {
    const float d = radius * 2.0f;
    pushQuad(cx - radius, cy - radius, d, d, 0.0f, 0.0f, 1.0f, 1.0f, color, 0.0f, glm::vec4(radius));
}

// ─────────────────────────────────────────────────────────────────────────────
// pushPlotCanvas — generalized hardware-scissored plot renderer ('PLT2')
// ─────────────────────────────────────────────────────────────────────────────
namespace {
void fmtPlotTick(double v, double step, UIPlotTickFmt fmt, char* buf, size_t n) {
    switch (fmt) {
    case UIPlotTickFmt::Integer:
        std::snprintf(buf, n, "%.0f", std::round(v));
        return;
    case UIPlotTickFmt::Mag: {
        const double av = std::abs(v);
        if (std::abs(v - std::round(v)) < 1e-3 && step >= 0.99)
            std::snprintf(buf, n, av < 1e-3 ? "0" : "%.0f", v);
        else
            std::snprintf(buf, n, "%.1f", v);
        return;
    }
    case UIPlotTickFmt::Deg:
        if (step < 0.99) std::snprintf(buf, n, "%.1fd", v);
        else             std::snprintf(buf, n, "%.0fd", v);
        return;
    case UIPlotTickFmt::Percent:
        if (step < 0.1)      std::snprintf(buf, n, "%.2f%%", v);
        else if (step < 1.0) std::snprintf(buf, n, "%.1f%%", v);
        else                 std::snprintf(buf, n, "%.0f%%", v);
        return;
    case UIPlotTickFmt::UtcTime: {
        // J2000 epoch is 2000-01-01 12:00:00 UTC (+43200 s offset from midnight).
        double sod = std::fmod(v + 43200.0, 86400.0);
        if (sod < 0.0) sod += 86400.0;
        const int tot = (int)std::llround(sod) % 86400;
        const int hh = tot / 3600;
        const int mm = (tot % 3600) / 60;
        const int ss = tot % 60;
        if (step < 59.0)
            std::snprintf(buf, n, "%02d:%02d:%02d", hh, mm, ss);
        else
            std::snprintf(buf, n, "%02d:%02d", hh, mm);
        return;
    }
    case UIPlotTickFmt::LocalSolar: {
        // Seconds relative to local midnight (-43200..+43200) -> HH:MM
        double s = std::fmod(v + 86400.0 * 4.0, 86400.0);
        const int tot = (int)std::llround(s) % 86400;
        std::snprintf(buf, n, "%02d:%02d", tot / 3600, (tot % 3600) / 60);
        return;
    }
    case UIPlotTickFmt::Days:
        if (step < 0.99) std::snprintf(buf, n, "d+%.1f", v);
        else             std::snprintf(buf, n, "d+%.0f", v);
        return;
    case UIPlotTickFmt::AutoNumber:
    default:
        if (std::abs(v) < 1e-9) {
            std::snprintf(buf, n, "0");
            return;
        }
        if (step >= 1.0 && std::abs(v - std::round(v)) < 1e-4)
            std::snprintf(buf, n, "%.0f", v);
        else if (step >= 0.1)
            std::snprintf(buf, n, "%.1f", v);
        else if (step >= 0.01)
            std::snprintf(buf, n, "%.2f", v);
        else
            std::snprintf(buf, n, "%.3f", v);
        return;
    }
}

double computeNiceStep(double span, int maxTicks, UIPlotTickFmt fmt) {
    if (span <= 0.0 || maxTicks < 2) return 1.0;
    const double raw = span / (double)std::max(1, maxTicks - 1);

    if (fmt == UIPlotTickFmt::UtcTime || fmt == UIPlotTickFmt::LocalSolar) {
        static constexpr double kSteps[] = {
            5, 10, 15, 30, 60, 120, 300, 600, 900, 1800, 3600, 7200, 10800, 14400, 21600, 43200, 86400
        };
        for (double s : kSteps)
            if (s >= raw * 0.85) return s;
        return std::ceil(raw / 86400.0) * 86400.0;
    }
    if (fmt == UIPlotTickFmt::Deg) {
        static constexpr double kSteps[] = { 0.5, 1, 2, 5, 10, 15, 30, 45, 90 };
        for (double s : kSteps)
            if (s >= raw * 0.85) return s;
        return 90.0;
    }
    if (fmt == UIPlotTickFmt::Mag) {
        static constexpr double kSteps[] = { 0.1, 0.25, 0.5, 1.0, 2.0, 3.0, 5.0 };
        for (double s : kSteps)
            if (s >= raw * 0.85) return s;
        return 5.0;
    }
    if (fmt == UIPlotTickFmt::Days) {
        static constexpr double kSteps[] = { 0.25, 0.5, 1, 2, 5, 7, 14, 30, 60, 90, 180, 365 };
        for (double s : kSteps)
            if (s >= raw * 0.85) return s;
        return std::ceil(raw / 30.0) * 30.0;
    }

    const double mag = std::pow(10.0, std::floor(std::log10(std::max(raw, 1e-12))));
    const double norm = raw / mag;
    double mult = 1.0;
    if (norm <= 1.15)      mult = 1.0;
    else if (norm <= 2.3)  mult = 2.0;
    else if (norm <= 5.5)  mult = 5.0;
    else                   mult = 10.0;
    double step = mult * mag;
    if (fmt == UIPlotTickFmt::Integer && step < 1.0)
        step = 1.0;
    return step;
}

bool evalSeriesAtX(const UIPlotSeriesV2& ser, double qx, float& outY) {
    if (!ser.x || !ser.y || ser.count <= 0) return false;
    if (ser.count == 1) {
        if (std::isnan(ser.y[0])) return false;
        outY = ser.y[0];
        return true;
    }
    // Works for both ascending and non-monotonic X (e.g. Sun elevation): find nearest segment or sample.
    if (ser.x[0] <= ser.x[ser.count - 1]) {
        // Fast path: check monotonic ascending via binary search.
        int lo = 0, hi = ser.count - 1;
        if (qx <= ser.x[0]) {
            if (std::isnan(ser.y[0])) return false;
            outY = ser.y[0];
            return true;
        }
        if (qx >= ser.x[hi]) {
            if (std::isnan(ser.y[hi])) return false;
            outY = ser.y[hi];
            return true;
        }
        while (lo + 1 < hi) {
            int mid = (lo + hi) / 2;
            if (ser.x[mid] <= qx) lo = mid;
            else hi = mid;
        }
        if (ser.style == UIPlotSeriesStyle::Bars || ser.style == UIPlotSeriesStyle::Step) {
            const int pick = (std::abs(qx - ser.x[lo]) <= std::abs(ser.x[hi] - qx)) ? lo : hi;
            if (std::isnan(ser.y[pick])) return false;
            outY = ser.y[pick];
            return true;
        }
        const float y0 = ser.y[lo], y1 = ser.y[hi];
        if (std::isnan(y0) || std::isnan(y1)) return false;
        const double dx = ser.x[hi] - ser.x[lo];
        const float t = (dx > 1e-12) ? (float)std::clamp((qx - ser.x[lo]) / dx, 0.0, 1.0) : 0.0f;
        outY = y0 + (y1 - y0) * t;
        return true;
    }
    // Fallback: closest point in X.
    int best = -1;
    double bestD = 1e300;
    for (int i = 0; i < ser.count; ++i) {
        if (std::isnan(ser.y[i])) continue;
        const double d = std::abs(ser.x[i] - qx);
        if (d < bestD) { bestD = d; best = i; }
    }
    if (best < 0) return false;
    outY = ser.y[best];
    return true;
}
} // namespace

void UIRenderer::pushPlotCanvas(VkCommandBuffer cmd, std::vector<VkRect2D>& scissorStack,
                                const VkRect2D& fullScissor,
                                float bx, float by, float bw, float bh, const UIPlotCanvas& pc) {
    const float ix = bx + pc.padL;
    const float iy = by + pc.padT;
    const float iw = std::max(8.0f, bw - pc.padL - pc.padR);
    const float ih = std::max(8.0f, bh - pc.padT - pc.padB);
    const float fsPx = std::max(9.0f, pc.fontSize);

    const double xMin = pc.xAxis.viewMin;
    const double xMax = (pc.xAxis.viewMax > pc.xAxis.viewMin + 1e-12) ? pc.xAxis.viewMax : pc.xAxis.viewMin + 1.0;
    const double y0Min = pc.yLeft.viewMin;
    const double y0Max = (pc.yLeft.viewMax > pc.yLeft.viewMin + 1e-12) ? pc.yLeft.viewMax : pc.yLeft.viewMin + 1.0;
    const double y1Min = pc.yRight.viewMin;
    const double y1Max = (pc.yRight.viewMax > pc.yRight.viewMin + 1e-12) ? pc.yRight.viewMax : pc.yRight.viewMin + 1.0;

    auto mapX = [&](double x) -> float {
        return ix + (float)((x - xMin) / (xMax - xMin)) * iw;
    };
    auto mapY = [&](double y, uint8_t axis) -> float {
        const double lo = (axis == 1 && pc.yRight.enabled) ? y1Min : y0Min;
        const double hi = (axis == 1 && pc.yRight.enabled) ? y1Max : y0Max;
        const bool inv  = (axis == 1 && pc.yRight.enabled) ? pc.yRight.inverted : pc.yLeft.inverted;
        const double f = (y - lo) / (hi - lo);
        return iy + (float)(inv ? f : (1.0 - f)) * ih;
    };

    // Compute nice ticks for X, Y0, and optional Y1.
    const int maxXTicks = std::clamp((int)(iw / std::max(54.0f, fsPx * 5.8f)) + 1, 2, 10);
    const int maxYTicks = std::clamp((int)(ih / std::max(24.0f, fsPx * 2.4f)) + 1, 2, 8);
    const double xStep  = computeNiceStep(xMax - xMin, maxXTicks, pc.xAxis.fmt);
    const double y0Step = computeNiceStep(y0Max - y0Min, maxYTicks, pc.yLeft.fmt);
    const double y1Step = pc.yRight.enabled ? computeNiceStep(y1Max - y1Min, maxYTicks, pc.yRight.fmt) : 1.0;

    auto collectTicks = [](double lo, double hi, double step) {
        std::vector<double> out;
        if (step <= 0.0) return out;
        const double eps = step * 1e-4;
        double t = std::ceil((lo - eps) / step) * step;
        for (int guard = 0; guard < 32 && t <= hi + eps; ++guard, t += step) {
            if (std::abs(t) < step * 1e-6) t = 0.0;
            out.push_back(t);
        }
        return out;
    };
    const std::vector<double> xTicks  = collectTicks(xMin, xMax, xStep);
    const std::vector<double> y0Ticks = collectTicks(y0Min, y0Max, y0Step);
    const std::vector<double> y1Ticks = pc.yRight.enabled ? collectTicks(y1Min, y1Max, y1Step) : std::vector<double>{};

    // 1. Canvas frame background & crisp 1 px rounded border.
    pushQuad(ix, iy, iw, ih, 0.0f, 0.0f, 1.0f, 1.0f, pc.bgColor, 0.0f, glm::vec4(4.0f));
    pushQuad(ix, iy, iw, ih, 1.0f, 1.0f, 1.0f, 1.0f, pc.borderColor, 3.0f, glm::vec4(4.0f));

    // 2. Push hardware scissor clipped to inner canvas rect [ix+1 .. ix+iw-1, iy+1 .. iy+ih-1].
    flushBatch(cmd);
    const VkRect2D parent = scissorStack.empty() ? fullScissor : scissorStack.back();
    const float ls = layoutScale();
    const int32_t sx0 = std::max(parent.offset.x, std::max(0, (int32_t)std::floor((ix + 1.0f) * ls)));
    const int32_t sy0 = std::max(parent.offset.y, std::max(0, (int32_t)std::floor((iy + 1.0f) * ls)));
    const int32_t sx1 = std::min(parent.offset.x + (int32_t)parent.extent.width, (int32_t)std::ceil((ix + iw - 1.0f) * ls));
    const int32_t sy1 = std::min(parent.offset.y + (int32_t)parent.extent.height, (int32_t)std::ceil((iy + ih - 1.0f) * ls));
    VkRect2D innerScissor{};
    innerScissor.offset = { sx0, sy0 };
    innerScissor.extent = { (uint32_t)std::max(0, sx1 - sx0), (uint32_t)std::max(0, sy1 - sy0) };
    scissorStack.push_back(innerScissor);
    vkCmdSetScissor(cmd, 0, 1, &innerScissor);

    // 3. Shaded bands (e.g. twilight regimes).
    for (int i = 0; i < pc.bandCount; ++i) {
        const UIPlotBand& b = pc.bands[i];
        if (!b.horizontal) {
            const float x0 = mapX(std::min(b.a, b.b));
            const float x1 = mapX(std::max(b.a, b.b));
            if (x1 <= ix || x0 >= ix + iw) continue;
            const float cx0 = std::max(x0, ix);
            const float cx1 = std::min(x1, ix + iw);
            pushQuad(cx0, iy, cx1 - cx0, ih, 0, 0, 1, 1, b.color, 0.0f);
            if (b.label && *b.label) {
                const float tw = textAdvance(b.label, (int)std::strlen(b.label), fsPx * 0.9f);
                if (cx1 - cx0 >= tw + 10.0f) {
                    pushText(cx0 + 5.0f, iy + 4.0f, b.label, (int)std::strlen(b.label), fsPx * 0.9f, b.labelColor, false);
                }
            }
        } else {
            const float y0 = mapY(b.a, 0);
            const float y1 = mapY(b.b, 0);
            const float cy0 = std::max(std::min(y0, y1), iy);
            const float cy1 = std::min(std::max(y0, y1), iy + ih);
            if (cy1 > cy0)
                pushQuad(ix, cy0, iw, cy1 - cy0, 0, 0, 1, 1, b.color, 0.0f);
        }
    }

    // 4. Subtle gridlines at nice ticks.
    for (double yv : y0Ticks) {
        const float py = std::round(mapY(yv, 0));
        if (py <= iy + 1.0f || py >= iy + ih - 1.0f) continue;
        const glm::vec4 gc = (std::abs(yv) < y0Step * 1e-4) ? pc.gridMajorColor : pc.gridColor;
        pushQuad(ix, py, iw, 1.0f, 0, 0, 1, 1, gc, 0.0f);
    }
    for (double xv : xTicks) {
        const float px = std::round(mapX(xv));
        if (px <= ix + 1.0f || px >= ix + iw - 1.0f) continue;
        const glm::vec4 gc = (std::abs(xv) < xStep * 1e-4) ? pc.gridMajorColor : pc.gridColor;
        pushQuad(px, iy, 1.0f, ih, 0, 0, 1, 1, gc, 0.0f);
    }

    // 5. Reference lines (drawn under curves, labels drawn on top later).
    for (int i = 0; i < pc.refLineCount; ++i) {
        const UIPlotRefLine& rl = pc.refLines[i];
        const float thick = rl.hovered ? (rl.thickness + 1.0f) : rl.thickness;
        if (!rl.horizontal) {
            const float px = mapX(rl.pos);
            if (px < ix - 4.0f || px > ix + iw + 4.0f) continue;
            pushLineSegment(px, iy, px, iy + ih, thick, rl.color, 0.0f, rl.dashPeriodPx, 0.55f);
        } else {
            const float py = mapY(rl.pos, rl.yAxis);
            if (py < iy - 4.0f || py > iy + ih + 4.0f) continue;
            pushLineSegment(ix, py, ix + iw, py, thick, rl.color, 0.0f, rl.dashPeriodPx, 0.55f);
        }
    }

    // 6. Area fills under curves (back-to-front before strokes).
    const float yBasePx = iy + ih;
    for (int si = 0; si < pc.seriesCount; ++si) {
        const UIPlotSeriesV2& ser = pc.series[si];
        if (!ser.visible || ser.fillAlpha <= 0.001f || !ser.x || !ser.y || ser.count < 2) continue;
        if (ser.style != UIPlotSeriesStyle::Line && ser.style != UIPlotSeriesStyle::Step) continue;
        const float dimScale = ser.dimmed ? 0.25f : 1.0f;
        const glm::vec4 topCol{ ser.color.r, ser.color.g, ser.color.b, ser.fillAlpha * dimScale };
        const glm::vec4 botCol{ ser.color.r, ser.color.g, ser.color.b, 0.0f };
        for (int i = 0; i + 1 < ser.count; ++i) {
            const float y0 = ser.y[i], y1 = ser.y[i + 1];
            if (std::isnan(y0) || std::isnan(y1)) continue;
            const double dx0 = ser.x[i], dx1 = ser.x[i + 1];
            if ((dx0 < xMin && dx1 < xMin) || (dx0 > xMax && dx1 > xMax)) continue;
            const float px0 = mapX(dx0), px1 = mapX(dx1);
            const float py0 = mapY(y0, ser.yAxis);
            const float py1 = (ser.style == UIPlotSeriesStyle::Step) ? py0 : mapY(y1, ser.yAxis);
            pushQuadGradV(px0, py0, px1, py1, yBasePx, topCol, botCol);
        }
    }

    // 7. Histogram bars & AA polylines & scatter points.
    for (int si = 0; si < pc.seriesCount; ++si) {
        const UIPlotSeriesV2& ser = pc.series[si];
        if (!ser.visible || !ser.x || !ser.y || ser.count <= 0) continue;
        const float alphaScale = ser.dimmed ? 0.22f : 1.0f;
        const glm::vec4 col{ ser.color.r, ser.color.g, ser.color.b, ser.color.a * alphaScale };

        if (ser.style == UIPlotSeriesStyle::Bars) {
            double bwData = (double)ser.barWidthData;
            if (bwData <= 0.0 && ser.count >= 2)
                bwData = std::abs(ser.x[1] - ser.x[0]);
            if (bwData <= 0.0) bwData = (xMax - xMin) / std::max(1, ser.count);
            const float bwPx = std::max(2.0f, (float)(bwData / (xMax - xMin)) * iw);
            const float gapPx = (bwPx > 5.0f) ? 2.0f : (bwPx > 3.0f ? 1.0f : 0.0f);
            const float drawW = std::max(1.5f, bwPx - gapPx);
            const float yZero = std::clamp(mapY(0.0, ser.yAxis), iy, iy + ih);
            for (int i = 0; i < ser.count; ++i) {
                if (std::isnan(ser.y[i])) continue;
                const float cx = mapX(ser.x[i]);
                if (cx + bwPx < ix || cx - bwPx > ix + iw) continue;
                const float py = mapY(ser.y[i], ser.yAxis);
                const float top = std::min(py, yZero);
                const float h = std::abs(yZero - py);
                if (h < 0.5f) continue;
                glm::vec4 bcol = (ser.x[i] <= ser.barSplitX) ? col
                                 : glm::vec4(ser.barDimColor.r, ser.barDimColor.g, ser.barDimColor.b, ser.barDimColor.a * alphaScale);
                const float cr = std::min(2.0f, std::min(drawW * 0.35f, h * 0.4f));
                pushQuad(cx - drawW * 0.5f, top, drawW, h, 0, 0, 1, 1, bcol, 0.0f, glm::vec4(cr, cr, 0.0f, 0.0f));
            }
        } else if (ser.style == UIPlotSeriesStyle::Scatter) {
            const float r = std::max(2.0f, ser.thickness * 1.3f);
            for (int i = 0; i < ser.count; ++i) {
                if (std::isnan(ser.y[i])) continue;
                const float px = mapX(ser.x[i]);
                const float py = mapY(ser.y[i], ser.yAxis);
                if (px < ix - r || px > ix + iw + r || py < iy - r || py > iy + ih + r) continue;
                pushCircle(px, py, r, col);
            }
        } else {
            // Line or Step — anti-aliased capsule segments with continuous dash arc length.
            float arcPx = 0.0f;
            for (int i = 0; i + 1 < ser.count; ++i) {
                const float y0 = ser.y[i], y1 = ser.y[i + 1];
                if (std::isnan(y0) || std::isnan(y1)) { arcPx = 0.0f; continue; }
                const double dx0 = ser.x[i], dx1 = ser.x[i + 1];
                if ((dx0 < xMin && dx1 < xMin) || (dx0 > xMax && dx1 > xMax)) continue;
                const float px0 = mapX(dx0), px1 = mapX(dx1);
                const float py0 = mapY(y0, ser.yAxis), py1 = mapY(y1, ser.yAxis);
                if (ser.style == UIPlotSeriesStyle::Step) {
                    pushLineSegment(px0, py0, px1, py0, ser.thickness, col, arcPx, ser.dashPeriodPx, ser.dashDuty);
                    arcPx += std::abs(px1 - px0);
                    pushLineSegment(px1, py0, px1, py1, ser.thickness, col, arcPx, ser.dashPeriodPx, ser.dashDuty);
                    arcPx += std::abs(py1 - py0);
                } else {
                    pushLineSegment(px0, py0, px1, py1, ser.thickness, col, arcPx, ser.dashPeriodPx, ser.dashDuty);
                    arcPx += std::hypot(px1 - px0, py1 - py0);
                }
            }
        }
    }

    // 8. Inline pill tags on reference lines (drawn inside canvas, on top of curves).
    for (int i = 0; i < pc.refLineCount; ++i) {
        const UIPlotRefLine& rl = pc.refLines[i];
        if (!rl.label || !*rl.label) continue;
        const int len = (int)std::strlen(rl.label);
        const float lfs = fsPx * 0.92f;
        const float tw = textAdvance(rl.label, len, lfs, true);
        const float pw = tw + 8.0f;
        const float ph = lfs + 5.0f;
        if (!rl.horizontal) {
            const float px = mapX(rl.pos);
            if (px < ix - 2.0f || px > ix + iw + 2.0f) continue;
            const float pillX = std::clamp(px - pw * 0.5f, ix + 3.0f, ix + iw - pw - 3.0f);
            // Keep top-right ref pills clear of the translucent corner control bar.
            const bool nearCornerBar = (pillX + pw > ix + iw - 175.0f) && (ih > (ph * 2.0f + 38.0f));
            const float pillY = nearCornerBar
                ? (iy + ih - ph - 4.0f - (float)(i % 2) * (ph + 2.0f))
                : (iy + 4.0f + (float)(i % 2) * (ph + 2.0f));
            pushQuad(pillX, pillY, pw, ph, 0, 0, 1, 1,
                     glm::vec4(pc.cardBgColor.r, pc.cardBgColor.g, pc.cardBgColor.b, 0.88f), 0.0f, glm::vec4(3.0f));
            pushQuad(pillX, pillY, pw, ph, 1.0f, 1.0f, 1.0f, 1.0f,
                     glm::vec4(rl.color.r, rl.color.g, rl.color.b, rl.hovered ? 0.95f : 0.60f), 3.0f, glm::vec4(3.0f));
            pushText(pillX + 4.0f, pillY + 2.0f, rl.label, len, lfs, rl.color, true);
        } else {
            const float py = mapY(rl.pos, rl.yAxis);
            if (py < iy || py > iy + ih) continue;
            const float pillX = ix + iw - pw - 4.0f;
            const float pillY = std::clamp(py - ph * 0.5f, iy + 3.0f, iy + ih - ph - 3.0f);
            pushQuad(pillX, pillY, pw, ph, 0, 0, 1, 1,
                     glm::vec4(pc.cardBgColor.r, pc.cardBgColor.g, pc.cardBgColor.b, 0.86f), 0.0f, glm::vec4(3.0f));
            pushText(pillX + 4.0f, pillY + 2.0f, rl.label, len, lfs, rl.color, true);
        }
    }

    // 9. Hover crosshair hairline + AA curve highlight circles.
    if (pc.hasHover) {
        const float hx = mapX(pc.hoverX);
        if (hx >= ix && hx <= ix + iw) {
            pushLineSegment(hx, iy, hx, iy + ih, 1.0f, pc.crosshairColor, 0.0f, 4.0f, 0.55f);
            for (int si = 0; si < pc.seriesCount; ++si) {
                const UIPlotSeriesV2& ser = pc.series[si];
                if (!ser.visible || !ser.inReadout) continue;
                float vy = 0.0f;
                if (!evalSeriesAtX(ser, pc.hoverX, vy)) continue;
                const float hy = mapY(vy, ser.yAxis);
                if (hy < iy - 6.0f || hy > iy + ih + 6.0f) continue;
                pushCircle(hx, hy, 4.8f, pc.bgColor);
                pushCircle(hx, hy, 3.2f, ser.color);
            }
        }
    }

    // 10. Box-zoom selection marquee.
    if (pc.hasBoxZoom) {
        const float rx0 = ix + std::min(pc.boxX0, pc.boxX1);
        const float ry0 = iy + std::min(pc.boxY0, pc.boxY1);
        const float rw  = std::abs(pc.boxX1 - pc.boxX0);
        const float rh  = std::abs(pc.boxY1 - pc.boxY0);
        if (rw > 2.0f && rh > 2.0f) {
            pushQuad(rx0, ry0, rw, rh, 0, 0, 1, 1, glm::vec4(0.45f, 0.72f, 1.0f, 0.14f), 0.0f, glm::vec4(2.0f));
            pushQuad(rx0, ry0, rw, rh, 1.0f, 1.0f, 1.0f, 1.0f, glm::vec4(0.55f, 0.80f, 1.0f, 0.65f), 3.0f, glm::vec4(2.0f));
        }
    }

    // 11. Empty-state message.
    if (pc.emptyMessage && *pc.emptyMessage && pc.seriesCount == 0) {
        const int len = (int)std::strlen(pc.emptyMessage);
        const float tw = textAdvance(pc.emptyMessage, len, fsPx * 1.05f);
        pushText(ix + std::max(4.0f, (iw - tw) * 0.5f), iy + (ih - fsPx) * 0.5f,
                 pc.emptyMessage, len, fsPx * 1.05f, pc.cardDimColor, false);
    }

    // 12. Restore parent scissor before drawing margin tick labels, titles, and hover readout card.
    flushBatch(cmd);
    if (!scissorStack.empty()) scissorStack.pop_back();
    const VkRect2D restore = scissorStack.empty() ? fullScissor : scissorStack.back();
    vkCmdSetScissor(cmd, 0, 1, &restore);

    // 13. Left Y-axis ticks & labels (right-aligned in left margin).
    char tbuf[48];
    const float halfTextH = fsPx * 0.58f;
    for (double yv : y0Ticks) {
        const float py = mapY(yv, 0);
        if (py < iy - 1.0f || py > iy + ih + 1.0f) continue;
        pushQuad(ix - 3.0f, std::round(py), 3.0f, 1.0f, 0, 0, 1, 1, pc.axisColor, 0.0f);
        fmtPlotTick(yv, y0Step, pc.yLeft.fmt, tbuf, sizeof(tbuf));
        const int len = (int)std::strlen(tbuf);
        const float tw = textAdvance(tbuf, len, fsPx, true);
        const float ty = std::clamp(py - halfTextH, by, by + bh - fsPx - 1.0f);
        pushText(ix - 6.0f - tw, ty, tbuf, len, fsPx, pc.yLeft.tickColor, true);
    }

    // 14. Optional Right Y-axis ticks & labels (left-aligned in right margin).
    if (pc.yRight.enabled) {
        for (double yv : y1Ticks) {
            const float py = mapY(yv, 1);
            if (py < iy - 1.0f || py > iy + ih + 1.0f) continue;
            pushQuad(ix + iw, std::round(py), 3.0f, 1.0f, 0, 0, 1, 1, pc.axisColor, 0.0f);
            fmtPlotTick(yv, y1Step, pc.yRight.fmt, tbuf, sizeof(tbuf));
            const int len = (int)std::strlen(tbuf);
            const float ty = std::clamp(py - halfTextH, by, by + bh - fsPx - 1.0f);
            pushText(ix + iw + 6.0f, ty, tbuf, len, fsPx, pc.yRight.tickColor, true);
        }
    }

    // 15. Bottom X-axis ticks & labels (centered on tick, clamped to stay within [bx, bx+bw]).
    float lastXLabelRight = -1e9f;
    for (double xv : xTicks) {
        const float px = mapX(xv);
        if (px < ix - 1.0f || px > ix + iw + 1.0f) continue;
        pushQuad(std::round(px), iy + ih, 1.0f, 3.0f, 0, 0, 1, 1, pc.axisColor, 0.0f);
        fmtPlotTick(xv, xStep, pc.xAxis.fmt, tbuf, sizeof(tbuf));
        const int len = (int)std::strlen(tbuf);
        const float tw = textAdvance(tbuf, len, fsPx, true);
        const float lx = std::clamp(px - tw * 0.5f, bx + 2.0f, bx + bw - tw - 2.0f);
        if (lx < lastXLabelRight + 8.0f) continue; // skip colliding label
        pushText(lx, iy + ih + 5.0f, tbuf, len, fsPx, pc.xAxis.tickColor, true);
        lastXLabelRight = lx + tw;
    }

    // 16. Quiet axis titles (top of left/right margins if set).
    if (pc.yLeft.title && *pc.yLeft.title && pc.padT >= fsPx + 2.0f) {
        const int len = (int)std::strlen(pc.yLeft.title);
        const float tw = textAdvance(pc.yLeft.title, len, fsPx * 0.95f);
        pushText(std::max(bx + 2.0f, ix - 6.0f - tw), by, pc.yLeft.title, len, fsPx * 0.95f, pc.yLeft.titleColor, false);
    }
    if (pc.yRight.enabled && pc.yRight.title && *pc.yRight.title && pc.padT >= fsPx + 2.0f) {
        const int len = (int)std::strlen(pc.yRight.title);
        pushText(ix + iw + 6.0f, by, pc.yRight.title, len, fsPx * 0.95f, pc.yRight.titleColor, false);
    }

    // 17. Zero-lag floating hover readout card (flips left/right of crosshair, stays inside canvas).
    if (pc.hasHover && pc.readoutCount > 0 && iw > 80.0f && ih > 50.0f) {
        const float cfs = fsPx;
        const float rowH = cfs * 1.42f;
        float maxLblW = 0.0f, maxValW = 0.0f;
        float hdrW = 0.0f;
        if (pc.hoverHeader && *pc.hoverHeader)
            hdrW = textAdvance(pc.hoverHeader, (int)std::strlen(pc.hoverHeader), cfs, true);
        for (int i = 0; i < pc.readoutCount; ++i) {
            const UIPlotReadoutItem& ri = pc.readoutItems[i];
            if (ri.label && *ri.label)
                maxLblW = std::max(maxLblW, textAdvance(ri.label, (int)std::strlen(ri.label), cfs, false));
            if (ri.value && *ri.value)
                maxValW = std::max(maxValW, textAdvance(ri.value, (int)std::strlen(ri.value), cfs, true));
        }
        const float padX = 8.0f, padY = 6.0f;
        const float swatchW = 10.0f;
        const float contentW = std::max(hdrW, swatchW + maxLblW + 12.0f + maxValW);
        const float cardW = std::min(iw - 12.0f, contentW + padX * 2.0f);
        const bool hasHdr = (pc.hoverHeader && *pc.hoverHeader);
        const float cardH = padY * 2.0f + (hasHdr ? (rowH + 3.0f) : 0.0f) + (float)pc.readoutCount * rowH;

        const float hx = mapX(pc.hoverX);
        const bool placeLeft = (hx + 12.0f + cardW > ix + iw - 4.0f);
        float cardX = placeLeft ? (hx - 12.0f - cardW) : (hx + 12.0f);
        cardX = std::clamp(cardX, ix + 6.0f, ix + iw - cardW - 6.0f);
        float cardY = iy + std::clamp(pc.hoverScreenY * ih - cardH * 0.5f, 6.0f, std::max(6.0f, ih - cardH - 6.0f));
        // Avoid overlapping top-right corner overlay when hovering near top-right.
        if (cardX + cardW > ix + iw - 120.0f && cardY < iy + 30.0f && ih > cardH + 36.0f)
            cardY = iy + 32.0f;

        pushQuad(cardX, cardY, cardW, cardH, 0, 0, 1, 1, pc.cardBgColor, 0.0f, glm::vec4(5.0f));
        pushQuad(cardX, cardY, cardW, cardH, 1.0f, 1.0f, 1.0f, 1.0f, pc.cardBorderColor, 3.0f, glm::vec4(5.0f));

        float cy = cardY + padY;
        if (hasHdr) {
            pushText(cardX + padX, cy, pc.hoverHeader, (int)std::strlen(pc.hoverHeader), cfs, pc.cardTextColor, true);
            cy += rowH;
            pushQuad(cardX + padX, cy, cardW - padX * 2.0f, 1.0f, 0, 0, 1, 1, pc.gridMajorColor, 0.0f);
            cy += 3.0f;
        }
        for (int i = 0; i < pc.readoutCount; ++i) {
            const UIPlotReadoutItem& ri = pc.readoutItems[i];
            if (ri.hasSwatch)
                pushCircle(cardX + padX + 3.0f, cy + cfs * 0.55f, 2.8f, ri.color);
            if (ri.label && *ri.label)
                pushText(cardX + padX + (ri.hasSwatch ? swatchW : 0.0f), cy, ri.label, (int)std::strlen(ri.label),
                         cfs, pc.cardDimColor, false);
            if (ri.value && *ri.value) {
                const int vlen = (int)std::strlen(ri.value);
                const float vw = textAdvance(ri.value, vlen, cfs, true);
                pushText(cardX + cardW - padX - vw, cy, ri.value, vlen, cfs, pc.cardTextColor, true);
            }
            cy += rowH;
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// pushQuad — add two triangles for a rectangle
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::pushQuad(float x, float y, float w, float h,
                           float u0, float v0, float u1, float v1,
                           glm::vec4 color, float mode,
                           glm::vec4 cornerRadius) {
    if (batchVertOffset + vertices.size() + 4 > MAX_VERTS)   return;
    if (batchIdxOffset  + indices.size()  + 6 > MAX_INDICES) return;

    uint32_t base = (uint32_t)vertices.size();

    // Night-vision theme: every colour (text, panels, icon and image tints) becomes red at its
    // brightest channel, so nothing the UI draws carries green or blue (UIPalette.h).
    if (s_nightFilter)
        color = glm::vec4(std::max(color.r, std::max(color.g, color.b)), 0.0f, 0.0f, color.a);

    glm::vec2 halfSize = { w * 0.5f, h * 0.5f };
    glm::vec2 center   = { x + halfSize.x, y + halfSize.y };
    glm::vec2 tl = glm::vec2(x,     y    ) - center;
    glm::vec2 tr = glm::vec2(x + w, y    ) - center;
    glm::vec2 br = glm::vec2(x + w, y + h) - center;
    glm::vec2 bl = glm::vec2(x,     y + h) - center;
    // The fragment shader's distances are screen pixels, whatever a layout unit is (phone mode).
    const float ls = layoutScale();
    tl *= ls; tr *= ls; br *= ls; bl *= ls;
    halfSize *= ls;
    cornerRadius *= ls;

    vertices.push_back({ {x,     y    }, {u0, v0}, color, mode, tl, halfSize, cornerRadius });
    vertices.push_back({ {x + w, y    }, {u1, v0}, color, mode, tr, halfSize, cornerRadius });
    vertices.push_back({ {x + w, y + h}, {u1, v1}, color, mode, br, halfSize, cornerRadius });
    vertices.push_back({ {x,     y + h}, {u0, v1}, color, mode, bl, halfSize, cornerRadius });

    indices.push_back(base + 0);
    indices.push_back(base + 1);
    indices.push_back(base + 2);
    indices.push_back(base + 0);
    indices.push_back(base + 2);
    indices.push_back(base + 3);
}

// ─────────────────────────────────────────────────────────────────────────────
// pushText — lay out a string using baked stbtt_bakedchar data
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::pushText(float x, float y, const char* text, int len,
                           float fontSize, glm::vec4 color, bool tabular) {
    stbtt_fontinfo* fi = reinterpret_cast<stbtt_fontinfo*>(font.fontInfo);

    // renderScale converts baked-pixel coordinates to requested-fontSize pixels.
    // bakedchar fields (xoff, yoff, x0..x1, xadvance) are in baked-size pixels,
    // NOT font design units — so use a simple ratio, not stbtt_ScaleForPixelHeight.
    float renderScale = fontSize / font.bakedSize;

    // Baseline offset uses design-unit metrics (ascent is in font units, scale converts to pixels)
    int ascent, descent, lineGap;
    stbtt_GetFontVMetrics(fi, &ascent, &descent, &lineGap);
    float fontScale = stbtt_ScaleForPixelHeight(fi, fontSize);

    float penX     = x;
    float baselineY = y + (float)ascent * fontScale;

    stbtt_bakedchar* bc = reinterpret_cast<stbtt_bakedchar*>(font.charData.data());
    float atlasW = (float)font.atlasW;
    float atlasH = (float)font.atlasH;
    const float tabAdv = font.tabularDigitAdv;

    for (int i = 0; i < len; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c < 32 || c > 126) continue;

        const stbtt_bakedchar& ch = bc[c - 32];
        const FontAtlas::SdfGlyph& g = font.sdf[c - 32];
        const bool isTab = tabular && ((c >= '0' && c <= '9') || c == '+' || c == '-');
        const float adv = isTab ? tabAdv : ch.xadvance;
        const float tabOffset = isTab ? (0.5f * (adv - ch.xadvance) * renderScale) : 0.0f;
        if (g.x1 > g.x0)
        {
            // The SDF glyph's box (padding included) at its own offset from the pen: the same origin the
            // bitmap glyph had (both from stbtt's glyph box at bakedSize), so the ink lands where it did.
            const float gx = penX + tabOffset + g.xoff * renderScale;
            const float gy = baselineY + g.yoff * renderScale;
            const float gw = (float)(g.x1 - g.x0) * renderScale;
            const float gh = (float)(g.y1 - g.y0) * renderScale;
            pushQuad(gx, gy, gw, gh, (float)g.x0 / atlasW, (float)g.y0 / atlasH, (float)g.x1 / atlasW,
                     (float)g.y1 / atlasH, color, 1.0f);
        }

        penX += adv * renderScale;
    }
}

float UIRenderer::textAdvance(const char* text, int len, float fontSize, bool tabular) const {
    if (!text || len <= 0 || font.charData.empty()) return 0.0f;
    const stbtt_bakedchar* bc = reinterpret_cast<const stbtt_bakedchar*>(font.charData.data());
    const float renderScale = fontSize / font.bakedSize;
    const float tabAdv = font.tabularDigitAdv;
    float w = 0.0f;
    for (int i = 0; i < len; ++i) {
        const unsigned char c = (unsigned char)text[i];
        if (c < 32 || c > 126) continue;
        const bool isTab = tabular && ((c >= '0' && c <= '9') || c == '+' || c == '-');
        w += (isTab ? tabAdv : bc[c - 32].xadvance) * renderScale;
    }
    return w;
}

// ─────────────────────────────────────────────────────────────────────────────
// flushBatch — upload geometry and issue the indexed draw call
// ─────────────────────────────────────────────────────────────────────────────
// ─────────────────────────────────────────────────────────────────────────────
// External images (UIImage): each gets its own descriptor set — binding 0 the font atlas (unused
// by mode 2, but the layout requires it), binding 1 the image — drawn as a mode-2 (icon) quad.
// ─────────────────────────────────────────────────────────────────────────────
uint32_t UIRenderer::registerImage(VkDevice device, VkImageView view, VkSampler sampler) {
    if (extCount >= kMaxExternalImages) return 0;
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool     = descPool;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts        = &descLayout;
    if (vkAllocateDescriptorSets(device, &ai, &extSets[extCount]) != VK_SUCCESS) return 0;
    const uint32_t id = (uint32_t)(++extCount);
    updateImage(device, id, view, sampler);
    return id;
}

void UIRenderer::updateImage(VkDevice device, uint32_t id, VkImageView view, VkSampler sampler) {
    if (id == 0 || (int)id > extCount) return;
    VkDescriptorImageInfo fontInfo{ font.sampler, font.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkDescriptorImageInfo imgInfo{ sampler, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL };
    VkWriteDescriptorSet writes[2] = {};
    for (int i = 0; i < 2; ++i) {
        writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet          = extSets[id - 1];
        writes[i].dstBinding      = (uint32_t)i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo      = i == 0 ? &fontInfo : &imgInfo;
    }
    frameSafeUpdateDescriptorSets(device, 2, writes, 0, nullptr);
}

// Room for `verts` vertices and three indices each, one pair per frame slot (frames in flight): the frame records into
// the slot's while the GPU may still draw the previous frame from the other. A phone starts small and doubles when a
// frame asks for more (flushBatch): what is recorded already keeps the old pair until its frame is through.
void UIRenderer::makeBuffers(VulkanContext& ctx, uint32_t verts) {
    if (vertBuf != VK_NULL_HANDLE) {
        ctx.slottedDestroy(&idxBuf);
        ctx.slottedDestroy(&vertBuf);
    }
    vertCap_ = verts;
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    ctx.slotted(&vertBuf, &vertMem, &vertMapped, sizeof(UIVertex) * (VkDeviceSize)verts, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                host, "uiVertices");
    ctx.slotted(&idxBuf, &idxMem, &idxMapped, sizeof(uint32_t) * (VkDeviceSize)verts * 3, VK_BUFFER_USAGE_INDEX_BUFFER_BIT,
                host, "uiIndices");
}

#ifdef __EMSCRIPTEN__
extern "C" void vkwHostUsed(VkBuffer b, uint64_t bytes); // web/vkwgpu/resources.cpp
#endif
void UIRenderer::flushBatch(VkCommandBuffer cmd, VkDescriptorSet set) {
    if (vertices.empty()) return;
    if (set == VK_NULL_HANDLE) set = descSet;
    const uint32_t needV = std::max(batchVertOffset + (uint32_t)vertices.size(),
                                    (batchIdxOffset + (uint32_t)indices.size() + 2) / 3);
    if (needV > vertCap_ && VulkanContext::sFrameCtx) {
        uint32_t cap = vertCap_;
        while (cap < needV) cap *= 2;
        makeBuffers(*VulkanContext::sFrameCtx, std::min(cap, MAX_VERTS));
    }

    // Write this batch into its reserved slice of the persistent buffers.
    memcpy((char*)vertMapped + batchVertOffset * sizeof(UIVertex),
           vertices.data(), vertices.size() * sizeof(UIVertex));
    memcpy((char*)idxMapped  + batchIdxOffset  * sizeof(uint32_t),
           indices.data(),  indices.size()  * sizeof(uint32_t));

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                             pipeLayout, 0, 1, &set, 0, nullptr);

    UIPushConstants pc{ { frameW, frameH } };
    vkCmdPushConstants(cmd, pipeLayout, VK_SHADER_STAGE_VERTEX_BIT,
                        0, sizeof(pc), &pc);

    // Bind vertex and index buffers starting at this batch's offset so each
    // recorded draw command references its own non-overwritten region.
    VkDeviceSize vertByteOffset = batchVertOffset * sizeof(UIVertex);
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertBuf, &vertByteOffset);
    vkCmdBindIndexBuffer(cmd, idxBuf, batchIdxOffset * sizeof(uint32_t), VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(cmd, (uint32_t)indices.size(), 1, 0, 0, 0);

    batchVertOffset += (uint32_t)vertices.size();
    batchIdxOffset  += (uint32_t)indices.size();
#ifdef __EMSCRIPTEN__
    vkwHostUsed(vertBuf, batchVertOffset * sizeof(UIVertex)); // (all 5 MB of the two were compared every frame)
    vkwHostUsed(idxBuf, batchIdxOffset * sizeof(uint32_t));
#endif
    vertices.clear();
    indices.clear();
}

// ─────────────────────────────────────────────────────────────────────────────
// record — finalise Clay layout, emit draw commands
// ─────────────────────────────────────────────────────────────────────────────
void UIRenderer::record(VkCommandBuffer cmd, VulkanContext& ctx) {
    // Reset per-frame batch write offsets so each flush appends rather than overwrites.
    batchVertOffset = 0;
    batchIdxOffset  = 0;

    // Set initial full-viewport dynamic scissor so subsequent draws are unclipped
    VkRect2D fullScissor{ {0, 0}, ctx.swapExtent };
    vkCmdSetScissor(cmd, 0, 1, &fullScissor);
    std::vector<VkRect2D> scissorStack;

    Clay_RenderCommandArray cmds = Clay_EndLayout(frameInput.dt);

    if (layoutDumpPending_) {
        layoutDump_.clear();
        dumpTargets_.clear();
        for (uint32_t id : targets_) {
            Clay_Context* cx = Clay_GetCurrentContext();
            const Clay_LayoutElementHashMapItem* m = Clay__GetHashMapItem(id);
            if (m == &Clay_LayoutElementHashMapItem_DEFAULT) continue;
            DumpTarget t;
            t.id.assign(m->elementId.stringId.chars ? m->elementId.stringId.chars : "", (size_t)std::max(0, m->elementId.stringId.length));
            t.index = m->elementId.offset;
            float x0 = m->boundingBox.x, y0 = m->boundingBox.y, x1 = x0 + m->boundingBox.width, y1 = y0 + m->boundingBox.height;
            t.fullW = x1 - x0; t.fullH = y1 - y0;
            for (int up = 0; up < 8; ++up) {
                const int32_t clipId = Clay__int32_tArray_GetValue(&cx->layoutElementClipElementIds, (int32_t)(m->layoutElement - cx->layoutElements.internalArray));
                if (clipId == 0) break;
                m = Clay__GetHashMapItem((uint32_t)clipId);
                if (m == &Clay_LayoutElementHashMapItem_DEFAULT) break;
                x0 = std::max(x0, m->boundingBox.x); y0 = std::max(y0, m->boundingBox.y);
                x1 = std::min(x1, m->boundingBox.x + m->boundingBox.width); y1 = std::min(y1, m->boundingBox.y + m->boundingBox.height);
            }
            t.x = x0; t.y = y0; t.w = std::max(0.0f, x1 - x0); t.h = std::max(0.0f, y1 - y0);
            dumpTargets_.push_back(std::move(t));
        }
        const float fullW = (float)ctx.swapExtent.width / layoutScale(), fullH = (float)ctx.swapExtent.height / layoutScale();
        float clip[4] = {0.0f, 0.0f, fullW, fullH};
        std::vector<std::array<float, 4>> clipStack;
        for (int32_t i = 0; i < cmds.length; ++i) {
            Clay_RenderCommand* rc = Clay_RenderCommandArray_Get(&cmds, i);
            const Clay_BoundingBox& bb = rc->boundingBox;
            LayoutItem it{};
            it.x = bb.x; it.y = bb.y; it.w = bb.width; it.h = bb.height;
            switch (rc->commandType) {
            case CLAY_RENDER_COMMAND_TYPE_RECTANGLE:     it.kind = "rect"; break;
            case CLAY_RENDER_COMMAND_TYPE_TEXT:          it.kind = "text"; break;
            case CLAY_RENDER_COMMAND_TYPE_BORDER:        it.kind = "border"; break;
            case CLAY_RENDER_COMMAND_TYPE_IMAGE:         it.kind = "image"; break;
            case CLAY_RENDER_COMMAND_TYPE_CUSTOM:        it.kind = "custom"; break;
            case CLAY_RENDER_COMMAND_TYPE_SCISSOR_START: it.kind = "scissor_start"; break;
            case CLAY_RENDER_COMMAND_TYPE_SCISSOR_END:   it.kind = "scissor_end"; break;
            default:                                     it.kind = "other"; break;
            }
            if (rc->commandType == CLAY_RENDER_COMMAND_TYPE_SCISSOR_END) {
                if (!clipStack.empty()) clipStack.pop_back();
                if (clipStack.empty()) {
                    clip[0] = 0.0f; clip[1] = 0.0f;
                    clip[2] = fullW; clip[3] = fullH;
                } else {
                    for (int k = 0; k < 4; ++k) clip[k] = clipStack.back()[k];
                }
            }
            for (int k = 0; k < 4; ++k) it.clip[k] = clip[k];
            if (rc->commandType == CLAY_RENDER_COMMAND_TYPE_SCISSOR_START) {
                // Nested clips intersect (as the renderer's scissor stack does).
                const float x0 = std::max(clip[0], bb.x), y0 = std::max(clip[1], bb.y);
                const float x1 = std::min(clip[0] + clip[2], bb.x + bb.width), y1 = std::min(clip[1] + clip[3], bb.y + bb.height);
                clip[0] = x0; clip[1] = y0; clip[2] = std::max(0.0f, x1 - x0); clip[3] = std::max(0.0f, y1 - y0);
                clipStack.push_back({clip[0], clip[1], clip[2], clip[3]});
            }
            if (Clay_LayoutElementHashMapItem* item = Clay__GetHashMapItem(rc->id))
                if (item->elementId.stringId.length > 0)
                {
                    it.id.assign(item->elementId.stringId.chars, (size_t)item->elementId.stringId.length);
                    it.idIndex = item->elementId.offset;
                }
            if (rc->commandType == CLAY_RENDER_COMMAND_TYPE_TEXT) {
                const Clay_TextRenderData& td = rc->renderData.text;
                it.text.assign(td.stringContents.chars, (size_t)td.stringContents.length);
                it.fontSize = td.fontSize;
            }
            layoutDump_.push_back(std::move(it));
        }
        // Layout-only elements (no background, so no render command) that a layout check still needs: kind "box".
        // CineCaption = the intro's caption band (SatelliteSimUI.cpp buildIntroOverlay; tools/harness/ui_lowres.py).
        for (const char* name : {"CineCaption"}) {
            const Clay_String s{false, (int32_t)strlen(name), name};
            const Clay_LayoutElementHashMapItem* m = Clay__GetHashMapItem(Clay_GetElementId(s).id);
            // Built this frame only (Clay keeps an element's entry for a while after it stops being declared).
            if (m == &Clay_LayoutElementHashMapItem_DEFAULT || m->generation <= Clay_GetCurrentContext()->generation ||
                m->boundingBox.width <= 0.0f)
                continue;
            const Clay_BoundingBox& b = m->boundingBox;
            LayoutItem it{};
            it.kind = "box";
            it.x = b.x; it.y = b.y; it.w = b.width; it.h = b.height;
            it.clip[0] = 0.0f; it.clip[1] = 0.0f;
            it.clip[2] = fullW; it.clip[3] = fullH;
            it.id = name;
            layoutDump_.push_back(std::move(it));
        }
        layoutDumpPending_ = false;
        layoutDumpReady_ = true;
    }

    for (int32_t i = 0; i < cmds.length; ++i) {
        Clay_RenderCommand* rc = Clay_RenderCommandArray_Get(&cmds, i);
        Clay_BoundingBox    bb = rc->boundingBox;

        switch (rc->commandType) {

        case CLAY_RENDER_COMMAND_TYPE_RECTANGLE: {
            Clay_RectangleRenderData& rd = rc->renderData.rectangle;
            glm::vec4 col{
                rd.backgroundColor.r / 255.0f,
                rd.backgroundColor.g / 255.0f,
                rd.backgroundColor.b / 255.0f,
                rd.backgroundColor.a / 255.0f
            };
            glm::vec4 radius{
                rd.cornerRadius.topLeft, rd.cornerRadius.topRight,
                rd.cornerRadius.bottomLeft, rd.cornerRadius.bottomRight
            };
            pushQuad(bb.x, bb.y, bb.width, bb.height,
                     0.0f, 0.0f, 1.0f, 1.0f, col, 0.0f, radius);
            break;
        }

        case CLAY_RENDER_COMMAND_TYPE_TEXT: {
            Clay_TextRenderData& td = rc->renderData.text;
            glm::vec4 col{
                td.textColor.r / 255.0f,
                td.textColor.g / 255.0f,
                td.textColor.b / 255.0f,
                td.textColor.a / 255.0f
            };
            pushText(bb.x, bb.y,
                     td.stringContents.chars, td.stringContents.length,
                     (float)td.fontSize, col, td.fontId == 1);
            break;
        }

        case CLAY_RENDER_COMMAND_TYPE_BORDER: {
            Clay_BorderRenderData& bd = rc->renderData.border;
            glm::vec4 col{
                bd.color.r / 255.0f,
                bd.color.g / 255.0f,
                bd.color.b / 255.0f,
                bd.color.a / 255.0f
            };
            glm::vec4 radius{
                bd.cornerRadius.topLeft, bd.cornerRadius.topRight,
                bd.cornerRadius.bottomLeft, bd.cornerRadius.bottomRight
            };
            if (radius.x > 0.0f || radius.y > 0.0f || radius.z > 0.0f || radius.w > 0.0f) {
                // Rounded element: draw one full-bbox quad in "border ring" mode (3) instead
                // of 4 straight strips — a straight-strip border on a rounded rect leaves the
                // corners looking square even though the fill rounds correctly underneath.
                // The ring's stroke width is carried through the (otherwise-unused-for-mode-3)
                // UV channel rather than growing UIVertex further; assumes a uniform width
                // across all 4 edges (true for every border this codebase currently declares
                // via CLAY_BORDER_ALL()).
                float bw = std::max(std::max((float)bd.width.top, (float)bd.width.bottom),
                                     std::max((float)bd.width.left, (float)bd.width.right));
                if (bw > 0.0f)
                    {
                    const float bs = bw * layoutScale();
                    pushQuad(bb.x, bb.y, bb.width, bb.height, bs, bs, bs, bs, col, 3.0f, radius);
                }
            } else {
                float bw;
                // Top edge
                bw = (float)bd.width.top;
                if (bw > 0.0f)
                    pushQuad(bb.x, bb.y, bb.width, bw,
                             0, 0, 1, 1, col, 0.0f);
                // Bottom edge
                bw = (float)bd.width.bottom;
                if (bw > 0.0f)
                    pushQuad(bb.x, bb.y + bb.height - bw, bb.width, bw,
                             0, 0, 1, 1, col, 0.0f);
                // Left edge
                bw = (float)bd.width.left;
                if (bw > 0.0f)
                    pushQuad(bb.x, bb.y, bw, bb.height,
                             0, 0, 1, 1, col, 0.0f);
                // Right edge
                bw = (float)bd.width.right;
                if (bw > 0.0f)
                    pushQuad(bb.x + bb.width - bw, bb.y, bw, bb.height,
                             0, 0, 1, 1, col, 0.0f);
            }
            break;
        }

        // Clips nest (2026-10-03): a clip inside a clipped scroll view is intersected with it, and its end restores
        // the parent's scissor. The end used to reset to the full screen, so everything drawn after a nested clip
        // (a text box, a key row) escaped its window's scroll view.
        case CLAY_RENDER_COMMAND_TYPE_SCISSOR_START: {
            flushBatch(cmd);
            const VkRect2D parent = scissorStack.empty() ? fullScissor : scissorStack.back();
            const float ls = layoutScale();
            bb = {bb.x * ls, bb.y * ls, bb.width * ls, bb.height * ls};
            const int32_t x0 = std::max(parent.offset.x, std::max(0, (int32_t)bb.x));
            const int32_t y0 = std::max(parent.offset.y, std::max(0, (int32_t)bb.y));
            const int32_t x1 = std::min(parent.offset.x + (int32_t)parent.extent.width, (int32_t)(bb.x + bb.width));
            const int32_t y1 = std::min(parent.offset.y + (int32_t)parent.extent.height, (int32_t)(bb.y + bb.height));
            VkRect2D scissor{};
            scissor.offset = {x0, y0};
            scissor.extent = {(uint32_t)std::max(0, x1 - x0), (uint32_t)std::max(0, y1 - y0)};
            scissorStack.push_back(scissor);
            vkCmdSetScissor(cmd, 0, 1, &scissor);
            break;
        }

        case CLAY_RENDER_COMMAND_TYPE_SCISSOR_END: {
            flushBatch(cmd);
            if (!scissorStack.empty())
                scissorStack.pop_back();
            const VkRect2D back = scissorStack.empty() ? fullScissor : scissorStack.back();
            vkCmdSetScissor(cmd, 0, 1, &back);
            break;
        }

        case CLAY_RENDER_COMMAND_TYPE_IMAGE: {
            // imageData encodes the icon index as (idx+1) so that index 0 is non-null.
            int iconIdx = (int)(intptr_t)rc->renderData.image.imageData - 1;
            if (iconIdx >= 0 && iconIdx < (int)iconEntries.size()) {
                const IconEntry& ie = iconEntries[iconIdx];
                pushQuad(bb.x, bb.y, bb.width, bb.height,
                         ie.u0, ie.v0, ie.u1, ie.v1,
                         {1.0f, 1.0f, 1.0f, 1.0f}, 2.0f);
            }
            break;
        }

        case CLAY_RENDER_COMMAND_TYPE_CUSTOM: {
            const void* data = rc->renderData.custom.customData;
            const uint32_t magic = data ? *static_cast<const uint32_t*>(data) : 0u;
            if (magic == UIPlotCanvas::kMagic) {
                pushPlotCanvas(cmd, scissorStack, fullScissor, bb.x, bb.y, bb.width, bb.height,
                               *static_cast<const UIPlotCanvas*>(data));
            } else if (magic == UIPlot::kMagic) {
                pushPlot(bb.x, bb.y, bb.width, bb.height, *static_cast<const UIPlot*>(data));
            } else if (magic == UILines::kMagic) {
                const UILines* ln = static_cast<const UILines*>(data);
                for (int q = 0; q < ln->count; ++q) {
                    const UILineSeg& sg = ln->segs[q];
                    pushLineSegment(bb.x + sg.x0, bb.y + sg.y0, bb.x + sg.x1, bb.y + sg.y1, ln->thickness, ln->color);
                }
            } else if (magic == UITextBlock::kMagic) {
                const UITextBlock* tb = static_cast<const UITextBlock*>(data);
                for (int q = 0; q < tb->quadCount; ++q) {
                    const UITextQuad& tq = tb->quads[q];
                    pushQuad(bb.x + tq.x, bb.y + tq.y, tq.w, tq.h, 0.0f, 0.0f, 1.0f, 1.0f, tq.color, 0.0f);
                }
                for (int t = 0; t < tb->runCount; ++t) {
                    const UITextRun& tr = tb->runs[t];
                    pushText(bb.x + tr.x, bb.y + tr.y, tr.text, tr.len, tb->fontSize, tb->color);
                }
            } else if (magic == UIImage::kMagic) {
                const UIImage* img = static_cast<const UIImage*>(data);
                if (img->imageId > 0 && (int)img->imageId <= extCount) {
                    flushBatch(cmd); // everything before it, with the atlas set
                    // The sub-rect (u0..v1) lets two differently-shaped elements show the same
                    // render without stretching — see UIImage's comment.
                    pushQuad(bb.x, bb.y, bb.width, bb.height, img->u0, img->v0, img->u1, img->v1,
                             glm::vec4(1.0f), 2.0f);
                    flushBatch(cmd, extSets[img->imageId - 1]);
                }
            }
            break;
        }

        default:
            // NONE — nothing to draw
            break;
        }
    }

    // Flush any remaining geometry
    flushBatch(cmd);

    applyCursor();
}
