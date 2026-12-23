#pragma once

// JSON form of scene objects, shared by scene files and the agent tools.
// The read functions change only what is present in the JSON, and throw std::exception on invalid values.

#include "scene/Scene.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>

namespace SceneJson {

using json = nlohmann::ordered_json;

json toJson(const glm::vec3& v);
json toJson(const Entity& e, const std::filesystem::path& baseDir);  // model paths relative to baseDir
json toJson(const Environment& env);

void read(const json& j, const char* key, glm::vec3& out);
void read(const json& j, const char* key, float& out, float min, float max);
// Sets `warning` if a model cannot be loaded.
void read(const json& j, Entity& e, const std::filesystem::path& baseDir, std::string& warning);
void read(const json& j, Environment& env);

}  // namespace SceneJson
