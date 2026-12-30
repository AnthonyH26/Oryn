#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// File helpers. Paths are UTF-8 strings throughout the engine.
namespace files {

std::filesystem::path toPath(const std::string& utf8);
std::string           toUtf8(const std::filesystem::path& path);
// Not a file, but what a camera of the scene draws: this and the name of its picture. Goes wherever the path of an image does.
constexpr const char* kCamera = "camera:";
inline bool           ofCamera(const std::string& path) { return path.starts_with(kCamera); }
std::string           normalized(const std::string& path);  // absolute, without "." and "..": one spelling per file
std::string           fileName(const std::string& path);
std::string           extension(const std::string& path);  // lower case, with the dot

std::vector<uint8_t> read(const std::string& path);  // throws std::runtime_error
// By way of a temporary file, so that failing cannot destroy the previous version. Throws std::runtime_error.
std::string          rest(std::istream& in);          // all that is still to be read. JSON is read several times faster from this than from the file
void                 write(const std::string& path, const std::string& contents);
std::string          programFolder();  // where the running program is
// The folder of an application for data of the current user, in %LOCALAPPDATA%. It is made if necessary.
std::string              userFolder(const std::string& application);
// A file of the editor's own settings. They are never read from the current folder: that can be the one of a project from
// someone else, which must not decide what may run.
std::filesystem::path    settingsFile(const std::string& name);
std::vector<std::string> arguments(int argc, char** argv);  // of the program, without its name

// Identifies a version of a file. Two stamps are equal if the file has not changed.
struct Stamp {
    std::string path;
    uint64_t    size     = 0;
    int64_t     modified = 0;

    bool operator==(const Stamp&) const = default;
};
Stamp stamp(const std::string& path);  // size and time are zero if the file does not exist

}  // namespace files
