#include "render/Renderer.h"

#include "core/Window.h"
#include "render/MeshLibrary.h"
#include "render/TextureLibrary.h"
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

constexpr int      kMaxLights     = 32;
constexpr uint32_t kShadowMapSize = 2048;
constexpr int      kShadowLayers  = 16;    // for the lights of the scene: a point light needs 6, others 1
constexpr uint32_t kLayerSize     = 1024;
constexpr VkFormat kShadowFormat  = VK_FORMAT_D32_SFLOAT;

// Must match shaders/frame.glsl.
struct FrameUBO {
    struct Light {
        glm::vec4 positionRange;
        glm::vec4 color;      // w = type
        glm::vec4 direction;  // w = cosine of the outer edge of a spot light
        glm::vec4 params;     // cosine of the inner edge, first shadow layer or -1, shadow texel size
    };
    glm::mat4 viewProj;
    glm::mat4 lightViewProj;
    glm::vec4 cameraPos;
    glm::vec4 toSun;     // w = shadows on
    glm::vec4 sunColor;
    glm::vec4 params;    // ambient, light count, shadow texel size, exposure
    glm::vec4 fog;       // w = density
    Light     lights[kMaxLights];
    glm::mat4 shadowViewProj[kShadowLayers];
};

enum ShadingMode : int { kLit = 0, kLitGradient = 1, kPlain = 2, kUnlit = 3 };

constexpr uint32_t kTexturesPerSet = 5;
constexpr uint32_t kSetsPerPool    = 256;

struct PushData {
    glm::mat4 model;
    glm::vec4 color;
    glm::vec4 params;
    glm::vec4 emissive;
    glm::vec4 extra;
};
static_assert(sizeof(PushData) <= 128, "push constants must fit the guaranteed 128 bytes");

constexpr VkShaderStageFlags kPushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;

glm::vec3 toLinear(const glm::vec3& srgb) { return glm::pow(glm::max(srgb, glm::vec3(0.0f)), glm::vec3(2.2f)); }

// The four sides of a view, for skipping what is outside. Conservative: near and far are ignored.
class Frustum {
public:
    explicit Frustum(const glm::mat4& viewProj) {
        const glm::mat4 m = glm::transpose(viewProj);
        planes_ = {m[3] + m[0], m[3] - m[0], m[3] + m[1], m[3] - m[1]};
        for (glm::vec4& p : planes_) p /= std::max(glm::length(glm::vec3(p)), 1e-12f);
    }
    bool contains(const glm::vec3& center, float radius) const {
        return std::all_of(planes_.begin(), planes_.end(), [&](const glm::vec4& p) { return glm::dot(glm::vec3(p), center) + p.w >= -radius; });
    }

private:
    std::array<glm::vec4, 4> planes_;
};

// Orthographic view from a distant light around the camera's focus point. `texelSize` is in world units.
glm::mat4 sunViewProj(const glm::vec3& toSun, const Camera& camera, uint32_t mapSize, float& texelSize) {
    // Grow in powers of two and move in whole texels, so shadow edges don't shimmer.
    const float     radius = 12.0f * std::exp2(std::ceil(std::log2(std::clamp(camera.distance * 1.6f, 12.0f, 96.0f) / 12.0f)));
    const glm::vec3 up     = std::abs(toSun.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
    const glm::mat4 view   = glm::lookAt(toSun, glm::vec3(0.0f), up);
    glm::vec3       c      = glm::vec3(view * glm::vec4(camera.target, 1.0f));
    texelSize              = 2.0f * radius / static_cast<float>(mapSize);
    c.x                    = std::floor(c.x / texelSize) * texelSize;
    c.y                    = std::floor(c.y / texelSize) * texelSize;
    const float depth      = radius * 3.0f;  // also catches casters outside the view, towards the sun
    return glm::ortho(c.x - radius, c.x + radius, c.y - radius, c.y + radius, -c.z - depth, -c.z + depth) * view;
}

}  // namespace

Renderer::Renderer(VulkanContext& ctx, Window& window)
    : ctx_(ctx), window_(window), swapchain_(ctx, window.framebufferExtent(), ctx.msaaSamples), gpuTextures_(ctx) {
    white_      = gpuTextures_.create({1, 1, {255, 255, 255, 255}}, false);
    flatNormal_ = gpuTextures_.create({1, 1, {128, 128, 255, 255}}, false);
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
    for (Texture& t : textures_) gpuTextures_.destroy(t.image);
    gpuTextures_.destroy(white_);
    gpuTextures_.destroy(flatNormal_);
    for (const auto& [key, s] : samplers_) vkDestroySampler(d, s, nullptr);
    for (VkDescriptorPool p : texturePools_) vkDestroyDescriptorPool(d, p, nullptr);
    vkDestroyDescriptorSetLayout(d, textureLayout_, nullptr);
    vkDestroySampler(d, shadowSampler_, nullptr);
    for (VkImageView view : lightShadowLayers_) vkDestroyImageView(d, view, nullptr);
    for (GpuImage* image : {&shadowMap_, &lightShadows_}) {
        vkDestroyImageView(d, image->view, nullptr);
        vkDestroyImage(d, image->image, nullptr);
        vkFreeMemory(d, image->memory, nullptr);
    }
    vkDestroyPipeline(d, blendPipeline_, nullptr);
    vkDestroyPipeline(d, shadowCutoutPipeline_, nullptr);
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

GpuImage Renderer::createDepthImage(uint32_t size, uint32_t layers) {
    GpuImage          result;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = kShadowFormat;
    ii.extent      = {size, size, 1};
    ii.mipLevels   = 1;
    ii.arrayLayers = layers;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    VK_CHECK(vkCreateImage(ctx_.device, &ii, nullptr, &result.image));

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(ctx_.device, result.image, &req);
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    ai.allocationSize  = req.size;
    ai.memoryTypeIndex = ctx_.findMemoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VK_CHECK(vkAllocateMemory(ctx_.device, &ai, nullptr, &result.memory));
    VK_CHECK(vkBindImageMemory(ctx_.device, result.image, result.memory, 0));

    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image            = result.image;
    vi.viewType         = layers > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    vi.format           = kShadowFormat;
    vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, layers};
    VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &result.view));
    return result;
}

void Renderer::createShadowMap() {
    shadowMap_    = createDepthImage(kShadowMapSize, 1);
    lightShadows_ = createDepthImage(kLayerSize, kShadowLayers);
    for (uint32_t i = 0; i < kShadowLayers; ++i) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image            = lightShadows_.image;
        vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
        vi.format           = kShadowFormat;
        vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, i, 1};
        VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &lightShadowLayers_.emplace_back()));
    }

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
    VkDescriptorSetLayoutBinding bindings[3]{};
    bindings[0].binding         = 0;
    bindings[0].descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags      = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding         = 1;
    bindings[1].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags      = VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[2]                 = bindings[1];
    bindings[2].binding         = 2;

    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 3;
    li.pBindings    = bindings;
    VK_CHECK(vkCreateDescriptorSetLayout(ctx_.device, &li, nullptr, &setLayout_));

    VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kFramesInFlight},
                                        {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * kFramesInFlight}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets       = kFramesInFlight;
    pi.poolSizeCount = 2;
    pi.pPoolSizes    = poolSizes;
    VK_CHECK(vkCreateDescriptorPool(ctx_.device, &pi, nullptr, &descriptorPool_));

    VkDescriptorSetLayoutBinding maps[kTexturesPerSet]{};
    for (uint32_t i = 0; i < kTexturesPerSet; ++i) {
        maps[i] = {i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    }
    li.bindingCount = kTexturesPerSet;
    li.pBindings    = maps;
    VK_CHECK(vkCreateDescriptorSetLayout(ctx_.device, &li, nullptr, &textureLayout_));
    const VkDescriptorSetLayout layouts[] = {setLayout_, textureLayout_};

    VkPushConstantRange pushRange{kPushStages, 0, sizeof(PushData)};
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount         = 2;
    pl.pSetLayouts            = layouts;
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

    PipelineDesc blendDesc;
    blendDesc.blend = true;
    blendPipeline_  = createPipeline(blendDesc, vert, frag);

    VkShaderModule shadow       = loadShader(SHADER_DIR "shadow.vert.spv");
    VkShaderModule shadowCutout = loadShader(SHADER_DIR "shadow.frag.spv");
    PipelineDesc   shadowDesc;
    shadowDesc.shadowMap = true;
    shadowPipeline_      = createPipeline(shadowDesc, shadow, VK_NULL_HANDLE);
    shadowCutoutPipeline_ = createPipeline(shadowDesc, shadow, shadowCutout);
    vkDestroyShaderModule(ctx_.device, shadowCutout, nullptr);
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
    const VkVertexInputAttributeDescription attributes[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, position)},
        {1, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, normal)},
        {2, 0, VK_FORMAT_R32G32_SFLOAT, offsetof(Vertex, uv)},
        {3, 0, VK_FORMAT_R32G32B32A32_SFLOAT, offsetof(Vertex, tangent)},
        {4, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(Vertex, color)},
    };
    VkPipelineVertexInputStateCreateInfo vertexInput{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vertexInput.vertexBindingDescriptionCount   = 1;
    vertexInput.pVertexBindingDescriptions      = &binding;
    const VkVertexInputAttributeDescription shadowAttributes[] = {attributes[0], attributes[2], attributes[4]};
    vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(desc.shadowMap ? std::size(shadowAttributes) : std::size(attributes));
    vertexInput.pVertexAttributeDescriptions    = desc.shadowMap ? shadowAttributes : attributes;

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
    depth.depthWriteEnable = desc.blend ? VK_FALSE : VK_TRUE;
    depth.depthCompareOp   = VK_COMPARE_OP_LESS_OR_EQUAL;

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (desc.blend) {
        blendAttachment.blendEnable         = VK_TRUE;
        blendAttachment.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.colorBlendOp        = VK_BLEND_OP_ADD;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.alphaBlendOp        = VK_BLEND_OP_ADD;
    }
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
    pci.stageCount          = frag ? 2 : 1;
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

void Renderer::uploadAssets() {
    // Changed assets may still be in use by a frame in flight.
    bool waited = false;
    auto wait   = [&] {
        if (!waited) vkDeviceWaitIdle(ctx_.device);
        waited = true;
    };

    imported_.resize(static_cast<size_t>(MeshLibrary::count()));
    for (int id = 0; id < MeshLibrary::count(); ++id) {
        const MeshLibrary::Asset& asset = MeshLibrary::get(id);
        ImportedMesh&             mesh  = imported_[static_cast<size_t>(id)];
        if (mesh.version == asset.version) continue;
        if (mesh.version > 0) wait();
        destroyBuffer(mesh.vertices);
        destroyBuffer(mesh.indices);
        const MeshData& m = asset.data;
        mesh.vertices     = createBuffer(VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, m.vertices.size() * sizeof(Vertex), m.vertices.data());
        mesh.indices      = createBuffer(VK_BUFFER_USAGE_INDEX_BUFFER_BIT, m.indices.size() * sizeof(uint32_t), m.indices.data());
        mesh.version      = asset.version;
    }

    textures_.resize(static_cast<size_t>(TextureLibrary::count()));
    for (int id = 0; id < TextureLibrary::count(); ++id) {
        const TextureLibrary::Texture& source  = TextureLibrary::get(id);
        Texture&                       texture = textures_[static_cast<size_t>(id)];
        if (texture.version == source.version) continue;
        if (texture.version > 0) {
            wait();
            resetTextureSets();
            gpuTextures_.destroy(texture.image);
        }
        texture.image   = gpuTextures_.create(source.image, source.srgb);
        texture.version = source.version;
        TextureLibrary::releasePixels(id);
    }
}

VkSampler Renderer::sampler(const SamplerDesc& desc) {
    VkSampler& s = samplers_[desc.wrapU | desc.wrapV << 2 | (desc.nearest ? 16 : 0)];
    if (s) return s;
    auto mode = [](SamplerDesc::Wrap w) {
        return w == SamplerDesc::Clamp ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : w == SamplerDesc::Mirror ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    };
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter        = desc.nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    si.minFilter        = VK_FILTER_LINEAR;
    si.mipmapMode       = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU     = mode(desc.wrapU);
    si.addressModeV     = mode(desc.wrapV);
    si.addressModeW     = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.anisotropyEnable = ctx_.maxAnisotropy > 1.0f && !desc.nearest;
    si.maxAnisotropy    = ctx_.maxAnisotropy;
    si.maxLod           = VK_LOD_CLAMP_NONE;
    VK_CHECK(vkCreateSampler(ctx_.device, &si, nullptr, &s));
    return s;
}

// Base colour, metallic/roughness, normal, occlusion, emissive; -1 for none.
VkDescriptorSet Renderer::textureSet(const std::array<int, 5>& ids) {
    const auto [it, added] = textureSets_.try_emplace(ids, VK_NULL_HANDLE);
    if (!added) return it->second;

    if ((textureSets_.size() - 1) / kSetsPerPool >= texturePools_.size()) {
        const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, kSetsPerPool * kTexturesPerSet};
        VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        pi.maxSets       = kSetsPerPool;
        pi.poolSizeCount = 1;
        pi.pPoolSizes    = &size;
        VK_CHECK(vkCreateDescriptorPool(ctx_.device, &pi, nullptr, &texturePools_.emplace_back()));
    }
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool     = texturePools_[(textureSets_.size() - 1) / kSetsPerPool];
    ai.descriptorSetCount = 1;
    ai.pSetLayouts        = &textureLayout_;
    VK_CHECK(vkAllocateDescriptorSets(ctx_.device, &ai, &it->second));

    VkDescriptorImageInfo images[kTexturesPerSet]{};
    VkWriteDescriptorSet  writes[kTexturesPerSet]{};
    for (uint32_t i = 0; i < kTexturesPerSet; ++i) {
        const int id = ids[i];
        images[i]    = {sampler(id >= 0 ? TextureLibrary::get(id).sampler : SamplerDesc{}),
                        id >= 0 ? textures_[static_cast<size_t>(id)].image.view : i == 2 ? flatNormal_.view : white_.view,
                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet          = it->second;
        writes[i].dstBinding      = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo      = &images[i];
    }
    vkUpdateDescriptorSets(ctx_.device, kTexturesPerSet, writes, 0, nullptr);
    return it->second;
}

void Renderer::resetTextureSets() {
    for (VkDescriptorPool p : texturePools_) VK_CHECK(vkResetDescriptorPool(ctx_.device, p, 0));
    textureSets_.clear();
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
        VkDescriptorImageInfo  layersInfo{shadowSampler_, lightShadows_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
        VkWriteDescriptorSet   writes[3]{};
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
        writes[2]                 = writes[1];
        writes[2].dstBinding      = 2;
        writes[2].pImageInfo      = &layersInfo;
        vkUpdateDescriptorSets(ctx_.device, 3, writes, 0, nullptr);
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
    uploadAssets();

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

// One draw per material. Without a surface: the materials of the model, or plain grey.
void Renderer::collectDraws(const Transform& transform, const MeshRenderer& mesh, const Surface* surface, const glm::vec3& eye,
                            std::vector<Draw>& draws) {
    const Surface s = surface ? *surface : defaultSurface(&mesh);

    Draw d;
    d.meshId   = mesh.modelId;
    d.model    = transform.matrix();
    d.distance = glm::distance(transform.position, eye);
    d.center   = transform.position;
    // Primitives fit into a unit cube.
    d.radius   = glm::length((mesh.modelId >= 0 ? MeshLibrary::get(mesh.modelId).halfExtents : glm::vec3(0.5f)) * transform.scale);

    if (!s.imported || !mesh.hasMaterials()) {
        const bool hasNormals = s.normalMap.id >= 0;
        if (mesh.modelId >= 0) d.range = {0, static_cast<uint32_t>(MeshLibrary::get(mesh.modelId).data.indices.size()), 0};
        else d.range = primitiveRanges_[static_cast<size_t>(mesh.shape)];
        d.color    = glm::vec4(toLinear(s.color), 1.0f);
        d.params   = {float(s.gradient ? kLitGradient : kLit), s.roughness, s.metallic, hasNormals ? 1.0f : 0.0f};
        d.extra    = {s.tiling, 0.0f, s.emissive, 0.0f};
        d.textures = textureSet({s.colorMap.id, s.metallicRoughnessMap.id, s.normalMap.id, -1, -1});
        draws.push_back(d);
        return;
    }

    const MeshLibrary::Asset& asset = MeshLibrary::get(mesh.modelId);
    for (const MeshPart& part : asset.data.parts) {
        const Material& m = asset.materials[static_cast<size_t>(part.material)];
        d.range     = {part.firstIndex, part.indexCount, 0};
        d.color     = m.baseColor * glm::vec4(toLinear(s.color), 1.0f);
        d.params    = {float(m.unlit ? kUnlit : kLit), m.roughness, m.metallic, m.normalMap >= 0 ? m.normalScale : 0.0f};
        d.emissive  = glm::vec4(m.emissive, m.alphaMode == AlphaMode::Mask ? std::max(m.alphaCutoff, 1e-4f) : 0.0f);
        d.extra     = {1.0f, m.occlusionMap >= 0 ? m.occlusionStrength : 0.0f, s.emissive, m.alphaMode == AlphaMode::Blend ? 1.0f : 0.0f};
        d.textures  = textureSet({m.baseColorMap, m.metallicRoughnessMap, m.normalMap, m.occlusionMap, m.emissiveMap});
        d.alphaMode = m.alphaMode;
        draws.push_back(d);
    }
}

// Expects the shared vertex/index buffers to be bound, and leaves them bound.
void Renderer::submitDraw(VkCommandBuffer cmd, const Draw& d) {
    const PushData push{d.model, d.color, d.params, d.emissive, d.extra};
    vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 1, 1, &d.textures, 0, nullptr);

    const VkDeviceSize offset = 0;
    if (d.meshId >= 0) {
        const ImportedMesh& m = imported_[static_cast<size_t>(d.meshId)];
        vkCmdBindVertexBuffers(cmd, 0, 1, &m.vertices.buffer, &offset);
        vkCmdBindIndexBuffer(cmd, m.indices.buffer, 0, VK_INDEX_TYPE_UINT32);
    }
    vkCmdDrawIndexed(cmd, d.range.indexCount, 1, d.range.firstIndex, d.range.vertexOffset, 0);
    if (d.meshId >= 0) {
        vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer_.buffer, &offset);
        vkCmdBindIndexBuffer(cmd, indexBuffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
    }
}

// One shadow map, from the point of view of a light. `layer` is the index of its matrix in the uniforms, -1 for the sun.
void Renderer::drawShadows(VkCommandBuffer cmd, VkImageView target, uint32_t size, const glm::mat4& viewProj, int layer,
                           entt::entity light, const std::vector<Draw>& draws) {
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView               = target;
    depth.imageLayout             = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp                  = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp                 = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = {1.0f, 0};
    const VkRect2D  area{{0, 0}, {size, size}};
    VkRenderingInfo pass{VK_STRUCTURE_TYPE_RENDERING_INFO};
    pass.renderArea       = area;
    pass.layerCount       = 1;
    pass.pDepthAttachment = &depth;
    vkCmdBeginRendering(cmd, &pass);
    const VkViewport vp{0.0f, 0.0f, float(size), float(size), 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &vp);
    vkCmdSetScissor(cmd, 0, 1, &area);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowPipeline_);
    const Frustum frustum(viewProj);
    bool          cutout = false;
    for (const Draw& d : draws) {
        if (d.alphaMode == AlphaMode::Blend) break;  // glass casts no shadow
        if (d.entity == light && light != entt::null) continue;  // a lamp would cover its own bulb
        if (!frustum.contains(d.center, d.radius)) continue;
        if (d.alphaMode == AlphaMode::Mask && !cutout) {
            cutout = true;
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, shadowCutoutPipeline_);
        }
        Draw shadow     = d;
        shadow.params.x = static_cast<float>(layer);
        submitDraw(cmd, shadow);
    }
    vkCmdEndRendering(cmd);
}

void Renderer::recordCommands(Frame& frame, uint32_t imageIndex, const Scene& scene, const Camera& camera,
                              ImDrawData* ui) {
    VkCommandBuffer cmd = frame.cmd;
    const VkExtent2D ext = swapchain_.extent;
    const bool msaa = swapchain_.samples != VK_SAMPLE_COUNT_1_BIT;

    // Per-frame uniforms.
    glm::mat4 proj = camera.projection(float(ext.width) / float(ext.height));
    proj = glm::scale(glm::mat4(1.0f), glm::vec3(1.0f, -1.0f, 1.0f)) * proj;  // Vulkan clip space has Y pointing down
    const Environment& env = scene.environment;
    float              shadowTexel = 0.0f;
    int                lightCount  = 0;
    FrameUBO           ubo{};
    ubo.viewProj      = proj * camera.view();
    ubo.lightViewProj = sunViewProj(env.directionToSun(), camera, kShadowMapSize, shadowTexel);
    ubo.cameraPos     = glm::vec4(camera.position(), 1.0f);
    ubo.toSun         = glm::vec4(env.directionToSun(), env.shadows ? 1.0f : 0.0f);
    ubo.sunColor      = glm::vec4(toLinear(env.sunColor) * env.sunIntensity, 0.0f);
    // Lights that reach into the picture. In scene order, so that it stays the same ones that are left out when there are too many.
    const Frustum view(ubo.viewProj);
    struct ShadowView {
        int          layer;
        entt::entity light;
    };
    std::vector<ShadowView> shadowViews;
    for (const entt::entity e : scene.entities()) {
        const Light* light = scene.find<Light>(e);
        if (!light || lightCount == kMaxLights || light->intensity <= 0.0f) continue;
        const Transform& transform   = scene.transform(e);
        const bool       directional = light->type == Light::Type::Directional, spot = light->type == Light::Type::Spot;
        const float      range       = std::max(light->range, 0.01f);
        if (!directional && !view.contains(transform.position, range)) continue;

        const glm::vec3  forward = transform.forward();
        const float      half    = glm::radians(light->angle * 0.5f);
        FrameUBO::Light& out     = ubo.lights[lightCount++];
        out.positionRange        = glm::vec4(transform.position, range);
        out.color                = glm::vec4(toLinear(light->color) * light->intensity, static_cast<float>(light->type));
        out.direction            = glm::vec4(forward, std::cos(half));
        out.params               = glm::vec4(std::cos(half * (1.0f - std::clamp(light->softness, 0.01f, 1.0f))), -1.0f, 0.0f, 0.0f);

        const int first = static_cast<int>(shadowViews.size()), layers = directional || spot ? 1 : 6;
        if (!light->shadows || first + layers > kShadowLayers) continue;
        out.params.y = static_cast<float>(first);
        if (directional) {
            ubo.shadowViewProj[first] = sunViewProj(-forward, camera, kLayerSize, out.params.z);
        } else {
            // Slightly wider than needed, so that filtering doesn't run over the edge.
            const float     fov  = spot ? std::min(light->angle + 2.0f, 175.0f) : 91.0f;
            const glm::mat4 lens = glm::perspective(glm::radians(fov), 1.0f, std::min(0.05f, range * 0.5f), range);
            static const glm::vec3 kFaces[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
            out.params.z = 2.0f * std::tan(glm::radians(fov) * 0.5f) / static_cast<float>(kLayerSize);
            for (int i = 0; i < layers; ++i) {
                const glm::vec3 d  = spot ? forward : kFaces[i];
                const glm::vec3 up = std::abs(d.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
                ubo.shadowViewProj[first + i] = lens * glm::lookAt(transform.position, transform.position + d, up);
            }
        }
        for (int i = 0; i < layers; ++i) shadowViews.push_back({first + i, e});
    }
    ubo.params = glm::vec4(env.ambient, static_cast<float>(lightCount), shadowTexel, env.exposure);
    ubo.fog    = glm::vec4(toLinear(env.fogColor), env.fog);
    std::memcpy(frame.uniforms.mapped, &ubo, sizeof(ubo));

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(cmd, &begin));

    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertexBuffer_.buffer, &offset);
    vkCmdBindIndexBuffer(cmd, indexBuffer_.buffer, 0, VK_INDEX_TYPE_UINT32);
    const VkDescriptorSet sets[] = {frame.descriptorSet, textureSet({-1, -1, -1, -1, -1})};
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0, 2, sets, 0, nullptr);

    std::vector<Draw> draws;
    for (const auto [e, transform, mesh] : scene.registry().view<const Transform, const MeshRenderer>().each()) {
        const size_t before = draws.size();
        collectDraws(transform, mesh, scene.find<Surface>(e), camera.position(), draws);
        for (size_t i = before; i < draws.size(); ++i) draws[i].entity = e;
    }
    // Opaque first, then cut-outs, then transparent ones from back to front.
    std::stable_sort(draws.begin(), draws.end(), [](const Draw& a, const Draw& b) {
        if (a.alphaMode != b.alphaMode) return a.alphaMode < b.alphaMode;
        return a.alphaMode == AlphaMode::Blend && a.distance > b.distance;
    });

    // Shadow maps: of the sun, and one layer for each view of the other lights. Their layout must be valid even if they are
    // unused. They are shared by all frames in flight; the first barrier waits for the previous frame to finish reading it.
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
        b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, VK_REMAINING_ARRAY_LAYERS};
        VkImageMemoryBarrier2 both[] = {b, b};
        both[1].image                = lightShadows_.image;
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.imageMemoryBarrierCount = 2;
        d.pImageMemoryBarriers    = both;
        vkCmdPipelineBarrier2(cmd, &d);
    };
    constexpr VkPipelineStageFlags2 kDepthStages =
        VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    shadowBarrier(VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
                  VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL);
    if (env.shadows) drawShadows(cmd, shadowMap_.view, kShadowMapSize, ubo.lightViewProj, -1, entt::null, draws);
    for (const ShadowView& s : shadowViews) {
        drawShadows(cmd, lightShadowLayers_[static_cast<size_t>(s.layer)], kLayerSize, ubo.shadowViewProj[s.layer], s.layer, s.light, draws);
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
        PushData push{model, glm::vec4(color, 1.0f), glm::vec4(float(mode), 0.0f, 0.0f, 0.0f), glm::vec4(0.0f), glm::vec4(1.0f, 0.0f, 0.0f, 0.0f)};
        vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
        vkCmdDrawIndexed(cmd, range.indexCount, 1, range.firstIndex, range.vertexOffset, 0);
    };

    // Scene objects.
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, solidPipeline_);
    const auto firstBlended = std::find_if(draws.begin(), draws.end(), [](const Draw& d) { return d.alphaMode == AlphaMode::Blend; });
    auto       visible      = [&](const Draw& d) { return view.contains(d.center, d.radius) && !(settings.gameView && d.entity == settings.hidden); };
    for (auto d = draws.begin(); d != firstBlended; ++d) if (visible(*d)) submitDraw(cmd, *d);

    // Ground grid + coloured axes.
    if (settings.showGrid && !settings.gameView) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, linePipeline_);
        const glm::mat4 identity(1.0f);
        draw(gridRange_, identity, glm::vec3(0.24f, 0.25f, 0.28f), kPlain);
        draw(axisXRange_, identity, glm::vec3(0.80f, 0.27f, 0.27f), kPlain);
        draw(axisZRange_, identity, glm::vec3(0.27f, 0.45f, 0.85f), kPlain);
    }

    // Transparent parts, over the grid.
    if (firstBlended != draws.end()) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, blendPipeline_);
        for (auto d = firstBlended; d != draws.end(); ++d) if (visible(*d)) submitDraw(cmd, *d);
    }

    // Selection outline.
    const MeshRenderer* selectedMesh = scene.selected != entt::null ? scene.find<MeshRenderer>(scene.selected) : nullptr;
    if (selectedMesh && wirePipeline_ && settings.showSelectionOutline && !settings.gameView) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, wirePipeline_);
        std::vector<Draw> outline;
        collectDraws(scene.transform(scene.selected), *selectedMesh, scene.find<Surface>(scene.selected), camera.position(), outline);
        for (Draw& d : outline) {
            d.color  = {1.0f, 0.62f, 0.15f, 1.0f};
            d.params = {float(kPlain), 0.0f, 0.0f, 0.0f};
            submitDraw(cmd, d);
        }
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
