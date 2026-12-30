#pragma once

#include "scene/AssetUse.h"
#include "scene/Scene.h"

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

class Runtime;

// Reads files on threads of its own while the game goes on. What it has read is handed over in collect(), on the main thread.
class AssetLoader {
public:
    explicit AssetLoader(int threads = 0);  // 0 = a few, so that the game goes on well
    ~AssetLoader();
    AssetLoader(const AssetLoader&)            = delete;
    AssetLoader& operator=(const AssetLoader&) = delete;

    using Key = std::string;  // kind and path
    std::set<Key> request(const assets::Files& files);  // which of them are not there yet
    std::vector<Key> collect(size_t mostBytes);  // those that are there now, or cannot be read; at least one if any is ready
    void             add(Key key, std::function<std::function<size_t()>()> read);  // anything else that takes a while

private:
    struct State;
    std::unique_ptr<State> state_;
};

// The entities beneath one with an Area are only in the scene while the camera or a player is near. Otherwise they wait here as plain data, and in
// finished games their models and textures are freed. Everything goes on where it was when somebody comes back: scripts keep their values, and only
// movements start from rest. Areas with a player or, in a multiplayer game, with shared entities are always there.
class Areas {
public:
    explicit Areas(Runtime& runtime);

    // Puts away what is far, before anything runs. `there`: the areas that were there in a saved game; the entities may only have the paths of their files.
    void start(const std::set<EntityId>* there);
    void update();  // once per frame

    const EntityData* find(EntityId id) const;       // of an entity that is away
    bool              loaded(EntityId area) const;   // also true if it is not an area
    bool              any() const { return !entries_.empty(); }
    std::set<EntityId> there() const;                // the areas that are in the scene, with what is in them
    SceneState        whole() const;                 // the scene together with what is away
    size_t            waiting() const { return away_.size(); }  // entities that are away

    struct Info {
        EntityId id     = 0;
        bool     loaded = true, loading = false;
        size_t   entities = 0;
    };
    std::vector<Info> list() const;

private:
    struct Box {
        glm::vec3 min{1e30f}, max{-1e30f};
        float     distance(const glm::vec3& p) const { return min.x > max.x ? 1e30f : glm::distance(p, glm::clamp(p, min, max)); }
    };
    struct Motion {
        EntityId  id;
        glm::vec3 velocity, angular;
    };
    struct Entry {
        Box                        box;
        bool                       away = false, always = false;
        std::vector<EntityData>    contents;   // while it is away
        assets::Files              files;      // of these, once they are wanted
        std::vector<Motion>        motions;  // while it is away
        bool                       requested = false, shaped = false;
        std::set<AssetLoader::Key> pending;    // files that are still being read
        int                        settle = 0;  // frames until new textures are on the GPU
        std::vector<EntityId>      movers;     // that can leave the box
    };

    void                   look();  // for areas that are new or gone
    void                   measure(entt::entity e, Entry& entry) const;
    std::vector<glm::vec3> viewers(bool starting) const;
    void                   putAway(entt::entity e, Entry& entry);
    void                   bringBack(EntityId id, Entry& entry);
    void                   makeShapes(entt::entity e, Entry& entry);  // for what is in it, on the other threads
    void                   free(const assets::Files& files);

    Runtime&                             runtime_;
    std::map<EntityId, Entry>            entries_;
    std::unordered_map<EntityId, std::pair<EntityId, size_t>> away_;  // entity -> area and place in its contents
    std::unique_ptr<AssetLoader>         loader_;  // once it is needed
    uint64_t                             shapes_ = 0;  // that were asked for
    bool                                 running_ = false;
};
