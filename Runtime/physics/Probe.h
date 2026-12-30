#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

// A ball or a box that isn't there, to ask what is at a place or on a way.
struct Probe {
    float     radius = 0.5f;
    glm::vec3 box{0.0f};  // metres along each side; instead of the ball if it is not 0
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};  // of the box

    bool isBox() const { return box != glm::vec3(0.0f); }
};
