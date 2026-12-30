#include "build/GameBuilder.h"

#include "assets/AssetDatabase.h"
#include "assets/Files.h"
#include "assets/FontFile.h"
#include "assets/ModelImporter.h"
#include "assets/Sound.h"
#include "build/PrepareAssets.h"
#include "build/ProgramDetails.h"
#include "core/Jobs.h"
#include "scene/Materials.h"
#include "scene/Prefabs.h"
#include "scene/SceneJson.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <map>
#include <numeric>
#include <regex>
#include <set>
#include <stdexcept>

namespace {

using json = SceneJson::json;
namespace fs = std::filesystem;

constexpr const char* kData     = "game";             // folder of the game's own files; see player/main.cpp
constexpr const char* kManifest = "game/build.json";  // what the folder consists of, so that the next build can replace it
constexpr int         kPrepared = 2;                  // increase it when files have to be prepared again, also by changes to importing

struct Use {
    bool model = false, clips = false, color = false, data = false, copy = false;
    bool sky = false;      // needs the file as it is
    bool guessed = false;  // from the text of a script, which may mean something else
    std::set<std::string> parts = {};  // of a model, that are used by themselves
};

std::string utf8(const fs::path& p) { return files::toUtf8(p); }
std::string slashes(std::string s) {
    std::replace(s.begin(), s.end(), '\\', '/');
    return s;
}

uint64_t hash(const std::string& s) {
    uint64_t h = 14695981039346656037ull;
    for (const unsigned char c : s) h = (h ^ c) * 1099511628211ull;
    return h;
}
std::string hex(uint64_t v) {
    char text[17];
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(v));
    return text;
}

class Builder {
public:
    Builder(const GameBuildOptions& options, GameBuildProgress& progress) : options_(options), project_(options.project), progress_(progress) {}

    GameBuildResult run() {
        const auto start = std::chrono::steady_clock::now();
        if (const std::string problem = projectProblem(project_); !problem.empty()) throw std::runtime_error(problem);
        if (options_.server && !project_.multiplayer.dedicated()) throw std::runtime_error("the project doesn't use dedicated servers; see Multiplayer in its settings");
        progress_.say("Looking for what the game needs");
        checkProgram();
        checkOutput();
        readScenes();
        for (const std::string& f : project_.include) include(f);
        addLicences();
        prepareAll();
        progress_.say("Writing the game");
        writeGame();
        result_.seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
        progress_.fraction = 1.0f;
        return std::move(result_);
    }

private:
    void stopIfCancelled() const {
        if (progress_.cancel) throw std::runtime_error("cancelled");
    }
    void note(const std::string& text) {
        if (std::find(result_.notes.begin(), result_.notes.end(), text) == result_.notes.end()) result_.notes.push_back(text);
    }
    std::string shown(const std::string& path) const {
        const std::string r = project_.relative(path);
        return r.empty() ? path : r;
    }

    // ---- What there is ----

    void checkProgram() const {
        std::error_code ec;
        for (const char* file : {"OrynPlayer.exe", "redist/licences.txt"}) {
            if (!fs::exists(files::toPath(options_.programFolder) / file, ec)) throw std::runtime_error(std::string(file) + " is missing beside the editor; build the whole engine again");
        }
    }

    // Nothing that this did not make may be lost.
    void checkOutput() {
        const fs::path  out = files::toPath(options_.output = files::normalized(options_.output));
        std::error_code ec;
        if (!out.has_relative_path()) throw std::runtime_error("the game needs a folder of its own");
        const fs::path up = files::toPath(project_.folder).lexically_relative(out);
        if (!up.empty() && *up.begin() != "..") throw std::runtime_error("the game cannot be put into the folder of its own project, but into one beneath it");
        for (const std::string& own : {project_.path(project_.assets), project_.path(Project::kScenes)}) {
            const fs::path r = out.lexically_relative(files::toPath(own));
            if (!r.empty() && *r.begin() != "..") throw std::runtime_error("the game cannot be put among the assets or scenes of its project");
        }
        if (!fs::exists(out, ec)) return;
        if (!fs::is_directory(out, ec)) throw std::runtime_error("there is a file with the name of the folder: " + options_.output);
        if (fs::is_empty(out, ec)) return;
        try {
            std::ifstream in(out / kManifest, std::ios::binary);
            const json    manifest = json::parse(in);  // has to outlive the loop
            for (const json& f : manifest.at("files")) {
                const std::string name = f.get<std::string>();
                const fs::path    p    = files::toPath(name).lexically_normal();
                if (p.empty() || p.is_absolute() || p.has_root_name() || p.has_root_directory() || *p.begin() == "..") throw std::runtime_error("bad path");
                before_.insert(slashes(utf8(p)));
            }
        } catch (const std::exception&) {
            throw std::runtime_error("the folder has something else in it, not an earlier build: " + options_.output);
        }
    }

    void readScenes() {
        if (project_.startScene.empty()) throw std::runtime_error("the project has no start scene");
        for (const std::string& s : project_.scenes()) {
            if (s != project_.startScene && std::find(project_.leaveOut.begin(), project_.leaveOut.end(), s) != project_.leaveOut.end()) continue;
            stopIfCancelled();
            const std::string path = project_.path(s);
            json              scene;
            try {
                std::ifstream in(files::toPath(path), std::ios::binary);
                scene = json::parse(in);
                if (!scene.is_object() || !scene.contains("entities")) throw std::runtime_error("it is not a scene");
            } catch (const std::exception& e) {
                throw std::runtime_error("the scene " + s + " cannot be read: " + e.what());
            }
            for (json& e : scene["entities"]) if (e.is_object()) e.erase("prefab"), e.erase("locked"), e.erase("hidden");  // the copies are complete
            useFiles(scene, path, s);
            scenes_[s] = scene.dump();
            result_.scenes.push_back(s);
        }
        if (!options_.server && !project_.loadingScreen.empty() && project_.loadingScreen != "none" && !prefab(project_.path(project_.loadingScreen))) note("The loading screen is missing: " + project_.loadingScreen);
        if (!project_.texts.empty() && !need(project_.path(project_.texts), {.copy = true})) note("The table of texts is missing: " + project_.texts);
        if (!scenes_.count(project_.startScene)) throw std::runtime_error("the start scene is missing: " + project_.startScene);
    }

    // Notes the files that a scene or prefab uses, and changes their paths in it to those in the game.
    void useFiles(json& scene, const std::string& path, const std::string& s) {
            const fs::path folder = files::toPath(path).parent_path(), target = files::toPath(s).parent_path();
            SceneJson::forEachFile(scene, [&](SceneJson::FileUse use, json& value, json& owner) {
                using F = SceneJson::FileUse;
                if (options_.server && (use == F::ColorMap || use == F::DataMap || use == F::Sky)) {  // nobody sees them there
                    value = "";
                    return;
                }
                const std::string asset = files::normalized(utf8(folder / files::toPath(value.get<std::string>())));
                if (use == F::Material) {
                    if (!material(asset)) note(s + " refers to a file that is missing: " + shown(asset));
                    value = slashes(utf8(files::toPath(place(asset)).lexically_relative(target)));
                    return;
                }
                if (!need(asset, use == F::Model ? Use{.model = true} : use == F::Clips ? Use{.clips = true} : use == F::ColorMap ? Use{.color = true} : use == F::DataMap ? Use{.data = true} : use == F::Sky ? Use{.copy = true, .sky = true} : Use{.copy = true})) {
                    note(s + " refers to a file that is missing: " + shown(asset));
                }
                if (use == F::Script && owner.is_object() && owner.contains("values") && owner["values"].is_object()) {
                    for (const auto& [name, v] : owner["values"].items()) if (v.is_string()) guess(v.get<std::string>(), files::toPath(asset).parent_path());
                }
                // Files keep their places, except those from outside of the project.
                value = slashes(utf8(files::toPath(place(asset)).lexically_relative(target)));
            });
    }

    // One that a script places.
    bool prefab(const std::string& path) {
        std::error_code ec;
        if (!fs::is_regular_file(files::toPath(path), ec)) return false;
        const std::string s = place(path);
        if (scenes_.count(s)) return true;
        try {
            std::ifstream in(files::toPath(path), std::ios::binary);
            json          file = json::parse(in);
            scenes_[s]         = "";
            useFiles(file, path, s);
            scenes_[s] = file.dump();
        } catch (const std::exception& e) {
            throw std::runtime_error("the prefab " + shown(path) + " cannot be read: " + e.what());
        }
        return true;
    }

    // Its textures are files of the game, too.
    bool material(const std::string& path) {
        std::error_code ec;
        if (!fs::is_regular_file(files::toPath(path), ec)) return false;
        const std::string s = place(path);
        if (scenes_.count(s)) return true;
        try {
            std::ifstream in(files::toPath(path), std::ios::binary);
            json          file = {{"entities", json::array({{{"material", json::parse(in)}}})}};
            useFiles(file, path, s);
            scenes_[s] = file["entities"][0]["material"].dump();
        } catch (const std::exception& e) {
            throw std::runtime_error("the material " + shown(path) + " cannot be read: " + e.what());
        }
        return true;
    }

    // Where a file is in the game, relative to its folder of data.
    std::string place(const std::string& path) {
        if (const std::string r = project_.relative(path); !r.empty()) return r;
        note("This file is not in the project folder, and gets lost when that is moved: " + path);
        return "external/" + hex(hash(slashes(utf8(files::toPath(path).parent_path())))).substr(0, 8) + "/" + files::fileName(path);
    }

    // False if there is no such file.
    bool need(const std::string& path, const Use& use) {
        if (const PartPath p = splitPart(path); !p.part.empty()) {
            Use part   = use;
            part.model = part.clips = false;
            part.parts = {p.part};
            return need(p.file, part);
        }
        std::error_code ec;
        if (!fs::is_regular_file(files::toPath(path), ec)) return false;
        const auto [it, added] = uses_.try_emplace(path, use);
        Use& u                 = it->second;
        if (added && isScriptFile(path)) script(path);
        if (added) return true;
        u.model |= use.model;
        u.clips |= use.clips;
        u.color |= use.color;
        u.data |= use.data;
        u.copy |= use.copy;
        u.sky |= use.sky;
        u.guessed &= use.guessed;
        u.parts.insert(use.parts.begin(), use.parts.end());
        return true;
    }

    // By its name, when it is not known what it is for.
    bool needAny(const std::string& path, bool guessed) {
        if (prefabs::isPrefabFile(path)) return prefab(path);
        if (materials::isMaterialFile(path)) return material(path);
        if (isModelFile(path)) return need(path, {.model = true, .clips = files::extension(path) != ".obj", .guessed = guessed});
        if (files::extension(path) == ".hdr") return need(path, {.copy = true, .sky = true, .guessed = guessed});
        if (isTextureFile(path)) return need(path, {.color = true, .guessed = guessed});
        return need(path, {.copy = true, .guessed = guessed});
    }

    void guess(const std::string& text, const fs::path& folder) {
        if (text.empty() || text.size() > 500 || !(isModelFile(text) || isTextureFile(text) || isSoundFile(text) || isFontFile(text) || prefabs::isPrefabFile(text) || materials::isMaterialFile(text))) return;
        needAny(files::normalized(utf8(folder / files::toPath(text))), true);
    }

    void script(const std::string& path) {
        usesPython_                      = true;
        const fs::path             folder = files::toPath(path).parent_path();
        const std::vector<uint8_t> data   = files::read(path);
        const std::string          source(data.begin(), data.end());
        static const std::regex    kNames(R"re("([^"\n\\]{1,500}\.[A-Za-z0-9]{2,6})"|'([^'\n\\]{1,500}\.[A-Za-z0-9]{2,6})')re");
        for (std::sregex_iterator it(source.begin(), source.end(), kNames), end; it != end; ++it) guess((*it)[1].matched ? (*it)[1].str() : (*it)[2].str(), folder);

        // It may import others beside it.
        if (project_.relative(path).empty() || files::extension(path) != ".py") return;
        std::error_code ec;
        for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().extension() == ".py") need(files::normalized(utf8(it->path())), {.copy = true});
        }
    }

    void include(const std::string& relative) {
        const std::string path = project_.path(relative);
        std::error_code   ec;
        if (!fs::is_directory(files::toPath(path), ec)) {
            if (!needAny(path, false)) note("A file to include is missing: " + relative);
            return;
        }
        for (fs::recursive_directory_iterator it(files::toPath(path), fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->is_regular_file(ec)) needAny(files::normalized(utf8(it->path())), false);
        }
    }

    // Texts that say who made an asset and what is allowed have to come along with it.
    void addLicences() {
        std::set<std::string> folders, found;
        for (const auto& [path, use] : uses_) folders.insert(utf8(files::toPath(path).parent_path()));
        for (const std::string& folder : folders) {
            std::error_code ec;
            for (fs::directory_iterator it(files::toPath(folder), ec), end; !ec && it != end; it.increment(ec)) {
                const std::string path = files::normalized(utf8(it->path())), type = files::extension(path);
                std::string       name = files::fileName(path);
                std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                const bool text = type.empty() || type == ".txt" || type == ".md";
                if (text && (name.find("licen") != std::string::npos || name.find("credits") != std::string::npos || name.starts_with("copying"))) found.insert(path);
            }
        }
        for (const std::string& path : found) need(path, {.copy = true});
    }

    // ---- Preparing ----

    struct Item {
        const std::string* path;
        Use                use;
        std::string        from;  // the file to be copied into the game: prepared, or the original
    };

    void prepareAll() {
        for (const auto& [path, use] : uses_) items_.push_back({&path, use, path});
        result_.assets = static_cast<int>(items_.size());
        std::error_code ec;
        fs::create_directories(files::toPath(options_.cacheFolder), ec);
        // One after another, because each of them uses all cores.
        for (size_t i = 0; i < items_.size(); ++i) {
            stopIfCancelled();
            Item& item = items_[i];
            progress_.fraction = 0.05f + 0.85f * static_cast<float>(i) / static_cast<float>(items_.size());
            if (item.use.sky) continue;
            if (item.use.copy && !(item.use.model || item.use.clips || item.use.color || item.use.data)) continue;
            progress_.say("Preparing " + files::fileName(*item.path));
            try {
                item.from = prepareOne(*item.path, item.use);
            } catch (const std::exception& e) {
                if (!item.use.guessed) note(shown(*item.path) + " cannot be used: " + e.what());
                item.from.clear();
            }
        }
    }

    std::string prepareOne(const std::string& path, const Use& use) {
        const bool        model = isModelFile(path);
        const std::string flags = std::string(use.model ? "m" : "") + (use.clips ? "c" : "") + (use.color ? "s" : "") + std::accumulate(use.parts.begin(), use.parts.end(), std::string(), [](std::string all, const std::string& p) { return std::move(all) + "#" + p; });
        const fs::path    base  = files::toPath(options_.cacheFolder) / hex(hash(path + "|" + flags));
        fs::path          data = base, info = base;
        data += ".bin";
        info += ".json";
        std::error_code ec;
        try {
            std::ifstream in(info, std::ios::binary);
            const json    j  = json::parse(in);
            bool          ok = j.at("version") == kPrepared && j.at("path") == path && fs::file_size(data) == j.at("size").get<uint64_t>();
            for (const json& s : j.at("sources")) ok = ok && files::stamp(s[0].get<std::string>()) == files::Stamp{s[0].get<std::string>(), s[1].get<uint64_t>(), s[2].get<int64_t>()};
            if (ok) return utf8(data);
        } catch (const std::exception&) {
            // Not there yet, or not to be trusted.
        }
        // The state before reading: if a file changes in the meantime, it is prepared again next time.
        const files::Stamp       self = files::stamp(path);
        std::vector<uint8_t>     out;
        std::vector<std::string> sources;
        if (model) {
            prepare::Model m = prepare::model(path, use.model, use.clips, use.parts);
            out              = std::move(m.data);
            sources          = std::move(m.sources);
        } else out = prepare::texture(path, use.color);
        json j = {{"version", kPrepared}, {"path", path}, {"size", out.size()}, {"sources", json::array({json::array({self.path, self.size, self.modified})})}};
        for (const std::string& s : sources) {
            if (s == path) continue;
            const files::Stamp stamp = files::stamp(s);
            j["sources"].push_back(json::array({stamp.path, stamp.size, stamp.modified}));
        }
        fs::remove(info, ec);  // so that it never describes other data
        files::write(utf8(data), std::string(reinterpret_cast<const char*>(out.data()), out.size()));
        files::write(utf8(info), j.dump());
        ++result_.prepared;
        return utf8(data);
    }

    // ---- Writing ----

    void add(const std::string& relative) { written_.insert(relative); }
    fs::path target(const std::string& relative) {
        const fs::path  file = files::toPath(options_.output) / files::toPath(relative);
        std::error_code ec;
        fs::create_directories(file.parent_path(), ec);
        if (ec) throw std::runtime_error("the folder could not be made: " + utf8(file.parent_path()));
        return file;
    }
    void copy(const std::string& from, const std::string& relative) {
        stopIfCancelled();
        const fs::path  source = files::toPath(from), file = target(relative);
        std::error_code ec;
        add(relative);
        // Files are the same as before if size and time are.
        const files::Stamp a = files::stamp(from), b = files::stamp(utf8(file));
        if (b.modified && a.size == b.size && a.modified == b.modified) return;
        fs::copy_file(source, file, fs::copy_options::overwrite_existing, ec);
        if (ec) throw std::runtime_error(utf8(file) + " could not be written; is the game still running? (" + ec.message() + ")");
        fs::last_write_time(file, fs::last_write_time(source, ec), ec);
        fs::permissions(file, fs::perms::owner_write, fs::perm_options::add, ec);
    }
    void copyFolder(const fs::path& from, const std::string& relative) {
        for (const auto& entry : fs::recursive_directory_iterator(from)) {
            if (entry.is_regular_file()) copy(utf8(entry.path()), relative + slashes(utf8(entry.path().lexically_relative(from))));
        }
    }

    // The player with the icon and the name of the game, kept as long as nothing of that changes.
    std::string ownProgram(const std::string& player, const std::string& file) {
        const files::Stamp made = files::stamp(player);
        ProgramDetails     d{project_.name, project_.version, project_.author, file, ""};
        std::string        key = "1|" + std::to_string(made.size) + "|" + std::to_string(made.modified) + "|" + d.name + "|" + d.version + "|" + d.author + "|" + file;
        if (!project_.icon.empty()) {
            const std::string icon = project_.path(project_.icon);
            if (const files::Stamp s = files::stamp(icon); s.modified) d.icon = icon, key += "|" + icon + "|" + std::to_string(s.size) + "|" + std::to_string(s.modified);
            else note("The icon is missing: " + project_.icon);
        }
        const fs::path  folder = files::toPath(options_.cacheFolder) / "programs", kept = folder / (hex(hash(key)) + ".exe"), fresh = folder / (hex(hash(key)) + ".new.exe");
        std::error_code ec;
        if (fs::exists(kept, ec)) return utf8(kept);
        fs::create_directories(folder, ec);
        fs::copy_file(files::toPath(player), fresh, fs::copy_options::overwrite_existing, ec);
        if (ec) throw std::runtime_error(utf8(fresh) + " could not be written (" + ec.message() + ")");
        fs::permissions(fresh, fs::perms::owner_write, fs::perm_options::add, ec);
        try {
            writeDetails(utf8(fresh), d);
        } catch (const std::exception& e) {
            if (d.icon.empty()) throw;
            note("The icon could not be used: " + std::string(e.what()));  // a game without it is better than none
            d.icon.clear();
            writeDetails(utf8(fresh), d);
            return utf8(fresh);
        }
        fs::rename(fresh, kept, ec);
        return utf8(ec ? fresh : kept);
    }

    void writeGame() {
        const fs::path    programs = files::toPath(options_.programFolder);
        const std::string data     = std::string(kData) + "/", program = project_.name + (options_.server ? " Server.exe" : ".exe");
        // From here on, the folder is a build, even if this one does not get to its end.
        std::set<std::string> known = before_;
        auto manifest = [&](const std::set<std::string>& list) {
            files::write(utf8(target(kManifest)), json{{"game", project_.name}, {"files", list}}.dump(1));
        };
        known.insert(kManifest);
        known.insert(program);
        for (const Item& i : items_) if (!i.from.empty()) known.insert(data + place(*i.path));
        for (const auto& [name, text] : scenes_) known.insert(data + name);
        if (options_.server) known.insert(data + Project::kServer);
        manifest(known);

        copy(ownProgram(utf8(programs / "OrynPlayer.exe"), program), program);
        for (const auto& entry : fs::directory_iterator(programs)) {
            const std::string name = files::fileName(utf8(entry.path()));
            if (name.starts_with("python3") && files::extension(name) == ".dll") copy(utf8(entry.path()), name);
        }
        for (const auto& entry : fs::directory_iterator(programs / "redist")) copy(utf8(entry.path()), files::fileName(utf8(entry.path())));
        if (usesPython_) copyFolder(programs / "python", "python/");

        for (const Item& i : items_) if (!i.from.empty()) copy(i.from, data + place(*i.path));
        for (const auto& [name, text] : scenes_) {
            files::write(utf8(target(data + name)), text);
            add(data + name);
        }
        Project own = project_;
        own.folder  = utf8(files::toPath(options_.output) / kData);
        own.file    = Project::kFinished;
        own.include.clear();
        own.leaveOut.clear();
        own.icon.clear();  // it is in the program
        saveProject(own);
        add(data + Project::kFinished);
        if (options_.server) {
            files::write(utf8(target(data + Project::kServer)), "With this file, the program is a server without a window.\n");
            add(data + Project::kServer);
        }
        add(kManifest);

        // What an earlier build had, but this one doesn't.
        std::error_code ec;
        for (const std::string& old : before_) {
            if (written_.count(old)) continue;
            fs::path file = files::toPath(options_.output) / files::toPath(old);
            fs::remove(file, ec);
            for (file = file.parent_path(); file != files::toPath(options_.output) && fs::is_empty(file, ec) && !ec; file = file.parent_path()) fs::remove(file, ec);
        }
        manifest(written_);
        for (const std::string& f : written_) {
            const uintmax_t size = fs::file_size(files::toPath(options_.output) / files::toPath(f), ec);
            if (!ec) result_.bytes += size;
        }
        result_.folder  = options_.output;
        result_.program = utf8(files::toPath(options_.output) / files::toPath(program));
    }

    GameBuildOptions                   options_;
    const Project&                     project_;
    GameBuildProgress&                 progress_;
    GameBuildResult                    result_;
    std::map<std::string, Use>         uses_;     // by absolute path
    std::map<std::string, std::string> scenes_;   // and prefabs and materials: text, by path in the project
    std::vector<Item>                  items_;
    std::set<std::string>              before_, written_;  // files of the previous build and of this one, relative to the output
    bool                               usesPython_ = false;
};

}  // namespace

GameBuildResult buildGame(const GameBuildOptions& options, GameBuildProgress& progress) { return Builder(options, progress).run(); }
