#pragma once

#include "scene/Scene.h"

#include <cstdint>
#include <vector>

// The world transforms of all entities at one moment, for systems that need most of them. For a few, Scene::world() is
// simpler. They are worked out on all cores: first the entities without a parent, then their children, and so on.
class WorldTransforms {
public:
    void update(const Scene& scene);  // always the same scene

    const WorldTransform& operator[](entt::entity e) const { return world_[entt::to_entity(e)]; }

private:
    struct Node {
        entt::entity entity, parent;
    };
    std::vector<std::vector<Node>> levels_;  // by the number of ancestors
    uint64_t                       structure_ = 0;  // Scene::structure() that levels_ are for
    std::vector<WorldTransform>    world_;
};
