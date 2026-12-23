#pragma once

#include "assets/Files.h"
#include "render/Material.h"
#include "render/Mesh.h"

#include <filesystem>
#include <string>
#include <vector>

// Imported models, loaded once per path and kept for the lifetime of the program, so ids stay
// valid across undo, play mode and scene changes. Main thread only.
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
};

// Imports a .glb, .gltf or .obj file. Returns its id, or -1 with `error` set.
int          load(const std::string& path, std::string& error);
const Asset& get(int id);
int          count();
// Imports the models again that use one of these files. Returns the names of those that were updated. If a file
// cannot be read, the old model stays and `error` is set.
std::vector<std::string> reload(const std::vector<std::string>& changedFiles, std::string& error);

using files::toPath;
using files::toUtf8;

}  // namespace MeshLibrary
