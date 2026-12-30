#pragma once

#include "project/Project.h"

#include <string>
#include <vector>

// Which texts a game shows, so that its table of languages can be complete.
namespace gametexts {

constexpr const char* kUsual = "assets/texts.csv";  // where the table goes unless somebody wants it elsewhere

struct Found {
    std::string text, where;  // the first scene, prefab or script that has it, relative to the project
};
// From menus in scenes and prefabs as they were saved, from game.translate("...") in scripts, and what the settings menu says. Without those that
// have no letters, and those that players write.
std::vector<Found> all(const Project& project);
std::vector<Found> missing(const Project& project, const TextTable& table);

// Writes the table and returns the project that has it. Throws std::exception, also if the table makes no sense.
Project write(const Project& project, const TextTable& table);

}  // namespace gametexts
