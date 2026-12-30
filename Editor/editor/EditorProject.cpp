// The parts of the editor that deal with projects: opening and making them, their settings, and finished games.
#include "editor/Editor.h"

#include "CommandLine.h"

#include "animation/Animation.h"
#include "build/GameBuilder.h"
#include "core/FileDialog.h"
#include "core/FileTypes.h"
#include "core/Window.h"
#include "editor/Theme.h"
#include "render/MeshLibrary.h"
#include "render/Renderer.h"

#include <imgui.h>
#include <imgui_stdlib.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cfloat>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <thread>

namespace {

constexpr size_t kMaxRecent = 10;

std::filesystem::path recentFile() { return files::settingsFile("editor_projects.json"); }

bool exists(const std::string& path) {
    std::error_code ec;
    return std::filesystem::exists(files::toPath(path), ec);
}

// Debug builds of the player are slow and need libraries that may not be passed on.
std::string megabytes(uint64_t bytes) {
    char text[32];
    std::snprintf(text, sizeof(text), "%.1f MB", static_cast<double>(bytes) / 1048576.0);
    return text;
}

std::string documents() {
#ifdef _WIN32
    char*  home = nullptr;
    size_t size = 0;
    if (_dupenv_s(&home, &size, "USERPROFILE") == 0 && home) {
        const std::string folder = files::toUtf8(std::filesystem::path(home) / "Documents");
        std::free(home);
        if (exists(folder)) return folder;
    }
#endif
    return files::toUtf8(std::filesystem::current_path());
}

}  // namespace

struct Editor::BuildJob {
    GameBuildProgress progress;
    GameBuildResult   result;
    std::string       error, project;
    bool              server = false;
    std::atomic<bool> done{false};
    std::thread       thread;

    ~BuildJob() {
        progress.cancel = true;
        if (thread.joinable()) thread.join();
    }
};

// ---------------------------------------------------------------------------
// Opening and closing
// ---------------------------------------------------------------------------

void Editor::initProjects() {
    try {
        std::error_code ec;
        if (!std::filesystem::exists(recentFile(), ec)) return;
        std::ifstream in(recentFile(), std::ios::binary);
        const auto    j = nlohmann::json::parse(in);
        std::string   ignored;
        setPictureQuality(j.value("quality", quality_), ignored);
        steadyPicture(j.value("steady", true));
        scalePicture(j.value("scale", 1.0f), j.value("fsr", false));
        for (const auto& r : j.at("recent")) recents_.push_back({r.at("file").get<std::string>(), r.at("scenes").get<std::vector<std::string>>(), r.value("flySpeed", 0.0f)});
    } catch (const std::exception&) {
        recents_.clear();  // not worth a message
    }
    loadFlySpeed();
}

bool Editor::setPictureQuality(const std::string& name, std::string& message) {
    const auto level = Quality::find(name);
    if (!level && name != "Automatic") {
        message = "there is no quality " + name + "; there are Automatic, Low, Medium, High and Very high";
        return false;
    }
    quality_ = name;
    const Quality q = Quality::of(level.value_or(renderer_.suggestedQuality()));
    renderer_.setQuality((renderer_.settings.steady ? q : q.withoutSteady()).scaled(pictureScale_, fsrPicture_));
    return true;
}

void Editor::steadyPicture(bool on) {
    renderer_.settings.steady = on;
    std::string ignored;
    setPictureQuality(quality_, ignored);
}

void Editor::scalePicture(float scale, bool fsr) {
    pictureScale_ = std::clamp(scale, 0.25f, 1.0f);
    fsrPicture_   = fsr;
    std::string ignored;
    setPictureQuality(quality_, ignored);
}

void Editor::loadFlySpeed() {
    const auto it = std::find_if(recents_.begin(), recents_.end(), [&](const RecentProject& r) { return r.file == project_.filePath(); });
    flySpeed_     = it != recents_.end() && it->flySpeed > 0.0f ? it->flySpeed : 5.0f;
    savedFlySpeed_ = flySpeed_;
}

void Editor::saveFlySpeed() {
    if (flySpeed_ == savedFlySpeed_) return;
    savedFlySpeed_ = flySpeed_;
    const auto it  = std::find_if(recents_.begin(), recents_.end(), [&](const RecentProject& r) { return r.file == project_.filePath(); });
    if (it != recents_.end()) it->flySpeed = flySpeed_;
    else recents_.insert(recents_.begin(), {project_.filePath(), {}, flySpeed_});
    saveRecents();
}

void Editor::saveRecents() {
    if (recents_.size() > kMaxRecent) recents_.resize(kMaxRecent);
    nlohmann::json j = {{"open", project_.filePath()}, {"quality", quality_}, {"steady", steadyPicture()}, {"scale", pictureScale_}, {"fsr", fsrPicture_}, {"recent", nlohmann::json::array()}};
    for (const RecentProject& r : recents_) {
        nlohmann::json& entry = j["recent"].emplace_back(nlohmann::json{{"file", r.file}, {"scenes", r.scenes}});
        if (r.flySpeed > 0.0f) entry["flySpeed"] = r.flySpeed;
    }
    std::ofstream(recentFile(), std::ios::binary) << j.dump(2) << '\n';
}

// The project that is open comes first, with its latest scene in front.
void Editor::rememberScene(const std::string& path) {
    auto it = std::find_if(recents_.begin(), recents_.end(), [&](const RecentProject& r) { return r.file == project_.filePath(); });
    if (it == recents_.end()) it = recents_.insert(recents_.begin(), {project_.filePath(), {}});
    else std::rotate(recents_.begin(), it, it + 1);
    std::vector<std::string>& scenes = recents_.front().scenes;
    if (!path.empty()) {
        const std::string full = files::normalized(path);
        std::erase(scenes, full);
        scenes.insert(scenes.begin(), full);
        if (scenes.size() > kMaxRecent) scenes.resize(kMaxRecent);
    }
    saveRecents();
}

std::vector<std::string> Editor::recentScenes() const {
    const auto it = std::find_if(recents_.begin(), recents_.end(), [&](const RecentProject& r) { return r.file == project_.filePath(); });
    return it == recents_.end() ? std::vector<std::string>() : it->scenes;
}

void Editor::openLastProject() {
    try {
        std::ifstream in(recentFile(), std::ios::binary);
        if (!in) return;
        const std::string file = nlohmann::json::parse(in).value("open", "");
        if (file.empty()) return;
        std::string message;
        if (!openProject(file, message)) notify("The last project could not be opened: " + message, true);
    } catch (const std::exception&) {
    }
}

void Editor::openProjectOf(const std::string& path) {
    const bool        scene  = files::extension(path) == ".scene";
    const std::string file   = scene ? findProject(path) : path;
    if (file.empty()) return;
    std::string message;
    if (!scene) {
        if (!openProject(file, message)) notify("Could not open the project: " + message, true);
        return;
    }
    try {
        useProject(loadProject(file));
    } catch (const std::exception& e) {
        notify(std::string("Could not open the project: ") + e.what(), true);
    }
}

void Editor::useProject(Project project) {
    stopPlaying();
    stopNavigating();
    graph_.close();
    project_ = std::move(project);
    project_.use();
    loadFlySpeed();
    std::error_code   ec;
    const std::string assets = project_ ? project_.path(project_.assets) : defaultAssetFolder();
    if (project_) std::filesystem::create_directories(files::toPath(assets), ec);
    assets_->setFolder(assets);
}

bool Editor::openProject(const std::string& path, std::string& message) {
    try {
        useProject(loadProject(path));
    } catch (const std::exception& e) {
        message = e.what();
        return false;
    }
    rememberScene("");
    std::string scene;
    if (const auto recent = recentScenes(); !recent.empty() && exists(recent[0])) scene = recent[0];
    else if (!project_.startScene.empty()) scene = project_.path(project_.startScene);
    if (scene.empty()) newScene();
    else if (!openSceneFile(scene, message)) {
        message = "The scene " + files::fileName(scene) + " could not be opened: " + message;
        newScene();
    }
    return true;
}

void Editor::closeProject() {
    useProject({});
    newScene();
    showProject_ = false;
    saveRecents();
}

// With a first scene that can be played at once: a floor, light, and a character that can be walked around.
bool Editor::createProject(const std::string& parentFolder, const std::string& name, std::string& message) {
    try {
        useProject(::createProject(parentFolder, name));
    } catch (const std::exception& e) {
        message = e.what();
        return false;
    }
    newScene();
    const entt::entity ground = scene_.add(PrimitiveType::Plane, {0.0f, 0.0f, 0.0f});
    scene_.name(ground)            = "Ground";
    scene_.transform(ground).scale = {40.0f, 1.0f, 40.0f};
    Surface& surface  = *scene_.find<Surface>(ground);
    surface.color     = {0.42f, 0.44f, 0.48f};
    surface.roughness = 0.9f;
    addPlayer();
    if (scene_.selected != entt::null) scene_.transform(scene_.selected).rotation.y = 180.0f;  // away from the camera
    addCamera(GameCamera::Mode::ThirdPerson);
    scene_.selected = entt::null;
    history_.reset(scene_);
    if (!saveSceneFile(project_.path(std::string(Project::kScenes) + "/Main.scene"), message)) message = "The first scene could not be saved: " + message;
    return true;
}

bool Editor::changeProject(const Project& changed, std::string& message) {
    if (!project_) {
        message = "no project is open";
        return false;
    }
    try {
        Project p = changed;
        p.folder  = project_.folder;
        p.file    = project_.file;
        saveProject(p);
        const bool folder = p.assets != project_.assets;
        project_          = std::move(p);
        project_.use();
        if (folder) assets_->setFolder(project_.path(project_.assets));
        return true;
    } catch (const std::exception& e) {
        message = e.what();
        return false;
    }
}

// ---------------------------------------------------------------------------
// Finished games
// ---------------------------------------------------------------------------

bool Editor::buildGame(const std::string& output, bool server, std::string& message) {
    if (!project_) message = "a finished game is made from a project; open or create one first";
    else if (buildJob_) message = "a game is being made already";
    else if (project_.startScene.empty()) message = "the project has no start scene";
    else if (server && !project_.multiplayer.dedicated()) message = "the project doesn't use dedicated servers; see Multiplayer in its settings";
    if (!message.empty()) return false;
    GameBuildOptions options;
    options.project       = project_;
    options.output        = output.empty() ? project_.path("build/" + project_.name + (server ? " Server" : "")) : files::normalized(output);
    options.server        = server;
    options.programFolder = commandLine::playerFolder();
    options.cacheFolder   = files::toUtf8(files::settingsFile("editor_cache") / "game");
#ifdef _DEBUG
    if (!exists(options.programFolder + "/OrynPlayer.exe")) {
        message = "this is a Debug build of the editor; finished games need the Release build, too";
        return false;
    }
#endif
    buildJob_        = std::make_shared<BuildJob>();
    BuildJob& job    = *buildJob_;
    job.project      = project_.folder;
    job.server       = server;
    job.thread       = std::thread([&job, options] {
        try {
            job.result = ::buildGame(options, job.progress);
        } catch (const std::exception& e) {
            job.error = *e.what() ? e.what() : "unknown error";
        }
        job.done = true;
        glfwPostEmptyEvent();  // the editor may be minimized
    });
    return true;
}

void Editor::updateBuild() {
    if (!buildJob_ || !buildJob_->done) return;
    const GameBuildResult r = std::move(buildJob_->result);
    const uint64_t        n = build_.number + 1;
    build_        = {};
    build_.number = n;
    build_.error  = buildJob_->error;
    build_.project = buildJob_->project;
    build_.server  = buildJob_->server;
    buildJob_.reset();
    if (!build_.error.empty()) return notify(build_.error == "cancelled" ? std::string("The build was cancelled") : std::string(build_.server ? "The server" : "The game") + " could not be made: " + build_.error, build_.error != "cancelled");
    build_.folder   = r.folder;
    build_.program  = r.program;
    build_.scenes   = r.scenes;
    build_.notes    = r.notes;
    build_.assets   = r.assets;
    build_.prepared = r.prepared;
    build_.bytes    = r.bytes;
    build_.seconds  = r.seconds;
    notify(std::string(build_.server ? "The server" : "The game") + " is ready in " + r.folder + (r.notes.empty() ? "" : "; see the notes in View > Project"));
}

GameBuild Editor::gameBuild() const {
    if (!buildJob_) return build_;
    GameBuild b;
    b.running  = true;
    b.project  = buildJob_->project;
    b.server   = buildJob_->server;
    b.number   = build_.number + 1;
    b.progress = buildJob_->progress.fraction;
    b.doing    = buildJob_->progress.text();
    return b;
}

// ---------------------------------------------------------------------------
// Menus and panels
// ---------------------------------------------------------------------------

void Editor::drawProjectMenu() {
    if (ImGui::MenuItem("New Project...")) {
        askNewProject_ = true;
        newProjectName_.clear();
        newProjectProblem_.clear();
        if (newProjectFolder_.empty()) newProjectFolder_ = project_ ? files::toUtf8(files::toPath(project_.folder).parent_path()) : documents();
    }
    if (ImGui::MenuItem("Open Project...")) request(FileAction::OpenProject);
    const bool any = std::any_of(recents_.begin(), recents_.end(), [&](const RecentProject& r) { return !r.file.empty() && r.file != project_.filePath(); });
    if (ImGui::BeginMenu("Recent Projects", any)) {
        std::string chosen;
        for (const RecentProject& r : recents_) {
            if (r.file.empty() || r.file == project_.filePath()) continue;
            ImGui::PushID(r.file.c_str());
            if (ImGui::MenuItem(files::toUtf8(files::toPath(r.file).stem()).c_str())) chosen = r.file;
            ImGui::SetItemTooltip("%s", r.file.c_str());
            ImGui::PopID();
        }
        ImGui::EndMenu();
        if (!chosen.empty()) request(FileAction::OpenProject, chosen);
    }
    if (ImGui::MenuItem("Close Project", nullptr, false, static_cast<bool>(project_))) request(FileAction::CloseProject);
    if (bool opens = fileTypes::opensProjects(); ImGui::MenuItem("Open .oryn Files by Double-Click", nullptr, &opens)) {
        if (!fileTypes::setOpensProjects(opens)) notify("Windows did not allow the change", true);
        else notify(opens ? "Project files now open with this editor" : "Project files no longer open with this editor");
    }
    ImGui::SetItemTooltip("Lets Windows open project files with this editor, for your user account");
    if (ImGui::MenuItem("Build Game...", nullptr, false, static_cast<bool>(project_))) showProject_ = true;
    if (!project_ && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) ImGui::SetTooltip("Games are made from projects; open or create one first");
}

void Editor::drawRecentScenes() {
    const std::vector<std::string> scenes = recentScenes();
    if (!ImGui::BeginMenu("Recent Scenes", !scenes.empty())) return;
    std::string chosen;
    for (const std::string& s : scenes) {
        ImGui::PushID(s.c_str());
        if (ImGui::MenuItem(files::toUtf8(files::toPath(s).stem()).c_str(), nullptr, s == files::normalized(scenePath_))) chosen = s;
        ImGui::SetItemTooltip("%s", s.c_str());
        ImGui::PopID();
    }
    ImGui::EndMenu();
    if (!chosen.empty()) request(FileAction::Open, chosen);
}

void Editor::drawNewProject() {
    if (!askNewProject_) return;
    const char* const id = "New project";
    if (!ImGui::IsPopupOpen(id)) ImGui::OpenPopup(id);
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal(id, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove)) return;
    const float width = ui::px(420), button = ui::px(100), gap = ui::px(6);
    ImGui::TextUnformatted("Name of the game");
    if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
    ImGui::SetNextItemWidth(width);
    bool create = ImGui::InputTextWithHint("##name", "My Game", &newProjectName_, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::TextUnformatted("Folder to put it into");
    ImGui::SetNextItemWidth(width - button - gap);
    ImGui::InputText("##folder", &newProjectFolder_);
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Button("Browse...", ImVec2(button, 0))) {
        if (const std::string folder = FileDialog::pickFolder(window_.handle(), newProjectFolder_); !folder.empty()) newProjectFolder_ = folder;
    }
    const std::string folder  = files::normalized(newProjectFolder_ + "/" + newProjectName_), file = folder + "\\" + newProjectName_ + Project::kExtension;
    std::string       problem = newProjectName_.empty() ? "" : projectNameProblem(newProjectName_);
    if (problem.empty() && !newProjectName_.empty() && !exists(newProjectFolder_)) problem = "this folder does not exist";
    std::error_code ec;
    if (problem.empty() && !newProjectName_.empty() && exists(folder) && !std::filesystem::is_empty(files::toPath(folder), ec)) problem = "there is something in " + folder + " already";
    ImGui::PushTextWrapPos(width);
    if (!problem.empty()) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color::kDanger), "%s", problem.c_str());
    else if (newProjectName_.empty()) ImGui::TextDisabled("A folder with this name is made. In it, a project file to open, and a first scene that can be played at once.");
    else ImGui::TextDisabled("Will be made: %s", file.c_str());
    ImGui::PopTextWrapPos();
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    const bool usable = problem.empty() && !newProjectName_.empty();
    ImGui::BeginDisabled(!usable);
    create |= ImGui::Button("Create", ImVec2(ui::px(110), ui::px(30)));
    ImGui::EndDisabled();
    ImGui::SameLine();
    const bool cancel = ImGui::Button("Cancel", ImVec2(ui::px(110), ui::px(30))) || ImGui::IsKeyPressed(ImGuiKey_Escape, false);
    create &= usable;
    if (create || cancel) {
        askNewProject_ = false;
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
    if (create) request(FileAction::CreateProject);
}

// Files and folders of the project, which can be added and removed.
void Editor::drawPaths(const char* id, std::vector<std::string>& paths) {
    ImGui::PushID(id);
    const float height = ImGui::GetFrameHeight(), gap = ui::px(4);
    int         removed = -1;
    for (size_t i = 0; i < paths.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const bool missing = !exists(project_.path(paths[i]));
        ImGui::AlignTextToFramePadding();
        if (missing) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color::kDanger), "%s (missing)", paths[i].c_str());
        else ImGui::TextUnformatted(paths[i].c_str());
        ImGui::SameLine(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - height);
        if (ui::iconButton("##remove", ui::Icon::Trash, nullptr, ImVec2(height, height), false, ui::color::kTextDim)) removed = static_cast<int>(i);
        ImGui::PopID();
    }
    if (removed >= 0) paths.erase(paths.begin() + removed);
    if (ImGui::Button("Add a folder...", ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
        if (const std::string folder = FileDialog::pickFolder(window_.handle(), project_.path(project_.assets)); !folder.empty()) {
            const std::string relative = project_.relative(folder);
            if (relative.empty() || relative == ".") notify("Choose a folder inside of the project", true);
            else if (std::find(paths.begin(), paths.end(), relative) == paths.end()) paths.push_back(relative);
        }
    }
    ImGui::SetItemTooltip("Everything in it becomes a part of the game");
    ImGui::Dummy(ImVec2(0, gap));
    ImGui::PopID();
}

void Editor::drawProject() {
    if (!showProject_ || !project_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(40), viewportPos_.y + ui::px(50)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(480), std::min(ui::px(780), ImGui::GetMainViewport()->Size.y - viewportPos_.y - ui::px(90))), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Project", &showProject_, ImGuiWindowFlags_NoDocking)) return ImGui::End();

    // Taken over when an edit is finished. What is typed is kept here until then.
    static Project edited;
    static Project shown;
    if (!(shown == project_)) edited = shown = project_;

    ImGui::TextUnformatted(project_.file.c_str());
    ImGui::SetItemTooltip("%s", project_.filePath().c_str());
    ui::sectionHeader("Game");
    ui::propertyLabel("Name");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputText("##name", &edited.name);
    ImGui::SetItemTooltip("Also of the program and its window");
    ui::propertyLabel("Version");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##gameversion", "1.0", &edited.version);
    ImGui::SetItemTooltip("Windows shows it in the properties of the finished program");
    ui::propertyLabel("Author");
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##author", "You or your team", &edited.author);
    ImGui::SetItemTooltip("Windows shows it in the properties of the finished program");
    ui::propertyLabel("Icon");
    const float cross = ImGui::GetFrameHeight();
    if (ImGui::Button((edited.icon.empty() ? "Choose a picture..." : edited.icon + "##icon").c_str(), ImVec2(edited.icon.empty() ? -FLT_MIN : -(cross + ui::px(6)), 0))) {
        if (const std::string file = FileDialog::open(window_.handle(), FileDialog::Type::Texture, project_.path(project_.assets)); !file.empty()) {
            const std::string relative = project_.relative(file);
            if (relative.empty()) notify("Choose a picture inside of the project", true);
            else edited.icon = relative;
        }
    }
    ImGui::SetItemTooltip("Of the finished program and its window. Best with 256 x 256 pixels or more, such as a .png file\nwith nothing around the picture");
    if (!edited.icon.empty()) {
        ImGui::SameLine(0.0f, ui::px(6));
        if (ui::iconButton("##noicon", ui::Icon::Trash, nullptr, ImVec2(cross, cross), false, ui::color::kTextDim)) edited.icon.clear();
    }
    const std::vector<std::string> scenes = project_.scenes();
    ui::propertyLabel("Loading screen");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##loading", edited.loadingScreen.empty() ? "Simple" : edited.loadingScreen == LoadingScreen::kNone ? "None" : edited.loadingScreen.c_str())) {
        if (ImGui::Selectable("Simple", edited.loadingScreen.empty())) edited.loadingScreen.clear();
        if (ImGui::Selectable("None", edited.loadingScreen == LoadingScreen::kNone)) edited.loadingScreen = LoadingScreen::kNone;
        ImGui::SetItemTooltip("The last picture stays until the next scene is there");
        for (const AssetInfo& a : assets_->assets()) {
            if (a.type != AssetType::Prefab) continue;
            const std::string own = project_.relative(a.path);
            if (!own.empty() && ImGui::Selectable(own.c_str(), own == edited.loadingScreen)) edited.loadingScreen = own;
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("What is seen while another scene loads, if that takes more than a moment. For one of your own, make a panel\nwith everything on it and save it as a prefab. Bars and texts with the setting \"How far a scene has loaded\" show that");
    ui::propertyLabel("Languages");
    if (ImGui::Button(edited.texts.empty() ? "One; add others..." : (edited.texts + "...").c_str(), ImVec2(-FLT_MIN, 0))) showTexts_ = true;
    ui::propertyLabel("Starts with");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##start", edited.startScene.empty() ? "Choose a scene" : edited.startScene.c_str())) {
        for (const std::string& s : scenes) if (ImGui::Selectable(s.c_str(), s == edited.startScene)) edited.startScene = s;
        ImGui::EndCombo();
    }
    ui::propertyLabel("Full screen");
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::Checkbox("##fullscreen", &edited.window.fullscreen);
    ui::propertyLabel("HDR screens");
    ImGui::Checkbox("##hdr", &edited.hdr);
    ImGui::SetItemTooltip("The finished game then uses the full brightness of HDR screens, where HDR is on in Windows.\nPlayers can turn it off. Everyone else sees the usual picture, and so does this editor");
    ImGui::PopStyleVar();
    if (!edited.window.fullscreen) {
        ui::propertyLabel("Window");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputInt2("##size", &edited.window.width);
        ImGui::SetItemTooltip("Width and height at 100 %% display scaling. It never gets larger than the screen");
    }
    using Kind = Project::Multiplayer::Kind;
    static const char* const kKinds[] = {"Off", "Peer-to-peer", "Dedicated servers", "Both"};
    static const char* const kAbout[] = {"The game opens no connection", "Players connect directly, and one of them hosts the game", "Players join a server on which nobody plays. Build server, further down, makes it", "Players can host, and there can be servers, too"};
    ui::propertyLabel("Multiplayer");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##multiplayer", kKinds[static_cast<int>(edited.multiplayer.kind)])) {
        for (int k = 0; k < static_cast<int>(Kind::Count); ++k) {
            if (ImGui::Selectable(kKinds[k], static_cast<int>(edited.multiplayer.kind) == k)) edited.multiplayer.kind = static_cast<Kind>(k);
            ImGui::SetItemTooltip("%s", kAbout[k]);
        }
        ImGui::EndCombo();
    }
    if (edited.multiplayer.kind != Kind::Off) {
        ui::propertyLabel("Players");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::SliderInt("##players", &edited.multiplayer.maxPlayers, 2, network::kMaxPlayers, "up to %d", ImGuiSliderFlags_AlwaysClamp);
        ui::propertyLabel("Port");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputInt("##port", &edited.multiplayer.port, 0);
        ImGui::SetItemTooltip("UDP. To be reached over the internet, the router of the server has to let it through");
        ui::propertyLabel("Version");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##version", &edited.multiplayer.version);
        ImGui::SetItemTooltip("Of the game. Only players with the same one can play together, so change it whenever you give out a new version");
    }

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Scenes in the game");
    if (scenes.empty()) ImGui::TextDisabled("There are none in the folder scenes yet.");
    for (const std::string& s : scenes) {
        const auto left   = std::find(edited.leaveOut.begin(), edited.leaveOut.end(), s);
        const bool first  = s == edited.startScene;
        bool       inside = first || left == edited.leaveOut.end();
        const float line = ImGui::GetFrameHeight();
        ImGui::PushID(s.c_str());
        ImGui::BeginDisabled(first);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        if (ImGui::Checkbox(s.c_str(), &inside)) {
            if (inside) edited.leaveOut.erase(left);
            else edited.leaveOut.push_back(s);
        }
        ImGui::PopStyleVar();
        ImGui::EndDisabled();
        const float button = ImGui::CalcTextSize("Rename...").x + ui::px(16);
        ImGui::SameLine(std::max(ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - button, 0.0f));
        ImGui::BeginDisabled(playing());
        if (ImGui::Button("Rename...", ImVec2(button, line))) askWhereTo(project_.path(s));
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Models, textures, sounds and scripts come along if a scene uses them, or a script names them.");
    ImGui::PopTextWrapPos();

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Also in the game");
    drawPaths("include", edited.include);

    if (!(edited == project_) && !ImGui::IsAnyItemActive()) {
        std::string error;
        if (!changeProject(edited, error)) {
            notify("The project could not be changed: " + error, true);
            edited = project_;
        }
        shown = edited = project_;
    }

    drawBuild();
    ImGui::End();
}

void Editor::drawBuild() {
    ui::sectionHeader("Finished game");
    const GameBuild b    = gameBuild();
    const float     full = ImGui::GetContentRegionAvail().x, gap = ui::px(6);
    ImGui::PushTextWrapPos(0.0f);
    if (b.running) {
        ImGui::ProgressBar(b.progress, ImVec2(-FLT_MIN, 0), b.doing.c_str());
        if (ImGui::Button("Cancel", ImVec2(full, 0))) buildJob_->progress.cancel = true;
        ImGui::PopTextWrapPos();
        return;
    }
    const bool dirty = isDirty();
    ImGui::BeginDisabled(playing());
    const auto build = [&](bool server) {
        std::string error;
        if ((!dirty || save(false)) && !buildGame("", server, error)) notify(std::string(server ? "The server" : "The game") + " cannot be made: " + error, true);
    };
    if (ImGui::Button(dirty ? "Save and build" : "Build", ImVec2(full, ui::px(30)))) build(false);
    if (project_.multiplayer.kind != Project::Multiplayer::Kind::Off) {
        ImGui::BeginDisabled(!project_.multiplayer.dedicated());
        if (ImGui::Button(dirty ? "Save and build server" : "Build server", ImVec2(full, ui::px(30)))) build(true);
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
            ImGui::SetTooltip("%s", project_.multiplayer.dedicated() ? "A program of its own that others can join. It needs no window, sound or graphics card." : "In this project, players host. Choose \"Dedicated servers\" or \"Both\" for a server.");
        }
    }
    ImGui::EndDisabled();
    if (b.number == 0 || b.project != project_.folder) {
        ImGui::TextDisabled("Makes a program that runs without the editor, in %s. The whole folder is the game.", project_.path("build/" + project_.name).c_str());
    } else if (!b.error.empty()) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color::kDanger), "%s", b.error.c_str());
    } else {
        ImGui::Text("%s: %s, %d scene%s, %d file%s, made in %.1f s", b.server ? "Server ready" : "Ready", megabytes(b.bytes).c_str(), static_cast<int>(b.scenes.size()), b.scenes.size() == 1 ? "" : "s", b.assets,
                    b.assets == 1 ? "" : "s", static_cast<double>(b.seconds));
        for (const std::string& note : b.notes) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color::kAccent), "%s", note.c_str());
        const ImVec2 half((full - gap) * 0.5f, 0);
        if (ImGui::Button(b.server ? "Start it" : "Play it", half) && !FileDialog::run(window_.handle(), b.program)) notify("It could not be started", true);
        ImGui::SameLine(0.0f, gap);
        if (ImGui::Button("Show the folder", half)) FileDialog::showFolder(window_.handle(), b.folder);
    }
    ImGui::PopTextWrapPos();
}
