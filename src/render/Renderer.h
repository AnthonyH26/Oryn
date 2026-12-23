#pragma once

#include "agent/EngineHost.h"
#include "render/Mesh.h"
#include "render/Swapchain.h"
#include "render/VkCommon.h"

#include <glm/glm.hpp>

#include <array>
#include <string>
#include <vector>

struct ImDrawData;
class Camera;
struct Entity;
class Scene;
class VulkanContext;
class Window;

class Renderer {
public:
    struct Settings {
        bool showGrid             = true;
        bool showSelectionOutline = true;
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
        MeshRange range;
    };

    struct PipelineDesc {
        VkPrimitiveTopology topology    = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPolygonMode       polygonMode = VK_POLYGON_MODE_FILL;
        bool                depthBias   = false;
        bool                shadowMap   = false;  // depth only, no MSAA
    };

    void createDescriptors();
    void createShadowMap();
    void createPipelines();
    VkPipeline createPipeline(const PipelineDesc& desc, VkShaderModule vert, VkShaderModule frag);
    void uploadMeshes();
    void uploadImportedMeshes();
    void createFrames();
    void recreateSwapchain();
    void recordCommands(Frame& frame, uint32_t imageIndex, const Scene& scene, const Camera& camera, ImDrawData* ui);

    void drawEntity(VkCommandBuffer cmd, const Entity& e, const glm::vec4& color, const glm::vec4& params);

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

    GpuImage  shadowMap_;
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
