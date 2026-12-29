#pragma once

// What grows on terrains. Nothing about single plants is stored: where they stand follows from the ground, its materials and a few numbers, so that
// the picture, physics and all computers of a game find them at the same places.

#include "render/Mesh.h"
#include "scene/Components.h"

#include <vector>

namespace plants {

struct Place {
    glm::vec3 at;      // on the ground, in metres from the middle of the terrain
    float     yaw;     // radians
    float     size;    // times the height of the plant
    float     tint;    // 0 to 1, random
    glm::vec3 normal;  // of the ground
};

// All of a kind within a rectangle of the terrain (metres from its middle), in random order. Neighbouring rectangles share none.
std::vector<Place> within(const Terrain& land, const TerrainPlant& plant, const glm::vec2& from, const glm::vec2& to);

// Trunks and the like that one cannot walk through.
struct Trunk {
    glm::vec3 at;
    float     radius, height;
};
constexpr size_t   kMostTrunks = 100000;
std::vector<Trunk> trunks(const Terrain& land);  // no more than that
uint64_t           trunkKey(const Terrain& land);  // another number for other ones; 0 = none

// The meshes of the kinds that need no model, 1 high with their middle at the origin: one for each colour.
constexpr int kMeshes = 6;
enum class Part : int { TreeCrown, TreeTrunk, ConiferCrown, ConiferTrunk, Bush, Rock };
MeshData mesh(Part part);

float metresHigh(const TerrainPlant& plant);  // without its variation

}  // namespace plants
