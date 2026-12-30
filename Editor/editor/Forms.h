#pragma once

#include "editor/Theme.h"

#include <imgui.h>

#include <algorithm>
#include <string>
#include <vector>

// Pieces of forms that several windows of the editor use.
namespace forms {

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

inline const auto kName = [](const auto& x) { return x.name; };

inline bool trash(const char* id) {
    return ui::iconButton(id, ui::Icon::Trash, nullptr, ImVec2(ui::px(28), 0), false, ui::color::kTextDim);
}

inline void checkbox(const char* id, bool* value) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::Checkbox(id, value);
    ImGui::PopStyleVar();
}

// Leaves room for something behind the next item.
inline void widthWithout(float behind) { ImGui::SetNextItemWidth(std::max(ImGui::GetContentRegionAvail().x - behind - ui::px(6), 1.0f)); }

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

inline std::string freeName(const std::string& base, const auto& list) {
    for (int i = 1;; ++i) {
        const std::string name = base + " " + std::to_string(i);
        if (std::none_of(list.begin(), list.end(), [&](const auto& x) { return x.name == name; })) return name;
    }
}

}  // namespace forms
