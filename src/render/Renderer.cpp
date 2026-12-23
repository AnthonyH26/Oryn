#include "render/Renderer.h"

#include "core/Window.h"
#include "render/MeshLibrary.h"
#include "render/VulkanContext.h"
#include "scene/Camera.h"
#include "scene/Scene.h"

#include <imgui.h>
#include <imgui_impl_vulkan.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <vector>

#ifndef SHADER_DIR
#define SHADER_DIR "shaders/"
#endif

namespace {

constexpr int      kMaxLights     = 16;
constexpr uint32_t kShadowMapSize = 2048;
constexpr VkFormat kShadowFormat  = VK_FORMAT_D32_SFLOAT;

// Must match shaders/frame.glsl.
struct FrameUBO {
    struct Light {
        glm::vec4 positionRange;
        glm::vec4 color;
    };
    glm::mat4 viewProj;
    glm::mat4 lightViewProj;
    glm::vec4 cameraPos;
    glm::vec4 toSun;     // w = shadows on
    glm::vec4 sunColor;
    glm::vec4 params;    // ambient, light count, shadow texel size
    Light     lights[kMaxLights];
};

enum ShadingMode : int { kLit = 0, kLitGradient = 1, kUnlit = 2 };

struct PushData {
    glm::mat4 model;
    glm::vec4 color;
    glm::vec4 params;  // shading mode, roughness, metallic, emissive
};
static_assert(sizeof(PushData) <= 128, "push constants must fit the guaranteed 128 bytes");

constexpr VkShaderStageFlags kPushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

glm::vec3 toLinear(const glm::vec3& srgb) { return glm::pow(glm::max(srgb, glm::vec3(0.0f)), glm::vec3(2.2f)); }

// Orthographic view from the sun around the camera's focus point. `texelSize` is in world units.
glm::mat4 sunViewProj(const glm::vec3& toSun, const Camera& camera, float& texelSize) {
    // Grow in powers of two and move in whole texels, so shadow edges don't shimmer.
    const float     radius = 12.0f * std::exp2(std::ceil(std::log2(std::clamp(camera.distance * 1.6f, 12.0f, 96.0f) / 12.0f)));
    const glm::vec3 up     = std::abs(toSun.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
    const glm::mat4 view   = glm::lookAt(toSun, glm::vec3(0.0f), up);
    glm::vec3       c      = glm::vec3(view * glm::vec4(camera.target, 1.0f));
    texelSize              = 2.0f * radius / static_cast<float>(kShadowMapSize);
    c.x                    = std::floor(c.x / texelSize) * texelSize;
    c.y                    = std::floor(c.y / texelSize) * texelSize;
    const float depth      = radius * 3.0f;  // also catches casters outside the view, towards the sun
    return glm::ortho(c.x - radius, c.x + radius, c.y - radius, c.y + radius, -c.z - depth, -c.z + depth) * view;
}

}  // namespace

Renderer::Renderer(VulkanContext& ctx, Window& window)
    : ctx_(ctx), window_(window), swapchain_(ctx, window.framebufferExtent(), ctx.msaaSamples) {
    createShadowMap();
    createDescriptors();
    createPipelines();
    uploadMeshes();
    createFrames();
}

Renderer::~Renderer() {
    VkDevice d = ctx_.device;
    vkDeviceWaitIdle(d);

    for (Frame& f : frames_) {
        vkDestroyFence(d, f.inFlight, nullptr);
        vkDestroySemaphore(d, f.imageAvailable, nullptr);
        destroyBuffer(f.uniforms);
    }
    vkDestroyCommandPool(d, commandPool_, nullptr);
    for (ImportedMesh& m : imported_) {
        destroyBuffer(m.vertices);
        destroyBuffer(m.indices);
    }
    destroyBuffer(indexBuffer_);
    destroyBuffer(vertexBuffer_);
    vkDestroySampler(d, shadowSampler_, nullptr);
    vkDestroyImageView(d, shadowMap_.view, nullptr);
    vkDestroyImage(d, shadowMap_.image, nullptr);
    vkFreeMemory(d, shadowMap_.memory, nullptr);
    vkDestroyPipeline(d, shadowPipeline_, nullptr);
    vkDestroyPipeline(d, linePipeline_, nullptr);
    vkDestroyPipeline(d, wirePipeline_, nullptr);
    vkDestroyPipeline(d, solidPipeline_, nullptr);
    vkDestroyPipelineLayout(d, pipelineLayout_, nullptr);
    vkDestroyDescriptorPool(d, descriptorPool_, nullptr);
    vkDestroyDescriptorSetLayout(d, setLayout_, nullptr);
    // swapchain_ is destroyed by its own destructor after this.
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------

void Renderer::createShadowMap() {
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = kShadowFormat;
    ii.extent      = {kShadowMapSize, kShadowMapSize, 1};
    ii.mipLevels   = 1;
    ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VK_CHECK(vkCreateImage(ctx_.device, &ii, nullptr, &shadowMap_.image));

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(ctx_.device, shadowMap_.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = ctx_.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK_CHECK(vkAllocateMemory(ctx_.device, &ai, nullptr, &shadowMap_.memory));
    VK_CHECK(vkBindImageMemory(ctx_.device, shadowMap_.image, shadowMap_.memory, 0));

    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image            = shadowMap_.image;
    vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    vi.format           = kShadowFormat;
    vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &shadowMap_.view));

    // Filtered comparisons give softer edges but are optional for depth formats.
    VkFormatProperties props;
    vkGetPhysicalDeviceFormatProperties(ctx_.physicalDevice, kShadowFormat, &props);
    const bool linear = props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;

    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter     = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    si.minFilter     = si.magFilter;
    si.addressModeU  = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeV  = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeW  = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.compareEnable = VK_TRUE;
    si.compareOp     = VK_COMPARE_OP_LESS_OR_EQUAL;
    VK_CHECK(vkCreateSampler(ctx_.device, &si, nullptr, &shadowSampler_));
}

void Renderer::createDescriptors() {
    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding         = 0;
    bindings[0].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags      = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding         = 1;
    bindings[1].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;

    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 2;
    li.pBindings    = bindings;
    VK_CHECK(vkCreateDescriptorSetLayout(ctx_.device, &li, nullptr, &setLayout_));

    VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kFramesInFlight},
                                        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kFramesInFlight}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets       = kFramesInFlight;
    pi.poolSizeCount = 2;
    pi.pPoolSizes    = poolSizes;
    VK_CHECK(vkCreateDescriptorPool(ctx_.device, &pi, nullptr, &descriptorPool_));

    VkPushConstantRange pushRange{kPushStages, 0, sizeof(PushData)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount         = 1;
    pl.pSetLayouts            = &setLayout_;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges    = &pushRange;
    VK_CHECK(vkCreatePipelineLayout(ctx_.device, &pl, nullptr, &pipelineLayout_));
}

VkShaderModule Renderer::loadShader(const std::string& path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("Failed to open shader: " + path);
    const size_t size = static_cast<size_t>(file.tellg());
    std::vector<uint32_t> code((size + 3) / 4);
    file.seekg(0);
    file.read(reinterpret_cast<char*>(code.data()), static_cast<std::streamsize>(size));

    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = size;
    ci.pCode    = code.data();
    VkShaderModule module;
    VK_CHECK(vkCreateShaderModule(ctx_.device, &ci, nullptr, &module));
    return module;
}

void Renderer::createPipelines() {
    VkShaderModule vert = loadShader(SHADER_DIR "mesh.vert.spv");
    VkShaderModule frag = loadShader(SHADER_DIR "mesh.frag.spv");

    solidPipeline_ = createPipeline({VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_POLYGON_MODE_FILL, false}, vert, frag);
    linePipeline_  = createPipeline({VK_PRIMITIVE_TOPOLOGY_LINE_LIST, VK_POLYGON_MODE_FILL, false}, vert, frag);
    if (ctx_.wireframeSupported) {
        wirePipeline_ = createPipeline({VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_POLYGON_MODE_LINE, true}, vert, frag);
    }

    VkShaderModule shadow = loadShader(SHADER_DIR "shadow.vert.spv");
    PipelineDesc   shadowDesc;
    shadowDesc.shadowMap = true;
    shadowPipeline_      = createPipeline(shadowDesc, shadow, VK_NULL_HANDLE);
    vkDestroyShaderModule(ctx_.device, shadow, nullptr);

    vkDestroyShaderModule(ctx_.device, frag, nullptr);
    vkDestroyShaderModule(ctx_.device, vert, nullptr);
}

VkPipeline Renderer::createPipeline(const PipelineDesc& desc, VkShaderModule vert, VkShaderModule frag) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[0].stage  = VK_SHADER_STAGE_VERTEX_BIT;
    stages[0].module = vert;
    stages[0].pName  = "main";
    stages[1].sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    stages[1].stage  = VK_SHADER_STAGE_FRAGMENT_BIT;
    stages[1].module = frag;
    stages[1].pName  = "main";

    VkVertexInputBindingDescription binding{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attributes[2] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, position)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal)},
    };
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertexInput.vertexBindingDescriptionCount   = 1;
    vertexInput.pVertexBindingDescriptions      = &binding;
    vertexInput.vertexAttributeDescriptionCount = desc.shadowMap ? 1 : 2;
    vertexInput.pVertexAttributeDescriptions    = attributes;

    VkPipelineInputAssemblyStateCreateInfo inputAssembly{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    inputAssembly.topology = desc.topology;

    VkPipelineViewportStateCreateInfo viewportState{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    viewportState.viewportCount = 1;
    viewportState.scissorCount  = 1;

    VkPipelineRasterizationStateCreateInfo raster{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    raster.polygonMode = desc.polygonMode;
    raster.cullMode    = VK_CULL_MODE_NONE;  // planes are visible from both sides
    raster.frontFace   = VK_FRONT_FACE_COUNTER_CLOCKWISE;
    raster.lineWidth   = 1.0f;
    if (desc.depthBias) {
        // Pull the selection wireframe slightly towards the camera so it sits on top of the surface.
        raster.depthBiasEnable         = VK_TRUE;
        raster.depthBiasConstantFactor = -2.0f;
        raster.depthBiasSlopeFactor    = -1.5f;
    }
    if (desc.shadowMap) {
        raster.depthBiasEnable         = VK_TRUE;
        raster.depthBiasConstantFactor = 1.0f;
        raster.depthBiasSlopeFactor    = 1.5f;
    }

    VkPipelineMultisampleStateCreateInfo multisample{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    multisample.rasterizationSamples = desc.shadowMap ? VK_SAMPLE_COUNT_1_BIT : swapchain_.samples;

    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable  = VK_TRUE;
    depth.depthWriteEnable = VK_TRUE;
    depth.depthCompareOp   = VK_COMPARE_OP_LESS_OR_EQUAL;

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = desc.shadowMap ? 0 : 1;
    blend.pAttachments    = &blendAttachment;

    VkDynamicState dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = 2;
    dynamic.pDynamicStates    = dynamicStates;

    VkPipelineRenderingCreateInfo renderingInfo{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    renderingInfo.colorAttachmentCount    = desc.shadowMap ? 0 : 1;
    renderingInfo.pColorAttachmentFormats = &swapchain_.format;
    renderingInfo.depthAttachmentFormat   = desc.shadowMap ? kShadowFormat : swapchain_.depthFormat;

    VkGraphicsPipelineCreateInfo pci{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    pci.pNext               = &renderingInfo;
    pci.stageCount          = desc.shadowMap ? 1 : 2;
    pci.pStages             = stages;
    pci.pVertexInputState   = &vertexInput;
    pci.pInputAssemblyState = &inputAssembly;
    pci.pViewportState      = &viewportState;
    pci.pRasterizationState = &raster;
    pci.pMultisampleState   = &multisample;
    pci.pDepthStencilState  = &depth;
    pci.pColorBlendState    = &blend;
    pci.pDynamicState       = &dynamic;
    pci.layout              = pipelineLayout_;

    VkPipeline pipeline;
    VK_CHECK(vkCreateGraphicsPipelines(ctx_.device, VK_NULL_HANDLE, 1, &pci, nullptr, &pipeline));
    return pipeline;
}

void Renderer::uploadMeshes() {
    std::vector<Vertex>   vertices;
    std::vector<uint32_t> indices;
    auto append = [&](const MeshData& m) {
        MeshRange r{static_cast<uint32_t>(indices.size()), static_cast<uint32_t>(m.indices.size()),
                    static_cast<int32_t>(vertices.size())};
        vertices.insert(vertices.end(), m.vertices.begin(), m.vertices.end());
        indices.insert(indices.end(), m.indices.begin(), m.indices.end());
        return r;
    };

    for (int i = 0; i < kPrimitiveCount; ++i) {
        primitiveRanges_[i] = append(primitiveMesh(static_cast<PrimitiveType>(i)));
    }

    GridMesh  grid = generateGrid(20, 1.0f);
    MeshRange all  = append(grid.mesh);
    gridRange_     = {all.firstIndex, grid.gridIndexCount, all.vertexOffset};
    axisXRange_    = {all.firstIndex + grid.gridIndexCount, 2, all.vertexOffset};
    axisZRange_    = {all.firstIndex + grid.gridIndexCount + 2, 2, all.vertexOffset};

    vertexBuffer_ = createBuffer(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, vertices.size() * sizeof(Vertex), vertices.data());
    indexBuffer_  = createBuffer(VK_BUFFER_USAGE_INDEX_BUFFER_BIT, indices.size() * sizeof(uint32_t), indices.data());
}

// Uploads models that were imported since the last frame.
void Renderer::uploadImportedMeshes() {
    for (int id = static_cast<int>(imported_.size()); id < MeshLibrary::count(); ++id) {
        const MeshData& m = MeshLibrary::get(id).data;
        ImportedMesh    mesh;
        mesh.vertices = createBuffer(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, m.vertices.size() * sizeof(Vertex), m.vertices.data());
        mesh.indices  = createBuffer(VK_BUFFER_USAGE_INDEX_BUFFER_BIT, m.indices.size() * sizeof(uint32_t), m.indices.data());
        mesh.range    = {0, static_cast<uint32_t>(m.indices.size()), 0};
        imported_.push_back(mesh);
    }
}

void Renderer::createFrames() {
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = ctx_.queueFamily;
    VK_CHECK(vkCreateCommandPool(ctx_.device, &pi, nullptr, &commandPool_));

    for (Frame& f : frames_) {
        VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        ai.commandPool        = commandPool_;
        ai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        ai.commandBufferCount = 1;
        VK_CHECK(vkAllocateCommandBuffers(ctx_.device, &ai, &f.cmd));

        VkSemaphoreCreateInfo si{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        VK_CHECK(vkCreateSemaphore(ctx_.device, &si, nullptr, &f.imageAvailable));

        VkFenceCreateInfo fi{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        fi.flags = VK_FENCE_CREATE_SIGNALED_BIT;  // first wait returns immediately
        VK_CHECK(vkCreateFence(ctx_.device, &fi, nullptr, &f.inFlight));

        f.uniforms = createBuffer(VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, sizeof(FrameUBO), nullptr);

        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dsai.descriptorPool     = descriptorPool_;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts        = &setLayout_;
        VK_CHECK(vkAllocateDescriptorSets(ctx_.device, &dsai, &f.descriptorSet));

        VkDescriptorBufferInfo bufferInfo{f.uniforms.buffer, 0, sizeof(FrameUBO)};
        VkDescriptorImageInfo  imageInfo{shadowSampler_, shadowMap_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet   writes[2]{};
        writes[0].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[0].dstSet          = f.descriptorSet;
        writes[0].dstBinding      = 0;
        writes[0].descriptorCount = 1;
        writes[0].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
        writes[0].pBufferInfo     = &bufferInfo;
        writes[1].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[1].dstSet          = f.descriptorSet;
        writes[1].dstBinding      = 1;
        writes[1].descriptorCount = 1;
        writes[1].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[1].pImageInfo      = &imageInfo;
        vkUpdateDescriptorSets(ctx_.device, 2, writes, 0, nullptr);
    }
}

// Host-visible, persistently mapped buffer. Fine for small editor data; a real engine
// would stage static meshes into device-local memory.
Renderer::Buffer Renderer::createBuffer(VkBufferUsageFlags usage, VkDeviceSize size, const void* data) {
    Buffer b;
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size        = size;
    bi.usage       = usage;
    bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VK_CHECK(vkCreateBuffer(ctx_.device, &bi, nullptr, &b.buffer));

    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(ctx_.device, b.buffer, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = ctx_.findMemoryType(
        req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    VK_CHECK(vkAllocateMemory(ctx_.device, &ai, nullptr, &b.memory));
    VK_CHECK(vkBindBufferMemory(ctx_.device, b.buffer, b.memory, 0));
    VK_CHECK(vkMapMemory(ctx_.device, b.memory, 0, VK_WHOLE_SIZE, 0, &b.mapped));
    if (data) std::memcpy(b.mapped, data, static_cast<size_t>(size));
    return b;
}

void Renderer::destroyBuffer(Buffer& b) {
    if (b.buffer) vkDestroyBuffer(ctx_.device, b.buffer, nullptr);
    if (b.memory) vkFreeMemory(ctx_.device, b.memory, nullptr);  // implicitly unmaps
    b = {};
}

// ---------------------------------------------------------------------------
// Per frame
// ---------------------------------------------------------------------------

void Renderer::recreateSwapchain() {
    VkExtent2D extent = window_.framebufferExtent();
    if (extent.width == 0 || extent.height == 0) return;  // minimized; main loop waits
    swapchain_.recreate(extent);
}

void Renderer::captureNextFrame(VkRect2D area, EngineHost::CaptureCallback done) {
    if (!swapchain_.canCopyFrom) return done({}, "this graphics driver does not support screenshots");
    captures_.push_back({area, std::move(done)});
}

// Copies the finished image into a buffer. Leaves the image in COLOR_ATTACHMENT_OPTIMAL, as it was.
void Renderer::recordCapture(VkCommandBuffer cmd, VkImage image) {
    captureBuffer_ = createBuffer(VK_BUFFER_USAGE_TRANSFER_DST_BIT, VkDeviceSize(swapchain_.extent.width) * swapchain_.extent.height * 4, nullptr);

    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask     = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    b.srcAccessMask    = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    b.dstStageMask     = VK_PIPELINE_STAGE_2_COPY_BIT;
    b.dstAccessMask    = VK_ACCESS_2_TRANSFER_READ_BIT;
    b.oldLayout        = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    b.newLayout        = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b.image            = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers    = &b;
    vkCmdPipelineBarrier2(cmd, &dep);

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent      = {swapchain_.extent.width, swapchain_.extent.height, 1};
    vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, captureBuffer_.buffer, 1, &region);

    std::swap(b.srcStageMask, b.dstStageMask);
    std::swap(b.oldLayout, b.newLayout);
    b.srcAccessMask = VK_ACCESS_2_NONE;
    b.dstAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;

    VkBufferMemoryBarrier2 toHost{VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2};
    toHost.srcStageMask          = VK_PIPELINE_STAGE_2_COPY_BIT;
    toHost.srcAccessMask         = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    toHost.dstStageMask          = VK_PIPELINE_STAGE_2_HOST_BIT;
    toHost.dstAccessMask         = VK_ACCESS_2_HOST_READ_BIT;
    toHost.buffer                = captureBuffer_.buffer;
    toHost.size                  = VK_WHOLE_SIZE;
    dep.bufferMemoryBarrierCount = 1;
    dep.pBufferMemoryBarriers    = &toHost;
    vkCmdPipelineBarrier2(cmd, &dep);
}

// Waits for the frame that was just submitted and hands out its pixels.
void Renderer::finishCaptures(Frame& frame) {
    VK_CHECK(vkWaitForFences(ctx_.device, 1, &frame.inFlight, VK_TRUE, UINT64_MAX));
    const auto*              pixels = static_cast<const uint8_t*>(captureBuffer_.mapped);
    const VkExtent2D         ext    = swapchain_.extent;
    const bool               bgra   = swapchain_.format == VK_FORMAT_B8G8R8A8_UNORM || swapchain_.format == VK_FORMAT_B8G8R8A8_SRGB;
    const std::vector<Capture> done = std::move(captures_);
    captures_.clear();
    for (const Capture& c : done) {
        const uint32_t x0 = std::min(static_cast<uint32_t>(std::max(c.area.offset.x, 0)), ext.width);
        const uint32_t y0 = std::min(static_cast<uint32_t>(std::max(c.area.offset.y, 0)), ext.height);
        const uint32_t w  = c.area.extent.width ? std::min(c.area.extent.width, ext.width - x0) : ext.width - x0;
        const uint32_t h  = c.area.extent.height ? std::min(c.area.extent.height, ext.height - y0) : ext.height - y0;
        if (w == 0 || h == 0) {
            c.done({}, "the viewport is not visible");
            continue;
        }
        CapturedImage image;
        image.width  = static_cast<int>(w);
        image.height = static_cast<int>(h);
        image.rgb.resize(size_t(w) * h * 3);
        uint8_t* out = image.rgb.data();
        for (uint32_t y = 0; y < h; ++y) {
            const uint8_t* in = pixels + (size_t(y0 + y) * ext.width + x0) * 4;
            for (uint32_t x = 0; x < w; ++x, in += 4) {
                *out++ = in[bgra ? 2 : 0];
                *out++ = in[1];
                *out++ = in[bgra ? 0 : 2];
            }
        }
        c.done(image, "");
    }
    destroyBuffer(captureBuffer_);
}

void Renderer::drawFrame(const Scene& scene, const Camera& camera, ImDrawData* ui) {
    uploadImportedMeshes();

    Frame& frame = frames_[frameIndex_];
    VK_CHECK(vkWaitForFences(ctx_.device, 1, &frame.inFlight, VK_TRUE, UINT64_MAX));

    uint32_t imageIndex = 0;
    VkResult acquire = vkAcquireNextImageKHR(ctx_.device, swapchain_.handle, UINT64_MAX, frame.imageAvailable,
                                             VK_NULL_HANDLE, &imageIndex);
    if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
        recreateSwapchain();
        return;
    }
    if (acquire != VK_SUCCESS && acquire != VK_SUBOPTIMAL_KHR) {
        throw std::runtime_error("Failed to acquire swapchain image");
    }

    // Only reset the fence once we know we will submit work that signals it.
    VK_CHECK(vkResetFences(ctx_.device, 1, &frame.inFlight));
    VK_CHECK(vkResetCommandBuffer(frame.cmd, 0));
    recordCommands(frame, imageIndex, scene, camera, ui);
    const bool capturing = captureBuffer_.buffer != VK_NULL_HANDLE;

    VkSemaphoreSubmitInfo waitInfo{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    waitInfo.semaphore = frame.imageAvailable;
    waitInfo.stageMask = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;

    VkSemaphoreSubmitInfo signalInfo{VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO};
    signalInfo.semaphore = swapchain_.renderFinished[imageIndex];
    signalInfo.stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;

    VkCommandBufferSubmitInfo cmdInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
    cmdInfo.commandBuffer = frame.cmd;

    VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
    submit.waitSemaphoreInfoCount   = 1;
    submit.pWaitSemaphoreInfos      = &waitInfo;
    submit.commandBufferInfoCount   = 1;
    submit.pCommandBufferInfos      = &cmdInfo;
    submit.signalSemaphoreInfoCount = 1;
    submit.pSignalSemaphoreInfos    = &signalInfo;
    VK_CHECK(vkQueueSubmit2(ctx_.queue, 1, &submit, frame.inFlight));
    if (capturing) finishCaptures(frame);

    VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    present.waitSemaphoreCount = 1;
    present.pWaitSemaphores    = &swapchain_.renderFinished[imageIndex];
    present.swapchainCount     = 1;
    present.pSwapchains        = &swapchain_.handle;
    present.pImageIndices      = &imageIndex;
    VkResult presentResult     = vkQueuePresentKHR(ctx_.queue, &present);

    const bool resized = window_.consumeResized();
    if (presentResult == VK_ERROR_OUT_OF_DATE_KHR || presentResult == VK_SUBOPTIMAL_KHR || resized) {
        recreateSwapchain();
    } else if (presentResult != VK_SUCCESS) {
        throw std::runtime_error("Failed to present swapchain image");
    }

    frameIndex_ = (frameIndex_ + 1) % kFramesInFlight;
}

// Expects the shared vertex/index buffers to be bound, and leaves them bound.
void Renderer::drawEntity(VkCommandBuffer cmd, const Entity& e, const glm::vec4& color, const glm::vec4& params) {
    const PushData push{e.modelMatrix(), color, params};
    vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);

    const VkDeviceSize offset = 0;
    if (e.meshId >= 0) {
        const ImportedMesh& m = imported_[static_cast<size_t>(e.meshId)];
        vkCmdBindVertexBuffers(cmd, 0, 1, &m.vertices.buffer, &offset);
        vkCmdBindIndexBuffer(cmd, m.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
        vkCmdDrawIndexed(cmd, m.range.indexCount, 1, 0, 0, 0);
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer_.buffer, &offset);
        vkCmdBindIndexBuffer(cmd, indexBuffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
    } else {
        const MeshRange& r = primitiveRanges_[static_cast<int>(e.type)];
        vkCmdDrawIndexed(cmd, r.indexCount, 1, r.firstIndex, r.vertexOffset, 0);
    }
}

void Renderer::recordCommands(Frame& frame, uint32_t imageIndex, const Scene& scene, const Camera& camera,
                              ImDrawData* ui) {
    VkCommandBuffer cmd = frame.cmd;
    const VkExtent2D ext = swapchain_.extent;
    const bool msaa = swapchain_.samples != VK_SAMPLE_COUNT_1_BIT;

    // Per-frame uniforms.
    glm::mat4 proj = camera.projection(float(ext.width) / float(ext.height));
    proj[1][1] *= -1.0f;  // Vulkan clip space has Y pointing down
    const Environment& env = scene.environment;
    float              shadowTexel = 0.0f;
    int                lightCount  = 0;
    FrameUBO           ubo{};
    ubo.viewProj      = proj * camera.view();
    ubo.lightViewProj = sunViewProj(env.directionToSun(), camera, shadowTexel);
    ubo.cameraPos     = glm::vec4(camera.position(), 1.0f);
    ubo.toSun         = glm::vec4(env.directionToSun(), env.shadows ? 1.0f : 0.0f);
    ubo.sunColor      = glm::vec4(toLinear(env.sunColor) * env.sunIntensity, 0.0f);
    for (const Entity& e : scene.entities) {
        if (e.kind != EntityKind::PointLight || lightCount == kMaxLights) continue;
        ubo.lights[lightCount++] = {glm::vec4(e.position, std::max(e.lightRange, 0.01f)),
                                    glm::vec4(toLinear(e.color) * e.lightIntensity, 0.0f)};
    }
    ubo.params = glm::vec4(env.ambient, static_cast<float>(lightCount), shadowTexel, 0.0f);
    std::memcpy(frame.uniforms.mapped, &ubo, sizeof(ubo));

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(cmd, &begin));

    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer_.buffer, &offset);
    vkCmdBindIndexBuffer(cmd, indexBuffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0, 1, &frame.descriptorSet, 0,
                            nullptr);

    // Sun shadow map. Always cleared, so its layout is valid even with shadows off. The map is shared by
    // all frames in flight; the first barrier waits for the previous frame to finish reading it.
    auto shadowBarrier = [&](VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage,
                             VkAccessFlags2 dstAccess, VkImageLayout from, VkImageLayout to) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask     = srcStage;
        b.srcAccessMask    = srcAccess;
        b.dstStageMask     = dstStage;
        b.dstAccessMask    = dstAccess;
        b.oldLayout        = from;
        b.newLayout        = to;
        b.image            = shadowMap_.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.imageMemoryBarrierCount = 1;
        d.pImageMemoryBarriers    = &b;
        vkCmdPipelineBarrier2(cmd, &d);
    };
    constexpr VkPipelineStageFlags2 kDepthStages =
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    shadowBarrier(VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    {
        VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depth.imageView               = shadowMap_.view;
        depth.imageLayout             = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        depth.loadOp                  = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depth.storeOp                 = VK_ATTACHMENT_STORE_OP_STORE;
        depth.clearValue.depthStencil = {1.0f, 0};
        const VkRect2D  area{{0, 0}, {kShadowMapSize, kShadowMapSize}};
        VkRenderingInfo pass{VK_STRUCTURE_TYPE_RENDERING_INFO};
        pass.renderArea       = area;
        pass.layerCount       = 1;
        pass.pDepthAttachment = &depth;
        vkCmdBeginRendering(cmd, &pass);
        if (env.shadows) {
            const VkViewport vp{0.0f, 0.0f, float(kShadowMapSize), float(kShadowMapSize), 0.0f, 1.0f};
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &area);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipeline_);
            for (const Entity& e : scene.entities) {
                if (e.kind == EntityKind::Mesh) drawEntity(cmd, e, {}, {});
            }
        }
        vkCmdEndRendering(cmd);
    }
    shadowBarrier(kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT,
                  VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL,
                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    // Transition attachments into rendering layouts.
    std::vector<VkImageMemoryBarrier2> barriers;
    auto colorBarrier = [](VkImage image, VkAccessFlags2 srcAccess) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask     = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        b.srcAccessMask    = srcAccess;
        b.dstStageMask     = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        b.dstAccessMask    = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        b.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout        = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        b.image            = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        return b;
    };
    barriers.push_back(colorBarrier(swapchain_.images[imageIndex], VK_ACCESS_2_NONE));
    if (msaa) barriers.push_back(colorBarrier(swapchain_.colorMsaa.image, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT));
    {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask     = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        b.srcAccessMask    = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        b.dstStageMask     = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        b.dstAccessMask    = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        b.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout        = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        b.image            = swapchain_.depth.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        barriers.push_back(b);
    }
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
    dep.pImageMemoryBarriers    = barriers.data();
    vkCmdPipelineBarrier2(cmd, &dep);

    // Render into the MSAA target and resolve into the swapchain image (or render directly without MSAA).
    VkRenderingAttachmentInfo colorAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    colorAttachment.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    colorAttachment.loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.clearValue.color = {{env.background.r, env.background.g, env.background.b, 1.0f}};
    if (msaa) {
        colorAttachment.imageView          = swapchain_.colorMsaa.view;
        colorAttachment.storeOp            = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        colorAttachment.resolveMode        = VK_RESOLVE_MODE_AVERAGE_BIT;
        colorAttachment.resolveImageView   = swapchain_.views[imageIndex];
        colorAttachment.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    } else {
        colorAttachment.imageView = swapchain_.views[imageIndex];
        colorAttachment.storeOp   = VK_ATTACHMENT_STORE_OP_STORE;
    }

    VkRenderingAttachmentInfo depthAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depthAttachment.imageView               = swapchain_.depth.view;
    depthAttachment.imageLayout             = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depthAttachment.loadOp                  = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAttachment.storeOp                 = VK_ATTACHMENT_STORE_OP_DONT_CARE;
    depthAttachment.clearValue.depthStencil = {1.0f, 0};

    VkRenderingInfo rendering{VK_STRUCTURE_TYPE_RENDERING_INFO};
    rendering.renderArea           = {{0, 0}, ext};
    rendering.layerCount           = 1;
    rendering.colorAttachmentCount = 1;
    rendering.pColorAttachments    = &colorAttachment;
    rendering.pDepthAttachment     = &depthAttachment;
    vkCmdBeginRendering(cmd, &rendering);

    VkViewport viewport{0.0f, 0.0f, static_cast<float>(ext.width), static_cast<float>(ext.height), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, ext};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &scissor);

    auto draw = [&](const MeshRange& range, const glm::mat4& model, const glm::vec3& color, int mode) {
        PushData push{model, glm::vec4(color, 1.0f), glm::vec4(float(mode), 0.0f, 0.0f, 0.0f)};
        vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
        vkCmdDrawIndexed(cmd, range.indexCount, 1, range.firstIndex, range.vertexOffset, 0);
    };

    // Scene objects.
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, solidPipeline_);
    for (const Entity& e : scene.entities) {
        if (e.kind != EntityKind::Mesh) continue;
        drawEntity(cmd, e, glm::vec4(e.color, 1.0f),
                   {float(e.gradient ? kLitGradient : kLit), e.roughness, e.metallic, e.emissive});
    }

    // Ground grid + coloured axes.
    if (settings.showGrid) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, linePipeline_);
        const glm::mat4 identity(1.0f);
        draw(gridRange_, identity, glm::vec3(0.24f, 0.25f, 0.28f), kUnlit);
        draw(axisXRange_, identity, glm::vec3(0.80f, 0.27f, 0.27f), kUnlit);
        draw(axisZRange_, identity, glm::vec3(0.27f, 0.45f, 0.85f), kUnlit);
    }

    // Selection outline.
    if (const Entity* sel = scene.selectedEntity();
        sel && sel->kind == EntityKind::Mesh && wirePipeline_ && settings.showSelectionOutline) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, wirePipeline_);
        drawEntity(cmd, *sel, {1.0f, 0.62f, 0.15f, 1.0f}, {float(kUnlit), 0.0f, 0.0f, 0.0f});
    }

    // Editor UI on top.
    if (ui) ImGui_ImplVulkan_RenderDrawData(ui, cmd);

    vkCmdEndRendering(cmd);

    if (!captures_.empty() && swapchain_.canCopyFrom) recordCapture(cmd, swapchain_.images[imageIndex]);

    // Transition the swapchain image for presentation.
    VkImageMemoryBarrier2 toPresent{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    toPresent.srcStageMask     = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    toPresent.srcAccessMask    = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    toPresent.dstStageMask     = VK_PIPELINE_STAGE_2_NONE;
    toPresent.dstAccessMask    = VK_ACCESS_2_NONE;
    toPresent.oldLayout        = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    toPresent.newLayout        = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    toPresent.image            = swapchain_.images[imageIndex];
    toPresent.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};

    VkDependencyInfo presentDep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    presentDep.imageMemoryBarrierCount = 1;
    presentDep.pImageMemoryBarriers    = &toPresent;
    vkCmdPipelineBarrier2(cmd, &presentDep);

    VK_CHECK(vkEndCommandBuffer(cmd));
}
