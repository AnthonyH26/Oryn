#include "assets/TextureCache.h"

#include "assets/Compression.h"
#include "assets/Files.h"
#include "assets/Prepared.h"

#include <algorithm>
#include <utility>
#include <bit>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <vector>

namespace fs = std::filesystem;

namespace texturecache {
namespace {

constexpr char kVersion = '2';  // change it when compressing gives other results
constexpr auto kEnding  = ".texture";

std::string& folder() {
    static std::string f;
    return f;
}

// Not against somebody who looks for two pictures with the same key; only its owner can write to the cache.
std::string keyOf(const uint8_t* data, size_t size, bool srgb) {
    uint64_t a = 0x9E3779B97F4A7C15ull ^ size, b = 0xC2B2AE3D27D4EB4Full + size;
    for (size_t i = 0; i < size; i += 8) {
        uint64_t word = 0;
        std::memcpy(&word, data + i, std::min<size_t>(8, size - i));
        a = std::rotl((a ^ word) * 0x9FB21C651E98DF25ull, 29);
        b = (std::rotl(b, 31) + word) * 0xD6E8FEB86659FD93ull;
    }
    for (uint64_t* v : {&a, &b}) for (int i = 0; i < 2; ++i) *v = (*v ^ *v >> 32) * 0xD6E8FEB86659FD93ull;
    char text[48];
    std::snprintf(text, sizeof(text), "%016llx%016llx%c%c", static_cast<unsigned long long>(a), static_cast<unsigned long long>(b), srgb ? 'c' : 'd', kVersion);
    return text;
}

fs::path fileOf(const std::string& key) { return files::toPath(folder()) / (key + kEnding); }

}  // namespace

void open(const std::string& where) {
    folder() = where;
    std::error_code ec;
    if (!where.empty()) fs::create_directories(files::toPath(where), ec);
    if (ec) folder().clear();
}

bool isOpen() { return !folder().empty(); }

namespace { thread_local bool pixels = false; }
Pixels::Pixels(bool wanted) : before_(std::exchange(pixels, wanted)) {}
Pixels::~Pixels() { pixels = before_; }
bool Pixels::now() { return pixels; }

Image decode(const uint8_t* data, size_t size, bool srgb) {
    if (!isOpen() || pixels) return decodeImage(data, size);
    const std::string key  = keyOf(data, size, srgb);
    const fs::path    file = fileOf(key);
    std::error_code   ec;
    if (fs::exists(file, ec)) {
        try {
            Image image = prepared::readImage(files::read(files::toUtf8(file)));
            image.file  = files::toUtf8(file);
            fs::last_write_time(file, fs::file_time_type::clock::now(), ec);  // for tidy()
            return image;
        } catch (const std::exception&) {
            fs::remove(file, ec);  // damaged, or from another version
        }
    }
    if (compression::isKtx2(data, size)) {  // these only have to be written down differently
        if (Image image = compression::ktx2Blocks(data, size); !image.blocks.empty()) {
            store(key, image);
            return image;
        }
    }
    Image image = decodeImage(data, size);
    image.key   = key;
    return image;
}

Image load(const std::string& path, bool srgb) {
    if (!isOpen() || pixels) return loadImage(path);
    const std::vector<uint8_t> bytes = files::read(path);
    if (!prepared::is(bytes.data(), bytes.size())) return decode(bytes.data(), bytes.size(), srgb);
    Image image = prepared::readImage(bytes);
    image.file  = path;
    return image;
}

void store(const std::string& key, Image& image) {
    if (!isOpen() || key.empty() || image.blocks.empty()) return;
    try {
        const std::vector<uint8_t> data = prepared::write(image);
        files::write(files::toUtf8(fileOf(key)), std::string(data.begin(), data.end()));
        image.file      = files::toUtf8(fileOf(key));
        image.blocksEnd = data.size();
    } catch (const std::exception&) {
        // Such as a full disk. Then it is compressed again next time.
    }
}

void tidy(uint64_t most) {
    struct File {
        fs::path           path;
        uint64_t           size;
        fs::file_time_type used;
    };
    std::vector<File> all;
    uint64_t          sum = 0;
    std::error_code   ec;
    if (!isOpen()) return;
    for (fs::directory_iterator it(files::toPath(folder()), ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code problem;
        if (it->path().extension() != kEnding) continue;
        const uint64_t size = it->file_size(problem);
        const auto     used = it->last_write_time(problem);
        if (problem) continue;
        all.push_back({it->path(), size, used});
        sum += size;
    }
    std::ranges::sort(all, {}, &File::used);
    for (const File& f : all) {
        if (sum <= most) break;
        if (fs::remove(f.path, ec)) sum -= f.size;
    }
}

}  // namespace texturecache
