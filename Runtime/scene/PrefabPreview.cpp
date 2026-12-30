#include "assets/Look.h"
#include "assets/JsonText.h"
#include "assets/ModelImporter.h"
#include "render/Blocks.h"
#include "scene/Prefabs.h"
#include "scene/SceneJson.h"

#include <algorithm>
#include <limits>
#include <map>
#include <optional>
#include <unordered_map>

using previews::besides;
using previews::Look;
using json = SceneJson::json;

namespace {

json readJson(const std::string& path) {
    const std::vector<uint8_t> data = files::read(path);
    const std::string          text(data.begin(), data.end());
    if (!SceneJson::harmless(text)) throw std::runtime_error("the file is damaged");
    return jsontext::parse<json>(text);
}

}  // namespace

// Everything that can be seen of a prefab, as one model. What is missing is left out, and appears once it is there.
AssetPreview prefabs::preview(const std::string& path) {
    AssetPreview p;
    const json   file = readJson(path);
    if (!file.is_object() || !file.contains("prefab") || !file.contains("entities") || !file["entities"].is_array()) throw std::runtime_error("it is not a prefab");
    p.sources = {files::stamp(path)};
    const auto uses = [&](const std::string& source) {
        const files::Stamp s = files::stamp(source);
        if (std::find(p.sources.begin(), p.sources.end(), s) == p.sources.end()) p.sources.push_back(s);
    };
    const auto note = [&](const std::string& what, const std::string& why) {
        const std::string text = what + ": " + why;
        if (std::find(p.notes.begin(), p.notes.end(), text) == p.notes.end()) p.notes.push_back(text);
    };

    struct Source {  // a model that is there once, however many entities show it
        ImportedModel model;
        int           textures = 0;  // where its own ones begin in `all`
        bool          used = false;
    };
    ImportedModel                                  all;
    std::map<std::string, Source>                  models;
    std::map<std::string, ImportedParts>           parts;
    std::map<std::string, int>                     maps;
    std::unordered_map<uint64_t, WorldTransform>   places;
    std::unordered_map<uint64_t, bool>             hidden;

    const auto texture = [&](const std::string& map) {
        const auto [it, added] = maps.try_emplace(map, -1);
        if (!added) return it->second;
        uses(map);
        try {
            ImportedTexture t;
            t.image = shrinkImage(loadImage(map), 256);
            all.textures.push_back(std::move(t));
            it->second = static_cast<int>(all.textures.size()) - 1;
        } catch (const std::exception& e) {
            note(files::fileName(map), e.what());
        }
        return it->second;
    };
    const auto model = [&](const std::string& of) -> Source* {
        const auto [it, added] = models.try_emplace(of);
        Source& s              = it->second;
        if (added) {
            const PartPath part = splitPart(of);
            uses(part.file);
            try {
                if (part.part.empty()) {
                    s.model = importModel(of);
                } else {
                    auto [from, fresh] = parts.try_emplace(part.file);
                    if (fresh) from->second = importParts(part.file);
                    for (const ImportedParts::Mesh& m : from->second.meshes) if (m.name == part.part) s.model = m.model;
                    s.model.textures = from->second.textures;
                    if (s.model.data.indices.empty()) throw std::runtime_error("there is no part \"" + part.part + "\"");
                }
                for (const files::Stamp& f : s.model.sources) uses(f.path);
            } catch (const std::exception& e) {
                note(files::fileName(of), e.what());
                s.model = {};
            }
        }
        return s.model.data.indices.empty() ? nullptr : &s;
    };

    for (const json& e : file["entities"]) {
        if (!e.is_object()) continue;
        ++p.entities;
        const uint64_t id = e.value("id", uint64_t{0}), parent = e.value("parent", uint64_t{0});
        Transform      t;
        SceneJson::read(e, "position", t.position);
        SceneJson::read(e, "rotation", t.rotation);
        SceneJson::read(e, "scale", t.scale);
        const auto           above = places.find(parent);
        const WorldTransform place = above == places.end() ? WorldTransform(t) : above->second * WorldTransform(t);
        places[id]                 = place;
        const auto gone            = hidden.find(parent);
        hidden[id]                 = e.contains("hidden") || (gone != hidden.end() && gone->second);
        const auto mesh            = e.find("mesh");
        if (hidden[id] || mesh == e.end() || !mesh->is_object()) continue;

        MeshData shape;
        Source*  source = nullptr;
        if (const auto name = mesh->find("model"); name != mesh->end() && name->is_string()) {
            const std::string written = name->get<std::string>();
            source                    = model(besides(path, written));
            if (!source) continue;
            shape = source->model.data;
        } else if (const auto block = mesh->find("block"); block != mesh->end()) {
            BuildingBlock b;
            SceneJson::readBlock(*block, b);
            shape = buildMesh(b);
        } else {
            PrimitiveType     type = PrimitiveType::Cube;
            const std::string kind = mesh->value("shape", "Cube");
            for (int i = 0; i < kPrimitiveCount; ++i) if (kind == primitiveName(static_cast<PrimitiveType>(i))) type = static_cast<PrimitiveType>(i);
            shape = primitiveMesh(type);
        }

        Look look;
        if (const auto m = e.find("material"); m != e.end() && m->is_object()) {
            if (const auto shared = m->find("file"); shared != m->end() && shared->is_string()) {
                const std::string of = besides(path, shared->get<std::string>());
                uses(of);
                try {
                    look.read(readJson(of), of);
                } catch (const std::exception& error) {
                    note(files::fileName(of), error.what());
                }
            }
            look.read(*m, path);
        } else {
            look.imported = true;
        }
        const int first = static_cast<int>(all.materials.size());
        if (source && look.imported) {
            if (!source->used) {
                source->used     = true;
                source->textures = static_cast<int>(all.textures.size());
                for (const ImportedTexture& own : source->model.textures) {
                    ImportedTexture small;
                    small.image = own.image.rgba.empty() ? Image{} : shrinkImage(own.image, 256);
                    all.textures.push_back(std::move(small));
                }
            }
            for (Material m : source->model.materials) {
                if (m.baseColorMap >= 0) m.baseColorMap += source->textures;
                all.materials.push_back(std::move(m));
            }
            if (source->model.materials.empty()) all.materials.push_back(Look{}.material());
            if (shape.parts.empty()) shape.parts = {{0, static_cast<uint32_t>(shape.indices.size()), 0}};
        } else {
            Material m = look.material();
            if (const auto map = look.maps.find("colorMap"); map != look.maps.end()) m.baseColorMap = texture(map->second);
            all.materials.push_back(m);
            look.apply(shape);
            shape.parts = {{0, static_cast<uint32_t>(shape.indices.size()), 0}};
        }
        const auto vertices = static_cast<uint32_t>(all.data.vertices.size()), indices = static_cast<uint32_t>(all.data.indices.size());
        for (Vertex v : shape.vertices) {
            v.position        = place.position + place.rotation * (place.scale * v.position);
            const glm::vec3 n = place.rotation * (v.normal / glm::max(glm::abs(place.scale), glm::vec3(1e-6f)) * glm::sign(place.scale));
            v.normal          = glm::dot(n, n) > 0.0f ? glm::normalize(n) : v.normal;
            all.data.vertices.push_back(v);
        }
        for (const uint32_t i : shape.indices) all.data.indices.push_back(vertices + i);
        for (const MeshPart& part : shape.parts) all.data.parts.push_back({indices + part.firstIndex, part.indexCount, first + std::max(part.material, 0)});
    }
    p.triangles = static_cast<uint32_t>(all.data.indices.size() / 3);
    p.materials = static_cast<int>(all.materials.size());
    p.textures  = static_cast<int>(all.textures.size());
    if (p.triangles == 0) {
        p.thumbnail = {kThumbnailSize, kThumbnailSize, std::vector<uint8_t>(size_t(kThumbnailSize) * kThumbnailSize * 4, 0)};
        return p;
    }
    glm::vec3 low(std::numeric_limits<float>::max()), high(-std::numeric_limits<float>::max());
    for (const Vertex& v : all.data.vertices) low = glm::min(low, v.position), high = glm::max(high, v.position);
    p.size      = high - low;
    p.thumbnail = renderThumbnail(all);
    return p;
}
