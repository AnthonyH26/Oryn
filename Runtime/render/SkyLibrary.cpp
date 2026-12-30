#include "render/SkyLibrary.h"

#include "assets/Files.h"
#include "assets/Image.h"
#include "core/Jobs.h"

#include <glm/gtc/packing.hpp>
#include <stb_image.h>

#include <algorithm>
#include <cmath>
#include <deque>
#include <limits>
#include <memory>
#include <stdexcept>

namespace SkyLibrary {
namespace {

constexpr float kPi       = 3.14159265358979f;
constexpr float kMaxLight = 200.0f;  // of a pixel for lighting surfaces, like in sky.comp: the sun itself should be a light with shadows

std::deque<Sky>& skies() {
    static std::deque<Sky> s;
    return s;
}

int find(const std::string& path) {
    for (size_t i = 0; i < skies().size(); ++i) if (skies()[i].path == path) return static_cast<int>(i);
    return -1;
}

std::vector<glm::vec3> decode(const std::string& path, int& width, int& height) {
    const std::vector<uint8_t> bytes = files::read(path);
    std::vector<glm::vec3>     out;
    if (bytes.size() <= static_cast<size_t>(std::numeric_limits<int>::max()) && stbi_is_hdr_from_memory(bytes.data(), static_cast<int>(bytes.size()))) {
        int channels = 0;
        if (!stbi_info_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, &channels) || int64_t(width) * height > 16384LL * 8192LL) throw std::runtime_error("the picture is too large");
        const std::unique_ptr<float, void (*)(void*)> pixels(stbi_loadf_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, &channels, 3), stbi_image_free);
        if (!pixels) throw std::runtime_error(std::string("the picture could not be read: ") + stbi_failure_reason());
        out.resize(size_t(width) * size_t(height));
        for (size_t i = 0; i < out.size(); ++i) {
            for (int c = 0; c < 3; ++c) {
                const float v = pixels.get()[i * 3 + static_cast<size_t>(c)];
                out[i][c]     = std::isfinite(v) ? std::clamp(v, 0.0f, 60000.0f) : 0.0f;
            }
        }
        return out;
    }
    const Image image = loadImage(path);
    if (image.rgba.empty()) throw std::runtime_error("this picture is compressed for the graphics card, and cannot be a sky");
    width = image.width, height = image.height;
    std::array<float, 256> light;
    for (size_t i = 0; i < light.size(); ++i) light[i] = std::pow(static_cast<float>(i) / 255.0f, 2.2f);
    out.resize(size_t(width) * size_t(height));
    for (size_t i = 0; i < out.size(); ++i) out[i] = {light[image.rgba[i * 4]], light[image.rgba[i * 4 + 1]], light[image.rgba[i * 4 + 2]]};
    return out;
}

Sky make(const std::string& path) {
    Sky                    sky;
    int                    w = 0, h = 0;
    std::vector<glm::vec3> pixels = decode(path, w, h);
    if (w < 4 || h < 2 || std::abs(w - 2 * h) > h / 16 + 1) {
        throw std::runtime_error("a sky needs a picture of all directions, twice as wide as high; this one is " + std::to_string(w) + " x " + std::to_string(h));
    }
    for (; w > kMaxWidth; w /= 2, h /= 2) {
        std::vector<glm::vec3> half(size_t(w / 2) * size_t(h / 2));
        jobs::parallelFor(static_cast<size_t>(h / 2), 16, [&](size_t begin, size_t end) {
            for (size_t y = begin; y < end; ++y) for (size_t x = 0; x < size_t(w / 2); ++x) {
                const glm::vec3* p = &pixels[y * 2 * size_t(w) + x * 2];
                half[y * size_t(w / 2) + x] = (p[0] + p[1] + p[w] + p[w + 1]) * 0.25f;
            }
        });
        pixels = std::move(half);
    }
    sky.path = path, sky.width = w, sky.height = h;
    sky.rgba.resize(pixels.size() * 4);
    // The light by direction, as spherical harmonics up to the second order (Ramamoorthi and Hanrahan).
    std::vector<std::array<glm::dvec3, 9>> rows(static_cast<size_t>(h));
    jobs::parallelFor(static_cast<size_t>(h), 16, [&](size_t begin, size_t end) {
        for (size_t y = begin; y < end; ++y) {
            const float theta = (static_cast<float>(y) + 0.5f) / static_cast<float>(h) * kPi, s = std::sin(theta), c = std::cos(theta);
            const float area  = 2.0f * kPi / static_cast<float>(w) * kPi / static_cast<float>(h) * s;
            for (size_t x = 0; x < size_t(w); ++x) {
                const size_t    i   = y * size_t(w) + x;
                const uint16_t  one = glm::packHalf1x16(1.0f);
                for (int k = 0; k < 3; ++k) sky.rgba[i * 4 + static_cast<size_t>(k)] = glm::packHalf1x16(pixels[i][k]);
                sky.rgba[i * 4 + 3] = one;
                const float      phi = ((static_cast<float>(x) + 0.5f) / static_cast<float>(w) - 0.5f) * 2.0f * kPi;
                const glm::vec3  d(std::cos(phi) * s, c, std::sin(phi) * s);
                const glm::dvec3 light = glm::min(pixels[i], glm::vec3(kMaxLight)) * area;
                const float      shape[9] = {1.0f, d.y, d.z, d.x, d.x * d.y, d.y * d.z, 3.0f * d.z * d.z - 1.0f, d.x * d.z, d.x * d.x - d.y * d.y};
                for (size_t k = 0; k < 9; ++k) rows[y][k] += light * static_cast<double>(shape[k]);
            }
        }
    });
    constexpr double kScale[9] = {0.282095, 0.488603, 0.488603, 0.488603, 1.092548, 1.092548, 0.315392, 1.092548, 0.546274};
    for (size_t k = 0; k < 9; ++k) {
        glm::dvec3 sum(0.0);
        for (const auto& row : rows) sum += row[k];
        sky.light[k] = glm::vec3(sum * kScale[k] * kScale[k] * (k == 0 ? 1.0 : k < 4 ? 2.0 / 3.0 : 0.25));  // a white surface under a white sky is white
    }
    return sky;
}

}  // namespace

int load(const std::string& requested, std::string& error) {
    const std::string path = files::normalized(requested);
    int               id   = find(path);
    if (id >= 0 && get(id).loaded) return id;
    try {
        Sky sky = make(path);
        if (id < 0) {
            skies().push_back(std::move(sky));
            return count() - 1;
        }
        sky.version = skies()[static_cast<size_t>(id)].version + 1;
        skies()[static_cast<size_t>(id)] = std::move(sky);
        return id;
    } catch (const std::exception& e) {
        error = e.what();
        return -1;
    }
}

const Sky& get(int id) { return skies().at(static_cast<size_t>(id)); }
int        count() { return static_cast<int>(skies().size()); }
void       releasePixels(int id) { skies().at(static_cast<size_t>(id)).rgba = {}; }

void releaseUnused(int used) {
    for (int id = 0; id < count(); ++id) {
        Sky& s = skies()[static_cast<size_t>(id)];
        if (id == used || !s.loaded) continue;
        s.rgba   = {};
        s.loaded = false;
        ++s.version;
    }
}

bool reload(const std::string& path, std::string& error) {
    const int id = find(path);
    if (id < 0 || !get(id).loaded) return false;
    try {
        Sky sky     = make(path);
        sky.version = get(id).version + 1;
        skies()[static_cast<size_t>(id)] = std::move(sky);
        return true;
    } catch (const std::exception& e) {
        error = files::fileName(path) + ": " + e.what();
        return false;
    }
}

glm::vec3 diffuse(const Sky& sky, const glm::vec3& d) {
    const auto& l = sky.light;
    return glm::max(l[0] + l[1] * d.y + l[2] * d.z + l[3] * d.x + l[4] * d.x * d.y + l[5] * d.y * d.z + l[6] * (3.0f * d.z * d.z - 1.0f) + l[7] * d.x * d.z + l[8] * (d.x * d.x - d.y * d.y), glm::vec3(0.0f));
}

void moved(const Moved& m) {
    for (Sky& s : skies()) {
        if (!m.within(s.path) && Moved{m.to, m.to}.within(s.path)) s.path.clear();  // was there before, and is gone
        s.path = m.of(s.path);
    }
}

}  // namespace SkyLibrary
