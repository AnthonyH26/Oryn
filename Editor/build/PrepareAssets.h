#pragma once

#include "assets/Image.h"

#include <atomic>
#include <cstdint>
#include <set>
#include <string>
#include <vector>

// Turns models and textures into the form that finished games have; see Runtime/assets/Prepared.h. Works on all cores and can be
// called on any thread. Throws std::exception if the file cannot be used.
namespace prepare {

// Fills Image::blocks from the pixels, with all smaller sizes, and drops the pixels. `srgb`: whether it is a colour.
// `cancelled`: then it works on the calling thread only, so that others aren't held up, and throws soon after that becomes true.
void compress(Image& image, bool srgb, const std::atomic<bool>* cancelled = nullptr);

std::vector<uint8_t> texture(const std::string& path, bool srgb);

struct Model {
    std::vector<uint8_t>     data;
    std::vector<std::string> sources;  // all files that it was made from
};
// `mesh`, `clips`: what it is used as. If only one of them is there, that is enough. `parts`: those that are used by themselves, see ImportedParts.
Model model(const std::string& path, bool mesh, bool clips, const std::set<std::string>& parts = {});

}  // namespace prepare
