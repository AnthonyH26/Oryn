#include "project/Project.h"

#include "assets/JsonText.h"
#include "assets/Files.h"
#include "network/Packet.h"
#include "network/Session.h"
#include "scene/SceneJson.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <set>
#include <stdexcept>

namespace {

using json = SceneJson::json;
namespace fs = std::filesystem;

constexpr int kVersion = 1;

std::string generic(const fs::path& path) {
    const std::u8string s = path.generic_u8string();
    return std::string(s.begin(), s.end());
}

// "assets/../assets/x" -> "assets/x". Throws if it leads out of the project.
std::string inside(const std::string& path) {
    const fs::path p = files::toPath(path).lexically_normal();
    if (p.empty() || p.is_absolute() || p.has_root_name() || p.has_root_directory() || *p.begin() == "..") throw std::runtime_error("\"" + path + "\" is not a path inside of the project folder");
    std::string s = generic(p);
    while (s.size() > 1 && s.back() == '/') s.pop_back();
    return s;
}

}  // namespace

const char* Project::multiplayerName(Multiplayer::Kind kind) {
    static const char* const kNames[] = {"off", "peerToPeer", "dedicated", "both"};
    return kNames[static_cast<int>(kind)];
}

std::string Project::path(const std::string& relative) const { return files::normalized(files::toUtf8(files::toPath(folder) / files::toPath(relative))); }

std::string Project::relative(const std::string& path) const {
    if (folder.empty()) return "";
    const fs::path r = files::toPath(files::normalized(path)).lexically_relative(files::toPath(folder));
    return r.empty() || *r.begin() == ".." || r.is_absolute() ? "" : generic(r);
}

std::vector<std::string> Project::scenes() const {
    std::vector<std::string> list;
    std::error_code          ec;
    for (fs::recursive_directory_iterator it(files::toPath(path(kScenes)), fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() == ".scene" && it->is_regular_file(ec)) list.push_back(relative(files::toUtf8(it->path())));
    }
    if (!startScene.empty() && std::find(list.begin(), list.end(), startScene) == list.end() && fs::exists(files::toPath(path(startScene)), ec)) list.push_back(startScene);
    std::sort(list.begin(), list.end());
    return list;
}

std::vector<GameSetting> Project::allSettings() const {
    std::vector<GameSetting> all = GameSettings::complete(settings);
    if (!hdr) std::erase_if(all, [](const GameSetting& s) { return GameSettings::forHdr(s.name); });
    const auto table = textTable();
    if (!table) std::erase_if(all, [](const GameSetting& s) { return s.name == GameSettings::kLanguage; });
    for (GameSetting& s : all) {
        if (s.name == GameSettings::kLanguage) {  // they are what the table has
            s.options = {GameSettings::kAutomatic};
            s.options.insert(s.options.end(), table->languages.begin(), table->languages.end());
            if (const std::string* start = std::get_if<std::string>(&s.start); !start || std::ranges::find(s.options, *start) == s.options.end()) s.start = std::string(GameSettings::kAutomatic);
        }
        if (folder.empty()) s.players = true;
        if (s.name == GameSettings::kFullscreen) s.start = window.fullscreen;
        if (s.name == GameSettings::kResolution) s.start = std::string(GameSettings::kAutomatic);
    }
    return all;
}

std::string Project::loadingDesign() const { return loadingScreen.empty() || loadingScreen == "none" ? loadingScreen : path(loadingScreen); }

std::shared_ptr<const TextTable> Project::textTable(std::string* problem) const { return texts.empty() ? nullptr : texts::load(path(texts), problem); }

bool Project::letPlayersChooseAll() {
    if (std::any_of(settings.begin(), settings.end(), [](const GameSetting& s) { return s.players; })) return false;
    for (GameSetting& known : GameSettings::builtIn()) {
        if ((!hdr && GameSettings::forHdr(known.name)) || (texts.empty() && known.name == GameSettings::kLanguage)) continue;
        const auto it = std::find_if(settings.begin(), settings.end(), [&](const GameSetting& s) { return s.name == known.name; });
        if (it != settings.end()) it->players = true;
        else settings.push_back(known), settings.back().players = true;
    }
    return true;
}

void Project::use() const { InputMap::setDefaults(input ? *input : InputMap::builtIn()); }

namespace {
// Of a project or scene that is being made. Two projects can have the same name.
std::string workName(const Project& project, const std::string& scene) {
    const std::string file = project ? project.filePath() : scene.empty() ? "" : files::normalized(scene);
    uint32_t          hash = 2166136261u;
    for (const unsigned char c : file) hash = (hash ^ static_cast<uint32_t>(std::tolower(c))) * 16777619u;
    char number[16];
    std::snprintf(number, sizeof(number), " %08x", hash);
    return file.empty() ? "Untitled" : files::toUtf8(files::toPath(file).stem()) + number;
}
}  // namespace

std::string savedGamesFolder(const Project& project, const std::string& scene, bool finished) {
    if (finished) return files::toUtf8(files::toPath(files::userFolder(project.name)) / "saves");
    return files::toUtf8(files::toPath(files::userFolder("Oryn Editor")) / "saves" / files::toPath(workName(project, scene)));
}

std::string playerSettingsFile(const Project& project, const std::string& scene, bool finished) {
    if (finished) return files::toUtf8(files::toPath(files::userFolder(project.name)) / "settings.json");
    return files::toUtf8(files::toPath(files::userFolder("Oryn Editor")) / "player settings" / files::toPath(workName(project, scene) + ".json"));
}

std::string projectNameProblem(const std::string& name) {
    if (name.empty()) return "the project needs a name";
    if (name.size() > 60) return "the name is too long";
    if (name.find_first_of("<>:\"/\\|?*") != std::string::npos || std::any_of(name.begin(), name.end(), [](unsigned char c) { return c < 32; })) return "the name cannot have any of < > : \" / \\ | ? *";
    if (name.front() == ' ' || name.back() == ' ' || name.front() == '.' || name.back() == '.') return "the name cannot begin or end with a space or a full stop";
    std::string base = name.substr(0, name.find('.'));
    std::transform(base.begin(), base.end(), base.begin(), [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
    const bool numbered = base.size() == 4 && (base.starts_with("COM") || base.starts_with("LPT")) && std::isdigit(static_cast<unsigned char>(base[3]));
    if (numbered || base == "CON" || base == "PRN" || base == "AUX" || base == "NUL") return "Windows does not allow files with this name";
    return "";
}

std::string projectProblem(const Project& p) {
    if (std::string problem = projectNameProblem(p.name); !problem.empty()) return problem;
    if (p.window.width < 320 || p.window.height < 200 || p.window.width > 16384 || p.window.height > 16384) return "the window must be between 320 x 200 and 16384 x 16384";
    const Project::Multiplayer& m = p.multiplayer;
    if (m.maxPlayers < 2 || m.maxPlayers > network::kMaxPlayers) return "there can be 2 to " + std::to_string(network::kMaxPlayers) + " players";
    if (m.port < 1024 || m.port > 65535) return "the port must be from 1024 to 65535";
    if (m.version.empty() || m.version != network::cleanName(m.version)) return "the version must be a short text, such as 1.0";
    if (p.file.find_first_of("/\\:") != std::string::npos || files::extension(p.file) != Project::kExtension) return "a project is a file that ends with .oryn";
    try {
        inside(p.assets);
        if (!p.startScene.empty() && files::extension(inside(p.startScene)) != ".scene") return "the start scene must be a .scene file";
        static const std::set<std::string> kPictures = {".png", ".jpg", ".jpeg", ".webp", ".tga", ".bmp"};
        if (!p.icon.empty() && !kPictures.contains(files::extension(inside(p.icon)))) return "the icon must be a picture, such as a .png file";
        if (p.version.size() > 60 || p.author.size() > 200) return "the version or the author is too long";
        if (!p.texts.empty() && files::extension(inside(p.texts)) != ".csv") return "the table of texts must be a .csv file";
        if (!p.loadingScreen.empty() && p.loadingScreen != "none" && files::extension(inside(p.loadingScreen)) != ".prefab") return "the loading screen must be a prefab, or none";
        for (const auto* list : {&p.include, &p.leaveOut}) for (const std::string& f : *list) inside(f);
        for (size_t i = 0; i < p.settings.size(); ++i) {
            if (std::string problem = GameSettings::problem(p.settings[i]); !problem.empty()) return problem;
            for (size_t k = 0; k < i; ++k) if (p.settings[k].name == p.settings[i].name) return "there are two settings with the name \"" + p.settings[i].name + "\"";
        }
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}

Project loadProject(const std::string& requested) {
    const fs::path file = files::toPath(files::normalized(requested));
    if (files::extension(requested) != Project::kExtension) throw std::runtime_error("a project is a file that ends with .oryn, not " + files::fileName(requested));
    std::ifstream in(file, std::ios::binary);
    if (!in) throw std::runtime_error("there is no project file " + files::toUtf8(file));
    const json j = jsontext::parse<json>(files::rest(in));
    if (!j.is_object() || !j.contains("name")) throw std::runtime_error("this is not a project file");
    if (j.value("version", 1) > kVersion) throw std::runtime_error("the project was made by a newer version");

    Project p;
    p.folder     = files::normalized(files::toUtf8(file.parent_path()));
    p.file       = files::toUtf8(file.filename());
    p.name       = j.at("name").get<std::string>();
    p.startScene = j.value("startScene", "");
    p.assets     = inside(j.value("assets", p.assets));
    if (!p.startScene.empty()) p.startScene = inside(p.startScene);
    if (const auto w = j.find("window"); w != j.end()) p.window = {w->value("width", p.window.width), w->value("height", p.window.height), w->value("fullscreen", false)};
    for (const auto& [key, list] : {std::pair{"include", &p.include}, {"leaveOut", &p.leaveOut}}) {
        if (const auto it = j.find(key); it != j.end()) for (const json& f : *it) list->push_back(inside(f.get<std::string>()));
    }
    if (const auto it = j.find("input"); it != j.end()) {
        InputMap map;
        SceneJson::read(*it, map);
        p.input = std::move(map.actions);
    }
    p.hdr = j.value("hdr", false);
    p.version = j.value("gameVersion", "");  // "version" is that of the file
    p.author  = j.value("author", "");
    if (const std::string icon = j.value("icon", ""); !icon.empty()) p.icon = inside(icon);
    if (const std::string screen = j.value("loadingScreen", ""); !screen.empty()) p.loadingScreen = screen == "none" ? screen : inside(screen);
    if (const std::string texts = j.value("texts", ""); !texts.empty()) p.texts = inside(texts);
    if (const auto m = j.find("multiplayer"); m != j.end()) {
        const std::string kind = m->value("kind", "off");
        bool              known = false;
        for (int k = 0; k < static_cast<int>(Project::Multiplayer::Kind::Count); ++k) {
            if (kind == Project::multiplayerName(static_cast<Project::Multiplayer::Kind>(k))) p.multiplayer.kind = static_cast<Project::Multiplayer::Kind>(k), known = true;
        }
        if (!known) throw std::runtime_error("\"" + kind + "\" is no kind of multiplayer");
        p.multiplayer.maxPlayers = m->value("maxPlayers", p.multiplayer.maxPlayers);
        p.multiplayer.port       = m->value("port", p.multiplayer.port);
        p.multiplayer.version    = m->value("version", p.multiplayer.version);
    }
    if (const auto it = j.find("settings"); it != j.end()) for (const json& s : *it) p.settings.push_back(SceneJson::readSetting(s));
    if (const std::string problem = projectProblem(p); !problem.empty()) throw std::runtime_error(problem);
    return p;
}

void saveProject(const Project& p) {
    if (const std::string problem = projectProblem(p); !problem.empty()) throw std::runtime_error(problem);
    json j = {{"version", kVersion}, {"name", p.name}, {"startScene", p.startScene}, {"assets", p.assets},
              {"window", {{"width", p.window.width}, {"height", p.window.height}, {"fullscreen", p.window.fullscreen}}}};
    if (!p.include.empty()) j["include"] = p.include;
    if (!p.leaveOut.empty()) j["leaveOut"] = p.leaveOut;
    if (p.input) {
        InputMap map;
        map.actions = *p.input;
        j["input"]  = SceneJson::toJson(map);
    }
    if (p.hdr) j["hdr"] = true;
    if (!p.version.empty()) j["gameVersion"] = p.version;
    if (!p.author.empty()) j["author"] = p.author;
    if (!p.icon.empty()) j["icon"] = p.icon;
    if (!p.loadingScreen.empty()) j["loadingScreen"] = p.loadingScreen;
    if (!p.texts.empty()) j["texts"] = p.texts;
    if (!(p.multiplayer == Project::Multiplayer{})) {
        const auto& m    = p.multiplayer;
        j["multiplayer"] = {{"kind", Project::multiplayerName(m.kind)}, {"maxPlayers", m.maxPlayers}, {"port", m.port}, {"version", m.version}};
    }
    for (const GameSetting& s : p.settings) j["settings"].push_back(SceneJson::toJson(s));
    files::write(p.filePath(), j.dump(2) + "\n");
}

std::string findProject(const std::string& path) {
    std::error_code ec;
    fs::path        dir = files::toPath(files::normalized(path));
    if (!fs::is_directory(dir, ec)) dir = dir.parent_path();
    for (;; dir = dir.parent_path()) {
        std::vector<fs::path> found;
        for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (files::extension(files::toUtf8(it->path())) == Project::kExtension && it->is_regular_file(ec)) found.push_back(it->path());
        }
        std::sort(found.begin(), found.end());
        const auto same = std::find_if(found.begin(), found.end(), [&](const fs::path& f) { return f.stem() == dir.filename(); });
        if (!found.empty()) return files::toUtf8(same != found.end() ? *same : found.front());
        if (!dir.has_relative_path()) return "";
    }
}

Project createProject(const std::string& parent, const std::string& name) {
    if (const std::string problem = projectNameProblem(name); !problem.empty()) throw std::runtime_error(problem);
    std::error_code ec;
    if (!fs::is_directory(files::toPath(files::normalized(parent)), ec)) throw std::runtime_error("the folder does not exist: " + files::normalized(parent));
    Project p;
    p.name   = name;
    p.file   = name + Project::kExtension;
    p.folder = files::normalized(files::toUtf8(files::toPath(parent) / files::toPath(name)));
    const fs::path folder = files::toPath(p.folder);
    if (fs::exists(folder, ec) && !(fs::is_directory(folder, ec) && fs::is_empty(folder, ec))) throw std::runtime_error("there is something in the folder already: " + p.folder);
    fs::create_directories(folder / p.assets / "scripts", ec);
    if (!ec) fs::create_directories(folder / Project::kScenes, ec);
    if (ec) throw std::runtime_error("the folder could not be made: " + p.folder);
    files::write(p.path(".gitignore"), "# Finished games, and copies for code editors\n/build/\noryn.pyi\n");
    saveProject(p);
    return p;
}
