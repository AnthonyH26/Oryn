// The EngineHost side of the editor: what plugins and AI agents can do. See EngineHost.h.
#include "editor/Editor.h"

#include "core/Window.h"
#include "plugins/PluginManager.h"
#include "render/Renderer.h"

#include <algorithm>

void Editor::enableMcp(int port) { plugins_->enableMcp(port); }

bool Editor::connected() const { return runtime_ && runtime_->session().state() != network::Session::State::Off; }

void Editor::updateInBackground(float deltaSeconds) {
    if (connected() && !paused_) runtime_->update(deltaSeconds, {});
    else if (connected()) runtime_->updateNetwork();
    updateAssets();
    updateBuild();
    plugins_->update();
    updateSound();
    updateRecovery();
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
    viewCamera(entt::null, 0.0f);
    scene_.startNew();
    camera_.reset();
    sceneReplaced("");
}

bool Editor::openSceneFile(const std::string& path, std::string& message) {
    SceneState state;
    Camera     camera = editorCamera();
    if (!loadScene(path, state, camera, message)) return false;
    stopPlaying();
    viewCamera(entt::null, 0.0f);
    camera_ = camera;
    scene_.load(std::move(state));
    sceneReplaced(path);
    rememberScene(path);
    return true;
}

bool Editor::saveSceneFile(const std::string& path, std::string& message) {
    if (!saveScene(path, scene_.state(), editorCamera(), message)) return false;
    scenePath_  = path;
    savedState_ = SceneSnapshot(scene_, history_.current());
    rememberScene(path);
    if (project_ && project_.startScene.empty() && !project_.relative(path).empty()) {
        Project p    = project_;
        p.startScene = p.relative(path);
        std::string ignored;  // it can still be chosen
        changeProject(p, ignored);
    }
    return true;
}

void Editor::play() {
    startPlaying();
    paused_ = false;
}

void Editor::step(float seconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& worldMove) {
    startPlaying();
    paused_ = true;
    runtime_->audio().setRunning(false);
    runtime_->step(seconds, actions, worldMove);
}

entt::entity Editor::viewedCamera() const {
    const EntityId id = playing() ? runtime_->cameras().active() : lookThrough_;
    return id ? scene_.findById(id) : entt::entity{entt::null};
}

void Editor::viewCamera(entt::entity camera, float blendSeconds) {
    const EntityId id = camera == entt::null ? 0 : scene_.id(camera);
    if (playing()) return runtime_->cameras().use(id, blendSeconds);
    if (id && !lookThrough_) ownCamera_ = camera_;
    if (!id && lookThrough_) camera_ = ownCamera_;
    lookThrough_ = id;
}

void Editor::capture(bool fullWindow, bool collisionShapes, CaptureCallback done) {
    collisionOnce_ |= collisionShapes;
    if (window_.isMinimized()) return done({}, "the editor window is minimized; ask the user to restore it");
    VkRect2D area{};
    if (!fullWindow) {
        area.offset = {static_cast<int32_t>(viewportPos_.x), static_cast<int32_t>(viewportPos_.y)};
        area.extent = {static_cast<uint32_t>(std::max(viewportSize_.x, 1.0f)), static_cast<uint32_t>(std::max(viewportSize_.y, 1.0f))};
    }
    renderer_.captureNextFrame(area, std::move(done));
}
