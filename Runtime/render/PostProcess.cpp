#include "render/PostProcess.h"

#include <algorithm>
#include <cmath>
#include <array>
#include <bit>
#include <iterator>

namespace shaders {
constexpr uint32_t resolveComp[] = {
#include "shaders/resolve.comp.inc"
};
constexpr uint32_t bloomComp[] = {
#include "shaders/bloom.comp.inc"
};
constexpr uint32_t wayComp[] = {
#include "shaders/way.comp.inc"
};
constexpr uint32_t steadyComp[] = {
#include "shaders/steady.comp.inc"
};
constexpr uint32_t aoComp[] = {
#include "shaders/ao.comp.inc"
};
constexpr uint32_t aoBlurComp[] = {
#include "shaders/ao_blur.comp.inc"
};
constexpr uint32_t finalVert[] = {
#include "shaders/final.vert.inc"
};
constexpr uint32_t finalFrag[] = {
#include "shaders/final.frag.inc"
};
}  // namespace shaders

namespace {

constexpr VkShaderStageFlags kStages = VK_SHADER_STAGE_COMPUTE_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
constexpr uint32_t           kSets   = 32;

VkShaderModule load(VkDevice device, std::span<const uint32_t> code) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = code.size_bytes();
    ci.pCode    = code.data();
    VkShaderModule module;
    VK_CHECK(vkCreateShaderModule(device, &ci, nullptr, &module));
    return module;
}

// What compute shaders have written can be read by the shaders that follow.
void written(VkCommandBuffer cmd) {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    b.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
    b.dstStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.memoryBarrierCount = 1;
    d.pMemoryBarriers    = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

// Makes images ready to be written by compute shaders, once the last frame has read them. What was in them is lost.
void discard(VkCommandBuffer cmd, std::span<const VkImage> images) {
    std::vector<VkImageMemoryBarrier2> barriers;
    for (const VkImage image : images) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask     = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        b.srcAccessMask    = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        b.dstStageMask     = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        b.dstAccessMask    = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        b.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout        = VK_IMAGE_LAYOUT_GENERAL;
        b.image            = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        barriers.push_back(b);
    }
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
    d.pImageMemoryBarriers    = barriers.data();
    vkCmdPipelineBarrier2(cmd, &d);
}

bool same(VkExtent2D a, VkExtent2D b) { return a.width == b.width && a.height == b.height; }

}  // namespace

bool PostProcess::Setup::operator==(const Setup& o) const {
    return same(window, o.window) && same(scene, o.scene) && samples == o.samples && output == o.output && depth == o.depth && occlusion == o.occlusion &&
           fineOcclusion == o.fineOcclusion && gtao == o.gtao && bloom == o.bloom && behind == o.behind && steady == o.steady && fsr == o.fsr && overlay == o.overlay;
}

PostProcess::PostProcess(VulkanContext& ctx) : ctx_(ctx) {
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.addressModeU = si.addressModeV = si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VK_CHECK(vkCreateSampler(ctx_.device, &si, nullptr, &nearest_));
    si.magFilter = si.minFilter = VK_FILTER_LINEAR;
    VK_CHECK(vkCreateSampler(ctx_.device, &si, nullptr, &sampler_));

    constexpr VkDescriptorType     kPicture = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, kPicture, 1, kStages, nullptr}, {1, kPicture, 1, kStages, nullptr}, {2, kPicture, 1, kStages, nullptr}, {3, kPicture, 1, kStages, nullptr},
        {4, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}, {5, kPicture, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}};
    std::array<VkDescriptorBindingFlags, std::size(bindings)> flags;
    flags.fill(VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT);  // each pass has only some of them
    VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    fi.bindingCount  = static_cast<uint32_t>(flags.size());
    fi.pBindingFlags = flags.data();
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.pNext        = &fi;
    li.bindingCount = static_cast<uint32_t>(std::size(bindings));
    li.pBindings    = bindings;
    VK_CHECK(vkCreateDescriptorSetLayout(ctx_.device, &li, nullptr, &setLayout_));

    const VkDescriptorPoolSize sizes[] = {{kPicture, 5 * kSets}, {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kSets}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets       = kSets;
    pi.poolSizeCount = 2;
    pi.pPoolSizes    = sizes;
    VK_CHECK(vkCreateDescriptorPool(ctx_.device, &pi, nullptr, &pool_));

    const VkPushConstantRange  range{kStages, 0, sizeof(Push)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount         = 1;
    pl.pSetLayouts            = &setLayout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges    = &range;
    VK_CHECK(vkCreatePipelineLayout(ctx_.device, &pl, nullptr, &layout_));

    for (int i = 0; i < 3; ++i) bloom_[i] = computePipeline(shaders::bloomComp, i);
    blur_   = computePipeline(shaders::aoBlurComp, 0);
    steady_ = computePipeline(shaders::steadyComp, 0);
    wayPass_ = computePipeline(shaders::wayComp, 0);
}

PostProcess::~PostProcess() {
    destroyTargets();
    destroyPipelines();
    for (VkPipeline p : {bloom_[0], bloom_[1], bloom_[2], blur_, steady_, wayPass_}) vkDestroyPipeline(ctx_.device, p, nullptr);
    vkDestroyPipelineLayout(ctx_.device, layout_, nullptr);
    vkDestroyDescriptorPool(ctx_.device, pool_, nullptr);
    vkDestroyDescriptorSetLayout(ctx_.device, setLayout_, nullptr);
    vkDestroySampler(ctx_.device, sampler_, nullptr);
    vkDestroySampler(ctx_.device, nearest_, nullptr);
}

void PostProcess::destroyTargets() {
    upscaler_.reset();
    gtao_.reset();
    vkDestroyImageView(ctx_.device, reactive_, nullptr);
    reactive_ = VK_NULL_HANDLE;
    for (GpuImage* i : {&color, &depth, &early, &scene, &behind, &occlusion, &overlay, &rawOcclusion_, &motion, &way_, &mixed_[0], &mixed_[1]}) ctx_.destroy(*i);
    for (auto* levels : {&down_, &up_}) {
        for (Level& l : *levels) ctx_.destroy(l.image);
        levels->clear();
    }
    downSets_.clear();
    upSets_.clear();
    vkResetDescriptorPool(ctx_.device, pool_, 0);
}

void PostProcess::destroyPipelines() {  // those that depend on the setup
    for (VkPipeline* p : {&resolve_, &occlusionPass_, &final_}) {
        vkDestroyPipeline(ctx_.device, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
}

bool PostProcess::prepare(const Setup& s) {
    if (s == setup_) return false;
    vkDeviceWaitIdle(ctx_.device);
    destroyTargets();
    const bool multisampled = s.samples != VK_SAMPLE_COUNT_1_BIT;
    if (s.samples != setup_.samples || s.output != setup_.output || s.occlusion != setup_.occlusion || !final_) {
        destroyPipelines();
        if (multisampled) resolve_ = computePipeline(shaders::resolveComp, static_cast<int>(s.samples));
        if (s.occlusion > 0) occlusionPass_ = computePipeline(shaders::aoComp, s.occlusion);
        final_ = finalPipeline(s.output);
    }
    setup_ = s;

    constexpr VkImageUsageFlags kDraw = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, kRead = VK_IMAGE_USAGE_SAMPLED_BIT, kWrite = VK_IMAGE_USAGE_STORAGE_BIT;
    constexpr VkImageUsageFlags kCopy = VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    constexpr VkImageUsageFlags kDepth = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    scene = target(s.scene, kColorFormat, kDraw | kRead | kWrite | kCopy);
    if (s.behind) {
        behindLevels = std::min(static_cast<uint32_t>(std::bit_width(std::max(s.scene.width, s.scene.height))), 7u);
        behind       = target(s.scene, kColorFormat, kRead | kCopy | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT, VK_SAMPLE_COUNT_1_BIT, behindLevels);
    }
    if (multisampled) {
        color       = target(s.scene, kColorFormat, kDraw | kRead | kCopy, VK_IMAGE_ASPECT_COLOR_BIT, s.samples);
        resolveSet_ = makeSet(VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, color.view, scene.view);
    }
    depth = target(s.scene, kDepthFormat, kDepth | (multisampled ? 0 : VK_IMAGE_USAGE_TRANSFER_DST_BIT), VK_IMAGE_ASPECT_DEPTH_BIT, s.samples);
    if (s.depth) early = target(s.scene, kDepthFormat, kDepth | kRead | (multisampled ? 0 : kCopy), VK_IMAGE_ASPECT_DEPTH_BIT);
    if (s.occlusion > 0) {
        const uint32_t part = s.fineOcclusion ? 1 : 2;
        occlusionSize_      = {std::max((s.scene.width + part - 1) / part, 1u), std::max((s.scene.height + part - 1) / part, 1u)};
        occlusion           = target(occlusionSize_, s.gtao ? Gtao::kResult : VK_FORMAT_R16G16_SFLOAT, kRead | kWrite | kCopy);
        if (s.gtao) gtao_ = std::make_unique<Gtao>(ctx_, occlusionSize_, !s.fineOcclusion, s.occlusion, s.fineOcclusion && s.steady ? 1 : 2, early.view, occlusion.view);
    }
    if (s.occlusion > 0 && !s.gtao) {
        rawOcclusion_       = target(occlusionSize_, VK_FORMAT_R16G16_SFLOAT, kRead | kWrite);
        occlusionSet_       = makeSet(early.view, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, rawOcclusion_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        blurSet_            = makeSet(rawOcclusion_.view, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, occlusion.view);
    }
    if (s.steady) {
        motion = target(s.scene, VK_FORMAT_R16G16_SFLOAT, kDraw | kRead);
        for (GpuImage& i : mixed_) i = target(s.window, kColorFormat, kRead | kWrite);
        for (int i = 0; i < 2; ++i) steadySets_[i] = makeSet(scene.view, mixed_[1 - i].view, motion.view, VK_NULL_HANDLE, mixed_[i].view, VK_IMAGE_LAYOUT_GENERAL, early.view);
        if (s.fsr) {
            way_    = target(s.scene, kColorFormat, kRead | kWrite);
            waySet_ = makeSet(scene.view, VK_NULL_HANDLE, motion.view, VK_NULL_HANDLE, way_.view, VK_IMAGE_LAYOUT_GENERAL, early.view);
            VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
            vi.image            = way_.image;
            vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
            vi.format           = kColorFormat;
            vi.components.r     = VK_COMPONENT_SWIZZLE_B;
            vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &reactive_));
            try {
                upscaler_ = std::make_unique<Upscaler>(ctx_, s.scene, s.window);
            } catch (const std::exception&) {  // the engine's own way works everywhere
            }
        }
    }
    const VkExtent2D large = s.steady ? s.window : s.scene;
    if (s.bloom) {
        // Down to about 8 pixels, so that the glow reaches equally far at each resolution. The last step counts for as much as it is needed.
        const float steps = std::clamp(std::log2(static_cast<float>(std::min(large.width, large.height)) / 8.0f), 2.0f, 9.0f);
        lastGlow_         = steps - std::ceil(steps) + 1.0f;
        VkExtent2D     size  = large;
        const VkFormat light = ctx_.smallLight ? VK_FORMAT_B10G11R11_UFLOAT_PACK32 : kColorFormat;
        do {
            size = {std::max(size.width / 2, 1u), std::max(size.height / 2, 1u)};
            down_.push_back({target(size, light, kRead | kWrite), size});
        } while (static_cast<float>(down_.size()) < std::ceil(steps));
        for (size_t i = 0; i + 1 < down_.size(); ++i) up_.push_back({target(down_[i].size, light, kRead | kWrite), down_[i].size});
        for (size_t i = 0; i < down_.size(); ++i) downSets_.push_back(makeSet(i ? down_[i - 1].image.view : scene.view, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, down_[i].image.view));
        if (s.steady) for (int i = 0; i < 2; ++i) firstDown_[i] = makeSet(mixed_[i].view, VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE, down_[0].image.view);
        for (size_t i = 0; i < up_.size(); ++i) {
            upSets_.push_back(makeSet(i + 1 < up_.size() ? up_[i + 1].image.view : down_.back().image.view, down_[i].image.view, VK_NULL_HANDLE, VK_NULL_HANDLE, up_[i].image.view));
        }
    }
    if (s.overlay) overlay = target(s.window, kOverlayFormat, kDraw | kRead);
    for (int i = 0; i < 2; ++i) finalSets_[i] = makeSet(s.steady ? mixed_[i].view : scene.view, s.bloom ? up_[0].image.view : VK_NULL_HANDLE, overlay.view, VK_NULL_HANDLE, VK_NULL_HANDLE);
    return true;
}

GpuImage PostProcess::target(VkExtent2D size, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect, VkSampleCountFlagBits samples, uint32_t levels) {
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = format;
    ii.extent      = {size.width, size.height, 1};
    ii.mipLevels   = levels;
    ii.arrayLayers = 1;
    ii.samples     = samples;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = usage;
    return ctx_.createImage(ii, aspect);
}

VkDescriptorSet PostProcess::makeSet(VkImageView source, VkImageView other, VkImageView overlayView, VkImageView samples, VkImageView result, VkImageLayout sourceLayout, VkImageView depthView) {
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool     = pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts        = &setLayout_;
    VkDescriptorSet set;
    VK_CHECK(vkAllocateDescriptorSets(ctx_.device, &ai, &set));
    const VkDescriptorImageInfo images[] = {{sampler_, source, sourceLayout}, {sampler_, other, VK_IMAGE_LAYOUT_GENERAL}, {sampler_, overlayView, VK_IMAGE_LAYOUT_GENERAL},
                                            {nearest_, samples, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, {VK_NULL_HANDLE, result, VK_IMAGE_LAYOUT_GENERAL}, {nearest_, depthView, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
    for (uint32_t i = 0; i < std::size(images); ++i) {
        if (!images[i].imageView) continue;
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet          = set;
        write.dstBinding      = i;
        write.descriptorCount = 1;
        write.descriptorType  = i == 4 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo      = &images[i];
        vkUpdateDescriptorSets(ctx_.device, 1, &write, 0, nullptr);
    }
    return set;
}

VkPipeline PostProcess::computePipeline(std::span<const uint32_t> code, int constant) {
    const VkSpecializationMapEntry entry{0, 0, sizeof(constant)};
    const VkSpecializationInfo     constants{1, &entry, sizeof(constant), &constant};
    VkComputePipelineCreateInfo    ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage.sType               = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage               = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module              = load(ctx_.device, code);
    ci.stage.pName               = "main";
    ci.stage.pSpecializationInfo = &constants;
    ci.layout                    = layout_;
    VkPipeline pipeline;
    VK_CHECK(vkCreateComputePipelines(ctx_.device, ctx_.pipelineCache, 1, &ci, nullptr, &pipeline));
    vkDestroyShaderModule(ctx_.device, ci.stage.module, nullptr);
    return pipeline;
}

VkPipeline PostProcess::finalPipeline(VkFormat format) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    for (int i = 0; i < 2; ++i) {
        stages[i].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[i].stage  = i ? VK_SHADER_STAGE_FRAGMENT_BIT : VK_SHADER_STAGE_VERTEX_BIT;
        stages[i].module = load(ctx_.device, i ? std::span<const uint32_t>(shaders::finalFrag) : std::span<const uint32_t>(shaders::finalVert));
        stages[i].pName  = "main";
    }
    const VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineInputAssemblyStateCreateInfo     assembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    assembly.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo viewport{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewport.viewportCount = viewport.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
    VkPipelineColorBlendAttachmentState attachment{};
    attachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = 1;
    blend.pAttachments    = &attachment;
    const VkDynamicState             states[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates    = states;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount    = 1;
    rendering.pColorAttachmentFormats = &format;

    VkGraphicsPipelineCreateInfo ci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    ci.pNext               = &rendering;
    ci.stageCount          = 2;
    ci.pStages             = stages;
    ci.pVertexInputState   = &vertexInput;
    ci.pInputAssemblyState = &assembly;
    ci.pViewportState      = &viewport;
    ci.pRasterizationState = &raster;
    ci.pMultisampleState   = &multisample;
    ci.pColorBlendState    = &blend;
    ci.pDynamicState       = &dynamic;
    ci.layout              = layout_;
    VkPipeline pipeline;
    VK_CHECK(vkCreateGraphicsPipelines(ctx_.device, ctx_.pipelineCache, 1, &ci, nullptr, &pipeline));
    for (const auto& s : stages) vkDestroyShaderModule(ctx_.device, s.module, nullptr);
    return pipeline;
}

void PostProcess::run(VkCommandBuffer cmd, VkPipeline pipeline, VkDescriptorSet set, const Push& push, VkExtent2D size) {
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, layout_, kStages, 0, sizeof(push), &push);
    vkCmdDispatch(cmd, (size.width + 7) / 8, (size.height + 7) / 8, 1);
}

void PostProcess::findOcclusion(VkCommandBuffer cmd, const glm::vec4& lens, const glm::vec2& z, float radius, bool flat, uint32_t picture, const glm::mat4* back) {
    if (gtao_) return gtao_->run(cmd, lens, z, radius, picture, back, occlusion.image);
    const VkImage images[] = {rawOcclusion_.image, occlusion.image};
    discard(cmd, images);
    const Push push{lens, {z, radius, flat ? 1.0f : 0.0f},
                    {1.0f / float(occlusionSize_.width), 1.0f / float(occlusionSize_.height), 1.0f / float(setup_.scene.width), 1.0f / float(setup_.scene.height)}};
    run(cmd, occlusionPass_, occlusionSet_, push, occlusionSize_);
    written(cmd);
    run(cmd, blur_, blurSet_, {}, occlusionSize_);
    written(cmd);
}

void PostProcess::copyBehind(VkCommandBuffer cmd) {
    copyDown(cmd, colorImage(), color.image ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL, setup_.scene, color.image != VK_NULL_HANDLE, behind.image, setup_.scene, behindLevels);
}

void PostProcess::copyDown(VkCommandBuffer cmd, VkImage from, VkImageLayout layout, VkExtent2D size, bool samples, VkImage to, VkExtent2D toSize, uint32_t levels) {
    constexpr VkPipelineStageFlags2 kUsers = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    constexpr VkAccessFlags2        kUse   = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    const auto turn = [&](VkImage image, uint32_t level, uint32_t count, VkImageLayout before, VkImageLayout after, bool used, bool willBeUsed) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask     = used ? kUsers : VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        b.srcAccessMask    = used ? kUse : VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.dstStageMask     = willBeUsed ? kUsers : VK_PIPELINE_STAGE_2_TRANSFER_BIT;
        b.dstAccessMask    = willBeUsed ? kUse : VK_ACCESS_2_TRANSFER_READ_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.oldLayout        = before;
        b.newLayout        = after;
        b.image            = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, count, 0, 1};
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.imageMemoryBarrierCount = 1;
        d.pImageMemoryBarriers    = &b;
        vkCmdPipelineBarrier2(cmd, &d);
    };
    constexpr VkImageLayout kSource = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kTarget = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, kReadable = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    const auto at = [&](uint32_t level) { return VkOffset3D{static_cast<int32_t>(std::max(toSize.width >> level, 1u)), static_cast<int32_t>(std::max(toSize.height >> level, 1u)), 1}; };
    const auto blit = [&](VkImage source, uint32_t level, VkOffset3D sourceSize, uint32_t target) {
        VkImageBlit part{};
        part.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
        part.srcOffsets[1]  = sourceSize;
        part.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, target, 0, 1};
        part.dstOffsets[1]  = at(target);
        vkCmdBlitImage(cmd, source, kSource, to, kTarget, 1, &part, VK_FILTER_LINEAR);
    };
    turn(from, 0, 1, layout, kSource, true, false);
    turn(to, 0, levels, VK_IMAGE_LAYOUT_UNDEFINED, kTarget, true, false);
    if (samples) {
        VkImageResolve all{};
        all.srcSubresource = all.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        all.extent         = {size.width, size.height, 1};
        vkCmdResolveImage(cmd, from, kSource, to, kTarget, 1, &all);
    } else {
        blit(from, 0, {static_cast<int32_t>(size.width), static_cast<int32_t>(size.height), 1}, 0);
    }
    for (uint32_t i = 1; i < levels; ++i) {
        turn(to, i - 1, 1, kTarget, kSource, false, false);
        blit(to, i - 1, at(i - 1), i);
    }
    if (levels > 1) turn(to, 0, levels - 1, kSource, kReadable, false, true);
    turn(to, levels - 1, 1, kTarget, kReadable, false, true);
    turn(from, 0, 1, kSource, layout, false, true);
}

void PostProcess::finishScene(VkCommandBuffer cmd, const Steady& steady) {
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask     = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    b.srcAccessMask    = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    b.dstStageMask     = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    b.dstAccessMask    = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b.oldLayout        = color.image ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    b.newLayout        = color.image ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    b.image            = colorImage();
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers    = &b;
    vkCmdPipelineBarrier2(cmd, &d);

    std::vector<VkImage> images;
    if (color.image) images.push_back(scene.image);
    for (const auto* levels : {&down_, &up_}) for (const Level& l : *levels) images.push_back(l.image.image);
    if (setup_.steady) {
        newest_ = 1 - newest_;
        images.push_back(mixed_[newest_].image);
        if (!steady.before) images.push_back(mixed_[1 - newest_].image);  // it has nothing yet
    }
    if (upscaler_) images.push_back(way_.image);
    if (!images.empty()) discard(cmd, images);
    if (color.image) {
        run(cmd, resolve_, resolveSet_, {}, setup_.scene);
        written(cmd);
    }
    VkExtent2D from = setup_.scene;
    if (setup_.steady) {
        Push push;
        push.a = {steady.shift, static_cast<float>(steady.before), static_cast<float>(from.width) / static_cast<float>(setup_.window.width)};
        push.m = steady.back;
        if (upscaler_) {
            run(cmd, wayPass_, waySet_, push, from);
            VkImageMemoryBarrier2 readable{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
            readable.srcStageMask     = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            readable.srcAccessMask    = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
            readable.dstStageMask     = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
            readable.dstAccessMask    = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
            readable.oldLayout        = VK_IMAGE_LAYOUT_GENERAL;
            readable.newLayout        = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            readable.image            = way_.image;
            readable.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            d.pImageMemoryBarriers    = &readable;
            vkCmdPipelineBarrier2(cmd, &d);
            upscaler_->run(cmd, {scene.image, early.image, way_.image, mixed_[newest_].image, scene.view, early.view, way_.view, reactive_, mixed_[newest_].view,
                                 steady.shift * glm::vec2(from.width, from.height), steady.seconds, steady.near_, steady.far_, steady.angle, !steady.before});
        } else {
            run(cmd, steady_, steadySets_[newest_], push, setup_.window);
        }
        written(cmd);
        from = setup_.window;
    }
    for (size_t i = 0; i < down_.size(); ++i) {
        run(cmd, bloom_[i ? 1 : 0], !i && setup_.steady ? firstDown_[newest_] : downSets_[i], {{1.0f / float(from.width), 1.0f / float(from.height), 0.0f, 0.0f}}, down_[i].size);
        written(cmd);
        from = down_[i].size;
    }
    for (size_t i = up_.size(); i-- > 0;) {
        run(cmd, bloom_[2], upSets_[i], {{1.0f / float(from.width), 1.0f / float(from.height), i + 1 == up_.size() ? 0.7f * lastGlow_ : 0.7f, 0.0f}}, up_[i].size);
        written(cmd);
        from = up_[i].size;
    }
}

void PostProcess::draw(VkCommandBuffer cmd, const Look& look, bool withOverlay) {
    const Push push{{float(look.toneMapping), look.contrast, look.saturation, setup_.bloom ? look.bloom : 0.0f},
                    {1.0f / float(setup_.scene.width), 1.0f / float(setup_.scene.height), same(setup_.scene, setup_.window) || setup_.steady ? 0.0f : 1.0f,
                     setup_.steady ? glm::mix(0.3f, 0.1f, float(setup_.scene.width) / float(setup_.window.width)) : 0.0f},
                    {float(look.screen), look.white, look.peak, withOverlay ? 1.0f : 0.0f}};
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, final_);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &finalSets_[newest_], 0, nullptr);
    vkCmdPushConstants(cmd, layout_, kStages, 0, sizeof(push), &push);
    vkCmdDraw(cmd, 3, 1, 0, 0);
}
