// The parts of the editor that deal with animations.
#include "editor/Editor.h"

#include "animation/Animation.h"
#include "assets/Files.h"
#include "core/FileDialog.h"
#include "core/Window.h"
#include "editor/Theme.h"
#include "render/MeshLibrary.h"

#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cmath>

namespace {

// Chooses one of several names. `none` is what "" is called; null if it may not be chosen.
template <typename List, typename NameOf>
bool chooseName(const char* id, std::string& value, const List& list, NameOf nameOf, const char* none) {
    bool changed = false;
    if (ImGui::BeginCombo(id, value.empty() && none ? none : value.c_str(), ImGuiComboFlags_HeightLarge)) {
        if (none && ImGui::Selectable(none, value.empty())) value.clear(), changed = true;
        for (const auto& x : list) {
            const std::string name = nameOf(x);
            if (name.empty() || !ImGui::Selectable(name.c_str(), name == value)) continue;
            value   = name;
            changed = true;
        }
        ImGui::EndCombo();
    }
    return changed;
}

const auto kName = [](const auto& x) { return x.name; };

bool trash(const char* id) {
    return ui::iconButton(id, ui::Icon::Trash, nullptr, ImVec2(ui::px(28), 0), false, ui::color::kTextDim);
}

void checkbox(const char* id, bool* value) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::Checkbox(id, value);
    ImGui::PopStyleVar();
}

// Leaves room for something behind the next item.
void widthWithout(float behind) { ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - behind - ui::px(6), 1.0f)); }

// Calls f(item) for each one, with a button to remove it at the end of the line on which f leaves room (28 px + gap).
template <typename T, typename F>
void editList(const char* id, std::vector<T>& list, F&& f) {
    int removed = -1;
    ImGui::PushID(id);
    for (size_t i = 0; i < list.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        f(list[i], [&] {
            ImGui::SameLine(0.0f, ui::px(6));
            if (trash("##remove")) removed = static_cast<int>(i);
        });
        ImGui::PopID();
    }
    ImGui::PopID();
    if (removed >= 0) list.erase(list.begin() + removed);
}

std::string freeName(const std::string& base, const auto& list) {
    for (int i = 1;; ++i) {
        const std::string name = base + " " + std::to_string(i);
        if (std::none_of(list.begin(), list.end(), [&](const auto& x) { return x.name == name; })) return name;
    }
}

}  // namespace

// Models are shown as they are at the start of the game, or in the middle of the animation that is being looked at.
void Editor::updateAnimation(float deltaSeconds) {
    if (playing()) return;
    animation::refresh(scene_);
    if (!previewed_) return;
    const entt::entity e   = scene_.findById(previewed_);
    const Animator*    a   = e == entt::null ? nullptr : scene_.find<Animator>(e);
    const Rig*         rig = a ? animation::rigOf(scene_.find<MeshRenderer>(e), a) : nullptr;
    if (previewRuns_ && rig) {
        previewPhase_ += deltaSeconds / std::max(animation::duration(*rig, *a, previewName_), 0.01f);
        previewPhase_ -= std::floor(previewPhase_);
    }
    if (!rig || scene_.selected != e || !animation::preview(scene_, e, previewName_, previewPhase_)) {
        if (e != entt::null) animation::endPreview(scene_, e);
        previewed_ = 0;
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
                    previewPhase_ = 0.0f;
                    previewRuns_  = true;
                } else previewRuns_ = !previewRuns_;
            }
            ImGui::SetItemTooltip("Shows the animation without playing the game");
            ImGui::SameLine(0.0f, gap);
            if (active) {
                widthWithout(button);
                chooseName("##previewName", previewName_, shown, [](const std::string& s) { return s; }, nullptr);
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
    if (ImGui::Button(showAnimation_ ? "Close the editor" : "States, layers, IK...", ImVec2(-FLT_MIN, 0))) showAnimation_ = !showAnimation_;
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

void Editor::drawAnimationWindow() {
    if (!showAnimation_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(12), viewportPos_.y + ui::px(56)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(470), ui::px(560)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Animation", &showAnimation_, ImGuiWindowFlags_NoDocking)) {
        ImGui::End();
        return;
    }
    const entt::entity e   = scene_.selected;
    Animator*          a   = e == entt::null ? nullptr : scene_.find<Animator>(e);
    const Rig*         rig = a ? animation::rigOf(scene_.find<MeshRenderer>(e), a) : nullptr;
    if (!rig) {
        ui::emptyState(ui::Icon::Play, "No animation", "Select a model that has animations.");
        ImGui::End();
        return;
    }
    const float  gap = ui::px(6), remove = ui::px(28);
    const ImVec2 wide(-FLT_MIN, 0);
    ImGui::BeginDisabled(playing());

    ui::sectionHeader("Parameters");
    editList("parameters", a->parameters, [&](AnimationParameter& p, auto removable) {
        const float part = (ImGui::GetContentRegionAvail().x - remove - gap * 4.0f) * 0.25f;
        ImGui::SetNextItemWidth(part);
        ImGui::InputTextWithHint("##name", "Name", &p.name);
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth(part);
        int kind = static_cast<int>(p.kind);
        if (ImGui::Combo("##kind", &kind, "Number\0Yes or no\0Trigger\0")) p.kind = static_cast<AnimationParameter::Kind>(kind);
        ImGui::SetItemTooltip("A trigger is reset by the transition that it causes");
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth(part);
        if (p.kind == AnimationParameter::Kind::Number) ImGui::DragFloat("##value", &p.value, 0.01f, 0.0f, 0.0f, "%.2f");
        else {
            bool on = p.value != 0.0f;
            if (ImGui::Checkbox("##on", &on)) p.value = on ? 1.0f : 0.0f;
            ImGui::SameLine();
            ImGui::Dummy(ImVec2(std::max(part - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x, 1.0f), 1.0f));
        }
        ImGui::SetItemTooltip("Value at the start");
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth(part);
        std::vector<std::string> sources{"speed", "verticalSpeed", "grounded", "crouching"};
        for (const InputAction& action : scene_.environment.input.actions) sources.push_back("input:" + action.name);
        chooseName("##source", p.source, sources, [](const std::string& s) { return s; }, "Set by the game");
        ImGui::SetItemTooltip("Where the value comes from: how fast the object moves, whether it stands on something or crouches, or an action of the input mapping");
        removable();
    });
    if (ImGui::Button("Add parameter", wide)) a->parameters.push_back({freeName("parameter", a->parameters)});

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Layers");
    animationLayer_ = std::min(animationLayer_, a->layers.size() - 1);
    for (size_t l = 0; l < a->layers.size(); ++l) {
        if (l) ImGui::SameLine(0.0f, gap);
        const std::string name = (a->layers[l].name.empty() ? (l == 0 ? "Whole body" : "Layer " + std::to_string(l + 1)) : a->layers[l].name) + "###layer" + std::to_string(l);
        ImGui::PushStyleColor(ImGuiCol_Button, l == animationLayer_ ? ImGui::GetColorU32(ImGuiCol_Header) : ImGui::GetColorU32(ImGuiCol_Button));
        if (ImGui::Button(name.c_str())) animationLayer_ = l;
        ImGui::PopStyleColor();
    }
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Button("+", ImVec2(remove, 0))) {
        AnimationLayer layer;
        layer.name           = "Layer " + std::to_string(a->layers.size() + 1);
        layer.states[0].name = "Nothing";
        a->layers.push_back(std::move(layer));
        animationLayer_ = a->layers.size() - 1;
    }
    ImGui::SetItemTooltip("Another layer on top, for example to wave while walking");
    AnimationLayer& layer = a->layers[animationLayer_];
    if (animationLayer_ > 0) {
        ui::propertyLabel("Name");
        ImGui::InputText("##layerName", &layer.name);
        ui::propertyLabel("Bone");
        chooseName("##layerBone", layer.bone, rig->nodes, kName, "All");
        ImGui::SetItemTooltip("Only this bone and those beneath it");
        ui::propertyLabel("Weight");
        ImGui::SliderFloat("##layerWeight", &layer.weight, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("States");
    bool   first = true;
    editList("states", layer.states, [&](AnimationState& s, auto removable) {
        widthWithout(remove);
        const std::string old = s.name;
        if (ImGui::InputTextWithHint("##name", s.clip.empty() ? "Name" : s.clip.c_str(), &s.name) && !old.empty()) {
            for (AnimationTransition& t : layer.transitions) {  // they refer to it by name
                if (t.from == old) t.from = s.name;
                if (t.to == old) t.to = s.name;
            }
        }
        if (first) ImGui::SetItemTooltip("The first state is the one at the start");
        first = false;
        if (layer.states.size() > 1) removable();
        ui::propertyLabel("  Plays");
        const char* const none = animationLayer_ == 0 ? "The first clip" : "Nothing";
        const std::string blending = "Blend " + std::to_string(s.points.size()) + " clips";
        if (ImGui::BeginCombo("##clip", !s.points.empty() ? blending.c_str() : s.clip.empty() ? none : s.clip.c_str(), ImGuiComboFlags_HeightLarge)) {
            if (ImGui::Selectable(none, s.points.empty() && s.clip.empty())) s.points.clear(), s.clip.clear();
            if (ImGui::Selectable("Blend clips by parameters", !s.points.empty()) && s.points.empty()) {
                for (size_t c = 0; c < std::min<size_t>(rig->clips.size(), 2); ++c) s.points.push_back({rig->clips[c].name, {static_cast<float>(c), 0.0f}});
                s.clip.clear();
            }
            for (const AnimationClip& c : rig->clips) if (ImGui::Selectable(c.name.c_str(), s.points.empty() && s.clip == c.name)) s.points.clear(), s.clip = c.name;
            ImGui::EndCombo();
        }
        if (!s.points.empty()) {
            const float half = (ImGui::GetContentRegionAvail().x - ui::px(84) - gap) * 0.5f;
            ui::propertyLabel("  By");
            ImGui::SetNextItemWidth(half);
            chooseName("##x", s.blendX, a->parameters, kName, "-");
            ImGui::SameLine(0.0f, gap);
            ImGui::SetNextItemWidth(half);
            chooseName("##y", s.blendY, a->parameters, kName, "-");
            ImGui::SetItemTooltip("A second parameter, for example for walking sideways");
            editList("points", s.points, [&](AnimationState::Point& p, auto removePoint) {
                ui::propertyLabel("");
                const float numbers = s.blendY.empty() ? ui::px(70) : ui::px(140);
                widthWithout(numbers + remove + gap);
                chooseName("##pointClip", p.clip, rig->clips, kName, nullptr);
                ImGui::SameLine(0.0f, gap);
                ImGui::SetNextItemWidth(numbers);
                if (s.blendY.empty()) ImGui::DragFloat("##at", &p.at.x, 0.02f, 0.0f, 0.0f, "%.2f");
                else ImGui::DragFloat2("##at", &p.at.x, 0.02f, 0.0f, 0.0f, "%.2f");
                ImGui::SetItemTooltip("Values at which only this clip is played");
                removePoint();
            });
            ui::propertyLabel("");
            if (ImGui::Button("Add clip", wide)) s.points.push_back({rig->clips.empty() ? "" : rig->clips[0].name, {static_cast<float>(s.points.size()), 0.0f}});
        }
        ui::propertyLabel("  Speed");
        widthWithout(ui::px(90));
        ImGui::DragFloat("##speed", &s.speed, 0.01f, -100.0f, 100.0f, "%.2f x", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SameLine(0.0f, gap);
        checkbox("Loop", &s.loop);
        ImGui::Dummy(ImVec2(0, ui::px(2)));
    });
    if (ImGui::Button("Add state", wide)) {
        // From now on, states are referred to by name.
        for (AnimationState& s : layer.states) if (s.name.empty()) s.name = !s.clip.empty() ? s.clip : rig->clips.empty() ? "Start" : rig->clips[0].name;
        AnimationState s;
        for (const AnimationClip& c : rig->clips) {
            if (std::any_of(layer.states.begin(), layer.states.end(), [&](const AnimationState& x) { return x.name == c.name; })) continue;
            s.name = s.clip = c.name;
            break;
        }
        if (s.name.empty()) s.name = freeName("State", layer.states);
        layer.states.push_back(std::move(s));
    }

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Transitions");
    editList("transitions", layer.transitions, [&](AnimationTransition& t, auto removable) {
        const float half = (ImGui::GetContentRegionAvail().x - remove - ui::px(24) - gap * 3.0f) * 0.5f;
        ImGui::SetNextItemWidth(half);
        chooseName("##from", t.from, layer.states, kName, "Any state");
        ImGui::SameLine(0.0f, gap);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("to");
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth(half);
        chooseName("##to", t.to, layer.states, kName, nullptr);
        removable();
        ui::propertyLabel("  Fade");
        widthWithout(ui::px(190));
        ImGui::DragFloat("##fade", &t.fade, 0.01f, 0.0f, 60.0f, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SameLine(0.0f, gap);
        bool atEnd = t.exit >= 0.0f;
        checkbox("After", &atEnd);
        if (atEnd != (t.exit >= 0.0f)) t.exit = atEnd ? 1.0f : -1.0f;
        ImGui::SetItemTooltip("Only once this part of the state has been played; 100 %% = at its end");
        if (atEnd) {
            float percent = t.exit * 100.0f;
            ImGui::SameLine(0.0f, gap);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::DragFloat("##exit", &percent, 1.0f, 0.0f, 1000.0f, "%.0f %%", ImGuiSliderFlags_AlwaysClamp)) t.exit = percent / 100.0f;
        }
        editList("when", t.when, [&](AnimationCondition& c, auto removeCondition) {
            ui::propertyLabel("  When");
            const float part = (ImGui::GetContentRegionAvail().x - remove - gap * 3.0f) / 3.0f;
            ImGui::SetNextItemWidth(part);
            chooseName("##parameter", c.parameter, a->parameters, kName, nullptr);
            ImGui::SameLine(0.0f, gap);
            ImGui::SetNextItemWidth(part);
            int test = static_cast<int>(c.test);
            if (ImGui::Combo("##test", &test, "is above\0is below\0is\0")) c.test = static_cast<AnimationCondition::Test>(test);
            ImGui::SameLine(0.0f, gap);
            ImGui::SetNextItemWidth(part);
            if (c.test == AnimationCondition::Test::Is) {
                int yes = c.value != 0.0f ? 0 : 1;
                if (ImGui::Combo("##is", &yes, "yes\0no\0")) c.value = yes == 0 ? 1.0f : 0.0f;
            } else ImGui::DragFloat("##value", &c.value, 0.01f, 0.0f, 0.0f, "%.2f");
            removeCondition();
        });
        ui::propertyLabel("");
        ImGui::BeginDisabled(a->parameters.empty());
        if (ImGui::Button("Add condition", wide)) {
            const AnimationParameter& p = a->parameters[0];
            t.when.push_back({p.name, p.kind == AnimationParameter::Kind::Number ? AnimationCondition::Test::Above : AnimationCondition::Test::Is, p.kind == AnimationParameter::Kind::Number ? 0.1f : 1.0f});
        }
        ImGui::EndDisabled();
        ImGui::Dummy(ImVec2(0, ui::px(2)));
    });
    ImGui::BeginDisabled(layer.states.size() < 2);
    if (ImGui::Button("Add transition", wide)) layer.transitions.push_back({layer.states[0].name, layer.states[1].name});
    ImGui::EndDisabled();
    if (animationLayer_ > 0) {
        ImGui::Dummy(ImVec2(0, ui::px(4)));
        if (ui::iconButton("##removeLayer", ui::Icon::Trash, "Remove this layer", ImVec2(ImGui::GetContentRegionAvail().x, 0), false, ui::color::kDanger)) a->layers.erase(a->layers.begin() + static_cast<std::ptrdiff_t>(animationLayer_--));
    }

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Events");
    editList("marks", a->marks, [&](AnimationMark& m, auto removable) {
        const float part = (ImGui::GetContentRegionAvail().x - remove - gap * 3.0f) / 3.0f;
        ImGui::SetNextItemWidth(part);
        ImGui::InputTextWithHint("##name", "Name", &m.name);
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth(part);
        chooseName("##clip", m.clip, rig->clips, kName, nullptr);
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth(part);
        const int clip = rig->findClip(m.clip);
        ImGui::SliderFloat("##time", &m.time, 0.0f, clip < 0 ? 1.0f : rig->clips[static_cast<size_t>(clip)].duration, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
        removable();
    });
    ImGui::BeginDisabled(rig->clips.empty());
    if (ImGui::Button("Add event", wide)) a->marks.push_back({rig->clips[0].name, 0.0f, "step"});
    ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Reaching and looking (IK)");
    editList("ik", a->ik, [&](AnimationIk& ik, auto removable) {
        widthWithout(remove);
        int kind = static_cast<int>(ik.kind);
        if (ImGui::Combo("##kind", &kind, "Hand reaches for something\0Head looks at something\0Foot stands on the ground\0")) ik.kind = static_cast<AnimationIk::Kind>(kind);
        removable();
        ui::propertyLabel("  Bone");
        chooseName("##bone", ik.bone, rig->nodes, kName, nullptr);
        if (ik.kind != AnimationIk::Kind::Ground) {
            ui::propertyLabel("  Target");
            const entt::entity target = ik.target ? scene_.findById(ik.target) : entt::entity{entt::null};
            if (ImGui::BeginCombo("##target", target == entt::null ? "Choose an object" : scene_.name(target).c_str(), ImGuiComboFlags_HeightLarge)) {
                ImGuiListClipper clipper;
                clipper.Begin(static_cast<int>(scene_.entities().size()));
                while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                    const entt::entity x = scene_.entities()[static_cast<size_t>(i)];
                    ImGui::PushID(i);
                    if (x != e && ImGui::Selectable(scene_.name(x).c_str(), x == target)) ik.target = scene_.id(x);
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
        }
        ui::propertyLabel("  Weight");
        ImGui::SliderFloat("##weight", &ik.weight, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    });
    if (ImGui::Button("Add", wide)) a->ik.push_back({});

    if (!rig->morphs.empty()) {
        ImGui::Dummy(ImVec2(0, ui::px(4)));
        ui::sectionHeader("Morph targets");
        ImGui::TextDisabled("Tick those that should not follow the clips.");
        for (const std::string& name : rig->morphs) {
            ImGui::PushID(name.c_str());
            const auto it  = std::find_if(a->morphs.begin(), a->morphs.end(), [&](const MorphWeight& m) { return m.name == name; });
            bool       own = it != a->morphs.end();
            if (ImGui::Checkbox("##own", &own)) {
                if (own) a->morphs.push_back({name, 0.0f});
                else a->morphs.erase(it);
            } else if (own) {
                ImGui::SameLine(0.0f, gap);
                ImGui::SetNextItemWidth(ui::px(150));
                ImGui::SliderFloat("##weight", &it->weight, 0.0f, 1.0f, "%.2f");
            }
            ImGui::SameLine(0.0f, gap);
            ImGui::TextUnformatted(name.c_str());
            ImGui::PopID();
        }
    }
    ImGui::EndDisabled();
    ImGui::End();
}
