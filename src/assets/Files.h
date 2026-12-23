#pragma once

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

// File helpers. Paths are UTF-8 strings throughout the engine.
namespace files {

std::filesystem::path toPath(const std::string& utf8);
std::string           toUtf8(const std::filesystem::path& path);
std::string           normalized(const std::string& path);  // absolute, without "." and "..": one spelling per file
std::string           fileName(const std::string& path);
std::string           extension(const std::string& path);  // lower case, with the dot

std::vector<uint8_t> read(const std::string& path);  // throws std::runtime_error

// Identifies a version of a file. Two stamps are equal if the file has not changed.
struct Stamp {
    std::string path;
    uint64_t    size     = 0;
    int64_t     modified = 0;

    bool operator==(const Stamp&) const = default;
};
Stamp stamp(const std::string& path);  // size and time are zero if the file does not exist

}  // namespace files
