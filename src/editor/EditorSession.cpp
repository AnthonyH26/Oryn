// The parts of the editor that deal with scene files, undo history and play mode.
#include "editor/Editor.h"

#include "core/FileDialog.h"
#include "core/Window.h"
#include "editor/Theme.h"
#include "physics/PhysicsWorld.h"
#include "render/MeshLibrary.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cmath>

// ---------------------------------------------------------------------------
// Scene files
// ---------------------------------------------------------------------------

bool Editor::isDirty() const { return !((playing() ? playBackup_ : scene_.state()) == savedState_); }

// Runs the action now, or after asking what to do with unsaved changes.
void Editor::request(FileAction action) {
    stopPlaying();
    if (isDirty()) pendingAction_ = action;
    else perform(action);
}

void Editor::perform(FileAction action) {
    switch (action) {
        case FileAction::New: newScene(); break;
        case FileAction::Open:
            if (const std::string path = FileDialog::open(window_.handle(), FileDialog::Type::Scene); !path.empty()) openScene(path);
            break;
        case FileAction::Exit: closeConfirmed_ = true; break;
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
    savedState_ = scene_.state();
    history_.reset(scene_);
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
    if (chooseFile || path.empty()) path = FileDialog::saveScene(window_.handle(), scenePath_);
    if (path.empty()) return false;
    std::string message;
    if (!saveSceneFile(path, message)) {
        notify("Could not save the scene: " + message, true);
        return false;
    }
    notify("Scene saved");
    return true;
}

void Editor::importModel() {
    const std::string path = FileDialog::open(window_.handle(), FileDialog::Type::Model);
    if (path.empty()) return;
    std::string error;
    const int   id = MeshLibrary::load(path, error);
    if (id < 0) {
        notify("Could not import the model: " + error, true);
        return;
    }
    scene_.addModel(id, glm::vec3(camera_.target.x, 0.0f, camera_.target.z));
    focusSelected();
}

void Editor::notify(const std::string& message, bool isError) {
    notice_        = message;
    noticeIsError_ = isError;
    noticeSeconds_ = isError ? 8.0f : 3.0f;
}

void Editor::updateTitle() {
    const std::string name  = scenePath_.empty() ? "Untitled" : MeshLibrary::toUtf8(MeshLibrary::toPath(scenePath_).stem());
    const std::string title = name + (isDirty() ? "*" : "") + " - Vulkan Engine";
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
    perform(next);
}

// ---------------------------------------------------------------------------
// Play mode
// ---------------------------------------------------------------------------

void Editor::startPlaying() {
    if (playing()) return;
    history_.commit(scene_);
    playBackup_   = scene_.state();
    playSelected_ = scene_.selected;
    playCamera_   = camera_;
    paused_       = false;
    physics_      = std::make_unique<PhysicsWorld>(scene_);
}

// Puts the scene back exactly as it was before playing.
void Editor::stopPlaying() {
    if (!playing()) return;
    physics_.reset();
    paused_ = false;
    scene_.setState(playBackup_, playSelected_);
    camera_ = playCamera_;
}

void Editor::updatePlay(float deltaSeconds) {
    if (!playing() || paused_) return;

    PlayerInput input;
    if (!ImGui::GetIO().WantTextInput && !ImGui::GetIO().KeyCtrl) {
        // Relative to where the camera looks.
        const glm::vec3 forward(-std::sin(camera_.yaw), 0.0f, -std::cos(camera_.yaw));
        const glm::vec3 right(std::cos(camera_.yaw), 0.0f, -std::sin(camera_.yaw));
        if (ImGui::IsKeyDown(ImGuiKey_W)) input.move += forward;
        if (ImGui::IsKeyDown(ImGuiKey_S)) input.move -= forward;
        if (ImGui::IsKeyDown(ImGuiKey_D)) input.move += right;
        if (ImGui::IsKeyDown(ImGuiKey_A)) input.move -= right;
        if (glm::length(input.move) > 1.0f) input.move = glm::normalize(input.move);
        input.jump = ImGui::IsKeyPressed(ImGuiKey_Space, false);
    }
    physics_->update(scene_, deltaSeconds, input);
    followPlayer(deltaSeconds);
}

void Editor::followPlayer(float deltaSeconds) {
    const auto player = std::find_if(scene_.entities.begin(), scene_.entities.end(),
                                     [](const Entity& e) { return e.kind == EntityKind::Mesh && e.player; });
    if (player != scene_.entities.end()) {
        camera_.target = glm::mix(camera_.target, player->position, 1.0f - std::exp(-10.0f * deltaSeconds));
    }
}

// Play/pause/stop, centred in the menu bar.
void Editor::drawPlayControls() {
    const float  gap = ui::px(4), h = ui::px(24), y = std::round((ImGui::GetWindowHeight() - h) * 0.5f);
    const ImVec2 size(ui::px(34), h);
    const float  x = std::max((ImGui::GetWindowWidth() - size.x * 3.0f - gap * 2.0f) * 0.5f, ImGui::GetCursorPosX() + ui::px(12));

    ImGui::SetCursorPos(ImVec2(x, y));
    if (ui::iconButton("##play", ui::Icon::Play, nullptr, size, playing() && !paused_)) {
        if (playing()) paused_ = false;
        else startPlaying();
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
