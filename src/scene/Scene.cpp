#include "scene/Scene.h"

#include "render/MeshLibrary.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace {

const glm::vec3 kPalette[] = {
    {0.91f, 0.36f, 0.32f}, {0.98f, 0.70f, 0.28f}, {0.45f, 0.80f, 0.42f}, {0.30f, 0.68f, 0.90f},
    {0.62f, 0.48f, 0.90f}, {0.95f, 0.52f, 0.74f}, {0.35f, 0.82f, 0.78f}, {0.85f, 0.85f, 0.82f},
};

}  // namespace

glm::vec3 Environment::directionToSun() const {
    const float a = glm::radians(sunAzimuth), e = glm::radians(sunElevation);
    return {std::cos(e) * std::sin(a), std::sin(e), std::cos(e) * std::cos(a)};
}

entt::entity Scene::findById(EntityId id) const {
    const auto it = std::find_if(order_.begin(), order_.end(), [&](entt::entity e) { return this->id(e) == id; });
    return it == order_.end() ? entt::entity{entt::null} : *it;
}

// "Cube 1", "Cube 2", ...: the lowest number not used yet.
std::string Scene::uniqueName(const std::string& base) const {
    for (int n = 1;; ++n) {
        std::string candidate = base + " " + std::to_string(n);
        if (std::none_of(order_.begin(), order_.end(), [&](entt::entity e) { return name(e) == candidate; })) return candidate;
    }
}

entt::entity Scene::insert(EntityData data, size_t at) {
    const entt::entity e = registry_.create();
    if (data.id == 0) data.id = nextId_;
    nextId_ = std::max(nextId_, data.id + 1);
    registry_.emplace<Identity>(e, data.id);
    registry_.emplace<Transform>(e);
    setData(e, data);
    order_.insert(order_.begin() + static_cast<std::ptrdiff_t>(at), e);
    selected = e;
    return e;
}

entt::entity Scene::add(PrimitiveType type, const glm::vec3& position) {
    EntityData d;
    d.name               = uniqueName(primitiveName(type));
    d.transform.position = position;
    d.get<MeshRenderer>().emplace().shape = type;
    d.get<Surface>().emplace().color      = kPalette[colorIndex_++ % std::size(kPalette)];
    d.get<RigidBody>().emplace();
    if (type == PrimitiveType::Plane) {
        d.transform.scale        = glm::vec3(4.0f, 1.0f, 4.0f);
        d.get<RigidBody>()->type = RigidBody::Type::Static;
    }
    return append(std::move(d));
}

entt::entity Scene::addLight(const glm::vec3& position, Light::Type type) {
    static const char* const kNames[] = {"Light", "Spot Light", "Directional Light"};
    EntityData               d;
    d.name               = uniqueName(kNames[static_cast<int>(type)]);
    d.transform.position = position;
    Light& light         = d.get<Light>().emplace();
    light.type           = type;
    if (type == Light::Type::Spot) d.transform.rotation = {-90.0f, 0.0f, 0.0f};
    if (type == Light::Type::Directional) {
        d.transform.rotation = {-50.0f, 30.0f, 0.0f};
        light.intensity      = 0.5f;
    }
    return append(std::move(d));
}

entt::entity Scene::addCamera(GameCamera::Mode mode, const Transform& transform) {
    EntityData d;
    d.name      = uniqueName("Camera");
    d.transform = transform;
    d.get<GameCamera>().emplace().setMode(mode);
    return append(std::move(d));
}

entt::entity Scene::addPlayer(const glm::vec3& position) {
    EntityData d;
    d.name               = uniqueName("Player");
    d.transform.position = position;
    d.transform.scale    = glm::vec3(0.6f, 1.0f, 0.6f);
    d.get<MeshRenderer>().emplace().shape = PrimitiveType::Cylinder;
    d.get<Surface>().emplace().color      = glm::vec3(0.30f, 0.68f, 0.90f);
    d.get<RigidBody>().emplace();
    d.get<PlayerController>().emplace();
    return append(std::move(d));
}

entt::entity Scene::addModel(int modelId, const glm::vec3& position) {
    const MeshLibrary::Asset& asset = MeshLibrary::get(modelId);
    EntityData                d;
    d.name                  = uniqueName(MeshLibrary::toUtf8(MeshLibrary::toPath(asset.path).stem()));
    d.get<MeshRenderer>()   = MeshRenderer{PrimitiveType::Cube, asset.path, modelId};
    d.get<Surface>()        = defaultSurface(&*d.get<MeshRenderer>());
    d.get<RigidBody>().emplace();
    // Library meshes are normalised to unit size; restore the authored size when it is sensible.
    const float size     = asset.originalSize >= 0.1f && asset.originalSize <= 20.0f ? asset.originalSize : 1.0f;
    d.transform.scale    = glm::vec3(size);
    d.transform.position = position + glm::vec3(0.0f, asset.halfExtents.y * size, 0.0f);
    return append(std::move(d));
}

entt::entity Scene::addEmpty(const glm::vec3& position) {
    EntityData d;
    d.name               = uniqueName("Entity");
    d.transform.position = position;
    return append(std::move(d));
}

entt::entity Scene::duplicate(entt::entity e) {
    const auto it = std::find(order_.begin(), order_.end(), e);
    if (it == order_.end()) return entt::null;
    EntityData copy = data(e);
    copy.id         = 0;
    // Strip a trailing number so that "Cube 1" becomes "Cube 2", not "Cube 1 1".
    std::string  base = copy.name;
    const size_t end  = base.find_last_not_of("0123456789");
    if (end != std::string::npos && end > 0 && end + 1 < base.size() && base[end] == ' ') base.resize(end);
    copy.name = uniqueName(base);
    copy.transform.position.x += 1.0f;
    return insert(std::move(copy), static_cast<size_t>(it - order_.begin()) + 1);
}

void Scene::remove(entt::entity e) {
    const auto it = std::find(order_.begin(), order_.end(), e);
    if (it == order_.end()) return;
    order_.erase(it);
    registry_.destroy(e);
    if (selected == e) selected = entt::null;
}

void Scene::clear() {
    setState({}, 0);
    colorIndex_ = 0;
}

EntityData Scene::data(entt::entity e) const {
    EntityData d{id(e), name(e), transform(e), {}};
    Components::forEach([&]<typename C>() {
        if (const C* c = find<C>(e)) d.get<C>() = *c;
    });
    return d;
}

void Scene::setData(entt::entity e, const EntityData& data) {
    name(e)      = data.name;
    transform(e) = data.transform;
    Components::forEach([&]<typename C>() {
        if (const auto& c = data.get<C>()) registry_.emplace_or_replace<C>(e, *c);
        else registry_.remove<C>(e);
    });
}

SceneState Scene::state() const {
    SceneState s;
    s.environment = environment;
    s.entities.reserve(order_.size());
    for (entt::entity e : order_) s.entities.push_back(data(e));
    return s;
}

bool Scene::matches(const SceneState& state) const {
    if (order_.size() != state.entities.size() || !(environment == state.environment)) return false;
    for (size_t i = 0; i < order_.size(); ++i) {
        const entt::entity e    = order_[i];
        const EntityData&  d    = state.entities[i];
        bool               same = id(e) == d.id && name(e) == d.name && transform(e) == d.transform;
        Components::forEach([&]<typename C>() {
            const C*    live  = find<C>(e);
            const auto& saved = d.get<C>();
            same              = same && (live != nullptr) == saved.has_value() && (!live || *live == *saved);
        });
        if (!same) return false;
    }
    return true;
}

void Scene::load(SceneState state) {
    std::unordered_map<EntityId, EntityId> fresh;
    for (EntityData& d : state.entities) {
        const EntityId id = nextId_++;
        if (d.id) fresh.emplace(d.id, id);
        d.id = id;
    }
    for (EntityData& d : state.entities) {
        auto& camera = d.get<GameCamera>();
        if (!camera || !camera->target) continue;
        const auto it  = fresh.find(camera->target);
        camera->target = it == fresh.end() ? 0 : it->second;
    }
    setState(state, 0);
}

void Scene::setState(const SceneState& state, EntityId selection) {
    registry_.clear();
    order_.clear();
    environment = state.environment;
    for (const EntityData& d : state.entities) append(d);
    selected = selection ? findById(selection) : entt::entity{entt::null};
}
