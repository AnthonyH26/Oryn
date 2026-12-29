#include "terrain/Plants.h"

#include "core/Jobs.h"
#include "core/Noise.h"
#include "render/MeshLibrary.h"

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <map>

namespace {

float unit(uint32_t h) { return static_cast<float>(h >> 8) / 16777216.0f; }

struct Growth {
    const TerrainData& ground;
    uint32_t           seed;
    float              step, flattest, patches;
    int                layer;   // -1 = all, -2 = none
    int                layers;

    Growth(const Terrain& land, const TerrainPlant& p)
        : ground(*land.ground), seed(p.seed * 7919u + static_cast<uint32_t>(p.kind) * 131u), step(10.0f / std::sqrt(std::clamp(p.amount, 1e-5f, p.kind == TerrainPlant::Kind::Grass ? 10000.0f : 100.0f))), flattest(std::cos(glm::radians(p.maxSlope))),
          patches(p.patches), layer(-1), layers(static_cast<int>(land.layers.size())) {
        if (p.layer.empty()) return;
        const auto it = std::find_if(land.layers.begin(), land.layers.end(), [&](const TerrainLayer& l) { return l.name == p.layer; });
        layer         = it == land.layers.end() ? -2 : static_cast<int>(it - land.layers.begin());
    }

    // The one of a square of a grid, if it grows there.
    bool at(int i, int j, plants::Place& out) const {
        const uint32_t  h = noise::hash(i, j, seed), h2 = noise::hash(i, j, seed + 1), h3 = noise::hash(i, j, seed + 2), h4 = noise::hash(i, j, seed + 3);
        const glm::vec2 p = (glm::vec2(i, j) + glm::vec2(unit(h), unit(h2))) * step;
        if (!ground.contains(p)) return false;
        if (layer != -1) {
            const auto w = ground.weightsAt(p);
            int        n = w[static_cast<size_t>(layer)];
            if (layer == layers - 1) for (size_t k = static_cast<size_t>(layers); k < w.size(); ++k) n += w[k];
            if (static_cast<float>(n) < 96.0f + 128.0f * unit(h3)) return false;  // not on the last traces of it
        }
        if (patches < 1.0f && noise::layered(p / std::max(step * 9.0f, 14.0f), seed + 9, 3, 0.5f) > (patches - 0.5f) * 1.5f) return false;
        const glm::vec3 n = ground.normalAt(p);
        if (n.y < flattest) return false;
        out = {{p.x, ground.heightAt(p), p.y}, unit(h4) * glm::two_pi<float>(), unit(h3 * 2654435761u), unit(h4 * 2654435761u), n};
        return true;
    }
};

// ---- Meshes ----

void smoothNormals(MeshData& m) {
    // Vertices at the same place share theirs, so that there is no seam.
    std::map<std::array<float, 3>, glm::vec3> sums;
    const auto                                at = [&](uint32_t i) -> glm::vec3& { const glm::vec3& p = m.vertices[i].position; return sums[{p.x, p.y, p.z}]; };
    for (size_t i = 0; i < m.indices.size(); i += 3) {
        const uint32_t  a = m.indices[i], b = m.indices[i + 1], c = m.indices[i + 2];
        const glm::vec3 n = glm::cross(m.vertices[b].position - m.vertices[a].position, m.vertices[c].position - m.vertices[a].position);
        at(a) += n, at(b) += n, at(c) += n;
    }
    for (uint32_t i = 0; i < m.vertices.size(); ++i) {
        const glm::vec3 n    = at(i);
        m.vertices[i].normal = glm::dot(n, n) > 0.0f ? glm::normalize(n) : glm::vec3(0, 1, 0);
    }
}

// A ball with bumps. The higher, the lighter it is.
void blob(MeshData& m, const glm::vec3& centre, const glm::vec3& radius, float bumps, uint32_t seed, int around, int rows) {
    const auto first = static_cast<uint32_t>(m.vertices.size());
    for (int r = 0; r <= rows; ++r) for (int s = 0; s <= around; ++s) {
        const float     a = glm::pi<float>() * static_cast<float>(r) / static_cast<float>(rows), b = glm::two_pi<float>() * static_cast<float>(s % around) / static_cast<float>(around);
        const glm::vec3 d(std::sin(a) * std::cos(b), std::cos(a), std::sin(a) * std::sin(b));
        const float     n = noise::smooth(glm::vec2(d.x * 1.9f + d.y * 1.3f, d.z * 1.9f - d.y * 1.1f) + 3.7f, seed) + 0.6f * noise::smooth(glm::vec2(d.x * 4.3f - d.y * 2.0f, d.z * 4.3f + d.y * 3.1f), seed + 5);
        Vertex          v{};
        v.position = centre + d * radius * (1.0f + bumps * n);
        v.uv       = {static_cast<float>(s) / static_cast<float>(around), static_cast<float>(r) / static_cast<float>(rows)};
        const float light = glm::clamp(0.72f + 0.28f * d.y + 0.35f * n * bumps * 3.0f, 0.35f, 1.0f);
        v.setColor({light, light, light, 1.0f});
        m.vertices.push_back(v);
    }
    const auto row = static_cast<uint32_t>(around + 1);
    for (uint32_t r = 0; r < static_cast<uint32_t>(rows); ++r) for (uint32_t s = 0; s < static_cast<uint32_t>(around); ++s) {
        const uint32_t a = first + r * row + s, b = a + row;
        if (r > 0) for (const uint32_t i : {a, a + 1, b}) m.indices.push_back(i);
        if (r + 1 < static_cast<uint32_t>(rows)) for (const uint32_t i : {a + 1, b + 1, b}) m.indices.push_back(i);
    }
}

// Rings from bottom to top, each with a height and a radius.
void lathe(MeshData& m, const std::vector<glm::vec2>& rings, int around, float jag, uint32_t seed, float low, float high) {
    const auto first = static_cast<uint32_t>(m.vertices.size());
    for (size_t r = 0; r < rings.size(); ++r) for (int s = 0; s <= around; ++s) {
        const int   k = s % around;
        const float b = glm::two_pi<float>() * static_cast<float>(k) / static_cast<float>(around), rough = 1.0f + jag * (unit(noise::hash(k, static_cast<int>(r), seed)) * 2.0f - 1.0f);
        Vertex      v{};
        v.position = {std::cos(b) * rings[r].y * rough, rings[r].x - jag * rings[r].y * 0.35f * static_cast<float>(k % 2), std::sin(b) * rings[r].y * rough};
        v.uv       = {static_cast<float>(s) / static_cast<float>(around), 1.0f - rings[r].x};
        const float light = glm::mix(low, high, static_cast<float>(r) / static_cast<float>(rings.size() - 1));
        v.setColor({light, light, light, 1.0f});
        m.vertices.push_back(v);
    }
    const auto row = static_cast<uint32_t>(around + 1);
    for (uint32_t r = 0; r + 1 < rings.size(); ++r) for (uint32_t s = 0; s < static_cast<uint32_t>(around); ++s) {
        const uint32_t a = first + r * row + s, b = a + row;
        for (const uint32_t i : {a, b, a + 1, a + 1, b, b + 1}) m.indices.push_back(i);
    }
}

}  // namespace

float plants::metresHigh(const TerrainPlant& p) {
    if (p.kind != TerrainPlant::Kind::Model || p.height > 0.0f) return std::max(p.height, 0.01f);
    return p.modelId >= 0 ? MeshLibrary::get(p.modelId).halfExtents.y * 2.0f : 1.0f;
}

std::vector<plants::Place> plants::within(const Terrain& land, const TerrainPlant& p, const glm::vec2& from, const glm::vec2& to) {
    std::vector<Place> found;
    const Growth       g(land, p);
    if (p.amount <= 0.0f || g.layer == -2) return found;
    const glm::ivec2 a(glm::ceil(from / g.step)), b(glm::ceil(to / g.step));
    for (int j = a.y; j < b.y; ++j) for (int i = a.x; i < b.x; ++i) {
        Place place;
        if (!g.at(i, j, place)) continue;
        place.size = 1.0f + p.variation * (place.size * 2.0f - 1.0f);
        found.push_back(place);
    }
    // So that leaving out the last ones thins them out evenly.
    for (size_t k = found.size(); k > 1; --k) std::swap(found[k - 1], found[noise::hash(static_cast<int>(k), a.x * 31 + a.y, g.seed) % k]);
    return found;
}

std::vector<plants::Trunk> plants::trunks(const Terrain& land) {
    std::vector<Trunk> all;
    const float        half = land.ground->size() * 0.5f;
    for (const TerrainPlant& p : land.plants) {
        if (p.trunk <= 0.0f || p.kind == TerrainPlant::Kind::Grass) continue;
        const int                       parts = std::max(land.ground->tiles, 1);
        std::vector<std::vector<Place>> found(static_cast<size_t>(parts) * static_cast<size_t>(parts));
        jobs::parallelFor(found.size(), 1, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                const glm::vec2 cell(static_cast<float>(i % static_cast<size_t>(parts)), static_cast<float>(i / static_cast<size_t>(parts)));
                const float     size = half * 2.0f / static_cast<float>(parts);
                // The last ones reach a little farther, so that none is left out through rounding.
                glm::vec2 to = -half + (cell + 1.0f) * size;
                for (int k = 0; k < 2; ++k) if (cell[k] + 1.5f > static_cast<float>(parts)) to[k] += 1000.0f / std::sqrt(std::max(p.amount, 1.0f));
                glm::vec2 from = -half + cell * size;
                for (int k = 0; k < 2; ++k) if (cell[k] < 0.5f) from[k] -= 1000.0f / std::sqrt(std::max(p.amount, 1.0f));
                found[i] = within(land, p, from, to);
            }
        });
        const float high = metresHigh(p);
        for (const auto& list : found) for (const Place& at : list) if (all.size() < kMostTrunks) all.push_back({at.at, p.trunk * at.size, high * at.size * (p.kind == TerrainPlant::Kind::Tree ? 0.5f : 0.9f)});
    }
    return all;
}

uint64_t plants::trunkKey(const Terrain& land) {
    uint64_t   h   = 0;
    const auto add = [&](uint64_t v) { h = (h ^ v) * 0x9e3779b97f4a7c15ull, h ^= h >> 32; };
    for (const TerrainPlant& p : land.plants) {
        if (p.trunk <= 0.0f || p.kind == TerrainPlant::Kind::Grass || p.amount <= 0.0f) continue;
        const Growth g(land, p);
        if (g.layer == -2) continue;
        for (const float f : {g.step, g.flattest, g.patches, p.trunk, p.variation, metresHigh(p)}) add(std::bit_cast<uint32_t>(f));
        add(g.seed), add(static_cast<uint64_t>(g.layer + 1) << 8 | static_cast<uint64_t>(g.layers));
        add(static_cast<uint64_t>(p.kind));
        if (g.layer >= 0) add(land.ground->painting);
        h |= 1;
    }
    return h;
}

MeshData plants::mesh(Part part) {
    MeshData m;
    switch (part) {
        case Part::TreeCrown:
            blob(m, {0.0f, 0.16f, 0.0f}, {0.30f, 0.27f, 0.30f}, 0.16f, 11, 26, 17);
            blob(m, {0.17f, 0.02f, 0.07f}, {0.19f, 0.16f, 0.18f}, 0.18f, 12, 18, 12);
            blob(m, {-0.15f, 0.04f, 0.10f}, {0.18f, 0.16f, 0.19f}, 0.18f, 13, 18, 12);
            blob(m, {-0.02f, 0.00f, -0.18f}, {0.19f, 0.15f, 0.17f}, 0.18f, 14, 18, 12);
            break;
        case Part::TreeTrunk: lathe(m, {{-0.53f, 0.055f}, {-0.47f, 0.035f}, {-0.2f, 0.027f}, {0.1f, 0.015f}}, 9, 0.08f, 3, 0.75f, 1.0f); break;
        case Part::ConiferCrown: {
            constexpr int kLevels = 6;
            for (int i = 0; i < kLevels; ++i) {
                const float t = static_cast<float>(i) / (kLevels - 1), low = -0.36f + 0.66f * t, high = low + 0.27f - 0.05f * t, wide = 0.23f * (1.0f - t * 0.78f);
                lathe(m, {{low, wide}, {low + (high - low) * 0.45f, wide * 0.5f}, {std::min(high, 0.5f), 0.003f}}, 14, 0.14f, 40u + static_cast<uint32_t>(i), 0.95f, 0.55f + 0.2f * t);
            }
            break;
        }
        case Part::ConiferTrunk: lathe(m, {{-0.53f, 0.032f}, {-0.45f, 0.022f}, {0.3f, 0.006f}}, 8, 0.05f, 4, 0.8f, 1.0f); break;
        case Part::Bush:
            blob(m, {0.0f, -0.08f, 0.0f}, {0.52f, 0.52f, 0.50f}, 0.2f, 21, 20, 13);
            blob(m, {0.42f, -0.22f, 0.15f}, {0.34f, 0.34f, 0.36f}, 0.2f, 22, 10, 7);
            blob(m, {-0.34f, -0.2f, -0.26f}, {0.38f, 0.36f, 0.34f}, 0.2f, 23, 10, 7);
            break;
        case Part::Rock: blob(m, {0.0f, 0.0f, 0.0f}, {0.72f, 0.55f, 0.60f}, 0.26f, 31, 18, 12); break;
    }
    smoothNormals(m);
    return m;
}
