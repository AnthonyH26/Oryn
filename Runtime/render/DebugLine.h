#pragma once

#include <glm/glm.hpp>

#include <cstdint>

// A line in the world that the Renderer draws over the scene, fainter where something is in front of it.
// Must match shaders/lines.vert.
struct DebugLine {
    glm::vec3 from{0.0f};
    uint32_t  color = 0xffffffffu;  // sRGB: red in the lowest byte, then green, blue and alpha
    glm::vec3 to{0.0f};
    float     width = 1.5f;  // pixels at 100 % display scaling
};
