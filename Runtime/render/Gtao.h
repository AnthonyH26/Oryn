#pragma once

#include "render/VulkanContext.h"

#include <glm/glm.hpp>

// Ambient occlusion by XeGTAO of Intel: tuned to be like what tracing rays gives. Not for cameras without perspective.
class Gtao {
public:
    // `depth` has to be readable for compute shaders; `result` (rg16f, in the general layout) gets the open part of the sky and the distance.
    // `size` is that of the result: as large as the depth, or half of it.
    Gtao(VulkanContext& ctx, VkExtent2D size, bool half, int directions, int smoothings, VkImageView depth, VkImageView result);
    ~Gtao();

    Gtao(const Gtao&) = delete;
    Gtao& operator=(const Gtao&) = delete;

    // `lens` and `z` are those of the projection; `picture` counts those that are mixed, 0 if they are not.
    void run(VkCommandBuffer cmd, const glm::vec4& lens, const glm::vec2& z, float radius, uint32_t picture, VkImage result);

private:
    static constexpr int kPasses = 5, kSets = 6, kSizes = 5;

    VulkanContext&        ctx_;
    VkExtent2D            size_{};
    GpuImage              half_, near_, term_, smooth_, edges_;
    VkImageView           sizes_[kSizes]{};
    VkSampler             sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool      pool_ = VK_NULL_HANDLE;
    VkPipelineLayout      layout_ = VK_NULL_HANDLE;
    VkDescriptorSet       sets_[kSets]{};  // the last one smooths what is smooth already
    int                   smoothings_ = 1;
    VkPipeline            passes_[kPasses]{};
};
