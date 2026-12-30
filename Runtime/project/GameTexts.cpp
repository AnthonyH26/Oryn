#include "project/GameTexts.h"

#include "assets/Files.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <set>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;
using json   = nlohmann::json;

bool hasLetters(const std::string& s) {
    return std::ranges::any_of(s, [](unsigned char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c >= 0xC3; });
}

// The literals in game.translate("...") and, in graphs, the texts of Translate nodes.
template <typename F>
void inScript(const std::string& text, const F& found) {
    constexpr std::string_view call = "translate(";
    for (size_t at = text.find(call); at != std::string::npos; at = text.find(call, at)) {
        at += call.size();
        while (at < text.size() && (text[at] == ' ' || text[at] == '\n' || text[at] == '\r' || text[at] == '\t')) ++at;
        if (at >= text.size() || (text[at] != '"' && text[at] != '\'')) continue;
        const char  quote = text[at++];
        std::string s;
        for (; at < text.size() && text[at] != quote && text[at] != '\n'; ++at) {
            if (text[at] != '\\' || at + 1 >= text.size()) s += text[at];
            else s += text[++at] == 'n' ? '\n' : text[at];
        }
        if (at < text.size() && text[at] == quote) found(s);
    }
}

}  // namespace

std::vector<gametexts::Found> gametexts::all(const Project& project) {
    std::vector<Found>    list;
    std::set<std::string> known;
    bool                  settings = false;
    const auto            add      = [&](const std::string& text, const std::string& where) {
        if (hasLetters(text) && known.insert(text).second) list.push_back({text, where});
    };
    const auto menus = [&](const std::string& file) {
        const json j = json::parse(files::read(project.path(file)), nullptr, false);
        const auto entities = j.is_object() ? j.find("entities") : j.end();
        if (!j.is_object() || entities == j.end() || !entities->is_array()) return;
        for (const json& e : *entities) {
            const auto ui = e.is_object() ? e.find("ui") : e.end();
            if (!e.is_object() || ui == e.end() || !ui->is_object()) continue;
            const auto        word    = [&](const char* key) { const auto it = ui->find(key); return it != ui->end() && it->is_string() ? it->get<std::string>() : std::string(); };
            const std::string setting = word("setting");
            settings |= !setting.empty();
            if (word("kind") != "field" && !setting.starts_with("key:")) add(word("text"), file);
        }
    };
    std::vector<std::string> prefabs, scripts;
    std::error_code          ec;
    for (fs::recursive_directory_iterator it(files::toPath(project.path(project.assets)), fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string path = files::toUtf8(it->path()), kind = files::extension(path);
        if (kind == ".prefab") prefabs.push_back(project.relative(path));
        else if (kind == ".py" || kind == ".graph") scripts.push_back(project.relative(path));
    }
    std::ranges::sort(prefabs);
    std::ranges::sort(scripts);
    const auto careful = [&](const std::string& file, const auto& read) {
        try {
            read(file);
        } catch (const std::exception&) {  // it is looked at next time
        }
    };
    for (const std::string& s : project.scenes()) careful(s, menus);
    for (const std::string& p : prefabs) careful(p, menus);
    for (const std::string& s : scripts) careful(s, [&](const std::string& file) {
        const std::vector<uint8_t> bytes = files::read(project.path(file));
        if (files::extension(file) == ".py") return inScript(std::string(bytes.begin(), bytes.end()), [&](const std::string& t) { add(t, file); });
        const json j = json::parse(bytes, nullptr, false);
        const auto each = [&](const auto& self, const json& x) -> void {
            if (x.is_object() && x.value("kind", json()) == "translate" && x.contains("values")) if (const json text = x["values"].value("text", json()); text.is_string()) add(text.get<std::string>(), file);
            if (x.is_structured()) for (const auto& [key, v] : x.items()) self(self, v);
        };
        each(each, j);
    });
    if (settings) {
        for (const char* t : {"On", "Off", "Press a key"}) add(t, "settings menu");
        for (const GameSetting& s : project.allSettings()) {
            if (s.players && s.kind == GameSetting::Kind::Choice && s.name != GameSettings::kResolution && s.name != GameSettings::kLanguage) for (const std::string& o : s.options) add(o, "settings menu");
        }
        if (!project.texts.empty()) add(GameSettings::kAutomatic, "settings menu");
    }
    return list;
}

std::vector<gametexts::Found> gametexts::missing(const Project& project, const TextTable& table) {
    std::set<std::string> known;
    for (const TextTable::Row& r : table.rows) known.insert(r.texts[0]);
    std::vector<Found> list = all(project);
    std::erase_if(list, [&](const Found& f) { return known.contains(f.text); });
    return list;
}

Project gametexts::write(const Project& project, const TextTable& table) {
    if (const std::string problem = table.problem(); !problem.empty()) throw std::runtime_error(problem);
    Project p = project;
    if (p.texts.empty()) p.texts = kUsual;
    std::error_code ec;
    fs::create_directories(files::toPath(p.path(p.texts)).parent_path(), ec);
    files::write(p.path(p.texts), table.write());
    return p;
}
