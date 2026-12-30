#pragma once

#include "render/VulkanContext.h"

#include <glm/glm.hpp>

#include <span>
#include <vector>

// The pictures that the scene is drawn into before it gets to the screen, and what happens to them on the way: ambient occlusion,
// one colour per pixel, glow, tone mapping. Only takes the memory that is needed for what is in use.
class PostProcess {
public:
    static constexpr VkFormat kColorFormat   = VK_FORMAT_R16G16B16A16_SFLOAT;  // light, without an upper end
    static constexpr VkFormat kDepthFormat   = VK_FORMAT_D32_SFLOAT;
    static constexpr VkFormat kOverlayFormat = VK_FORMAT_R8G8B8A8_UNORM;

    enum class Screen : int { Normal, Linear, Pq };  // the last two are HDR; must match final.frag

    struct Setup {
        VkExtent2D            window{}, scene{};
        VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
        VkFormat              output  = VK_FORMAT_UNDEFINED;
        bool                  depth   = false;  // of each pixel, before the scene is drawn
        int                   occlusion = 0;    // directions
        bool                  fineOcclusion = false;
        bool                  bloom   = false;
        bool                  behind  = false;  // a copy of what is drawn already, for what one sees through
        bool                  overlay = false;  // the menus of the game are drawn into a picture of their own

        bool operator==(const Setup& o) const;
    };

    explicit PostProcess(VulkanContext& ctx);
    ~PostProcess();

    PostProcess(const PostProcess&) = delete;
    PostProcess& operator=(const PostProcess&) = delete;

    // Waits for the GPU if something has to change, and returns true then: all of the pictures below are new.
    bool         prepare(const Setup& setup);
    const Setup& setup() const { return setup_; }
    VkSampler    sampler() const { return sampler_; }  // smooth, without repeating

    GpuImage color;     // to draw into; several samples, or the same as `scene`
    GpuImage depth;     // that belongs to it
    GpuImage early;     // depth with one sample, if Setup::depth
    GpuImage scene;     // one sample; always in the general layout
    GpuImage behind;    // if Setup::behind: readable for fragment shaders, the smaller the smoother
    uint32_t behindLevels = 0;
    GpuImage occlusion; // in the general layout: open part of the sky, distance
    GpuImage overlay;   // in the general layout

    VkImage     colorImage() const { return color.image ? color.image : scene.image; }
    VkImageView colorView() const { return color.image ? color.view : scene.view; }

    // `lens` and `z` are those of the projection. Reads `early`, which has to be readable for compute shaders.
    void findOcclusion(VkCommandBuffer cmd, const glm::vec4& lens, const glm::vec2& z, float radius, bool flat);
    // Copies what has been drawn so far to `behind`. Between two rendering passes.
    void copyBehind(VkCommandBuffer cmd);
    // Copies a picture into the first level of another one, and that into the others. Afterwards, that is readable for fragment shaders,
    // and `from` is in the same layout as before.
    static void copyDown(VkCommandBuffer cmd, VkImage from, VkImageLayout layout, VkExtent2D size, bool samples, VkImage to, VkExtent2D toSize, uint32_t levels);
    // From `color`, just drawn, to `scene`, with its glow.
    void finishScene(VkCommandBuffer cmd);

    struct Look {
        int   toneMapping = 0;
        float contrast = 1.0f, saturation = 1.0f, bloom = 0.0f;
        Screen screen = Screen::Normal;
        float white = 200.0f, peak = 1000.0f;  // nits; for HDR
    };
    void draw(VkCommandBuffer cmd, const Look& look, bool withOverlay);  // the last pass, into the window

private:
    struct Push { glm::vec4 a{0.0f}, b{0.0f}, c{0.0f}, d{0.0f}; };
    struct Level { GpuImage image; VkExtent2D size{}; };

    void            destroyTargets();
    void            destroyPipelines();
    GpuImage        target(VkExtent2D size, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT, VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT, uint32_t levels = 1);
    VkPipeline      computePipeline(std::span<const uint32_t> code, int constant);
    VkPipeline      finalPipeline(VkFormat format);
    // Null for what a pass doesn't need.
    VkDescriptorSet makeSet(VkImageView source, VkImageView other, VkImageView overlay, VkImageView samples, VkImageView result, VkImageLayout sourceLayout = VK_IMAGE_LAYOUT_GENERAL);
    void            run(VkCommandBuffer cmd, VkPipeline pipeline, VkDescriptorSet set, const Push& push, VkExtent2D size);

    VulkanContext&        ctx_;
    Setup                 setup_;
    VkSampler             sampler_ = VK_NULL_HANDLE, nearest_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout setLayout_ = VK_NULL_HANDLE;
    VkDescriptorPool      pool_ = VK_NULL_HANDLE;
    VkPipelineLayout      layout_ = VK_NULL_HANDLE;
    VkPipeline            resolve_ = VK_NULL_HANDLE, occlusionPass_ = VK_NULL_HANDLE, blur_ = VK_NULL_HANDLE, final_ = VK_NULL_HANDLE;
    VkPipeline            bloom_[3]{};
    GpuImage              rawOcclusion_;
    VkExtent2D            occlusionSize_{};
    std::vector<Level>    down_, up_;  // of the glow; `up_[0]` is the result
    VkDescriptorSet       resolveSet_ = VK_NULL_HANDLE, occlusionSet_ = VK_NULL_HANDLE, blurSet_ = VK_NULL_HANDLE, finalSet_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorSet> downSets_, upSets_;
    float                        lastGlow_ = 1.0f;
};
