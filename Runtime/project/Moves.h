#pragma once

#include "assets/Moved.h"
#include "project/Project.h"

#include <optional>
#include <string>
#include <vector>

// Moving and renaming files of a project, with everything that refers to them: scenes, prefabs, materials, models with files of their own, and
// the project file. Scripts are not changed, but it is said where they have to be. Scenes can get another name in the same way: then the ground of
// their terrains, game tests, graphs and the properties of scripts that name them follow.
namespace moves {

struct Plan {
    struct File {
        std::string path;         // where it is after moving
        std::string before, now;  // its text
    };

    Moved                    moved;
    std::optional<Moved>     ground;     // the file with the terrains of a scene, which is called like it
    std::vector<File>        files;      // that change, apart from being moved
    std::vector<std::string> corrected;  // their names in the project
    std::vector<std::string> notes;      // what has to be done by hand
    Project                  project;    // with its paths corrected; to be saved by the caller if it differs
};

// Finds out what has to change, and changes nothing. `to` is the new path, or a folder that exists or ends with a slash; both can be relative to
// the asset folder, and have to be in it. Of a scene, `from` is relative to the project, and `to` its new name. Throws std::exception with a readable message if it is not possible.
Plan plan(const Project& project, const std::string& from, const std::string& to);

// Moves it and writes the files. If something fails, everything is as before, and it throws.
void perform(const Plan& plan);

// Models, textures, sounds, materials and prefabs that were loaded already keep their ids and are known by the new path.
void inMemory(const Moved& moved);

}  // namespace moves
