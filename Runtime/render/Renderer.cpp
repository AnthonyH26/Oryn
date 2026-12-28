#include "render/Renderer.h"

#include "animation/Animation.h"
#include "core/Jobs.h"
#include "core/Window.h"
#include "render/MeshLibrary.h"
#include "scene/Camera.h"
#include "scene/Scene.h"

#include <imgui.h>
#include <imgui_impl_vulkan.h>

#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <vector>

// Compiled by CMake from shaders/, and part of the program, so that games need no files for them.
namespace shaders {
constexpr uint32_t meshVert[] = {
#include "shaders/mesh.vert.inc"
};
constexpr uint32_t meshFrag[] = {
#include "shaders/mesh.frag.inc"
};
constexpr uint32_t shadowVert[] = {
#include "shaders/shadow.vert.inc"
};
constexpr uint32_t shadowFrag[] = {
#include "shaders/shadow.frag.inc"
};
constexpr uint32_t cullComp[] = {
#include "shaders/cull.comp.inc"
};
constexpr uint32_t lightsComp[] = {
#include "shaders/lights.comp.inc"
};
constexpr uint32_t uiVert[] = {
#include "shaders/ui.vert.inc"
};
constexpr uint32_t uiFrag[] = {
#include "shaders/ui.frag.inc"
};
constexpr uint32_t linesVert[] = {
#include "shaders/lines.vert.inc"
};
constexpr uint32_t linesFrag[] = {
#include "shaders/lines.frag.inc"
};
constexpr uint32_t particlesComp[] = {
#include "shaders/particles.comp.inc"
};
constexpr uint32_t particlesVert[] = {
#include "shaders/particles.vert.inc"
};
constexpr uint32_t particlesFrag[] = {
#include "shaders/particles.frag.inc"
};
}  // namespace shaders

namespace {

constexpr size_t   kMaxLights       = 4096;  // in the picture at once
constexpr size_t   kMaxDirectional  = 32;    // these reach everything
constexpr uint32_t kShadowMapSize   = 2048;
constexpr uint32_t kLayerSize       = 1024;
constexpr VkFormat kShadowFormat    = VK_FORMAT_D32_SFLOAT;
constexpr uint32_t kGridX = 16, kGridY = 9, kGridZ = 24, kCellSize = 128 * 4;  // of the light lists
constexpr uint32_t kNobody          = 0xffffffffu;
constexpr uint32_t kNoPose          = 0xffffffffu;
constexpr uint32_t kTimestamps      = 4;
constexpr size_t   kEntitiesPerJob  = 512;

// ---- Must match shaders/frame.glsl and cull.comp ----
struct GpuLight {
    glm::vec4 positionRange;
    glm::vec4 color;      // w = type
    glm::vec4 direction;  // w = cosine of the outer edge of a spot light
    glm::vec4 params;     // cosine of the inner edge, first shadow layer or -1, shadow texel size
    glm::vec4 bounds;
};

struct FrameUBO {
    glm::mat4  viewProj;
    glm::mat4  lightViewProj;
    glm::vec4  cameraPos, cameraForward, cameraRight, cameraUp;
    glm::vec4  toSun;     // w = shadows on
    glm::vec4  sunColor;
    glm::vec4  params;    // ambient, light count, shadow texel size, exposure
    glm::vec4  fog;       // w = density
    glm::vec4  lens;      // projection: x and y scale, x and y offset
    glm::vec4  clusters;  // window size, distance of the first and of the last slice
    glm::uvec4 counts;    // directional lights
    glm::mat4  shadowViewProj[32];
};

struct Instance {
    glm::vec4  rotation;
    glm::vec3  position;
    uint32_t   command;
    glm::vec3  scale;
    uint32_t   entity;
    glm::vec4  color, params, emissive, extra;
    glm::uvec4 maps;
    uint32_t   emissiveMap;
    float      radius;
    uint32_t   pose;
    uint32_t   skinOffset;
};
static_assert(sizeof(Instance) == 144);

struct CullView {
    glm::vec4 planes[6];
    glm::vec4 eye;
    uint32_t  excluded;
    uint32_t  pad[3];
};

struct PushData {
    int32_t  view;
    uint32_t direct;
    uint32_t instanceCount, viewCount, commandCount;
};
// -----------------------------------------------------

enum ShadingMode : int { kLit = 0, kLitGradient = 1, kPlain = 2, kUnlit = 3 };

constexpr VkShaderStageFlags kPushStages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;

glm::vec3 toLinear(const glm::vec3& srgb) { return glm::pow(glm::max(srgb, glm::vec3(0.0f)), glm::vec3(2.2f)); }

// The six sides of a view, for skipping what is outside.
struct Frustum {
    std::array<glm::vec4, 6> planes;

    explicit Frustum(const glm::mat4& viewProj) {
        const glm::mat4 m = glm::transpose(viewProj);
        planes = {m[3] + m[0], m[3] - m[0], m[3] + m[1], m[3] - m[1], m[2], m[3] - m[2]};
        for (glm::vec4& p : planes) p /= std::max(glm::length(glm::vec3(p)), 1e-12f);
    }
    bool contains(const glm::vec3& center, float radius) const {
        return std::all_of(planes.begin(), planes.end(), [&](const glm::vec4& p) { return glm::dot(glm::vec3(p), center) + p.w >= -radius; });
    }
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

uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9e3779b97f4a7c15ull;
    return h ^ (h >> 32);
}

// What the shadow of an instance depends on. `command` is the index of its mesh, not that of the frame.
uint64_t shadowChecksum(const Instance& i, uint32_t command) {
    uint64_t words[6];
    std::memcpy(words, &i, sizeof(words));  // rotation, position, command, scale, entity
    words[3] = mix(static_cast<uint32_t>(words[3]), command);
    uint64_t h = 0x8f1bbcdc;
    for (const uint64_t w : words) h = mix(h, w);
    if (i.emissive.w > 0.0f) {  // cut-outs
        const float    values[] = {i.color.a, i.emissive.w, i.extra.x};
        uint32_t       bits[3];
        std::memcpy(bits, values, sizeof(bits));
        for (const uint32_t b : bits) h = mix(h, b);
        h = mix(h, i.maps.x);
    }
    return h;
}

// Turns the entities into instances.
class InstanceWriter {
public:
    InstanceWriter(const GpuScene& scene, const glm::vec3& eye, float pixelsPerUnit, float nearPlane)
        : scene_(scene), eye_(eye), pixels_(pixelsPerUnit), near_(nearPlane) {}

    // The simplest version that is off by less than a pixel in the picture.
    uint32_t lod(uint32_t drawable, const WorldTransform& t, float radius) const {
        const GpuScene::Drawable& d = scene_.drawables()[drawable];
        if (d.lods == 1) return 0;
        const glm::vec3 s     = glm::abs(t.scale);
        const float     scale = pixels_ * std::max({s.x, s.y, s.z}) / std::max(glm::distance(t.position, eye_) - radius, near_);
        uint32_t        lod   = 0;
        while (lod + 1 < d.lods && d.levels[lod + 1].error * scale < 0.75f) ++lod;
        return lod;
    }

    // `pose` is null for what does not move.
    static float radius(const WorldTransform& t, const MeshRenderer& mesh, const AnimationPose* pose) {
        if (pose) return pose->radius * std::max({std::abs(t.scale.x), std::abs(t.scale.y), std::abs(t.scale.z)});
        // Primitives fit into a unit cube.
        return glm::length((mesh.modelId >= 0 ? MeshLibrary::get(mesh.modelId).halfExtents : glm::vec3(0.5f)) * t.scale);
    }

    // Calls f(drawable) for each instance that write() makes.
    template <typename F>
    void drawables(const MeshRenderer& mesh, const Surface* surface, F&& f) const {
        if (mesh.modelId < 0) return f(scene_.primitive(mesh.shape));
        const uint32_t whole = scene_.model(mesh.modelId);
        if (!(surface ? surface->imported : true) || !mesh.hasMaterials()) return f(whole);
        const auto parts = static_cast<uint32_t>(MeshLibrary::get(mesh.modelId).data.parts.size());
        for (uint32_t p = 0; p < parts; ++p) f(whole + 1 + p);
    }

    // Calls f(instance, drawable) in the same order. Without a surface: the materials of the model, or plain grey.
    template <typename F>
    void write(entt::entity e, const WorldTransform& t, const MeshRenderer& mesh, const Surface* surface, const AnimationPose* pose, uint32_t palette, F&& f) const {
        Surface plain;
        if (!surface) {
            plain   = defaultSurface(&mesh);
            surface = &plain;
        }
        const Surface&  s = *surface;
        const glm::quat q = t.rotation;
        Instance        i{};
        i.rotation = {q.x, q.y, q.z, q.w};
        i.position = t.position;
        i.scale    = t.scale;
        for (int k = 0; k < 3; ++k) if (std::abs(i.scale[k]) < 1e-6f) i.scale[k] = 1e-6f;  // normals are divided by it
        i.entity = entt::to_integral(e);
        i.radius     = radius(t, mesh, pose);
        i.pose       = pose ? palette : kNoPose;
        i.skinOffset = pose ? scene_.skinOffset(mesh.modelId) : 0;
        const glm::vec4 color(toLinear(s.color), 1.0f);
        if (!s.imported || !mesh.hasMaterials()) {
            i.color       = color;
            i.params      = {float(s.gradient ? kLitGradient : kLit), s.roughness, s.metallic, s.normalMap.id >= 0 ? 1.0f : 0.0f};
            i.extra       = {s.tiling, 0.0f, s.emissive, 0.0f};
            i.maps        = {scene_.textureSlot(s.colorMap.id), scene_.textureSlot(s.metallicRoughnessMap.id),
                             scene_.textureSlot(s.normalMap.id, GpuScene::kFlatNormal), GpuScene::kWhite};
            i.emissiveMap = GpuScene::kWhite;
            return drawables(mesh, surface, [&](uint32_t drawable) { f(i, drawable); });
        }
        const MeshLibrary::Asset& asset = MeshLibrary::get(mesh.modelId);
        size_t                    part  = 0;
        drawables(mesh, surface, [&](uint32_t drawable) {
            const Material& m = asset.materials[static_cast<size_t>(asset.data.parts[part++].material)];
            i.color       = m.baseColor * color;
            i.params      = {float(m.unlit ? kUnlit : kLit), m.roughness, m.metallic, m.normalMap >= 0 ? m.normalScale : 0.0f};
            i.emissive    = glm::vec4(m.emissive, m.alphaMode == AlphaMode::Mask ? std::max(m.alphaCutoff, 1e-4f) : 0.0f);
            i.extra       = {1.0f, m.occlusionMap >= 0 ? m.occlusionStrength : 0.0f, s.emissive, m.alphaMode == AlphaMode::Blend ? 1.0f : 0.0f};
            i.maps        = {scene_.textureSlot(m.baseColorMap), scene_.textureSlot(m.metallicRoughnessMap),
                             scene_.textureSlot(m.normalMap, GpuScene::kFlatNormal), scene_.textureSlot(m.occlusionMap)};
            i.emissiveMap = scene_.textureSlot(m.emissiveMap);
            f(i, drawable);
        });
    }

private:
    const GpuScene& scene_;
    glm::vec3       eye_;
    float           pixels_, near_;
};

void memoryBarrier(VkCommandBuffer cmd, VkPipelineStageFlags2 srcStage, VkAccessFlags2 srcAccess, VkPipelineStageFlags2 dstStage, VkAccessFlags2 dstAccess) {
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask  = srcStage;
    b.srcAccessMask = srcAccess;
    b.dstStageMask  = dstStage;
    b.dstAccessMask = dstAccess;
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.memoryBarrierCount = 1;
    d.pMemoryBarriers    = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

}  // namespace

Renderer::Renderer(VulkanContext& ctx, Window& window)
    : ctx_(ctx), window_(window), swapchain_(ctx, window.framebufferExtent(), ctx.msaaSamples), gpuScene_(ctx) {
    createShadowMaps();
    createDescriptors();
    createPipelines();
    createFrames();
}

Renderer::~Renderer() {
    VkDevice d = ctx_.device;
    vkDeviceWaitIdle(d);

    for (Frame& f : frames_) {
        gpuScene_.free(f.garbage);
        vkDestroyFence(d, f.inFlight, nullptr);
        vkDestroySemaphore(d, f.imageAvailable, nullptr);
        vkDestroyQueryPool(d, f.timestamps, nullptr);
        for (GpuBuffer* b : {&f.uniforms, &f.instances, &f.lights, &f.commandTemplate, &f.views, &f.palettes, &f.quads, &f.lines, &f.emitters, &f.births, &f.groups, &f.commands, &f.visible, &f.cells, &f.drawn}) ctx_.destroy(*b);
    }
    ctx_.destroy(captureBuffer_);
    ctx_.destroy(particleBuffer_);
    vkDestroyCommandPool(d, commandPool_, nullptr);
    vkDestroySampler(d, shadowSampler_, nullptr);
    for (VkImageView view : lightShadowLayers_) vkDestroyImageView(d, view, nullptr);
    ctx_.destroy(shadowMap_);
    ctx_.destroy(lightShadows_);
    for (VkPipeline p : {solidPipeline_, cutoutPipeline_, blendPipeline_, wirePipeline_, linePipeline_, shadowPipeline_, shadowCutoutPipeline_, cullPipeline_,
                         lightsPipeline_, overlayPipeline_, linesPipeline_, hiddenLinesPipeline_, moveParticlesPipeline_, particlesPipeline_}) vkDestroyPipeline(d, p, nullptr);
    vkDestroyPipelineLayout(d, pipelineLayout_, nullptr);
    vkDestroyDescriptorPool(d, descriptorPool_, nullptr);
    vkDestroyDescriptorSetLayout(d, setLayout_, nullptr);
    // gpuScene_ and swapchain_ are destroyed by their own destructors after this.
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------

void Renderer::createShadowMaps() {
    auto depthImage = [&](uint32_t size, uint32_t layers) {
        VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
        ii.imageType   = VK_IMAGE_TYPE_2D;
        ii.format      = kShadowFormat;
        ii.extent      = {size, size, 1};
        ii.mipLevels   = 1;
        ii.arrayLayers = layers;
        ii.samples     = VK_SAMPLE_COUNT_1_BIT;
        ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
        ii.usage       = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        return ctx_.createImage(ii, VK_IMAGE_ASPECT_DEPTH_BIT);
    };
    shadowMap_    = depthImage(kShadowMapSize, 1);
    lightShadows_ = depthImage(kLayerSize, kShadowLayers);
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
    constexpr VkShaderStageFlags kAll = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    constexpr VkShaderStageFlags kCompute = VK_SHADER_STAGE_COMPUTE_BIT;
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, kAll, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kAll, nullptr},                                      // instances
        {4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | kCompute, nullptr},    // visible ones
        {5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kAll, nullptr},                                      // lights
        {6, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kAll, nullptr},                                      // lights of each cell
        {7, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kCompute, nullptr},                                  // draw commands
        {8, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kCompute, nullptr},                                  // views
        {9, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},               // poses
        {10, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},              // vertices that follow them
        {11, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},              // morph targets
        {12, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},              // user interface of the game
        {13, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | kCompute, nullptr},   // emitters of particles
        {14, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kCompute, nullptr},                                 // new particles
        {15, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, kCompute, nullptr},                                 // groups of particles
        {16, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | kCompute, nullptr},   // all particles
    };
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = static_cast<uint32_t>(std::size(bindings));
    li.pBindings    = bindings;
    VK_CHECK(vkCreateDescriptorSetLayout(ctx_.device, &li, nullptr, &setLayout_));

    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kFramesInFlight},
                                              {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 * kFramesInFlight},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 14 * kFramesInFlight}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets       = kFramesInFlight;
    pi.poolSizeCount = static_cast<uint32_t>(std::size(poolSizes));
    pi.pPoolSizes    = poolSizes;
    VK_CHECK(vkCreateDescriptorPool(ctx_.device, &pi, nullptr, &descriptorPool_));

    const VkDescriptorSetLayout layouts[] = {setLayout_, gpuScene_.textureLayout()};
    const VkPushConstantRange   pushRange{kPushStages, 0, sizeof(PushData)};
    VkPipelineLayoutCreateInfo  pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount         = 2;
    pl.pSetLayouts            = layouts;
    pl.pushConstantRangeCount = 1;
    pl.pPushConstantRanges    = &pushRange;
    VK_CHECK(vkCreatePipelineLayout(ctx_.device, &pl, nullptr, &pipelineLayout_));
}

VkShaderModule Renderer::loadShader(std::span<const uint32_t> code) {
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = code.size_bytes();
    ci.pCode    = code.data();
    VkShaderModule module;
    VK_CHECK(vkCreateShaderModule(ctx_.device, &ci, nullptr, &module));
    return module;
}

void Renderer::createPipelines() {
    VkShaderModule vert         = loadShader(shaders::meshVert);
    VkShaderModule frag         = loadShader(shaders::meshFrag);
    VkShaderModule shadow       = loadShader(shaders::shadowVert);
    VkShaderModule shadowCutout = loadShader(shaders::shadowFrag);

    solidPipeline_  = createPipeline({}, vert, frag);
    cutoutPipeline_ = createPipeline({.cutout = true}, vert, frag);
    blendPipeline_  = createPipeline({.blend = true}, vert, frag);
    linePipeline_   = createPipeline({.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST}, vert, frag);
    if (ctx_.wireframeSupported) wirePipeline_ = createPipeline({.polygonMode = VK_POLYGON_MODE_LINE, .depthBias = true}, vert, frag);
    shadowPipeline_       = createPipeline({.shadowMap = true}, shadow, VK_NULL_HANDLE);
    shadowCutoutPipeline_ = createPipeline({.shadowMap = true}, shadow, shadowCutout);
    cullPipeline_         = createComputePipeline(shaders::cullComp);
    lightsPipeline_       = createComputePipeline(shaders::lightsComp);
    VkShaderModule uiVert = loadShader(shaders::uiVert);
    VkShaderModule uiFrag = loadShader(shaders::uiFrag);
    overlayPipeline_      = createPipeline({.blend = true, .overlay = true}, uiVert, uiFrag);
    VkShaderModule linesVert = loadShader(shaders::linesVert);
    VkShaderModule linesFrag = loadShader(shaders::linesFrag);
    linesPipeline_           = createPipeline({.blend = true, .lines = true}, linesVert, linesFrag);
    hiddenLinesPipeline_     = createPipeline({.blend = true, .lines = true, .behind = true}, linesVert, linesFrag);
    moveParticlesPipeline_     = createComputePipeline(shaders::particlesComp);
    VkShaderModule particleVert = loadShader(shaders::particlesVert);
    VkShaderModule particleFrag = loadShader(shaders::particlesFrag);
    particlesPipeline_          = createPipeline({.blend = true, .particles = true}, particleVert, particleFrag);

    for (VkShaderModule m : {vert, frag, shadow, shadowCutout, uiVert, uiFrag, linesVert, linesFrag, particleVert, particleFrag}) vkDestroyShaderModule(ctx_.device, m, nullptr);
}

VkPipeline Renderer::createComputePipeline(std::span<const uint32_t> shader) {
    VkShaderModule              module = loadShader(shader);
    VkComputePipelineCreateInfo ci{VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO};
    ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    ci.stage.module = module;
    ci.stage.pName  = "main";
    ci.layout       = pipelineLayout_;
    VkPipeline pipeline;
    VK_CHECK(vkCreateComputePipelines(ctx_.device, VK_NULL_HANDLE, 1, &ci, nullptr, &pipeline));
    vkDestroyShaderModule(ctx_.device, module, nullptr);
    return pipeline;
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
    const VkBool32                 cutout = desc.cutout;
    const VkSpecializationMapEntry entry{0, 0, sizeof(cutout)};
    const VkSpecializationInfo     constants{1, &entry, sizeof(cutout), &cutout};
    if (!desc.shadowMap && !desc.overlay && !desc.lines && !desc.particles) stages[1].pSpecializationInfo = &constants;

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
    if (desc.overlay || desc.particles) vertexInput.vertexBindingDescriptionCount = vertexInput.vertexAttributeDescriptionCount = 0;
    const VkVertexInputAttributeDescription lineAttributes[] = {
        {0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(DebugLine, from)},
        {1, 0, VK_FORMAT_R8G8B8A8_UNORM, offsetof(DebugLine, color)},
        {2, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(DebugLine, to)},
        {3, 0, VK_FORMAT_R32_SFLOAT, offsetof(DebugLine, width)},
    };
    if (desc.lines) {
        binding                                     = {0, sizeof(DebugLine), VK_VERTEX_INPUT_RATE_INSTANCE};
        vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(std::size(lineAttributes));
        vertexInput.pVertexAttributeDescriptions    = lineAttributes;
    }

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
    depth.depthTestEnable  = desc.overlay ? VK_FALSE : VK_TRUE;
    depth.depthWriteEnable = desc.blend ? VK_FALSE : VK_TRUE;
    depth.depthCompareOp   = desc.behind ? VK_COMPARE_OP_GREATER : VK_COMPARE_OP_LESS_OR_EQUAL;

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (desc.blend) {
        blendAttachment.blendEnable         = VK_TRUE;
        blendAttachment.srcColorBlendFactor = desc.particles ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_SRC_ALPHA;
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

void Renderer::createFrames() {
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pi.queueFamilyIndex = ctx_.queueFamily;
    VK_CHECK(vkCreateCommandPool(ctx_.device, &pi, nullptr, &commandPool_));

    uint32_t familyCount = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(ctx_.physicalDevice, &familyCount, nullptr);
    std::vector<VkQueueFamilyProperties> families(familyCount);
    vkGetPhysicalDeviceQueueFamilyProperties(ctx_.physicalDevice, &familyCount, families.data());
    VkPhysicalDeviceProperties properties;
    vkGetPhysicalDeviceProperties(ctx_.physicalDevice, &properties);
    if (families[ctx_.queueFamily].timestampValidBits == 64) timestampPeriod_ = properties.limits.timestampPeriod;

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

        if (timestampPeriod_ > 0.0f) {
            VkQueryPoolCreateInfo qi{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
            qi.queryType  = VK_QUERY_TYPE_TIMESTAMP;
            qi.queryCount = kTimestamps;
            VK_CHECK(vkCreateQueryPool(ctx_.device, &qi, nullptr, &f.timestamps));
        }

        VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
        dsai.descriptorPool     = descriptorPool_;
        dsai.descriptorSetCount = 1;
        dsai.pSetLayouts        = &setLayout_;
        VK_CHECK(vkAllocateDescriptorSets(ctx_.device, &dsai, &f.descriptorSet));

        f.uniforms = ctx_.createBuffer(sizeof(FrameUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, Memory::Upload);
        const VkDescriptorBufferInfo bufferInfo{f.uniforms.buffer, 0, sizeof(FrameUBO)};
        const VkDescriptorImageInfo  images[] = {{shadowSampler_, shadowMap_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL},
                                                 {shadowSampler_, lightShadows_.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}};
        VkWriteDescriptorSet         writes[3]{};
        for (uint32_t i = 0; i < 3; ++i) {
            writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet          = f.descriptorSet;
            writes[i].dstBinding      = i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType  = i ? VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
            if (i) writes[i].pImageInfo = &images[i - 1];
            else writes[i].pBufferInfo = &bufferInfo;
        }
        vkUpdateDescriptorSets(ctx_.device, 3, writes, 0, nullptr);
        reserve(f, f.cells, 6, VkDeviceSize(kGridX) * kGridY * kGridZ * kCellSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Gpu);
        reserve(f, f.quads, 12, 256 * sizeof(UiQuad), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
    }
}

// Makes sure that a buffer of a frame that is not in flight has at least this size. Its contents are lost if it grows.
void Renderer::reserve(Frame& frame, GpuBuffer& buffer, uint32_t binding, VkDeviceSize size, VkBufferUsageFlags usage, Memory memory) {
    // Give memory back when a much smaller scene follows, but not each time that a few shadow maps less are drawn.
    if (buffer.buffer && buffer.size >= size && (buffer.size <= (32u << 20) || buffer.size / 64 <= size)) return;
    ctx_.destroy(buffer);
    buffer = ctx_.createBuffer(std::max<VkDeviceSize>(size + size / 2, 4096), usage, memory);
    if (binding) bind(frame, buffer.buffer, binding);
}

void Renderer::bind(Frame& frame, VkBuffer buffer, uint32_t binding) {
    const VkDescriptorBufferInfo info{buffer, 0, VK_WHOLE_SIZE};
    VkWriteDescriptorSet         write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet          = frame.descriptorSet;
    write.dstBinding      = binding;
    write.descriptorCount = 1;
    write.descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    write.pBufferInfo     = &info;
    vkUpdateDescriptorSets(ctx_.device, 1, &write, 0, nullptr);
}

// ---------------------------------------------------------------------------
// Per frame
// ---------------------------------------------------------------------------

void Renderer::recreateSwapchain() {
    VkExtent2D extent = window_.framebufferExtent();
    if (extent.width == 0 || extent.height == 0) return;  // minimized; main loop waits
    swapchain_.recreate(extent);
}

void Renderer::captureNextFrame(VkRect2D area, CaptureCallback done) {
    if (!swapchain_.canCopyFrom) return done({}, "this graphics driver does not support screenshots");
    captures_.push_back({area, std::move(done)});
}

// Copies the finished image into a buffer. Leaves the image in COLOR_ATTACHMENT_OPTIMAL, as it was.
void Renderer::recordCapture(VkCommandBuffer cmd, VkImage image) {
    captureBuffer_ = ctx_.createBuffer(VkDeviceSize(swapchain_.extent.width) * swapchain_.extent.height * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, Memory::Readback);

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
    const auto*              pixels = captureBuffer_.mapped;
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
    ctx_.destroy(captureBuffer_);
}

void Renderer::drawFrame(const Scene& scene, const Camera& camera, Particles& particles, const Overlay& overlay, ImDrawData* ui) {
    Frame& frame = frames_[frameIndex_];
    VK_CHECK(vkWaitForFences(ctx_.device, 1, &frame.inFlight, VK_TRUE, UINT64_MAX));

    gpuScene_.free(frame.garbage);
    readStats(frame);

    if (std::exchange(vsyncChanged_, false)) recreateSwapchain();

    uint32_t imageIndex = 0;
    VkResult acquire = vkAcquireNextImageKHR(ctx_.device, swapchain_.handle, UINT64_MAX, frame.imageAvailable,
                                             VK_NULL_HANDLE, &imageIndex);
    if (acquire == VK_ERROR_OUT_OF_DATE_KHR) {
        recreateSwapchain();
        return;
    }
    if (acquire != VK_SUCCESS && acquire != VK_SUBOPTIMAL_KHR) {
        vkFail(acquire, "Failed to acquire swapchain image");
    }

    // Only reset the fence once we know we will submit work that signals it.
    VK_CHECK(vkResetFences(ctx_.device, 1, &frame.inFlight));
    VK_CHECK(vkResetCommandBuffer(frame.cmd, 0));
    const auto start = std::chrono::steady_clock::now();
    recordCommands(frame, imageIndex, scene, camera, particles, overlay, ui);
    frame.stats.cpuMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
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
        vkFail(presentResult, "Failed to present swapchain image");
    }

    frameIndex_ = (frameIndex_ + 1) % kFramesInFlight;
}

// Works out what the GPU needs to know about this frame, and writes it into the buffers of the frame.
Renderer::Prepared Renderer::prepare(Frame& frame, const Scene& scene, const Camera& camera) {
    Prepared           p;
    const VkExtent2D   ext = swapchain_.extent;
    const Environment& env = scene.environment;
    const glm::vec3    eye = camera.position();
    glm::mat4          proj = camera.projection(float(ext.width) / float(ext.height));
    proj = glm::scale(glm::mat4(1.0f), glm::vec3(1.0f, -1.0f, 1.0f)) * proj;  // Vulkan clip space has Y pointing down
    const glm::mat4 toCamera = camera.view();
    const glm::mat4 axes     = glm::transpose(toCamera);

    // The sun has a shadow map of its own, with more detail than those of the other lights.
    const entt::entity sun      = scene.sun();
    const Light*       sunLight = sun != entt::null ? scene.find<Light>(sun) : nullptr;
    if (sunLight && sunLight->intensity <= 0.0f) sunLight = nullptr;
    world_.update(scene);
    const glm::vec3 toSun      = sunLight ? -world_[sun].forward() : glm::vec3(0.0f, 1.0f, 0.0f);
    const bool      sunShadows = sunLight && sunLight->shadows;

    float    sunTexel = 0.0f;
    FrameUBO ubo{};
    ubo.viewProj      = proj * toCamera;
    ubo.lightViewProj = sunViewProj(toSun, camera, kShadowMapSize, sunTexel);
    ubo.cameraPos     = glm::vec4(eye, 1.0f);
    ubo.cameraRight   = glm::vec4(glm::vec3(axes[0]), 0.0f);
    ubo.cameraUp      = glm::vec4(glm::vec3(axes[1]), 0.0f);
    ubo.cameraForward = glm::vec4(-glm::vec3(axes[2]), 0.0f);
    ubo.toSun         = glm::vec4(toSun, sunShadows ? 1.0f : 0.0f);
    ubo.sunColor      = sunLight ? glm::vec4(toLinear(sunLight->color) * sunLight->intensity, 0.0f) : glm::vec4(0.0f);
    ubo.fog           = glm::vec4(toLinear(env.fogColor), env.fog);
    ubo.lens          = {proj[0][0], proj[1][1], proj[2][0], proj[2][1]};
    const float lastSlice = std::max(camera.farPlane, 1.0f);
    ubo.clusters          = {float(ext.width), float(ext.height), std::min(std::max(camera.nearPlane, 0.5f), lastSlice * 0.5f), lastSlice};
    const Frustum view(ubo.viewProj);

    // ---- Lights that reach into the picture; the most important ones if there are too many ----
    struct LightJob {
        entt::entity          entity;
        const Light*          light;
        const WorldTransform* transform;
        bool                  directional;
        glm::vec4             bounds;
        float                 importance;
    };
    std::vector<LightJob> lights;
    for (const auto [e, light] : scene.registry().view<const Light>().each()) {
        const WorldTransform& transform = world_[e];
        if (light.intensity <= 0.0f || e == sun) continue;
        const bool  directional = light.type == Light::Type::Directional;
        const float range       = std::max(light.range, 0.01f);
        glm::vec4   bounds(transform.position, range);
        if (light.type == Light::Type::Spot) {  // the smallest sphere around the cone
            const float half = glm::radians(light.angle * 0.5f), c = std::cos(half);
            const float along = half > glm::radians(45.0f) ? range * c : range / (2.0f * c);
            bounds = glm::vec4(transform.position + transform.forward() * along, half > glm::radians(45.0f) ? range * std::sin(half) : along);
        }
        if (!directional && !view.contains(glm::vec3(bounds), bounds.w)) continue;
        lights.push_back({e, &light, &transform, directional, bounds, directional ? 1e30f : bounds.w / std::max(glm::distance(glm::vec3(bounds), eye), 0.1f)});
    }
    std::sort(lights.begin(), lights.end(), [&](const LightJob& a, const LightJob& b) {
        if (a.directional != b.directional) return a.directional;
        if (a.importance != b.importance) return a.importance > b.importance;
        return scene.id(a.entity) < scene.id(b.entity);
    });
    size_t directionalCount = 0;
    while (directionalCount < lights.size() && lights[directionalCount].directional) ++directionalCount;
    if (directionalCount > kMaxDirectional) {
        lights.erase(lights.begin() + kMaxDirectional, lights.begin() + static_cast<std::ptrdiff_t>(directionalCount));
        directionalCount = kMaxDirectional;
    }
    if (lights.size() > kMaxLights) lights.resize(kMaxLights);

    // Shadow maps for the first ones. A light keeps its layers for as long as it can, so that they need not be drawn again.
    auto layersOf = [](const LightJob& l) { return l.light->type == Light::Type::Point ? 6 : 1; };
    std::vector<int> firstLayer(lights.size(), -1), wanting;
    int              used = 0;
    for (size_t i = 0; i < lights.size() && used < kShadowLayers; ++i) {
        if (!lights[i].light->shadows || used + layersOf(lights[i]) > kShadowLayers) continue;
        used += layersOf(lights[i]);
        wanting.push_back(static_cast<int>(i));
    }
    std::array<uint32_t, kShadowLayers> owner;
    auto place = [&](bool keep) {
        owner.fill(kNobody);
        if (keep) {
            for (const int i : wanting) {
                const uint32_t id = entt::to_integral(lights[static_cast<size_t>(i)].entity);
                const int      n  = layersOf(lights[static_cast<size_t>(i)]);
                int            first = -1, count = 0;
                for (int l = 0; l < kShadowLayers; ++l) {
                    if (!layerShadows_[static_cast<size_t>(l)].valid || layerShadows_[static_cast<size_t>(l)].owner != id) continue;
                    if (first < 0) first = l;
                    ++count;
                }
                firstLayer[static_cast<size_t>(i)] = count == n ? first : -1;
                if (count == n) std::fill_n(owner.begin() + first, n, id);
            }
        }
        for (const int i : wanting) {
            int& first = firstLayer[static_cast<size_t>(i)];
            if (keep && first >= 0) continue;
            const int n = layersOf(lights[static_cast<size_t>(i)]);
            first       = -1;
            for (int l = 0; l + n <= kShadowLayers && first < 0; ++l) {
                if (std::all_of(owner.begin() + l, owner.begin() + l + n, [](uint32_t o) { return o == kNobody; })) first = l;
            }
            if (first < 0) return false;
            std::fill_n(owner.begin() + first, n, entt::to_integral(lights[static_cast<size_t>(i)].entity));
        }
        return true;
    };
    if (!place(true)) place(false);  // the gaps were too small
    for (size_t l = 0; l < owner.size(); ++l) if (layerShadows_[l].owner != owner[l]) layerShadows_[l].valid = false;

    // A shadow map changes with its matrix and with the objects in its reach.
    struct Reach {
        bool                 sphere;
        glm::vec4            bounds;
        Frustum              frustum;
        uint32_t             excluded;
        std::vector<int>     layers;  // -1: the sun
    };
    std::vector<Reach> reaches;
    if (sunShadows) reaches.push_back({false, {}, Frustum(ubo.lightViewProj), entt::to_integral(sun), {-1}});

    reserve(frame, frame.lights, 5, std::max<size_t>(lights.size(), 1) * sizeof(GpuLight), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
    for (size_t n = 0; n < lights.size(); ++n) {
        const LightJob& job     = lights[n];
        const Light&    light   = *job.light;
        const bool      spot    = light.type == Light::Type::Spot;
        const float     range   = std::max(light.range, 0.01f), half = glm::radians(light.angle * 0.5f);
        const glm::vec3 forward = job.transform->forward(), position = job.transform->position;
        const int       first   = firstLayer[n];
        GpuLight        out;
        out.positionRange = glm::vec4(position, range);
        out.color         = glm::vec4(toLinear(light.color) * light.intensity, static_cast<float>(light.type));
        out.direction     = glm::vec4(forward, std::cos(half));
        out.params        = glm::vec4(std::cos(half * (1.0f - std::clamp(light.softness, 0.01f, 1.0f))), static_cast<float>(first), 0.0f, 0.0f);
        out.bounds        = job.bounds;
        if (first >= 0) {
            Reach reach{!job.directional, job.bounds, view, entt::to_integral(job.entity), {}};  // a lamp would cover its own bulb
            if (job.directional) {
                ubo.shadowViewProj[first] = sunViewProj(-forward, camera, kLayerSize, out.params.z);
                reach.frustum             = Frustum(ubo.shadowViewProj[first]);
                reach.layers              = {first};
            } else {
                // Slightly wider than needed, so that filtering doesn't run over the edge.
                const float     fov  = spot ? std::min(light.angle + 2.0f, 175.0f) : 91.0f;
                const glm::mat4 lens = glm::perspective(glm::radians(fov), 1.0f, std::min(0.05f, range * 0.5f), range);
                static const glm::vec3 kFaces[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
                out.params.z = 2.0f * std::tan(glm::radians(fov) * 0.5f) / static_cast<float>(kLayerSize);
                for (int i = 0; i < layersOf(job); ++i) {
                    const glm::vec3 d  = spot ? forward : kFaces[i];
                    const glm::vec3 up = std::abs(d.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
                    ubo.shadowViewProj[first + i] = lens * glm::lookAt(position, position + d, up);
                    reach.layers.push_back(first + i);
                }
            }
            reaches.push_back(std::move(reach));
        }
        std::memcpy(frame.lights.mapped + n * sizeof(GpuLight), &out, sizeof(out));
    }
    ubo.params = glm::vec4(scene.skyLight(), static_cast<float>(lights.size()), sunTexel, env.exposure);
    ubo.counts = glm::uvec4(static_cast<uint32_t>(directionalCount), 0, 0, 0);
    std::memcpy(frame.uniforms.mapped, &ubo, sizeof(ubo));

    // ---- Objects. First count what there is of each mesh and level of detail, then write the instances ----
    const float          pixels = 0.5f * static_cast<float>(ext.height) * std::abs(proj[1][1]);  // of something of size 1 at a distance of 1
    const InstanceWriter writer(gpuScene_, eye, pixels, std::max(camera.nearPlane, 0.01f));
    const auto&          drawables = gpuScene_.drawables();
    const auto&          registry  = scene.registry();
    const auto*          meshes    = registry.storage<MeshRenderer>();
    const auto*          surfaces  = registry.storage<Surface>();
    const size_t         entities  = meshes ? meshes->size() : 0;
    auto surfaceOf = [&](entt::entity e) { return surfaces && surfaces->contains(e) ? &surfaces->get(e) : nullptr; };

    // The poses of models that move, one after the other.
    const auto*                                              poses = registry.storage<AnimationPose>();
    std::vector<std::pair<const AnimationPose*, uint32_t>>   posed;  // by entity index
    size_t                                                   paletteSize = 0;
    std::vector<const AnimationPose*>                        order;
    if (poses) {
        for (const auto [e, pose] : poses->each()) {
            const MeshRenderer* mesh = scene.find<MeshRenderer>(e);
            if (!mesh || !pose.fits(*mesh)) continue;
            const size_t index = entt::to_entity(e);
            if (index >= posed.size()) posed.resize(index + 1);
            posed[index] = {&pose, static_cast<uint32_t>(paletteSize)};
            paletteSize += pose.palette.size();
            order.push_back(&pose);
        }
    }
    reserve(frame, frame.palettes, 9, std::max<size_t>(paletteSize, 1) * sizeof(glm::vec4), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
    if (frame.skins != gpuScene_.skins()) bind(frame, frame.skins = gpuScene_.skins(), 10);
    if (frame.morphs != gpuScene_.morphs()) bind(frame, frame.morphs = gpuScene_.morphs(), 11);
    size_t paletteAt = 0;
    for (const AnimationPose* pose : order) {
        std::memcpy(frame.palettes.mapped + paletteAt * sizeof(glm::vec4), pose->palette.data(), pose->palette.size() * sizeof(glm::vec4));
        paletteAt += pose->palette.size();
    }
    auto poseOf = [&](entt::entity e) {
        const size_t index = entt::to_entity(e);
        return index < posed.size() ? posed[index] : std::pair<const AnimationPose*, uint32_t>{nullptr, 0};
    };

    const size_t levels = drawables.size() * kMaxLods;
    const size_t grain  = std::max(kEntitiesPerJob, entities / (static_cast<size_t>(jobs::threads()) * 4) + 1);
    struct Chunk {
        std::vector<uint32_t> counts;  // per drawable and level
        uint32_t              first = 0, count = 0;
        std::vector<uint64_t> checksums;  // per reach
        std::vector<Instance> blended;
        std::vector<Direct>   blendedDraws;
    };
    std::vector<Chunk> chunks((entities + grain - 1) / grain);
    jobs::parallelFor(entities, grain, [&](size_t begin, size_t end) {
        Chunk& c = chunks[begin / grain];
        c.counts.assign(levels, 0);
        for (size_t k = begin; k < end; ++k) {
            const entt::entity  e    = meshes->data()[k];
            const MeshRenderer& mesh = meshes->get(e);
            const WorldTransform& t  = world_[e];
            const float         r    = InstanceWriter::radius(t, mesh, poseOf(e).first);
            writer.drawables(mesh, surfaceOf(e), [&](uint32_t d) {
                if (drawables[d].alphaMode == AlphaMode::Blend) return;
                ++c.counts[d * kMaxLods + writer.lod(d, t, r)];
                ++c.count;
            });
        }
    });
    std::vector<uint32_t> counts(levels, 0);
    for (Chunk& c : chunks) {
        c.first = p.culled;
        p.culled += c.count;
        for (size_t i = 0; i < levels; ++i) counts[i] += c.counts[i];
    }

    // One command for each that is in use: opaque ones first, then those with cut-outs.
    std::vector<VkDrawIndexedIndirectCommand> commands;
    std::vector<uint32_t>                     commandOf(levels, 0);
    uint32_t                                  instanceOffset = 0;
    for (const AlphaMode mode : {AlphaMode::Opaque, AlphaMode::Mask}) {
        for (size_t i = 0; i < levels; ++i) {
            const GpuScene::Drawable& d = drawables[i / kMaxLods];
            if (!counts[i] || d.alphaMode != mode) continue;
            const GpuScene::Drawable::Level& l = d.levels[i % kMaxLods];
            commandOf[i] = static_cast<uint32_t>(commands.size());
            commands.push_back({l.indexCount, 0, l.firstIndex, d.vertexOffset, instanceOffset});
            instanceOffset += counts[i];
        }
        if (mode == AlphaMode::Opaque) p.opaqueCommands = static_cast<uint32_t>(commands.size());
    }
    p.commandCount = static_cast<uint32_t>(commands.size());

    // The size with everything that is drawn directly is only known afterwards; blended objects are collected until then.
    const uint32_t maxOutline = 4096;
    size_t         blendedMax = 0;
    for (const auto& d : drawables) blendedMax += d.alphaMode == AlphaMode::Blend;
    if (blendedMax) {
        std::vector<size_t> perChunk(chunks.size(), 0);
        jobs::parallelFor(entities, grain, [&](size_t begin, size_t end) {
            for (size_t k = begin; k < end; ++k) {
                const entt::entity e = meshes->data()[k];
                writer.drawables(meshes->get(e), surfaceOf(e), [&](uint32_t d) { perChunk[begin / grain] += drawables[d].alphaMode == AlphaMode::Blend; });
            }
        });
        blendedMax = 0;
        for (const size_t n : perChunk) blendedMax += n;
    }
    reserve(frame, frame.instances, 3, (p.culled + blendedMax + maxOutline + 3) * sizeof(Instance), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
    auto store = [&](uint32_t index, const Instance& i) { std::memcpy(frame.instances.mapped + size_t(index) * sizeof(Instance), &i, sizeof(i)); };

    const uint32_t hidden = settings.gameView ? entt::to_integral(settings.hidden) : kNobody;
    jobs::parallelFor(entities, grain, [&](size_t begin, size_t end) {
        Chunk&   c  = chunks[begin / grain];
        uint32_t at = c.first;
        c.checksums.assign(reaches.size(), 0);
        for (size_t k = begin; k < end; ++k) {
            const entt::entity  e    = meshes->data()[k];
            const MeshRenderer& mesh = meshes->get(e);
            const WorldTransform& t  = world_[e];
            const auto [pose, palette] = poseOf(e);
            writer.write(e, t, mesh, surfaceOf(e), pose, palette, [&](Instance& i, uint32_t d) {
                const uint32_t lod = writer.lod(d, t, i.radius);
                if (drawables[d].alphaMode == AlphaMode::Blend) {
                    if (i.entity == hidden || !view.contains(i.position, i.radius)) return;
                    c.blendedDraws.push_back({d, lod, static_cast<uint32_t>(c.blended.size()), glm::distance(t.position, eye)});
                    c.blended.push_back(i);
                    return;
                }
                const uint32_t level = d * kMaxLods + lod;
                i.command            = commandOf[level];
                store(at++, i);
                if (reaches.empty()) return;
                uint64_t checksum = shadowChecksum(i, level);
                if (pose) checksum = mix(checksum, pose->hash);
                for (size_t r = 0; r < reaches.size(); ++r) {
                    const Reach& reach = reaches[r];
                    if (reach.excluded == i.entity) continue;
                    const glm::vec3 to     = i.position - glm::vec3(reach.bounds);
                    const float     limit  = i.radius + reach.bounds.w;
                    if (reach.sphere ? glm::dot(to, to) <= limit * limit : reach.frustum.contains(i.position, i.radius)) c.checksums[r] += checksum;
                }
            });
        }
    });

    // ---- Which shadow maps are out of date ----
    for (size_t r = 0; r < reaches.size(); ++r) {
        uint64_t checksum = mix(gpuScene_.version(), 1);
        for (const Chunk& c : chunks) checksum += c.checksums[r];
        for (const int layer : reaches[r].layers) {
            ShadowState&     state  = layer < 0 ? sunShadow_ : layerShadows_[static_cast<size_t>(layer)];
            const glm::mat4& matrix = layer < 0 ? ubo.lightViewProj : ubo.shadowViewProj[layer];
            if (state.valid && state.owner == reaches[r].excluded && state.casters == checksum && state.viewProj == matrix) continue;
            state = {matrix, checksum, reaches[r].excluded, true};
            p.shadows.push_back({layer, matrix, reaches[r].excluded});
        }
    }

    // ---- What is drawn one by one: transparent objects from back to front, the grid and the outline ----
    uint32_t next = p.culled;
    for (const Chunk& c : chunks) {
        for (Direct d : c.blendedDraws) {
            store(next, c.blended[d.instance]);
            d.instance = next++;
            p.blended.push_back(d);
        }
    }
    std::stable_sort(p.blended.begin(), p.blended.end(), [](const Direct& a, const Direct& b) { return a.distance > b.distance; });

    if (settings.showGrid && !settings.gameView) {
        const glm::vec3 colors[] = {{0.24f, 0.25f, 0.28f}, {0.80f, 0.27f, 0.27f}, {0.27f, 0.45f, 0.85f}};
        for (int i = 0; i < 3; ++i) {
            Instance line{};
            line.rotation = {0.0f, 0.0f, 0.0f, 1.0f};
            line.scale    = glm::vec3(1.0f);
            line.color    = glm::vec4(colors[i], 1.0f);
            line.params.x = float(kPlain);
            line.extra.x  = 1.0f;
            line.maps.z   = GpuScene::kFlatNormal;
            line.pose     = kNoPose;
            store(next, line);
            p.grid.push_back({gpuScene_.grid(i), 0, next++, 0.0f});
        }
    }
    // The outline is around the selected entity and everything beneath it.
    if (scene.selected != entt::null && wirePipeline_ && settings.showSelectionOutline && !settings.gameView) {
        for (const entt::entity e : scene.subtree(scene.selected)) {
            const MeshRenderer* mesh = scene.find<MeshRenderer>(e);
            if (!mesh) continue;
            if (p.outline.size() >= maxOutline) break;
            const WorldTransform& t = world_[e];
            const auto [pose, palette] = poseOf(e);
            writer.write(e, t, *mesh, scene.find<Surface>(e), pose, palette, [&](Instance i, uint32_t d) {
                if (p.outline.size() >= maxOutline) return;
                i.color  = {1.0f, 0.62f, 0.15f, 1.0f};
                i.params = {float(kPlain), 0.0f, 0.0f, 0.0f};
                store(next, i);
                p.outline.push_back({d, writer.lod(d, t, i.radius), next++, 0.0f});
            });
        }
    }

    // ---- For the culling: the views, and the commands of each, still without instances ----
    const uint32_t viewCount = 1 + static_cast<uint32_t>(p.shadows.size());
    const size_t   total     = std::max<size_t>(size_t(viewCount) * p.commandCount, 1);
    const size_t   size      = total * sizeof(VkDrawIndexedIndirectCommand);
    reserve(frame, frame.views, 8, viewCount * sizeof(CullView), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
    reserve(frame, frame.commandTemplate, 0, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Memory::Staging);
    reserve(frame, frame.commands, 7, size,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Memory::Gpu);
    reserve(frame, frame.visible, 4, std::max<size_t>(size_t(viewCount) * p.culled, 1) * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Gpu);
    reserve(frame, frame.drawn, 0, std::max<size_t>(p.commandCount, 1) * sizeof(VkDrawIndexedIndirectCommand), VK_BUFFER_USAGE_TRANSFER_DST_BIT, Memory::Readback);
    for (uint32_t v = 0; v < viewCount; ++v) {
        CullView      out{};
        const Frustum f = v ? Frustum(p.shadows[v - 1].viewProj) : view;
        std::copy(f.planes.begin(), f.planes.end(), out.planes);
        out.eye      = glm::vec4(eye, v ? 0.0f : 0.25f / pixels);  // smaller than half a pixel across: not visible
        out.excluded = v ? p.shadows[v - 1].excluded : hidden;
        std::memcpy(frame.views.mapped + v * sizeof(CullView), &out, sizeof(out));
        for (uint32_t c = 0; c < p.commandCount; ++c) {
            VkDrawIndexedIndirectCommand command = commands[c];
            command.firstInstance += v * p.culled;
            std::memcpy(frame.commandTemplate.mapped + (size_t(v) * p.commandCount + c) * sizeof(command), &command, sizeof(command));
        }
    }

    frame.stats.objects     = p.culled + static_cast<uint32_t>(blendedMax);
    frame.stats.lights      = static_cast<uint32_t>(lights.size()) + (sunLight ? 1 : 0);
    frame.stats.shadowMaps  = static_cast<uint32_t>(p.shadows.size());
    frame.stats.drawn       = static_cast<uint32_t>(p.blended.size());
    frame.stats.drawCalls   = static_cast<uint32_t>(p.blended.size() + p.grid.size() + p.outline.size());
    frame.stats.triangles   = 0;
    for (const Direct& d : p.blended) frame.stats.triangles += drawables[d.drawable].levels[d.lod].indexCount / 3;
    return p;
}

void Renderer::readStats(Frame& frame) {
    if (frame.drawn.mapped) {
        std::vector<VkDrawIndexedIndirectCommand> commands(frame.commandCount);
        if (!commands.empty()) std::memcpy(commands.data(), frame.drawn.mapped, commands.size() * sizeof(commands[0]));
        for (const auto& c : commands) {
            frame.stats.drawn += c.instanceCount;
            frame.stats.triangles += uint64_t(c.instanceCount) * (c.indexCount / 3);
            frame.stats.drawCalls += c.instanceCount > 0;
        }
        uint64_t t[kTimestamps]{};
        if (frame.timestamps && vkGetQueryPoolResults(ctx_.device, frame.timestamps, 0, kTimestamps, sizeof(t), t, sizeof(t[0]), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            auto ms = [&](int from, int to) { return static_cast<float>(static_cast<double>(t[to] - t[from]) * timestampPeriod_ * 1e-6); };
            frame.stats.gpuCullMs   = ms(0, 1);
            frame.stats.gpuShadowMs = ms(1, 2);
            frame.stats.gpuMs       = ms(0, 3);
        }
        const GpuMemoryUse memory = ctx_.memoryUse();
        frame.stats.gpuMemoryUsed     = memory.used;
        frame.stats.gpuMemoryReserved = memory.reserved;
        frame.stats.gpuAllocations    = memory.allocations;
        stats_ = frame.stats;
    }
    frame.stats        = {};
    frame.commandCount = 0;
}

void Renderer::drawIndirect(VkCommandBuffer cmd, const Frame& frame, const Prepared& p, uint32_t view, int shadowLayer, VkPipeline opaque, VkPipeline cutout) {
    const PushData push{shadowLayer, 0, 0, 0, 0};
    vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
    constexpr uint32_t kStride = sizeof(VkDrawIndexedIndirectCommand);
    const VkDeviceSize first   = VkDeviceSize(view) * p.commandCount * kStride;
    if (p.opaqueCommands) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, opaque);
        vkCmdDrawIndexedIndirect(cmd, frame.commands.buffer, first, p.opaqueCommands, kStride);
    }
    if (p.commandCount > p.opaqueCommands) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, cutout);
        vkCmdDrawIndexedIndirect(cmd, frame.commands.buffer, first + VkDeviceSize(p.opaqueCommands) * kStride, p.commandCount - p.opaqueCommands, kStride);
    }
}

void Renderer::drawDirect(VkCommandBuffer cmd, VkPipeline pipeline, const std::vector<Direct>& draws) {
    if (draws.empty()) return;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const PushData push{0, 1, 0, 0, 0};
    vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
    for (const Direct& d : draws) {
        const GpuScene::Drawable& drawable = gpuScene_.drawables()[d.drawable];
        const auto&               level    = drawable.levels[d.lod];
        vkCmdDrawIndexed(cmd, level.indexCount, 1, level.firstIndex, drawable.vertexOffset, d.instance);
    }
}

// Draws the shadow maps that are out of date. They are shared by all frames in flight and are always left readable.
void Renderer::recordShadows(VkCommandBuffer cmd, const Frame& frame, const Prepared& p) {
    constexpr VkPipelineStageFlags2 kDepthStages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    std::vector<VkImageMemoryBarrier2> barriers;
    auto add = [&](VkImage image, uint32_t layer, uint32_t count, bool before, VkImageLayout from, VkImageLayout to) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask     = before ? VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | kDepthStages : kDepthStages;
        b.srcAccessMask    = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        b.dstStageMask     = before ? kDepthStages : VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        b.dstAccessMask    = before ? VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        b.oldLayout        = from;
        b.newLayout        = to;
        b.image            = image;
        b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, layer, count};
        barriers.push_back(b);
    };
    auto submit = [&] {
        if (barriers.empty()) return;
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
        d.pImageMemoryBarriers    = barriers.data();
        vkCmdPipelineBarrier2(cmd, &d);
        barriers.clear();
    };
    if (!shadowMapsReady_) {  // the layout must be valid even if they are unused
        add(shadowMap_.image, 0, 1, false, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        add(lightShadows_.image, 0, kShadowLayers, false, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        submit();
        shadowMapsReady_ = true;
    }
    auto addAll = [&](bool before) {
        const VkImageLayout drawing = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, reading = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        for (const ShadowView& s : p.shadows) {
            add(s.layer < 0 ? shadowMap_.image : lightShadows_.image, static_cast<uint32_t>(std::max(s.layer, 0)), 1, before, before ? reading : drawing, before ? drawing : reading);
        }
        submit();
    };
    addAll(true);
    for (size_t i = 0; i < p.shadows.size(); ++i) {
        const ShadowView& s    = p.shadows[i];
        const uint32_t    size = s.layer < 0 ? kShadowMapSize : kLayerSize;
        VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        depth.imageView               = s.layer < 0 ? shadowMap_.view : lightShadowLayers_[static_cast<size_t>(s.layer)];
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
        drawIndirect(cmd, frame, p, static_cast<uint32_t>(i) + 1, s.layer, shadowPipeline_, shadowCutoutPipeline_);
        vkCmdEndRendering(cmd);
    }
    addAll(false);
}

// Copies the user interface of the game to the GPU, without what has no texture yet.
void Renderer::drawLines(VkCommandBuffer cmd, Frame& frame, VkExtent2D size) {
    if (lines.empty()) return;
    const size_t bytes = lines.size() * sizeof(DebugLine);
    reserve(frame, frame.lines, 0, bytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, Memory::Upload);
    std::memcpy(frame.lines.mapped, lines.data(), bytes);
    const VkDeviceSize offset = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &frame.lines.buffer, &offset);
    for (const bool behind : {true, false}) {
        const PushData push{static_cast<int32_t>(size.width), behind ? 1u : 0u, 0, 0, 0};
        vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, behind ? hiddenLinesPipeline_ : linesPipeline_);
        vkCmdDraw(cmd, 6, static_cast<uint32_t>(lines.size()), 0, 0);
    }
}

uint32_t Renderer::prepareOverlay(Frame& frame, const Overlay& overlay) {
    if (overlay.quads.empty()) return 0;
    reserve(frame, frame.quads, 12, overlay.quads.size_bytes(), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
    auto*    out   = reinterpret_cast<UiQuad*>(frame.quads.mapped);
    uint32_t count = 0;
    for (const UiQuad& q : overlay.quads) {
        UiQuad copy = q;
        if (q.params.y != UiQuad::Box) {
            const uint32_t slot = gpuScene_.textureSlot(static_cast<int>(q.params.z));
            if (q.params.y == UiQuad::Character && slot == GpuScene::kWhite) continue;
            copy.params.z = static_cast<float>(slot);
        }
        out[count++] = copy;
    }
    return count;
}

// Copies what has happened to the emitters to the GPU, and finds out which of them are in the picture.
void Renderer::prepareParticles(Frame& frame, Particles& particles, const Camera& camera, Prepared& p) {
    Particles::Frame now = particles.take();
    frame.stats.particles = now.alive;
    if (now.emitters.empty()) return;
    for (Particles::Emitter& e : now.emitters) e.extra.z = gpuScene_.textureSlot(static_cast<int>(e.extra.z));
    if (now.births.empty()) now.births.emplace_back();
    auto fill = [&](GpuBuffer& buffer, uint32_t binding, const auto& data) {
        reserve(frame, buffer, binding, data.size() * sizeof(data[0]), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
        std::memcpy(buffer.mapped, data.data(), data.size() * sizeof(data[0]));
    };
    fill(frame.emitters, 13, now.emitters);
    fill(frame.births, 14, now.births);
    fill(frame.groups, 15, now.groups);

    // The particles themselves stay on the GPU, also when they need more room.
    constexpr VkDeviceSize kSize = 32;
    if (const VkDeviceSize size = std::max<VkDeviceSize>(std::bit_ceil(now.places), 4096) * kSize; particleBuffer_.size < size) {
        const GpuBuffer old = particleBuffer_;
        particleBuffer_     = ctx_.createBuffer(size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Memory::Gpu);
        if (old.buffer) {
            memoryBarrier(frame.cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
            const VkBufferCopy all{0, 0, old.size};
            vkCmdCopyBuffer(frame.cmd, old.buffer, particleBuffer_.buffer, 1, &all);
            frame.garbage.buffers.push_back(old);
        }
    }
    if (frame.particles != particleBuffer_.buffer) bind(frame, frame.particles = particleBuffer_.buffer, 16);
    p.particleGroups = now.moves ? static_cast<uint32_t>(now.groups.size()) : 0;

    const VkExtent2D ext = swapchain_.extent;
    const Frustum    view(glm::scale(glm::mat4(1.0f), glm::vec3(1.0f, -1.0f, 1.0f)) * camera.projection(float(ext.width) / float(ext.height)) * camera.view());
    const glm::vec3  eye = camera.position();
    for (const Particles::Draw& d : now.draws) {
        if (view.contains(d.center, d.radius)) p.particles.push_back({d.emitter, 0, now.emitters[d.emitter].ring.w, glm::distance(d.position, eye)});
    }
    std::stable_sort(p.particles.begin(), p.particles.end(), [](const Direct& a, const Direct& b) { return a.distance > b.distance; });
    frame.stats.drawCalls += static_cast<uint32_t>(p.particles.size());
}

// Transparent objects and particles, from back to front.
void Renderer::drawTransparent(VkCommandBuffer cmd, const Prepared& p) {
    std::vector<Direct> some;
    auto                next = p.blended.begin();
    for (const Direct& e : p.particles) {
        some.clear();
        while (next != p.blended.end() && next->distance >= e.distance) some.push_back(*next++);
        const bool first = &e == p.particles.data() || !some.empty();
        drawDirect(cmd, blendPipeline_, some);
        if (first) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, particlesPipeline_);
        const PushData push{static_cast<int32_t>(e.drawable), 0, 0, 0, 0};
        vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
        vkCmdDraw(cmd, e.instance * 6, 1, 0, 0);
    }
    some.assign(next, p.blended.end());
    drawDirect(cmd, blendPipeline_, some);
}

void Renderer::recordCommands(Frame& frame, uint32_t imageIndex, const Scene& scene, const Camera& camera, Particles& particles, const Overlay& overlay, ImDrawData* ui) {
    VkCommandBuffer    cmd  = frame.cmd;
    const VkExtent2D   ext  = swapchain_.extent;
    const bool         msaa = swapchain_.samples != VK_SAMPLE_COUNT_1_BIT;
    const Environment& env  = scene.environment;

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(cmd, &begin));
    if (frame.timestamps) vkCmdResetQueryPool(cmd, frame.timestamps, 0, kTimestamps);
    auto timestamp = [&](uint32_t i) { if (frame.timestamps) vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, frame.timestamps, i); };

    // A picture for an agent or a file should be complete.
    gpuScene_.update(cmd, frame.garbage, !captures_.empty());
    Prepared p         = prepare(frame, scene, camera);
    frame.commandCount = p.commandCount;
    const uint32_t quads = prepareOverlay(frame, overlay);
    prepareParticles(frame, particles, camera, p);

    // ---- The GPU finds out what is visible and which lights matter where ----
    timestamp(0);
    const VkDescriptorSet sets[] = {frame.descriptorSet, gpuScene_.textureSet()};
    for (const VkPipelineBindPoint point : {VK_PIPELINE_BIND_POINT_COMPUTE, VK_PIPELINE_BIND_POINT_GRAPHICS}) {
        vkCmdBindDescriptorSets(cmd, point, pipelineLayout_, 0, 2, sets, 0, nullptr);
    }
    const PushData cull{0, 0, p.culled, 1 + static_cast<uint32_t>(p.shadows.size()), p.commandCount};
    if (p.commandCount) {
        const VkBufferCopy all{0, 0, VkDeviceSize(cull.viewCount) * p.commandCount * sizeof(VkDrawIndexedIndirectCommand)};
        vkCmdCopyBuffer(cmd, frame.commandTemplate.buffer, frame.commands.buffer, 1, &all);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    }
    vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(cull), &cull);
    if (p.culled) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullPipeline_);
        vkCmdDispatch(cmd, (p.culled + 63) / 64, 1, 1);
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, lightsPipeline_);
    vkCmdDispatch(cmd, 1, 1, kGridZ);
    if (p.particleGroups) {
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,  // of the last frame, too
                      VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, moveParticlesPipeline_);
        vkCmdDispatch(cmd, p.particleGroups, 1, 1);
    }
    memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
                  VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
    if (p.commandCount) {
        const VkBufferCopy main{0, 0, VkDeviceSize(p.commandCount) * sizeof(VkDrawIndexedIndirectCommand)};
        vkCmdCopyBuffer(cmd, frame.commands.buffer, frame.drawn.buffer, 1, &main);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    }
    timestamp(1);

    const VkBuffer     vertices = gpuScene_.vertices();
    const VkDeviceSize offset   = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertices, &offset);
    vkCmdBindIndexBuffer(cmd, gpuScene_.indices(), 0, VK_INDEX_TYPE_UINT32);
    recordShadows(cmd, frame, p);
    timestamp(2);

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

    drawIndirect(cmd, frame, p, 0, 0, solidPipeline_, cutoutPipeline_);
    drawDirect(cmd, linePipeline_, p.grid);
    drawTransparent(cmd, p);  // over the grid
    drawDirect(cmd, wirePipeline_, p.outline);
    drawLines(cmd, frame, ext);

    if (quads && overlay.area.extent.width && overlay.area.extent.height) {
        const PushData push{static_cast<int32_t>(ext.width), ext.height, 0, 0, 0};
        vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, overlayPipeline_);
        vkCmdSetScissor(cmd, 0, 1, &overlay.area);
        vkCmdDraw(cmd, 6, quads, 0, 0);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
    }

    // Editor UI on top.
    if (ui) ImGui_ImplVulkan_RenderDrawData(ui, cmd);

    vkCmdEndRendering(cmd);
    timestamp(3);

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
