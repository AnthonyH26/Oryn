#include "audio/SoundLibrary.h"

#include "assets/Files.h"
#include "core/Jobs.h"

#include <algorithm>
#include <deque>
#include <stdexcept>
#include <unordered_map>

namespace SoundLibrary {
namespace {

struct Library {
    std::deque<Sound>                    sounds;
    std::unordered_map<std::string, int> byPath;
};
Library& library() {
    static Library l;
    return l;
}

Sound& entry(const std::string& path, int& id) {
    Library& l              = library();
    const auto [it, added]  = l.byPath.emplace(path, static_cast<int>(l.sounds.size()));
    if (added) l.sounds.push_back({path, nullptr});
    id = it->second;
    return l.sounds[static_cast<size_t>(id)];
}

}  // namespace

bool loaded(const std::string& path) {
    const auto it = library().byPath.find(path);
    return it != library().byPath.end() && get(it->second).data;
}

std::function<size_t()> read(const std::string& requested) {
    const std::string path = files::normalized(requested);
    auto data = std::make_shared<const SoundData>(loadSound(path));
    return [path, data]() -> size_t {
        int id = -1;
        if (!loaded(path)) entry(path, id).data = data;
        return 0;
    };
}

int load(const std::string& requested, std::string& error) {
    const auto known = library().byPath.find(requested);
    if (known != library().byPath.end() && get(known->second).data) return known->second;
    const std::string path = files::normalized(requested);
    try {
        std::shared_ptr<const SoundData> data;
        if (!loaded(path)) data = std::make_shared<const SoundData>(loadSound(path));
        int    id = -1;
        Sound& s  = entry(path, id);
        if (data) s.data = std::move(data);
        return id;
    } catch (const std::exception& e) {
        error = e.what();
        return -1;
    }
}

void preload(const std::vector<std::string>& paths) {
    std::vector<std::string> todo;
    for (const std::string& p : paths) if (std::string path = files::normalized(p); !loaded(path)) todo.push_back(std::move(path));
    std::sort(todo.begin(), todo.end());
    todo.erase(std::unique(todo.begin(), todo.end()), todo.end());
    std::vector<std::shared_ptr<const SoundData>> read(todo.size());
    jobs::parallelFor(todo.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            try {
                read[i] = std::make_shared<const SoundData>(loadSound(todo[i]));
            } catch (const std::exception&) {
                // load() reports it.
            }
        }
    });
    int id = -1;
    for (size_t i = 0; i < todo.size(); ++i) if (read[i]) entry(todo[i], id).data = std::move(read[i]);
}

const Sound& get(int id) { return library().sounds.at(static_cast<size_t>(id)); }

void releaseUnused(const std::set<int>& used) {
    for (size_t i = 0; i < library().sounds.size(); ++i) if (!used.count(static_cast<int>(i))) library().sounds[i].data = nullptr;
}

bool reload(const std::string& requested, std::string& error) {
    const std::string path = files::normalized(requested);
    if (!loaded(path)) return false;
    try {
        auto data = std::make_shared<const SoundData>(loadSound(path));
        int  id   = -1;
        entry(path, id).data = std::move(data);
        return true;
    } catch (const std::exception& e) {
        error = files::fileName(path) + ": " + e.what();
        return false;
    }
}

void moved(const Moved& m) {
    Library& l = library();
    std::unordered_map<std::string, int> byPath;
    for (const auto& [path, id] : l.byPath) if (!m.within(path)) byPath.emplace(path, id);
    for (const auto& [path, id] : l.byPath) if (m.within(path)) byPath[m.of(path)] = id;
    for (Sound& s : l.sounds) s.path = m.of(s.path);
    l.byPath = std::move(byPath);
}

}  // namespace SoundLibrary
