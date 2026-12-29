#pragma once

#include "render/DxgiPresenter.h"
#include "render/VulkanContext.h"

#include <vector>

// The swapchain plus what belongs to its images: views, and one "render finished" semaphore each.
class Swapchain {
public:
    Swapchain(VulkanContext& ctx, void* window, VkExtent2D windowExtent);  // the window as Windows knows it
    ~Swapchain();

    Swapchain(const Swapchain&) = delete;
    Swapchain& operator=(const Swapchain&) = delete;

    void recreate(VkExtent2D windowExtent);

    // In this order for each frame: the next image, what to wait for before drawing into it, what to signal afterwards.
    VkResult              acquire(VkSemaphore available, uint32_t& image);
    VkSemaphoreSubmitInfo drawable(VkSemaphore available, uint32_t image) const;
    VkSemaphoreSubmitInfo drawn(uint32_t image) const;
    VkResult              present(uint32_t image);
    // From an attachment to what present() needs.
    VkImageMemoryBarrier2 toPresent(uint32_t image) const;

    VkSwapchainKHR           handle      = VK_NULL_HANDLE;
    VkFormat                 format      = VK_FORMAT_UNDEFINED;
    VkColorSpaceKHR          colorSpace  = VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    VkExtent2D               extent{};
    bool                     vsync       = true;   // for the next recreate(): waits for the display, so that pictures aren't torn
    bool                     hdr         = false;  // also for the next recreate(): if the screen offers it; look at colorSpace
    bool                     canCopyFrom = false;  // images can be read back (screenshots)
    std::vector<VkImage>     images;
    std::vector<VkImageView> views;
    std::vector<VkSemaphore> renderFinished;

private:
    void create(VkExtent2D windowExtent, VkSwapchainKHR oldSwapchain);
    void createViews();
    void destroyDependents();

    void keepPace();

    VulkanContext&                 ctx_;
    void*                          window_;
    uint64_t                       shown_   = 0;  // pictures given to this swapchain
    uint64_t                       waitFrom_ = 0;  // before that many, don't wait: the window seems to be covered
    std::unique_ptr<DxgiPresenter> dxgi_;  // instead of a swapchain of Vulkan, if HDR is only possible that way
};
