#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <string>

enum class AlphaMode : uint8_t { Opaque, Mask, Blend };

// How a texture is sampled outside [0, 1] and when magnified.
struct SamplerDesc {
    enum Wrap : uint8_t { Repeat, Clamp, Mirror };
    Wrap wrapU = Repeat, wrapV = Repeat;
    bool nearest = false;

    bool operator==(const SamplerDesc&) const = default;
};

// Metallic/roughness material as defined by glTF 2.0. Colours are linear. Texture values index the textures of
// the ImportedModel, or, once in the MeshLibrary, the TextureLibrary; -1 means none.
struct Material {
    std::string name;
    glm::vec4   baseColor{1.0f};
    float       metallic          = 1.0f;
    float       roughness         = 1.0f;
    glm::vec3   emissive{0.0f};
    float       normalScale       = 1.0f;
    float       occlusionStrength = 1.0f;
    AlphaMode   alphaMode         = AlphaMode::Opaque;
    float       alphaCutoff       = 0.5f;
    bool        unlit             = false;

    int baseColorMap         = -1;  // sRGB, alpha = opacity
    int metallicRoughnessMap = -1;  // green = roughness, blue = metallic
    int normalMap            = -1;  // tangent space, +Y up
    int occlusionMap         = -1;  // red
    int emissiveMap          = -1;  // sRGB
};
