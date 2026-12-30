#pragma once

// The collision shapes of entities, which PhysicsWorld, NavMesh and BodyOutlines share. Only for these, as it shows Jolt.

#include "scene/Scene.h"

#include <Jolt/Jolt.h>  // must come before other Jolt headers

#include <Jolt/Physics/Collision/Shape/Shape.h>

#include <memory>
#include <tuple>
#include <vector>

namespace shapes {

// What it is for: the surface of something that doesn't move, a body or trigger area, or somebody who walks and looks like it.
enum class Use { Surface, Solid, Figure };

void startJolt();  // before anything else; can be called again and again

// Whether it walks: a player, or somebody with a Navigator.
bool walks(const Scene& scene, entt::entity e);
bool isTrigger(const Scene& scene, entt::entity e);
Use  useOf(const Scene& scene, entt::entity e, const glm::vec3& scale);

// Two entities with the same key have the same shape.
using Key = std::tuple<int, int, Use, float, float, float, int, int, float, float, float, float, float, float, uint64_t>;
Key                  keyOf(const MeshRenderer* mesh, const RigidBody* body, const glm::vec3& scale, Use use, const Terrain* land = nullptr);
// The shape of a ground and what it was made of. When something is dug in a game, only that part of it is made again.
struct Ground {
    std::vector<std::shared_ptr<const TerrainData::Heights>> tiles;
    float                                                    spacing = 0.0f;
    glm::vec3                                                scale{0.0f};
    JPH::Ref<JPH::Shape>                                     field;
};
// `before`: of the same entity, kept from one call to the next.
JPH::Ref<JPH::Shape> make(const MeshRenderer* mesh, const RigidBody* body, const glm::vec3& scale, Use use, const Terrain* land = nullptr, Ground* before = nullptr);

// What is needed of a model to make its shape on another thread, while models come and go on the main thread.
struct Geometry {
    std::vector<glm::vec3> positions;
    std::vector<uint32_t>  indices;
    glm::vec3              half{0.5f};
};
Geometry             geometryOf(int modelId);
JPH::Ref<JPH::Shape> make(const Geometry& model, const glm::vec3& scale, bool moving);  // like the other one for a body with the shape of its mesh

struct Edge {
    glm::vec3 from, to;
};
// What to draw of it, relative to the entity: not those edges that lie within a flat surface.
std::vector<Edge> edgesOf(const JPH::Shape& shape);
// Three corners for each triangle, relative to the entity. For curved shapes, about right.
std::vector<glm::vec3> trianglesOf(const JPH::Shape& shape);

}  // namespace shapes
