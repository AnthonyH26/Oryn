#pragma once

#include "render/DebugLine.h"
#include "scene/Scene.h"

#include <map>
#include <memory>
#include <vector>

class PhysicsWorld;

// Draws the real shapes of everything that collides: those that PhysicsWorld uses, or will use once the game runs.
class BodyOutlines {
public:
    BodyOutlines();
    ~BodyOutlines();

    // Of all bodies, trigger areas and players in the picture, or only of one entity. `playing` may be null.
    void collect(const Scene& scene, const PhysicsWorld* playing, const glm::mat4& viewProj, std::vector<DebugLine>& lines, entt::entity only = entt::null);

    static constexpr size_t kMaxLines = 400'000;  // beyond that, shapes are shown as boxes, and then not at all

    // By what a body does. sRGB.
    static constexpr glm::vec3 kStatic{0.36f, 0.86f, 0.50f}, kDynamic{1.0f, 0.62f, 0.22f}, kTrigger{0.95f, 0.86f, 0.25f}, kPlayer{0.32f, 0.80f, 1.0f};

private:
    struct Cache;
    std::unique_ptr<Cache> cache_;
};
