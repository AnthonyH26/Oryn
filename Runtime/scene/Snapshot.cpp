#include "scene/Snapshot.h"

#include "scene/AssetUse.h"

#include "core/Jobs.h"

#include <atomic>
#include <unordered_map>

SceneSnapshot::SceneSnapshot(const Scene& scene, const SceneSnapshot& previous)
    : size_(scene.entities().size()), environment_(scene.environment) {
    // Entities are usually where they were. Only when some have moved is it worth looking for the others by id.
    std::unordered_map<EntityId, const Entity*> elsewhere;
    for (size_t i = 0; i < previous.size_; ++i) {
        const Entity& old = (*previous.blocks_[i / kBlock])[i % kBlock];
        if (i >= size_ || scene.id(scene.entities()[i]) != old->id) elsewhere.emplace(old->id, &old);
    }
    blocks_.resize((size_ + kBlock - 1) / kBlock);
    jobs::parallelFor(blocks_.size(), 16, [&](size_t begin, size_t end) {
        for (size_t b = begin; b < end; ++b) {
            const auto before = b < previous.blocks_.size() ? previous.blocks_[b] : nullptr;
            auto       block  = std::make_shared<Block>();
            for (size_t k = 0; k < kBlock && b * kBlock + k < size_; ++k) {
                const entt::entity e    = scene.entities()[b * kBlock + k];
                const Entity*      same = before && (*before)[k] && (*before)[k]->id == scene.id(e) ? &(*before)[k] : nullptr;
                if (!same) {
                    if (const auto it = elsewhere.find(scene.id(e)); it != elsewhere.end()) same = it->second;
                }
                (*block)[k] = same && scene.matches(e, **same) ? *same : std::make_shared<const EntityData>(scene.data(e));
            }
            if (before && *before == *block) blocks_[b] = before;
            else blocks_[b] = std::move(block);
        }
    });
}

bool SceneSnapshot::matches(const Scene& scene) const {
    if (size_ != scene.entities().size() || !(environment_ == scene.environment)) return false;
    std::atomic<bool> same{true};
    jobs::parallelFor(size_, 1024, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end && same.load(std::memory_order_relaxed); ++i) {
            if (!scene.matches(scene.entities()[i], entity(i))) same = false;
        }
    });
    return same;
}

void SceneSnapshot::restore(Scene& scene, EntityId selection) const {
    scene.rebuild(environment_, size_, [this](size_t i) -> const EntityData& { return entity(i); }, selection);
}

void SceneSnapshot::moved(const Moved& m, Done& done) {
    if (!environment_.sky.empty()) environment_.sky = m.of(environment_.sky);
    for (std::shared_ptr<const Block>& block : blocks_) {
        std::shared_ptr<const Block>& now = done.blocks[block];
        if (!now) {
            auto copy = std::make_shared<Block>(*block);
            bool any  = false;
            for (Entity& e : *copy) {
                if (!e) continue;
                Entity& fresh = done.entities[e];
                if (!fresh) {
                    auto data = std::make_shared<EntityData>(*e);
                    fresh     = assets::moved(*data, m) ? Entity(std::move(data)) : e;
                }
                any |= fresh != e;
                e = fresh;
            }
            now = any ? std::shared_ptr<const Block>(std::move(copy)) : block;
        }
        block = now;
    }
}

SceneState SceneSnapshot::state() const {
    SceneState s;
    s.environment = environment_;
    s.entities.reserve(size_);
    for (size_t i = 0; i < size_; ++i) s.entities.push_back(entity(i));
    return s;
}

bool SceneSnapshot::operator==(const SceneSnapshot& other) const {
    if (size_ != other.size_ || !(environment_ == other.environment_)) return false;
    for (size_t b = 0; b < blocks_.size(); ++b) {
        if (blocks_[b] == other.blocks_[b]) continue;
        for (size_t k = 0; k < kBlock; ++k) {
            const Entity &x = (*blocks_[b])[k], &y = (*other.blocks_[b])[k];
            if (x != y && !(*x == *y)) return false;
        }
    }
    return true;
}
