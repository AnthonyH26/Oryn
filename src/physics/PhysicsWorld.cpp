#include "physics/PhysicsWorld.h"

#include "core/Jobs.h"
#include "physics/Character.h"
#include "render/MeshLibrary.h"
#include "scene/Scene.h"

#include <Jolt/Jolt.h>  // must come before other Jolt headers

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <mutex>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace {

constexpr float kStep     = 1.0f / 60.0f;
constexpr int   kMaxSteps = 5;  // per frame; slower than real time beyond this
constexpr auto  kMaxCatchUp = std::chrono::milliseconds(8);  // no further step in this frame after this time

constexpr JPH::ObjectLayer     kStaticLayer = 0, kMovingLayer = 1, kTriggerLayer = 2;
constexpr JPH::BroadPhaseLayer kStaticBroad(0), kMovingBroad(1);

void initJolt() {
    static const bool once = [] {
        JPH::RegisterDefaultAllocator();
        JPH::Factory::sInstance = new JPH::Factory();
        JPH::RegisterTypes();
        return true;
    }();
    (void)once;
}

JPH::Vec3 toJolt(const glm::vec3& v) { return {v.x, v.y, v.z}; }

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

struct Pose {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

// The entity whose moving body `e` belongs to; null if it does not move. Everything beneath a moving body is part of
// that body, except for players, which always have their own.
entt::entity moverOf(const Scene& scene, entt::entity e) {
    entt::entity mover = entt::null;
    for (; e != entt::null; e = scene.parent(e)) {
        if (scene.has<PlayerController>(e)) return e;
        const RigidBody* body = scene.find<RigidBody>(e);
        if (body && body->type == RigidBody::Type::Dynamic) mover = e;
    }
    return mover;
}

// Contacts are found on many threads at once. They are only written down there, and sorted out after the step.
class ContactRecorder final : public JPH::ContactListener {
public:
    struct Added {
        uint32_t  a, b;  // bodies
        glm::vec3 point, normal;
        float     speed;
    };
    struct Removed {
        uint32_t a, b;
    };

    void OnContactAdded(const JPH::Body& x, const JPH::Body& y, const JPH::ContactManifold& m, JPH::ContactSettings&) override {
        const JPH::RVec3 p      = m.mRelativeContactPointsOn1.empty() ? x.GetCenterOfMassPosition() : m.GetWorldSpaceContactPointOn1(0);
        const JPH::Vec3  n      = m.mWorldSpaceNormal;
        const float      speed  = (x.GetPointVelocity(p) - y.GetPointVelocity(p)).Dot(n);
        Shard&           s      = shard();
        const std::lock_guard lock(s.mutex);
        s.added.push_back({x.GetID().GetIndexAndSequenceNumber(), y.GetID().GetIndexAndSequenceNumber(),
                           {static_cast<float>(p.GetX()), static_cast<float>(p.GetY()), static_cast<float>(p.GetZ())}, {n.GetX(), n.GetY(), n.GetZ()}, std::max(speed, 0.0f)});
    }
    void OnContactRemoved(const JPH::SubShapeIDPair& pair) override {
        Shard&                s = shard();
        const std::lock_guard lock(s.mutex);
        s.removed.push_back({pair.GetBody1ID().GetIndexAndSequenceNumber(), pair.GetBody2ID().GetIndexAndSequenceNumber()});
    }

    // By characters, which find out themselves what they touch.
    void add(const Added& a) { shards_[0].added.push_back(a); }
    void remove(const Removed& r) { shards_[0].removed.push_back(r); }

    void take(std::vector<Added>& added, std::vector<Removed>& removed) {
        added.clear();
        removed.clear();
        for (Shard& s : shards_) {
            added.insert(added.end(), s.added.begin(), s.added.end());
            removed.insert(removed.end(), s.removed.begin(), s.removed.end());
            s.added.clear();
            s.removed.clear();
        }
    }

private:
    struct Shard {
        std::mutex           mutex;
        std::vector<Added>   added;
        std::vector<Removed> removed;
    };
    Shard& shard() {
        static std::atomic<size_t> next{0};
        thread_local const size_t  mine = next++;
        return shards_[mine % shards_.size()];
    }
    std::array<Shard, 32> shards_;
};

// Rays pass through trigger areas.
class SolidFilter final : public JPH::BodyFilter {
public:
    explicit SolidFilter(JPH::BodyID ignored) : ignored_(ignored) {}
    bool ShouldCollide(const JPH::BodyID& id) const override { return id != ignored_; }
    bool ShouldCollideLocked(const JPH::Body& body) const override { return !body.IsSensor(); }

private:
    JPH::BodyID ignored_;
};

enum class ShapeKind { Surface, Solid, Figure };
using ShapeKey = std::tuple<int, int, ShapeKind, float, float, float>;  // model, primitive, scale

ShapeKey keyOf(const MeshRenderer* mesh, const glm::vec3& scale, ShapeKind kind) {
    return {mesh ? mesh->modelId : -1, mesh ? static_cast<int>(mesh->shape) : -1, kind, scale.x, scale.y, scale.z};
}

glm::vec3 fromJolt(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
JPH::RVec3 toJoltPosition(const glm::vec3& v) { return JPH::RVec3(v.x, v.y, v.z); }
JPH::Quat toJolt(const glm::quat& q) { return {q.x, q.y, q.z, q.w}; }

// Whether the entity moves with a bone.
bool onBone(const Scene& scene, entt::entity e) {
    for (; e != entt::null; e = scene.parent(e)) if (scene.has<BoneAttachment>(e)) return true;
    return false;
}

bool isTrigger(const Scene& scene, entt::entity e) {
    const RigidBody* body = scene.find<RigidBody>(e);
    return body && body->type == RigidBody::Type::Trigger && !scene.has<PlayerController>(e);
}

}  // namespace

struct PhysicsWorld::Impl {
    struct Body {
        entt::entity entity = entt::null;  // null: removed, to be cleared away before the next step
        JPH::BodyID  id;
        Pose         previous, current;
        bool         moved = false;  // since the transform was last written
        glm::vec3    written{0.0f};  // position in the world, then

        std::unique_ptr<Character> character;  // of players; the body only follows it

        // Root motion that is still to be done.
        glm::vec3 by{0.0f};
        float     turn   = 0.0f;
        bool      pushed = false, wasPushed = false;

        bool           child = false, carried = false;  // has a parent; which moves
        WorldTransform parent;                          // unless carried
    };
    struct Entry {
        JPH::BodyID id;
        size_t      moving = SIZE_MAX;  // index in `moving`
    };
    struct Kept {  // of a body that is made again
        Pose      previous, current;
        JPH::Vec3 velocity, angular;
        bool      pose = false;  // still valid
        std::optional<Character::State> character;
    };
    // Everything that has to be replaced when the scene outgrows it.
    struct System {
        std::unique_ptr<JPH::TempAllocator> tempAllocator;  // memory for one step, made to fit the number of bodies
        JPH::PhysicsSystem                  physics;
    };
    // Two entities that touch. Several parts of them can do so at once.
    struct Pair {
        int      parts   = 0;
        EntityId a = 0, b = 0;
        uint32_t bodyA = JPH::BodyID::cInvalidBodyID, bodyB = JPH::BodyID::cInvalidBodyID;
        bool     trigger = false, resting = false;
        int      awake   = 0;  // steps since a resting pair woke up
    };

    JPH::BroadPhaseLayerInterfaceTable      broadPhaseLayers{3, 2};
    JPH::ObjectLayerPairFilterTable         layerPairs{3};
    JPH::ObjectVsBroadPhaseLayerFilterTable layerVsBroad{broadPhaseLayers, 2, (setupLayers(), layerPairs), 3};
    JPH::JobSystemThreadPool                jobs{JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers,
                                  std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 64)};
    ContactRecorder                         recorder;
    std::unique_ptr<System>                 system;
    size_t                                  capacity = 0;  // bodies

    std::vector<Body>                       moving;
    std::unordered_map<entt::entity, Entry> bodies;
    std::vector<entt::entity>               triggers;  // that are beneath a moving body
    std::map<ShapeKey, JPH::Ref<JPH::Shape>> shapes;
    bool                                    gaps = false;  // in `moving`
    std::vector<size_t>                     carried;       // in `moving`, parents first
    bool                                    carriedChanged = true;

    std::unordered_map<uint32_t, EntityId>  owners;   // of bodies
    std::vector<uint32_t>                   expired;  // removed bodies, whose contacts still have to be reported as ended
    std::unordered_map<uint64_t, Pair>      pairs;
    std::vector<uint64_t>                   resting;
    std::unordered_map<uint64_t, int>       outdated;  // parts of contacts of a replaced system
    std::vector<ContactRecorder::Added>     added;
    std::vector<ContactRecorder::Removed>   removed;
    std::vector<Contact>                    contacts;

    float gravity     = 9.81f;
    bool  floor       = true;
    float accumulator = 0.0f;
    bool  jumpQueued  = false;

    void setupLayers() {
        broadPhaseLayers.MapObjectToBroadPhaseLayer(kStaticLayer, kStaticBroad);
        broadPhaseLayers.MapObjectToBroadPhaseLayer(kMovingLayer, kMovingBroad);
        broadPhaseLayers.MapObjectToBroadPhaseLayer(kTriggerLayer, kMovingBroad);
        layerPairs.EnableCollision(kStaticLayer, kMovingLayer);
        layerPairs.EnableCollision(kMovingLayer, kMovingLayer);
        layerPairs.EnableCollision(kTriggerLayer, kMovingLayer);
    }

    JPH::BodyInterface&       interface() { return system->physics.GetBodyInterface(); }
    const JPH::BodyInterface& interface() const { return system->physics.GetBodyInterface(); }

    void createSystem(size_t count) {
        capacity                = std::max<size_t>(count, 1024);
        const auto maxBodies    = static_cast<JPH::uint>(capacity);
        system                  = std::make_unique<System>();
        // Running out of it is allowed, but slow.
        system->tempAllocator = std::make_unique<JPH::TempAllocatorImplWithMallocFallback>(static_cast<JPH::uint>(std::min<size_t>(8 + maxBodies / 128, 256)) << 20);
        system->physics.Init(maxBodies, 0, std::max(maxBodies * 8, 16384u), std::max(maxBodies * 4, 8192u), broadPhaseLayers, layerVsBroad, layerPairs);
        system->physics.SetGravity(JPH::Vec3(0, -gravity, 0));
        system->physics.SetContactListener(&recorder);
        if (!floor) return;
        JPH::BodyCreationSettings ground(new JPH::BoxShape(JPH::Vec3(1000, 1, 1000)), JPH::RVec3(0, -1, 0), JPH::Quat::sIdentity(), JPH::EMotionType::Static, kStaticLayer);
        ground.mFriction = 0.6f;
        owners[interface().CreateAndAddBody(ground, JPH::EActivation::DontActivate).GetIndexAndSequenceNumber()] = 0;
    }

    // One after the other, as they get in each other's way; the result must not depend on which one is faster.
    void drivePlayer(const PlayerController& p, Body& b, const CharacterInput& input, int steps) {
        std::optional<glm::vec3> by;
        float                    turn = 0.0f;
        if (b.pushed) std::tie(by, turn) = share(b, steps);
        Character& c = *b.character;
        c.step(p, input, by, turn, gravity, kStep, *system->tempAllocator);
        const uint32_t id = b.id.GetIndexAndSequenceNumber();
        for (const Character::Touch& t : c.began()) recorder.add({id, t.body.GetIndexAndSequenceNumber(), t.point, t.normal, t.speed});
        for (const JPH::BodyID other : c.ended()) recorder.remove({id, other.GetIndexAndSequenceNumber()});
    }

    // The root motion of one step, if `steps` are left in this frame.
    static std::pair<glm::vec3, float> share(Body& b, int steps) {
        const float     part = 1.0f / static_cast<float>(std::max(steps, 1)), turn = b.turn * part;
        const glm::vec3 by   = b.by * part;
        b.by -= by;
        b.turn -= turn;
        if (steps <= 1) b.by = glm::vec3(0.0f), b.turn = 0.0f, b.pushed = false;
        return {by, turn};
    }

    void rotate(const Body& b, float angle) {
        if (std::abs(angle) > 1e-6f) interface().SetRotation(b.id, (JPH::Quat::sRotation(JPH::Vec3::sAxisY(), angle) * interface().GetRotation(b.id)).Normalized(), JPH::EActivation::Activate);
    }

    // Part of the root motion, if `steps` are left in this frame. False if there is none.
    bool drivePushed(Body& b, int steps) {
        if (!b.pushed) {
            // Clips end at their own speed; without this, the body would slide on.
            if (b.wasPushed) interface().SetLinearVelocity(b.id, JPH::Vec3(0, interface().GetLinearVelocity(b.id).GetY(), 0));
            b.wasPushed = false;
            return false;
        }
        const auto [by, turn] = share(b, steps);
        interface().SetLinearAndAngularVelocity(b.id, JPH::Vec3(by.x / kStep, interface().GetLinearVelocity(b.id).GetY(), by.z / kStep), JPH::Vec3::sZero());
        rotate(b, turn);
        b.wasPushed = true;
        return true;
    }

    bool onGround(const Body& b) const {
        if (b.character) return b.character->state().grounded;
        JPH::RVec3 center;
        float      halfHeight = 0.0f;
        {
            JPH::BodyLockRead lock(system->physics.GetBodyLockInterface(), b.id);
            if (!lock.Succeeded()) return false;
            const JPH::AABox bounds = lock.GetBody().GetWorldSpaceBounds();
            center                  = JPH::RVec3(bounds.GetCenter());
            halfHeight              = bounds.GetExtent().GetY();
        }
        const JPH::RRayCast ray(center, JPH::Vec3(0, -(halfHeight + 0.1f), 0));
        JPH::RayCastResult  hit;
        return system->physics.GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, SolidFilter(b.id));
    }

    // Of a player, or null.
    Character* characterOf(const Scene& scene, entt::entity e) const {
        const auto it = bodies.find(moverOf(scene, e));
        return it == bodies.end() || it->second.moving == SIZE_MAX ? nullptr : moving[it->second.moving].character.get();
    }

    Pose poseOf(const Body& b) {
        if (b.character) return {b.character->shownPosition(), b.character->rotation()};
        return poseOf(b.id);
    }
    Pose poseOf(JPH::BodyID id) {
        JPH::RVec3 p;
        JPH::Quat  q;
        system->physics.GetBodyInterfaceNoLock().GetPositionAndRotation(id, p, q);
        return {{static_cast<float>(p.GetX()), static_cast<float>(p.GetY()), static_cast<float>(p.GetZ())},
                {q.GetW(), q.GetX(), q.GetY(), q.GetZ()}};
    }

    void build(const Scene& scene, std::span<const entt::entity> entities, const std::unordered_map<entt::entity, Kept>& kept);
    void removeBody(entt::entity e, std::unordered_map<entt::entity, Kept>* kept);
    void clearGaps();
    void follow(const Scene& scene);
    void sortContacts(const Scene& scene);

    // The moving body that the entity belongs to, or an invalid id.
    JPH::BodyID bodyOf(const Scene& scene, entt::entity e) const {
        const auto it = bodies.find(moverOf(scene, e));
        return it == bodies.end() ? JPH::BodyID() : it->second.id;
    }
};

// Makes the bodies of these entities, which are in scene order, so that every run of a scene gives the same result.
void PhysicsWorld::Impl::build(const Scene& scene, std::span<const entt::entity> entities, const std::unordered_map<entt::entity, Kept>& kept) {
    struct Item {
        entt::entity                entity, mover;
        bool                        trigger;
        WorldTransform              world;
        const JPH::Ref<JPH::Shape>* shape;
    };
    struct ShapeJob {
        const MeshRenderer*   mesh;
        glm::vec3             scale;
        ShapeKind             kind;
        JPH::Ref<JPH::Shape>* out;
    };
    if (shapes.size() > 8192) std::erase_if(shapes, [](const auto& s) { return s.second->GetRefCount() == 1; });  // no longer used
    std::vector<Item>                                     items;
    std::unordered_map<entt::entity, std::vector<size_t>> parts;  // items that belong to the body of another entity
    std::vector<ShapeJob>                                 missing;
    for (const entt::entity e : entities) {
        if (!scene.has<RigidBody>(e) && !scene.has<PlayerController>(e)) continue;
        const MeshRenderer*  mesh    = scene.find<MeshRenderer>(e);
        const bool           trigger = isTrigger(scene, e);
        const entt::entity   mover   = trigger ? entt::entity{entt::null} : moverOf(scene, e);
        const bool           solid   = trigger || mover != entt::null;  // not just a surface
        const WorldTransform world   = scene.world(e);
        const ShapeKind      kind    = !solid ? ShapeKind::Surface : scene.has<PlayerController>(e) && isFigure(mesh, world.scale) ? ShapeKind::Figure : ShapeKind::Solid;
        const auto [it, isNew]       = shapes.try_emplace(keyOf(mesh, world.scale, kind));
        if (isNew) missing.push_back({mesh, world.scale, kind, &it->second});
        if (mover != entt::null && mover != e) parts[mover].push_back(items.size());
        items.push_back({e, mover, trigger, world, &it->second});
    }
    // Collision shapes take a while to make, so each different one is made once, on all cores.
    ::jobs::parallelFor(missing.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            const ShapeJob& job = missing[i];
            *job.out            = job.kind == ShapeKind::Figure ? capsule(*job.mesh, job.scale) : makeShape(job.mesh, job.scale, job.kind == ShapeKind::Solid);
        }
    });

    JPH::BodyInterface&      interface = this->interface();
    std::vector<JPH::BodyID> made[2];  // static, moving
    std::vector<size_t>      characters;
    for (const Item& item : items) {
        const entt::entity e = item.entity;
        if (item.mover != entt::null && item.mover != e) continue;  // part of another body
        const RigidBody* component = scene.find<RigidBody>(e);
        const bool       player    = scene.has<PlayerController>(e);
        const RigidBody  body      = component ? *component : RigidBody{};
        const bool       dynamic   = item.mover == e;
        const auto       before    = kept.find(e);
        Pose             pose{item.world.position, item.world.rotation}, previous = pose;
        if (before != kept.end() && before->second.pose) {
            pose     = before->second.current;
            previous = before->second.previous;
        }

        JPH::Ref<JPH::Shape>         shape = *item.shape;
        float                        mass  = body.mass;
        std::vector<Character::Part> worn;
        if (const auto attached = parts.find(e); attached != parts.end()) {
            const WorldTransform             frame(item.world.position, item.world.rotation, glm::vec3(1.0f));
            JPH::StaticCompoundShapeSettings compound;
            compound.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), shape);
            for (const size_t i : attached->second) {
                const WorldTransform at = frame.toLocal(items[i].world);
                if (player) worn.push_back({toJolt(at.position), toJolt(at.rotation), *items[i].shape});
                compound.AddShape(toJolt(at.position), toJolt(at.rotation), *items[i].shape);
                const RigidBody* part = scene.find<RigidBody>(items[i].entity);
                if (part->type == RigidBody::Type::Dynamic) mass += part->mass;
            }
            if (player) {}  // puts them together itself
            else if (auto result = compound.Create(); result.IsValid()) shape = result.Get();
        }

        const entt::entity parent  = scene.parent(e);
        const bool         follows = parent != entt::null && moverOf(scene, parent) != entt::null;
        auto               add     = [&](JPH::BodyID id) -> Body& {
            bodies[e]    = {id, moving.size()};
            Body& b      = moving.emplace_back();
            b.entity     = e;
            b.id         = id;
            b.previous   = previous;
            b.current    = pose;
            b.written    = item.world.position;
            b.moved      = before != kept.end();
            b.child      = parent != entt::null;
            b.carried    = follows;
            if (b.child) b.parent = scene.frame(e);
            carriedChanged |= follows;
            return b;
        };
        if (player) {
            const Character::State state = before != kept.end() && before->second.character ? *before->second.character : Character::State{};
            auto character = std::make_unique<Character>(system->physics, kMovingLayer, kTriggerLayer, Character::Shape{shape, std::move(worn)}, mass,
                                                         pose.position - glm::vec3(0.0f, state.step, 0.0f), pose.rotation, state);
            const JPH::BodyID id = character->id();
            if (id.IsInvalid()) continue;
            owners[id.GetIndexAndSequenceNumber()] = scene.id(e);
            characters.push_back(moving.size());
            add(id).character = std::move(character);
            continue;
        }

        JPH::BodyCreationSettings s(shape, toJoltPosition(pose.position), toJolt(pose.rotation),
                                    dynamic ? JPH::EMotionType::Dynamic : item.trigger ? JPH::EMotionType::Kinematic : JPH::EMotionType::Static,
                                    dynamic ? kMovingLayer : item.trigger ? kTriggerLayer : kStaticLayer);
        s.mFriction    = body.friction;
        s.mRestitution = body.bounciness;
        s.mIsSensor    = item.trigger;
        if (dynamic) {
            s.mOverrideMassProperties       = JPH::EOverrideMassProperties::CalculateInertia;
            s.mMassPropertiesOverride.mMass = std::max(mass, 0.01f);
            s.mMotionQuality                = JPH::EMotionQuality::LinearCast;  // no tunnelling at high speed
            if (before != kept.end()) {
                s.mLinearVelocity  = before->second.velocity;
                s.mAngularVelocity = before->second.angular;
            }
        }
        const JPH::Body* created = interface.CreateBody(s);
        if (!created) continue;
        const JPH::BodyID id = created->GetID();
        made[dynamic || item.trigger].push_back(id);
        owners[id.GetIndexAndSequenceNumber()] = scene.id(e);
        bodies[e] = {id, SIZE_MAX};
        if (item.trigger && (follows || onBone(scene, e))) triggers.push_back(e);
        if (dynamic) add(id);
    }
    for (const bool active : {false, true}) {  // together, which is much faster than one by one
        std::vector<JPH::BodyID> ids = made[active];  // gets reordered
        if (ids.empty()) continue;
        const auto prepared = interface.AddBodiesPrepare(ids.data(), static_cast<int>(ids.size()));
        interface.AddBodiesFinalize(ids.data(), static_cast<int>(ids.size()), prepared, active ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
    }
    for (const size_t i : characters) moving[i].character->settle(*system->tempAllocator);
}

void PhysicsWorld::Impl::removeBody(entt::entity e, std::unordered_map<entt::entity, Kept>* kept) {
    const auto it = bodies.find(e);
    if (it == bodies.end()) return;
    const Entry entry = it->second;
    bodies.erase(it);
    std::unique_ptr<Character> character;
    if (entry.moving != SIZE_MAX) {
        Body& b   = moving[entry.moving];
        character = std::move(b.character);
        if (kept) {
            Kept& k = (*kept)[e];
            k       = {b.previous, b.current, JPH::Vec3::sZero(), JPH::Vec3::sZero(), true};
            if (character) k.character = character->state();
            else interface().GetLinearAndAngularVelocity(entry.id, k.velocity, k.angular);
        }
        b.entity       = entt::null;
        gaps           = true;
        carriedChanged = true;
    }
    std::erase(triggers, e);
    // What rested on it has to fall.
    JPH::AABox around;
    {
        JPH::BodyLockRead lock(system->physics.GetBodyLockInterface(), entry.id);
        if (lock.Succeeded()) around = lock.GetBody().GetWorldSpaceBounds();
    }
    if (character) {
        for (const JPH::BodyID other : character->touching()) recorder.remove({entry.id.GetIndexAndSequenceNumber(), other.GetIndexAndSequenceNumber()});
        character.reset();  // removes the body
    } else {
        interface().RemoveBody(entry.id);
        interface().DestroyBody(entry.id);
    }
    expired.push_back(entry.id.GetIndexAndSequenceNumber());
    if (around.IsValid()) {
        around.ExpandBy(JPH::Vec3::sReplicate(0.05f));
        interface().ActivateBodiesInAABox(around, {}, {});
    }
}

void PhysicsWorld::Impl::clearGaps() {
    if (!gaps) return;
    gaps           = false;
    carriedChanged = true;
    std::erase_if(moving, [](const Body& b) { return b.entity == entt::null; });
    for (size_t i = 0; i < moving.size(); ++i) bodies[moving[i].entity].moving = i;
}

// Moves the trigger areas that are attached to something that moves.
void PhysicsWorld::Impl::follow(const Scene& scene) {
    for (const entt::entity e : triggers) {
        const WorldTransform w = scene.world(e);
        interface().SetPositionAndRotation(bodies.at(e).id, toJoltPosition(w.position), toJolt(w.rotation), JPH::EActivation::DontActivate);
    }
}

// From the contacts of single parts to those of entities.
void PhysicsWorld::Impl::sortContacts(const Scene& scene) {
    recorder.take(added, removed);
    const size_t first = contacts.size();
    auto         owner = [&](uint32_t body) { const auto it = owners.find(body); return it == owners.end() ? EntityId{0} : it->second; };
    auto         key   = [](EntityId a, EntityId b) { return uint64_t(std::min(a, b)) << 32 | std::max(a, b); };
    auto         end   = [&](std::unordered_map<uint64_t, Pair>::iterator it) {
        const Pair& p = it->second;
        contacts.push_back({false, p.trigger, p.a, p.b});
        pairs.erase(it);
    };

    // Of several parts that touch at once, always the same one is reported.
    std::sort(added.begin(), added.end(), [](const auto& x, const auto& y) {
        return std::tie(x.a, x.b, y.speed, x.point.x, x.point.y, x.point.z) < std::tie(y.a, y.b, x.speed, y.point.x, y.point.y, y.point.z);
    });
    for (ContactRecorder::Added& c : added) {
        EntityId a = owner(c.a), b = owner(c.b);
        if (a == b) continue;
        const entt::entity ea = a ? scene.findById(a) : entt::entity{entt::null}, eb = b ? scene.findById(b) : entt::entity{entt::null};
        const bool triggerA = ea != entt::null && isTrigger(scene, ea), trigger = triggerA || (eb != entt::null && isTrigger(scene, eb));
        if (trigger && !triggerA) {
            std::swap(a, b);
            std::swap(c.a, c.b);
            c.normal = -c.normal;
        }
        // An area that is attached to something doesn't notice that.
        if (trigger && ea != entt::null && eb != entt::null && scene.isWithin(triggerA ? ea : eb, triggerA ? eb : ea)) continue;
        Pair& p = pairs[key(a, b)];
        if (p.parts == 0 && !p.resting) contacts.push_back({true, trigger, a, b, c.point, c.normal, c.speed});
        ++p.parts;
        p.resting = false;
        p.trigger = trigger;
        p.a       = a;
        p.b       = b;
        p.bodyA   = c.a;
        p.bodyB   = c.b;
    }

    // Bodies that fall asleep are reported as if they no longer touched.
    const JPH::BodyInterface& state  = system->physics.GetBodyInterfaceNoLock();
    auto                      asleep = [&](uint32_t body) {
        const JPH::BodyID id(body);
        return !id.IsInvalid() && state.IsAdded(id) && !state.IsActive(id);
    };
    auto subtract = [&](uint64_t k, int parts) {
        const auto it = pairs.find(k);
        if (it == pairs.end()) return;
        Pair& p = it->second;
        p.parts = std::max(p.parts - parts, 0);
        if (p.parts > 0) return;
        if (asleep(p.bodyA) && asleep(p.bodyB)) {
            p.resting = true;
            p.awake   = 0;
            resting.push_back(k);
        } else end(it);
    };
    for (const ContactRecorder::Removed& c : removed) subtract(key(owner(c.a), owner(c.b)), 1);
    for (const auto& [k, parts] : outdated) subtract(k, parts);
    outdated.clear();
    std::erase_if(resting, [&](uint64_t k) {
        const auto it = pairs.find(k);
        if (it == pairs.end() || !it->second.resting) return true;
        if (asleep(it->second.bodyA) && asleep(it->second.bodyB)) {
            it->second.awake = 0;
            return false;
        }
        if (++it->second.awake < 3) return false;  // it takes a moment until contacts are found again
        end(it);
        return true;
    });
    for (const uint32_t body : expired) owners.erase(body);
    expired.clear();
    std::sort(contacts.begin() + static_cast<std::ptrdiff_t>(first), contacts.end(),
              [](const Contact& x, const Contact& y) { return std::tie(x.begins, x.a, x.b) < std::tie(y.begins, y.a, y.b); });
}

PhysicsWorld::PhysicsWorld(const Scene& scene) {
    initJolt();
    impl_     = std::make_unique<Impl>();
    Impl& w   = *impl_;
    w.gravity = scene.environment.gravity;
    w.floor   = scene.environment.groundCollision;
    w.createSystem(scene.entities().size() + 1);
    w.build(scene, scene.entities(), {});
    w.system->physics.OptimizeBroadPhase();
}

PhysicsWorld::~PhysicsWorld() = default;

const std::vector<Contact>& PhysicsWorld::contacts() const { return impl_->contacts; }

void PhysicsWorld::refresh(const Scene& scene, entt::entity e) {
    Impl&              w       = *impl_;
    const entt::entity parent  = scene.parent(e);
    const entt::entity carrier = parent == entt::null ? entt::entity{entt::null} : moverOf(scene, parent);
    const auto         region  = scene.subtree(carrier == entt::null ? e : carrier);
    std::unordered_map<entt::entity, Impl::Kept> kept;
    for (const entt::entity x : region) w.removeBody(x, &kept);
    // The transforms are a fraction of a step behind the bodies. Those that did not change go on exactly where they were.
    for (auto& [x, k] : kept) k.pose = !scene.isWithin(x, e);

    if (w.bodies.size() + region.size() + 1 <= w.capacity) return w.build(scene, region, kept);
    // No room: replace everything by something larger.
    std::vector<entt::entity> all;
    for (const auto& [x, entry] : w.bodies) all.push_back(x);
    for (const entt::entity x : all) w.removeBody(x, &kept);
    w.clearGaps();
    // The numbers of bodies start again, so nothing may refer to old ones.
    for (auto& [k, pair] : w.pairs) {
        if (pair.parts > 0) w.outdated[k] = pair.parts;
        pair.bodyA = pair.bodyB = JPH::BodyID::cInvalidBodyID;
    }
    w.owners.clear();
    w.expired.clear();
    w.recorder.take(w.added, w.removed);
    w.createSystem(scene.entities().size() * 2);
    w.build(scene, scene.entities(), kept);
    w.system->physics.OptimizeBroadPhase();
}

void PhysicsWorld::moved(const Scene& scene, entt::entity e) {
    Impl&              w     = *impl_;
    const entt::entity mover = moverOf(scene, e);
    if (mover != entt::null && mover != e) return refresh(scene, e);  // another place within a body
    for (const entt::entity x : scene.subtree(e)) {
        const auto it = w.bodies.find(x);
        if (it == w.bodies.end()) continue;
        const WorldTransform now = scene.world(x);
        if (it->second.moving != SIZE_MAX && w.moving[it->second.moving].character) {
            Impl::Body& b = w.moving[it->second.moving];
            // What is shown is a fraction of a step behind, which must not hold up a player that is only turned.
            const bool stays = glm::distance(now.position, b.written) < 1e-4f;
            b.character->place(stays ? b.character->shownPosition() : now.position, now.rotation);
            b.current.rotation = b.previous.rotation = now.rotation;
            if (!stays) b.previous.position = b.current.position = b.written = now.position;
            if (b.child) b.parent = scene.frame(x);
            continue;
        }
        w.interface().SetPositionAndRotation(it->second.id, toJoltPosition(now.position), toJolt(now.rotation), JPH::EActivation::Activate);
        if (it->second.moving == SIZE_MAX) continue;
        Impl::Body& b = w.moving[it->second.moving];
        b.previous = b.current = {now.position, now.rotation};
        if (b.child) b.parent = scene.frame(x);
    }
}

entt::entity PhysicsWorld::remove(const Scene& scene, entt::entity e) {
    for (const entt::entity x : scene.subtree(e)) impl_->removeBody(x, nullptr);
    const entt::entity parent = scene.parent(e);
    return parent == entt::null ? parent : moverOf(scene, parent);
}

glm::vec3 PhysicsWorld::velocity(const Scene& scene, entt::entity e) const {
    if (const Character* c = impl_->characterOf(scene, e)) return c->state().velocity;
    const JPH::BodyID id = impl_->bodyOf(scene, e);
    return id.IsInvalid() ? glm::vec3(0.0f) : fromJolt(impl_->interface().GetLinearVelocity(id));
}

glm::vec3 PhysicsWorld::angularVelocity(const Scene& scene, entt::entity e) const {
    if (impl_->characterOf(scene, e)) return glm::vec3(0.0f);  // players stay upright
    const JPH::BodyID id = impl_->bodyOf(scene, e);
    return id.IsInvalid() ? glm::vec3(0.0f) : fromJolt(impl_->interface().GetAngularVelocity(id));
}

void PhysicsWorld::setVelocity(const Scene& scene, entt::entity e, const glm::vec3& v) {
    if (Character* c = impl_->characterOf(scene, e)) {
        c->state().velocity = v;
        return;
    }
    if (const JPH::BodyID id = impl_->bodyOf(scene, e); !id.IsInvalid()) impl_->interface().SetLinearVelocity(id, toJolt(v));
}

void PhysicsWorld::setAngularVelocity(const Scene& scene, entt::entity e, const glm::vec3& v) {
    if (impl_->characterOf(scene, e)) return;
    if (const JPH::BodyID id = impl_->bodyOf(scene, e); !id.IsInvalid()) impl_->interface().SetAngularVelocity(id, toJolt(v));
}

void PhysicsWorld::applyImpulse(const Scene& scene, entt::entity e, const glm::vec3& impulse, const std::optional<glm::vec3>& point) {
    if (Character* c = impl_->characterOf(scene, e)) {
        c->state().velocity += impulse / c->mass();
        return;
    }
    const JPH::BodyID id = impl_->bodyOf(scene, e);
    if (id.IsInvalid()) return;
    if (point) impl_->interface().AddImpulse(id, toJolt(impulse), toJoltPosition(*point));
    else impl_->interface().AddImpulse(id, toJolt(impulse));
}

bool PhysicsWorld::grounded(const Scene& scene, entt::entity e) const {
    const auto it = impl_->bodies.find(moverOf(scene, e));
    return it == impl_->bodies.end() || it->second.moving == SIZE_MAX || impl_->onGround(impl_->moving[it->second.moving]);
}

bool PhysicsWorld::crouching(const Scene& scene, entt::entity e) const {
    const Character* c = impl_->characterOf(scene, e);
    return c && c->state().crouching;
}

float PhysicsWorld::lowered(const Scene& scene, entt::entity e) const {
    const Character* c = impl_->characterOf(scene, e);
    return c ? c->state().lowered : 0.0f;
}

bool PhysicsWorld::carried(entt::entity e) const {
    const auto it = impl_->bodies.find(e);
    return it != impl_->bodies.end() && it->second.moving != SIZE_MAX;
}

void PhysicsWorld::push(entt::entity e, const glm::vec3& by, float turn) {
    if (!carried(e)) return;
    Impl::Body& b = impl_->moving[impl_->bodies.find(e)->second.moving];
    b.by += by;
    b.turn += turn;
    b.pushed = true;
}

std::optional<RayHit> PhysicsWorld::raycast(const Scene& scene, const glm::vec3& origin, const glm::vec3& direction, float distance, entt::entity ignored) const {
    const Impl& w      = *impl_;
    const float length = glm::length(direction);
    if (!(length > 1e-6f) || !(distance > 0.0f)) return std::nullopt;
    JPH::BodyID skip;
    if (ignored != entt::null) {
        skip = w.bodyOf(scene, ignored);
        if (const auto it = w.bodies.find(ignored); skip.IsInvalid() && it != w.bodies.end()) skip = it->second.id;
    }
    const glm::vec3     along = direction / length * distance;
    const JPH::RRayCast ray(toJoltPosition(origin), toJolt(along));
    JPH::RayCastResult  hit;
    if (!w.system->physics.GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, SolidFilter(skip))) return std::nullopt;
    RayHit result{entt::null, origin + along * hit.mFraction, {}, distance * hit.mFraction};
    if (const auto it = w.owners.find(hit.mBodyID.GetIndexAndSequenceNumber()); it != w.owners.end() && it->second) result.entity = scene.findById(it->second);
    JPH::BodyLockRead lock(w.system->physics.GetBodyLockInterface(), hit.mBodyID);
    if (lock.Succeeded()) result.normal = fromJolt(lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, ray.GetPointOnRay(hit.mFraction)));
    return result;
}

float PhysicsWorld::clearance(const glm::vec3& from, const glm::vec3& to, float radius) const {
    class StaticOnly final : public JPH::ObjectLayerFilter {
        bool ShouldCollide(JPH::ObjectLayer layer) const override { return layer == kStaticLayer; }
    };
    const JPH::SphereShape shape(radius);
    shape.SetEmbedded();
    const JPH::RShapeCast cast(&shape, JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sTranslation(toJoltPosition(from)), toJolt(to - from));
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> hit;
    impl_->system->physics.GetNarrowPhaseQuery().CastShape(cast, {}, cast.mCenterOfMassStart.GetTranslation(), hit, JPH::SpecifiedBroadPhaseLayerFilter(kStaticBroad), StaticOnly());
    return hit.HadHit() ? std::clamp(hit.mHit.mFraction, 0.0f, 1.0f) : 1.0f;
}

void PhysicsWorld::update(Scene& scene, float deltaSeconds, const PlayerInput& input) {
    Impl& w = *impl_;
    w.contacts.clear();
    w.clearGaps();
    w.jumpQueued |= input.jump;  // remembered until a step runs
    w.accumulator = std::min(w.accumulator + deltaSeconds, kStep * kMaxSteps);

    // If the simulation cannot keep up, catching up would make it even slower. Then it runs in slow motion instead.
    // Not when it is advanced step by step, which has to be exact.
    const bool late  = deltaSeconds > kStep * 1.5f;
    const auto start = std::chrono::steady_clock::now();
    while (w.accumulator >= kStep) {
        if (late && std::chrono::steady_clock::now() - start > kMaxCatchUp) {
            w.accumulator = std::fmod(w.accumulator, kStep);
            break;
        }
        w.accumulator -= kStep;
        const int left = static_cast<int>(w.accumulator / kStep) + 1;  // steps in this frame, with this one
        const CharacterInput wanted{input.move, w.jumpQueued, input.sprint, input.crouch, input.walk};
        for (Impl::Body& b : w.moving) {
            if (b.character) w.drivePlayer(*scene.find<PlayerController>(b.entity), b, wanted, left);
            else w.drivePushed(b, left);
        }
        w.follow(scene);
        w.jumpQueued = false;
        w.system->physics.Update(kStep, 1, w.system->tempAllocator.get(), &w.jobs);
        w.sortContacts(scene);
        jobs::parallelFor(w.moving.size(), 512, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                Impl::Body& b = w.moving[i];
                b.previous    = b.current;
                b.current     = w.poseOf(b);
                b.moved |= b.previous.position != b.current.position || b.previous.rotation != b.current.rotation;
            }
        });
    }

    // Blend the last two steps so motion is smooth at any frame rate.
    const float t = w.accumulator / kStep;
    auto write = [&](Impl::Body& b) {
        b.moved = b.previous.position != b.current.position || b.previous.rotation != b.current.rotation;
        Transform&      transform = scene.transform(b.entity);
        const glm::vec3 scale     = transform.scale;
        glm::vec3       position  = glm::mix(b.previous.position, b.current.position, t);
        glm::quat       rotation  = glm::slerp(b.previous.rotation, b.current.rotation, t);
        b.written = position;
        if (b.child) {
            const WorldTransform parent = b.carried ? scene.frame(b.entity) : b.parent;
            const WorldTransform local  = parent.toLocal({position, rotation, glm::vec3(1.0f)});
            position = local.position;
            rotation = local.rotation;
        }
        const glm::mat4 m = glm::translate(glm::mat4(1.0f), position) * glm::mat4_cast(rotation) * glm::scale(glm::mat4(1.0f), scale);
        transform.setFromMatrix(m);
        transform.scale = scale;  // avoid drift from the decomposition
    };
    jobs::parallelFor(w.moving.size(), 256, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            Impl::Body& b = w.moving[i];
            if (b.moved && !b.carried) write(b);  // else asleep
        }
    });
    // Those beneath other moving bodies come after them, and change even when they stand still.
    if (w.carriedChanged) {
        w.carriedChanged = false;
        w.carried.clear();
        for (size_t i = 0; i < w.moving.size(); ++i) if (w.moving[i].carried) w.carried.push_back(i);
        std::stable_sort(w.carried.begin(), w.carried.end(), [&](size_t x, size_t y) { return scene.depth(w.moving[x].entity) < scene.depth(w.moving[y].entity); });
    }
    for (const size_t i : w.carried) write(w.moving[i]);
}
