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

// The meshes of a glTF file one by one, and how its nodes place them. One of them is addressed like a file of its own: "house.glb#Door".
struct ImportedParts {
    struct Mesh {
        std::string   name;         // without characters that cannot be in a path; mirrored ones end with #mirrored
        ImportedModel model;        // without textures; empty if there is nothing to be seen
        glm::vec3     center{0.0f};  // where its middle was
    };
    struct Node {
        std::string name;
        int         parent = -1;  // before this one
        int         mesh   = -1;
        glm::mat4   local{1.0f};
    };
    std::vector<Mesh>            meshes;
    std::vector<Node>            nodes;     // none in finished games
    std::vector<ImportedTexture> textures;  // of all of them
    std::vector<files::Stamp>    sources;
    std::vector<std::string>     notes;
    bool                         prepared = false;
};
// Throws std::exception, also if the file has no parts that make sense alone. Any thread.
ImportedParts importParts(const std::string& path);

struct PartPath {
    std::string file, part;  // "" = all of it
};
PartPath splitPart(const std::string& path);

bool isModelFile(const std::string& path);    // by extension: .glb, .gltf, .obj; also a part of one
bool isTextureFile(const std::string& path);  // .png, .jpg, .jpeg, .webp, .tga, .bmp, .ktx2, .hdr

// Throws std::exception with a readable message. Uses no shared state, so it can run on any thread.
ImportedModel importModel(const std::string& path);
// Only the skeleton and the animations of a glTF file, which needs no mesh. Of the result, `rig`, `sources` and `notes` are set.
ImportedModel importClips(const std::string& path);

namespace importers {
ImportedModel gltf(const std::string& path, bool onlyClips = false);
ImportedParts gltfParts(const std::string& path);  // not normalised
ImportedModel obj(const std::string& path);
void          note(ImportedModel& model, const std::string& text);  // once per text
}  // namespace importers
