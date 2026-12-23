#include "render/Swapchain.h"

#include "render/VulkanContext.h"

#include <algorithm>

namespace {

VkFormat pickDepthFormat(VkPhysicalDevice pd) {
    // The spec guarantees at least one of these supports depth attachments.
    for (VkFormat f : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_X8_D24_UNORM_PACK32, VK_FORMAT_D24_UNORM_S8_UINT}) {
        VkFormatProperties props;
        vkGetPhysicalDeviceFormatProperties(pd, f, &props);
        if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) return f;
    }
    throw std::runtime_error("No supported depth format");
}

}  // namespace

Swapchain::Swapchain(VulkanContext& ctx, VkExtent2D windowExtent, VkSampleCountFlagBits sampleCount)
    : samples(sampleCount), ctx_(ctx) {
    depthFormat = pickDepthFormat(ctx_.physicalDevice);
    create(windowExtent, VK_NULL_HANDLE);
}

Swapchain::~Swapchain() {
    destroyDependents();
    if (handle) vkDestroySwapchainKHR(ctx_.device, handle, nullptr);
}

void Swapchain::recreate(VkExtent2D windowExtent) {
    vkDeviceWaitIdle(ctx_.device);
    destroyDependents();
    VkSwapchainKHR old = handle;
    create(windowExtent, old);
    vkDestroySwapchainKHR(ctx_.device, old, nullptr);
}

void Swapchain::create(VkExtent2D windowExtent, VkSwapchainKHR oldSwapchain) {
    VkPhysicalDevice pd = ctx_.physicalDevice;

    VkSurfaceCapabilitiesKHR caps;
    VK_CHECK(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, ctx_.surface, &caps));

    // UNORM swapchain: the mesh shader applies gamma itself, and ImGui expects UNORM.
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
    format = chosen.format;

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
    ci.clipped          = VK_TRUE;
    ci.oldSwapchain     = oldSwapchain;
    VK_CHECK(vkCreateSwapchainKHR(ctx_.device, &ci, nullptr, &handle));

    uint32_t count = 0;
    vkGetSwapchainImagesKHR(ctx_.device, handle, &count, nullptr);
    images.resize(count);
    vkGetSwapchainImagesKHR(ctx_.device, handle, &count, images.data());

    views.resize(count);
    renderFinished.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image            = images[i];
        vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
        vi.format           = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &views[i]));

        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VK_CHECK(vkCreateSemaphore(ctx_.device, &si, nullptr, &renderFinished[i]));
    }

    if (samples != VK_SAMPLE_COUNT_1_BIT) {
        createImage(colorMsaa, format, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT,
                    VK_IMAGE_ASPECT_COLOR_BIT);
    }
    createImage(depth, depthFormat, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
}

void Swapchain::createImage(GpuImage& img, VkFormat fmt, VkImageUsageFlags usage, VkImageAspectFlags aspect) {
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType     = VK_IMAGE_TYPE_2D;
    ii.format        = fmt;
    ii.extent        = {extent.width, extent.height, 1};
    ii.mipLevels     = 1;
    ii.arrayLayers   = 1;
    ii.samples       = samples;
    ii.tiling        = VK_IMAGE_TILING_OPTIMAL;
    ii.usage         = usage;
    ii.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    VK_CHECK(vkCreateImage(ctx_.device, &ii, nullptr, &img.image));

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(ctx_.device, img.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = ctx_.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK_CHECK(vkAllocateMemory(ctx_.device, &ai, nullptr, &img.memory));
    VK_CHECK(vkBindImageMemory(ctx_.device, img.image, img.memory, 0));

    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image            = img.image;
    vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    vi.format           = fmt;
    vi.subresourceRange = {aspect, 0, 1, 0, 1};
    VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &img.view));
}

void Swapchain::destroyImage(GpuImage& img) {
    VkDevice d = ctx_.device;
    if (img.view) vkDestroyImageView(d, img.view, nullptr);
    if (img.image) vkDestroyImage(d, img.image, nullptr);
    if (img.memory) vkFreeMemory(d, img.memory, nullptr);
    img = {};
}

void Swapchain::destroyDependents() {
    destroyImage(colorMsaa);
    destroyImage(depth);
    for (VkImageView v : views) vkDestroyImageView(ctx_.device, v, nullptr);
    for (VkSemaphore s : renderFinished) vkDestroySemaphore(ctx_.device, s, nullptr);
    views.clear();
    renderFinished.clear();
    images.clear();
}
