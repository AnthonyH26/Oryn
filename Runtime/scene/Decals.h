#pragma once

#include "scene/Scene.h"

#include <optional>
#include <string>

// Pictures on surfaces, see Decal in Components.h. Its box is the unit cube of the entity; its +Z points away from the surface, and the picture is
// upright along its +Y.
namespace decals {

// Whether it moves during a game: bodies, characters, models with an animation, and what is attached to them.
bool moves(const Scene& scene, entt::entity e);
// The entity that a decal belongs to because it moves along with it, so that it covers only that one; null for all others.
entt::entity carrier(const Scene& scene, entt::entity decal);

// So that +Z points along `normal`. `up`: where the top of the picture is, as far as possible.
glm::quat facing(const glm::vec3& normal, const glm::vec3& up = {0.0f, 1.0f, 0.0f});

// A new one at a point of a surface, with a picture if a path is given; null if that cannot be used. `on`: what it is put on; if that moves, it
// is attached to it. `size`: of the longer side.
entt::entity put(Scene& scene, const glm::vec3& point, const glm::vec3& normal, const glm::vec3& up, entt::entity on, const std::string& picture, float size, std::string& error);

}  // namespace decals
