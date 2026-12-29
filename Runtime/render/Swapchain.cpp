#include "render/Swapchain.h"

#include "render/VulkanContext.h"

#include <algorithm>
#include <iostream>
#include <utility>

Swapchain::Swapchain(VulkanContext& ctx, void* window, VkExtent2D windowExtent) : ctx_(ctx), window_(window) {
    create(windowExtent, VK_NULL_HANDLE);
}

Swapchain::~Swapchain() {
    destroyDependents();
    if (handle) vkDestroySwapchainKHR(ctx_.device, handle, nullptr);
}

void Swapchain::recreate(VkExtent2D windowExtent) {
    vkDeviceWaitIdle(ctx_.device);
    destroyDependents();
    dxgi_.reset();
    VkSwapchainKHR old = std::exchange(handle, VK_NULL_HANDLE);
    create(windowExtent, old);
}

void Swapchain::create(VkExtent2D windowExtent, VkSwapchainKHR oldSwapchain) {
    VkPhysicalDevice pd = ctx_.physicalDevice;

    VkSurfaceCapabilitiesKHR caps;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, ctx_.surface, &caps));

    // UNORM: the last pass applies gamma itself, and ImGui expects UNORM.
    uint32_t formatCount = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(pd, ctx_.surface, &formatCount, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(formatCount);
    vkGetPhysicalDeviceSurfaceFormatsKHR(pd, ctx_.surface, &formatCount, formats.data());
    VkSurfaceFormatKHR chosen = formats[0];
    for (const auto& f : formats) {
        if ((f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) &&
            f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
            chosen = f;
            break;
        }
    }
    if (hdr) {
        const auto offer = [&](VkFormat f, VkColorSpaceKHR space) {
            const auto it = std::find_if(formats.begin(), formats.end(), [&](const VkSurfaceFormatKHR& s) { return s.format == f && s.colorSpace == space; });
            if (it != formats.end()) chosen = *it;
            return it != formats.end();
        };
        offer(VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT) || offer(VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT) ||
            offer(VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT);
    }
    const VkColorSpaceKHR before = colorSpace;
    format     = chosen.format;
    colorSpace = chosen.colorSpace;
    extent     = caps.currentExtent.width != UINT32_MAX ? caps.currentExtent : windowExtent;
    if (hdr && colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
        vkDestroySwapchainKHR(ctx_.device, std::exchange(oldSwapchain, VK_NULL_HANDLE), nullptr);  // a window only has one
        if ((dxgi_ = DxgiPresenter::create(ctx_, window_, extent, vsync))) format = DxgiPresenter::kFormat, colorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT;
    }
    if (colorSpace != before) std::cout << (colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR ? "HDR off" : "HDR on") << std::endl;

    if (dxgi_) {
        canCopyFrom = false;
        images      = dxgi_->images();
        return createViews();
    }

    if (caps.currentExtent.width != UINT32_MAX) {
        extent = caps.currentExtent;
    } else {
        extent.width  = std::clamp(windowExtent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
        extent.height = std::clamp(windowExtent.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    }

    uint32_t imageCount = caps.minImageCount + 1;
    if (caps.maxImageCount > 0) imageCount = std::min(imageCount, caps.maxImageCount);

    VkCompositeAlphaFlagBitsKHR compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    if (!(caps.supportedCompositeAlpha & compositeAlpha)) {
        for (auto bit : {VK_COMPOSITE_ALPHA_INHERIT_BIT_KHR, VK_COMPOSITE_ALPHA_PRE_MULTIPLIED_BIT_KHR,
                         VK_COMPOSITE_ALPHA_POST_MULTIPLIED_BIT_KHR}) {
            if (caps.supportedCompositeAlpha & bit) {
                compositeAlpha = bit;
                break;
            }
        }
    }

    VkSwapchainCreateInfoKHR ci{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    ci.surface          = ctx_.surface;
    ci.minImageCount    = imageCount;
    ci.imageFormat      = chosen.format;
    ci.imageColorSpace  = chosen.colorSpace;
    ci.imageExtent      = extent;
    ci.imageArrayLayers = 1;
    canCopyFrom         = (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0;
    ci.imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | (canCopyFrom ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0);
    ci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ci.preTransform     = caps.currentTransform;
    ci.compositeAlpha   = compositeAlpha;
    ci.presentMode      = VK_PRESENT_MODE_FIFO_KHR;  // vsync; always supported
    if (!vsync) {
        uint32_t modeCount = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR(pd, ctx_.surface, &modeCount, nullptr);
        std::vector<VkPresentModeKHR> modes(modeCount);
        vkGetPhysicalDeviceSurfacePresentModesKHR(pd, ctx_.surface, &modeCount, modes.data());
        for (const VkPresentModeKHR wanted : {VK_PRESENT_MODE_MAILBOX_KHR, VK_PRESENT_MODE_IMMEDIATE_KHR}) if (std::find(modes.begin(), modes.end(), wanted) != modes.end()) ci.presentMode = wanted;
    }
    ci.clipped          = VK_TRUE;
    ci.oldSwapchain     = oldSwapchain;
    VK_CHECK(vkCreateSwapchainKHR(ctx_.device, &ci, nullptr, &handle));
    vkDestroySwapchainKHR(ctx_.device, oldSwapchain, nullptr);
    shown_ = waitFrom_ = 0;

    uint32_t count = 0;
    vkGetSwapchainImagesKHR(ctx_.device, handle, &count, nullptr);
    images.resize(count);
    vkGetSwapchainImagesKHR(ctx_.device, handle, &count, images.data());
    createViews();
}

VkResult Swapchain::acquire(VkSemaphore available, uint32_t& image) {
    if (!dxgi_) return vkAcquireNextImageKHR(ctx_.device, handle, UINT64_MAX, available, VK_NULL_HANDLE, &image);
    image = dxgi_->next();
    return VK_SUCCESS;
}

VkSemaphoreSubmitInfo Swapchain::drawable(VkSemaphore available, uint32_t image) const {
    VkSemaphoreSubmitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    info.semaphore = dxgi_ ? dxgi_->fence() : available;
    info.value     = dxgi_ ? dxgi_->free(image) : 0;
    info.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    return info;
}

VkSemaphoreSubmitInfo Swapchain::drawn(uint32_t image) const {
    VkSemaphoreSubmitInfo info{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    info.semaphore = dxgi_ ? dxgi_->fence() : renderFinished[image];
    info.value     = dxgi_ ? dxgi_->drawn(image) : 0;
    info.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
    return info;
}

VkResult Swapchain::present(uint32_t image) {
    if (dxgi_) return dxgi_->present(image);
    VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    const uint64_t   number = ++shown_;
    VkPresentIdKHR   id{VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
    id.swapchainCount = 1;
    id.pPresentIds    = &number;
    if (ctx_.waitsForPictures) info.pNext = &id;
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores    = &renderFinished[image];
    info.swapchainCount     = 1;
    info.pSwapchains        = &handle;
    info.pImageIndices      = &image;
    const VkResult result = vkQueuePresentKHR(ctx_.queue, &info);
    if (result == VK_SUCCESS && vsync && ctx_.waitsForPictures) keepPace();
    return result;
}

// Waits until all but the last two pictures have been on the screen. Otherwise two frames can follow each other at once and then both
// wait for two refreshes of the screen, again and again: as many pictures as usual, but everything seems to stutter.
void Swapchain::keepPace() {
    constexpr uint64_t kLongest = 50'000'000;  // ns
    if (shown_ < 3 || shown_ < waitFrom_) return;
    if (vkWaitForPresentKHR(ctx_.device, handle, shown_ - 2, kLongest) == VK_TIMEOUT) waitFrom_ = shown_ + 120;
}

VkImageMemoryBarrier2 Swapchain::toPresent(uint32_t image) const {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask     = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    b.srcAccessMask    = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    b.oldLayout        = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    b.newLayout        = dxgi_ ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    if (dxgi_) b.srcQueueFamilyIndex = ctx_.queueFamily, b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_EXTERNAL;
    b.image            = images[image];
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    return b;
}

void Swapchain::createViews() {
    const size_t count = images.size();
    views.resize(count);
    renderFinished.resize(count);
    for (size_t i = 0; i < count; ++i) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image            = images[i];
        vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
        vi.format           = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &views[i]));

        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VK_CHECK(vkCreateSemaphore(ctx_.device, &si, nullptr, &renderFinished[i]));
    }

}

void Swapchain::destroyDependents() {
    for (VkImageView v : views) vkDestroyImageView(ctx_.device, v, nullptr);
    for (VkSemaphore s : renderFinished) vkDestroySemaphore(ctx_.device, s, nullptr);
    views.clear();
    renderFinished.clear();
    images.clear();
}
