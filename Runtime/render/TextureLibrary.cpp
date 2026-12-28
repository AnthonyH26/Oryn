#include "render/TextureLibrary.h"

#include "assets/Files.h"
#include "core/Jobs.h"

#include <algorithm>
#include <deque>
#include <optional>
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
    // Most requests repeat an earlier one exactly.
    if (const int id = find(requested, srgb); id >= 0 && get(id).loaded) return id;
    const std::string path = files::normalized(requested);
    if (const int id = find(path, srgb); id >= 0 && get(id).loaded) return id;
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
    t.loaded   = true;
    ++t.version;
    return id;
}

void preload(const std::vector<Request>& requests) {
    std::vector<Request> todo;
    for (const Request& r : requests) {
        const std::string path = files::normalized(r.path);
        const int         id   = find(path, r.srgb);
        const bool        twice = std::any_of(todo.begin(), todo.end(), [&](const Request& t) { return t.path == path && t.srgb == r.srgb; });
        if (!twice && (id < 0 || !get(id).loaded)) todo.push_back({path, r.srgb});
    }
    std::vector<std::optional<Image>> images(todo.size());
    jobs::parallelFor(todo.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            try {
                images[i] = loadImage(todo[i].path);
            } catch (const std::exception&) {
                // load() reports it.
            }
        }
    });
    for (size_t i = 0; i < todo.size(); ++i) if (images[i]) put(todo[i].path, std::move(*images[i]), todo[i].srgb, {});
}

void releaseUnused(const std::set<int>& used) {
    for (int id = 0; id < count(); ++id) {
        Texture& t = textures()[static_cast<size_t>(id)];
        if (used.count(id) || !t.loaded || t.path.starts_with(kOwn)) continue;
        t.image  = {};
        t.loaded = false;
        ++t.version;
    }
}

const Texture& get(int id) { return textures().at(static_cast<size_t>(id)); }
int            count() { return static_cast<int>(textures().size()); }
void           releasePixels(int id) { textures().at(static_cast<size_t>(id)).image = {}; }

bool reload(const std::string& path, std::string& error) {
    for (const bool srgb : {true, false}) {
        const int id = find(path, srgb);
        if (id < 0 || !get(id).loaded) continue;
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
