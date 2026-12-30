#include "runtime/SavedGames.h"

#include "assets/Files.h"
#include "assets/Image.h"
#include "assets/JsonText.h"
#include "core/Jobs.h"
#include "project/Project.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <stdexcept>

namespace {

namespace fs = std::filesystem;

constexpr int         kVersion   = 3;
constexpr const char* kExtension = ".save";

oryn::SavedGame readHeader(std::istream& in, const std::string& name) {
    std::string line;
    if (!std::getline(in, line)) throw std::runtime_error("the file is empty");
    const auto j = SavedGames::json::parse(line);
    if (!j.is_object() || !j.contains("savedGame")) throw std::runtime_error("this is not a saved game");
    if (j["savedGame"].get<int>() > kVersion) throw std::runtime_error("it was saved by a newer version of the game");
    return {name, j.at("scene").get<std::string>(), j.at("date").get<double>(), j.at("time").get<float>()};
}

}  // namespace

std::string SavedGames::nameProblem(const std::string& name) { return name.empty() ? "a saved game needs a name" : projectNameProblem(name); }

std::string SavedGames::path(const std::string& name) const { return files::toUtf8(files::toPath(folder_) / files::toPath(name + kExtension)); }

std::vector<oryn::SavedGame> SavedGames::list() const {
    std::vector<oryn::SavedGame> found;
    std::error_code              ec;
    for (fs::directory_iterator it(files::toPath(folder_), ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().extension() != kExtension) continue;
        try {
            std::ifstream in(it->path(), std::ios::binary);
            found.push_back(readHeader(in, files::toUtf8(it->path().stem())));
        } catch (const std::exception&) {  // not one of ours, or damaged
        }
    }
    std::sort(found.begin(), found.end(), [](const auto& a, const auto& b) { return a.date != b.date ? a.date > b.date : a.name < b.name; });
    return found;
}

bool SavedGames::exists(const std::string& name) const {
    std::error_code ec;
    return !folder_.empty() && nameProblem(name).empty() && fs::is_regular_file(files::toPath(path(name)), ec);
}

bool SavedGames::remove(const std::string& name) const {
    std::error_code ec;
    if (!exists(name)) return false;
    fs::remove(files::toPath(groundFile(name)), ec);
    return fs::remove(files::toPath(path(name)), ec);
}

namespace {

// Like dump(), but on all cores: what games keep is mostly a few very long lists.
std::string textOf(const SavedGames::json& j) {
    constexpr size_t kMany = 256;
    const auto       plain = [](const SavedGames::json& x) { return x.dump(-1, ' ', false, SavedGames::json::error_handler_t::replace); };
    std::string      out;
    if (j.is_array() && j.size() > kMany) {
        std::vector<std::string> parts((j.size() + kMany - 1) / kMany);
        jobs::parallelFor(j.size(), kMany, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) parts[begin / kMany] += (i ? "," : "") + plain(j[i]);
        });
        size_t size = 2;
        for (const std::string& p : parts) size += p.size();
        out.reserve(size);
        out += '[';
        for (const std::string& p : parts) out += p;
        return out += ']';
    }
    if (!j.is_object()) return plain(j);
    out = "{";
    for (const auto& [key, value] : j.items()) out += (out.size() > 1 ? "," : "") + plain(key) + ":" + textOf(value);
    return out += '}';
}

}  // namespace

void SavedGames::write(const oryn::SavedGame& about, const json& content) const {
    if (folder_.empty()) throw std::runtime_error("there is no folder for saved games");
    if (const std::string problem = nameProblem(about.name); !problem.empty()) throw std::runtime_error(problem);
    const json        header = {{"savedGame", kVersion}, {"scene", about.scene}, {"date", about.date}, {"time", about.time}};
    // The first line can be read as it is; the rest takes a tenth of the space when it is packed.
    const std::string text   = textOf(content);
    const auto        packed = pack(text.data(), text.size());
    const fs::path    file   = files::toPath(path(about.name));
    fs::create_directories(file.parent_path());
    fs::path temp = file;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary);
        out << header.dump() << '\n';
        out.write(reinterpret_cast<const char*>(packed.data()), static_cast<std::streamsize>(packed.size()));
        out.close();
        if (!out) throw std::runtime_error("the file could not be written");
    }
    fs::rename(temp, file);
}

std::string SavedGames::groundFile(const std::string& name) const { return files::normalized(files::toUtf8(files::toPath(folder_) / files::toPath(name + ".terrain"))); }

void SavedGames::keepGrounds(const std::string& name, const std::vector<TerrainPtr>& grounds) const {
    std::error_code ec;
    if (grounds.empty()) fs::remove(files::toPath(groundFile(name)), ec);
    else terrain::save(groundFile(name), grounds);
}

SavedGames::json SavedGames::read(const std::string& name, oryn::SavedGame& about) const {
    if (!exists(name)) throw std::runtime_error("there is no saved game \"" + name + "\"");
    std::ifstream in(files::toPath(path(name)), std::ios::binary);
    about = readHeader(in, name);
    const std::string rest = files::rest(in);
    const auto*       data = reinterpret_cast<const uint8_t*>(rest.data());
    if (!isPacked(data, rest.size())) return jsontext::parse<json>(rest);  // up to version 2
    const auto text = unpack(data, rest.size());
    return jsontext::parse<json>({reinterpret_cast<const char*>(text.data()), text.size()});
}
