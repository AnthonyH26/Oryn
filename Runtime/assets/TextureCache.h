#pragma once

#include "assets/Image.h"

#include <string>

// Textures that were compressed for the GPU before, so that they needn't be read as PNG and the like again. The editor opens it and
// fills it, see Editor/build/TextureCompressor.h; finished games have compressed textures anyway. A file is found by the contents of
// the picture, so moved and copied pictures are found as well, and changed ones are not mistaken. Any thread, except for open().
namespace texturecache {

void open(const std::string& folder);  // "" closes it, which is how it starts
bool isOpen();

// Like decodeImage() and loadImage(), but compressed if it is there; otherwise with Image::key.
Image decode(const uint8_t* data, size_t size, bool srgb);
Image load(const std::string& path, bool srgb);

// While one exists on a thread, pictures come from the originals there, as pixels.
class Pixels {
public:
    explicit Pixels(bool wanted = true);
    ~Pixels();
    Pixels(const Pixels&)            = delete;
    Pixels& operator=(const Pixels&) = delete;
    static bool now();

private:
    bool before_;
};

void store(const std::string& key, Image& image);  // with Image::blocks; sets Image::file. Nothing happens if that fails
void tidy(uint64_t mostBytes);                           // removes those that were not used for the longest time

}  // namespace texturecache
