#include "scene/SplitAreas.h"

#include <cmath>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>

namespace areas {

Split split(Scene& scene, float size, float distance, float large, float farDistance) {
    size = std::max(size, 1.0f);
    const SceneState   before = scene.state();
    const EntityId     selected = scene.selectedId();
    std::set<EntityId> wanted;  // others refer to them, so they would miss them
    for (EntityData e : before.entities) {
        EntityId top = 0;
        for (entt::entity x = scene.findById(e.id); x != entt::null; x = scene.parent(x)) top = scene.id(x);
        forEachReference(e, [&](EntityId& id) {
            EntityId other = 0;
            for (entt::entity x = scene.findById(id); x != entt::null; x = scene.parent(x)) other = scene.id(x);
            if (other && other != top) wanted.insert(other);
        });
    }
    std::map<std::tuple<int, int, bool>, std::vector<size_t>> cells;  // the first of each branch
    std::vector<size_t>                                last(before.entities.size());
    std::vector<bool>                                  taken(before.entities.size());
    for (size_t i = 0; i < before.entities.size();) {
        const entt::entity e   = scene.findById(before.entities[i].id);
        const auto         all = scene.subtree(e);
        const size_t       end = i + all.size();
        last[i]                = end;
        bool stays             = wanted.count(before.entities[i].id) > 0;
        for (const entt::entity x : all) {
            const Light* light = scene.find<Light>(x);
            stays |= scene.has<PlayerController>(x) || scene.has<GameCamera>(x) || scene.has<Terrain>(x) || scene.has<UiElement>(x) || scene.has<AudioListener>(x) || scene.has<NetworkObject>(x) || scene.has<Locked>(x) ||
                     scene.has<Area>(x) || (light && light->type == Light::Type::Directional);
        }
        const glm::vec4 around = scene.bounds(e);
        if (!stays && around.w <= size) {
            cells[{static_cast<int>(std::floor(around.x / size)), static_cast<int>(std::floor(around.z / size)), large > 0.0f && 2.0f * around.w >= large}].push_back(i);
            for (size_t k = i; k < end; ++k) taken[k] = true;
        }
        i = end;
    }
    Split result;
    if (cells.empty()) return result;
    SceneState after;
    after.environment = before.environment;
    after.entities.reserve(before.entities.size() + cells.size());
    for (size_t i = 0; i < before.entities.size(); ++i) if (!taken[i]) after.entities.push_back(before.entities[i]);
    EntityId next = scene.nextId();
    std::set<std::string> names;
    for (const EntityData& e : before.entities) names.insert(e.name);
    int number = 0;
    for (const auto& [cell, list] : cells) {
        const auto& [x, z, seenFar] = cell;
        EntityData area;
        area.id = next++;
        do area.name = "Area " + std::to_string(++number) + (seenFar ? " large" : ""); while (names.count(area.name));
        area.transform.position = {(static_cast<float>(x) + 0.5f) * size, 0.0f, (static_cast<float>(z) + 0.5f) * size};
        area.get<Area>()        = Area{seenFar ? std::max(farDistance, distance) : distance};
        const glm::vec3 middle  = area.transform.position;
        const EntityId  id      = area.id;
        after.entities.push_back(std::move(area));
        for (const size_t first : list) {
            for (size_t k = first; k < last[first]; ++k) {
                after.entities.push_back(before.entities[k]);
                if (k != first) continue;
                after.entities.back().parent = id;
                after.entities.back().transform.position -= middle;
            }
            ++result.objects;
        }
        ++result.areas;
    }
    scene.setState(after, selected);
    scene.reserveIds(next);
    return result;
}

}  // namespace areas
