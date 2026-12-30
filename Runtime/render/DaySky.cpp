#include "render/DaySky.h"

#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>

#include <cmath>

namespace {
namespace model {
using namespace glm;
#include "../../shaders/daysky.glsl"
}  // namespace model

std::array<glm::vec3, 9> around(const daysky::State& s) {
    constexpr int   kWidth = 32, kHeight = 16;
    constexpr float kPi = glm::pi<float>(), kScale[9] = {0.282095f, 0.488603f, 0.488603f, 0.488603f, 1.092548f, 1.092548f, 0.315392f, 1.092548f, 0.546274f};
    std::array<glm::vec3, 9> out{};
    for (int y = 0; y < kHeight; ++y) {
        const float theta = (static_cast<float>(y) + 0.5f) / static_cast<float>(kHeight) * kPi, sine = std::sin(theta), c = std::cos(theta);
        const float area  = 2.0f * kPi / static_cast<float>(kWidth) * kPi / static_cast<float>(kHeight) * sine;
        for (int x = 0; x < kWidth; ++x) {
            const float     phi = ((static_cast<float>(x) + 0.5f) / static_cast<float>(kWidth) - 0.5f) * 2.0f * kPi;
            const glm::vec3 d(std::cos(phi) * sine, c, std::sin(phi) * sine), light = daysky::color(s, d) * area;
            const float     shape[9] = {1.0f, d.y, d.z, d.x, d.x * d.y, d.y * d.z, 3.0f * d.z * d.z - 1.0f, d.x * d.z, d.x * d.x - d.y * d.y};
            for (size_t k = 0; k < 9; ++k) out[k] += light * shape[k] * kScale[k] * kScale[k] * (k == 0 ? 1.0f : k < 4 ? 2.0f / 3.0f : 0.25f);
        }
    }
    return out;
}
}  // namespace

namespace daysky {

glm::vec3 sunAt(float hours, float turned) {
    const float a = (hours - 6.0f) / 24.0f * glm::two_pi<float>(), highest = glm::radians(62.0f), t = glm::radians(turned);
    const glm::vec3 d(std::cos(a), std::sin(a) * std::sin(highest), std::sin(a) * std::cos(highest));
    return {d.x * std::cos(t) + d.z * std::sin(t), d.y, d.z * std::cos(t) - d.x * std::sin(t)};
}

glm::vec3 color(const State& s, const glm::vec3& d) { return model::daySky(d, s.sun, s.clouds, s.drift, glm::vec3(0.0f)); }

State at(const Environment& env, float seconds) {
    State s;
    s.sun                = sunAt(env.time, env.skyRotation);
    s.clouds             = env.clouds;
    const float windTo   = glm::radians(env.windDirection);
    s.drift              = glm::vec2(std::sin(windTo), -std::cos(windTo)) * (env.wind * 0.0015f * seconds);
    const float covered  = glm::mix(1.0f, 0.2f, glm::smoothstep(0.45f, 1.0f, env.clouds));
    const bool  night    = s.sun.y < 0.0f;
    s.toLight            = night ? -s.sun : s.sun;
    s.light              = (night ? glm::vec3(0.05f, 0.07f, 0.11f) * glm::smoothstep(0.02f, 0.2f, -s.sun.y) : model::sunLeft(s.sun.y) / model::sunLeft(0.88f)) * covered;
    return s;
}

void measure(State& s) {
    static const glm::vec3 noon = [] {
        State clear;
        clear.sun = sunAt(12.0f, 0.0f);
        return around(clear)[0];
    }();
    s.around     = around(s);
    s.brightness = glm::min(s.around[0] / noon, glm::vec3(1.5f));
}

bool differs(const State& a, const State& b) {
    return glm::dot(a.sun, b.sun) < 0.999997f || a.clouds != b.clouds || (a.clouds > 0.0f && glm::distance(a.drift, b.drift) > 0.01f);
}

}  // namespace daysky
