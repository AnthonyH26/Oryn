#include "assets/Image.h"

#include "assets/Compression.h"
#include "assets/Files.h"
#include "assets/Prepared.h"

#include <fpng.h>
#include <stb_image.h>
#include <webp/decode.h>
#include <zstd.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <new>
#include <stdexcept>

constexpr int64_t kMaxPixels = 16384LL * 16384LL;  // refuse images that would need gigabytes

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

namespace {

bool isWebp(const uint8_t* data, size_t size) { return size >= 12 && std::memcmp(data, "RIFF", 4) == 0 && std::memcmp(data + 8, "WEBP", 4) == 0; }

Image decodeWebp(const uint8_t* data, size_t size) {
    WebPBitstreamFeatures info;
    if (WebPGetFeatures(data, size, &info) != VP8_STATUS_OK || info.width <= 0 || info.height <= 0) throw std::runtime_error("the WebP image is damaged");
    if (info.has_animation) throw std::runtime_error("WebP files with moving pictures are not supported");
    if (int64_t(info.width) * info.height > kMaxPixels) throw std::runtime_error("the image is too large");
    Image image{info.width, info.height, {}};
    image.rgba.resize(size_t(info.width) * size_t(info.height) * 4);
    if (!WebPDecodeRGBAInto(data, size, image.rgba.data(), image.rgba.size(), info.width * 4)) throw std::runtime_error("the WebP image is damaged");
    return image;
}

}  // namespace

Image decodeImage(const uint8_t* data, size_t size) {
    if (isWebp(data, size)) {
        Image image = decodeWebp(data, size);
        return std::max(image.width, image.height) > kMaxTextureSize ? shrinkImage(image, kMaxTextureSize) : image;
    }
    if (compression::isKtx2(data, size)) {
        const Image image = compression::decodeKtx2(data, size);
        return std::max(image.width, image.height) > kMaxTextureSize ? shrinkImage(image, kMaxTextureSize) : image;
    }

    int               w = 0, h = 0, channels = 0;
    if (size > static_cast<size_t>(std::numeric_limits<int>::max())) throw std::runtime_error("the image is too large");
    const int bytes = static_cast<int>(size);
    if (!stbi_info_from_memory(data, bytes, &w, &h, &channels) || w <= 0 || h <= 0) {
        throw std::runtime_error("not a readable PNG, JPEG, WebP, KTX2, TGA, BMP or HDR image");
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
    if (prepared::is(bytes.data(), bytes.size())) {
        Image image = prepared::readImage(bytes);
        image.file  = path;
        return image;
    }
    return decodeImage(bytes.data(), bytes.size());
}

Image shrinkImage(const Image& in, int maxSize) {
    const int longest = std::max(in.width, in.height);
    if (longest <= maxSize || in.rgba.empty()) return in;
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
    static const bool    ready = (fpng::fpng_init(), true);
    std::vector<uint8_t> out;
    if (!ready || !fpng::fpng_encode_image_to_memory(image.rgba.data(), static_cast<uint32_t>(image.width), static_cast<uint32_t>(image.height), 4, out)) throw std::runtime_error("the picture could not be written");
    return out;
}

Greyscale loadGreyscale(const std::string& path) {
    const std::vector<uint8_t> data = files::read(path);
    Greyscale                  out;
    if (const std::string type = files::extension(path); type == ".r16" || type == ".raw") {  // only the numbers, of a square
        const auto side = static_cast<size_t>(std::lround(std::sqrt(static_cast<double>(data.size() / 2))));
        if (side < 2 || side * side * 2 != data.size()) throw std::runtime_error("a file like this must be a square of numbers with 16 bits each");
        out.width = out.height = static_cast<int>(side);
        out.values.resize(side * side);
        for (size_t i = 0; i < out.values.size(); ++i) out.values[i] = static_cast<float>(data[i * 2] | data[i * 2 + 1] << 8) / 65535.0f;
        return out;
    }
    if (isWebp(data.data(), data.size())) {
        const Image image = decodeWebp(data.data(), data.size());
        out.width = image.width, out.height = image.height;
        out.values.resize(size_t(image.width) * size_t(image.height));
        for (size_t i = 0; i < out.values.size(); ++i) out.values[i] = static_cast<float>(image.rgba[i * 4 + 1]) / 255.0f;
        return out;
    }
    if (data.size() > size_t(std::numeric_limits<int>::max())) throw std::runtime_error("the image is too large");
    int w = 0, h = 0, channels = 0;
    if (!stbi_info_from_memory(data.data(), static_cast<int>(data.size()), &w, &h, &channels) || w <= 0 || h <= 0) throw std::runtime_error("not a readable PNG, JPEG, WebP, TGA or BMP image, nor .r16");
    if (int64_t(w) * h > kMaxPixels) throw std::runtime_error("the image is too large");
    stbi_us* pixels = stbi_load_16_from_memory(data.data(), static_cast<int>(data.size()), &w, &h, &channels, 1);
    if (!pixels) throw std::runtime_error(std::string("the image could not be read: ") + stbi_failure_reason());
    out.width = w, out.height = h;
    out.values.resize(size_t(w) * size_t(h));
    for (size_t i = 0; i < out.values.size(); ++i) out.values[i] = static_cast<float>(pixels[i]) / 65535.0f;
    stbi_image_free(pixels);
    return out;
}

std::vector<uint8_t> pack(const void* data, size_t size) {
    std::vector<uint8_t> out(ZSTD_compressBound(size));
    const size_t         used = ZSTD_compress(out.data(), out.size(), data, size, 1);
    if (ZSTD_isError(used)) throw std::runtime_error(std::string("it could not be packed: ") + ZSTD_getErrorName(used));
    out.resize(used);
    return out;
}

bool isPacked(const uint8_t* data, size_t size) { return size >= 4 && data[0] == 0x28 && data[1] == 0xb5 && data[2] == 0x2f && data[3] == 0xfd; }

std::vector<uint8_t> unpack(const uint8_t* data, size_t size) {
    const unsigned long long expected = isPacked(data, size) ? ZSTD_getFrameContentSize(data, size) : ZSTD_CONTENTSIZE_ERROR;
    if (expected == ZSTD_CONTENTSIZE_ERROR || expected == ZSTD_CONTENTSIZE_UNKNOWN || expected > (1ull << 32)) throw std::runtime_error("the file is damaged");
    return unpack(data, size, static_cast<size_t>(expected));
}

std::vector<uint8_t> unpack(const uint8_t* data, size_t size, size_t expected) {
    std::vector<uint8_t> out(expected);
    if (isPacked(data, size)) {
        if (ZSTD_decompress(out.data(), out.size(), data, size) != expected) throw std::runtime_error("the file is damaged");
        return out;
    }
    if (size > size_t(std::numeric_limits<int>::max()) ||
        stbi_zlib_decode_buffer(reinterpret_cast<char*>(out.data()), static_cast<int>(expected), reinterpret_cast<const char*>(data), static_cast<int>(size)) != static_cast<int>(expected)) {
        throw std::runtime_error("the file is damaged");
    }
    return out;
}
