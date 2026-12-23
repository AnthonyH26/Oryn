#pragma once

#include "agent/EngineHost.h"
#include "render/GpuTextures.h"
#include "render/Material.h"
#include "render/Mesh.h"
#include "render/Swapchain.h"
#include "render/VkCommon.h"

#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>

#include <array>
#include <map>
#include <string>
#include <vector>

struct ImDrawData;
class Camera;
struct MeshRenderer;
struct Surface;
struct Transform;
class Scene;
class VulkanContext;
class Window;

class Renderer {
public:
    struct Settings {
        bool showGrid             = true;
        bool showSelectionOutline = true;
        // While looking through a camera of the scene: no grid and outline, and one entity (in a first-person view,
        // the one whose eyes it is) is not drawn, though it still casts shadows.
        bool         gameView = false;
        entt::entity hidden   = entt::null;
    };

    Renderer(VulkanContext& ctx, Window& window);
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // Draws the scene, then the UI draw data (may be null) on top.
    void drawFrame(const Scene& scene, const Camera& camera, ImDrawData* ui);

    // Reads back part of the next frame that is drawn (an empty rectangle means all of it).
    void captureNextFrame(VkRect2D area, EngineHost::CaptureCallback done);

    VkFormat              colorFormat() const { return swapchain_.format; }
    VkFormat              depthFormat() const { return swapchain_.depthFormat; }
    VkSampleCountFlagBits sampleCount() const { return swapchain_.samples; }
    uint32_t              imageCount() const { return static_cast<uint32_t>(swapchain_.images.size()); }

    Settings settings;

private:
    static constexpr uint32_t kFramesInFlight = 2;

    struct Buffer {
        VkBuffer       buffer = VK_NULL_HANDLE;
        VkDeviceMemory memory = VK_NULL_HANDLE;
        void*          mapped = nullptr;
    };

    struct Frame {
        VkCommandBuffer cmd            = VK_NULL_HANDLE;
        VkSemaphore     imageAvailable = VK_NULL_HANDLE;
        VkFence         inFlight       = VK_NULL_HANDLE;
        Buffer          uniforms;
        VkDescriptorSet descriptorSet = VK_NULL_HANDLE;
    };

    struct MeshRange {
        uint32_t firstIndex   = 0;
        uint32_t indexCount   = 0;
        int32_t  vertexOffset = 0;
    };

    // An imported model from the MeshLibrary; the index in imported_ is its library id.
    struct ImportedMesh {
        Buffer    vertices;
        Buffer    indices;
        int       version = 0;
    };

    // One draw call: geometry with its material worked out.
    struct Draw {
        MeshRange       range;
        int             meshId = -1;  // -1: the shared primitive buffers
        glm::mat4       model{1.0f};
        glm::vec4       color{1.0f}, params{0.0f}, emissive{0.0f}, extra{1.0f, 0.0f, 0.0f, 0.0f};  // as in PushData
        VkDescriptorSet textures  = VK_NULL_HANDLE;
        AlphaMode       alphaMode = AlphaMode::Opaque;
        float           distance  = 0.0f;  // to the camera, for sorting
        entt::entity    entity    = entt::null;
        glm::vec3       center{0.0f};      // bounding sphere in the world
        float           radius    = 0.0f;
    };

    struct PipelineDesc {
        VkPrimitiveTopology topology    = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPolygonMode       polygonMode = VK_POLYGON_MODE_FILL;
        bool                depthBias   = false;
        bool                shadowMap   = false;  // depth only, no MSAA
        bool                blend       = false;
    };

    void createDescriptors();
    void createShadowMap();
    GpuImage createDepthImage(uint32_t size, uint32_t layers);
    void createPipelines();
    VkPipeline createPipeline(const PipelineDesc& desc, VkShaderModule vert, VkShaderModule frag);
    void uploadMeshes();
    void uploadAssets();  // whatever was imported or reloaded since the last frame
    VkSampler       sampler(const SamplerDesc& desc);
    VkDescriptorSet textureSet(const std::array<int, 5>& textures);
    void            resetTextureSets();
    void            collectDraws(const Transform& transform, const MeshRenderer& mesh, const Surface* surface, const glm::vec3& eye, std::vector<Draw>& draws);
    void createFrames();
    void recreateSwapchain();
    void recordCommands(Frame& frame, uint32_t imageIndex, const Scene& scene, const Camera& camera, ImDrawData* ui);

    void submitDraw(VkCommandBuffer cmd, const Draw& d);
    void drawShadows(VkCommandBuffer cmd, VkImageView target, uint32_t size, const glm::mat4& viewProj, int layer, entt::entity light,
                     const std::vector<Draw>& draws);

    struct Capture {
        VkRect2D                    area{};
        EngineHost::CaptureCallback done;
    };
    void recordCapture(VkCommandBuffer cmd, VkImage image);
    void finishCaptures(Frame& frame);

    Buffer createBuffer(VkBufferUsageFlags usage, VkDeviceSize size, const void* data);
    void destroyBuffer(Buffer& b);
    VkShaderModule loadShader(const std::string& path);

    VulkanContext& ctx_;
    Window&        window_;
    Swapchain      swapchain_;

    VkDescriptorSetLayout setLayout_      = VK_NULL_HANDLE;
    VkDescriptorPool      descriptorPool_ = VK_NULL_HANDLE;
    VkPipelineLayout      pipelineLayout_ = VK_NULL_HANDLE;
    VkPipeline            solidPipeline_  = VK_NULL_HANDLE;
    VkPipeline            wirePipeline_   = VK_NULL_HANDLE;  // null if fillModeNonSolid unsupported
    VkPipeline            linePipeline_   = VK_NULL_HANDLE;
    VkPipeline            shadowPipeline_ = VK_NULL_HANDLE;
    VkPipeline            shadowCutoutPipeline_ = VK_NULL_HANDLE;
    VkPipeline            blendPipeline_  = VK_NULL_HANDLE;

    // Set 1: the textures of a material, one set for each combination in use.
    GpuTextures                                   gpuTextures_;
    VkDescriptorSetLayout                         textureLayout_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorPool>                 texturePools_;
    std::map<std::array<int, 5>, VkDescriptorSet> textureSets_;
    std::map<int, VkSampler>                      samplers_;
    GpuImage                                      white_, flatNormal_;
    struct Texture {
        GpuImage image;
        int      version = 0;
    };
    std::vector<Texture> textures_;  // by TextureLibrary id

    GpuImage  shadowMap_;                         // of the sun
    GpuImage  lightShadows_;                      // of the other lights: one array layer per view
    std::vector<VkImageView> lightShadowLayers_;
    VkSampler shadowSampler_ = VK_NULL_HANDLE;

    Buffer                                vertexBuffer_;
    Buffer                                indexBuffer_;
    std::array<MeshRange, kPrimitiveCount> primitiveRanges_{};
    MeshRange                             gridRange_;
    MeshRange                             axisXRange_;
    MeshRange                             axisZRange_;
    std::vector<ImportedMesh>             imported_;

    VkCommandPool                      commandPool_ = VK_NULL_HANDLE;
    std::array<Frame, kFramesInFlight> frames_{};
    uint32_t                           frameIndex_ = 0;

    std::vector<Capture> captures_;
    Buffer               captureBuffer_;  // exists only while a capture is in flight
};
