#include "render/Gtao.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <iterator>
#include <span>
#include <vector>

namespace {

#include "shaders/gtao0.h"
#include "shaders/gtao1.h"
#include "shaders/gtao2.h"
#include "shaders/gtao3.h"
#include "shaders/gtao4.h"

// GTAOConstants of XeGTAO.h, whose own C++ part doesn't compile without its other files.
struct Constants {
    glm::ivec2 size;
    glm::vec2  pixel, depth, tangents, toViewMul, toViewAdd, toViewMulPixel;
    float      radius, falloff, multiplier = 1.457f, last = 0.0f, power = 2.2f, blur = 1.2f, distribution = 2.0f, thin = 0.0f, offset = 3.3f;
    int        noise;
};
static_assert(sizeof(Constants) == 96);
struct Before {
    glm::mat4 back;
    glm::vec2 pixel, depth;
    float     known, none[3];
};
static_assert(sizeof(Before) == sizeof(Constants));

}  // namespace

Gtao::Gtao(VulkanContext& ctx, VkExtent2D size, bool half, int directions, int smoothings, VkImageView depth, VkImageView result) : ctx_(ctx), size_(size), smoothings_(smoothings) {
    const auto picture = [&](VkFormat format, VkExtent2D large, uint32_t levels, VkImageUsageFlags others = 0) {
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType   = VK_IMAGE_TYPE_2D;
        ii.format      = format;
        ii.extent      = {large.width, large.height, 1};
        ii.mipLevels   = levels;
        ii.arrayLayers = 1;
        ii.samples     = VK_SAMPLE_COUNT_1_BIT;
        ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
        ii.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT | others;
        return ctx_.createImage(ii, VK_IMAGE_ASPECT_COLOR_BIT);
    };
    if (half) half_ = picture(VK_FORMAT_R32_SFLOAT, size, 1);
    near_   = picture(VK_FORMAT_R16_SFLOAT, {std::max(size.width, 16u), std::max(size.height, 16u)}, kSizes);
    term_   = picture(VK_FORMAT_R8_UINT, size, 1);
    smooth_ = picture(VK_FORMAT_R8_UINT, size, 1);
    edges_  = picture(VK_FORMAT_R8_UNORM, size, 1);
    last_   = picture(kResult, size, 1, VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    for (uint32_t i = 0; i < kSizes; ++i) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image            = near_.image;
        vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
        vi.format           = VK_FORMAT_R16_SFLOAT;
        vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, i, 1, 0, 1};
        VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &sizes_[i]));
    }
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.maxLod = VK_LOD_CLAMP_NONE;
    VK_CHECK(vkCreateSampler(ctx_.device, &si, nullptr, &sampler_));

    constexpr VkDescriptorType                   kRead = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kWrite = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    std::array<VkDescriptorSetLayoutBinding, 10> bindings{};
    std::array<VkDescriptorBindingFlags, 10>     flags;
    flags.fill(VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT);  // each pass has only some of them
    for (uint32_t i = 0; i < bindings.size(); ++i) bindings[i] = {i, i == 3 ? VK_DESCRIPTOR_TYPE_SAMPLER : i >= 4 && i <= 8 ? kWrite : kRead, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    fi.bindingCount  = static_cast<uint32_t>(flags.size());
    fi.pBindingFlags = flags.data();
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.pNext        = &fi;
    li.bindingCount = static_cast<uint32_t>(bindings.size());
    li.pBindings    = bindings.data();
    VK_CHECK(vkCreateDescriptorSetLayout(ctx_.device, &li, nullptr, &setLayout_));
    const VkDescriptorPoolSize sizes[] = {{kRead, 4 * kSets}, {kWrite, 5 * kSets}, {VK_DESCRIPTOR_TYPE_SAMPLER, kSets}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets       = kSets;
    pi.poolSizeCount = static_cast<uint32_t>(std::size(sizes));
    pi.pPoolSizes    = sizes;
    VK_CHECK(vkCreateDescriptorPool(ctx_.device, &pi, nullptr, &pool_));
    const VkPushConstantRange  range{VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Constants)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount         = 1;
    pl.pSetLayouts            = &setLayout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges    = &range;
    VK_CHECK(vkCreatePipelineLayout(ctx_.device, &pl, nullptr, &layout_));

    const std::span<const unsigned char> codes[kPasses] = {gtao0, gtao1, gtao2, gtao3, gtao4};
    const VkSpecializationMapEntry       entry{0, 0, sizeof(directions)};
    const VkSpecializationInfo           constants{1, &entry, sizeof(directions), &directions};
    for (int i = 0; i < kPasses; ++i) {
        std::vector<uint32_t> code(codes[i].size() / 4);
        std::memcpy(code.data(), codes[i].data(), code.size() * 4);
        VkShaderModuleCreateInfo mi{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
        mi.codeSize = code.size() * 4;
        mi.pCode    = code.data();
        VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
        ci.stage.sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        ci.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
        ci.stage.pName = "main";
        if (i == 1) ci.stage.pSpecializationInfo = &constants;
        ci.layout      = layout_;
        VK_CHECK(vkCreateShaderModule(ctx_.device, &mi, nullptr, &ci.stage.module));
        VK_CHECK(vkCreateComputePipelines(ctx_.device, ctx_.pipelineCache, 1, &ci, nullptr, &passes_[i]));
        vkDestroyShaderModule(ctx_.device, ci.stage.module, nullptr);
    }
    for (VkDescriptorSet& set : sets_) {
        VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        ai.descriptorPool     = pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts        = &setLayout_;
        VK_CHECK(vkAllocateDescriptorSets(ctx_.device, &ai, &set));
    }
    struct Use { int pass; uint32_t binding; VkImageView view; VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL; };
    const Use        whole{half ? 4 : 0, 0, depth, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    std::vector<Use> uses = {whole, {1, 9, near_.view}, {1, 4, term_.view}, {1, 5, edges_.view}, {2, 1, term_.view}, {2, 2, edges_.view}, {2, 4, smooth_.view},
                             {3, 0, sizes_[0]}, {3, 1, smoothings > 1 ? term_.view : smooth_.view}, {5, 1, smooth_.view}, {5, 2, edges_.view}, {5, 4, term_.view}, {3, 4, result}, {3, 9, last_.view}};
    if (half) uses.insert(uses.end(), {{4, 4, half_.view}, {0, 0, half_.view}});
    for (uint32_t i = 0; i < kSizes; ++i) uses.push_back({0, 4 + i, sizes_[i]});
    for (int i = 0; i < kSets; ++i) uses.push_back({i, 3, VK_NULL_HANDLE});
    for (const Use& u : uses) {
        const VkDescriptorImageInfo info{u.binding == 3 ? sampler_ : VK_NULL_HANDLE, u.view, u.layout};
        VkWriteDescriptorSet        write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet          = sets_[u.pass];
        write.dstBinding      = u.binding;
        write.descriptorCount = 1;
        write.descriptorType  = bindings[u.binding].descriptorType;
        write.pImageInfo      = &info;
        vkUpdateDescriptorSets(ctx_.device, 1, &write, 0, nullptr);
    }
}

Gtao::~Gtao() {
    for (VkPipeline p : passes_) vkDestroyPipeline(ctx_.device, p, nullptr);
    vkDestroyPipelineLayout(ctx_.device, layout_, nullptr);
    vkDestroyDescriptorPool(ctx_.device, pool_, nullptr);
    vkDestroyDescriptorSetLayout(ctx_.device, setLayout_, nullptr);
    vkDestroySampler(ctx_.device, sampler_, nullptr);
    for (VkImageView v : sizes_) vkDestroyImageView(ctx_.device, v, nullptr);
    for (GpuImage* i : {&half_, &near_, &term_, &smooth_, &edges_, &last_}) ctx_.destroy(*i);
}

void Gtao::run(VkCommandBuffer cmd, const glm::vec4& lens, const glm::vec2& z, float radius, uint32_t picture, const glm::mat4* back, VkImage result) {
    // All of them start anew. Nothing else than what is written here is read.
    if (!kept_) back = nullptr;
    std::array<VkImageMemoryBarrier2, 7> start;
    std::array<VkImage, 7> images = {near_.image, term_.image, smooth_.image, edges_.image, result};
    uint32_t               count  = 5;
    if (half_.image) images[count++] = half_.image;
    if (!back) images[count++] = last_.image;
    for (size_t i = 0; i < count; ++i) {
        start[i]                  = {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        start[i].srcStageMask     = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        start[i].srcAccessMask    = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        start[i].dstStageMask     = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        start[i].dstAccessMask    = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        start[i].newLayout        = VK_IMAGE_LAYOUT_GENERAL;
        start[i].image            = images[i];
        start[i].subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, VK_REMAINING_MIP_LEVELS, 0, 1};
    }
    VkMemoryBarrier2 written{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    written.srcStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    written.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    written.dstStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    written.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;  // the second smoothing writes to where the first one has read
    VkMemoryBarrier2 copied{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    copied.srcStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
    copied.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    copied.dstStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    copied.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    VkDependencyInfo before{VK_STRUCTURE_TYPE_DEPENDENCY_INFO}, after{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    before.imageMemoryBarrierCount = count;
    if (back) {  // it was copied to at the end of the picture before
        before.memoryBarrierCount = 1;
        before.pMemoryBarriers    = &copied;
    }
    before.pImageMemoryBarriers    = start.data();
    after.memoryBarrierCount       = 1;
    after.pMemoryBarriers          = &written;
    vkCmdPipelineBarrier2(cmd, &before);

    // XeGTAO counts upwards in the world, and forwards from the camera.
    const glm::vec2 size(size_.width, size_.height);
    Constants       c{};
    c.size           = glm::ivec2(size);
    c.pixel          = 1.0f / size;
    c.depth          = {-z.y, -z.x};
    c.tangents       = 1.0f / glm::abs(glm::vec2(lens));
    c.toViewMul      = {2.0f / lens.x, -2.0f / std::abs(lens.y)};
    c.toViewAdd      = {(lens.z - 1.0f) / lens.x, (1.0f - lens.w) / std::abs(lens.y)};
    c.toViewMulPixel = c.toViewMul * c.pixel;
    c.radius         = radius;
    c.falloff        = 0.615f;
    c.noise          = static_cast<int>(picture % 64);
    for (const int set : {4, 0, 1, 2, 5, 3}) {
        if ((set == 4 && !half_.image) || (set == 5 && smoothings_ < 2)) continue;
        const int i = set == 5 ? 2 : set;
        c.last      = set == 5 || smoothings_ < 2 ? 1.0f : 0.0f;
        if (i == 3) {
            const Before b{back ? *back : glm::mat4(1.0f), 1.0f / size, z, back ? 1.0f : 0.0f, {}};
            vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(b), &b);
        } else vkCmdPushConstants(cmd, layout_, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(c), &c);
        const uint32_t w = i == 0 || i == 2 ? 16 : 8, h = i == 0 ? 16 : 8;  // pixels of a group: the first pass makes 2 x 2 at once, the third one 2 x 1
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, passes_[i]);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &sets_[set], 0, nullptr);
        vkCmdDispatch(cmd, (size_.width + w - 1) / w, (size_.height + h - 1) / h, 1);
        if (i == 3) written.dstStageMask |= VK_PIPELINE_STAGE_2_COPY_BIT, written.dstAccessMask |= VK_ACCESS_2_TRANSFER_READ_BIT;
        vkCmdPipelineBarrier2(cmd, &after);
    }
    VkImageCopy part{};
    part.srcSubresource = part.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    part.extent                               = {size_.width, size_.height, 1};
    vkCmdCopyImage(cmd, result, VK_IMAGE_LAYOUT_GENERAL, last_.image, VK_IMAGE_LAYOUT_GENERAL, 1, &part);
    kept_ = true;
}
