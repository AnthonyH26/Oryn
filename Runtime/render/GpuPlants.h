#pragma once

#include "render/GpuScene.h"
#include "terrain/Plants.h"

#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>

#include <map>
#include <memory>
#include <tuple>
#include <vector>

class Scene;
class WorldTransforms;
struct WorldTransform;

// Must match grass.vert.
struct GrassTuft {
    glm::vec3 position;  // in the world
    uint32_t  packed;    // slope of the ground along X and Z, direction and size with tint, 8 bits each
};

// The plants of terrains that are near enough to be seen. The terrain is divided into cells; those within reach are kept until the camera has moved
// away or the ground there changes. Trees and the like become ordinary instances. Grass is far too much for that: its tufts stay in GPU memory.
class GpuPlants {
public:
    GpuPlants(VulkanContext& ctx) : ctx_(ctx) {}
    ~GpuPlants();
    GpuPlants(const GpuPlants&)            = delete;
    GpuPlants& operator=(const GpuPlants&) = delete;

    // `reach` multiplies the distances up to which plants are seen.
    void update(VkCommandBuffer cmd, GpuGarbage& garbage, const Scene& scene, const WorldTransforms& world, const glm::vec3& eye, float reach, bool everything);

    struct Cell {
        std::vector<std::shared_ptr<const void>> from;    // the parts of the ground it was made from
        std::vector<plants::Place>               places;  // without grass
        glm::vec4                                sphere{0.0f};  // in the world
        uint32_t                                 slot = 0, tufts = 0;
        bool                                     ready = false;
        int                                      unused = 0;
    };
    struct Group {  // one kind on one terrain, in this frame
        entt::entity           entity;
        const TerrainPlant*    plant;
        const Terrain*         land;
        WorldTransform const*  at;
        float                  distance;
        std::vector<const Cell*> cells;
    };
    const std::vector<Group>& groups() const { return groups_; }
    // Goes up when trees and the like changed, but not for those that only come within reach or leave it as the camera moves.
    uint64_t changes() const { return changes_; }

    static constexpr uint32_t kTufts = 4096;  // of a cell, at most
    VkBuffer                  tufts() const { return buffer_.buffer; }

private:
    struct Kind {
        uint64_t                             form = 0;  // of the settings
        std::map<std::pair<int, int>, Cell>  cells;
        int                                  unused = 0;
    };
    using Key = std::tuple<const Scene*, entt::entity, size_t>;
    void clear(Kind& k);

    VulkanContext&        ctx_;
    std::map<Key, Kind>   kinds_;
    std::vector<Group>    groups_;
    uint64_t              changes_ = 0;
    GpuBuffer             buffer_;
    uint32_t              slots_ = 0;
    std::vector<uint32_t> free_;
};
