#include "render/MeshLibrary.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <deque>
#include <fstream>
#include <iterator>
#include <limits>
#include <stdexcept>
#include <unordered_map>

namespace MeshLibrary {
namespace {

std::deque<Asset>& assets() {
    static std::deque<Asset> a;  // deque: references stay valid when models are added
    return a;
}

struct Corner {
    int position = -1;
    int normal   = -1;
};

// Resolves a 1-based (or negative, relative) OBJ index.
int resolveIndex(long index, size_t count) {
    const long long i = index > 0 ? index - 1LL : static_cast<long long>(count) + index;
    if (index == 0 || i < 0 || i >= static_cast<long long>(count)) throw std::runtime_error("face index out of range");
    return static_cast<int>(i);
}

MeshData parseObj(const std::string& text) {
    std::vector<glm::vec3> positions, normals;
    std::vector<Corner>    corners;  // three per triangle
    std::vector<Corner>    face;

    const char* p   = text.c_str();
    const char* end = p + text.size();
    auto skipBlanks = [&] { while (*p == ' ' || *p == '\t') ++p; };
    auto readVec3   = [&] {
        glm::vec3 v(0.0f);
        for (int i = 0; i < 3; ++i) {
            char* next = nullptr;
            v[i]       = std::strtof(p, &next);
            if (next == p || !std::isfinite(v[i])) throw std::runtime_error("invalid number");
            p = next;
        }
        return v;
    };

    while (p < end) {
        skipBlanks();
        if (p[0] == 'v' && (p[1] == ' ' || p[1] == '\t')) {
            p += 1;
            positions.push_back(readVec3());
        } else if (p[0] == 'v' && p[1] == 'n') {
            p += 2;
            normals.push_back(readVec3());
        } else if (p[0] == 'f' && (p[1] == ' ' || p[1] == '\t')) {
            p += 1;
            face.clear();
            for (skipBlanks(); *p && *p != '\n' && *p != '\r' && *p != '#'; skipBlanks()) {
                char*      next  = nullptr;
                const long index = std::strtol(p, &next, 10);
                if (next == p) throw std::runtime_error("invalid face");
                Corner c{resolveIndex(index, positions.size()), -1};
                p = next;
                if (*p == '/') {  // v/vt, v//vn or v/vt/vn
                    ++p;
                    if (*p != '/') { std::strtol(p, &next, 10); p = next; }
                    if (*p == '/') {
                        ++p;
                        const long n = std::strtol(p, &next, 10);
                        if (next != p) c.normal = resolveIndex(n, normals.size());
                        p = next;
                    }
                }
                face.push_back(c);
            }
            for (size_t i = 2; i < face.size(); ++i) corners.insert(corners.end(), {face[0], face[i - 1], face[i]});
        }
        while (p < end && *p != '\n') ++p;
        if (p < end) ++p;
    }
    if (corners.empty()) throw std::runtime_error("the file contains no faces");

    // Area-weighted face normals, and which faces touch each position.
    const size_t                       triCount = corners.size() / 3;
    std::vector<glm::vec3>             faceNormals(triCount);
    std::vector<std::vector<uint32_t>> facesAt(positions.size());
    for (size_t t = 0; t < triCount; ++t) {
        Corner*         c = &corners[t * 3];
        const glm::vec3 a = positions[c[0].position];
        glm::vec3       n = glm::cross(positions[c[1].position] - a, positions[c[2].position] - a);
        if (c[0].normal >= 0 && c[1].normal >= 0 && c[2].normal >= 0) {
            // Wind counter-clockwise as seen from the side the file's normals point to.
            const glm::vec3 authored = normals[c[0].normal] + normals[c[1].normal] + normals[c[2].normal];
            if (glm::dot(n, authored) < 0.0f) { std::swap(c[1], c[2]); n = -n; }
        }
        faceNormals[t] = n;
        for (int k = 0; k < 3; ++k) facesAt[c[k].position].push_back(static_cast<uint32_t>(t));
    }

    auto safeNormalize = [](const glm::vec3& v) {
        const float len = glm::length(v);
        return len > 1e-20f ? v / len : glm::vec3(0, 1, 0);
    };

    MeshData                               mesh;
    std::unordered_map<uint64_t, uint32_t> shared;  // (position, normal) -> vertex
    for (size_t i = 0; i < corners.size(); ++i) {
        const Corner& c = corners[i];
        if (c.normal >= 0) {
            const uint64_t key = (static_cast<uint64_t>(c.position) << 32) | static_cast<uint32_t>(c.normal);
            auto [it, added]   = shared.try_emplace(key, static_cast<uint32_t>(mesh.vertices.size()));
            if (added) mesh.vertices.push_back({positions[c.position], safeNormalize(normals[c.normal])});
            mesh.indices.push_back(it->second);
        } else {
            // No normals in the file: smooth across faces that meet at less than 45 degrees.
            const glm::vec3 own = safeNormalize(faceNormals[i / 3]);
            glm::vec3       sum(0.0f);
            for (uint32_t t : facesAt[c.position]) {
                if (glm::dot(safeNormalize(faceNormals[t]), own) > 0.7071f) sum += faceNormals[t];
            }
            mesh.indices.push_back(static_cast<uint32_t>(mesh.vertices.size()));
            mesh.vertices.push_back({positions[c.position], safeNormalize(sum)});
        }
    }
    return mesh;
}

void normalize(Asset& asset) {
    glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    for (const Vertex& v : asset.data.vertices) {
        lo = glm::min(lo, v.position);
        hi = glm::max(hi, v.position);
    }
    const glm::vec3 size = hi - lo, center = lo + size * 0.5f;
    asset.originalSize   = std::max({size.x, size.y, size.z});
    if (!(asset.originalSize > 0.0f) || !std::isfinite(asset.originalSize)) throw std::runtime_error("the model has no size");
    for (Vertex& v : asset.data.vertices) v.position = (v.position - center) / asset.originalSize;
    asset.halfExtents = size / asset.originalSize * 0.5f;
}

}  // namespace

std::filesystem::path toPath(const std::string& utf8) {
    return std::filesystem::path(std::u8string(utf8.begin(), utf8.end()));
}

std::string toUtf8(const std::filesystem::path& path) {
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

int load(const std::string& requested, std::string& error) {
    std::error_code       ec;
    std::filesystem::path full = std::filesystem::absolute(toPath(requested), ec);
    const std::string     path = ec ? requested : toUtf8(full.lexically_normal().make_preferred());
    for (size_t i = 0; i < assets().size(); ++i) {
        if (assets()[i].path == path) return static_cast<int>(i);
    }
    try {
        std::ifstream file(toPath(path), std::ios::binary);
        if (!file) throw std::runtime_error("the file could not be opened");
        const std::string text{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
        Asset asset;
        asset.path = path;
        asset.data = parseObj(text);
        normalize(asset);
        assets().push_back(std::move(asset));
        return static_cast<int>(assets().size()) - 1;
    } catch (const std::exception& e) {
        error = e.what();
        return -1;
    }
}

const Asset& get(int id) { return assets().at(static_cast<size_t>(id)); }
int          count() { return static_cast<int>(assets().size()); }

}  // namespace MeshLibrary
