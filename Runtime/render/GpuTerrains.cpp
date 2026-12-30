#include "render/GpuTerrains.h"

#include "core/Jobs.h"
#include "scene/Scene.h"
#include "scene/WorldTransforms.h"

#include <glm/gtc/packing.hpp>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr int      kTile     = TerrainData::kTile;
constexpr uint32_t kMips     = 7;  // down to one pixel for each tile, so that a tile never depends on its neighbours
constexpr int      kPatience = 300;

VkFormat formatOf(int map) { return map == 0 ? VK_FORMAT_R32_SFLOAT : map == 1 ? VK_FORMAT_R16G16_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM; }
uint32_t mipsOf(int map) { return map == 0 ? 1 : kMips; }

constexpr size_t kTileBytes = [] {  // with all smaller sizes; the pixels of all formats have 4 bytes
    size_t n = 0;
    for (uint32_t m = 0; m < kMips; ++m) n += static_cast<size_t>(kTile >> m) * static_cast<size_t>(kTile >> m) * 4;
    return n;
}();

void barrier(VkCommandBuffer cmd, VkImage image, uint32_t mips, VkImageLayout from, VkImageLayout to, bool before) {
    constexpr VkPipelineStageFlags2 kShaders = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT;
    VkImageMemoryBarrier2 b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2};
    b.srcStageMask     = before ? kShaders : VK_PIPELINE_STAGE_2_COPY_BIT;
    b.srcAccessMask    = before ? VK_ACCESS_2_NONE : VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstStageMask     = before ? VK_PIPELINE_STAGE_2_COPY_BIT : kShaders;
    b.dstAccessMask    = before ? VK_ACCESS_2_TRANSFER_WRITE_BIT : VK_ACCESS_2_SHADER_SAMPLED_READ_BIT;
    b.oldLayout        = from;
    b.newLayout        = to;
    b.image            = image;
    b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, mips, 0, 1};
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.imageMemoryBarrierCount = 1;
    d.pImageMemoryBarriers    = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

// Writes a tile and its smaller sizes, each an average of four.
template <typename Pixel, typename Store>
void writeTile(std::vector<Pixel>& level, uint8_t* out, Store&& store) {
    for (int size = kTile; size > 0; size /= 2) {
        for (int i = 0; i < size * size; ++i, out += 4) {
            const uint32_t bits = store(level[static_cast<size_t>(i)]);
            std::memcpy(out, &bits, 4);
        }
        for (int z = 0; z < size / 2; ++z) for (int x = 0; x < size / 2; ++x) {
            const auto at = [&](int dx, int dz) { return level[static_cast<size_t>((z * 2 + dz) * size + x * 2 + dx)]; };
            level[static_cast<size_t>(z * (size / 2) + x)] = (at(0, 0) + at(1, 0) + at(0, 1) + at(1, 1)) * 0.25f;
        }
    }
}

}  // namespace

GpuTerrains::~GpuTerrains() {
    for (Ground& g : grounds_) for (GpuImage& i : g.maps) ctx_.destroy(i);
}

const GpuTerrains::Ground* GpuTerrains::find(const Scene& scene, entt::entity e) const {
    for (const Ground& g : grounds_) if (g.scene == &scene && g.entity == e) return &g;
    return nullptr;
}

void GpuTerrains::retire(Ground& g, GpuGarbage& garbage) {
    for (int m = 0; m < Count; ++m) {
        if (g.maps[static_cast<size_t>(m)].image) garbage.images.push_back(g.maps[static_cast<size_t>(m)]);
        if (g.slots[static_cast<size_t>(m)]) garbage.textureSlots.push_back(g.slots[static_cast<size_t>(m)]);
    }
    g.maps  = {};
    g.slots = {};
    g.shown = nullptr;
}

void GpuTerrains::update(VkCommandBuffer cmd, GpuGarbage& garbage, const Scene& scene) {
    for (Ground& g : grounds_) ++g.unused;
    for (const auto [e, t] : scene.registry().view<const Terrain>().each()) {
        Ground* g = const_cast<Ground*>(find(scene, e));
        if (!g) {
            // Undo gives entities new handles, but the ground is still mostly the same.
            const auto like = std::find_if(grounds_.begin(), grounds_.end(), [&, id = e](const Ground& x) {
                return x.scene == &scene && x.unused && (!scene.registry().valid(x.entity) || !scene.has<Terrain>(x.entity)) && x.entity != id;
            });
            if (like != grounds_.end()) g = &*like, g->entity = e;
            else g = &grounds_.emplace_back(Ground{&scene, e, nullptr, {}, {}, 0});
        }
        g->unused = 0;
        if (g->shown != t.ground) upload(cmd, garbage, *g, t.ground);
    }
    std::erase_if(grounds_, [&](Ground& g) {
        if (g.unused < kPatience) return false;
        retire(g, garbage);
        return true;
    });
}

void GpuTerrains::upload(VkCommandBuffer cmd, GpuGarbage& garbage, Ground& g, const TerrainPtr& now) {
    const TerrainData& d     = *now;
    const auto         side  = static_cast<uint32_t>(d.side());
    const bool         fits  = g.shown && g.shown->tiles == d.tiles;
    const TerrainPtr   shown = fits ? g.shown : nullptr;
    if (!fits) retire(g, garbage);
    bool wanted[Count] = {true, true, false, false};
    for (size_t i = 0; i < d.paint.size(); ++i) {
        const auto& p = d.paint[i];
        if (!p) continue;
        wanted[PaintA] = true;
        if (wanted[PaintB] || g.maps[PaintB].image) break;  // once there, it stays
        if (shown && shown->paint[i] == p) continue;        // looked at before
        for (const auto& w : p->at) if (w[4] | w[5] | w[6] | w[7]) { wanted[PaintB] = true; break; }
    }

    // Which tiles of which maps.
    struct Job {
        int tile, map;
    };
    std::vector<Job> jobs;
    const int        n       = d.tiles;
    const auto       reshaped = [&](int x, int z) {
        const auto i = static_cast<size_t>(std::clamp(z, 0, n - 1) * n + std::clamp(x, 0, n - 1));
        return !shown || shown->heights[i] != d.heights[i] || shown->spacing != d.spacing;
    };
    bool fresh[Count] = {};
    for (int m = 0; m < Count; ++m) {
        const auto k = static_cast<size_t>(m);
        if (!wanted[m] && !g.maps[k].image) continue;  // once there, it stays
        if (!g.maps[k].image) {
            VkImageCreateInfo ii{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
            ii.imageType   = VK_IMAGE_TYPE_2D;
            ii.format      = formatOf(m);
            ii.extent      = {side, side, 1};
            ii.mipLevels   = mipsOf(m);
            ii.arrayLayers = 1;
            ii.samples     = VK_SAMPLE_COUNT_1_BIT;
            ii.tiling      = VK_IMAGE_TILING_OPTIMAL;
            ii.usage       = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
            g.maps[k]      = ctx_.createImage(ii, VK_IMAGE_ASPECT_COLOR_BIT);
            g.slots[k]     = scene_.addTexture(g.maps[k], {SamplerDesc::Clamp, SamplerDesc::Clamp, m == Heights});
            fresh[m]       = true;
        }
        for (int i = 0; i < n * n; ++i) {
            const int  x = i % n, z = i / n;
            const auto t = static_cast<size_t>(i);
            const bool changed = m == Heights ? reshaped(x, z)
                               : m == Slopes  ? reshaped(x, z) || reshaped(x - 1, z) || reshaped(x + 1, z) || reshaped(x, z - 1) || reshaped(x, z + 1)
                                              : !shown || shown->paint[t] != d.paint[t];
            if (changed || fresh[m]) jobs.push_back({i, m});
        }
    }
    g.shown = now;
    if (jobs.empty()) return;

    const GpuBuffer staging = ctx_.createBuffer(jobs.size() * kTileBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Memory::Staging);
    garbage.buffers.push_back(staging);
    ::jobs::parallelFor(jobs.size(), 4, [&](size_t begin, size_t end) {
        std::vector<glm::vec4> pixels(kTile * kTile);
        std::vector<glm::vec2> slopes(kTile * kTile);
        for (size_t j = begin; j < end; ++j) {
            uint8_t*   out = staging.mapped + j * kTileBytes;
            const auto t   = static_cast<size_t>(jobs[j].tile);
            const int  tx = jobs[j].tile % n * kTile, tz = jobs[j].tile / n * kTile;
            if (jobs[j].map == Heights) {
                std::memcpy(out, d.heights[t]->at.data(), sizeof(d.heights[t]->at));
            } else if (jobs[j].map == Slopes) {
                for (int z = 0; z < kTile; ++z) for (int x = 0; x < kTile; ++x) {
                    // At the edges, over one square instead of two.
                    const int   x0 = std::max(tx + x - 1, 0), x1 = std::min(tx + x + 1, d.side() - 1), z0 = std::max(tz + z - 1, 0), z1 = std::min(tz + z + 1, d.side() - 1);
                    slopes[static_cast<size_t>(z * kTile + x)] = glm::vec2(d.height(x1, tz + z) - d.height(x0, tz + z), d.height(tx + x, z1) - d.height(tx + x, z0)) / (glm::vec2(x1 - x0, z1 - z0) * d.spacing);
                }
                writeTile(slopes, out, [](const glm::vec2& s) { return glm::packHalf2x16(s); });
            } else {
                const size_t first = jobs[j].map == PaintA ? 0 : 4;
                for (size_t i = 0; i < pixels.size(); ++i) {
                    if (!d.paint[t]) pixels[i] = {first ? 0.0f : 1.0f, 0.0f, 0.0f, 0.0f};
                    else for (int c = 0; c < 4; ++c) pixels[i][c] = static_cast<float>(d.paint[t]->at[i][first + static_cast<size_t>(c)]) / 255.0f;
                }
                writeTile(pixels, out, [](const glm::vec4& p) { return glm::packUnorm4x8(p); });
            }
        }
    });
    for (int m = 0; m < Count; ++m) {
        std::vector<VkBufferImageCopy> copies;
        for (size_t j = 0; j < jobs.size(); ++j) {
            if (jobs[j].map != m) continue;
            VkDeviceSize at = j * kTileBytes;
            for (uint32_t mip = 0; mip < mipsOf(m); ++mip) {
                const uint32_t    size = static_cast<uint32_t>(kTile) >> mip;
                VkBufferImageCopy c{};
                c.bufferOffset     = at;
                c.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, mip, 0, 1};
                c.imageOffset      = {static_cast<int32_t>(static_cast<uint32_t>(jobs[j].tile % n) * size), static_cast<int32_t>(static_cast<uint32_t>(jobs[j].tile / n) * size), 0};
                c.imageExtent      = {size, size, 1};
                copies.push_back(c);
                at += VkDeviceSize(size) * size * 4;
            }
        }
        if (copies.empty()) continue;
        const VkImage image = g.maps[static_cast<size_t>(m)].image;
        barrier(cmd, image, mipsOf(m), fresh[m] ? VK_IMAGE_LAYOUT_UNDEFINED : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, true);
        vkCmdCopyBufferToImage(cmd, staging.buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(copies.size()), copies.data());
        barrier(cmd, image, mipsOf(m), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, false);
    }
}

void GpuTerrains::choose(const Scene& scene, const WorldTransforms& world, const glm::vec3& eye, float detail, std::vector<GpuTerrain>& terrains, std::vector<Patch>& patches) const {
    for (const auto [e, t] : scene.registry().view<const Terrain>().each()) {
        const Ground* g = find(scene, e);
        if (!g || !g->shown || !g->slots[Heights]) continue;
        const TerrainData&    d  = *g->shown;
        const WorldTransform& at = world[e];
        GpuTerrain            out{};
        out.rotation = {at.rotation.x, at.rotation.y, at.rotation.z, at.rotation.w};
        out.position = glm::vec4(at.position, d.spacing);
        out.scale    = glm::vec4(at.scale, static_cast<float>(d.side()));
        out.layers   = static_cast<uint32_t>(std::min<size_t>(t.layers.size(), TerrainData::kLayers));
        out.painted  = g->slots[PaintB] ? 2 : g->slots[PaintA] ? 1 : 0;
        out.maps     = {g->slots[Heights], g->slots[Slopes], g->slots[PaintA], g->slots[PaintB]};
        for (uint32_t i = 0; i < out.layers; ++i) {
            const TerrainLayer& l = t.layers[i];
            out.layer[i].color    = glm::vec4(glm::pow(glm::max(l.color, glm::vec3(0.0f)), glm::vec3(2.2f)), 1.0f / std::max(l.size, 0.01f));
            out.layer[i].params   = {l.roughness, l.metallic, l.normalMap.id >= 0 ? 1.0f : 0.0f, l.variation};
            out.layer[i].maps     = {scene_.textureSlot(l.colorMap.id), scene_.textureSlot(l.normalMap.id, GpuScene::kFlatNormal), scene_.textureSlot(l.metallicRoughnessMap.id), 0};
        }
        const auto terrain = static_cast<uint32_t>(terrains.size());
        terrains.push_back(out);

        // A tree of squares: each is divided into four for as long as the camera is near. Within its distance, a patch slowly becomes like the
        // next larger ones, so that there are no gaps or jumps between them.
        const float     flat  = std::max(std::abs(at.scale.x), std::abs(at.scale.z));
        const glm::vec3 local = glm::conjugate(at.rotation) * (eye - at.position);  // in metres
        const float     reach = 5.0f * detail * static_cast<float>(kPatch) * d.spacing * flat;  // of the finest level
        const float     half  = d.size() * 0.5f;
        struct Box {
            glm::vec3 low, high;
        };
        const auto boxOf = [&](int x, int z, int size) {
            float low = 1e30f, high = -1e30f;
            for (int tz = z / kTile; tz <= std::min((z + size) / kTile, d.tiles - 1); ++tz) for (int tx = x / kTile; tx <= std::min((x + size) / kTile, d.tiles - 1); ++tx) {
                const auto& tile = *d.heights[static_cast<size_t>(tz * d.tiles + tx)];
                low = std::min(low, tile.low), high = std::max(high, tile.high);
            }
            const float x1 = static_cast<float>(std::min(x + size, d.side() - 1)), z1 = static_cast<float>(std::min(z + size, d.side() - 1));
            const glm::vec3 a = glm::vec3(static_cast<float>(x) * d.spacing - half, low, static_cast<float>(z) * d.spacing - half) * at.scale;
            const glm::vec3 b = glm::vec3(x1 * d.spacing - half, high, z1 * d.spacing - half) * at.scale;
            return Box{glm::min(a, b), glm::max(a, b)};
        };
        int top = kPatch, levels = 0;
        while (top < d.side()) top *= 2, ++levels;
        const auto visit = [&](const auto& self, int x, int z, int size, int level) -> void {
            if (x >= d.side() - 1 || z >= d.side() - 1) return;
            const Box       box  = boxOf(x, z, size);
            const glm::vec3 closest = glm::clamp(local, box.low, box.high);
            if (level > 0 && glm::distance(closest, local) < reach * static_cast<float>(1 << (level - 1))) {
                for (int i = 0; i < 4; ++i) self(self, x + (i & 1) * size / 2, z + (i >> 1) * size / 2, size / 2, level - 1);
                return;
            }
            const glm::vec3 centre = at.position + at.rotation * ((box.low + box.high) * 0.5f);
            patches.push_back({terrain, e, glm::vec4(centre, glm::distance(box.low, box.high) * 0.5f),
                               {static_cast<float>(x), static_cast<float>(z), static_cast<float>(size / kPatch), level == levels ? 1e30f : reach * static_cast<float>(1 << level)}, d.form});
        };
        visit(visit, 0, 0, top, levels);
    }
}
