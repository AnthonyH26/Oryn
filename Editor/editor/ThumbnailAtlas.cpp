#include "editor/ThumbnailAtlas.h"

#include "render/VulkanContext.h"

#include <imgui_impl_vulkan.h>

#include <algorithm>
#include <deque>
#include <set>

ThumbnailAtlas::ThumbnailAtlas(VulkanContext& ctx) : ctx_(ctx), textures_(ctx) {
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter    = VK_FILTER_LINEAR;
    si.minFilter    = VK_FILTER_LINEAR;
    si.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    si.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VK_CHECK(vkCreateSampler(ctx_.device, &si, nullptr, &sampler_));
}

ThumbnailAtlas::~ThumbnailAtlas() {
    for (Page& p : pages_) {
        ImGui_ImplVulkan_RemoveTexture(p.set);
        ctx_.destroy(p.image);
    }
    vkDestroySampler(ctx_.device, sampler_, nullptr);
}

ThumbnailAtlas::Ref ThumbnailAtlas::get(const AssetInfo& asset) {
    if (asset.state != AssetInfo::State::Ready) return {};
    const auto it = slots_.find(asset.path);
    if (it == slots_.end() || it->second.revision != asset.revision) wanted_.push_back(asset.path);
    if (it == slots_.end()) return {};
    constexpr int   kPerPage = kPerRow * kPerRow;
    constexpr float kStep    = 1.0f / kPerRow, kInset = 0.5f / (kPerRow * kThumbnailSize);  // no bleeding from neighbours
    const int       index    = it->second.index % kPerPage;
    const float     u = float(index % kPerRow) * kStep, v = float(index / kPerRow) * kStep;
    return {(ImTextureID)pages_[size_t(it->second.index / kPerPage)].set, {u + kInset, v + kInset}, {u + kStep - kInset, v + kStep - kInset}};
}

void ThumbnailAtlas::endFrame(const AssetDatabase& database) {
    if (wanted_.empty()) return;
    const std::vector<AssetInfo>& assets = database.assets();
    std::deque<Image>             images;  // until they are uploaded
    constexpr int    kPerPage = kPerRow * kPerRow;
    constexpr size_t kBudget  = 32;  // the rest follows in the next frames

    // Give back the slots of assets that no longer exist.
    std::set<std::string> existing;
    for (const AssetInfo& a : assets) existing.insert(a.path);
    std::erase_if(slots_, [&](const auto& entry) {
        if (existing.count(entry.first)) return false;
        free_.push_back(entry.second.index);
        return true;
    });

    std::map<int, std::vector<GpuTextures::Region>> regions;  // by page
    if (wanted_.size() > kBudget) wanted_.resize(kBudget);
    for (const std::string& path : wanted_) {
        const auto asset = std::find_if(assets.begin(), assets.end(), [&](const AssetInfo& a) { return a.path == path; });
        if (asset == assets.end() || (!slots_.count(path) && free_.empty() && used_ >= kPerPage * kMaxPages)) continue;  // full: these keep showing an icon
        const Image& image = images.emplace_back(database.thumbnail(*asset));
        if (image.width != kThumbnailSize || image.height != kThumbnailSize) continue;
        Slot& slot = slots_[path];
        if (slot.index < 0) {
            if (!free_.empty()) {
                slot.index = free_.back();
                free_.pop_back();
            } else if (used_ < kPerPage * kMaxPages) {
                slot.index = used_++;
            } else {
                slots_.erase(path);  // full: these keep showing an icon
                continue;
            }
        }
        slot.revision  = asset->revision;
        const int page = slot.index / kPerPage, index = slot.index % kPerPage;
        while (page >= static_cast<int>(pages_.size())) {
            Page p;
            p.image = textures_.createBlank(kPerRow * kThumbnailSize, kPerRow * kThumbnailSize);
            p.set   = ImGui_ImplVulkan_AddTexture(sampler_, p.image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
            pages_.push_back(p);
        }
        regions[page].push_back({index % kPerRow * kThumbnailSize, index / kPerRow * kThumbnailSize, &image});
    }
    for (const auto& [page, list] : regions) textures_.update(pages_[size_t(page)].image, list);
    wanted_.clear();
}
