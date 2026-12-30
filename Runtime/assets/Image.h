#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct Image {
    int                  width = 0, height = 0;
    std::vector<uint8_t> rgba;  // 8 bits per channel, top row first
    // Instead of that, in finished games: compressed for the GPU as BC7, all sizes down to 1 x 1 one after another.
    std::vector<uint8_t> blocks;
    std::string          key;  // of the TextureCache, if it can go there
    std::string          file;           // that has the blocks as they are, so that some of them can be read again later; "" = none
    uint64_t             blocksEnd = 0;  // in that file

    const std::vector<uint8_t>& bytes() const { return blocks.empty() ? rgba : blocks; }
    static size_t               levels(int width, int height);
    static size_t               blockBytes(int width, int height);  // of all sizes together
};

// PNG, JPEG, TGA, BMP, HDR (without what is brighter than white; see SkyLibrary for the rest), and KTX2 with Basis Universal compression; loadImage() also prepared ones, see Prepared.h. All of these throw std::runtime_error with a readable message, and can be used on any thread.
Image decodeImage(const uint8_t* data, size_t size);  // reduced to kMaxTextureSize if it is larger
Image loadImage(const std::string& path);

// Averages pixels down to at most `maxSize` along the longer side; never enlarges.
Image shrinkImage(const Image& image, int maxSize);

std::vector<uint8_t> encodePng(const Image& image);

// A picture as brightness from 0 to 1 by row, with all of its 16 bits if it has them. Also .r16 and .raw, a square of numbers without anything else.
struct Greyscale {
    int                width = 0, height = 0;
    std::vector<float> values;
};
Greyscale loadGreyscale(const std::string& path);  // throws std::runtime_error

// Compresses any data without loss, and back. The latter throws std::runtime_error unless the result has the expected size.
std::vector<uint8_t> pack(const void* data, size_t size);
std::vector<uint8_t> unpack(const uint8_t* data, size_t size, size_t expected);  // also what older versions have packed, with zlib
bool                 isPacked(const uint8_t* data, size_t size);
std::vector<uint8_t> unpack(const uint8_t* data, size_t size);  // knows itself how large it was

constexpr int kMaxTextureSize = 4096;  // every Vulkan device supports this
