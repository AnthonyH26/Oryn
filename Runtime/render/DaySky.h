#pragma once

#include "scene/Scene.h"

#include <array>

// The sky by the time of day, if Environment::dayNight is on: where the sun is, and the light of everything. Without a GPU.
namespace daysky {

struct State {
    glm::vec3 sun{0.0f, 1.0f, 0.0f};    // where it is, also at night
    glm::vec3 toLight{0.0f, 1.0f, 0.0f};  // where the light comes from: the sun, or the moon on the other side
    glm::vec3 light{1.0f};              // by which that of the sun of the scene is multiplied
    float     clouds = 0.0f;
    glm::vec2 drift{0.0f};
    glm::vec3 brightness{1.0f};         // of the sky, compared with noon
    std::array<glm::vec3, 9> around{};  // like SkyLibrary::Sky::light
};

glm::vec3 sunAt(float hours, float turned);  // it rises in the east (+X) at 6 and is in the south (+Z) at noon, unless the sky is turned
glm::vec3 color(const State& s, const glm::vec3& direction);
// `seconds` moves the clouds. Without `brightness` and `around`, which take longer and come from measure().
State at(const Environment& env, float seconds);
void  measure(State& s);
bool  differs(const State& a, const State& b);  // so much that one could see it

}  // namespace daysky
