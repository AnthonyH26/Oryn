#include "render/TextureLibrary.h"

#include "assets/Files.h"

#include <deque>
#include <stdexcept>

namespace TextureLibrary {
namespace {

std::deque<Texture>& textures() {
    static std::deque<Texture> t;
    return t;
}

int find(const std::string& path, bool srgb) {
    for (size_t i = 0; i < textures().size(); ++i) {
        if (textures()[i].srgb == srgb && textures()[i].path == path) return static_cast<int>(i);
    }
    return -1;
}

}  // namespace

int load(const std::string& requested, bool srgb, std::string& error) {
    const std::string path = files::normalized(requested);
    if (const int id = find(path, srgb); id >= 0) return id;
    try {
        return put(path, loadImage(path), srgb, {});
    } catch (const std::exception& e) {
        error = e.what();
        return -1;
    }
}

int put(const std::string& path, Image image, bool srgb, const SamplerDesc& sampler) {
    int id = find(path, srgb);
    if (id < 0) {
        id = count();
        textures().push_back({path});
        textures().back().version = 0;
    }
    Texture& t = textures()[size_t(id)];
    t.width    = image.width;
    t.height   = image.height;
    t.image    = std::move(image);
    t.srgb     = srgb;
    t.sampler  = sampler;
    ++t.version;
    return id;
}

const Texture& get(int id) { return textures().at(static_cast<size_t>(id)); }
int            count() { return static_cast<int>(textures().size()); }
void           releasePixels(int id) { textures().at(static_cast<size_t>(id)).image = {}; }

bool reload(const std::string& path, std::string& error) {
    for (const bool srgb : {true, false}) {
        const int id = find(path, srgb);
        if (id < 0) continue;
        try {
            put(path, loadImage(path), srgb, get(id).sampler);
        } catch (const std::exception& e) {
            error = e.what();
            return false;
        }
    }
    return true;
}

}  // namespace TextureLibrary
