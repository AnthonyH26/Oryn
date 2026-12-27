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
// {"name", "parent" (an id, if any), "position", "rotation", "scale"} plus one object per component: "mesh", "material", "light", "rigidBody"
// and "player". File paths are relative to baseDir.
json toJson(const EntityData& e, const std::filesystem::path& baseDir);
json toJson(const Environment& env);
json toJson(const AudioSettings& audio);

void read(const json& j, const char* key, glm::vec3& out);
void read(const json& j, const char* key, float& out, float min, float max);
// "parent" is left to the caller. A component that the entity doesn't have yet is added with defaults; null removes it.
// Sets `warning` if a model or texture cannot be loaded.
void read(const json& j, EntityData& e, const std::filesystem::path& baseDir, std::string& warning);
void read(const json& j, Environment& env);  // without the input
void read(const json& j, AudioSettings& audio);  // adds or changes the given groups; null removes one

// [{"name", "kind", "bindings": [{"source", "direction"}]}]. Reading replaces all actions.
json toJson(const InputMap& input);
void read(const json& j, InputMap& input);
json toJson(const InputAction& action);
void read(const json& j, InputAction& action);

}  // namespace SceneJson
