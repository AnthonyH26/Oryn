#include "scene/AssetUse.h"

#include "audio/SoundLibrary.h"
#include "render/MeshLibrary.h"
#include "render/TextureLibrary.h"

namespace assets {
namespace {

thread_local int later = 0;

// Calls the functions with each path and its id.
template <typename E, typename Model, typename Texture, typename Sound>
void forEach(E& e, Model&& model, Texture&& texture, Sound&& sound) {
    if (auto& m = e.template get<MeshRenderer>(); m && !m->modelPath.empty()) model(m->modelPath, m->modelId);
    if (auto& s = e.template get<Surface>()) {
        for (int i = 0; i < static_cast<int>(TextureSlot::Count); ++i) {
            auto& map = textureRef(*s, static_cast<TextureSlot>(i));
            texture(map.path, isColor(static_cast<TextureSlot>(i)), map.id);
        }
    }
    if (auto& u = e.template get<UiElement>()) texture(u->image, true, u->imageId);
    if (auto& p = e.template get<ParticleEmitter>()) texture(p->texture, true, p->textureId);
    if (auto& a = e.template get<AudioSource>(); a && !a->path.empty()) sound(a->path, a->soundId);
    if (auto& t = e.template get<Terrain>()) {
        for (auto& p : t->plants) if (!p.modelPath.empty()) model(p.modelPath, p.modelId);
        for (auto& l : t->layers) texture(l.colorMap.path, true, l.colorMap.id), texture(l.normalMap.path, false, l.normalMap.id), texture(l.metallicRoughnessMap.path, false, l.metallicRoughnessMap.id);
    }
}

}  // namespace

Later::Later() { ++later; }
Later::~Later() { --later; }
bool Later::now() { return later > 0; }

Files wanted(std::span<const EntityData> entities) {
    Files f;
    for (const EntityData& e : entities) {
        forEach(e, [&](const std::string& path, int) { f.models.insert(path); },
                [&](const std::string& path, bool srgb, int) { if (!path.empty()) f.textures.insert({path, srgb}); }, [&](const std::string& path, int) { f.sounds.insert(path); });
        if (const auto& a = e.get<Animator>()) f.clips.insert(a->clipFiles.begin(), a->clipFiles.end());
    }
    return f;
}

void resolve(std::span<EntityData> entities, std::string& warning) {
    const Files                          f = wanted(entities);
    std::vector<TextureLibrary::Request> requests;
    for (const auto& [path, srgb] : f.textures) requests.push_back({path, srgb});
    MeshLibrary::preload({f.models.begin(), f.models.end()});
    MeshLibrary::preloadClips({f.clips.begin(), f.clips.end()});
    TextureLibrary::preload(requests);
    SoundLibrary::preload({f.sounds.begin(), f.sounds.end()});
    std::string error;
    const auto  missing = [&](const char* what, const std::string& path) { warning = std::string(what) + " \"" + files::fileName(path) + "\" is missing or unreadable: " + error; };
    for (EntityData& e : entities) {
        forEach(e, [&](const std::string& path, int& id) { if ((id = MeshLibrary::load(path, error)) < 0) missing("Model", path); },
                [&](const std::string& path, bool srgb, int& id) { if (!path.empty() && (id = TextureLibrary::load(path, srgb, error)) < 0) missing("Texture", path); },
                [&](const std::string& path, int& id) { if ((id = SoundLibrary::load(path, error)) < 0) missing("Sound", path); });
        if (auto& m = e.get<MeshRenderer>(); m && m->block) m->modelId = MeshLibrary::load(*m->block);
        if (const auto& a = e.get<Animator>()) for (const std::string& path : a->clipFiles) if (!MeshLibrary::loadClips(path, error)) missing("Animation", path);
    }
}

}  // namespace assets
