#include "render/TextureSizes.h"

#include "animation/Animation.h"
#include "render/MeshLibrary.h"
#include "render/TextureLibrary.h"
#include "scene/Scene.h"
#include "scene/WorldTransforms.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

constexpr size_t   kPerFrame  = 2048;   // objects, or a sixteenth of them if that is more
constexpr uint32_t kTriangles = 16384;  // that are looked at in a mesh
constexpr float    kAhead     = 1.25f;  // so that the larger one is there before it is needed

// Finds the value below which most of the area lies, without sorting.
class Spread {
public:
    void add(float value, float area) {
        const int i = std::clamp(static_cast<int>(std::ceil((std::log2(value) + 16.0f) * 4.0f)), 0, 127);
        bins_[static_cast<size_t>(i)] += area;
        sum_ += area;
    }
    float most() const {
        if (sum_ <= 0.0f) return 0.0f;
        float  left = sum_ * 0.02f;
        size_t i    = 127;
        while (i > 0 && (left -= bins_[i]) >= 0.0f) --i;
        return std::exp2(static_cast<float>(i) * 0.25f - 16.0f);
    }

private:
    std::array<float, 128> bins_{};
    float                  sum_ = 0.0f;
};

}  // namespace

glm::vec2 TextureSizes::stretch(const MeshData& mesh, uint32_t first, uint32_t count) {
    const uint32_t triangles = count / 3, step = triangles / kTriangles + 1;
    Spread         width, height;
    for (uint32_t t = 0; t < triangles; t += step) {
        const Vertex &a = mesh.vertices[mesh.indices[first + t * 3]], &b = mesh.vertices[mesh.indices[first + t * 3 + 1]], &c = mesh.vertices[mesh.indices[first + t * 3 + 2]];
        const glm::vec3 p = b.position - a.position, q = c.position - a.position;
        const glm::vec2 u = b.uv - a.uv, v = c.uv - a.uv;
        const float     area = 0.5f * glm::length(glm::cross(p, q)), turned = u.x * v.y - v.x * u.y;
        if (area <= 0.0f || std::abs(turned) < 1e-12f) continue;  // the same colour all over it
        width.add(std::max(glm::length(p * v.y - q * u.y) / std::abs(turned), 1e-5f), area);
        height.add(std::max(glm::length(q * u.x - p * v.x) / std::abs(turned), 1e-5f), area);
    }
    return {width.most(), height.most()};
}

const TextureSizes::Model& TextureSizes::model(int id) {
    const MeshLibrary::Asset& asset = MeshLibrary::get(id);
    Model&                    m     = models_[id];
    if (m.version == asset.version) return m;
    m.version = asset.version;
    m.stretch.assign(1, stretch(asset.data, 0, static_cast<uint32_t>(asset.data.indices.size())));
    for (const MeshPart& p : asset.data.parts) m.stretch.push_back(stretch(asset.data, p.firstIndex, p.indexCount));
    return m;
}

void TextureSizes::need(int texture, const glm::vec2& pixels) {
    if (texture < 0 || static_cast<size_t>(texture) >= now_.size()) return;
    const TextureLibrary::Texture& t       = TextureLibrary::get(texture);
    const float                    longest = static_cast<float>(std::max({t.width, t.height, 1}));
    const float size = std::max({pixels.x * longest / static_cast<float>(std::max(t.width, 1)), pixels.y * longest / static_cast<float>(std::max(t.height, 1)), 1.0f});
    float&      now  = now_[static_cast<size_t>(texture)];
    now              = std::max(now, size);
    float& wanted    = wanted_[static_cast<size_t>(texture)];
    if (now > wanted) wanted = now;  // at once
}

void TextureSizes::begin(const Scene& scene) {
    at_ = 0;
    const auto count = static_cast<size_t>(TextureLibrary::count());
    now_.assign(count, 0.0f);
    wanted_.resize(count, kWhole);
    const auto whole = [&](int id) { if (id >= 0 && static_cast<size_t>(id) < count) now_[static_cast<size_t>(id)] = wanted_[static_cast<size_t>(id)] = kWhole; };
    const auto& registry = scene.registry();
    for (const auto [e, p] : registry.view<const ParticleEmitter>().each()) whole(p.textureId);
    for (const auto [e, u] : registry.view<const UiElement>().each()) whole(u.imageId);
    for (const auto [e, t] : registry.view<const Terrain>().each()) {
        for (const TerrainLayer& l : t.layers) for (const int id : {l.colorMap.id, l.normalMap.id, l.metallicRoughnessMap.id}) whole(id);
        for (const TerrainPlant& p : t.plants) {
            if (p.kind != TerrainPlant::Kind::Model || p.modelId < 0) continue;
            for (const Material& m : MeshLibrary::get(p.modelId).materials) for (const int id : {m.baseColorMap, m.metallicRoughnessMap, m.normalMap, m.occlusionMap, m.emissiveMap}) whole(id);
        }
    }
}

void TextureSizes::end() {
    for (size_t i = 0; i < now_.size(); ++i) wanted_[i] = now_[i] > 0.0f ? now_[i] : kWhole;
}

void TextureSizes::look(const Scene& scene, const WorldTransforms& world, std::span<const View> views, bool everything) {
    const auto most = [&](const glm::vec3& place, float radius) {  // pixels of something of size 1 there, in the view that shows it the largest
        float pixels = 0.0f;
        for (const View& v : views) pixels = std::max(pixels, v.at(place, radius));
        return pixels;
    };
    if (shapes_.empty()) {
        for (int i = 0; i < kPrimitiveCount; ++i) {
            const MeshData& m = primitiveMesh(static_cast<PrimitiveType>(i));
            shapes_.push_back(stretch(m, 0, static_cast<uint32_t>(m.indices.size())));
        }
    }
    const auto&  registry = scene.registry();
    const auto*  meshes   = registry.storage<MeshRenderer>();
    const size_t count    = meshes ? meshes->size() : 0;
    everything |= glm::distance(views[0].eye, eye_) > 5.0f;  // it jumped
    eye_ = views[0].eye;
    if (everything || at_ == 0 || now_.size() != static_cast<size_t>(TextureLibrary::count())) begin(scene);
    if (at_ == 0) {
        for (const auto [e, decal, surface] : registry.view<const Decal, const Surface>().each()) {
            const WorldTransform& t     = world[e];
            const glm::vec3       scale = glm::abs(t.scale);
            const float           pixels = kAhead * most(t.position, glm::length(scale) * 0.5f);
            for (const auto* map : surface.maps()) need(map->id, glm::vec2(scale) * pixels / std::max(std::abs(surface.tiling), 1e-3f));
        }
    }
    const size_t end = everything ? count : std::min(count, at_ + std::max(kPerFrame, count / 16));
    for (; at_ < end; ++at_) {
        const entt::entity e = meshes->data()[at_];
        if (e == entt::tombstone) continue;
        const MeshRenderer& mesh    = meshes->get(e);
        const Surface*      surface = scene.find<Surface>(e);
        const bool          own     = mesh.modelId < 0 || !mesh.hasMaterials() || (surface && !surface->imported);
        if (own && (!surface || std::ranges::all_of(surface->maps(), [](const auto* m) { return m->id < 0; }))) continue;
        const WorldTransform& t      = world[e];
        const glm::vec3       scale  = glm::abs(t.scale);
        const float           largest = std::max({scale.x, scale.y, scale.z});
        const AnimationPose*  pose   = scene.find<AnimationPose>(e);
        const float           radius = pose && pose->fits(mesh) ? pose->radius * largest : glm::length((mesh.modelId >= 0 ? MeshLibrary::get(mesh.modelId).halfExtents : glm::vec3(0.5f)) * scale);
        const float           pixels = kAhead * largest * most(t.position, radius);
        if (own) {
            const glm::vec2 p = (mesh.modelId < 0 ? shapes_[static_cast<size_t>(mesh.shape)] : model(mesh.modelId).stretch[0]) * pixels / std::max(std::abs(surface->tiling), 1e-3f);
            for (const auto* map : surface->maps()) need(map->id, p);
            continue;
        }
        const MeshLibrary::Asset& asset = MeshLibrary::get(mesh.modelId);
        const Model&              m     = model(mesh.modelId);
        for (size_t i = 0; i < asset.data.parts.size(); ++i) {
            const Material& a = asset.materials[static_cast<size_t>(asset.data.parts[i].material)];
            for (const int id : {a.baseColorMap, a.metallicRoughnessMap, a.normalMap, a.occlusionMap, a.emissiveMap}) need(id, m.stretch[i + 1] * pixels);
        }
    }
    if (at_ < count) return;
    this->end();
    at_ = 0;
}
