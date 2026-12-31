#include "scene/Components.h"

#include "scene/AssetUse.h"

#include "render/MeshLibrary.h"
#include "render/TextureLibrary.h"

#include <algorithm>
#include <cctype>
#include <cmath>

glm::mat4 Transform::matrix() const { return WorldTransform(*this).matrix(); }

void Transform::setFromMatrix(const glm::mat4& m) {
    position = glm::vec3(m[3]);
    scale    = {glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2]))};
    const glm::vec3 s = glm::max(scale, glm::vec3(1e-12f)), x = glm::vec3(m[0]) / s.x, y = glm::vec3(m[1]) / s.y, z = glm::vec3(m[2]) / s.z;
    rotation = glm::degrees(glm::vec3(std::atan2(y.z, z.z), std::atan2(-x.z, std::sqrt(y.z * y.z + z.z * z.z)), std::atan2(x.y, x.x)));
}

glm::quat Transform::orientation() const {
    const glm::vec3 half = glm::radians(rotation) * 0.5f, s = glm::sin(half), c = glm::cos(half);
    return glm::quat(c.z, 0, 0, s.z) * glm::quat(c.y, 0, s.y, 0) * glm::quat(c.x, s.x, 0, 0);
}

glm::vec3 Transform::forward() const { return -glm::normalize(glm::vec3(matrix()[2])); }

glm::mat4 WorldTransform::matrix() const {
    glm::mat4 m = glm::mat4_cast(rotation);
    for (int i = 0; i < 3; ++i) m[i] *= scale[i];
    m[3] = glm::vec4(position, 1.0f);
    return m;
}

WorldTransform WorldTransform::operator*(const WorldTransform& local) const {
    return {position + rotation * (scale * local.position), glm::normalize(rotation * local.rotation), scale * local.scale};
}

WorldTransform WorldTransform::toLocal(const WorldTransform& world) const {
    const glm::quat inverse = glm::conjugate(rotation);
    return {inverse * (world.position - position) / scale, glm::normalize(inverse * world.rotation), world.scale / scale};
}

Transform WorldTransform::asTransform() const {
    Transform t;
    t.setFromMatrix(glm::mat4_cast(rotation));
    for (int i = 0; i < 3; ++i) if (std::abs(t.rotation[i]) < 1e-4f) t.rotation[i] = 0.0f;  // rounding errors, shown as -0.0
    t.position = position;
    t.scale    = scale;
    return t;
}

void UiElement::setKind(Kind k) {
    const UiElement old = *this;
    *this     = UiElement{};
    kind      = k;
    visible   = old.visible, enabled = old.enabled, order = old.order;
    anchor    = old.anchor, offset = old.offset, stretch = old.stretch;
    text      = old.text, image = old.image, imageId = old.imageId;
    font      = old.font, fontId = old.fontId;
    value     = old.value, min = old.min, max = old.max, step = old.step;
    if (k == Kind::Panel) return;
    layout  = Layout::Free;
    padding = 0.0f;
    radius  = 0.0f;
    switch (k) {
        case Kind::Text: opacity = 0.0f; break;
        case Kind::Picture: color = glm::vec3(1.0f), opacity = 1.0f; break;
        case Kind::Button: size = {320.0f, 72.0f}, padding = 12.0f, radius = 12.0f, color = {0.23f, 0.51f, 0.96f}, opacity = 1.0f; break;
        case Kind::Slider: size = {320.0f, 36.0f}, radius = 8.0f, color = glm::vec3(0.35f, 0.38f, 0.45f), opacity = 1.0f; break;
        case Kind::Toggle: align = Align::Left, color = glm::vec3(0.35f, 0.38f, 0.45f), opacity = 1.0f; break;
        case Kind::Field: size = {420.0f, 64.0f}, padding = 14.0f, radius = 10.0f, align = Align::Left, color = {0.16f, 0.18f, 0.24f}, opacity = 1.0f; break;
        case Kind::Bar: size = {320.0f, 32.0f}, padding = 4.0f, radius = 10.0f, fontSize = 20.0f, fillColor = {0.30f, 0.78f, 0.42f}; break;
        default: break;
    }
}

void ParticleEmitter::setEffect(Effect e) {
    const ParticleEmitter old = *this;
    *this    = ParticleEmitter{};
    effect   = e;
    active   = old.active;
    texture  = old.texture, textureId = old.textureId;
    attached = old.attached;
    if (e == Effect::Smoke) {
        rate = 14.0f, lifetime = 5.0f, variation = 0.35f, area = {0.3f, 0.05f, 0.3f}, speed = 0.9f, spread = 30.0f, gravity = -0.02f, drag = 0.35f, turbulence = 0.35f;
        size = 0.5f, endSize = 2.4f, spin = 25.0f, color = glm::vec3(0.42f), endColor = glm::vec3(0.62f), opacity = 0.5f, fadeIn = 0.15f, brightness = 1.0f;
        additive = false, lit = true, detail = 0.8f;
    } else if (e == Effect::Sparks) {
        rate = 80.0f, warm = false, lifetime = 1.0f, variation = 0.6f, area = glm::vec3(0.0f), speed = 5.0f, spread = 80.0f, gravity = 1.0f, drag = 0.3f, turbulence = 0.0f;
        size = 0.03f, endSize = 0.015f, stretch = 0.03f, spin = 0.0f, color = {1.0f, 0.85f, 0.5f}, endColor = {1.0f, 0.35f, 0.05f}, opacity = 1.0f, fadeIn = 0.0f, brightness = 2.5f;
        detail = 0.0f, hit = Hit::Bounce;
    }
}

void GameCamera::setMode(Mode m) {
    static const glm::vec3 kOffsets[] = {{0, 0, 0}, {0, 4, 7}, {0, 0.4f, 0}, {0, 0.6f, 0}};
    mode   = m;
    offset = kOffsets[static_cast<int>(m)];
}

const MeshData& MeshRenderer::mesh() const { return modelId >= 0 ? MeshLibrary::get(modelId).data : primitiveMesh(shape); }

void MeshRenderer::setShape(PrimitiveType type) { *this = {type, {}, -1, {}, shadows}; }

void MeshRenderer::setBlock(const BuildingBlock& b) { *this = {PrimitiveType::Cube, {}, MeshLibrary::load(b), b, shadows}; }

bool MeshRenderer::hasMaterials() const { return modelId >= 0 && !MeshLibrary::get(modelId).materials.empty(); }

Surface defaultSurface(const MeshRenderer* mesh) {
    Surface s;
    s.imported = mesh && mesh->hasMaterials();
    if (s.imported) s.color = glm::vec3(1.0f);
    return s;
}

const char* textureSlotName(TextureSlot slot) {
    static const char* const kNames[] = {"colour", "normal", "metallic/roughness", "occlusion", "glow"};
    return kNames[static_cast<int>(slot)];
}

const Surface::TextureRef& textureRef(const Surface& s, TextureSlot slot) {
    return *s.maps()[static_cast<size_t>(slot)];
}

Surface::TextureRef& textureRef(Surface& s, TextureSlot slot) {
    return const_cast<Surface::TextureRef&>(textureRef(static_cast<const Surface&>(s), slot));
}

TextureSlot guessTextureSlot(const std::string& path) {
    std::string name = files::toUtf8(files::toPath(path).stem());
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    auto has     = [&](const char* part) { return name.find(part) != std::string::npos; };
    auto endsIn  = [&](const char* part) { return name.ends_with(part); };
    if (has("normal") || has("nrm") || endsIn("_n") || endsIn("_nor") || endsIn("_norm")) return TextureSlot::Normal;
    if (has("rough") || has("metal") || endsIn("_orm") || endsIn("_mr") || endsIn("_arm")) return TextureSlot::MetallicRoughness;
    if (has("occlusion") || endsIn("_ao")) return TextureSlot::Occlusion;
    if (has("emissi") || endsIn("_glow")) return TextureSlot::Emissive;
    return TextureSlot::Color;
}

const Surface::TextureRef& textureRef(const TerrainLayer& l, TextureSlot slot) {
    return slot == TextureSlot::Color ? l.colorMap : slot == TextureSlot::Normal ? l.normalMap : l.metallicRoughnessMap;
}

bool assignTexture(TerrainLayer& l, TextureSlot slot, const std::string& path, std::string& error) {
    Surface s;
    s.color = l.color, s.roughness = l.roughness, s.metallic = l.metallic;
    s.colorMap = l.colorMap, s.normalMap = l.normalMap, s.metallicRoughnessMap = l.metallicRoughnessMap;
    if (!assignTexture(s, slot, path, error)) return false;
    l.color = s.color, l.roughness = s.roughness, l.metallic = s.metallic;
    l.colorMap = s.colorMap, l.normalMap = s.normalMap, l.metallicRoughnessMap = s.metallicRoughnessMap;
    return true;
}

const char* TerrainPlant::kindName(Kind kind) {
    static const char* const kNames[] = {"grass", "tree", "conifer", "bush", "rock", "model"};
    return kNames[static_cast<size_t>(kind)];
}

void TerrainPlant::setKind(Kind k) {
    const std::string on = layer;
    *this = {};
    kind = k, layer = on;
    name = kindName(k);
    name[0] = static_cast<char>(name[0] - 'a' + 'A');
    switch (k) {
        case Kind::Tree: amount = 0.4f, height = 8.0f, variation = 0.3f, color = {0.36f, 0.50f, 0.20f}, maxSlope = 28.0f, patches = 0.6f, distance = 700.0f, trunk = 0.25f; break;
        case Kind::Conifer: amount = 0.6f, height = 12.0f, variation = 0.35f, color = {0.22f, 0.38f, 0.22f}, maxSlope = 38.0f, patches = 0.6f, distance = 700.0f, trunk = 0.25f; break;
        case Kind::Bush: amount = 1.5f, height = 1.1f, variation = 0.4f, color = {0.34f, 0.46f, 0.20f}, patches = 0.6f, distance = 180.0f; break;
        case Kind::Rock: amount = 0.5f, height = 0.8f, variation = 0.7f, color = {0.50f, 0.48f, 0.45f}, maxSlope = 45.0f, wind = 0.0f, distance = 250.0f, trunk = 0.5f; break;
        case Kind::Model: amount = 0.5f, height = 0.0f, variation = 0.2f, color = glm::vec3(1.0f), wind = 0.0f, distance = 400.0f; break;
        default: break;
    }
}

std::vector<TerrainLayer> Terrain::standardLayers() {
    std::vector<TerrainLayer> l(4);
    l[0].name = "Grass", l[0].color = {0.33f, 0.45f, 0.19f};
    l[1].name = "Rock", l[1].color = {0.47f, 0.45f, 0.42f}, l[1].roughness = 0.85f, l[1].variation = 0.6f;
    l[2].name = "Earth", l[2].color = {0.37f, 0.31f, 0.23f};
    l[3].name = "Sand", l[3].color = {0.76f, 0.67f, 0.48f}, l[3].variation = 0.2f;
    return l;
}

namespace {
glm::vec3 within(const WorldTransform& at, const glm::vec3& p) { return glm::conjugate(at.rotation) * (p - at.position) / at.scale; }
}  // namespace

std::optional<float> Terrain::heightAt(const WorldTransform& at, const glm::vec3& point) const {
    const glm::vec3 p = within(at, point);
    if (!ground->contains({p.x, p.z})) return std::nullopt;
    return (at.position + at.rotation * (at.scale * glm::vec3(p.x, ground->heightAt({p.x, p.z}), p.z))).y;
}

int Terrain::layerAt(const WorldTransform& at, const glm::vec3& point) const {
    const glm::vec3 p = within(at, point);
    if (!ground->contains({p.x, p.z})) return -1;
    const auto w = ground->weightsAt({p.x, p.z});
    return std::min(static_cast<int>(std::max_element(w.begin(), w.end()) - w.begin()), static_cast<int>(layers.size()) - 1);
}

glm::vec4 Terrain::sphere(const WorldTransform& at) const {
    const float     low = ground->low(), high = ground->high();
    const glm::vec3 half(ground->size() * 0.5f, (high - low) * 0.5f, ground->size() * 0.5f);
    return {at.position + at.rotation * (at.scale * glm::vec3(0.0f, (low + high) * 0.5f, 0.0f)), glm::length(half * at.scale)};
}

std::optional<float> Terrain::raycast(const WorldTransform& at, const glm::vec3& origin, const glm::vec3& direction, float farthest) const {
    return ground->raycast(within(at, origin), glm::conjugate(at.rotation) * direction / at.scale, farthest);
}

bool assignTexture(Surface& s, TextureSlot slot, const std::string& path, std::string& error) {
    Surface::TextureRef& ref = textureRef(s, slot);
    if (path.empty()) {
        ref = {};
        return true;
    }
    const std::string full = files::normalized(path);
    const int         id   = assets::Later::now() ? -1 : TextureLibrary::load(full, isColor(slot), error);
    if (id < 0 && !assets::Later::now()) return false;
    if (ref.path.empty() && slot == TextureSlot::Color) s.color = glm::vec3(1.0f);
    if (ref.path.empty() && slot == TextureSlot::MetallicRoughness) s.roughness = s.metallic = 1.0f;
    if (ref.path.empty() && slot == TextureSlot::Emissive && s.emissive == 0.0f) s.emissive = 1.0f;
    if (slot == TextureSlot::Color) s.gradient = false;
    ref        = {full, id};
    s.imported = false;
    return true;
}
