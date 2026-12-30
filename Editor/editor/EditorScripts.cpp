// The parts of the editor that deal with scripts: the component, making and changing files, and which ones may run.
#include "editor/Editor.h"

#include "core/FileDialog.h"
#include "core/Window.h"
#include "editor/Forms.h"
#include "editor/ScriptTrust.h"
#include "editor/Theme.h"
#include "script/Scripting.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cfloat>
#include <fstream>

namespace {

using scriptTrust::within;

std::string folderOf(const std::string& path) { return files::normalized(files::toUtf8(files::toPath(path).parent_path())); }

// move_speed -> Move speed
std::string readable(const std::string& name) {
    std::string s = name;
    std::replace(s.begin(), s.end(), '_', ' ');
    if (!s.empty()) s[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(s[0])));
    return s;
}

void errorText(const std::string& text) {
    ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kDanger);
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextUnformatted(text.c_str());
    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
}

}  // namespace

// ---- Which scripts may run ----

// Scripts can do anything that the user can. Those that come with the engine are as trustworthy as the engine itself; for
// others, the user is asked once per folder.
void Editor::initScripts() {
    try {
        trustedFolders_ = scriptTrust::read();
    } catch (const std::exception&) {
        trustedFolders_.clear();
        notify("The list of folders whose scripts may run could not be read; you will be asked again", true);
    }
    scripting::setTrust([this](const std::string& path) { return scriptTrust::allows(trustedFolders_, path); });
    scripting::install();
}

std::vector<std::string> Editor::untrustedFolders() const {
    std::vector<std::string> list;
    for (const auto [e, scripts] : scene_.registry().view<const Scripts>().each()) {
        for (const ScriptFile& f : scripts.files) {
            if (f.path.empty() || scripting::trusted(f.path)) continue;
            const std::string folder = project_ && within(f.path, project_.folder) ? project_.folder : folderOf(f.path);
            if (std::find(list.begin(), list.end(), folder) == list.end()) list.push_back(folder);
        }
    }
    return list;
}

void Editor::trustFolders(const std::vector<std::string>& folders) {
    trustedFolders_.insert(trustedFolders_.end(), folders.begin(), folders.end());
    if (!scriptTrust::write(trustedFolders_)) notify("The choice could not be saved; you will be asked again", true);
}

// What the Play button does: asks first if there are scripts that the user has not allowed yet.
void Editor::playOrAsk() {
    askTrust_  = untrustedFolders();
    trustOnly_ = false;
    if (askTrust_.empty()) startPlaying();
}

// Also before there is anything to play: a project that an agent has made can only get scripts once this is decided.
void Editor::askAboutScripts() {
    askTrust_ = untrustedFolders();
    if (project_ && !scriptTrust::allows(trustedFolders_, project_.path("x")) && std::ranges::find(askTrust_, project_.folder) == askTrust_.end()) askTrust_.push_back(project_.folder);
    trustOnly_ = true;
}

bool Editor::scriptsWait() {
    if (const auto now = std::chrono::steady_clock::now(); now - trustSeen_ > std::chrono::seconds(1)) {
        trustSeen_ = now;
        trustWaits_ = (project_ && !scriptTrust::allows(trustedFolders_, project_.path("x"))) || !untrustedFolders().empty();
    }
    return trustWaits_;
}

void Editor::drawTrustPrompt() {
    if (askTrust_.empty()) return;
    const char* const id = "Run scripts?";
    if (!ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) return;
    ImGui::TextUnformatted(trustOnly_ ? "May the scripts of this folder run, also those that you or an agent add later?" : "This scene has scripts from a folder that you have not used before:");
    for (const std::string& folder : askTrust_) ImGui::BulletText("%s", folder.c_str());
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ImGui::TextDisabled("Scripts are programs. They can read, change and delete your files, and use the\ninternet. Only run them if you trust whoever made them.");
    ImGui::Dummy(ImVec2(0, ui::px(6)));
    const ImVec2 size(ui::px(170), ui::px(30));
    bool         done = false, play = false;
    if (!trustOnly_) {
        if (ImGui::Button("Play without scripts", size)) done = play = true;
        ImGui::SameLine();
    }
    if (ImGui::Button(trustOnly_ ? "Allow" : "Trust and play", size)) {
        trustFolders(askTrust_);
        trustSeen_ = {};
        done       = true;
        play       = !trustOnly_;
    }
    ImGui::SetItemTooltip("Remembered for all scripts in the folder and beneath it");
    ImGui::SameLine();
    if (ImGui::Button("Cancel", size) || ImGui::IsKeyPressed(ImGuiKey_Escape, false)) done = true;
    if (done) {
        askTrust_.clear();
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    if (play) startPlaying();
}

// ---- Files ----

// `changed`: files in the asset folder. Those elsewhere are looked at here.
void Editor::updateScripts(const std::vector<std::string>& changed) {
    std::vector<std::string> now;
    for (const std::string& path : changed) if (isScriptFile(path)) now.push_back(path);
    if (const double time = ImGui::GetTime(); time >= nextScriptCheck_) {
        nextScriptCheck_ = time + 1.0;
        std::map<std::string, files::Stamp> stamps;
        for (const auto [e, scripts] : scene_.registry().view<const Scripts>().each()) {
            for (const ScriptFile& f : scripts.files) {
                if (f.path.empty() || stamps.count(f.path) || within(f.path, assets_->folder())) continue;
                stamps[f.path] = files::stamp(f.path);
                if (const auto old = scriptStamps_.find(f.path); old != scriptStamps_.end() && !(old->second == stamps[f.path])) now.push_back(f.path);
            }
        }
        scriptStamps_ = std::move(stamps);
    }
    if (!now.empty()) {
        for (const std::string& path : now) scripting::forget(path);
        std::string error;
        const bool  drawn = graph_.shown && now.size() == 1 && now[0] == graph_.path();  // says itself what is wrong
        for (const std::string& path : now) if (const std::string& e = scripting::describe(path).error; !e.empty() && e.find("no class") == std::string::npos) error = files::fileName(path) + ", " + e;
        if (runtime_ && runtime_->scripts()) runtime_->scripts()->reload();
        if (drawn) {}
        else if (!error.empty()) notify(error, true);
        else notify(now.size() == 1 ? "Reloaded " + files::fileName(now[0]) : "Reloaded " + std::to_string(now.size()) + " scripts");
    }

    // Errors should not go unnoticed only because the list of events is closed.
    if (!runtime_) {
        errorsSeen_ = 0;
        return;
    }
    const auto&    events = runtime_->events();
    const uint64_t count  = runtime_->eventCount();
    if (count == errorsSeen_) return;
    for (size_t i = events.size(), n = static_cast<size_t>(std::min<uint64_t>(count - std::min(errorsSeen_, count), events.size())); n > 0; --n) {
        const oryn::Event& e = events[--i];
        if (e.type != oryn::Event::Type::Error) continue;
        notify(e.text, true);
        break;
    }
    errorsSeen_ = count;
}

// So that code editors know the module oryn. Leaves files alone that are something else.
void Editor::writeScriptHints(const std::string& folder) const {
    const std::filesystem::path path = files::toPath(folder) / "oryn.pyi";
    const std::string           text = scripting::api();
    std::error_code             ec;
    if (std::filesystem::exists(path, ec)) {
        std::ifstream     in(path, std::ios::binary);
        const std::string old((std::istreambuf_iterator<char>(in)), {});
        if (old == text || old.substr(0, old.find('\n')) != text.substr(0, text.find('\n'))) return;
    }
    std::ofstream(path, std::ios::binary) << text;
}

void Editor::openScript(const std::string& path) {
    if (files::extension(path) == ".graph") return graph_.open(path);
    writeScriptHints(folderOf(path));
    if (!FileDialog::openTextEditor(window_.handle(), path)) notify("No program was found to edit " + files::fileName(path) + " with", true);
}

bool Editor::addScript(entt::entity e, const std::string& requested) {
    const std::string            path = files::normalized(requested), name = files::fileName(path);
    const scripting::ScriptInfo& info = scripting::describe(path);
    if (!info.error.empty() && info.error.find("no class") != std::string::npos) {
        notify(name + " cannot be used: " + info.error, true);
        return false;
    }
    Scripts& scripts = scene_.registry().get_or_emplace<Scripts>(e);
    if (std::any_of(scripts.files.begin(), scripts.files.end(), [&](const ScriptFile& f) { return f.path == path; })) {
        notify(scene_.name(e) + " already runs " + name);
        return true;
    }
    scripts.files.push_back({path, {}});
    notify(scene_.name(e) + " now runs " + name);
    return true;
}

std::string Editor::createScript(std::string name) {
    if (!isScriptFile(name)) name += ".py";
    const std::string folder = files::normalized(assets_->folder() + "/scripts"), path = files::normalized(folder + "/" + name);
    std::error_code   ec;
    if (std::filesystem::exists(files::toPath(path), ec)) return notify(name + " exists already", true), "";
    std::filesystem::create_directories(files::toPath(folder), ec);
    std::ofstream out(files::toPath(path), std::ios::binary);
    out << scripting::starter(name);
    if (!out.flush()) return notify("The script could not be written to " + folder, true), "";
    out.close();
    scripting::forget(path);
    return path;
}

GraphWindow::Host Editor::graphHost() {
    GraphWindow::Host h;
    h.notify  = [this](const std::string& text, bool problem) { notify(text, problem); };
    h.changed = [](const std::string& path) { scripting::forget(path); };
    h.create  = [this](const std::string& name) { return createScript(name); };
    h.user    = [this] { return playing() || scene_.selected == entt::null ? "" : scene_.name(scene_.selected); };
    h.use     = [this](const std::string& path) { if (!playing() && scene_.selected != entt::null) changeSelected([&] { addScript(scene_.selected, path); }); };
    h.run     = [this](const std::string& path) {
        GraphWindow::Run r;
        scripting::follow(path);
        r.game = !path.empty() && runtime_;
        if (!r.game) return r;
        // Of the selected object, if it has this script.
        const Scripts* const own = scene_.selected == entt::null ? nullptr : scene_.find<Scripts>(scene_.selected);
        const bool           its = own && std::ranges::any_of(own->files, [&](const ScriptFile& f) { return f.path == path; });
        r.done                   = scripting::followed(its ? scene_.id(scene_.selected) : 0);
        r.now                    = runtime_->game().time();
        if (const entt::entity e = r.done.entity ? scene_.findById(r.done.entity) : entt::entity{entt::null}; e != entt::null) r.object = scene_.name(e);
        return r;
    };
    h.names   = [this](GraphWindow::Names what) {
        std::vector<std::string> list;
        if (what == GraphWindow::Names::Entities) for (const entt::entity e : scene_.entities()) list.push_back(scene_.name(e));
        else if (what == GraphWindow::Names::Actions) for (const InputAction& a : scene_.environment.input.actions) list.push_back(a.name);
        else for (const AssetInfo& a : assets_->assets()) {
            const bool fits = what == GraphWindow::Names::Graphs ? files::extension(a.path) == ".graph" : what == GraphWindow::Names::Prefabs ? a.type == AssetType::Prefab : a.type == AssetType::Sound;
            if (fits) list.push_back(a.path);
        }
        return list;
    };
    return h;
}

// ---- Inspector ----

void Editor::drawScripts(entt::entity e) {
    Scripts&    scripts = *scene_.find<Scripts>(e);
    const float height = ImGui::GetFrameHeight(), gap = ui::px(4);
    const auto  status  = runtime_ && runtime_->scripts() ? runtime_->scripts()->status() : std::vector<ScriptRunner::Status>{};
    int         removed = -1;
    for (size_t i = 0; i < scripts.files.size(); ++i) {
        ScriptFile&                  file = scripts.files[i];
        const scripting::ScriptInfo& info = scripting::describe(file.path);
        ImGui::PushID(static_cast<int>(i));
        const float width = ImGui::GetContentRegionAvail().x;
        if (ImGui::Button((files::fileName(file.path) + "###open").c_str(), ImVec2(width - height - gap, 0))) openScript(file.path);
        ImGui::SetItemTooltip("%s%s\nClick to edit", info.description.empty() ? "" : (info.description + "\n").c_str(), file.path.c_str());
        ImGui::SameLine(0.0f, gap);
        if (ui::iconButton("##remove", ui::Icon::Trash, nullptr, ImVec2(height, height), false, ui::color::kTextDim)) removed = static_cast<int>(i);
        ImGui::SetItemTooltip("Remove this script from the object. The file stays");

        if (!info.error.empty()) errorText(info.error);
        for (const ScriptRunner::Status& s : status) {
            if (s.entity != scene_.id(e) || s.path != file.path || s.error.empty()) continue;
            errorText(s.error);
            ImGui::SetItemTooltip("%s", s.details.c_str());
        }
        for (const scripting::Property& p : info.properties) {
            ImGui::PushID(p.name.c_str());
            const auto  given = file.values.find(p.name);
            const bool  own   = given != file.values.end() && p.fits(given->second);
            ScriptValue value = own ? given->second : p.value;
            ui::propertyLabel(readable(p.name).c_str());
            if (!p.hint.empty() && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", p.hint.c_str());
            const float  start = ImGui::GetCursorPosX(), space = ImGui::GetContentRegionAvail().x - (own ? height + gap : 0.0f);
            const ImVec2 button(height, height);
            const auto edit = [&](ScriptValue& value, float space) {
            ImGui::SetNextItemWidth(space);
            bool changed = false;
            if (bool* b = std::get_if<bool>(&value)) {
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
                changed = ImGui::Checkbox("##value", b);
                ImGui::PopStyleVar();
            } else if (double* d = std::get_if<double>(&value)) {
                const float speed = static_cast<float>(std::max(std::abs(*d) * 0.01, p.integer ? 0.1 : 0.005));
                if (p.integer) {
                    int n   = static_cast<int>(std::clamp(*d, -2e9, 2e9));
                    changed = ImGui::DragInt("##value", &n, speed);
                    *d      = n;
                } else changed = ImGui::DragScalar("##value", ImGuiDataType_Double, d, speed, nullptr, nullptr, "%.3g");
            } else if (std::string* s = std::get_if<std::string>(&value); s && !p.options.empty()) {
                changed = forms::chooseName("##value", *s, p.options, [](const std::string& x) { return x; }, nullptr);
            } else if (s) changed = ImGui::InputText("##value", s);
            else if (glm::vec3* v = std::get_if<glm::vec3>(&value)) {
                const glm::vec3 before = *v;
                ImGui::BeginGroup();
                ImGui::PushItemWidth(space);
                changed = ImGui::DragFloat3("##value", &v->x, 0.02f, 0.0f, 0.0f, "%.2f") || *v != before;
                ImGui::PopItemWidth();
                ImGui::EndGroup();
            } else if (EntityRef* ref = std::get_if<EntityRef>(&value)) {
                const entt::entity target = ref->id ? scene_.findById(ref->id) : entt::entity{entt::null};
                if (ImGui::BeginCombo("##value", target == entt::null ? "None" : scene_.name(target).c_str())) {
                    auto choose = [&](uint32_t id) { ref->id = id; changed = true; };
                    if (ImGui::Selectable("None", target == entt::null)) choose(0);
                    for (const entt::entity other : scene_.entities()) {
                        ImGui::PushID(static_cast<int>(scene_.id(other)));
                        if (ImGui::Selectable(scene_.name(other).c_str(), other == target)) choose(scene_.id(other));
                        ImGui::PopID();
                    }
                    ImGui::EndCombo();
                }
            }
            return changed;
            };
            bool changed = false;
            if (ScriptList* list = std::get_if<ScriptList>(&value)) {
                int gone = -1, from = -1, to = -1;
                const float number = ui::px(26);
                ImGui::BeginGroup();
                for (size_t k = 0; k < list->items.size(); ++k) {
                    ImGui::PushID(static_cast<int>(k));
                    if (k) ImGui::SetCursorPosX(start);
                    ImGui::Button(std::to_string(k + 1).c_str(), ImVec2(number, height));
                    ImGui::SetItemTooltip("Drag to another place in the list");
                    if (ImGui::BeginDragDropSource()) {
                        const int at = static_cast<int>(k);
                        ImGui::SetDragDropPayload("LIST_ITEM", &at, sizeof at);
                        ImGui::Text("%s %d", readable(p.name).c_str(), at + 1);
                        ImGui::EndDragDropSource();
                    }
                    if (ImGui::BeginDragDropTarget()) {
                        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("LIST_ITEM")) from = *static_cast<const int*>(payload->Data), to = static_cast<int>(k);
                        ImGui::EndDragDropTarget();
                    }
                    ImGui::SameLine(0.0f, gap);
                    ScriptValue one = toValue(list->items[k]);
                    if (edit(one, space - number - height - gap * 2.0f)) {
                        changed = true;
                        std::visit([&](const auto& v) { if constexpr (!std::is_same_v<std::decay_t<decltype(v)>, ScriptList>) list->items[k] = v; }, one);
                    }
                    ImGui::SameLine(0.0f, gap);
                    if (ui::iconButton("##take", ui::Icon::Trash, nullptr, button, false, ui::color::kTextDim)) gone = static_cast<int>(k);
                    ImGui::PopID();
                }
                if (!list->items.empty()) ImGui::SetCursorPosX(start);
                if (ImGui::Button("Add", ImVec2(space, 0))) {
                    list->items.push_back(std::holds_alternative<EntityRef>(p.item) || list->items.empty() ? p.item : list->items.back());
                    changed = true;
                }
                ImGui::EndGroup();
                if (gone >= 0) list->items.erase(list->items.begin() + gone), changed = true;
                else if (from >= 0 && from != to && from < static_cast<int>(list->items.size())) {
                    const ScriptItem moved = list->items[static_cast<size_t>(from)];
                    list->items.erase(list->items.begin() + from);
                    list->items.insert(list->items.begin() + to, moved);
                    changed = true;
                }
            } else changed = edit(value, space);
            if (!p.hint.empty()) ImGui::SetItemTooltip("%s", p.hint.c_str());
            if (own) {
                ImGui::SameLine(start + space + gap);
                if (ui::iconButton("##default", ui::Icon::Reset, nullptr, button, false, ui::color::kTextDim)) file.values.erase(p.name);
                else if (changed) file.values[p.name] = value;
                ImGui::SetItemTooltip("Back to the value in the script");
            } else if (changed) file.values[p.name] = value;
            ImGui::PopID();
        }
        ImGui::Dummy(ImVec2(0, ui::px(4)));
        ImGui::PopID();
    }
    if (removed >= 0) scripts.files.erase(scripts.files.begin() + removed);

    const float half = std::floor((ImGui::GetContentRegionAvail().x - gap) * 0.5f);
    if (ImGui::Button("Add script...", ImVec2(half, 0))) ImGui::OpenPopup("scripts");
    ImGui::SetItemTooltip("Click to choose a script, or drop one here");
    std::string chosen;
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
            chosen = static_cast<const char*>(payload->Data);
            if (!isScriptFile(chosen)) {
                notify("This is not a script", true);
                chosen.clear();
            }
        }
        ImGui::EndDragDropTarget();
    }
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Button("New script...", ImVec2(-FLT_MIN, 0))) {
        newScript_.clear();
        ImGui::OpenPopup("new");
    }
    if (ImGui::BeginPopup("scripts")) {
        if (ImGui::Selectable("Browse...")) chosen = FileDialog::open(window_.handle(), FileDialog::Type::Script);
        ImGui::Separator();
        if (ImGui::BeginChild("##list", ImVec2(ui::px(280), ui::px(200)))) {
            for (const AssetInfo& a : assets_->assets()) {
                if (a.type != AssetType::Script || !ImGui::Selectable(a.name.c_str())) continue;
                chosen = a.path;
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("new")) {
        ImGui::TextUnformatted("Name of the script");
        const bool first = ImGui::IsWindowAppearing();
        if (first) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(ui::px(200));
        const bool enter = ImGui::InputTextWithHint("##name", "my_script", &newScript_, ImGuiInputTextFlags_EnterReturnsTrue);
        const bool valid = !newScript_.empty() && std::all_of(newScript_.begin(), newScript_.end(), [](unsigned char c) { return std::isalnum(c) || c == '_'; }) &&
                           !std::isdigit(static_cast<unsigned char>(newScript_[0]));
        ImGui::SameLine();
        ImGui::BeginDisabled(!valid);
        const bool create = ImGui::Button("Create");
        ImGui::EndDisabled();
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::Checkbox("As a graph", &newGraph_);
        ImGui::PopStyleVar();
        ImGui::SetItemTooltip("Drawn with nodes and lines, instead of written in Python");
        ImGui::TextDisabled("%s", valid || newScript_.empty() ? "Made in the folder scripts of the assets" : "Use letters, digits and _ only");
        if (valid && (enter || create)) {
            if (const std::string path = createScript(newScript_ + (newGraph_ ? ".graph" : ".py")); !path.empty()) addScript(e, path), openScript(path);
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
    if (!chosen.empty()) addScript(e, chosen);
}
