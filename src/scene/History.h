#pragma once

#include "scene/Scene.h"

#include <utility>
#include <vector>

// Undo/redo by whole-scene snapshots. The editor calls commit() whenever no edit is in progress,
// so a complete drag becomes one step and individual edits need no bookkeeping.
class History {
public:
    void reset(const Scene& scene) {
        undo_.clear();
        redo_.clear();
        current_ = {scene.state(), scene.selectedId()};
    }

    void commit(const Scene& scene) {
        if (!scene.matches(current_.state)) {
            undo_.push_back(std::move(current_));
            if (undo_.size() > kMaxSteps) undo_.erase(undo_.begin());
            redo_.clear();
            current_.state = scene.state();
        }
        current_.selected = scene.selectedId();
    }

    void undo(Scene& scene) { step(scene, undo_, redo_); }
    void redo(Scene& scene) { step(scene, redo_, undo_); }
    bool canUndo() const { return !undo_.empty(); }
    bool canRedo() const { return !redo_.empty(); }

private:
    static constexpr size_t kMaxSteps = 100;

    struct Snapshot {
        SceneState state;
        EntityId   selected = 0;
    };

    void step(Scene& scene, std::vector<Snapshot>& from, std::vector<Snapshot>& to) {
        commit(scene);  // may clear redo
        if (from.empty()) return;
        to.push_back(std::move(current_));
        current_ = std::move(from.back());
        from.pop_back();
        scene.setState(current_.state, current_.selected);
    }

    std::vector<Snapshot> undo_, redo_;
    Snapshot              current_;
};
