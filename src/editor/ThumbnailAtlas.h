#pragma once

#include "assets/AssetDatabase.h"
#include "render/GpuTextures.h"

#include <imgui.h>

#include <map>
#include <string>
#include <vector>

// Thumbnails on the GPU, packed into a few large images. Uploads only what is actually shown.
class ThumbnailAtlas {
public:
    explicit ThumbnailAtlas(VulkanContext& ctx);
    ~ThumbnailAtlas();  // before ImGui's Vulkan backend is shut down

    struct Ref {
        ImTextureID texture = 0;  // 0: not available (yet)
        ImVec2      uv0, uv1;
    };
    Ref  get(const AssetInfo& asset);
    void endFrame(const std::vector<AssetInfo>& assets);  // uploads what get() asked for; after building the UI

private:
    static constexpr int kPerRow   = 12;
    static constexpr int kMaxPages = 12;

    struct Page {
        GpuImage        image;
        VkDescriptorSet set = VK_NULL_HANDLE;
    };
    struct Slot {
        int      index    = -1;
        uint64_t revision = 0;
    };

    VulkanContext&              ctx_;
    GpuTextures                 textures_;
    VkSampler                   sampler_ = VK_NULL_HANDLE;
    std::vector<Page>           pages_;
    std::map<std::string, Slot> slots_;  // by asset path
    std::vector<int>            free_;
    int                         used_ = 0;
    std::vector<std::string>    wanted_;
};
