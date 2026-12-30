#pragma once

#include "assets/Image.h"

#include <cstdint>
#include <string>
#include <vector>

struct ImportedModel;
struct ImportedParts;

// Models and textures in the form in which finished games have them: everything that importing works out is done, and textures
// are compressed for the GPU. The files keep their names, so crate.glb can be one, and nobody has to know: importModel(),
// importClips() and loadImage() recognise them by their contents. They only fit the version of the engine that made them.
// Reading throws std::runtime_error if something is wrong with the data. Made by Editor/build/PrepareAssets.cpp.
namespace prepared {

bool is(const uint8_t* data, size_t size);
bool isFile(const std::string& path);

std::vector<uint8_t> write(const Image& image);  // with Image::blocks
// `model` as from importModel() and buildLods(), with compressed textures, `clips` as from importClips(), `parts` as from
// importParts(), also with compressed textures. All but one can be null.
std::vector<uint8_t> write(const ImportedModel* model, const ImportedModel* clips, const ImportedParts* parts = nullptr);

Image         readImage(const std::vector<uint8_t>& data);
ImportedModel readModel(const std::vector<uint8_t>& data);
ImportedParts readParts(const std::vector<uint8_t>& data);  // without the nodes
ImportedModel readClips(const std::vector<uint8_t>& data);

}  // namespace prepared
