#pragma once

#include "render/Mesh.h"

#include <filesystem>
#include <string>

// Imported models, loaded once per path and kept for the lifetime of the program, so ids stay
// valid across undo, play mode and scene changes.
namespace MeshLibrary {

struct Asset {
    std::string path;               // absolute and normalised
    MeshData    data;               // centred and uniformly scaled so the longest side is 1
    glm::vec3   halfExtents{0.5f};  // of the normalised mesh
    float       originalSize = 1.0f;
};

// Loads a Wavefront .obj file. Returns its id, or -1 with `error` set.
int          load(const std::string& path, std::string& error);
const Asset& get(int id);
int          count();

// Paths are UTF-8 strings throughout the engine.
std::filesystem::path toPath(const std::string& utf8);
std::string           toUtf8(const std::filesystem::path& path);

}  // namespace MeshLibrary
