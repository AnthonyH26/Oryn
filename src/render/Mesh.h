#pragma once

#include <glm/glm.hpp>

#include <cstdint>
#include <vector>

struct Vertex {
    glm::vec3 position;
    glm::vec3 normal;
};

struct MeshData {
    std::vector<Vertex>   vertices;
    std::vector<uint32_t> indices;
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
