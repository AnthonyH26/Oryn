#pragma once

#include "assets/Image.h"
#include "render/VulkanContext.h"

#include <functional>
#include <vector>

// Creates sampled images and copies pixels into them. Except for record(), each call waits until the GPU is done.
class GpuTextures {
public:
    explicit GpuTextures(VulkanContext& ctx);
    ~GpuTextures();

    GpuTextures(const GpuTextures&) = delete;
    GpuTextures& operator=(const GpuTextures&) = delete;

    GpuImage create(const Image& image, bool srgb);  // with mipmaps
    GpuImage createBlank(int width, int height);     // transparent; for update()
    // Like create(), but the pixels are read from a buffer when the commands run, before any fragment shader.
    GpuImage record(VkCommandBuffer cmd, int width, int height, bool srgb, VkBuffer pixels, VkDeviceSize offset);

    // The same for Image::blocks.
    GpuImage recordBlocks(VkCommandBuffer cmd, int width, int height, bool srgb, VkBuffer blocks, VkDeviceSize offset);

    struct Region {
        int          x = 0, y = 0;
        const Image* image = nullptr;
    };
    // Replaces parts of an image from createBlank(). Frames that are still being drawn finish with the old contents.
    void update(const GpuImage& target, const std::vector<Region>& regions);

private:
    GpuImage createImage(uint32_t width, uint32_t height, uint32_t mips, VkFormat format, VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT);
    void     run(const std::function<void(VkCommandBuffer)>& record);

    VulkanContext&  ctx_;
    VkCommandPool   pool_  = VK_NULL_HANDLE;
    VkCommandBuffer cmd_   = VK_NULL_HANDLE;
    VkFence         fence_ = VK_NULL_HANDLE;
};
