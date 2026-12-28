#pragma once

#include "assets/Files.h"
#include "assets/Image.h"
#include "assets/Rig.h"
#include "render/Material.h"
#include "render/Mesh.h"

#include <string>
#include <vector>

struct ImportedTexture {
    std::string name;
    Image       image;
    bool        srgb = true;
    SamplerDesc sampler;
};

// A model file with everything it refers to: the node hierarchy flattened into one mesh with one part per material.
struct ImportedModel {
    MeshData                     data;  // centred and uniformly scaled so that the longest side is 1
    std::vector<Material>        materials;
    std::vector<ImportedTexture> textures;
    Rig                          rig;
    glm::vec3                    halfExtents{0.5f};  // of the normalised mesh
    float                        originalSize = 1.0f;
    std::vector<files::Stamp>    sources;  // the file itself first, then the buffers, images and materials it uses
    std::vector<std::string>     notes;    // what could not be imported
    bool                         prepared = false;  // came from a finished game: with levels of detail and compressed textures
};

bool isModelFile(const std::string& path);    // by extension: .glb, .gltf, .obj
bool isTextureFile(const std::string& path);  // .png, .jpg, .jpeg, .tga, .bmp, .ktx2, .hdr

// Throws std::exception with a readable message. Uses no shared state, so it can run on any thread.
ImportedModel importModel(const std::string& path);
// Only the skeleton and the animations of a glTF file, which needs no mesh. Of the result, `rig`, `sources` and `notes` are set.
ImportedModel importClips(const std::string& path);

namespace importers {
ImportedModel gltf(const std::string& path, bool onlyClips = false);
ImportedModel obj(const std::string& path);
void          note(ImportedModel& model, const std::string& text);  // once per text
}  // namespace importers
