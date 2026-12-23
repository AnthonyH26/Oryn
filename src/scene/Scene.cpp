#include "scene/Scene.h"

#include "render/MeshLibrary.h"

#include <imgui.h>
#include <ImGuizmo.h>

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <filesystem>

namespace {

const glm::vec3 kPalette[] = {
    {0.91f, 0.36f, 0.32f}, {0.98f, 0.70f, 0.28f}, {0.45f, 0.80f, 0.42f}, {0.30f, 0.68f, 0.90f},
    {0.62f, 0.48f, 0.90f}, {0.95f, 0.52f, 0.74f}, {0.35f, 0.82f, 0.78f}, {0.85f, 0.85f, 0.82f},
};

}  // namespace

// Compose/decompose through ImGuizmo so the inspector values and the gizmo agree exactly.
glm::mat4 Entity::modelMatrix() const {
    glm::mat4 m(1.0f);
    ImGuizmo::RecomposeMatrixFromComponents(&position.x, &rotation.x, &scale.x, glm::value_ptr(m));
    return m;
}

void Entity::setFromMatrix(const glm::mat4& m) {
    ImGuizmo::DecomposeMatrixToComponents(glm::value_ptr(m), &position.x, &rotation.x, &scale.x);
}

const MeshData& Entity::mesh() const {
    return meshId >= 0 ? MeshLibrary::get(meshId).data : primitiveMesh(type);
}

glm::vec3 Environment::directionToSun() const {
    const float a = glm::radians(sunAzimuth), e = glm::radians(sunElevation);
    return {std::cos(e) * std::sin(a), std::sin(e), std::cos(e) * std::cos(a)};
}

// "Cube 1", "Cube 2", ...: the lowest number not used yet.
std::string Scene::uniqueName(const std::string& base) const {
    for (int n = 1;; ++n) {
        std::string name = base + " " + std::to_string(n);
        if (std::none_of(entities.begin(), entities.end(), [&](const Entity& e) { return e.name == name; })) return name;
    }
}

int Scene::insert(Entity e) {
    entities.push_back(std::move(e));
    selected = static_cast<int>(entities.size()) - 1;
    return selected;
}

int Scene::add(PrimitiveType type, const glm::vec3& position) {
    Entity e;
    e.type     = type;
    e.name     = uniqueName(primitiveName(type));
    e.position = position;
    e.color    = kPalette[colorIndex_++ % std::size(kPalette)];
    if (type == PrimitiveType::Plane) {
        e.scale = glm::vec3(4.0f, 1.0f, 4.0f);
        e.body  = BodyType::Static;
    }
    return insert(std::move(e));
}

int Scene::addLight(const glm::vec3& position) {
    Entity e;
    e.kind     = EntityKind::PointLight;
    e.name     = uniqueName("Light");
    e.position = position;
    e.color    = glm::vec3(1.0f, 0.86f, 0.68f);
    e.body     = BodyType::None;
    return insert(std::move(e));
}

int Scene::addPlayer(const glm::vec3& position) {
    Entity e;
    e.type     = PrimitiveType::Cylinder;
    e.name     = uniqueName("Player");
    e.position = position;
    e.scale    = glm::vec3(0.6f, 1.0f, 0.6f);
    e.color    = glm::vec3(0.30f, 0.68f, 0.90f);
    e.player   = true;
    return insert(std::move(e));
}

int Scene::addModel(int meshId, const glm::vec3& position) {
    const MeshLibrary::Asset& asset = MeshLibrary::get(meshId);
    Entity e;
    e.name     = uniqueName(MeshLibrary::toUtf8(MeshLibrary::toPath(asset.path).stem()));
    e.meshPath = asset.path;
    e.meshId   = meshId;
    // Library meshes are normalised to unit size; restore the authored size when it is sensible.
    const float size = asset.originalSize >= 0.1f && asset.originalSize <= 20.0f ? asset.originalSize : 1.0f;
    e.scale          = glm::vec3(size);
    e.position       = position + glm::vec3(0.0f, asset.halfExtents.y * size, 0.0f);
    return insert(std::move(e));
}

int Scene::duplicate(int index) {
    if (index < 0 || index >= static_cast<int>(entities.size())) return -1;
    Entity copy = entities[index];
    // Strip a trailing number so that "Cube 1" becomes "Cube 2", not "Cube 1 1".
    std::string  base = copy.name;
    const size_t end  = base.find_last_not_of("0123456789");
    if (end != std::string::npos && end > 0 && end + 1 < base.size() && base[end] == ' ') base.resize(end);
    copy.name = uniqueName(base);
    copy.position.x += 1.0f;
    entities.insert(entities.begin() + index + 1, copy);
    selected = index + 1;
    return selected;
}

void Scene::remove(int index) {
    if (index < 0 || index >= static_cast<int>(entities.size())) return;
    entities.erase(entities.begin() + index);
    if (selected == index) selected = -1;
    else if (selected > index) --selected;
}

void Scene::clear() {
    setState({}, -1);
    colorIndex_ = 0;
}

void Scene::setState(const SceneState& state, int selection) {
    static_cast<SceneState&>(*this) = state;
    selected = selection < static_cast<int>(entities.size()) ? selection : -1;
}

Entity* Scene::selectedEntity() {
    return (selected >= 0 && selected < static_cast<int>(entities.size())) ? &entities[selected] : nullptr;
}

const Entity* Scene::selectedEntity() const {
    return (selected >= 0 && selected < static_cast<int>(entities.size())) ? &entities[selected] : nullptr;
}
