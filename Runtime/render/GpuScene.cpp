#include "render/GpuScene.h"

#include "assets/Lods.h"
#include "render/GpuTerrains.h"
#include "render/MeshLibrary.h"
#include "render/TextureLibrary.h"

#include <algorithm>
#include <cstring>
#include <iostream>
#include <stdexcept>

namespace {

constexpr VkDeviceSize kTextureBudget = 64u << 20;  // per frame

template <typename F>
void withStaging(VulkanContext& ctx, GpuGarbage& garbage, VkDeviceSize size, F&& fill) {
    const GpuBuffer staging = ctx.createBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, Memory::Staging);
    garbage.buffers.push_back(staging);
    fill(staging);
}

}  // namespace

GpuScene::GpuScene(VulkanContext& ctx) : ctx_(ctx), uploader_(ctx) {
    // Built-in meshes.
    for (int i = 0; i < kPrimitiveCount; ++i) {
        builtIn_.push_back(primitiveMesh(static_cast<PrimitiveType>(i)));
        buildLods(builtIn_.back());
    }
    GridMesh grid = generateGrid(20, 1.0f);
    gridLines_    = grid.gridIndexCount;
    builtIn_.push_back(std::move(grid.mesh));
    MeshData      patch;
    constexpr int kSide = GpuTerrains::kPatch;
    for (int z = 0; z <= kSide; ++z) for (int x = 0; x <= kSide; ++x) patch.vertices.push_back({.position = {static_cast<float>(x), 0.0f, static_cast<float>(z)}});
    for (int z = 0; z < kSide; ++z) for (int x = 0; x < kSide; ++x) {
        const auto a = static_cast<uint32_t>(z * (kSide + 1) + x), b = a + kSide + 1;
        for (const uint32_t i : {a, b, b + 1, a, b + 1, a + 1}) patch.indices.push_back(i);  // the same triangles as in TerrainData
    }
    builtIn_.push_back(std::move(patch));
    for (int i = 0; i < plants::kMeshes; ++i) {
        builtIn_.push_back(plants::mesh(static_cast<plants::Part>(i)));
        buildLods(builtIn_.back());
    }
    for (const MeshData& m : builtIn_) meshes_.push_back({&m, 0, {}, {}});

    // One array with all textures. It can change while a frame that doesn't use the changed ones is being drawn.
    VkPhysicalDeviceVulkan12Properties p12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES};
    VkPhysicalDeviceProperties2        p2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2};
    p2.pNext = &p12;
    vkGetPhysicalDeviceProperties2(ctx_.physicalDevice, &p2);
    maxSlots_ = std::min({16384u, p12.maxPerStageDescriptorUpdateAfterBindSampledImages, p12.maxPerStageDescriptorUpdateAfterBindSamplers,
                          p12.maxDescriptorSetUpdateAfterBindSampledImages, p12.maxDescriptorSetUpdateAfterBindSamplers});
    // Leaves room for the shadow maps and buffers, which count towards the same limit.
    maxSlots_ = std::min(maxSlots_, p12.maxPerStageUpdateAfterBindResources - 64);

    const VkDescriptorSetLayoutBinding binding{0, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, maxSlots_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    const VkDescriptorBindingFlags     flags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
                                           VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo fi{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO};
    fi.bindingCount  = 1;
    fi.pBindingFlags = &flags;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.pNext        = &fi;
    li.flags        = VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT;
    li.bindingCount = 1;
    li.pBindings    = &binding;
    VK_CHECK(vkCreateDescriptorSetLayout(ctx_.device, &li, nullptr, &layout_));
    const VkDescriptorPoolSize size{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, maxSlots_};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.flags         = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    pi.maxSets       = 1;
    pi.poolSizeCount = 1;
    pi.pPoolSizes    = &size;
    VK_CHECK(vkCreateDescriptorPool(ctx_.device, &pi, nullptr, &pool_));
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool     = pool_;
    ai.descriptorSetCount = 1;
    ai.pSetLayouts        = &layout_;
    VK_CHECK(vkAllocateDescriptorSets(ctx_.device, &ai, &set_));

    white_      = uploader_.create({1, 1, {255, 255, 255, 255}}, false);
    flatNormal_ = uploader_.create({1, 1, {128, 128, 255, 255}}, false);
    addTexture(white_, {});       // kWhite
    addTexture(flatNormal_, {});  // kFlatNormal
}

GpuScene::~GpuScene() {
    for (VmaVirtualBlock b : {vertexSpace_, indexSpace_}) {
        if (!b) continue;
        vmaClearVirtualBlock(b);
        vmaDestroyVirtualBlock(b);
    }
    ctx_.destroy(vertices_);
    ctx_.destroy(indices_);
    ctx_.destroy(skins_);
    ctx_.destroy(morphs_);
    for (Texture& t : textures_) ctx_.destroy(t.image);
    ctx_.destroy(white_);
    ctx_.destroy(flatNormal_);
    for (const auto& [key, s] : samplers_) vkDestroySampler(ctx_.device, s, nullptr);
    vkDestroyDescriptorPool(ctx_.device, pool_, nullptr);
    vkDestroyDescriptorSetLayout(ctx_.device, layout_, nullptr);
}

void GpuScene::update(VkCommandBuffer cmd, GpuGarbage& garbage, bool everything) {
    updateMeshes(cmd, garbage);
    updateTextures(cmd, garbage, everything);
}

void GpuScene::free(GpuGarbage& g) {
    for (GpuBuffer& b : g.buffers) ctx_.destroy(b);
    for (VkImageView v : g.views) vkDestroyImageView(ctx_.device, v, nullptr);
    for (GpuImage& i : g.images) ctx_.destroy(i);
    freeSlots_.insert(freeSlots_.end(), g.textureSlots.begin(), g.textureSlots.end());
    for (const auto& r : g.ranges) if (r.generation == generation_) vmaVirtualFree(r.vertices ? vertexSpace_ : indexSpace_, r.allocation);
    g = {};
}

// ---------------------------------------------------------------------------
// Meshes
// ---------------------------------------------------------------------------

bool GpuScene::place(Mesh& mesh) {
    auto reserve = [](VmaVirtualBlock space, size_t size, Range& range) {
        VmaVirtualAllocationCreateInfo info{};
        info.size = std::max<size_t>(size, 1);
        return space && vmaVirtualAllocate(space, &info, &range.allocation, &range.offset) == VK_SUCCESS;
    };
    if (!reserve(vertexSpace_, mesh.data->vertices.size(), mesh.vertices)) return false;
    if (reserve(indexSpace_, mesh.data->indices.size() + mesh.data->lodIndices.size(), mesh.indices)) return true;
    vmaVirtualFree(vertexSpace_, mesh.vertices.allocation);
    mesh.vertices = {};
    return false;
}

void GpuScene::retire(Mesh& mesh, GpuGarbage& garbage) {
    if (mesh.vertices.allocation) garbage.ranges.push_back({true, mesh.vertices.allocation, generation_});
    if (mesh.indices.allocation) garbage.ranges.push_back({false, mesh.indices.allocation, generation_});
    mesh.vertices = mesh.indices = {};
}

// New buffers with room for this much. All meshes have to be copied again.
void GpuScene::grow(GpuGarbage& garbage, size_t vertices, size_t indices) {
    garbage.buffers.push_back(vertices_);
    garbage.buffers.push_back(indices_);
    for (VmaVirtualBlock* space : {&vertexSpace_, &indexSpace_}) {
        if (*space) {
            vmaClearVirtualBlock(*space);
            vmaDestroyVirtualBlock(*space);
        }
        VmaVirtualBlockCreateInfo info{};
        info.size = space == &vertexSpace_ ? vertices : indices;
        VK_CHECK(vmaCreateVirtualBlock(&info, space));
    }
    ++generation_;
    vertices_ = ctx_.createBuffer(vertices * sizeof(Vertex), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Memory::Gpu);
    indices_  = ctx_.createBuffer(indices * sizeof(uint32_t), VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, Memory::Gpu);
    for (Mesh& m : meshes_) m.vertices = m.indices = {};
}

void GpuScene::updateMeshes(VkCommandBuffer cmd, GpuGarbage& garbage) {
    std::vector<Mesh*> fresh;
    bool               changed = false;
    if (!vertices_.buffer) for (Mesh& m : meshes_) fresh.push_back(&m);
    const size_t first = builtIn_.size();
    if (meshes_.size() < first + static_cast<size_t>(MeshLibrary::count())) {
        meshes_.resize(first + static_cast<size_t>(MeshLibrary::count()));
        fresh.clear();
        if (!vertices_.buffer) for (size_t i = 0; i < first; ++i) fresh.push_back(&meshes_[i]);
    }
    for (int id = 0; id < MeshLibrary::count(); ++id) {
        const MeshLibrary::Asset& asset = MeshLibrary::get(id);
        Mesh&                     mesh  = meshes_[first + static_cast<size_t>(id)];
        if (mesh.version == asset.version) continue;
        retire(mesh, garbage);
        mesh.version = asset.version;
        mesh.data    = asset.loaded ? &asset.data : nullptr;
        changed      = true;
        if (mesh.data) fresh.push_back(&mesh);
    }
    if (fresh.empty() && !changed) return;

    if (!std::all_of(fresh.begin(), fresh.end(), [&](Mesh* m) { return place(*m); })) {
        size_t vertices = 0, indices = 0;
        fresh.clear();
        for (Mesh& m : meshes_) {
            if (!m.data) continue;
            vertices += m.data->vertices.size();
            indices += m.data->indices.size() + m.data->lodIndices.size();
            fresh.push_back(&m);
        }
        grow(garbage, std::max<size_t>(vertices * 2, 1u << 17), std::max<size_t>(indices * 2, 1u << 19));
        for (Mesh* m : fresh) if (!place(*m)) throw std::runtime_error("the models do not fit into GPU memory");
    }

    VkDeviceSize size = 0;
    for (const Mesh* m : fresh) size += m->data->vertices.size() * sizeof(Vertex) + (m->data->indices.size() + m->data->lodIndices.size()) * sizeof(uint32_t);
    if (size) {
        withStaging(ctx_, garbage, size, [&](const GpuBuffer& staging) {
            VkDeviceSize              at = 0;
            std::vector<VkBufferCopy> toVertices, toIndices;
            auto add = [&](std::vector<VkBufferCopy>& copies, const void* data, VkDeviceSize bytes, VkDeviceSize target) {
                if (!bytes) return;
                std::memcpy(staging.mapped + at, data, static_cast<size_t>(bytes));
                copies.push_back({at, target, bytes});
                at += bytes;
            };
            for (const Mesh* m : fresh) {
                const MeshData& d = *m->data;
                add(toVertices, d.vertices.data(), d.vertices.size() * sizeof(Vertex), m->vertices.offset * sizeof(Vertex));
                add(toIndices, d.indices.data(), d.indices.size() * sizeof(uint32_t), m->indices.offset * sizeof(uint32_t));
                add(toIndices, d.lodIndices.data(), d.lodIndices.size() * sizeof(uint32_t), (m->indices.offset + d.indices.size()) * sizeof(uint32_t));
            }
            if (!toVertices.empty()) vkCmdCopyBuffer(cmd, staging.buffer, vertices_.buffer, static_cast<uint32_t>(toVertices.size()), toVertices.data());
            if (!toIndices.empty()) vkCmdCopyBuffer(cmd, staging.buffer, indices_.buffer, static_cast<uint32_t>(toIndices.size()), toIndices.data());
        });
        VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
        b.srcStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
        b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
        b.dstStageMask  = VK_PIPELINE_STAGE_2_VERTEX_INPUT_BIT;
        b.dstAccessMask = VK_ACCESS_2_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_2_INDEX_READ_BIT;
        VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
        d.memoryBarrierCount = 1;
        d.pMemoryBarriers    = &b;
        vkCmdPipelineBarrier2(cmd, &d);
    }
    listDrawables();
    updateSkins(cmd, garbage);
    ++version_;
}

// These are few and rarely change, so they are simply copied again together when one is added.
void GpuScene::updateSkins(VkCommandBuffer cmd, GpuGarbage& garbage) {
    std::vector<std::pair<int, int>> wanted;
    size_t                           vertices = 0, deltas = 0;
    for (int id = 0; id < MeshLibrary::count(); ++id) {
        const MeshLibrary::Asset& a = MeshLibrary::get(id);
        if (a.data.skin.empty()) continue;
        wanted.emplace_back(id, a.version);
        vertices += a.data.skin.size();
        deltas += a.data.morphs.size();
    }
    // Where each one starts, relative to its vertices, which may have moved.
    skinOffset_.assign(static_cast<size_t>(MeshLibrary::count()), 0);
    uint32_t at = 0;
    for (const auto& [id, version] : wanted) {
        skinOffset_[static_cast<size_t>(id)] = at - static_cast<uint32_t>(meshes_[builtIn_.size() + static_cast<size_t>(id)].vertices.offset);
        at += static_cast<uint32_t>(MeshLibrary::get(id).data.skin.size());
    }
    if (skins_.buffer && wanted == skinned_) return;
    skinned_ = wanted;
    if (skins_.buffer) garbage.buffers.push_back(skins_);
    if (morphs_.buffer) garbage.buffers.push_back(morphs_);
    const VkDeviceSize skinBytes = vertices * sizeof(SkinVertex), morphBytes = deltas * sizeof(MorphDelta);
    constexpr auto     kUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    skins_  = ctx_.createBuffer(std::max<VkDeviceSize>(skinBytes, sizeof(SkinVertex)), kUsage, Memory::Gpu);
    morphs_ = ctx_.createBuffer(std::max<VkDeviceSize>(morphBytes, sizeof(MorphDelta)), kUsage, Memory::Gpu);
    if (!skinBytes) return;
    withStaging(ctx_, garbage, skinBytes + morphBytes, [&](const GpuBuffer& staging) {
        VkDeviceSize skinAt = 0, morphAt = skinBytes;
        uint32_t     firstMorph = 0;
        for (const auto& [id, version] : wanted) {
            const MeshData& d   = MeshLibrary::get(id).data;
            auto*           out = reinterpret_cast<SkinVertex*>(staging.mapped + skinAt);
            std::memcpy(out, d.skin.data(), d.skin.size() * sizeof(SkinVertex));
            if (firstMorph) for (size_t i = 0; i < d.skin.size(); ++i) out[i].firstMorph = d.skin[i].firstMorph + firstMorph;
            if (!d.morphs.empty()) std::memcpy(staging.mapped + morphAt, d.morphs.data(), d.morphs.size() * sizeof(MorphDelta));
            skinAt += d.skin.size() * sizeof(SkinVertex);
            morphAt += d.morphs.size() * sizeof(MorphDelta);
            firstMorph += static_cast<uint32_t>(d.morphs.size());
        }
        const VkBufferCopy skin{0, 0, skinBytes}, morph{skinBytes, 0, morphBytes};
        vkCmdCopyBuffer(cmd, staging.buffer, skins_.buffer, 1, &skin);
        if (morphBytes) vkCmdCopyBuffer(cmd, staging.buffer, morphs_.buffer, 1, &morph);
    });
    VkMemoryBarrier2 b{VK_STRUCTURE_TYPE_MEMORY_BARRIER_2};
    b.srcStageMask  = VK_PIPELINE_STAGE_2_COPY_BIT;
    b.srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT;
    b.dstStageMask  = VK_PIPELINE_STAGE_2_VERTEX_SHADER_BIT;
    b.dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT;
    VkDependencyInfo d{VK_STRUCTURE_TYPE_DEPENDENCY_INFO};
    d.memoryBarrierCount = 1;
    d.pMemoryBarriers    = &b;
    vkCmdPipelineBarrier2(cmd, &d);
}

void GpuScene::listDrawables() {
    drawables_.clear();
    firstDrawable_.assign(static_cast<size_t>(MeshLibrary::count()), 0);
    for (size_t i = 0; i < meshes_.size(); ++i) {
        const Mesh& m = meshes_[i];
        if (i >= builtIn_.size()) firstDrawable_[i - builtIn_.size()] = static_cast<uint32_t>(drawables_.size());
        if (!m.data) {
            drawables_.emplace_back();  // unloaded: draws nothing
            continue;
        }
        const auto base = static_cast<uint32_t>(m.indices.offset), lodBase = base + static_cast<uint32_t>(m.data->indices.size());
        Drawable   d;
        d.vertexOffset = static_cast<int32_t>(m.vertices.offset);
        if (i == kPrimitiveCount) {  // the grid
            for (const auto& [from, count] : {std::pair{0u, gridLines_}, {gridLines_, 2u}, {gridLines_ + 2, 2u}}) {
                d.levels[0] = {base + from, count, 0.0f};
                drawables_.push_back(d);
            }
            continue;
        }
        d.levels[0] = {base, static_cast<uint32_t>(m.data->indices.size()), 0.0f};
        d.lods      = 1 + static_cast<uint32_t>(m.data->lods.size());
        for (size_t l = 0; l < m.data->lods.size(); ++l) {
            const MeshLod& lod = m.data->lods[l];
            d.levels[l + 1]    = {lodBase + lod.firstIndex, lod.indexCount, *std::max_element(lod.errors.begin(), lod.errors.end())};
        }
        drawables_.push_back(d);
        if (i < builtIn_.size()) continue;
        const auto& materials = MeshLibrary::get(static_cast<int>(i - builtIn_.size())).materials;
        for (size_t p = 0; p < m.data->parts.size(); ++p) {
            const MeshPart& part = m.data->parts[p];
            d.levels[0]          = {base + part.firstIndex, part.indexCount, 0.0f};
            for (size_t l = 0; l < m.data->lods.size(); ++l) {
                const MeshLod& lod = m.data->lods[l];
                d.levels[l + 1]    = {lodBase + lod.parts[p].firstIndex, lod.parts[p].indexCount, lod.errors[p]};
            }
            d.alphaMode = materials.empty() ? AlphaMode::Opaque : materials[static_cast<size_t>(part.material)].alphaMode;
            drawables_.push_back(d);
        }
    }
}

// ---------------------------------------------------------------------------
// Textures
// ---------------------------------------------------------------------------

void GpuScene::updateTextures(VkCommandBuffer cmd, GpuGarbage& garbage, bool everything) {
    textures_.resize(static_cast<size_t>(TextureLibrary::count()));
    std::vector<int> fresh;
    VkDeviceSize     size    = 0;
    auto             aligned = [](size_t bytes) { return (static_cast<VkDeviceSize>(bytes) + 15) & ~VkDeviceSize(15); };
    for (int id = 0; id < TextureLibrary::count(); ++id) {
        const TextureLibrary::Texture& source  = TextureLibrary::get(id);
        Texture&                       texture = textures_[static_cast<size_t>(id)];
        if (texture.version == source.version) continue;
        if (source.loaded) {
            const VkDeviceSize bytes = aligned(source.image.bytes().size());
            if (!everything && size && size + bytes > kTextureBudget) continue;  // next frame
            size += bytes;
            fresh.push_back(id);
        }
        if (texture.image.image) garbage.images.push_back(texture.image);
        if (texture.slot) garbage.textureSlots.push_back(texture.slot);
        texture         = {};
        texture.version = source.version;
    }
    if (fresh.empty()) return;
    withStaging(ctx_, garbage, size, [&](const GpuBuffer& staging) {
        VkDeviceSize at = 0;
        for (const int id : fresh) {
            const TextureLibrary::Texture& source  = TextureLibrary::get(id);
            Texture&                       texture = textures_[static_cast<size_t>(id)];
            const int longest = std::max(source.image.width, source.image.height);
            if (!source.image.blocks.empty()) {  // they have all smaller sizes already
                int skip = 0;
                while ((longest >> skip) > maxTexture) ++skip;
                const int    w = std::max(source.image.width >> skip, 1), h = std::max(source.image.height >> skip, 1);
                const size_t rest = Image::blockBytes(w, h);
                std::memcpy(staging.mapped + at, source.image.blocks.data() + (source.image.blocks.size() - rest), rest);
                texture.image = uploader_.recordBlocks(cmd, w, h, source.srgb, staging.buffer, at);
            } else {
                const bool   large = longest > maxTexture && !source.path.starts_with(TextureLibrary::kOwn);
                const Image  smaller = large ? shrinkImage(source.image, maxTexture) : Image{};
                const Image& image   = large ? smaller : source.image;
                std::memcpy(staging.mapped + at, image.rgba.data(), image.rgba.size());
                texture.image = uploader_.record(cmd, image.width, image.height, source.srgb, staging.buffer, at);
            }
            texture.slot  = addTexture(texture.image, source.sampler);
            at += aligned(source.image.bytes().size());
            TextureLibrary::releasePixels(id);
        }
    });
}

uint32_t GpuScene::addTexture(const GpuImage& image, const SamplerDesc& desc) {
    uint32_t slot = 0;
    if (!freeSlots_.empty()) {
        slot = freeSlots_.back();
        freeSlots_.pop_back();
    } else if (usedSlots_ < maxSlots_) {
        slot = usedSlots_++;
    } else {
        std::cerr << "Too many textures for this GPU; some are not shown\n";
        return kWhite;
    }
    const VkDescriptorImageInfo info{sampler(desc), image.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet        write{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
    write.dstSet          = set_;
    write.dstArrayElement = slot;
    write.descriptorCount = 1;
    write.descriptorType  = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    write.pImageInfo      = &info;
    vkUpdateDescriptorSets(ctx_.device, 1, &write, 0, nullptr);
    return slot;
}

VkSampler GpuScene::sampler(const SamplerDesc& desc) {
    VkSampler& s = samplers_[desc.wrapU | desc.wrapV << 2 | (desc.nearest ? 16 : 0)];
    if (s) return s;
    auto mode = [](SamplerDesc::Wrap w) {
        return w == SamplerDesc::Clamp ? VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE : w == SamplerDesc::Mirror ? VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT : VK_SAMPLER_ADDRESS_MODE_REPEAT;
    };
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter        = desc.nearest ? VK_FILTER_NEAREST : VK_FILTER_LINEAR;
    si.minFilter        = VK_FILTER_LINEAR;
    si.mipmapMode       = VK_SAMPLER_MIPMAP_MODE_LINEAR;
    si.addressModeU     = mode(desc.wrapU);
    si.addressModeV     = mode(desc.wrapV);
    si.addressModeW     = VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.anisotropyEnable = ctx_.maxAnisotropy > 1.0f && !desc.nearest;
    si.maxAnisotropy    = ctx_.maxAnisotropy;
    si.maxLod           = VK_LOD_CLAMP_NONE;
    VK_CHECK(vkCreateSampler(ctx_.device, &si, nullptr, &s));
    return s;
}
