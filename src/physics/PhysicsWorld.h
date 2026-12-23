#pragma once

#include "scene/Components.h"

#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>

#include <memory>
#include <optional>
#include <span>
#include <vector>

class Scene;

struct PlayerInput {
    glm::vec3 move{0.0f};    // desired horizontal direction, length <= 1
    bool      jump = false;  // pressed this frame
};

// Two bodies began or stopped touching. Entities are given by id, because they may be gone by now; 0 is the floor.
// Everything that is part of one body is reported as the entity that moves it.
struct Contact {
    bool      begins  = true;
    bool      trigger = false;  // `a` is a trigger area that `b` entered or left
    EntityId  a = 0, b = 0;
    glm::vec3 point{0.0f}, normal{0.0f};  // where they touched first, and the direction from a to b there
    float     speed = 0.0f;               // at which they approached each other, in m/s
};

struct RayHit {
    entt::entity entity;  // null for the floor
    glm::vec3    point{0.0f}, normal{0.0f};
    float        distance = 0.0f;
};

// Rigid-body simulation (Jolt) of a scene while it is playing. Bodies are created from the scene's entities. When these
// change during the game, it has to be told; see below.
class PhysicsWorld {
public:
    explicit PhysicsWorld(const Scene& scene);
    ~PhysicsWorld();

    // Advances in fixed steps and writes interpolated transforms back to the scene.
    void update(Scene& scene, float deltaSeconds, const PlayerInput& input);
    // What happened in the last update, in an order that does not depend on threads.
    const std::vector<Contact>& contacts() const;

    // After an entity was added, or its components, scale or parent changed: makes the bodies of it and of everything
    // beneath it again. They keep their velocity.
    void refresh(const Scene& scene, entt::entity e);
    // After its position or rotation changed, or that of its parent.
    void moved(const Scene& scene, entt::entity e);
    // Before an entity is destroyed, or gets another parent. Returns the entity whose body it was a part of, or null;
    // refresh() that one afterwards.
    entt::entity remove(const Scene& scene, entt::entity e);

    // Of the moving body that the entity belongs to. Nothing happens, or the result is 0, if there is none.
    glm::vec3 velocity(const Scene& scene, entt::entity e) const;
    glm::vec3 angularVelocity(const Scene& scene, entt::entity e) const;  // radians per second
    void      setVelocity(const Scene& scene, entt::entity e, const glm::vec3& v);
    void      setAngularVelocity(const Scene& scene, entt::entity e, const glm::vec3& v);
    void      applyImpulse(const Scene& scene, entt::entity e, const glm::vec3& impulse, const std::optional<glm::vec3>& point);

    // The first body on the way, except trigger areas and the body of `ignored`.
    std::optional<RayHit> raycast(const Scene& scene, const glm::vec3& origin, const glm::vec3& direction, float distance, entt::entity ignored) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
