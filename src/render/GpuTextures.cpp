#include "render/GpuTextures.h"

#include "render/VulkanContext.h"

#include <algorithm>
#include <cstring>

namespace {

void transition(VkCommandBuffer cmd, VkImage image, uint32_t firstMip, uint32_t mips, VkImageLayout from, VkImageLayout to,
                VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask     = srcStage;
    b.srcAccessMask    = srcAccess;
    b.dstStageMask     = dstStage;
    b.dstAccessMask    = dstAccess;
    b.oldLayout        = from;
    b.newLayout        = to;
    b.image            = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, firstMip, mips, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers    = &b;
    vkCmdPipelineBarrier2(cmd, &dep);
}

constexpr auto kTransfer = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT;
constexpr auto kFragment = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
constexpr auto kWrite    = VK_ACCESS_2_TRANSFER_WRITE_BIT;
constexpr auto kRead     = VK_ACCESS_2_TRANSFER_READ_BIT;
constexpr auto kSampled  = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;

}  // namespace

GpuTextures::GpuTextures(VulkanContext& ctx) : ctx_(ctx) {
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT | VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    pi.queueFamilyIndex = ctx_.queueFamily;
    VK_CHECK(vkCreateCommandPool(ctx_.device, &pi, nullptr, &pool_));
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    ai.commandPool        = pool_;
    ai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    ai.commandBufferCount = 1;
    VK_CHECK(vkAllocateCommandBuffers(ctx_.device, &ai, &cmd_));
    VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
    VK_CHECK(vkCreateFence(ctx_.device, &fi, nullptr, &fence_));
}

GpuTextures::~GpuTextures() {
    vkDestroyFence(ctx_.device, fence_, nullptr);
    vkDestroyCommandPool(ctx_.device, pool_, nullptr);
}

void GpuTextures::run(const std::function<void(VkCommandBuffer)>& record) {
    VK_CHECK(vkResetCommandBuffer(cmd_, 0));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(cmd_, &begin));
    record(cmd_);
    VK_CHECK(vkEndCommandBuffer(cmd_));
    VkCommandBufferSubmitInfo info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    info.commandBuffer = cmd_;
    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submit.commandBufferInfoCount = 1;
    submit.pCommandBufferInfos    = &info;
    VK_CHECK(vkQueueSubmit2(ctx_.queue, 1, &submit, fence_));
    VK_CHECK(vkWaitForFences(ctx_.device, 1, &fence_, VK_TRUE, UINT64_MAX));
    VK_CHECK(vkResetFences(ctx_.device, 1, &fence_));
}

GpuTextures::Staging GpuTextures::createStaging(VkDeviceSize size) {
    Staging            s;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size  = size;
    bi.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    VK_CHECK(vkCreateBuffer(ctx_.device, &bi, nullptr, &s.buffer));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(ctx_.device, s.buffer, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = ctx_.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK_CHECK(vkAllocateMemory(ctx_.device, &ai, nullptr, &s.memory));
    VK_CHECK(vkBindBufferMemory(ctx_.device, s.buffer, s.memory, 0));
    void* p = nullptr;
    VK_CHECK(vkMapMemory(ctx_.device, s.memory, 0, VK_WHOLE_SIZE, 0, &p));
    s.mapped = static_cast<uint8_t*>(p);
    return s;
}

void GpuTextures::destroyStaging(Staging& s) {
    vkDestroyBuffer(ctx_.device, s.buffer, nullptr);
    vkFreeMemory(ctx_.device, s.memory, nullptr);
    s = {};
}

GpuImage GpuTextures::createImage(uint32_t width, uint32_t height, uint32_t mips, VkFormat format) {
    GpuImage          img;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = format;
    ii.extent      = {width, height, 1};
    ii.mipLevels   = mips;
    ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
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
    vi.format           = format;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
    VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &img.view));
    return img;
}

void GpuTextures::destroy(GpuImage& img) {
    vkDestroyImageView(ctx_.device, img.view, nullptr);
    vkDestroyImage(ctx_.device, img.image, nullptr);
    vkFreeMemory(ctx_.device, img.memory, nullptr);
    img = {};
}

GpuImage GpuTextures::create(const Image& image, bool srgb) {
    const auto w = static_cast<uint32_t>(image.width), h = static_cast<uint32_t>(image.height);
    uint32_t   mips = 1;
    while ((std::max(w, h) >> mips) > 0) ++mips;

    // Blitting with a linear filter is guaranteed for both of these formats.
    GpuImage img     = createImage(w, h, mips, srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM);
    Staging  staging = createStaging(image.rgba.size());
    std::memcpy(staging.mapped, image.rgba.data(), image.rgba.size());
    run([&](VkCommandBuffer cmd) {
        transition(cmd, img.image, 0, mips, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, kTransfer, kWrite);
        VkBufferImageCopy copy{};
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageExtent      = {w, h, 1};
        vkCmdCopyBufferToImage(cmd, staging.buffer, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        for (uint32_t m = 1; m < mips; ++m) {
            transition(cmd, img.image, m - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kTransfer, kWrite, kTransfer, kRead);
            auto size = [&](uint32_t level) {
                return VkOffset3D{static_cast<int32_t>(std::max(w >> level, 1u)), static_cast<int32_t>(std::max(h >> level, 1u)), 1};
            };
            VkImageBlit blit{};
            blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 0, 1};
            blit.srcOffsets[1]  = size(m - 1);
            blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
            blit.dstOffsets[1]  = size(m);
            vkCmdBlitImage(cmd, img.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
        }
        if (mips > 1) transition(cmd, img.image, 0, mips - 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kTransfer, kRead, kFragment, kSampled);
        transition(cmd, img.image, mips - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kTransfer, kWrite, kFragment, kSampled);
    });
    destroyStaging(staging);
    return img;
}

GpuImage GpuTextures::createBlank(int width, int height) {
    GpuImage img = createImage(static_cast<uint32_t>(width), static_cast<uint32_t>(height), 1, VK_FORMAT_R8G8B8A8_UNORM);
    run([&](VkCommandBuffer cmd) {
        transition(cmd, img.image, 0, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, kTransfer, kWrite);
        const VkClearColorValue       clear{};
        const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear, 1, &range);
        transition(cmd, img.image, 0, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kTransfer, kWrite, kFragment, kSampled);
    });
    return img;
}

void GpuTextures::update(const GpuImage& target, const std::vector<Region>& regions) {
    if (regions.empty()) return;
    VkDeviceSize total = 0;
    for (const Region& r : regions) total += r.image->rgba.size();
    Staging                        staging = createStaging(total);
    std::vector<VkBufferImageCopy> copies;
    VkDeviceSize                   offset = 0;
    for (const Region& r : regions) {
        std::memcpy(staging.mapped + offset, r.image->rgba.data(), r.image->rgba.size());
        VkBufferImageCopy copy{};
        copy.bufferOffset     = offset;
        copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        copy.imageOffset      = {r.x, r.y, 0};
        copy.imageExtent      = {static_cast<uint32_t>(r.image->width), static_cast<uint32_t>(r.image->height), 1};
        copies.push_back(copy);
        offset += r.image->rgba.size();
    }
    run([&](VkCommandBuffer cmd) {
        transition(cmd, target.image, 0, 1, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kFragment, 0, kTransfer, kWrite);
        vkCmdCopyBufferToImage(cmd, staging.buffer, target.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(copies.size()), copies.data());
        transition(cmd, target.image, 0, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kTransfer, kWrite, kFragment, kSampled);
    });
    destroyStaging(staging);
}
