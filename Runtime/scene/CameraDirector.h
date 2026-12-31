#pragma once

#include "scene/Camera.h"
#include "scene/Scene.h"

#include <glm/gtc/quaternion.hpp>
#include <nlohmann/json_fwd.hpp>

#include <functional>
#include <vector>

struct CameraPose {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
    float     fov = 60.0f;  // degrees
    float     nearPlane = 0.05f, farPlane = 500.0f;
    float     orthographic = 0.0f;  // see Camera

    void applyTo(Camera& camera) const;
};

// What cameras have to know about a running game. Without it, nothing is in their way.
struct CameraSurroundings {
    std::function<float(const glm::vec3& from, const glm::vec3& to, float radius)> clearance;  // how far a ball gets, from 0 to 1
    std::function<float(entt::entity)>                                             lowered;    // by how much a player's head is lower than usual
    std::function<bool(entt::entity)>                                              grounded;   // whether a player stands on something
};

// Decides through which GameCamera the game is seen while playing, and moves the view.
// A camera with a start time takes over at that time, and hands back when its duration is over: with a few fixed cameras
// this makes a cutscene. Without any camera in the scene, the view orbits the player.
// Camera::yaw and pitch are the direction in which the user looks in first and third person.
class CameraDirector {
public:
    void start(const Scene& scene, Camera& camera);
    void update(const Scene& scene, float deltaSeconds, Camera& camera, const CameraSurroundings& around = {});

    // With the direction in which the user looks. Restoring takes the place of start().
    nlohmann::ordered_json save(const Camera& camera) const;
    void                   restore(const nlohmann::ordered_json& saved, Camera& camera);

    // Switches to a camera until told otherwise; 0 goes back to the schedule. A negative blend uses the camera's own.
    void use(EntityId camera, float blendSeconds = -1.0f);

    EntityId active() const { return active_; }  // 0 = no camera in the scene
    EntityId chosen() const { return chosen_; }  // by use(); 0 = following the schedule
    float    time() const { return time_; }

    // First and third person: the mouse turns the view.
    static bool mouseLook(const Scene& scene, EntityId camera);
    // The entity that must not be drawn now, or null: like hidden(), and what a third-person view got too close to.
    entt::entity hiddenNow(const Scene& scene) const;

    // The entity that must not block a first-person view, or null.
    static entt::entity hidden(const Scene& scene, EntityId camera);
    // What a camera sees when it is not in use.
    static CameraPose preview(const Scene& scene, entt::entity camera);

private:
    float    overSteps(float height, bool grounded, float dt);
    EntityId scheduled(const Scene& scene) const;

    Camera                orbit_;  // the view without cameras
    float                 time_    = 0.0f;
    EntityId              active_  = 0, chosen_ = 0;
    float                 chosenBlend_ = -1.0f;
    CameraPose            from_, last_;
    float                 blend_   = 0.0f, blended_ = 0.0f;
    glm::vec3             pivot_{0.0f};
    glm::vec3             eyes_{0.0f};  // first person: height of the eyes above where they belong, how fast that changes, and where they belonged
    float                 arm_ = 0.0f;  // third person: distance that there is room for
    std::vector<EntityId> entered_;  // cameras that were active before keep the direction the user looks in
};
