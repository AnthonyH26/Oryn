#include "physics/Shapes.h"

#include "core/Jobs.h"
#include "physics/PhysicsWorld.h"
#include "render/MeshLibrary.h"
#include "terrain/Plants.h"

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/HeightFieldShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/RegisterTypes.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <meshoptimizer.h>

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
template <typename At>
JPH::Ref<JPH::Shape> convexHull(size_t count, At&& position, const glm::vec3& scale) {
    constexpr int           kDirections = 160;
    JPH::Array<JPH::Vec3>   points;
    std::vector<uint32_t>   used;
    for (int i = 0; i < kDirections; ++i) {
        const float     y = 1.0f - 2.0f * (static_cast<float>(i) + 0.5f) / kDirections;
        const float     r = std::sqrt(1.0f - y * y), a = 2.39996323f * static_cast<float>(i);
        const glm::vec3 d(r * std::cos(a), y, r * std::sin(a));
        uint32_t        best  = 0;
        float           bestD = -1e30f;
        for (uint32_t v = 0; v < count; ++v) {
            const float along = glm::dot(position(v), d);
            if (along > bestD) { bestD = along; best = v; }
        }
        if (std::find(used.begin(), used.end(), best) == used.end()) {
            used.push_back(best);
            points.push_back(toJolt(position(best) * scale));
        }
    }
    const float smallest = std::min({scale.x, scale.y, scale.z});
    auto        result   = JPH::ConvexHullShapeSettings(points, std::min(0.02f, 0.05f * smallest)).Create();
    return result.IsValid() ? result.Get() : nullptr;
}

// Of detailed models, no more triangles than it takes to be right within a centimetre: who walks against a bed of 100,000 touches thousands of them
// at once, which takes longer than everything else in a frame.
constexpr size_t kExactTriangles = 2000;   // up to this many stay as they are
constexpr float  kShapeError     = 0.01f;  // metres

template <typename At>
JPH::Ref<JPH::Shape> triangleMesh(size_t count, const std::vector<uint32_t>& exact, At&& position, const glm::vec3& scale) {
    std::vector<glm::vec3> points(count);
    for (size_t i = 0; i < count; ++i) points[i] = position(i) * scale;
    std::vector<uint32_t> fewer;
    if (exact.size() > 3 * kExactTriangles) {
        // Where pictures or normals meet, corners are there several times, which would keep the triangles from being joined, even if no triangle uses the others.
        std::vector<uint32_t> same(count), welded(exact.size());
        const size_t          different = meshopt_generateVertexRemap(same.data(), nullptr, count, points.data(), count, sizeof(glm::vec3));
        meshopt_remapVertexBuffer(points.data(), points.data(), count, sizeof(glm::vec3), same.data());
        points.resize(different);
        for (size_t i = 0; i < exact.size(); ++i) welded[i] = same[exact[i]];
        fewer.resize(exact.size());
        fewer.resize(meshopt_simplify(fewer.data(), welded.data(), welded.size(), &points[0].x, different, sizeof(glm::vec3), 3 * kExactTriangles, kShapeError,
                                      meshopt_SimplifyErrorAbsolute | meshopt_SimplifyPrune, nullptr));
        if (fewer.empty()) fewer = std::move(welded);  // all of it is smaller than that
    }
    const std::vector<uint32_t>& indices = fewer.empty() ? exact : fewer;
    JPH::TriangleList            triangles;
    auto at = [&](size_t i) {
        const glm::vec3& p = points[indices[i]];
        return JPH::Float3(p.x, p.y, p.z);
    };
    for (size_t i = 0; i + 2 < indices.size(); i += 3) triangles.push_back(JPH::Triangle(at(i), at(i + 1), at(i + 2)));
    auto result = JPH::MeshShapeSettings(triangles).Create();
    return result.IsValid() ? result.Get() : nullptr;
}

// The same triangles that are drawn: Jolt splits each square from (0, 0) to (1, 1), too.
constexpr int kBlock = 4;  // samples along the side of the smallest squares that Jolt keeps

// The shape from before with other heights where they have changed, or nothing if it has to be made anew.
JPH::Ref<JPH::Shape> changedField(const TerrainData& ground, const glm::vec3& s, const shapes::Ground& before) {
    constexpr int kTile = TerrainData::kTile;
    if (!before.field || before.tiles.size() != ground.heights.size() || before.spacing != ground.spacing || before.scale != s) return nullptr;
    const auto& old = static_cast<const JPH::HeightFieldShape&>(*before.field);
    glm::ivec2  from(ground.side()), to(0);
    for (size_t i = 0; i < ground.heights.size(); ++i) {
        const TerrainData::Heights &a = *before.tiles[i], &b = *ground.heights[i];
        if (&a == &b) continue;
        const glm::ivec2 first(static_cast<int>(i) % ground.tiles * kTile, static_cast<int>(i) / ground.tiles * kTile);
        for (int k = 0; k < kTile * kTile; ++k) {
            const float h = b.at[static_cast<size_t>(k)];
            if (a.at[static_cast<size_t>(k)] == h) continue;
            if (h * s.y <= old.GetMinHeightValue() || h * s.y >= old.GetMaxHeightValue()) return nullptr;
            const glm::ivec2 at = first + glm::ivec2(k % kTile, k / kTile);
            from = glm::min(from, at), to = glm::max(to, at + 1);
        }
    }
    if (from.x >= to.x) return before.field;
    // Jolt rounds the squares next to these again. With one more around them, those have not changed, and stay the same however often this happens.
    from = glm::max(from / kBlock * kBlock - kBlock, glm::ivec2(0));
    to   = glm::min((to + kBlock - 1) / kBlock * kBlock + kBlock, glm::ivec2(ground.side()));
    const glm::ivec2 size = to - from;
    if (size.x * size.y > ground.side() * ground.side() / 4) return nullptr;
    std::vector<float> heights(static_cast<size_t>(size.x) * static_cast<size_t>(size.y));
    for (int z = 0; z < size.y; ++z) for (int x = 0; x < size.x; ++x) heights[static_cast<size_t>(z * size.x + x)] = ground.height(from.x + x, from.y + z) * s.y;
    const JPH::Ref<JPH::HeightFieldShape> field = old.Clone();  // others may still look at the one before
    JPH::TempAllocatorMalloc              memory;
    field->SetHeights(static_cast<JPH::uint>(from.x), static_cast<JPH::uint>(from.y), static_cast<JPH::uint>(size.x), static_cast<JPH::uint>(size.y), heights.data(), size.x, memory);
    return field.GetPtr();
}

JPH::Ref<JPH::Shape> heightField(const TerrainData& ground, const glm::vec3& scale, shapes::Ground* before) {
    const glm::vec3 s    = glm::max(scale, glm::vec3(0.01f));
    const auto      side = static_cast<uint32_t>(ground.side());
    if (before) if (auto field = changedField(ground, s, *before)) {
        before->tiles = ground.heights;
        return before->field = field;
    }
    JPH::HeightFieldShapeSettings settings;
    settings.mSampleCount = side;
    settings.mScale       = JPH::Vec3(ground.spacing * s.x, s.y, ground.spacing * s.z);
    const float half      = static_cast<float>(side - 1) * 0.5f * ground.spacing;
    settings.mOffset      = JPH::Vec3(-half * s.x, 0.0f, -half * s.z);
    settings.mBlockSize   = kBlock;
    settings.mHeightSamples.resize(size_t(side) * side);
    jobs::parallelFor(side, 64, [&](size_t begin, size_t end) {
        constexpr size_t kTile = TerrainData::kTile;
        for (size_t z = begin; z < end; ++z) for (size_t t = 0; t < static_cast<size_t>(ground.tiles); ++t) {
            std::copy_n(&ground.heights[z / kTile * static_cast<size_t>(ground.tiles) + t]->at[z % kTile * kTile], kTile, &settings.mHeightSamples[z * side + t * kTile]);
        }
    });
    if (before) {  // what comes later has to fit, too
        constexpr float kRoom    = 8.0f;  // metres
        settings.mMinHeightValue = ground.low() - kRoom / s.y;
        settings.mMaxHeightValue = ground.high() + kRoom / s.y;
        settings.mBitsPerSample  = 8;
    } else settings.mBitsPerSample = settings.CalculateBitsPerSampleForError(0.005f);
    auto result = settings.Create();
    if (!result.IsValid()) return nullptr;
    if (before) *before = {ground.heights, ground.spacing, s, result.Get()};
    return result.Get();
}

// `half`: of the mesh, with the scale.
template <typename At>
JPH::Ref<JPH::Shape> ofMesh(size_t count, const std::vector<uint32_t>& indices, At&& position, const glm::vec3& half, const glm::vec3& s, bool moving) {
    // A hull without volume would have no inertia, which the simulation cannot handle.
    if (moving && std::min({half.x, half.y, half.z}) < 0.005f) return box(half);
    JPH::Ref<JPH::Shape> shape = moving ? convexHull(count, position, s) : triangleMesh(count, indices, position, s);
    if (shape) return shape;
    return box(half);  // degenerate geometry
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
    const MeshData& data = mesh->mesh();
    const glm::vec3 half = s * (mesh->modelId >= 0 ? MeshLibrary::get(mesh->modelId).halfExtents : glm::vec3(0.5f));
    return ofMesh(data.vertices.size(), data.indices, [&](size_t i) { return data.vertices[i].position; }, half, s, moving);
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
            if (mesh && std::min({size.x, size.y, size.z}) > 0.0101f) {
                const MeshData& data = mesh->mesh();
                shape = convexHull(data.vertices.size(), [&](size_t i) { return data.vertices[i].position; }, glm::max(scale, glm::vec3(0.01f)) * body.shapeSize);
            }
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
        case JPH::EShapeSubType::HeightField: {  // a few lines across it: there are far too many triangles
            const auto&    s    = static_cast<const JPH::HeightFieldShape&>(shape);
            const uint32_t last = s.GetSampleCount() - 1, apart = std::max(s.GetSampleCount() / 48, 4u), step = std::max(apart / 4, 1u);
            const auto     at   = [&](uint32_t x, uint32_t z) { return fromJolt(s.GetPosition(std::min(x, last), std::min(z, last))); };
            for (uint32_t a = 0; a < last + apart; a += apart) for (uint32_t b = 0; b < last; b += step) line(at(b, a), at(b + step, a)), line(at(a, b), at(a, b + step));
            return;
        }
        case JPH::EShapeSubType::StaticCompound: {  // a terrain with trunks; no more of them than can be told apart
            const auto&    s     = static_cast<const JPH::StaticCompoundShape&>(shape);
            const uint32_t parts = std::min(s.GetNumSubShapes(), 2000u);
            for (uint32_t i = 0; i < parts; ++i) {
                const auto& part = s.GetSubShape(i);
                addEdges(*part.mShape, position + rotation * (part.GetPositionCOM() + s.GetCenterOfMass()), rotation * part.GetRotation(), edges);
            }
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

shapes::Key shapes::keyOf(const MeshRenderer* mesh, const RigidBody* body, const glm::vec3& scale, Use use, const Terrain* land) {
    const uint64_t form = land ? land->ground->form ^ plants::trunkKey(*land) : 0;
    const int   model = mesh ? mesh->modelId : -1, primitive = mesh ? static_cast<int>(mesh->shape) : -1;
    if (!body || body->shape == RigidBody::Shape::Mesh) return {model, primitive, use, scale.x, scale.y, scale.z, 0, 0, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, form};
    const glm::vec3 &size = body->shapeSize, &at = body->shapeOffset;
    return {model, primitive, Use::Solid, scale.x, scale.y, scale.z, static_cast<int>(body->shape), body->shapeAxis, size.x, size.y, size.z, at.x, at.y, at.z, 0};
}

JPH::Ref<JPH::Shape> shapes::make(const MeshRenderer* mesh, const RigidBody* body, const glm::vec3& scale, Use use, const Terrain* land, Ground* before) {
    if (body && body->shape != RigidBody::Shape::Mesh) return chosenShape(mesh, *body, scale);
    if (land && use == Use::Surface) if (auto shape = heightField(*land->ground, scale, before)) {
        const std::vector<plants::Trunk> trunks = plants::trunks(*land);
        if (trunks.empty()) return shape;
        // They belong to the ground, so that tens of thousands need no bodies of their own.
        JPH::StaticCompoundShapeSettings all;
        all.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), shape);
        const glm::vec3 s = glm::max(scale, glm::vec3(0.01f));
        for (const plants::Trunk& t : trunks) {
            const float     half = std::max(t.height * s.y * 0.5f, 0.02f), radius = std::max(t.radius * std::min(s.x, s.z), 0.02f);
            const glm::vec3 at   = t.at * s + glm::vec3(0.0f, half * 0.9f, 0.0f);
            all.AddShape(toJolt(at), JPH::Quat::sIdentity(), new JPH::CylinderShape(half, radius, std::min({half, radius, 0.02f}) * 0.5f));
        }
        const auto made = all.Create();
        return made.IsValid() ? made.Get() : shape;
    }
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

shapes::Geometry shapes::geometryOf(int modelId) {
    const MeshLibrary::Asset& asset = MeshLibrary::get(modelId);
    Geometry                  g{{}, asset.data.indices, asset.halfExtents};
    g.positions.reserve(asset.data.vertices.size());
    for (const Vertex& v : asset.data.vertices) g.positions.push_back(v.position);
    return g;
}

JPH::Ref<JPH::Shape> shapes::make(const Geometry& model, const glm::vec3& scale, bool moving) {
    const glm::vec3 s = glm::max(scale, glm::vec3(0.01f));
    return ofMesh(model.positions.size(), model.indices, [&](size_t i) { return model.positions[i]; }, s * model.half, s, moving);
}
