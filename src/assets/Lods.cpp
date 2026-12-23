#include "assets/Lods.h"

#include "core/Jobs.h"

#include <meshoptimizer.h>

#include <algorithm>
#include <cmath>
#include <cstddef>

void buildLods(MeshData& mesh) {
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
