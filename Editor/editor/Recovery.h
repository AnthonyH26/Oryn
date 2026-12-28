#pragma once

#include "scene/Camera.h"
#include "scene/Snapshot.h"

#include <atomic>
#include <cstdint>
#include <future>
#include <memory>
#include <string>
#include <vector>

// Unsaved changes that were kept by an editor which did not end as it should.
struct RecoveredScene {
    std::string scene;     // the file that they belong to, "" if it was never saved
    std::string project;   // "" for none
    int64_t     time = 0;  // when they were kept, in seconds since 1970
    std::string folder;    // where they are
};

// Keeps the unsaved changes of a scene in a folder of the user while they are being made, so that a crash costs little.
// Each running editor has a folder of its own, which a lock marks as in use; without the lock, it was left behind.
class Recovery {
public:
    explicit Recovery(std::string root);
    ~Recovery();  // leaves what was kept

    Recovery(const Recovery&)            = delete;
    Recovery& operator=(const Recovery&) = delete;

    // Writes on another thread. False if the last time has not ended yet.
    bool save(const SceneSnapshot& state, const Camera& camera, const std::string& scene, const std::string& project);
    void finish();       // waits for that
    void clear();        // the changes have been saved, or are not wanted
    bool kept() const { return kept_; }
    float seconds() const { return seconds_; }  // that writing took the last time
    std::string takeProblem();  // why it could not be written, once

    // Those of editors that do not run any more, the latest first.
    std::vector<RecoveredScene> found() const;
    static bool                 load(const RecoveredScene& r, SceneState& state, Camera& camera, std::string& message);
    static void                 discard(const RecoveredScene& r);

private:
    class Lock;
    std::string                 root_, folder_, problem_;
    std::unique_ptr<Lock>       lock_;
    std::future<std::string>    writing_;
    bool                        kept_ = false;
    std::atomic<float>          seconds_{0.0f};
};
