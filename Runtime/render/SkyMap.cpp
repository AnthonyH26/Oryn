#include "render/SkyMap.h"

#include "render/SkyLibrary.h"

#include <algorithm>
#include <cstring>

namespace shaders {
constexpr uint32_t skyComp[] = {
#include "shaders/sky.comp.inc"
};
}

namespace {

constexpr VkFormat kFormat = VK_FORMAT_R16G16B16A16_SFLOAT;

struct Push { float roughness, width; };

void change(VkCommandBuffer cmd, VkImage image, uint32_t firstMip, uint32_t mips, uint32_t layers, VkImageLayout from, VkImageLayout to, VkPipelineStageFlags2 srcStage,
            VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask     = srcStage;
    b.srcAccessMask    = srcAccess;
    b.dstStageMask     = dstStage;
    b.dstAccessMask    = dstAccess;
    b.oldLayout        = from;
    b.newLayout        = to;
    b.image            = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, firstMip, mips, 0, layers};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers    = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

}  // namespace

SkyMap::SkyMap(VulkanContext& ctx) : ctx_(ctx) {
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    si.mipmapMode               = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU             = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod                   = VK_LOD_CLAMP_NONE;
    VK_CHECK(vkCreateSampler(ctx_.device, &si, nullptr, &sampler_));
}

SkyMap::~SkyMap() {
    vkDestroyImageView(ctx_.device, cube_, nullptr);
    ctx_.destroy(picture_);
    ctx_.destroy(reflections_);
    vkDestroyPipeline(ctx_.device, pipeline_, nullptr);
    vkDestroyPipelineLayout(ctx_.device, layout_, nullptr);
    vkDestroyDescriptorPool(ctx_.device, pool_, nullptr);
    vkDestroyDescriptorSetLayout(ctx_.device, setLayout_, nullptr);
    vkDestroySampler(ctx_.device, sampler_, nullptr);
}

void SkyMap::clear(GpuGarbage& garbage) {
    if (cube_) garbage.views.push_back(cube_);
    for (GpuImage* i : {&picture_, &reflections_}) if (i->image) garbage.images.push_back(*i);
    cube_ = VK_NULL_HANDLE, picture_ = {}, reflections_ = {};
}

bool SkyMap::update(VkCommandBuffer cmd, GpuGarbage& garbage, int id) {
    if (id >= 0 && id != id_ && SkyLibrary::get(id).rgba.empty()) {  // it was shown before, such as when undoing
        std::string error;
        SkyLibrary::reload(std::string(SkyLibrary::get(id).path), error);
    }
    const int version = id < 0 ? 0 : SkyLibrary::get(id).version;
    if (id == id_ && version == version_) return false;
    const bool had = ready();
    clear(garbage);
    id_ = id, version_ = version;
    if (id < 0 || SkyLibrary::get(id).rgba.empty()) return had;

    if (!pipeline_) {
        const VkDescriptorSetLayoutBinding bindings[] = {{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
                                                         {1, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
        VkDescriptorSetLayoutCreateInfo    li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
        li.bindingCount = 2;
        li.pBindings    = bindings;
        VK_CHECK(vkCreateDescriptorSetLayout(ctx_.device, &li, nullptr, &setLayout_));
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kLevels}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kLevels}};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets       = kLevels;
        pi.poolSizeCount = 2;
        pi.pPoolSizes    = sizes;
        VK_CHECK(vkCreateDescriptorPool(ctx_.device, &pi, nullptr, &pool_));
        const VkPushConstantRange  range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Push)};
        VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
        pl.setLayoutCount         = 1;
        pl.pSetLayouts            = &setLayout_;
        pl.pushConstantRangeCount = 1;
        pl.pPushConstantRanges    = &range;
        VK_CHECK(vkCreatePipelineLayout(ctx_.device, &pl, nullptr, &layout_));
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = sizeof(shaders::skyComp);
        mi.pCode    = shaders::skyComp;
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.pName = "main";
        ci.layout      = layout_;
        VK_CHECK(vkCreateShaderModule(ctx_.device, &mi, nullptr, &ci.stage.module));
        VK_CHECK(vkCreateComputePipelines(ctx_.device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline_));
        vkDestroyShaderModule(ctx_.device, ci.stage.module, nullptr);
    } else {  // a new sky is rare, so its descriptors need no bookkeeping
        vkDeviceWaitIdle(ctx_.device);
        VK_CHECK(vkResetDescriptorPool(ctx_.device, pool_, 0));
    }

    // ---- The picture, with all of its smaller sizes ----
    const SkyLibrary::Sky& sky = SkyLibrary::get(id);
    const auto             w = static_cast<uint32_t>(sky.width), h = static_cast<uint32_t>(sky.height);
    uint32_t               mips = 1;
    while ((w >> mips) > 0) ++mips;
    const size_t bytes   = sky.rgba.size() * sizeof(uint16_t);
    GpuBuffer    staging = ctx_.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Memory::Staging);
    std::memcpy(staging.mapped, sky.rgba.data(), bytes);
    garbage.buffers.push_back(staging);
    SkyLibrary::releasePixels(id);

    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = kFormat;
    ii.extent      = {w, h, 1};
    ii.mipLevels   = mips;
    ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    picture_       = ctx_.createImage(ii, VK_IMAGE_ASPECT_COLOR_BIT);

    constexpr auto kCopy = VK_PIPELINE_STAGE_2_ALL_TRANSFER_BIT, kCompute = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    constexpr auto kReaders = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    change(cmd, picture_.image, 0, mips, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_PIPELINE_STAGE_2_NONE, 0, kCopy, VK_ACCESS_2_TRANSFER_WRITE_BIT);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent      = {w, h, 1};
    vkCmdCopyBufferToImage(cmd, staging.buffer, picture_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
    for (uint32_t m = 1; m < mips; ++m) {
        change(cmd, picture_.image, m - 1, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kCopy, VK_ACCESS_2_TRANSFER_WRITE_BIT, kCopy, VK_ACCESS_2_TRANSFER_READ_BIT);
        const auto size = [&](uint32_t level) { return VkOffset3D{static_cast<int32_t>(std::max(w >> level, 1u)), static_cast<int32_t>(std::max(h >> level, 1u)), 1}; };
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m - 1, 0, 1};
        blit.srcOffsets[1]  = size(m - 1);
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, m, 0, 1};
        blit.dstOffsets[1]  = size(m);
        vkCmdBlitImage(cmd, picture_.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, picture_.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);
    }
    change(cmd, picture_.image, 0, mips - 1, 1, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kCopy, VK_ACCESS_2_TRANSFER_READ_BIT, kReaders, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    change(cmd, picture_.image, mips - 1, 1, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kCopy, VK_ACCESS_2_TRANSFER_WRITE_BIT, kReaders, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    // ---- What surfaces reflect: the six sides of a cube, for one roughness after the other ----
    ii.flags       = VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT;
    ii.extent      = {kSize, kSize, 1};
    ii.mipLevels   = kLevels;
    ii.arrayLayers = 6;
    ii.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
    reflections_   = ctx_.createImage(ii, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image            = reflections_.image;
    vi.viewType         = VK_IMAGE_VIEW_TYPE_CUBE;
    vi.format           = kFormat;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, kLevels, 0, 6};
    VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &cube_));
    change(cmd, reflections_.image, 0, kLevels, 6, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_GENERAL, VK_PIPELINE_STAGE_2_NONE, 0, kCompute, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline_);
    for (uint32_t level = 0; level < kLevels; ++level) {
        VkImageView view;
        vi.viewType         = VK_IMAGE_VIEW_TYPE_2D_ARRAY;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, 1, 0, 6};
        VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &view));
        garbage.views.push_back(view);
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool     = pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts        = &setLayout_;
        VkDescriptorSet set;
        VK_CHECK(vkAllocateDescriptorSets(ctx_.device, &ai, &set));
        const VkDescriptorImageInfo images[] = {{sampler_, picture_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL}};
        VkWriteDescriptorSet        writes[2]{};
        for (uint32_t i = 0; i < 2; ++i) {
            writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet          = set;
            writes[i].dstBinding      = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType  = i ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[i].pImageInfo      = &images[i];
        }
        vkUpdateDescriptorSets(ctx_.device, 2, writes, 0, nullptr);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
        const Push push{static_cast<float>(level) / static_cast<float>(kLevels - 1), static_cast<float>(w)};
        vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, ((kSize >> level) + 7) / 8, ((kSize >> level) + 7) / 8, 6);
    }
    change(cmd, reflections_.image, 0, kLevels, 6, VK_IMAGE_LAYOUT_GENERAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kCompute, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, kReaders, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    return true;
}
