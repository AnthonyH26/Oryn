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
