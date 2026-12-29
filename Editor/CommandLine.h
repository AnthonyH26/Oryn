#pragma once

#include <optional>
#include <string>
#include <vector>

// What the editor does without its window, for automatic builds:
//     VulkanEngine.exe --build "My Game.oryn" [--server] [--output folder]
//     VulkanEngine.exe --test "My Game.oryn" [tests/One.test ...]
// Neither needs a graphics card. The program ends with 0 if all went well, 1 if not, and 2 if it could not even begin.
namespace commandLine {

std::optional<int> run(const std::vector<std::string>& arguments);  // the code to end with, or nothing if the editor is wanted

std::string playerFolder();  // where the player and all that finished games need are

// How the editor runs tests: --report file, to which each result is added as a line of JSON, and --only-trusted.
constexpr const char* kReport  = "--report";
constexpr const char* kTrusted = "--only-trusted";

}  // namespace commandLine
