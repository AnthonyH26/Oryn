#pragma once

#include "scene/Scene.h"

#include <array>
#include <memory>
#include <vector>

// A scene as it was at one moment. Snapshots made from each other share all entities that are the same, so that keeping
// many of them, as undo does, costs little more than what has changed between them.
class SceneSnapshot {
public:
    SceneSnapshot() = default;
    // `previous` is the snapshot to share with.
    SceneSnapshot(const Scene& scene, const SceneSnapshot& previous);

    bool matches(const Scene& scene) const;
    void restore(Scene& scene, EntityId selection) const;

    SceneState        state() const;  // a copy, on any thread
    size_t            size() const { return size_; }
    const Environment& environment() const { return environment_; }
    const EntityData& entity(size_t i) const { return *(*blocks_[i / kBlock])[i % kBlock]; }

    bool operator==(const SceneSnapshot& other) const;

private:
    static constexpr size_t kBlock = 64;
    using Entity                   = std::shared_ptr<const EntityData>;
    using Block                    = std::array<Entity, kBlock>;

    std::vector<std::shared_ptr<const Block>> blocks_;
    size_t                                    size_ = 0;
    Environment                               environment_;
};
