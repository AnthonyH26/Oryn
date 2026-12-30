#include "scene/Editing.h"

#include "assets/JsonText.h"
#include "physics/Placement.h"
#include "scene/SceneJson.h"
#include "scene/Snapshot.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>

namespace editing {

using json = SceneJson::json;

Copied copy(const Scene& scene, std::span<const entt::entity> tops) {
    Copied                       c;
    std::unordered_set<EntityId> within;
    for (const entt::entity top : tops) {
        for (const entt::entity e : scene.subtree(top)) {
            EntityData& d = c.entities.emplace_back(scene.data(e));
            within.insert(d.id);
            if (e != top) continue;
            if (d.parent) d.transform = scene.world(top).asTransform();
            d.parent = 0;
            d.get<BoneAttachment>().reset();
        }
    }
    for (EntityData& d : c.entities) {
        forEachReference(d, [&](EntityId& id) {
            if (within.contains(id)) return;
            if (const entt::entity e = scene.findById(id); e != entt::null) c.others[id] = scene.name(e);
        });
    }
    return c;
}

std::string toText(const Copied& c) {
    SceneState state;
    state.entities = c.entities;
    json j = SceneJson::toJson(state, {});
    j.erase("environment");
    j["oryn"]   = "entities";
    j["others"] = json::object();
    for (const auto& [id, name] : c.others) j["others"][std::to_string(id)] = name;
    return j.dump(1);
}

std::optional<Copied> fromText(const std::string& text, std::string& problem) {
    if (text.find("\"oryn\"") == std::string::npos || !SceneJson::harmless(text)) return std::nullopt;
    try {
        json j = jsontext::parse<json>(text);
        if (!j.is_object() || j.value("oryn", "") != "entities") return std::nullopt;
        SceneState state;
        SceneJson::read(j, state, {}, problem);
        Copied c;
        c.entities = std::move(state.entities);
        if (const auto it = j.find("others"); it != j.end()) for (const auto& [id, name] : it->items()) c.others[static_cast<EntityId>(std::stoull(id))] = name.get<std::string>();
        return c;
    } catch (const std::exception& e) {
        problem = e.what();
        return std::nullopt;
    }
}

std::vector<entt::entity> paste(Scene& scene, const Copied& c, entt::entity parent) {
    std::vector<EntityData>      fresh = c.entities;
    std::unordered_set<EntityId> within;
    for (const EntityData& d : fresh) within.insert(d.id);
    bool taken = false;
    for (EntityData& d : fresh) {
        forEachReference(d, [&](EntityId& id) {
            if (within.contains(id)) return;
            const auto         it = c.others.find(id);
            const entt::entity e  = scene.findById(id);
            if (it == c.others.end() || e == entt::null || scene.name(e) != it->second) id = 0;
        });
        if (d.parent || taken || d.get<UiElement>()) continue;
        for (const entt::entity e : scene.entities()) {
            if (scene.world(e).position == d.transform.position && scene.has<MeshRenderer>(e) == d.get<MeshRenderer>().has_value() && !scene.has<UiElement>(e)) {
                taken = true;
                break;
            }
        }
    }
    if (taken) for (EntityData& d : fresh) if (!d.parent) d.transform.position.x += 1.0f;
    return scene.insert(std::move(fresh), parent);
}

entt::entity group(Scene& scene, std::span<const entt::entity> tops) {
    if (tops.empty()) return entt::null;
    std::optional<WorldBox> all;
    for (const entt::entity e : tops) {
        const glm::vec3 at = scene.world(e).position;
        const WorldBox  b  = placement::box(scene, e).value_or(WorldBox{at, at});
        if (all) all->add(b);
        else all = b;
    }
    // Where they all are already, if they are beneath the same one.
    const entt::entity        parent = scene.parent(tops[0]);
    const bool                same   = std::ranges::all_of(tops, [&](entt::entity e) { return scene.parent(e) == parent; });
    std::vector<entt::entity> members(tops.begin(), tops.end());  // the span may be of what changes now
    const bool                menu = std::ranges::all_of(members, [&](entt::entity e) { return scene.has<UiElement>(e); });
    const entt::entity        made = scene.addEmpty(menu ? glm::vec3(0.0f) : glm::vec3(all->centre().x, all->low.y, all->centre().z));
    scene.name(made)               = scene.uniqueName("Group");
    if (same && parent != entt::null) scene.setParent(made, parent, members[0]);
    else if (same) scene.setParent(made, entt::null, members[0]);
    for (const entt::entity e : members) scene.setParent(e, made);
    scene.selected = made;
    return made;
}

namespace {

bool listOfNumbers(const json& j) { return j.is_array() && std::ranges::all_of(j, [](const json& x) { return x.is_number(); }); }

// Makes the same changes in `to`; true if there are any.
bool patch(const json& before, const json& after, json& to) {
    if (before == after) return false;
    if (before.is_object() && after.is_object() && to.is_object()) {
        bool changed = false;
        for (const auto& [key, value] : after.items()) {
            const auto was = before.find(key);
            const auto its = to.find(key);
            if (was == before.end()) {
                if (its == to.end() || *its != value) to[key] = value, changed = true;
            } else if (*was != value) {
                if (its != to.end()) changed |= patch(*was, value, *its);
                else if (!value.is_object()) to[key] = value, changed = true;  // the others have left it out, as it is the usual value
            }
        }
        for (const auto& [key, value] : before.items()) if (!after.contains(key) && to.contains(key)) to.erase(key), changed = true;
        return changed;
    }
    if (listOfNumbers(before) && listOfNumbers(after) && listOfNumbers(to) && before.size() == after.size() && to.size() == after.size()) {
        bool changed = false;
        for (size_t i = 0; i < after.size(); ++i) if (before[i] != after[i] && to[i] != after[i]) to[i] = after[i], changed = true;
        return changed;
    }
    if (to == after) return false;
    to = after;
    return true;
}

}  // namespace

size_t spread(Scene& scene, const EntityData& before, const EntityData& after, std::span<const entt::entity> others) {
    if (before == after || others.empty()) return 0;
    json was = SceneJson::toJson(before, {}), now = SceneJson::toJson(after, {});
    for (json* j : {&was, &now}) for (const char* key : {"id", "name", "parent", "prefab"}) j->erase(key);
    // The ground of a terrain isn't in there.
    if (was.contains("terrain") && now.contains("terrain")) was.erase("terrain"), now.erase("terrain");
    if (was == now) return 0;
    size_t count = 0;
    for (const entt::entity e : others) {
        EntityData data = scene.data(e);
        if (data.id == after.id) continue;
        const json its = SceneJson::toJson(data, {});
        json       to  = its;
        // A component that this one doesn't have doesn't come from a change of its values.
        json from = was, into = now;
        for (const auto& [key, value] : was.items()) if (value.is_object() && now.contains(key) && !its.contains(key)) from.erase(key), into.erase(key);
        if (!patch(from, into, to)) continue;
        std::string ignored;
        json        gone = json::object(), values = json::object();
        for (const auto& [key, value] : its.items()) if (value.is_object() && (!to.contains(key) || to[key] != value)) gone[key] = nullptr;
        for (const auto& [key, value] : to.items()) if (!its.contains(key) || its[key] != value) values[key] = value;
        SceneJson::read(gone, data, {}, ignored);  // begin again, as usual values are left out in files
        SceneJson::read(values, data, {}, ignored);
        scene.setData(e, data);
        ++count;
    }
    return count;
}

std::string whatChanged(const SceneSnapshot& before, const SceneSnapshot& after) {
    std::unordered_map<EntityId, const EntityData*> were;
    size_t                                          first = 0;
    const size_t                                    most  = std::min(before.size(), after.size());
    while (first < most && &before.entity(first) == &after.entity(first)) ++first;
    for (size_t i = first; i < before.size(); ++i) were.emplace(before.entity(i).id, &before.entity(i));

    std::unordered_set<EntityId> addedIds;
    const EntityData *           added = nullptr, *changed = nullptr, *old = nullptr;
    size_t                       addedCount = 0, removedCount = 0, changedCount = 0;
    enum : uint32_t { Moved = 1, Turned = 2, Scaled = 4, Named = 8, Parent = 16 };
    uint32_t              basics = 0;
    std::vector<size_t>   parts;  // indices of components
    bool                  gained = false, lost = false;
    for (size_t i = first; i < after.size(); ++i) {
        const EntityData& now = after.entity(i);
        const auto        it  = were.find(now.id);
        if (it == were.end()) {
            addedIds.insert(now.id);
            if (addedIds.contains(now.parent)) continue;
            added = &now, ++addedCount;
            continue;
        }
        const EntityData& was = *it->second;
        were.erase(it);
        if (&was == &now || was == now) continue;
        changed = &now, old = &was, ++changedCount;
        if (was.transform.position != now.transform.position) basics |= Moved;
        if (was.transform.rotation != now.transform.rotation) basics |= Turned;
        if (was.transform.scale != now.transform.scale) basics |= Scaled;
        if (was.name != now.name) basics |= Named;
        if (was.parent != now.parent) basics |= Parent;
        size_t part = 0;
        Components::forEach([&]<typename C>() {
            const auto &x = was.get<C>(), &y = now.get<C>();
            if (!(x == y)) {
                if (std::ranges::find(parts, part) == parts.end()) parts.push_back(part);
                gained |= !x && y, lost |= x && !y;
            }
            ++part;
        });
    }
    const EntityData* removed = nullptr;
    for (size_t i = first; i < before.size(); ++i) {
        const EntityData& was = before.entity(i);
        if (were.contains(was.id) && !were.contains(was.parent)) ++removedCount, removed = removed ? removed : &was;
    }

    const auto objects = [](size_t n, const EntityData* one) { return n == 1 ? one->name.empty() ? std::string("an object") : one->name : std::to_string(n) + " objects"; };
    if (addedCount && removedCount) return "Replaced " + objects(removedCount, removed) + " by " + objects(addedCount, added);
    if (addedCount) return "Added " + objects(addedCount, added);
    if (removedCount) return "Deleted " + objects(removedCount, removed);
    if (!changedCount) return before.environment() == after.environment() ? "Sorted the hierarchy" : "Changed the environment";
    const std::string what = objects(changedCount, changed);
    if (basics & Parent) return "Moved " + what + " in the hierarchy";
    if (parts.empty()) {
        if (basics == Named) return changedCount == 1 ? "Renamed " + old->name + " to " + changed->name : "Renamed " + what;
        if (basics & Scaled) return "Scaled " + what;
        if (basics & Turned) return "Turned " + what;
        return "Moved " + what;
    }
    if (parts.size() > 1 || basics) return "Changed " + what;
    static const std::map<std::string, std::string> kWords = {{"rigidBody", "physics"}, {"attachment", "bone"}, {"ui", "text or picture"}, {"network", "network settings"}, {"locked", "lock"}, {"prefab", "prefab"}};
    const std::string key  = SceneJson::keys()[parts[0]];
    if (key == "hidden") return (gained ? "Hid " : "Showed ") + what;
    if (key == "locked") return (gained ? "Locked " : "Unlocked ") + what;
    const auto        word = kWords.find(key);
    return std::string(gained ? "Added " : lost ? "Removed " : "Changed ") + (word == kWords.end() ? key : word->second) + (gained ? " to " : lost ? " from " : " of ") + what;
}

LineUp lineUp(const WorldBox& box, std::span<const WorldBox> others, const glm::bvec3& axes, float reach) {
    LineUp out;
    for (int axis = 0; axis < 3; ++axis) {
        if (!axes[axis]) continue;
        struct Found {
            float           by, at, away;
            const WorldBox* other;
        };
        std::optional<Found> best;
        for (const WorldBox& o : others) {
            const float away = glm::length(glm::max(glm::max(o.low - box.high, box.low - o.high), glm::vec3(0.0f)));
            const auto  look = [&](float mine, float its) {
                const float by = its - mine;
                if (std::abs(by) > reach) return;
                if (best && (std::abs(by) > std::abs(best->by) + 1e-4f || (std::abs(std::abs(by) - std::abs(best->by)) <= 1e-4f && away >= best->away))) return;
                best = Found{by, its, away, &o};
            };
            for (const float mine : {box.low[axis], box.high[axis]}) for (const float its : {o.low[axis], o.high[axis]}) look(mine, its);
            look(box.centre()[axis], o.centre()[axis]);
        }
        if (!best) continue;
        out.by[axis] = best->by;
        out.guides.push_back({axis, best->at, glm::min(box.low, best->other->low), glm::max(box.high, best->other->high)});
    }
    return out;
}

}  // namespace editing
