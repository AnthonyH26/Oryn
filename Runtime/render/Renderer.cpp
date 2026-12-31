#include "render/Renderer.h"

#include "animation/Animation.h"
#include "core/Jobs.h"
#include "core/Profile.h"
#include "core/Window.h"
#include "render/MeshLibrary.h"
#include "render/SkyLibrary.h"
#include "render/TextureLibrary.h"
#include "scene/Camera.h"
#include "scene/CameraDirector.h"
#include "scene/Decals.h"
#include "scene/Scene.h"

#include <imgui.h>
#include <imgui_impl_vulkan.h>

#include <glm/gtc/packing.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <atomic>
#include <bit>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstring>
#include <mutex>
#include <tuple>
#include <unordered_map>
#include <vector>

// Compiled by CMake from shaders/, and part of the program, so that games need no files for them.
namespace shaders {
constexpr uint32_t meshVert[] = {
#include "shaders/mesh.vert.inc"
};
constexpr uint32_t meshFrag[] = {
#include "shaders/mesh.frag.inc"
};
constexpr uint32_t motionVert[] = {
#include "shaders/motion.vert.inc"
};
constexpr uint32_t motionFrag[] = {
#include "shaders/motion.frag.inc"
};
constexpr uint32_t depthFrag[] = {
#include "shaders/depth.frag.inc"
};
constexpr uint32_t skyVert[] = {
#include "shaders/final.vert.inc"
};
constexpr uint32_t skyFrag[] = {
#include "shaders/sky.frag.inc"
};
constexpr uint32_t shadowVert[] = {
#include "shaders/shadow.vert.inc"
};
constexpr uint32_t shadowFrag[] = {
#include "shaders/shadow.frag.inc"
};
constexpr uint32_t grassVert[] = {
#include "shaders/grass.vert.inc"
};
constexpr uint32_t pyramidComp[] = {
#include "shaders/pyramid.comp.inc"
};
constexpr uint32_t cullComp[] = {
#include "shaders/cull.comp.inc"
};
constexpr uint32_t fogComp[] = {
#include "shaders/fog.comp.inc"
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
constexpr uint32_t particlesortComp[] = {
#include "shaders/particlesort.comp.inc"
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
constexpr VkFormat kShadowFormat    = VK_FORMAT_D32_SFLOAT;
constexpr VkFormat kSunFormat       = VK_FORMAT_D16_UNORM;  // half as much memory. Equally exact everywhere, as its light is parallel; far away from a lamp it would be too rough
constexpr int      kShadowPatience  = 300;  // frames until memory is given back
constexpr float    kOcclusionReach  = 0.6f;  // metres
constexpr uint32_t kGridX = 16, kGridY = 9, kGridZ = 24, kCellSize = 128 * 4;  // of the light lists
constexpr uint32_t kDecalCellSize   = 64 * 4;
constexpr size_t   kMaxDecals       = 1024;  // in the picture at once
constexpr uint32_t kRestless        = 0x08000000u, kNoShadow = 0x04000000u;  // must match frame.glsl
constexpr uint32_t kStirs           = 60;  // frames for which something still counts as moving after it did
constexpr uint32_t kDetailTurn      = 12;  // one shadow map in so many frames is drawn again only because levels of detail changed
constexpr uint32_t kMoving          = 0x80000000u, kDecalStill = 0xffffffffu, kDecalAll = 0xfffffffeu;
constexpr uint32_t kNobody          = 0xffffffffu;
constexpr uint32_t kNoPose          = 0xffffffffu;
constexpr uint32_t kTimestamps      = 7;
constexpr float    kClear           = 2.0f;  // in Instance::extra: shows what is behind it
constexpr uint32_t kMirrorShift     = 28;    // in Instance::emissiveMap
constexpr float    kFogReach        = 100.0f;  // metres up to which lamps and shadows are seen in fog
constexpr int      kMostCopies      = 4;     // of what is behind clear things, in one picture
constexpr VkFormat kPictureFormat   = VK_FORMAT_R8G8B8A8_UNORM;  // of cameras of the scene
constexpr size_t   kMaxPictures     = 8;
constexpr VkFormat kMirrorFormat    = PostProcess::kColorFormat;
constexpr int      kPicturePatience = 300;  // frames until one that no camera draws is given back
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
    glm::mat4  sunViewProj[Quality::kMaxSunRanges];
    glm::vec4  sunTexels;
    glm::vec4  cameraPos, cameraForward, cameraRight, cameraUp;
    glm::vec4  toSun;     // w = shadows on
    glm::vec4  sunColor;
    glm::vec4  params;    // ambient, light count, shadow maps of the sun, exposure
    glm::vec4  fog;       // w = density
    glm::vec4  lens;      // projection: x and y scale, x and y offset
    glm::vec4  clusters;  // window size, distance of the first and of the last slice
    glm::uvec4 counts;    // directional lights
    glm::vec4  screen;    // ambient occlusion, depth known, tone mapping, sky map
    glm::vec4  depthLens;
    glm::vec4  skyMap;
    glm::vec4  skyShape[9];
    glm::vec4  wind;      // where it blows to along X and Z, m/s, time
    glm::mat4  lastViewProj;
    glm::uvec4 pyramid;
    glm::mat4  shadowViewProj[32];
    glm::vec4  clip;
    glm::vec4  mirrorPlanes[4];
    glm::uvec4 mirrorSlots;
    glm::vec4  fogShape;
    glm::vec4  daySun;    // clouds
    glm::vec4  dayDrift;  // of the clouds, cosine and sine of how it is turned
    glm::vec4  steady;    // shifts what is random, level of textures
    glm::mat4  stillViewProj, lastStillViewProj, lastInverse;
    glm::uvec4 behind;  // its texture, its levels, those of mirrors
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
    glm::vec4  clear;
};
static_assert(sizeof(Instance) == 160);

struct GpuDecal {
    glm::vec4  rotation, position, halfSize, color, params, emissive;
    glm::uvec4 maps;
    uint32_t   emissiveMap, target, pad[2];
};
static_assert(sizeof(GpuDecal) == 128);

struct CullView {
    glm::vec4 planes[6];
    glm::vec4 eye;
    uint32_t  excluded;
    uint32_t  flat;  // without perspective
    uint32_t  part;  // ShadowView::Part
    uint32_t  pad;
};

struct PushData {
    int32_t  view;
    uint32_t direct;
    uint32_t instanceCount, viewCount, commandCount;
};
// -----------------------------------------------------

enum ShadingMode : int { kLit = 0, kLitGradient = 1, kPlain = 2, kUnlit = 3, kTerrain = 4 };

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
glm::mat4 directionalViewProj(const glm::vec3& toSun, const Camera& camera, uint32_t mapSize, float& texelSize) {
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

// The shadow map for the part of the view between two distances: a square around the sphere that contains it, so that turning the
// camera changes nothing. It is a little larger and moves in steps of a 16th, so that it need not be drawn in each frame.
glm::mat4 rangeViewProj(const glm::vec3& toSun, const FrameUBO& ubo, float from, float to, float towardsSun, uint32_t mapSize, float& texelSize) {
    const float x      = (1.0f + std::abs(ubo.lens.z)) / std::abs(ubo.lens.x), y = (1.0f + std::abs(ubo.lens.w)) / std::abs(ubo.lens.y);
    const float t2     = x * x + y * y;  // of the angle to the corners
    const bool  flat   = ubo.cameraPos.w < 0.5f;  // then x and y are metres, and the view is a box
    const float middle = flat ? 0.5f * (from + to) : std::min(to, 0.5f * (from + to) * (1.0f + t2));
    const float radius = flat ? std::sqrt((to - middle) * (to - middle) + t2) : std::sqrt((to - middle) * (to - middle) + to * to * t2);
    const float half   = std::ceil(radius * 16.0f) / 15.0f;
    const float step   = half / 8.0f;
    const glm::vec3 up   = std::abs(toSun.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
    const glm::mat4 view = glm::lookAt(toSun, glm::vec3(0.0f), up);
    const glm::vec3 c    = glm::round(glm::vec3(view * glm::vec4(glm::vec3(ubo.cameraPos) + glm::vec3(ubo.cameraForward) * middle, 1.0f)) / step) * step;
    texelSize            = 2.0f * half / static_cast<float>(mapSize);
    return glm::ortho(c.x - half, c.x + half, c.y - half, c.y + half, -c.z - half - towardsSun, -c.z + half) * view;
}

// The same as in tone.glsl: the light that looks like this colour in the end.
glm::vec3 lightOf(const glm::vec3& srgb, ToneMapping mode) {
    const glm::vec3 c = glm::min(toLinear(srgb), glm::vec3(0.9f));
    if (mode == ToneMapping::Filmic) {
        const glm::vec3 a = 2.51f - c * 2.43f, b = 0.03f - c * 0.59f;
        return (-b + glm::sqrt(glm::max(b * b + 4.0f * a * c * 0.14f, glm::vec3(0.0f)))) / (2.0f * a * 0.7f);
    }
    const float brightest = std::max({c.r, c.g, c.b}), start = 0.76f, d = 1.0f - start;
    return mode == ToneMapping::None || brightest <= start ? c : c * ((d * d / (1.0f - brightest) - d + start) / brightest);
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
    if (i.emissive.w > 0.0f && i.extra.w == 0.0f) {  // cut-outs
        const float    values[] = {i.color.a, i.emissive.w, i.extra.x};
        uint32_t       bits[3];
        std::memcpy(bits, values, sizeof(bits));
        for (const uint32_t b : bits) h = mix(h, b);
        h = mix(h, i.maps.x);
    }
    return h;
}

// What few materials have, once for all that have the same. Must match pattern.glsl.
struct Look {
    glm::vec4 scatter, pattern, color, more;
    bool      operator==(const Look&) const = default;
};
class Looks {
public:
    static constexpr uint32_t kMost = 0xffff;  // see Instance::maps

    Looks() : turn_(++turns()) {}

    // Its number, from 1. From several threads at once.
    uint32_t of(const Surface& s) {
        const Look look{glm::vec4(toLinear(s.scatterColor), s.scatterDepth),
                        {static_cast<float>(s.pattern), 1.0f / std::max(s.patternSize, 1e-4f), s.patternAmount, s.patternSharpness},
                        glm::vec4(toLinear(s.patternColor), s.patternRoughness), {s.patternMetallic, s.patternHeight, s.patternUpward, s.scatter}};
        thread_local struct { uint64_t turn = 0; Look look{}; uint32_t number = 0; } last;  // mostly the same again
        if (last.turn == turn_ && last.look == look) return last.number;
        uint64_t hash = 0, words[sizeof(Look) / 8];
        std::memcpy(words, &look, sizeof(look));
        for (const uint64_t w : words) hash = mix(hash, w);
        const std::lock_guard lock(mutex_);
        const auto [it, fresh] = known_.try_emplace(hash, static_cast<uint32_t>(all_.size() + 1));
        if (fresh && all_.size() == kMost) return known_.erase(it), 0;
        if (fresh) all_.push_back(look);
        last = {turn_, look, it->second};
        return it->second;
    }
    const std::vector<Look>& all() const { return all_; }

private:
    static std::atomic<uint64_t>& turns() { static std::atomic<uint64_t> t = 0; return t; }

    const uint64_t                         turn_;
    std::mutex                             mutex_;
    std::vector<Look>                      all_;
    std::unordered_map<uint64_t, uint32_t> known_;
};

// Turns the entities into instances.
class InstanceWriter {
public:
    // `movers`: null if nobody asks for what moves, as there are no decals.
    InstanceWriter(const GpuScene& scene, const glm::vec3& eye, float pixelsPerUnit, float nearPlane, bool flat, const Scene* movers, const std::vector<std::pair<entt::entity, uint32_t>>* mirrors, const Scene& all, Looks& looks)
        : scene_(scene), all_(all), looks_(looks), movers_(movers), mirrors_(mirrors), eye_(eye), pixels_(pixelsPerUnit), near_(nearPlane), flat_(flat) {}

    // The simplest version that is off by less than a pixel in the picture.
    uint32_t lod(uint32_t drawable, const WorldTransform& t, float radius) const {
        const GpuScene::Drawable& d = scene_.drawables()[drawable];
        if (d.lods == 1) return 0;
        const glm::vec3 s     = glm::abs(t.scale);
        const float     scale = pixels_ * std::max({s.x, s.y, s.z}) / (flat_ ? 1.0f : std::max(glm::distance(t.position, eye_) - radius, near_));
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

    // Half of the size of its box, before it is scaled.
    static glm::vec3 halfExtents(const MeshRenderer& mesh) {
        if (mesh.modelId >= 0) return MeshLibrary::get(mesh.modelId).halfExtents;
        return mesh.shape == PrimitiveType::Plane ? glm::vec3(0.5f, 0.0f, 0.5f) : glm::vec3(0.5f);
    }

    // Drawn after everything else, from back to front, as one sees through.
    bool blends(const MeshRenderer& mesh, const Surface* surface, uint32_t drawable) const {
        return scene_.drawables()[drawable].alphaMode == AlphaMode::Blend || (surface && surface->clear() && !(surface->imported && mesh.hasMaterials()));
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
        const uint32_t  flags = (movers_ && decals::moves(*movers_, e) ? kMoving : 0u) | (mesh.shadows ? 0u : kNoShadow);
        const glm::vec4 color(toLinear(s.color), 1.0f);
        const uint32_t  look = s.special() ? looks_.of(s) << 16 : 0u;
        if (s.pattern != Surface::Pattern::None) i.clear.w = static_cast<float>(all_.id(e) % 997) * 3.7f;  // looks different on each, but always the same
        if (!s.imported || !mesh.hasMaterials()) {
            i.color       = color;
            i.params      = {float(s.gradient ? kLitGradient : kLit), s.roughness, s.metallic, s.normalMap.id >= 0 ? 1.0f : 0.0f};
            i.extra       = {s.tiling, 0.0f, s.emissive, 0.0f};
            i.maps        = {scene_.textureSlot(s.colorMap.id), scene_.textureSlot(s.metallicRoughnessMap.id),
                             scene_.textureSlot(s.normalMap.id, GpuScene::kFlatNormal), scene_.textureSlot(s.occlusionMap.id) | look};
            i.emissiveMap = scene_.textureSlot(s.emissiveMap.id) | flags;
            if (s.occlusionMap.id >= 0) i.extra.y = 1.0f;
            if (s.emissiveMap.id >= 0) i.emissive = glm::vec4(glm::vec3(s.emissive), 0.0f), i.extra.z = 0.0f;
            i.clear.z = s.waves;
            if (s.clear()) {
                const glm::vec3 size = 2.0f * halfExtents(mesh) * glm::abs(t.scale);
                i.extra.w    = kClear;
                i.clear      = {s.opacity, s.refraction, s.waves, s.clarity};
                i.emissive.w = std::min({size.x, size.y, size.z});  // how thick it is; 0 = open
            }
            if (s.mirror && mirrors_) {
                const auto it = std::lower_bound(mirrors_->begin(), mirrors_->end(), std::pair{e, 0u});
                if (it != mirrors_->end() && it->first == e) i.emissiveMap |= (it->second + 1) << kMirrorShift;
            }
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
                             scene_.textureSlot(m.normalMap, GpuScene::kFlatNormal), scene_.textureSlot(m.occlusionMap) | look};
            i.emissiveMap = scene_.textureSlot(m.emissiveMap) | flags;
            f(i, drawable);
        });
    }

private:
    const GpuScene& scene_;
    const Scene&    all_;
    Looks&          looks_;
    const Scene*    movers_;
    const std::vector<std::pair<entt::entity, uint32_t>>* mirrors_;  // null: they show none
    glm::vec3       eye_;
    float           pixels_, near_;
    bool            flat_;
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

VkImageMemoryBarrier2 colorBarrier(VkImage image, VkAccessFlags2 srcAccess) {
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
}

// Of a picture that is drawn, and read by other passes before and after that.
void turnPicture(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to) {
    constexpr VkPipelineStageFlags2 kUsers = VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT | VK_PIPELINE_STAGE_2_CLEAR_BIT;
    constexpr VkAccessFlags2        kWrite = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask     = kUsers;
    b.srcAccessMask    = kWrite;
    b.dstStageMask     = kUsers;
    b.dstAccessMask    = kWrite | VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b.oldLayout        = from;
    b.newLayout        = to;
    b.image            = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers    = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

}  // namespace

Renderer::Renderer(VulkanContext& ctx, Window& window)
    : ctx_(ctx), window_(window), swapchain_(ctx, window.native(), window.framebufferExtent()), gpuScene_(ctx), gpuTerrains_(ctx, gpuScene_), gpuPlants_(ctx), main_(ctx), sky_(ctx) {
    setQuality(Quality::of(suggestedQuality()));
    createShadowSampler();
    createDescriptors();
    createFrames();
}

namespace {
void destroyBuffers(VulkanContext& ctx, auto& f) {
    for (GpuBuffer* b : {&f.terrains, &f.uniforms, &f.instances, &f.lights, &f.commandTemplate, &f.views, &f.palettes, &f.quads, &f.lines, &f.emitters, &f.births, &f.groups, &f.order, &f.looks, &f.commands, &f.visible, &f.cells, &f.decals, &f.decalCells, &f.later, &f.drawn}) ctx.destroy(*b);
}
}  // namespace

void Renderer::destroy(View& view) {
    ctx_.destroy(view.pyramid);
    ctx_.destroy(view.fog);
    for (ShadowMap* m : {&view.sunMap, &view.lightMaps, &view.sunStill, &view.lightStill}) {
        for (VkImageView v : m->layers) vkDestroyImageView(ctx_.device, v, nullptr);
        ctx_.destroy(m->image);
    }
}

void Renderer::destroy(CameraPicture& picture, GpuGarbage& garbage) {
    for (Frame& f : picture.frames) {
        gpuScene_.free(f.garbage);
        destroyBuffers(ctx_, f);
    }
    destroy(picture.view);
    vkDestroyDescriptorPool(ctx_.device, picture.pool, nullptr);
    vkDestroyImageView(ctx_.device, picture.shown, nullptr);
    ctx_.destroy(picture.image);
    garbage.textureSlots.push_back(picture.slot);
    if (picture.view.behindSlot) garbage.textureSlots.push_back(picture.view.behindSlot);
}

Renderer::~Renderer() {
    VkDevice d = ctx_.device;
    vkDeviceWaitIdle(d);

    for (auto& [name, picture] : cameraPictures_) if (picture) destroy(*picture, frames_[0].garbage);
    for (auto& picture : mirrors_) if (picture) destroy(*picture, frames_[0].garbage);
    for (Frame& f : frames_) {
        gpuScene_.free(f.garbage);
        vkDestroyFence(d, f.inFlight, nullptr);
        vkDestroySemaphore(d, f.imageAvailable, nullptr);
        vkDestroyQueryPool(d, f.timestamps, nullptr);
        destroyBuffers(ctx_, f);
    }
    ctx_.destroy(captureBuffer_);
    ctx_.destroy(particleBuffer_);
    ctx_.destroy(bladeIndices_);
    destroy(main_);
    vkDestroyCommandPool(d, commandPool_, nullptr);
    vkDestroySampler(d, shadowSampler_, nullptr);
    destroyPipelines();
    vkDestroyPipelineLayout(d, pipelineLayout_, nullptr);
    vkDestroyDescriptorPool(d, descriptorPool_, nullptr);
    vkDestroyDescriptorSetLayout(d, setLayout_, nullptr);
    // gpuScene_ and swapchain_ are destroyed by their own destructors after this.
}

// ---------------------------------------------------------------------------
// Setup
// ---------------------------------------------------------------------------

bool Renderer::fitShadowMap(ShadowMap& m, uint32_t size, uint32_t layers, GpuGarbage& garbage, bool still) {
    const VkFormat format = &m == &view_->sunMap || &m == &view_->sunStill ? kSunFormat : kShadowFormat;
    const auto     has  = static_cast<uint32_t>(m.layers.size());
    const uint32_t step = std::max(std::bit_ceil(layers) / 4, 1u), want = (layers + step - 1) / step * step;  // some to spare, so that it needn't change often
    m.unused            = has > want ? m.unused + 1 : 0;
    if (layers == 0 ? !has || m.unused < kShadowPatience : m.size == size && has >= layers && m.unused < kShadowPatience) return false;
    garbage.images.push_back(m.image);
    garbage.views.insert(garbage.views.end(), m.layers.begin(), m.layers.end());
    m = {};
    if (!still) ++pictures_;
    if (layers == 0) return true;
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = format;
    ii.extent      = {size, size, 1};
    ii.mipLevels   = 1;
    ii.arrayLayers = want;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
    ii.usage       = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | (still ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    m.image        = ctx_.createImage(ii, VK_IMAGE_ASPECT_DEPTH_BIT, true);
    m.size         = size;
    for (uint32_t i = 0; i < want; ++i) {
        VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
        vi.image            = m.image.image;
        vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
        vi.format           = format;
        vi.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, i, 1};
        VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &m.layers.emplace_back()));
    }
    return true;
}

void Renderer::createShadowSampler() {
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

// For the frames of one view.
VkDescriptorPool Renderer::createPool() {
    const VkDescriptorPoolSize poolSizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, kFramesInFlight},
                                              {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 9 * kFramesInFlight},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, kFramesInFlight},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 22 * kFramesInFlight}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.maxSets       = kFramesInFlight;
    pi.poolSizeCount = static_cast<uint32_t>(std::size(poolSizes));
    pi.pPoolSizes    = poolSizes;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    VK_CHECK(vkCreateDescriptorPool(ctx_.device, &pi, nullptr, &pool));
    return pool;
}

void Renderer::createDescriptors() {
    constexpr VkShaderStageFlags kAll = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT | VK_SHADER_STAGE_COMPUTE_BIT;
    constexpr VkShaderStageFlags kCompute = VK_SHADER_STAGE_COMPUTE_BIT;
    const VkDescriptorSetLayoutBinding bindings[] = {
        {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, kAll, nullptr},
        {1, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, kAll, nullptr},
        {2, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, kAll, nullptr},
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
        {17, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},     // ambient occlusion
        {18, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT | kCompute, nullptr},  // depth of the scene
        {19, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},  // reflections of the sky
        {20, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},     // the sky
        {21, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},  // terrains
        {22, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT, nullptr},              // tufts of grass
        {23, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},             // depth pyramid
        {24, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},             // instances that seem to be hidden
        {25, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT | kCompute, nullptr},  // decals
        {26, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT | kCompute, nullptr},  // decals of each cell
        {27, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},     // shadow maps, for how far away what casts it is
        {28, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
        {29, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, kCompute, nullptr},                                  // light in fog
        {30, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, kAll, nullptr},
        {31, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | kCompute, nullptr},   // order of particles
        {32, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},              // patterns of materials
    };
    // Pictures only exist while something needs them.
    std::array<VkDescriptorBindingFlags, std::size(bindings)> flags{};
    for (size_t i = 0; i < flags.size(); ++i) if (bindings[i].descriptorType == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER || bindings[i].binding >= 22) flags[i] = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    fi.bindingCount  = static_cast<uint32_t>(flags.size());
    fi.pBindingFlags = flags.data();
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.pNext        = &fi;
    li.bindingCount = static_cast<uint32_t>(std::size(bindings));
    li.pBindings    = bindings;
    VK_CHECK(vkCreateDescriptorSetLayout(ctx_.device, &li, nullptr, &setLayout_));

    descriptorPool_ = createPool();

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

void Renderer::destroyPipelines() {
    for (VkPipeline* p : {&motionPipeline_, &solidPipeline_, &cutoutPipeline_, &grassPipeline_, &terrainPipeline_, &earlyTerrainPipeline_, &shadowTerrainPipeline_, &blendPipeline_, &skyPipeline_, &earlyPipeline_, &earlyCutoutPipeline_, &wirePipeline_, &linePipeline_, &shadowPipeline_, &shadowCutoutPipeline_, &sunPipeline_, &sunCutoutPipeline_, &sunTerrainPipeline_,
                          &cullPipeline_, &pyramidPipeline_, &lightsPipeline_, &fogPipeline_, &overlayPipeline_, &linesPipeline_, &hiddenLinesPipeline_, &moveParticlesPipeline_, &sortParticlesPipeline_, &particlesPipeline_}) {
        vkDestroyPipeline(ctx_.device, *p, nullptr);
        *p = VK_NULL_HANDLE;
    }
}

void Renderer::createPipelines() {
    // Compiling takes seconds when the graphics driver doesn't know the shaders yet: at the first start, and after an update of the driver. It keeps them by
    // itself. So all cores share the work. Those that take longest come first.
    enum Shader { Mesh, MeshLook, Depth, Shadow, ShadowCutout, Motion, MotionLook, Grass, Ui, UiLook, Lines, LinesLook, Particles, ParticlesLook, kShaders };
    const std::span<const uint32_t> code[] = {shaders::meshVert, shaders::meshFrag, shaders::depthFrag, shaders::shadowVert, shaders::shadowFrag, shaders::motionVert, shaders::motionFrag,
                                              shaders::grassVert, shaders::uiVert, shaders::uiFrag, shaders::linesVert, shaders::linesFrag, shaders::particlesVert, shaders::particlesFrag};
    static_assert(std::size(code) == kShaders);
    VkShaderModule modules[kShaders];
    for (size_t i = 0; i < kShaders; ++i) modules[i] = loadShader(code[i]);

    struct Drawing {
        VkPipeline*  pipeline;
        PipelineDesc desc;
        Shader       vert;
        int          frag = -1;  // none: only depth
    };
    const Drawing drawings[] = {
        {&solidPipeline_, {}, Mesh, MeshLook},
        {&cutoutPipeline_, {.cutout = true}, Mesh, MeshLook},
        {&blendPipeline_, {.blend = true}, Mesh, MeshLook},
        {&terrainPipeline_, {.terrain = true}, Mesh, MeshLook},
        {&grassPipeline_, {.grass = true}, Grass, MeshLook},
        {&earlyPipeline_, {.early = true}, Mesh},
        {&earlyCutoutPipeline_, {.early = true}, Mesh, Depth},
        {&earlyTerrainPipeline_, {.terrain = true, .early = true}, Mesh},
        {&motionPipeline_, {.depthBias = true, .motion = true}, Motion, MotionLook},
        {&shadowPipeline_, {.shadowMap = true}, Shadow},
        {&shadowCutoutPipeline_, {.shadowMap = true}, Shadow, ShadowCutout},
        {&shadowTerrainPipeline_, {.shadowMap = true, .terrain = true}, Shadow},
        {&sunPipeline_, {.shadowMap = true, .sun = true}, Shadow},
        {&sunCutoutPipeline_, {.shadowMap = true, .sun = true}, Shadow, ShadowCutout},
        {&sunTerrainPipeline_, {.shadowMap = true, .sun = true, .terrain = true}, Shadow},
        {&particlesPipeline_, {.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP, .blend = true, .particles = true}, Particles, ParticlesLook},
        {&overlayPipeline_, {.blend = true, .overlay = true}, Ui, UiLook},
        {&linesPipeline_, {.blend = true, .lines = true}, Lines, LinesLook},
    };
    const std::pair<VkPipeline*, std::span<const uint32_t>> calculations[] = {
        {&cullPipeline_, shaders::cullComp}, {&pyramidPipeline_, shaders::pyramidComp}, {&lightsPipeline_, shaders::lightsComp}, {&fogPipeline_, shaders::fogComp},
        {&moveParticlesPipeline_, shaders::particlesComp}, {&sortParticlesPipeline_, shaders::particlesortComp},
    };
    const auto draw = [&](const Drawing& d) { *d.pipeline = createPipeline(d.desc, modules[d.vert], d.frag < 0 ? VK_NULL_HANDLE : modules[d.frag]); };
    jobs::parallelFor(std::size(drawings) + std::size(calculations), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            if (i < std::size(drawings)) draw(drawings[i]);
            else *calculations[i - std::size(drawings)].first = createComputePipeline(calculations[i - std::size(drawings)].second);
        }
    });
    // The same shaders as some of the above, so the driver has them by now.
    draw({&linePipeline_, {.topology = VK_PRIMITIVE_TOPOLOGY_LINE_LIST}, Mesh, MeshLook});
    if (ctx_.wireframeSupported) draw({&wirePipeline_, {.polygonMode = VK_POLYGON_MODE_LINE, .depthBias = true}, Mesh, MeshLook});
    draw({&hiddenLinesPipeline_, {.blend = true, .lines = true, .behind = true}, Lines, LinesLook});

    for (VkShaderModule m : modules) vkDestroyShaderModule(ctx_.device, m, nullptr);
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
    VK_CHECK(vkCreateComputePipelines(ctx_.device, ctx_.pipelineCache, 1, &ci, nullptr, &pipeline));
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
    const VkBool32                 choices[] = {desc.cutout, desc.terrain, desc.grass, desc.blend};
    const VkSpecializationMapEntry entries[] = {{0, 0, sizeof(VkBool32)}, {1, sizeof(VkBool32), sizeof(VkBool32)}, {2, 2 * sizeof(VkBool32), sizeof(VkBool32)}, {3, 3 * sizeof(VkBool32), sizeof(VkBool32)}};
    const VkSpecializationInfo     constants{4, entries, sizeof(choices), choices};
    stages[0].pSpecializationInfo = stages[1].pSpecializationInfo = &constants;  // those without them ignore it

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
    vertexInput.vertexAttributeDescriptionCount = static_cast<uint32_t>(desc.motion ? 1 : desc.shadowMap ? std::size(shadowAttributes) : std::size(attributes));
    vertexInput.pVertexAttributeDescriptions    = desc.shadowMap ? shadowAttributes : attributes;
    if (desc.overlay || desc.particles || desc.sky || desc.grass) vertexInput.vertexBindingDescriptionCount = vertexInput.vertexAttributeDescriptionCount = 0;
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
    multisample.rasterizationSamples = desc.shadowMap || desc.overlay || desc.motion ? VK_SAMPLE_COUNT_1_BIT : samples_;

    VkPipelineDepthStencilStateCreateInfo depth{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    depth.depthTestEnable  = desc.overlay ? VK_FALSE : VK_TRUE;
    depth.depthWriteEnable = desc.blend || desc.sky || desc.motion ? VK_FALSE : VK_TRUE;
    depth.depthCompareOp   = desc.behind ? VK_COMPARE_OP_GREATER : VK_COMPARE_OP_LESS_OR_EQUAL;

    VkPipelineColorBlendAttachmentState blendAttachment{};
    blendAttachment.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                                     VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    if (!desc.blend && !desc.overlay && !desc.motion) blendAttachment.colorWriteMask &= ~VK_COLOR_COMPONENT_A_BIT;  // stays 1, see below
    if (desc.blend) {
        blendAttachment.blendEnable         = VK_TRUE;
        blendAttachment.srcColorBlendFactor = desc.particles ? VK_BLEND_FACTOR_ONE : VK_BLEND_FACTOR_SRC_ALPHA;
        blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.colorBlendOp        = VK_BLEND_OP_ADD;
        blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blendAttachment.alphaBlendOp        = VK_BLEND_OP_ADD;
        if (desc.particles && ctx_.dualBlendSupported) {  // the opacity of the scene tells where particles are, for steady.comp
            blendAttachment.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC1_COLOR;
            blendAttachment.srcAlphaBlendFactor = VK_BLEND_FACTOR_ZERO;
            blendAttachment.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC1_ALPHA;
        }
    }
    VkPipelineColorBlendStateCreateInfo blend{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    blend.attachmentCount = desc.shadowMap || desc.early ? 0 : 1;
    blend.pAttachments    = &blendAttachment;

    // What is solid doesn't write its depth again if that is known already.
    const bool                       solid = desc.topology == VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST && desc.polygonMode == VK_POLYGON_MODE_FILL && depth.depthWriteEnable && !desc.early && !desc.shadowMap && !desc.grass && !desc.lines && !desc.overlay;
    VkDynamicState                   dynamicStates[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE, VK_DYNAMIC_STATE_CULL_MODE};
    VkPipelineDynamicStateCreateInfo dynamic{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dynamic.dynamicStateCount = desc.early || solid ? 4 : 2;
    dynamic.pDynamicStates    = dynamicStates;

    VkPipelineRenderingCreateInfo renderingInfo{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    renderingInfo.colorAttachmentCount    = desc.shadowMap || desc.early ? 0 : 1;
    const VkFormat motionFormat           = VK_FORMAT_R16G16_SFLOAT;
    renderingInfo.pColorAttachmentFormats = desc.motion ? &motionFormat : desc.overlay ? &overlayFormat_ : &PostProcess::kColorFormat;
    renderingInfo.depthAttachmentFormat   = desc.overlay ? VK_FORMAT_UNDEFINED : desc.sun ? kSunFormat : desc.shadowMap ? kShadowFormat : PostProcess::kDepthFormat;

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
    VK_CHECK(vkCreateGraphicsPipelines(ctx_.device, ctx_.pipelineCache, 1, &pci, nullptr, &pipeline));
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

        prepareFrame(f, descriptorPool_);
        reserve(f, f.quads, 12, 256 * sizeof(UiQuad), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
    }
}

// What a frame needs in any case, for the window and for cameras of the scene.
void Renderer::prepareFrame(Frame& f, VkDescriptorPool pool) {
    VkDescriptorSetAllocateInfo dsai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    dsai.descriptorPool     = pool;
    dsai.descriptorSetCount = 1;
    dsai.pSetLayouts        = &setLayout_;
    VK_CHECK(vkAllocateDescriptorSets(ctx_.device, &dsai, &f.descriptorSet));

    f.uniforms = ctx_.createBuffer(sizeof(FrameUBO), VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, Memory::Upload);
    const VkDescriptorBufferInfo bufferInfo{f.uniforms.buffer, 0, sizeof(FrameUBO)};
    VkWriteDescriptorSet         write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet          = f.descriptorSet;
    write.descriptorCount = 1;
    write.descriptorType  = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER;
    write.pBufferInfo     = &bufferInfo;
    vkUpdateDescriptorSets(ctx_.device, 1, &write, 0, nullptr);
    reserve(f, f.cells, 6, VkDeviceSize(kGridX) * kGridY * kGridZ * kCellSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Gpu);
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

void Renderer::setHdr(const std::optional<Hdr>& hdr) {
    hdr_               = hdr;
    const bool wanted  = hdr && (ctx_.moreColorSpaces || ctx_.sharesWithDirect3D);
    swapchainChanged_ |= wanted != swapchain_.hdr;
    swapchain_.hdr     = wanted;
}

PostProcess::Screen Renderer::screen() const {
    if (swapchain_.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT) return PostProcess::Screen::Pq;
    return swapchain_.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT ? PostProcess::Screen::Linear : PostProcess::Screen::Normal;
}

VkExtent2D Renderer::sceneExtent() const {
    if (picture_) return picture_->size;
    const float scale = std::clamp(quality_.scale, 0.25f, 1.0f);
    const auto  part  = [&](uint32_t pixels) { return std::max(static_cast<uint32_t>(std::lround(static_cast<float>(pixels) * scale)), 1u); };
    return {part(swapchain_.extent.width), part(swapchain_.extent.height)};
}

// Makes sure that there is what this frame is drawn into, and that its descriptors refer to it. Before anything uses them.
void Renderer::preparePictures(Frame& frame, const Environment& env, Prepared& p) {
    PostProcess::Setup s;
    s.window        = viewExtent();
    s.scene         = sceneExtent();
    s.samples       = picture_ ? samples_ : ctx_.samplesFor(quality_.samples);  // the pipelines are the same
    s.output        = picture_ ? kPictureFormat : swapchain_.format;
    s.occlusion     = env.occlusion > 0.0f ? quality_.occlusion : 0;
    s.fineOcclusion = s.occlusion && quality_.fineOcclusion;
    s.gtao          = s.occlusion && !p.flat;
    // Particles come and go, but the depth for them stays until something else changes.
    s.depth   = s.occlusion || (quality_.softParticles && (!p.particles.empty() || view_->post.setup().depth));
    s.behind  = view_->post.setup().behind || std::ranges::any_of(p.blended, &Direct::clear);
    const bool reflects = env.reflections > 0.0f && quality_.reflections > 0;
    s.behind |= reflects;
    s.steady  = p.steadies;
    s.fsr     = s.steady && quality_.fsr && !p.flat;
    s.depth  |= s.behind || s.steady || p.hits;
    if (p.culled >= (view_->post.setup().depth ? 500u : 1000u)) s.depth = true;  // to leave out what is hidden
    s.bloom   = env.bloom > 0.0f && !(picture_ && picture_->mirror);
    s.overlay = !picture_ && hdr();
    if (view_->post.prepare(s)) ++pictures_, view_->mixed = 0, view_->depthMade = false;
    p.steady.before = view_->mixed;
    view_->mixed    = p.steadies ? view_->mixed + 1 : 0;
    if (view_->behind != view_->post.behind.view) {
        if (view_->behindSlot) frame.garbage.textureSlots.push_back(view_->behindSlot);
        view_->behind     = view_->post.behind.view;
        view_->behindMade = false;
        view_->behindSlot = view_->behind ? gpuScene_.addTexture(view_->post.behind, {.wrapU = SamplerDesc::Clamp, .wrapV = SamplerDesc::Clamp}) : 0;
    }
    auto& known = reinterpret_cast<FrameUBO*>(frame.uniforms.mapped)->behind;
    known.x     = view_->behindSlot, known.y = view_->post.behindLevels;
    known.w     = reflects && view_->behindMade ? static_cast<uint32_t>(quality_.reflections) : 0;
    view_->behindMade = reflects;
    // Light in fog, for the window.
    const uint32_t steps = !picture_ && !p.flat && env.fog > 0.0f && env.fogLight > 0.0f ? static_cast<uint32_t>(std::clamp(quality_.fogSteps, 0, 256)) : 0;
    if (steps != view_->fogSteps) {
        if (view_->fog.image) frame.garbage.images.push_back(view_->fog);
        view_->fog      = {};
        view_->fogSteps = steps;
        ++pictures_;
        if (steps) {
            VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            ii.imageType   = VK_IMAGE_TYPE_3D;
            ii.format      = PostProcess::kColorFormat;
            ii.extent      = {steps * 7 / 2, steps * 63 / 32, steps};
            ii.mipLevels   = 1;
            ii.arrayLayers = 1;
            ii.samples     = VK_SAMPLE_COUNT_1_BIT;
            ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
            ii.usage       = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
            view_->fog     = ctx_.createImage(ii, VK_IMAGE_ASPECT_COLOR_BIT);
        }
    }
    if (steps) reinterpret_cast<FrameUBO*>(frame.uniforms.mapped)->fogShape.w = kFogReach;
    const glm::uvec2 finest(std::bit_floor(std::max(s.scene.width, 2u)) / 2, std::bit_floor(std::max(s.scene.height, 2u)) / 2);
    if (s.depth && finest != view_->pyramidSize) {
        if (view_->pyramid.buffer) frame.garbage.buffers.push_back(view_->pyramid);
        view_->pyramid       = ctx_.createBuffer((VkDeviceSize(finest.x) * finest.y * 2 + 64) * sizeof(float), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Gpu);
        view_->pyramidSize   = finest;
        view_->pyramidLevels = static_cast<uint32_t>(std::bit_width(std::max(finest.x, finest.y)));
        view_->pyramidMade   = false;
    }
    p.hides = s.depth && p.culled >= 200;  // with fewer, looking for them takes longer than drawing them
    if (p.hides) {
        if (frame.pyramid != view_->pyramid.buffer) bind(frame, frame.pyramid = view_->pyramid.buffer, 23);
        reserve(frame, frame.later, 24, p.culled * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Gpu);
    }
    auto& ubo        = *reinterpret_cast<FrameUBO*>(frame.uniforms.mapped);
    ubo.lastViewProj = view_->lastViewProj;
    ubo.lastInverse  = glm::mat4(glm::inverse(glm::dmat4(view_->lastViewProj)));
    ubo.pyramid      = p.hides ? glm::uvec4(view_->pyramidSize, view_->pyramidLevels, view_->pyramidMade ? 1 : 0) : glm::uvec4(0);
    view_->lastViewProj    = ubo.viewProj;
    view_->pyramidMade     = p.hides;
    const VkFormat overlay = s.overlay ? PostProcess::kOverlayFormat : swapchain_.format;
    if (!picture_ && (s.samples != samples_ || overlay != overlayFormat_ || !solidPipeline_)) {
        vkDeviceWaitIdle(ctx_.device);
        destroyPipelines();
        samples_ = s.samples, overlayFormat_ = overlay;
        createPipelines();
    }
    if (sky_.ready() && !skyPipeline_) {
        VkShaderModule vert = loadShader(shaders::skyVert), frag = loadShader(shaders::skyFrag);
        skyPipeline_        = createPipeline({.sky = true}, vert, frag);
        for (VkShaderModule m : {vert, frag}) vkDestroyShaderModule(ctx_.device, m, nullptr);
    }

    if (std::exchange(frame.pictures, pictures_) == pictures_) return;
    const std::pair<uint32_t, VkDescriptorImageInfo> images[] = {{1, {shadowSampler_, view_->sunMap.image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}},
                                                                 {2, {shadowSampler_, view_->lightMaps.image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}},
                                                                 {27, {view_->post.sampler(), view_->sunMap.image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}},
                                                                 {28, {view_->post.sampler(), view_->lightMaps.image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}},
                                                                 {29, {VK_NULL_HANDLE, view_->fog.view, VK_IMAGE_LAYOUT_GENERAL}},
                                                                 {30, {view_->post.sampler(), view_->fog.view, VK_IMAGE_LAYOUT_GENERAL}},
                                                                 {17, {view_->post.sampler(), view_->post.occlusion.view, VK_IMAGE_LAYOUT_GENERAL}},
                                                                 {18, {view_->post.sampler(), view_->post.early.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}},
                                                                 {19, {sky_.sampler(), sky_.reflections(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}},
                                                                 {20, {sky_.sampler(), sky_.picture(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}}};
    for (const auto& [binding, info] : images) {
        if (!info.imageView) continue;
        VkWriteDescriptorSet write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        write.dstSet          = frame.descriptorSet;
        write.dstBinding      = binding;
        write.descriptorCount = 1;
        write.descriptorType  = binding == 29 ? VK_DESCRIPTOR_TYPE_STORAGE_IMAGE : VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        write.pImageInfo      = &info;
        vkUpdateDescriptorSets(ctx_.device, 1, &write, 0, nullptr);
    }
}

void Renderer::recreateSwapchain() {
    VkExtent2D extent = window_.framebufferExtent();
    if (extent.width == 0 || extent.height == 0) return;  // minimized; main loop waits
    swapchain_.recreate(extent);
}

void Renderer::captureNextFrame(VkRect2D area, CaptureCallback done) {
    if (!swapchain_.canCopyFrom) return done({}, "this graphics driver does not support screenshots");
    if (swapchain_.hdr) return done({}, "there are no screenshots in HDR");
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

// Once the GPU has finished what the frame was used for before.
void Renderer::beginFrame(Frame& frame) {
    gpuScene_.free(frame.garbage);
    for (auto& [name, picture] : cameraPictures_) if (picture) gpuScene_.free(picture->frames[frameIndex_].garbage);
    for (auto& picture : mirrors_) if (picture) gpuScene_.free(picture->frames[frameIndex_].garbage);
    readStats(frame);
}

void Renderer::drawFrame(const Scene& scene, const Camera& camera, Particles& particles, const Overlay& overlay, ImDrawData* ui) {
    PROFILE("Picture");
    Frame& frame = frames_[frameIndex_];
    PROFILE_FRAME();
    {
        PROFILE("Waiting for the graphics card");
        VK_CHECK(vkWaitForFences(ctx_.device, 1, &frame.inFlight, VK_TRUE, UINT64_MAX));
    }

    beginFrame(frame);

    if (std::exchange(swapchainChanged_, false)) recreateSwapchain();

    uint32_t imageIndex = 0;
    VkResult acquire = swapchain_.acquire(frame.imageAvailable, imageIndex);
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
    recordCommands(frame, {swapchain_.images[imageIndex], swapchain_.views[imageIndex], static_cast<int>(imageIndex)}, scene, camera, particles, overlay, ui);
    frame.stats.cpuMs = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - start).count();
    const bool capturing = captureBuffer_.buffer != VK_NULL_HANDLE;

    const VkSemaphoreSubmitInfo waitInfo = swapchain_.drawable(frame.imageAvailable, imageIndex), signalInfo = swapchain_.drawn(imageIndex);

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

    const VkResult presentResult = swapchain_.present(imageIndex);

    const bool resized = window_.consumeResized();
    if (presentResult == VK_ERROR_OUT_OF_DATE_KHR || presentResult == VK_SUBOPTIMAL_KHR || resized) {
        recreateSwapchain();
    } else if (presentResult != VK_SUCCESS) {
        vkFail(presentResult, "Failed to present swapchain image");
    }

    frameIndex_ = (frameIndex_ + 1) % kFramesInFlight;
}

void Renderer::drawPicture(const Scene& scene, const Camera& camera, Particles& particles, const Overlay& overlay, const Settings& own, std::vector<DebugLine> ownLines, CaptureCallback done) {
    if (swapchain_.hdr) return done({}, "there are no pictures in HDR");
    if (!swapchain_.extent.width || !swapchain_.extent.height) return done({}, "the window has not been shown yet");
    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = swapchain_.format;  // that the pipelines are for
    ii.extent      = {swapchain_.extent.width, swapchain_.extent.height, 1};
    ii.mipLevels   = 1;
    ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.usage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    GpuImage image = ctx_.createImage(ii, VK_IMAGE_ASPECT_COLOR_BIT);

    std::vector<Capture> others = std::exchange(captures_, {});  // these want the next frame of the window
    captures_.push_back({{}, std::move(done)});
    const bool     steady  = quality_.steady && own.steady && settings.steady;
    const Settings usual   = std::exchange(settings, own);
    settings.steady        = steady;
    std::vector<Capture> last = std::exchange(captures_, {});
    lines.swap(ownLines);
    main_.mixed = 0;  // it is seen from somewhere else
    // Several of them, if the picture is mixed out of what is seen over time.
    for (int left = !steady ? 0 : quality_.samples >= 4 ? 7 : 15;; --left) {
        Frame& frame = frames_[frameIndex_];
        VK_CHECK(vkWaitForFences(ctx_.device, 1, &frame.inFlight, VK_TRUE, UINT64_MAX));
        beginFrame(frame);
        if (!left) captures_ = std::move(last);
        complete_ = left > 0;
        VK_CHECK(vkResetFences(ctx_.device, 1, &frame.inFlight));
        VK_CHECK(vkResetCommandBuffer(frame.cmd, 0));
        recordCommands(frame, {image.image, image.view, -1}, scene, camera, particles, overlay, nullptr);

        VkCommandBufferSubmitInfo cmdInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO};
        cmdInfo.commandBuffer = frame.cmd;
        VkSubmitInfo2 submit{VK_STRUCTURE_TYPE_SUBMIT_INFO_2};
        submit.commandBufferInfoCount = 1;
        submit.pCommandBufferInfos    = &cmdInfo;
        VK_CHECK(vkQueueSubmit2(ctx_.queue, 1, &submit, frame.inFlight));
        if (!left) finishCaptures(frame);  // waits
        frameIndex_ = (frameIndex_ + 1) % kFramesInFlight;
        if (!left) break;
    }
    settings = usual;
    lines.swap(ownLines);
    main_.mixed = 0;
    ctx_.destroy(image);
    captures_.insert(captures_.begin(), std::make_move_iterator(others.begin()), std::make_move_iterator(others.end()));
}

// Works out what the GPU needs to know about this frame, and writes it into the buffers of the frame.
void Renderer::veil(const Scene& scene) {
    veiled_.clear();
    veiledSmoke_.clear();
    if (!settings.veil || !scene.registry().storage<Hidden>()) return;
    for (const entt::entity top : scene.registry().view<const Hidden>()) {
        for (const entt::entity e : scene.subtree(top)) {
            const size_t index = entt::to_entity(e);
            if (index >= veiled_.size()) veiled_.resize(index + 1);
            veiled_[index] = 1;
            if (scene.has<ParticleEmitter>(e)) veiledSmoke_.push_back(scene.id(e));
        }
    }
}

Renderer::Prepared Renderer::prepare(Frame& frame, const Scene& scene, const Camera& camera) {
    PROFILE("Preparing the picture");
    veil(scene);
    Prepared           p;
    const VkExtent2D   ext = sceneExtent();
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
    const std::optional<daysky::State> day = env.dayNight ? std::optional(daysky::at(env, 0.0f)) : std::nullopt;
    const glm::vec3 toSun      = day ? day->toLight : sunLight ? -world_[sun].forward() : glm::vec3(0.0f, 1.0f, 0.0f);
    const bool      sunShadows = sunLight && sunLight->shadows && (!day || day->light.g > 0.001f);

    FrameUBO ubo{};
    ubo.viewProj      = proj * toCamera;
    const bool flat   = camera.orthographic > 0.0f;
    ubo.cameraPos     = glm::vec4(eye, flat ? 0.0f : 1.0f);
    ubo.cameraRight   = glm::vec4(glm::vec3(axes[0]), 0.0f);
    ubo.cameraUp      = glm::vec4(glm::vec3(axes[1]), 0.0f);
    ubo.cameraForward = glm::vec4(-glm::vec3(axes[2]), env.reflections);
    ubo.toSun         = glm::vec4(toSun, sunShadows ? 1.0f : 0.0f);
    ubo.sunColor      = sunLight ? glm::vec4(toLinear(sunLight->color) * sunLight->intensity * (day ? day->light : glm::vec3(1.0f)), std::tan(glm::radians(sunLight->size))) : glm::vec4(0.0f);
    ubo.fog           = glm::vec4(lightOf(env.fogColor, env.toneMapping) * (day ? glm::min(sky_.day().brightness, glm::vec3(1.0f)) : glm::vec3(1.0f)), env.fog);
    ubo.lens          = flat ? glm::vec4(proj[0][0], proj[1][1], -proj[3][0], -proj[3][1]) : glm::vec4(proj[0][0], proj[1][1], proj[2][0], proj[2][1]);
    ubo.depthLens     = {proj[2][2], proj[3][2], 0.0f, 0.0f};
    p.lens            = ubo.lens;
    p.flat            = flat;
    p.depthLens       = glm::vec2(ubo.depthLens);
    const float lastSlice = std::max(camera.farPlane, 1.0f);
    ubo.clusters          = {float(ext.width), float(ext.height), std::min(std::max(camera.nearPlane, 0.5f), lastSlice * 0.5f), lastSlice};
    Frustum view(ubo.viewProj);
    if (glm::dot(glm::vec3(clip_), glm::vec3(clip_)) > 0.0f) view.planes[4] = clip_;  // nothing behind the mirror

    // The shadow maps of the sun: the farther away, the larger the part of the view that shares one.
    const uint32_t ranges = sunShadows ? static_cast<uint32_t>(std::clamp(quality_.sunRanges, 1, Quality::kMaxSunRanges)) : 0;
    if (fitShadowMap(view_->sunMap, static_cast<uint32_t>(quality_.sunShadows), ranges, frame.garbage)) for (ShadowState& s : view_->sunShadows) s.valid = false;
    if (ranges) {
        float first = std::max(camera.nearPlane, 0.5f), last = std::max(std::min(env.shadowDistance * quality_.distance, camera.farPlane), first * 2.0f);
        if (flat) {  // it may be far above everything: around where it looks at the height 0
            const float ground = eye.y * ubo.cameraForward.y < 0.0f ? -eye.y / ubo.cameraForward.y : 0.0f;
            const float half   = 0.5f * last;
            last = std::min(std::max(last, ground + half), std::max(camera.farPlane, first * 2.0f));
            if (ubo.cameraForward.y < -0.3f) first = std::clamp(ground - half, first, last * 0.5f);  // from above: not wasted on the air below the camera
        }
        float       from  = 0.0f;
        for (uint32_t i = 0; i < ranges; ++i) {
            const float part = static_cast<float>(i + 1) / static_cast<float>(ranges);
            const float to   = glm::mix(first + (last - first) * part, first * std::pow(last / first, part), 0.85f);
            ubo.sunViewProj[i] = rangeViewProj(toSun, ubo, from, to, std::max(last, 100.0f), view_->sunMap.size, ubo.sunTexels[static_cast<int>(i)]);
            from               = to;
        }
    }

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
                    if (!view_->layerShadows[static_cast<size_t>(l)].valid || view_->layerShadows[static_cast<size_t>(l)].owner != id) continue;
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
    for (size_t l = 0; l < owner.size(); ++l) if (view_->layerShadows[l].owner != owner[l]) view_->layerShadows[l].valid = false;

    uint32_t layers = 0;
    for (uint32_t l = 0; l < owner.size(); ++l) if (owner[l] != kNobody) layers = l + 1;
    if (fitShadowMap(view_->lightMaps, static_cast<uint32_t>(quality_.lightShadows), layers, frame.garbage)) for (ShadowState& s : view_->layerShadows) s.valid = false;
    const uint32_t layerSize = std::max(view_->lightMaps.size, 1u);

    // A shadow map changes with its matrix and with the objects in its reach.
    struct Reach {
        bool                 sphere;
        glm::vec4            bounds;
        Frustum              frustum;
        uint32_t             excluded;
        std::vector<int>     layers;  // negative: the sun
        glm::vec4            eye;     // where the light is, w = size of a texel at a distance of 1, or everywhere without perspective
    };
    std::vector<Reach> reaches;
    for (uint32_t i = 0; i < ranges; ++i) reaches.push_back({false, {}, Frustum(ubo.sunViewProj[i]), entt::to_integral(sun), {-1 - static_cast<int>(i)}, glm::vec4(0.0f, 0.0f, 0.0f, ubo.sunTexels[static_cast<int>(i)])});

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
        out.params        = glm::vec4(std::cos(half * (1.0f - std::clamp(light.softness, 0.01f, 1.0f))), static_cast<float>(first), 0.0f, light.type == Light::Type::Directional ? std::tan(glm::radians(light.size)) : light.size);
        out.bounds        = job.bounds;
        if (first >= 0) {
            Reach reach{!job.directional, job.bounds, view, entt::to_integral(job.entity), {}, {}};  // a lamp would cover its own bulb
            if (job.directional) {
                ubo.shadowViewProj[first] = directionalViewProj(-forward, camera, layerSize, out.params.z);
                reach.frustum             = Frustum(ubo.shadowViewProj[first]);
                reach.layers              = {first};
            } else {
                // Slightly wider than needed, so that filtering doesn't run over the edge.
                const float     fov  = spot ? std::min(light.angle + 2.0f, 175.0f) : 91.0f;
                const glm::mat4 lens = glm::perspective(glm::radians(fov), 1.0f, std::min(0.05f, range * 0.5f), range);
                static const glm::vec3 kFaces[] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
                out.params.z = 2.0f * std::tan(glm::radians(fov) * 0.5f) / static_cast<float>(layerSize);
                for (int i = 0; i < layersOf(job); ++i) {
                    const glm::vec3 d  = spot ? forward : kFaces[i];
                    const glm::vec3 up = std::abs(d.y) > 0.99f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
                    ubo.shadowViewProj[first + i] = lens * glm::lookAt(position, position + d, up);
                    reach.layers.push_back(first + i);
                }
            }
            reach.eye = glm::vec4(position, out.params.z);
            reaches.push_back(std::move(reach));
        }
        std::memcpy(frame.lights.mapped + n * sizeof(GpuLight), &out, sizeof(out));
    }
    ubo.params = glm::vec4(scene.skyLight(), static_cast<float>(lights.size()), static_cast<float>(ranges), env.exposure);
    ubo.clip = clip_;
    ubo.fogShape = {env.fogBase, env.fogHeight > 0.0f ? 1.0f / env.fogHeight : 0.0f, quality_.fogSteps > 0 && !picture_ && !flat ? env.fogLight : 0.0f, 0.0f};
    ubo.mirrorSlots = glm::uvec4(0);
    if (!picture_) {
        for (size_t i = 0; i < kMaxMirrors; ++i) if (mirrors_[i]) ubo.mirrorPlanes[i] = mirrors_[i]->plane, ubo.mirrorSlots[static_cast<int>(i)] = mirrors_[i]->slot, ubo.behind.z = mirrors_[i]->levels;
    }
    ubo.screen = {quality_.occlusion > 0 ? env.occlusion : 0.0f, 0.0f, static_cast<float>(env.toneMapping), !sky_.ready() ? 0.0f : day ? 2.0f : 1.0f};
    if (day) {
        const float turned = glm::radians(env.skyRotation);
        ubo.skyMap         = {1.0f, 0.0f, 1.0f, static_cast<float>(SkyMap::kLevels - 1)};  // the sun of the model is turned already
        ubo.daySun         = glm::vec4(day->sun, day->clouds);
        ubo.dayDrift       = glm::vec4(daysky::at(env, seconds()).drift, std::cos(turned), std::sin(turned));
        for (size_t i = 0; i < 9; ++i) ubo.skyShape[i] = glm::vec4(sky_.day().around[i], 0.0f);
    } else if (sky_.ready()) {
        const float turned = glm::radians(env.skyRotation);
        ubo.skyMap         = {std::cos(turned), std::sin(turned), env.skyBrightness, static_cast<float>(SkyMap::kLevels - 1)};
        for (int i = 0; i < 9; ++i) ubo.skyShape[i] = glm::vec4(SkyLibrary::get(env.skyId).light[static_cast<size_t>(i)], 0.0f);
    }
    const float windTo = glm::radians(env.windDirection);
    ubo.wind   = {std::sin(windTo), -std::cos(windTo), env.wind, seconds()};

    // ---- Decals in the picture, the first one on top; the largest ones if there are too many ----
    struct DecalJob {
        entt::entity   entity;
        const Decal*   decal;
        const Surface* look;
        float          opacity, importance;
    };
    std::vector<DecalJob> decalJobs;
    for (const auto [e, decal, look] : scene.registry().view<const Decal, const Surface>().each()) {
        if (veiled(e)) continue;
        const WorldTransform& t      = world_[e];
        const float           radius = glm::length(t.scale) * 0.5f, away = std::max(glm::distance(t.position, eye) - radius, 0.0f);
        const float           opacity = decal.opacity * (decal.distance > 0.0f ? std::clamp((1.0f - away / decal.distance) * 5.0f, 0.0f, 1.0f) : 1.0f);
        const float           size    = flat ? radius : radius / std::max(away, 0.1f);
        if (opacity <= 0.0f || size * std::abs(proj[1][1]) * static_cast<float>(ext.height) < 1.0f || !view.contains(t.position, radius)) continue;
        decalJobs.push_back({e, &decal, &look, opacity, size});
    }
    if (decalJobs.size() > kMaxDecals) {
        std::nth_element(decalJobs.begin(), decalJobs.begin() + kMaxDecals, decalJobs.end(), [](const DecalJob& a, const DecalJob& b) { return a.importance > b.importance; });
        decalJobs.resize(kMaxDecals);
    }
    std::sort(decalJobs.begin(), decalJobs.end(), [&](const DecalJob& a, const DecalJob& b) {
        return a.decal->order != b.decal->order ? a.decal->order > b.decal->order : scene.id(a.entity) > scene.id(b.entity);
    });
    if (!decalJobs.empty()) {
        reserve(frame, frame.decals, 25, decalJobs.size() * sizeof(GpuDecal), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
        reserve(frame, frame.decalCells, 26, VkDeviceSize(kGridX) * kGridY * kGridZ * kDecalCellSize, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Gpu);
    }
    for (size_t n = 0; n < decalJobs.size(); ++n) {
        const DecalJob&       job = decalJobs[n];
        const Surface&        s   = *job.look;
        const WorldTransform& t   = world_[job.entity];
        const entt::entity    on  = job.decal->moving ? entt::entity{entt::null} : decals::carrier(scene, job.entity);
        GpuDecal              out{};
        out.rotation    = {t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w};
        out.position    = glm::vec4(t.position, job.opacity);
        out.halfSize    = glm::vec4(glm::max(glm::abs(t.scale) * 0.5f, glm::vec3(1e-4f)), std::cos(glm::radians(job.decal->angle)));
        out.color       = glm::vec4(toLinear(s.color), s.tiling);
        out.params      = {s.roughness, s.metallic, s.normalMap.id >= 0 ? 1.0f : 0.0f, s.occlusionMap.id >= 0 ? 1.0f : 0.0f};
        out.emissive    = s.emissiveMap.id >= 0 ? glm::vec4(glm::vec3(s.emissive), 0.0f) : glm::vec4(0.0f, 0.0f, 0.0f, s.emissive);
        out.maps        = {gpuScene_.textureSlot(s.colorMap.id), gpuScene_.textureSlot(s.metallicRoughnessMap.id), gpuScene_.textureSlot(s.normalMap.id, GpuScene::kFlatNormal), gpuScene_.textureSlot(s.occlusionMap.id)};
        out.emissiveMap = gpuScene_.textureSlot(s.emissiveMap.id);
        out.target      = job.decal->moving ? kDecalAll : on != entt::null ? entt::to_integral(on) : kDecalStill;
        std::memcpy(frame.decals.mapped + n * sizeof(GpuDecal), &out, sizeof(out));
    }
    frame.stats.decals = static_cast<uint32_t>(decalJobs.size());

    // Each picture is shifted by less than a pixel. Only here, so that shadow maps and what is culled stay as they are.
    p.steadies        = steadies();
    ubo.stillViewProj = ubo.viewProj;
    if (p.steadies) {
        const float    scale = float(ext.width) / float(viewExtent().width);
        const uint32_t count = static_cast<uint32_t>(std::clamp(std::ceil(8.0f / (scale * scale)), 8.0f, 64.0f)), n = view_->mixed % count + 1;
        const auto     spread = [&](uint32_t base) {  // evenly between -0.5 and 0.5 (Halton)
            float f = 1.0f, sum = 0.0f;
            for (uint32_t i = n; i; i /= base) f /= static_cast<float>(base), sum += f * static_cast<float>(i % base);
            return sum - 0.5f;
        };
        p.steady.shift = glm::vec2(spread(2), spread(3)) / glm::vec2(ext.width, ext.height);
        const glm::vec2 clip = p.steady.shift * 2.0f;
        ubo.viewProj         = glm::translate(glm::mat4(1.0f), glm::vec3(clip, 0.0f)) * ubo.viewProj;
        ubo.lens.z -= clip.x, ubo.lens.w -= clip.y;
        p.lens                = ubo.lens;
        ubo.lastStillViewProj = view_->mixed ? view_->lastStill : ubo.stillViewProj;
        const float now       = seconds();
        p.steady.seconds      = std::clamp(now - view_->lastSeconds, 0.0001f, 0.1f);
        view_->lastSeconds    = now;
        p.steady.near_        = std::max(camera.nearPlane, 0.01f);
        p.steady.far_         = camera.farPlane;
        p.steady.angle        = 2.0f * std::atan(1.0f / std::abs(proj[1][1]));
        p.steady.back         = glm::mat4(glm::dmat4(ubo.lastStillViewProj) * glm::inverse(glm::dmat4(ubo.stillViewProj)));
        ubo.steady            = {5.588238f * static_cast<float>(view_->mixed % 64), std::log2(scale) - (quality_.fsr ? 1.0f : 0.4f), 0.0f, 0.0f};
        view_->lastStill      = ubo.stillViewProj;
    }
    ubo.counts = glm::uvec4(static_cast<uint32_t>(directionalCount), static_cast<uint32_t>(decalJobs.size()), static_cast<uint32_t>(std::clamp(quality_.softShadows, 0, 64)), 0);
    std::memcpy(frame.uniforms.mapped, &ubo, sizeof(ubo));

    // ---- Objects. First count what there is of each mesh and level of detail, then write the instances ----
    const float          pixels = 0.5f * static_cast<float>(ext.height) * std::abs(proj[1][1]);  // of something of size 1 at a distance of 1
    Looks                looks;
    const InstanceWriter writer(gpuScene_, eye, pixels, std::max(camera.nearPlane, 0.01f), flat, decalJobs.empty() ? nullptr : &scene, picture_ ? nullptr : &mirrorOf_, scene, looks);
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
    const size_t oldPalettes = p.steadies ? lastPalettes_.size() : 0;  // come after those of now
    reserve(frame, frame.palettes, 9, std::max<size_t>(paletteSize + oldPalettes, 1) * sizeof(glm::vec4), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
    if (frame.skins != gpuScene_.skins()) bind(frame, frame.skins = gpuScene_.skins(), 10);
    if (frame.morphs != gpuScene_.morphs()) bind(frame, frame.morphs = gpuScene_.morphs(), 11);
    size_t paletteAt = 0;
    for (const AnimationPose* pose : order) {
        std::memcpy(frame.palettes.mapped + paletteAt * sizeof(glm::vec4), pose->palette.data(), pose->palette.size() * sizeof(glm::vec4));
        paletteAt += pose->palette.size();
    }
    if (oldPalettes) std::memcpy(frame.palettes.mapped + paletteSize * sizeof(glm::vec4), lastPalettes_.data(), oldPalettes * sizeof(glm::vec4));
    auto poseOf = [&](entt::entity e) {
        const size_t index = entt::to_entity(e);
        return index < posed.size() ? posed[index] : std::pair<const AnimationPose*, uint32_t>{nullptr, 0};
    };

    // What casts shadows somewhere, as checksums: what stands still, what moves, and in which detail.
    struct Casters {
        uint64_t still = 0, restless = 0, detail = 0;
        void     operator+=(const Casters& o) { still += o.still, restless += o.restless, detail += o.detail; }
    };
    if (!picture_) ++stirTurn_;
    if (const auto* all = registry.storage<entt::entity>(); all && stirs_.size() < all->size()) stirs_.resize(all->size());
    const auto restless = [&](entt::entity e) { return stirs_[entt::to_entity(e)].until > stirTurn_; };

    const size_t levels = drawables.size() * kMaxLods;
    const size_t grain  = std::max(kEntitiesPerJob, entities / (static_cast<size_t>(jobs::threads()) * 4) + 1);
    struct Chunk {
        std::vector<uint32_t> counts;  // per drawable and level
        std::vector<uint8_t>  open;    // the same: 1 if the inside of one can be seen
        uint32_t              first = 0, count = 0;
        std::vector<Casters> casters;  // per reach
        std::vector<Instance> blended;
        std::vector<Direct>   blendedDraws;
        std::vector<std::pair<entt::entity, WorldTransform>> moved;  // since the last picture, and how it was
    };
    std::vector<Chunk> chunks((entities + grain - 1) / grain);
    // Whether the backs of the triangles of something closed can be seen: the camera may be in it, or what is mirrored is inside out.
    const bool  anyInside = picture_ || flat || glm::dot(glm::vec3(clip_), glm::vec3(clip_)) > 0.0f;
    const float closest   = 2.5f * std::max(camera.nearPlane, 0.01f) * std::max(1.0f, 1.0f / std::abs(proj[0][0]));  // the corners are further away than the middle
    const auto  inside    = [&](const WorldTransform& t, float radius) {
        const glm::vec3 to = t.position - eye;
        return anyInside || t.scale.x * t.scale.y * t.scale.z < 0.0f || glm::dot(to, to) < (radius + closest) * (radius + closest);
    };
    if (const auto* all = registry.storage<entt::entity>(); p.steadies && all && before_.size() < all->size()) before_.resize(all->size());
    jobs::parallelFor(entities, grain, [&](size_t begin, size_t end) {
        Chunk& c = chunks[begin / grain];
        c.counts.assign(levels, 0);
        c.open.assign(levels, 0);
        for (size_t k = begin; k < end; ++k) {
            const entt::entity  e    = meshes->data()[k];
            if (veiled(e)) continue;
            const MeshRenderer& mesh = meshes->get(e);
            const WorldTransform& t  = world_[e];
            const AnimationPose* pose = poseOf(e).first;
            const float         r    = InstanceWriter::radius(t, mesh, pose);
            {
                uint64_t words[5]{}, hash = pose ? pose->hash : 0;
                const float at[10] = {t.position.x, t.position.y, t.position.z, t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w, t.scale.x, t.scale.y, t.scale.z};
                std::memcpy(words, at, sizeof(at));
                for (const uint64_t w : words) hash = mix(hash, w);
                Stir& s = stirs_[entt::to_entity(e)];
                if (s.entity != e) s = {e, hash, pose ? stirTurn_ + kStirs : 0};
                else if (s.hash != hash) s.hash = hash, s.until = stirTurn_ + kStirs;
            }
            if (p.steadies) {
                const size_t index = entt::to_entity(e);
                Before&      b     = before_[index];
                if (b.entity == e && view.contains(t.position, r) &&
                    (b.at.position != t.position || b.at.rotation != t.rotation || b.at.scale != t.scale || (pose && index < posedBefore_.size() && posedBefore_[index].hash != pose->hash))) c.moved.push_back({e, b.at});
                b = {e, t};
            }
            writer.drawables(mesh, surfaceOf(e), [&](uint32_t d) {
                if (writer.blends(mesh, surfaceOf(e), d)) return;
                const uint32_t level = d * kMaxLods + writer.lod(d, t, r);
                ++c.counts[level];
                if (pose || inside(t, r)) c.open[level] = 1;
                ++c.count;
            });
        }
    });
    std::vector<uint32_t> counts(levels, 0);
    std::vector<uint8_t>  open(levels, 0);
    for (Chunk& c : chunks) {
        c.first = p.culled;
        p.culled += c.count;
        for (size_t i = 0; i < levels; ++i) counts[i] += c.counts[i], open[i] |= c.open[i];
    }

    // Trees and the like, each part with its own mesh and level of detail.
    struct Planted {
        uint32_t level;
        Instance instance;
    };
    if (!picture_) gpuPlants_.update(frame.cmd, frame.garbage, scene, world_, eye, quality_.plants, complete_ || !captures_.empty());  // those near the camera of the window
    if (gpuPlants_.tufts() && frame.tufts != gpuPlants_.tufts()) bind(frame, frame.tufts = gpuPlants_.tufts(), 22);
    std::vector<std::pair<const GpuPlants::Group*, const GpuPlants::Cell*>> plantCells;
    std::vector<Instance>                                                   grassSettings;
    const float shadowReach = env.shadowDistance * quality_.distance * 1.3f;
    for (const GpuPlants::Group& g : gpuPlants_.groups()) {
        if (veiled(g.entity)) continue;
        const bool grass = g.plant->kind == TerrainPlant::Kind::Grass;
        for (const GpuPlants::Cell* c : g.cells) {
            const glm::vec3 centre(c->sphere);
            const bool      seen = view.contains(centre, c->sphere.w);
            const float     away = glm::distance(centre, eye) - c->sphere.w;
            if (!grass) {
                bool casts = away < shadowReach;
                for (const Reach& r : reaches) casts = casts || (r.sphere && glm::distance(centre, glm::vec3(r.bounds)) < r.bounds.w + c->sphere.w);
                if (seen || casts) plantCells.push_back({&g, c});
                continue;
            }
            const float part = glm::mix(1.0f, 0.3f, std::clamp(away / g.distance, 0.0f, 1.0f));
            if (!seen || away > g.distance) continue;
            p.grass.push_back({static_cast<uint32_t>(grassSettings.size()), c->slot * GpuPlants::kTufts, c->tufts, std::min(c->tufts, static_cast<uint32_t>(std::ceil(static_cast<float>(c->tufts) * part))), away < 14.0f ? 5u : 3u});
        }
        if (!grass) continue;
        Instance i{};
        i.rotation = {0.0f, 0.0f, 0.0f, 1.0f};
        i.scale    = glm::vec3(1.0f, g.plant->height * g.at->scale.y, 1.0f);
        i.color    = glm::vec4(toLinear(g.plant->color), 1.0f);
        i.emissive = glm::vec4(toLinear(g.plant->tipColor), 0.0f);
        i.params   = {float(kLit), g.plant->wind, 0.0f, g.distance};
        i.pose     = kNoPose;
        grassSettings.push_back(i);
    }
    std::vector<std::vector<Planted>> planted(plantCells.size());
    jobs::parallelFor(plantCells.size(), 2, [&](size_t begin, size_t end) {
        for (size_t k = begin; k < end; ++k) {
            const auto&         [group, cell] = plantCells[k];
            const TerrainPlant& plant = *group->plant;
            const bool          model = plant.kind == TerrainPlant::Kind::Model;
            const float         own   = model ? MeshLibrary::get(plant.modelId).halfExtents.y * 2.0f : 1.0f, metres = plants::metresHigh(plant);
            MeshRenderer        mesh;
            mesh.modelId = plant.modelId;
            Surface surface = defaultSurface(&mesh);
            surface.color   = plant.color;
            for (const plants::Place& at : cell->places) {
                WorldTransform t;
                const float    high = metres * at.size;
                t.position          = group->at->position + group->at->rotation * (group->at->scale * at.at);
                const float away    = glm::distance(t.position, eye);
                if (away > group->distance) continue;
                const float shown = std::clamp((1.0f - away / group->distance) * 12.0f, 0.05f, 1.0f);  // grows as one comes nearer, instead of popping up
                t.rotation        = group->at->rotation * glm::angleAxis(at.yaw, glm::vec3(0, 1, 0));
                t.scale           = glm::vec3(high / std::max(own, 1e-3f) * shown) * std::abs(group->at->scale.y);
                t.position += group->at->rotation * glm::vec3(0.0f, own * t.scale.y * (plant.kind == TerrainPlant::Kind::Rock ? 0.25f : 0.5f), 0.0f);
                const uint32_t sways = plant.wind > 0.0f ? glm::packHalf2x16(glm::vec2(plant.wind * 0.0035f * high, 1.0f / std::max(own, 1e-3f))) : 0;
                if (model) {
                    writer.write(group->entity, t, mesh, &surface, nullptr, 0, [&](Instance& i, uint32_t d) {
                        if (drawables[d].alphaMode == AlphaMode::Blend) return;
                        i.skinOffset = sways;
                        planted[k].push_back({d * kMaxLods + writer.lod(d, t, i.radius), i});
                    });
                    continue;
                }
                Instance i{};
                i.rotation    = {t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w};
                i.position    = t.position;
                i.scale       = t.scale;
                i.entity      = entt::to_integral(group->entity);
                i.radius      = 0.8f * t.scale.y;
                i.pose        = kNoPose;
                i.skinOffset  = sways;
                i.extra.x     = 1.0f;
                i.maps.z      = GpuScene::kFlatNormal;
                const auto part = [&](plants::Part which, const glm::vec3& color, float roughness) {
                    const uint32_t d = gpuScene_.plant(which);
                    i.color          = glm::vec4(color, 1.0f);
                    i.params         = {float(kLit), roughness, 0.0f, 0.0f};
                    planted[k].push_back({d * kMaxLods + writer.lod(d, t, i.radius), i});
                };
                const glm::vec3 color = toLinear(plant.color) * (0.8f + 0.4f * at.tint), bark = toLinear({0.36f, 0.27f, 0.20f}) * (0.8f + 0.4f * at.tint);
                switch (plant.kind) {
                    case TerrainPlant::Kind::Tree: part(plants::Part::TreeCrown, color, 0.85f), part(plants::Part::TreeTrunk, bark, 0.95f); break;
                    case TerrainPlant::Kind::Conifer: part(plants::Part::ConiferCrown, color, 0.85f), part(plants::Part::ConiferTrunk, bark, 0.95f); break;
                    case TerrainPlant::Kind::Bush: part(plants::Part::Bush, color, 0.85f); break;
                    default: part(plants::Part::Rock, color, 0.9f); break;
                }
            }
        }
    });
    const uint32_t firstPlant = p.culled;
    for (const auto& list : planted) {
        for (const Planted& x : list) {
            ++counts[x.level];
            const glm::vec3 to = x.instance.position - eye;
            const float     r  = x.instance.radius + closest;
            if (anyInside || glm::dot(to, to) < r * r) open[x.level] = 1;
        }
        p.culled += static_cast<uint32_t>(list.size());
    }

    // Of terrains, what is near in small patches, and what is far away in large ones.
    std::vector<GpuTerrain>         terrains;
    std::vector<GpuTerrains::Patch> patches;
    gpuTerrains_.choose(scene, world_, eye, 1.0f, terrains, patches);
    if (!veiled_.empty()) std::erase_if(patches, [&](const GpuTerrains::Patch& x) { return veiled(x.entity); });
    reserve(frame, frame.terrains, 21, std::max<size_t>(terrains.size(), 1) * sizeof(GpuTerrain), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
    if (!terrains.empty()) std::memcpy(frame.terrains.mapped, terrains.data(), terrains.size() * sizeof(GpuTerrain));
    const uint32_t firstPatch = p.culled;
    p.culled += static_cast<uint32_t>(patches.size());

    // One command for each that is in use: opaque ones first, of these what is closed, then those with cut-outs.
    std::vector<VkDrawIndexedIndirectCommand> commands;
    std::vector<uint32_t>                     commandOf(levels, 0);
    uint32_t                                  instanceOffset = 0;
    for (const auto& [mode, closed] : {std::pair{AlphaMode::Opaque, true}, {AlphaMode::Opaque, false}, {AlphaMode::Mask, false}}) {
        for (size_t i = 0; i < levels; ++i) {
            const GpuScene::Drawable& d = drawables[i / kMaxLods];
            if (!counts[i] || d.alphaMode != mode || (mode == AlphaMode::Opaque && closed != (d.closed && !open[i]))) continue;
            const GpuScene::Drawable::Level& l = d.levels[i % kMaxLods];
            commandOf[i] = static_cast<uint32_t>(commands.size());
            commands.push_back({l.indexCount, 0, l.firstIndex, d.vertexOffset, instanceOffset});
            instanceOffset += counts[i];
        }
        if (closed) p.closedCommands = static_cast<uint32_t>(commands.size());
        if (mode == AlphaMode::Opaque) p.opaqueCommands = static_cast<uint32_t>(commands.size());
    }
    p.cutoutCommands = static_cast<uint32_t>(commands.size()) - p.opaqueCommands;
    if (!patches.empty()) {
        const GpuScene::Drawable& d = drawables[gpuScene_.patch()];
        commands.push_back({d.levels[0].indexCount, 0, d.levels[0].firstIndex, d.vertexOffset, instanceOffset});
    }
    p.commandCount = static_cast<uint32_t>(commands.size());

    // The size with everything that is drawn directly is only known afterwards; blended objects are collected until then.
    const uint32_t maxOutline = 4096;
    size_t         blendedMax = 0;
    for (const auto& d : drawables) blendedMax += d.alphaMode == AlphaMode::Blend;
    for (const auto [e, s] : scene.registry().view<const Surface>().each()) blendedMax += s.clear();
    if (blendedMax) {
        std::vector<size_t> perChunk(chunks.size(), 0);
        jobs::parallelFor(entities, grain, [&](size_t begin, size_t end) {
            for (size_t k = begin; k < end; ++k) {
                const entt::entity e = meshes->data()[k];
                writer.drawables(meshes->get(e), surfaceOf(e), [&](uint32_t d) { perChunk[begin / grain] += writer.blends(meshes->get(e), surfaceOf(e), d); });
            }
        });
        blendedMax = 0;
        for (const size_t n : perChunk) blendedMax += n;
    }
    const size_t maxMoving = 4096;
    size_t       moving    = 0;
    for (const Chunk& c : chunks) for (const auto& [e, was] : c.moved) writer.drawables(meshes->get(e), surfaceOf(e), [&](uint32_t) { ++moving; });
    moving = std::min(moving, maxMoving);
    reserve(frame, frame.instances, 3, (p.culled + blendedMax + maxOutline + 3 + 2 * moving + grassSettings.size()) * sizeof(Instance), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
    auto store = [&](uint32_t index, const Instance& i) { std::memcpy(frame.instances.mapped + size_t(index) * sizeof(Instance), &i, sizeof(i)); };

    const uint32_t hidden = settings.gameView ? entt::to_integral(settings.hidden) : kNobody;
    jobs::parallelFor(entities, grain, [&](size_t begin, size_t end) {
        Chunk&   c  = chunks[begin / grain];
        uint32_t at = c.first;
        c.casters.assign(reaches.size(), {});
        for (size_t k = begin; k < end; ++k) {
            const entt::entity  e    = meshes->data()[k];
            if (veiled(e)) continue;
            const MeshRenderer& mesh = meshes->get(e);
            const WorldTransform& t  = world_[e];
            const auto [pose, palette] = poseOf(e);
            const bool  stirs = restless(e);
            writer.write(e, t, mesh, surfaceOf(e), pose, palette, [&](Instance& i, uint32_t d) {
                const uint32_t lod = writer.lod(d, t, i.radius);
                if (writer.blends(mesh, surfaceOf(e), d)) {
                    if (i.entity == hidden || !view.contains(i.position, i.radius)) return;
                    c.blendedDraws.push_back({d, lod, static_cast<uint32_t>(c.blended.size()), glm::distance(t.position, eye), i.extra.w == kClear});
                    c.blended.push_back(i);
                    return;
                }
                const uint32_t level = d * kMaxLods + lod;
                i.command            = commandOf[level];
                if (stirs) i.emissiveMap |= kRestless;
                store(at++, i);
                if (reaches.empty() || !mesh.shadows) return;
                uint64_t checksum = shadowChecksum(i, d);
                if (pose) checksum = mix(checksum, pose->hash);
                const Casters casts = stirs ? Casters{0, checksum, 0} : Casters{checksum, 0, mix(checksum, lod)};
                for (size_t r = 0; r < reaches.size(); ++r) {
                    const Reach& reach = reaches[r];
                    if (reach.excluded == i.entity) continue;
                    const glm::vec3 to     = i.position - glm::vec3(reach.bounds);
                    const float     limit  = i.radius + reach.bounds.w;
                    if (reach.sphere ? glm::dot(to, to) <= limit * limit : reach.frustum.contains(i.position, i.radius)) c.casters[r] += casts;
                }
            });
        }
    });

    std::vector<Casters> others(reaches.size());
    {
        std::vector<uint32_t> firsts(planted.size());
        uint32_t              at = firstPlant;
        for (size_t k = 0; k < planted.size(); ++k) firsts[k] = at, at += static_cast<uint32_t>(planted[k].size());
        std::vector<std::vector<Casters>> sums(planted.size());
        jobs::parallelFor(planted.size(), 2, [&](size_t begin, size_t end) {
            for (size_t k = begin; k < end; ++k) {
                sums[k].assign(reaches.size(), {});
                for (size_t n = 0; n < planted[k].size(); ++n) {
                    Planted& x         = planted[k][n];
                    x.instance.command = commandOf[x.level];
                    store(firsts[k] + static_cast<uint32_t>(n), x.instance);
                    if (reaches.empty()) continue;
                    const uint64_t checksum = shadowChecksum(x.instance, x.level / kMaxLods);
                    const Casters  casts{0, 0, mix(checksum, x.level)};  // see GpuPlants::changes()
                    for (size_t r = 0; r < reaches.size(); ++r) {
                        const glm::vec3 to    = x.instance.position - glm::vec3(reaches[r].bounds);
                        const float     limit = x.instance.radius + reaches[r].bounds.w;
                        if (reaches[r].sphere ? glm::dot(to, to) <= limit * limit : reaches[r].frustum.contains(x.instance.position, x.instance.radius)) sums[k][r] += casts;
                    }
                }
            }
        });
        for (const auto& s : sums) for (size_t r = 0; r < s.size(); ++r) others[r] += s[r];
    }
    uint64_t grounds = mix(gpuPlants_.changes(), 7);  // which patches there are depends on the camera, and is a matter of detail
    for (uint32_t k = 0; k < patches.size(); ++k) {
        const GpuTerrains::Patch& patch = patches[k];
        if (!k || patches[k - 1].entity != patch.entity) {
            const WorldTransform& t = world_[patch.entity];
            uint64_t              words[5]{};
            const float           at[10] = {t.position.x, t.position.y, t.position.z, t.rotation.x, t.rotation.y, t.rotation.z, t.rotation.w, t.scale.x, t.scale.y, t.scale.z};
            std::memcpy(words, at, sizeof(at));
            uint64_t h = mix(patch.form, entt::to_integral(patch.entity));
            for (const uint64_t w : words) h = mix(h, w);
            grounds += h;
        }
        Instance                  i{};
        i.rotation = {0.0f, 0.0f, 0.0f, 1.0f};
        i.position = glm::vec3(patch.sphere);
        i.radius   = patch.sphere.w;
        i.scale    = glm::vec3(1.0f);
        i.command  = p.commandCount - 1;
        i.entity   = entt::to_integral(patch.entity);
        i.color    = patch.part;
        i.params.x = float(kTerrain);
        i.maps.x   = patch.terrain;
        i.pose     = kNoPose;
        store(firstPatch + k, i);
        const uint64_t checksum = mix(shadowChecksum(i, patch.terrain), patch.form ^ (uint64_t(patch.part.x) << 40 | uint64_t(patch.part.y) << 20 | uint64_t(patch.part.z)));
        for (size_t r = 0; r < reaches.size(); ++r) {
            const glm::vec3 to    = i.position - glm::vec3(reaches[r].bounds);
            const float     limit = i.radius + reaches[r].bounds.w;
            if (reaches[r].sphere ? glm::dot(to, to) <= limit * limit : reaches[r].frustum.contains(i.position, i.radius)) others[r].detail += checksum;
        }
    }

    // ---- Which shadow maps are out of date ----
    // Each of them can be kept without what moves. Then something that moves costs a copy and itself, instead of everything around it.
    bool moves[2] = {false, false};  // in light of the sun, of others
    for (size_t r = 0; r < reaches.size(); ++r) {
        others[r].still += mix(gpuScene_.version(), 1) + grounds;
        for (const Chunk& c : chunks) others[r] += c.casters[r];
        moves[reaches[r].layers.front() < 0 ? 0 : 1] |= others[r].restless != 0;
    }
    if (fitShadowMap(view_->sunStill, static_cast<uint32_t>(quality_.sunShadows), moves[0] ? ranges : 0, frame.garbage, true)) for (ShadowState& s : view_->sunStillShadows) s.valid = false;
    if (fitShadowMap(view_->lightStill, static_cast<uint32_t>(quality_.lightShadows), moves[1] ? layers : 0, frame.garbage, true)) for (ShadowState& s : view_->layerStillShadows) s.valid = false;
    const auto stateOf = [&](int layer, bool still) -> ShadowState& {
        if (layer < 0) return (still ? view_->sunStillShadows : view_->sunShadows)[static_cast<size_t>(-1 - layer)];
        return (still ? view_->layerStillShadows : view_->layerShadows)[static_cast<size_t>(layer)];
    };
    // Another level of detail looks nearly the same: the map that has waited longest for it is drawn, now and then.
    const uint32_t turn    = ++view_->shadowTurn;
    int            refresh = INT_MIN;
    if (turn % kDetailTurn == 0) {
        for (size_t r = 0; r < reaches.size(); ++r) for (const int layer : reaches[r].layers) {
            const ShadowState& s = stateOf(layer, false);
            if (s.valid && s.detail != others[r].detail && (refresh == INT_MIN || turn - s.drawn > turn - stateOf(refresh, false).drawn)) refresh = layer;
        }
    }
    for (size_t r = 0; r < reaches.size(); ++r) {
        const Reach&   reach = reaches[r];
        const Casters& now   = others[r];
        for (const int layer : reach.layers) {
            const glm::mat4& matrix = layer < 0 ? ubo.sunViewProj[-1 - layer] : ubo.shadowViewProj[layer];
            ShadowState&     state = stateOf(layer, false), &kept = stateOf(layer, true);
            const auto       shows = [&](const ShadowState& s) { return s.valid && s.owner == reach.excluded && s.casters == now.still && s.viewProj == matrix; };
            if (shows(state) && state.restless == now.restless && layer != refresh) continue;
            ShadowView todo{layer, matrix, reach.excluded, reach.eye, !reach.sphere};
            todo.eye.w *= 0.7f;  // smaller than a texel across: nothing to see
            const bool again = !shows(kept) || (layer == refresh && kept.detail != now.detail);
            if (!now.restless && again) {
                p.shadows.push_back(todo);
                state = {matrix, now.still, 0, now.detail, reach.excluded, turn, true};
                continue;
            }
            if (again) {
                todo.part = ShadowView::Still;
                p.shadows.push_back(todo);
                kept = {matrix, now.still, 0, now.detail, reach.excluded, turn, true};
            }
            p.shadowCopies.push_back(layer);
            if (now.restless) {
                todo.part = ShadowView::Restless;
                p.shadows.push_back(todo);
            }
            state          = kept;
            state.restless = now.restless;
        }
    }

    // ---- What is drawn one by one: transparent objects from back to front, the grid and the outline ----
    uint32_t                     next = p.culled;
    std::vector<const Instance*> blended;
    for (const Chunk& c : chunks) {
        for (Direct d : c.blendedDraws) {
            blended.push_back(&c.blended[d.instance]);
            d.instance = static_cast<uint32_t>(blended.size()) - 1;
            p.blended.push_back(d);
        }
    }
    std::stable_sort(p.blended.begin(), p.blended.end(), [](const Direct& a, const Direct& b) { return a.distance > b.distance; });
    // In this order in memory, too, so that drawDirect() can draw neighbours with the same shape together.
    jobs::parallelFor(p.blended.size(), 1024, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            store(next + static_cast<uint32_t>(i), *blended[p.blended[i].instance]);
            p.blended[i].instance = next + static_cast<uint32_t>(i);
        }
    });
    next += static_cast<uint32_t>(p.blended.size());

    const uint32_t firstSettings = next;
    for (const Instance& i : grassSettings) store(next++, i);
    for (Tufts& t : p.grass) t.settings += firstSettings;

    if (settings.showGrid && !settings.gameView && scene.registry().view<const Terrain>().empty()) {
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
    // The outline is around the selected entities and everything beneath them.
    if (scene.selected != entt::null && wirePipeline_ && settings.showSelectionOutline && !settings.gameView) {
        const std::vector<entt::entity> tops = scene.selectedTops();
        for (const entt::entity top : tops) for (const entt::entity e : scene.subtree(top)) {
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

    // ---- What has moved, as it is and as it was, so that the picture can be mixed with the last one ----
    if (p.steadies) {
        for (const Chunk& c : chunks) {
            for (const auto& [e, was] : c.moved) {
                if (p.moving.size() >= moving) break;
                if (entt::to_integral(e) == hidden) continue;
                const WorldTransform& t    = world_[e];
                const size_t          index = entt::to_entity(e);
                const auto [pose, palette]  = poseOf(e);
                uint32_t oldPalette         = palette;
                if (pose && index < posedBefore_.size() && posedBefore_[index].entity == e && posedBefore_[index].size == pose->palette.size()) oldPalette = static_cast<uint32_t>(paletteSize) + posedBefore_[index].first;
                writer.write(e, t, meshes->get(e), surfaceOf(e), pose, palette, [&](Instance i, uint32_t d) {
                    if (p.moving.size() >= moving) return;
                    p.moving.push_back({d, writer.lod(d, t, i.radius), next, 0.0f});
                    store(next++, i);
                    i.position = was.position;
                    i.rotation = {was.rotation.x, was.rotation.y, was.rotation.z, was.rotation.w};
                    i.scale    = was.scale;
                    i.pose     = pose ? oldPalette : kNoPose;
                    store(next++, i);
                });
            }
        }
        posedBefore_.assign(posed.size(), {});
        lastPalettes_.resize(paletteSize);
        if (poses) {
            for (const auto [e, pose] : poses->each()) {
                const size_t index = entt::to_entity(e);
                if (index >= posed.size() || posed[index].first != &pose) continue;
                posedBefore_[index] = {e, posed[index].second, static_cast<uint32_t>(pose.palette.size()), pose.hash};
                std::copy(pose.palette.begin(), pose.palette.end(), lastPalettes_.begin() + posed[index].second);
            }
        }
    }

    // ---- For the culling: the views, and the commands of each, still without instances ----
    const uint32_t viewCount = 2 + static_cast<uint32_t>(p.shadows.size());  // the last one is for what the camera sees after all
    const size_t   total     = std::max<size_t>(size_t(viewCount) * p.commandCount, 1);
    const size_t   size      = total * sizeof(VkDrawIndexedIndirectCommand);
    reserve(frame, frame.views, 8, viewCount * sizeof(CullView), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
    reserve(frame, frame.commandTemplate, 0, size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Memory::Staging);
    reserve(frame, frame.commands, 7, size,
            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Memory::Gpu);
    reserve(frame, frame.visible, 4, std::max<size_t>(size_t(viewCount) * p.culled, 1) * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Gpu);
    reserve(frame, frame.drawn, 0, 2 * std::max<size_t>(p.commandCount, 1) * sizeof(VkDrawIndexedIndirectCommand), VK_BUFFER_USAGE_TRANSFER_DST_BIT, Memory::Readback);
    for (uint32_t v = 0; v < viewCount; ++v) {
        CullView      out{};
        const bool    s = v && v + 1 < viewCount;
        const Frustum f = s ? Frustum(p.shadows[v - 1].viewProj) : view;
        std::copy(f.planes.begin(), f.planes.end(), out.planes);
        out.eye      = s ? p.shadows[v - 1].eye : glm::vec4(eye, 0.25f / pixels);  // smaller than half a pixel across: not visible
        out.flat     = s ? p.shadows[v - 1].flat : flat;
        out.part     = s ? p.shadows[v - 1].part : ShadowView::All;
        out.excluded = s ? p.shadows[v - 1].excluded : hidden;
        std::memcpy(frame.views.mapped + v * sizeof(CullView), &out, sizeof(out));
        for (uint32_t c = 0; c < p.commandCount; ++c) {
            VkDrawIndexedIndirectCommand command = commands[c];
            command.firstInstance += v * p.culled;
            std::memcpy(frame.commandTemplate.mapped + (size_t(v) * p.commandCount + c) * sizeof(command), &command, sizeof(command));
        }
    }

    if (const auto& all = looks.all(); !all.empty()) {
        reserve(frame, frame.looks, 32, all.size() * sizeof(Look), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Upload);
        std::memcpy(frame.looks.mapped, all.data(), all.size() * sizeof(Look));
    }

    frame.stats.objects     = p.culled + static_cast<uint32_t>(blendedMax);
    frame.stats.lights      = static_cast<uint32_t>(lights.size()) + (sunLight ? 1 : 0);
    frame.stats.shadowMaps  = static_cast<uint32_t>(std::ranges::count_if(p.shadows, [](const ShadowView& s) { return s.part != ShadowView::Restless; }));
    frame.stats.drawn       = static_cast<uint32_t>(p.blended.size());
    frame.stats.drawCalls   = static_cast<uint32_t>(p.grid.size() + p.outline.size());
    for (size_t i = 0; i < p.blended.size(); ++i) frame.stats.drawCalls += !i || p.blended[i].drawable != p.blended[i - 1].drawable || p.blended[i].lod != p.blended[i - 1].lod;
    frame.stats.triangles   = 0;
    frame.stats.drawCalls += static_cast<uint32_t>(p.grass.size());
    for (const Tufts& t : p.grass) frame.stats.triangles += uint64_t(t.count) * 5 * (t.corners == 5 ? 3 : 1);
    for (const Direct& d : p.blended) frame.stats.triangles += drawables[d.drawable].levels[d.lod].indexCount / 3;
    return p;
}

void Renderer::readStats(Frame& frame) {
    if (frame.drawn.mapped) {
        std::vector<VkDrawIndexedIndirectCommand> commands(size_t(frame.commandCount) * 2);
        if (!commands.empty()) std::memcpy(commands.data(), frame.drawn.mapped, commands.size() * sizeof(commands[0]));
        for (const auto& c : commands) {
            frame.stats.drawn += c.instanceCount;
            frame.stats.triangles += uint64_t(c.instanceCount) * (c.indexCount / 3);
            frame.stats.drawCalls += c.instanceCount > 0;
        }
        uint64_t t[kTimestamps]{};
        if (frame.timestamps && vkGetQueryPoolResults(ctx_.device, frame.timestamps, 0, kTimestamps, sizeof(t), t, sizeof(t[0]), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS) {
            auto ms = [&](int from, int to) { return static_cast<float>(static_cast<double>(t[to] - t[from]) * timestampPeriod_ * 1e-6); };
            frame.stats.gpuPicturesMs = ms(0, 6);
            frame.stats.gpuCullMs   = ms(6, 1);
            frame.stats.gpuShadowMs = ms(1, 2);
            frame.stats.gpuSceneMs   = ms(3, 4);
            frame.stats.gpuEffectsMs = ms(2, 3) + ms(4, 5);
            frame.stats.gpuMs       = ms(0, 5);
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

void Renderer::drawIndirect(VkCommandBuffer cmd, const Frame& frame, const Prepared& p, uint32_t view, int shadowLayer, VkPipeline opaque, VkPipeline cutout, VkPipeline terrain, bool seen) {
    const PushData push{shadowLayer, 0, 0, 0, 0};
    vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
    constexpr uint32_t kStride = sizeof(VkDrawIndexedIndirectCommand);
    const VkDeviceSize first   = VkDeviceSize(view) * p.commandCount * kStride;
    if (p.opaqueCommands) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, opaque);
        const uint32_t closed = seen ? p.closedCommands : 0;
        if (closed) {
            vkCmdSetCullMode(cmd, VK_CULL_MODE_BACK_BIT);
            vkCmdDrawIndexedIndirect(cmd, frame.commands.buffer, first, closed, kStride);
        }
        if (seen) vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);
        if (p.opaqueCommands > closed) vkCmdDrawIndexedIndirect(cmd, frame.commands.buffer, first + VkDeviceSize(closed) * kStride, p.opaqueCommands - closed, kStride);
    } else if (seen) vkCmdSetCullMode(cmd, VK_CULL_MODE_NONE);
    if (p.cutoutCommands) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, cutout);
        vkCmdDrawIndexedIndirect(cmd, frame.commands.buffer, first + VkDeviceSize(p.opaqueCommands) * kStride, p.cutoutCommands, kStride);
    }
    const uint32_t others = p.opaqueCommands + p.cutoutCommands;
    if (p.commandCount > others) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, terrain);
        vkCmdDrawIndexedIndirect(cmd, frame.commands.buffer, first + VkDeviceSize(others) * kStride, p.commandCount - others, kStride);
    }
}

void Renderer::drawDirect(VkCommandBuffer cmd, VkPipeline pipeline, const std::vector<Direct>& draws) {
    if (draws.empty()) return;
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const PushData push{0, 1, 0, 0, 0};
    vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
    for (size_t i = 0; i < draws.size();) {
        const Direct& d     = draws[i];
        uint32_t      count = 1;  // instances of one call are blended in their order, too
        while (++i < draws.size() && draws[i].drawable == d.drawable && draws[i].lod == d.lod && draws[i].instance == d.instance + count) ++count;
        const GpuScene::Drawable& drawable = gpuScene_.drawables()[d.drawable];
        const auto&               level    = drawable.levels[d.lod];
        vkCmdDrawIndexed(cmd, level.indexCount, count, level.firstIndex, drawable.vertexOffset, d.instance);
    }
}

// Draws the shadow maps that are out of date. They are shared by all frames in flight and are always left readable; what is kept of them is always left to be copied.
void Renderer::recordShadows(VkCommandBuffer cmd, const Frame& frame, const Prepared& p) {
    constexpr VkImageLayout kDraw = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, kRead = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, kFrom = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, kTo = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    struct Use { VkPipelineStageFlags2 stages; VkAccessFlags2 access; };
    const auto useOf = [](VkImageLayout l) -> Use {
        switch (l) {
            case VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL:
                return {VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT};
            case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return {VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT};
            case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return {VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT};
            case VK_IMAGE_LAYOUT_UNDEFINED: return {VK_PIPELINE_STAGE_2_NONE, VK_ACCESS_2_NONE};
            default: return {VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT};
        }
    };
    std::vector<VkImageMemoryBarrier2> barriers;
    auto add = [&](const ShadowMap& m, uint32_t layer, uint32_t count, VkImageLayout from, VkImageLayout to) {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask     = useOf(from).stages;
        b.srcAccessMask    = useOf(from).access;
        b.dstStageMask     = useOf(to).stages;
        b.dstAccessMask    = useOf(to).access;
        b.oldLayout        = from;
        b.newLayout        = to;
        b.image            = m.image.image;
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
    for (ShadowMap* m : {&view_->sunMap, &view_->lightMaps, &view_->sunStill, &view_->lightStill}) {
        if (m->layers.empty() || std::exchange(m->ready, true)) continue;
        add(*m, 0, static_cast<uint32_t>(m->layers.size()), VK_IMAGE_LAYOUT_UNDEFINED, m == &view_->sunStill || m == &view_->lightStill ? kFrom : kRead);
    }
    submit();
    const auto mapOf   = [&](int layer, bool still) -> const ShadowMap& { return layer < 0 ? (still ? view_->sunStill : view_->sunMap) : still ? view_->lightStill : view_->lightMaps; };
    const auto layerOf = [](int layer) { return static_cast<uint32_t>(layer < 0 ? -1 - layer : layer); };
    const auto draw    = [&](bool still) {
        const auto mine = [&](const ShadowView& s) { return (s.part == ShadowView::Still) == still; };
        const auto rest = [&](const ShadowView& s) { return still ? kFrom : s.part == ShadowView::Restless ? kTo : kRead; };
        for (const ShadowView& s : p.shadows) if (mine(s)) add(mapOf(s.layer, still), layerOf(s.layer), 1, rest(s), kDraw);
        submit();
        for (size_t i = 0; i < p.shadows.size(); ++i) {
            const ShadowView& s = p.shadows[i];
            if (!mine(s)) continue;
            const ShadowMap& map = mapOf(s.layer, still);
            VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
            depth.imageView               = map.layers[layerOf(s.layer)];
            depth.imageLayout             = kDraw;
            depth.loadOp                  = s.part == ShadowView::Restless ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
            depth.storeOp                 = VK_ATTACHMENT_STORE_OP_STORE;
            depth.clearValue.depthStencil = {1.0f, 0};
            const VkRect2D  area{{0, 0}, {map.size, map.size}};
            VkRenderingInfo pass{VK_STRUCTURE_TYPE_RENDERING_INFO};
            pass.renderArea       = area;
            pass.layerCount       = 1;
            pass.pDepthAttachment = &depth;
            vkCmdBeginRendering(cmd, &pass);
            const VkViewport vp{0.0f, 0.0f, float(map.size), float(map.size), 0.0f, 1.0f};
            vkCmdSetViewport(cmd, 0, 1, &vp);
            vkCmdSetScissor(cmd, 0, 1, &area);
            const bool sun = s.layer < 0;
            drawIndirect(cmd, frame, p, static_cast<uint32_t>(i) + 1, s.layer, sun ? sunPipeline_ : shadowPipeline_, sun ? sunCutoutPipeline_ : shadowCutoutPipeline_, sun ? sunTerrainPipeline_ : shadowTerrainPipeline_, false);
            vkCmdEndRendering(cmd);
        }
        for (const ShadowView& s : p.shadows) if (mine(s)) add(mapOf(s.layer, still), layerOf(s.layer), 1, kDraw, still ? kFrom : kRead);
        submit();
    };
    draw(true);
    for (const int layer : p.shadowCopies) add(mapOf(layer, false), layerOf(layer), 1, kRead, kTo);
    submit();
    for (const int layer : p.shadowCopies) {
        const ShadowMap& to = mapOf(layer, false);
        VkImageCopy2     part{VK_STRUCTURE_TYPE_IMAGE_COPY_2};
        part.srcSubresource = part.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, layerOf(layer), 1};
        part.extent                               = {to.size, to.size, 1};
        VkCopyImageInfo2 copy{VK_STRUCTURE_TYPE_COPY_IMAGE_INFO_2};
        copy.srcImage       = mapOf(layer, true).image.image;
        copy.srcImageLayout = kFrom;
        copy.dstImage       = to.image.image;
        copy.dstImageLayout = kTo;
        copy.regionCount    = 1;
        copy.pRegions       = &part;
        vkCmdCopyImage2(cmd, &copy);
        if (std::ranges::none_of(p.shadows, [&](const ShadowView& s) { return s.layer == layer && s.part == ShadowView::Restless; })) add(to, layerOf(layer), 1, kTo, kRead);
    }
    submit();
    draw(false);
}

// Copies the user interface of the game to the GPU, without what has no texture yet.
void Renderer::drawLines(VkCommandBuffer cmd, Frame& frame, VkExtent2D size) {
    if (lines.empty() || picture_) return;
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

// Copies what has happened to the emitters to the GPU.
void Renderer::prepareParticles(Frame& frame, Particles::Frame& now, Prepared& p) {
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
    p.hits           = std::ranges::any_of(now.emitters, [](const Particles::Emitter& e) { return e.hit.x > 0.5f; });
    p.particleGroups = now.moves ? static_cast<uint32_t>(now.groups.size()) : 0;
}

// Finds out which emitters are in the picture.
void Renderer::seeParticles(Frame& frame, const Particles::Frame& now, const Camera& camera, Prepared& p) {
    const VkExtent2D ext = viewExtent();
    const Frustum    view(glm::scale(glm::mat4(1.0f), glm::vec3(1.0f, -1.0f, 1.0f)) * camera.projection(float(ext.width) / float(ext.height)) * camera.view());
    const glm::vec3  eye = camera.position();
    for (const Particles::Draw& d : now.draws) {
        if (view.contains(d.center, d.radius) && std::ranges::find(veiledSmoke_, d.entity) == veiledSmoke_.end()) p.particles.push_back({d.emitter, 0, now.emitters[d.emitter].ring.w, glm::distance(d.position, eye)});
    }
    std::stable_sort(p.particles.begin(), p.particles.end(), [](const Direct& a, const Direct& b) { return a.distance > b.distance; });
    // Those that shine only add up, in any order.
    constexpr uint32_t kMostSorted = 4096;  // of an emitter; must match particlesort.comp
    uint32_t           places      = 0;
    for (Direct& d : p.particles) {
        const uint32_t count = now.emitters[d.drawable].ring.w;
        if (now.emitters[d.drawable].misc.y > 0.5f || count < 2 || count > kMostSorted) continue;
        p.sorted.push_back({d.drawable, places});
        d.lod = places + 1;
        places += count;
    }
    if (places) reserve(frame, frame.order, 31, places * sizeof(uint32_t), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, Memory::Gpu);
}

void Renderer::sortParticles(Frame& frame, const Prepared& p) {
    if (p.sorted.empty()) return;
    const VkDescriptorSet sets[] = {frame.descriptorSet, gpuScene_.textureSet()};
    vkCmdBindDescriptorSets(frame.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 2, sets, 0, nullptr);
    vkCmdBindPipeline(frame.cmd, VK_PIPELINE_BIND_POINT_COMPUTE, sortParticlesPipeline_);
    for (const glm::uvec2& s : p.sorted) {
        const PushData push{static_cast<int32_t>(s.x), s.y, 0, 0, 0};
        vkCmdPushConstants(frame.cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
        vkCmdDispatch(frame.cmd, 1, 1, 1);
    }
    memoryBarrier(frame.cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
}

// Transparent objects and particles, from back to front.
void Renderer::drawTransparent(VkCommandBuffer cmd, const Prepared& p, const std::function<void()>& copyBehind) {
    // What one sees through shows a copy of what is drawn so far. It is renewed if something was drawn since then: for the first, and the nearest.
    std::vector<Direct> some;
    auto                next   = p.blended.begin();
    ptrdiff_t           clear  = std::ranges::count_if(p.blended, &Direct::clear);
    int                 copies = 0;
    bool                stale  = true;
    const auto drawUntil = [&](float distance) {
        bool any = false;
        some.clear();
        while (next != p.blended.end() && next->distance >= distance) {
            if (next->clear && stale && (copies == 0 || clear < kMostCopies)) {
                if (!some.empty()) drawDirect(cmd, blendPipeline_, some);
                some.clear();
                copyBehind();
                ++copies;
            }
            clear -= next->clear;
            some.push_back(*next++);
            stale = any = true;
        }
        if (!some.empty()) drawDirect(cmd, blendPipeline_, some);
        return any;
    };
    for (const Direct& e : p.particles) {
        if (drawUntil(e.distance) || &e == p.particles.data()) vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, particlesPipeline_);
        const PushData push{static_cast<int32_t>(e.drawable), e.lod, 0, 0, 0};
        vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
        vkCmdDraw(cmd, 4, e.instance, 0, 0);
        stale = true;
    }
    drawUntil(-1.0f);
}

// How far everything is, before the scene is drawn: for ambient occlusion and for particles that fade in front of things.
void Renderer::recordEarlyDepth(VkCommandBuffer cmd, Frame& frame, const Prepared& p, const Environment& env) {
    constexpr VkPipelineStageFlags2 kDepthStages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    constexpr VkPipelineStageFlags2 kReaders     = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask     = kReaders | kDepthStages;
    b.srcAccessMask    = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    b.dstStageMask     = kDepthStages;
    b.dstAccessMask    = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    b.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
    b.newLayout        = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    b.image            = view_->post.early.image;
    b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 1;
    dep.pImageMemoryBarriers    = &b;
    // With several samples, it is drawn with all of them, which the picture then goes on with, and one of them is kept to be read.
    const bool resolves = view_->post.setup().samples != VK_SAMPLE_COUNT_1_BIT;
    if (resolves) {
        b.dstStageMask  |= VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
        b.dstAccessMask |= VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
        VkImageMemoryBarrier2 all = b;
        all.image                 = view_->post.depth.image;
        dep.pImageMemoryBarriers  = &all;
        vkCmdPipelineBarrier2(cmd, &dep);
        dep.pImageMemoryBarriers = &b;
    }
    vkCmdPipelineBarrier2(cmd, &dep);

    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView               = view_->post.early.view;
    if (resolves) {
        depth.imageView          = view_->post.depth.view;
        depth.resolveMode        = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT;
        depth.resolveImageView   = view_->post.early.view;
        depth.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    }
    depth.imageLayout             = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp                  = VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth.storeOp                 = VK_ATTACHMENT_STORE_OP_STORE;
    depth.clearValue.depthStencil = {1.0f, 0};
    VkRenderingInfo pass{VK_STRUCTURE_TYPE_RENDERING_INFO};
    pass.renderArea       = {{0, 0}, view_->post.setup().scene};
    pass.layerCount       = 1;
    pass.pDepthAttachment = &depth;
    vkCmdBeginRendering(cmd, &pass);
    const VkViewport viewport{0.0f, 0.0f, float(pass.renderArea.extent.width), float(pass.renderArea.extent.height), 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &pass.renderArea);
    vkCmdSetDepthWriteEnable(cmd, VK_TRUE);
    drawIndirect(cmd, frame, p, 0, 0, earlyPipeline_, earlyCutoutPipeline_, earlyTerrainPipeline_);
    vkCmdEndRendering(cmd);
    const VkImageMemoryBarrier2 toDraw = b;

    b.srcStageMask  = kDepthStages | (resolves ? VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT : 0);
    b.srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT | (resolves ? VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT : 0);
    b.dstStageMask  = kReaders;
    b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b.oldLayout     = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    b.newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier2(cmd, &dep);
    if (p.hides) {
        // The depth so far, in ever larger parts, and then what seemed to be hidden.
        const VkImageMemoryBarrier2 toRead = b;
        constexpr VkAccessFlags2 kBoth = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pyramidPipeline_);
        for (uint32_t l = 0; l < view_->pyramidLevels; ++l) {
            const PushData push{static_cast<int32_t>(l), 0, 0, 0, 0};
            vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
            memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, kBoth);
            vkCmdDispatch(cmd, (std::max(view_->pyramidSize.x >> l, 1u) + 7) / 8, (std::max(view_->pyramidSize.y >> l, 1u) + 7) / 8, 1);
        }
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                      VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, kBoth);
        const PushData again{1, 0, p.culled, 1 + static_cast<uint32_t>(p.shadows.size()), p.commandCount};
        vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(again), &again);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullPipeline_);
        vkCmdDispatch(cmd, (p.culled + 63) / 64, 1, 1);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
                      VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
        b               = toDraw;
        b.srcStageMask  = kReaders | kDepthStages;
        b.oldLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        vkCmdPipelineBarrier2(cmd, &dep);
        depth.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        if (resolves) memoryBarrier(cmd, kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, kDepthStages, VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT);
        vkCmdBeginRendering(cmd, &pass);
        drawIndirect(cmd, frame, p, again.viewCount, 0, earlyPipeline_, earlyCutoutPipeline_, earlyTerrainPipeline_);
        vkCmdEndRendering(cmd);
        b = toRead;
        vkCmdPipelineBarrier2(cmd, &dep);
    }
    if (env.occlusion > 0.0f && view_->post.setup().occlusion) view_->post.findOcclusion(cmd, p.lens, p.depthLens, kOcclusionReach, p.flat, view_->mixed, p.steadies && p.steady.before ? &p.steady.back : nullptr);
}

// The picture goes on with the depth that is there already, while shaders read it. With several samples, it was drawn with them.
void Renderer::copyEarlyDepth(VkCommandBuffer cmd) {
    constexpr VkPipelineStageFlags2 kDepthStages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    constexpr VkPipelineStageFlags2 kReaders     = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    VkImageMemoryBarrier2 b[2]{{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}, {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}};
    b[0].srcStageMask  = kReaders | kDepthStages;
    b[0].srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    b[0].dstStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
    b[0].dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT;
    b[0].oldLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b[0].newLayout     = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    b[0].image         = view_->post.early.image;
    b[1].srcStageMask  = kDepthStages;
    b[1].srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    b[1].dstStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
    b[1].dstAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b[1].oldLayout     = VK_IMAGE_LAYOUT_UNDEFINED;
    b[1].newLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b[1].image         = view_->post.depth.image;
    for (VkImageMemoryBarrier2& x : b) x.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 2;
    dep.pImageMemoryBarriers    = b;
    vkCmdPipelineBarrier2(cmd, &dep);
    VkImageCopy all{};
    all.srcSubresource = all.dstSubresource = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 0, 1};
    all.extent         = {view_->post.setup().scene.width, view_->post.setup().scene.height, 1};
    vkCmdCopyImage(cmd, b[0].image, b[0].newLayout, b[1].image, b[1].newLayout, 1, &all);
    b[0].srcStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
    b[0].srcAccessMask = VK_ACCESS_2_NONE;
    b[0].dstStageMask  = kReaders;
    b[0].dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b[1].srcStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
    b[1].srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b[1].dstStageMask  = kDepthStages;
    b[1].dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    std::swap(b[0].oldLayout, b[0].newLayout);
    b[1].oldLayout     = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b[1].newLayout     = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    vkCmdPipelineBarrier2(cmd, &dep);
}

// Where everything was in the last picture that has moved by itself. The rest only seems to move with the camera.
void Renderer::recordMotion(VkCommandBuffer cmd, const Prepared& p) {
    constexpr VkPipelineStageFlags2 kDepthStages = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
    constexpr VkPipelineStageFlags2 kReaders     = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    VkImageMemoryBarrier2 b[2]{{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}, {VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2}};
    b[0] = colorBarrier(view_->post.motion.image, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    b[0].srcStageMask |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;  // that has read the last one
    b[1].srcStageMask     = kReaders | kDepthStages;
    b[1].srcAccessMask    = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    b[1].dstStageMask     = kDepthStages;
    b[1].dstAccessMask    = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT;
    b[1].oldLayout        = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    b[1].newLayout        = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
    b[1].image            = view_->post.early.image;
    b[1].subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = 2;
    dep.pImageMemoryBarriers    = b;
    vkCmdPipelineBarrier2(cmd, &dep);

    VkRenderingAttachmentInfo way{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO}, depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    way.imageView        = view_->post.motion.view;
    way.imageLayout      = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    way.loadOp           = VK_ATTACHMENT_LOAD_OP_CLEAR;
    way.storeOp          = VK_ATTACHMENT_STORE_OP_STORE;
    way.clearValue.color = {{10.0f, 10.0f, 0.0f, 0.0f}};
    depth.imageView      = view_->post.early.view;
    depth.imageLayout    = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
    depth.loadOp         = VK_ATTACHMENT_LOAD_OP_LOAD;
    depth.storeOp        = VK_ATTACHMENT_STORE_OP_NONE;
    VkRenderingInfo pass{VK_STRUCTURE_TYPE_RENDERING_INFO};
    pass.renderArea           = {{0, 0}, view_->post.setup().scene};
    pass.layerCount           = 1;
    pass.colorAttachmentCount = 1;
    pass.pColorAttachments    = &way;
    pass.pDepthAttachment     = &depth;
    vkCmdBeginRendering(cmd, &pass);
    const VkViewport viewport{0.0f, 0.0f, float(pass.renderArea.extent.width), float(pass.renderArea.extent.height), 0.0f, 1.0f};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &pass.renderArea);
    drawDirect(cmd, motionPipeline_, p.moving);
    vkCmdEndRendering(cmd);

    b[0].srcStageMask  = VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT;
    b[0].srcAccessMask = VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    b[0].dstStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
    b[0].dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b[0].oldLayout     = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    b[0].newLayout     = VK_IMAGE_LAYOUT_GENERAL;
    b[1].srcStageMask  = kDepthStages;
    b[1].srcAccessMask = VK_ACCESS_2_NONE;
    b[1].dstStageMask  = kReaders;
    b[1].dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b[1].oldLayout     = VK_IMAGE_LAYOUT_DEPTH_READ_ONLY_OPTIMAL;
    b[1].newLayout     = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    vkCmdPipelineBarrier2(cmd, &dep);
}

// Everything from what is visible to the finished scene with its light, in the pictures of the view.
void Renderer::drawView(Frame& frame, Prepared& p, const Environment& env) {
    VkCommandBuffer  cmd = frame.cmd;
    const VkExtent2D ext = sceneExtent();
    auto timestamp = [&](uint32_t i) { if (frame.timestamps) vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, frame.timestamps, i); };
    if (view_->post.setup().depth) reinterpret_cast<FrameUBO*>(frame.uniforms.mapped)->screen.y = 1.0f;

    // ---- The GPU finds out what is visible and which lights matter where ----
    const VkDescriptorSet sets[] = {frame.descriptorSet, gpuScene_.textureSet()};
    for (const VkPipelineBindPoint point : {VK_PIPELINE_BIND_POINT_COMPUTE, VK_PIPELINE_BIND_POINT_GRAPHICS}) {
        vkCmdBindDescriptorSets(cmd, point, pipelineLayout_, 0, 2, sets, 0, nullptr);
    }
    const PushData cull{0, 0, p.culled, 1 + static_cast<uint32_t>(p.shadows.size()), p.commandCount};
    if (p.commandCount) {
        const VkBufferCopy all{0, 0, VkDeviceSize(cull.viewCount + 1) * p.commandCount * sizeof(VkDrawIndexedIndirectCommand)};
        vkCmdCopyBuffer(cmd, frame.commandTemplate.buffer, frame.commands.buffer, 1, &all);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
    }
    vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(cull), &cull);
    if (p.culled) {
        if (p.hides) {  // the depth of the last picture
            memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
        }
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, cullPipeline_);
        vkCmdDispatch(cmd, (p.culled + 63) / 64, 1, 1);
    }
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, lightsPipeline_);
    vkCmdDispatch(cmd, (kGridX * kGridY * kGridZ + 63) / 64, 1, 1);  // see lights.comp
    memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT,
                  VK_PIPELINE_STAGE_2_DRAW_INDIRECT_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,
                  VK_ACCESS_2_INDIRECT_COMMAND_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT);
    timestamp(1);

    const VkBuffer     vertices = gpuScene_.vertices();
    const VkDeviceSize offset   = 0;
    vkCmdBindVertexBuffers(cmd, 0, 1, &vertices, &offset);
    vkCmdBindIndexBuffer(cmd, gpuScene_.indices(), 0, VK_INDEX_TYPE_UINT32);
    recordShadows(cmd, frame, p);
    if (view_->fogSteps) {
        constexpr VkPipelineStageFlags2 kUsers = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask     = kUsers | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        b.dstStageMask     = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        b.dstAccessMask    = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        b.oldLayout        = VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout        = VK_IMAGE_LAYOUT_GENERAL;
        b.image            = view_->fog.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.imageMemoryBarrierCount = 1;
        d.pImageMemoryBarriers    = &b;
        vkCmdPipelineBarrier2(cmd, &d);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, fogPipeline_);
        vkCmdDispatch(cmd, (view_->fogSteps * 7 / 2 + 7) / 8, (view_->fogSteps * 63 / 32 + 7) / 8, 1);
        b.srcStageMask  = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        b.srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        b.dstStageMask  = kUsers;
        b.dstAccessMask = VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
        b.oldLayout     = VK_IMAGE_LAYOUT_GENERAL;
        vkCmdPipelineBarrier2(cmd, &d);
    }
    timestamp(2);
    if (view_->post.setup().depth) recordEarlyDepth(cmd, frame, p, env);
    if (p.steadies) recordMotion(cmd, p);
    if (p.commandCount && !picture_) {
        const VkDeviceSize one    = VkDeviceSize(p.commandCount) * sizeof(VkDrawIndexedIndirectCommand);
        const VkBufferCopy main[] = {{0, 0, one}, {one * cull.viewCount, one, one}};
        vkCmdCopyBuffer(cmd, frame.commands.buffer, frame.drawn.buffer, 2, main);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_HOST_BIT, VK_ACCESS_2_HOST_READ_BIT);
    }
    timestamp(3);

    const bool known = view_->post.setup().depth;  // how far everything solid is: only what is seen of it has to be worked out now
    if (known && view_->post.setup().samples == VK_SAMPLE_COUNT_1_BIT) copyEarlyDepth(cmd);
    // Transition attachments into rendering layouts.
    std::vector<VkImageMemoryBarrier2> barriers;
    barriers.push_back(colorBarrier(view_->post.colorImage(), VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT));
    barriers.back().srcStageMask |= VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;  // that read the last one
    if (!view_->post.color.image) barriers.back().newLayout = VK_IMAGE_LAYOUT_GENERAL;
    {
        VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
        b.srcStageMask     = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        b.srcAccessMask    = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        b.dstStageMask     = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        b.dstAccessMask    = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        b.oldLayout        = known ? VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED;
        b.newLayout        = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
        b.image            = view_->post.depth.image;
        b.subresourceRange = {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
        barriers.push_back(b);
    }
    VkDependencyInfo dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    dep.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
    dep.pImageMemoryBarriers    = barriers.data();
    vkCmdPipelineBarrier2(cmd, &dep);

    VkRenderingAttachmentInfo colorAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    colorAttachment.imageView   = view_->post.colorView();
    colorAttachment.imageLayout = view_->post.color.image ? VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
    colorAttachment.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
    const glm::vec3 backdrop    = lightOf(env.background, env.toneMapping);
    colorAttachment.loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR;
    colorAttachment.clearValue.color = {{backdrop.r, backdrop.g, backdrop.b, 1.0f}};

    VkRenderingAttachmentInfo depthAttachment{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depthAttachment.imageView               = view_->post.depth.view;
    depthAttachment.imageLayout             = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depthAttachment.loadOp                  = known ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    depthAttachment.storeOp                 = view_->post.behind.image ? VK_ATTACHMENT_STORE_OP_STORE : VK_ATTACHMENT_STORE_OP_DONT_CARE;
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

    vkCmdSetDepthWriteEnable(cmd, !known);
    drawIndirect(cmd, frame, p, 0, 0, solidPipeline_, cutoutPipeline_, terrainPipeline_);
    if (p.hides) drawIndirect(cmd, frame, p, cull.viewCount, 0, solidPipeline_, cutoutPipeline_, terrainPipeline_);
    if (!p.grass.empty()) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, grassPipeline_);
        if (!bladeIndices_.buffer) {  // five blades with five corners each, which their three triangles share
            bladeIndices_ = ctx_.createBuffer(5 * 9 * sizeof(uint16_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT, Memory::Upload);
            auto* out     = reinterpret_cast<uint16_t*>(bladeIndices_.mapped);
            for (int blade = 0; blade < 5; ++blade) for (const int corner : {0, 1, 2, 2, 1, 3, 2, 3, 4}) *out++ = static_cast<uint16_t>(blade * 5 + corner);
        }
        vkCmdBindIndexBuffer(cmd, bladeIndices_.buffer, 0, VK_INDEX_TYPE_UINT16);
        for (const Tufts& t : p.grass) {
            const PushData push{static_cast<int32_t>(t.settings), 1, t.all, t.corners, t.first};
            vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
            if (t.corners == 5) vkCmdDrawIndexed(cmd, 5 * 9, t.count, 0, 0, t.first);
            else vkCmdDraw(cmd, t.corners * 5, t.count, 0, t.first);
        }
        vkCmdBindIndexBuffer(cmd, gpuScene_.indices(), 0, VK_INDEX_TYPE_UINT32);
    }
    if (sky_.ready()) {
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, skyPipeline_);
        vkCmdDraw(cmd, 3, 1, 0, 0);
    }
    drawDirect(cmd, linePipeline_, p.grid);
    const auto copyBehind = [&] {
        vkCmdEndRendering(cmd);
        view_->post.copyBehind(cmd);
        colorAttachment.loadOp = depthAttachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
        VkMemoryBarrier2 depth{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        depth.srcStageMask  = depth.dstStageMask = VK_PIPELINE_STAGE_2_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_2_LATE_FRAGMENT_TESTS_BIT;
        depth.srcAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        depth.dstAccessMask = VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_2_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
        VkDependencyInfo after{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        after.memoryBarrierCount = 1;
        after.pMemoryBarriers    = &depth;
        vkCmdPipelineBarrier2(cmd, &after);
        vkCmdBeginRendering(cmd, &rendering);
    };
    drawTransparent(cmd, p, copyBehind);  // over the grid
    if (view_->behindMade) copyBehind();  // for the reflections in the next picture, without the lines of the editor
    drawDirect(cmd, wirePipeline_, p.outline);
    drawLines(cmd, frame, ext);
    vkCmdEndRendering(cmd);
    timestamp(4);
    view_->post.finishScene(cmd, p.steady);
}

// ---------------------------------------------------------------------------
// Cameras of the scene that draw into textures
// ---------------------------------------------------------------------------

std::unique_ptr<Renderer::CameraPicture> Renderer::makeCameraPicture(VkCommandBuffer cmd, VkExtent2D size, bool mirror) {
    auto picture  = std::make_unique<CameraPicture>(ctx_);
    picture->size = size;
    picture->mirror = mirror;
    if (mirror) picture->levels = std::min(static_cast<uint32_t>(std::bit_width(std::max(size.width, size.height))), 7u);
    picture->pool = createPool();
    for (Frame& f : picture->frames) prepareFrame(f, picture->pool);

    VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    ii.flags       = VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
    ii.imageType   = VK_IMAGE_TYPE_2D;
    ii.format      = mirror ? kMirrorFormat : kPictureFormat;
    ii.extent      = {size.width, size.height, 1};
    ii.mipLevels   = picture->levels;
    ii.arrayLayers = 1;
    ii.samples     = VK_SAMPLE_COUNT_1_BIT;
    ii.usage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | (mirror ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u);
    picture->image = ctx_.createImage(ii, VK_IMAGE_ASPECT_COLOR_BIT);
    VkImageViewUsageCreateInfo usage{VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO};
    usage.usage = VK_IMAGE_USAGE_SAMPLED_BIT;
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.pNext            = &usage;
    vi.image            = picture->image.image;
    vi.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    vi.format           = mirror ? kMirrorFormat : VK_FORMAT_R8G8B8A8_SRGB;
    vi.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, picture->levels, 0, 1};
    VK_CHECK(vkCreateImageView(ctx_.device, &vi, nullptr, &picture->shown));
    GpuImage as = picture->image;
    as.view     = picture->shown;
    picture->slot = gpuScene_.addTexture(as, {.wrapU = SamplerDesc::Clamp, .wrapV = SamplerDesc::Clamp});

    if (mirror) return picture;  // is drawn at once
    // Black until something has been drawn.
    turnPicture(cmd, picture->image.image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    const VkClearColorValue black{{0.0f, 0.0f, 0.0f, 1.0f}};
    vkCmdClearColorImage(cmd, picture->image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &black, 1, &vi.subresourceRange);
    turnPicture(cmd, picture->image.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    return picture;
}

// Which cameras have a picture that something uses, and which of them have to draw it now: only for what is seen in the window.
std::vector<Renderer::Shot> Renderer::chooseShots(Frame& frame, const Scene& scene, const Camera& camera, const Overlay& overlay) {
    std::vector<Shot> shots;
    const auto&       registry = scene.registry();
    const auto        now      = std::chrono::steady_clock::now();
    for (auto& [name, picture] : cameraPictures_) if (picture) ++picture->unused;
    const VkExtent2D ext = viewExtent();
    std::optional<Frustum> window;
    const auto seen = [&](int texture) {
        for (const UiQuad& q : overlay.quads) if (q.params.y != UiQuad::Box && static_cast<int>(q.params.z) == texture) return true;
        if (!window) window.emplace(glm::scale(glm::mat4(1.0f), glm::vec3(1.0f, -1.0f, 1.0f)) * camera.projection(float(ext.width) / float(ext.height)) * camera.view());
        for (const auto [e, s] : registry.view<const Surface>().each()) {
            if (std::ranges::none_of(s.maps(), [&](const auto* map) { return map->id == texture; })) continue;
            const WorldTransform& t    = world_[e];
            const MeshRenderer*   mesh = scene.find<MeshRenderer>(e);
            const AnimationPose*  pose = mesh ? scene.find<AnimationPose>(e) : nullptr;
            if (window->contains(t.position, mesh ? InstanceWriter::radius(t, *mesh, pose && pose->fits(*mesh) ? pose : nullptr) : glm::length(t.scale) * 0.5f)) return true;
        }
        return false;
    };
    for (const auto [e, c] : registry.view<const GameCamera>().each()) {
        if (c.picture.empty() || shots.size() == kMaxPictures) continue;
        const int texture = TextureLibrary::cameraPicture(c.picture);
        if (texture < 0 || std::ranges::any_of(shots, [&](const Shot& s) { return s.texture == texture; })) continue;  // nobody uses it
        const VkExtent2D size{static_cast<uint32_t>(std::clamp(c.pictureWidth, 16, 4096)), static_cast<uint32_t>(std::clamp(c.pictureHeight, 16, 4096))};
        auto&            picture = cameraPictures_[c.picture];
        if (picture && (picture->size.width != size.width || picture->size.height != size.height)) {
            vkDeviceWaitIdle(ctx_.device);
            destroy(*picture, frame.garbage);
            picture.reset();
        }
        if (!picture) picture = makeCameraPicture(frame.cmd, size);
        picture->unused = 0;
        Shot s{picture.get(), texture};
        const bool soon = c.pictureRate > 0.0f && picture->ready && captures_.empty() && !complete_ && std::chrono::duration<float>(now - picture->drawn).count() < 1.0f / c.pictureRate - 0.002f;
        s.due           = !soon && seen(texture);
        if (s.due) picture->drawn = now, picture->ready = true;
        CameraDirector::preview(scene, e).applyTo(s.camera);
        s.hidden = CameraDirector::hidden(scene, scene.id(e));
        shots.push_back(std::move(s));
    }
    if (std::ranges::any_of(cameraPictures_, [](const auto& x) { return !x.second || x.second->unused > kPicturePatience; })) {
        vkDeviceWaitIdle(ctx_.device);
        std::erase_if(cameraPictures_, [&](auto& x) {
            if (x.second && x.second->unused <= kPicturePatience) return false;
            if (x.second) destroy(*x.second, frame.garbage), gpuScene_.hide(x.second->slot);
            return true;
        });
    }
    return shots;
}

// The planes in which the scene is seen once more: the largest and clearest in the window. The camera of each looks from behind it. It turns left and right
// around instead of being mirrored itself, so that the front of everything stays its front; the shader turns the picture back.
std::vector<Renderer::Shot> Renderer::chooseMirrors(Frame& frame, const Scene& scene, const Camera& camera) {
    struct Plane {
        glm::vec4                 plane;
        float                     size = 0.0f;
        std::vector<entt::entity> of;
        int                       place = -1;
    };
    std::vector<Plane> planes;
    mirrorOf_.clear();
    const VkExtent2D ext = sceneExtent();
    const glm::vec3  eye = camera.position(), forward = -glm::vec3(glm::transpose(camera.view())[2]);
    std::optional<Frustum> window;
    if (quality_.mirrorCount > 0) {
        for (const auto [e, s, mesh] : scene.registry().view<const Surface, const MeshRenderer>().each()) {
            if (!s.mirror || (s.imported && mesh.hasMaterials()) || (settings.gameView && e == settings.hidden) || (settings.veil && scene.hidden(e))) continue;
            if (!window) window.emplace(glm::scale(glm::mat4(1.0f), glm::vec3(1.0f, -1.0f, 1.0f)) * camera.projection(float(ext.width) / float(ext.height)) * camera.view());
            const WorldTransform& t      = world_[e];
            const float           radius = InstanceWriter::radius(t, mesh, nullptr);
            if (!window->contains(t.position, radius)) continue;
            const glm::vec3 half = InstanceWriter::halfExtents(mesh) * glm::abs(t.scale);
            const int       axis = half.y <= half.x && half.y <= half.z ? 1 : half.z <= half.x ? 2 : 0;  // the thinnest
            glm::vec3       n(0.0f);
            n[axis] = 1.0f;
            n       = t.rotation * n;
            const bool flat = camera.orthographic > 0.0f;
            if (flat ? glm::dot(n, forward) > 0.0f : glm::dot(n, eye - t.position) < 0.0f) n = -n;
            const glm::vec4 plane(n, -glm::dot(n, t.position + n * half[axis]));
            if (glm::dot(glm::vec3(plane), eye) + plane.w < 1e-3f) continue;
            const float shine = glm::mix(0.25f, 1.0f, s.metallic) * (1.0f - glm::smoothstep(0.45f, 0.8f, s.roughness));  // how much one sees of it
            if (shine <= 0.0f) continue;
            const float size = shine * (flat ? radius : radius / std::max(glm::distance(eye, t.position), radius));
            const auto  same = std::ranges::find_if(planes, [&](const Plane& x) { return glm::dot(glm::vec3(x.plane), n) > 0.99999f && std::abs(x.plane.w - plane.w) < 0.005f; });
            if (same == planes.end()) planes.push_back({plane, size, {e}});
            else same->size += size, same->of.push_back(e);
        }
    }
    std::ranges::stable_sort(planes, std::greater<>(), &Plane::size);
    if (planes.size() > std::min<size_t>(static_cast<size_t>(std::max(quality_.mirrorCount, 0)), kMaxMirrors)) planes.resize(std::min<size_t>(static_cast<size_t>(quality_.mirrorCount), kMaxMirrors));
    // Each stays in its place, as long as it is there: its shadows are still right.
    std::array<bool, kMaxMirrors> taken{};
    for (Plane& x : planes) {
        for (size_t i = 0; i < kMaxMirrors && x.place < 0; ++i) if (mirrors_[i] && !taken[i] && glm::distance(mirrors_[i]->plane, x.plane) < 1e-4f) x.place = static_cast<int>(i), taken[i] = true;
    }
    for (Plane& x : planes) for (size_t i = 0; i < kMaxMirrors && x.place < 0; ++i) if (!taken[i]) x.place = static_cast<int>(i), taken[i] = true;

    const auto       part = [&](uint32_t pixels) { return std::max(static_cast<uint32_t>(std::lround(static_cast<float>(pixels) * std::clamp(quality_.mirrors, 0.1f, 1.0f))), 16u); };
    const VkExtent2D size{part(ext.width), part(ext.height)};
    std::vector<Shot> shots;
    for (const Plane& x : planes) {
        auto& picture = mirrors_[static_cast<size_t>(x.place)];
        if (picture && (picture->size.width != size.width || picture->size.height != size.height)) {
            vkDeviceWaitIdle(ctx_.device);
            destroy(*picture, frame.garbage);
            picture.reset();
        }
        if (!picture) picture = makeCameraPicture(frame.cmd, size, true);
        picture->plane  = x.plane;
        picture->unused = 0;
        for (const entt::entity e : x.of) mirrorOf_.emplace_back(e, static_cast<uint32_t>(x.place));

        const glm::vec3 n(x.plane);
        const glm::mat3 axes  = glm::transpose(glm::mat3(camera.view()));  // right, up, back
        const auto      about = [&](const glm::vec3& v) { return v - 2.0f * glm::dot(n, v) * n; };
        const glm::vec3 up = about(axes[1]), back = about(axes[2]);
        Shot s{picture.get()};
        s.due             = true;
        s.camera          = camera;
        s.camera.eye      = eye - 2.0f * (glm::dot(n, eye) + x.plane.w) * n;
        s.camera.rotation = glm::normalize(glm::quat_cast(glm::mat3(glm::cross(up, back), up, back)));
        s.camera.target   = s.camera.eye - back * camera.distance;
        s.camera.frame.x  = 1.0f - camera.frame.x - camera.frame.z;
        s.clip            = x.plane - glm::vec4(0.0f, 0.0f, 0.0f, 0.002f + 2e-4f * (glm::dot(n, eye) + x.plane.w));  // not the mirror itself
        shots.push_back(std::move(s));
    }
    std::ranges::sort(mirrorOf_);
    bool waited = false;
    for (size_t i = 0; i < kMaxMirrors; ++i) {
        if (!mirrors_[i] || taken[i] || ++mirrors_[i]->unused <= kPicturePatience) continue;
        if (!std::exchange(waited, true)) vkDeviceWaitIdle(ctx_.device);
        destroy(*mirrors_[i], frame.garbage);
        mirrors_[i].reset();
    }
    return shots;
}

// The scene as the camera sees it, into its picture. A little simpler than in the window.
void Renderer::draw(Frame& frame, const Shot& shot, const Scene& scene, const Particles::Frame& particles) {
    CameraPicture& picture = *shot.picture;
    Frame&         own     = picture.frames[frameIndex_];
    own.cmd                = frame.cmd;
    view_                  = &picture.view;
    picture_               = &picture;
    const Settings usual   = std::exchange(settings, {.showGrid = false, .showSelectionOutline = false, .gameView = true, .hidden = shot.hidden, .veil = settings.veil && shot.texture < 0});
    const Quality  full    = quality_;
    quality_.occlusion     = 0;
    quality_.reflections   = 0;
    quality_.softShadows  /= 2;
    quality_.sunRanges     = std::min(quality_.sunRanges, 2);
    quality_.sunShadows    = std::max(quality_.sunShadows / 2, 512);
    quality_.lightShadows  = std::max(quality_.lightShadows / 2, 256);

    const Environment& env = scene.environment;
    clip_                  = shot.clip;
    Prepared           p   = prepare(own, scene, shot.camera);
    if (!particles.emitters.empty()) {
        bind(own, frame.emitters.buffer, 13);
        bind(own, particleBuffer_.buffer, 16);
        seeParticles(own, particles, shot.camera, p);
    }
    preparePictures(own, env, p);
    sortParticles(own, p);
    drawView(own, p, env);
    const auto done = [&] {
        own.stats = {};
        settings  = usual;
        quality_  = full;
        picture_  = nullptr;
        view_     = &main_;
        clip_     = {0.0f, 0.0f, 0.0f, 1.0f};
    };
    if (picture.mirror) {
        PostProcess::copyDown(own.cmd, view_->post.scene.image, VK_IMAGE_LAYOUT_GENERAL, picture.size, false, picture.image.image, picture.size, picture.levels);
        return done();
    }

    turnPicture(own.cmd, picture.image.image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo into{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    into.imageView   = picture.image.view;
    into.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    into.loadOp      = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    into.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo pass{VK_STRUCTURE_TYPE_RENDERING_INFO};
    pass.renderArea           = {{0, 0}, picture.size};
    pass.layerCount           = 1;
    pass.colorAttachmentCount = 1;
    pass.pColorAttachments    = &into;
    vkCmdBeginRendering(own.cmd, &pass);
    const VkViewport viewport{0.0f, 0.0f, float(picture.size.width), float(picture.size.height), 0.0f, 1.0f};
    vkCmdSetViewport(own.cmd, 0, 1, &viewport);
    vkCmdSetScissor(own.cmd, 0, 1, &pass.renderArea);
    view_->post.draw(own.cmd, {static_cast<int>(env.toneMapping), env.contrast, env.saturation, env.bloom, PostProcess::Screen::Normal}, false);
    vkCmdEndRendering(own.cmd);
    turnPicture(own.cmd, picture.image.image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    done();
}

void Renderer::recordCommands(Frame& frame, const Target& target, const Scene& scene, const Camera& camera, Particles& particles, const Overlay& overlay, ImDrawData* ui) {
    PROFILE("Commands for the graphics card");
    VkCommandBuffer    cmd  = frame.cmd;
    const VkExtent2D   ext  = sceneExtent();
    const Environment& env  = scene.environment;

    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    VK_CHECK(vkBeginCommandBuffer(cmd, &begin));
    if (frame.timestamps) vkCmdResetQueryPool(cmd, frame.timestamps, 0, kTimestamps);
    auto timestamp = [&](uint32_t i) { if (frame.timestamps) vkCmdWriteTimestamp2(cmd, VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT, frame.timestamps, i); };

    // A picture for an agent or a file should be complete.
    world_.update(scene);
    const auto looks = [&](const Camera& c, VkExtent2D size) {
        const float pixels = 0.5f * static_cast<float>(size.height) * std::abs(c.projection(float(size.width) / float(size.height))[1][1]);
        return TextureSizes::View{c.position(), pixels, std::max(c.nearPlane, 0.01f), c.orthographic > 0.0f};
    };
    std::vector<Shot>              shots = chooseShots(frame, scene, camera, overlay);
    for (Shot& m : chooseMirrors(frame, scene, camera)) shots.push_back(std::move(m)), ++frame.stats.mirrors;
    std::vector<TextureSizes::View> eyes{looks(camera, ext)};
    for (const Shot& s : shots) eyes.push_back(looks(s.camera, s.picture->size));
    textureSizes_.look(scene, world_, eyes, complete_ || !captures_.empty() || gpuScene_.newTextures());
    gpuScene_.update(cmd, frame.garbage, textureSizes_, complete_ || !captures_.empty());
    for (const Shot& s : shots) if (s.texture >= 0) gpuScene_.show(s.texture, s.picture->slot);
    std::tie(frame.stats.textureMemory, frame.stats.textureMemoryWhole) = gpuScene_.textureMemory();
    gpuTerrains_.update(cmd, frame.garbage, scene);
    if (env.dayNight ? sky_.update(cmd, frame.garbage, daysky::at(env, seconds())) : sky_.update(cmd, frame.garbage, env.skyId)) ++pictures_;
    Prepared p         = prepare(frame, scene, camera);
    frame.commandCount = p.commandCount;
    const uint32_t   quads = prepareOverlay(frame, overlay);
    Particles::Frame now   = particles.take();
    prepareParticles(frame, now, p);
    seeParticles(frame, now, camera, p);
    frame.stats.drawCalls += static_cast<uint32_t>(p.particles.size());
    preparePictures(frame, env, p);

    timestamp(0);
    const VkDescriptorSet sets[] = {frame.descriptorSet, gpuScene_.textureSet()};
    if (p.particleGroups) {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout_, 0, 2, sets, 0, nullptr);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT,  // of the last frame, too
                      VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT,
                      VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, moveParticlesPipeline_);
        const PushData push{0, view_->depthMade ? 1u : 0u, 0, 0, 0};
        vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
        vkCmdDispatch(cmd, p.particleGroups, 1, 1);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT, VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    }
    view_->depthMade = view_->post.setup().depth;
    sortParticles(frame, p);
    for (const Shot& s : shots) if (s.due) draw(frame, s, scene, now), frame.stats.pictures += s.texture >= 0;
    timestamp(6);
    drawView(frame, p, env);

    // ---- From light to what the screen shows, and the user interface of the game ----
    const VkExtent2D window   = swapchain_.extent;
    const bool       hasQuads = quads && overlay.area.extent.width && overlay.area.extent.height;
    const VkViewport viewport{0.0f, 0.0f, static_cast<float>(window.width), static_cast<float>(window.height), 0.0f, 1.0f};
    const VkRect2D   scissor{{0, 0}, window};
    const auto drawInto = [&](VkImageView view, VkImageLayout layout, VkAttachmentLoadOp load) {
        VkRenderingAttachmentInfo into{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
        into.imageView   = view;
        into.imageLayout = layout;
        into.loadOp      = load;
        into.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
        VkRenderingInfo pass{VK_STRUCTURE_TYPE_RENDERING_INFO};
        pass.renderArea           = scissor;
        pass.layerCount           = 1;
        pass.colorAttachmentCount = 1;
        pass.pColorAttachments    = &into;
        vkCmdBeginRendering(cmd, &pass);
        vkCmdSetViewport(cmd, 0, 1, &viewport);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
    };
    const auto drawOverlay = [&] {
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelineLayout_, 0, 2, sets, 0, nullptr);
        const PushData push{static_cast<int32_t>(window.width), window.height, 0, 0, 0};
        vkCmdPushConstants(cmd, pipelineLayout_, kPushStages, 0, sizeof(push), &push);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, overlayPipeline_);
        vkCmdSetScissor(cmd, 0, 1, &overlay.area);
        vkCmdDraw(cmd, 6, quads, 0, 0);
        vkCmdSetScissor(cmd, 0, 1, &scissor);
    };
    std::vector<VkImageMemoryBarrier2> barriers;
    VkDependencyInfo                   dep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    const bool apart = view_->post.overlay.image && hasQuads;  // HDR: mixing it into the picture takes more than blending
    barriers.assign(1, colorBarrier(target.image, VK_ACCESS_2_NONE));
    if (apart) {
        barriers.push_back(colorBarrier(view_->post.overlay.image, VK_ACCESS_2_NONE));
        barriers.back().srcStageMask |= VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
        barriers.back().newLayout = VK_IMAGE_LAYOUT_GENERAL;
    }
    dep.imageMemoryBarrierCount = static_cast<uint32_t>(barriers.size());
    dep.pImageMemoryBarriers    = barriers.data();
    vkCmdPipelineBarrier2(cmd, &dep);
    if (apart) {
        drawInto(view_->post.overlay.view, VK_IMAGE_LAYOUT_GENERAL, VK_ATTACHMENT_LOAD_OP_CLEAR);
        drawOverlay();
        vkCmdEndRendering(cmd);
        memoryBarrier(cmd, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT, VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    }
    drawInto(target.view, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_ATTACHMENT_LOAD_OP_DONT_CARE);
    PostProcess::Look look{static_cast<int>(env.toneMapping), env.contrast, env.saturation, env.bloom, screen()};
    if (hdr_) look.white = hdr_->white, look.peak = hdr_->peak;
    view_->post.draw(cmd, look, apart);
    if (hasQuads && !apart) drawOverlay();
    if (ui) ImGui_ImplVulkan_RenderDrawData(ui, cmd);  // of the editor, on top
    vkCmdEndRendering(cmd);
    timestamp(5);

    if (!captures_.empty() && (target.shown < 0 || swapchain_.canCopyFrom)) recordCapture(cmd, target.image);
    if (target.shown < 0) {
        VK_CHECK(vkEndCommandBuffer(cmd));
        return;
    }

    const VkImageMemoryBarrier2 toPresent = swapchain_.toPresent(static_cast<uint32_t>(target.shown));

    VkDependencyInfo presentDep{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    presentDep.imageMemoryBarrierCount = 1;
    presentDep.pImageMemoryBarriers    = &toPresent;
    vkCmdPipelineBarrier2(cmd, &presentDep);

    VK_CHECK(vkEndCommandBuffer(cmd));
}
