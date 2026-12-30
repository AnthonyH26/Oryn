// Several entities at once: selecting, moving, copying, grouping and hiding them, and the list of undo steps.
#include "editor/Editor.h"

#include "core/Window.h"
#include "editor/Theme.h"
#include "physics/PhysicsWorld.h"
#include "render/Renderer.h"
#include "scene/SceneJson.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <ImGuizmo.h>

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cctype>
#include <sstream>

namespace {

std::string lowered(std::string text) {
    for (char& c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool contains(const std::vector<entt::entity>& all, entt::entity e) { return std::ranges::find(all, e) != all.end(); }

}  // namespace

// Whatever `change` does to the first selected entity is done to the others, too.
void Editor::changeSelected(const std::function<void()>& change) {
    const std::vector<EntityId> ids = playing() ? std::vector<EntityId>() : scene_.selectedIds();
    if (ids.size() < 2) return change();
    const EntityData before = scene_.data(scene_.selected);
    change();
    const entt::entity e = scene_.findById(ids[0]);
    if (e == entt::null || scene_.selected != e || scene_.matches(e, before)) return;
    const EntityData after = scene_.data(e);
    if (after.parent != before.parent) return;
    std::vector<entt::entity> others;
    for (const EntityId id : ids) if (const entt::entity x = scene_.findById(id); x != entt::null && x != e && !scene_.locked(x)) others.push_back(x);
    editing::spread(scene_, before, after, others);
}

void Editor::selectAll() {
    std::vector<entt::entity> all;
    if (searching()) {
        updateRows();
        for (const Row& r : rows_) all.push_back(r.entity);
    } else {
        for (const entt::entity e : scene_.entities()) if (scene_.parent(e) == entt::null && !scene_.locked(e) && !scene_.hidden(e)) all.push_back(e);
    }
    scene_.select(all);
}

void Editor::removeSelected() {
    const std::vector<entt::entity> tops = scene_.selectedTops();
    for (const entt::entity e : tops) {  // something beneath one of them may be locked, too
        if (std::ranges::any_of(scene_.subtree(e), [&](entt::entity x) { return scene_.locked(x); })) return notify("\"" + scene_.name(e) + "\" is locked, or something beneath it; unlock it in the hierarchy first", true);
    }
    for (const entt::entity e : tops) scene_.remove(e);
    scene_.selected = entt::null;
}

void Editor::duplicateSelected() {
    const std::vector<entt::entity> tops = scene_.selectedTops();
    scene_.duplicate(tops);
}

void Editor::copySelected(bool cut) {
    const std::vector<entt::entity> tops = scene_.selectedTops();
    if (tops.empty()) return;
    copied_     = editing::copy(scene_, tops);
    copiedText_ = editing::toText(copied_);
    ImGui::SetClipboardText(copiedText_.c_str());
    if (cut) removeSelected();
    else notify(tops.size() == 1 ? "Copied " + scene_.name(tops[0]) : "Copied " + std::to_string(tops.size()) + " objects");
}

// From this scene, another one, or another window of the editor. Beside what is selected.
void Editor::paste() {
    const char*       clipboard = ImGui::GetClipboardText();
    const std::string text      = clipboard ? clipboard : "";
    std::string       problem;
    const auto        found = !text.empty() && text == copiedText_ ? std::optional(copied_) : editing::fromText(text, problem);
    if (!found || found->entities.empty()) return notify(problem.empty() ? "No objects have been copied" : "This cannot be pasted: " + problem, true);
    entt::entity parent = scene_.selected == entt::null ? scene_.selected : scene_.parent(scene_.selected);
    if (parent != entt::null && scene_.locked(parent)) parent = entt::null;
    editing::paste(scene_, *found, parent);
    if (!problem.empty()) notify(problem, true);
}

void Editor::groupSelected() {
    std::vector<entt::entity> tops = scene_.selectedTops();
    std::erase_if(tops, [&](entt::entity e) { return scene_.locked(e); });
    editing::group(scene_, tops);
}

// Hides what is selected, or shows it if all of it is hidden.
void Editor::hideSelected() {
    const std::vector<entt::entity> tops = scene_.selectedTops();
    const bool                      show = std::ranges::all_of(tops, [&](entt::entity e) { return scene_.has<Hidden>(e); });
    for (const entt::entity e : tops) {
        if (show) scene_.registry().remove<Hidden>(e);
        else scene_.registry().emplace_or_replace<Hidden>(e);
    }
}

void Editor::lockSelected() {
    const std::vector<entt::entity> tops = scene_.selectedTops();
    const bool                      free = std::ranges::all_of(tops, [&](entt::entity e) { return scene_.has<Locked>(e); });
    for (const entt::entity e : tops) {
        if (free) scene_.registry().remove<Locked>(e);
        else scene_.registry().emplace_or_replace<Locked>(e);
    }
}

void Editor::dropSelected() {
    if (playing()) return;
    struct Falls {
        entt::entity entity;
        float        low;
    };
    std::vector<Falls> all;
    for (const entt::entity e : scene_.selectedTops()) {
        if (scene_.has<UiElement>(e) || scene_.locked(e)) continue;
        if (const auto box = placement::box(scene_, e)) all.push_back({e, box->low.y});
    }
    if (all.empty()) return scene_.selected == entt::null ? void() : notify(scene_.name(scene_.selected) + " has no size, so it cannot stand on anything", true);
    std::ranges::sort(all, {}, &Falls::low);  // the lowest first, so that the others come to rest on it
    auto   world = std::make_unique<PhysicsWorld>(scene_);
    size_t fell  = 0;
    for (size_t i = 0; i < all.size(); ++i) {
        if (i > 0 && all.size() <= 50) world = std::make_unique<PhysicsWorld>(scene_);  // with those that have moved
        fell += placement::drop(scene_, *world, all[i].entity).has_value();
    }
    if (!fell) notify("There is nothing below " + (all.size() == 1 ? scene_.name(all[0].entity) : "them"), true);
}

void Editor::focusSelected() {
    glm::vec3 low(1e30f), high(-1e30f);
    glm::vec4 sphere(0.0f);
    const std::vector<entt::entity> tops = scene_.selectedTops();
    if (tops.empty()) return;
    for (const entt::entity e : tops) {
        sphere = placement::sphere(scene_, e);
        low = glm::min(low, glm::vec3(sphere) - sphere.w), high = glm::max(high, glm::vec3(sphere) + sphere.w);
    }
    if (tops.size() == 1) camera_.focus(glm::vec3(sphere), sphere.w);
    else camera_.focus((low + high) * 0.5f, glm::length(high - low) * 0.5f);
}

// ---- In the viewport ----

// Everything that is completely within a rectangle, which is drawn with the mouse.
bool Editor::selectInBox() {
    if (!boxFrom_) return false;
    const ImGuiIO&  io = ImGui::GetIO();
    const glm::vec2 to = glm::clamp(glm::vec2(io.MousePos.x, io.MousePos.y), viewportPos_, viewportPos_ + viewportSize_);
    if (glm::distance(to, *boxFrom_) > ui::px(5)) boxDrawn_ = true;
    const glm::vec2 low = glm::min(to, *boxFrom_), high = glm::max(to, *boxFrom_);
    if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
        if (!boxDrawn_) return true;
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        dl->AddRectFilled(ImVec2(low.x, low.y), ImVec2(high.x, high.y), IM_COL32(255, 158, 38, 30));
        dl->AddRect(ImVec2(low.x, low.y), ImVec2(high.x, high.y), ui::color::kAccent, 0.0f, 0, ui::px(1));
        return true;
    }
    boxFrom_.reset();
    if (!std::exchange(boxDrawn_, false)) return true;  // it was a click
    const auto within = [&](const glm::vec3& at) {
        glm::vec2 p;
        return projectToScreen(at, p) && p.x >= low.x && p.y >= low.y && p.x <= high.x && p.y <= high.y;
    };
    std::vector<entt::entity> all;
    for (const EntityId id : boxBase_) if (const entt::entity e = scene_.findById(id); e != entt::null) all.push_back(e);
    const size_t before = all.size();
    for (const entt::entity e : scene_.entities()) {
        if (scene_.has<UiElement>(e) || scene_.locked(e) || scene_.hidden(e)) continue;
        bool in = false;
        if (const auto box = placement::box(scene_, e, false)) {
            in = true;
            for (int i = 0; in && i < 8; ++i) in = within({i & 1 ? box->high.x : box->low.x, i & 2 ? box->high.y : box->low.y, i & 4 ? box->high.z : box->low.z});
        } else if (scene_.has<Light>(e) || scene_.has<GameCamera>(e) || scene_.has<AudioSource>(e) || scene_.has<Decal>(e) || scene_.has<ParticleEmitter>(e)) {
            in = within(scene_.has<Decal>(e) ? decalIcon(e) : scene_.world(e).position);
        }
        if (in && std::find(all.begin(), all.begin() + static_cast<std::ptrdiff_t>(before), e) == all.begin() + static_cast<std::ptrdiff_t>(before)) all.push_back(e);
    }
    scene_.select(all);
    return true;
}

void Editor::clickInViewport() {
    const ImGuiIO&     io = ImGui::GetIO();
    const entt::entity e  = pick({io.MousePos.x, io.MousePos.y});
    boxBase_.clear();
    if (io.KeyCtrl || io.KeyShift) {
        boxBase_ = scene_.selectedIds();
        scene_.toggleSelected(e);
    } else {
        scene_.selected = e;
    }
    boxFrom_  = glm::vec2(io.MousePos.x, io.MousePos.y);
    boxDrawn_ = false;
}

void Editor::drawGizmo() {
    const entt::entity e = scene_.selected;
    if (e == entt::null || playing() || lookThrough_ || terrainBrush() || scene_.has<UiElement>(e) || scene_.locked(e)) return lining_.reset();
    const bool           child  = scene_.parent(e) != entt::null;
    const WorldTransform before = scene_.world(e);

    const ImGuiIO& io = ImGui::GetIO();
    ImDrawList*    dl = ImGui::GetBackgroundDrawList();  // below the panels
    ImGuizmo::SetDrawlist(dl);
    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetRect(0.0f, 0.0f, io.DisplaySize.x, io.DisplaySize.y);  // scene covers the whole window

    const glm::mat4 view  = camera_.view();
    const glm::mat4 proj  = camera_.projection(io.DisplaySize.x / std::max(io.DisplaySize.y, 1.0f));
    glm::mat4       model = child ? before.matrix() : scene_.transform(e).matrix();

    const ImGuizmo::OPERATION op = gizmoOp_ == GizmoOp::Rotate && hasDirection(e) ? ImGuizmo::ROTATE
                                 : gizmoOp_ == GizmoOp::Scale && hasExtent(e)     ? ImGuizmo::SCALE
                                                                                  : ImGuizmo::TRANSLATE;
    const ImGuizmo::MODE mode = (gizmoLocal_ || op == ImGuizmo::SCALE) ? ImGuizmo::LOCAL : ImGuizmo::WORLD;

    const float snapValue = gizmoOp_ == GizmoOp::Translate ? snapMove_ : gizmoOp_ == GizmoOp::Rotate ? snapAngle_ : snapScale_;
    const float snap[3]   = {snapValue, snapValue, snapValue};
    const bool  doSnap    = snapEnabled_ || io.KeyCtrl;

    ImGuizmo::Enable(navigation_ == Navigation::None && !boxFrom_ && (!io.KeyAlt || ImGuizmo::IsUsing()));  // Alt and the left button turn the view
    dl->PushClipRect(ImVec2(viewportPos_.x, viewportPos_.y), ImVec2(viewportPos_.x + viewportSize_.x, viewportPos_.y + viewportSize_.y));
    const bool changed = ImGuizmo::Manipulate(glm::value_ptr(view), glm::value_ptr(proj), op, mode, glm::value_ptr(model), nullptr, doSnap ? snap : nullptr);
    dl->PopClipRect();
    if (!ImGuizmo::IsUsing()) return lining_.reset();
    const std::vector<entt::entity> tops = scene_.selectedTops();
    if (!lining_) startLining(tops);
    if (!changed) return drawGuides();

    Transform moved;
    moved.setFromMatrix(model);
    moved.scale       = glm::max(moved.scale, glm::vec3(kMinScale));
    WorldTransform to = before;
    to.position       = moved.position;
    if (op == ImGuizmo::ROTATE) to.rotation = moved.orientation();
    if (op == ImGuizmo::SCALE) to.scale = moved.scale;
    lining_->guides.clear();
    if (op == ImGuizmo::TRANSLATE && lineUp_ && !doSnap && mode == ImGuizmo::WORLD) to.position += lined(to.position, proj);

    const glm::quat turn = to.rotation * glm::conjugate(before.rotation);
    for (const entt::entity x : tops) {
        Transform& own = scene_.transform(x);
        if (x == e) {
            // Only what the gizmo changes, so that the rest does not drift.
            const Transform was = own;
            if (child) scene_.setWorld(e, to);
            else own = moved, own.position = to.position;
            if (op != ImGuizmo::ROTATE) own.rotation = was.rotation;
            if (op != ImGuizmo::SCALE) own.scale = was.scale;
        } else if (scene_.locked(x) || scene_.has<UiElement>(x)) {
            continue;
        } else if (op == ImGuizmo::TRANSLATE) {
            placement::move(scene_, x, to.position - before.position);
        } else if (op == ImGuizmo::SCALE) {
            own.scale = glm::max(own.scale * (to.scale / glm::max(before.scale, glm::vec3(1e-6f))), glm::vec3(scene_.parent(x) == entt::null ? kMinScale : kMinChildScale));
        } else {  // all around the first one
            const glm::vec3 scale = own.scale;
            WorldTransform  w     = scene_.world(x);
            w.position            = to.position + turn * (w.position - before.position);
            w.rotation            = glm::normalize(turn * w.rotation);
            scene_.setWorld(x, w);
            own.scale = scale;
        }
    }
    drawGuides();
}

// What there is to line up with, for as long as something is dragged.
void Editor::startLining(const std::vector<entt::entity>& tops) {
    lining_.emplace();
    lining_->from = scene_.world(scene_.selected).position;
    std::optional<WorldBox> all;
    for (const entt::entity e : tops) {
        const auto box = placement::box(scene_, e);
        if (box && all) all->add(*box);
        else if (box) all = box;
    }
    lining_->box = all.value_or(WorldBox{lining_->from, lining_->from});
    if (!lineUp_) return;
    for (const entt::entity e : scene_.entities()) {
        if (scene_.has<UiElement>(e) || scene_.has<Terrain>(e) || scene_.hidden(e) || std::ranges::any_of(tops, [&](entt::entity t) { return scene_.isWithin(e, t); })) continue;
        if (const auto box = placement::box(scene_, e, false)) lining_->others.push_back(*box);
    }
}

// How much further it has to go so that it is level with something close by.
glm::vec3 Editor::lined(const glm::vec3& to, const glm::mat4& proj) {
    const glm::vec3 by     = to - lining_->from;
    const WorldBox  box    = {lining_->box.low + by, lining_->box.high + by};
    const float     away   = camera_.orthographic > 0.0f ? 1.0f : std::max(glm::distance(camera_.position(), to), 0.1f);
    const float     pixels = 0.5f * ImGui::GetIO().DisplaySize.y * std::abs(proj[1][1]) / away;  // of a metre
    editing::LineUp level = editing::lineUp(box, lining_->others, {std::abs(by.x) > 1e-4f, std::abs(by.y) > 1e-4f, std::abs(by.z) > 1e-4f}, ui::px(8) / std::max(pixels, 1e-3f));
    lining_->guides = std::move(level.guides);
    return level.by;
}

void Editor::drawGuides() {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    for (const editing::Guide& g : lining_->guides) {
        const int  u = (g.axis + 1) % 3, v = (g.axis + 2) % 3;
        const auto corner = [&](bool a, bool b) {
            glm::vec3 p;
            p[g.axis] = g.at, p[u] = a ? g.high[u] : g.low[u], p[v] = b ? g.high[v] : g.low[v];
            return p;
        };
        const glm::vec3 around[] = {corner(false, false), corner(true, false), corner(true, true), corner(false, true)};
        for (int i = 0; i < 4; ++i) {
            glm::vec2 p, q;
            if (projectToScreen(around[i], p) && projectToScreen(around[(i + 1) % 4], q)) dl->AddLine(ImVec2(p.x, p.y), ImVec2(q.x, q.y), ui::color::kAccent, ui::px(1.5f));
        }
    }
}

// ---- In the hierarchy ----

// By name, by what it is ("light", "sound"), or by its scripts. Several words narrow it down.
bool Editor::found(entt::entity e, const std::vector<std::string>& words) const {
    std::string text = scene_.name(e);
    for (const std::string& key : SceneJson::keys(scene_, e)) text += "\n" + key;
    if (const Tags* t = scene_.find<Tags>(e)) for (const std::string& name : t->names) text += "\n" + name;
    if (const Scripts* s = scene_.find<Scripts>(e)) for (const ScriptFile& f : s->files) text += "\n" + files::fileName(f.path);
    text = lowered(std::move(text));
    return std::ranges::all_of(words, [&](const std::string& w) { return text.find(w) != std::string::npos; });
}

void Editor::updateRows() {
    const bool   changed = rowsSearch_ != search_;
    const double now     = ImGui::GetTime();
    // While searching, look again from time to time, as names and components may have changed.
    if (!changed && rowsStructure_ == scene_.structure() && (!searching() || now < rowsTime_ + 0.25)) return;
    rowsStructure_ = scene_.structure();
    rowsSearch_    = search_;
    rowsTime_      = now;
    std::erase_if(collapsed_, [&](EntityId id) { return scene_.findById(id) == entt::null; });
    rows_.clear();
    const auto& order = scene_.entities();
    if (searching()) {
        std::istringstream       in(lowered(search_));
        std::vector<std::string> words;
        for (std::string w; in >> w;) words.push_back(w);
        for (const entt::entity e : order) if (found(e, words)) rows_.push_back({e, false});
        return;
    }
    int hiddenBelow = std::numeric_limits<int>::max();  // depth of the collapsed entity that we are beneath
    for (size_t i = 0; i < order.size(); ++i) {
        const entt::entity e     = order[i];
        const int          depth = scene_.depth(e);
        if (depth > hiddenBelow) continue;
        rows_.push_back({e, i + 1 < order.size() && scene_.depth(order[i + 1]) > depth});
        hiddenBelow = collapsed_.contains(scene_.id(e)) ? depth : std::numeric_limits<int>::max();
    }
}

void Editor::clickRow(entt::entity e) {
    const ImGuiIO& io   = ImGui::GetIO();
    const auto     find = [&](entt::entity x) { return std::ranges::find(rows_, x, &Row::entity); };
    const auto     from = find(scene_.selected), to = find(e);
    if (io.KeyShift && from != rows_.end() && to != rows_.end()) {  // everything between, too
        std::vector<entt::entity> all{scene_.selected};
        for (auto it = std::min(from, to); it <= std::max(from, to); ++it) if (it->entity != scene_.selected) all.push_back(it->entity);
        scene_.select(all);
    } else if (io.KeyCtrl) {
        scene_.toggleSelected(e);
    } else {
        scene_.selected = e;
    }
    revealed_ = scene_.selectedId();
}

// What is dragged in the hierarchy, with everything else that is selected.
void Editor::moveDragged(entt::entity parent, entt::entity before) {
    const entt::entity dragged = scene_.findById(dragged_);
    if (dragged == entt::null) return;
    const std::vector<entt::entity> all = scene_.isSelected(dragged) ? scene_.selectedTops() : std::vector{dragged};
    if (contains(all, before)) {  // to the next one that stays
        const auto& order = scene_.entities();
        auto        it    = std::ranges::find(order, before);
        while (it != order.end() && (scene_.parent(*it) != parent || contains(all, *it))) ++it;
        before = it == order.end() ? entt::entity{entt::null} : *it;
    }
    for (const entt::entity e : all) if (!scene_.locked(e) && !scene_.isWithin(parent, e)) scene_.setParent(e, parent, before);
    if (parent != entt::null && collapsed_.erase(scene_.id(parent))) rowsStructure_ = 0;
}

// ---- What has been done ----

void Editor::drawUndoList() {
    if (!showUndo_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(60), viewportPos_.y + ui::px(90)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(340), ui::px(420)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Undo List", &showUndo_, ImGuiWindowFlags_NoDocking)) return ImGui::End();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Click a step to go back to how the scene was after it, or forth again.");
    ImGui::PopTextWrapPos();
    ImGui::BeginDisabled(playing());
    if (ImGui::BeginChild("##steps")) {
        const size_t     now = history_.place();
        size_t           go  = now;
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(history_.count()));
        while (clipper.Step()) for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const size_t        i    = static_cast<size_t>(row);
            const History::Step step = history_.at(i);
            ImGui::PushID(row);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            if (ImGui::Selectable("##step", i == now)) go = i;
            const float  high = ImGui::GetItemRectSize().y;
            const ImU32  color = i > now ? ui::color::kTextDim : ui::color::kText;
            ImDrawList*  dl    = ImGui::GetWindowDrawList();
            const ImVec2 icon(p.x + ui::px(10), p.y + ImGui::GetFontSize() * 0.5f);
            if (step.agent) ui::drawIcon(dl, ui::Icon::Agent, icon, ui::px(14), color);
            const std::string text = i == 0 ? "The beginning" : step.what;
            ImGui::RenderTextEllipsis(dl, ImVec2(p.x + ui::px(26), p.y), ImVec2(p.x + ImGui::GetContentRegionAvail().x, p.y + high), p.x + ImGui::GetContentRegionAvail().x, p.x + ImGui::GetContentRegionAvail().x, text.c_str(), nullptr, nullptr);
            if (i > 0) ImGui::SetItemTooltip("%s\nBy %s%s", text.c_str(), step.agent ? "an agent" : "you", i > now ? ". It has been undone" : "");
            ImGui::PopID();
        }
        if (std::exchange(undoShown_, now) != now) ImGui::SetScrollY(std::max(static_cast<float>(now) * ImGui::GetTextLineHeightWithSpacing() - ImGui::GetWindowHeight() * 0.5f, 0.0f));
        if (go != now) history_.go(scene_, go);
    }
    ImGui::EndChild();
    ImGui::EndDisabled();
    ImGui::End();
}
