#include "assets/Lods.h"

#include "core/Jobs.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <numeric>
#include <unordered_map>

namespace {

// Whether these triangles enclose something, and all face outwards: then the back of none can be seen from outside. `same` gives vertices at the same
// place the same number.
bool isClosed(const MeshData& mesh, const std::vector<uint32_t>& same, const uint32_t* indices, size_t count) {
    if (count < 12) return false;
    std::vector<uint32_t>                         group(mesh.vertices.size());
    std::vector<std::pair<uint64_t, int>>         edges;  // both directions of one have the same number, and cancel each other out
    std::iota(group.begin(), group.end(), 0u);
    const auto find = [&](uint32_t v) {
        while (group[v] != v) v = group[v] = group[group[v]];
        return v;
    };
    edges.reserve(count);
    for (size_t i = 0; i + 2 < count; i += 3) {
        const uint32_t t[3] = {same[indices[i]], same[indices[i + 1]], same[indices[i + 2]]};
        if (t[0] == t[1] || t[1] == t[2] || t[2] == t[0]) continue;
        for (int k = 0; k < 3; ++k) {
            const uint32_t a = t[k], b = t[(k + 1) % 3];
            edges.push_back({uint64_t(std::min(a, b)) << 32 | std::max(a, b), a < b ? 1 : -1});
            group[find(a)] = find(b);
        }
    }
    if (edges.empty()) return false;
    std::sort(edges.begin(), edges.end());
    for (size_t i = 0; i < edges.size();) {
        const uint64_t edge = edges[i].first;
        int            sum  = 0;
        for (; i < edges.size() && edges[i].first == edge; ++i) sum += edges[i].second;
        if (sum) return false;
    }
    // Each piece on its own, as one could be inside out.
    std::unordered_map<uint32_t, double> volume;
    for (size_t i = 0; i + 2 < count; i += 3) {
        const glm::dvec3 a = mesh.vertices[indices[i]].position, b = mesh.vertices[indices[i + 1]].position, c = mesh.vertices[indices[i + 2]].position;
        const uint32_t   t[3] = {same[indices[i]], same[indices[i + 1]], same[indices[i + 2]]};
        if (t[0] != t[1] && t[1] != t[2] && t[2] != t[0]) volume[find(t[0])] += glm::dot(a, glm::cross(b, c));
    }
    return std::all_of(volume.begin(), volume.end(), [](const auto& v) { return v.second > 0.0; });
}

void findClosed(MeshData& mesh) {
    mesh.closed.assign(1 + mesh.parts.size(), 0);
    if (mesh.vertices.empty() || mesh.indices.empty()) return;
    std::vector<uint32_t>  same(mesh.vertices.size());
    std::vector<glm::vec3> places(mesh.vertices.size());
    for (size_t i = 0; i < places.size(); ++i) for (int k = 0; k < 3; ++k) if (const float x = mesh.vertices[i].position[k]; x != 0.0f) places[i][k] = x;  // -0 is 0
    meshopt_generateVertexRemap(same.data(), nullptr, places.size(), places.data(), places.size(), sizeof(glm::vec3));
    jobs::parallelFor(mesh.closed.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            const uint32_t first = i ? mesh.parts[i - 1].firstIndex : 0, count = i ? mesh.parts[i - 1].indexCount : static_cast<uint32_t>(mesh.indices.size());
            bool           all   = isClosed(mesh, same, mesh.indices.data() + first, count);
            for (const MeshLod& l : mesh.lods) {
                if (!all) break;
                all = isClosed(mesh, same, mesh.lodIndices.data() + (i ? l.parts[i - 1].firstIndex : l.firstIndex), i ? l.parts[i - 1].indexCount : l.indexCount);
            }
            mesh.closed[i] = all;
        }
    });
}

// Parts that consist of very many small pieces, such as the leaves of a tree. Joining triangles would only make them vanish, and trees bare.
// From farther away, there are fewer of them instead, each larger, so that they cover about as much.
struct Foliage {
    struct Level {
        std::vector<uint32_t> indices;  // from `added` on: of the vertices that are added
        std::vector<Vertex>   vertices;
        float                 error = 0.0f;
    };
    std::vector<Level> levels;
};
Foliage thinOut(const std::vector<Vertex>& vertices, const std::vector<uint32_t>& indices) {
    constexpr size_t kMinPieces = 300, kMaxTriangles = 16;  // of one, on average
    constexpr float  kShare[kMaxLods - 1] = {0.4f, 0.14f, 0.05f}, kGrowth[kMaxLods - 1] = {1.5f, 2.3f, 3.2f}, kError[kMaxLods - 1] = {0.12f, 0.35f, 0.9f};
    if (indices.size() / 3 < kMinPieces) return {};
    std::vector<uint32_t>  same(vertices.size()), group(vertices.size());
    std::vector<glm::vec3> places(vertices.size());
    for (size_t i = 0; i < places.size(); ++i) for (int k = 0; k < 3; ++k) if (const float x = vertices[i].position[k]; x != 0.0f) places[i][k] = x;
    meshopt_generateVertexRemap(same.data(), nullptr, places.size(), places.data(), places.size(), sizeof(glm::vec3));
    std::iota(group.begin(), group.end(), 0u);
    const auto find = [&](uint32_t v) {
        while (group[v] != v) v = group[v] = group[group[v]];
        return v;
    };
    for (size_t i = 0; i + 2 < indices.size(); i += 3) for (int k = 1; k < 3; ++k) group[find(same[indices[i]])] = find(same[indices[i + static_cast<size_t>(k)]]);
    struct Piece {
        glm::vec3 low{1e30f}, high{-1e30f};
        uint32_t  number = ~0u;
    };
    std::vector<Piece> pieces(vertices.size());
    uint32_t           count = 0;
    for (const uint32_t i : indices) {
        Piece& p = pieces[find(same[i])];
        if (p.number == ~0u) p.number = count++;
        p.low  = glm::min(p.low, vertices[i].position);
        p.high = glm::max(p.high, vertices[i].position);
    }
    if (count < kMinPieces || indices.size() / 3 > count * kMaxTriangles) return {};
    // Those with some large pieces are something else, such as branches with twigs.
    glm::vec3 low(1e30f), high(-1e30f);
    double    sum = 0.0;
    float     largest = 0.0f;
    for (const Piece& p : pieces) {
        if (p.number == ~0u) continue;
        const float size = glm::distance(p.low, p.high);
        sum    += size;
        largest = std::max(largest, size);
        low     = glm::min(low, p.low);
        high    = glm::max(high, p.high);
    }
    const float size = static_cast<float>(sum / count);
    if (largest > 0.25f * glm::distance(low, high) || size <= 0.0f) return {};
    Foliage result;
    for (int l = 0; l < kMaxLods - 1; ++l) {
        Foliage::Level        level;
        std::vector<uint32_t> moved(vertices.size(), ~0u);
        for (size_t i = 0; i + 2 < indices.size(); i += 3) {
            const Piece& p = pieces[find(same[indices[i]])];
            // The number decides, well mixed: evenly spread, always the same, and what is there far away is there nearby, too.
            uint32_t h = p.number * 2654435761u;
            h ^= h >> 15;
            h *= 2246822519u;
            h ^= h >> 13;
            if (static_cast<float>(h >> 8) / 16777216.0f >= kShare[l]) continue;
            for (size_t k = 0; k < 3; ++k) {
                const uint32_t from = indices[i + k];
                if (moved[from] == ~0u) {
                    moved[from]       = static_cast<uint32_t>(level.vertices.size());
                    Vertex          v = vertices[from];
                    const glm::vec3 c = (p.low + p.high) * 0.5f;
                    v.position        = glm::clamp(c + (v.position - c) * kGrowth[l], low, high);  // never larger than the model is
                    level.vertices.push_back(v);
                }
                level.indices.push_back(moved[from]);
            }
        }
        if (level.indices.empty()) break;
        level.error = size * kError[l];
        meshopt_optimizeVertexCache(level.indices.data(), level.indices.data(), level.indices.size(), level.vertices.size());
        result.levels.push_back(std::move(level));
    }
    return result;
}

void simplify(MeshData& mesh) {
    constexpr size_t kMinIndices = 128 * 3;  // not worth it below
    mesh.lodIndices.clear();
    mesh.lods.clear();
    std::vector<MeshPart> whole{{0, static_cast<uint32_t>(mesh.indices.size()), 0}};
    const auto&           parts = mesh.parts.empty() ? whole : mesh.parts;
    if (mesh.vertices.empty() || mesh.indices.empty()) return;

    struct Level {
        std::vector<uint32_t> indices;
        float                 error = 0.0f;
        std::vector<Vertex>   added;  // the indices are those of these, if there are any
    };
    std::vector<std::vector<Level>> levels(parts.size());
    jobs::parallelFor(parts.size(), 1, [&](size_t begin, size_t end) {
        for (size_t p = begin; p < end; ++p) {
            uint32_t*    source = mesh.indices.data() + parts[p].firstIndex;
            const size_t count  = parts[p].indexCount;
            if (count < 3) continue;
            meshopt_optimizeVertexCache(source, source, count, mesh.vertices.size());
            if (count < kMinIndices) continue;

            // Simplification takes time and memory for every vertex it is given, so give it only those of this part.
            std::vector<uint32_t> remap(mesh.vertices.size(), ~0u), local(count), original;
            for (size_t i = 0; i < count; ++i) {
                uint32_t& to = remap[source[i]];
                if (to == ~0u) {
                    to = static_cast<uint32_t>(original.size());
                    original.push_back(source[i]);
                }
                local[i] = to;
            }
            std::vector<Vertex> vertices(original.size());
            for (size_t i = 0; i < original.size(); ++i) vertices[i] = mesh.vertices[original[i]];

            if (mesh.skin.empty() && mesh.morphs.empty()) {
                if (Foliage leaves = thinOut(vertices, local); !leaves.levels.empty()) {
                    for (Foliage::Level& l : leaves.levels) levels[p].push_back({std::move(l.indices), l.error, std::move(l.vertices)});
                    continue;
                }
            }

            const float scale     = meshopt_simplifyScale(&vertices[0].position.x, vertices.size(), sizeof(Vertex));
            const float weights[] = {0.5f, 0.5f, 0.5f, 0.2f, 0.2f};  // normals and texture coordinates
            size_t      previous  = count;
            for (int level = 1; level < kMaxLods; ++level) {
                Level        l;
                float        error  = 0.0f;
                const size_t target = std::max<size_t>(static_cast<size_t>(static_cast<double>(count) / 3 * std::pow(0.3, level)), 12) * 3;
                l.indices.resize(count);
                l.indices.resize(meshopt_simplifyWithAttributes(l.indices.data(), local.data(), count, &vertices[0].position.x, vertices.size(), sizeof(Vertex),
                                                                &vertices[0].normal.x, sizeof(Vertex), weights, 5, nullptr, target, 0.1f, 0, &error));
                if (l.indices.empty() || l.indices.size() > previous * 3 / 4) break;
                previous = l.indices.size();
                l.error  = error * scale;
                meshopt_optimizeVertexCache(l.indices.data(), l.indices.data(), l.indices.size(), vertices.size());
                for (uint32_t& i : l.indices) i = original[i];
                levels[p].push_back(std::move(l));
            }
        }
    });

    for (auto& part : levels) {
        for (Level& l : part) {
            if (l.added.empty()) continue;
            const uint32_t first = static_cast<uint32_t>(mesh.vertices.size());
            for (uint32_t& i : l.indices) i += first;
            mesh.vertices.insert(mesh.vertices.end(), l.added.begin(), l.added.end());
        }
    }
    size_t count = 0;
    for (const auto& l : levels) count = std::max(count, l.size());
    for (size_t level = 0; level < count; ++level) {
        MeshLod lod;
        lod.firstIndex = static_cast<uint32_t>(mesh.lodIndices.size());
        for (size_t p = 0; p < parts.size(); ++p) {
            // Parts that cannot be simplified any further stay as they were.
            const uint32_t* from  = mesh.indices.data() + parts[p].firstIndex;
            size_t          n     = parts[p].indexCount;
            float           error = 0.0f;
            if (!levels[p].empty()) {
                const Level& l = levels[p][std::min(level, levels[p].size() - 1)];
                from  = l.indices.data();
                n     = l.indices.size();
                error = l.error;
            }
            lod.parts.push_back({static_cast<uint32_t>(mesh.lodIndices.size()), static_cast<uint32_t>(n), parts[p].material});
            lod.errors.push_back(error);
            mesh.lodIndices.insert(mesh.lodIndices.end(), from, from + n);
        }
        lod.indexCount = static_cast<uint32_t>(mesh.lodIndices.size()) - lod.firstIndex;
        mesh.lods.push_back(std::move(lod));
    }
}

}  // namespace

void buildLods(MeshData& mesh) {
    simplify(mesh);
    findClosed(mesh);
}
