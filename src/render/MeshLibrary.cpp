#include "render/MeshLibrary.h"

#include "assets/Lods.h"
#include "assets/ModelImporter.h"
#include "core/Jobs.h"
#include "render/TextureLibrary.h"

#include <algorithm>
#include <deque>
#include <optional>
#include <unordered_map>
#include <stdexcept>

namespace MeshLibrary {
namespace {

std::deque<Asset>& assets() {
    static std::deque<Asset> a;  // deque: references stay valid when models are added
    return a;
}

// Requested path -> id. Looking files up on disk for every entity of a large scene would take long.
std::unordered_map<std::string, int>& known() {
    static std::unordered_map<std::string, int> k;
    return k;
}

int find(const std::string& path) {
    for (size_t i = 0; i < assets().size(); ++i) {
        if (assets()[i].path == path) return static_cast<int>(i);
    }
    return -1;
}

// Can run on any thread.
ImportedModel importWithLods(const std::string& path) {
    ImportedModel model = importModel(path);
    buildLods(model.data);
    return model;
}

// Registers the textures of the model.
Asset build(const std::string& path, ImportedModel model) {
    std::vector<int> ids;
    for (size_t i = 0; i < model.textures.size(); ++i) {
        ImportedTexture& t = model.textures[i];
        ids.push_back(TextureLibrary::put(path + "#" + std::to_string(i), std::move(t.image), t.srgb, t.sampler));
    }
    for (Material& m : model.materials) {
        for (int* map : {&m.baseColorMap, &m.metallicRoughnessMap, &m.normalMap, &m.occlusionMap, &m.emissiveMap}) {
            if (*map >= 0) *map = ids[static_cast<size_t>(*map)];
        }
    }
    Asset asset{path, std::move(model.data), std::move(model.materials), model.halfExtents, model.originalSize, std::move(model.sources), std::move(model.notes)};
    asset.rig = std::move(model.rig);
    return asset;
}

}  // namespace

namespace {

int add(const std::string& path, ImportedModel model) {
    Asset     asset = build(path, std::move(model));
    const int id    = find(path);
    if (id < 0) {
        assets().push_back(std::move(asset));
        return count() - 1;
    }
    Asset& old    = assets()[static_cast<size_t>(id)];
    asset.version = old.version + 1;
    old           = std::move(asset);
    return id;
}

}  // namespace

void preload(const std::vector<std::string>& requested) {
    std::vector<std::string> paths;
    for (const std::string& r : requested) {
        const std::string path = files::normalized(r);
        const int         id   = find(path);
        if ((id < 0 || !get(id).loaded) && std::find(paths.begin(), paths.end(), path) == paths.end()) paths.push_back(path);
    }
    // In groups, so that not everything has to be in memory twice.
    const size_t group = static_cast<size_t>(jobs::threads());
    for (size_t first = 0; first < paths.size(); first += group) {
        std::vector<std::optional<ImportedModel>> models(std::min(group, paths.size() - first));
        jobs::parallelFor(models.size(), 1, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                try {
                    models[i] = importWithLods(paths[first + i]);
                } catch (const std::exception&) {
                    // load() reports it.
                }
            }
        });
        for (size_t i = 0; i < models.size(); ++i) if (models[i]) add(paths[first + i], std::move(*models[i]));
    }
}

void releaseUnused(const std::set<int>& models, std::set<int> textures) {
    for (int id = 0; id < count(); ++id) {
        Asset& a = assets()[static_cast<size_t>(id)];
        if (models.count(id)) {
            for (const Material& m : a.materials) textures.insert({m.baseColorMap, m.metallicRoughnessMap, m.normalMap, m.occlusionMap, m.emissiveMap});
        } else if (a.loaded) {
            Asset empty;
            empty.path        = a.path;
            empty.version     = a.version + 1;
            empty.loaded      = false;
            a                 = std::move(empty);
        }
    }
    TextureLibrary::releaseUnused(textures);
}

int load(const std::string& requested, std::string& error) {
    if (const auto it = known().find(requested); it != known().end() && get(it->second).loaded) return it->second;
    const std::string path = files::normalized(requested);
    try {
        int id = find(path);
        if (id < 0 || !get(id).loaded) id = add(path, importWithLods(path));
        known()[requested] = id;
        return id;
    } catch (const std::exception& e) {
        error = e.what();
        return -1;
    }
}

const Asset& get(int id) { return assets().at(static_cast<size_t>(id)); }
int          count() { return static_cast<int>(assets().size()); }

std::vector<std::string> reload(const std::vector<std::string>& changed, std::string& error) {
    std::vector<std::string> updated;
    for (Asset& a : assets()) {
        const bool affected = std::any_of(a.sources.begin(), a.sources.end(), [&](const files::Stamp& s) {
            return std::find(changed.begin(), changed.end(), s.path) != changed.end() && !(files::stamp(s.path) == s);
        });
        if (!affected) continue;
        try {
            Asset fresh   = build(a.path, importWithLods(a.path));
            fresh.version = a.version + 1;
            a             = std::move(fresh);
            updated.push_back(files::fileName(a.path));
        } catch (const std::exception& e) {
            error = files::fileName(a.path) + ": " + e.what();
        }
    }
    return updated;
}

}  // namespace MeshLibrary
