#pragma once

#include "scene/Scene.h"
#include "scene/Snapshot.h"

#include <functional>
#include <utility>
#include <vector>

// Undo/redo by whole-scene snapshots. The editor calls commit() whenever no edit is in progress,
// so a complete drag becomes one step and individual edits need no bookkeeping. The snapshots share what is the same.
class History {
public:
    void reset(const Scene& scene) {
        undo_.clear();
        redo_.clear();
        current_ = {SceneSnapshot(scene, {}), scene.selectedId()};
    }

    // `agent`: whether an agent has made the changes. `prepare` is called if there are any, and may add to them.
    void commit(const Scene& scene, bool agent = false, const std::function<void()>& prepare = {}) {
        if (!current_.state.matches(scene)) {
            if (prepare) prepare();
            SceneSnapshot now(scene, current_.state);
            undo_.push_back(std::move(current_));
            if (undo_.size() > kMaxSteps) undo_.erase(undo_.begin());
            redo_.clear();
            current_.state = std::move(now);
            current_.agent = agent;
        }
        current_.selected = scene.selectedId();
    }

    void undo(Scene& scene) { step(scene, undo_, redo_); }
    void redo(Scene& scene) { step(scene, redo_, undo_); }
    uint64_t steps() const { return steps_; }  // how often the scene was replaced by undo or redo
    const SceneSnapshot& current() const { return current_.state; }  // as of the last commit, undo or redo
    bool canUndo() const { return !undo_.empty(); }
    // How many of the latest steps an agent has made, without one of the user in between.
    int agentSteps() const {
        if (undo_.empty() || !current_.agent) return 0;
        int n = 1;
        for (size_t i = undo_.size(); i-- > 1 && undo_[i].agent;) ++n;
        return n;
    }
    bool canRedo() const { return !redo_.empty(); }

private:
    static constexpr size_t kMaxSteps = 100;

    struct Snapshot {
        SceneSnapshot state;
        EntityId   selected = 0;
        bool       agent    = false;  // who made it out of the one before
    };

    void step(Scene& scene, std::vector<Snapshot>& from, std::vector<Snapshot>& to) {
        commit(scene);  // may clear redo
        if (from.empty()) return;
        to.push_back(std::move(current_));
        current_ = std::move(from.back());
        from.pop_back();
        current_.state.restore(scene, current_.selected);
        ++steps_;
    }

    std::vector<Snapshot> undo_, redo_;
    Snapshot              current_;
    uint64_t              steps_ = 0;
};
