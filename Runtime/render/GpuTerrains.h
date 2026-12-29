#pragma once

#include "render/GpuScene.h"
#include "terrain/TerrainData.h"

#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>

#include <array>
#include <memory>
#include <vector>

class Scene;
class WorldTransforms;
struct WorldTransform;

// Must match terrain.glsl.
struct GpuTerrain {
    glm::vec4 rotation, position;  // of the entity; w = metres between two samples
    glm::vec4 scale;               // w = samples along a side
    uint32_t  layers = 0, painted = 0, pad[2]{};  // painted: how many of the two pictures of the layers there are
    glm::uvec4 maps{0};            // heights, slopes, layers 1 to 4, layers 5 to 8
    struct Layer {
        glm::vec4  color;   // linear; w = repetitions per metre
        glm::vec4  params;  // roughness, metallic, whether it has a normal map, variation
        glm::uvec4 maps;    // colour, normal, metallic/roughness
    } layer[TerrainData::kLayers];
};

// The grounds of terrains in GPU memory, as pictures: heights, slopes, and how much there is of each layer. Only tiles that have changed are
// copied again. They are drawn as square patches of a grid, of which those far away are larger; the vertex shader puts them at their heights.
class GpuTerrains {
public:
    static constexpr int kPatch = 32;  // squares along the side of a patch

    GpuTerrains(VulkanContext& ctx, GpuScene& scene) : ctx_(ctx), scene_(scene) {}
    ~GpuTerrains();
    GpuTerrains(const GpuTerrains&)            = delete;
    GpuTerrains& operator=(const GpuTerrains&) = delete;

    void update(VkCommandBuffer cmd, GpuGarbage& garbage, const Scene& scene);

    // One patch, as large as its level says.
    struct Patch {
        uint32_t     terrain;  // of list()
        entt::entity entity;
        glm::vec4    sphere;   // in the world
        glm::vec4    part;     // first sample along X and Z, samples per square, and the distance at which it has become like the next level
        uint64_t     form;
    };
    // What to draw from there. `detail` = 1 is the usual one.
    void choose(const Scene& scene, const WorldTransforms& world, const glm::vec3& eye, float detail, std::vector<GpuTerrain>& terrains, std::vector<Patch>& patches) const;

private:
    enum Map { Heights, Slopes, PaintA, PaintB, Count };
    struct Ground {
        const Scene*                scene;  // there can be several with the same entities, such as those of test players
        entt::entity                entity;
        TerrainPtr                  shown;
        std::array<GpuImage, Count> maps;
        std::array<uint32_t, Count> slots{};
        int                         unused = 0;  // frames
    };
    void          retire(Ground& g, GpuGarbage& garbage);
    void          upload(VkCommandBuffer cmd, GpuGarbage& garbage, Ground& g, const TerrainPtr& now);
    const Ground* find(const Scene& scene, entt::entity e) const;

    VulkanContext&      ctx_;
    GpuScene&           scene_;
    std::vector<Ground> grounds_;
};
