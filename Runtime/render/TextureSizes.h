#pragma once

#include "render/Mesh.h"

#include <cstdint>
#include <map>
#include <algorithm>
#include <span>
#include <vector>

class Scene;
class WorldTransforms;

// Finds out how large textures have to be for what is in the scene: one that is only on a house far away doesn't need all of its pixels.
// Looks at a part of the objects in each frame, in all directions, so that turning around shows nothing blurred.
class TextureSizes {
public:
    static constexpr int kSmallest = 256;  // pixels along the longer side; it isn't worth it below that

    struct View {
        glm::vec3 eye{0.0f};
        float     pixels    = 1000.0f;  // in the picture, of something of size 1 at a distance of 1
        float     nearPlane = 0.1f;
        bool      flat      = false;  // without perspective: everything is as large as at a distance of 1

        float at(const glm::vec3& place, float radius) const { return flat ? pixels : pixels / std::max(glm::distance(place, eye) - radius, nearPlane); }
    };
    // `everything`: all objects at once.
    void look(const Scene& scene, const WorldTransforms& world, std::span<const View> views, bool everything);

    // Pixels along the longer side; kWhole for what is not on objects, such as the pictures of a user interface, or not in the scene.
    static constexpr float kWhole = 1e9f;
    float wanted(int texture) const { return texture >= 0 && static_cast<size_t>(texture) < wanted_.size() ? wanted_[static_cast<size_t>(texture)] : kWhole; }

    // So long in units of the mesh is a texture that is laid onto it, along its width and its height; where it is stretched the most, apart from
    // small exceptions. 0 if the mesh has no places for textures.
    static glm::vec2 stretch(const MeshData& mesh, uint32_t firstIndex, uint32_t indexCount);

private:
    struct Model {
        int                    version = 0;
        std::vector<glm::vec2> stretch;  // the whole, then its parts
    };
    const Model& model(int id);
    void         need(int texture, const glm::vec2& pixels);  // for one repetition of it
    void         begin(const Scene& scene);
    void         end();

    std::map<int, Model>   models_;
    std::vector<glm::vec2> shapes_;   // of the primitives
    std::vector<float>     wanted_;   // by TextureLibrary id
    std::vector<float>     now_;      // of the round that is under way; 0 = not seen yet
    size_t                 at_ = 0;   // the next object
    glm::vec3              eye_{0.0f};
};
