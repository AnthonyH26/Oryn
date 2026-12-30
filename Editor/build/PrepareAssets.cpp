#include "build/PrepareAssets.h"

#include "assets/Lods.h"
#include "assets/ModelImporter.h"
#include "assets/Prepared.h"
#include "assets/TextureCache.h"
#include "core/Jobs.h"

#include <bc7e_ispc.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <stdexcept>

namespace prepare {
namespace {

// Colours are averaged as light, like the GPU does it when it makes the smaller sizes of a texture itself.
const std::array<float, 256>& toLinear() {
    static const std::array<float, 256> table = [] {
        std::array<float, 256> t{};
        for (size_t i = 0; i < t.size(); ++i) {
            const float c = static_cast<float>(i) / 255.0f;
            t[i]          = c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
        }
        return t;
    }();
    return table;
}

uint8_t fromLinear(float l) {
    static const std::array<uint8_t, 4096> table = [] {
        std::array<uint8_t, 4096> t{};
        for (size_t i = 0; i < t.size(); ++i) {
            const float v = static_cast<float>(i) / 4095.0f;
            t[i]          = static_cast<uint8_t>(std::lround((v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1.0f / 2.4f) - 0.055f) * 255.0f));
        }
        return t;
    }();
    // The table is too coarse for the darkest ones.
    if (l < 0.02f) return static_cast<uint8_t>(std::lround((l <= 0.0031308f ? l * 12.92f : 1.055f * std::pow(l, 1.0f / 2.4f) - 0.055f) * 255.0f));
    return table[static_cast<size_t>(std::clamp(l, 0.0f, 1.0f) * 4095.0f + 0.5f)];
}

void rows(size_t count, size_t grain, const std::atomic<bool>* cancelled, const std::function<void(size_t, size_t)>& body) {
    if (!cancelled) return jobs::parallelFor(count, grain, body);
    for (size_t at = 0; at < count; at += grain) {
        if (*cancelled) throw std::runtime_error("cancelled");
        body(at, std::min(at + grain, count));
    }
}

Image half(const Image& in, bool srgb, const std::atomic<bool>* cancelled) {
    const auto& linear = toLinear();
    Image       out{std::max(in.width / 2, 1), std::max(in.height / 2, 1), {}, {}};
    out.rgba.resize(size_t(out.width) * size_t(out.height) * 4);
    rows(static_cast<size_t>(out.height), 32, cancelled, [&](size_t begin, size_t end) {
        for (size_t row = begin; row < end; ++row) {
            const int y  = static_cast<int>(row);
            const int y0 = static_cast<int>(int64_t(y) * in.height / out.height), y1 = std::max(y0 + 1, static_cast<int>(int64_t(y + 1) * in.height / out.height));
            for (int x = 0; x < out.width; ++x) {
                const int x0 = static_cast<int>(int64_t(x) * in.width / out.width), x1 = std::max(x0 + 1, static_cast<int>(int64_t(x + 1) * in.width / out.width));
                float     sum[4] = {};
                for (int sy = y0; sy < y1; ++sy) for (int sx = x0; sx < x1; ++sx) {
                    const uint8_t* p = &in.rgba[(size_t(sy) * size_t(in.width) + size_t(sx)) * 4];
                    for (int c = 0; c < 4; ++c) sum[c] += srgb && c < 3 ? linear[p[c]] : static_cast<float>(p[c]);
                }
                const float n = static_cast<float>((y1 - y0) * (x1 - x0));
                uint8_t*    q = &out.rgba[(size_t(y) * size_t(out.width) + size_t(x)) * 4];
                for (int c = 0; c < 4; ++c) q[c] = srgb && c < 3 ? fromLinear(sum[c] / n) : static_cast<uint8_t>(sum[c] / n + 0.5f);
            }
        }
    });
    return out;
}

void encode(const Image& image, const std::atomic<bool>* cancelled, uint8_t* out) {
    static std::once_flag once;
    std::call_once(once, ispc::bc7e_compress_block_init);
    ispc::bc7e_compress_block_params params;
    ispc::bc7e_compress_block_params_init_veryfast(&params, false);
    const int columns = (image.width + 3) / 4, lines = (image.height + 3) / 4;
    rows(static_cast<size_t>(lines), 4, cancelled, [&](size_t begin, size_t end) {
        constexpr int                 kTogether = 64;  // as its author recommends
        std::array<uint8_t, kTogether * 64>  pixels;
        std::array<uint64_t, kTogether * 2> done;
        for (size_t row = begin; row < end; ++row) for (int first = 0; first < columns; first += kTogether) {
            const int many = std::min(kTogether, columns - first);
            for (int b = 0; b < many; ++b) for (int y = 0; y < 4; ++y) for (int x = 0; x < 4; ++x) {  // the edge continues beyond the picture
                const int      sx = std::min((first + b) * 4 + x, image.width - 1), sy = std::min(static_cast<int>(row) * 4 + y, image.height - 1);
                const uint8_t* p  = &image.rgba[(size_t(sy) * size_t(image.width) + size_t(sx)) * 4];
                std::copy(p, p + 4, pixels.data() + (b * 16 + y * 4 + x) * 4);
            }
            ispc::bc7e_compress_blocks(static_cast<uint32_t>(many), done.data(), reinterpret_cast<const uint32_t*>(pixels.data()), &params);
            std::memcpy(out + (row * size_t(columns) + size_t(first)) * 16, done.data(), size_t(many) * 16);
        }
    });
}

}  // namespace

void compress(Image& image, bool srgb, const std::atomic<bool>* cancelled) {
    if (image.rgba.size() != size_t(image.width) * size_t(image.height) * 4 || image.rgba.empty()) throw std::runtime_error("the image is empty");
    std::vector<uint8_t> blocks(Image::blockBytes(image.width, image.height));
    size_t               at = 0;
    Image                level;
    for (const Image* now = &image;;) {
        encode(*now, cancelled, blocks.data() + at);
        at += size_t((now->width + 3) / 4) * size_t((now->height + 3) / 4) * 16;
        if (now->width == 1 && now->height == 1) break;
        level = half(*now, srgb, cancelled);
        now   = &level;
    }
    image.blocks = std::move(blocks);
    image.rgba   = {};
}

std::vector<uint8_t> texture(const std::string& path, bool srgb) {
    Image image = texturecache::load(path, srgb);
    if (image.blocks.empty()) compress(image, srgb);
    return prepared::write(image);
}

Model model(const std::string& path, bool mesh, bool clips, const std::set<std::string>& parts) {
    std::optional<ImportedModel> m, c;
    std::optional<ImportedParts> p;
    std::string                  error;
    if (mesh) {
        try {
            m = importModel(path);
            if (!m->prepared) buildLods(m->data);
            for (ImportedTexture& t : m->textures) if (t.image.blocks.empty()) compress(t.image, t.srgb);
        } catch (const std::exception& e) {
            error = e.what();
        }
    }
    if (clips) {
        try {
            c = importClips(path);
        } catch (const std::exception& e) {
            if (error.empty()) error = e.what();
        }
    }
    if (!parts.empty()) {
        try {
            p = importParts(path);
            std::erase_if(p->meshes, [&](const ImportedParts::Mesh& x) { return !parts.contains(x.name) || x.model.data.indices.empty(); });
            if (p->meshes.size() < parts.size()) p->notes.push_back("some of the parts that scenes use are no longer in the file");
            std::vector<char> used(p->textures.size(), 0);
            for (ImportedParts::Mesh& x : p->meshes) {
                if (!p->prepared) buildLods(x.model.data);
                for (const Material& k : x.model.materials) for (const int map : {k.baseColorMap, k.metallicRoughnessMap, k.normalMap, k.occlusionMap, k.emissiveMap}) if (map >= 0) used[static_cast<size_t>(map)] = 1;
            }
            for (size_t i = 0; i < p->textures.size(); ++i) {
                ImportedTexture& t = p->textures[i];
                if (!used[i]) t.image = {1, 1, {255, 255, 255, 255}};
                if (t.image.blocks.empty()) compress(t.image, t.srgb);
            }
        } catch (const std::exception& e) {
            if (error.empty()) error = e.what();
        }
    }
    if (!m && !c && !p) throw std::runtime_error(error);
    Model result;
    result.data = prepared::write(m ? &*m : nullptr, c ? &*c : nullptr, p ? &*p : nullptr);
    for (const files::Stamp& s : m ? m->sources : c ? c->sources : p->sources) result.sources.push_back(s.path);
    return result;
}

}  // namespace prepare
