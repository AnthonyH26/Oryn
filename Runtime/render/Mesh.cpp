#include "render/Mesh.h"

#include <array>
#include <cmath>

// All triangles are wound counter-clockwise when viewed from outside.

namespace {

constexpr float kPi  = 3.14159265358979f;
constexpr float kTau = 2.0f * kPi;

// The last one is exactly the first one, so that round shapes are closed.
float around(int i, int count) { return kTau * float(i % count) / float(count); }

void addTri(MeshData& m, uint32_t a, uint32_t b, uint32_t c) {
    m.indices.insert(m.indices.end(), {a, b, c});
}

MeshData makeCube() {
    MeshData m;
    const glm::vec3 normals[6] = {{1, 0, 0}, {-1, 0, 0}, {0, 1, 0}, {0, -1, 0}, {0, 0, 1}, {0, 0, -1}};
    for (const glm::vec3& n : normals) {
        glm::vec3 v = std::abs(n.y) > 0.5f ? glm::vec3(0, 0, 1) : glm::vec3(0, 1, 0);
        glm::vec3 u = glm::cross(v, n);  // (u, v, n) is right-handed
        auto base = static_cast<uint32_t>(m.vertices.size());
        glm::vec3 c = n * 0.5f;
        m.vertices.push_back({c - u * 0.5f - v * 0.5f, n, {0, 1}});
        m.vertices.push_back({c + u * 0.5f - v * 0.5f, n, {1, 1}});
        m.vertices.push_back({c + u * 0.5f + v * 0.5f, n, {1, 0}});
        m.vertices.push_back({c - u * 0.5f + v * 0.5f, n, {0, 0}});
        addTri(m, base, base + 1, base + 2);
        addTri(m, base + 2, base + 3, base);
    }
    return m;
}

MeshData makeSphere(int stacks = 32, int slices = 48) {
    MeshData m;
    for (int i = 0; i <= stacks; ++i) {
        float phi = kPi * float(i) / float(stacks), wide = i == stacks ? 0.0f : std::sin(phi);
        for (int j = 0; j <= slices; ++j) {
            float theta = around(j, slices);
            glm::vec3 n(wide * std::cos(theta), std::cos(phi), wide * std::sin(theta));
            m.vertices.push_back({n * 0.5f, n, {1.0f - float(j) / float(slices), float(i) / float(stacks)}});
        }
    }
    const uint32_t row = slices + 1;
    for (int i = 0; i < stacks; ++i) {
        for (int j = 0; j < slices; ++j) {
            uint32_t a = i * row + j, b = (i + 1) * row + j, c = (i + 1) * row + j + 1, d = i * row + j + 1;
            addTri(m, a, c, b);
            addTri(m, a, d, c);
        }
    }
    return m;
}

void addCap(MeshData& m, float y, bool top, int slices) {
    glm::vec3 n(0, top ? 1.0f : -1.0f, 0);
    auto center = static_cast<uint32_t>(m.vertices.size());
    m.vertices.push_back({{0, y, 0}, n, {0.5f, 0.5f}});
    for (int j = 0; j <= slices; ++j) {
        float t = around(j, slices);
        const float x = 0.5f * std::cos(t), z = 0.5f * std::sin(t);
        m.vertices.push_back({{x, y, z}, n, {0.5f + x, top ? 0.5f + z : 0.5f - z}});
    }
    for (int j = 0; j < slices; ++j) {
        uint32_t a = center + 1 + j, b = center + 2 + j;
        if (top) addTri(m, center, b, a);
        else     addTri(m, center, a, b);
    }
}

MeshData makeCylinder(int slices = 48) {
    MeshData m;
    for (int j = 0; j <= slices; ++j) {
        float t = around(j, slices);
        glm::vec3 n(std::cos(t), 0, std::sin(t));
        const float u = 1.0f - float(j) / float(slices);
        m.vertices.push_back({{0.5f * n.x, -0.5f, 0.5f * n.z}, n, {u, 1}});  // bottom ring: even
        m.vertices.push_back({{0.5f * n.x, 0.5f, 0.5f * n.z}, n, {u, 0}});   // top ring: odd
    }
    for (int j = 0; j < slices; ++j) {
        uint32_t a = 2 * j, b = 2 * (j + 1), c = 2 * (j + 1) + 1, d = 2 * j + 1;
        addTri(m, a, c, b);
        addTri(m, a, d, c);
    }
    addCap(m, 0.5f, true, slices);
    addCap(m, -0.5f, false, slices);
    return m;
}

MeshData makeCone(int slices = 48) {
    MeshData m;
    // Side normal for radius 0.5, height 1: (cos * h, r, sin * h), normalized.
    auto sideNormal = [](float t) { return glm::normalize(glm::vec3(std::cos(t), 0.5f, std::sin(t))); };
    for (int j = 0; j < slices; ++j) {
        float t0 = kTau * float(j) / float(slices);
        float t1 = kTau * float(j + 1) / float(slices), end = around(j + 1, slices);
        auto base = static_cast<uint32_t>(m.vertices.size());
        m.vertices.push_back({{0.5f * std::cos(t0), -0.5f, 0.5f * std::sin(t0)}, sideNormal(t0), {1.0f - t0 / kTau, 1}});
        m.vertices.push_back({{0.0f, 0.5f, 0.0f}, sideNormal(0.5f * (t0 + t1)), {1.0f - 0.5f * (t0 + t1) / kTau, 0}});
        m.vertices.push_back({{0.5f * std::cos(end), -0.5f, 0.5f * std::sin(end)}, sideNormal(end), {1.0f - t1 / kTau, 1}});
        addTri(m, base, base + 1, base + 2);
    }
    addCap(m, -0.5f, false, slices);
    return m;
}

MeshData makePlane() {
    MeshData m;
    glm::vec3 n(0, 1, 0);
    m.vertices = {{{-0.5f, 0, -0.5f}, n, {0, 0}}, {{0.5f, 0, -0.5f}, n, {1, 0}}, {{0.5f, 0, 0.5f}, n, {1, 1}}, {{-0.5f, 0, 0.5f}, n, {0, 1}}};
    m.indices  = {0, 3, 2, 0, 2, 1};
    return m;
}

MeshData makeTorus(float majorR = 0.35f, float minorR = 0.15f, int segments = 64, int sides = 32) {
    MeshData m;
    for (int i = 0; i <= segments; ++i) {
        float u = around(i, segments);
        for (int j = 0; j <= sides; ++j) {
            float v = around(j, sides);
            glm::vec3 n(std::cos(v) * std::cos(u), std::sin(v), std::cos(v) * std::sin(u));
            glm::vec3 p((majorR + minorR * std::cos(v)) * std::cos(u), minorR * std::sin(v),
                        (majorR + minorR * std::cos(v)) * std::sin(u));
            // Four times around the ring keeps textures roughly square.
            m.vertices.push_back({p, n, {4.0f * (1.0f - float(i) / float(segments)), 1.0f - float(j) / float(sides)}});
        }
    }
    const uint32_t row = sides + 1;
    for (int i = 0; i < segments; ++i) {
        for (int j = 0; j < sides; ++j) {
            uint32_t a = i * row + j, b = (i + 1) * row + j, c = (i + 1) * row + j + 1, d = i * row + j + 1;
            addTri(m, a, c, b);
            addTri(m, a, d, c);
        }
    }
    return m;
}

}  // namespace

void Vertex::setColor(const glm::vec4& linear) {
    const glm::vec4 c = glm::clamp(linear, 0.0f, 1.0f) * 255.0f + 0.5f;
    color = uint32_t(c.r) | uint32_t(c.g) << 8 | uint32_t(c.b) << 16 | uint32_t(c.a) << 24;
}

const char* primitiveName(PrimitiveType type) {
    static const char* names[kPrimitiveCount] = {"Cube", "Sphere", "Cylinder", "Cone", "Plane", "Torus"};
    int i = static_cast<int>(type);
    return (i >= 0 && i < kPrimitiveCount) ? names[i] : "Unknown";
}

const MeshData& primitiveMesh(PrimitiveType type) {
    static const std::array<MeshData, kPrimitiveCount> meshes = {
        makeCube(), makeSphere(), makeCylinder(), makeCone(), makePlane(), makeTorus(),
    };
    return meshes[static_cast<size_t>(type)];
}

GridMesh generateGrid(int halfExtent, float spacing) {
    GridMesh g;
    MeshData& m = g.mesh;
    const float e = float(halfExtent) * spacing;
    const glm::vec3 up(0, 1, 0);
    auto line = [&](glm::vec3 a, glm::vec3 b) {
        auto i = static_cast<uint32_t>(m.vertices.size());
        m.vertices.push_back({a, up});
        m.vertices.push_back({b, up});
        m.indices.push_back(i);
        m.indices.push_back(i + 1);
    };
    for (int i = -halfExtent; i <= halfExtent; ++i) {
        if (i == 0) continue;  // axes are drawn separately in colour
        float p = float(i) * spacing;
        line({p, 0, -e}, {p, 0, e});
        line({-e, 0, p}, {e, 0, p});
    }
    g.gridIndexCount = static_cast<uint32_t>(m.indices.size());
    line({-e, 0, 0}, {e, 0, 0});  // X axis
    line({0, 0, -e}, {0, 0, e});  // Z axis
    return g;
}
