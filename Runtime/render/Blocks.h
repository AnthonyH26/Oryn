#pragma once

#include "render/Mesh.h"

#include <string>
#include <vector>

// Parts of buildings whose mesh is made from a few numbers, in metres. The MeshLibrary keeps the meshes.
struct BuildingBlock {
    enum class Kind : int {
        Stairs,   // up towards -Z
        Ramp,     // likewise
        Arch,     // to walk through along Z
        Wall,     // along X, with openings
        Outline,  // drawn on the ground and raised
        Count
    };
    // A door or window in a wall.
    struct Opening {
        float at = 0.0f;  // of its middle, from the middle of the wall
        float bottom = 0.0f, width = 1.0f, height = 2.1f;

        bool operator==(const Opening&) const = default;
    };
    static constexpr int    kMaxSteps = 200;
    static constexpr size_t kMaxOpenings = 64, kMaxPoints = 200;

    Kind      kind = Kind::Stairs;
    glm::vec3 size{2.0f, 2.0f, 3.5f};  // of an outline, only the height counts
    int       steps     = 12;     // stairs
    float     thickness = 0.4f;   // arch: beside and above the opening
    std::vector<Opening>   openings;
    std::vector<glm::vec2> outline;  // x and z of its corners, from the position of the entity

    static BuildingBlock standard(Kind kind);
    static const char*   name(Kind kind);
    std::string          key() const;      // the same for the same mesh
    std::string          problem() const;  // "" if it can be built, otherwise why not

    bool operator==(const BuildingBlock&) const = default;
};

MeshData buildMesh(const BuildingBlock& block);  // half of its height is above the origin; without problem()
