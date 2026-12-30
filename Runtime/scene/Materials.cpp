#include "scene/Materials.h"

#include "assets/JsonText.h"
#include "assets/Files.h"
#include "render/TextureLibrary.h"
#include "scene/AssetUse.h"
#include "scene/SceneJson.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

namespace materials {
namespace {

using json = nlohmann::ordered_json;

constexpr int    kVersion = 1;
constexpr size_t kMostOld = 32;

struct File {
    ContentPtr           content;
    std::string          text;           // on the disk
    bool                 dirty = false;  // the content is newer
    std::vector<Surface> old;            // contents that something else replaced while nothing in the scene used it: undo may bring them back
};

std::mutex& mutex() {
    static std::mutex m;
    return m;
}
std::map<std::string, File>& known() {
    static std::map<std::string, File> k;
    return k;
}
std::atomic<uint64_t> changes{1};

ContentPtr bare(Surface s) {
    s.file.clear();
    s.imported = false;
    for (int i = 0; i < static_cast<int>(TextureSlot::Count); ++i) textureRef(s, static_cast<TextureSlot>(i)).id = -1;
    return std::make_shared<const Surface>(std::move(s));
}

std::string textOf(const std::string& path) {
    const std::vector<uint8_t> data = files::read(path);
    return {data.begin(), data.end()};
}

std::filesystem::path folderOf(const std::string& path) { return files::toPath(path).parent_path(); }

ContentPtr parse(const std::string& text, const std::string& path) {
    if (!SceneJson::harmless(text)) throw std::runtime_error("it is damaged");
    const json j = jsontext::parse<json>(text);
    if (!j.is_object() || j.value("material", 0) < 1) throw std::runtime_error("it is not a material");
    if (j.value("material", 0) > kVersion) throw std::runtime_error("it was made by a newer version of the engine");
    const assets::Later paths;  // the textures are loaded for those who use them
    Surface             s;
    std::string         ignored;
    SceneJson::readMaterial(j, s, folderOf(path), ignored);
    return bare(std::move(s));
}

// 0.2 instead of 0.20000000298023224, which is the same float.
void shorten(json& j) {
    if (j.is_structured()) {
        for (json& x : j) shorten(x);
    } else if (j.is_number_float()) {
        char text[64] = {};
        std::to_chars(text, text + sizeof(text) - 1, j.get<float>());
        j = std::strtod(text, nullptr);
    }
}

std::string print(const Surface& s, const std::string& path) {
    json j = {{"material", kVersion}};
    j.update(SceneJson::materialValues(s, folderOf(path)));
    shorten(j);
    return j.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
}

// The values without the ids, as the textures may not be loaded.
void take(Surface& s, const Surface& content, const std::string& path) {
    Surface now = content;
    now.file    = path;
    for (int i = 0; i < static_cast<int>(TextureSlot::Count); ++i) {
        const auto                 slot = static_cast<TextureSlot>(i);
        const Surface::TextureRef& had  = textureRef(static_cast<const Surface&>(s), slot);
        Surface::TextureRef&       ref  = textureRef(now, slot);
        if (had.path == ref.path) ref.id = had.id;
    }
    s = std::move(now);
}

void updateAll(Scene& scene, const std::string& path, const Surface& content) {
    std::string ignored;
    for (auto [e, s] : scene.registry().view<Surface>().each()) {
        if (s.file != path || same(s, content)) continue;
        take(s, content, path);
        loadTextures(s, ignored);
    }
}

}  // namespace

bool isMaterialFile(const std::string& path) { return files::extension(path) == kExtension; }

uint64_t revision() { return changes; }

bool same(const Surface& a, const Surface& b) {
    if (a.color != b.color || a.gradient != b.gradient || a.roughness != b.roughness || a.metallic != b.metallic || a.emissive != b.emissive || a.tiling != b.tiling || a.imported != b.imported) return false;
    if (a.mirror != b.mirror || a.opacity != b.opacity || a.refraction != b.refraction || a.clarity != b.clarity || a.waves != b.waves) return false;
    if (a.pattern != b.pattern || a.patternColor != b.patternColor || a.patternAmount != b.patternAmount || a.patternSize != b.patternSize || a.patternSharpness != b.patternSharpness ||
        a.patternRoughness != b.patternRoughness || a.patternMetallic != b.patternMetallic || a.patternHeight != b.patternHeight || a.patternUpward != b.patternUpward) return false;
    if (a.scatter != b.scatter || a.scatterColor != b.scatterColor || a.scatterDepth != b.scatterDepth) return false;
    for (int i = 0; i < static_cast<int>(TextureSlot::Count); ++i) if (textureRef(a, static_cast<TextureSlot>(i)).path != textureRef(b, static_cast<TextureSlot>(i)).path) return false;
    return true;
}

ContentPtr find(const std::string& path) {
    const std::lock_guard lock(mutex());
    const auto            it = known().find(path);
    return it == known().end() ? nullptr : it->second.content;
}

ContentPtr load(const std::string& requested, std::string& problem) {
    if (ContentPtr c = find(requested)) return c;
    const std::string path = files::normalized(requested);
    if (ContentPtr c = find(path)) return c;
    try {
        if (!isMaterialFile(path)) throw std::runtime_error("the name of a material ends with .material");
        std::string           text    = textOf(path);
        const ContentPtr      content = parse(text, path);
        const std::lock_guard lock(mutex());
        const auto [it, isNew] = known().try_emplace(path, File{content, std::move(text), false, {}});
        return it->second.content;
    } catch (const std::exception& e) {
        problem = "The material " + files::fileName(path) + " cannot be used: " + e.what();
        return nullptr;
    }
}

void loadTextures(Surface& s, std::string& warning) {
    if (assets::Later::now()) return;
    for (int i = 0; i < static_cast<int>(TextureSlot::Count); ++i) {
        const auto           slot = static_cast<TextureSlot>(i);
        Surface::TextureRef& ref  = textureRef(s, slot);
        std::string          error;
        if (ref.path.empty() || ref.id >= 0) continue;
        ref.id = TextureLibrary::load(ref.path, isColor(slot), error);
        if (ref.id < 0) warning = "Texture \"" + files::fileName(ref.path) + "\" is missing or unreadable: " + error;
    }
}

bool use(Surface& s, const std::string& requested, std::string& warning) {
    const std::string path    = files::normalized(requested);
    const ContentPtr  content = load(path, warning);
    if (!content) return false;
    take(s, *content, path);
    loadTextures(s, warning);
    return true;
}

bool refresh(Surface& s) {
    if (s.file.empty()) return false;
    const ContentPtr content = find(s.file);
    if (!content || same(s, *content)) return false;
    take(s, *content, std::string(s.file));
    return true;
}

bool save(Scene& scene, const std::string& requested, const Surface& values, std::string& problem) {
    const std::string path = files::normalized(requested);
    if (!isMaterialFile(path)) return problem = "the name of a material ends with .material", false;
    const ContentPtr content = bare(values);
    try {
        std::string     text = print(*content, path);
        std::error_code ec;
        std::filesystem::create_directories(folderOf(path), ec);
        files::write(path, text);
        const std::lock_guard lock(mutex());
        File&                 f = known()[path];
        f.content = content, f.text = std::move(text), f.dirty = false;
        f.old.clear();
    } catch (const std::exception& e) {
        problem = e.what();
        return false;
    }
    ++changes;
    updateAll(scene, path, *content);
    return true;
}

void follow(Scene& scene, EntityId first, bool onlyFirst) {
    {
        const std::lock_guard lock(mutex());
        if (known().empty()) return;
    }
    std::map<std::string, Surface> changed;
    std::string                    last;  // mostly the same ones, one after another
    ContentPtr                     lastContent;
    const auto                     look = [&](entt::entity e, Surface& s) {
        if (s.file.empty() || (lastContent && s.file == last && same(s, *lastContent))) return;
        if (changed.contains(s.file)) return;
        const std::lock_guard lock(mutex());
        const auto            it = known().find(s.file);
        if (it == known().end()) return;
        if (same(s, *it->second.content)) {
            last = s.file, lastContent = it->second.content;
            return;
        }
        File& f = it->second;
        if (std::ranges::any_of(f.old, [&](const Surface& o) { return same(s, o); })) {  // the file is right
            changed.emplace(s.file, *f.content);
            return;
        }
        f.content = bare(scene.registry().get<Surface>(e));
        f.dirty   = true;
        ++changes;
        changed.emplace(s.file, *f.content);
    };
    if (const entt::entity e = first ? scene.findById(first) : entt::entity{entt::null}; e != entt::null) if (Surface* s = scene.registry().try_get<Surface>(e)) look(e, *s);
    if (!onlyFirst) for (auto [e, s] : scene.registry().view<Surface>().each()) look(e, s);
    for (const auto& [path, content] : changed) updateAll(scene, path, content);
}

bool write(std::string& problem) {
    std::vector<std::pair<std::string, ContentPtr>> todo;
    {
        const std::lock_guard lock(mutex());
        for (auto& [path, f] : known()) if (std::exchange(f.dirty, false)) todo.emplace_back(path, f.content);
    }
    bool good = true;
    for (const auto& [path, content] : todo) {
        try {
            std::string text = print(*content, path);
            {
                const std::lock_guard lock(mutex());
                if (known()[path].text == text) continue;
            }
            files::write(path, text);
            const std::lock_guard lock(mutex());
            known()[path].text = std::move(text);
        } catch (const std::exception& e) {
            problem = e.what();
            good    = false;
        }
    }
    return good;
}

bool reload(Scene& scene, const std::string& requested, std::string& problem) {
    const std::string path   = files::normalized(requested);
    const ContentPtr  before = find(path);
    if (!before) return false;  // nobody uses it
    ContentPtr now;
    try {
        std::string text = textOf(path);
        {
            const std::lock_guard lock(mutex());
            if (known()[path].text == text) return false;
        }
        now = parse(text, path);
        const bool            used = users(scene, path) > 0;
        const std::lock_guard lock(mutex());
        File&                 f = known()[path];
        f.content = now, f.text = std::move(text), f.dirty = false;
        std::erase_if(f.old, [&](const Surface& o) { return same(o, *now); });
        if (!used) f.old.push_back(*before);
        if (f.old.size() > kMostOld) f.old.erase(f.old.begin());
    } catch (const std::exception& e) {
        problem = files::fileName(path) + ": " + e.what();
        return false;
    }
    if (same(*before, *now)) return false;
    ++changes;
    updateAll(scene, path, *now);
    return true;
}

int users(const Scene& scene, const std::string& path) {
    int n = 0;
    for (const auto [e, s] : scene.registry().view<const Surface>().each()) n += s.file == path;
    return n;
}

void moved(const Moved& m) {
    const auto correct = [&](Surface& s) { for (int i = 0; i < static_cast<int>(TextureSlot::Count); ++i) if (auto& ref = textureRef(s, static_cast<TextureSlot>(i)); !ref.path.empty()) ref.path = m.of(ref.path); };
    const std::lock_guard       lock(mutex());
    std::map<std::string, File> now;
    for (const bool inside : {false, true}) {
        for (auto& [path, f] : known()) {
            if (m.within(path) != inside) continue;
            Surface content = *f.content;
            correct(content);
            f.content = std::make_shared<const Surface>(std::move(content));
            for (Surface& s : f.old) correct(s);
            const std::string at = m.of(path);
            try {
                f.text = textOf(at);
            } catch (const std::exception&) {
                // It is missing, as before.
            }
            now.insert_or_assign(at, std::move(f));
        }
    }
    known() = std::move(now);
    ++changes;
}

}  // namespace materials
