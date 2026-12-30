#pragma once

// What editors do with several entities: copying them to other scenes, changing them together, lining them up, and telling what a step has changed.

#include "scene/Scene.h"

#include <glm/glm.hpp>

#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct WorldBox;
class SceneSnapshot;

namespace editing {

// Entities with everything beneath them, for this or another scene. The topmost ones have no parent, and their places are those in the world.
struct Copied {
    std::vector<EntityData>         entities;  // parents first
    std::map<EntityId, std::string> others;    // the names of what they refer to outside of the copy
};
Copied copy(const Scene& scene, std::span<const entt::entity> tops);
// As text for the clipboard, with complete paths of files. The shape of terrains isn't part of it. Nothing if it is some other text.
std::string           toText(const Copied& c);
std::optional<Copied> fromText(const std::string& text, std::string& problem);
// Adds them where they were in the world, and selects them. If the same thing stands there already, beside it. References to others
// stay if those are in this scene. Returns the topmost ones.
std::vector<entt::entity> paste(Scene& scene, const Copied& c, entt::entity parent = entt::null);

// Puts them beneath a new entity in their middle, which is then selected. They stay where they are. Null if there are none.
entt::entity group(Scene& scene, std::span<const entt::entity> tops);

// Does the same to others that has been done to one of them, value by value: what has not changed stays different. Components that
// the others don't have are left out, unless one was added. Names, parents and prefabs stay. Returns how many were changed.
size_t spread(Scene& scene, const EntityData& before, const EntityData& after, std::span<const entt::entity> others);

// What has happened between the two, in a few words: "Moved Cube".
std::string whatChanged(const SceneSnapshot& before, const SceneSnapshot& after);

// Moves a box a little so that its sides or its middle are level with those of others.
struct Guide {
    int       axis = 0;
    float     at   = 0.0f;  // where on this axis
    glm::vec3 low{0.0f}, high{0.0f};  // around both
};
struct LineUp {
    glm::vec3          by{0.0f};
    std::vector<Guide> guides;
};
LineUp lineUp(const WorldBox& box, std::span<const WorldBox> others, const glm::bvec3& axes, float reach);

}  // namespace editing
