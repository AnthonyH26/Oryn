#include "scene/Components.h"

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
        detail = 0.0f;
    }
}

void GameCamera::setMode(Mode m) {
    static const glm::vec3 kOffsets[] = {{0, 0, 0}, {0, 4, 7}, {0, 0.4f, 0}, {0, 0.6f, 0}};
    mode   = m;
    offset = kOffsets[static_cast<int>(m)];
}

const MeshData& MeshRenderer::mesh() const { return modelId >= 0 ? MeshLibrary::get(modelId).data : primitiveMesh(shape); }

void MeshRenderer::setShape(PrimitiveType type) { *this = {type, {}, -1}; }

void MeshRenderer::setBlock(const BuildingBlock& b) { *this = {PrimitiveType::Cube, {}, MeshLibrary::load(b), b}; }

bool MeshRenderer::hasMaterials() const { return modelId >= 0 && !MeshLibrary::get(modelId).materials.empty(); }

Surface defaultSurface(const MeshRenderer* mesh) {
    Surface s;
    s.imported = mesh && mesh->hasMaterials();
    if (s.imported) s.color = glm::vec3(1.0f);
    return s;
}

const char* textureSlotName(TextureSlot slot) {
    static const char* const kNames[] = {"colour", "normal", "metallic/roughness"};
    return kNames[static_cast<int>(slot)];
}

const Surface::TextureRef& textureRef(const Surface& s, TextureSlot slot) {
    return slot == TextureSlot::Color ? s.colorMap : slot == TextureSlot::Normal ? s.normalMap : s.metallicRoughnessMap;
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
    return TextureSlot::Color;
}

bool assignTexture(Surface& s, TextureSlot slot, const std::string& path, std::string& error) {
    Surface::TextureRef& ref = textureRef(s, slot);
    if (path.empty()) {
        ref = {};
        return true;
    }
    const std::string full = files::normalized(path);
    const int         id   = TextureLibrary::load(full, slot == TextureSlot::Color, error);
    if (id < 0) return false;
    if (ref.path.empty() && slot == TextureSlot::Color) s.color = glm::vec3(1.0f);
    if (ref.path.empty() && slot == TextureSlot::MetallicRoughness) s.roughness = s.metallic = 1.0f;
    if (slot == TextureSlot::Color) s.gradient = false;
    ref        = {full, id};
    s.imported = false;
    return true;
}
