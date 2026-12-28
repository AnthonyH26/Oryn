// The parts of the editor that deal with what games need: the input mapping and the events.
#include "editor/Editor.h"

#include "editor/Theme.h"

#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

// Which keys and buttons trigger the actions of the scene.
void Editor::drawInput() {
    if (!showInput_) {
        listening_ = -1;
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(40), viewportPos_.y + ui::px(70)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(460), ui::px(520)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Input Mapping", &showInput_, ImGuiWindowFlags_NoDocking)) {
        ImGui::End();
        return;
    }
    std::vector<InputAction>& actions = scene_.environment.input.actions;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Belongs to the scene, unless it is the one of the project. Move, Look, Jump, Sprint, Crouch and Walk control players and cameras; other actions are for the game's own code.");
    ImGui::PopTextWrapPos();
    ImGui::BeginDisabled(playing());

    if (listening_ >= static_cast<int>(actions.size())) listening_ = -1;
    if (listening_ >= 0) {  // the next key belongs to this action; the mouse is needed to click, so it is chosen from the list
        const RawInput raw = devices_.read();
        for (int i = 0; i < kInputSources && listening_ >= 0; ++i) {
            const auto s = static_cast<InputSource>(i);
            if (s >= InputSource::MouseLeft && s <= InputSource::MouseWheel) continue;
            if (std::abs(raw[static_cast<size_t>(i)]) < 0.6f) continue;
            actions[static_cast<size_t>(listening_)].bindings.push_back({s, {1.0f, 0.0f}});
            listening_ = -1;
        }
        if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) listening_ = -1;
    }

    int          removeAction = -1;
    const float  gap = ui::px(6), square = ui::px(28);
    for (size_t a = 0; a < actions.size(); ++a) {
        InputAction& action = actions[a];
        ImGui::PushID(static_cast<int>(a));
        ImGui::Dummy(ImVec2(0, ui::px(4)));
        ui::sectionHeader(action.name.c_str());
        ui::propertyLabel("Kind");
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - square - gap);
        static const char* const kKinds[] = {"Button", "Axis (-1 to 1)", "Stick (two directions)"};
        int                      kind     = static_cast<int>(action.kind);
        if (ImGui::Combo("##kind", &kind, kKinds, IM_ARRAYSIZE(kKinds))) action.kind = static_cast<InputAction::Kind>(kind);
        ImGui::SameLine(0.0f, gap);
        if (ui::iconButton("##removeAction", ui::Icon::Trash, nullptr, ImVec2(square, 0))) removeAction = static_cast<int>(a);
        ImGui::SetItemTooltip("Remove the action");

        int removeBinding = -1;
        for (size_t b = 0; b < action.bindings.size(); ++b) {
            InputBinding& binding = action.bindings[b];
            ImGui::PushID(static_cast<int>(b));
            ui::propertyLabel(b == 0 ? "Keys" : "");
            const float numbers = action.kind == InputAction::Kind::Button ? 0.0f : action.kind == InputAction::Kind::Axis ? ui::px(70) : ui::px(130);
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - square - gap - (numbers > 0.0f ? numbers + gap : 0.0f));
            if (ImGui::BeginCombo("##source", inputSourceName(binding.source), ImGuiComboFlags_HeightLarge)) {
                for (int i = 0; i < kInputSources; ++i) {
                    const auto s = static_cast<InputSource>(i);
                    if (ImGui::Selectable(inputSourceName(s), s == binding.source)) binding.source = s;
                    if (s == binding.source && ImGui::IsWindowAppearing()) ImGui::SetScrollHereY();
                }
                ImGui::EndCombo();
            }
            if (numbers > 0.0f) {
                ImGui::SameLine(0.0f, gap);
                ImGui::SetNextItemWidth(numbers);
                if (action.kind == InputAction::Kind::Axis) ImGui::DragFloat("##direction", &binding.direction.x, 0.01f, -100.0f, 100.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                else ImGui::DragFloat2("##direction", &binding.direction.x, 0.01f, -100.0f, 100.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
                ImGui::SetItemTooltip(action.kind == InputAction::Kind::Axis ? "Use -1 for the opposite direction" : "To the right, and forwards or up");
            }
            ImGui::SameLine(0.0f, gap);
            if (ui::iconButton("##removeBinding", ui::Icon::Trash, nullptr, ImVec2(square, 0), false, ui::color::kTextDim)) removeBinding = static_cast<int>(b);
            ImGui::PopID();
        }
        if (removeBinding >= 0) action.bindings.erase(action.bindings.begin() + removeBinding);
        ui::propertyLabel(action.bindings.empty() ? "Keys" : "");
        const bool   listening = listening_ == static_cast<int>(a);
        const ImVec2 half(std::floor((ImGui::GetContentRegionAvail().x - gap) * 0.5f), 0);
        if (ImGui::Button(listening ? "Press a key..." : "Add a key", half)) listening_ = listening ? -1 : static_cast<int>(a);
        ImGui::SetItemTooltip("Or a gamepad button. Esc cancels");
        ImGui::SameLine(0.0f, gap);
        if (ImGui::Button("Add from list", half)) action.bindings.push_back({InputSource::MouseLeft, {1.0f, 0.0f}});
        ImGui::PopID();
    }
    if (removeAction >= 0) {
        actions.erase(actions.begin() + removeAction);
        listening_ = -1;
    }

    ImGui::Dummy(ImVec2(0, ui::px(6)));
    ui::sectionHeader("New action");
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ui::px(90) - gap);
    const bool enter = ImGui::InputTextWithHint("##newAction", "Name, such as Fire", &newAction_, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine(0.0f, gap);
    const bool usable = !newAction_.empty() && !scene_.environment.input.find(newAction_);
    ImGui::BeginDisabled(!usable);
    if ((ImGui::Button("Add", ImVec2(ui::px(90), 0)) || enter) && usable) {
        actions.push_back({newAction_, InputAction::Kind::Button, {}});
        newAction_.clear();
    }
    ImGui::EndDisabled();
    // Scenes that were made before these actions existed.
    std::vector<InputAction> missing;
    std::string              names;
    for (const InputAction& a : InputMap::defaults()) {
        if (scene_.environment.input.find(a.name)) continue;
        names += (names.empty() ? "" : ", ") + a.name;
        missing.push_back(a);
    }
    if (!missing.empty()) {
        if (ImGui::Button(("Add " + names).c_str(), ImVec2(ImGui::GetContentRegionAvail().x, 0))) actions.insert(actions.end(), missing.begin(), missing.end());
        ImGui::SetItemTooltip("Actions for players and cameras that this scene does not have, with their usual keys");
    }
    if (project_) {
        const bool same = scene_.environment.input == InputMap{};
        ImGui::BeginDisabled(same);
        if (ImGui::Button("Use for all scenes of the project", ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
            Project     p = project_;
            std::string error;
            p.input = scene_.environment.input.actions;
            if (*p.input == InputMap::builtIn()) p.input.reset();
            if (changeProject(p, error)) notify("Scenes without a mapping of their own now use this one");
            else notify("The project could not be saved: " + error, true);
        }
        ImGui::SetItemTooltip("Makes this the mapping of the project. Scenes that have a different one of their own keep it");
        ImGui::EndDisabled();
    }
    if (ui::iconButton("##defaults", ui::Icon::Reset, project_ && project_.input ? "Back to those of the project" : "Back to the defaults", ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
        scene_.environment.input = {};
        listening_               = -1;
    }
    ImGui::EndDisabled();
    ImGui::End();
}

void Editor::drawEvents() {
    if (!showEvents_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(12), viewportPos_.y + ui::px(56)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(420), ui::px(260)), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Game Events", &showEvents_, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing)) {
        ImGui::Checkbox("Collisions", &showCollisions_);
        if (!playing()) {
            ImGui::TextDisabled("Play the game to see what happens in it.");
        } else if (ImGui::BeginChild("##list")) {
            using T = oryn::Event::Type;
            std::vector<const oryn::Event*> shown;
            for (const oryn::Event& e : runtime_->events()) if (showCollisions_ || (e.type != T::CollisionBegin && e.type != T::CollisionEnd)) shown.push_back(&e);
            const bool       atEnd = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;
            ImGuiListClipper clipper;
            clipper.Begin(static_cast<int>(shown.size()));
            while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
                const oryn::Event& e     = *shown[static_cast<size_t>(i)];
                const std::string  a     = e.entity ? e.name : "Floor", b = e.other ? e.otherName : "Floor";
                char               speed[32];
                std::snprintf(speed, sizeof(speed), " at %.1f m/s", static_cast<double>(e.speed));
                std::string text;
                switch (e.type) {
                    case T::CollisionBegin: text = a + " hits " + b + speed; break;
                    case T::CollisionEnd: text = a + " leaves " + b; break;
                    case T::TriggerEnter: text = b + " enters " + a; break;
                    case T::TriggerExit: text = b + " leaves the area of " + a; break;
                    case T::JointBreak: text = "The joint between " + a + " and " + (e.other ? b : "the world") + " breaks"; break;
                    case T::Arrive: text = a + (e.text.empty() ? " has arrived" : " cannot get to its goal") + (e.other ? ": " + b : ""); break;
                    case T::Click: text = a + " was clicked"; break;
                    case T::Change: text = a + " is now " + e.text; break;
                    case T::Created: text = a + " was created"; break;
                    case T::Animation: text = a + ": " + e.text; break;
                    case T::SoundStart: text = (e.entity ? a + " plays " : "Plays ") + e.text; break;
                    case T::SoundEnd: text = e.text + " has ended"; break;
                    case T::Destroyed: text = a + " was destroyed"; break;
                    case T::Error: text = (e.entity ? e.name + ": " : std::string()) + e.text; break;
                    default: text = e.text;
                }
                ImGui::TextDisabled("%7.2f", static_cast<double>(e.time));
                ImGui::SameLine();
                if (e.type == T::Error) ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kDanger);
                ImGui::TextUnformatted(text.c_str());
                if (e.type == T::Error) {
                    ImGui::PopStyleColor();
                    ImGui::SetItemTooltip("%s", e.text.c_str());
                }
            }
            if (atEnd) ImGui::SetScrollHereY(1.0f);
            ImGui::EndChild();
        } else ImGui::EndChild();
    }
    ImGui::End();
}

void Editor::drawBody(entt::entity e, bool selected) {
    const glm::mat4 m = scene_.world(e).matrix();
    glm::vec2       corners[8];
    for (int i = 0; i < 8; ++i) {
        const glm::vec4 p = m * glm::vec4(i & 1 ? 0.5f : -0.5f, i & 2 ? 0.5f : -0.5f, i & 4 ? 0.5f : -0.5f, 1.0f);
        if (!projectToScreen(glm::vec3(p), corners[i])) return;
    }
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    for (int i = 0; i < 8; ++i) {
        for (const int bit : {1, 2, 4}) {
            if (i & bit) continue;
            const glm::vec2 a = corners[i], b = corners[i | bit];
            dl->AddLine(ImVec2(a.x, a.y), ImVec2(b.x, b.y), selected ? ui::color::kAccent : ui::color::kTextDim, ui::px(selected ? 1.5f : 1.0f));
        }
    }
}
