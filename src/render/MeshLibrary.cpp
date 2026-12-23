#include "render/MeshLibrary.h"

#include "assets/ModelImporter.h"
#include "render/TextureLibrary.h"

#include <algorithm>
#include <deque>
#include <stdexcept>

namespace MeshLibrary {
namespace {

std::deque<Asset>& assets() {
    static std::deque<Asset> a;  // deque: references stay valid when models are added
    return a;
}

// Imports the file and registers its textures.
Asset build(const std::string& path) {
    ImportedModel    model = importModel(path);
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
    return {path, std::move(model.data), std::move(model.materials), model.halfExtents, model.originalSize,
            std::move(model.sources), std::move(model.notes)};
}

}  // namespace

int load(const std::string& requested, std::string& error) {
    const std::string path = files::normalized(requested);
    for (size_t i = 0; i < assets().size(); ++i) {
        if (assets()[i].path == path) return static_cast<int>(i);
    }
    try {
        assets().push_back(build(path));
        return count() - 1;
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
            Asset fresh   = build(a.path);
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
