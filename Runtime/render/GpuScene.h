#pragma once

#include "render/GpuTextures.h"
#include "render/Material.h"
#include "render/Mesh.h"
#include "render/TextureSizes.h"
#include "terrain/Plants.h"
#include "render/VulkanContext.h"

#include <vk_mem_alloc.h>

#include <array>
#include <chrono>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

// Everything a frame still needs until the GPU has finished it.
struct GpuGarbage {
    std::vector<GpuBuffer> buffers;
    std::vector<GpuImage>  images;
    std::vector<VkImageView> views;  // further ones
    std::vector<uint32_t>  textureSlots;
    struct Range {
        bool                 vertices;
        VmaVirtualAllocation allocation;
        uint32_t             generation;  // of the buffers
    };
    std::vector<Range> ranges;
};

// The meshes and textures of the scene in GPU memory: all meshes in one vertex and one index buffer, and all textures in
// one descriptor array, so that nothing has to be bound between objects. Follows the MeshLibrary and TextureLibrary.
class GpuScene {
public:
    explicit GpuScene(VulkanContext& ctx);
    ~GpuScene();

    GpuScene(const GpuScene&) = delete;
    GpuScene& operator=(const GpuScene&) = delete;

    // Records copies of whatever is new since the last call. Large amounts of textures arrive over several frames,
    // unless `everything` is set; until then objects are drawn without them. Compressed textures are only there in the size
    // that `sizes` asks for, and are read again from their files, on another thread, when that changes.
    void update(VkCommandBuffer cmd, GpuGarbage& garbage, const TextureSizes& sizes, bool everything);
    bool newTextures() const;  // since the last update()
    std::pair<uint64_t, uint64_t> textureMemory() const { return {textureBytes_, textureBytesWhole_}; }  // now, and if all were in full size
    int  maxTexture = kMaxTextureSize;  // along the longer side; larger ones are made smaller
    void free(GpuGarbage& garbage);  // once the GPU is done with the frame

    // Something that can be drawn: a mesh, or one part of a model.
    struct Drawable {
        struct Level {
            uint32_t firstIndex = 0, indexCount = 0;
            float    error = 0.0f;
        };
        std::array<Level, kMaxLods> levels;
        uint32_t                    lods         = 1;
        int32_t                     vertexOffset = 0;
        AlphaMode                   alphaMode    = AlphaMode::Opaque;  // when drawn with the materials of the model
        bool                        closed       = false;  // the backs of its triangles are never seen from outside
    };
    const std::vector<Drawable>& drawables() const { return drawables_; }
    uint32_t                     primitive(PrimitiveType type) const { return static_cast<uint32_t>(type); }
    uint32_t                     grid(int part) const { return kPrimitiveCount + static_cast<uint32_t>(part); }  // lines, x axis, z axis
    uint32_t                     patch() const { return kPrimitiveCount + 3; }  // of terrains, see GpuTerrains
    uint32_t                     plant(plants::Part part) const { return patch() + 1 + static_cast<uint32_t>(part); }
    uint32_t                     model(int id) const { return firstDrawable_[static_cast<size_t>(id)]; }  // the whole; its parts follow

    static constexpr uint32_t kWhite = 0, kFlatNormal = 1;
    uint32_t                  textureSlot(int id, uint32_t fallback = kWhite) const {
        if (id < 0 || static_cast<size_t>(id) >= textures_.size()) return fallback;
        const Texture& t    = textures_[static_cast<size_t>(id)];
        const uint32_t slot = t.shown ? t.shown : t.slot;
        return slot ? slot : fallback;
    }
    void     show(int id, uint32_t slot) { if (static_cast<size_t>(id) < textures_.size()) textures_[static_cast<size_t>(id)].shown = slot; }  // instead of what was loaded
    void     hide(uint32_t slot) { for (Texture& t : textures_) if (t.shown == slot) t.shown = 0; }
    uint32_t addTexture(const GpuImage& image, const SamplerDesc& sampler);  // gives its slot; it is given back with GpuGarbage::textureSlots
    uint64_t version() const { return version_; }  // changes with the geometry

    // Added to the index of a vertex of the model, this gives its index in skins().
    uint32_t skinOffset(int id) const { return skinOffset_[static_cast<size_t>(id)]; }

    VkBuffer              skins() const { return skins_.buffer; }  // SkinVertex
    VkBuffer              morphs() const { return morphs_.buffer; }  // MorphDelta
    VkBuffer              vertices() const { return vertices_.buffer; }
    VkBuffer              indices() const { return indices_.buffer; }
    VkDescriptorSetLayout textureLayout() const { return layout_; }
    VkDescriptorSet       textureSet() const { return set_; }

private:
    struct Range {
        VmaVirtualAllocation allocation = nullptr;
        VkDeviceSize         offset     = 0;
    };
    struct Mesh {
        const MeshData* data    = nullptr;
        int             version = 0;
        Range           vertices, indices;  // the indices of all levels of detail follow each other
    };
    struct Texture {
        GpuImage image;
        uint32_t slot    = 0;
        uint32_t shown   = 0;            // see show()
        int      version = 0;
        int      width = 0, height = 0;  // in full size
        int      skip = 0;               // so many times it was halved
        int      asked = -1;             // for this
        uint64_t bytes = 0, whole = 0;
        std::string file;                // that has the other sizes; "" = there is none
        uint64_t    blocksEnd = 0;
        std::chrono::steady_clock::time_point fits;  // when it was not too large for the last time
    };
    struct SizeReader;

    bool      place(Mesh& mesh);
    void      retire(Mesh& mesh, GpuGarbage& garbage);
    void      grow(GpuGarbage& garbage, size_t vertices, size_t indices);
    void      listDrawables();
    void      updateSkins(VkCommandBuffer cmd, GpuGarbage& garbage);
    void      updateMeshes(VkCommandBuffer cmd, GpuGarbage& garbage);
    void      updateTextures(VkCommandBuffer cmd, GpuGarbage& garbage, const TextureSizes& sizes, bool everything);
    void      resizeTextures(VkCommandBuffer cmd, GpuGarbage& garbage, const TextureSizes& sizes, bool everything);
    int       skipFor(int width, int height, float wanted) const;
    void      drop(Texture& texture, GpuGarbage& garbage);
    VkSampler sampler(const SamplerDesc& desc);

    VulkanContext& ctx_;
    GpuTextures    uploader_;

    GpuBuffer             vertices_, indices_;
    GpuBuffer             skins_, morphs_;  // of all models that can move, one after the other
    std::vector<uint32_t> skinOffset_;
    std::vector<std::pair<int, int>> skinned_;  // models in these buffers, and their versions
    VmaVirtualBlock       vertexSpace_ = nullptr, indexSpace_ = nullptr;
    uint32_t              generation_ = 0;  // increases when the buffers are replaced
    std::vector<MeshData> builtIn_;  // primitives, then the grid
    uint32_t              gridLines_ = 0;
    std::vector<Mesh>     meshes_;   // built-in ones, then the models by library id
    std::vector<Drawable> drawables_;
    std::vector<uint32_t> firstDrawable_;
    uint64_t              version_ = 0;

    VkDescriptorSetLayout    layout_ = VK_NULL_HANDLE;
    VkDescriptorPool         pool_   = VK_NULL_HANDLE;
    VkDescriptorSet          set_    = VK_NULL_HANDLE;
    std::map<int, VkSampler> samplers_;
    GpuImage                 white_, flatNormal_;
    std::vector<Texture>     textures_;  // by TextureLibrary id
    std::unique_ptr<SizeReader> reader_;
    uint64_t                 textureBytes_ = 0, textureBytesWhole_ = 0;
    std::vector<uint32_t>    freeSlots_;
    uint32_t                 usedSlots_ = 0, maxSlots_ = 0;
};
