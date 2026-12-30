// The parts of the editor that deal with assets: the browser, importing, drag and drop, and texture slots.
#include "editor/Editor.h"

#include "animation/Animation.h"
#include "assets/FontFile.h"
#include "assets/ModelImporter.h"
#include "assets/Sound.h"
#include "assets/TextureCache.h"
#include "audio/SoundLibrary.h"
#include "build/TextureCompressor.h"
#include "core/FileDialog.h"
#include "core/Window.h"
#include "editor/EditorLog.h"
#include "editor/Theme.h"
#include "editor/ThumbnailAtlas.h"
#include "project/Moves.h"
#include "render/MeshLibrary.h"
#include "scene/Materials.h"
#include "scene/ModelParts.h"
#include "scene/Decals.h"
#include "scene/Prefabs.h"
#include "render/SkyLibrary.h"
#include "render/TextureLibrary.h"
#include "script/Scripting.h"
#include "ui/Font.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <fstream>

#ifndef ASSET_DIR
#define ASSET_DIR "assets"
#endif

namespace {

std::filesystem::path assetSettings() { return files::settingsFile("editor_assets.json"); }
const char* const kPayload      = "ASSET_PATH";

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string details(const AssetInfo& a) {
    char buffer[160];
    if (a.type == AssetType::Sound) {
        std::snprintf(buffer, sizeof(buffer), "%.2f s, %s, %.1f kHz\nLoudest %.0f dB, on average %.0f dB", double(a.preview.seconds),
                      a.preview.channels == 1 ? "mono" : a.preview.channels == 2 ? "stereo" : "surround", a.preview.sampleRate / 1000.0, double(a.preview.peakDb), double(a.preview.averageDb));
        return buffer;
    }
    if (a.preview.onlyClips()) return "Animations for models with the same bones";
    if (a.type == AssetType::Script) {
        const scripting::ScriptInfo& info = scripting::describe(a.path);
        return !info.error.empty() ? info.error : info.description.empty() ? "Script" : info.description;
    }
    if (a.type == AssetType::Prefab) {
        std::string about = "Prefab of " + std::to_string(a.preview.entities) + (a.preview.entities == 1 ? " entity" : " entities");
        if (!a.preview.visible()) return about;
        const glm::vec3& s = a.preview.size;
        std::snprintf(buffer, sizeof(buffer), ", %u triangles\n%.3g x %.3g x %.3g m", a.preview.triangles, double(s.x), double(s.y), double(s.z));
        return about + buffer;
    }
    if (a.type == AssetType::Font) return "Font for menus and displays";
    if (a.type == AssetType::Material) return a.preview.textures == 0 ? "Material without textures" : "Material with " + std::to_string(a.preview.textures) + (a.preview.textures == 1 ? " texture" : " textures");
    if (a.type == AssetType::Texture) {
        std::snprintf(buffer, sizeof(buffer), "%d x %d pixels", a.preview.width, a.preview.height);
    } else {
        const glm::vec3& s = a.preview.size;
        std::snprintf(buffer, sizeof(buffer), "%u triangles, %d material%s, %d texture%s\n%.3g x %.3g x %.3g m", a.preview.triangles, a.preview.materials,
                      a.preview.materials == 1 ? "" : "s", a.preview.textures, a.preview.textures == 1 ? "" : "s", double(s.x), double(s.y), double(s.z));
    }
    return buffer;
}

}  // namespace

// ---------------------------------------------------------------------------
// Asset folder
// ---------------------------------------------------------------------------

std::string Editor::defaultAssetFolder() {
    std::string folder = ASSET_DIR;
    try {
        std::error_code ec;
        if (std::filesystem::exists(assetSettings(), ec)) {
            std::ifstream in(assetSettings(), std::ios::binary);
            folder = nlohmann::json::parse(in).at("folder").get<std::string>();
        }
    } catch (const std::exception&) {
        notify("The asset folder setting could not be read; using the default", true);
    }
    return folder;
}

void Editor::initAssets() {
    assets_     = std::make_unique<AssetDatabase>(defaultAssetFolder(), files::toUtf8(files::settingsFile("editor_cache")));
    thumbnails_ = std::make_unique<ThumbnailAtlas>(ctx_);
    if (ctx_.bc7Supported) texturecache::open(files::toUtf8(files::settingsFile("editor_cache") / "textures"));
    if (texturecache::isOpen()) compressor_ = std::make_unique<TextureCompressor>();
}

bool Editor::setAssetFolder(const std::string& path, std::string& message) {
    const std::string full = files::normalized(path);
    std::error_code   ec;
    if (!std::filesystem::is_directory(files::toPath(full), ec)) {
        message = "the folder does not exist: " + full;
        return false;
    }
    if (project_) {
        Project p = project_;
        p.assets  = p.relative(full);
        if (p.assets.empty() || p.assets == ".") {
            message = "the assets of a project have to be in a folder inside of it, so that they move along with it";
            return false;
        }
        return changeProject(p, message);
    }
    assets_->setFolder(full);
    std::ofstream out(assetSettings(), std::ios::binary);
    out << nlohmann::json{{"folder", full}}.dump(2) << '\n';
    if (!out.flush()) notify("The asset folder could not be remembered", true);
    return true;
}

bool Editor::moveAsset(const std::string& from, const std::string& to, bool onlyLook, moves::Plan& plan, std::string& message) {
    if (playing()) return message = "stop the game first", false;
    commitEdit();
    if (!onlyLook) saveTest();
    try {
        plan = moves::plan(project_, from, to);
        const bool scene = files::extension(plan.moved.from) == ".scene";
        if (!scene && !scenePath_.empty() && plan.moved.within(files::normalized(scenePath_))) throw std::runtime_error("the open scene is in this folder");
        if (onlyLook) return true;
        moves::perform(plan);
    } catch (const std::exception& e) {
        message = e.what();
        return false;
    }
    assets_->moved(plan.moved);
    moves::inMemory(plan.moved);
    history_.moved(scene_, plan.moved, &savedState_);
    listenPath_ = plan.moved.of(listenPath_);
    graph_.moved(plan.moved);
    if (!openTest_.empty()) savedTest_ = test_, openTest(std::string(openTest_));
    if (files::extension(plan.moved.from) == ".scene") {
        if (!scenePath_.empty()) scenePath_ = plan.moved.of(files::normalized(scenePath_));
        for (RecentProject& r : recents_) for (std::string& s : r.scenes) s = plan.moved.of(s);
        saveRecents();
    }
    std::string problem;
    if (!(plan.project == project_) && !changeProject(plan.project, problem)) plan.notes.push_back("the project file could not be saved: " + problem);
    return true;
}

void Editor::askWhereTo(const std::string& path) {
    if (files::extension(path) == ".scene") {
        moving_   = project_.relative(path);
        movingTo_ = files::toUtf8(files::toPath(path).stem());
        movingProblem_.clear();
        return;
    }
    moving_ = files::toUtf8(files::toPath(path).lexically_relative(files::toPath(assets_->folder())));
    std::ranges::replace(moving_, '\\', '/');
    movingTo_ = moving_;
    movingProblem_.clear();
}

void Editor::drawMoving() {
    if (moving_.empty()) return;
    const bool        scene  = files::extension(moving_) == ".scene";
    const char* const kTitle = scene ? "Rename Scene" : "Rename or Move";
    if (!ImGui::IsPopupOpen(kTitle)) ImGui::OpenPopup(kTitle);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ui::px(460), 0));
    bool open = true;
    if (ImGui::BeginPopupModal(kTitle, &open, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoSavedSettings)) {
        if (scene) ImGui::TextWrapped("The project, game tests, graphs and properties of scripts that name %s will use the new name. Lines of Python that name it are listed afterwards.", moving_.c_str());
        else ImGui::TextWrapped("Everything in the project that uses %s will use it under its new name. Put a folder and / in front of the name to move it there.", moving_.c_str());
        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        ImGui::SetNextItemWidth(-1);
        bool go = ImGui::InputText("##to", &movingTo_, ImGuiInputTextFlags_EnterReturnsTrue);
        if (!movingProblem_.empty()) {
            ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kDanger);
            ImGui::TextWrapped("%s", movingProblem_.c_str());
            ImGui::PopStyleColor();
        }
        const float width = (ImGui::GetContentRegionAvail().x - ui::px(8)) * 0.5f;
        go |= ImGui::Button(scene ? "Rename" : "Move", ImVec2(width, ui::px(30)));
        ImGui::SameLine(0.0f, ui::px(8));
        if (ImGui::Button("Cancel", ImVec2(width, ui::px(30))) || ImGui::IsKeyPressed(ImGuiKey_Escape)) open = false;
        if (go && open) {
            moves::Plan plan;
            movingProblem_.clear();
            if (moveAsset(moving_, movingTo_, false, plan, movingProblem_)) {
                open = false;
                const size_t n = plan.corrected.size();
                std::string  said = (scene ? "Renamed to " : "Moved ") + files::fileName(plan.moved.to) + (n ? "; " + std::to_string(n) + (n == 1 ? " file that uses it was corrected" : " files that use it were corrected") : "");
                if (!plan.notes.empty()) said += ". " + plan.notes[0];
                if (plan.notes.size() > 1) {
                    said += ". " + std::to_string(plan.notes.size() - 1) + " more in View > Error Log";
                    for (const std::string& note : plan.notes) editorLog::write(note);
                }
                notify(said, !plan.notes.empty());
            }
        }
        if (!open) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (!open) moving_.clear();
}

std::string Editor::playerModel() const {
    const std::string path = files::normalized(std::string(ASSET_DIR) + "/characters/mannequin.glb");
    std::error_code   ec;
    if (!std::filesystem::exists(files::toPath(path), ec)) return "";
    if (!project_) return path;
    // A project gets a copy, so that it has everything that it needs.
    const std::filesystem::path from = files::toPath(path).parent_path(), to = files::toPath(project_.path(project_.assets)) / "characters";
    const std::string           own  = files::normalized(files::toUtf8(to / "mannequin.glb"));
    if (std::filesystem::exists(files::toPath(own), ec)) return own;
    std::filesystem::create_directories(to, ec);
    std::filesystem::copy_file(from / "mannequin_license.txt", to / "mannequin_license.txt", std::filesystem::copy_options::skip_existing, ec);
    return std::filesystem::copy_file(from / "mannequin.glb", files::toPath(own), ec) ? own : path;
}

// Picks up finished previews, and imports assets again that were changed by another program.
void Editor::updateAssets() {
    if (compressor_) compressor_->update();
    std::vector<std::string> changed = assets_->update();
    if (!playing() && !changedPrefabs_.empty()) {
        changed.insert(changed.end(), changedPrefabs_.begin(), changedPrefabs_.end());
        changedPrefabs_.clear();
    }
    updateScripts(changed);
    if (changed.empty()) return;
    std::string              error;
    std::vector<std::string> updated = MeshLibrary::reload(changed, error);
    for (const std::string& path : changed) {
        if (prefabs::isPrefabFile(path)) {
            // Not during a game: its entities are no longer those of the scene.
            if (playing()) changedPrefabs_.insert(path);
            else if (prefabs::reload(scene_, path, error)) updated.push_back(files::fileName(path));
            continue;
        }
        if (materials::isMaterialFile(path)) {
            if (playing()) changedPrefabs_.insert(path);
            else if (materials::reload(scene_, path, error)) updated.push_back(files::fileName(path));
            continue;
        }
        if (isSoundFile(path)) {
            if (SoundLibrary::reload(path, error)) updated.push_back(files::fileName(path));
            continue;
        }
        if (isFontFile(path)) {
            if (font::reload(path, error)) updated.push_back(files::fileName(path));
            continue;
        }
        const int before = TextureLibrary::count();
        if (!isTextureFile(path)) continue;
        if (SkyLibrary::reload(path, error)) updated.push_back(files::fileName(path));
        for (int id = 0; id < before; ++id) {
            if (TextureLibrary::get(id).path != path) continue;
            if (TextureLibrary::reload(path, error)) updated.push_back(files::fileName(path));
            else error = files::fileName(path) + ": " + error;
            break;
        }
    }
    if (!error.empty()) notify("A changed file could not be reloaded. " + error, true);
    else if (!updated.empty()) notify(updated.size() == 1 ? "Reloaded " + updated[0] : "Reloaded " + std::to_string(updated.size()) + " assets");
}

// ---------------------------------------------------------------------------
// Adding assets to the scene
// ---------------------------------------------------------------------------

// Without a position, uses a free spot and points the camera at it.
bool Editor::addModelFile(const std::string& path, const glm::vec3* position) {
    std::string error;
    const int   id = MeshLibrary::load(path, error);
    if (id < 0) {
        std::string noClips;
        if (MeshLibrary::loadClips(path, noClips)) return addClipFile(scene_.selected, path);
        notify("Could not import " + files::fileName(path) + ": " + error, true);
        return false;
    }
    const MeshLibrary::Asset& asset = MeshLibrary::get(id);
    scene_.addModel(id, position ? *position : freeSpot(0.92f));
    if (!position) focusSelected();
    if (asset.notes.empty()) notify("Added " + files::fileName(path));
    else notify("Added " + files::fileName(path) + " - note: " + asset.notes[0] + (asset.notes.size() > 1 ? " (and more)" : ""));
    return true;
}

bool Editor::addModelParts(const std::string& path, const glm::vec3* position) {
    std::string        problem;
    const entt::entity top = modelparts::add(scene_, path, position ? *position : freeSpot(0.92f), problem);
    if (top == entt::null) {
        notify("Could not import " + files::fileName(path) + ": " + problem, true);
        return false;
    }
    if (!position) focusSelected();
    notify("Added " + files::fileName(path) + " as " + std::to_string(scene_.subtree(top).size()) + " objects" + (problem.empty() ? "" : " - note: " + problem));
    return true;
}

bool Editor::addClipFile(entt::entity e, const std::string& requested) {
    const std::string path = files::normalized(requested), name = files::fileName(path);
    const Rig* const  own  = e == entt::null ? nullptr : animation::rigOf(scene_.find<MeshRenderer>(e));
    std::string       error;
    if (!own) {
        notify(name + " has animations for other models. Select a model with bones first", true);
        return false;
    }
    if (!MeshLibrary::loadClips(path, error)) {
        notify("Could not use " + name + ": " + error, true);
        return false;
    }
    Animator&                      a     = scene_.registry().get_or_emplace<Animator>(e);
    const std::vector<std::string> old   = a.clipFiles;
    const int                      model = scene_.find<MeshRenderer>(e)->modelId;
    if (std::find(old.begin(), old.end(), path) != old.end()) {
        notify(scene_.name(e) + " already uses " + name);
        return true;
    }
    const size_t before = MeshLibrary::withClips(model, old)->rig.clips.size(), notes = MeshLibrary::withClips(model, old)->notes.size();
    a.clipFiles.push_back(path);
    const MeshLibrary::ClipSet& now = *MeshLibrary::withClips(model, a.clipFiles);
    const size_t                more = now.rig.clips.size() - before;
    const std::string           note = now.notes.size() > notes ? now.notes.back() : "";
    if (more == 0) {
        a.clipFiles = old;
        notify("Could not use " + name + ": " + note, true);
        return false;
    }
    notify(scene_.name(e) + " has " + std::to_string(more) + (more == 1 ? " more animation" : " more animations") + (note.empty() ? "" : " - note: " + note));
    return true;
}

bool Editor::applyTexture(entt::entity entity, TextureSlot slot, const std::string& path) {
    const Surface* current = scene_.find<Surface>(entity);
    Surface        surface = current ? *current : defaultSurface(scene_.find<MeshRenderer>(entity));
    std::string    error;
    if (!assignTexture(surface, slot, path, error)) {
        notify("Could not load " + files::fileName(path) + ": " + error, true);
        return false;
    }
    scene_.registry().emplace_or_replace<Surface>(entity, surface);
    notify(files::fileName(path) + " is now the " + textureSlotName(slot) + " texture of " + scene_.name(entity));
    return true;
}

bool Editor::applyMaterial(entt::entity e, const std::string& path) {
    const Surface* current = scene_.find<Surface>(e);
    Surface        surface = current ? *current : defaultSurface(scene_.find<MeshRenderer>(e));
    std::string    problem;
    if (!materials::use(surface, path, problem)) {
        notify(problem, true);
        return false;
    }
    scene_.registry().emplace_or_replace<Surface>(e, surface);
    if (!problem.empty()) notify(problem, true);
    else notify(scene_.name(e) + " is made of " + files::fileName(path) + " now");
    return true;
}

void Editor::makeMaterial(entt::entity e) {
    std::string name = scene_.name(e);
    for (char& c : name) if (std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos || static_cast<unsigned char>(c) < 32) c = '_';
    if (name.empty()) name = "Material";
    const std::string folder = files::normalized(assets_->folder() + "/materials") + "/";
    std::string       path   = folder + name + materials::kExtension;
    std::error_code   ec;
    for (int i = 2; std::filesystem::exists(files::toPath(path), ec); ++i) path = folder + name + " " + std::to_string(i) + materials::kExtension;
    std::string problem;
    if (!materials::save(scene_, path, *scene_.find<Surface>(e), problem)) return notify("The material could not be saved: " + problem, true);
    if (materials::use(*scene_.find<Surface>(e), path, problem)) notify("Saved as materials/" + files::fileName(path) + " among the assets");
}

// While something is dragged, the others follow already; the file is written once it is finished.
void Editor::commitChanges(bool agent) {
    if (playing()) return;
    const auto follow = [&] { materials::follow(scene_, scene_.selectedId()); };
    if (std::exchange(materialSteps_, history_.steps()) != history_.steps()) follow();
    history_.commit(scene_, agent, follow);
    std::string problem;
    if (!materials::write(problem)) notify("A material could not be saved: " + problem, true);
}

// Whether the object shares its material with others.
void Editor::drawMaterialFile(entt::entity e, Surface& s) {
    if (s.imported) return;
    ui::propertyLabel("File");
    const float  height = ImGui::GetFrameHeight(), inset = ui::px(3);
    const bool   used = !s.file.empty(), missing = used && !materials::find(s.file);
    const ImVec2 p = ImGui::GetCursorScreenPos(), size(ImGui::GetContentRegionAvail().x, height);
    if (ImGui::Button("##materialFile", size)) ImGui::OpenPopup("materials");
    const AssetInfo* info = used ? assets_->find(s.file) : nullptr;
    if (info) drawAssetThumbnail(*info, ImVec2(p.x + inset, p.y + inset), height - 2 * inset);
    const std::string text  = used ? files::fileName(s.file) : "Only this object";
    const float       right = p.x + size.x - ui::px(6);
    ImGui::PushStyleColor(ImGuiCol_Text, missing ? ui::color::kDanger : used ? ui::color::kText : ui::color::kTextDim);
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), ImVec2(p.x + (info ? height + inset : ui::px(8)), p.y + ImGui::GetStyle().FramePadding.y), ImVec2(right, p.y + height), right, right, text.c_str(), nullptr, nullptr);
    ImGui::PopStyleColor();
    if (used) ImGui::SetItemTooltip("%s%s\nChanges reach everything that uses this material, in all scenes, and are saved in its file at once", missing ? "Missing: " : "", s.file.c_str());
    else ImGui::SetItemTooltip("Click to share a material with other objects, or drop one here");
    std::string chosen;
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kPayload)) {
            chosen = static_cast<const char*>(payload->Data);
            if (!materials::isMaterialFile(chosen)) {
                notify("This is not a material", true);
                chosen.clear();
            }
        }
        ImGui::EndDragDropTarget();
    }
    bool make = false;
    if (ImGui::BeginPopup("materials")) {
        if (ImGui::Selectable("Only this object", !used)) s.file.clear();
        if (ImGui::Selectable("Save as a new material")) make = true;
        ImGui::Separator();
        if (ImGui::BeginChild("##list", ImVec2(ui::px(280), ui::px(240)))) {
            bool any = false;
            for (const AssetInfo& a : assets_->assets()) {
                if (a.type != AssetType::Material) continue;
                any = true;
                ImGui::PushID(a.path.c_str());
                const ImVec2 at  = ImGui::GetCursorScreenPos();
                const float  row = ui::px(28);
                if (ImGui::Selectable("##material", a.path == s.file, 0, ImVec2(0, row))) {
                    chosen = a.path;
                    ImGui::CloseCurrentPopup();
                }
                if (ImGui::IsItemVisible()) {
                    drawAssetThumbnail(a, ImVec2(at.x + inset, at.y + inset), row - 2 * inset);
                    ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + row + inset, std::round(at.y + (row - ImGui::GetFontSize()) * 0.5f)), ui::color::kText, a.name.c_str());
                }
                ImGui::PopID();
            }
            if (!any) ImGui::TextDisabled("No materials yet");
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
    if (used) {
        const int others = materials::users(scene_, s.file) - 1;
        ui::propertyLabel("");
        if (missing) ImGui::TextDisabled("The file is missing");
        else ImGui::TextDisabled(others == 0 ? "No other object in this scene" : others == 1 ? "Shared with 1 other object" : "Shared with %d other objects", others);
    }
    if (make) makeMaterial(e);
    if (!chosen.empty()) applyMaterial(e, chosen);
}

void Editor::importModel() {
    const std::string path = FileDialog::open(window_.handle(), FileDialog::Type::Model);
    if (!path.empty()) addModelFile(path, nullptr);
}

// The surface under the pointer, or else the ground.
glm::vec3 Editor::dropPoint(const glm::vec2& mouse) const {
    const ImGuiIO& io  = ImGui::GetIO();
    const Ray      ray = camera_.screenRay(mouse, {io.DisplaySize.x, io.DisplaySize.y});
    float          t   = 0.0f;
    glm::vec3      p(camera_.target.x, 0.0f, camera_.target.z);
    if (pickMesh(mouse, &t) != entt::null) p = ray.origin + ray.direction * t;
    else if (ray.direction.y < -1e-3f && ray.origin.y > 0.0f && ray.origin.y / -ray.direction.y < 200.0f) p = ray.origin + ray.direction * (ray.origin.y / -ray.direction.y);
    if (std::abs(p.y) < 0.02f) p.y = 0.0f;  // floors are drawn slightly below the grid
    return p;
}

void Editor::addDecal(const std::string& path, const glm::vec2* mouse) {
    const ImGuiIO&  io = ImGui::GetIO();
    const glm::vec2 middle(viewportPos_.x + viewportSize_.x * 0.5f, viewportPos_.y + viewportSize_.y * 0.5f), at = mouse ? *mouse : middle;
    // How a surface is turned follows from places right beside each other on it.
    entt::entity    on = entt::null;
    const auto      hit = [&](const glm::vec2& p, glm::vec3& point) {
        const Ray ray = camera_.screenRay(p, {io.DisplaySize.x, io.DisplaySize.y});
        float     t   = 0.0f;
        const entt::entity e = pickMesh(p, &t);
        point = ray.origin + ray.direction * t;
        return e;
    };
    glm::vec3 point = dropPoint(at), normal(0.0f, 1.0f, 0.0f), first;
    if (on = hit(at, first); on != entt::null) {
        point = first;
        const glm::vec3 eye = camera_.position();
        for (const float step : {1.0f, -1.0f}) {
            glm::vec3 a, b;
            if (hit(at + glm::vec2(step, 0), a) != on || hit(at + glm::vec2(0, step), b) != on) continue;
            const glm::vec3 n = glm::cross(a - first, b - first);
            if (glm::dot(n, n) < 1e-20f) continue;
            normal = glm::normalize(n);
            if (glm::dot(normal, eye - point) < 0.0f) normal = -normal;
            break;
        }
    }
    // On the ground, its top is away from the viewer.
    const glm::vec3    ahead = camera_.target - camera_.position();
    const glm::vec3    up    = std::abs(normal.y) > 0.9f ? glm::vec3(ahead.x, 0.0f, ahead.z) : glm::vec3(0.0f, 1.0f, 0.0f);
    std::string        error;
    const entt::entity e = decals::put(scene_, point, normal, up, on, path, 1.0f, error);
    if (e == entt::null) return notify("Could not load " + files::fileName(path) + ": " + error, true);
    scene_.selected = e;
    notify(path.empty() ? "Choose a picture as its color map" : files::fileName(path) + " is a decal" + (on == entt::null ? "" : " on " + scene_.name(on)) + " now");
}

void Editor::setSky(const std::string& path) {
    Environment& env = scene_.environment;
    std::string  error;
    const int    id = path.empty() ? -1 : SkyLibrary::load(path, error);
    if (!path.empty() && id < 0) return notify("Could not use " + files::fileName(path) + " as the sky: " + error, true);
    env.sky   = path.empty() ? "" : files::normalized(path);
    env.skyId = id;
}

void Editor::drawSkySlot() {
    Environment& env = scene_.environment;
    ui::propertyLabel("Day and night");
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::Checkbox("##dayNight", &env.dayNight);
    ImGui::PopStyleVar();
    ImGui::SetItemTooltip("A sky with sun, clouds, stars and moon by the time of day. It lights the scene\nand turns the sun, whose intensity and shadows stay as they are set above");
    if (env.dayNight) {
        ui::propertyLabel("Time");
        char clock[16];
        const int minutes = static_cast<int>(env.time * 60.0f + 0.5f) % 1440;
        std::snprintf(clock, sizeof(clock), "%d:%02d", minutes / 60, minutes % 60);
        ImGui::SliderFloat("##time", &env.time, 0.0f, 24.0f, clock, ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_NoRoundToFormat);
        ui::propertyLabel("Clouds");
        ImGui::SliderFloat("##clouds", &env.clouds, 0.0f, 1.0f, env.clouds > 0.0f ? "%.2f" : "None", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("They move with the wind and dim the sun if there are many");
        ui::propertyLabel("Day lasts");
        ImGui::DragFloat("##dayLength", &env.dayLength, 0.1f, 0.0f, 100000.0f, env.dayLength > 0.0f ? "%.1f min" : "Time stands still", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("How long 24 hours take while the game runs");
        ui::propertyLabel("Turned");
        ImGui::SliderFloat("##skyRotation", &env.skyRotation, -180.0f, 180.0f, "%.0f°");
        ImGui::SetItemTooltip("Without it, the sun rises along the red axis (X)");
        return;
    }
    ui::propertyLabel("Sky picture");
    const float  height = ImGui::GetFrameHeight(), gap = ui::px(4);
    const bool   used   = !env.sky.empty();
    std::string  chosen;
    if (ImGui::Button(((used ? files::fileName(env.sky) : "None") + "##sky").c_str(), ImVec2(ImGui::GetContentRegionAvail().x - (used ? height + gap : 0.0f), height))) ImGui::OpenPopup("skies");
    ImGui::SetItemTooltip("%s", used && env.skyId < 0 ? ("Missing: " + env.sky).c_str() : "A picture of all directions, twice as wide as high, best a .hdr file.\nIt is seen behind everything, lights the scene and is reflected. Click to choose, or drop one here");
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kPayload)) {
            chosen = static_cast<const char*>(payload->Data);
            if (!isTextureFile(chosen)) notify("This is not a picture", true), chosen.clear();
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopup("skies")) {
        if (ImGui::Selectable("Browse...")) chosen = FileDialog::open(window_.handle(), FileDialog::Type::Texture);
        ImGui::Separator();
        for (const AssetInfo& a : assets_->assets()) if (files::extension(a.path) == ".hdr" && ImGui::Selectable((a.name + "##" + a.path).c_str(), a.path == env.sky)) chosen = a.path;
        ImGui::EndPopup();
    }
    if (used) {
        ImGui::SameLine(0.0f, gap);
        if (ui::iconButton("##clearSky", ui::Icon::Trash, nullptr, ImVec2(height, height))) setSky("");
        ImGui::SetItemTooltip("Remove the sky");
    }
    if (!chosen.empty()) setSky(chosen);
    if (env.sky.empty()) return;
    ui::propertyLabel("Brightness");
    ImGui::SliderFloat("##skyBrightness", &env.skyBrightness, 0.0f, 4.0f, "%.2f");
    ui::propertyLabel("Turned");
    ImGui::SliderFloat("##skyRotation", &env.skyRotation, -180.0f, 180.0f, "%.0f°");
    ImGui::SetItemTooltip("To bring its sun to where the sun of the scene is");
}

void Editor::dropAsset(const std::string& path, const glm::vec2& mouse) {
    if (playing()) return notify("Stop the game before changing the scene", true);
    if (const AssetInfo* info = assets_->find(path); info && info->preview.onlyClips()) {
        const entt::entity entity = pickMesh(mouse, nullptr);
        if (entity != entt::null) scene_.selected = entity;
        addClipFile(entity, path);
    } else if (isModelFile(path)) {
        const glm::vec3 p = dropPoint(mouse);
        if (ImGui::GetIO().KeyCtrl && files::extension(path) != ".obj") addModelParts(path, &p);
        else addModelFile(path, &p);
    } else if (prefabs::isPrefabFile(path)) {
        const glm::vec3 p = dropPoint(mouse);
        placePrefab(path, &p);
    } else if (materials::isMaterialFile(path)) {
        const entt::entity entity = pickMesh(mouse, nullptr);
        if (entity == entt::null) return notify("Drop materials onto an object", true);
        scene_.selected = entity;
        applyMaterial(entity, path);
    } else if (isSoundFile(path)) {
        const glm::vec3 p = dropPoint(mouse);
        addSoundFile(path, &p);
    } else if (isScriptFile(path)) {
        const entt::entity entity = pickMesh(mouse, nullptr);
        if (entity == entt::null) return notify("Drop scripts onto an object", true);
        scene_.selected = entity;
        addScript(entity, path);
    } else if (isTextureFile(path) && ImGui::GetIO().KeyCtrl) {
        addDecal(path, &mouse);
    } else if (isTextureFile(path)) {
        const entt::entity entity = pickMesh(mouse, nullptr);
        if (entity == entt::null && files::extension(path) == ".hdr") return setSky(path);
        if (entity == entt::null) return notify("Drop textures onto an object", true);
        scene_.selected = entity;
        applyTexture(entity, guessTextureSlot(path), path);
    } else {
        notify("Only models (.glb, .gltf, .obj), textures (.png, .jpg, .webp, .tga, .bmp, .ktx2, .hdr), sounds (.wav, .ogg, .mp3, .flac) and scripts (.py, .graph) can be dropped here", true);
    }
}

// Assets dragged from the browser, and files dragged from other programs.
void Editor::handleDrops() {
    auto inside = [&](const glm::vec2& p) {
        return p.x >= viewportPos_.x && p.x < viewportPos_.x + viewportSize_.x && p.y >= viewportPos_.y && p.y < viewportPos_.y + viewportSize_.y;
    };

    glm::vec2 at;
    for (const std::string& path : window_.takeDroppedFiles(at)) {
        if (files::extension(path) == Project::kExtension) {
            request(FileAction::OpenProject, path);
            continue;
        }
        if (inside(at)) dropAsset(path, at);
        else if (!playing() && isModelFile(path)) addModelFile(path, nullptr);
        else if (!playing() && isSoundFile(path)) addSoundFile(path, nullptr);
        else notify("Drop textures and scripts onto an object in the viewport", true);
    }

    const ImGuiPayload* payload = ImGui::GetDragDropPayload();
    const glm::vec2     mouse(ImGui::GetIO().MousePos.x, ImGui::GetIO().MousePos.y);
    if (!payload || !payload->IsDataType(kPayload) || !inside(mouse)) return;
    const std::string path = static_cast<const char*>(payload->Data);
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) return dropAsset(path, mouse);
    if (playing()) return;

    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    dl->AddRect(ImVec2(viewportPos_.x, viewportPos_.y), ImVec2(viewportPos_.x + viewportSize_.x, viewportPos_.y + viewportSize_.y), ui::color::kAccent, 0.0f, 0, ui::px(2));
    const bool model = isModelFile(path) && files::extension(path) != ".obj";
    if (isTextureFile(path) || model) {
        const char* const text = model ? ImGui::GetIO().KeyCtrl ? "Each part of the model as an object" : "One object. With Ctrl: each part of the model as an object" : ImGui::GetIO().KeyCtrl ? "Puts a decal here" : "Texture of the whole object. With Ctrl: a decal at this place";
        const ImVec2      size = ImGui::CalcTextSize(text), at2(viewportPos_.x + (viewportSize_.x - size.x) * 0.5f, viewportPos_.y + viewportSize_.y - size.y - ui::px(16));
        dl->AddRectFilled(ImVec2(at2.x - ui::px(10), at2.y - ui::px(6)), ImVec2(at2.x + size.x + ui::px(10), at2.y + size.y + ui::px(6)), IM_COL32(20, 21, 25, 200), ui::px(6));
        dl->AddText(at2, ui::color::kText, text);
    }
    if (!isModelFile(path)) return;
    // The footprint the model will have.
    const AssetInfo* info   = assets_->find(path);
    const float      width  = info ? std::max(info->preview.size.x, info->preview.size.z) : 1.0f;
    const float      radius = 0.5f * (width >= 0.1f && width <= 20.0f ? width : 1.0f);
    const glm::vec3  center = dropPoint(mouse);
    constexpr int    kPoints = 48;
    ImVec2           ring[kPoints];
    for (int i = 0; i < kPoints; ++i) {
        const float a = 6.2831853f * float(i) / kPoints;
        glm::vec2   s;
        if (!projectToScreen(center + glm::vec3(std::cos(a) * radius, 0.0f, std::sin(a) * radius), s)) return;
        ring[i] = {s.x, s.y};
    }
    dl->AddPolyline(ring, kPoints, ui::color::kAccent, ImDrawFlags_Closed, ui::px(2));
}

// ---------------------------------------------------------------------------
// Panels
// ---------------------------------------------------------------------------

void Editor::drawAssets() {
    if (!showAssets_) return;
    if (!ImGui::Begin("Assets", &showAssets_)) return ImGui::End();

    ImGui::SetNextItemWidth(std::min(ui::px(200), ImGui::GetContentRegionAvail().x * 0.4f));
    ImGui::InputTextWithHint("##search", "Search", &assetSearch_);
    static const char* const kFilters[] = {"All", "Models", "Textures", "Sounds", "Scripts", "Prefabs", "Materials", "Fonts"};
    for (int i = 0; i < IM_ARRAYSIZE(kFilters); ++i) {
        ImGui::SameLine(0.0f, i ? ui::px(4) : ui::px(10));
        const bool active = assetFilter_ == i;
        if (active) {
            ImGui::PushStyleColor(ImGuiCol_Button, ui::color::kFrameActive);
            ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::color::kFrameActive);
        }
        if (ImGui::Button(kFilters[i])) assetFilter_ = i;
        if (active) ImGui::PopStyleColor(2);
    }
    ImGui::SameLine(0.0f, ui::px(10));
    if (ImGui::Button("Folder...")) {
        const std::string folder = FileDialog::pickFolder(window_.handle(), assets_->folder());
        std::string       error;
        if (!folder.empty() && !setAssetFolder(folder, error)) notify("Could not change the asset folder: " + error, true);
    }
    ImGui::SetItemTooltip("Choose the folder to look for assets in.\nNow: %s", assets_->folder().c_str());
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    if (const int pending = assets_->pending()) ImGui::TextDisabled("Making %d previews...", pending);
    else ImGui::TextDisabled("%s", assets_->truncated() ? "Too many files; only the first 20,000 are shown" : files::fileName(assets_->folder()).c_str());

    std::vector<const AssetInfo*> shown;
    const std::string             search = lower(assetSearch_);
    for (const AssetInfo& a : assets_->assets()) {
        if (assetFilter_ == 1 && a.type != AssetType::Model) continue;
        if (assetFilter_ == 2 && a.type != AssetType::Texture) continue;
        if (assetFilter_ == 3 && a.type != AssetType::Sound) continue;
        if (assetFilter_ == 4 && a.type != AssetType::Script) continue;
        if (assetFilter_ == 5 && a.type != AssetType::Prefab) continue;
        if (assetFilter_ == 6 && a.type != AssetType::Material) continue;
        if (assetFilter_ == 7 && a.type != AssetType::Font) continue;
        if (!search.empty() && lower(a.name).find(search) == std::string::npos) continue;
        shown.push_back(&a);
    }

    if (ImGui::BeginChild("##tiles")) {
        if (shown.empty() && assets_->scanned()) {
            if (assets_->assets().empty()) {
                ui::emptyState(ui::Icon::Import, "No assets yet", ("Put .glb, .gltf, .obj, image or sound files into " + assets_->folder() + "; they appear here by themselves.").c_str());
            } else {
                ui::emptyState(ui::Icon::Focus, "Nothing found", "No asset matches the search and filter.");
            }
        }
        const float  gap     = ui::px(6);
        const float  width   = ImGui::GetContentRegionAvail().x;
        const int    columns = std::max(1, static_cast<int>((width + gap) / (ui::px(92) + gap)));
        const ImVec2 size(std::floor((width - gap * float(columns - 1)) / float(columns)), ui::px(108));
        const int    rows = (static_cast<int>(shown.size()) + columns - 1) / columns;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, gap));
        ImGuiListClipper clipper;
        clipper.Begin(rows, size.y + gap);
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                for (int c = 0; c < columns && size_t(row * columns + c) < shown.size(); ++c) {
                    if (c) ImGui::SameLine();
                    drawAssetTile(*shown[size_t(row * columns + c)], size);
                }
            }
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();
    ImGui::End();
}

// For a part of a menu and everything in it.
void Editor::useFont(entt::entity e, const std::string& path) {
    std::string error;
    const int   id = font::load(path, error);
    if (!error.empty()) return notify("The font cannot be used: " + error, true);
    for (const entt::entity x : scene_.subtree(e)) if (UiElement* u = scene_.find<UiElement>(x)) u->font = path, u->fontId = id;
}

// Inspector row.
void Editor::chooseFont(UiElement& u) {
    ui::propertyLabel("Font");
    ImGui::SetNextItemWidth(-FLT_MIN);
    const std::string now = u.font.empty() ? "Roboto (built in)" : files::fileName(u.font) + (u.fontId < 0 ? " (missing)" : "");
    if (!ImGui::BeginCombo("##font", now.c_str())) return;
    std::string chosen;
    if (ImGui::Selectable("Roboto (built in)", u.font.empty())) u.font.clear(), u.fontId = 0;
    bool any = false;
    for (const AssetInfo& a : assets_->assets()) {
        if (a.type != AssetType::Font) continue;
        any = true;
        if (ImGui::Selectable(a.name.c_str(), a.path == u.font)) chosen = a.path;
    }
    if (!any) ImGui::TextDisabled("Put .ttf or .otf files into the asset folder");
    ImGui::EndCombo();
    if (chosen.empty()) return;
    std::string error;
    u.font   = chosen;
    u.fontId = font::load(chosen, error);
    if (!error.empty()) notify("The font cannot be used: " + error, true);
}

void Editor::drawAssetThumbnail(const AssetInfo& a, ImVec2 p, float size) {
    ImDrawList* dl = ImGui::GetWindowDrawList();
    if (a.type == AssetType::Script) {
        ui::drawIcon(dl, ui::Icon::Script, ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.4f, scripting::describe(a.path).error.empty() ? ui::color::kTextDim : ui::color::kDanger);
    } else if (a.type == AssetType::Prefab && !a.preview.visible()) {  // such as a light
        ui::drawIcon(dl, ui::Icon::Duplicate, ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.4f, a.state == AssetInfo::State::Failed ? ui::color::kDanger : ui::color::kAccent);
    } else if (a.preview.onlyClips()) {
        ui::drawIcon(dl, ui::Icon::Play, ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.4f, ui::color::kTextDim);
    } else if (const ThumbnailAtlas::Ref t = thumbnails_->get(a); t.texture) {
        dl->AddImageRounded(t.texture, p, ImVec2(p.x + size, p.y + size), t.uv0, t.uv1, IM_COL32_WHITE, ui::px(4));
    } else {
        ui::drawIcon(dl, a.type == AssetType::Model ? ui::Icon::Cube : a.type == AssetType::Sound ? ui::Icon::Sound : ui::Icon::Plane, ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.4f,
                     a.state == AssetInfo::State::Failed ? ui::color::kDanger : ui::color::kTextDim);
    }
}

void Editor::drawAssetTile(const AssetInfo& a, ImVec2 size) {
    ImGui::PushID(a.path.c_str());
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##tile", size);
    const bool  hovered = ImGui::IsItemHovered();
    ImDrawList* dl      = ImGui::GetWindowDrawList();
    const float pad = ui::px(5), caption = ui::px(20);
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), hovered ? ui::color::kFrameHover : ui::color::kFrame, ImGui::GetStyle().FrameRounding);
    const float image = std::min(size.x - 2 * pad, size.y - caption - 2 * pad);
    drawAssetThumbnail(a, ImVec2(std::round(p.x + (size.x - image) * 0.5f), p.y + pad), image);

    ImGui::PushFont(ui::smallFont());
    const std::string name  = files::fileName(a.path);
    const float       textW = ImGui::CalcTextSize(name.c_str()).x, right = p.x + size.x - pad;
    const ImVec2      text(std::max(p.x + pad, std::round(p.x + (size.x - textW) * 0.5f)), std::round(p.y + size.y - caption));
    ImGui::PushStyleColor(ImGuiCol_Text, a.state == AssetInfo::State::Failed ? ui::color::kDanger : hovered ? ui::color::kText : ui::color::kTextDim);
    ImGui::RenderTextEllipsis(dl, text, ImVec2(right, p.y + size.y), right, right, name.c_str(), nullptr, nullptr);
    ImGui::PopStyleColor();
    ImGui::PopFont();

    const bool sound = a.type == AssetType::Sound, script = a.type == AssetType::Script;
    if (sound && listenVoice_ && listenPath_ == a.path) ui::drawIcon(dl, ui::Icon::Sound, ImVec2(p.x + size.x - ui::px(14), p.y + ui::px(14)), ui::px(16), ui::color::kAccent);
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && sound) listen(a.path);
    else if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && script) openScript(a.path);
    else if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !playing()) {
        if (a.type == AssetType::Model) addModelFile(a.path, nullptr);
        else if (a.type == AssetType::Prefab) placePrefab(a.path, nullptr);
        else if (a.type == AssetType::Font) {
            if (scene_.selected != entt::null && scene_.has<UiElement>(scene_.selected)) changeSelected([&] { useFont(scene_.selected, a.path); });
            else notify("Select a text or button of a menu first", true);
        }
        else if (a.type == AssetType::Material) {
            if (scene_.selected != entt::null && scene_.has<MeshRenderer>(scene_.selected)) changeSelected([&] { applyMaterial(scene_.selected, a.path); });
            else notify("Select an object first, or drag the material onto one", true);
        } else if (scene_.selected != entt::null && scene_.has<MeshRenderer>(scene_.selected)) changeSelected([&] { applyTexture(scene_.selected, guessTextureSlot(a.path), a.path); });
        else notify("Select an object first, or drag the texture onto one", true);
    }
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ui::px(8), ui::px(7)));
    if (ImGui::BeginDragDropSource()) {
        ImGui::SetDragDropPayload(kPayload, a.path.c_str(), a.path.size() + 1);
        const ImVec2 at = ImGui::GetCursorScreenPos();
        ImGui::Dummy(ImVec2(ui::px(64), ui::px(64)));
        drawAssetThumbnail(a, at, ui::px(64));
        ImGui::TextUnformatted(name.c_str());
        ImGui::EndDragDropSource();
    } else if (ImGui::BeginItemTooltip()) {
        ImGui::TextUnformatted(a.name.c_str());
        if (a.state == AssetInfo::State::Failed) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color::kDanger), "%s", a.error.c_str());
        else if (a.state == AssetInfo::State::Ready) ImGui::TextDisabled("%s", details(a).c_str());
        if (!a.preview.clips.empty()) ImGui::TextDisabled("%s", (std::to_string(a.preview.clips.size()) + (a.preview.clips.size() == 1 ? " animation: " : " animations: ") + a.preview.clips[0] + (a.preview.clips.size() > 1 ? ", ..." : "")).c_str());
        for (const std::string& note : a.preview.notes) ImGui::TextDisabled("Note: %s", note.c_str());
        ImGui::TextDisabled("%s", sound ? "Double-click to listen, or drag into the scene" : script ? "Drag onto an object, or double-click to edit" : a.type == AssetType::Prefab ? "Drag into the scene, or double-click" : a.type == AssetType::Font ? "Double-click to use it for the selected part of a menu" : a.preview.onlyClips() ? "Drag onto a model, or double-click to use them for the selected one" : a.type == AssetType::Model ? "Drag into the scene, or double-click" : "Drag onto an object, or double-click to use it on the selected one");
        ImGui::EndTooltip();
    }
    if (ImGui::BeginPopupContextItem("##assetMenu")) {
        const bool canApply = !playing() && scene_.selected != entt::null && scene_.has<MeshRenderer>(scene_.selected);
        if (sound) {
            if (ImGui::MenuItem(listenVoice_ && listenPath_ == a.path ? "Stop" : "Listen")) listen(a.path);
            if (ImGui::MenuItem("Add to scene", nullptr, false, !playing())) addSoundFile(a.path, nullptr);
            if (ImGui::MenuItem("Use for the selected object", nullptr, false, !playing() && scene_.selected != entt::null)) changeSelected([&] { useSound(scene_.selected, a.path); });
        } else if (script) {
            if (ImGui::MenuItem("Edit")) openScript(a.path);
            if (ImGui::MenuItem("Use for the selected object", nullptr, false, !playing() && scene_.selected != entt::null)) changeSelected([&] { addScript(scene_.selected, a.path); });
        } else if (a.type == AssetType::Prefab) {
            if (ImGui::MenuItem("Add to scene", nullptr, false, !playing())) placePrefab(a.path, nullptr);
        } else if (a.type == AssetType::Font) {
            const bool fits = !playing() && scene_.selected != entt::null && scene_.has<UiElement>(scene_.selected);
            if (ImGui::MenuItem("Use for the selected object", nullptr, false, fits)) changeSelected([&] { useFont(scene_.selected, a.path); });
            ImGui::SetItemTooltip("A part of a menu, and everything in it that shows text");
        } else if (a.type == AssetType::Material) {
            if (ImGui::MenuItem("Use for the selected object", nullptr, false, canApply)) changeSelected([&] { applyMaterial(scene_.selected, a.path); });
        } else if (a.type == AssetType::Model) {
            if (!a.preview.onlyClips() && ImGui::MenuItem("Add to scene", nullptr, false, !playing())) addModelFile(a.path, nullptr);
            if (!a.preview.onlyClips() && files::extension(a.path) != ".obj") {
                if (ImGui::MenuItem("Add to scene in parts", nullptr, false, !playing())) addModelParts(a.path, nullptr);
                ImGui::SetItemTooltip("One object for each part of the model, placed as in the file,\nso that they can be moved, changed and removed one by one");
            }
            if (!a.preview.clips.empty() && ImGui::MenuItem("Use its animations for the selected object", nullptr, false, canApply)) changeSelected([&] { addClipFile(scene_.selected, a.path); });
        } else {
            if (ImGui::MenuItem("Add as a decal", nullptr, false, !playing())) addDecal(a.path, nullptr);
            for (int i = 0; i < static_cast<int>(TextureSlot::Count); ++i) {
                const auto slot = static_cast<TextureSlot>(i);
                if (ImGui::MenuItem((std::string("Use as ") + textureSlotName(slot) + " texture").c_str(), nullptr, false, canApply)) changeSelected([&] { applyTexture(scene_.selected, slot, a.path); });
            }
        }
        ImGui::Separator();
        const bool canMove = !playing() && project_;
        if (ImGui::MenuItem("Rename or move...", nullptr, false, canMove)) askWhereTo(a.path);
        if (const size_t slash = a.name.rfind('/'); slash != std::string::npos && ImGui::MenuItem(("Rename or move the folder " + a.name.substr(0, slash) + "...").c_str(), nullptr, false, canMove)) askWhereTo(assets_->folder() + "/" + a.name.substr(0, slash));
        if (ImGui::MenuItem("Copy path")) ImGui::SetClipboardText(a.path.c_str());
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    ImGui::PopID();
}

// Inspector row: shows the texture; click to choose one, or drop one onto it.
void Editor::drawTextureSlot(Surface& surface, TextureSlot slot, const char* label) {
    Surface::TextureRef& ref = textureRef(surface, slot);
    ImGui::PushID(label);
    ui::propertyLabel(label);
    const float  height = ImGui::GetFrameHeight();
    const bool   used   = !ref.path.empty();
    const float  gap    = ui::px(4);
    const ImVec2 size(ImGui::GetContentRegionAvail().x - (used ? height + gap : 0.0f), height);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    if (ImGui::Button("##choose", size)) ImGui::OpenPopup("textures");
    const bool        missing = used && ref.id < 0;
    const std::string text    = used ? files::fileName(ref.path) : "None";
    const AssetInfo*  info    = used ? assets_->find(ref.path) : nullptr;
    const float       inset = ui::px(3), left = p.x + (info ? height + inset : ui::px(8));
    if (info) drawAssetThumbnail(*info, ImVec2(p.x + inset, p.y + inset), height - 2 * inset);
    ImGui::PushStyleColor(ImGuiCol_Text, missing ? ui::color::kDanger : used ? ui::color::kText : ui::color::kTextDim);
    const float right = p.x + size.x - ui::px(6);
    ImGui::RenderTextEllipsis(ImGui::GetWindowDrawList(), ImVec2(left, p.y + ImGui::GetStyle().FramePadding.y), ImVec2(right, p.y + height), right, right, text.c_str(), nullptr, nullptr);
    ImGui::PopStyleColor();
    if (used) ImGui::SetItemTooltip("%s%s", missing ? "Missing: " : "", ref.path.c_str());
    else ImGui::SetItemTooltip("Click to choose a texture, or drop one here");

    std::string chosen;
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(kPayload)) {
            chosen = static_cast<const char*>(payload->Data);
            if (!isTextureFile(chosen)) {
                notify("This is not a texture", true);
                chosen.clear();
            }
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopup("textures")) {
        if (ImGui::Selectable("Browse...")) chosen = FileDialog::open(window_.handle(), FileDialog::Type::Texture);
        if (isColor(slot)) {
            for (const auto [e, c] : scene_.registry().view<const GameCamera>().each()) {
                if (c.picture.empty()) continue;
                ImGui::PushID(static_cast<int>(scene_.id(e)));
                const std::string path = files::kCamera + c.picture;
                if (ImGui::Selectable(("What the camera \"" + c.picture + "\" sees").c_str(), path == ref.path)) chosen = path;
                ImGui::PopID();
            }
        }
        ImGui::Separator();
        if (ImGui::BeginChild("##list", ImVec2(ui::px(280), ui::px(240)))) {
            for (const AssetInfo& a : assets_->assets()) {
                if (a.type != AssetType::Texture) continue;
                ImGui::PushID(a.path.c_str());
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const float  row = ui::px(28);
                if (ImGui::Selectable("##texture", a.path == ref.path, 0, ImVec2(0, row))) {
                    chosen = a.path;
                    ImGui::CloseCurrentPopup();
                }
                if (ImGui::IsItemVisible()) {
                    drawAssetThumbnail(a, ImVec2(at.x + inset, at.y + inset), row - 2 * inset);
                    ImGui::GetWindowDrawList()->AddText(ImVec2(at.x + row + inset, std::round(at.y + (row - ImGui::GetFontSize()) * 0.5f)), ui::color::kText, a.name.c_str());
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
    if (used) {
        ImGui::SameLine(0.0f, gap);
        if (ui::iconButton("##clear", ui::Icon::Trash, nullptr, ImVec2(height, height))) ref = {};
        ImGui::SetItemTooltip("Remove the texture");
    }
    ImGui::PopID();
    std::string error;
    if (!chosen.empty() && !assignTexture(surface, slot, chosen, error)) notify("Could not load " + files::fileName(chosen) + ": " + error, true);
}
