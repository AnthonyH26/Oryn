#include "scene/WorldTransforms.h"

#include "core/Jobs.h"

#include <algorithm>

void WorldTransforms::update(const Scene& scene) {
    if (structure_ != scene.structure()) {
        structure_ = scene.structure();
        for (auto& level : levels_) level.clear();
        size_t size = 0;
        for (const entt::entity e : scene.entities()) {
            const size_t depth = static_cast<size_t>(scene.depth(e));
            if (depth >= levels_.size()) levels_.resize(depth + 1);
            levels_[depth].push_back({e, scene.parent(e)});
            size = std::max(size, static_cast<size_t>(entt::to_entity(e)) + 1);
        }
        while (!levels_.empty() && levels_.back().empty()) levels_.pop_back();
        world_.resize(size);
    }
    const auto* locals  = scene.registry().storage<Transform>();
    const auto* sockets = scene.registry().storage<BoneSocket>();
    for (const std::vector<Node>& level : levels_) {
        jobs::parallelFor(level.size(), 2048, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                const Node&          n     = level[i];
                const WorldTransform local = locals->get(n.entity);
                WorldTransform&      out   = world_[entt::to_entity(n.entity)];
                if (n.parent == entt::null) out = local;
                else if (sockets && sockets->contains(n.entity)) out = world_[entt::to_entity(n.parent)] * sockets->get(n.entity).at * local;
                else out = world_[entt::to_entity(n.parent)] * local;
            }
        });
    }
}
