#pragma once

// JSON form of scene objects, shared by scene files and the agent tools.
// The read functions change only what is present in the JSON, and throw std::exception on invalid values.

#include "game/GameSettings.h"
#include "scene/Scene.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>

namespace oryn {
class Entity;
}

namespace SceneJson {

// Whether a text from elsewhere is JSON that can be read: valid, and not so deep that it could crash anything.
bool harmless(const std::string& text);

using json = nlohmann::ordered_json;

json toJson(const glm::vec3& v);
json toJson(const glm::quat& q);  // w, x, y, z

// Everything that the text of a scene file refers to, by the path as written there. `owner` is the JSON object that contains it.
enum class FileUse { Model, Clips, Sound, ColorMap, DataMap, Script, Sky, Terrain, Material, Font };
void forEachFile(json& scene, const std::function<void(FileUse use, json& path, json& owner)>& f);

// {"name", "parent" (an id, if any), "position", "rotation", "scale"} plus one object per component: "mesh", "material", "light", "rigidBody"
// and "player". File paths are relative to baseDir.
json toJson(const EntityData& e, const std::filesystem::path& baseDir);
json toJson(const Environment& env, const std::filesystem::path& baseDir);
const std::vector<const char*>& lookOf();  // the names of what of the environment scripts can change while playing, and other players then see
json toJson(const AudioSettings& audio);
json toJson(const CollisionLayers& layers);  // for each one the names of those that it passes through

// The name of the file beside a scene that has the ground of its terrains. Only saveScene() writes it, and refers to it in the scene.
std::string terrainFile(const std::string& scene);

void read(const json& j, const char* key, glm::vec3& out);
void read(const json& j, const char* key, float& out, float min, float max);
void read(const json& j, const char* key, glm::quat& out);
// "parent" is left to the caller. A component that the entity doesn't have yet is added with defaults; null removes it.
// Sets `warning` if a model or texture cannot be loaded.
void read(const json& j, EntityData& e, const std::filesystem::path& baseDir, std::string& warning);
// The values of a material alone, for its file; see Materials.h.
json materialValues(const Surface& s, const std::filesystem::path& baseDir);
void readMaterial(const json& j, Surface& s, const std::filesystem::path& baseDir, std::string& warning);
// All entities with their ids, and the environment: what a scene file contains, except for the camera of the editor. Reading loads
// the models, textures and sounds on all cores. The ids are only those of the file; see Scene::load() and setState().
json toJson(const SceneState& state, const std::filesystem::path& baseDir);
void read(json& j, SceneState& state, const std::filesystem::path& baseDir, std::string& warning, bool areasLater = false);  // see loadScene()
// Single components of live entities, by their key.
bool has(const Scene& scene, entt::entity e, const std::string& key);
std::vector<std::string> keys();                                   // of all components
std::vector<std::string> keys(const Scene& scene, entt::entity e);  // of those that it has
json component(const Scene& scene, entt::entity e, const std::string& key, const std::filesystem::path& baseDir);  // null if it has none. A material has all of its values, also if they are those of its file
// One value of it, as component() has it, without describing all the others. Null if it has none, and for all that isn't always there: then component() knows.
json quickly(const Scene& scene, entt::entity e, std::string_view key, std::string_view name);
void setComponent(oryn::Entity entity, const std::string& key, const json& j, const std::filesystem::path& baseDir, std::string& warning);

json toJson(const ScriptValue& value);  // a bool, number, text or list of 3 numbers; {"entity": id or null}
void read(const json& j, ScriptValue& value);

void read(const json& j, Environment& env, const std::filesystem::path& baseDir, std::string& warning);  // without the input
void readBlock(const json& j, BuildingBlock& block);  // changes what is given; throws if it cannot be made then
void read(const json& j, AudioSettings& audio);  // adds or changes the given groups; null removes one
void read(const json& j, CollisionLayers& layers);  // likewise

// [{"name", "kind", "bindings": [{"source", "direction"}]}]. Reading replaces all actions.
// A setting of a project. Of those that the engine knows, only what a project can decide.
json        toJson(const GameSetting& s);
GameSetting readSetting(const json& j);  // throws if something is missing or wrong

json toJson(const InputMap& input);
void read(const json& j, InputMap& input);
json toJson(const InputAction& action);
void read(const json& j, InputAction& action);

}  // namespace SceneJson
