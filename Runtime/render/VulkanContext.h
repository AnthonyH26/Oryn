#pragma once

#include "render/VkCommon.h"

#include <string>

class Window;
typedef struct VmaAllocator_T*  VmaAllocator;
typedef struct VmaAllocation_T* VmaAllocation;

struct GpuBuffer {
    VkBuffer      buffer = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    VkDeviceSize  size   = 0;
    uint8_t*      mapped = nullptr;
};

struct GpuImage {
    VkImage       image  = VK_NULL_HANDLE;
    VmaAllocation memory = nullptr;
    VkImageView   view   = VK_NULL_HANDLE;
};

struct GpuMemoryUse {
    uint32_t     allocations = 0;
    VkDeviceSize used = 0, reserved = 0;
};

// Gpu: fastest for the GPU, filled by copying. Upload: written by the CPU and read by the GPU every frame, in GPU memory
// if possible. Staging: to copy from. Readback: written by the GPU, read by the CPU.
enum class Memory { Gpu, Upload, Staging, Readback };

// Owns the core Vulkan objects: instance, surface, physical/logical device, queue and memory.
class VulkanContext {
public:
    explicit VulkanContext(Window& window);
    ~VulkanContext();

    VulkanContext(const VulkanContext&) = delete;
    VulkanContext& operator=(const VulkanContext&) = delete;

    GpuBuffer    createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, Memory memory) const;
    GpuImage     createImage(const VkImageCreateInfo& info, VkImageAspectFlags aspect, bool array = false) const;  // with a view of all of it; array: also if it has only one layer
    void         destroy(GpuBuffer& buffer) const;  // empty ones are ignored
    void         destroy(GpuImage& image) const;
    GpuMemoryUse memoryUse() const;

    VkInstance       instance       = VK_NULL_HANDLE;
    VkSurfaceKHR     surface        = VK_NULL_HANDLE;
    VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
    VkDevice         device         = VK_NULL_HANDLE;
    VkQueue          queue          = VK_NULL_HANDLE;  // graphics + present
    uint32_t         queueFamily    = 0;
    VmaAllocator     allocator      = nullptr;
    VkPipelineCache  pipelineCache  = VK_NULL_HANDLE;  // compiled shaders, kept in a file from one start to the next

    std::string           deviceName;
    VkSampleCountFlags    sampleCounts       = VK_SAMPLE_COUNT_1_BIT;
    float                 maxAnisotropy      = 1.0f;   // 1 = not supported
    bool                  wireframeSupported = false;  // fillModeNonSolid (selection outline)
    bool                  bc7Supported       = false;  // compressed textures, which finished games have
    bool                  smallLight         = false;  // can calculate pictures of light with 4 bytes for each pixel instead of 8
    bool                  dualBlendSupported = false;  // blending by two results of a shader
    bool                  moreColorSpaces    = false;  // so that HDR may be possible
    bool                  sharesWithDirect3D = false;  // the other way to HDR; see DxgiPresenter
    bool                  waitsForPictures   = false;  // can tell when a picture is on the screen (VK_KHR_present_wait)
    bool                  integrated         = false;  // shares the memory of the computer
    uint64_t              videoMemory        = 0;

    VkSampleCountFlagBits samplesFor(int wanted) const;  // the same or fewer

private:
    void createInstance();
    void pickPhysicalDevice();
    void createDevice();
    void createAllocator();
    void openPipelineCache();
    void keepPipelineCache() const;
    void destroyAllocator();

    bool validationEnabled_ = false;
    VkDebugUtilsMessengerEXT debugMessenger_ = VK_NULL_HANDLE;
};
