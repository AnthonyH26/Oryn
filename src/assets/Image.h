#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

struct Image {
    int                  width = 0, height = 0;
    std::vector<uint8_t> rgba;  // 8 bits per channel, top row first
};

// PNG, JPEG, TGA, BMP, and KTX2 with Basis Universal compression. All of these throw std::runtime_error with a readable message, and can be used on any thread.
Image decodeImage(const uint8_t* data, size_t size);  // reduced to kMaxTextureSize if it is larger
Image loadImage(const std::string& path);

// Averages pixels down to at most `maxSize` along the longer side; never enlarges.
Image shrinkImage(const Image& image, int maxSize);

std::vector<uint8_t> encodePng(const Image& image);

constexpr int kMaxTextureSize = 4096;  // every Vulkan device supports this
