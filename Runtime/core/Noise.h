#pragma once

// Smooth random patterns that are the same everywhere for the same seed.

#include <glm/glm.hpp>

#include <cmath>
#include <cstdint>

namespace noise {

inline uint32_t hash(int x, int y, uint32_t seed) {
    uint32_t h = static_cast<uint32_t>(x) * 0x9e3779b1u ^ static_cast<uint32_t>(y) * 0x85ebca77u ^ seed * 0xc2b2ae3du;
    h ^= h >> 15, h *= 0x2c1b3c6du;
    h ^= h >> 12, h *= 0x297a2d39u;
    return h ^ h >> 15;
}

// The slopes at the corners of a cell. Whoever asks for many places beside each other keeps them, as they take the most time.
struct Cell {
    int       x = 0, y = 0;
    uint32_t  seed = 0;
    bool      known = false;
    glm::vec2 slopes[4]{};
};

// Gradient noise: about -1 to 1, and 0 on average. One hill or hollow is about 1 wide.
inline float smooth(const glm::vec2& p, uint32_t seed, Cell& kept) {
    const glm::vec2 cell = glm::floor(p), f = p - cell;
    const int       x = static_cast<int>(cell.x), y = static_cast<int>(cell.y);
    if (!kept.known || kept.x != x || kept.y != y || kept.seed != seed) {
        kept.x = x, kept.y = y, kept.seed = seed, kept.known = true;
        for (int i = 0; i < 4; ++i) {
            const float angle = static_cast<float>(hash(x + i % 2, y + i / 2, seed)) * (6.28318530718f / 4294967296.0f);
            kept.slopes[i]    = {std::cos(angle), std::sin(angle)};
        }
    }
    const auto corner = [&](int dx, int dy) {
        const glm::vec2& s = kept.slopes[dx + dy * 2];
        return s.x * (f.x - static_cast<float>(dx)) + s.y * (f.y - static_cast<float>(dy));
    };
    const glm::vec2 u = f * f * f * (f * (f * 6.0f - 15.0f) + 10.0f);
    return 1.5f * glm::mix(glm::mix(corner(0, 0), corner(1, 0), u.x), glm::mix(corner(0, 1), corner(1, 1), u.x), u.y);
}

inline float smooth(const glm::vec2& p, uint32_t seed) {
    Cell cell;
    return smooth(p, seed, cell);
}

inline constexpr int kMostOctaves = 12;
using Cells = Cell[kMostOctaves];

// Several of them on top of each other, each half as large and `gain` times as strong. `ridges` from 0 to 1 turns round hills into sharp crests.
inline float layered(glm::vec2 p, uint32_t seed, int octaves, float gain, float ridges, Cells& kept) {
    octaves = octaves < kMostOctaves ? octaves : kMostOctaves;
    float sum = 0.0f, strength = 1.0f, total = 0.0f, last = 1.0f;
    for (int i = 0; i < octaves; ++i) {
        const float n     = smooth(p, seed + static_cast<uint32_t>(i) * 101u, kept[i]);
        float       ridge = 1.0f - std::abs(n);
        ridge             = ridge * ridge * last;
        last              = glm::mix(1.0f, glm::clamp(ridge * 1.5f, 0.0f, 1.0f), ridges);  // rough only near the crests
        sum += strength * glm::mix(n, ridge * 2.0f - 1.0f, ridges);
        total += strength;
        strength *= gain;
        p = glm::vec2(p.x * 1.6f + p.y * 1.2f, p.y * 1.6f - p.x * 1.2f);  // twice as fine, and turned, so that no pattern can be seen
    }
    return sum / total;
}
inline float layered(const glm::vec2& p, uint32_t seed, int octaves, float gain, float ridges = 0.0f) {
    Cells cells;
    return layered(p, seed, octaves, gain, ridges, cells);
}

}  // namespace noise
