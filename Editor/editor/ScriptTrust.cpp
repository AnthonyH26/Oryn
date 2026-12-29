#include "editor/ScriptTrust.h"

#include "assets/Files.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <filesystem>
#include <fstream>

#ifndef ASSET_DIR
#define ASSET_DIR "assets"
#endif

namespace scriptTrust {
namespace {
std::filesystem::path file() { return files::settingsFile("editor_trust.json"); }
}  // namespace

std::vector<std::string> read() {
    std::error_code ec;
    if (!std::filesystem::exists(file(), ec)) return {};
    std::ifstream in(file(), std::ios::binary);
    return nlohmann::json::parse(in).at("folders").get<std::vector<std::string>>();
}

bool write(const std::vector<std::string>& folders) {
    std::ofstream out(file(), std::ios::binary);
    out << nlohmann::json{{"folders", folders}}.dump(2) << '\n';
    return static_cast<bool>(out.flush());
}

bool allows(const std::vector<std::string>& folders, const std::string& path) {
    static const std::string own = files::normalized(ASSET_DIR);
    return within(path, own) || std::ranges::any_of(folders, [&](const std::string& f) { return within(path, f); });
}

bool within(const std::string& path, const std::string& folder) {
    const auto relative = files::toPath(path).lexically_relative(files::toPath(folder));
    return !relative.empty() && *relative.begin() != "..";
}

}  // namespace scriptTrust
