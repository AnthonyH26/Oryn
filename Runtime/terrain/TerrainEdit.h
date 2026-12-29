#pragma once

// Changes of a terrain as JSON, for agents and scripts. Everything is in the coordinates of the world.

#include "scene/Components.h"

#include <nlohmann/json.hpp>

#include <filesystem>

namespace terrain {

// One change, by its "op":
//   raise, smooth, flatten, roughen, paint: "at": [x, z] or "path": [[x, z] or [x, y, z], ...], "radius", "falloff", "strength", and "height"
//     (flatten), "layer" (paint) or "grain" (roughen)
//   landscape: "seed", "height", "hills", "roughness", "ridges", "erosion", "flat"
//   cover: "layer", "slope": [from, to], "heights": [from, to], "patches", "strength", "seed"
//   heightMap: "file", "low", "high"
// Throws std::exception if something is wrong, and then changes nothing.
void edit(Terrain& land, const WorldTransform& at, const nlohmann::ordered_json& change, const std::filesystem::path& baseDir);

int layerNamed(const Terrain& land, const nlohmann::ordered_json& layer);  // by name or number; throws if there is none

}  // namespace terrain
