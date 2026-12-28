#pragma once

#include "render/GpuScene.h"

// The sky of the scene on the GPU: the picture itself, and what surfaces reflect of it, which is worked out once when it is loaded.
class SkyMap {
public:
    static constexpr uint32_t kSize = 256, kLevels = 6;  // of the reflections; the last level is for the roughest surfaces

    explicit SkyMap(VulkanContext& ctx);
    ~SkyMap();

    SkyMap(const SkyMap&) = delete;
    SkyMap& operator=(const SkyMap&) = delete;

    // Records what is necessary to show this one of SkyLibrary; -1 = none. True if the views below have changed.
    bool update(VkCommandBuffer cmd, GpuGarbage& garbage, int id);
    bool ready() const { return picture_.image != VK_NULL_HANDLE; }

    VkImageView picture() const { return picture_.view; }
    VkImageView reflections() const { return cube_; }
    VkSampler   sampler() const { return sampler_; }

private:
    void clear(GpuGarbage& garbage);

    VulkanContext&        ctx_;
    int                   id_ = -1, version_ = 0;
    GpuImage              picture_, reflections_;
    VkImageView           cube_ = VK_NULL_HANDLE;
    VkSampler             sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool      pool_ = VK_NULL_HANDLE;
    VkPipelineLayout      layout_ = VK_NULL_HANDLE;
    VkPipeline            pipeline_ = VK_NULL_HANDLE;  // made when the first sky is loaded
};
