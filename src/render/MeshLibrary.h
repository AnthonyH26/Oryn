#pragma once

#include "assets/Files.h"
#include "assets/Rig.h"
#include "render/Material.h"
#include "render/Mesh.h"

#include <filesystem>
#include <set>
#include <string>
#include <vector>

// Imported models, loaded once per path. Ids stay valid for the lifetime of the program; the data is kept until
// releaseUnused(). Main thread only.
namespace MeshLibrary {

struct Asset {
    std::string               path;               // absolute and normalised
    MeshData                  data;               // centred and uniformly scaled so the longest side is 1
    std::vector<Material>     materials;          // of the parts; textures are TextureLibrary ids
    glm::vec3                 halfExtents{0.5f};  // of the normalised mesh
    float                     originalSize = 1.0f;
    std::vector<files::Stamp> sources;            // all files it was made from
    std::vector<std::string>  notes;              // what could not be imported
    int                       version = 1;        // increases when the file is imported again
    Rig                       rig;                // empty unless it can move
    bool                      loaded  = true;     // false after releaseUnused(): the id stays, the data is gone
};

// Imports a .glb, .gltf or .obj file. Returns its id, or -1 with `error` set.
int          load(const std::string& path, std::string& error);
// Imports several files at once on all cores, so that load() then finds them. Files that fail are left to load().
void         preload(const std::vector<std::string>& paths);
// Frees all models except those with these ids, and all textures except theirs and `textures`. Only when nothing, such
// as an undo step, can bring back others.
void         releaseUnused(const std::set<int>& models, std::set<int> textures);
const Asset& get(int id);
int          count();
// Imports the models again that use one of these files. Returns the names of those that were updated. If a file
// cannot be read, the old model stays and `error` is set.
std::vector<std::string> reload(const std::vector<std::string>& changedFiles, std::string& error);

using files::toPath;
using files::toUtf8;

}  // namespace MeshLibrary
