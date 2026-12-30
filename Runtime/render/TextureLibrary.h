#pragma once

#include "assets/Moved.h"
#include "assets/Image.h"
#include "render/Material.h"

#include <functional>
#include <set>
#include <string>
#include <vector>

// All textures in use, loaded once each. Ids stay valid for the lifetime of the program; the contents are kept until
// releaseUnused(). Main thread only.
namespace TextureLibrary {

constexpr const char* kOwn = "oryn:";  // the made-up names of the program's own textures begin with this; they are never released

struct Texture {
    std::string path;  // of the image file, or a made-up name for textures inside model files
    Image       image; // empty once it has been uploaded to the GPU
    int         width = 0, height = 0;
    bool        srgb = true;
    SamplerDesc sampler;
    int         version = 1;  // increases when the contents change
    bool        loaded  = true;  // false after releaseUnused()
};

// Loads an image file as colour (srgb) or as data such as normals. Returns its id, or -1 with `error` set.
int            load(const std::string& path, bool srgb, std::string& error);
// What a camera of the scene draws (see files::kCamera) is loaded like a file: there is a black dot until the renderer shows it instead.
int            cameraPicture(const std::string& name);  // its id; -1 while nobody has asked for it
// Adds a texture, or replaces the contents of the one with the same path and colour space.
int            put(const std::string& path, Image image, bool srgb, const SamplerDesc& sampler);
// Decodes several image files at once on all cores, so that load() then finds them. Files that fail are left to load().
struct Request {
    std::string path;
    bool        srgb;
};
void           preload(const std::vector<Request>& requests);
// For loading while a game runs; see MeshLibrary::read().
bool                    loaded(const std::string& path, bool srgb);
std::function<size_t()> read(const std::string& path, bool srgb);
void           releaseUnused(const std::set<int>& used);  // see MeshLibrary
const Texture& get(int id);
int            count();
void           releasePixels(int id);  // once they are on the GPU
// Gets them then, if it is set.
extern std::function<void(int id, Image&& image)> uploaded;
// Reloads a changed file if it is in use. Returns false with `error` set if that failed (the old image stays).
bool           reload(const std::string& path, std::string& error);
// It has another place or name now; see Moves.h.
void moved(const Moved& m);

}  // namespace TextureLibrary
