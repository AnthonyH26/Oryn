#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

struct Vertex {
    glm::vec3 position;
    glm::vec3 normal;
    glm::vec2 uv{0.0f};                // (0, 0) is the top left corner of a texture
    glm::vec4 tangent{0.0f};           // w = handedness, or 0 if unknown (the shader then derives it)
    uint32_t  color = 0xffffffffu;     // linear RGBA, 8 bits each, red in the lowest byte

    void setColor(const glm::vec4& linear);
};

// Where a vertex of a model that can move is before its joints and morph targets are applied. Must match vertex.glsl.
struct SkinVertex {
    glm::vec3 position{0.0f};
    uint16_t  joints01[2]{};  // into Rig::joints
    glm::vec3 normal{0.0f};
    uint16_t  joints23[2]{};
    glm::vec4 tangent{0.0f};
    uint16_t  weights[4]{};  // 65535 = 1
    uint32_t  firstMorph = 0, morphCount = 0;  // into MeshData::morphs
};
static_assert(sizeof(SkinVertex) == 64);

// What one morph target does to one vertex.
struct MorphDelta {
    glm::vec3 position{0.0f};
    uint32_t  target = 0;  // into Rig::morphs
    glm::vec3 normal{0.0f};
    float     pad = 0.0f;
};

// A range of indices drawn with one material.
struct MeshPart {
    uint32_t firstIndex = 0;
    uint32_t indexCount = 0;
    int      material   = 0;
};

// A simpler version of a mesh.
struct MeshLod {
    uint32_t              firstIndex = 0;  // into MeshData::lodIndices, for all parts together
    uint32_t              indexCount = 0;
    std::vector<MeshPart> parts;   // same order as MeshData::parts; one if that is empty
    std::vector<float>    errors;  // how far each part is off, in the units of the mesh
};
constexpr int kMaxLods = 4;  // including the original

struct MeshData {
    std::vector<Vertex>   vertices;
    std::vector<uint32_t> indices;
    std::vector<MeshPart> parts;  // of imported models; empty means one part

    std::vector<SkinVertex> skin;    // of models with a rig: as many as vertices, which hold the default pose
    std::vector<MorphDelta> morphs;

    std::vector<uint32_t> lodIndices;  // from buildLods()
    std::vector<MeshLod>  lods;        // from fine to coarse, without the original
    std::vector<uint8_t>  closed;      // of the whole, then of each part: 1 if it has an inside, which is never seen from outside
};

enum class PrimitiveType : int { Cube, Sphere, Cylinder, Cone, Plane, Torus, Count };

constexpr int kPrimitiveCount = static_cast<int>(PrimitiveType::Count);

const char* primitiveName(PrimitiveType type);

// Unit-sized primitives centred on the origin (they fit inside [-0.5, 0.5]^3).
// Generated once and cached; used by the renderer (GPU upload) and the editor (picking).
const MeshData& primitiveMesh(PrimitiveType type);

// Line-list grid on the XZ plane. The first `gridIndexCount` indices are the grid lines,
// followed by 2 indices for the X axis and 2 for the Z axis.
struct GridMesh {
    MeshData mesh;
    uint32_t gridIndexCount = 0;
};
GridMesh generateGrid(int halfExtent, float spacing);
