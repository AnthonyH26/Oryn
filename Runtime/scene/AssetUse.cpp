#include "scene/AssetUse.h"

#include "assets/Files.h"
#include "audio/SoundLibrary.h"
#include "render/MeshLibrary.h"
#include "render/TextureLibrary.h"
#include "ui/Font.h"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <string_view>
#include <variant>

namespace assets {
namespace {

thread_local int later = 0;

// Calls the functions with each path and its id.
template <typename E, typename Model, typename Texture, typename Sound, typename Font>
void forEach(E& e, Model&& model, Texture&& texture, Sound&& sound, Font&& font) {
    if (auto& m = e.template get<MeshRenderer>(); m && !m->modelPath.empty()) model(m->modelPath, m->modelId);
    if (auto& s = e.template get<Surface>()) {
        for (int i = 0; i < static_cast<int>(TextureSlot::Count); ++i) {
            auto& map = textureRef(*s, static_cast<TextureSlot>(i));
            texture(map.path, isColor(static_cast<TextureSlot>(i)), map.id);
        }
    }
    if (auto& u = e.template get<UiElement>()) {
        texture(u->image, true, u->imageId);
        if (!u->font.empty()) font(u->font, u->fontId);
    }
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
                [&](const std::string& path, bool srgb, int) { if (!path.empty()) f.textures.insert({path, srgb}); }, [&](const std::string& path, int) { f.sounds.insert(path); }, [](const std::string&, int) {});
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
                [&](const std::string& path, int& id) { if ((id = SoundLibrary::load(path, error)) < 0) missing("Sound", path); },
                [&](const std::string& path, int& id) { if ((id = font::load(path, error)) < 0) missing("Font", path); });
        if (auto& m = e.get<MeshRenderer>(); m && m->block) m->modelId = MeshLibrary::load(*m->block);
        if (const auto& a = e.get<Animator>()) for (const std::string& path : a->clipFiles) if (!MeshLibrary::loadClips(path, error)) missing("Animation", path);
    }
}

std::optional<std::string> renamedScene(const Moved& m, const std::string& text) {
    constexpr const char* kScene = ".scene";
    const auto plain = [](std::string s) {
        std::ranges::replace(s, '\\', '/');
        std::ranges::transform(s, s.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; });
        return s;
    };
    if (text.empty() || text.size() > 500 || files::extension(m.from) != kScene) return std::nullopt;
    const bool        written = files::extension(text) == kScene;
    const std::string from    = plain(m.from);
    std::string       name    = plain(text) + (written ? "" : kScene);
    while (name.starts_with("../") || name.starts_with("./")) name.erase(0, name.find('/') + 1);
    if (name.size() >= from.size() || !from.ends_with(name) || from[from.size() - name.size() - 1] != '/') return std::nullopt;
    const size_t folder = text.find_last_of("/\\");
    std::string  now    = files::fileName(m.to);
    if (!written) now.erase(now.size() - std::string_view(kScene).size());
    return (folder == std::string::npos ? "" : text.substr(0, folder + 1)) + now;
}

bool aboutScenes(const std::string& property, const std::string& text) {
    std::string name = property;
    std::ranges::transform(name, name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return name.find("scene") != std::string::npos || files::extension(text) == ".scene";
}

bool moved(EntityData& e, const Moved& m) {
    bool       any     = false;
    const auto correct = [&](std::string& path) {
        if (path.empty() || !m.within(path)) return;
        path = m.of(path);
        any  = true;
    };
    forEach(e, [&](std::string& path, int) { correct(path); }, [&](std::string& path, bool, int) { correct(path); }, [&](std::string& path, int) { correct(path); }, [&](std::string& path, int) { correct(path); });
    if (auto& s = e.get<Surface>()) correct(s->file);
    if (auto& p = e.get<PrefabPart>()) correct(p->file);
    if (auto& a = e.get<Animator>()) {
        const auto        stem = [](const std::string& path) { return files::toUtf8(files::toPath(files::fileName(path)).stem()); };
        const std::string from = stem(m.from), to = stem(m.to);
        for (std::string& path : a->clipFiles) {
            correct(path);
            if (path != m.to || from == to) continue;
            const auto rename = [&](std::string& clip) { if (clip == from || clip.starts_with(from + "/")) clip = to + clip.substr(from.size()); };
            for (AnimationLayer& l : a->layers) {
                for (AnimationState& s : l.states) {
                    rename(s.clip);
                    for (auto& p : s.points) rename(p.clip);
                }
            }
            for (AnimationMark& mark : a->marks) rename(mark.clip);
        }
    }
    if (auto& s = e.get<Scripts>()) {
        for (auto& file : s->files) {
            const std::filesystem::path before = files::toPath(file.path).parent_path();
            correct(file.path);
            const std::filesystem::path now = files::toPath(file.path).parent_path();
            for (auto& [name, value] : file.values) {  // paths in them are relative to the script
                std::string* text = std::get_if<std::string>(&value);
                if (text && m.names && aboutScenes(name, *text)) {
                    if (auto scene = renamedScene(m, *text)) {
                        *text = std::move(*scene);
                        any   = true;
                        continue;
                    }
                }
                if (!text || text->size() > 500 || files::extension(*text).empty() || files::toPath(*text).is_absolute()) continue;
                const std::string was = files::normalized(files::toUtf8(before / files::toPath(*text))), is = m.of(was);
                std::error_code   ec;
                if ((is == was && before == now) || !std::filesystem::exists(files::toPath(is), ec)) continue;
                const std::filesystem::path relative = files::toPath(is).lexically_relative(now);
                if (relative.empty()) continue;
                const std::u8string written = relative.generic_u8string();
                *text = {written.begin(), written.end()};
                any   = true;
            }
        }
    }
    return any;
}

}  // namespace assets
