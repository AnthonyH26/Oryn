#include "editor/GraphWindow.h"

#include "editor/Forms.h"
#include "editor/Theme.h"

#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <format>
#include <utility>

using namespace graph;

namespace {

constexpr float kReach = 11.0f;  // how near a pin counts as hit
constexpr float kLetters = 13.0f;

ImU32 colourOf(Type type) {
    switch (type) {
        case Type::Flow:   return IM_COL32(236, 236, 240, 255);
        case Type::Number: return IM_COL32(104, 206, 180, 255);
        case Type::Bool:   return IM_COL32(236, 120, 116, 255);
        case Type::Text:   return IM_COL32(232, 200, 104, 255);
        case Type::Vector: return IM_COL32(188, 146, 244, 255);
        case Type::Entity: return IM_COL32(112, 172, 250, 255);
        default:           return IM_COL32(168, 172, 184, 255);
    }
}
ImU32 colourOf(const Kind* k) {
    if (!k) return IM_COL32(120, 46, 44, 255);
    if (k->sort == Kind::Sort::Event) return IM_COL32(48, 98, 66, 255);
    if (k->sort == Kind::Sort::Value) return IM_COL32(62, 66, 80, 255);
    return k->category == "Flow" ? IM_COL32(112, 76, 32, 255) : IM_COL32(44, 80, 122, 255);
}

constexpr ImU32 kRunning = IM_COL32(134, 204, 96, 255);  // what is being done in the game, and its values

std::string wordOf(const Node& n, const char* name) {
    const auto it = n.values.find(name);
    return it != n.values.end() && it->second.is_string() ? it->second.get<std::string>() : "";
}

std::string titleOf(const Node& n) {
    const Kind* k = findKind(n.kind);
    if (!k) return n.kind + "?";
    const std::string word = n.kind == "get" || n.kind == "set" || n.kind == "add_to" ? wordOf(n, "variable") : n.kind == "function" ? wordOf(n, "name") : n.kind == "call" ? wordOf(n, "function") : "";
    return word.empty() ? k->title : (n.kind == "call" ? "Call" : k->title) + " " + word;
}

// What an input has without a link, in short.
std::string shortly(const Pin& p, const json& given) {
    const json& v = given.is_null() ? p.value : given;
    if (p.type == Type::Entity) return "this object";
    if (v.is_string()) {
        const std::string s = v.get<std::string>();
        return s.substr(0, s.find('\n'));
    }
    if (v.is_number()) return std::format("{:.6g}", v.get<double>());
    if (v.is_boolean()) return v.get<bool>() ? "yes" : "no";
    if (v.is_array() && v.size() == 3 && v[0].is_number() && v[1].is_number() && v[2].is_number()) return std::format("{:.3g}, {:.3g}, {:.3g}", v[0].get<double>(), v[1].get<double>(), v[2].get<double>());
    return "";
}

glm::vec2 placeOf(const Node& n, size_t row, bool output) { return *n.at + glm::vec2(output ? kWidth : 0.0f, kTitle + kRow * (static_cast<float>(row) + 0.5f)); }

std::optional<glm::vec2> placeOf(const Graph& g, int node, const std::string& pin, bool output, Type* type = nullptr) {
    const Node* n = g.find(node);
    if (!n || !n->at) return std::nullopt;
    const auto pins = output ? outputs(g, *n) : inputs(g, *n);
    for (size_t i = 0; i < pins.size(); ++i) if (pins[i].name == pin) {
        if (type) *type = pins[i].type;
        return placeOf(*n, i, output);
    }
    return std::nullopt;
}

void bend(glm::vec2 a, glm::vec2 b, glm::vec2& c, glm::vec2& d) {
    const float x = std::clamp(std::abs(b.x - a.x) * 0.5f, 30.0f, 140.0f);
    c = a + glm::vec2(x, 0.0f), d = b - glm::vec2(x, 0.0f);
}
void curve(const ui::Canvas& c, glm::vec2 a, glm::vec2 b, ImU32 colour, float thickness) {
    glm::vec2 p, q;
    bend(a, b, p, q);
    c.draw()->AddBezierCubic(c.toScreen(a), c.toScreen(p), c.toScreen(q), c.toScreen(b), colour, std::max(c.scale(thickness), 1.0f));
}
float distanceToCurve(glm::vec2 at, glm::vec2 a, glm::vec2 b) {
    glm::vec2 p, q, last = a;
    bend(a, b, p, q);
    float nearest = 1e9f;
    for (int i = 1; i <= 16; ++i) {
        const float     t = static_cast<float>(i) / 16.0f, u = 1.0f - t;
        const glm::vec2 now = a * (u * u * u) + p * (3.0f * u * u * t) + q * (3.0f * u * t * t) + b * (t * t * t);
        nearest = std::min(nearest, ui::distanceToLine(at, last, now));
        last    = now;
    }
    return nearest;
}

bool contains(const std::string& text, const std::string& part) {
    const auto same = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };
    return std::search(text.begin(), text.end(), part.begin(), part.end(), same) != text.end();
}

glm::vec2 snapped(glm::vec2 p) { return glm::round(p / 10.0f) * 10.0f; }

}  // namespace

// ---- The file ----

void GraphWindow::open(const std::string& path) {
    shown = true;
    ImGui::SetWindowFocus("Graph");
    if (path == path_) return;
    commit();
    path_ = path;
    undo_.clear(), redo_.clear(), selected_.clear();
    graph_ = saved_ = {};
    python_         = {};
    stamp_          = {};
    drag_           = Drag::None;
    canvas_.fitted  = false;
    opened_         = true;
    look(true);
}

void GraphWindow::close() {
    commit();
    path_.clear();
    shown = false;
}

void GraphWindow::moved(const Moved& moved) {
    if (path_.empty()) return;
    path_  = moved.of(path_);
    stamp_ = {};
}

bool GraphWindow::look(bool first) {
    const files::Stamp now = files::stamp(path_);
    if (!first && now == stamp_) return false;
    stamp_ = now;
    try {
        const std::vector<uint8_t> data = files::read(path_);
        const std::string          text(data.begin(), data.end());
        if (!first && problem_.empty() && text == text_) return false;
        Graph read = graph::read(text);
        arrange(read);
        if (!first && !(read == saved_)) undo_.push_back(saved_), redo_.clear();
        text_  = text;
        graph_ = saved_ = std::move(read);
        problem_.clear();
        translate();
    } catch (const std::exception& e) {
        problem_ = e.what();
    }
    return true;
}

void GraphWindow::translate() { python_ = graph::translate(graph_, files::fileName(path_)); }

// Whatever has changed is one step to undo.
void GraphWindow::commit() {
    if (path_.empty() || !problem_.empty() || graph_ == saved_) return;
    undo_.push_back(saved_);
    if (undo_.size() > 200) undo_.erase(undo_.begin());
    redo_.clear();
    saved_ = graph_;
    text_  = graph::write(graph_);
    try {
        files::write(path_, text_);
        host_.changed(path_);
    } catch (const std::exception& e) {
        host_.notify(files::fileName(path_) + " could not be saved: " + e.what(), true);
    }
    stamp_ = files::stamp(path_);
    translate();
}

void GraphWindow::step(std::vector<Graph>& from, std::vector<Graph>& to) {
    commit();
    if (from.empty() || !problem_.empty()) return;
    Graph next = std::move(from.back());
    from.pop_back();
    std::vector<Graph> undo = undo_, redo = redo_;
    graph_ = std::move(next);
    const Graph before = saved_;
    commit();  // writes it, and believes that it is a new step
    undo_ = std::move(undo), redo_ = std::move(redo);
    to.push_back(before);
    std::erase_if(selected_, [&](int id) { return !graph_.find(id); });
}

// ---- Changes ----

void GraphWindow::removeSelected() {
    for (const int id : selected_) graph::remove(graph_, id);
    selected_.clear();
}

void GraphWindow::copySelected() {
    copied_ = {};
    for (const Node& n : graph_.nodes) if (selected_.contains(n.id)) copied_.nodes.push_back(n);
    for (const Link& l : graph_.links) if (selected_.contains(l.from) && selected_.contains(l.to)) copied_.links.push_back(l);
    for (const Variable& v : graph_.variables) copied_.variables.push_back(v);
}

void GraphWindow::paste(const Graph& what, std::optional<glm::vec2> at) {
    if (what.nodes.empty()) return;
    std::map<int, int> ids;
    glm::vec2          low(1e9f);
    for (const Node& n : what.nodes) low = glm::min(low, *n.at);
    selected_.clear();
    for (Node n : what.nodes) {
        // With the variables that it needs.
        if (const std::string name = wordOf(n, "variable"); !name.empty() && std::none_of(graph_.variables.begin(), graph_.variables.end(), [&](const Variable& v) { return v.name == name; })) {
            const auto v = std::find_if(what.variables.begin(), what.variables.end(), [&](const Variable& x) { return x.name == name; });
            if (v != what.variables.end()) graph_.variables.push_back(*v);
        }
        n.at = snapped(at ? *n.at - low + *at : *n.at + 30.0f);
        selected_.insert(ids[n.id] = graph_.freeId());
        n.id = ids[n.id];
        graph_.nodes.push_back(std::move(n));
    }
    for (const Link& l : what.links) graph_.links.push_back({ids.at(l.from), l.output, ids.at(l.to), l.input});
}

bool GraphWindow::offers(const std::string& kind, const std::string& variable) const {
    if (!held_.node) return true;
    Node n{0, kind};
    if (!variable.empty()) n.values["variable"] = variable;
    Type type = Type::Any;
    if (!placeOf(graph_, held_.node, held_.pin, held_.output, &type)) return true;
    const auto pins = held_.output ? inputs(graph_, n) : outputs(graph_, n);
    return std::any_of(pins.begin(), pins.end(), [&](const Pin& p) { return !p.fixed && (held_.output ? fits(type, p.type) : fits(p.type, type)); });
}

void GraphWindow::add(const std::string& kind, const std::string& variable) {
    Node n{graph_.freeId(), kind};
    if (!variable.empty()) n.values["variable"] = variable;
    else if ((kind == "get" || kind == "set" || kind == "add_to") && !graph_.variables.empty()) n.values["variable"] = graph_.variables.front().name;
    n.at = snapped(place_ - glm::vec2(held_.node && !held_.output ? kWidth : 0.0f, held_.node ? kTitle + kRow * 0.5f : 0.0f));
    graph_.nodes.push_back(n);
    if (Type type; held_.node && placeOf(graph_, held_.node, held_.pin, held_.output, &type)) {
        const auto pins = held_.output ? inputs(graph_, n) : outputs(graph_, n);
        const Pin* best = nullptr;
        for (const Pin& p : pins) if (!p.fixed && (held_.output ? fits(type, p.type) : fits(p.type, type)) && (!best || (best->type != type && p.type == type))) best = &p;
        if (best) connect(graph_, held_.output ? Link{held_.node, held_.pin, n.id, best->name} : Link{n.id, best->name, held_.node, held_.pin});
    }
    held_     = {};
    selected_ = {n.id};
}

void GraphWindow::keys() {
    const ImGuiIO& io = ImGui::GetIO();
    if (!focused_ || io.WantTextInput || drag_ != Drag::None || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return;
    if (io.KeyCtrl) {
        if (ImGui::IsKeyPressed(ImGuiKey_Z)) io.KeyShift ? step(redo_, undo_) : step(undo_, redo_);
        else if (ImGui::IsKeyPressed(ImGuiKey_Y)) step(redo_, undo_);
        else if (ImGui::IsKeyPressed(ImGuiKey_C, false)) copySelected();
        else if (ImGui::IsKeyPressed(ImGuiKey_X, false)) copySelected(), removeSelected();
        else if (ImGui::IsKeyPressed(ImGuiKey_V, false)) paste(copied_, canvas_.hovered() ? std::optional(canvas_.mouse()) : std::nullopt);
        else if (ImGui::IsKeyPressed(ImGuiKey_D, false)) {
            const Graph before = std::move(copied_);
            copySelected();
            const Graph now = std::exchange(copied_, before);
            paste(now, std::nullopt);
        } else if (ImGui::IsKeyPressed(ImGuiKey_A, false)) for (const Node& n : graph_.nodes) selected_.insert(n.id);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) removeSelected();
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) canvas_.fitted = false;
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) selected_.clear();
}

// ---- The window ----

float GraphWindow::glow(int node) const {
    for (const auto& n : run_.done.nodes) if (n.node == node) return std::clamp(1.0f - (run_.now - n.last) / 0.5f, 0.0f, 1.0f);
    return 0.0f;
}

void GraphWindow::draw() {
    focused_ = false;
    run_     = host_.run(shown ? path_ : "");
    if (!shown) return commit();
    const ImGuiViewport* const screen = ImGui::GetMainViewport();
    const ImVec2               size(std::min(ui::px(1240), screen->WorkSize.x * 0.94f), std::min(ui::px(680), screen->WorkSize.y * 0.8f));
    ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(screen->WorkPos.x + (screen->WorkSize.x - size.x) * 0.5f, screen->WorkPos.y + (screen->WorkSize.y - size.y) * 0.5f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(ui::px(760), ui::px(360)), ImVec2(FLT_MAX, FLT_MAX));
    if (!ImGui::Begin("Graph", &shown, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse)) return ImGui::End();
    focused_ = ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows);
    if (!path_.empty() && ImGui::GetTime() >= nextLook_ && !ImGui::IsAnyItemActive() && graph_ == saved_) {
        nextLook_ = ImGui::GetTime() + 0.5;
        look(false);
    }
    drawHead();
    if (path_.empty()) {
        ui::emptyState(ui::Icon::Script, "No graph is open", "Scripts can be drawn instead of written. Make a new one, or double-click a .graph file among the assets.");
        return ImGui::End();
    }
    if (!problem_.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kDanger);
        ImGui::TextWrapped("%s cannot be read: %s", files::fileName(path_).c_str(), problem_.c_str());
        ImGui::PopStyleColor();
        return ImGui::End();
    }
    const float gap = ui::px(8), left = ui::px(236), right = ui::px(290), height = ImGui::GetContentRegionAvail().y;
    ImGui::BeginChild("##left", ImVec2(left, height));
    drawVariables();
    ImGui::EndChild();
    ImGui::SameLine(0.0f, gap);
    const ImVec2 middle(std::max(ImGui::GetContentRegionAvail().x - right - gap, ui::px(150)), height);
    if (showPython_) {
        std::string text = python_.text;
        ImGui::InputTextMultiline("##python", &text, middle, ImGuiInputTextFlags_ReadOnly);
    } else {
        drawCanvas(middle);
    }
    ImGui::SameLine(0.0f, gap);
    ImGui::BeginChild("##right", ImVec2(0, height));
    drawSide();
    ImGui::EndChild();
    keys();
    ImGui::End();
    if (!ImGui::IsAnyItemActive() && drag_ == Drag::None) commit();
}

bool GraphWindow::newGraph() {
    bool made = false;
    if (ImGui::BeginPopup("##new")) {
        ImGui::TextUnformatted("Name of the graph");
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ui::px(200));
        const bool enter = ImGui::InputTextWithHint("##name", "my_graph", &newName_, ImGuiInputTextFlags_EnterReturnsTrue);
        const bool valid = !newName_.empty() && std::all_of(newName_.begin(), newName_.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; }) && !std::isdigit(static_cast<unsigned char>(newName_[0]));
        ImGui::SameLine();
        ImGui::BeginDisabled(!valid);
        const bool create = ImGui::Button("Create");
        ImGui::EndDisabled();
        ImGui::TextDisabled("%s", valid || newName_.empty() ? "Made in the folder scripts of the assets" : "Use letters, digits and _ only");
        if (valid && (enter || create)) {
            if (const std::string path = host_.create(newName_ + ".graph"); !path.empty()) open(path), made = true;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    return made;
}

void GraphWindow::drawHead() {
    ImGui::SetNextItemWidth(ui::px(236));
    if (ImGui::BeginCombo("##file", path_.empty() ? "Open..." : files::fileName(path_).c_str(), ImGuiComboFlags_HeightLarge)) {
        for (const std::string& path : host_.names(Names::Graphs)) if (ImGui::Selectable(files::fileName(path).c_str(), path == path_)) {
            open(path);
            break;
        }
        ImGui::EndCombo();
    }
    if (!path_.empty()) ImGui::SetItemTooltip("%s", path_.c_str());
    ImGui::SameLine();
    if (ImGui::Button("New...")) {
        newName_.clear();
        ImGui::OpenPopup("##new");
    }
    newGraph();
    if (path_.empty()) return;
    ImGui::SameLine();
    const std::string user = host_.user();
    ImGui::BeginDisabled(user.empty());
    if (ImGui::Button(user.empty() ? "Use for the selected object###use" : ("Use for " + user + "###use").c_str())) commit(), host_.use(path_);
    ImGui::EndDisabled();
    ImGui::SameLine();
    if (ImGui::Button(showPython_ ? "Show the graph###python" : "Show as Python###python")) showPython_ = !showPython_;
    ImGui::SetItemTooltip("What the graph is translated to. Copy it into a .py file to go on with it by hand");
    ImGui::SameLine();
    ImGui::BeginDisabled(undo_.empty() && graph_ == saved_);
    if (ImGui::Button("Undo")) step(undo_, redo_);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(redo_.empty());
    if (ImGui::Button("Redo")) step(redo_, undo_);
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (python_.problems.empty() && run_.game) {
        if (!run_.done.entity) ImGui::TextDisabled("Nothing of it has been done in the game yet");
        else ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(kRunning), "%s", ("Running for " + (run_.object.empty() ? "an object that is gone" : run_.object)).c_str());
        if (run_.done.all > 1) ImGui::SetItemTooltip("%d objects have run it. Select one of them to see what it does there", run_.done.all);
    } else if (python_.problems.empty()) ImGui::TextDisabled("Changes are saved at once");
    else {
        const Problem&    p    = python_.problems.front();
        const std::string more = python_.problems.size() > 1 ? std::format("  (and {} more)", python_.problems.size() - 1) : "";
        ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kDanger);
        ImGui::TextUnformatted(((p.node ? graph::titleOf(graph_, p.node) + ": " : "") + p.text + more).c_str());
        ImGui::PopStyleColor();
        if (ImGui::IsItemClicked() && graph_.find(p.node)) {
            selected_      = {p.node};
            canvas_.centre = *graph_.find(p.node)->at + glm::vec2(kWidth, 60.0f) * 0.5f;
            showPython_    = false;
        }
    }
}

// ---- Variables ----

void GraphWindow::drawVariables() {
    ImGui::TextDisabled("What it does");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##about", "Shown where it is used", &graph_.description);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::Checkbox("On every computer", &graph_.everywhere);
    ImGui::PopStyleVar();
    ImGui::SetItemTooltip("In multiplayer games, scripts of shared objects run on the server only.\nTick this for what each player has for themselves, such as effects and menus");
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Variables");
    static constexpr std::pair<Type, const char*> kTypes[] = {{Type::Number, "Number"}, {Type::Bool, "Yes or no"}, {Type::Text, "Text"}, {Type::Vector, "Vector"}, {Type::Entity, "Object"}, {Type::Any, "List"}};
    int row = 0;
    forms::editList("variables", graph_.variables, [&](Variable& v, auto&& remove) {
        const int i = row++;
        // Nodes follow when the name is finished.
        std::string& name = renaming_ == i ? renamed_ : v.name;
        forms::widthWithout(ui::px(28));
        const bool typed = ImGui::InputText("##name", &name);
        if (ImGui::IsItemActivated()) renamed_ = v.name, renaming_ = i;
        if (typed && renaming_ != i) renaming_ = i;
        if (ImGui::IsItemDeactivated() && renaming_ == i) {
            const std::string now = std::exchange(renamed_, {});
            renaming_             = -1;
            const bool taken      = std::any_of(graph_.variables.begin(), graph_.variables.end(), [&](const Variable& x) { return &x != &v && x.name == now; });
            if (!now.empty() && now != v.name && !taken) graph::rename(graph_, v.name, now);
            else if (taken) host_.notify("There is a variable " + now + " already", true);
        }
        remove();
        const float half = std::floor((ImGui::GetContentRegionAvail().x - ui::px(6)) * 0.5f);
        ImGui::SetNextItemWidth(half);
        const auto type = std::find_if(std::begin(kTypes), std::end(kTypes), [&](const auto& t) { return t.first == v.type; });
        if (ImGui::BeginCombo("##type", type->second)) {
            for (const auto& [t, title] : kTypes) if (ImGui::Selectable(title, t == v.type) && t != v.type) v.type = t, v.value = zero(t);
            ImGui::EndCombo();
        }
        if (v.type != Type::Entity && v.type != Type::Any) {
            if (v.type != Type::Vector) ImGui::SameLine(0.0f, ui::px(6));
            ImGui::SetNextItemWidth(-FLT_MIN);
            Pin p{"value", v.type, zero(v.type)};
            editValue(p, v.value, "");
        }
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        if (v.type != Type::Any) {
            ImGui::Checkbox("Inspector", &v.shown);
            ImGui::SetItemTooltip("Each object can have its own value, set in the Inspector");
            ImGui::SameLine();
        }
        ImGui::Checkbox("Shared", &v.shared);
        ImGui::SetItemTooltip("In multiplayer games, everybody gets the value that the server has");
        ImGui::PopStyleVar();
        ImGui::Dummy(ImVec2(0, ui::px(6)));
    });
    if (ImGui::Button("Add variable", ImVec2(-FLT_MIN, 0))) {
        int i = 1;
        while (std::any_of(graph_.variables.begin(), graph_.variables.end(), [&](const Variable& v) { return v.name == "value" + std::to_string(i); })) ++i;
        graph_.variables.push_back({"value" + std::to_string(i), Type::Number, 0.0});
    }
}

// ---- Values ----

// Returns whether it has changed.
bool GraphWindow::editValue(const Pin& pin, json& value, const std::string& kind) {
    const json now = value.is_null() ? pin.value : value;
    if (!pin.choices.empty()) {
        std::string chosen  = now.is_string() ? now.get<std::string>() : "";
        const bool  changed = forms::chooseName("##value", chosen, pin.choices, [](const std::string& s) { return s; }, nullptr);
        if (changed) value = chosen;
        return changed;
    }
    switch (pin.type) {
        case Type::Number: {
            double d = now.is_number() ? now.get<double>() : 0.0;
            if (!ImGui::DragScalar("##value", ImGuiDataType_Double, &d, static_cast<float>(std::max(std::abs(d) * 0.01, 0.01)), nullptr, nullptr, "%.6g")) return false;
            value = d;
            return true;
        }
        case Type::Bool: {
            bool       b = now.is_boolean() && now.get<bool>();
            const bool before = b;
            forms::checkbox("##value", &b);
            if (b != before) value = b;
            return b != before;
        }
        case Type::Vector: {
            float v[3] = {};
            if (now.is_array() && now.size() == 3) for (size_t i = 0; i < 3; ++i) if (now[i].is_number()) v[i] = now[i].get<float>();
            const bool colour = pin.name == "color";
            if (!(colour ? ImGui::ColorEdit3("##value", v, ImGuiColorEditFlags_Float) : ImGui::DragFloat3("##value", v, 0.02f, 0.0f, 0.0f, "%.3g"))) return false;
            const auto tidy = [](float f) { return std::round(static_cast<double>(f) * 1e5) / 1e5; };
            value = json::array({tidy(v[0]), tidy(v[1]), tidy(v[2])});
            return true;
        }
        case Type::Any: {
            // First what it is, then the value.
            static constexpr const char* kSorts[] = {"Nothing", "Number", "Text", "Yes or no", "Vector"};
            static constexpr Type        kAs[]    = {Type::Any, Type::Number, Type::Text, Type::Bool, Type::Vector};
            int sort = now.is_number() ? 1 : now.is_string() ? 2 : now.is_boolean() ? 3 : now.is_array() ? 4 : 0;
            bool changed = false;
            ImGui::PushID("sort");
            if (ImGui::Combo("##value", &sort, kSorts, 5)) value = sort == 0 ? json() : zero(kAs[sort]), changed = true;
            ImGui::PopID();
            if (sort == 0) return changed;
            ImGui::SetNextItemWidth(-FLT_MIN);
            return editValue({pin.name, kAs[sort], zero(kAs[sort])}, value, kind) || changed;
        }
        case Type::Code: {
            std::string text = now.is_string() ? now.get<std::string>() : "";
            const bool  several = kind == "python";
            if (!(several ? ImGui::InputTextMultiline("##value", &text, ImVec2(-FLT_MIN, ui::px(160)), ImGuiInputTextFlags_AllowTabInput) : ImGui::InputText("##value", &text))) return false;
            value = text;
            return true;
        }
        case Type::Text:
        case Type::Word: {
            std::string text = now.is_string() ? now.get<std::string>() : now.is_number() ? shortly(pin, now) : "";
            // What there is in the project.
            std::optional<Names> names;
            if (pin.name == "action") names = Names::Actions;
            else if (pin.name == "only" || (kind == "find" && pin.name == "name") || pin.name == "button" || pin.name == "element") names = Names::Entities;
            else if (pin.name == "file") names = kind == "place" ? Names::Prefabs : Names::Sounds;
            bool changed = false;
            if (names) forms::widthWithout(ImGui::GetFrameHeight());
            changed = ImGui::InputText("##value", &text);
            if (names) {
                ImGui::SameLine(0.0f, ui::px(6));
                if (ImGui::BeginCombo("##names", "", ImGuiComboFlags_NoPreview | ImGuiComboFlags_HeightLarge | ImGuiComboFlags_PopupAlignLeft)) {
                    const std::filesystem::path folder = files::toPath(path_).parent_path();
                    for (const std::string& name : host_.names(*names)) {
                        std::string as = name;
                        if (*names == Names::Prefabs || *names == Names::Sounds) {
                            const std::u8string s = files::toPath(name).lexically_relative(folder).generic_u8string();
                            as.assign(s.begin(), s.end());
                        }
                        if (ImGui::Selectable(as.c_str(), as == text)) text = as, changed = true;
                    }
                    ImGui::EndCombo();
                }
            }
            if (changed) value = text;
            return changed;
        }
        default: return false;
    }
}

void GraphWindow::drawSide() {
    if (selected_.size() != 1 || !graph_.find(*selected_.begin())) {
        if (selected_.size() > 1) {
            ImGui::Text("%d nodes", static_cast<int>(selected_.size()));
            if (ImGui::Button("Remove", ImVec2(-FLT_MIN, 0))) removeSelected();
            return;
        }
        ImGui::TextWrapped("Click a node to change it.");
        ImGui::Dummy(ImVec2(0, ui::px(6)));
        ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextDim);
        ImGui::TextWrapped("Green nodes say when something happens. White lines lead to what is done then, one after another. Coloured lines carry values.\n\n"
                           "Right-click: new node\nDrag from a dot: a line, or a new node that fits\nShift and drag: selects several\nMiddle or right button: moves the view\nDelete, Ctrl+C, V, D, Z: as usual");
        ImGui::PopStyleColor();
        return;
    }
    Node&       n = *graph_.find(*selected_.begin());
    const Kind* k = findKind(n.kind);
    ui::sectionHeader(titleOf(n).c_str(), std::format("node {}", n.id).c_str());
    if (k && !k->help.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kTextDim);
        ImGui::TextWrapped("%s", k->help.c_str());
        ImGui::PopStyleColor();
    }
    for (const Problem& p : python_.problems) if (p.node == n.id) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kDanger);
        ImGui::TextWrapped("%s", p.text.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    for (const Pin& p : inputs(graph_, n)) {
        if (p.type == Type::Flow) continue;
        ImGui::PushID(p.name.c_str());
        std::string label = p.label();
        label[0]          = static_cast<char>(std::toupper(static_cast<unsigned char>(label[0])));
        const auto link   = p.fixed ? graph_.links.end() : std::find_if(graph_.links.begin(), graph_.links.end(), [&](const Link& l) { return l.to == n.id && l.input == p.name; });
        if (p.type == Type::Code) ImGui::TextDisabled("%s", label.c_str()), ImGui::SetNextItemWidth(-FLT_MIN);
        else ui::propertyLabel(label.c_str());
        if (link != graph_.links.end()) {
            const Node* from = graph_.find(link->from);
            forms::widthWithout(ui::px(28));
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", from ? titleOf(*from).c_str() : "?");
            ImGui::SameLine(ImGui::GetContentRegionMax().x - ui::px(28));
            if (forms::trash("##unlink")) graph_.links.erase(link);
            ImGui::SetItemTooltip("Removes the line");
        } else if (p.type == Type::Entity) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("This object");
            ImGui::SetItemTooltip("The one that uses the graph. For another one, link a node such as Find,\nor a variable that is an object");
        } else {
            json       value = n.values.contains(p.name) ? n.values[p.name] : json();
            const bool given = !value.is_null();
            if (editValue(p, value, n.kind)) {
                if (value.is_null()) n.values.erase(p.name);
                else n.values[p.name] = value;
            } else if (given && p.type != Type::Word && ImGui::BeginPopupContextItem("##default")) {
                if (ImGui::MenuItem("Back to the default")) n.values.erase(p.name);
                ImGui::EndPopup();
            }
        }
        ImGui::PopID();
    }
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##note", "Note for people", &n.note);
    if (ImGui::Button("Remove", ImVec2(-FLT_MIN, 0))) removeSelected();
}

// ---- The plane ----

void GraphWindow::drawNode(Node& n) {
    const ui::Canvas& c    = canvas_;
    ImDrawList* const dl   = c.draw();
    const Kind*       k    = findKind(n.kind);
    const glm::vec2   p    = *n.at, size = sizeOf(graph_, n);
    const auto        ins = inputs(graph_, n), outs = outputs(graph_, n);
    const bool        bad   = std::any_of(python_.problems.begin(), python_.problems.end(), [&](const Problem& x) { return x.node == n.id; });
    const bool        chosen = selected_.contains(n.id);
    const float       round  = c.scale(6);
    dl->AddRectFilled(c.toScreen(p), c.toScreen(p + size), ui::color::kPanel, round);
    dl->AddRectFilled(c.toScreen(p), c.toScreen(p + glm::vec2(size.x, kTitle)), colourOf(k), round, ImDrawFlags_RoundCornersTop);
    dl->AddRect(c.toScreen(p), c.toScreen(p + size), chosen ? ui::color::kAccent : bad ? ui::color::kDanger : ui::color::kBorder, round, 0, std::max(c.scale(chosen || bad ? 2.0f : 1.0f), 1.0f));
    const auto  ran   = std::find_if(run_.done.nodes.begin(), run_.done.nodes.end(), [&](const auto& x) { return x.node == n.id; });
    float       title = size.x - 20.0f;
    if (ran != run_.done.nodes.end()) {
        const std::string times = ran->times > 9999 ? "9999+" : std::to_string(ran->times);
        const float       width = c.textWidth(times, 12.0f);
        c.text(p + glm::vec2(size.x - 10.0f - width, 7.0f), times, ui::color::kText, 12.0f);
        title -= width + 6.0f;
        if (const float light = glow(n.id); light > 0.0f) dl->AddRect(c.toScreen(p - 2.0f), c.toScreen(p + size + 2.0f), (kRunning & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, static_cast<int>(light * 255.0f)), round, 0, std::max(c.scale(3.0f), 1.5f));
    }
    c.text(p + glm::vec2(10.0f, 6.0f), titleOf(n), ui::color::kText, 14.0f, title);
    if (!n.note.empty()) c.text(p + glm::vec2(2.0f, -18.0f), n.note, ui::color::kTextDim, 12.0f, size.x);

    const auto dot = [&](glm::vec2 at, const Pin& pin, bool linked) {
        const ImU32 colour = colourOf(pin.type);
        if (pin.type == Type::Flow) {
            const glm::vec2 a = at + glm::vec2(-4.0f, -5.0f), b = at + glm::vec2(5.0f, 0.0f), d = at + glm::vec2(-4.0f, 5.0f);
            dl->AddTriangleFilled(c.toScreen(a), c.toScreen(b), c.toScreen(d), linked ? colour : ui::color::kTextDim);
        } else {
            dl->AddCircleFilled(c.toScreen(at), c.scale(4.5f), linked ? colour : ui::color::kPanel);
            dl->AddCircle(c.toScreen(at), c.scale(4.5f), colour, 0, std::max(c.scale(1.5f), 1.0f));
        }
    };
    for (size_t i = 0; i < outs.size(); ++i) {
        const glm::vec2 at = placeOf(n, i, true);
        dot(at, outs[i], std::any_of(graph_.links.begin(), graph_.links.end(), [&](const Link& l) { return l.from == n.id && l.output == outs[i].name; }));
        if (outs[i].type == Type::Flow && outs[i].name == "then") continue;
        const std::string label = outs[i].label();
        c.text(at + glm::vec2(-12.0f - c.textWidth(label, kLetters), -8.0f), label, ui::color::kText, kLetters);
    }
    // What they are worth in the game, beside the node.
    for (const auto& v : run_.done.values) {
        if (v.node != n.id || v.output < 0 || v.output >= static_cast<int>(outs.size())) continue;
        const std::string text  = v.text.substr(0, v.text.find('\n'));
        const glm::vec2   at    = placeOf(n, static_cast<size_t>(v.output), true) + glm::vec2(9.0f, -19.0f);
        const float       width = std::min(c.textWidth(text, 12.0f), 150.0f);
        dl->AddRectFilled(c.toScreen(at - glm::vec2(3.0f, 1.0f)), c.toScreen(at + glm::vec2(width + 4.0f, 15.0f)), ui::color::kPanel, c.scale(3));
        c.text(at, text, kRunning, 12.0f, width + 0.5f);
    }
    for (size_t i = 0; i < ins.size(); ++i) {
        if (ins[i].type == Type::Flow) {
            dot(placeOf(n, i, false), ins[i], std::any_of(graph_.links.begin(), graph_.links.end(), [&](const Link& l) { return l.to == n.id && l.input == ins[i].name; }));
            continue;
        }
        const glm::vec2 at     = placeOf(n, i, false);
        const bool      linked = std::any_of(graph_.links.begin(), graph_.links.end(), [&](const Link& l) { return l.to == n.id && l.input == ins[i].name; });
        if (!ins[i].fixed) dot(at, ins[i], linked);
        const float       beside = i < outs.size() && !(outs[i].type == Type::Flow && outs[i].name == "then") ? c.textWidth(outs[i].label(), kLetters) + 12.0f : 0.0f;
        const float       room   = size.x - 26.0f - beside;
        const std::string label  = ins[i].label();
        c.text(at + glm::vec2(12.0f, -8.0f), label, ui::color::kText, kLetters, room);
        const float used = c.textWidth(label, kLetters) + 8.0f;
        if (linked || room - used < 14.0f) continue;
        const auto        given = n.values.find(ins[i].name);
        const std::string value = shortly(ins[i], given == n.values.end() ? json() : given->second);
        const float       width = std::min(c.textWidth(value, kLetters), room - used);
        c.text(at + glm::vec2(12.0f + room - width, -8.0f), value, ui::color::kTextDim, kLetters, width + 0.5f);
    }
}

void GraphWindow::drawCanvas(ImVec2 size) {
    ui::Canvas& c = canvas_;
    c.begin("##graph", size);
    if (!c.fitted) {
        glm::vec2 low(1e9f), high(-1e9f);
        for (const Node& n : graph_.nodes) low = glm::min(low, *n.at), high = glm::max(high, *n.at + sizeOf(graph_, n));
        if (graph_.nodes.empty()) low = glm::vec2(-300.0f, -200.0f), high = -low;
        c.fit(low, high);
        // At first large enough to be read, from the left.
        if (std::exchange(opened_, false) && c.zoom < 0.7f) {
            c.zoom   = 0.7f;
            c.centre = {low.x - 30.0f + size.x * 0.5f / c.scale(1.0f), std::min((low.y + high.y) * 0.5f, low.y - 30.0f + size.y * 0.5f / c.scale(1.0f))};
        }
    }

    // What is below the mouse: a pin, a node or a line.
    const glm::vec2 mouse = c.mouse();
    End             pin;
    Type            pinType = Type::Any;
    std::string     pinText;
    int             node = 0, line = -1;
    if (c.hovered() || drag_ == Drag::Link) for (auto it = graph_.nodes.rbegin(); it != graph_.nodes.rend() && !node; ++it) {
        const Node& n = *it;
        for (const bool output : {true, false}) {
            const auto pins = output ? outputs(graph_, n) : inputs(graph_, n);
            for (size_t i = 0; i < pins.size() && !pin.node; ++i) {
                if (pins[i].fixed || glm::length(mouse - placeOf(n, i, output)) > kReach) continue;
                pin     = {n.id, pins[i].name, output};
                pinType = pins[i].type;
                pinText = pins[i].label() + (pinType == Type::Flow ? "" : std::string(" (") + (pinType == Type::Any ? "anything" : pinType == Type::Entity ? "object" : typeName(pinType)) + ")");
            }
        }
        const glm::vec2 inside = mouse - *n.at, extent = sizeOf(graph_, n);
        if (pin.node || (inside.x >= 0.0f && inside.y >= 0.0f && inside.x <= extent.x && inside.y <= extent.y)) node = n.id;
    }

    for (size_t i = 0; i < graph_.links.size(); ++i) {
        const Link& l    = graph_.links[i];
        Type        type = Type::Any;
        const auto  a = placeOf(graph_, l.from, l.output, true, &type), b = placeOf(graph_, l.to, l.input, false);
        if (!a || !b) continue;
        const bool over = c.hovered() && !node && line < 0 && drag_ == Drag::None && distanceToCurve(mouse, *a, *b) < 6.0f;
        if (over) line = static_cast<int>(i);
        const bool chosen = selected_.contains(l.from) || selected_.contains(l.to);
        const ImU32 colour = colourOf(type);
        const float light  = type == Type::Flow ? std::min(glow(l.from), glow(l.to)) : 0.0f;
        curve(c, *a, *b, over || chosen ? colour : (colour & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 150), over ? 3.5f : type == Type::Flow ? 2.5f : 1.8f);
        if (light > 0.0f) curve(c, *a, *b, (kRunning & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, static_cast<int>(light * 255.0f)), 4.0f);
    }
    for (Node& n : graph_.nodes) drawNode(n);

    if (c.pressed()) {
        grab_ = mouse;
        const bool more = ImGui::GetIO().KeyShift || ImGui::GetIO().KeyCtrl;
        if (pin.node) {
            drag_ = Drag::Link;
            held_ = pin;
            // An input that has a line lets go of it.
            const auto old = pin.output ? graph_.links.end() : std::find_if(graph_.links.begin(), graph_.links.end(), [&](const Link& l) { return l.to == pin.node && l.input == pin.pin; });
            if (old != graph_.links.end() && pinType != Type::Flow) {
                held_ = {old->from, old->output, true};
                graph_.links.erase(old);
            }
        } else if (node) {
            if (more && selected_.contains(node)) selected_.erase(node);
            else if (more) selected_.insert(node);
            else if (!selected_.contains(node)) selected_ = {node};
            drag_ = Drag::Nodes;
            from_.clear();
            for (const Node& n : graph_.nodes) if (selected_.contains(n.id)) from_[n.id] = *n.at;
        } else {
            drag_ = more ? Drag::Box : Drag::Plane;
            if (!more) selected_.clear();
        }
    }
    if (drag_ == Drag::Plane && c.active()) c.move();
    if (drag_ == Drag::Nodes && c.active() && ImGui::IsMouseDragging(ImGuiMouseButton_Left, ui::px(3))) for (const auto& [id, from] : from_) if (Node* n = graph_.find(id)) n->at = snapped(from + mouse - grab_);
    if (drag_ == Drag::Nodes && !c.active() && node && !ImGui::GetIO().KeyShift && !ImGui::GetIO().KeyCtrl && glm::length(mouse - grab_) < 3.0f) selected_ = {node};
    if (drag_ == Drag::Box) {
        const glm::vec2 low = glm::min(grab_, mouse), high = glm::max(grab_, mouse);
        if (c.active()) {
            c.draw()->AddRectFilled(c.toScreen(low), c.toScreen(high), (ui::color::kAccent & ~IM_COL32_A_MASK) | IM_COL32(0, 0, 0, 30));
            c.draw()->AddRect(c.toScreen(low), c.toScreen(high), ui::color::kAccent);
        } else for (const Node& n : graph_.nodes) {
            const glm::vec2 end = *n.at + sizeOf(graph_, n);
            if (n.at->x < high.x && n.at->y < high.y && end.x > low.x && end.y > low.y) selected_.insert(n.id);
        }
    }
    bool menu = false;
    if (drag_ == Drag::Link) {
        Type       type = Type::Any;
        const auto at   = placeOf(graph_, held_.node, held_.pin, held_.output, &type);
        const bool to   = pin.node && pin.output != held_.output && pin.node != held_.node;
        const Link l    = held_.output ? Link{held_.node, held_.pin, pin.node, pin.pin} : Link{pin.node, pin.pin, held_.node, held_.pin};
        if (!at) drag_ = Drag::None;
        else if (c.active()) {
            const bool fit = !to || (held_.output ? fits(type, pinType) : fits(pinType, type));
            held_.output ? curve(c, *at, mouse, fit ? colourOf(type) : ui::color::kDanger, 2.5f) : curve(c, mouse, *at, fit ? colourOf(type) : ui::color::kDanger, 2.5f);
            if (!fit) ImGui::SetTooltip("A %s does not fit here", typeName(held_.output ? type : pinType));
        } else if (to) {
            if (const std::string problem = connect(graph_, l); !problem.empty()) host_.notify("This does not work: " + problem, true);
            held_ = {};
        } else if (glm::length(mouse - grab_) > kReach && !node && c.hovered()) {
            menu = true;  // a new node that fits
        } else held_ = {};
    }
    if (!c.active()) drag_ = Drag::None;
    if (drag_ == Drag::None && pin.node && !ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId)) ImGui::SetTooltip("%s", pinText.c_str());

    if (c.menu()) {
        menuNode_ = node, menuLink_ = line;
        held_     = {};
        if (node && !selected_.contains(node)) selected_ = {node};
        if (node || line >= 0) ImGui::OpenPopup("##graphMenu");
        else menu = true;
    }
    if (menu) {
        place_ = mouse;
        search_.clear();
        ImGui::OpenPopup("##add");
    }
    if (ImGui::BeginPopup("##graphMenu")) {
        if (menuNode_) {
            if (ImGui::MenuItem("Duplicate", "Ctrl+D")) {
                const Graph before = copied_;
                copySelected();
                const Graph now = std::exchange(copied_, before);
                paste(now, std::nullopt);
            }
            if (ImGui::MenuItem("Copy", "Ctrl+C")) copySelected();
            if (ImGui::MenuItem("Remove its lines")) std::erase_if(graph_.links, [&](const Link& l) { return selected_.contains(l.from) || selected_.contains(l.to); });
            if (ImGui::MenuItem("Remove", "Del")) removeSelected();
        } else if (menuLink_ >= 0 && menuLink_ < static_cast<int>(graph_.links.size())) {
            if (ImGui::MenuItem("Remove the line")) graph_.links.erase(graph_.links.begin() + menuLink_);
        }
        ImGui::EndPopup();
    }
    drawAddMenu();
    ImGui::SetCursorPos(ImVec2(size.x - ui::px(36), ui::px(8)));
    if (ui::iconButton("##fit", ui::Icon::Focus, nullptr, ImVec2(ui::px(28), 0))) c.fitted = false;
    ImGui::SetItemTooltip("Shows all nodes");
    c.end();
}

void GraphWindow::drawAddMenu() {
    ImGui::SetNextWindowSizeConstraints(ImVec2(ui::px(240), 0), ImVec2(ui::px(420), ui::px(440)));
    if (!ImGui::BeginPopup("##add")) return;
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(ui::px(224));
    const bool enter = ImGui::InputTextWithHint("##search", held_.node ? "New node that fits" : "New node", &search_, ImGuiInputTextFlags_EnterReturnsTrue);
    struct Entry {
        std::string title, kind, variable, help;
    };
    // Variables by their names first.
    std::vector<Entry> entries;
    for (const Variable& v : graph_.variables) for (const char* kind : {"get", "set"}) if (offers(kind, v.name)) entries.push_back({findKind(kind)->title + " " + v.name, kind, v.name, v.hint});
    const Entry* chosen = nullptr;
    const auto   item   = [&](const Entry& e) {
        if (ImGui::MenuItem((e.title + "##" + e.kind + e.variable).c_str())) chosen = &e;
        if (!e.help.empty()) ImGui::SetItemTooltip("%s", e.help.c_str());
    };
    if (search_.empty()) {
        std::string category;
        for (const Entry& e : entries) item(e);
        if (!entries.empty()) ImGui::Separator();
        const size_t variables = entries.size();
        const auto&  all       = kinds();
        std::vector<Entry> offered;
        for (const Kind& k : all) if (offers(k.id, "")) offered.push_back({k.title, k.id, "", k.help});
        for (size_t i = 0; i < offered.size();) {
            category   = findKind(offered[i].kind)->category;
            size_t end = i;
            while (end < offered.size() && findKind(offered[end].kind)->category == category) ++end;
            if (ImGui::BeginMenu(category.c_str())) {
                for (; i < end; ++i) {
                    item(offered[i]);
                    if (chosen == &offered[i]) {  // outlives this list
                        entries.push_back(offered[i]);
                        chosen = nullptr;
                    }
                }
                ImGui::EndMenu();
            }
            i = end;
        }
        if (entries.size() > variables) chosen = &entries.back();
    } else {
        for (const bool title : {true, false}) for (const Kind& k : kinds()) {
            if (!offers(k.id, "") || contains(k.title, search_) != title || (!title && !contains(k.help, search_) && !contains(k.category, search_))) continue;
            entries.push_back({k.title, k.id, "", k.help});
        }
        std::erase_if(entries, [&](const Entry& e) { return !e.variable.empty() && !contains(e.title, search_); });
        for (const Entry& e : entries) item(e);
        if (entries.empty()) ImGui::TextDisabled("Nothing like this");
        else if (enter) chosen = &entries.front();
    }
    if (chosen) {
        add(chosen->kind, chosen->variable);
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}
