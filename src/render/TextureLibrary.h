#pragma once

#include "assets/Image.h"
#include "render/Material.h"

#include <string>

// All textures in use, loaded once each and kept for the lifetime of the program, so ids stay valid across
// undo, play mode and scene changes. Main thread only.
namespace TextureLibrary {

struct Texture {
    std::string path;  // of the image file, or a made-up name for textures inside model files
    Image       image; // empty once it has been uploaded to the GPU
    int         width = 0, height = 0;
    bool        srgb = true;
    SamplerDesc sampler;
    int         version = 1;  // increases when the contents change
};

// Loads an image file as colour (srgb) or as data such as normals. Returns its id, or -1 with `error` set.
int            load(const std::string& path, bool srgb, std::string& error);
// Adds a texture, or replaces the contents of the one with the same path and colour space.
int            put(const std::string& path, Image image, bool srgb, const SamplerDesc& sampler);
const Texture& get(int id);
int            count();
void           releasePixels(int id);
// Reloads a changed file if it is in use. Returns false with `error` set if that failed (the old image stays).
bool           reload(const std::string& path, std::string& error);

}  // namespace TextureLibrary
