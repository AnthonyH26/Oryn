// The EngineHost side of the editor: what plugins and AI agents can do. See EngineHost.h.
#include "editor/Editor.h"

#include "core/Window.h"
#include "physics/PhysicsWorld.h"
#include "plugins/PluginManager.h"
#include "render/Renderer.h"

#include <algorithm>

void Editor::enableMcp(int port) { plugins_->enableMcp(port); }

void Editor::updateInBackground() {
    updateAssets();
    plugins_->update();
}

void Editor::commitEdit() {
    if (!playing()) history_.commit(scene_);
}

bool Editor::undoEdit() {
    commitEdit();
    if (playing() || !history_.canUndo()) return false;
    history_.undo(scene_);
    return true;
}

bool Editor::redoEdit() {
    commitEdit();
    if (playing() || !history_.canRedo()) return false;
    history_.redo(scene_);
    return true;
}

void Editor::newScene() {
    stopPlaying();
    scene_.clear();
    camera_.reset();
    sceneReplaced("");
}

bool Editor::openSceneFile(const std::string& path, std::string& message) {
    SceneState state;
    Camera     camera = camera_;
    if (!loadScene(path, state, camera, message)) return false;
    stopPlaying();
    camera_ = camera;
    scene_.setState(state, 0);
    sceneReplaced(path);
    return true;
}

bool Editor::saveSceneFile(const std::string& path, std::string& message) {
    SceneState state = scene_.state();
    if (!saveScene(path, state, camera_, message)) return false;
    scenePath_  = path;
    savedState_ = std::move(state);
    return true;
}

void Editor::play() {
    startPlaying();
    paused_ = false;
}

void Editor::step(float seconds, const PlayerInput& input) {
    startPlaying();
    paused_ = true;
    constexpr float kStep = 1.0f / 60.0f;
    const int       steps = std::max(1, static_cast<int>(seconds / kStep + 0.5f));
    PlayerInput     now   = input;
    for (int i = 0; i < steps; ++i) {
        physics_->update(scene_, kStep, now);
        now.jump = false;
    }
    followPlayer(seconds);
}

void Editor::capture(bool fullWindow, CaptureCallback done) {
    if (window_.isMinimized()) return done({}, "the editor window is minimized; ask the user to restore it");
    VkRect2D area{};
    if (!fullWindow) {
        area.offset = {static_cast<int32_t>(viewportPos_.x), static_cast<int32_t>(viewportPos_.y)};
        area.extent = {static_cast<uint32_t>(std::max(viewportSize_.x, 1.0f)), static_cast<uint32_t>(std::max(viewportSize_.y, 1.0f))};
    }
    renderer_.captureNextFrame(area, std::move(done));
}
