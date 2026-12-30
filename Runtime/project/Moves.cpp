#include "project/Moves.h"

#include "assets/JsonText.h"
#include "assets/AssetDatabase.h"
#include "assets/Files.h"
#include "audio/SoundLibrary.h"
#include "core/Jobs.h"
#include "render/MeshLibrary.h"
#include "render/SkyLibrary.h"
#include "render/TextureLibrary.h"
#include "scene/AssetUse.h"
#include "scene/Materials.h"
#include "scene/Prefabs.h"
#include "scene/SceneJson.h"
#include "script/Graph.h"
#include "terrain/TerrainData.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <optional>
#include <regex>
#include <set>
#include <stdexcept>
#include <string_view>
#include <thread>

namespace moves {
namespace {

namespace fs = std::filesystem;
using json   = nlohmann::ordered_json;

std::string generic(const fs::path& p) {
    const std::u8string s = p.generic_u8string();
    return {s.begin(), s.end()};
}

bool exists(const std::string& path) {
    std::error_code ec;
    return fs::exists(files::toPath(path), ec);
}

std::string stem(const std::string& path) { return files::toUtf8(files::toPath(files::fileName(path)).stem()); }

// The references in one file.
class Correction {
public:
    Correction(const Moved& moved, const std::string& file, const std::optional<Moved>& ground = {}) : moved_(moved), ground_(ground), folder_(files::toPath(file).parent_path()), now_(files::toPath(moved.of(file)).parent_path()) {}

    bool                         changed() const { return changed_; }
    const std::set<std::string>& unsure() const { return unsure_; }  // what has the text that names the scene, but may mean something else
    bool elsewhere() const { return folder_ != now_; }

    // The path as it has to be written now, if it has to change.
    std::optional<std::string> of(const std::string& written, bool onlyFiles = false) const {
        if (written.empty() || files::ofCamera(written)) return std::nullopt;
        const bool        absolute = files::toPath(written).is_absolute();
        const std::string before = files::normalized(files::toUtf8(folder_ / files::toPath(written))), after = ground_ && ground_->within(before) ? ground_->of(before) : moved_.of(before);
        if (after == before && (absolute || !elsewhere())) return std::nullopt;
        if (onlyFiles && !exists(before)) return std::nullopt;
        const fs::path    r    = files::toPath(after).lexically_relative(now_);
        const std::string text = absolute || r.empty() ? after : generic(r);
        return text == written ? std::nullopt : std::optional(text);
    }

    void path(json& value) {
        if (!value.is_string()) return;
        if (const auto text = of(value.get<std::string>())) value = *text, changed_ = true;
    }

    // A scene or prefab, or one entity in the same form.
    void entities(json& file) {
        SceneJson::forEachFile(file, [&](SceneJson::FileUse use, json& value, json& owner) {
            if (use == SceneJson::FileUse::Script && owner.is_object()) values(owner, files::normalized(files::toUtf8(folder_ / files::toPath(value.get<std::string>()))));
            path(value);
        });
        const auto list = file.find("entities");
        if (list == file.end() || !list->is_array()) return;
        for (json& e : *list) {
            if (!e.is_object()) continue;
            const std::vector<std::pair<std::string, std::string>> renamed = clips(e);
            if (const auto a = e.find("animation"); a != e.end()) rename(*a, renamed);
            const auto link = e.find("prefab");
            if (link == e.end() || !link->is_object()) continue;
            if (const auto f = link->find("file"); f != link->end()) path(*f);
            if (const auto own = link->find("changes"); own != link->end() && own->is_object()) {
                json as = {{"entities", json::array({std::move(*own)})}};
                entities(as);
                *own = std::move(as["entities"][0]);
                if (const auto a = own->find("animation"); a != own->end()) rename(*a, renamed);
            }
        }
    }

    // Files that nodes and variables name; those are relative to the graph.
    void graph(graph::Graph& g) {
        const auto text = [&](json& v) {
            if (!v.is_string() || v.get_ref<const std::string&>().size() > 500 || files::extension(v.get<std::string>()).empty()) return;
            if (const auto now = of(v.get<std::string>(), true)) v = *now, changed_ = true;
        };
        for (graph::Node& n : g.nodes) {
            for (auto& [name, v] : n.values) {
                if (scene(n.kind == "load_scene" ? "scene" : "", v, "node " + std::to_string(n.id))) continue;
                if (name != "code") text(v);
            }
        }
        for (graph::Variable& v : g.variables) if (!scene(v.name, v.value, "variable " + v.name)) text(v.value);
    }

    void gltf(json& file) {
        for (const char* key : {"buffers", "images"}) {
            const auto list = file.find(key);
            if (list == file.end() || !list->is_array()) continue;
            for (json& item : *list) {
                const auto uri = item.is_object() ? item.find("uri") : item.end();
                if (!item.is_object() || uri == item.end() || !uri->is_string() || uri->get_ref<const std::string&>().starts_with("data:")) continue;
                if (const auto text = of(decoded(uri->get<std::string>()))) *uri = encoded(*text), changed_ = true;
            }
        }
    }

    // .obj and .mtl: a word, perhaps some options, and the name of a file, which may contain spaces.
    std::string lines(const std::string& text) {
        std::string out;
        out.reserve(text.size());
        for (size_t at = 0; at < text.size();) {
            const size_t end = std::min(text.find('\n', at), text.size());
            std::string  line = text.substr(at, end - at), tail;
            while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) tail.insert(tail.begin(), line.back()), line.pop_back();
            const size_t first = line.find_first_not_of(" \t");
            if (first != std::string::npos && line[first] != '#' && std::isalpha(static_cast<unsigned char>(line[first])) && line.size() < 1000 && names(line.substr(first))) {
                for (size_t i = line.find_first_of(" \t", first); i != std::string::npos; i = line.find_first_of(" \t", i + 1)) {
                    const std::string name = line.substr(i + 1);
                    if (name.empty() || !exists(files::normalized(files::toUtf8(folder_ / files::toPath(name))))) continue;
                    if (const auto now = of(name)) line = line.substr(0, i + 1) + *now, changed_ = true;
                    break;
                }
            }
            out += line + tail;
            if (end < text.size()) out += '\n';
            at = end + 1;
        }
        return out;
    }

private:
    const Moved&          moved_;
    std::optional<Moved>  ground_;
    fs::path              folder_, now_;
    bool                  changed_ = false;
    std::set<std::string> unsure_;

    // A text that is the name of the scene. False if it isn't.
    bool scene(const std::string& property, json& v, const std::string& where) {
        if (files::extension(moved_.from) != ".scene" || !v.is_string()) return false;
        const std::string text = v.get<std::string>();
        const auto        now  = assets::renamedScene(moved_, text);
        if (!now) return false;
        if (moved_.names && assets::aboutScenes(property, text)) v = *now, changed_ = true;
        else unsure_.insert(where);
        return true;
    }

    static bool names(const std::string& line) {
        std::string word = line.substr(0, line.find_first_of(" \t"));
        std::ranges::transform(word, word.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return word == "mtllib" || word.starts_with("map_") || word == "bump" || word == "disp" || word == "decal" || word == "refl" || word == "norm";
    }

    // Files that a property of a script names; those are relative to the script.
    void values(json& script, const std::string& path) {
        const auto list = script.find("values");
        if (list == script.end() || !list->is_object()) return;
        const Correction own(moved_, path);
        for (auto& [name, v] : list->items()) {
            if (scene(name, v, name + " of " + files::fileName(path))) continue;
            if (!v.is_string() || v.get_ref<const std::string&>().size() > 500 || files::extension(v.get<std::string>()).empty()) continue;
            if (const auto text = own.of(v.get<std::string>(), true)) v = *text, changed_ = true;
        }
    }

    // Clips of a file are called like it, so they have other names now.
    std::vector<std::pair<std::string, std::string>> clips(const json& e) const {
        std::vector<std::pair<std::string, std::string>> renamed;
        const auto a = e.find("animation");
        if (a == e.end() || !a->is_object()) return renamed;
        const auto list = a->find("clipFiles");
        if (list == a->end() || !list->is_array()) return renamed;
        // The paths in it are the new ones by now.
        for (const json& f : *list) {
            if (!f.is_string()) continue;
            const std::string path = files::normalized(files::toUtf8(now_ / files::toPath(f.get<std::string>())));
            if (path == moved_.to && stem(moved_.from) != stem(moved_.to)) renamed.emplace_back(stem(moved_.from), stem(moved_.to));
        }
        return renamed;
    }
    void rename(json& j, const std::vector<std::pair<std::string, std::string>>& renamed) {
        if (renamed.empty()) return;
        if (j.is_object()) {
            for (auto& [key, value] : j.items()) {
                if (key != "clip" || !value.is_string()) {
                    rename(value, renamed);
                    continue;
                }
                const std::string name = value.get<std::string>();
                for (const auto& [from, to] : renamed) if (name == from || name.starts_with(from + "/")) value = to + name.substr(from.size()), changed_ = true;
            }
        } else if (j.is_array()) {
            for (json& item : j) rename(item, renamed);
        }
    }

    static std::string decoded(const std::string& uri) {
        std::string s;
        for (size_t i = 0; i < uri.size(); ++i) {
            if (uri[i] == '%' && i + 2 < uri.size() && std::isxdigit(static_cast<unsigned char>(uri[i + 1])) && std::isxdigit(static_cast<unsigned char>(uri[i + 2]))) {
                s += static_cast<char>(std::stoi(uri.substr(i + 1, 2), nullptr, 16));
                i += 2;
            } else {
                s += uri[i];
            }
        }
        return s;
    }
    static std::string encoded(const std::string& path) {
        std::string s;
        for (const char c : path) {
            if (std::string_view(" %#?\"<>").find(c) == std::string_view::npos) s += c;
            else s += '%', s += "0123456789ABCDEF"[static_cast<unsigned char>(c) >> 4], s += "0123456789ABCDEF"[c & 15];
        }
        return s;
    }
};

std::string textOf(const std::string& path) {
    const std::vector<uint8_t> data = files::read(path);
    return {data.begin(), data.end()};
}

// The text of a file with its references corrected; the same if there is nothing to do.
std::string corrected(const Moved& moved, const std::optional<Moved>& ground, const std::string& path, const std::string& text, std::set<std::string>& unsure) {
    Correction        c(moved, path, ground);
    const std::string kind = files::extension(path);
    if (kind == ".obj" || kind == ".mtl") return c.lines(text);
    if (kind == ".graph") {
        graph::Graph g = graph::read(text);
        c.graph(g);
        unsure = c.unsure();
        return c.changed() ? graph::write(g) : text;
    }
    if (!SceneJson::harmless(text)) throw std::runtime_error("it is damaged");
    json file = jsontext::parse<json>(text);
    if (!file.is_object()) return text;
    if (kind == ".gltf") {
        c.gltf(file);
    } else if (kind == materials::kExtension) {
        json as = {{"entities", json::array({{{"material", std::move(file)}}})}};
        c.entities(as);
        file = std::move(as["entities"][0]["material"]);
    } else {
        c.entities(file);
    }
    unsure = c.unsure();
    if (!c.changed()) return text;
    std::string now = file.dump(2, ' ', false, json::error_handler_t::replace);
    if (text.ends_with('\n')) now += '\n';
    return now;
}

// A game test says in which scene it takes place, and can expect another one. Everything else stays as it was written.
std::string test(const Moved& moved, const Project& project, const std::string& text) {
    static const std::regex kScene(R"re("scene"\s*:\s*("(?:[^"\\\n]|\\.){1,500}"))re");
    std::string             out;
    size_t                  at = 0;
    for (std::sregex_iterator it(text.begin(), text.end(), kScene), last; it != last; ++it) {
        const std::string          name = jsontext::parse<json>((*it)[1].str()).get<std::string>();
        std::optional<std::string> now;
        if (const std::string path = files::normalized(project.path(name)); path.size() == moved.from.size() && moved.within(path)) now = project.relative(moved.to);
        else if (moved.names && name.find_first_of("/\\") == std::string::npos) now = assets::renamedScene(moved, name);
        if (!now) continue;
        const auto place = static_cast<size_t>(it->position(1));
        out += text.substr(at, place - at) + json(*now).dump(-1, ' ', false, json::error_handler_t::replace);
        at = place + static_cast<size_t>(it->length(1));
    }
    return out + text.substr(at);
}

// Lines of a script that name a file by a path that is no longer right, or import the one that has another name.
std::string mentions(const Moved& moved, const std::string& path, const std::string& text) {
    static const std::regex kNames(R"re("([^"\n\\]{1,500}\.[A-Za-z0-9]{2,8})"|'([^'\n\\]{1,500}\.[A-Za-z0-9]{2,8})')re");
    static const std::regex kImport(R"re(^\s*(?:from|import)\s+([A-Za-z_][A-Za-z0-9_.]*))re");
    const Correction        c(moved, path);
    static const std::regex kText(R"re("([^"\n\\]{1,300})"|'([^'\n\\]{1,300})')re");
    const bool              module = files::extension(moved.from) == ".py", scene = files::extension(moved.from) == ".scene";
    std::string             lines;
    int                     number = 0, found = 0;
    for (size_t at = 0; at < text.size();) {
        const size_t      end  = std::min(text.find('\n', at), text.size());
        const std::string line = text.substr(at, end - at);
        at                     = end + 1;
        ++number;
        if (line.size() > 5000) continue;
        bool wrong = false;
        for (std::sregex_iterator it(line.begin(), line.end(), kNames), last; it != last && !wrong; ++it) wrong = c.of((*it)[1].matched ? (*it)[1].str() : (*it)[2].str(), true).has_value();
        // The name of a scene is any word, so the line has to be about scenes.
        if (scene && !wrong && assets::aboutScenes(line, "")) for (std::sregex_iterator it(line.begin(), line.end(), kText), last; it != last && !wrong; ++it) wrong = assets::renamedScene(moved, (*it)[1].matched ? (*it)[1].str() : (*it)[2].str()).has_value();
        std::smatch m;
        if (module && !wrong && path != moved.from && std::regex_search(line, m, kImport)) {
            const std::string name = m[1].str();
            wrong                  = name == stem(moved.from) || name.ends_with("." + stem(moved.from));
        }
        if (wrong && ++found <= 5) lines += (lines.empty() ? "" : ", ") + std::to_string(number);
    }
    return lines + (found > 5 ? "..." : "");
}

void checkName(const fs::path& path) {
    const std::string name = files::toUtf8(path.filename());
    if (name.empty() || name == "." || name == ".." || name.front() == ' ' || name.back() == ' ' || name.back() == '.') throw std::runtime_error("\"" + name + "\" cannot be the name of a file");
    for (const char c : name) if (std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos || static_cast<unsigned char>(c) < 32) throw std::runtime_error("the name \"" + name + "\" contains characters that are not possible in names of files");
}

}  // namespace

Plan plan(const Project& project, const std::string& requested, const std::string& target) {
    if (!project) throw std::runtime_error("this needs a project, as it says which scenes may use the file");
    if (requested.empty() || target.empty()) throw std::runtime_error("a name is missing");
    const std::string assets = files::normalized(project.path(project.assets));
    const auto        full   = [&](const std::string& p) {
        std::string s = files::normalized(files::toUtf8(files::toPath(assets) / files::toPath(p)));
        while (s.size() > 3 && (s.back() == '\\' || s.back() == '/')) s.pop_back();
        return s;
    };
    const bool scene  = files::extension(requested) == ".scene";
    const auto inside = [&](const std::string& p) { return p.size() > assets.size() + 1 && Moved{assets, assets}.within(p); };

    Plan plan;
    plan.moved.from = scene ? files::normalized(project.path(requested)) : full(requested);
    plan.moved.to   = scene ? "" : full(target);
    Moved&          m = plan.moved;
    std::error_code ec;
    if (scene) {
        if (project.relative(m.from).empty()) throw std::runtime_error("the scene is not in the project");
        std::string name = target;
        if (files::extension(name) != ".scene") name += ".scene";
        const fs::path folder = files::toPath(m.from).parent_path();
        m.to                  = files::normalized(files::toUtf8(name.find_first_of("/\\") == std::string::npos ? folder / files::toPath(name) : files::toPath(project.path(name))));
        if (files::toPath(m.to).parent_path() != folder) throw std::runtime_error("a scene stays in its folder, as scripts name others from there; only its name can change");
        if (stem(m.to).empty() || stem(m.to).starts_with(".")) throw std::runtime_error("a name is missing");
    }
    if (!scene && !inside(m.from)) throw std::runtime_error("only files in the asset folder of the project can be moved");
    if (!exists(m.from)) throw std::runtime_error("there is no file " + project.relative(m.from));
    const bool folder = !scene && fs::is_directory(files::toPath(m.from), ec);
    const bool same   = exists(m.to) && fs::equivalent(files::toPath(m.from), files::toPath(m.to), ec);  // only A instead of a
    if (!scene && !same && (target.back() == '/' || target.back() == '\\' || fs::is_directory(files::toPath(m.to), ec))) m.to = files::normalized(files::toUtf8(files::toPath(m.to) / files::toPath(m.from).filename()));
    if (!scene && !inside(m.to)) throw std::runtime_error("the new place has to be in the asset folder of the project, too");
    if (m.from == m.to) throw std::runtime_error("that is where it is already");
    if (scene) checkName(files::toPath(m.to));
    else for (fs::path p = files::toPath(m.to); p != files::toPath(assets) && p.has_relative_path(); p = p.parent_path()) checkName(p);
    if (!folder && files::extension(m.from) != files::extension(m.to)) throw std::runtime_error("the name has to end with " + files::extension(m.from) + ", because this says what is in the file");
    if (!folder && files::extension(m.from) == Project::kExtension) throw std::runtime_error("projects cannot be moved like this");
    if (folder && !same && m.within(m.to)) throw std::runtime_error("a folder cannot be moved into itself");
    if (!same && exists(m.to)) throw std::runtime_error("there is a file " + project.relative(m.to) + " already");

    if (scene) {
        const auto ground = [](const std::string& s) { return files::normalized(files::toUtf8(files::toPath(s).parent_path() / files::toPath(SceneJson::terrainFile(s)))); };
        if (exists(ground(m.from))) {
            plan.ground = Moved{ground(m.from), ground(m.to)};
            if (!same && exists(plan.ground->to)) throw std::runtime_error("there is a file " + project.relative(plan.ground->to) + " already");
        }
        const std::vector<std::string> scenes = project.scenes();
        const std::string              own    = project.relative(m.from);
        m.names = std::ranges::none_of(scenes, [&](const std::string& s) { return s != own && assets::renamedScene(m, stem(s)); });
        if (!m.names) plan.notes.push_back("there is another scene called " + stem(m.from) + " in a different folder, so scripts and graphs may mean either");
    }

    // All files that may refer to it. Finished games are copies of their own.
    std::vector<std::string> paths;
    for (fs::recursive_directory_iterator it(files::toPath(project.folder), fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = files::toUtf8(it->path().filename());
        if (it->is_directory(ec)) {
            if (name.starts_with(".") || name == "__pycache__" || (it.depth() == 0 && name == "build")) it.disable_recursion_pending();
            continue;
        }
        const std::string kind = files::extension(name);
        if (kind == ".scene" || kind == ".prefab" || kind == ".material" || kind == ".gltf" || kind == ".obj" || kind == ".mtl" || kind == ".py" || kind == ".graph" || (scene && kind == ".test")) paths.push_back(files::normalized(files::toUtf8(it->path())));
    }
    if (ec) throw std::runtime_error("the project folder cannot be read: " + ec.message());

    struct Found {
        std::string           before, now, note;
        std::set<std::string> unsure;
    };
    std::vector<Found> found(paths.size());
    const std::string  name = scene ? stem(m.from) : files::fileName(m.from);
    jobs::parallelFor(paths.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            Found&            f     = found[i];
            const std::string shown = project.relative(paths[i]), kind = files::extension(paths[i]);
            try {
                // Within a folder that moves as a whole, and in files that stay, only the name of what moves can matter.
                const bool moves = files::toPath(m.of(paths[i])).parent_path() != files::toPath(paths[i]).parent_path();
                f.before         = textOf(paths[i]);
                if (kind == ".py") {
                    if (const std::string lines = mentions(m, paths[i], f.before); !lines.empty()) f.note = shown + " has to be corrected by hand, line " + lines;
                    f.before.clear();
                    continue;
                }
                if (kind == ".test") {
                    f.now = test(m, project, f.before);
                    continue;
                }
                const auto letters = [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); };
                const bool named   = std::search(f.before.begin(), f.before.end(), name.begin(), name.end(), letters) != f.before.end();
                // Written differently, such as with %20 or \u00e4.
                const bool other = kind != ".mtl" && kind != ".obj" && (f.before.find('%') != std::string::npos || f.before.find("\\u") != std::string::npos);
                if (moves || named || other) f.now = corrected(m, plan.ground, paths[i], f.before, f.unsure);
                else f.now = f.before;
            } catch (const std::exception& e) {
                f.note = shown + " could not be looked at: " + e.what();
                f.now  = f.before;
            }
        }
    });
    for (size_t i = 0; i < paths.size(); ++i) {
        Found& f = found[i];
        if (!f.note.empty()) plan.notes.push_back(std::move(f.note));
        if (!f.unsure.empty()) {
            std::string where;
            size_t      count = 0;
            for (const std::string& u : f.unsure) if (++count <= 5) where += (where.empty() ? "" : ", ") + u;
            plan.notes.push_back(project.relative(m.of(paths[i])) + " has the text \"" + stem(m.from) + "\", which was left as it is; correct it if it means the scene: " + where + (count > 5 ? "..." : ""));
        }
        if (f.now == f.before) continue;
        plan.corrected.push_back(project.relative(paths[i]));
        plan.files.push_back({m.of(paths[i]), std::move(f.before), std::move(f.now)});
    }

    plan.project       = project;
    const auto correct = [&](std::string& relative) {
        const std::string before = files::normalized(project.path(relative)), now = m.of(before);
        if (!relative.empty() && now != before) relative = project.relative(now);
    };
    correct(plan.project.startScene);
    correct(plan.project.texts);
    correct(plan.project.icon);
    correct(plan.project.loadingScreen);
    for (std::string& s : plan.project.include) correct(s);
    for (std::string& s : plan.project.leaveOut) correct(s);
    return plan;
}

void perform(const Plan& plan) {
    const fs::path  from = files::toPath(plan.moved.from), to = files::toPath(plan.moved.to);
    std::error_code ec;
    fs::create_directories(to.parent_path(), ec);
    // Someone may be reading it at this moment, such as for its preview.
    for (int i = 0; i < 20; ++i) {
        fs::rename(from, to, ec);
        if (!ec) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    if (ec) throw std::runtime_error(files::fileName(plan.moved.from) + " could not be moved: " + ec.message());
    if (plan.ground) {
        fs::rename(files::toPath(plan.ground->from), files::toPath(plan.ground->to), ec);
        if (ec) {
            const std::string why = ec.message();
            fs::rename(to, from, ec);
            throw std::runtime_error(files::fileName(plan.ground->from) + " could not be moved: " + why);
        }
    }
    size_t done = 0;
    try {
        for (; done < plan.files.size(); ++done) files::write(plan.files[done].path, plan.files[done].now);
    } catch (const std::exception& e) {
        std::string problem = e.what();
        for (size_t i = 0; i < done; ++i) {
            try {
                files::write(plan.files[i].path, plan.files[i].before);
            } catch (const std::exception& again) {
                problem += std::string("; and ") + again.what();
            }
        }
        fs::rename(to, from, ec);
        if (!ec && plan.ground) fs::rename(files::toPath(plan.ground->to), files::toPath(plan.ground->from), ec);
        if (ec) problem += "; and it could not be moved back";
        throw std::runtime_error(problem);
    }
}

void inMemory(const Moved& moved) {
    TextureLibrary::moved(moved);
    MeshLibrary::moved(moved);
    SkyLibrary::moved(moved);
    SoundLibrary::moved(moved);
    materials::moved(moved);
    prefabs::moved(moved);
    if (files::extension(moved.from) == ".scene") {
        const auto ground = [](const std::string& s) { return files::toUtf8(files::toPath(s).parent_path() / files::toPath(SceneJson::terrainFile(s))); };
        terrain::moved(ground(moved.from), ground(moved.to));
    }
}

}  // namespace moves
