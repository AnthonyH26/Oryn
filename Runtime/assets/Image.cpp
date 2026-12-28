#include "assets/Image.h"

#include "assets/Compression.h"
#include "assets/Files.h"
#include "assets/Prepared.h"

#include <stb_image.h>
#include <stb_image_write.h>

#include <algorithm>
#include <limits>
#include <stdexcept>

size_t Image::levels(int width, int height) {
    size_t n = 1;
    while ((std::max(width, height) >> n) > 0) ++n;
    return n;
}

size_t Image::blockBytes(int width, int height) {
    size_t bytes = 0;
    for (size_t l = 0; l < levels(width, height); ++l) bytes += size_t((std::max(width >> l, 1) + 3) / 4) * size_t((std::max(height >> l, 1) + 3) / 4) * 16;
    return bytes;
}

Image decodeImage(const uint8_t* data, size_t size) {
    if (compression::isKtx2(data, size)) {
        const Image image = compression::decodeKtx2(data, size);
        return std::max(image.width, image.height) > kMaxTextureSize ? shrinkImage(image, kMaxTextureSize) : image;
    }
    constexpr int64_t kMaxPixels = 16384LL * 16384LL;  // refuse images that would need gigabytes
    int               w = 0, h = 0, channels = 0;
    if (size > static_cast<size_t>(std::numeric_limits<int>::max())) throw std::runtime_error("the image is too large");
    const int bytes = static_cast<int>(size);
    if (!stbi_info_from_memory(data, bytes, &w, &h, &channels) || w <= 0 || h <= 0) {
        throw std::runtime_error("not a readable PNG, JPEG, KTX2, TGA, BMP or HDR image");
    }
    if (int64_t(w) * h > kMaxPixels) throw std::runtime_error("the image is too large");
    stbi_uc* pixels = stbi_load_from_memory(data, bytes, &w, &h, &channels, 4);
    if (!pixels) throw std::runtime_error(std::string("the image could not be read: ") + stbi_failure_reason());
    Image image{w, h, {}};
    image.rgba.assign(pixels, pixels + size_t(w) * size_t(h) * 4);
    stbi_image_free(pixels);
    return std::max(w, h) > kMaxTextureSize ? shrinkImage(image, kMaxTextureSize) : image;
}

Image loadImage(const std::string& path) {
    const std::vector<uint8_t> bytes = files::read(path);
    if (prepared::is(bytes.data(), bytes.size())) return prepared::readImage(bytes);
    return decodeImage(bytes.data(), bytes.size());
}

Image shrinkImage(const Image& in, int maxSize) {
    const int longest = std::max(in.width, in.height);
    if (longest <= maxSize) return in;
    Image out;
    out.width  = std::max(1, static_cast<int>(int64_t(in.width) * maxSize / longest));
    out.height = std::max(1, static_cast<int>(int64_t(in.height) * maxSize / longest));
    out.rgba.resize(size_t(out.width) * size_t(out.height) * 4);
    for (int y = 0; y < out.height; ++y) {
        const int y0 = static_cast<int>(int64_t(y) * in.height / out.height);
        const int y1 = std::max(y0 + 1, static_cast<int>(int64_t(y + 1) * in.height / out.height));
        for (int x = 0; x < out.width; ++x) {
            const int x0 = static_cast<int>(int64_t(x) * in.width / out.width);
            const int x1 = std::max(x0 + 1, static_cast<int>(int64_t(x + 1) * in.width / out.width));
            int64_t   sum[4] = {};  // colours weighted by alpha, so transparent pixels don't bleed in
            for (int sy = y0; sy < y1; ++sy) {
                const uint8_t* p = &in.rgba[(size_t(sy) * size_t(in.width) + size_t(x0)) * 4];
                for (int sx = x0; sx < x1; ++sx, p += 4) {
                    for (int c = 0; c < 3; ++c) sum[c] += p[c] * p[3];
                    sum[3] += p[3];
                }
            }
            uint8_t* q = &out.rgba[(size_t(y) * size_t(out.width) + size_t(x)) * 4];
            for (int c = 0; c < 3; ++c) q[c] = static_cast<uint8_t>(sum[3] ? sum[c] / sum[3] : 0);
            q[3] = static_cast<uint8_t>(sum[3] / (int64_t(y1 - y0) * (x1 - x0)));
        }
    }
    return out;
}

std::vector<uint8_t> encodePng(const Image& image) {
    std::vector<uint8_t> out;
    stbi_write_png_to_func(
        [](void* target, void* data, int size) {
            const auto* p = static_cast<const uint8_t*>(data);
            auto*       v = static_cast<std::vector<uint8_t>*>(target);
            v->insert(v->end(), p, p + size);
        },
        &out, image.width, image.height, 4, image.rgba.data(), image.width * 4);
    return out;
}
