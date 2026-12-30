#pragma once

#include "physics/PlayerMotion.h"
#include "physics/Probe.h"
#include "scene/Components.h"

#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>
#include <nlohmann/json_fwd.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

class Scene;
namespace JPH { class Shape; }

// What a character with a Navigator does, instead of what the player wants.
struct CharacterMove {
    glm::vec3 move{0.0f};  // horizontal, length <= 1
    float     speed = 0.0f, acceleration = 0.0f, turnSpeed = 0.0f;  // see Navigator
};
using CharacterMoves = std::unordered_map<entt::entity, CharacterMove>;

// The entity whose moving body `e` belongs to; null if it does not move. Everything beneath a moving body is part of
// that body, except for characters, which always have their own.
entt::entity moverOf(const Scene& scene, entt::entity e);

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
    // `saved` is what save() returned for the same scene; then everything goes on as it was.
    explicit PhysicsWorld(const Scene& scene, const nlohmann::ordered_json* saved = nullptr);
    ~PhysicsWorld();

    nlohmann::ordered_json save(const Scene& scene) const;

    // Advances in fixed steps and writes interpolated transforms back to the scene.
    // `beforeStep` is called with the time of a step before each one, when the transforms are those of the bodies now; it may change everything.
    void update(Scene& scene, float deltaSeconds, const PlayerInput& input, const CharacterMoves& moves = {}, const CharacterDrivers* drivers = nullptr,
                const std::function<void(float)>& beforeStep = {});
    // Of the character that the entity is, if it is one.
    std::optional<CharacterPlace> character(const Scene& scene, entt::entity e) const;
    // It was somewhere else some steps ago: does these again from there, and returns where each one led. What is shown glides there,
    // unless that is too far. Everything else stays where it is.
    std::vector<CharacterPlace> correct(const Scene& scene, entt::entity e, const CharacterPlace& at, std::span<const CharacterStep> again);
    // What happened in the last update, in an order that does not depend on threads.
    const std::vector<Contact>& contacts() const;

    // For what comes while the game runs: making the shape of a detailed model takes a while. The function can be called on any thread, and what it returns
    // on this one; then refresh() finds the shape. Nothing if that isn't worth it. `moving`: a dynamic body, or a part of one.
    using Ready = std::function<void(PhysicsWorld&)>;
    std::function<Ready()> prepare(const MeshRenderer& mesh, const RigidBody& body, const glm::vec3& scale, bool moving) const;
    void                   forgetShapes();  // those that no body has

    // After an entity was added, or its components, scale or parent changed: makes the bodies of it and of everything
    // beneath it again. They keep their velocity.
    void refresh(const Scene& scene, entt::entity e);
    // After its position or rotation changed, or that of its parent.
    // `smooth`: a RemoteEntity moves there within the next step, so that it pushes others instead of being put there.
    void moved(const Scene& scene, entt::entity e, bool smooth = false);
    // Before an entity is destroyed, or gets another parent. Returns the entity whose body it was a part of, or null;
    // refresh() that one afterwards.
    entt::entity remove(const Scene& scene, entt::entity e);

    // Of the moving body that the entity belongs to. Nothing happens, or the result is 0, if there is none.
    glm::vec3 velocity(const Scene& scene, entt::entity e) const;
    glm::vec3 angularVelocity(const Scene& scene, entt::entity e) const;  // radians per second
    void      setVelocity(const Scene& scene, entt::entity e, const glm::vec3& v);
    void      setAngularVelocity(const Scene& scene, entt::entity e, const glm::vec3& v);
    void      applyImpulse(const Scene& scene, entt::entity e, const glm::vec3& impulse, const std::optional<glm::vec3>& point);

    // After its Joint was added, changed or removed.
    void  jointChanged(const Scene& scene, entt::entity e);
    float jointPosition(const Scene& scene, entt::entity e) const;  // degrees or metres from the start; of springs, the length
    // Those that could not hold any longer in the last update. They no longer have an effect, but the components are still there.
    const std::vector<EntityId>& brokenJoints() const;

    // Whether the entity's body stands on something; for players, that is not too steep. True without a moving body.
    bool grounded(const Scene& scene, entt::entity e) const;
    // The lowest point of an entity's own body, in its middle; or its position, if it has none that moves.
    glm::vec3 feet(const Scene& scene, entt::entity e) const;
    // Of players. They stay down for as long as there is no room to stand up.
    bool  crouching(const Scene& scene, entt::entity e) const;
    const JPH::Shape* crouchedShape(const Scene& scene, entt::entity e) const;  // null unless they do; to draw it
    float lowered(const Scene& scene, entt::entity e) const;  // by how many metres the head is lower than usual; changes smoothly
    // Whether the entity has a moving body of its own, and makes that move by itself in the next steps: over the ground by
    // `by` metres, and around y. It still collides on the way. Safe to call for different entities at once.
    bool carried(entt::entity e) const;
    void push(entt::entity e, const glm::vec3& by, float turn);

    // The first body on the way, except trigger areas and the body of `ignored`. Only those in the given layers, if any.
    std::optional<RayHit> raycast(const Scene& scene, const glm::vec3& origin, const glm::vec3& direction, float distance, entt::entity ignored,
                                  std::span<const std::string> layers = {}) const;
    // The same with something that has a size. What it is in already counts, with the distance 0.
    std::optional<RayHit> sweep(const Scene& scene, const Probe& probe, const glm::vec3& origin, const glm::vec3& direction, float distance, entt::entity ignored,
                                std::span<const std::string> layers = {}) const;
    // Whose bodies are at this place, by their ids. Neither trigger areas nor the floor.
    std::vector<entt::entity> overlap(const Scene& scene, const Probe& probe, const glm::vec3& at, entt::entity ignored, std::span<const std::string> layers = {}) const;
    // How far a ball gets on the way from one point to another before it touches something that doesn't move, from 0 to 1.
    float clearance(const glm::vec3& from, const glm::vec3& to, float radius) const;

    // Where a moving body is inside of another one, deeper than this; for each pair the deepest place. Not where the two pass through each other.
    struct Overlap {
        entt::entity a = entt::null, b = entt::null;  // `a` moves; b is null for the floor
        float        depth = 0.0f;
    };
    std::vector<Overlap> overlaps(const Scene& scene, float depth) const;
    // The body that a ball at this place touches, if any; null is the floor. And whether an entity's body has another one within a distance.
    std::optional<entt::entity> touching(const Scene& scene, const glm::vec3& point, float radius) const;
    bool                        touched(const Scene& scene, entt::entity e, float distance) const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
