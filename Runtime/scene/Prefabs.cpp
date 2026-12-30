#include "scene/Prefabs.h"

#include "assets/JsonText.h"
#include "assets/Files.h"
#include "scene/Materials.h"
#include "scene/SceneJson.h"

#include <algorithm>
#include <fstream>
#include <map>
#include <mutex>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>

namespace prefabs {
namespace {

using json = nlohmann::ordered_json;

constexpr int         kVersion = 1;
constexpr const char* kRemoved = "~";  // in a difference: the keys that are gone. Null cannot say so, because it is a value, too

struct File {
    ContentPtr  content;
    std::string text;  // that it was made from
    uint64_t    materials = 0;  // materials::revision()
};

std::mutex& mutex() {
    static std::mutex m;
    return m;
}
std::map<std::string, File>& known() {
    static std::map<std::string, File> k;
    return k;
}

ContentPtr cached(const std::string& path) {
    const std::lock_guard lock(mutex());
    const auto            it = known().find(path);
    if (it == known().end()) return nullptr;
    File& f = it->second;
    if (f.materials != materials::revision()) {  // materials that it uses may look different now
        f.materials  = materials::revision();
        auto now     = std::make_shared<Content>(*f.content);
        bool changed = false;
        for (EntityData& e : now->parts) if (auto& s = e.get<Surface>()) changed |= materials::refresh(*s);
        if (changed) f.content = std::move(now);
    }
    return f.content;
}

// Such as those of a material that has got one since the prefab was read.
void loadTextures(std::vector<EntityData>& all) {
    std::string ignored;
    for (EntityData& e : all) if (auto& s = e.get<Surface>(); s && !s->file.empty()) materials::loadTextures(*s, ignored);
}

std::filesystem::path folderOf(const std::string& path) { return files::toPath(path).parent_path(); }

// ---- Differences ----

json difference(const json& from, const json& to) {
    json d = json::object(), gone = json::array();
    for (const auto& [key, value] : to.items()) {
        const auto it = from.find(key);
        if (it == from.end()) d[key] = value;
        else if (*it == value) continue;
        else if (it->is_object() && value.is_object()) d[key] = difference(*it, value);
        else d[key] = value;
    }
    for (const auto& [key, value] : from.items()) if (!to.contains(key)) gone.push_back(key);
    if (!gone.empty()) d[kRemoved] = std::move(gone);
    return d;
}

void apply(json& to, const json& d) {
    if (const auto it = d.find(kRemoved); it != d.end() && it->is_array()) for (const json& key : *it) if (key.is_string()) to.erase(key.get<std::string>());
    for (const auto& [key, value] : d.items()) {
        if (key == kRemoved) continue;
        const auto it = to.find(key);
        if (it != to.end() && it->is_object() && value.is_object()) apply(*it, value);
        else to[key] = value;
    }
}

// ---- Copies ----

struct Copy {
    size_t                                 root = 0;
    bool                                   nested = false;  // within another one
    std::unordered_map<EntityId, size_t>   parts;  // part number -> index
};

// Each part belongs to the nearest copy above it. If one is there twice, only the first counts; the other was duplicated.
std::vector<Copy> copiesIn(const std::vector<EntityData>& all) {
    std::vector<Copy>                    copies;
    std::unordered_map<EntityId, size_t> copyOf;  // entity -> which copy + 1
    for (size_t i = 0; i < all.size(); ++i) {
        const auto& link  = all[i].get<PrefabPart>();
        const auto  above = copyOf.find(all[i].parent);
        size_t      own   = above == copyOf.end() ? 0 : above->second;
        if (link && !link->file.empty()) {
            copies.push_back({i, own != 0, {}});
            own = copies.size();
        }
        if (!own) continue;
        copyOf[all[i].id] = own;
        if (link && link->part) copies[own - 1].parts.emplace(link->part, i);
    }
    return copies;
}

using Ids = std::unordered_map<EntityId, EntityId>;  // part number -> entity

// What a part of a copy looks like without changes of its own.
EntityData expected(const EntityData& part, const Ids& ids, const EntityData& actual, const std::string& file, bool top) {
    EntityData d = part;
    forEachReference(d, [&](EntityId& id) {
        const auto it = ids.find(id);
        id            = it == ids.end() ? 0 : it->second;
    });
    d.id     = actual.id;
    d.parent = actual.parent;
    if (top) d.name = actual.name, d.transform.position = actual.transform.position, d.transform.rotation = actual.transform.rotation;
    d.get<PrefabPart>() = PrefabPart{top ? file : "", part.id, {}, {}};
    return d;
}

json comparable(const EntityData& e, const std::filesystem::path& dir) {
    json j = SceneJson::toJson(e, dir);
    j.erase("parent");
    j.erase("prefab");
    return j;
}

json changesOf(const EntityData& was, const EntityData& is, const std::filesystem::path& dir) {
    EntityData same              = is;
    same.get<PrefabPart>() = was.get<PrefabPart>();
    if (same == was) return json::object();
    return difference(comparable(was, dir), comparable(is, dir));
}

const EntityData* find(const Content& content, EntityId part) {
    const auto it = std::ranges::find(content.parts, part, &EntityData::id);
    return it == content.parts.end() ? nullptr : &*it;
}

Ids idsOf(const Copy& copy, const std::vector<EntityData>& all) {
    Ids ids;
    for (const auto& [part, index] : copy.parts) ids[part] = all[index].id;
    return ids;
}

struct Own {
    std::unordered_map<EntityId, json> changes;  // by part
    std::unordered_set<EntityId>       removed;
};

Own ownOf(const Copy& copy, const std::vector<EntityData>& all, const Content& content, const std::filesystem::path& dir) {
    Own       own;
    const Ids ids = idsOf(copy, all);
    for (const EntityData& part : content.parts) {
        const auto it = copy.parts.find(part.id);
        if (it == copy.parts.end()) own.removed.insert(part.id);
        else if (json d = changesOf(expected(part, ids, all[it->second], "", part.id == content.parts.front().id), all[it->second], dir); !d.empty()) own.changes[part.id] = std::move(d);
    }
    return own;
}

// Makes the copy like the file, apart from what is its own.
void rebuild(std::vector<EntityData>& all, const Copy& copy, const Content& content, const Own& own, const std::filesystem::path& dir, EntityId& nextId, std::string& warning) {
    const EntityId    rootId = all[copy.root].id;
    const std::string file   = all[copy.root].get<PrefabPart>()->file;
    Ids               ids    = idsOf(copy, all);
    std::vector<const EntityData*> added;
    for (const EntityData& part : content.parts) {
        if (ids.contains(part.id) || own.removed.contains(part.id) || (part.parent && !ids.contains(part.parent))) continue;
        ids[part.id] = nextId++;
        added.push_back(&part);
    }
    for (const EntityData& part : content.parts) {
        const auto it = copy.parts.find(part.id);
        if (it == copy.parts.end()) continue;
        EntityData& e = all[it->second];
        EntityData  d = expected(part, ids, e, file, it->second == copy.root);
        if (const auto change = own.changes.find(part.id); change != own.changes.end()) {
            json j = SceneJson::toJson(d, dir);
            apply(j, change->second);
            j.erase("prefab");
            j.erase("parent");
            EntityData made;
            made.id = d.id, made.parent = d.parent;
            try {
                SceneJson::read(j, made, dir, warning);
                made.get<PrefabPart>() = d.get<PrefabPart>();
                d                      = std::move(made);
            } catch (const std::exception&) {
                // What was changed doesn't fit any more: the file is right.
            }
        }
        e = std::move(d);
    }
    // Those that the file no longer has. What is beneath them goes to their parents.
    std::unordered_set<EntityId> gone;
    for (const auto& [part, index] : copy.parts) {
        if (index == copy.root || find(content, part)) continue;
        gone.insert(all[index].id);
    }
    if (!gone.empty()) {
        std::unordered_map<EntityId, EntityId> parents;
        for (const EntityData& e : all) if (gone.contains(e.id)) parents[e.id] = e.parent;
        for (EntityData& e : all) while (gone.contains(e.parent)) e.parent = parents[e.parent];
        std::erase_if(all, [&](const EntityData& e) { return gone.contains(e.id); });
    }
    // New ones, behind everything that is beneath their parents already.
    for (const EntityData* part : added) {
        EntityData d;
        d.id     = ids[part->id];
        d.parent = part->parent ? ids[part->parent] : rootId;
        d        = expected(*part, ids, d, file, false);
        size_t at = static_cast<size_t>(std::ranges::find(all, d.parent, &EntityData::id) - all.begin()) + 1;
        std::unordered_set<EntityId> beneath{d.parent};
        while (at < all.size() && beneath.contains(all[at].parent)) beneath.insert(all[at++].id);
        all.insert(all.begin() + static_cast<std::ptrdiff_t>(std::min(at, all.size())), std::move(d));
    }
}

// Calls f(copy) for each copy of the file; the indices are looked up anew each time, because f changes them.
template <typename F>
void forEachCopy(std::vector<EntityData>& all, F&& f) {
    std::unordered_set<EntityId> done;
    for (bool more = true; more;) {
        more = false;
        // Those that come last first, so that the places of the others stay the same.
        std::vector<Copy> copies = copiesIn(all);
        for (size_t i = copies.size(); i-- > 0;) {
            if (!done.insert(all[copies[i].root].id).second) continue;
            const size_t before = all.size();
            f(copies[i]);
            if (all.size() != before && copies[i].nested) {  // the one around it has its parts elsewhere now
                more = true;
                break;
            }
        }
    }
}

// ---- Files ----

Content read(const std::string& text, const std::string& path) {
    if (!SceneJson::harmless(text)) throw std::runtime_error("it is not a prefab");
    json file = jsontext::parse<json>(text);
    if (!file.is_object() || !file.contains("prefab") || !file.contains("entities")) throw std::runtime_error("it is not a prefab");
    if (file.at("prefab").get<int>() > kVersion) throw std::runtime_error("it was made by a newer version");
    SceneState  state;
    std::string warning;
    // Without the links, as if someone had copied entities of a scene into it.
    for (json& e : file["entities"]) if (e.is_object()) e.erase("prefab");
    json scene = {{"version", file.value("version", 6)}, {"entities", std::move(file["entities"])}};
    SceneJson::read(scene, state, folderOf(path), warning);
    Content                      c;
    std::unordered_set<EntityId> ids;
    for (EntityData& e : state.entities) {
        const bool top = c.parts.empty();
        if (!e.id || !ids.insert(e.id).second || (top ? e.parent != 0 : !ids.contains(e.parent) || e.parent == e.id)) throw std::runtime_error("its parts are not one branch");
        if (top) e.transform.position = e.transform.rotation = glm::vec3(0.0f);
        c.next = std::max(c.next, e.id + 1);
        c.parts.push_back(std::move(e));
    }
    if (c.parts.empty()) throw std::runtime_error("it is empty");
    // Someone may have added parts at the end: each has to be right behind the branch of its parent.
    std::unordered_map<EntityId, std::vector<size_t>> children;
    for (size_t i = 1; i < c.parts.size(); ++i) children[c.parts[i].parent].push_back(i);
    std::vector<EntityData> ordered;
    std::vector<size_t>     next{0};
    while (!next.empty()) {
        const size_t i = next.back();
        next.pop_back();
        if (const auto of = children.find(c.parts[i].id); of != children.end()) next.insert(next.end(), of->second.rbegin(), of->second.rend());
        ordered.push_back(std::move(c.parts[i]));
    }
    c.parts = std::move(ordered);
    c.next = std::max(c.next, file.value("next", EntityId{0}));
    return c;
}

std::string textOf(const std::string& path) {
    std::ifstream in(files::toPath(path), std::ios::binary);
    if (!in) throw std::runtime_error("the file could not be opened");
    return {std::istreambuf_iterator<char>(in), {}};
}

void remember(const std::string& path, ContentPtr content, std::string text) {
    const std::lock_guard lock(mutex());
    known()[path] = {std::move(content), std::move(text), 0};
}

// All copies in the scene follow from the old content to the new one.
void follow(Scene& scene, const std::string& path, const ContentPtr& before, const Content& now, std::string& warning) {
    SceneState state   = scene.state();
    EntityId   next    = scene.nextId();
    const auto dir     = folderOf(path);
    forEachCopy(state.entities, [&](const Copy& copy) {
        if (state.entities[copy.root].get<PrefabPart>()->file != path) return;
        rebuild(state.entities, copy, now, before ? ownOf(copy, state.entities, *before, dir) : Own{}, dir, next, warning);
    });
    loadTextures(state.entities);
    if (scene.matches(state)) return;
    scene.setState(state, scene.selectedId());
    scene.reserveIds(next);
}

}  // namespace

bool isPrefabFile(const std::string& path) { return files::extension(path) == kExtension; }

ContentPtr load(const std::string& requested, std::string& problem) {
    const std::string path = files::normalized(requested);
    if (ContentPtr c = cached(path)) return c;
    try {
        std::string text    = textOf(path);
        ContentPtr  content = std::make_shared<const Content>(read(text, path));
        remember(path, content, std::move(text));
        return content;
    } catch (const std::exception& e) {
        problem = "The prefab " + files::fileName(path) + " cannot be used: " + e.what();
        return nullptr;
    }
}

entt::entity place(Scene& scene, const std::string& requested, const glm::vec3& position, std::string& problem) {
    const std::string path    = files::normalized(requested);
    const ContentPtr  content = load(path, problem);
    if (!content) return entt::null;
    const EntityId first = scene.nextId();
    Ids            ids;
    for (const EntityData& part : content->parts) ids[part.id] = first + static_cast<EntityId>(ids.size());
    scene.reserveIds(first + static_cast<EntityId>(ids.size()));
    entt::entity top = entt::null;
    for (const EntityData& part : content->parts) {
        const bool root = top == entt::null;
        EntityData d;
        d.id     = ids[part.id];
        d.parent = part.parent ? ids[part.parent] : 0;
        if (root) d.name = scene.uniqueName(part.name), d.transform.position = position;
        d = expected(part, ids, d, path, root);
        std::string ignored;
        if (auto& s = d.get<Surface>(); s && !s->file.empty()) materials::loadTextures(*s, ignored);
        const entt::entity e = scene.add(d);
        if (root) top = e;
    }
    return scene.selected = top;
}

bool save(Scene& scene, entt::entity e, const std::string& requested, std::string& problem) {
    const std::string path = files::normalized(requested);
    if (!isPrefabFile(path)) return problem = "the name of a prefab ends with .prefab", false;
    std::string      ignored;
    std::error_code  ec;
    const bool       exists = std::filesystem::exists(files::toPath(path), ec);
    const ContentPtr before = exists ? load(path, ignored) : nullptr;
    try {
        const auto*       link  = scene.find<PrefabPart>(e);
        const bool        again = link && link->file == path && before;
        if (exists && !again) throw std::runtime_error("there is a file with this name already");
        // Parts of this copy keep their numbers.
        std::vector<EntityData> branch;
        for (const entt::entity x : scene.subtree(e)) {
            if (scene.has<Terrain>(x)) throw std::runtime_error("a terrain belongs to its scene, and cannot be a part of a prefab");
            branch.push_back(scene.data(x));
        }
        branch.front().parent = 0;
        Ids                                    numbers;  // entity -> part
        EntityId                               next = again ? before->next : 1;
        const std::vector<Copy>                copies = copiesIn(branch);
        std::unordered_map<size_t, EntityId>   kept;
        if (again) for (const auto& [part, index] : copies.front().parts) if (find(*before, part)) kept[index] = part;
        for (size_t i = 0; i < branch.size(); ++i) numbers[branch[i].id] = kept.contains(i) ? kept[i] : next++;
        json entities = json::array();
        for (size_t i = 0; i < branch.size(); ++i) {
            EntityData d = branch[i];
            d.id         = numbers[d.id];
            d.parent     = i ? numbers[d.parent] : 0;
            forEachReference(d, [&](EntityId& id) {  // others are not in the file
                const auto it = numbers.find(id);
                id            = it == numbers.end() ? 0 : it->second;
            });
            d.get<PrefabPart>().reset();
            d.get<Hidden>().reset();
            d.get<Locked>().reset();  // that is about this one, not about all copies
            if (i == 0) d.transform.position = d.transform.rotation = glm::vec3(0.0f);
            if (i == 0 && again) d.name = before->parts.front().name;
            json j = {{"id", d.id}};
            j.update(SceneJson::toJson(d, folderOf(path)));
            entities.push_back(std::move(j));
        }
        const json  file = {{"prefab", kVersion}, {"version", 6}, {"next", next}, {"entities", std::move(entities)}};
        std::string text = file.dump(2, ' ', false, json::error_handler_t::replace) + "\n";
        auto        now  = std::make_shared<const Content>(read(text, path));

        std::filesystem::create_directories(folderOf(path), ec);
        std::filesystem::path temp = files::toPath(path);
        temp += ".tmp";
        {
            std::ofstream out(temp, std::ios::binary);
            out << text;
            out.close();
            if (!out) throw std::runtime_error("the file could not be written");
        }
        std::filesystem::rename(temp, files::toPath(path));
        const auto all = scene.subtree(e);
        for (size_t i = 0; i < all.size(); ++i) scene.registry().emplace_or_replace<PrefabPart>(all[i], PrefabPart{i ? "" : path, numbers[branch[i].id], {}, {}});
        remember(path, now, std::move(text));
        // This copy is the file now; compared with it, the others still have their own changes against the old one.
        if (again) {
            SceneState state = scene.state();
            EntityId   id    = scene.nextId();
            const EntityId self = scene.id(e);
            const auto dir   = folderOf(path);
            std::string warning;
            forEachCopy(state.entities, [&](const Copy& copy) {
                if (state.entities[copy.root].id == self || state.entities[copy.root].get<PrefabPart>()->file != path) return;
                rebuild(state.entities, copy, *now, ownOf(copy, state.entities, *before, dir), dir, id, warning);
            });
            loadTextures(state.entities);
            if (!scene.matches(state)) {
                scene.setState(state, scene.selectedId());
                scene.reserveIds(id);
            }
        }
        return true;
    } catch (const std::exception& error) {
        problem = error.what();
        return false;
    }
}

void revert(Scene& scene, entt::entity e) {
    const entt::entity top = root(scene, e);
    if (top == entt::null) return;
    const std::string path = scene.find<PrefabPart>(top)->file;
    const ContentPtr  now  = cached(path);
    if (!now) return;
    SceneState     state = scene.state();
    const EntityId self  = scene.id(top);
    EntityId       next  = scene.nextId();
    std::string    warning;
    for (const Copy& copy : copiesIn(state.entities)) {
        if (state.entities[copy.root].id != self) continue;
        rebuild(state.entities, copy, *now, {}, folderOf(path), next, warning);
        break;
    }
    loadTextures(state.entities);
    scene.setState(state, scene.selectedId());
    scene.reserveIds(next);
}

void unlink(Scene& scene, entt::entity e) {
    const entt::entity top = root(scene, e);
    if (top == entt::null) return;
    for (const entt::entity x : scene.subtree(top)) if (x != top && root(scene, x) == top) scene.registry().remove<PrefabPart>(x);
    scene.registry().remove<PrefabPart>(top);
}

entt::entity root(const Scene& scene, entt::entity e) {
    if (e == entt::null || !scene.has<PrefabPart>(e)) return entt::null;
    for (; e != entt::null; e = scene.parent(e)) if (const auto* link = scene.find<PrefabPart>(e); link && !link->file.empty()) return e;
    return entt::null;
}

std::vector<std::string> changes(const Scene& scene, entt::entity e) {
    std::vector<std::string> out;
    const entt::entity       top = root(scene, e);
    if (top == entt::null) return out;
    const std::string path    = scene.find<PrefabPart>(top)->file;
    const ContentPtr  content = cached(path);
    const EntityData* part    = content ? find(*content, scene.find<PrefabPart>(e)->part) : nullptr;
    if (!part) return out;
    Ids ids;
    for (const entt::entity x : scene.subtree(top)) if (const auto* link = scene.find<PrefabPart>(x); link && root(scene, x) == top) ids.emplace(link->part, scene.id(x));
    const EntityData is = scene.data(e);
    const json       d  = changesOf(expected(*part, ids, is, "", e == top), is, folderOf(path));
    for (const auto& [key, value] : d.items()) {
        if (key == kRemoved) for (const json& k : value) out.push_back(k.get<std::string>());
        else out.push_back(key);
    }
    std::erase(out, "locked");  // says nothing about what it is like
    std::erase(out, "hidden");
    return out;
}

bool reload(Scene& scene, const std::string& requested, std::string& problem) {
    const std::string path = files::normalized(requested);
    std::string       text;
    ContentPtr        before;
    {
        const std::lock_guard lock(mutex());
        const auto            it = known().find(path);
        if (it == known().end()) return false;  // nobody uses it
        text   = it->second.text;
        before = it->second.content;
    }
    try {
        std::string fresh = textOf(path);
        if (fresh == text) return false;
        const auto now = std::make_shared<const Content>(read(fresh, path));
        remember(path, now, std::move(fresh));
        follow(scene, path, before, *now, problem);
        return true;
    } catch (const std::exception& e) {
        problem = files::fileName(path) + ": " + e.what();
        return false;
    }
}

void describe(const std::vector<EntityData>& all, json& list, const std::filesystem::path& dir) {
    for (const Copy& copy : copiesIn(all)) {
        const ContentPtr content = cached(all[copy.root].get<PrefabPart>()->file);
        if (!content) continue;  // what was read is written again
        const Own own = ownOf(copy, all, *content, dir);
        for (const auto& [part, index] : copy.parts) {
            json& link = list[index]["prefab"];
            link.erase("changes");
            link.erase("removed");
            if (const auto it = own.changes.find(part); it != own.changes.end()) link["changes"] = it->second;
        }
        if (!own.removed.empty()) {
            std::vector<EntityId> removed(own.removed.begin(), own.removed.end());
            std::ranges::sort(removed);
            list[copy.root]["prefab"]["removed"] = removed;
        }
    }
}

void bringUpToDate(std::vector<EntityData>& all, const std::filesystem::path& dir, std::string& warning) {
    EntityId next = 1;
    bool     any  = false;
    for (const EntityData& e : all) next = std::max(next, e.id + 1), any |= e.get<PrefabPart>().has_value();
    if (!any) return;
    forEachCopy(all, [&](const Copy& copy) {
        std::string      problem;
        const PrefabPart top     = *all[copy.root].get<PrefabPart>();
        const ContentPtr content = load(top.file, problem);
        if (!content) {
            warning = problem + ". Its copies stay as they are";
            return;
        }
        Own own;
        own.removed.insert(top.removed.begin(), top.removed.end());
        for (const auto& [part, index] : copy.parts) {
            const std::string& text = all[index].get<PrefabPart>()->changes;
            if (!text.empty()) own.changes[part] = jsontext::parse<json>(text);
        }
        rebuild(all, copy, *content, own, dir, next, warning);
    });
}

[[maybe_unused]] static const bool kPreviews = (prefabPreview = &preview, true);

void moved(const Moved& m) {
    std::vector<std::string> paths;
    {
        const std::lock_guard lock(mutex());
        for (const auto& [path, f] : known()) paths.push_back(m.of(path));
        known().clear();
    }
    std::string ignored;
    for (const std::string& path : paths) load(path, ignored);
}

}  // namespace prefabs
