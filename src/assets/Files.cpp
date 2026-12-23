#include "assets/Files.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <stdexcept>

namespace files {

std::filesystem::path toPath(const std::string& utf8) { return std::filesystem::path(std::u8string(utf8.begin(), utf8.end())); }

std::string toUtf8(const std::filesystem::path& path) {
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

std::string normalized(const std::string& path) {
    std::error_code             ec;
    const std::filesystem::path full = std::filesystem::absolute(toPath(path), ec);
    return ec ? path : toUtf8(full.lexically_normal().make_preferred());
}

std::string fileName(const std::string& path) { return toUtf8(toPath(path).filename()); }

std::string extension(const std::string& path) {
    std::string ext = toUtf8(toPath(path).extension());
    std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return ext;
}

std::vector<uint8_t> read(const std::string& path) {
    constexpr std::streamoff kMaxSize = 2LL * 1024 * 1024 * 1024 - 1;
    std::ifstream            file(toPath(path), std::ios::binary | std::ios::ate);
    if (!file) throw std::runtime_error("the file \"" + fileName(path) + "\" could not be opened");
    const std::streamoff size = file.tellg();
    if (size < 0 || size > kMaxSize) throw std::runtime_error("the file \"" + fileName(path) + "\" is too large");
    std::vector<uint8_t> data(static_cast<size_t>(size));
    file.seekg(0);
    file.read(reinterpret_cast<char*>(data.data()), size);
    if (file.gcount() != size) throw std::runtime_error("the file \"" + fileName(path) + "\" could not be read");
    return data;
}

Stamp stamp(const std::string& path) {
    Stamp           s{path};
    std::error_code ec;
    const auto      p    = toPath(path);
    const auto      size = std::filesystem::file_size(p, ec);
    if (ec) return s;
    const auto time = std::filesystem::last_write_time(p, ec);
    if (ec) return s;
    s.size     = size;
    s.modified = time.time_since_epoch().count();
    return s;
}

}  // namespace files
