#pragma once

#include "assets/ModelImporter.h"
#include "scene/Scene.h"

#include <string>
#include <vector>

// A model as several entities: one for each of its objects, placed beneath each other as in the file, so that they can be moved, changed and
// removed one by one. Objects with the same mesh share it. The first entity is the top.
namespace modelparts {

// The meshes are loaded by the first use of their paths. Throws std::exception if there is nothing to be seen in it.
std::vector<EntityData> entities(const ImportedParts& parts, const std::string& path);

// Loads the file and adds it to the scene with its lowest point at `position`. Null with `problem` set if it is not possible, otherwise that is a
// note about what is missing, if anything. The top is selected.
entt::entity add(Scene& scene, const std::string& path, const glm::vec3& position, std::string& problem);

}  // namespace modelparts
