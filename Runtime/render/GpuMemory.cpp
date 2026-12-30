#include "render/VulkanContext.h"

#define VMA_IMPLEMENTATION
#ifdef _MSC_VER
#pragma warning(push, 0)
#pragma warning(disable : 4189 4100 4127 4324 4505)
#endif
#include <vk_mem_alloc.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <array>
#include <iostream>

void VulkanContext::createAllocator() {
    VmaVulkanFunctions functions{};
    functions.vkGetInstanceProcAddr = vkGetInstanceProcAddr;
    functions.vkGetDeviceProcAddr   = vkGetDeviceProcAddr;
    VmaAllocatorCreateInfo info{};
    info.instance         = instance;
    info.physicalDevice   = physicalDevice;
    info.device           = device;
    info.vulkanApiVersion = VK_API_VERSION_1_3;
    info.pVulkanFunctions = &functions;
    info.preferredLargeHeapBlockSize = 64ull << 20;  // instead of 256 MB: large images get their own allocation anyway
    VK_CHECK(vmaCreateAllocator(&info, &allocator));
}

void VulkanContext::destroyAllocator() {
    if (!allocator) return;
    const GpuMemoryUse left = memoryUse();
    if (left.allocations) std::cerr << "GPU memory leak: " << left.allocations << " allocations, " << left.used << " bytes\n";
    vmaDestroyAllocator(allocator);
    allocator = nullptr;
}

GpuMemoryUse VulkanContext::memoryUse() const {
    // What the allocator keeps count of anyway: this is asked for in every frame.
    const VkPhysicalDeviceMemoryProperties* memory = nullptr;
    vmaGetMemoryProperties(allocator, &memory);
    std::array<VmaBudget, VK_MAX_MEMORY_HEAPS> heaps{};
    vmaGetHeapBudgets(allocator, heaps.data());
    GpuMemoryUse use;
    for (uint32_t i = 0; i < memory->memoryHeapCount; ++i) {
        use.allocations += heaps[i].statistics.allocationCount;
        use.used += heaps[i].statistics.allocationBytes;
        use.reserved += heaps[i].statistics.blockBytes;
    }
    return use;
}

GpuBuffer VulkanContext::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, Memory memory) const {
    GpuBuffer          b;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = b.size = size;
    bi.usage = usage;
    VmaAllocationCreateInfo ai{};
    ai.usage = memory == Memory::Upload ? VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE : VMA_MEMORY_USAGE_AUTO;
    if (memory == Memory::Staging) ai.usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
    if (memory == Memory::Upload || memory == Memory::Staging) ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    if (memory == Memory::Readback) ai.flags = VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT | VMA_ALLOCATION_CREATE_MAPPED_BIT;
    if (memory != Memory::Gpu) ai.requiredFlags = VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VmaAllocationInfo result{};
    VK_CHECK(vmaCreateBuffer(allocator, &bi, &ai, &b.buffer, &b.memory, &result));
    b.mapped = static_cast<uint8_t*>(result.pMappedData);
    return b;
}

GpuImage VulkanContext::createImage(const VkImageCreateInfo& info, VkImageAspectFlags aspect, bool array) const {
    GpuImage                img;
    VmaAllocationCreateInfo ai{};
    ai.usage = VMA_MEMORY_USAGE_AUTO;
    VK_CHECK(vmaCreateImage(allocator, &info, &ai, &img.image, &img.memory, nullptr));
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image            = img.image;
    vi.viewType         = array || info.arrayLayers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : info.imageType == VK_IMAGE_TYPE_3D ? VK_IMAGE_VIEW_TYPE_3D : VK_IMAGE_VIEW_TYPE_2D;
    vi.format           = info.format;
    vi.subresourceRange = {aspect, 0, info.mipLevels, 0, info.arrayLayers};
    VK_CHECK(vkCreateImageView(device, &vi, nullptr, &img.view));
    return img;
}

void VulkanContext::destroy(GpuBuffer& b) const {
    vmaDestroyBuffer(allocator, b.buffer, b.memory);
    b = {};
}

void VulkanContext::destroy(GpuImage& img) const {
    vkDestroyImageView(device, img.view, nullptr);
    vmaDestroyImage(allocator, img.image, img.memory);
    img = {};
}
