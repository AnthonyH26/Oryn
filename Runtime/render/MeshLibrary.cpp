#include "render/MeshLibrary.h"

#include "assets/Lods.h"
#include "assets/ModelImporter.h"
#include "core/Jobs.h"
#include "render/TextureLibrary.h"

#include <algorithm>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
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

// Path as the asset has it -> id. Nothing is ever taken out of assets().
std::unordered_map<std::string, int>& idOf() {
    static std::unordered_map<std::string, int> i;
    return i;
}

int find(const std::string& path) {
    const auto it = idOf().find(path);
    return it == idOf().end() ? -1 : it->second;
}

// Files with animations for other models.
struct ClipFile {
    ImportedModel content;
    std::string   error;  // why it cannot be used; it is tried again when it changes
    int           version = 1;
};
std::map<std::string, ClipFile>& clipFiles() {
    static std::map<std::string, ClipFile> c;
    return c;
}

struct Combined {
    ClipSet  set;
    uint64_t generation = 0;  // at which it was last checked
    std::vector<int> versions;    // of the model and the files
};
std::map<std::pair<int, std::vector<std::string>>, std::unique_ptr<Combined>>& combined() {
    static std::map<std::pair<int, std::vector<std::string>>, std::unique_ptr<Combined>> c;
    return c;
}

uint64_t currentGeneration = 1;

// Can run on any thread.
ClipFile readClips(const std::string& path) {
    ClipFile f;
    try {
        f.content = importClips(path);
    } catch (const std::exception& e) {
        f.error = *e.what() ? e.what() : "it could not be read";
    }
    return f;
}

ClipFile& clipFile(const std::string& path) {
    const auto it = clipFiles().find(path);
    return it != clipFiles().end() ? it->second : clipFiles().emplace(path, readClips(path)).first->second;
}

// Can run on any thread.
ImportedModel importWithLods(const std::string& path) {
    ImportedModel model = importModel(path);
    if (!model.prepared) buildLods(model.data);
    return model;
}

std::vector<int> putTextures(const std::string& path, std::vector<ImportedTexture>& textures) {
    std::vector<int> ids;
    for (size_t i = 0; i < textures.size(); ++i) {
        ImportedTexture& t = textures[i];
        ids.push_back(TextureLibrary::put(path + "#" + std::to_string(i), std::move(t.image), t.srgb, t.sampler));
    }
    return ids;
}

// Registers the textures of the model. Parts have none of their own; `ids` are those that they share.
Asset build(const std::string& path, ImportedModel model, std::vector<int> ids = {}) {
    if (!model.textures.empty()) ids = putTextures(path, model.textures);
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

int add(const std::string& path, ImportedModel model, std::vector<int> textures = {}) {
    Asset     asset = build(path, std::move(model), std::move(textures));
    const int id    = find(path);
    if (id < 0) {
        assets().push_back(std::move(asset));
        return idOf()[path] = count() - 1;
    }
    Asset& old    = assets()[static_cast<size_t>(id)];
    asset.version = old.version + 1;
    ++currentGeneration;
    old           = std::move(asset);
    return id;
}

// Files that were read for their parts, so that asking for one after another, or for several at once, reads them once.
struct ReadParts {
    ImportedParts content;
    bool          taken = false;  // the meshes were moved into the library
};
struct Reading {
    std::mutex               busy;
    std::weak_ptr<ReadParts> parts;
};

// Can run on any thread.
std::shared_ptr<ReadParts> readParts(const std::string& path, bool again = false) {
    static std::mutex                                                   mutex;
    static std::unordered_map<std::string, std::shared_ptr<Reading>> files;
    std::shared_ptr<Reading>                                            reading;
    {
        const std::lock_guard lock(mutex);
        std::shared_ptr<Reading>& r = files[path];
        if (!r) r = std::make_shared<Reading>();
        reading = r;
    }
    const std::lock_guard lock(reading->busy);
    if (auto known = reading->parts.lock(); known && !again) return known;
    auto parts     = std::make_shared<ReadParts>();
    parts->content = importParts(path);
    if (!parts->content.prepared) {
        std::vector<ImportedParts::Mesh>& meshes = parts->content.meshes;
        jobs::parallelFor(meshes.size(), 1, [&](size_t begin, size_t end) { for (size_t i = begin; i < end; ++i) if (!meshes[i].model.data.indices.empty()) buildLods(meshes[i].model.data); });
    }
    reading->parts = parts;
    return parts;
}

// Those that are not there yet, or only those that are, if the file has changed.
void addParts(const std::string& path, std::shared_ptr<ReadParts> parts, bool changed = false) {
    const auto wanted = [&](const ImportedParts::Mesh& m) {
        const int id = find(path + "#" + m.name);
        return (id >= 0 && get(id).loaded) == changed;
    };
    if (std::ranges::none_of(parts->content.meshes, wanted)) return;
    if (parts->taken) parts = readParts(path, true);
    parts->taken = true;
    ImportedParts&         p   = parts->content;
    const std::vector<int> ids = putTextures(path, p.textures);
    for (ImportedParts::Mesh& m : p.meshes) {
        if (!wanted(m) || m.model.data.indices.empty()) continue;
        const glm::vec3 half = m.model.halfExtents;
        const float     size = m.model.originalSize;
        m.model.sources = p.sources;
        add(path + "#" + m.name, std::move(m.model), ids);
        m.model              = {};
        m.model.halfExtents  = half;  // still needed for placing it
        m.model.originalSize = size;
    }
}

}  // namespace

int load(const BuildingBlock& block) {
    const std::string key = block.key();
    if (const auto it = known().find(key); it != known().end() && get(it->second).loaded) return it->second;
    ImportedModel model;
    model.data        = buildMesh(block);
    model.halfExtents = glm::vec3(0.0f);
    for (const Vertex& v : model.data.vertices) model.halfExtents = glm::max(model.halfExtents, glm::abs(v.position));
    return known()[key] = add(key, std::move(model));
}

std::shared_ptr<const ImportedParts> loadParts(const std::string& requested) {
    const std::string path  = files::normalized(requested);
    const auto        parts = readParts(path);
    addParts(path, parts);
    return {parts, &parts->content};
}

void preload(const std::vector<std::string>& requested) {
    std::vector<std::string> paths, files;
    for (const std::string& r : requested) {
        const std::string path = files::normalized(r);
        const int         id   = find(path);
        if (id >= 0 && get(id).loaded) continue;
        const PartPath            part = splitPart(path);
        std::vector<std::string>& list = part.part.empty() ? paths : files;
        if (std::find(list.begin(), list.end(), part.file) == list.end()) list.push_back(part.file);
    }
    std::vector<std::shared_ptr<ReadParts>> parts(files.size());
    jobs::parallelFor(files.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            try {
                parts[i] = readParts(files[i]);
            } catch (const std::exception&) {
                // load() reports it.
            }
        }
    });
    for (size_t i = 0; i < files.size(); ++i) if (parts[i]) addParts(files[i], std::move(parts[i]));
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

const ClipSet* withClips(int modelId, const std::vector<std::string>& files) {
    if (modelId < 0 || get(modelId).rig.empty()) return nullptr;
    std::unique_ptr<Combined>& entry = combined()[{modelId, files}];
    if (!entry) entry = std::make_unique<Combined>();
    if (entry->generation == currentGeneration) return &entry->set;
    entry->generation = currentGeneration;
    std::vector<int> versions{get(modelId).version};
    for (const std::string& f : files) versions.push_back(clipFile(f).version);
    if (versions == entry->versions) return &entry->set;
    entry->versions = std::move(versions);

    ClipSet& set = entry->set;
    set.rig      = get(modelId).rig;
    set.notes.clear();
    ++set.version;
    std::set<std::string> names;
    for (const AnimationClip& c : set.rig.clips) names.insert(c.name);
    const Rig& own = get(modelId).rig;
    for (const std::string& path : files) {
        const ClipFile&   file = clipFile(path);
        const std::string name = files::fileName(path), stem = name.substr(0, name.rfind('.'));
        if (!file.error.empty()) {
            set.notes.push_back(name + " cannot be used: " + file.error);
            continue;
        }
        const Rig&                 from = file.content.rig;
        std::vector<AnimationClip> fitted(from.clips.size());
        std::vector<int>           matched(from.clips.size()), moved(from.clips.size());
        jobs::parallelFor(fitted.size(), 1, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) fitted[i] = clips::fit(from, from.clips[i], own, matched[i], moved[i]);
        });
        int most = 0, of = 0;
        for (size_t i = 0; i < fitted.size(); ++i) {
            most = std::max(most, matched[i]);
            of   = std::max(of, moved[i]);
            if (matched[i] == 0 && moved[i] > 0) continue;  // one that moves nothing is a default pose
            const std::string base = fitted.size() == 1 ? stem : stem + "/" + fitted[i].name;
            fitted[i].name         = base;
            for (int n = 2; !names.insert(fitted[i].name).second; ++n) fitted[i].name = base + " " + std::to_string(n);
            set.rig.clips.push_back(std::move(fitted[i]));
        }
        if (most == 0) set.notes.push_back(name + " moves bones with other names than those of the model");
        else if (most * 2 < of) set.notes.push_back("the model has only " + std::to_string(most) + " of the " + std::to_string(of) + " bones that " + name + " moves");
    }
    return &set;
}

bool loadClips(const std::string& requested, std::string& error) {
    const std::string path = files::normalized(requested);
    ClipFile&         file = clipFile(path);
    if (!file.error.empty()) {  // it may be there by now
        ClipFile again = readClips(path);
        if (again.error.empty()) {
            again.version = file.version + 1;
            file          = std::move(again);
            ++currentGeneration;
        }
    }
    error = file.error;
    return error.empty();
}

void preloadClips(const std::vector<std::string>& requested) {
    std::vector<std::string> paths;
    for (const std::string& r : requested) {
        const std::string path = files::normalized(r);
        if (!clipFiles().count(path) && std::find(paths.begin(), paths.end(), path) == paths.end()) paths.push_back(path);
    }
    std::vector<ClipFile> read(paths.size());
    jobs::parallelFor(paths.size(), 1, [&](size_t begin, size_t end) { for (size_t i = begin; i < end; ++i) read[i] = readClips(paths[i]); });
    for (size_t i = 0; i < paths.size(); ++i) clipFiles().emplace(paths[i], std::move(read[i]));
}

uint64_t generation() { return currentGeneration; }

void release(const std::set<int>& models, const std::set<int>& textures) {
    std::set<std::string> clips;
    for (const auto& [path, file] : clipFiles()) clips.insert(path);
    releaseUnused(models, textures, clips);
}

void releaseUnused(const std::set<int>& models, std::set<int> textures, const std::set<std::string>& usedClips) {
    ++currentGeneration;
    std::erase_if(combined(), [&](const auto& c) {
        return !models.count(c.first.first) || !std::all_of(c.first.second.begin(), c.first.second.end(), [&](const std::string& f) { return usedClips.count(f) > 0; });
    });
    std::erase_if(clipFiles(), [&](const auto& c) { return !usedClips.count(c.first); });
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
        if (id < 0 || !get(id).loaded) {
            if (const PartPath part = splitPart(path); !part.part.empty()) {
                addParts(part.file, readParts(part.file));
                id = find(path);
                if (id < 0 || !get(id).loaded) throw std::runtime_error(files::fileName(part.file) + " has no part \"" + part.part + "\"");
            } else {
                id = add(path, importWithLods(path));
            }
        }
        known()[requested] = id;
        return id;
    } catch (const std::exception& e) {
        error = e.what();
        return -1;
    }
}

bool loaded(const std::string& requested) {
    if (const auto it = known().find(requested); it != known().end() && get(it->second).loaded) return true;
    const int id = find(files::normalized(requested));
    return id >= 0 && get(id).loaded;
}

std::function<size_t()> read(const std::string& requested) {
    const std::string path = files::normalized(requested);
    if (const PartPath part = splitPart(path); !part.part.empty()) {
        return [path, file = part.file, parts = readParts(part.file)]() -> size_t {
            if (loaded(path)) return 0;
            size_t bytes = 0;
            for (const ImportedParts::Mesh& m : parts->content.meshes) bytes += m.model.data.vertices.size() * sizeof(Vertex) + m.model.data.indices.size() * sizeof(uint32_t);
            for (const ImportedTexture& t : parts->content.textures) bytes += t.image.bytes().size();
            addParts(file, parts);
            return bytes;
        };
    }
    auto model = std::make_shared<ImportedModel>(importWithLods(path));
    return [path, model]() -> size_t {
        if (loaded(path)) return 0;
        size_t bytes = model->data.vertices.size() * sizeof(Vertex) + model->data.indices.size() * sizeof(uint32_t);
        for (const ImportedTexture& t : model->textures) bytes += t.image.bytes().size();
        known()[path] = add(path, std::move(*model));
        return bytes;
    };
}

bool clipsLoaded(const std::string& path) { return clipFiles().count(files::normalized(path)) > 0; }

std::function<size_t()> readClipFile(const std::string& requested) {
    const std::string path = files::normalized(requested);
    auto file = std::make_shared<ClipFile>(readClips(path));
    return [path, file]() -> size_t {
        clipFiles().emplace(path, std::move(*file));
        return 0;
    };
}

const Asset& get(int id) { return assets().at(static_cast<size_t>(id)); }
int          count() { return static_cast<int>(assets().size()); }

uint64_t reloads() { return static_cast<uint64_t>(currentGeneration); }

std::vector<std::string> reload(const std::vector<std::string>& changed, std::string& error) {
    std::vector<std::string> updated;
    for (auto& [path, file] : clipFiles()) {
        const auto& sources  = file.content.sources;
        const bool  affected = file.error.empty() ? std::any_of(sources.begin(), sources.end(), [&](const files::Stamp& s) {
            return std::find(changed.begin(), changed.end(), s.path) != changed.end() && !(files::stamp(s.path) == s);
        }) : std::find(changed.begin(), changed.end(), path) != changed.end();
        if (!affected) continue;
        ClipFile fresh = readClips(path);
        if (!fresh.error.empty()) {
            error = files::fileName(path) + ": " + fresh.error;
            continue;
        }
        fresh.version = file.version + 1;
        file          = std::move(fresh);
        ++currentGeneration;
        updated.push_back(files::fileName(path));
    }
    std::set<std::string> done;  // files of which parts are used
    for (Asset& a : assets()) {
        const bool affected = std::any_of(a.sources.begin(), a.sources.end(), [&](const files::Stamp& s) {
            return std::find(changed.begin(), changed.end(), s.path) != changed.end() && !(files::stamp(s.path) == s);
        });
        if (!affected) continue;
        if (const PartPath part = splitPart(a.path); !part.part.empty()) {
            if (!done.insert(part.file).second) continue;
            try {
                const auto            parts = readParts(part.file, true);
                std::set<std::string> there;
                for (const ImportedParts::Mesh& m : parts->content.meshes) if (!m.model.data.indices.empty()) there.insert(part.file + "#" + m.name);
                for (Asset& other : assets()) {
                    if (!other.loaded || splitPart(other.path).file != part.file || splitPart(other.path).part.empty() || there.contains(other.path)) continue;
                    error         = files::fileName(part.file) + " no longer has the part \"" + splitPart(other.path).part + "\"";
                    other.sources = parts->content.sources;  // said once
                }
                addParts(part.file, parts, true);
                if (std::find(updated.begin(), updated.end(), files::fileName(part.file)) == updated.end()) updated.push_back(files::fileName(part.file));
            } catch (const std::exception& e) {
                error = files::fileName(part.file) + ": " + e.what();
            }
            continue;
        }
        try {
            Asset fresh   = build(a.path, importWithLods(a.path));
            fresh.version = a.version + 1;
            a             = std::move(fresh);
            ++currentGeneration;
            if (std::find(updated.begin(), updated.end(), files::fileName(a.path)) == updated.end()) updated.push_back(files::fileName(a.path));
        } catch (const std::exception& e) {
            error = files::fileName(a.path) + ": " + e.what();
        }
    }
    return updated;
}

void moved(const Moved& m) {
    const auto stamps = [&](std::vector<files::Stamp>& sources) { for (files::Stamp& s : sources) s.path = m.of(s.path); };
    for (Asset& a : assets()) {
        // What was there before, and is gone.
        if (!m.within(a.path) && Moved{m.to, m.to}.within(a.path)) a.path.clear();
        a.path = m.of(a.path);
        stamps(a.sources);
    }
    std::unordered_map<std::string, int> requested;
    for (const auto& [path, id] : known()) if (!get(id).path.empty()) requested[m.of(path)] = id;
    known() = std::move(requested);
    idOf().clear();
    for (int i = 0; i < count(); ++i) idOf().emplace(get(i).path, i);  // the first one, if there are several

    // Clips are called like their file.
    std::map<std::string, ClipFile> files;
    for (auto& [path, file] : clipFiles()) if (!m.within(path)) stamps(file.content.sources), files.emplace(path, std::move(file));
    for (auto& [path, file] : clipFiles()) {
        if (!m.within(path)) continue;
        stamps(file.content.sources);
        ++file.version;
        files.insert_or_assign(m.of(path), std::move(file));
    }
    clipFiles() = std::move(files);
    std::map<std::pair<int, std::vector<std::string>>, std::unique_ptr<Combined>> sets;
    for (auto& [key, set] : combined()) {
        auto now = key;
        for (std::string& path : now.second) path = m.of(path);
        sets.insert_or_assign(std::move(now), std::move(set));
    }
    combined() = std::move(sets);
    ++currentGeneration;
}

}  // namespace MeshLibrary
