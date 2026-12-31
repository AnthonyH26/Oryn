#pragma once

#include "particles/Particles.h"
#include "render/DebugLine.h"
#include "render/GpuScene.h"
#include "render/GpuTerrains.h"
#include "render/GpuPlants.h"
#include "render/PostProcess.h"
#include "render/Quality.h"
#include "render/RenderStats.h"
#include "render/SkyMap.h"
#include "render/Swapchain.h"
#include "scene/Camera.h"
#include "scene/WorldTransforms.h"
#include "ui/GameUi.h"

#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>

#include <array>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <cmath>
#include <optional>
#include <span>
#include <string>
#include <vector>

struct ImDrawData;
struct Environment;
class Scene;
class Window;

// Draws the scene with as little work per object as possible. The CPU writes one small record per object, on all cores.
// A compute shader then finds out what is visible in the picture and in each shadow map, and the GPU draws all objects
// with the same mesh together. Shadow maps are only drawn again when something in them has changed.
class Renderer {
public:
    struct Settings {
        bool showGrid             = true;
        bool showSelectionOutline = true;
        // While looking through a camera of the scene: no grid and outline, and one entity (in a first-person view,
        // the one whose eyes it is) is not drawn, though it still casts shadows.
        bool         gameView = false;
        entt::entity hidden   = entt::null;
        bool         steady   = true;  // if the quality has it, too
        bool         veil     = false;  // leaves out what has the component Hidden
    };

    Renderer(VulkanContext& ctx, Window& window);
    ~Renderer();

    Renderer(const Renderer&) = delete;
    Renderer& operator=(const Renderer&) = delete;

    // The user interface of a game. Only drawn within an area of the window.
    struct Overlay {
        std::span<const UiQuad> quads;
        VkRect2D                area{};
    };
    // Draws the scene with these particles, then the overlay, then the UI draw data (may be null) on top.
    void drawFrame(const Scene& scene, const Camera& camera, Particles& particles, const Overlay& overlay, ImDrawData* ui);

    // From the next frame on. Cheap if nothing changes, otherwise it waits for the GPU.
    void           setQuality(const Quality& quality) { quality_ = quality, gpuScene_.maxTexture = quality.textures; }
    const Quality& quality() const { return quality_; }
    Quality::Level suggestedQuality() const { return Quality::suggested(ctx_.integrated, ctx_.videoMemory); }

    // Shows more than white paper as far as the screen can. Not together with UI draw data or captures.
    struct Hdr {
        float white = 200.0f, peak = 1000.0f;  // in nits: of white paper, and the brightest that the screen can show
    };
    void setHdr(const std::optional<Hdr>& hdr);
    bool hdr() const { return screen() != PostProcess::Screen::Normal; }  // whether it is in use now

    void setVsync(bool on) { swapchainChanged_ |= on != swapchain_.vsync, swapchain_.vsync = on; }  // from the next frame on

    // Reads back part of the next frame that is drawn (an empty rectangle means all of it).
    void captureNextFrame(VkRect2D area, CaptureCallback done);

    // Draws one more frame that is never shown, as large as the window, and hands out its pixels before it returns. Also while the
    // window is minimized. With settings and lines of its own.
    void drawPicture(const Scene& scene, const Camera& camera, Particles& particles, const Overlay& overlay, const Settings& own, std::vector<DebugLine> ownLines, CaptureCallback done);
    VkExtent2D windowExtent() const { return swapchain_.extent; }

    // Of the last frame that the GPU has finished.
    const RenderStats& stats() const { return stats_; }

    VkFormat              colorFormat() const { return swapchain_.format; }
    VkSampleCountFlagBits sampleCount() const { return samples_; }  // of the scene; the UI has one
    VkExtent2D            sceneExtent() const;  // pixels that the scene is drawn with
    uint32_t              imageCount() const { return static_cast<uint32_t>(swapchain_.images.size()); }

    Settings settings;

    std::vector<DebugLine> lines;  // drawn over the scene in each frame, until they are changed

private:
    static constexpr uint32_t kFramesInFlight = 2;
    static constexpr size_t   kMaxMirrors     = 4;
    static constexpr int      kShadowLayers   = 48;  // for the lights of the scene: a point light needs 6, others 1

    struct Frame {
        VkCommandBuffer cmd            = VK_NULL_HANDLE;
        VkSemaphore     imageAvailable = VK_NULL_HANDLE;
        VkFence         inFlight       = VK_NULL_HANDLE;
        VkDescriptorSet descriptorSet  = VK_NULL_HANDLE;
        VkQueryPool     timestamps     = VK_NULL_HANDLE;

        // Written by the CPU. The larger ones grow with the scene.
        GpuBuffer terrains, uniforms, instances, lights, commandTemplate, views, palettes, quads, lines, emitters, births, groups;
        GpuBuffer looks;  // patterns of materials, and light that passes through them
        GpuBuffer order;  // of particles that cover each other, by the GPU
        // Written by the GPU: what to draw, and which lights reach which part of the view.
        GpuBuffer decals;  // by the CPU
        GpuBuffer commands, visible, cells, decalCells, later;
        GpuBuffer drawn;  // copy of the commands of the main view, for the statistics

        uint32_t pictures = 0;  // that the descriptors refer to, see pictures_
        VkBuffer pyramid = VK_NULL_HANDLE, tufts = VK_NULL_HANDLE, skins = VK_NULL_HANDLE, morphs = VK_NULL_HANDLE, particles = VK_NULL_HANDLE;  // that the descriptors refer to

        GpuGarbage  garbage;
        RenderStats stats;
        uint32_t    commandCount = 0;  // in `drawn`
    };

    // What of a shadow map has to be drawn in this frame.
    struct ShadowView {
        int       layer = -1;  // negative: the sun, -1 for the nearest range
        glm::mat4 viewProj{1.0f};
        uint32_t  excluded = 0;
        glm::vec4 eye{0.0f};     // see CullView
        bool      flat = false;
        enum Part : uint32_t { All, Still, Restless } part = All;  // Still goes into the map that is kept, Restless on top of a copy of that
    };
    // What a shadow map shows at the moment.
    struct ShadowState {
        glm::mat4 viewProj{0.0f};
        uint64_t  casters = 0;   // checksum of what stands still
        uint64_t  restless = 0;  // and of the rest
        uint64_t  detail  = 0;   // and of the levels of detail that were drawn
        uint32_t  owner   = 0xffffffffu;
        uint32_t  drawn   = 0;   // View::shadowTurn
        bool      valid   = false;
    };

    struct ShadowMap {
        GpuImage                 image;
        std::vector<VkImageView> layers;
        uint32_t                 size = 0;
        int                      unused = 0;  // frames for which it has been larger than necessary
        bool                     ready  = false;  // has a layout
    };

    // What belongs to a point of view, and stays from one frame to the next.
    struct View {
        explicit View(VulkanContext& ctx) : post(ctx) {}

        PostProcess post;
        // How far away the farthest surface is in each part of the last picture: levels of ever larger parts.
        GpuBuffer  pyramid;
        glm::uvec2 pyramidSize{0};
        uint32_t   pyramidLevels = 0;
        bool       pyramidMade   = false;  // it has contents
        glm::mat4  lastViewProj{1.0f};
        ShadowMap  sunMap;     // one layer for each range
        ShadowMap  lightMaps;  // of the other lights: one layer per view
        std::array<ShadowState, Quality::kMaxSunRanges> sunShadows{};
        std::array<ShadowState, kShadowLayers>          layerShadows{};
        // The same without what moves, so that only that has to be drawn in each frame. Only there while something moves.
        ShadowMap                                       sunStill, lightStill;
        std::array<ShadowState, Quality::kMaxSunRanges> sunStillShadows{};
        std::array<ShadowState, kShadowLayers>          layerStillShadows{};
        uint32_t                                        shadowTurn = 0;
        VkImageView behind     = VK_NULL_HANDLE;  // of `post`, that is a texture for the shaders
        uint32_t    behindSlot = 0;
        GpuImage    fog;            // light in it, as far as it is worked out
        uint32_t    fogSteps = 0;   // its layers
        bool        depthMade = false;   // there is the depth of the last picture
        bool        behindMade = false;  // it still has the last picture
        uint32_t    mixed = 0;           // so many pictures belong together, see PostProcess::Steady
        glm::mat4   lastStill{1.0f};     // like lastViewProj, but without the shift
        float       lastSeconds = 0.0f;
    };
    // What a camera of the scene draws into, to be used like a texture; or what a mirror shows, then with more levels and as light.
    struct CameraPicture {
        explicit CameraPicture(VulkanContext& ctx) : view(ctx) {}

        View                               view;
        std::array<Frame, kFramesInFlight> frames{};  // only what belongs to the view; without commands of their own
        VkDescriptorPool                   pool = VK_NULL_HANDLE;
        VkExtent2D                         size{};
        GpuImage                           image;  // readable for shaders, except while it is drawn
        VkImageView                        shown = VK_NULL_HANDLE;  // as other textures
        uint32_t                           slot  = 0;
        bool                               mirror = false;
        uint32_t                           levels = 1;
        glm::vec4                          plane{0.0f};    // of the mirror
        bool                               ready = false;  // has been drawn
        int                                unused = 0;     // frames without a camera that draws it
        std::chrono::steady_clock::time_point drawn;
    };
    struct Shot {
        CameraPicture* picture = nullptr;
        int            texture = -1;  // of the TextureLibrary
        bool           due     = false;
        Camera         camera;
        entt::entity   hidden = entt::null;
        glm::vec4      clip{0.0f, 0.0f, 0.0f, 1.0f};  // only what is on this side of the plane
    };

    struct Direct {
        uint32_t drawable = 0, lod = 0, instance = 0;
        float    distance = 0.0f;
        bool     clear    = false;  // shows what is behind it
    };
    // Everything that the CPU works out for a frame.
    // Tufts of grass of one cell.
    struct Tufts {
        uint32_t settings, first, all, count, corners;  // an instance with what they have in common; in the buffer; how many are drawn; of a blade
    };

    struct Prepared {
        uint32_t                culled = 0;         // the first instances; the others are drawn directly
        uint32_t                commandCount = 0, closedCommands = 0, opaqueCommands = 0, cutoutCommands = 0;  // those of terrains come last
        std::vector<ShadowView> shadows;
        std::vector<int>         shadowCopies;  // layers that begin as what is kept of them
        std::vector<Direct>     blended, grid, outline;
        std::vector<Direct>     moving;  // since the last picture; each with a second instance for how it was
        bool                    steadies = false;
        PostProcess::Steady     steady;
        std::vector<Tufts>      grass;
        std::vector<Direct>     particles;           // drawable = emitter, instance = how many
        uint32_t                particleGroups = 0;  // to be moved
        bool                    hits = false;        // some of them hit things
        std::vector<glm::uvec2> sorted;              // emitters whose particles are put in order, and where their lists start
        glm::vec4               lens{0.0f};
        bool                    hides = false;  // what is behind other things is left out, see cull.comp
        glm::vec2               depthLens{0.0f};
        bool                    flat = false;  // without perspective
    };

    struct PipelineDesc {
        VkPrimitiveTopology topology    = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPolygonMode       polygonMode = VK_POLYGON_MODE_FILL;
        bool                depthBias   = false;
        bool                shadowMap   = false;  // depth only, no MSAA
        bool                sun         = false;  // that of the sun
        bool                blend       = false;
        bool                cutout      = false;
        bool                terrain     = false;
        bool                grass       = false;  // no vertices
        bool                overlay     = false;  // no vertices and no depth
        bool                sky         = false;  // behind everything, without vertices
        bool                motion      = false;  // the way since the last picture, where it is seen
        bool                early       = false;  // only the depth
        bool                lines       = false;  // of DebugLines
        bool                behind      = false;  // only where something is in front of it
        bool                particles   = false;  // no vertices, and colours are already multiplied with the opacity
    };

    void           createDescriptors();
    void           createShadowSampler();
    // Makes room for this many layers of this size, and gives back what has not been used for a while. True if the map is new.
    bool           fitShadowMap(ShadowMap& map, uint32_t size, uint32_t layers, GpuGarbage& garbage, bool still = false);
    void           destroyPipelines();
    void           preparePictures(Frame& frame, const Environment& environment, Prepared& p);
    void           recordEarlyDepth(VkCommandBuffer cmd, Frame& frame, const Prepared& p, const Environment& environment);
    void           copyEarlyDepth(VkCommandBuffer cmd);
    void           recordMotion(VkCommandBuffer cmd, const Prepared& p);
    bool           steadies() const { return quality_.steady && settings.steady && !picture_; }
    PostProcess::Screen screen() const;
    void           createPipelines();
    VkPipeline     createPipeline(const PipelineDesc& desc, VkShaderModule vert, VkShaderModule frag);
    VkPipeline     createComputePipeline(std::span<const uint32_t> shader);
    VkShaderModule loadShader(std::span<const uint32_t> code);
    void           createFrames();
    void           prepareFrame(Frame& frame, VkDescriptorPool pool);
    VkDescriptorPool createPool();
    void           destroy(View& view);
    void           destroy(CameraPicture& picture, GpuGarbage& garbage);  // the GPU must not use it anymore
    std::unique_ptr<CameraPicture> makeCameraPicture(VkCommandBuffer cmd, VkExtent2D size, bool mirror = false);
    std::vector<Shot> chooseMirrors(Frame& frame, const Scene& scene, const Camera& camera);
    std::vector<Shot> chooseShots(Frame& frame, const Scene& scene, const Camera& camera, const Overlay& overlay);
    void           draw(Frame& frame, const Shot& shot, const Scene& scene, const Particles::Frame& particles);
    void           drawView(Frame& frame, Prepared& p, const Environment& environment);
    VkExtent2D     viewExtent() const { return picture_ ? picture_->size : swapchain_.extent; }  // in the end
    void           beginFrame(Frame& frame);
    void           recreateSwapchain();

    void     reserve(Frame& frame, GpuBuffer& buffer, uint32_t binding, VkDeviceSize size, VkBufferUsageFlags usage, Memory memory);
    void     bind(Frame& frame, VkBuffer buffer, uint32_t binding);
    Prepared prepare(Frame& frame, const Scene& scene, const Camera& camera);
    void     prepareParticles(Frame& frame, Particles::Frame& now, Prepared& p);
    void     seeParticles(Frame& frame, const Particles::Frame& now, const Camera& camera, Prepared& p);
    void     sortParticles(Frame& frame, const Prepared& p);
    void     drawTransparent(VkCommandBuffer cmd, const Prepared& p, const std::function<void()>& copyBehind);
    struct Target {
        VkImage     image = VK_NULL_HANDLE;
        VkImageView view  = VK_NULL_HANDLE;
        int         shown = -1;  // which one of the swapchain; -1 = none
    };
    void     recordCommands(Frame& frame, const Target& target, const Scene& scene, const Camera& camera, Particles& particles, const Overlay& overlay, ImDrawData* ui);
    void     drawLines(VkCommandBuffer cmd, Frame& frame, VkExtent2D size);
    uint32_t prepareOverlay(Frame& frame, const Overlay& overlay);
    void     recordShadows(VkCommandBuffer cmd, const Frame& frame, const Prepared& p);
    void     drawIndirect(VkCommandBuffer cmd, const Frame& frame, const Prepared& p, uint32_t view, int shadowLayer, VkPipeline opaque, VkPipeline cutout, VkPipeline terrain, bool seen = true);
    void     drawDirect(VkCommandBuffer cmd, VkPipeline pipeline, const std::vector<Direct>& draws);
    void     readStats(Frame& frame);

    struct Capture {
        VkRect2D                    area{};
        CaptureCallback done;
    };
    void recordCapture(VkCommandBuffer cmd, VkImage image);
    void finishCaptures(Frame& frame);

    VulkanContext& ctx_;
    Window&        window_;
    Swapchain      swapchain_;
    bool           swapchainChanged_ = false;
    GpuScene       gpuScene_;
    GpuTerrains    gpuTerrains_;
    GpuPlants      gpuPlants_;
    std::chrono::steady_clock::time_point start_ = std::chrono::steady_clock::now();
    float seconds() const { return std::fmod(std::chrono::duration<float>(std::chrono::steady_clock::now() - start_).count(), 3600.0f); }
    WorldTransforms world_;
    std::vector<uint8_t>  veiled_;       // by entity index: what Settings::veil leaves out. Empty if there is nothing
    std::vector<EntityId> veiledSmoke_;  // the emitters among them
    void veil(const Scene& scene);
    bool veiled(entt::entity e) const { return entt::to_entity(e) < veiled_.size() && veiled_[entt::to_entity(e)]; }
    TextureSizes    textureSizes_;
    View           main_;             // the window
    View*          view_    = &main_;   // that is being drawn
    const CameraPicture* picture_ = nullptr;  // that it belongs to; null = the window
    std::map<std::string, std::unique_ptr<CameraPicture>> cameraPictures_;  // by name
    std::array<std::unique_ptr<CameraPicture>, kMaxMirrors> mirrors_;
    std::vector<std::pair<entt::entity, uint32_t>>          mirrorOf_;  // in this frame: which entity shows which, sorted
    glm::vec4                                              clip_{0.0f, 0.0f, 0.0f, 1.0f};  // see Shot
    SkyMap         sky_;
    // How everything was in the last picture of the window, by the index of the entity.
    struct Before {
        entt::entity   entity = entt::null;
        WorldTransform at;
    };
    struct PosedBefore {
        entt::entity entity = entt::null;
        uint32_t     first = 0, size = 0;  // in lastPalettes_
        uint64_t     hash  = 0;
    };
    std::vector<Before>      before_;
    struct Stir {
        entt::entity entity = entt::null;
        uint64_t     hash   = 0;
        uint32_t     until  = 0;  // for so long, it counts as something that moves
    };
    std::vector<Stir>        stirs_;  // by entity index
    uint32_t                 stirTurn_ = 0;
    std::vector<PosedBefore> posedBefore_;
    std::vector<glm::vec4>   lastPalettes_;
    bool                     complete_ = false;  // for a picture that somebody has asked for
    uint32_t       pictures_ = 1;  // goes up when shadow maps or the pictures of a view are replaced

    Quality               quality_;
    std::optional<Hdr>    hdr_;
    VkSampleCountFlagBits samples_ = VK_SAMPLE_COUNT_1_BIT;  // that the pipelines are for
    VkFormat              overlayFormat_ = VK_FORMAT_UNDEFINED;

    VkDescriptorSetLayout setLayout_            = VK_NULL_HANDLE;
    VkDescriptorPool      descriptorPool_       = VK_NULL_HANDLE;
    VkPipelineLayout      pipelineLayout_       = VK_NULL_HANDLE;
    VkPipeline            solidPipeline_        = VK_NULL_HANDLE;
    VkPipeline            cutoutPipeline_       = VK_NULL_HANDLE;
    VkPipeline            blendPipeline_        = VK_NULL_HANDLE;
    VkPipeline            skyPipeline_          = VK_NULL_HANDLE;  // made when the first sky is shown
    VkPipeline            motionPipeline_       = VK_NULL_HANDLE;
    VkPipeline            earlyPipeline_        = VK_NULL_HANDLE, earlyCutoutPipeline_ = VK_NULL_HANDLE;
    VkPipeline            wirePipeline_         = VK_NULL_HANDLE;  // null if fillModeNonSolid unsupported
    VkPipeline            linePipeline_         = VK_NULL_HANDLE;
    VkPipeline            shadowPipeline_       = VK_NULL_HANDLE;
    VkPipeline            sunPipeline_          = VK_NULL_HANDLE, sunCutoutPipeline_ = VK_NULL_HANDLE, sunTerrainPipeline_ = VK_NULL_HANDLE;
    VkPipeline            shadowCutoutPipeline_ = VK_NULL_HANDLE;
    VkPipeline            pyramidPipeline_      = VK_NULL_HANDLE;
    VkPipeline            grassPipeline_        = VK_NULL_HANDLE;
    VkPipeline            terrainPipeline_      = VK_NULL_HANDLE, earlyTerrainPipeline_ = VK_NULL_HANDLE, shadowTerrainPipeline_ = VK_NULL_HANDLE;
    VkPipeline            cullPipeline_         = VK_NULL_HANDLE;
    VkPipeline            lightsPipeline_       = VK_NULL_HANDLE;
    VkPipeline            fogPipeline_          = VK_NULL_HANDLE;
    VkPipeline            overlayPipeline_      = VK_NULL_HANDLE;
    VkPipeline            linesPipeline_        = VK_NULL_HANDLE, hiddenLinesPipeline_ = VK_NULL_HANDLE;
    VkPipeline            moveParticlesPipeline_ = VK_NULL_HANDLE, sortParticlesPipeline_ = VK_NULL_HANDLE, particlesPipeline_ = VK_NULL_HANDLE;

    VkSampler                              shadowSampler_ = VK_NULL_HANDLE;

    VkCommandPool                      commandPool_ = VK_NULL_HANDLE;
    std::array<Frame, kFramesInFlight> frames_{};
    uint32_t                           frameIndex_      = 0;
    float                              timestampPeriod_ = 0.0f;  // nanoseconds; 0 = not supported
    RenderStats                        stats_;

    std::vector<Capture> captures_;
    GpuBuffer            particleBuffer_;  // shared by all frames
    GpuBuffer            bladeIndices_;
    GpuBuffer            captureBuffer_;  // exists only while a capture is in flight
};
