// The parts of the editor that deal with scene files, undo history and play mode.
#include "editor/Editor.h"

#include "core/FileDialog.h"
#include "core/Window.h"
#include "editor/EditorLog.h"
#include "editor/Theme.h"
#include "render/MeshLibrary.h"
#include "render/Renderer.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <ctime>
#include <utility>

// ---------------------------------------------------------------------------
// Scene files
// ---------------------------------------------------------------------------

bool Editor::isDirty() const { return playing() ? !(playBackup_ == savedState_) : !savedState_.matches(scene_); }

// Runs the action now, or after asking what to do with unsaved changes.
void Editor::request(FileAction action, const std::string& path) {
    stopPlaying();
    if (isDirty()) {
        pendingAction_ = action;
        pendingPath_   = path;
    } else perform(action, path);
}

void Editor::perform(FileAction action, const std::string& given) {
    std::string path = given, message;
    switch (action) {
        case FileAction::New: newScene(); break;
        case FileAction::Open:
            if (path.empty()) path = FileDialog::open(window_.handle(), FileDialog::Type::Scene, project_ ? project_.path(Project::kScenes) : "");
            if (!path.empty()) openScene(path);
            break;
        case FileAction::OpenProject:
            if (path.empty()) path = FileDialog::open(window_.handle(), FileDialog::Type::Project);
            if (path.empty()) break;
            if (!openProject(path, message)) notify("Could not open the project: " + message, true);
            else if (!message.empty()) notify(message, true);
            else notify("Project opened");
            break;
        case FileAction::CloseProject: closeProject(); break;
        case FileAction::CreateProject:
            if (!createProject(newProjectFolder_, newProjectName_, message)) {
                notify("Could not make the project: " + message, true);
                break;
            }
            trustFolders({project_.folder});  // there is nothing in it yet that the user has not made
            notify(message.empty() ? "Project created" : message, !message.empty());
            break;
        case FileAction::Exit:
            closeConfirmed_ = true;
            recovery_.clear();
            glfwSetWindowShouldClose(window_.handle(), GLFW_TRUE);  // allowClose() took it back to ask
            break;
        case FileAction::Recover:
            if (!recoverScene(message)) {
                notify("The unsaved changes could not be recovered: " + message, true);
                recovered_.clear();
            } else if (!message.empty()) notify(message, true);
            else notify("Recovered. Save the scene to keep it");
            break;
        case FileAction::None: break;
    }
}

bool Editor::allowClose() {
    if (closeConfirmed_) return true;
    request(FileAction::Exit);
    if (closeConfirmed_) return true;
    glfwSetWindowShouldClose(window_.handle(), GLFW_FALSE);
    if (window_.isMinimized()) glfwRestoreWindow(window_.handle());  // so the question can be seen
    return false;
}

void Editor::sceneReplaced(const std::string& path) {
    scenePath_  = path;
    history_.reset(scene_);
    savedState_ = history_.current();
    checkedStructure_ = 0;
    findings_.clear();

    releaseUnusedAssets(scene_);  // nothing can bring back the previous scene now
}

void Editor::openScene(const std::string& path) {
    stopPlaying();
    std::string message;
    if (!openSceneFile(path, message)) {
        notify("Could not open the scene: " + message, true);
        return;
    }
    if (message.empty()) notify("Scene opened");
    else notify(message, true);
}

bool Editor::save(bool chooseFile) {
    if (playing()) return false;
    std::string path = scenePath_;
    if (chooseFile || path.empty()) path = FileDialog::saveScene(window_.handle(), scenePath_.empty() && project_ ? project_.path(std::string(Project::kScenes) + "/Untitled.scene") : scenePath_);
    if (path.empty()) return false;
    std::string message;
    if (!saveSceneFile(path, message)) {
        notify("Could not save the scene: " + message, true);
        return false;
    }
    if (project_ && project_.relative(path).rfind(std::string(Project::kScenes) + "/", 0) != 0 && project_.relative(path) != project_.startScene) {
        notify("Scene saved, but it is not in the folder scenes of the project, so it will not be a part of the finished game", true);
    } else notify("Scene saved");
    return true;
}

void Editor::notify(const std::string& message, bool isError) {
    notice_        = message;
    noticeIsError_ = isError;
    noticeSeconds_ = isError ? 8.0f : 3.0f;
    if (isError) editorLog::write(message);
}

void Editor::updateTitle() {
    const std::string name  = scenePath_.empty() ? "Untitled" : MeshLibrary::toUtf8(MeshLibrary::toPath(scenePath_).stem());
    // The latest undo step, as comparing every entity in every frame would take long.
    const bool        dirty = !((playing() ? playBackup_ : history_.current()) == savedState_);
    const std::string title = name + (dirty ? "*" : "") + " - " + (project_ ? project_.name + " - " : "") + "Oryn";
    if (title == title_) return;
    title_ = title;
    glfwSetWindowTitle(window_.handle(), title_.c_str());
}

void Editor::drawUnsavedPrompt() {
    if (pendingAction_ == FileAction::None) return;
    const char* const id = "Unsaved changes";
    if (!ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) return;

    ImGui::TextUnformatted("Do you want to save the changes to this scene?");
    ImGui::Dummy(ImVec2(0, ui::px(6)));
    const ImVec2 size(ui::px(110), ui::px(30));
    FileAction   next = FileAction::None;
    bool         done = false;
    ImGui::PushStyleColor(ImGuiCol_Button, ui::color::kAccent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::color::kAccent);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ui::color::kAccent);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kOnAccent);
    if (ImGui::Button("Save", size) && save(false)) { next = pendingAction_; done = true; }
    ImGui::PopStyleColor(4);
    ImGui::SameLine();
    if (ImGui::Button("Don't save", size)) { next = pendingAction_; done = true; }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", size) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) done = true;
    if (done) {
        pendingAction_ = FileAction::None;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    if (next != FileAction::None) perform(next, std::exchange(pendingPath_, ""));
}

// ---------------------------------------------------------------------------
// Recovery after a crash
// ---------------------------------------------------------------------------

namespace {
// Between two times, while something is being changed: longer for scenes that take long to write.
constexpr double kKeepSeconds = 2.0, kMaxKeepSeconds = 30.0, kKeepPause = 20.0;

double seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
}

void Editor::updateRecovery() {
    const SceneSnapshot& now = playing() ? playBackup_ : history_.current();  // the latest undo step
    if (closeConfirmed_ || now == savedState_) {
        if (recovery_.kept()) recovery_.clear();
        keptState_ = {};
        nextKeep_  = 0.0;
        return;
    }
    if (const std::string problem = recovery_.takeProblem(); !problem.empty()) notify("Unsaved changes could not be kept for the case of a crash: " + problem, true);
    if (seconds() < nextKeep_ || (recovery_.kept() && keptState_ == now)) return;
    if (!recovery_.save(now, editorCamera(), scenePath_, project_.filePath())) return;
    keptState_ = now;
    nextKeep_  = seconds() + std::clamp(recovery_.seconds() * kKeepPause, kKeepSeconds, kMaxKeepSeconds);
}

bool Editor::rescue() noexcept {
    try {
        if (!playing()) history_.commit(scene_);
    } catch (...) {
        // Then the last undo step has to do.
    }
    try {
        const SceneSnapshot& now = playing() ? playBackup_ : history_.current();
        if (closeConfirmed_ || now == savedState_) return false;
        recovery_.finish();
        if (!(recovery_.kept() && keptState_ == now)) recovery_.save(now, editorCamera(), scenePath_, project_.filePath());
        recovery_.finish();
        const std::string problem = recovery_.takeProblem();
        if (!problem.empty()) editorLog::write("Unsaved changes could not be kept: " + problem);
        return problem.empty();
    } catch (...) {
        return false;
    }
}

std::optional<std::string> Editor::recoverable() const { return recovered_.empty() ? std::nullopt : std::optional(recovered_[0].scene); }

bool Editor::recoverScene(std::string& message) {
    if (recovered_.empty()) {
        message = "there is nothing to recover";
        return false;
    }
    const RecoveredScene r = recovered_[0];
    SceneState           state;
    Camera               camera = editorCamera();
    std::string          warning;
    if (!Recovery::load(r, state, camera, message)) return false;
    std::error_code ec;
    if (r.project != project_.filePath()) {
        if (r.project.empty()) closeProject();
        else if (!openProject(r.project, warning)) warning = "The project of the scene could not be opened: " + warning;
        // It may use files that are only found now.
        if (!Recovery::load(r, state, camera, message)) return false;
    }
    stopPlaying();
    viewCamera(entt::null, 0.0f);
    camera_ = camera;
    scene_.load(std::move(state));
    sceneReplaced(r.scene);
    savedState_ = {};  // it differs from what is in the file
    if (!r.scene.empty()) rememberScene(r.scene);
    if (!warning.empty()) message = warning;
    // The old copy goes only when there is a new one.
    if (rescue()) Recovery::discard(r);
    recovered_.erase(recovered_.begin());
    return true;
}

void Editor::recoverLatest() {
    if (recovered_.empty()) return;
    std::string message;
    if (!recoverScene(message)) notify("The unsaved changes could not be recovered: " + message, true);
    else notify("The editor had to start again because of a problem with the graphics driver. Your scene is as it was; it is not saved yet", true);
}

void Editor::drawRecoveryPrompt() {
    const char* const id = "Recover unsaved changes";
    if (recovered_.empty() || pendingAction_ != FileAction::None || !askTrust_.empty() || playing()) {
        if (ImGui::IsPopupOpen(id) && ImGui::BeginPopupModal(id)) {  // an agent was faster
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
        return;
    }
    if (!ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) return;

    const RecoveredScene& r    = recovered_[0];
    const std::time_t     time = static_cast<std::time_t>(r.time);
    std::tm               local{};
#ifdef _WIN32
    localtime_s(&local, &time);
#else
    localtime_r(&time, &local);
#endif
    char when[64];
    std::strftime(when, sizeof(when), "%d %B %Y, %H:%M", &local);
    ImGui::TextUnformatted("The editor did not end as it should. These changes were not saved, but kept:");
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ImGui::BulletText("%s, %s", r.scene.empty() ? "Untitled scene" : files::fileName(r.scene).c_str(), when);
    if (!r.project.empty()) ImGui::BulletText("Project %s", files::fileName(r.project).c_str());
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ImGui::TextDisabled("The file of the scene stays as it is until you save.");
    ImGui::Dummy(ImVec2(0, ui::px(6)));
    const ImVec2 size(ui::px(110), ui::px(30));
    bool         done = false;
    ImGui::PushStyleColor(ImGuiCol_Button, ui::color::kAccent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::color::kAccent);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ui::color::kAccent);
    ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kOnAccent);
    const bool recover = ImGui::Button("Recover", size);
    ImGui::PopStyleColor(4);
    ImGui::SameLine();
    if (ImGui::Button("Delete them", size)) {
        Recovery::discard(r);
        recovered_.erase(recovered_.begin());
        done = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Later", size) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        recovered_.clear();  // asks again at the next start
        done = true;
    }
    if (recover || done) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
    if (recover) request(FileAction::Recover);
}

// ---------------------------------------------------------------------------
// Play mode
// ---------------------------------------------------------------------------

void Editor::startPlaying() {
    if (playing()) return;
    stopNavigating();
    viewCamera(entt::null, 0.0f);
    commitChanges();
    playBackup_   = history_.current();
    nextKeep_     = 0.0;  // games are where crashes are most likely
    playSelected_ = scene_.selectedId();
    playCamera_   = camera_;
    paused_       = false;
    listening_    = -1;
    previewed_    = 0;
    Runtime::keepSaves(savesFolder(), project_.folder);
    Runtime::keepSettings(project_.allSettings(), playerSettingsFile(project_, scenePath_, false));
    Runtime::keepLoadingScreen(project_.loadingDesign());
    Runtime::keepTexts(project_.texts.empty() ? "" : project_.path(project_.texts));
    Runtime::keepMultiplayer(project_.multiplayer, project_.name);
    particles_.clear();
    runtime_      = std::make_unique<Runtime>(scene_, camera_, &output_, scenePath_);
    runtime_->loadsInBackground = true;
    testPlayers_  = std::make_unique<TestPlayers>(*runtime_, [this](Scene& scene, Camera& camera, std::string&) {
        playBackup_.restore(scene, 0);
        camera = playCamera_;
        return true;
    }, scenePath_);
    listen("");
}

// Puts the scene back exactly as it was before playing.
void Editor::stopPlaying() {
    if (!playing()) return;
    captureMouse(false);
    recapture_ = false;
    playerWindows_.clear();
    testPlayers_.reset();
    runtime_.reset();
    paused_ = false;
    playBackup_.restore(scene_, playSelected_);
    playBackup_ = {};
    camera_ = playCamera_;
}

void Editor::updatePlay(float deltaSeconds) {
    if (navigation_ == Navigation::None && devices_.mouseCaptured() && (paused_ || !mouseLook() || !devices_.focused())) {
        recapture_ = playing() && !paused_ && runtime_->ui().interactive() && devices_.focused();  // a menu has opened
        captureMouse(false);
    } else if (recapture_ && playing() && !paused_ && mouseLook() && devices_.focused()) {
        recapture_ = false;
        captureMouse(true);
    }
    if (paused_ && connected()) {  // the others don't wait
        runtime_->updateNetwork();
        runtime_->flush();
        testPlayers_->updateNetwork();
    }
    const std::string typed = window_.takeTyped();
    devices_.vibrate(playing() && !paused_ ? runtime_->vibration() : glm::vec2(0.0f));
    if (!playing() || paused_) return;

    RawInput       input = devices_.read();
    const ImGuiIO& io    = ImGui::GetIO();
    if (!io.WantTextInput) runtime_->type(typed);
    auto           mute  = [&](InputSource first, InputSource last) { std::fill(input.begin() + static_cast<int>(first), input.begin() + static_cast<int>(last) + 1, 0.0f); };
    if (io.WantTextInput) mute(InputSource::A, InputSource::Escape);
    if (io.KeyCtrl) for (const InputSource s : {InputSource::N, InputSource::O, InputSource::P}) mute(s, s);  // shortcuts of the editor
    if (!devices_.mouseCaptured() && io.WantCaptureMouse) mute(InputSource::MouseLeft, InputSource::MouseWheel);
    const float              dots  = std::max(io.DisplayFramebufferScale.x, 1e-3f);
    std::optional<glm::vec2> pointer;
    if (!devices_.mouseCaptured() && !io.WantCaptureMouse && devices_.focused()) pointer = devices_.pointer() - viewportPos_ * dots;
    runtime_->setScreen(viewportSize_ * dots);
    runtime_->update(deltaSeconds, input, pointer);
    testPlayers_->update(deltaSeconds);
    if (runtime_->quitRequested()) {
        stopPlaying();
        notify("The game has ended itself");
    }
}

void Editor::updateView() {
    if (!playing() && lookThrough_) {
        const entt::entity e = scene_.findById(lookThrough_);
        if (e == entt::null || !scene_.has<GameCamera>(e)) viewCamera(entt::null, 0.0f);  // it was deleted
        else CameraDirector::preview(scene_, e).applyTo(camera_);
    } else if (playing() && paused_) {
        runtime_->updateView();  // the direction may have been changed
    }

    // The picture of a scene's camera fills the visible part of the viewport. The user's own view fills the window,
    // behind the panels.
    const entt::entity viewed = viewedCamera();
    const ImVec2       window = ImGui::GetIO().DisplaySize;
    camera_.frame             = {0.0f, 0.0f, 1.0f, 1.0f};
    if (viewed != entt::null && viewportSize_.x >= 1.0f && viewportSize_.y >= 1.0f && window.x >= 1.0f && window.y >= 1.0f) {
        camera_.frame = {viewportPos_.x / window.x, viewportPos_.y / window.y, viewportSize_.x / window.x, viewportSize_.y / window.y};
    }
    renderer_.settings.gameView = viewed != entt::null;
    renderer_.settings.veil     = viewed == entt::null && !playing();
    renderer_.settings.hidden   = playing() ? runtime_->cameras().hiddenNow(scene_) : viewed == entt::null ? viewed : CameraDirector::hidden(scene_, scene_.id(viewed));
}

void Editor::captureMouse(bool captured) {
    if (captured == devices_.mouseCaptured()) return;
    devices_.captureMouse(captured);
    ImGuiIO& io = ImGui::GetIO();
    if (captured) io.ConfigFlags |= ImGuiConfigFlags_NoMouse;
    else io.ConfigFlags &= ~ImGuiConfigFlags_NoMouse;
}

// Play/pause/stop, centred in the menu bar.
void Editor::drawPlayControls() {
    const float  gap = ui::px(4), h = ui::px(24), y = std::round((ImGui::GetWindowHeight() - h) * 0.5f);
    const ImVec2 size(ui::px(34), h);
    const float  x = std::max((ImGui::GetWindowWidth() - size.x * 3.0f - gap * 2.0f) * 0.5f, ImGui::GetCursorPosX() + ui::px(12));

    ImGui::SetCursorPos(ImVec2(x, y));
    if (ui::iconButton("##play", ui::Icon::Play, nullptr, size, playing() && !paused_)) {
        if (playing()) paused_ = false;
        else playOrAsk();
    }
    ImGui::SetItemTooltip(playing() ? "Resume" : "Play (Ctrl+P)");
    ImGui::BeginDisabled(!playing());
    ImGui::SetCursorPos(ImVec2(x + size.x + gap, y));
    if (ui::iconButton("##pause", ui::Icon::Pause, nullptr, size, paused_)) paused_ = !paused_;
    ImGui::SetItemTooltip("Pause");
    ImGui::SetCursorPos(ImVec2(x + (size.x + gap) * 2.0f, y));
    if (ui::iconButton("##stop", ui::Icon::Stop, nullptr, size)) stopPlaying();
    ImGui::SetItemTooltip("Stop and restore the scene (Ctrl+P)");
    ImGui::EndDisabled();
}
