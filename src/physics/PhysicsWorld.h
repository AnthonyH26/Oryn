#pragma once

#include <glm/glm.hpp>

#include <memory>

class Scene;

struct PlayerInput {
    glm::vec3 move{0.0f};    // desired horizontal direction, length <= 1
    bool      jump = false;  // pressed this frame
};

// Rigid-body simulation (Jolt) of a scene while it is playing. Bodies are created from the scene's
// entities on construction; entities must not be added or removed while the world exists.
class PhysicsWorld {
public:
    explicit PhysicsWorld(const Scene& scene);
    ~PhysicsWorld();

    // Advances in fixed steps and writes interpolated transforms back to the scene.
    void update(Scene& scene, float deltaSeconds, const PlayerInput& input);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
