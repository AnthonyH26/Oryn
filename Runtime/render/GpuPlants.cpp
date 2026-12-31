#include "render/GpuPlants.h"

#include "core/Jobs.h"
#include "scene/Scene.h"
#include "scene/WorldTransforms.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <functional>

namespace {

constexpr int kPatience = 120;  // frames until a cell is forgotten
constexpr int kNewCells = 24;   // in one frame; the nearest first

uint64_t mix(uint64_t h, uint64_t v) {
    h = (h ^ v) * 0x9e3779b97f4a7c15ull;
    return h ^ (h >> 32);
}

uint64_t formOf(const Terrain& land, const TerrainPlant& p, const WorldTransform& at) {
    uint64_t h = 1;
    for (const float f : {p.amount, p.variation, p.maxSlope, p.patches, land.ground->spacing, at.position.x, at.position.y, at.position.z, at.rotation.x, at.rotation.y, at.rotation.z, at.rotation.w,
                          at.scale.x, at.scale.y, at.scale.z}) h = mix(h, std::bit_cast<uint32_t>(f));
    h = mix(mix(mix(h, p.seed), static_cast<uint64_t>(p.kind)), static_cast<uint64_t>(land.ground->tiles) << 8 | land.layers.size());
    h = mix(h, std::hash<std::string>{}(p.layer));
    for (const TerrainLayer& l : land.layers) h = mix(h, std::hash<std::string>{}(l.name));
    return h;
}

uint32_t byte(float v) { return static_cast<uint32_t>(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f); }

}  // namespace

GpuPlants::~GpuPlants() { ctx_.destroy(buffer_); }

void GpuPlants::clear(Kind& k) {
    for (auto& [at, c] : k.cells) if (c.ready && c.tufts) free_.push_back(c.slot);
    k.cells.clear();
}

void GpuPlants::update(VkCommandBuffer cmd, GpuGarbage& garbage, const Scene& scene, const WorldTransforms& world, const glm::vec3& eye, float reach, bool everything) {
    groups_.clear();
    for (auto& [key, k] : kinds_) {
        ++k.unused;
        for (auto& [at, c] : k.cells) ++c.unused;
    }
    struct Job {
        Cell*               cell;
        const Terrain*      land;
        const TerrainPlant* plant;
        const WorldTransform* at;
        glm::vec2           from, to;
        float               distance;
        std::vector<plants::Place> places;
    };
    std::vector<Job> jobs;
    struct Shown {
        size_t group;
        Cell*  cell;
    };
    std::vector<Shown> shown;
    std::vector<const void*> beneath;
    for (const auto [e, land] : scene.registry().view<const Terrain>().each()) {
        const TerrainData&    g  = *land.ground;
        const WorldTransform& at = world[e];
        const float           wide = std::max(std::max(std::abs(at.scale.x), std::abs(at.scale.z)), 1e-3f);
        const glm::vec3       local = glm::conjugate(at.rotation) * (eye - at.position) / at.scale;
        for (size_t n = 0; n < land.plants.size(); ++n) {
            const TerrainPlant& p = land.plants[n];
            if (p.amount <= 0.0f || (p.kind == TerrainPlant::Kind::Model && p.modelId < 0)) continue;
            Kind& k  = kinds_[{&scene, e, n}];
            k.unused = 0;
            if (const uint64_t form = formOf(land, p, at); k.form != form) clear(k), k.form = form, ++changes_;
            const bool  grass = p.kind == TerrainPlant::Kind::Grass;
            const float density = p.amount * 0.01f, size = grass ? std::clamp(std::sqrt(static_cast<float>(kTufts) * 0.9f / density), 1.0f, 16.0f) : std::clamp(std::sqrt(256.0f / density), 16.0f, 128.0f);
            const float distance = p.distance * reach, half = g.size() * 0.5f;
            const glm::vec2  low = glm::max(glm::vec2(local.x, local.z) - distance / wide, glm::vec2(-half)), high = glm::min(glm::vec2(local.x, local.z) + distance / wide, glm::vec2(half));
            const glm::ivec2 a(glm::floor(low / size)), b(glm::floor(high / size));
            groups_.push_back({e, &p, &land, &at, distance, {}});
            if (low.x > high.x || low.y > high.y) continue;
            for (int z = a.y; z <= b.y; ++z) for (int x = a.x; x <= b.x; ++x) {
                const glm::vec2 from = glm::vec2(x, z) * size, to = from + size;
                const glm::vec2 near2 = glm::clamp(glm::vec2(local.x, local.z), from, to);
                const float     away  = glm::distance(near2, glm::vec2(local.x, local.z)) * wide;
                if (away > distance) continue;
                Cell& c  = k.cells[{x, z}];
                c.unused = 0;
                // Which parts of the ground are beneath it.
                const glm::ivec2 s0 = glm::clamp(glm::ivec2(glm::floor(g.toSamples(from))) - 1, 0, g.side() - 1) / TerrainData::kTile, s1 = glm::clamp(glm::ivec2(glm::ceil(g.toSamples(to))) + 1, 0, g.side() - 1) / TerrainData::kTile;
                beneath.clear();
                float bottom = 1e30f, top = -1e30f;
                for (int tz = s0.y; tz <= s1.y; ++tz) for (int tx = s0.x; tx <= s1.x; ++tx) {
                    const auto t = static_cast<size_t>(tz * g.tiles + tx);
                    beneath.push_back(g.heights[t].get()), beneath.push_back(g.paint[t].get());
                    bottom = std::min(bottom, g.heights[t]->low), top = std::max(top, g.heights[t]->high);
                }
                if (!c.ready || !std::equal(c.from.begin(), c.from.end(), beneath.begin(), beneath.end(), [](const auto& was, const void* now) { return was.get() == now; })) {
                    // What was there is shown until there is something new.
                    const glm::vec3 middle((from.x + to.x) * 0.5f, (bottom + top) * 0.5f, (from.y + to.y) * 0.5f);
                    c.sphere = glm::vec4(at.position + at.rotation * (at.scale * middle), glm::length(glm::vec3(size, top - bottom, size) * 0.5f * at.scale) + plants::metresHigh(p) * 2.0f * std::abs(at.scale.y));
                    c.from.clear();
                    for (int tz = s0.y; tz <= s1.y; ++tz) for (int tx = s0.x; tx <= s1.x; ++tx) {
                        const auto t = static_cast<size_t>(tz * g.tiles + tx);
                        c.from.push_back(g.heights[t]), c.from.push_back(g.paint[t]);
                    }
                    jobs.push_back({&c, &land, &p, &at, from, to, away, {}});
                }
                shown.push_back({groups_.size() - 1, &c});
            }
        }
    }

    // Too many at once would take too long: the farther ones come with the next frames.
    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.distance < b.distance; });
    if (!everything) while (jobs.size() > kNewCells) jobs.back().cell->from.clear(), jobs.back().cell->from.push_back(nullptr), jobs.pop_back();
    jobs::parallelFor(jobs.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) jobs[i].places = plants::within(*jobs[i].land, *jobs[i].plant, jobs[i].from, jobs[i].to);
    });

    // Those that nobody has needed for a while.
    for (auto it = kinds_.begin(); it != kinds_.end();) {
        for (auto c = it->second.cells.begin(); c != it->second.cells.end();) {
            if (c->second.unused <= kPatience) {
                ++c;
                continue;
            }
            if (c->second.ready && c->second.tufts) free_.push_back(c->second.slot);
            c = it->second.cells.erase(c);
        }
        if (it->second.unused == 1) ++changes_;
        if (it->second.unused > kPatience) clear(it->second), it = kinds_.erase(it);
        else ++it;
    }

    // Grass goes to the GPU.
    uint32_t wanted = 0;
    for (Job& j : jobs) {
        const bool     grass = j.plant->kind == TerrainPlant::Kind::Grass;
        const uint32_t n     = grass ? static_cast<uint32_t>(std::min<size_t>(j.places.size(), kTufts)) : 0;
        if (j.cell->tufts && !n) free_.push_back(j.cell->slot);
        if (!j.cell->tufts && n) ++wanted;
    }
    if (wanted > free_.size()) {
        const uint32_t  slots = std::max(slots_ * 2, std::max(64u, std::bit_ceil(slots_ + wanted)));
        const GpuBuffer larger = ctx_.createBuffer(VkDeviceSize(slots) * kTufts * sizeof(GrassTuft), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Memory::Gpu);
        if (buffer_.buffer) {
            const VkBufferCopy all{0, 0, VkDeviceSize(slots_) * kTufts * sizeof(GrassTuft)};
            vkCmdCopyBuffer(cmd, buffer_.buffer, larger.buffer, 1, &all);
            garbage.buffers.push_back(buffer_);
        }
        for (uint32_t s = slots; s > slots_; --s) free_.push_back(s - 1);
        buffer_ = larger;
        slots_  = slots;
    }
    std::vector<VkBufferCopy> copies;
    std::vector<const Job*>   sources;
    VkDeviceSize              bytes = 0;
    for (Job& j : jobs) {
        Cell& c = *j.cell;
        if (j.plant->kind == TerrainPlant::Kind::Grass) {
            const auto n = static_cast<uint32_t>(std::min<size_t>(j.places.size(), kTufts));
            if (n && !c.tufts) c.slot = free_.back(), free_.pop_back();
            c.tufts = n;
            if (n) {
                copies.push_back({bytes, VkDeviceSize(c.slot) * kTufts * sizeof(GrassTuft), n * sizeof(GrassTuft)});
                sources.push_back(&j);
                bytes += n * sizeof(GrassTuft);
            }
        } else {
            c.places = std::move(j.places);
            if (c.ready || j.distance < 0.6f * j.plant->distance * reach) ++changes_;  // near, and new: the camera did not come here step by step
        }
        c.ready = true;
    }
    if (bytes) {
        const GpuBuffer staging = ctx_.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Memory::Staging);
        garbage.buffers.push_back(staging);
        jobs::parallelFor(copies.size(), 1, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                const Job&            j   = *sources[i];
                const WorldTransform& at  = *j.at;
                auto*                 out = reinterpret_cast<GrassTuft*>(staging.mapped + copies[i].srcOffset);
                for (size_t k = 0; k < copies[i].size / sizeof(GrassTuft); ++k) {
                    const plants::Place& p = j.places[k];
                    const glm::vec3      n = glm::normalize(at.rotation * (p.normal / at.scale));
                    const uint32_t       look = static_cast<uint32_t>(std::clamp(p.size * 0.5f, 0.0f, 1.0f) * 15.0f + 0.5f) | static_cast<uint32_t>(p.tint * 15.99f) << 4;
                    out[k] = {at.position + at.rotation * (at.scale * p.at), byte(n.x * 0.5f + 0.5f) | byte(n.z * 0.5f + 0.5f) << 8 | byte(p.yaw / 6.2831853f) << 16 | look << 24};
                }
            }
        });
        const auto wait = [&](VkPipelineStageFlags2 from, VkAccessFlags2 fromAccess, VkPipelineStageFlags2 to, VkAccessFlags2 toAccess) {
            VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
            b.srcStageMask = from, b.srcAccessMask = fromAccess, b.dstStageMask = to, b.dstAccessMask = toAccess;
            VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
            d.memoryBarrierCount = 1;
            d.pMemoryBarriers    = &b;
            vkCmdPipelineBarrier2(cmd, &d);
        };
        wait(VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT);
        vkCmdCopyBuffer(cmd, staging.buffer, buffer_.buffer, static_cast<uint32_t>(copies.size()), copies.data());
        wait(VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT, VK_ACCESS_2_SHADER_STORAGE_READ_BIT);
    }
    for (const Shown& s : shown) if (s.cell->ready && (s.cell->tufts || !s.cell->places.empty())) groups_[s.group].cells.push_back(s.cell);
}
