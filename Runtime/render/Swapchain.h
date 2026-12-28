#pragma once

#include "render/VulkanContext.h"

#include <vector>

// The swapchain plus everything whose size depends on it: image views, the multisampled
// colour target, the depth buffer, and one "render finished" semaphore per swapchain image.
class Swapchain {
public:
    Swapchain(VulkanContext& ctx, VkExtent2D windowExtent, VkSampleCountFlagBits samples);
    ~Swapchain();

    Swapchain(const Swapchain&) = delete;
    Swapchain& operator=(const Swapchain&) = delete;

    void recreate(VkExtent2D windowExtent);

    VkSwapchainKHR           handle      = VK_NULL_HANDLE;
    VkFormat                 format      = VK_FORMAT_UNDEFINED;
    VkFormat                 depthFormat = VK_FORMAT_UNDEFINED;
    VkSampleCountFlagBits    samples     = VK_SAMPLE_COUNT_1_BIT;
    VkExtent2D               extent{};
    bool                     vsync       = true;   // for the next recreate(): waits for the display, so that pictures aren't torn
    bool                     canCopyFrom = false;  // images can be read back (screenshots)
    std::vector<VkImage>     images;
    std::vector<VkImageView> views;
    std::vector<VkSemaphore> renderFinished;

    GpuImage colorMsaa;  // only when samples > 1
    GpuImage depth;

private:
    void create(VkExtent2D windowExtent, VkSwapchainKHR oldSwapchain);
    void createImage(GpuImage& img, VkFormat fmt, VkImageUsageFlags usage, VkImageAspectFlags aspect);
    void destroyDependents();

    VulkanContext& ctx_;
};
