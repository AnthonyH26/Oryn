#pragma once

#include "scene/Editing.h"
#include "scene/Scene.h"
#include "scene/Snapshot.h"

#include <algorithm>
#include <functional>
#include <string>
#include <utility>
#include <vector>

// Undo/redo by whole-scene snapshots. The editor calls commit() whenever no edit is in progress,
// so a complete drag becomes one step and individual edits need no bookkeeping. The snapshots share what is the same.
class History {
public:
    void reset(const Scene& scene) {
        undo_.clear();
        redo_.clear();
        current_ = {SceneSnapshot(scene, {}), scene.selectedIds()};
    }

    // `agent`: whether an agent has made the changes. `prepare` is called if there are any, and may add to them.
    void commit(const Scene& scene, bool agent = false, const std::function<void()>& prepare = {}) {
        if (!current_.state.matches(scene)) {
            if (prepare) prepare();
            SceneSnapshot now(scene, current_.state);
            std::string   what = editing::whatChanged(current_.state, now);
            undo_.push_back(std::move(current_));
            if (undo_.size() > kMaxSteps) undo_.erase(undo_.begin());
            redo_.clear();
            current_.state = std::move(now);
            current_.agent = agent;
            current_.what  = std::move(what);
        }
        current_.selected = scene.selectedIds();
    }

    void undo(Scene& scene) {
        commit(scene);  // may clear redo
        if (!undo_.empty()) go(scene, undo_.size() - 1);
    }
    void redo(Scene& scene) { go(scene, undo_.size() + 1); }

    // All that can be undone and redone, the oldest first. Number 0 is how it was before the first of them.
    struct Step {
        std::string what;  // "Moved Cube"; empty for number 0
        bool        agent = false;
    };
    size_t count() const { return undo_.size() + 1 + redo_.size(); }
    size_t place() const { return undo_.size(); }  // the number of the step after which the scene is now
    Step   at(size_t i) const {
        const Snapshot& s = i < undo_.size() ? undo_[i] : i == undo_.size() ? current_ : redo_[redo_.size() - 1 - (i - undo_.size() - 1)];
        return i == 0 ? Step{} : Step{s.what, s.agent};
    }
    // Undoes or redoes everything up to that one, at once.
    void go(Scene& scene, size_t to) {
        commit(scene);
        if (to == undo_.size() || to >= count()) return;
        const auto step = [&](std::vector<Snapshot>& from, std::vector<Snapshot>& into) {
            into.push_back(std::move(current_));
            current_ = std::move(from.back());
            from.pop_back();
        };
        while (undo_.size() > to) step(undo_, redo_);
        while (undo_.size() < to) step(redo_, undo_);
        current_.state.restore(scene, 0);
        scene.selectIds(current_.selected);
        ++steps_;
    }
    // A file has another place now, in all steps and in the scene. Undo doesn't move it back. `other` is a snapshot that shares with them.
    void moved(Scene& scene, const Moved& m, SceneSnapshot* other = nullptr) {
        commit(scene);
        SceneSnapshot::Done done;
        for (std::vector<Snapshot>* list : {&undo_, &redo_}) for (Snapshot& s : *list) s.state.moved(m, done);
        current_.state.moved(m, done);
        if (other) other->moved(m, done);
        if (current_.state.matches(scene)) return;
        current_.state.restore(scene, 0);
        scene.selectIds(current_.selected);
    }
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
        std::vector<EntityId> selected;
        bool                  agent = false;  // who made it out of the one before
        std::string           what;           // and how
    };

    std::vector<Snapshot> undo_, redo_;
    Snapshot              current_;
    uint64_t              steps_ = 0;
};
