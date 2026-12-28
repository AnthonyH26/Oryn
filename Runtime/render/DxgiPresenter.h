#pragma once

#include "render/VulkanContext.h"

#include <memory>
#include <vector>

// Shows pictures in HDR through Direct3D, for graphics drivers that can't do it through Vulkan although the screen can. That is so
// in laptops in which another graphics chip drives the screens. Vulkan draws into images that both share, Direct3D 11 copies them
// to the screen, and a fence that both share says when each is done.
class DxgiPresenter {
public:
    static constexpr uint32_t kImages = 3;
    static constexpr VkFormat kFormat = VK_FORMAT_A2B10G10R10_UNORM_PACK32;

    // Null if that isn't possible either. The window must not have a Vulkan swapchain at the same time.
    static std::unique_ptr<DxgiPresenter> create(VulkanContext& ctx, void* window, VkExtent2D extent, bool vsync);
    ~DxgiPresenter();  // the GPU has to be idle

    std::vector<VkImage> images() const;
    VkSemaphore          fence() const { return semaphore_; }  // a timeline
    uint32_t             next();                               // image to draw into
    uint64_t             free(uint32_t image) const;           // when it is, on the fence
    uint64_t             drawn(uint32_t image) const;          // what has to be signalled once it has been drawn
    VkResult             present(uint32_t image);

private:
    struct State;
    explicit DxgiPresenter(VulkanContext& ctx);

    VulkanContext&         ctx_;
    std::unique_ptr<State> state_;
    VkSemaphore            semaphore_ = VK_NULL_HANDLE;
};
