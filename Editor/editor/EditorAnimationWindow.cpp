// The window for state machines: a picture of the states, a plane for blending, a timeline with events, and the values of what is selected.
#include "editor/Editor.h"

#include "animation/Animation.h"
#include "editor/Forms.h"
#include "editor/Theme.h"

#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cmath>
#include <format>

using namespace forms;

namespace {

constexpr glm::vec2 kNode(156.0f, 46.0f);
constexpr ImU32     kRunning = IM_COL32(120, 200, 120, 255);

bool within(glm::vec2 p, glm::vec2 low, glm::vec2 size) { return p.x >= low.x && p.y >= low.y && p.x <= low.x + size.x && p.y <= low.y + size.y; }

// Where the states are: as somebody has put them, or in columns by how far they are from the first.
std::vector<glm::vec2> placesOf(const AnimationLayer& layer, const Rig& rig) {
    const size_t     count = layer.states.size();
    std::vector<int> column(count, -1);
    if (count) column[0] = 0;
    for (size_t round = 0; round < count; ++round) for (const AnimationTransition& t : layer.transitions) {
        for (size_t to = 0; to < count; ++to) {
            if (column[to] >= 0 || animation::stateName(layer.states[to], rig) != t.to) continue;
            if (t.from.empty()) column[to] = 1;
            else for (size_t from = 0; from < count; ++from) if (column[from] == static_cast<int>(round) && animation::stateName(layer.states[from], rig) == t.from) column[to] = column[from] + 1;
        }
    }
    int last = 0;
    for (const int c : column) last = std::max(last, c);
    std::vector<int> rows(static_cast<size_t>(last) + 2, 0);
    for (int& c : column) ++rows[static_cast<size_t>(c < 0 ? c = last + 1 : c)];
    std::vector<glm::vec2> places;
    std::vector<int>       next(rows.size(), 0);
    for (size_t i = 0; i < count; ++i) {
        const auto c = static_cast<size_t>(column[i]);
        const int  r = next[c]++;
        places.push_back(layer.states[i].place ? *layer.states[i].place : glm::vec2(static_cast<float>(c) * 250.0f, (static_cast<float>(r) - static_cast<float>(rows[c] - 1) * 0.5f) * 120.0f));
    }
    return places;
}

// Where the way from the middle of a node leaves it.
glm::vec2 border(glm::vec2 middle, glm::vec2 towards) {
    const glm::vec2 d = towards - middle, half = kNode * 0.5f;
    const float     k = std::max(std::abs(d.x) / half.x, std::abs(d.y) / half.y);
    return k > 1.0f ? middle + d / k : middle;
}

std::string describe(const AnimationTransition& t) {
    std::string out = (t.from.empty() ? "Any state" : t.from) + " to " + t.to;
    if (t.exit >= 0.0f) out += std::format("\nafter {:.0f} %", t.exit * 100.0f);
    for (const AnimationCondition& c : t.when) {
        out += "\nwhen " + c.parameter + " is ";
        if (c.test == AnimationCondition::Test::Is) out += c.value != 0.0f ? "yes" : "no";
        else out += std::format("{} {:g}", c.test == AnimationCondition::Test::Above ? "above" : "below", c.value);
    }
    if (t.exit < 0.0f && t.when.empty()) out += "\nat once";
    return out;
}

void rename(AnimationLayer& layer, const std::string& old, const std::string& name) {
    for (AnimationTransition& t : layer.transitions) {  // they refer to it by name
        if (t.from == old) t.from = name;
        if (t.to == old) t.to = name;
    }
}

// From now on, states are referred to by name.
void nameAll(AnimationLayer& layer, const Rig& rig) {
    for (AnimationState& s : layer.states) if (s.name.empty()) s.name = animation::stateName(s, rig), s.name = s.name.empty() ? freeName("State", layer.states) : s.name;
}

// A clip by its name, with a search if there are many.
bool clipMenu(const Rig& rig, std::string& search, std::string& chosen) {
    if (rig.clips.size() > 12) {
        ImGui::SetNextItemWidth(ui::px(200));
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::InputTextWithHint("##search", "Search", &search);
    }
    bool any = false;
    ImGui::BeginChild("##clips", ImVec2(ui::px(210), std::min(static_cast<float>(rig.clips.size()) * ImGui::GetTextLineHeightWithSpacing() + ui::px(8), ui::px(300))));
    for (const AnimationClip& c : rig.clips) {
        const auto same = [](char x, char y) { return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y)); };
        if (std::search(c.name.begin(), c.name.end(), search.begin(), search.end(), same) == c.name.end() && !search.empty()) continue;
        if (!ImGui::Selectable(c.name.c_str())) continue;
        chosen = c.name;
        any    = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndChild();
    return any;
}

}  // namespace

void Editor::showState(size_t state) {
    const entt::entity e = scene_.selected;
    const Animator&    a = *scene_.find<Animator>(e);
    const Rig&         r = *animation::rigOf(scene_.find<MeshRenderer>(e), &a);
    animationView_.state      = static_cast<int>(state);
    animationView_.transition = -1;
    lookAtAnimation(animation::stateName(a.layers[animationLayer_].states[state], r));
}

void Editor::showTransition(size_t transition) {
    animationView_.transition = static_cast<int>(transition);
    animationView_.state      = -1;
    if (playing()) return;
    previewed_         = scene_.id(scene_.selected);
    previewTransition_ = static_cast<int>(transition);
    previewLayer_      = animationLayer_;
    previewPhase_      = 0.0f;
    previewRuns_       = true;
}

// Of the selected entity. Goes on where it was if it is shown already.
void Editor::lookAtAnimation(const std::string& name) {
    if (playing()) return;
    const EntityId id = scene_.id(scene_.selected);
    if (previewed_ == id && previewName_ == name && previewTransition_ < 0) return;
    if (previewed_ != id) previewRuns_ = true;
    previewed_         = id;
    previewName_       = name;
    previewTransition_ = -1;
    previewPhase_      = 0.0f;
}

void Editor::drawStateGraph(entt::entity e, const Rig& rig, ImVec2 size) {
    Animator&              a      = *scene_.find<Animator>(e);
    AnimationLayer&        layer  = a.layers[animationLayer_];
    AnimationView&         v      = animationView_;
    ui::Canvas&            c      = v.states;
    std::vector<glm::vec2> places = placesOf(layer, rig);
    const auto             name   = [&](size_t i) { return animation::stateName(layer.states[i], rig); };
    const auto             find   = [&](const std::string& n) { for (size_t i = 0; i < layer.states.size(); ++i) if (name(i) == n) return static_cast<int>(i); return -1; };
    const auto             keep   = [&] { for (size_t i = 0; i < places.size(); ++i) layer.states[i].place = places[i]; };

    c.begin("##states", size);
    const bool anywhere = std::any_of(layer.transitions.begin(), layer.transitions.end(), [](const AnimationTransition& t) { return t.from.empty(); });
    glm::vec2  low(FLT_MAX), high(-FLT_MAX);
    for (const glm::vec2& p : places) low = glm::min(low, p), high = glm::max(high, p + kNode);
    const glm::vec2 any(low.x - 230.0f, low.y - 70.0f);
    if (anywhere) low = any;
    c.fit(low - glm::vec2(20.0f, 0.0f), high);

    // What is below the mouse.
    const glm::vec2 mouse = c.mouse();
    int             node = -1, line = -1;
    bool            handle = false;  // where a new transition begins
    if (c.hovered()) for (size_t i = places.size(); i-- > 0 && node < 0;) {
        if (glm::length(mouse - places[i] - glm::vec2(kNode.x, kNode.y * 0.5f)) < 9.0f) node = static_cast<int>(i), handle = !playing();
        else if (within(mouse, places[i], kNode)) node = static_cast<int>(i);
    }

    // What plays in the game.
    int   running = -1;
    float phase   = 0.0f;
    if (playing()) {
        const auto played = animation::played(scene_, e);
        if (animationLayer_ < played.size()) running = played[animationLayer_].state, phase = played[animationLayer_].phase - std::floor(played[animationLayer_].phase);
    } else if (previewed_ == scene_.id(e) && previewTransition_ < 0) {
        running = find(previewName_), phase = previewPhase_;
    }

    // Transitions. Several between the same states lie beside each other.
    struct Line { glm::vec2 from, to; };
    std::vector<Line> lines;
    for (size_t t = 0; t < layer.transitions.size(); ++t) {
        const AnimationTransition& x    = layer.transitions[t];
        const int                  from = x.from.empty() ? -1 : find(x.from), to = find(x.to);
        lines.push_back({});
        if (to < 0 || (from < 0 && !x.from.empty()) || from == to) continue;
        const glm::vec2 p = (from < 0 ? any : places[static_cast<size_t>(from)]) + kNode * 0.5f, q = places[static_cast<size_t>(to)] + kNode * 0.5f;
        const glm::vec2 d = q - p;
        if (glm::length(d) < 1.0f) continue;
        float beside = std::any_of(layer.transitions.begin(), layer.transitions.end(), [&](const AnimationTransition& y) { return y.from == x.to && y.to == x.from; }) ? 9.0f : 0.0f;
        for (size_t k = 0; k < t; ++k) if (layer.transitions[k].from == x.from && layer.transitions[k].to == x.to) beside += 16.0f;
        const glm::vec2 side = glm::vec2(-d.y, d.x) / glm::length(d) * beside;
        lines.back() = {border(p, q) + side, border(q, p) + side};
        if (c.hovered() && node < 0 && ui::distanceToLine(mouse, lines.back().from, lines.back().to) < 7.0f) line = static_cast<int>(t);
    }
    for (size_t t = 0; t < lines.size(); ++t) {
        const bool chosen = v.transition == static_cast<int>(t);
        c.arrow(lines[t].from, lines[t].to, chosen ? ui::color::kAccent : line == static_cast<int>(t) ? ui::color::kText : ui::color::kTextDim, chosen ? 2.5f : 1.5f);
    }

    ImDrawList* const dl = c.draw();
    if (anywhere) {
        dl->AddRectFilled(c.toScreen(any), c.toScreen(any + kNode), ui::color::kFrame, c.scale(23));
        c.text(any + glm::vec2(44.0f, 15.0f), "Any state", ui::color::kTextDim);
    }
    for (size_t i = 0; i < places.size(); ++i) {
        const AnimationState& s      = layer.states[i];
        const glm::vec2       p      = places[i];
        const bool            chosen = v.state == static_cast<int>(i), over = node == static_cast<int>(i);
        const float           round  = c.scale(6);
        if (i == 0) {
            c.arrow(p + glm::vec2(-36.0f, kNode.y * 0.5f), p + glm::vec2(0.0f, kNode.y * 0.5f), kRunning, 2.0f);
            dl->AddCircleFilled(c.toScreen(p + glm::vec2(-36.0f, kNode.y * 0.5f)), c.scale(5), kRunning);
        }
        dl->AddRectFilled(c.toScreen(p), c.toScreen(p + kNode), over ? ui::color::kFrameHover : ui::color::kFrame, round);
        if (running == static_cast<int>(i)) dl->AddRectFilled(c.toScreen(p + glm::vec2(4.0f, kNode.y - 5.0f)), c.toScreen(p + glm::vec2(4.0f + (kNode.x - 8.0f) * phase, kNode.y - 2.0f)), kRunning, c.scale(1.5f));
        dl->AddRect(c.toScreen(p), c.toScreen(p + kNode), chosen ? ui::color::kAccent : playing() && running == static_cast<int>(i) ? kRunning : ui::color::kBorder, round, 0, std::max(c.scale(chosen ? 2.0f : 1.0f), 1.0f));
        const std::string title = name(i), below = !s.points.empty() ? std::format("{} clips by {}{}", s.points.size(), s.blendX.empty() ? "-" : s.blendX, s.blendY.empty() ? "" : ", " + s.blendY)
                                                 : !s.clip.empty()   ? s.clip == title ? "" : s.clip
                                                 : animationLayer_ == 0 ? "" : "lets the layers below through";
        c.text(p + glm::vec2(10.0f, below.empty() ? 14.0f : 6.0f), title.empty() ? "-" : title, ui::color::kText, 14.0f, kNode.x - 20.0f);
        c.text(p + glm::vec2(10.0f, 25.0f), below, ui::color::kTextDim, 11.0f, kNode.x - 20.0f);
        if (!playing() && (over || chosen)) dl->AddCircleFilled(c.toScreen(p + glm::vec2(kNode.x, kNode.y * 0.5f)), c.scale(5), over && handle ? ui::color::kAccent : ui::color::kTextDim);
    }

    if (c.pressed()) {
        v.drag = node < 0 ? AnimationView::Drag::Plane : handle ? AnimationView::Drag::Connect : AnimationView::Drag::Node;
        if (node >= 0) {
            v.grab = mouse - places[static_cast<size_t>(node)];
            v.held = node;
            if (!handle) showState(static_cast<size_t>(node));
        } else if (line >= 0) showTransition(static_cast<size_t>(line));
        else v.state = v.transition = -1;
    }
    if (c.active() && v.drag == AnimationView::Drag::Plane) c.move();
    if (!playing() && v.held >= 0 && v.held < static_cast<int>(places.size())) {
        const auto held = static_cast<size_t>(v.held);
        if (c.active() && v.drag == AnimationView::Drag::Node && ImGui::IsMouseDragging(ImGuiMouseButton_Left, ui::px(3))) {
            places[held] = glm::round((mouse - v.grab) / 10.0f) * 10.0f;
            keep();
        }
        if (v.drag == AnimationView::Drag::Connect) {
            if (c.active()) c.arrow(places[held] + glm::vec2(kNode.x, kNode.y * 0.5f), mouse, ui::color::kAccent, 2.0f);
            else if (node >= 0 && node != v.held) {
                nameAll(layer, rig);
                layer.transitions.push_back({name(held), name(static_cast<size_t>(node))});
                showTransition(layer.transitions.size() - 1);
            }
        }
    }
    if (!c.active()) v.drag = AnimationView::Drag::None, v.held = -1;
    if (line >= 0 && v.drag == AnimationView::Drag::None) ImGui::SetTooltip("%s", describe(layer.transitions[static_cast<size_t>(line)]).c_str());
    if (handle && v.drag == AnimationView::Drag::None) ImGui::SetTooltip("Drag to another state: a transition to it");

    if (c.menu() && !playing()) {
        v.place = mouse;
        v.menuState = node, v.menuTransition = line;
        v.search.clear();
        ImGui::OpenPopup("##graphMenu");
    }
    if (ImGui::BeginPopup("##graphMenu")) {
        if (v.menuState >= 0 && v.menuState < static_cast<int>(layer.states.size())) {
            const auto i = static_cast<size_t>(v.menuState);
            if (ImGui::BeginMenu("Transition to", layer.states.size() > 1)) {
                for (size_t to = 0; to < layer.states.size(); ++to) if (to != i && ImGui::MenuItem(name(to).c_str())) {
                    nameAll(layer, rig);
                    layer.transitions.push_back({name(i), name(to)});
                    showTransition(layer.transitions.size() - 1);
                }
                ImGui::EndMenu();
            }
            if (ImGui::MenuItem("Transition from any state", nullptr, false, layer.states.size() > 1)) {
                nameAll(layer, rig);
                layer.transitions.push_back({"", name(i)});
                showTransition(layer.transitions.size() - 1);
            }
            if (ImGui::MenuItem("Start with this one", nullptr, false, i > 0)) {
                keep();
                nameAll(layer, rig);
                std::rotate(layer.states.begin(), layer.states.begin() + v.menuState, layer.states.begin() + v.menuState + 1);
                v.state = 0;
            }
            ImGui::Separator();
            if (ImGui::MenuItem("Remove", nullptr, false, layer.states.size() > 1)) removeAnimationState(layer, rig, i);
        } else if (v.menuTransition >= 0 && v.menuTransition < static_cast<int>(layer.transitions.size())) {
            if (ImGui::MenuItem("Remove the transition")) {
                layer.transitions.erase(layer.transitions.begin() + v.menuTransition), v.transition = -1;
                if (previewTransition_ >= 0) previewed_ = 0, previewTransition_ = -1, animation::endPreview(scene_, e);
            }
        } else {
            ImGui::TextDisabled("New state here");
            std::string clip;
            if (const bool empty = ImGui::Selectable("Without a clip"); empty || clipMenu(rig, v.search, clip)) {
                keep();
                nameAll(layer, rig);
                AnimationState s;
                s.clip  = clip;
                s.name  = clip.empty() || find(clip) >= 0 ? freeName(clip.empty() ? "State" : clip, layer.states) : clip;
                s.place = glm::round((v.place - kNode * 0.5f) / 10.0f) * 10.0f;
                layer.states.push_back(std::move(s));
                showState(layer.states.size() - 1);
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    ImGui::SetCursorPos(ImVec2(ui::px(8), size.y - ImGui::GetTextLineHeight() - ui::px(8)));
    if (!playing()) ImGui::TextDisabled("Right-click: new state. Drag the dot of a state to another one: transition");
    ImGui::SetCursorPos(ImVec2(size.x - ui::px(36), ui::px(8)));
    if (ui::iconButton("##fit", ui::Icon::Focus, nullptr, ImVec2(ui::px(28), 0))) c.fitted = false;
    ImGui::SetItemTooltip("Shows all states");
    c.end();
}

void Editor::removeAnimationState(AnimationLayer& layer, const Rig& rig, size_t state) {
    const std::string name = animation::stateName(layer.states[state], rig);
    std::erase_if(layer.transitions, [&](const AnimationTransition& t) { return t.from == name || t.to == name; });
    layer.states.erase(layer.states.begin() + static_cast<std::ptrdiff_t>(state));
    animationView_.state = animationView_.transition = -1;
    previewed_ = 0;
    animation::endPreview(scene_, scene_.selected);
}

// The clips of a state on a line or a plane, by the parameters that decide between them.
void Editor::drawBlendSpace(entt::entity e, const Rig& rig, AnimationState& s, ImVec2 size) {
    Animator&         a     = *scene_.find<Animator>(e);
    AnimationView&    v     = animationView_;
    const bool        flat  = !s.blendY.empty();
    const std::string name  = animation::stateName(s, rig);
    ImGui::BeginChild("##blend", size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    const ImVec2 min = ImGui::GetWindowPos();
    ImDrawList*  dl  = ImGui::GetWindowDrawList();
    const auto   value = [&](const std::string& parameter) {
        if (parameter.empty()) return 0.0f;
        if (playing()) return animation::parameter(scene_, e, parameter);
        if (const auto it = previewValues_.find(parameter); it != previewValues_.end()) return it->second;
        const auto p = std::find_if(a.parameters.begin(), a.parameters.end(), [&](const AnimationParameter& x) { return x.name == parameter; });
        return p == a.parameters.end() ? 0.0f : p->value;
    };
    const glm::vec2 now(value(s.blendX), value(s.blendY));
    // While something is dragged, the picture stays as it is.
    if (v.point < 0 && !v.trying) {
        v.low = v.high = s.points[0].at;
        for (const auto& p : s.points) v.low = glm::min(v.low, p.at), v.high = glm::max(v.high, p.at);
        v.low = glm::min(v.low, now), v.high = glm::max(v.high, now);
        const glm::vec2 margin = glm::max((v.high - v.low) * 0.15f, glm::vec2(0.5f));
        v.low -= margin, v.high += margin;
    }
    const float left = ui::px(flat ? 46.0f : 30.0f), right = ui::px(30), top = ui::px(28), bottom = ui::px(44);
    const auto  toScreen = [&](glm::vec2 p) {
        const glm::vec2 k = (p - v.low) / (v.high - v.low);
        return ImVec2(min.x + left + k.x * (size.x - left - right), flat ? min.y + size.y - bottom - k.y * (size.y - top - bottom) : min.y + (size.y - bottom + top) * 0.5f);
    };
    const auto toPlane = [&](ImVec2 p) {
        const glm::vec2 k((p.x - min.x - left) / (size.x - left - right), (min.y + size.y - bottom - p.y) / (size.y - top - bottom));
        const glm::vec2 q = v.low + k * (v.high - v.low);
        return glm::vec2(q.x, flat ? q.y : 0.0f);
    };
    // Lines at round numbers.
    for (int axis = 0; axis < (flat ? 2 : 1); ++axis) {
        const float span = v.high[axis] - v.low[axis], power = std::pow(10.0f, std::floor(std::log10(span / 4.0f))), rough = span / 4.0f / power;
        const float step = power * (rough > 5.0f ? 10.0f : rough > 2.0f ? 5.0f : rough > 1.0f ? 2.0f : 1.0f);
        for (float x = std::ceil(v.low[axis] / step) * step; x <= v.high[axis]; x += step) {
            glm::vec2 p = v.low, q = v.high;
            p[axis] = q[axis] = x;
            ImVec2 from = toScreen(p), to = toScreen(q);
            if (!flat) from.y = min.y + top, to.y = min.y + size.y - bottom;
            dl->AddLine(from, to, IM_COL32(255, 255, 255, 18));
            const std::string number = std::format("{:g}", std::abs(x) < step * 0.01f ? 0.0f : x);
            if (axis == 0) dl->AddText(ImVec2(from.x - ImGui::CalcTextSize(number.c_str()).x * 0.5f, min.y + size.y - bottom + ui::px(4)), ui::color::kTextDim, number.c_str());
            else dl->AddText(ImVec2(min.x + ui::px(6), from.y - ImGui::GetTextLineHeight() * 0.5f), ui::color::kTextDim, number.c_str());
        }
    }
    dl->AddText(ImVec2(min.x + size.x - right - ImGui::CalcTextSize(s.blendX.c_str()).x, min.y + size.y - ui::px(22)), ui::color::kText, s.blendX.c_str());
    if (flat) dl->AddText(ImVec2(min.x + ui::px(6), min.y + ui::px(6)), ui::color::kText, s.blendY.c_str());

    ImGui::SetCursorScreenPos(min);
    ImGui::InvisibleButton("##plane", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight);
    const ImVec2 mouse = ImGui::GetMousePos();
    int          over  = -1;
    if (ImGui::IsItemHovered()) for (size_t i = 0; i < s.points.size(); ++i) {
        const ImVec2 p = toScreen(s.points[i].at);
        if (std::hypot(p.x - mouse.x, p.y - mouse.y) < ui::px(11)) over = static_cast<int>(i);
    }
    const bool held = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    if (ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) v.point = playing() ? -1 : over, v.trying = !playing() && over < 0;
    if (held && v.point >= 0 && v.point < static_cast<int>(s.points.size()) && ImGui::IsMouseDragging(ImGuiMouseButton_Left, ui::px(3))) s.points[static_cast<size_t>(v.point)].at = glm::round(toPlane(mouse) * 100.0f) / 100.0f;
    if (held && v.trying) {
        const glm::vec2 at = glm::clamp(toPlane(mouse), v.low, v.high);
        lookAtAnimation(name);
        previewValues_[s.blendX] = at.x;
        if (flat) previewValues_[s.blendY] = at.y;
    }
    if (!held) v.point = -1, v.trying = false;

    const auto shares = animation::shares(rig, a, name, {{s.blendX, now.x}, {s.blendY, now.y}});
    for (size_t i = 0; i < s.points.size(); ++i) {
        const auto&  p     = s.points[i];
        const ImVec2 at    = toScreen(p.at);
        const auto   share = std::find_if(shares.begin(), shares.end(), [&](const auto& x) { return x.first == p.clip; });
        const float  much  = share == shares.end() ? 0.0f : share->second;
        dl->AddCircleFilled(at, ui::px(5.0f + 8.0f * much), much > 0.0f ? IM_COL32(120, 200, 120, 90) : IM_COL32(155, 159, 171, 60));
        dl->AddCircleFilled(at, ui::px(5), over == static_cast<int>(i) || v.point == static_cast<int>(i) ? ui::color::kAccent : ui::color::kText);
        const std::string label = much > 0.0f ? std::format("{} {:.0f} %", p.clip, much * 100.0f) : p.clip;
        const float       width = ImGui::CalcTextSize(label.c_str()).x;
        const float       row   = flat ? 0.0f : (i % 2 ? ui::px(48) : 0.0f);  // names beside each other don't cover each other
        dl->AddText(ImVec2(std::clamp(at.x - width * 0.5f, min.x + ui::px(4), std::max(min.x + size.x - width - ui::px(4), min.x + ui::px(4))), at.y - ui::px(34) + row), ui::color::kText, label.c_str());
    }
    const ImVec2 at = toScreen(now);
    dl->AddLine(ImVec2(at.x, min.y + top), ImVec2(at.x, min.y + size.y - bottom), kRunning, ui::px(1.5f));
    if (flat) dl->AddLine(ImVec2(min.x + left, at.y), ImVec2(min.x + size.x - right, at.y), kRunning, ui::px(1.5f));

    if (!playing() && ImGui::IsItemHovered() && ImGui::IsMouseReleased(ImGuiMouseButton_Right)) {
        v.place     = glm::round(toPlane(mouse) * 100.0f) / 100.0f;
        v.menuState = over;
        v.search.clear();
        ImGui::OpenPopup("##blendMenu");
    }
    if (ImGui::BeginPopup("##blendMenu")) {
        std::string clip;
        if (v.menuState >= 0 && v.menuState < static_cast<int>(s.points.size())) {
            if (ImGui::MenuItem("Remove", nullptr, false, s.points.size() > 1)) s.points.erase(s.points.begin() + v.menuState);
        } else {
            ImGui::TextDisabled("Add a clip here");
            if (clipMenu(rig, v.search, clip)) s.points.push_back({clip, v.place});
        }
        ImGui::EndPopup();
    }
    ImGui::SetCursorPos(ImVec2(flat ? ui::px(120) : ui::px(8), ui::px(6)));
    ImGui::TextDisabled("Click: try it out. Drag a clip: moves it. Right-click: add one");
    ImGui::EndChild();
}

void Editor::drawAnimationTimeline(entt::entity e, const Rig& rig, float height) {
    Animator&         a   = *scene_.find<Animator>(e);
    AnimationView&    v   = animationView_;
    const float       gap = ui::px(6), button = ui::px(28);
    const bool        own = !playing() && previewed_ == scene_.id(e);
    std::string       name;
    float             phase = 0.0f;
    if (playing()) {
        name              = animation::current(scene_, e, animationLayer_);
        const auto played = animation::played(scene_, e);
        if (animationLayer_ < played.size()) phase = played[animationLayer_].phase - std::floor(played[animationLayer_].phase);
    } else if (own) name = previewName_, phase = previewPhase_;
    const bool transition = own && previewTransition_ >= 0;
    ImGui::BeginChild("##timeline", ImVec2(0, height), ImGuiChildFlags_None, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);

    // Which one, and buttons.
    ImGui::BeginDisabled(playing());
    if (ui::iconButton("##run", own && previewRuns_ ? ui::Icon::Pause : ui::Icon::Play, nullptr, ImVec2(button, 0), own)) {
        if (own) previewRuns_ = !previewRuns_;
        else previewRuns_ = true, lookAtAnimation(animation::stateName(a.layers[animationLayer_].states[static_cast<size_t>(std::max(v.state, 0))], rig));
    }
    ImGui::SameLine(0.0f, gap);
    if (ui::iconButton("##end", ui::Icon::Stop, nullptr, ImVec2(button, 0)) && own) animation::endPreview(scene_, e), previewed_ = 0;
    ImGui::SameLine(0.0f, gap);
    ImGui::SetNextItemWidth(ui::px(230));
    std::vector<std::string> names;
    for (const AnimationLayer& l : a.layers) for (const AnimationState& s : l.states) if (const std::string n = animation::stateName(s, rig); !n.empty() && std::find(names.begin(), names.end(), n) == names.end()) names.push_back(n);
    const size_t states = names.size();
    for (const AnimationClip& clip : rig.clips) if (std::find(names.begin(), names.end(), clip.name) == names.end()) names.push_back(clip.name);
    if (ImGui::BeginCombo("##what", transition ? "Transition" : name.empty() ? "State or clip" : name.c_str(), ImGuiComboFlags_HeightLarge)) {
        for (size_t i = 0; i < names.size(); ++i) {
            if (i == states) ImGui::SeparatorText("Clips");
            const auto        events = std::count_if(a.marks.begin(), a.marks.end(), [&](const AnimationMark& m) { return m.clip == names[i]; });
            const std::string label  = names[i] + (events ? std::format("  ({} event{})", events, events == 1 ? "" : "s") : "") + "##" + std::to_string(i);
            if (ImGui::Selectable(label.c_str(), names[i] == name)) lookAtAnimation(names[i]), v.mark = -1;
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();

    // Events belong to a clip: of several that are mixed, to the one that can be seen most, as in the game.
    std::string clip;
    float       seconds = 1.0f, begin = 0.0f, end = 0.0f;
    if (transition) {
        if (const auto m = animation::transitionAt(rig, a, previewLayer_, static_cast<size_t>(previewTransition_), phase, previewValues_)) seconds = m->seconds, begin = m->begin, end = m->end;
    } else if (!name.empty()) {
        animation::Values values = previewValues_;
        if (playing()) for (const AnimationParameter& p : a.parameters) values[p.name] = animation::parameter(scene_, e, p.name);
        float most = 0.0f;
        for (const auto& [n, share] : animation::shares(rig, a, name, values)) if (share > most) clip = n, most = share;
        const int index = rig.findClip(clip);
        if (index >= 0) seconds = std::max(rig.clips[static_cast<size_t>(index)].duration, 1e-3f);
    }
    if (v.mark >= static_cast<int>(a.marks.size()) || (v.mark >= 0 && a.marks[static_cast<size_t>(v.mark)].clip != clip)) v.mark = -1;
    ImGui::SameLine(0.0f, gap);
    ImGui::BeginDisabled(playing());
    if (v.mark >= 0) {
        AnimationMark& m = a.marks[static_cast<size_t>(v.mark)];
        ImGui::SetNextItemWidth(ui::px(150));
        ImGui::InputTextWithHint("##markName", "Name of the event", &m.name);
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth(ui::px(90));
        ImGui::DragFloat("##markTime", &m.time, 0.005f, 0.0f, seconds, "%.3f s", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SameLine(0.0f, gap);
        if (trash("##removeMark")) a.marks.erase(a.marks.begin() + v.mark), v.mark = -1;
    } else if (!clip.empty()) {
        if (ImGui::Button("Add event")) {
            a.marks.push_back({clip, phase * seconds, "step"});
            v.mark = static_cast<int>(a.marks.size()) - 1;
        }
        ImGui::SetItemTooltip("Reported to scripts and sounds when the clip gets there, such as a step or a hit.\nA double-click on the line below does the same.");
        ImGui::SameLine(0.0f, gap);
        ImGui::TextDisabled("%s%.2f s", clip != name ? (clip + ", ").c_str() : "", static_cast<double>(seconds));
    } else if (transition) ImGui::TextDisabled("%.2f s of fading, with a little of before and after", static_cast<double>((end - begin) * seconds));
    else ImGui::NewLine();
    ImGui::EndDisabled();

    // The line.
    const ImVec2 min = ImGui::GetCursorScreenPos(), size(ImGui::GetContentRegionAvail().x, std::max(ImGui::GetContentRegionAvail().y, ui::px(44)));
    ImDrawList*  dl  = ImGui::GetWindowDrawList();
    ImGui::InvisibleButton("##line", size);
    dl->AddRectFilled(min, ImVec2(min.x + size.x, min.y + size.y), ui::color::kChrome, ui::px(4));
    if (!name.empty() || transition) {
        const float inset = ui::px(10), width = size.x - inset * 2.0f;
        const auto  x     = [&](float t) { return min.x + inset + t * width; };
        const float t     = std::clamp((ImGui::GetMousePos().x - min.x - inset) / width, 0.0f, 1.0f);
        if (transition) {
            dl->AddTriangleFilled(ImVec2(x(begin), min.y + size.y - ui::px(4)), ImVec2(x(end), min.y + ui::px(20)), ImVec2(x(end), min.y + size.y - ui::px(4)), IM_COL32(245, 158, 56, 70));
            dl->AddRectFilled(ImVec2(x(end), min.y + ui::px(20)), ImVec2(x(1.0f), min.y + size.y - ui::px(4)), IM_COL32(245, 158, 56, 70));
        }
        const float wish = seconds / std::max(width / ui::px(70), 1.0f), power = std::pow(10.0f, std::floor(std::log10(wish))), rough = wish / power;
        const float step = power * (rough > 5.0f ? 10.0f : rough > 2.0f ? 5.0f : rough > 1.0f ? 2.0f : 1.0f);
        for (int k = 0; static_cast<float>(k) * step <= seconds * 1.0001f; ++k) {
            const float at = x(static_cast<float>(k) * step / seconds);
            dl->AddLine(ImVec2(at, min.y), ImVec2(at, min.y + ui::px(6)), ui::color::kTextDim);
            const std::string number = std::format("{:g}", static_cast<float>(k) * step);
            if (at + ImGui::CalcTextSize(number.c_str()).x < min.x + size.x) dl->AddText(ui::smallFont(), ui::smallFont()->FontSize, ImVec2(at + ui::px(3), min.y + ui::px(1)), ui::color::kTextDim, number.c_str());
        }
        int over = -1;
        for (size_t i = 0; i < a.marks.size(); ++i) {
            const AnimationMark& m = a.marks[i];
            if (m.clip != clip || transition) continue;
            const float at    = x(m.time / seconds), y = min.y + size.y - ui::px(14);
            const bool  hover = ImGui::IsItemHovered() && std::abs(ImGui::GetMousePos().x - at) < ui::px(7) && ImGui::GetMousePos().y > min.y + ui::px(18);
            if (hover) over = static_cast<int>(i);
            const ImU32 colour = v.mark == static_cast<int>(i) ? ui::color::kAccent : hover ? ui::color::kText : IM_COL32(120, 170, 240, 255);
            dl->AddLine(ImVec2(at, min.y + ui::px(18)), ImVec2(at, min.y + size.y), colour, ui::px(1.5f));
            dl->AddQuadFilled(ImVec2(at, y - ui::px(6)), ImVec2(at + ui::px(6), y), ImVec2(at, y + ui::px(6)), ImVec2(at - ui::px(6), y), colour);
            dl->AddText(ImVec2(at + ui::px(8), y - ImGui::GetTextLineHeight() * 0.5f), colour, m.name.c_str());
        }
        if (!playing()) {
            if (ImGui::IsItemActivated()) v.mark = over, v.markHeld = over >= 0;
            if (ImGui::IsItemActive()) {
                if (v.markHeld && v.mark >= 0) {
                    if (ImGui::IsMouseDragging(ImGuiMouseButton_Left, ui::px(3))) a.marks[static_cast<size_t>(v.mark)].time = std::round(t * seconds * 1000.0f) / 1000.0f;
                } else if (!v.markHeld) previewPhase_ = std::min(t, transition ? 1.0f : 0.9999f), previewRuns_ = false;
            }
            if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && over < 0 && !clip.empty()) {
                a.marks.push_back({clip, std::round(t * seconds * 1000.0f) / 1000.0f, "step"});
                v.mark = static_cast<int>(a.marks.size()) - 1;
            }
        }
        const float at = x(phase);
        dl->AddLine(ImVec2(at, min.y), ImVec2(at, min.y + size.y), kRunning, ui::px(2));
        dl->AddTriangleFilled(ImVec2(at - ui::px(5), min.y), ImVec2(at + ui::px(5), min.y), ImVec2(at, min.y + ui::px(7)), kRunning);
    }
    ImGui::EndChild();
}

void Editor::drawAnimationParameters(entt::entity e) {
    Animator&    a   = *scene_.find<Animator>(e);
    const float  gap = ui::px(6), remove = ui::px(28);
    ui::sectionHeader("Parameters");
    editList("parameters", a.parameters, [&](AnimationParameter& p, auto removable) {
        widthWithout(remove);
        const std::string old = p.name;
        if (ImGui::InputTextWithHint("##name", "Name", &p.name) && !old.empty()) {
            for (AnimationLayer& l : a.layers) {  // they refer to it by name
                for (AnimationState& s : l.states) {
                    if (s.blendX == old) s.blendX = p.name;
                    if (s.blendY == old) s.blendY = p.name;
                }
                for (AnimationTransition& t : l.transitions) for (AnimationCondition& c : t.when) if (c.parameter == old) c.parameter = p.name;
            }
        }
        removable();
        const float part = (ImGui::GetContentRegionAvail().x - gap) * 0.5f;
        ImGui::SetNextItemWidth(part);
        int kind = static_cast<int>(p.kind);
        if (ImGui::Combo("##kind", &kind, "Number\0Yes or no\0Trigger\0")) p.kind = static_cast<AnimationParameter::Kind>(kind);
        ImGui::SetItemTooltip("A trigger is reset by the transition that it causes");
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth(part);
        float now = playing() ? animation::parameter(scene_, e, p.name) : p.value;
        if (p.kind == AnimationParameter::Kind::Number) {
            if (ImGui::DragFloat("##value", &now, 0.01f, 0.0f, 0.0f, "%.2f") && !playing()) p.value = now;
        } else {
            bool on = now != 0.0f;
            if (ImGui::Checkbox("##on", &on) && !playing()) p.value = on ? 1.0f : 0.0f;
        }
        ImGui::SetItemTooltip(playing() ? "Value now" : "Value at the start");
        std::vector<std::string> sources{"speed", "verticalSpeed", "grounded", "crouching"};
        for (const InputAction& action : scene_.environment.input.actions) sources.push_back("input:" + action.name);
        ImGui::SetNextItemWidth(-FLT_MIN);
        chooseName("##source", p.source, sources, [](const std::string& s) { return s; }, "Set by the game");
        ImGui::SetItemTooltip("Where the value comes from: how fast the object moves, whether it stands on something or crouches, or an action of the input mapping");
        ImGui::Dummy(ImVec2(0, ui::px(2)));
    });
    if (ImGui::Button("Add parameter", ImVec2(-FLT_MIN, 0))) a.parameters.push_back({freeName("parameter", a.parameters)});
}

// What is not part of the picture: layers, IK and morph targets.
void Editor::drawAnimationSide(entt::entity e, const Rig& rig) {
    Animator&    a   = *scene_.find<Animator>(e);
    const float  gap = ui::px(6), remove = ui::px(28);
    const ImVec2 wide(-FLT_MIN, 0);
    ui::sectionHeader("Layers");
    for (size_t l = 0; l < a.layers.size(); ++l) {
        const std::string name = (a.layers[l].name.empty() ? (l == 0 ? "Whole body" : "Layer " + std::to_string(l + 1)) : a.layers[l].name) + "###layer" + std::to_string(l);
        if (ImGui::Selectable(name.c_str(), l == animationLayer_)) animationLayer_ = l;
    }
    ImGui::BeginDisabled(playing());
    if (ImGui::Button("Add layer", wide)) {
        AnimationLayer layer;
        layer.name           = "Layer " + std::to_string(a.layers.size() + 1);
        layer.states[0].name = "Nothing";
        a.layers.push_back(std::move(layer));
        animationLayer_ = a.layers.size() - 1;
    }
    ImGui::SetItemTooltip("Another one on top, for example to wave while walking");
    if (animationLayer_ > 0) {
        AnimationLayer& layer = a.layers[animationLayer_];
        ui::propertyLabel("Name");
        ImGui::InputText("##layerName", &layer.name);
        ui::propertyLabel("Bone");
        chooseName("##layerBone", layer.bone, rig.nodes, kName, "All");
        ImGui::SetItemTooltip("Only this bone and those beneath it");
        ui::propertyLabel("Weight");
        ImGui::SliderFloat("##layerWeight", &layer.weight, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        if (ui::iconButton("##removeLayer", ui::Icon::Trash, "Remove this layer", ImVec2(ImGui::GetContentRegionAvail().x, 0), false, ui::color::kDanger)) a.layers.erase(a.layers.begin() + static_cast<std::ptrdiff_t>(animationLayer_--));
    }
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    drawAnimationParameters(e);

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Reaching and looking (IK)");
    editList("ik", a.ik, [&](AnimationIk& ik, auto removable) {
        widthWithout(remove);
        int kind = static_cast<int>(ik.kind);
        if (ImGui::Combo("##kind", &kind, "Hand reaches for something\0Head looks at something\0Foot stands on the ground\0")) ik.kind = static_cast<AnimationIk::Kind>(kind);
        removable();
        ui::propertyLabel("  Bone");
        chooseName("##bone", ik.bone, rig.nodes, kName, nullptr);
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
    if (ImGui::Button("Add", wide)) a.ik.push_back({});

    if (!rig.morphs.empty()) {
        ImGui::Dummy(ImVec2(0, ui::px(4)));
        ui::sectionHeader("Morph targets");
        ImGui::TextWrapped("Tick those that should not follow the clips.");
        for (const std::string& name : rig.morphs) {
            ImGui::PushID(name.c_str());
            const auto it  = std::find_if(a.morphs.begin(), a.morphs.end(), [&](const MorphWeight& m) { return m.name == name; });
            bool       own = it != a.morphs.end();
            if (ImGui::Checkbox("##own", &own)) {
                if (own) a.morphs.push_back({name, 0.0f});
                else a.morphs.erase(it);
            } else if (own) {
                ImGui::SameLine(0.0f, gap);
                ImGui::SetNextItemWidth(ui::px(90));
                ImGui::SliderFloat("##weight", &it->weight, 0.0f, 1.0f, "%.2f");
            }
            ImGui::SameLine(0.0f, gap);
            ImGui::TextUnformatted(name.c_str());
            ImGui::PopID();
        }
    }
    ImGui::EndDisabled();
}

void Editor::drawAnimationState(entt::entity e, const Rig& rig, size_t state) {
    Animator&       a     = *scene_.find<Animator>(e);
    AnimationLayer& layer = a.layers[animationLayer_];
    AnimationState& s     = layer.states[state];
    const float     gap = ui::px(6), remove = ui::px(28);
    ui::sectionHeader("State", state == 0 ? "at the start" : nullptr);
    const std::string old = animation::stateName(s, rig);
    ui::propertyLabel("Name");
    if (ImGui::InputTextWithHint("##name", old.c_str(), &s.name)) {
        const std::string now = animation::stateName(s, rig);
        rename(layer, old, now);
        if (previewName_ == old) previewName_ = now;
    }
    ui::propertyLabel("Plays");
    const char* const none     = animationLayer_ == 0 ? "The first clip" : "Nothing";
    const std::string blending = "Blend " + std::to_string(s.points.size()) + " clips";
    if (ImGui::BeginCombo("##clip", !s.points.empty() ? blending.c_str() : s.clip.empty() ? none : s.clip.c_str(), ImGuiComboFlags_HeightLarge)) {
        const std::string was = animation::stateName(s, rig);
        if (ImGui::Selectable(none, s.points.empty() && s.clip.empty())) s.points.clear(), s.clip.clear();
        if (ImGui::Selectable("Blend clips by parameters", !s.points.empty()) && s.points.empty()) {
            if (s.name.empty()) s.name = was;
            for (size_t k = 0; k < std::min<size_t>(rig.clips.size(), 2); ++k) s.points.push_back({rig.clips[k].name, {static_cast<float>(k), 0.0f}});
            if (!s.clip.empty() && !s.points.empty()) s.points[0].clip = s.clip;
            if (s.blendX.empty() && !a.parameters.empty()) s.blendX = a.parameters[0].name;
            s.clip.clear();
        }
        for (const AnimationClip& c : rig.clips) if (ImGui::Selectable(c.name.c_str(), s.points.empty() && s.clip == c.name)) s.points.clear(), s.clip = c.name;
        const std::string now = animation::stateName(s, rig);  // without a name, it goes by that of its clip
        rename(layer, was, now);
        if (previewName_ == was) previewName_ = now;
        ImGui::EndCombo();
    }
    if (!s.points.empty()) {
        ui::propertyLabel("By");
        chooseName("##x", s.blendX, a.parameters, kName, "-");
        if (a.parameters.empty()) ImGui::TextWrapped("Add a parameter on the left first.");
        ui::propertyLabel("And by");
        chooseName("##y", s.blendY, a.parameters, kName, "-");
        ImGui::SetItemTooltip("A second parameter, for example for walking sideways");
        editList("points", s.points, [&](AnimationState::Point& p, auto removePoint) {
            const float numbers = s.blendY.empty() ? ui::px(62) : ui::px(110);
            widthWithout(numbers + remove + gap);
            chooseName("##pointClip", p.clip, rig.clips, kName, nullptr);
            ImGui::SameLine(0.0f, gap);
            ImGui::SetNextItemWidth(numbers);
            if (s.blendY.empty()) ImGui::DragFloat("##at", &p.at.x, 0.02f, 0.0f, 0.0f, "%.2f");
            else ImGui::DragFloat2("##at", &p.at.x, 0.02f, 0.0f, 0.0f, "%.2f");
            ImGui::SetItemTooltip("Values at which only this clip is played");
            if (s.points.size() > 1) removePoint();
        });
        if (ImGui::Button("Add clip", ImVec2(-FLT_MIN, 0))) s.points.push_back({rig.clips.empty() ? "" : rig.clips[0].name, {s.points.back().at.x + 1.0f, 0.0f}});
    }
    ui::propertyLabel("Speed");
    ImGui::DragFloat("##speed", &s.speed, 0.01f, -100.0f, 100.0f, "%.2f x", ImGuiSliderFlags_AlwaysClamp);
    ui::propertyLabel("Loop");
    checkbox("##loop", &s.loop);
    // Where it leads, in the order in which that is looked at.
    std::vector<size_t> ways;
    const std::string   name = animation::stateName(s, rig);
    for (size_t t = 0; t < layer.transitions.size(); ++t) if (layer.transitions[t].from.empty() ? layer.transitions[t].to != name : layer.transitions[t].from == name) ways.push_back(t);
    if (!ways.empty()) {
        ImGui::Dummy(ImVec2(0, ui::px(4)));
        ui::sectionHeader("Leads to");
        ImGui::TextWrapped("The first one that applies is taken. Drag to change the order.");
        for (size_t k = 0; k < ways.size(); ++k) {
            const AnimationTransition& t = layer.transitions[ways[k]];
            ImGui::PushID(static_cast<int>(ways[k]));
            if (ImGui::Selectable((t.to + (t.from.empty() ? "  (from any state)" : "")).c_str(), false)) showTransition(ways[k]);
            ImGui::SetItemTooltip("%s", describe(t).c_str());
            const bool moved = ImGui::IsItemActive() && !ImGui::IsItemHovered();
            ImGui::PopID();
            if (!moved) continue;
            const size_t other = ImGui::GetMouseDragDelta(0).y < 0.0f ? k - 1 : k + 1;
            if (other >= ways.size()) continue;
            std::swap(layer.transitions[ways[k]], layer.transitions[ways[other]]);
            ImGui::ResetMouseDragDelta();
            break;
        }
    }
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ImGui::BeginDisabled(layer.states.size() < 2);
    if (ui::iconButton("##removeState", ui::Icon::Trash, "Remove this state", ImVec2(ImGui::GetContentRegionAvail().x, 0), false, ui::color::kDanger)) removeAnimationState(layer, rig, state);
    ImGui::EndDisabled();
}

void Editor::drawAnimationTransition(entt::entity e, size_t transition) {
    Animator&            a     = *scene_.find<Animator>(e);
    AnimationLayer&      layer = a.layers[animationLayer_];
    AnimationTransition& t     = layer.transitions[transition];
    const float          gap = ui::px(6), remove = ui::px(28);
    ui::sectionHeader("Transition");
    ui::propertyLabel("From");
    chooseName("##from", t.from, layer.states, kName, "Any state");
    ui::propertyLabel("To");
    chooseName("##to", t.to, layer.states, kName, nullptr);
    ui::propertyLabel("Fade");
    ImGui::DragFloat("##fade", &t.fade, 0.01f, 0.0f, 60.0f, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
    ui::propertyLabel("After");
    bool atEnd = t.exit >= 0.0f;
    checkbox("##after", &atEnd);
    if (atEnd != (t.exit >= 0.0f)) t.exit = atEnd ? 1.0f : -1.0f;
    ImGui::SetItemTooltip("Only once this part of the state has been played; 100 %% = at its end");
    if (atEnd) {
        float percent = t.exit * 100.0f;
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::DragFloat("##exit", &percent, 1.0f, 0.0f, 1000.0f, "%.0f %%", ImGuiSliderFlags_AlwaysClamp)) t.exit = percent / 100.0f;
    }
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("When");
    if (t.when.empty()) ImGui::TextWrapped(atEnd ? "Always, once the time has come." : "At once. Add a condition, or tick After.");
    else if (t.when.size() > 1) ImGui::TextWrapped("All of these have to be so.");
    editList("when", t.when, [&](AnimationCondition& c, auto removable) {
        widthWithout(remove);
        if (chooseName("##parameter", c.parameter, a.parameters, kName, nullptr)) {
            for (const AnimationParameter& p : a.parameters) if (p.name == c.parameter && (p.kind == AnimationParameter::Kind::Number) == (c.test == AnimationCondition::Test::Is)) {
                c.test  = p.kind == AnimationParameter::Kind::Number ? AnimationCondition::Test::Above : AnimationCondition::Test::Is;
                c.value = p.kind == AnimationParameter::Kind::Number ? 0.1f : 1.0f;
            }
        }
        removable();
        const float part = (ImGui::GetContentRegionAvail().x - gap) * 0.5f;
        ImGui::SetNextItemWidth(part);
        int test = static_cast<int>(c.test);
        if (ImGui::Combo("##test", &test, "is above\0is below\0is\0")) c.test = static_cast<AnimationCondition::Test>(test);
        ImGui::SameLine(0.0f, gap);
        ImGui::SetNextItemWidth(part);
        if (c.test == AnimationCondition::Test::Is) {
            int yes = c.value != 0.0f ? 0 : 1;
            if (ImGui::Combo("##is", &yes, "yes\0no\0")) c.value = yes == 0 ? 1.0f : 0.0f;
        } else ImGui::DragFloat("##value", &c.value, 0.01f, 0.0f, 0.0f, "%.2f");
        ImGui::Dummy(ImVec2(0, ui::px(2)));
    });
    ImGui::BeginDisabled(a.parameters.empty());
    if (ImGui::Button("Add condition", ImVec2(-FLT_MIN, 0))) {
        const AnimationParameter& p = a.parameters[0];
        t.when.push_back({p.name, p.kind == AnimationParameter::Kind::Number ? AnimationCondition::Test::Above : AnimationCondition::Test::Is, p.kind == AnimationParameter::Kind::Number ? 0.1f : 1.0f});
    }
    ImGui::EndDisabled();
    if (a.parameters.empty()) ImGui::TextWrapped("Conditions ask for parameters. Add one on the left.");
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    if (ui::iconButton("##removeTransition", ui::Icon::Trash, "Remove this transition", ImVec2(ImGui::GetContentRegionAvail().x, 0), false, ui::color::kDanger)) {
        layer.transitions.erase(layer.transitions.begin() + static_cast<std::ptrdiff_t>(transition));
        animationView_.transition = -1;
        if (previewTransition_ >= 0) previewed_ = 0, previewTransition_ = -1, animation::endPreview(scene_, e);
    }
}

void Editor::drawAnimationWindow() {
    if (!showAnimation_) return;
    const ImGuiViewport* const screen = ImGui::GetMainViewport();
    const ImVec2 size(std::min(ui::px(1120), screen->WorkSize.x * 0.94f), std::min(ui::px(560), screen->WorkSize.y * 0.6f));
    ImGui::SetNextWindowSize(size, ImGuiCond_FirstUseEver);
    // At the bottom, so that the model can still be seen.
    ImGui::SetNextWindowPos(ImVec2(screen->WorkPos.x + (screen->WorkSize.x - size.x) * 0.5f, screen->WorkPos.y + screen->WorkSize.y - size.y - ui::px(36)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(ui::px(720), ui::px(360)), ImVec2(FLT_MAX, FLT_MAX));
    if (!ImGui::Begin("Animation", &showAnimation_, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoCollapse)) return ImGui::End();
    const entt::entity e   = scene_.selected;
    Animator*          a   = e == entt::null ? nullptr : scene_.find<Animator>(e);
    const Rig*         rig = a ? animation::rigOf(scene_.find<MeshRenderer>(e), a) : nullptr;
    if (!rig || a->layers.empty()) {
        ui::emptyState(ui::Icon::Play, "No animation", "Select a model that has animations.");
        return ImGui::End();
    }
    AnimationView& v = animationView_;
    animationLayer_  = std::min(animationLayer_, a->layers.size() - 1);
    if (v.of != scene_.id(e) || v.layer != animationLayer_) {
        v       = {};
        v.of    = scene_.id(e);
        v.layer = animationLayer_;
        previewValues_.clear();
    }
    const float gap = ui::px(8), left = ui::px(230), right = ui::px(270), bottom = ui::px(96);
    const float height = std::max(ImGui::GetContentRegionAvail().y - bottom - gap, ui::px(120));
    ImGui::BeginChild("##left", ImVec2(left, height));
    drawAnimationSide(e, *rig);
    ImGui::EndChild();
    ImGui::SameLine(0.0f, gap);

    // Something may have been removed, also by undoing.
    animationLayer_       = std::min(animationLayer_, a->layers.size() - 1);
    AnimationLayer& layer = a->layers[animationLayer_];
    const auto      valid = [&] {
        if (v.state >= static_cast<int>(layer.states.size())) v.state = -1;
        if (v.transition >= static_cast<int>(layer.transitions.size())) v.transition = -1;
    };
    valid();
    const float  middle  = std::max(ImGui::GetContentRegionAvail().x - right - gap, ui::px(150));
    const bool   blends  = v.state >= 0 && !layer.states[static_cast<size_t>(v.state)].points.empty();
    const float  half    = blends ? std::floor((height - gap) * 0.5f) : height;
    ImGui::BeginGroup();
    drawStateGraph(e, *rig, ImVec2(middle, half));
    valid();
    if (blends && v.state >= 0 && !layer.states[static_cast<size_t>(v.state)].points.empty()) drawBlendSpace(e, *rig, layer.states[static_cast<size_t>(v.state)], ImVec2(middle, height - half - gap));
    ImGui::EndGroup();
    ImGui::SameLine(0.0f, gap);

    ImGui::BeginChild("##right", ImVec2(0, height));
    ImGui::BeginDisabled(playing());
    if (v.state >= 0) drawAnimationState(e, *rig, static_cast<size_t>(v.state));
    else if (v.transition >= 0) drawAnimationTransition(e, static_cast<size_t>(v.transition));
    else ImGui::TextWrapped("Click a state or an arrow to change it.\n\nStates play a clip, or blend several. Arrows say when one leads to another.");
    ImGui::EndDisabled();
    if (const std::string problem = animation::problem(*a, rig); !problem.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kDanger);
        ImGui::TextWrapped("Check: %s", problem.c_str());
        ImGui::PopStyleColor();
    }
    ImGui::EndChild();
    drawAnimationTimeline(e, *rig, std::max(ImGui::GetContentRegionAvail().y, ui::px(60)));
    ImGui::End();
}
