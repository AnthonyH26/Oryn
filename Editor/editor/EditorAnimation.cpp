// The parts of the editor that deal with animations.
#include "editor/Editor.h"

#include "animation/Animation.h"
#include "assets/Files.h"
#include "core/FileDialog.h"
#include "core/Window.h"
#include "editor/Forms.h"
#include "editor/Theme.h"
#include "render/MeshLibrary.h"

#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cmath>

using namespace forms;

// Models are shown as they are at the start of the game, or in the middle of the animation that is being looked at.
void Editor::updateAnimation(float deltaSeconds) {
    if (playing()) return;
    animation::refresh(scene_);
    if (!previewed_) return;
    const entt::entity e   = scene_.findById(previewed_);
    const Animator*    a   = e == entt::null ? nullptr : scene_.find<Animator>(e);
    const Rig*         rig = a ? animation::rigOf(scene_.find<MeshRenderer>(e), a) : nullptr;
    animation::Look look{previewName_, previewPhase_, previewValues_, {}};
    bool            there = rig != nullptr;
    if (there && previewTransition_ >= 0) {
        const auto at = [&] { return animation::transitionAt(*rig, *a, previewLayer_, static_cast<size_t>(previewTransition_), previewPhase_, previewValues_); };
        auto       m  = at();
        if (m && previewRuns_) {
            previewPhase_ += deltaSeconds / m->seconds;
            previewPhase_ -= std::floor(previewPhase_);
            m = at();
        }
        if (m) look = m->look;
        else there = false;
    } else if (there && previewRuns_) {
        bool back = false;
        for (const AnimationLayer& l : a->layers) for (const AnimationState& s : l.states) back |= s.speed < 0.0f && animation::stateName(s, *rig) == previewName_;
        previewPhase_ += (back ? -deltaSeconds : deltaSeconds) / std::max(animation::duration(*rig, *a, previewName_, previewValues_), 0.01f);
        previewPhase_ -= std::floor(previewPhase_);
        look.phase = previewPhase_ = std::min(previewPhase_, 0.9999f);
    }
    if (!there || scene_.selected != e || !animation::preview(scene_, e, look)) {
        if (e != entt::null) animation::endPreview(scene_, e);
        previewed_         = 0;
        previewTransition_ = -1;
    }
}

void Editor::drawAnimation(entt::entity e) {
    Animator&  a   = *scene_.find<Animator>(e);
    const Rig* rig = animation::rigOf(scene_.find<MeshRenderer>(e), &a);
    if (!rig) {
        ImGui::TextDisabled("The model has no animations.");
        return;
    }
    const float gap = ui::px(6);
    if (a.simple()) {
        AnimationState& s = a.layers[0].states[0];
        ui::propertyLabel("Clip");
        if (chooseName("##clip", s.clip, rig->clips, kName, rig->clips.empty() ? "None" : ("First: " + rig->clips[0].name).c_str())) s.name.clear(), previewPhase_ = 0.0f;
        ui::propertyLabel("Speed");
        ImGui::DragFloat("##speed", &s.speed, 0.01f, -100.0f, 100.0f, "%.2f x", ImGuiSliderFlags_AlwaysClamp);
        ui::propertyLabel("Loop");
        checkbox("##loop", &s.loop);
    } else {
        ui::propertyLabel("States");
        ImGui::AlignTextToFramePadding();
        size_t states = 0;
        for (const AnimationLayer& l : a.layers) states += l.states.size();
        ImGui::Text("%zu in %zu layer%s", states, a.layers.size(), a.layers.size() == 1 ? "" : "s");
    }
    if (playing()) {
        ui::propertyLabel("Playing");
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(animation::current(scene_, e).c_str());
    } else {
        // What to look at: the states, then all clips.
        std::vector<std::string> names;
        for (const AnimationLayer& l : a.layers) for (const AnimationState& s : l.states) names.push_back(!s.name.empty() ? s.name : !s.clip.empty() ? s.clip : rig->clips.empty() ? "" : rig->clips[0].name);
        for (const AnimationClip& c : rig->clips) names.push_back(c.name);
        std::vector<std::string> shown;
        for (const std::string& n : names) if (!n.empty() && std::find(shown.begin(), shown.end(), n) == shown.end()) shown.push_back(n);
        const bool active = previewed_ == scene_.id(e);
        if (!shown.empty()) {
            ui::propertyLabel("Preview");
            const float button = ui::px(28);
            if (ui::iconButton("##preview", active && previewRuns_ ? ui::Icon::Pause : ui::Icon::Play, nullptr, ImVec2(button, 0), active)) {
                if (!active) {
                    previewed_    = scene_.id(e);
                    previewName_  = shown[0];
                    previewTransition_ = -1;
                    previewValues_.clear();
                    previewPhase_ = 0.0f;
                    previewRuns_  = true;
                } else previewRuns_ = !previewRuns_;
            }
            ImGui::SetItemTooltip("Shows the animation without playing the game");
            ImGui::SameLine(0.0f, gap);
            if (active) {
                widthWithout(button);
                if (chooseName("##previewName", previewName_, shown, [](const std::string& s) { return s; }, nullptr)) previewTransition_ = -1, previewPhase_ = 0.0f;
                ImGui::SameLine(0.0f, gap);
                if (ui::iconButton("##endPreview", ui::Icon::Stop, nullptr, ImVec2(button, 0))) {
                    animation::endPreview(scene_, e);
                    previewed_ = 0;
                }
                ui::propertyLabel("");
                if (ImGui::SliderFloat("##phase", &previewPhase_, 0.0f, 0.999f, "%.2f")) previewRuns_ = false;
            } else {
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%zu clip%s", rig->clips.size(), rig->clips.size() == 1 ? "" : "s");
            }
        }
    }
    ImGui::BeginDisabled(playing());
    if (a.rootMotion || std::any_of(rig->clips.begin(), rig->clips.end(), [](const AnimationClip& c) { return c.mover >= 0; })) {
        ui::propertyLabel("Root motion");
        checkbox("##rootMotion", &a.rootMotion);
        ImGui::SetItemTooltip("Clips that lead somewhere, such as a roll, move the object itself");
    }
    editList("clipFiles", a.clipFiles, [&](std::string& file, auto removable) {
        ui::propertyLabel("Clips from");
        widthWithout(ui::px(28));
        std::string name = files::fileName(file);
        ImGui::InputText("##file", &name, ImGuiInputTextFlags_ReadOnly);
        ImGui::SetItemTooltip("%s", file.c_str());
        removable();
    });
    rig = animation::rigOf(scene_.find<MeshRenderer>(e), &a);  // the list may have changed
    std::string added;
    ui::propertyLabel("");
    if (ImGui::Button("Add clips from a file...", ImVec2(-FLT_MIN, 0))) added = FileDialog::open(window_.handle(), FileDialog::Type::Model);
    ImGui::SetItemTooltip("Animations of another .glb or .gltf file, for a skeleton with the same bones.\nFiles can also be dropped here from the Assets panel.");
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_PATH")) added = static_cast<const char*>(payload->Data);
        ImGui::EndDragDropTarget();
    }
    if (!added.empty()) addClipFile(e, added), rig = animation::rigOf(scene_.find<MeshRenderer>(e), &a);
    if (a.simple() && animation::locomotion(*rig, 1.0f)) {
        ui::propertyLabel("");
        if (ImGui::Button("Set up walking", ImVec2(-FLT_MIN, 0))) {
            animation::setUpWalking(scene_, e);
            rig = animation::rigOf(scene_.find<MeshRenderer>(e), &a);
        }
        ImGui::SetItemTooltip("Stands, walks, runs and jumps by how the object moves, with the clips that are called so");
    }
    if (const MeshLibrary::ClipSet* set = a.clipFiles.empty() ? nullptr : MeshLibrary::withClips(scene_.find<MeshRenderer>(e)->modelId, a.clipFiles)) {
        for (const std::string& note : set->notes) ImGui::TextWrapped("Note: %s", note.c_str());
    }
    ImGui::EndDisabled();
    if (const std::string problem = animation::problem(a, rig); !problem.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kDanger);
        ImGui::TextWrapped("Check: %s", problem.c_str());
        ImGui::PopStyleColor();
    }
    ui::propertyLabel("");
    if (ImGui::Button(showAnimation_ ? "Close the editor" : "States, events, layers...", ImVec2(-FLT_MIN, 0))) showAnimation_ = !showAnimation_;
}

void Editor::drawAttachment(entt::entity e) {
    BoneAttachment&    attachment = *scene_.find<BoneAttachment>(e);
    const entt::entity parent     = scene_.parent(e);
    const Rig*         rig        = parent == entt::null ? nullptr : animation::rigOf(scene_.find<MeshRenderer>(parent));
    if (!rig) {
        ImGui::TextDisabled("The parent has no bones.");
        return;
    }
    ui::propertyLabel("Follows");
    const WorldTransform was = scene_.world(e);
    if (chooseName("##bone", attachment.bone, rig->nodes, kName, "Choose a bone")) {
        animation::refresh(scene_);
        scene_.setWorld(e, was);  // stays where it is
    }
    ImGui::SetItemTooltip("Position, rotation and scale are relative to the bone");
    ui::propertyLabel("");
    if (ui::iconButton("##snap", ui::Icon::Focus, "Move to the bone", ImVec2(ImGui::GetContentRegionAvail().x, 0))) scene_.transform(e).position = scene_.transform(e).rotation = glm::vec3(0.0f);
}
