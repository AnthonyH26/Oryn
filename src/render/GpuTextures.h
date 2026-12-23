#pragma once

#include "assets/Image.h"
#include "render/Swapchain.h"  // GpuImage
#include "render/VkCommon.h"

#include <functional>
#include <vector>

class VulkanContext;

// Creates sampled images and copies pixels into them. Each call waits until the GPU is done.
class GpuTextures {
public:
    explicit GpuTextures(VulkanContext& ctx);
    ~GpuTextures();

    GpuTextures(const GpuTextures&) = delete;
    GpuTextures& operator=(const GpuTextures&) = delete;

    GpuImage create(const Image& image, bool srgb);  // with mipmaps
    GpuImage createBlank(int width, int height);     // transparent; for update()
    void     destroy(GpuImage& image);

    struct Region {
        int          x = 0, y = 0;
        const Image* image = nullptr;
    };
    // Replaces parts of an image from createBlank(). Frames that are still being drawn finish with the old contents.
    void update(const GpuImage& target, const std::vector<Region>& regions);

private:
    GpuImage createImage(uint32_t width, uint32_t height, uint32_t mips, VkFormat format);
    void     run(const std::function<void(VkCommandBuffer)>& record);

    struct Staging {
        VkBuffer       buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        uint8_t*       mapped = nullptr;
    };
    Staging createStaging(VkDeviceSize size);
    void    destroyStaging(Staging& s);

    VulkanContext&  ctx_;
    VkCommandPool   pool_  = VK_NULL_HANDLE;
    VkCommandBuffer cmd_   = VK_NULL_HANDLE;
    VkFence         fence_ = VK_NULL_HANDLE;
};
