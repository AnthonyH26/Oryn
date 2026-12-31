#pragma once

// Makes everything with a Navigator walk where it is told to: finds the way, follows it, and keeps out of the way of others.
// It only decides on a direction; the physics move the character.

#include "navigation/NavMesh.h"
#include "physics/PhysicsWorld.h"

#include <map>
#include <unordered_map>
#include <memory>
#include <span>
#include <vector>

class dtObstacleAvoidanceQuery;

class Navigators {
public:
    Navigators();
    ~Navigators();

    struct Arrival {
        EntityId entity  = 0;
        bool     reached = true;  // false: there is no way there, and it is as near as it can be
    };

    // The ground, up to date.
    const NavMesh& ground(const Scene& scene);
    void           sceneChanged() { changed_ = true; }  // something was added, removed or moved

    // `goal` is a place on the ground, or above it. False if there is no way there; then it goes as near as it can.
    bool goTo(const Scene& scene, const PhysicsWorld& physics, entt::entity e, const glm::vec3& goal);
    void stop(EntityId id);
    // Who is on the way to where, and back again.
    nlohmann::ordered_json save() const;
    void                   restore(const Scene& scene, const PhysicsWorld& physics, const nlohmann::ordered_json& saved);
    // Where it is going; nothing if it stands.
    std::optional<glm::vec3> goal(EntityId id) const;
    std::vector<glm::vec3>   way(EntityId id) const;  // the corners that are left

    // Decides for this frame. Those who have come to their goals are added to `arrived`.
    void update(const Scene& scene, const PhysicsWorld& physics, float deltaSeconds, CharacterMoves& moves, std::vector<Arrival>& arrived);

private:
    struct State {
        glm::vec3              goal{0.0f};
        std::vector<glm::vec3> path;
        size_t                 next = 1;  // in path
        bool                   moving = false, complete = false, waits = false, reached = true;  // waits: has come to its target, and waits for it to move away
        float                  age   = 0.0f;  // of the path, in seconds
        float                  stuck = 0.0f;
        int                    tries = 0;
        glm::vec3              intent{0.0f}, wished{0.0f};  // velocities, before and after avoiding others
    };
    struct Walker {
        entt::entity     entity;
        const Navigator* navigator;  // null: a player
        glm::vec3        feet, velocity;
    };
    void      renew(const Scene& scene, std::span<const glm::vec3> near);  // a part of what has changed: first what is near these places
    using Cells = std::unordered_map<int64_t, std::vector<uint32_t>>;  // of walkers, to find those who are near
    bool      find(State& s, const glm::vec3& feet);
    // Changes nothing, so that many can ask at once.
    glm::vec3 avoid(const Scene& scene, const std::vector<Walker>& walkers, const Cells& cells, const Walker& w, const glm::vec3& wished, entt::entity except) const;

    NavMesh                                   mesh_;
    bool                                      changed_ = true;
    bool                                      renewed_ = false;  // since everybody has looked for a new way
    float                                     sinceUpdate_ = 1e9f;
    std::map<EntityId, State>                 states_;
};
