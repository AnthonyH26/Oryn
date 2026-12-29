#pragma once

// Where things are in the world, and putting them on or beside each other. For the editor, agents and checks.

#include "scene/Scene.h"

#include <glm/glm.hpp>

#include <optional>
#include <vector>

class PhysicsWorld;

struct WorldBox {  // along the axes of the world
    glm::vec3 low{0.0f}, high{0.0f};

    glm::vec3 size() const { return high - low; }
    glm::vec3 centre() const { return (low + high) * 0.5f; }
    void      add(const WorldBox& o) { low = glm::min(low, o.low), high = glm::max(high, o.high); }
    float     distance(const glm::vec3& p) const { return glm::distance(p, glm::clamp(p, low, high)); }  // 0 inside

    bool operator==(const WorldBox&) const = default;
};

namespace placement {

// The space that an entity takes up, or with everything beneath it: of what can be seen or collides. Nothing for lights and the like.
// Models count in their default pose.
std::optional<WorldBox> box(const Scene& scene, entt::entity e, bool whole = true);

// A ball around all of it, for a camera that is to show it: x, y, z, radius. Things without a size get a small one.
glm::vec4 sphere(const Scene& scene, entt::entity e);

// Moves an entity, with everything beneath it, in the world.
void move(Scene& scene, entt::entity e, const glm::vec3& by);

struct Below {
    entt::entity entity = entt::null;  // null: the floor
    float        gap    = 0.0f;        // metres down to it; negative: it reaches so far into it
};
// What it would come to rest on if it went straight down: whatever can carry it, except itself.
std::optional<Below> below(const Scene& scene, const PhysicsWorld& bodies, entt::entity e);
std::optional<Below> drop(Scene& scene, const PhysicsWorld& bodies, entt::entity e);  // and puts it there

// Puts it flush with a side of another one's box: axis 0 to 2, on the higher or lower side. `centre`: in the middle of that side;
// beside something, both then stand equally low.
void beside(Scene& scene, entt::entity e, entt::entity other, int axis, bool higher, float gap, bool centre);

constexpr size_t kMostCopies = 1000;
// Copies of the entity in a grid that starts with it: so many along each axis of the world, so far apart. Returns only the copies.
// A distance of 0 along an axis means side by side.
std::vector<entt::entity> repeat(Scene& scene, entt::entity e, const glm::ivec3& count, glm::vec3 distance);

}  // namespace placement
