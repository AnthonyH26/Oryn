#pragma once

#include "assets/Moved.h"
#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

// Pictures of the whole sky, twice as wide as high (equirectangular), which light the scene. Best are .hdr files, in which the sun
// can be thousands of times brighter than the ground; others work, too. Loaded once each; ids stay valid. Main thread only.
namespace SkyLibrary {

constexpr int kMaxWidth = 4096;

struct Sky {
    std::string              path;
    int                      width = 0, height = 0;
    std::vector<uint16_t>    rgba;     // linear, 16-bit floats, top row first; empty once it is on the GPU
    std::array<glm::vec3, 9> light{};  // that arrives from all sides, by the direction of a surface; see skyDiffuse() in sky.glsl
    int                      version = 1;  // increases when the contents change
    bool                     loaded  = true;
};

int        load(const std::string& path, std::string& error);  // its id, or -1 with `error` set
const Sky& get(int id);
int        count();
void       releasePixels(int id);
void       releaseUnused(int used);  // all but this one
bool       reload(const std::string& path, std::string& error);  // if it is in use; the old one stays if this fails

// The light that arrives at a surface with this normal, as the shaders work it out. For tests.
glm::vec3 diffuse(const Sky& sky, const glm::vec3& normal);
// It has another place or name now; see Moves.h.
void moved(const Moved& m);

}  // namespace SkyLibrary
