// Wavefront .obj with .mtl materials.
#include "assets/ModelImporter.h"
#include "assets/TextureCache.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <map>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace {

struct Corner {
    int position = -1;
    int normal   = -1;
    int uv       = -1;

    bool operator==(const Corner&) const = default;
};

struct CornerHash {
    size_t operator()(const Corner& c) const {
        uint64_t h = static_cast<uint32_t>(c.position);
        h          = h * 0x9E3779B97F4A7C15ull + static_cast<uint32_t>(c.normal);
        h          = h * 0x9E3779B97F4A7C15ull + static_cast<uint32_t>(c.uv);
        return static_cast<size_t>(h ^ (h >> 32));
    }
};

// Resolves a 1-based (or negative, relative) OBJ index.
int resolveIndex(long index, size_t count) {
    const long long i = index > 0 ? index - 1LL : static_cast<long long>(count) + index;
    if (index == 0 || i < 0 || i >= static_cast<long long>(count)) throw std::runtime_error("face index out of range");
    return static_cast<int>(i);
}

std::string trimmed(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\r"), b = s.find_last_not_of(" \t\r");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}

// The file name in "map_Kd -s 1 1 1 some file.png".
std::string mapFile(const std::string& rest) {
    std::istringstream in(rest);
    std::string        token;
    std::streamoff     start = 0;
    while (true) {
        in >> std::ws;
        start = in.tellg();
        if (!(in >> token) || token[0] != '-') break;
        const bool vector = token == "-o" || token == "-s" || token == "-t";
        for (int i = 0, n = vector ? 3 : token == "-mm" ? 2 : 1; i < n; ++i) {
            in >> std::ws;
            const auto at = in.tellg();
            in >> token;
            char* end = nullptr;
            std::strtof(token.c_str(), &end);
            if (vector && *end) { in.clear(); in.seekg(at); break; }  // fewer than three numbers
        }
    }
    return start < 0 ? std::string() : trimmed(rest.substr(static_cast<size_t>(start)));
}

void readMaterials(ImportedModel& model, const std::string& path, std::map<std::string, int>& ids) {
    model.sources.push_back(files::stamp(path));
    std::vector<uint8_t> bytes;
    try {
        bytes = files::read(path);
    } catch (const std::exception& e) {
        return importers::note(model, "no materials: " + std::string(e.what()));
    }
    std::istringstream in(std::string(bytes.begin(), bytes.end()));
    std::map<std::pair<std::string, bool>, int> loaded;
    auto texture = [&](const std::string& rest, bool srgb) {
        const std::string name = mapFile(rest);
        if (name.empty()) return -1;
        const std::string full = files::normalized(files::toUtf8(files::toPath(path).parent_path() / files::toPath(name)));
        const auto [it, added] = loaded.try_emplace({full, srgb}, -1);
        if (!added) return it->second;
        if (std::none_of(model.sources.begin(), model.sources.end(), [&](const files::Stamp& s) { return s.path == full; })) model.sources.push_back(files::stamp(full));
        try {
            Image image = texturecache::load(full, srgb);
            it->second  = static_cast<int>(model.textures.size());
            model.textures.push_back({files::fileName(full), std::move(image), srgb, {}});
        } catch (const std::exception& e) {
            importers::note(model, "the texture \"" + files::fileName(full) + "\" is missing: " + e.what());
        }
        return it->second;
    };

    Material*   m = nullptr;
    std::string line;
    while (std::getline(in, line)) {
        std::istringstream s(line);
        std::string        key, rest;
        s >> key;
        std::getline(s, rest);
        rest = trimmed(rest);
        if (key == "newmtl") {
            if (ids.count(rest)) { m = nullptr; continue; }
            ids[rest] = static_cast<int>(model.materials.size());
            m         = &model.materials.emplace_back();
            m->name   = rest.empty() ? "Material" : rest;
            m->metallic  = 0.0f;
            m->roughness = 0.8f;
            continue;
        }
        if (!m) continue;
        const float number = std::strtof(rest.c_str(), nullptr);
        auto        color  = [&] {
            glm::vec3          c(0.0f);
            std::istringstream v(rest);
            v >> c.x >> c.y >> c.z;
            return glm::pow(glm::max(c, glm::vec3(0.0f)), glm::vec3(2.2f));
        };
        if (key == "Kd") m->baseColor = glm::vec4(color(), m->baseColor.a);
        else if (key == "Ke") m->emissive = color();
        else if (key == "Ns") m->roughness = std::sqrt(2.0f / (std::max(number, 0.0f) + 2.0f));
        else if (key == "Pr") m->roughness = std::clamp(number, 0.0f, 1.0f);
        else if (key == "Pm") m->metallic = std::clamp(number, 0.0f, 1.0f);
        else if (key == "d" || key == "Tr") {
            m->baseColor.a = std::clamp(key == "d" ? number : 1.0f - number, 0.0f, 1.0f);
            m->alphaMode   = m->baseColor.a < 0.999f ? AlphaMode::Blend : AlphaMode::Opaque;
        } else if (key == "map_Kd") {
            m->baseColorMap = texture(rest, true);
            if (glm::vec3(m->baseColor) == glm::vec3(0.0f)) m->baseColor = glm::vec4(1.0f, 1.0f, 1.0f, m->baseColor.a);
        } else if (key == "map_Ke") {
            m->emissiveMap = texture(rest, true);
            if (m->emissiveMap >= 0 && m->emissive == glm::vec3(0.0f)) m->emissive = glm::vec3(1.0f);
        } else if (key == "norm") {
            m->normalMap = texture(rest, false);
        } else if (key == "map_Bump" || key == "map_bump" || key == "bump") {
            std::string name = mapFile(rest);
            std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            if (name.find("norm") != std::string::npos || name.find("nrm") != std::string::npos || name.find("_n.") != std::string::npos) m->normalMap = texture(rest, false);
            else importers::note(model, "bump maps are not supported; use a normal map");
        } else if (key == "map_Pr" || key == "map_Pm" || key == "map_d") {
            importers::note(model, "separate roughness, metallic and opacity textures are not supported in .obj files; use glTF");
        }
    }
}

}  // namespace

ImportedModel importers::obj(const std::string& path) {
    ImportedModel model;
    model.sources.push_back(files::stamp(path));
    const std::vector<uint8_t> bytes = files::read(path);
    const std::string          text(bytes.begin(), bytes.end());

    std::vector<glm::vec3>     positions, normals;
    std::vector<glm::vec2>     uvs;
    std::vector<Corner>        corners;    // three per triangle
    std::vector<int>           materials;  // one per triangle
    std::vector<Corner>        face;
    std::map<std::string, int> materialIds;
    int                        material = -1;

    const char* p   = text.c_str();
    const char* end = p + text.size();
    auto skipBlanks = [&] { while (*p == ' ' || *p == '\t') ++p; };
    auto readFloat  = [&] {
        char*       next = nullptr;
        const float v    = std::strtof(p, &next);
        if (next == p || !std::isfinite(v)) throw std::runtime_error("invalid number");
        p = next;
        return v;
    };
    auto readVec3 = [&] {
        const float x = readFloat(), y = readFloat();
        return glm::vec3(x, y, readFloat());
    };
    auto restOfLine = [&] {
        const char* from = p;
        while (p < end && *p != '\n') ++p;
        return trimmed(std::string(from, p));
    };

    while (p < end) {
        skipBlanks();
        if (p[0] == 'v' && (p[1] == ' ' || p[1] == '\t')) {
            p += 1;
            positions.push_back(readVec3());
        } else if (p[0] == 'v' && p[1] == 'n') {
            p += 2;
            normals.push_back(readVec3());
        } else if (p[0] == 'v' && p[1] == 't') {
            p += 2;
            const float u = readFloat();
            skipBlanks();
            const float v = *p == '\n' || *p == '\r' || !*p ? 0.0f : readFloat();
            uvs.emplace_back(u, 1.0f - v);  // OBJ counts from the bottom
        } else if (p[0] == 'f' && (p[1] == ' ' || p[1] == '\t')) {
            p += 1;
            face.clear();
            for (skipBlanks(); *p && *p != '\n' && *p != '\r' && *p != '#'; skipBlanks()) {
                char*      next  = nullptr;
                const long index = std::strtol(p, &next, 10);
                if (next == p) throw std::runtime_error("invalid face");
                Corner c{resolveIndex(index, positions.size()), -1, -1};
                p = next;
                if (*p == '/') {  // v/vt, v//vn or v/vt/vn
                    ++p;
                    if (*p != '/') {
                        const long t = std::strtol(p, &next, 10);
                        if (next != p && !uvs.empty()) c.uv = resolveIndex(t, uvs.size());
                        p = next;
                    }
                    if (*p == '/') {
                        ++p;
                        const long n = std::strtol(p, &next, 10);
                        if (next != p) c.normal = resolveIndex(n, normals.size());
                        p = next;
                    }
                }
                face.push_back(c);
            }
            for (size_t i = 2; i < face.size(); ++i) {
                corners.insert(corners.end(), {face[0], face[i - 1], face[i]});
                materials.push_back(material);
            }
        } else if (text.compare(static_cast<size_t>(p - text.c_str()), 7, "mtllib ") == 0) {
            p += 7;
            readMaterials(model, files::normalized(files::toUtf8(files::toPath(path).parent_path() / files::toPath(restOfLine()))), materialIds);
        } else if (text.compare(static_cast<size_t>(p - text.c_str()), 7, "usemtl ") == 0) {
            p += 7;
            const auto it = materialIds.find(restOfLine());
            material      = it == materialIds.end() ? -1 : it->second;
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
        const glm::vec3 a = positions[size_t(c[0].position)];
        glm::vec3       n = glm::cross(positions[size_t(c[1].position)] - a, positions[size_t(c[2].position)] - a);
        if (c[0].normal >= 0 && c[1].normal >= 0 && c[2].normal >= 0) {
            // Wind counter-clockwise as seen from the side the file's normals point to.
            const glm::vec3 authored = normals[size_t(c[0].normal)] + normals[size_t(c[1].normal)] + normals[size_t(c[2].normal)];
            if (glm::dot(n, authored) < 0.0f) { std::swap(c[1], c[2]); n = -n; }
        }
        faceNormals[t] = n;
        for (int k = 0; k < 3; ++k) facesAt[size_t(c[k].position)].push_back(static_cast<uint32_t>(t));
    }

    auto safeNormalize = [](const glm::vec3& v) {
        const float len = glm::length(v);
        return len > 1e-20f ? v / len : glm::vec3(0, 1, 0);
    };

    MeshData&                                        mesh = model.data;
    std::unordered_map<Corner, uint32_t, CornerHash> shared;
    std::map<int, std::vector<uint32_t>>             byMaterial;
    for (size_t i = 0; i < corners.size(); ++i) {
        const Corner&   c      = corners[i];
        const glm::vec2 uv     = c.uv >= 0 ? uvs[size_t(c.uv)] : glm::vec2(0.0f);
        auto&           target = byMaterial[materials[i / 3]];
        if (c.normal >= 0) {
            auto [it, added] = shared.try_emplace(c, static_cast<uint32_t>(mesh.vertices.size()));
            if (added) mesh.vertices.push_back({positions[size_t(c.position)], safeNormalize(normals[size_t(c.normal)]), uv});
            target.push_back(it->second);
        } else {
            // No normals in the file: smooth across faces that meet at less than 45 degrees.
            const glm::vec3 own = safeNormalize(faceNormals[i / 3]);
            glm::vec3       sum(0.0f);
            for (uint32_t t : facesAt[size_t(c.position)]) {
                if (glm::dot(safeNormalize(faceNormals[t]), own) > 0.7071f) sum += faceNormals[t];
            }
            target.push_back(static_cast<uint32_t>(mesh.vertices.size()));
            mesh.vertices.push_back({positions[size_t(c.position)], safeNormalize(sum), uv});
        }
    }

    if (!model.materials.empty() && byMaterial.count(-1)) {
        Material fallback;
        fallback.name      = "Default";
        fallback.metallic  = 0.0f;
        fallback.roughness = 0.8f;
        model.materials.push_back(fallback);
    }
    for (const auto& [id, list] : byMaterial) {
        const int index = id < 0 ? std::max(static_cast<int>(model.materials.size()) - 1, 0) : id;
        mesh.parts.push_back({static_cast<uint32_t>(mesh.indices.size()), static_cast<uint32_t>(list.size()), index});
        mesh.indices.insert(mesh.indices.end(), list.begin(), list.end());
    }
    return model;
}
