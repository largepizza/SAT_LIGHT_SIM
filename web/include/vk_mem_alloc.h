#pragma once
// Web build only: the few VulkanMemoryAllocator entry points VulkanContext uses, implemented by web/vkwgpu
// (WebGPU owns its memory, so there is nothing to sub-allocate). Same names and shapes as VMA 3.3.
#include <vulkan/vulkan.h>

typedef struct VmaAllocation_T *VmaAllocation;
typedef struct VmaAllocator_T *VmaAllocator;

typedef VkFlags VmaAllocationCreateFlags;
typedef VkFlags VmaAllocatorCreateFlags;
enum VmaAllocationCreateFlagBits
{
    VMA_ALLOCATION_CREATE_DEDICATED_MEMORY_BIT = 0x1,
    VMA_ALLOCATION_CREATE_MAPPED_BIT = 0x4,
};
enum VmaAllocatorCreateFlagBits
{
    VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT = 0x8,
    VMA_ALLOCATOR_CREATE_EXT_MEMORY_PRIORITY_BIT = 0x40,
};
enum VmaMemoryUsage
{
    VMA_MEMORY_USAGE_UNKNOWN = 0,
    VMA_MEMORY_USAGE_AUTO = 7,
};

struct VmaVulkanFunctions;
struct VmaAllocatorCreateInfo
{
    VmaAllocatorCreateFlags flags;
    VkPhysicalDevice physicalDevice;
    VkDevice device;
    VkDeviceSize preferredLargeHeapBlockSize;
    const VkAllocationCallbacks *pAllocationCallbacks;
    const void *pDeviceMemoryCallbacks;
    const VkDeviceSize *pHeapSizeLimit;
    const VmaVulkanFunctions *pVulkanFunctions;
    VkInstance instance;
    uint32_t vulkanApiVersion;
};
struct VmaAllocationCreateInfo
{
    VmaAllocationCreateFlags flags;
    VmaMemoryUsage usage;
    VkMemoryPropertyFlags requiredFlags;
    VkMemoryPropertyFlags preferredFlags;
    uint32_t memoryTypeBits;
    void *pool;
    void *pUserData;
    float priority;
};
struct VmaAllocationInfo
{
    uint32_t memoryType;
    VkDeviceMemory deviceMemory;
    VkDeviceSize offset;
    VkDeviceSize size;
    void *pMappedData;
    void *pUserData;
    const char *pName;
};
struct VmaAllocationInfo2
{
    VmaAllocationInfo allocationInfo;
    VkDeviceSize blockSize;
    VkBool32 dedicatedMemory;
};
struct VmaStatistics
{
    uint32_t blockCount;
    uint32_t allocationCount;
    VkDeviceSize blockBytes;
    VkDeviceSize allocationBytes;
};
struct VmaDetailedStatistics
{
    VmaStatistics statistics;
    uint32_t unusedRangeCount;
    VkDeviceSize allocationSizeMin, allocationSizeMax, unusedRangeSizeMin, unusedRangeSizeMax;
};
struct VmaTotalStatistics
{
    VmaDetailedStatistics memoryType[VK_MAX_MEMORY_TYPES];
    VmaDetailedStatistics memoryHeap[VK_MAX_MEMORY_HEAPS];
    VmaDetailedStatistics total;
};
struct VmaBudget
{
    VmaStatistics statistics;
    VkDeviceSize usage;
    VkDeviceSize budget;
};

extern "C" {
// How many times a texture of this size is halved to fit the browser's limit (0 on every GPU with 16384).
uint32_t vkw_texture_shrink(uint32_t w, uint32_t h);
VkResult vmaCreateAllocator(const VmaAllocatorCreateInfo *ci, VmaAllocator *out);
void vmaDestroyAllocator(VmaAllocator a);
VkResult vmaCreateBuffer(VmaAllocator a, const VkBufferCreateInfo *ci, const VmaAllocationCreateInfo *aci, VkBuffer *buf,
                         VmaAllocation *mem, VmaAllocationInfo *info);
VkResult vmaCreateImage(VmaAllocator a, const VkImageCreateInfo *ci, const VmaAllocationCreateInfo *aci, VkImage *img,
                        VmaAllocation *mem, VmaAllocationInfo *info);
void vmaFreeMemory(VmaAllocator a, VmaAllocation mem);
void vmaGetAllocationInfo(VmaAllocator a, VmaAllocation mem, VmaAllocationInfo *info);
void vmaSetAllocationName(VmaAllocator, VmaAllocation, const char *);
void vmaGetAllocationInfo2(VmaAllocator a, VmaAllocation mem, VmaAllocationInfo2 *info);
VkResult vmaMapMemory(VmaAllocator a, VmaAllocation mem, void **p);
VkResult vmaInvalidateAllocation(VmaAllocator a, VmaAllocation mem, VkDeviceSize off, VkDeviceSize size);
void vmaCalculateStatistics(VmaAllocator a, VmaTotalStatistics *out);
void vmaGetHeapBudgets(VmaAllocator a, VmaBudget *out);
}
