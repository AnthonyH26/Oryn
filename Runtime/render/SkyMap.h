#pragma once

#include "render/DaySky.h"
#include "render/GpuScene.h"

// The sky of the scene on the GPU: the picture itself, and what surfaces reflect of it, which is worked out once when it is loaded.
// The one by the time of day is computed here, and again whenever it looks different; not all of it in one frame.
class SkyMap {
public:
    static constexpr uint32_t kSize = 256, kDaySize = 128, kLevels = 6;  // of the reflections; the last level is for the roughest surfaces

    explicit SkyMap(VulkanContext& ctx);
    ~SkyMap();

    SkyMap(const SkyMap&) = delete;
    SkyMap& operator=(const SkyMap&) = delete;

    // Records what is necessary to show this one of SkyLibrary; -1 = none. True if the views below have changed.
    bool update(VkCommandBuffer cmd, GpuGarbage& garbage, int id);
    bool update(VkCommandBuffer cmd, GpuGarbage& garbage, const daysky::State& day);
    const daysky::State& day() const { return day_; }  // the one that is shown
    bool ready() const { return picture_.image != VK_NULL_HANDLE; }

    VkImageView picture() const { return picture_.view; }
    VkImageView reflections() const { return cube_; }
    VkSampler   sampler() const { return sampler_; }

private:
    void clear(GpuGarbage& garbage);
    void prepare();  // pipelines, and room for the descriptors of a new sky
    void create(uint32_t width, uint32_t height, uint32_t size, VkImageUsageFlags usage);
    void shrink(VkCommandBuffer cmd);  // the smaller sizes of the picture, whose largest is ready to be copied
    void reflect(VkCommandBuffer cmd, uint32_t level);
    VkDescriptorSet describe(VkImageView from, VkImageView to);

    VulkanContext&        ctx_;
    int                   id_ = -1, version_ = 0;
    uint32_t              width_ = 0, height_ = 0, mips_ = 0, size_ = 0, next_ = kLevels;  // the level that has to be renewed next
    daysky::State         day_;
    VkImageView           levels_[kLevels] = {}, whole_ = VK_NULL_HANDLE;  // to write into
    VkDescriptorSet       sets_[kLevels] = {}, daySet_ = VK_NULL_HANDLE;
    GpuImage              picture_, reflections_;
    VkImageView           cube_ = VK_NULL_HANDLE;
    VkSampler             sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool      pool_ = VK_NULL_HANDLE;
    VkPipelineLayout      layout_ = VK_NULL_HANDLE;
    VkPipeline            dayPipeline_ = VK_NULL_HANDLE;
    VkPipeline            pipeline_ = VK_NULL_HANDLE;  // made when the first sky is loaded
};
