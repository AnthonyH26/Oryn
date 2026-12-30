#include "assets/Files.h"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <stdexcept>

#ifdef _WIN32
#include <windows.h>
#endif

namespace files {

std::filesystem::path toPath(const std::string& utf8) { return std::filesystem::path(std::u8string(utf8.begin(), utf8.end())); }

std::string toUtf8(const std::filesystem::path& path) {
    const std::u8string s = path.u8string();
    return std::string(s.begin(), s.end());
}

std::string normalized(const std::string& path) {
    if (ofCamera(path)) return path;
    std::error_code             ec;
    const std::filesystem::path full = std::filesystem::absolute(toPath(path), ec);
    return ec ? path : toUtf8(full.lexically_normal().make_preferred());
}

std::string fileName(const std::string& path) { return ofCamera(path) ? path : toUtf8(toPath(path).filename()); }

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

std::string rest(std::istream& in) {
    const std::streamoff from = in.tellg();
    in.seekg(0, std::ios::end);
    const std::streamoff to = in.tellg();
    if (!in || from < 0 || to < from) throw std::runtime_error("the file could not be read");
    std::string text(static_cast<size_t>(to - from), '\0');
    in.seekg(from);
    in.read(text.data(), to - from);
    text.resize(static_cast<size_t>(in.gcount()));
    return text;
}

void write(const std::string& path, const std::string& contents) {
    const std::filesystem::path file = toPath(path);
    std::filesystem::path       temp = file;
    temp += ".tmp";
    {
        std::ofstream out(temp, std::ios::binary);
        out << contents;
        out.close();
        if (!out) throw std::runtime_error("the file \"" + fileName(path) + "\" could not be written");
    }
    std::error_code ec;
    std::filesystem::rename(temp, file, ec);
    if (ec) {
        std::error_code ignored;
        std::filesystem::remove(temp, ignored);
        throw std::runtime_error("the file \"" + fileName(path) + "\" could not be replaced: " + ec.message());
    }
}

std::string programFolder() {
#ifdef _WIN32
    std::wstring path(32768, L'\0');
    path.resize(GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size())));
    return toUtf8(std::filesystem::path(path).parent_path());
#else
    return toUtf8(std::filesystem::read_symlink("/proc/self/exe").parent_path());
#endif
}

std::string userFolder(const std::string& application) {
    std::filesystem::path folder = std::filesystem::temp_directory_path();
#ifdef _WIN32
    std::wstring base(32768, L'\0');
    base.resize(GetEnvironmentVariableW(L"LOCALAPPDATA", base.data(), static_cast<DWORD>(base.size())));
    if (!base.empty()) folder = base;
#endif
    folder /= toPath(application);
    std::error_code ec;
    std::filesystem::create_directories(folder, ec);
    return toUtf8(folder);
}

std::filesystem::path settingsFile(const std::string& name) {
    static const std::filesystem::path folder = toPath(userFolder("Oryn Editor"));
    return folder / toPath(name);
}

std::vector<std::string> arguments(int argc, char** argv) {
    std::vector<std::string> list;
#ifdef _WIN32
    // argv cannot hold names in all languages.
    (void)argc;
    (void)argv;
    int count = 0;
    if (wchar_t** wide = CommandLineToArgvW(GetCommandLineW(), &count)) {
        for (int i = 1; i < count; ++i) list.push_back(toUtf8(wide[i]));
        LocalFree(wide);
    }
#else
    for (int i = 1; i < argc; ++i) list.emplace_back(argv[i]);
#endif
    return list;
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
