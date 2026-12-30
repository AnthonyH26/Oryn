#include "render/TextureLibrary.h"

#include "assets/Files.h"
#include "assets/TextureCache.h"
#include "core/Jobs.h"

#include <algorithm>
#include <deque>
#include <memory>
#include <optional>
#include <stdexcept>
#include <unordered_map>
#include <utility>

namespace TextureLibrary {
namespace {

std::deque<Texture>& textures() {
    static std::deque<Texture> t;
    return t;
}

// Path -> id, for data and for colors.
std::unordered_map<std::string, int>& known(bool srgb) {
    static std::unordered_map<std::string, int> k[2];
    return k[srgb];
}

int find(const std::string& path, bool srgb) {
    const auto it = known(srgb).find(path);
    return it == known(srgb).end() ? -1 : it->second;
}

}  // namespace

int cameraPicture(const std::string& name) { return find(files::kCamera + name, true); }

int load(const std::string& requested, bool srgb, std::string& error) {
    if (files::ofCamera(requested)) {
        const int id = find(requested, true);
        return id >= 0 && get(id).loaded ? id : put(requested, {1, 1, {0, 0, 0, 255}}, true, {.wrapU = SamplerDesc::Clamp, .wrapV = SamplerDesc::Clamp});
    }
    // Most requests repeat an earlier one exactly.
    if (const int id = find(requested, srgb); id >= 0 && get(id).loaded) return id;
    const std::string path = files::normalized(requested);
    if (const int id = find(path, srgb); id >= 0 && get(id).loaded) return id;
    try {
        return put(path, texturecache::load(path, srgb), srgb, {});
    } catch (const std::exception& e) {
        error = e.what();
        return -1;
    }
}

int put(const std::string& path, Image image, bool srgb, const SamplerDesc& sampler) {
    int id = find(path, srgb);
    if (id < 0) {
        id = known(srgb)[path] = count();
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
        if (files::ofCamera(r.path)) continue;
        const std::string path = files::normalized(r.path);
        const int         id   = find(path, r.srgb);
        const bool        twice = std::any_of(todo.begin(), todo.end(), [&](const Request& t) { return t.path == path && t.srgb == r.srgb; });
        if (!twice && (id < 0 || !get(id).loaded)) todo.push_back({path, r.srgb});
    }
    std::vector<std::optional<Image>> images(todo.size());
    jobs::parallelFor(todo.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            try {
                images[i] = texturecache::load(todo[i].path, todo[i].srgb);
            } catch (const std::exception&) {
                // load() reports it.
            }
        }
    });
    for (size_t i = 0; i < todo.size(); ++i) if (images[i]) put(todo[i].path, std::move(*images[i]), todo[i].srgb, {});
}

bool loaded(const std::string& requested, bool srgb) {
    if (files::ofCamera(requested)) return true;
    if (const int id = find(requested, srgb); id >= 0 && get(id).loaded) return true;
    const int id = find(files::normalized(requested), srgb);
    return id >= 0 && get(id).loaded;
}

std::function<size_t()> read(const std::string& requested, bool srgb) {
    const std::string path = files::normalized(requested);
    auto image = std::make_shared<Image>(texturecache::load(path, srgb));
    return [path, srgb, image]() -> size_t {
        if (loaded(path, srgb)) return 0;
        const size_t bytes = image->bytes().size();
        put(path, std::move(*image), srgb, {});
        return bytes;
    };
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

std::function<void(int, Image&&)> uploaded;

void releasePixels(int id) {
    Image image = std::exchange(textures().at(static_cast<size_t>(id)).image, {});
    if (uploaded) uploaded(id, std::move(image));
}

bool reload(const std::string& path, std::string& error) {
    for (const bool srgb : {true, false}) {
        const int id = find(path, srgb);
        if (id < 0 || !get(id).loaded) continue;
        try {
            put(path, texturecache::load(path, srgb), srgb, get(id).sampler);
        } catch (const std::exception& e) {
            error = e.what();
            return false;
        }
    }
    return true;
}

void moved(const Moved& m) {
    for (Texture& t : textures()) {
        if (!m.within(t.path) && Moved{m.to, m.to}.within(t.path)) t.path.clear();  // was there before, and is gone
        t.path = m.of(t.path);
    }
    for (const bool srgb : {true, false}) known(srgb).clear();
    for (size_t i = 0; i < textures().size(); ++i) known(textures()[i].srgb).emplace(textures()[i].path, static_cast<int>(i));  // the first one, if there are several
}

}  // namespace TextureLibrary
