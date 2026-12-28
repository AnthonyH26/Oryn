#include "physics/Shapes.h"

#include "physics/PhysicsWorld.h"
#include "render/MeshLibrary.h"

#include <Jolt/Core/Factory.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/RegisterTypes.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <unordered_map>

namespace {

using shapes::Edge;

JPH::Vec3 toJolt(const glm::vec3& v) { return {v.x, v.y, v.z}; }
glm::vec3 fromJolt(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }

JPH::Ref<JPH::Shape> box(const glm::vec3& half) {
    const glm::vec3 h = glm::max(half, glm::vec3(0.005f));
    return new JPH::BoxShape(toJolt(h), std::min(0.05f, 0.5f * std::min({h.x, h.y, h.z})));
}

// Convex hull of the mesh's extreme points along evenly spread directions, which bounds its complexity.
JPH::Ref<JPH::Shape> convexHull(const MeshData& mesh, const glm::vec3& scale) {
    constexpr int           kDirections = 160;
    JPH::Array<JPH::Vec3>   points;
    std::vector<uint32_t>   used;
    for (int i = 0; i < kDirections; ++i) {
        const float     y = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / kDirections;
        const float     r = std::sqrt(1.0f - y * y), a = 2.39996323f * static_cast<float>(i);
        const glm::vec3 d(r * std::cos(a), y, r * std::sin(a));
        uint32_t        best  = 0;
        float           bestD = -1e30f;
        for (uint32_t v = 0; v < mesh.vertices.size(); ++v) {
            const float along = glm::dot(mesh.vertices[v].position, d);
            if (along > bestD) { bestD = along; best = v; }
        }
        if (std::find(used.begin(), used.end(), best) == used.end()) {
            used.push_back(best);
            points.push_back(toJolt(mesh.vertices[best].position * scale));
        }
    }
    const float smallest = std::min({scale.x, scale.y, scale.z});
    auto        result   = JPH::ConvexHullShapeSettings(points, std::min(0.02f, 0.05f * smallest)).Create();
    return result.IsValid() ? result.Get() : nullptr;
}

JPH::Ref<JPH::Shape> triangleMesh(const MeshData& mesh, const glm::vec3& scale) {
    JPH::TriangleList triangles;
    auto at = [&](size_t i) {
        const glm::vec3 p = mesh.vertices[mesh.indices[i]].position * scale;
        return JPH::Float3(p.x, p.y, p.z);
    };
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3) triangles.push_back(JPH::Triangle(at(i), at(i + 1), at(i + 2)));
    auto result = JPH::MeshShapeSettings(triangles).Create();
    return result.IsValid() ? result.Get() : nullptr;
}

// Exact shapes where Jolt has them; otherwise triangles for static bodies and a convex hull for moving ones.
JPH::Ref<JPH::Shape> makeShape(const MeshRenderer* mesh, const glm::vec3& scale, bool moving) {
    const glm::vec3 s = glm::max(scale, glm::vec3(0.01f));
    if (!mesh) return box(s * 0.5f);
    if (mesh->modelId < 0) {
        const bool round = std::abs(s.x - s.z) < 1e-3f * s.x;
        switch (mesh->shape) {
            case PrimitiveType::Cube: return box(s * 0.5f);
            case PrimitiveType::Plane: {
                // A slab whose top is the visible surface, so that fast objects don't fall through.
                const float half = moving ? 0.02f : 0.1f;
                return new JPH::RotatedTranslatedShape(JPH::Vec3(0, -half, 0), JPH::Quat::sIdentity(),
                                                       box({s.x * 0.5f, half, s.z * 0.5f}));
            }
            case PrimitiveType::Sphere:
                if (round && std::abs(s.x - s.y) < 1e-3f * s.x) return new JPH::SphereShape(s.x * 0.5f);
                break;
            case PrimitiveType::Cylinder:
                if (round) return new JPH::CylinderShape(s.y * 0.5f, s.x * 0.5f, 0.1f * std::min(s.x, s.y) * 0.5f);
                break;
            default: break;
        }
    }
    // A hull without volume would have no inertia, which the simulation cannot handle.
    const glm::vec3 half = s * (mesh->modelId >= 0 ? MeshLibrary::get(mesh->modelId).halfExtents : glm::vec3(0.5f));
    if (moving && std::min({half.x, half.y, half.z}) < 0.005f) return box(half);
    JPH::Ref<JPH::Shape> shape = moving ? convexHull(mesh->mesh(), s) : triangleMesh(mesh->mesh(), s);
    if (shape) return shape;
    return box(half);  // degenerate geometry
}

// Whether a model is a character that is taller than deep. Its arms may be stretched out in the default pose.
bool isFigure(const MeshRenderer* mesh, const glm::vec3& scale) {
    if (!mesh || mesh->modelId < 0) return false;
    const MeshLibrary::Asset& asset = MeshLibrary::get(mesh->modelId);
    const glm::vec3           half  = asset.halfExtents * scale;
    return !asset.rig.joints.empty() && half.y > 1.5f * std::min(half.x, half.z);
}

// Upright, and as high as the model.
JPH::Ref<JPH::Shape> capsule(const MeshRenderer& mesh, const glm::vec3& scale) {
    const glm::vec3 half   = MeshLibrary::get(mesh.modelId).halfExtents * glm::max(scale, glm::vec3(0.01f));
    const float     radius = std::clamp(std::min(half.x, half.z), 0.15f * half.y, 0.4f * half.y);
    return new JPH::CapsuleShape(half.y - radius, radius);
}

// How large the entity is without its rotation.
glm::vec3 extentsOf(const MeshRenderer* mesh, const glm::vec3& scale) {
    const glm::vec3 s = glm::max(scale, glm::vec3(0.01f));
    if (mesh && mesh->modelId >= 0) return MeshLibrary::get(mesh->modelId).halfExtents * 2.0f * s;
    return mesh && mesh->shape == PrimitiveType::Plane ? glm::vec3(s.x, 0.02f, s.z) : s;
}

// What the entity asks for instead of the shape of its mesh.
JPH::Ref<JPH::Shape> chosenShape(const MeshRenderer* mesh, const RigidBody& body, const glm::vec3& scale) {
    using S                   = RigidBody::Shape;
    const glm::vec3 whole     = extentsOf(mesh, scale), size = glm::max(whole * body.shapeSize, glm::vec3(0.01f)), at = whole * body.shapeOffset;
    const int       axis      = std::clamp(body.shapeAxis, 0, 2);
    const float     length    = size[axis], radius = 0.5f * std::max(size[(axis + 1) % 3], size[(axis + 2) % 3]);
    JPH::Quat       turned    = JPH::Quat::sIdentity();  // capsules and cylinders stand along Y
    JPH::Ref<JPH::Shape> shape;
    switch (body.shape) {
        case S::Sphere: shape = new JPH::SphereShape(0.5f * std::max({size.x, size.y, size.z})); break;
        case S::Capsule:
            if (length > radius * 2.02f) shape = new JPH::CapsuleShape(length * 0.5f - radius, radius);
            else shape = new JPH::SphereShape(radius);
            break;
        case S::Cylinder: shape = new JPH::CylinderShape(length * 0.5f, radius, 0.05f * std::min(length, radius)); break;
        case S::Hull:
            if (mesh && std::min({size.x, size.y, size.z}) > 0.0101f) shape = convexHull(mesh->mesh(), glm::max(scale, glm::vec3(0.01f)) * body.shapeSize);
            break;
        default: break;
    }
    if (body.shape == S::Capsule || body.shape == S::Cylinder) {
        if (axis == 0) turned = JPH::Quat::sRotation(JPH::Vec3::sAxisZ(), -0.5f * JPH::JPH_PI);
        if (axis == 2) turned = JPH::Quat::sRotation(JPH::Vec3::sAxisX(), 0.5f * JPH::JPH_PI);
    }
    if (!shape) shape = box(size * 0.5f);
    if (at == glm::vec3(0.0f) && turned.IsClose(JPH::Quat::sIdentity())) return shape;
    return new JPH::RotatedTranslatedShape(toJolt(at), turned, shape);
}

void addTriangles(const JPH::Shape& shape, std::vector<glm::vec3>& corners) {
    JPH::Shape::GetTrianglesContext context;
    shape.GetTrianglesStart(context, JPH::AABox::sBiggest(), shape.GetCenterOfMass(), JPH::Quat::sIdentity(), JPH::Vec3::sReplicate(1.0f));
    constexpr int            kAtOnce = 512;
    std::vector<JPH::Float3> some(3 * kAtOnce);
    while (const int count = shape.GetTrianglesNext(context, kAtOnce, some.data())) {
        for (int i = 0; i < 3 * count; ++i) corners.push_back({some[static_cast<size_t>(i)].x, some[static_cast<size_t>(i)].y, some[static_cast<size_t>(i)].z});
    }
}

// Those of a hull or mesh where it has a corner.
void addSharpEdges(const JPH::Shape& shape, const JPH::Vec3& position, const JPH::Quat& rotation, std::vector<Edge>& edges) {
    std::vector<glm::vec3> corners;
    addTriangles(shape, corners);
    struct Hash {
        size_t operator()(const std::array<int, 3>& p) const { return static_cast<size_t>(p[0]) * 73856093u ^ static_cast<size_t>(p[1]) * 19349663u ^ static_cast<size_t>(p[2]) * 83492791u; }
    };
    struct Side {
        glm::vec3 from, to, normal;
        bool      drawn = false;
    };
    // Corners at the same place are the same, within a tenth of a millimetre.
    std::unordered_map<std::array<int, 3>, uint32_t, Hash> places;
    std::unordered_map<uint64_t, Side>                     sides;
    std::vector<uint64_t>                                  order;
    const auto place = [&](const glm::vec3& p) {
        const glm::ivec3 at(glm::round(p * 10000.0f));
        return places.try_emplace({at.x, at.y, at.z}, static_cast<uint32_t>(places.size())).first->second;
    };
    for (size_t i = 0; i + 2 < corners.size(); i += 3) {
        const glm::vec3 cross = glm::cross(corners[i + 1] - corners[i], corners[i + 2] - corners[i]);
        const float     area  = glm::length(cross);
        if (area < 1e-12f) continue;
        const glm::vec3 normal = cross / area;
        for (size_t k = 0; k < 3; ++k) {
            const glm::vec3 &a = corners[i + k], &b = corners[i + (k + 1) % 3];
            const uint32_t   x = place(a), y = place(b);
            if (x == y) continue;
            const uint64_t key = uint64_t(std::min(x, y)) << 32 | std::max(x, y);
            const auto [it, isNew] = sides.try_emplace(key, Side{a, b, normal});
            if (isNew) order.push_back(key), it->second.drawn = true;  // unless there is a neighbour in the same plane
            else it->second.drawn = glm::dot(it->second.normal, normal) < 0.9998f;
        }
    }
    const auto moved = [&](const glm::vec3& p) { return fromJolt(position + rotation * toJolt(p)); };
    for (const uint64_t key : order) if (const Side& s = sides[key]; s.drawn) edges.push_back({moved(s.from), moved(s.to)});
}

void addEdges(const JPH::Shape& shape, const JPH::Vec3& position, const JPH::Quat& rotation, std::vector<Edge>& edges) {
    const auto line = [&](const glm::vec3& a, const glm::vec3& b) { edges.push_back({fromJolt(position + rotation * toJolt(a)), fromJolt(position + rotation * toJolt(b))}); };
    // Part of a circle around `centre`, from `x` on towards `y`.
    const auto arc = [&](const glm::vec3& centre, const glm::vec3& x, const glm::vec3& y, float angle = 2.0f * glm::pi<float>()) {
        const int steps = static_cast<int>(std::ceil(angle / (2.0f * glm::pi<float>()) * 32.0f));
        glm::vec3 last  = centre + x;
        for (int i = 1; i <= steps; ++i) {
            const float     a    = angle * static_cast<float>(i) / static_cast<float>(steps);
            const glm::vec3 next = centre + x * std::cos(a) + y * std::sin(a);
            line(last, next);
            last = next;
        }
    };
    const glm::vec3 X(1, 0, 0), Y(0, 1, 0), Z(0, 0, 1);
    switch (shape.GetSubType()) {
        case JPH::EShapeSubType::RotatedTranslated: {
            const auto& s = static_cast<const JPH::RotatedTranslatedShape&>(shape);
            return addEdges(*s.GetInnerShape(), position + rotation * s.GetPosition(), rotation * s.GetRotation(), edges);
        }
        case JPH::EShapeSubType::Box: {
            const glm::vec3 h = fromJolt(static_cast<const JPH::BoxShape&>(shape).GetHalfExtent());
            for (int axis = 0; axis < 3; ++axis) for (int i = 0; i < 4; ++i) {
                glm::vec3 a = h;
                a[(axis + 1) % 3] *= i & 1 ? 1.0f : -1.0f;
                a[(axis + 2) % 3] *= i & 2 ? 1.0f : -1.0f;
                glm::vec3 b = a;
                b[axis]     = -b[axis];
                line(a, b);
            }
            return;
        }
        case JPH::EShapeSubType::Sphere: {
            const float r = static_cast<const JPH::SphereShape&>(shape).GetRadius();
            arc({}, X * r, Y * r), arc({}, X * r, Z * r), arc({}, Y * r, Z * r);
            return;
        }
        case JPH::EShapeSubType::Capsule: {
            const auto&     s = static_cast<const JPH::CapsuleShape&>(shape);
            const float     r = s.GetRadius();
            const glm::vec3 up = Y * s.GetHalfHeightOfCylinder();
            for (const float side : {1.0f, -1.0f}) {
                arc(up * side, X * r, Z * r);
                arc(up * side, X * r, Y * r * side, glm::pi<float>());
                arc(up * side, Z * r, Y * r * side, glm::pi<float>());
            }
            for (const glm::vec3& out : {X * r, X * -r, Z * r, Z * -r}) line(out + up, out - up);
            return;
        }
        case JPH::EShapeSubType::Cylinder: {
            const auto&     s = static_cast<const JPH::CylinderShape&>(shape);
            const float     r = s.GetRadius();
            const glm::vec3 up = Y * s.GetHalfHeight();
            arc(up, X * r, Z * r), arc(-up, X * r, Z * r);
            for (const glm::vec3& out : {X * r, X * -r, Z * r, Z * -r}) line(out + up, out - up);
            return;
        }
        default: addSharpEdges(shape, position, rotation, edges);
    }
}

}  // namespace

void shapes::startJolt() {
    static const bool once = [] {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
        return true;
    }();
    (void)once;
}

bool shapes::walks(const Scene& scene, entt::entity e) { return scene.has<PlayerController>(e) || scene.has<Navigator>(e); }

bool shapes::isTrigger(const Scene& scene, entt::entity e) {
    const RigidBody* body = scene.find<RigidBody>(e);
    return body && body->type == RigidBody::Type::Trigger && !walks(scene, e);
}

shapes::Use shapes::useOf(const Scene& scene, entt::entity e, const glm::vec3& scale) {
    if (!isTrigger(scene, e) && moverOf(scene, e) == entt::null) return Use::Surface;
    return walks(scene, e) && isFigure(scene.find<MeshRenderer>(e), scale) ? Use::Figure : Use::Solid;
}

shapes::Key shapes::keyOf(const MeshRenderer* mesh, const RigidBody* body, const glm::vec3& scale, Use use) {
    const int   model = mesh ? mesh->modelId : -1, primitive = mesh ? static_cast<int>(mesh->shape) : -1;
    if (!body || body->shape == RigidBody::Shape::Mesh) return {model, primitive, use, scale.x, scale.y, scale.z, 0, 0, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f};
    const glm::vec3 &size = body->shapeSize, &at = body->shapeOffset;
    return {model, primitive, Use::Solid, scale.x, scale.y, scale.z, static_cast<int>(body->shape), body->shapeAxis, size.x, size.y, size.z, at.x, at.y, at.z};
}

JPH::Ref<JPH::Shape> shapes::make(const MeshRenderer* mesh, const RigidBody* body, const glm::vec3& scale, Use use) {
    if (body && body->shape != RigidBody::Shape::Mesh) return chosenShape(mesh, *body, scale);
    return use == Use::Figure ? capsule(*mesh, scale) : makeShape(mesh, scale, use == Use::Solid);
}

std::vector<shapes::Edge> shapes::edgesOf(const JPH::Shape& shape) {
    std::vector<Edge> edges;
    addEdges(shape, JPH::Vec3::sZero(), JPH::Quat::sIdentity(), edges);
    return edges;
}

std::vector<glm::vec3> shapes::trianglesOf(const JPH::Shape& shape) {
    std::vector<glm::vec3> corners;
    addTriangles(shape, corners);
    return corners;
}
