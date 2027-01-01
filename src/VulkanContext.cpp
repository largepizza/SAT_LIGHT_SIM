#include "VulkanContext.h"
#include "BcTexFormat.h"
#include "FrameProfile.h"
#include "Log.h"
#include "Paths.h"
#include "Phone.h"

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <iostream>
#include <map>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// ─── Validation layers (debug only) ──────────────────────────────────────────
#ifdef NDEBUG
constexpr bool VALIDATION = false;
#else
constexpr bool VALIDATION = true;
#endif

static const std::vector<const char *> VALIDATION_LAYERS = {
    "VK_LAYER_KHRONOS_validation"};
static const std::vector<const char *> DEVICE_EXTENSIONS = {
    VK_KHR_SWAPCHAIN_EXTENSION_NAME};

// ═════════════════════════════════════════════════════════════════════════════
// Lifecycle
// ═════════════════════════════════════════════════════════════════════════════
VulkanContext *VulkanContext::sFrameCtx = nullptr;

void frameSafeUpdateDescriptorSets(VkDevice device, uint32_t writeCount, const VkWriteDescriptorSet *writes,
                                   uint32_t copyCount, const VkCopyDescriptorSet *copies)
{
    if (VulkanContext *ctx = VulkanContext::sFrameCtx)
        ctx->beforeDescriptorWrite();
    vkUpdateDescriptorSets(device, writeCount, writes, copyCount, copies);
}

void vmaFreeMem(VkDevice /*device*/, VmaAllocation alloc, const VkAllocationCallbacks *)
{
    if (alloc == VK_NULL_HANDLE)
        return;
    if (VulkanContext *ctx = VulkanContext::sFrameCtx; ctx && ctx->allocator)
        vmaFreeMemory(ctx->allocator, alloc);
}

VkResult vmaMapMem(VkDevice /*device*/, VmaAllocation alloc, VkDeviceSize offset, VkDeviceSize /*size*/,
                   VkMemoryMapFlags /*flags*/, void **ppData)
{
    VulkanContext *ctx = VulkanContext::sFrameCtx;
    if (!ctx || !ctx->allocator || alloc == VK_NULL_HANDLE || !ppData)
        return VK_ERROR_INITIALIZATION_FAILED;
    VmaAllocationInfo info{};
    vmaGetAllocationInfo(ctx->allocator, alloc, &info);
    if (info.pMappedData)
    {
        *ppData = static_cast<char *>(info.pMappedData) + offset;
        return VK_SUCCESS;
    }
    void *p = nullptr;
    VkResult r = vmaMapMemory(ctx->allocator, alloc, &p);
    if (r == VK_SUCCESS)
        *ppData = static_cast<char *>(p) + offset;
    return r;
}

void vmaUnmapMem(VkDevice /*device*/, VmaAllocation /*alloc*/)
{
    // Host-visible buffers are allocated with VMA_ALLOCATION_CREATE_MAPPED_BIT (persistently mapped
    // for their lifetime and unmapped automatically on vmaFreeMemory), so unmap is a no-op.
}

void vmaInvalidateMem(VkDevice /*device*/, VmaAllocation alloc, VkDeviceSize offset, VkDeviceSize size)
{
    if (alloc == VK_NULL_HANDLE)
        return;
    if (VulkanContext *ctx = VulkanContext::sFrameCtx; ctx && ctx->allocator)
        vmaInvalidateAllocation(ctx->allocator, alloc, offset, size);
}

void VulkanContext::init(GLFWwindow *window)
{
    sFrameCtx = this;
    createInstance();
    if (VALIDATION)
        setupDebugMessenger();
    createSurface(window);
    pickPhysicalDevice();
    createDevice();
    createSwapchain(window);
    createRenderPass();
    createRenderPassLoad();
    createRenderPassBoot();
    createDepthResources();
    createFramebuffers();
    createCommandPool();
    createCommandBuffer();
    createSyncObjects();
    createQueryPool();
}

void VulkanContext::recreateSwapchain(GLFWwindow *window)
{
    // Wait only while the window has no area (minimised). The loop used to call glfwWaitEvents() once whatever
    // the size, so every rebuild (a present-mode change, a resize) blocked until the next window event: in an
    // unattended harness run, for minutes (2026-10-25: 28 and 16 minutes at `set display.fps_cap_mode 0`).
    int w = 0, h = 0;
    glfwGetFramebufferSize(window, &w, &h);
    while (w == 0 || h == 0)
    {
        glfwWaitEvents();
        glfwGetFramebufferSize(window, &w, &h);
    }
    vkDeviceWaitIdle(device);
    cleanupSwapchain();
    createSwapchain(window);
    createDepthResources();
    createFramebuffers();
    // Recreate per-image semaphores to match new image count
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    semRenderDone.resize(swapImages.size());
    for (auto &sem : semRenderDone)
        vkCreateSemaphore(device, &si, nullptr, &sem);
}

bool VulkanContext::beginPhotoTarget(uint32_t w, uint32_t h)
{
    if (photoActive)
        return true;
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(physicalDevice, &props);
    const uint32_t maxW = std::min(props.limits.maxImageDimension2D, props.limits.maxFramebufferWidth);
    const uint32_t maxH = std::min(props.limits.maxImageDimension2D, props.limits.maxFramebufferHeight);
    if (w > maxW || h > maxH)
    {
        const double s = std::min((double)maxW / w, (double)maxH / h);
        w = (uint32_t)(w * s);
        h = (uint32_t)(h * s);
    }
    vkDeviceWaitIdle(device);
    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    createImage(w, h, swapFormat, usage, photoImage, photoMem);
    createImage(w, h, depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, photoDepthImage, photoDepthMem);
    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.image = photoImage;
    vci.format = swapFormat;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(device, &vci, nullptr, &photoView) != VK_SUCCESS)
        throw std::runtime_error("vkCreateImageView (photo) failed.");
    vci.image = photoDepthImage;
    vci.format = depthFormat;
    vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(device, &vci, nullptr, &photoDepthView) != VK_SUCCESS)
        throw std::runtime_error("vkCreateImageView (photo depth) failed.");
    VkImageView attachments[] = {photoView, photoDepthView};
    VkFramebufferCreateInfo fci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    fci.renderPass = renderPass;
    fci.attachmentCount = 2;
    fci.pAttachments = attachments;
    fci.width = w;
    fci.height = h;
    fci.layers = 1;
    if (vkCreateFramebuffer(device, &fci, nullptr, &photoFramebuffer) != VK_SUCCESS)
        throw std::runtime_error("vkCreateFramebuffer (photo) failed.");
    photoSavedExtent = swapExtent;
    swapExtent = {w, h};
    swapImages.push_back(photoImage);
    swapViews.push_back(photoView);
    framebuffers.push_back(photoFramebuffer);
    photoIndex = (uint32_t)swapImages.size() - 1;
    photoActive = true;
    std::ostringstream oss;
    oss << "Photo target " << w << "x" << h;
    Log::line(oss.str());
    return true;
}

void VulkanContext::endPhotoTarget()
{
    if (!photoActive)
        return;
    vkDeviceWaitIdle(device);
    swapImages.pop_back();
    swapViews.pop_back();
    framebuffers.pop_back();
    vkDestroyFramebuffer(device, photoFramebuffer, nullptr);
    vkDestroyImageView(device, photoView, nullptr);
    vkDestroyImageView(device, photoDepthView, nullptr);
    vkDestroyImage(device, photoImage, nullptr);
    vkDestroyImage(device, photoDepthImage, nullptr);
    vmaFreeMem(device, photoMem);
    vmaFreeMem(device, photoDepthMem);
    photoFramebuffer = VK_NULL_HANDLE;
    photoView = photoDepthView = VK_NULL_HANDLE;
    photoImage = photoDepthImage = VK_NULL_HANDLE;
    photoMem = photoDepthMem = VK_NULL_HANDLE;
    swapExtent = photoSavedExtent;
    photoActive = false;
}

void VulkanContext::cleanup()
{
    endPhotoTarget();
    savePipelineCache();
    if (pipelineCache != VK_NULL_HANDLE)
        vkDestroyPipelineCache(device, pipelineCache, nullptr);
    cleanupSwapchain();
    if (queryPool != VK_NULL_HANDLE)
        vkDestroyQueryPool(device, queryPool, nullptr);
    vkDestroyRenderPass(device, renderPassBoot, nullptr);
    vkDestroyRenderPass(device, renderPassLoad, nullptr);
    vkDestroyRenderPass(device, renderPass, nullptr);
    destroyFrameResources();
    for (uint32_t s = 0; s < kMaxFramesInFlight; ++s)
    {
        vkDestroySemaphore(device, slotAcquire[s], nullptr);
        vkDestroyFence(device, slotFence[s], nullptr);
    }
    vkDestroyCommandPool(device, commandPool, nullptr);
    if (allocator != VK_NULL_HANDLE)
    {
        vmaDestroyAllocator(allocator);
        allocator = VK_NULL_HANDLE;
    }
    vkDestroyDevice(device, nullptr);
    if (VALIDATION)
    {
        auto fn = (PFN_vkDestroyDebugUtilsMessengerEXT)
            vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT");
        if (fn)
            fn(instance, debugMessenger, nullptr);
    }
    vkDestroySurfaceKHR(instance, surface, nullptr);
    vkDestroyInstance(instance, nullptr);
}

void VulkanContext::cleanupSwapchain()
{
    for (auto fb : framebuffers)
        vkDestroyFramebuffer(device, fb, nullptr);
    framebuffers.clear();
    destroyDepthResources();
    for (auto v : swapViews)
        vkDestroyImageView(device, v, nullptr);
    swapViews.clear();
    for (auto sem : semRenderDone)
        vkDestroySemaphore(device, sem, nullptr);
    semRenderDone.clear();
    vkDestroySwapchainKHR(device, swapchain, nullptr);
}

// ═════════════════════════════════════════════════════════════════════════════
// Instance
// ═════════════════════════════════════════════════════════════════════════════
static bool checkValidationSupport()
{
    uint32_t n;
    vkEnumerateInstanceLayerProperties(&n, nullptr);
    std::vector<VkLayerProperties> layers(n);
    vkEnumerateInstanceLayerProperties(&n, layers.data());
    for (auto *name : VALIDATION_LAYERS)
    {
        bool found = false;
        for (auto &l : layers)
            if (strcmp(l.layerName, name) == 0)
            {
                found = true;
                break;
            }
        if (!found)
            return false;
    }
    return true;
}

void VulkanContext::createInstance()
{
    if (VALIDATION && !checkValidationSupport())
        throw std::runtime_error("Validation layers requested but not available.");

    VkApplicationInfo ai{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    ai.pApplicationName = "SAT LIGHT SIM";
    ai.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    ai.apiVersion = VK_API_VERSION_1_2;

    uint32_t glfwExtCount = 0;
    const char **glfwExts = glfwGetRequiredInstanceExtensions(&glfwExtCount);
    std::vector<const char *> exts(glfwExts, glfwExts + glfwExtCount);
    if (VALIDATION)
        exts.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);

    // MoltenVK (macOS) is a non-conformant Vulkan ICD; the loader refuses to enumerate it
    // during vkCreateInstance unless VK_KHR_portability_enumeration is requested and the
    // matching instance flag is set. Checked at runtime rather than #ifdef __APPLE__ so this
    // is a true no-op on Windows/Linux (the extension simply won't be in the supported list).
    uint32_t availExtCount = 0;
    vkEnumerateInstanceExtensionProperties(nullptr, &availExtCount, nullptr);
    std::vector<VkExtensionProperties> availExts(availExtCount);
    vkEnumerateInstanceExtensionProperties(nullptr, &availExtCount, availExts.data());
    bool portabilityEnumeration = false;
    for (auto &e : availExts)
        if (strcmp(e.extensionName, VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME) == 0)
        {
            portabilityEnumeration = true;
            break;
        }
    if (portabilityEnumeration)
        exts.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME);

    VkInstanceCreateInfo ci{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    ci.pApplicationInfo = &ai;
    ci.enabledExtensionCount = (uint32_t)exts.size();
    ci.ppEnabledExtensionNames = exts.data();
    ci.flags = portabilityEnumeration ? VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR : 0;
    if (VALIDATION)
    {
        ci.enabledLayerCount = (uint32_t)VALIDATION_LAYERS.size();
        ci.ppEnabledLayerNames = VALIDATION_LAYERS.data();
    }

    if (vkCreateInstance(&ci, nullptr, &instance) != VK_SUCCESS)
        throw std::runtime_error("vkCreateInstance failed. No Vulkan-capable driver found; "
                                  "install/update your GPU driver from your GPU vendor's website.");
    Log::line("Vulkan instance created.");
}

// ─── Debug messenger ──────────────────────────────────────────────────────────
VKAPI_ATTR VkBool32 VKAPI_CALL VulkanContext::debugCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT,
    const VkDebugUtilsMessengerCallbackDataEXT *data,
    void *)
{
    if (severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
        std::cerr << "[Vulkan] " << data->pMessage << "\n";
    return VK_FALSE;
}

void VulkanContext::setupDebugMessenger()
{
    VkDebugUtilsMessengerCreateInfoEXT ci{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
    ci.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
    ci.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
    ci.pfnUserCallback = debugCallback;

    auto fn = (PFN_vkCreateDebugUtilsMessengerEXT)
        vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT");
    if (!fn || fn(instance, &ci, nullptr, &debugMessenger) != VK_SUCCESS)
        throw std::runtime_error("Failed to set up debug messenger.");
}

// ─── Surface ──────────────────────────────────────────────────────────────────
void VulkanContext::createSurface(GLFWwindow *window)
{
    if (glfwCreateWindowSurface(instance, window, nullptr, &surface) != VK_SUCCESS)
        throw std::runtime_error("glfwCreateWindowSurface failed.");
}

// ─── Physical device ──────────────────────────────────────────────────────────
QueueFamilyIndices VulkanContext::findQueueFamilies(VkPhysicalDevice pd)
{
    QueueFamilyIndices idx;
    uint32_t n;
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, nullptr);
    std::vector<VkQueueFamilyProperties> fams(n);
    vkGetPhysicalDeviceQueueFamilyProperties(pd, &n, fams.data());
    for (uint32_t i = 0; i < n; ++i)
    {
        if (fams[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)
            idx.graphics = i;
        if (fams[i].queueFlags & VK_QUEUE_COMPUTE_BIT)
            idx.compute = i;
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface, &present);
        // Prefer the graphics queue to also present
        if (present && !idx.graphics.has_value())
            idx.graphics = i;
        if (idx.complete())
            break;
    }
    // If graphics doesn't support present, find one that does
    if (idx.complete())
    {
        VkBool32 present = VK_FALSE;
        vkGetPhysicalDeviceSurfaceSupportKHR(pd, *idx.graphics, surface, &present);
        if (!present)
        {
            for (uint32_t i = 0; i < n; ++i)
            {
                VkBool32 p = VK_FALSE;
                vkGetPhysicalDeviceSurfaceSupportKHR(pd, i, surface, &p);
                if (p)
                {
                    idx.graphics = i;
                    break;
                }
            }
        }
    }
    return idx;
}

SwapchainDetails VulkanContext::querySwapchainDetails(VkPhysicalDevice pd)
{
    SwapchainDetails d;
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surface, &d.caps);
    uint32_t n;
    vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface, &n, nullptr);
    d.formats.resize(n);
    vkGetPhysicalDeviceSurfaceFormatsKHR(pd, surface, &n, d.formats.data());
    vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surface, &n, nullptr);
    d.modes.resize(n);
    vkGetPhysicalDeviceSurfacePresentModesKHR(pd, surface, &n, d.modes.data());
    return d;
}

void VulkanContext::pickPhysicalDevice()
{
    uint32_t n;
    vkEnumeratePhysicalDevices(instance, &n, nullptr);
    if (!n)
        throw std::runtime_error("No GPUs with Vulkan support.");
    std::vector<VkPhysicalDevice> devs(n);
    vkEnumeratePhysicalDevices(instance, &n, devs.data());

    for (auto pd : devs)
    {
        // Check required device extensions
        uint32_t extCount;
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &extCount, nullptr);
        std::vector<VkExtensionProperties> exts(extCount);
        vkEnumerateDeviceExtensionProperties(pd, nullptr, &extCount, exts.data());
        bool allExtsFound = true;
        for (auto *req : DEVICE_EXTENSIONS)
        {
            bool found = false;
            for (auto &e : exts)
                if (strcmp(e.extensionName, req) == 0)
                {
                    found = true;
                    break;
                }
            if (!found)
            {
                allExtsFound = false;
                break;
            }
        }
        if (!allExtsFound)
            continue;

        // Check queue families and swapchain support
        auto qi = findQueueFamilies(pd);
        auto sc = querySwapchainDetails(pd);
        if (!qi.complete() || sc.formats.empty() || sc.modes.empty())
            continue;

        VkPhysicalDeviceProperties p;
        vkGetPhysicalDeviceProperties(pd, &p);
        // Prefer discrete GPU; accept any suitable GPU as fallback
        if (p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU)
        {
            physicalDevice = pd;
            std::cout << "GPU: " << p.deviceName << " (discrete)\n";
            break;
        }
        if (!physicalDevice)
        {
            physicalDevice = pd;
            std::cout << "GPU: " << p.deviceName << "\n";
        }
    }
    if (!physicalDevice)
        throw std::runtime_error("Failed to find a suitable GPU. Your graphics driver may be missing "
                                  "Vulkan support. Install or update it from your GPU vendor's website.");

    VkPhysicalDeviceProperties chosen;
    vkGetPhysicalDeviceProperties(physicalDevice, &chosen);
    {
        std::ostringstream oss;
        oss << "GPU selected: " << chosen.deviceName
            << " (driver " << VK_VERSION_MAJOR(chosen.driverVersion) << "."
            << VK_VERSION_MINOR(chosen.driverVersion) << "." << VK_VERSION_PATCH(chosen.driverVersion)
            << ", Vulkan API " << VK_VERSION_MAJOR(chosen.apiVersion) << "."
            << VK_VERSION_MINOR(chosen.apiVersion) << "." << VK_VERSION_PATCH(chosen.apiVersion) << ")";
        Log::line(oss.str());
    }

    // The Vulkan spec only guarantees 128 bytes of push-constant space, and every push-constant
    // struct in this project now fits exactly that (SatDrawPC / PointDrawPC / CloudMarchPC /
    // SatOrbitPC / SatFlarePC all static_assert == 128 in SatelliteSim.h).
    //
    // This gate read 144 until 2026-09-08 — the pre-trim SatDrawPC size. That made it reject
    // precisely the hardware the 128-byte trim was performed FOR: an old AMD integrated part
    // reporting the guaranteed minimum would fail here with "requires 144" even though the app
    // no longer needs more than 128. Keep this number equal to the largest push-constant
    // struct; if one ever grows past 128 the correct fix is to move fields into the CloudParams
    // UBO, not to raise this (see "Push-constant relief" in GpuCloudParams).
    constexpr uint32_t kRequiredPushConstantsSize = 128;
    if (chosen.limits.maxPushConstantsSize < kRequiredPushConstantsSize)
    {
        std::ostringstream oss;
        oss << "GPU " << chosen.deviceName << " only supports " << chosen.limits.maxPushConstantsSize
            << " bytes of push constants; this app requires " << kRequiredPushConstantsSize << ".";
        Log::line("FATAL: " + oss.str());
        throw std::runtime_error(oss.str());
    }

    logDeviceLimits(chosen.limits);
}

// ─── Device limit / capability audit ──────────────────────────────────────────
// Every value here is something this project exceeds the Vulkan *guaranteed minimum* for, so
// each is a real portability cliff on old or mobile-class hardware rather than a theoretical
// one. They are logged unconditionally (a bug report from a machine nobody has access to is
// otherwise unanswerable) and the genuinely fatal ones throw with a message naming the asset
// or shader responsible, instead of surfacing as a vkCreateImage/vkCreateShaderModule failure
// with no context.
void VulkanContext::logDeviceLimits(const VkPhysicalDeviceLimits &lim)
{
    // Largest 2D texture the app loads: assets/textures/earth_elevation.png at 14999x7500.
    // Guaranteed minimum is 4096. GCN 1.0 and Metal both allow 16384, so the shipped DEM fits
    // with little headroom — anything larger needs downscaling, not a bigger number here.
    constexpr uint32_t kNeeded2D = 14999;
    // aurora_noise.comp bakes a 1024x16x256 volume; cloud noise is 128^3. Guaranteed minimum
    // for maxImageDimension3D is only 256, i.e. the aurora volume is 4x over the floor.
    constexpr uint32_t kNeeded3D = 1024;
    // cloud_march.comp / scene_depth.comp / flare_blur.comp all dispatch local_size 16x16 = 256
    // invocations. Guaranteed minimum is 128.
    constexpr uint32_t kNeededWorkgroupInvocations = 256;
    // The largest workgroup shared block: cloud_v2_resolve.comp's per-block ring and box records (sRing + sBox,
    // 28,416 B). It must also stay under Metal's 32 KB a threadgroup: at 35.3 KB it failed to compile on MoltenVK
    // (R9 M370X, 2026-11-27). Next: cloud_march.comp ~13 KB, cloud_v2_beamvol.comp 12 KB. Guaranteed minimum 16 KB.
    constexpr uint32_t kNeededSharedMemory = 28416;

    {
        std::ostringstream oss;
        oss << "Device limits: maxImageDimension2D=" << lim.maxImageDimension2D
            << " maxImageDimension3D=" << lim.maxImageDimension3D
            << " maxComputeWorkGroupInvocations=" << lim.maxComputeWorkGroupInvocations
            << " maxComputeSharedMemorySize=" << lim.maxComputeSharedMemorySize
            << " maxPerStageDescriptorSampledImages=" << lim.maxPerStageDescriptorSampledImages
            << " maxPerStageDescriptorStorageBuffers=" << lim.maxPerStageDescriptorStorageBuffers
            << " maxPerStageDescriptorUniformBuffers=" << lim.maxPerStageDescriptorUniformBuffers
            << " maxPerStageDescriptorStorageImages=" << lim.maxPerStageDescriptorStorageImages
            << " maxPushConstantsSize=" << lim.maxPushConstantsSize;
        Log::line(oss.str());
    }

    struct Requirement
    {
        const char *what;
        uint32_t need;
        uint32_t have;
    };
    const Requirement reqs[] = {
        {"2D texture size (earth_elevation.png is 14999x7500)", kNeeded2D, lim.maxImageDimension2D},
        {"3D texture size (aurora noise volume is 1024 wide)", kNeeded3D, lim.maxImageDimension3D},
        {"compute workgroup invocations (shaders use local_size 16x16)",
         kNeededWorkgroupInvocations, lim.maxComputeWorkGroupInvocations},
        {"compute shared memory (cloud_v2_resolve.comp's ring and box records)",
         kNeededSharedMemory, lim.maxComputeSharedMemorySize},
        // sat_sky.frag's descriptor set binds 16 combined image samplers in one stage — exactly the
        // guaranteed minimum 16, for both the sampled images and the samplers (terrain v2 P3's
        // material array took the last slot, 2026-09-29). The storage-buffer peak is sat_orbit.comp's set: 11 (orbits, types, the
        // compact list + its index and header, targets, beams, beam dome, and the geometry models'
        // lobes, occluders and lobe samples) against a guaranteed 4 — this check said 6 (sat_sky.frag)
        // after sat_orbit.comp had already passed it. MoltenVK is the realistic place to hit it,
        // since it maps SSBOs, UBOs and vertex buffers into Metal's 31 per-stage buffer slots.
        {"per-stage sampled images (sat_sky.frag binds 16)", 16,
         lim.maxPerStageDescriptorSampledImages},
        {"per-stage samplers (sat_sky.frag binds 16)", 16,
         lim.maxPerStageDescriptorSamplers},
        {"per-stage storage buffers (sat_orbit.comp binds 12)", 12,
         lim.maxPerStageDescriptorStorageBuffers},
        // The limit counts every binding of the pipeline LAYOUT visible to the stage, not only what a shader reads.
        // sat_sky.frag's set has 4 (the mesh colour and distance targets, the sharp-reflection G-buffer, the far
        // cloud layer); the clouds v2 march set (cv2MarchDescLayout, shared by the march, tiles, lightning, froxel,
        // far-layer and clipmap passes) has 8: the march's colour / depth at sparse and full rate, the far layer,
        // the Sun / sky colour table's bake target, and the beam light volume and its shafts (2026-11-24). That is 4
        // past the guaranteed minimum of 4; this check said 4 until the v1.2 release audit (2026-10-29), 6 until the
        // beam light volume. Desktop GPUs report thousands, MoltenVK at least 8: the set is AT that.
        {"per-stage storage images (the clouds v2 march set binds 8)", 8,
         lim.maxPerStageDescriptorStorageImages},
    };

    std::ostringstream fail;
    bool anyFail = false;
    for (const auto &r : reqs)
    {
        if (r.have < r.need)
        {
            anyFail = true;
            fail << "\n  - " << r.what << ": needs " << r.need << ", GPU reports " << r.have;
        }
    }
    if (anyFail)
    {
        std::string msg = "This GPU is below the limits this app requires:" + fail.str();
        Log::line("FATAL: " + msg);
        throw std::runtime_error(msg);
    }
}

// ─── Logical device ───────────────────────────────────────────────────────────
void VulkanContext::createDevice()
{
    auto qi = findQueueFamilies(physicalDevice);
    graphicsFamily = *qi.graphics;
    computeFamily = *qi.compute;

    std::set<uint32_t> uniqueFamilies = {graphicsFamily, computeFamily};
    float priority = 1.0f;
    std::vector<VkDeviceQueueCreateInfo> qCIs;
    for (uint32_t fam : uniqueFamilies)
    {
        VkDeviceQueueCreateInfo qci{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
        qci.queueFamilyIndex = fam;
        qci.queueCount = 1;
        qci.pQueuePriorities = &priority;
        qCIs.push_back(qci);
    }

    // Requesting a feature the device does not advertise makes vkCreateDevice fail outright with
    // VK_ERROR_FEATURE_NOT_PRESENT — no indication of WHICH feature, on a code path that runs
    // before any window content appears. Both of these are near-universal but neither is
    // guaranteed by the spec, so check availability and report by name.
    VkPhysicalDeviceFeatures available{};
    vkGetPhysicalDeviceFeatures(physicalDevice, &available);

    VkPhysicalDeviceFeatures features{};
    features.shaderStorageImageExtendedFormats = VK_TRUE; // for rgba8 storage images
    features.largePoints = VK_TRUE;                       // for gl_PointSize in particles
    features.samplerAnisotropy = available.samplerAnisotropy; // (the ground's pictures, the map of the lights in water)
    bcCompressionSupported = (available.textureCompressionBC == VK_TRUE);
    if (bcCompressionSupported)
        features.textureCompressionBC = VK_TRUE;
    astcCompressionSupported = (available.textureCompressionASTC_LDR == VK_TRUE); // (some phones have both)
    if (astcCompressionSupported)
        features.textureCompressionASTC_LDR = VK_TRUE;
    wideLinesSupported = (available.wideLines == VK_TRUE); // optional (MoltenVK has none): the orbit lines are 1 px there
    if (wideLinesSupported)
    {
        features.wideLines = VK_TRUE;
        VkPhysicalDeviceProperties lp{};
        vkGetPhysicalDeviceProperties(physicalDevice, &lp);
        lineWidthRange[0] = lp.limits.lineWidthRange[0];
        lineWidthRange[1] = lp.limits.lineWidthRange[1];
    }

    {
        const std::pair<const char *, VkBool32> required[] = {
            {"shaderStorageImageExtendedFormats", available.shaderStorageImageExtendedFormats},
            {"largePoints", available.largePoints},
        };
        std::string missing;
        for (const auto &[name, have] : required)
            if (!have)
                missing += std::string(missing.empty() ? "" : ", ") + name;
        if (!missing.empty())
        {
            std::string msg = "GPU does not support required Vulkan feature(s): " + missing;
            Log::line("FATAL: " + msg);
            throw std::runtime_error(msg);
        }
    }

    // On MoltenVK, VK_KHR_portability_subset MUST be enabled if the device supports it (spec
    // requirement, not optional). Its name macro lives behind vulkan_beta.h/VK_ENABLE_BETA_EXTENSIONS
    // on most SDK versions, so it's matched by literal string here rather than pulling that header
    // in project-wide. No-op on Windows/Linux: the device never reports this extension there.
    std::vector<const char *> deviceExts = DEVICE_EXTENSIONS;
    {
        uint32_t extCount = 0;
        vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extCount, nullptr);
        std::vector<VkExtensionProperties> exts(extCount);
        vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &extCount, exts.data());
        for (auto &e : exts)
            if (strcmp(e.extensionName, "VK_KHR_portability_subset") == 0)
            {
                deviceExts.push_back("VK_KHR_portability_subset");
                break;
            }
        // Optional: VK_EXT_memory_budget lets VMA report live OS VRAM budget & usage.
        for (auto &e : exts)
            if (strcmp(e.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0)
            {
                deviceExts.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
                memoryBudgetSupported = true;
                break;
            }
        // Optional: the compiled pipelines' statistics (register counts) for shader profiling.
        for (auto &e : exts)
            if (strcmp(e.extensionName, VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME) == 0)
            {
                VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pf{
                    VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
                VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
                f2.pNext = &pf;
                vkGetPhysicalDeviceFeatures2(physicalDevice, &f2);
                if (pf.pipelineExecutableInfo)
                {
                    deviceExts.push_back(VK_KHR_PIPELINE_EXECUTABLE_PROPERTIES_EXTENSION_NAME);
                    pipelineStatsSupported = true;
                }
                break;
            }
        // Optional: pageable device-local memory (VulkanContext.h pageableMemoryEnabled). Needs both extensions and
        // both features.
        bool hasPrio = false, hasPageable = false;
        for (auto &e : exts)
        {
            hasPrio |= strcmp(e.extensionName, VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME) == 0;
            hasPageable |= strcmp(e.extensionName, VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME) == 0;
        }
        const char *noPageable = std::getenv("SATLIGHT_NO_PAGEABLE_VRAM");
        if (hasPrio && hasPageable && !(noPageable && noPageable[0] == '1'))
        {
            VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pg{
                VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT};
            VkPhysicalDeviceMemoryPriorityFeaturesEXT mp{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT};
            mp.pNext = &pg;
            VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
            f2.pNext = &mp;
            vkGetPhysicalDeviceFeatures2(physicalDevice, &f2);
            if (mp.memoryPriority && pg.pageableDeviceLocalMemory)
            {
                deviceExts.push_back(VK_EXT_MEMORY_PRIORITY_EXTENSION_NAME);
                deviceExts.push_back(VK_EXT_PAGEABLE_DEVICE_LOCAL_MEMORY_EXTENSION_NAME);
                pageableMemoryEnabled = true;
            }
        }
    }
    VkPhysicalDevicePipelineExecutablePropertiesFeaturesKHR pipeExecFeat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PIPELINE_EXECUTABLE_PROPERTIES_FEATURES_KHR};
    pipeExecFeat.pipelineExecutableInfo = VK_TRUE;
    VkPhysicalDevicePageableDeviceLocalMemoryFeaturesEXT pageableFeat{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PAGEABLE_DEVICE_LOCAL_MEMORY_FEATURES_EXT};
    pageableFeat.pageableDeviceLocalMemory = VK_TRUE;
    VkPhysicalDeviceMemoryPriorityFeaturesEXT memPrioFeat{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PRIORITY_FEATURES_EXT};
    memPrioFeat.memoryPriority = VK_TRUE;
    memPrioFeat.pNext = &pageableFeat;

    VkDeviceCreateInfo ci{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    ci.queueCreateInfoCount = (uint32_t)qCIs.size();
    ci.pQueueCreateInfos = qCIs.data();
    ci.enabledExtensionCount = (uint32_t)deviceExts.size();
    ci.ppEnabledExtensionNames = deviceExts.data();
    ci.pEnabledFeatures = &features;
    if (pipelineStatsSupported)
        ci.pNext = &pipeExecFeat;
    if (pageableMemoryEnabled)
    {
        pageableFeat.pNext = const_cast<void *>(ci.pNext);
        ci.pNext = &memPrioFeat;
    }
    if (VALIDATION)
    {
        ci.enabledLayerCount = (uint32_t)VALIDATION_LAYERS.size();
        ci.ppEnabledLayerNames = VALIDATION_LAYERS.data();
    }

    if (vkCreateDevice(physicalDevice, &ci, nullptr, &device) != VK_SUCCESS)
        throw std::runtime_error("vkCreateDevice failed.");
    Log::line(std::string("Logical device created (BC compression: ") +
              (bcCompressionSupported ? "yes" : "no") +
              ", memory budget ext: " + (memoryBudgetSupported ? "yes" : "no") +
              ", pageable video memory: " + (pageableMemoryEnabled ? "yes" : "no") + ").");
    if (pageableMemoryEnabled)
        pfnSetDeviceMemoryPriority =
            (PFN_vkSetDeviceMemoryPriorityEXT)vkGetDeviceProcAddr(device, "vkSetDeviceMemoryPriorityEXT");

    {
        VmaAllocatorCreateInfo vci{};
        vci.vulkanApiVersion = VK_API_VERSION_1_2;
        vci.physicalDevice = physicalDevice;
        vci.device = device;
        vci.instance = instance;
        if (memoryBudgetSupported)
            vci.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
        // (VmaAllocationCreateInfo::priority reaches the driver: createImageEx / createBuffer)
        vramPriorities = pageableMemoryEnabled && !std::getenv("SATLIGHT_NO_VRAM_PRIORITY");
        if (vramPriorities)
            vci.flags |= VMA_ALLOCATOR_CREATE_EXT_MEMORY_PRIORITY_BIT;
        if (vmaCreateAllocator(&vci, &allocator) != VK_SUCCESS)
            throw std::runtime_error("vmaCreateAllocator failed.");
    }

    vkGetDeviceQueue(device, graphicsFamily, 0, &graphicsQueue);
    vkGetDeviceQueue(device, computeFamily, 0, &computeQueue);

    // The pipeline cache (see VulkanContext.h). Next to the exe, so harness runs (whose user data folder is a fresh
    // run folder) share it too; the user data folder when the exe's folder is read-only. The driver validates the
    // data's header (vendor, device, driver UUID) and ignores data that does not match.
    {
        std::vector<char> data;
        const std::string candidates[2] = {Paths::exeDir() + "/pipeline_cache.bin", Paths::userDataDir() + "/pipeline_cache.bin"};
        for (const std::string &p : candidates)
        {
            std::ofstream probe(p, std::ios::binary | std::ios::app);
            if (!probe)
                continue;
            probe.close();
            pipelineCachePath = p;
            break;
        }
        if (!pipelineCachePath.empty())
        {
            // THE CACHE IS KEYED TO THE SHIPPED SPIR-V (2026-11-11, flowmaps round 4): every build's pipelines were added
            // to it and nothing removed, so after a wave of merges it stood at 238 MB of mostly stale entries, and with
            // that loaded the app died silently at pipeline creation (the driver's work on a near-cap cache) until the
            // file was deleted by hand. pipeline_cache.key beside it holds a hash of every shaders/*.spv (size and
            // bytes); a mismatch (any shader rebuilt) starts the cache over -- one slow launch, as past the size cap.
#ifdef __EMSCRIPTEN__
            const std::string keyNow; // (WebGPU has no such cache, and the key reads every shader: 17 MB on a phone's network)
#else
            const std::string keyNow = pipelineCacheKey();
#endif
            std::string keyOld;
            {
                std::ifstream k(pipelineCachePath + ".key");
                if (k) std::getline(k, keyOld);
            }
            std::ifstream f(pipelineCachePath, std::ios::binary | std::ios::ate);
            const std::streamoff n = f ? (std::streamoff)f.tellg() : 0;
            // Stale entries from earlier builds accumulate: start over past 160 MB (one slow launch).
            if (n > 0 && n < (std::streamoff)160 * 1024 * 1024 && keyOld == keyNow)
            {
                data.resize((size_t)n);
                f.seekg(0);
                f.read(data.data(), n);
            }
            else if (n > 0)
                Log::line("Pipeline cache: starting over (" + std::string(keyOld == keyNow ? "past the size cap" : "the shaders changed") + ").");
        }
        VkPipelineCacheCreateInfo pc{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
        pc.initialDataSize = data.size();
        pc.pInitialData = data.empty() ? nullptr : data.data();
        if (vkCreatePipelineCache(device, &pc, nullptr, &pipelineCache) != VK_SUCCESS)
        {
            pc.initialDataSize = 0;
            pc.pInitialData = nullptr;
            if (vkCreatePipelineCache(device, &pc, nullptr, &pipelineCache) != VK_SUCCESS)
                pipelineCache = VK_NULL_HANDLE;
        }
        Log::line("Pipeline cache: " + (pipelineCachePath.empty() ? std::string("(no writable location)") : pipelineCachePath) +
                  ", " + std::to_string(data.size() / 1024) + " KB loaded.");
    }
}

// A hash of the shipped SPIR-V set (every shaders/*.spv beside the exe: its size and bytes, FNV-1a 64): the pipeline
// cache's key (above). ~30 MB read once at boot.
std::string VulkanContext::pipelineCacheKey() const
{
    uint64_t h = 1469598103934665603ull;
    std::error_code ec;
    std::vector<std::string> names;
    for (const auto &e : std::filesystem::directory_iterator(Paths::exeDir() + "/shaders", ec))
        if (e.is_regular_file(ec) && e.path().extension() == ".spv")
            names.push_back(e.path().string());
    std::sort(names.begin(), names.end());
    for (const std::string &p : names)
    {
        std::ifstream f(p, std::ios::binary);
        std::vector<char> b((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        h = (h ^ (uint64_t)b.size()) * 1099511628211ull;
        for (char c : b)
            h = (h ^ (uint8_t)c) * 1099511628211ull;
    }
    return std::to_string(h) + " " + std::to_string(names.size());
}

void VulkanContext::savePipelineCache()
{
#ifdef __EMSCRIPTEN__
    return; // (the browser keeps its own)
#endif
    if (pipelineCache == VK_NULL_HANDLE || pipelineCachePath.empty())
        return;
    {
        std::ofstream k(pipelineCachePath + ".key", std::ios::trunc);
        if (k) k << pipelineCacheKey() << "\n";
    }
    size_t n = 0;
    if (vkGetPipelineCacheData(device, pipelineCache, &n, nullptr) != VK_SUCCESS || n == 0)
        return;
    std::vector<char> data(n);
    if (vkGetPipelineCacheData(device, pipelineCache, &n, data.data()) != VK_SUCCESS)
        return;
    const std::string tmp = pipelineCachePath + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f)
            return;
        f.write(data.data(), (std::streamsize)n);
        if (!f)
            return;
    }
    std::error_code ec;
    std::filesystem::rename(tmp, pipelineCachePath, ec);
    if (ec)
    {
        std::filesystem::remove(pipelineCachePath, ec);
        std::filesystem::rename(tmp, pipelineCachePath, ec);
    }
    Log::line("Pipeline cache saved: " + std::to_string(n / 1024) + " KB.");
}

// ─── Swapchain ────────────────────────────────────────────────────────────────
void VulkanContext::createSwapchain(GLFWwindow *window)
{
    auto sc = querySwapchainDetails(physicalDevice);

    // Pick format (prefer sRGB B8G8R8A8)
    VkSurfaceFormatKHR fmt = sc.formats[0];
    for (auto &f : sc.formats)
        if (f.format == VK_FORMAT_B8G8R8A8_SRGB &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR)
        {
            fmt = f;
            break;
        }

    // Pick present mode: honor presentModePreference (NEW-7 frame limiter) if the surface
    // actually supports it, otherwise fall back to FIFO, which every Vulkan implementation
    // guarantees.
    VkPresentModeKHR pm = VK_PRESENT_MODE_FIFO_KHR;
    presentModeBuilt = presentModePreference;
    for (auto &m : sc.modes)
        if (m == presentModePreference)
        {
            pm = m;
            break;
        }

    // Extent
    VkExtent2D ext;
    if (sc.caps.currentExtent.width != UINT32_MAX)
    {
        ext = sc.caps.currentExtent;
    }
    else
    {
        int w, h;
        glfwGetFramebufferSize(window, &w, &h);
        ext = {std::clamp((uint32_t)w, sc.caps.minImageExtent.width, sc.caps.maxImageExtent.width),
               std::clamp((uint32_t)h, sc.caps.minImageExtent.height, sc.caps.maxImageExtent.height)};
    }

    uint32_t imgCount = sc.caps.minImageCount + 1;
    if (sc.caps.maxImageCount && imgCount > sc.caps.maxImageCount)
        imgCount = sc.caps.maxImageCount;

    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface = surface;
    ci.minImageCount = imgCount;
    ci.imageFormat = fmt.format;
    ci.imageColorSpace = fmt.colorSpace;
    ci.imageExtent = ext;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    // UC6: screenshots need to vkCmdCopyImageToBuffer straight off the swapchain image, which
    // requires TRANSFER_SRC usage — only request it when the surface actually advertises support
    // (near-universal, but not guaranteed by the spec); requesting an unsupported bit would fail
    // swapchain creation outright, so this degrades to "no screenshots" instead.
    screenshotSupported = (sc.caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    if (screenshotSupported)
        ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    // The background prepasses (renderScale < 1, sky TAA) BLIT into the swapchain image: TRANSFER_DST.
    // It was never requested (the validation layer, 2026-09-30); without support those paths stay off.
    swapTransferDstSupported = (sc.caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT) != 0;
    if (swapTransferDstSupported)
        ci.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    uint32_t qfams[] = {graphicsFamily, computeFamily};
    if (graphicsFamily != computeFamily)
    {
        ci.imageSharingMode = VK_SHARING_MODE_CONCURRENT;
        ci.queueFamilyIndexCount = 2;
        ci.pQueueFamilyIndices = qfams;
    }
    else
    {
        ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    }
    ci.preTransform = sc.caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = pm;
    ci.clipped = VK_TRUE;

    if (vkCreateSwapchainKHR(device, &ci, nullptr, &swapchain) != VK_SUCCESS)
        throw std::runtime_error("vkCreateSwapchainKHR failed.");

    swapFormat = fmt.format;
    swapExtent = ext;
    {
        std::ostringstream oss;
        oss << "Swapchain created: " << swapExtent.width << "x" << swapExtent.height
            << ", present mode " << pm << ", " << imgCount << " images.";
        Log::line(oss.str());
    }

    uint32_t cnt;
    vkGetSwapchainImagesKHR(device, swapchain, &cnt, nullptr);
    swapImages.resize(cnt);
    vkGetSwapchainImagesKHR(device, swapchain, &cnt, swapImages.data());

    swapViews.resize(cnt);
    for (uint32_t i = 0; i < cnt; ++i)
    {
        VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vci.image = swapImages[i];
        vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        vci.format = swapFormat;
        vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView(device, &vci, nullptr, &swapViews[i]) != VK_SUCCESS)
            throw std::runtime_error("vkCreateImageView failed.");
    }
}

// ─── Depth format ─────────────────────────────────────────────────────────────
VkFormat VulkanContext::findDepthFormat()
{
    for (VkFormat fmt : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D32_SFLOAT_S8_UINT, VK_FORMAT_D24_UNORM_S8_UINT})
    {
        VkFormatProperties props;
        vkGetPhysicalDeviceFormatProperties(physicalDevice, fmt, &props);
        if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
            return fmt;
    }
    throw std::runtime_error("Failed to find supported depth format.");
}

// ─── Render pass ──────────────────────────────────────────────────────────────
// The main pass's three variants (clear, load, boot) share ONE dependency list: render pass compatibility
// (the framebuffers and every pipeline are made against ctx.renderPass) includes the dependencies, and the
// variants had one each — the validation layer reported every draw of a load or boot frame (2026-09-30).
// compute -> fragment reads; a prepass's blit -> the colour attachment; the previous colour output.
static void mainPassDependencies(VkSubpassDependency deps[3])
{
    deps[0] = {};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[0].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    deps[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    deps[1] = {};
    deps[1].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].dstSubpass = 0;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    deps[2] = {};
    deps[2].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[2].dstSubpass = 0;
    deps[2].srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[2].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[2].srcAccessMask = 0;
    deps[2].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
}

void VulkanContext::createRenderPass()
{
    depthFormat = findDepthFormat();

    VkAttachmentDescription color{};
    color.format = swapFormat;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentDescription depth{};
    depth.format = depthFormat;
    depth.samples = VK_SAMPLE_COUNT_1_BIT;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depth.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depth.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &colorRef;
    sub.pDepthStencilAttachment = &depthRef;

    VkSubpassDependency deps[3];
    mainPassDependencies(deps);

    VkAttachmentDescription attachments[] = {color, depth};
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = 2;
    ci.pAttachments = attachments;
    ci.subpassCount = 1;
    ci.pSubpasses = &sub;
    ci.dependencyCount = 3;
    ci.pDependencies = deps;

    if (vkCreateRenderPass(device, &ci, nullptr, &renderPass) != VK_SUCCESS)
        throw std::runtime_error("vkCreateRenderPass failed.");
}

// ─── Load-based render pass (resolution scaling support) ──────────────────────
// Identical to createRenderPass() except: color attachment uses LOAD instead of CLEAR (the
// simulation is expected to have pre-filled it via a blit in recordPrePass, see Simulation.h),
// with initialLayout TRANSFER_DST_OPTIMAL to match the state a blit destination is left in
// (rather than UNDEFINED, which LOAD would otherwise read as garbage). Depth still CLEARs
// normally — this app does not blit depth (see SatelliteSim's resolution-scaling comments for
// why: depth-format blit support isn't spec-guaranteed, a real portability concern specifically
// on the lower-end hardware this feature targets), so depth keeps its normal UNDEFINED/CLEAR
// behavior unchanged. Reuses the SAME ctx.framebuffers as renderPass — render pass compatibility
// only requires matching attachment format/sample-count, not matching load/store ops or layouts.
void VulkanContext::createRenderPassLoad()
{
    VkAttachmentDescription color{};
    color.format = swapFormat;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    color.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentDescription depth{};
    depth.format = depthFormat;
    depth.samples = VK_SAMPLE_COUNT_1_BIT;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depth.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depth.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &colorRef;
    sub.pDepthStencilAttachment = &depthRef;

    // Two dependencies: the usual compute->fragment one (unchanged from renderPass), plus a new
    // TRANSFER->color-attachment one so the render pass's automatic initialLayout transition
    // waits for recordPrePass's blit to actually finish writing before this pass reads/writes it.
    VkSubpassDependency deps[2] = {};
    deps[0].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[0].dstSubpass = 0;
    deps[0].srcStageMask = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT;
    deps[0].dstStageMask = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    deps[0].srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    deps[0].dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    deps[1].srcSubpass = VK_SUBPASS_EXTERNAL;
    deps[1].dstSubpass = 0;
    deps[1].srcStageMask = VK_PIPELINE_STAGE_TRANSFER_BIT;
    deps[1].dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    deps[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    deps[1].dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;

    VkSubpassDependency depsAll[3];
    mainPassDependencies(depsAll);   // the shared list (deps above are its first two)
    (void)deps;

    VkAttachmentDescription attachments[] = {color, depth};
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = 2;
    ci.pAttachments = attachments;
    ci.subpassCount = 1;
    ci.pSubpasses = &sub;
    ci.dependencyCount = 3;
    ci.pDependencies = depsAll;

    if (vkCreateRenderPass(device, &ci, nullptr, &renderPassLoad) != VK_SUCCESS)
        throw std::runtime_error("vkCreateRenderPass (load variant) failed.");
}

// ─── Boot render pass (the app's first frames) ────────────────────────────────
// BOOT_LOADER_PLAN.md §3.1. Third variant of the same pass — and, like createRenderPassLoad above,
// it is deliberately built so it can reuse the SAME ctx.framebuffers: render pass compatibility
// only requires matching attachment formats/sample-counts, not matching load/store ops or layouts,
// so there are no boot framebuffers to create and nothing to rebuild when the window resizes.
//
// What differs from createRenderPass():
//   - Color attachment CLEARs (the image has never been written, so there is nothing to load) and
//     the boot screen is the only thing that draws into it. `UIRenderer`'s pipeline sets
//     depthTestEnable = VK_FALSE ("UI always draws on top"), so it is a legal pipeline for a
//     subpass whose depth attachment is never tested against.
//   - Depth is DONT_CARE in both directions — UIRenderer neither tests nor writes depth; the
//     attachment only exists to keep this pass compatible with the shared framebuffers.
//   - The depth attachment is still declared as a SUBPASS attachment, not just listed: an
//     attachment whose initialLayout != finalLayout and that no subpass uses is invalid.
//   - The single dependency is a plain external->0 color-output one (there is no compute work
//     ahead of a boot frame to order against), rather than renderPass's compute->fragment rule.
void VulkanContext::createRenderPassBoot()
{
    VkAttachmentDescription color{};
    color.format = swapFormat;
    color.samples = VK_SAMPLE_COUNT_1_BIT;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
    color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    color.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    color.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    color.finalLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;

    VkAttachmentDescription depth{};
    depth.format = depthFormat;
    depth.samples = VK_SAMPLE_COUNT_1_BIT;
    depth.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depth.storeOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    depth.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depth.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    depth.finalLayout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;

    VkAttachmentReference colorRef{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
    VkAttachmentReference depthRef{1, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL};

    VkSubpassDescription sub{};
    sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
    sub.colorAttachmentCount = 1;
    sub.pColorAttachments = &colorRef;
    sub.pDepthStencilAttachment = &depthRef;

    VkSubpassDependency deps[3];
    mainPassDependencies(deps);

    VkAttachmentDescription attachments[] = {color, depth};
    VkRenderPassCreateInfo ci{VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO};
    ci.attachmentCount = 2;
    ci.pAttachments = attachments;
    ci.subpassCount = 1;
    ci.pSubpasses = &sub;
    ci.dependencyCount = 3;
    ci.pDependencies = deps;

    if (vkCreateRenderPass(device, &ci, nullptr, &renderPassBoot) != VK_SUCCESS)
        throw std::runtime_error("vkCreateRenderPass (boot variant) failed.");
}

// ─── Depth resources ──────────────────────────────────────────────────────────
void VulkanContext::createDepthResources()
{
    createImage(swapExtent.width, swapExtent.height, depthFormat,
                VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT,
                depthImage, depthMemory);

    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = depthImage;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = depthFormat;
    vci.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    if (vkCreateImageView(device, &vci, nullptr, &depthView) != VK_SUCCESS)
        throw std::runtime_error("vkCreateImageView (depth) failed.");
}

void VulkanContext::destroyDepthResources()
{
    if (depthView)
    {
        vkDestroyImageView(device, depthView, nullptr);
        depthView = VK_NULL_HANDLE;
    }
    if (depthImage)
    {
        vkDestroyImage(device, depthImage, nullptr);
        depthImage = VK_NULL_HANDLE;
    }
    if (depthMemory)
    {
        vmaFreeMem(device, depthMemory);
        depthMemory = VK_NULL_HANDLE;
    }
}

// ─── Framebuffers ─────────────────────────────────────────────────────────────
void VulkanContext::createFramebuffers()
{
    framebuffers.resize(swapViews.size());
    for (size_t i = 0; i < swapViews.size(); ++i)
    {
        VkImageView attachments[] = {swapViews[i], depthView};
        VkFramebufferCreateInfo ci{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
        ci.renderPass = renderPass;
        ci.attachmentCount = 2;
        ci.pAttachments = attachments;
        ci.width = swapExtent.width;
        ci.height = swapExtent.height;
        ci.layers = 1;
        if (vkCreateFramebuffer(device, &ci, nullptr, &framebuffers[i]) != VK_SUCCESS)
            throw std::runtime_error("vkCreateFramebuffer failed.");
    }
}

// ─── Command pool & buffer ────────────────────────────────────────────────────
void VulkanContext::createCommandPool()
{
    VkCommandPoolCreateInfo ci{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    ci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    ci.queueFamilyIndex = graphicsFamily;
    if (vkCreateCommandPool(device, &ci, nullptr, &commandPool) != VK_SUCCESS)
        throw std::runtime_error("vkCreateCommandPool failed.");
}

void VulkanContext::createCommandBuffer()
{
    if (const char *e = std::getenv("SATLIGHTSIM_FRAMES_IN_FLIGHT"); e && (e[0] == '1' || e[0] == '2') && e[1] == 0)
        framesInFlight = (uint32_t)(e[0] - '0');
    Log::line("frames in flight: " + std::to_string(framesInFlight));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = commandPool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = kMaxFramesInFlight;
    if (vkAllocateCommandBuffers(device, &ai, slotCmd) != VK_SUCCESS ||
        vkAllocateCommandBuffers(device, &ai, slotUploadCmd) != VK_SUCCESS)
        throw std::runtime_error("vkAllocateCommandBuffers failed.");
    commandBuffer = slotCmd[0];
}

// ─── Sync objects ─────────────────────────────────────────────────────────────
void VulkanContext::createSyncObjects()
{
    VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    fi.flags = VK_FENCE_CREATE_SIGNALED_BIT; // start signaled so first frame doesn't hang

    for (uint32_t s = 0; s < kMaxFramesInFlight; ++s)
        if (vkCreateSemaphore(device, &si, nullptr, &slotAcquire[s]) != VK_SUCCESS ||
            vkCreateFence(device, &fi, nullptr, &slotFence[s]) != VK_SUCCESS)
            throw std::runtime_error("Failed to create sync objects.");
    semImageAvailable = slotAcquire[0];
    fenceFrame = slotFence[0];

    // Create one render-done semaphore per swapchain image.
    semRenderDone.resize(swapImages.size());
    for (auto &sem : semRenderDone)
        if (vkCreateSemaphore(device, &si, nullptr, &sem) != VK_SUCCESS)
            throw std::runtime_error("Failed to create render-done semaphore.");
}

// ─── GPU timestamp query pool ──────────────────────────────────────────────────
void VulkanContext::createQueryPool()
{
    // Opt-out escape hatch. On MoltenVK over a Metal GPU without MTLCounterSamplingPoint
    // support (2015-era AMD/Intel), each vkCmdWriteTimestamp forces a command-encoder split;
    // ~9 per frame can dominate the frame time on that path. SATLIGHTSIM_NO_GPU_TIMERS=1
    // leaves queryPool null, so every writeTimestamp/resetTimestamps/resolveTimestamps call
    // below no-ops and the "GPU FRAME BREAKDOWN" HUD simply reads zero.
    if (const char *e = std::getenv("SATLIGHTSIM_NO_GPU_TIMERS"); e && e[0] == '1')
    {
        Log::line("GPU timestamp queries disabled via SATLIGHTSIM_NO_GPU_TIMERS.");
        return;
    }

    VkPhysicalDeviceProperties props{};
    vkGetPhysicalDeviceProperties(physicalDevice, &props);
    // A zero period means the device reports no usable timestamp resolution;
    // resolveTimestamps() checks this and no-ops rather than dividing by zero.
    timestampPeriodNs = (double)props.limits.timestampPeriod;
    if (timestampPeriodNs <= 0.0)
        return;

    VkQueryPoolCreateInfo qpci{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
    qpci.queryType = VK_QUERY_TYPE_TIMESTAMP;
    qpci.queryCount = kTimestampCount * kMaxFramesInFlight; // one range per frame slot
    if (vkCreateQueryPool(device, &qpci, nullptr, &queryPool) != VK_SUCCESS)
        queryPool = VK_NULL_HANDLE; // profiling is best-effort; app must run without it
}

void VulkanContext::resetTimestamps(VkCommandBuffer cmd)
{
    if (queryPool != VK_NULL_HANDLE)
        vkCmdResetQueryPool(cmd, queryPool, frameSlot * kTimestampCount, kTimestampCount);
}

void VulkanContext::writeTimestamp(VkCommandBuffer cmd, VkPipelineStageFlagBits stage, uint32_t slot)
{
    if (queryPool != VK_NULL_HANDLE)
        vkCmdWriteTimestamp(cmd, stage, queryPool, frameSlot * kTimestampCount + slot);
}

// Called once per frame in App::drawFrame, right after beginFrameSlot(): the slot's fence proves its last
// frame (completedFrame()) has finished, so VK_QUERY_RESULT_WAIT_BIT never actually blocks here.
void VulkanContext::resolveTimestamps()
{
    if (queryPool == VK_NULL_HANDLE)
        return;
    uint64_t raw[kTimestampCount];
    VkResult r = vkGetQueryPoolResults(device, queryPool, frameSlot * kTimestampCount, kTimestampCount,
                                       sizeof(raw), raw, sizeof(uint64_t),
                                       VK_QUERY_RESULT_64_BIT | VK_QUERY_RESULT_WAIT_BIT);
    if (r != VK_SUCCESS)
        return;
    for (uint32_t i = 0; i < kTimestampCount; ++i)
        timestampMs[i] = (double)(raw[i] - raw[0]) * timestampPeriodNs / 1.0e6;
    timestampsReady = true;
}

// ═════════════════════════════════════════════════════════════════════════════
// Helpers
// ═════════════════════════════════════════════════════════════════════════════
VkShaderModule VulkanContext::loadShader(const std::string &path)
{
    // Resolve relative paths against the exe directory so the app can be run from any CWD.
    std::filesystem::path resolved = path;
    if (resolved.is_relative())
        resolved = std::filesystem::path(Paths::exeDir()) / resolved;
    std::ifstream f(resolved, std::ios::ate | std::ios::binary);
    if (!f.is_open())
        throw std::runtime_error("Cannot open shader: " + resolved.string());
    size_t sz = f.tellg();
    std::vector<char> buf(sz);
    f.seekg(0);
    f.read(buf.data(), sz);

    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = sz;
    ci.pCode = reinterpret_cast<const uint32_t *>(buf.data());
    VkShaderModule mod;
    if (vkCreateShaderModule(device, &ci, nullptr, &mod) != VK_SUCCESS)
        throw std::runtime_error("vkCreateShaderModule failed for: " + path);
    return mod;
}

uint32_t VulkanContext::findMemoryType(uint32_t filter, VkMemoryPropertyFlags props)
{
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(physicalDevice, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
        if ((filter & (1 << i)) && (mp.memoryTypes[i].propertyFlags & props) == props)
            return i;
    throw std::runtime_error("Failed to find suitable memory type.");
}

// An allocation's name in VMA's own listing (harness `vram list=`): what it is and who made it.
static void nameAllocation(VmaAllocator a, VmaAllocation m, const std::string &what, const std::source_location &at)
{
    const std::string f = at.file_name();
    const size_t s = f.find_last_of("/\\");
    vmaSetAllocationName(a, m, (f.substr(s == std::string::npos ? 0 : s + 1) + ":" + std::to_string(at.line()) + " " + what).c_str());
}

void VulkanContext::createImageEx(const VkImageCreateInfo &ci, VkImage &img, VmaAllocation &mem, const std::source_location &at)
{
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_UNKNOWN;
    aci.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    // What leaves video memory first when the budget shrinks (another app takes the card): the big maps that are only
    // read, a few texels a pixel, and not what the frame writes and every pass reads. A dedicated allocation each, as a
    // priority belongs to the whole memory object.
    if (vramPriorities && (uint64_t)ci.extent.width * ci.extent.height * ci.extent.depth * ci.arrayLayers >= 512u * 512u)
    {
        const bool written = ci.usage & (VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT
                                         | VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT);
        aci.flags |= VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;
        aci.priority = written ? kVramHot : kVramCold;
    }
    else
        aci.priority = kVramHot;   // (the shared blocks: small, and some of them hot)
    if (vmaCreateImage(allocator, &ci, &aci, &img, &mem, nullptr) != VK_SUCCESS)
        throw std::runtime_error("vmaCreateImage failed.");
    nameAllocation(allocator, mem, std::to_string(ci.extent.width) + "x" + std::to_string(ci.extent.height) + "x" + std::to_string(ci.extent.depth)
                   + " layers " + std::to_string(ci.arrayLayers) + " mips " + std::to_string(ci.mipLevels) + " format " + std::to_string((int)ci.format), at);
}

void VulkanContext::setAllocationPriority(VmaAllocation a, float priority) const
{
    if (!pfnSetDeviceMemoryPriority || !a)
        return;
    VmaAllocationInfo2 info{};
    vmaGetAllocationInfo2(allocator, a, &info);
    if (info.dedicatedMemory && info.allocationInfo.deviceMemory)
        pfnSetDeviceMemoryPriority(device, info.allocationInfo.deviceMemory, std::clamp(priority, 0.0f, 1.0f));
}

void VulkanContext::createImage(uint32_t w, uint32_t h, VkFormat fmt, VkImageUsageFlags usage,
                                VkImage &img, VmaAllocation &mem, uint32_t mipLevels,
                                uint32_t depth, const std::source_location &at)
{
    VkImageCreateInfo ci{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ci.imageType = (depth > 1) ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    ci.format = fmt;
    ci.extent = {w, h, depth};
    ci.mipLevels = mipLevels;
    ci.arrayLayers = 1;
    ci.samples = VK_SAMPLE_COUNT_1_BIT;
    ci.tiling = VK_IMAGE_TILING_OPTIMAL;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    createImageEx(ci, img, mem, at);
}

void VulkanContext::uploadBuffer(VkBuffer dst, VkDeviceSize off, const void *data, VkDeviceSize bytes)
{
    if (bytes == 0)
        return;
    const VkDeviceSize piece = std::min<VkDeviceSize>(bytes, 4u << 20);
    VkBuffer stage = VK_NULL_HANDLE;
    VmaAllocation mem{};
    createBuffer(piece, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, stage, mem);
    void *p = nullptr;
    vmaMapMem(device, mem, 0, piece, 0, &p);
    for (VkDeviceSize at = 0; at < bytes; at += piece)
    {
        const VkDeviceSize n = std::min(piece, bytes - at);
        std::memcpy(p, static_cast<const uint8_t *>(data) + at, (size_t)n);
        VkCommandBuffer cmd = beginOneTimeCommands();
        const VkBufferCopy region{0, off + at, n};
        vkCmdCopyBuffer(cmd, stage, dst, 1, &region);
        endOneTimeCommands(cmd);
    }
    vmaUnmapMem(device, mem);
    vkDestroyBuffer(device, stage, nullptr);
    vmaFreeMem(device, mem, nullptr);
}

bool VulkanContext::loadSlbcTexture(const char *path, SlbcLoaded &out)
{
    out = SlbcLoaded{};
    if (!(bcCompressionSupported || astcCompressionSupported) || !path)
        return false;
    FILE *f = std::fopen(path, "rb");
    if (!f)
        return false;
    slbc::Header hdr{};
    if (std::fread(&hdr, sizeof(hdr), 1, f) != 1 || !slbc::validHeader(hdr))
    {
        std::fclose(f);
        return false;
    }
    VkFormat vkFmt = VK_FORMAT_UNDEFINED;
    if (hdr.format == slbc::kBC7_UNORM)
        vkFmt = VK_FORMAT_BC7_UNORM_BLOCK;
    else if (hdr.format == slbc::kBC7_SRGB)
        vkFmt = VK_FORMAT_BC7_SRGB_BLOCK;
    else if (hdr.format == slbc::kBC4_UNORM)
        vkFmt = VK_FORMAT_BC4_UNORM_BLOCK;
    else if (hdr.format == slbc::kASTC_UNORM)
        vkFmt = VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    else if (hdr.format == slbc::kASTC_SRGB)
        vkFmt = VK_FORMAT_ASTC_4x4_SRGB_BLOCK;
    if (vkFmt == VK_FORMAT_UNDEFINED || !(hdr.format >= slbc::kASTC_UNORM ? astcCompressionSupported : bcCompressionSupported))
    {
        std::fclose(f);
        return false;
    }

    const size_t prevBytes = (size_t)hdr.cpuPreviewW * hdr.cpuPreviewH * hdr.cpuPreviewCh;
    if (prevBytes > 0)
    {
        out.cpuPreview.resize(prevBytes);
        if (std::fread(out.cpuPreview.data(), 1, prevBytes, f) != prevBytes)
        {
            std::fclose(f);
            out = SlbcLoaded{};
            return false;
        }
        out.cpuW = hdr.cpuPreviewW;
        out.cpuH = hdr.cpuPreviewH;
        out.cpuCh = hdr.cpuPreviewCh;
    }

    VkBuffer stageBuf = VK_NULL_HANDLE;
    VmaAllocation stageMem = VK_NULL_HANDLE;
    createBuffer(hdr.bcDataBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                 stageBuf, stageMem);
    void *mapped = nullptr;
    vmaMapMem(device, stageMem, 0, hdr.bcDataBytes, 0, &mapped);
    const bool readOk = std::fread(mapped, 1, (size_t)hdr.bcDataBytes, f) == (size_t)hdr.bcDataBytes;
    std::fclose(f);
    vmaUnmapMem(device, stageMem);
    if (!readOk)
    {
        vkDestroyBuffer(device, stageBuf, nullptr);
        vmaFreeMem(device, stageMem);
        out = SlbcLoaded{};
        return false;
    }

    VkImageCreateInfo ici{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = vkFmt;
    ici.extent = {hdr.width, hdr.height, 1};
    ici.mipLevels = hdr.mips;
    ici.arrayLayers = hdr.layers;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    createImageEx(ici, out.img, out.mem);

    std::vector<VkBufferImageCopy> regions(hdr.mips);
    VkDeviceSize off = 0;
    for (uint32_t m = 0; m < hdr.mips; ++m)
    {
        regions[m] = {};
        regions[m].bufferOffset = off;
        regions[m].imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, hdr.layers};
        regions[m].imageExtent = {std::max(1u, hdr.width >> m), std::max(1u, hdr.height >> m), 1};
        off += slbc::mipLayerBytes(hdr.format, hdr.width, hdr.height, m) * (uint64_t)hdr.layers;
    }

    {
        VkCommandBuffer cmd = beginOneTimeCommands();
        VkImageMemoryBarrier bar{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
        bar.srcQueueFamilyIndex = bar.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        bar.image = out.img;
        bar.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, hdr.mips, 0, hdr.layers};
        bar.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        bar.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        bar.srcAccessMask = 0;
        bar.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &bar);
        vkCmdCopyBufferToImage(cmd, stageBuf, out.img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                               hdr.mips, regions.data());
        bar.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        bar.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        bar.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        bar.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &bar);
        endOneTimeCommands(cmd);
    }

    vkDestroyBuffer(device, stageBuf, nullptr);
    vmaFreeMem(device, stageMem);

    VkImageViewCreateInfo vci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vci.image = out.img;
    vci.viewType = (hdr.layers > 1) ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    vci.format = vkFmt;
    vci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, hdr.mips, 0, hdr.layers};
    if (vkCreateImageView(device, &vci, nullptr, &out.view) != VK_SUCCESS)
        throw std::runtime_error("loadSlbcTexture: vkCreateImageView failed.");

    out.format = vkFmt;
    out.width = hdr.width;
    out.height = hdr.height;
    out.layers = hdr.layers;
    out.mips = hdr.mips;
    return true;
}

void VulkanContext::logVmaStats(const char *tag) const
{
    if (!allocator)
        return;
    VmaTotalStatistics stats{};
    vmaCalculateStatistics(allocator, &stats);
    VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
    vmaGetHeapBudgets(allocator, budgets);
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(physicalDevice, &mp);
    uint64_t devAllocBytes = 0, devBlockBytes = 0, devBudgetBytes = 0, devUsageBytes = 0;
    uint64_t sysAllocBytes = 0;
    for (uint32_t i = 0; i < mp.memoryHeapCount; ++i)
    {
        if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
        {
            devAllocBytes += budgets[i].statistics.allocationBytes;
            devBlockBytes += budgets[i].statistics.blockBytes;
            devUsageBytes += budgets[i].usage;
            devBudgetBytes += budgets[i].budget;
        }
        else
        {
            sysAllocBytes += budgets[i].statistics.allocationBytes;
        }
    }
    auto toMB = [](uint64_t b) { return (double)b / (1024.0 * 1024.0); };
    std::ostringstream oss;
    oss.setf(std::ios::fixed);
    oss.precision(1);
    oss << "VMA[" << (tag ? tag : "") << "]: "
        << stats.total.statistics.allocationCount << " allocs in "
        << stats.total.statistics.blockCount << " Vulkan blocks | "
        << "VRAM alloc=" << toMB(devAllocBytes) << " MB, blocks=" << toMB(devBlockBytes) << " MB";
    if (memoryBudgetSupported)
        oss << ", OS usage=" << toMB(devUsageBytes) << "/" << toMB(devBudgetBytes) << " MB";
    oss << " | host alloc=" << toMB(sysAllocBytes) << " MB";
    Log::line(oss.str());
}

VulkanContext::DeviceLocalBudget VulkanContext::deviceLocalBudget() const
{
    DeviceLocalBudget out;
    if (!allocator)
        return out;
    VmaBudget budgets[VK_MAX_MEMORY_HEAPS]{};
    vmaGetHeapBudgets(allocator, budgets);
    VkPhysicalDeviceMemoryProperties mp{};
    vkGetPhysicalDeviceMemoryProperties(physicalDevice, &mp);
    for (uint32_t i = 0; i < mp.memoryHeapCount; ++i)
        if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)
        {
            out.vmaBytes += budgets[i].statistics.allocationBytes;
            out.vmaBlockBytes += budgets[i].statistics.blockBytes;
            if (memoryBudgetSupported)
            {
                out.usage += budgets[i].usage;
                out.budget += budgets[i].budget;
            }
        }
    return out;
}

// Linear-filtered vkCmdBlitImage is NOT guaranteed for every format: it requires the source
// format to advertise VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT for its tiling. Desktop
// drivers support it for every format this project blits, but the spec allows otherwise and the
// result of ignoring it is undefined behaviour, not a clean error — so callers pick their filter
// through here. Results are cached: this is called per texture upload and per scaled frame.
VkFilter VulkanContext::bestBlitFilter(VkFormat fmt) const
{
    static std::map<VkFormat, VkFilter> cache;
    if (auto it = cache.find(fmt); it != cache.end())
        return it->second;

    VkFormatProperties props{};
    vkGetPhysicalDeviceFormatProperties(physicalDevice, fmt, &props);
    const bool linear =
        (props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT) != 0;
    if (!linear)
    {
        std::ostringstream oss;
        oss << "WARN: format " << (int)fmt << " does not support linear blit filtering; "
            << "falling back to NEAREST (mipmaps and scaled-resolution upscale will look coarser).";
        Log::line(oss.str());
    }
    VkFilter f = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    cache[fmt] = f;
    return f;
}

void VulkanContext::generateMipmaps(VkCommandBuffer cmd, VkImage img, VkFormat fmt,
                                     uint32_t w, uint32_t h, uint32_t mipLevels)
{
    const VkFilter blitFilter = bestBlitFilter(fmt);
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.image = img;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b.subresourceRange.baseArrayLayer = 0;
    b.subresourceRange.layerCount = 1;
    b.subresourceRange.levelCount = 1;

    int32_t mipW = (int32_t)w;
    int32_t mipH = (int32_t)h;

    for (uint32_t i = 1; i < mipLevels; ++i) {
        // Transition previous mip TRANSFER_DST → TRANSFER_SRC
        b.subresourceRange.baseMipLevel = i - 1;
        b.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        b.newLayout     = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        b.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &b);

        // Blit mip i-1 → mip i
        int32_t nextW = mipW > 1 ? mipW / 2 : 1;
        int32_t nextH = mipH > 1 ? mipH / 2 : 1;
        VkImageBlit blit{};
        blit.srcOffsets[0] = {0, 0, 0};
        blit.srcOffsets[1] = {mipW, mipH, 1};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i - 1, 0, 1};
        blit.dstOffsets[0] = {0, 0, 0};
        blit.dstOffsets[1] = {nextW, nextH, 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, i, 0, 1};
        vkCmdBlitImage(cmd,
            img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &blit, blitFilter);

        // Transition previous mip TRANSFER_SRC → SHADER_READ_ONLY
        b.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        b.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
        b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
        vkCmdPipelineBarrier(cmd,
            VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &b);

        mipW = nextW;
        mipH = nextH;
    }

    // Transition the last mip TRANSFER_DST → SHADER_READ_ONLY
    b.subresourceRange.baseMipLevel = mipLevels - 1;
    b.oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd,
        VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &b);
}

void VulkanContext::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage,
                                 VkMemoryPropertyFlags props, VkBuffer &buf, VmaAllocation &mem, const std::source_location &at)
{
    VkBufferCreateInfo ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    ci.size = size;
    ci.usage = usage;
    ci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo aci{};
    aci.usage = VMA_MEMORY_USAGE_UNKNOWN;
    aci.requiredFlags = props;
    if (props & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT)
        aci.flags |= VMA_ALLOCATION_CREATE_MAPPED_BIT;
    if (vramPriorities && (props & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) && size >= 1024u * 1024u)
        aci.flags |= VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT;   // (its own priority: createImageEx)
    // (A buffer a shader writes is the frame's own: under pressure the orbit buffers in system memory cost 14 ms.)
    aci.priority = (usage & VK_BUFFER_USAGE_STORAGE_BUFFER_BIT) ? kVramHot : kVramMid;
    if (vmaCreateBuffer(allocator, &ci, &aci, &buf, &mem, nullptr) != VK_SUCCESS)
        throw std::runtime_error("vmaCreateBuffer failed.");
    nameAllocation(allocator, mem, "buffer", at);
}

VkCommandBuffer VulkanContext::beginOneTimeCommands()
{
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool = commandPool;
    ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VkCommandBuffer cmd;
    vkAllocateCommandBuffers(device, &ai, &cmd);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    return cmd;
}

void VulkanContext::endOneTimeCommands(VkCommandBuffer cmd)
{
    ++frameStats.oneTimeSubmits;
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    vkQueueSubmit(graphicsQueue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(graphicsQueue);
    vkFreeCommandBuffers(device, commandPool, 1, &cmd);
}

void VulkanContext::imageBarrier(VkCommandBuffer cmd, VkImage image,
                                 VkAccessFlags srcAccess, VkAccessFlags dstAccess,
                                 VkImageLayout oldLayout, VkImageLayout newLayout,
                                 VkPipelineStageFlags srcStage, VkPipelineStageFlags dstStage)
{
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = srcAccess;
    b.dstAccessMask = dstAccess;
    b.oldLayout = oldLayout;
    b.newLayout = newLayout;
    b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, srcStage, dstStage, 0, 0, nullptr, 0, nullptr, 1, &b);
}

// ═════════════════════════════════════════════════════════════════════════════
// Frames in flight (2026-10-25) — see the header's "Commands & sync" comment.
// ═════════════════════════════════════════════════════════════════════════════
bool VulkanContext::beginFrameSlot()
{
    ++frameIndex;
    frameSlot = (uint32_t)((frameIndex - 1) % framesInFlight);
    vkWaitForFences(device, 1, &slotFence[frameSlot], VK_TRUE, UINT64_MAX);
    commandBuffer = slotCmd[frameSlot];
    fenceFrame = slotFence[frameSlot];
    semImageAvailable = slotAcquire[frameSlot];
    // Buffers handed to deferDestroy while an older frame could still use them.
    const uint64_t done = completedFrame();
    for (size_t i = 0; i < deferred_.size();)
    {
        if (deferred_[i].frame <= done)
        {
            if (deferred_[i].buf)
                vkDestroyBuffer(device, deferred_[i].buf, nullptr);
            if (deferred_[i].mem)
                vmaFreeMem(device, deferred_[i].mem);
            deferred_[i] = deferred_.back();
            deferred_.pop_back();
        }
        else
            ++i;
    }
    for (Readback &r : readbacks_)
        if (r.live && r.user)
            *r.user = r.map[frameSlot];
    // (A phone gives back a chunk that 240 of the slot's frames did not need: it is program memory there.)
    std::vector<StageChunk> &chunks = stage_[frameSlot];
    for (size_t i = 0; i < chunks.size();)
    {
        StageChunk &c = chunks[i];
        c.idle = c.used ? 0 : c.idle + 1;
        c.used = 0;
        if (phone::active() && c.idle > 240)
        {
            vmaUnmapMem(device, c.mem);
            vkDestroyBuffer(device, c.buf, nullptr);
            vmaFreeMem(device, c.mem);
            c = chunks.back();
            chunks.pop_back();
        }
        else
            ++i;
    }
    pointSlotted();
    frameStatsLast = frameStats;
    frameStats = FrameStats{};
    return slotSubmitted[frameSlot];
}

void VulkanContext::drainFrames()
{
    if (device == VK_NULL_HANDLE)
        return;
    ++frameStats.drains;
    vkDeviceWaitIdle(device);
}

void VulkanContext::beforeDescriptorWrite()
{
    ++frameStats.descWrites;
    if (framesInFlight > 1 && frameIndex > 0)
        drainFrames();
}

void VulkanContext::beginFrameGpu(VkCommandBuffer cmd)
{
    if (framesInFlight <= 1)
        return;
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0,
                         nullptr, 0, nullptr);
}

void VulkanContext::ensureRing(uint32_t slot, VkDeviceSize bytes)
{
    Ring &r = ring_[slot];
#ifdef __EMSCRIPTEN__
    // The start's first frames fill a ring of ten times what a frame needs later: given back (it is program memory here).
    const VkDeviceSize least = phone::active() ? 2u << 20 : 8u << 20;
    r.big = r.cap > least && bytes * 4 < r.cap ? r.big + 1 : 0;
    if (r.cap >= bytes && r.buf && r.big < 120)
        return;
    r.big = 0;
#else
    if (r.cap >= bytes && r.buf)
        return;
#endif
    // The slot's last frame has finished (beginFrameSlot waited for it), so its ring can be replaced now.
    FPROF_SCOPE("uploads.ring");
    if (r.buf)
    {
        vmaUnmapMem(device, r.mem);
        vkDestroyBuffer(device, r.buf, nullptr);
        vmaFreeMem(device, r.mem);
    }
#ifdef __EMSCRIPTEN__
    r.cap = std::max<VkDeviceSize>(least, bytes > (16u << 20) ? bytes : bytes + bytes / 2);
#else
    r.cap = std::max<VkDeviceSize>(8u << 20, bytes + bytes / 2);
#endif
    createBuffer(r.cap, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, r.buf, r.mem);
    void *p = nullptr;
    vmaMapMem(device, r.mem, 0, VK_WHOLE_SIZE, 0, &p);
    r.map = static_cast<uint8_t *>(p);
}

VkCommandBuffer VulkanContext::recordFrameUploads()
{
    const bool shadows = framesInFlight > 1;
    // Merge each mirror's dirty ranges (sorted, overlapping or touching joined) and size the ring.
    VkDeviceSize total = 0;
    for (const Patch &p : patches_)
        if (p.data != SIZE_MAX)
            total += (p.len + 15) & ~(VkDeviceSize)15;
    if (shadows)
        for (Mirror &m : mirrors_)
        {
            if (m.mapped)
                continue;
            if (m.whole)
            {
                m.dirty.assign(1, {0, m.size});
            }
            else if (m.dirty.size() > 1)
            {
                std::sort(m.dirty.begin(), m.dirty.end());
                size_t o = 0;
                for (size_t i = 1; i < m.dirty.size(); ++i)
                {
                    if (m.dirty[i].first <= m.dirty[o].second)
                        m.dirty[o].second = std::max(m.dirty[o].second, m.dirty[i].second);
                    else
                        m.dirty[++o] = m.dirty[i];
                }
                m.dirty.resize(o + 1);
            }
            for (auto &d : m.dirty)
                total += (d.second - d.first + 15) & ~(VkDeviceSize)15;
        }
    if (patches_.empty() && total == 0)
        return VK_NULL_HANDLE;

    ensureRing(frameSlot, total);
    Ring &r = ring_[frameSlot];
    VkCommandBuffer cmd = slotUploadCmd[frameSlot];
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &bi);
    beginFrameGpu(cmd); // the copies may overwrite what the previous frame still reads
    VkDeviceSize at = 0;
    for (const Patch &p : patches_)
    {
        if (p.data == SIZE_MAX)
        {
            vkCmdFillBuffer(cmd, p.dst, p.off, p.len, p.fill);
            continue;
        }
        std::memcpy(r.map + at, patchData_.data() + p.data, (size_t)p.len);
        VkBufferCopy c{at, p.off, p.len};
        vkCmdCopyBuffer(cmd, r.buf, p.dst, 1, &c);
        at += (p.len + 15) & ~(VkDeviceSize)15;
        frameStats.patchBytes += p.len;
        ++frameStats.copies;
    }
    std::vector<VkBufferCopy> regions;
    if (shadows)
        for (Mirror &m : mirrors_)
        {
            if (m.mapped || m.dirty.empty())
                continue;
            regions.clear();
            for (auto &d : m.dirty)
            {
                if (d.first >= m.size)
                    continue;
                const VkDeviceSize len = std::min(d.second, m.size) - d.first;
                if (len == 0)
                    continue;
                std::memcpy(r.map + at, m.shadow + d.first, (size_t)len);
                regions.push_back({at, d.first, len});
                at += (len + 15) & ~(VkDeviceSize)15;
                frameStats.uploadBytes += len;
            }
            if (!regions.empty())
            {
                vkCmdCopyBuffer(cmd, r.buf, m.dst, (uint32_t)regions.size(), regions.data());
                frameStats.copies += regions.size();
            }
            m.dirty.clear();
        }
    patches_.clear();
    patchData_.clear();
    VkMemoryBarrier mb{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    mb.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    mb.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 1, &mb, 0, nullptr,
                         0, nullptr);
    vkEndCommandBuffer(cmd);
    return cmd;
}

void *VulkanContext::mirrorUpload(VkBuffer dst, VmaAllocation mem, VkDeviceSize size, bool whole, const char *name)
{
    Mirror m;
    m.dst = dst;
    m.mem = mem;
    m.size = size;
    m.whole = whole;
    m.name = name ? name : "";
    void *p = nullptr;
    if (framesInFlight <= 1)
    {
        // One frame in flight: the CPU writes the mapped memory itself, as before.
        if (vmaMapMem(device, mem, 0, size, 0, &p) != VK_SUCCESS)
            throw std::runtime_error("mirrorUpload: vmaMapMem failed (" + m.name + ")");
        m.mapped = true;
        m.shadow = static_cast<uint8_t *>(p);
    }
    else
    {
        m.shadow = static_cast<uint8_t *>(std::calloc((size_t)size, 1));
        if (!m.shadow)
            throw std::runtime_error("mirrorUpload: out of memory (" + m.name + ")");
        p = m.shadow;
    }
    mirrors_.push_back(std::move(m));
    return p;
}

void VulkanContext::mirrorDirty(const void *base, VkDeviceSize off, VkDeviceSize len)
{
    if (framesInFlight <= 1 || len == 0)
        return;
    for (Mirror &m : mirrors_)
        if (m.shadow == base)
        {
            if (!m.whole)
                m.dirty.push_back({off, off + len});
            return;
        }
}

void VulkanContext::mirrorDirtyAll(const void *base)
{
    for (Mirror &m : mirrors_)
        if (m.shadow == base)
        {
            mirrorDirty(base, 0, m.size);
            return;
        }
}

void VulkanContext::mirrorForget(const void *base)
{
    for (size_t i = 0; i < mirrors_.size(); ++i)
        if (mirrors_[i].shadow == base)
        {
            if (mirrors_[i].mapped)
                vmaUnmapMem(device, mirrors_[i].mem);
            else
                std::free(mirrors_[i].shadow);
            mirrors_.erase(mirrors_.begin() + (long)i);
            return;
        }
}

void VulkanContext::uploadPatch(VkBuffer dst, VkDeviceSize off, const void *data, VkDeviceSize len)
{
    if (!dst || len == 0)
        return;
    Patch p{dst, off, len, patchData_.size(), 0};
    patchData_.insert(patchData_.end(), static_cast<const uint8_t *>(data), static_cast<const uint8_t *>(data) + len);
    patches_.push_back(p);
}

VulkanContext::StagingAlloc VulkanContext::stagingAlloc(VkDeviceSize bytes)
{
    bytes = (bytes + 15) & ~(VkDeviceSize)15;
    std::vector<StageChunk> &chunks = stage_[frameSlot];
    for (StageChunk &c : chunks)
        if (c.cap - c.used >= bytes)
        {
            StagingAlloc a{c.buf, c.used, c.map + c.used};
            c.used += bytes;
            return a;
        }
    // A new chunk (earlier ones may already be referenced by this frame's commands, so none is replaced).
    StageChunk c;
    c.cap = std::max<VkDeviceSize>(phone::active() ? 1u << 20 : 4u << 20, bytes);
    createBuffer(c.cap, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                 VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, c.buf, c.mem);
    void *p = nullptr;
    vmaMapMem(device, c.mem, 0, VK_WHOLE_SIZE, 0, &p);
    c.map = static_cast<uint8_t *>(p);
    c.used = bytes;
    chunks.push_back(c);
    return StagingAlloc{c.buf, 0, c.map};
}

void VulkanContext::uploadFill(VkBuffer dst, VkDeviceSize off, VkDeviceSize len, uint32_t value)
{
    if (!dst || len == 0)
        return;
    patches_.push_back(Patch{dst, off, len, SIZE_MAX, value});
}

int VulkanContext::readbackCreate(VkDeviceSize size, void **userPtr, const char *name)
{
    if (hostReadMemType_ == UINT32_MAX)
    {
        // HOST_CACHED: the CPU's reads go through its caches (an uncached, write-combined mapping makes every
        // read a bus transaction). Coherent too, so no invalidate is needed.
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(physicalDevice, &mp);
        const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT |
                                           VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        for (uint32_t i = 0; i < mp.memoryTypeCount && hostReadMemType_ == UINT32_MAX; ++i)
            if ((mp.memoryTypes[i].propertyFlags & want) == want)
                hostReadMemType_ = i;
        if (hostReadMemType_ == UINT32_MAX)
            hostReadMemType_ = UINT32_MAX - 1; // none: plain host-visible coherent
    }
    Readback r;
    r.size = size;
    r.user = userPtr;
    r.live = true;
    r.name = name ? name : "";
    for (uint32_t s = 0; s < framesInFlight; ++s)
    {
        VkMemoryPropertyFlags props = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        if (hostReadMemType_ < UINT32_MAX - 1)
            props |= VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
        createBuffer(size, VK_BUFFER_USAGE_TRANSFER_DST_BIT, props, r.buf[s], r.mem[s]);
        if (name)
            vmaSetAllocationName(allocator, r.mem[s], (std::string("readback ") + name).c_str());
        vmaMapMem(device, r.mem[s], 0, VK_WHOLE_SIZE, 0, &r.map[s]);
        std::memset(r.map[s], 0, (size_t)size);
    }
    if (userPtr)
        *userPtr = r.map[frameSlot < framesInFlight ? frameSlot : 0];
    for (size_t i = 0; i < readbacks_.size(); ++i)
        if (!readbacks_[i].live)
        {
            readbacks_[i] = std::move(r);
            return (int)i;
        }
    readbacks_.push_back(std::move(r));
    return (int)readbacks_.size() - 1;
}

VkBuffer VulkanContext::readbackBuffer(int id) const
{
    return (id >= 0 && id < (int)readbacks_.size()) ? readbacks_[(size_t)id].buf[frameSlot] : VK_NULL_HANDLE;
}

void *VulkanContext::readbackData(int id) const
{
    return (id >= 0 && id < (int)readbacks_.size()) ? readbacks_[(size_t)id].map[frameSlot] : nullptr;
}

void VulkanContext::readbackDestroy(int id)
{
    if (id < 0 || id >= (int)readbacks_.size() || !readbacks_[(size_t)id].live)
        return;
    Readback &r = readbacks_[(size_t)id];
    for (uint32_t s = 0; s < kMaxFramesInFlight; ++s)
        if (r.buf[s])
        {
            vmaUnmapMem(device, r.mem[s]);
            deferDestroy(r.buf[s], r.mem[s]);
        }
    if (r.user)
        *r.user = nullptr;
    r = Readback{};
}

void VulkanContext::slotted(VkBuffer *bufVar, VmaAllocation *memVar, void **mapVar, VkDeviceSize size,
                            VkBufferUsageFlags usage, VkMemoryPropertyFlags props, const char *name)
{
    Slotted s;
    s.bufVar = bufVar;
    s.memVar = memVar;
    s.mapVar = mapVar;
    if (props & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
    {
        // A host copy of GPU results: cached when the device has such memory, else plain host-visible.
        VkPhysicalDeviceMemoryProperties mp;
        vkGetPhysicalDeviceMemoryProperties(physicalDevice, &mp);
        bool have = false;
        for (uint32_t i = 0; i < mp.memoryTypeCount; ++i)
            have = have || (mp.memoryTypes[i].propertyFlags & props) == props;
        if (!have)
            props &= ~VK_MEMORY_PROPERTY_HOST_CACHED_BIT;
    }
    for (uint32_t k = 0; k < framesInFlight; ++k)
    {
        createBuffer(size, usage, props, s.buf[k], s.mem[k]);
        if (name)
            vmaSetAllocationName(allocator, s.mem[k], (std::string("slotted ") + name).c_str());
        if (mapVar && (props & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT))
        {
            if (vmaMapMem(device, s.mem[k], 0, VK_WHOLE_SIZE, 0, &s.map[k]) != VK_SUCCESS)
                throw std::runtime_error(std::string("slotted: vmaMapMem failed (") + (name ? name : "") + ")");
            std::memset(s.map[k], 0, (size_t)size);
        }
    }
    slotted_.push_back(s);
    pointSlotted();
}

void VulkanContext::slottedDestroy(VkBuffer *bufVar)
{
    for (size_t i = 0; i < slotted_.size(); ++i)
        if (slotted_[i].bufVar == bufVar)
        {
            Slotted &s = slotted_[i];
            for (uint32_t k = 0; k < kMaxFramesInFlight; ++k)
                if (s.buf[k])
                {
                    if (s.map[k])
                        vmaUnmapMem(device, s.mem[k]);
                    deferDestroy(s.buf[k], s.mem[k]);
                }
            *s.bufVar = VK_NULL_HANDLE;
            if (s.memVar)
                *s.memVar = VK_NULL_HANDLE;
            if (s.mapVar)
                *s.mapVar = nullptr;
            slotted_.erase(slotted_.begin() + (long)i);
            return;
        }
}

void VulkanContext::pointSlotted()
{
    const uint32_t k = frameSlot < framesInFlight ? frameSlot : 0;
    for (Slotted &s : slotted_)
    {
        *s.bufVar = s.buf[k];
        if (s.memVar)
            *s.memVar = s.mem[k];
        if (s.mapVar)
            *s.mapVar = s.map[k];
    }
}

void VulkanContext::deferDestroy(VkBuffer buf, VmaAllocation mem)
{
    if (!buf && !mem)
        return;
    deferred_.push_back({buf, mem, frameIndex});
}

void VulkanContext::destroyFrameResources()
{
    for (Deferred &d : deferred_)
    {
        if (d.buf)
            vkDestroyBuffer(device, d.buf, nullptr);
        if (d.mem)
            vmaFreeMem(device, d.mem);
    }
    deferred_.clear();
    for (Ring &r : ring_)
        if (r.buf)
        {
            vmaUnmapMem(device, r.mem);
            vkDestroyBuffer(device, r.buf, nullptr);
            vmaFreeMem(device, r.mem);
            r = Ring{};
        }
    for (auto &chunks : stage_)
    {
        for (StageChunk &c : chunks)
        {
            vkDestroyBuffer(device, c.buf, nullptr);
            vmaFreeMem(device, c.mem);
        }
        chunks.clear();
    }
    for (Slotted &s : slotted_)
        for (uint32_t k = 0; k < kMaxFramesInFlight; ++k)
            if (s.buf[k])
            {
                vkDestroyBuffer(device, s.buf[k], nullptr);
                vmaFreeMem(device, s.mem[k]);
            }
    slotted_.clear();
    for (Readback &r : readbacks_)
        for (uint32_t s = 0; s < kMaxFramesInFlight; ++s)
            if (r.buf[s])
            {
                vkDestroyBuffer(device, r.buf[s], nullptr);
                vmaFreeMem(device, r.mem[s]);
            }
    readbacks_.clear();
    for (Mirror &m : mirrors_)
        if (!m.mapped)
            std::free(m.shadow);
    mirrors_.clear();
}
