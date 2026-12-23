#pragma once

#include "scene/Components.h"

#include <entt/entity/registry.hpp>

#include <glm/glm.hpp>

#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

struct Environment {
    float     sunAzimuth   = 52.0f;  // degrees
    float     sunElevation = 60.0f;
    glm::vec3 sunColor{1.0f, 0.985f, 0.965f};
    float     sunIntensity = 1.0f;
    float     ambient      = 1.0f;
    bool      shadows      = true;
    glm::vec3 background{0.105f, 0.11f, 0.125f};

    float gravity         = 9.81f;
    bool  groundCollision = true;  // invisible floor at y = 0

    float     exposure = 1.0f;  // brightness of the picture
    float     fog      = 0.0f;  // density per metre; 0 = none
    glm::vec3 fogColor{0.105f, 0.11f, 0.125f};  // sRGB

    bool operator==(const Environment&) const = default;

    glm::vec3 directionToSun() const;
};

// Everything that is saved, undone and restored after play mode, as a plain value.
struct SceneState {
    std::vector<EntityData> entities;
    Environment             environment;

    bool operator==(const SceneState&) const = default;
};

// The live scene: an EnTT registry with the components of Components.h, plus the order of the entities in the
// hierarchy and in files. Systems use registry() views. Create and destroy entities only through this class.
class Scene {
public:
    Environment  environment;
    entt::entity selected = entt::null;  // null or a live entity

    entt::registry&                  registry() { return registry_; }
    const entt::registry&            registry() const { return registry_; }
    const std::vector<entt::entity>& entities() const { return order_; }

    // Component of a live entity, or nullptr.
    template <typename C> C*       find(entt::entity e) { return registry_.try_get<C>(e); }
    template <typename C> const C* find(entt::entity e) const { return registry_.try_get<C>(e); }
    template <typename C> bool     has(entt::entity e) const { return registry_.all_of<C>(e); }

    std::string&       name(entt::entity e) { return registry_.get<Identity>(e).name; }
    const std::string& name(entt::entity e) const { return registry_.get<Identity>(e).name; }
    EntityId           id(entt::entity e) const { return registry_.get<Identity>(e).id; }
    entt::entity       findById(EntityId id) const;  // null if there is none
    Transform&         transform(entt::entity e) { return registry_.get<Transform>(e); }
    const Transform&   transform(entt::entity e) const { return registry_.get<Transform>(e); }

    // These select the new entity.
    entt::entity add(PrimitiveType type, const glm::vec3& position);
    entt::entity addLight(const glm::vec3& position, Light::Type type = Light::Type::Point);  // pointing down
    entt::entity addCamera(GameCamera::Mode mode, const Transform& transform);
    entt::entity addPlayer(const glm::vec3& position);
    entt::entity addModel(int modelId, const glm::vec3& position);
    entt::entity addEmpty(const glm::vec3& position);  // no components yet
    entt::entity duplicate(entt::entity e);            // null does nothing
    void         remove(entt::entity e);               // null does nothing
    void         clear();

    EntityData data(entt::entity e) const;
    void       setData(entt::entity e, const EntityData& data);  // keeps the id

    SceneState state() const;
    bool       matches(const SceneState& state) const;  // same as state() == state, without copying
    bool       matches(entt::entity e, const EntityData& data) const;
    // Replaces everything. Entities get new handles but keep their ids.
    void setState(const SceneState& state, EntityId selection);
    void rebuild(const Environment& env, size_t count, const std::function<const EntityData&(size_t)>& entity, EntityId selection);
    // Replaces everything by a scene from a file, whose ids are only used to resolve references.
    void     load(SceneState state);
    EntityId selectedId() const { return selected == entt::null ? 0 : id(selected); }

private:
    struct Identity {
        EntityId    id = 0;
        std::string name;
    };

    entt::entity insert(EntityData data, size_t at);
    entt::entity append(EntityData data) { return insert(std::move(data), order_.size()); }
    std::string  uniqueName(const std::string& base) const;

    entt::registry            registry_;
    std::vector<entt::entity> order_;
    std::unordered_map<EntityId, entt::entity> byId_;
    EntityId                  nextId_     = 1;
    int                       colorIndex_ = 0;
};
