// The window with the texts of the game in several languages.
#include "editor/Editor.h"

#include "assets/Files.h"
#include "core/FileDialog.h"
#include "core/Window.h"
#include "editor/Theme.h"
#include "project/GameTexts.h"

#include <imgui.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <exception>

namespace {

constexpr size_t kMostSteps = 100;

bool contains(const std::string& text, const std::string& part) {
    return std::search(text.begin(), text.end(), part.begin(), part.end(), [](unsigned char a, unsigned char b) { return std::tolower(a) == std::tolower(b); }) != text.end();
}

}  // namespace

// Reads the table when it has changed, also by an agent or a spreadsheet, and shows its texts in the scene.
void Editor::updateTexts(float deltaSeconds) {
    if ((textsAge_ += deltaSeconds) < 0.5f && textsOf_ == project_.filePath()) return;
    textsAge_ = 0.0f;
    if (textsOf_ != project_.filePath()) {
        textsOf_ = project_.filePath();
        texts_   = {};
        textsLanguage_.clear();
    }
    std::string problem;
    const auto  now = project_ ? project_.textTable(&problem) : nullptr;
    texts_.problem  = project_.texts.empty() ? "" : problem;
    if (now != texts_.file) {
        if (now && texts_.file && !(*now == texts_.table)) {
            texts_.undo.push_back(texts_.table);
            texts_.redo.clear();
        }
        texts_.file  = now;
        texts_.table = now ? *now : TextTable{};
        ++texts_.revision;
        for (const TextTable::Row& r : texts_.table.rows) for (const std::string& t : r.texts) ui::willShow(t);
        for (const std::string& l : texts_.table.languages) ui::willShow(l);
    }
    // As somebody with this language sees it.
    static texts::Language    shown;
    static uint64_t           revision = ~0ull;
    static std::string        name;
    if (revision != texts_.revision || name != textsLanguage_) shown = texts::Language(texts_.file, name = textsLanguage_), revision = texts_.revision;
    gameUi_.language = texts_.file && !textsLanguage_.empty() ? &shown : nullptr;
}

bool Editor::writeTexts(const TextTable& table) {
    try {
        const Project p = gametexts::write(project_, table);
        std::string   message;
        if (!(p == project_) && !changeProject(p, message)) throw std::runtime_error(message);
        texts_.file  = project_.textTable();
        texts_.table = texts_.file ? *texts_.file : table;
        ++texts_.revision;
        return true;
    } catch (const std::exception& e) {
        notify(std::string("The texts could not be changed: ") + e.what(), true);
        return false;
    }
}

void Editor::drawTexts() {
    if (!showTexts_ || !project_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(60), viewportPos_.y + ui::px(60)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(760), ui::px(520)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Languages", &showTexts_, ImGuiWindowFlags_NoDocking)) return ImGui::End();
    const float gap = ui::px(6);
    const auto  change = [&](const TextTable& table) {
        const TextTable before = texts_.table;
        if (table == before || !writeTexts(table)) return;
        texts_.undo.push_back(before);
        if (texts_.undo.size() > kMostSteps) texts_.undo.erase(texts_.undo.begin());
        texts_.redo.clear();
    };
    const auto findAll = [&](TextTable& table) {
        const auto found = gametexts::missing(project_, table);
        for (const gametexts::Found& f : found) table.add(f.text);
        return found.size();
    };

    if (!texts_.file) {
        ImGui::PushTextWrapPos(0.0f);
        if (!texts_.problem.empty()) {
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color::kDanger), "%s cannot be used: %s", project_.texts.c_str(), texts_.problem.c_str());
        } else {
            ImGui::TextWrapped("The game has one language so far. With a table of its texts, it speaks that of the player's Windows, or what they choose in the settings menu.");
            ImGui::Dummy(ImVec2(0, gap));
            static std::string first = "English";
            ui::propertyLabel("Written in");
            ImGui::SetNextItemWidth(ui::px(220));
            ImGui::InputText("##first", &first);
            ImGui::SetItemTooltip("The language that the scenes and scripts of the game are in now");
            ImGui::BeginDisabled(first.empty());
            if (ImGui::Button("Make a table of the texts", ImVec2(ui::px(240), ui::px(30)))) {
                TextTable t;
                t.languages  = {first};
                const size_t n = findAll(t);
                if (writeTexts(t)) notify("Found " + std::to_string(n) + (n == 1 ? " text" : " texts") + ". Add a language next");
            }
            ImGui::EndDisabled();
        }
        ImGui::PopTextWrapPos();
        return ImGui::End();
    }

    const bool here = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows), typing = ImGui::GetIO().WantTextInput;
    const auto step = [&](std::vector<TextTable>& from, std::vector<TextTable>& to) {
        if (from.empty()) return;
        const TextTable now = texts_.table, other = from.back();
        if (!writeTexts(other)) return;
        from.pop_back();
        to.push_back(now);
    };
    const bool control = ImGui::GetIO().KeyCtrl && here && !typing;
    ImGui::BeginDisabled(texts_.undo.empty());
    if (ImGui::Button("Undo") || (control && ImGui::IsKeyPressed(ImGuiKey_Z) && !ImGui::GetIO().KeyShift)) step(texts_.undo, texts_.redo);
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, gap);
    ImGui::BeginDisabled(texts_.redo.empty());
    if (ImGui::Button("Redo") || (control && ImGui::IsKeyPressed(ImGuiKey_Y))) step(texts_.redo, texts_.undo);
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Button("Find texts")) {
        TextTable    t = texts_.table;
        const size_t n = findAll(t);
        change(t);
        notify(n ? "Added " + std::to_string(n) + (n == 1 ? " text" : " texts") : std::string("The table has all texts of the saved scenes, prefabs and scripts"));
    }
    ImGui::SetItemTooltip("Adds what isn't in the table yet: texts of menus in the saved scenes and prefabs, game.translate(\"...\") in scripts,\nand what settings menus say");
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Button("Add language...")) ImGui::OpenPopup("add language");
    if (ImGui::BeginPopup("add language")) {
        static std::string name;
        if (ImGui::IsWindowAppearing()) name.clear(), ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ui::px(200));
        const bool enter = ImGui::InputTextWithHint("##name", "Deutsch", &name, ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::SetItemTooltip("As its speakers call it. Players find it under this name in the settings,\nand it is chosen by itself if their Windows is in it. German, de and de-DE work, too");
        ImGui::SameLine(0.0f, gap);
        if ((ImGui::Button("Add") || enter) && !name.empty()) {
            TextTable t = texts_.table;
            t.addLanguage(name);
            change(t);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Button("Open file")) FileDialog::run(window_.handle(), project_.path(project_.texts));
    ImGui::SetItemTooltip("%s, in the program that opens tables. The editor and the running game see at once when it is saved", project_.texts.c_str());

    static std::string search;
    static bool        incomplete = false;
    ImGui::SetNextItemWidth(ui::px(200));
    ImGui::InputTextWithHint("##search", "Search", &search);
    ImGui::SameLine(0.0f, gap);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::Checkbox("Only what is missing", &incomplete);
    ImGui::PopStyleVar();
    ImGui::SameLine(0.0f, ui::px(16));
    ImGui::TextUnformatted("In the viewport");
    ImGui::SameLine(0.0f, gap);
    ImGui::SetNextItemWidth(ui::px(150));
    if (ImGui::BeginCombo("##preview", textsLanguage_.empty() ? "As written" : textsLanguage_.c_str())) {
        if (ImGui::Selectable("As written", textsLanguage_.empty())) textsLanguage_.clear(), textsAge_ = 1.0f;
        for (const std::string& l : texts_.table.languages) if (ImGui::Selectable(l.c_str(), l == textsLanguage_)) textsLanguage_ = l, textsAge_ = 1.0f;
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("In which language the menus of the scene are shown while you edit it.\nA game that runs uses the player's settings");

    const TextTable&    table = texts_.table;
    const int           count = static_cast<int>(table.languages.size());
    std::vector<size_t> rows;
    for (size_t i = 0; i < table.rows.size(); ++i) {
        const auto& t = table.rows[i].texts;
        if (incomplete && std::ranges::none_of(t, &std::string::empty)) continue;
        if (!search.empty() && std::ranges::none_of(t, [&](const std::string& x) { return contains(x, search); })) continue;
        rows.push_back(i);
    }
    TextTable changed;
    bool      any = false;
    if (ImGui::BeginTable("texts", count + 1, ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_RowBg, ImVec2(0, -ImGui::GetFrameHeightWithSpacing()))) {
        ImGui::TableSetupScrollFreeze(1, 1);
        for (const std::string& l : table.languages) ImGui::TableSetupColumn(l.c_str(), ImGuiTableColumnFlags_WidthFixed, ui::px(count > 2 ? 220.0f : 320.0f));
        ImGui::TableSetupColumn("##remove", ImGuiTableColumnFlags_WidthFixed | ImGuiTableColumnFlags_NoResize, ImGui::GetFrameHeight());
        ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
        for (int c = 0; c < count; ++c) {
            ImGui::TableSetColumnIndex(c);
            ImGui::PushID(c);
            const size_t empty = static_cast<size_t>(std::ranges::count_if(table.rows, [&](const TextTable::Row& r) { return r.texts[static_cast<size_t>(c)].empty(); }));
            ImGui::TableHeader((table.languages[static_cast<size_t>(c)] + (empty ? " (" + std::to_string(empty) + " missing)" : "") + "##h").c_str());
            if (c > 0 && ImGui::BeginPopupContextItem("language")) {
                if (ImGui::MenuItem(("Remove " + table.languages[static_cast<size_t>(c)]).c_str())) {
                    changed = table, any = true;
                    changed.languages.erase(changed.languages.begin() + c);
                    for (TextTable::Row& r : changed.rows) r.texts.erase(r.texts.begin() + c);
                }
                ImGui::EndPopup();
            }
            if (c > 0) ImGui::SetItemTooltip("Right-click to remove the language");
            ImGui::PopID();
        }
        // What is being typed waits here until it is finished.
        static std::string text;
        static size_t      row = ~size_t(0);
        static int         column = -1;
        const auto         lines = [&](const TextTable::Row& r) {
            ptrdiff_t n = 0;
            for (const std::string& t : r.texts) n = std::max(n, std::ranges::count(t, '\n'));
            return static_cast<int>(std::min<ptrdiff_t>(n, 5));
        };
        const bool       plain = std::ranges::all_of(rows, [&](size_t i) { return lines(table.rows[i]) == 0; });
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows.size()), plain ? -1.0f : ImGui::GetFrameHeightWithSpacing());
        if (!plain) clipper.IncludeItemsByIndex(0, static_cast<int>(rows.size()));  // they are of different heights
        while (clipper.Step()) for (int n = clipper.DisplayStart; n < clipper.DisplayEnd; ++n) {
            const size_t i = rows[static_cast<size_t>(n)];
            const int    more = lines(table.rows[i]);
            ImGui::TableNextRow();
            ImGui::PushID(static_cast<int>(i));
            for (int c = 0; c < count; ++c) {
                ImGui::TableSetColumnIndex(c);
                ImGui::PushID(c);
                ImGui::SetNextItemWidth(-FLT_MIN);
                const bool   mine  = row == i && column == c;
                std::string  own   = mine ? text : table.rows[i].texts[static_cast<size_t>(c)];
                if (more) ImGui::InputTextMultiline("##t", &own, ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * static_cast<float>(more + 1) + ImGui::GetStyle().FramePadding.y * 2.0f));
                else ImGui::InputTextWithHint("##t", c ? table.rows[i].texts[0].c_str() : "", &own);
                if (ImGui::IsItemActive()) row = i, column = c, text = own;
                if (ImGui::IsItemDeactivated() && mine) {
                    if (own != table.rows[i].texts[static_cast<size_t>(c)]) changed = table, changed.rows[i].texts[static_cast<size_t>(c)] = own, any = true;
                    row = ~size_t(0), column = -1;
                }
                ImGui::PopID();
            }
            ImGui::TableSetColumnIndex(count);
            if (ui::iconButton("##remove", ui::Icon::Trash, nullptr, ImVec2(ImGui::GetFrameHeight(), ImGui::GetFrameHeight()), false, ui::color::kTextDim)) changed = table, changed.rows.erase(changed.rows.begin() + static_cast<ptrdiff_t>(i)), any = true;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    static std::string added;
    ImGui::SetNextItemWidth(ui::px(320));
    const bool enter = ImGui::InputTextWithHint("##add", "Another text, such as Points: {}", &added, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine(0.0f, gap);
    if ((ImGui::Button("Add") || enter) && !added.empty()) {
        changed = table, any = true;
        changed.add(added);
        added.clear();
    }
    ImGui::SameLine(0.0f, ui::px(16));
    ImGui::TextDisabled("%d of %d", static_cast<int>(rows.size()), static_cast<int>(table.rows.size()));
    if (any) change(changed);
    ImGui::End();
}
