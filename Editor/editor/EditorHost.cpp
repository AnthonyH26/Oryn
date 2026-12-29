// The EngineHost side of the editor: what plugins and AI agents can do. See EngineHost.h.
#include "editor/Editor.h"

#include "CommandLine.h"
#include "core/Window.h"
#include "plugins/PluginManager.h"
#include "editor/Explain.h"
#include "render/Renderer.h"

#include <algorithm>
#include <filesystem>
#include <unordered_map>

void        Editor::enableMcp(int port) { plugins_->enableMcp(port); }
bool        Editor::mcpRuns() const { return !plugins_->mcpAddress().empty(); }
std::string Editor::mcpAddress() const { return plugins_->mcpAddress(); }

bool Editor::connected() const { return runtime_ && runtime_->session().state() != network::Session::State::Off; }

void Editor::updateInBackground(float deltaSeconds) {
    if (connected() && !paused_) runtime_->update(deltaSeconds, {}), testPlayers_->update(deltaSeconds);
    else if (connected()) runtime_->updateNetwork(), testPlayers_->updateNetwork();
    updateAssets();
    updateBuild();
    updateTests();
    plugins_->update();
    updateSound();
    updateRecovery();
}

void Editor::commitEdit() {
    if (!playing()) history_.commit(scene_, agentActs_);
}

void Editor::agentActs(bool now) {
    agentActs_ = now;
    if (playing()) return;
    if (now) {
        beforeAgent_ = history_.current();
        return;
    }
    // What is the same is shared by the snapshots.
    const SceneSnapshot&                                after = history_.current();
    std::unordered_map<EntityId, const EntityData*> were;
    bool                                            same = beforeAgent_.size() == after.size();
    for (size_t i = 0; same && i < after.size(); ++i) same = &beforeAgent_.entity(i) == &after.entity(i);
    if (same || !history_.canUndo()) {  // nothing has changed, or there is another scene now
        if (!same) agentChanged_.clear();
        return;
    }
    for (size_t i = 0; i < beforeAgent_.size(); ++i) were.emplace(beforeAgent_.entity(i).id, &beforeAgent_.entity(i));
    const auto time = std::chrono::steady_clock::now();
    if (time - agentChangedAt_ > std::chrono::seconds(1)) agentChanged_.clear();
    for (size_t i = 0; i < after.size(); ++i) {
        const auto it = were.find(after.entity(i).id);
        if (it == were.end() || (it->second != &after.entity(i) && !(*it->second == after.entity(i)))) agentChanged_.insert(after.entity(i).id), agentChangedAt_ = time;
    }
    beforeAgent_ = {};
}

float Editor::agentGlow(EntityId id) const {
    constexpr float kSeconds = 5.0f;
    const float     age      = std::chrono::duration<float>(std::chrono::steady_clock::now() - agentChangedAt_).count();
    return age > kSeconds || !agentChanged_.contains(id) ? 0.0f : std::min((kSeconds - age) / 1.5f, 1.0f);
}

void Editor::drawAgentChanges(std::vector<DebugLine>& lines) {
    if (playing() || agentChanged_.empty()) return;
    size_t drawn = 0;
    for (const EntityId id : agentChanged_) {
        const float        glow = agentGlow(id);
        const entt::entity e    = glow > 0.0f && drawn < 500 ? scene_.findById(id) : entt::entity{entt::null};
        if (e == entt::null || scene_.has<UiElement>(e)) continue;
        const auto box = placement::box(scene_, e, false);
        if (!box) continue;
        explain::outline(lines, *box, explain::packed({0.25f, 0.85f, 1.0f}, glow));
        ++drawn;
    }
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
    runtime_->step(seconds, actions, worldMove, [this] { return testPlayers_->update(1.0f / 60.0f), false; });
}

void Editor::badConnection(int delay, float loss) {
    network::Session::pretend(netDelay_ = delay, netLoss_ = loss);
}

bool Editor::addPlayerWindow(std::string& message) {
    if (!runtime_) return message = "the game is not running", false;
    if (scenePath_.empty()) return message = "save the scene first: the other player opens it from its file", false;
    if (!untrustedFolders().empty()) return message = "the other player would run scripts that you have not allowed", false;
    const std::string program = commandLine::playerFolder() + "/OrynPlayer.exe";
    std::error_code   ec;
    if (!std::filesystem::exists(files::toPath(program), ec)) return message = "OrynPlayer.exe is missing beside the editor", false;
    if (!TestPlayers::host(*runtime_, playerName_.empty() ? "Player 1" : playerName_, message)) return false;
    std::vector<std::string> arguments = {scenePath_, "--join", "127.0.0.1:" + std::to_string(runtime_->session().port()), "--name", "Player " + std::to_string(playerWindows_.size() + 2), "--temporary"};
    if (netDelay_) arguments.insert(arguments.end(), {"--delay", std::to_string(netDelay_)});
    if (netLoss_ >= 1.0f) arguments.insert(arguments.end(), {"--loss", std::to_string(static_cast<int>(netLoss_))});
    try {
        playerWindows_.push_back(std::make_unique<Process>(program, arguments));
    } catch (const std::exception& e) {
        return message = e.what(), false;
    }
    if (isDirty()) notify("The other player has the scene as it was last saved");
    return true;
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

void Editor::capture(const PictureRequest& picture, CaptureCallback done) {
    const bool minimized = window_.isMinimized();
    if (picture.fullWindow && minimized) return done({}, "the editor window is minimized; ask the user to restore it, or leave out full_window");
    if (!picture.player.empty()) {
        TestPlayers::Player* const p = testPlayers_ ? testPlayers_->find(picture.player) : nullptr;
        if (!p) return done({}, "there is no test player " + picture.player);
        Particles none;  // the graphics card only has those of the user's game
        return explain::draw(renderer_, p->scene, p->game.get(), none, ground_, picture, p->camera, std::move(done));
    }
    if (minimized || picture.apart()) return explain::draw(renderer_, scene_, runtime_.get(), particles(), ground_, picture, camera_, std::move(done));
    collisionOnce_ |= picture.collisionShapes;
    const bool fullWindow = picture.fullWindow;
    VkRect2D area{};
    if (!fullWindow) {
        area.offset = {static_cast<int32_t>(viewportPos_.x), static_cast<int32_t>(viewportPos_.y)};
        area.extent = {static_cast<uint32_t>(std::max(viewportSize_.x, 1.0f)), static_cast<uint32_t>(std::max(viewportSize_.y, 1.0f))};
    }
    renderer_.captureNextFrame(area, std::move(done));
}
