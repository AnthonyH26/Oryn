#pragma once

#include "assets/Moved.h"
#include "assets/Preview.h"
#include "scene/Scene.h"

#include <nlohmann/json_fwd.hpp>

#include <filesystem>
#include <memory>
#include <string>
#include <vector>

// Prefabs: an entity with everything beneath it as a file, which can be placed many times. When the file changes, all copies follow,
// except in what was changed about a copy itself. Copies are ordinary entities that know which part of the file they are (PrefabPart), so
// that everything works with them, and a scene stays complete when the file gets lost.
//
// The name and the place of a copy are always its own. What is added beneath a copy belongs to that copy, until it is saved to the file.
// A prefab does not contain others: copies of them in it become plain parts.
namespace prefabs {

constexpr const char* kExtension = ".prefab";
bool isPrefabFile(const std::string& path);

struct Content {
    std::vector<EntityData> parts;  // ids and references are part numbers; the first one has everything beneath it, and is at the origin
    EntityId                next = 1;  // of the next part; numbers are never used again
};
using ContentPtr = std::shared_ptr<const Content>;

// Read at the first use, and then kept. Null with `problem` set if it cannot be used. Main thread only.
ContentPtr load(const std::string& path, std::string& problem);

// Puts a copy there, as the last entity, and selects it. Null with `problem` set if that isn't possible.
entt::entity place(Scene& scene, const std::string& path, const glm::vec3& position, std::string& problem);
// Writes the entity with everything beneath it, which becomes a copy of it. If it is one already, its changes reach all others.
bool save(Scene& scene, entt::entity e, const std::string& path, std::string& problem);
// Makes a copy like the file again; what was added beneath it stays.
void revert(Scene& scene, entt::entity e);
void unlink(Scene& scene, entt::entity e);  // makes it an ordinary branch

// The picture of everything in it that can be seen, and its size. Any thread; see makePreview().
AssetPreview preview(const std::string& path);

// The top of the copy that the entity is a part of, or null.
entt::entity root(const Scene& scene, entt::entity e);
// What differs from the file in a part of a copy, such as "material" or "scale".
std::vector<std::string> changes(const Scene& scene, entt::entity e);

// The file may have been changed by something else: reads it again and updates the copies. True if anything has changed.
bool reload(Scene& scene, const std::string& path, std::string& problem);

// For scene files: notes in the JSON of each part what differs from the file (on any thread), and brings the copies up to date after reading.
void describe(const std::vector<EntityData>& entities, nlohmann::ordered_json& list, const std::filesystem::path& dir);
void bringUpToDate(std::vector<EntityData>& entities, const std::filesystem::path& dir, std::string& warning);
// It has another place or name now; see Moves.h.
void moved(const Moved& m);

}  // namespace prefabs
