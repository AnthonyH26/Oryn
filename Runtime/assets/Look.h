#pragma once

#include "assets/Files.h"
#include "render/Material.h"
#include "render/Mesh.h"

#include <glm/glm.hpp>

#include <algorithm>
#include <cmath>
#include <map>
#include <string>

// For the previews of materials and prefabs.
namespace previews {

inline std::string besides(const std::string& file, const std::string& name) { return name.empty() ? name : files::normalized(files::toUtf8(files::toPath(file).parent_path() / files::toPath(name))); }


// The material of an entity or of a file, as far as it matters here. The JSON is what SceneIO.cpp writes.
struct Look {
    glm::vec3                          color{0.8f};
    float                              roughness = 0.45f, metallic = 0.0f, emissive = 0.0f, tiling = 1.0f;
    bool                               gradient = false, imported = false;
    std::map<std::string, std::string> maps;  // absolute

    template <typename Json>
    void read(const Json& j, const std::string& file) {
        if (const auto c = j.find("color"); c != j.end() && c->is_array() && c->size() == 3) for (int i = 0; i < 3; ++i) color[i] = std::clamp((*c)[static_cast<size_t>(i)].template get<float>(), 0.0f, 1.0f);
        roughness = j.value("roughness", roughness), metallic = j.value("metallic", metallic), emissive = j.value("emissive", emissive), tiling = j.value("tiling", tiling);
        gradient = j.value("gradient", gradient), imported = j.value("imported", imported);
        for (const char* key : {"colorMap", "normalMap", "metallicRoughnessMap", "occlusionMap", "emissiveMap"}) {
            const auto it = j.find(key);
            if (it == j.end()) continue;
            const std::string map = it->is_string() ? besides(file, it->template get<std::string>()) : "";
            if (map.empty()) maps.erase(key);
            else maps[key] = map;
        }
    }
    // Without its textures, which the caller has to add.
    Material material() const {
        Material m;
        m.baseColor   = glm::vec4(gradient ? glm::vec3(1.0f) : glm::pow(color, glm::vec3(2.2f)), 1.0f);
        m.emissive    = glm::pow(color, glm::vec3(2.2f)) * emissive;
        m.emissiveMap = maps.contains("emissiveMap") ? 0 : -1;
        m.roughness = roughness, m.metallic = metallic;
        return m;
    }
    void apply(MeshData& mesh) const {
        for (Vertex& v : mesh.vertices) {
            v.uv *= tiling;
            if (!gradient) continue;
            const float     hue = std::atan2(v.position.z, v.position.x) / 6.2831853f + 0.5f + v.position.y * 0.35f;
            const glm::vec3 k   = glm::abs(glm::fract(glm::vec3(hue) + glm::vec3(1.0f, 2.0f / 3.0f, 1.0f / 3.0f)) * 6.0f - 3.0f);
            v.setColor(glm::vec4(glm::pow(glm::mix(glm::vec3(1.0f), glm::clamp(k - 1.0f, 0.0f, 1.0f), 0.8f), glm::vec3(2.2f)), 1.0f));
        }
    }
};

}  // namespace previews
