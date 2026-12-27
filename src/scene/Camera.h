#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <optional>

struct Ray {
    glm::vec3 origin;
    glm::vec3 direction;
};

// Orbit camera around a target point (editor style).
class Camera {
public:
    Camera() { reset(); }

    glm::vec3 target{0.0f};
    float     yaw      = 0.0f;  // radians
    float     pitch    = 0.0f;  // radians
    float     distance = 7.0f;
    float     arm      = 1e30f;  // while something is in the way, the view is only this far from the target

    float fovY      = glm::radians(50.0f);
    float nearPlane = 0.05f;
    float farPlane  = 500.0f;

    // If set, the view is from `eye` in this direction instead of orbiting.
    std::optional<glm::quat> rotation;
    glm::vec3                eye{0.0f};
    // The part of the window that shows the picture: left, top, width and height from 0 to 1.
    glm::vec4 frame{0.0f, 0.0f, 1.0f, 1.0f};

    glm::vec3 position() const;
    glm::vec3 flatForward() const;  // horizontal direction into the picture
    glm::mat4 view() const;
    // For a window of this aspect ratio: OpenGL-style (Y up) projection with [0,1] depth. The renderer flips Y for Vulkan.
    glm::mat4 projection(float aspect) const;

    void orbit(float dxPixels, float dyPixels);
    void pan(float dxPixels, float dyPixels, float viewportHeight);
    void zoom(float wheelSteps);
    void focus(const glm::vec3& point, float radius);
    void reset();

    // Ray through a pixel (pixel coordinates, origin top-left).
    Ray screenRay(const glm::vec2& pixel, const glm::vec2& viewportSize) const;
};
