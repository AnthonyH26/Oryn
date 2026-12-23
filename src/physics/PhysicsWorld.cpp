#include "physics/PhysicsWorld.h"

#include "core/Jobs.h"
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
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/ConvexHullShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <map>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <vector>

namespace {

constexpr float kStep     = 1.0f / 60.0f;
constexpr int   kMaxSteps = 5;  // per frame; slower than real time beyond this
constexpr auto  kMaxCatchUp = std::chrono::milliseconds(8);  // no further step in this frame after this time

constexpr JPH::ObjectLayer     kStaticLayer = 0, kMovingLayer = 1;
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

}  // namespace

struct PhysicsWorld::Impl {
    struct Body {
        entt::entity entity = entt::null;
        JPH::BodyID  id;
        Pose         previous, current;
        bool         moved = false;  // since the transform was last written

        bool           child = false, carried = false;  // has a parent; which moves
        WorldTransform parent;                          // unless carried
    };
    struct Player {
        entt::entity entity;
        size_t       body;  // index in `moving`
    };

    JPH::BroadPhaseLayerInterfaceTable      broadPhaseLayers{2, 2};
    JPH::ObjectLayerPairFilterTable         layerPairs{2};
    JPH::ObjectVsBroadPhaseLayerFilterTable layerVsBroad{broadPhaseLayers, 2, (setupLayers(), layerPairs), 2};
    std::unique_ptr<JPH::TempAllocator>     tempAllocator;  // memory for one step, made to fit the number of bodies
    JPH::JobSystemThreadPool                jobs{JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers,
                                  std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 64)};
    JPH::PhysicsSystem                      system;
    std::vector<Body>                       moving;
    std::vector<Player>                     players;
    float                                   gravity     = 9.81f;
    float                                   accumulator = 0.0f;
    bool                                    jumpQueued  = false;

    void setupLayers() {
        broadPhaseLayers.MapObjectToBroadPhaseLayer(kStaticLayer, kStaticBroad);
        broadPhaseLayers.MapObjectToBroadPhaseLayer(kMovingLayer, kMovingBroad);
        layerPairs.EnableCollision(kStaticLayer, kMovingLayer);
        layerPairs.EnableCollision(kMovingLayer, kMovingLayer);
    }

    void drivePlayer(const PlayerController& p, const Body& b, const glm::vec3& move) {
        JPH::BodyInterface& bodies   = system.GetBodyInterface();
        const JPH::Vec3     velocity = bodies.GetLinearVelocity(b.id);
        JPH::Vec3           wanted(move.x * p.moveSpeed, velocity.GetY(), move.z * p.moveSpeed);
        if (jumpQueued && gravity > 0.0f && onGround(b)) wanted.SetY(std::sqrt(2.0f * gravity * p.jumpHeight));
        bodies.SetLinearVelocity(b.id, wanted);
    }

    bool onGround(const Body& b) {
        JPH::RVec3 center;
        float      halfHeight = 0.0f;
        {
            JPH::BodyLockRead lock(system.GetBodyLockInterface(), b.id);
            if (!lock.Succeeded()) return false;
            const JPH::AABox bounds = lock.GetBody().GetWorldSpaceBounds();
            center                  = JPH::RVec3(bounds.GetCenter());
            halfHeight              = bounds.GetExtent().GetY();
        }
        const JPH::RRayCast             ray(center, JPH::Vec3(0, -(halfHeight + 0.1f), 0));
        JPH::RayCastResult              hit;
        const JPH::IgnoreSingleBodyFilter notSelf(b.id);
        return system.GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, notSelf);
    }

    Pose poseOf(JPH::BodyID id) {
        JPH::RVec3 p;
        JPH::Quat  q;
        system.GetBodyInterfaceNoLock().GetPositionAndRotation(id, p, q);
        return {{static_cast<float>(p.GetX()), static_cast<float>(p.GetY()), static_cast<float>(p.GetZ())},
                {q.GetW(), q.GetX(), q.GetY(), q.GetZ()}};
    }
};

PhysicsWorld::PhysicsWorld(const Scene& scene) {
    initJolt();
    impl_       = std::make_unique<Impl>();
    Impl& w     = *impl_;
    w.gravity   = scene.environment.gravity;
    const auto maxBodies = static_cast<JPH::uint>(std::max<size_t>(scene.entities().size() + 1, 1024));
    // Running out of it is allowed, but slow.
    w.tempAllocator = std::make_unique<JPH::TempAllocatorImplWithMallocFallback>(static_cast<JPH::uint>(std::min<size_t>(8 + maxBodies / 128, 256)) << 20);
    w.system.Init(maxBodies, 0, std::max(maxBodies * 8, 16384u), std::max(maxBodies * 4, 8192u), w.broadPhaseLayers,
                  w.layerVsBroad, w.layerPairs);
    w.system.SetGravity(JPH::Vec3(0, -w.gravity, 0));
    JPH::BodyInterface& bodies = w.system.GetBodyInterface();

    if (scene.environment.groundCollision) {
        JPH::BodyCreationSettings ground(new JPH::BoxShape(JPH::Vec3(1000, 1, 1000)), JPH::RVec3(0, -1, 0),
                                         JPH::Quat::sIdentity(), JPH::EMotionType::Static, kStaticLayer);
        ground.mFriction = 0.6f;
        bodies.CreateAndAddBody(ground, JPH::EActivation::DontActivate);
    }

    // Collision shapes take a while to make, so each different one is made once, on all cores.
    using ShapeKey = std::tuple<int, int, bool, float, float, float>;  // model, primitive, moving, scale
    struct ShapeJob {
        const MeshRenderer*  mesh = nullptr;
        glm::vec3            scale{1.0f};
        bool                 moving = false;
        JPH::Ref<JPH::Shape> shape;
    };
    struct Item {
        entt::entity   entity, mover;
        WorldTransform world;
        size_t         shape;
    };
    std::vector<Item>                                     items;  // in scene order, so that every run of a scene gives the same result
    std::unordered_map<entt::entity, std::vector<size_t>> parts;  // items that belong to the body of another entity
    auto keyOf    = [](const MeshRenderer* mesh, const glm::vec3& scale, bool moving) {
        return ShapeKey{mesh ? mesh->modelId : -1, mesh ? static_cast<int>(mesh->shape) : -1, moving, scale.x, scale.y, scale.z};
    };
    std::map<ShapeKey, size_t> shapeIndex;
    std::vector<ShapeJob>      shapes;
    for (const entt::entity e : scene.entities()) {
        const RigidBody* body = scene.find<RigidBody>(e);
        if (!body && !scene.has<PlayerController>(e)) continue;
        const MeshRenderer*  mesh   = scene.find<MeshRenderer>(e);
        const entt::entity   mover  = moverOf(scene, e);
        const bool           moving = mover != entt::null;
        const WorldTransform world  = scene.world(e);
        const auto [it, isNew]      = shapeIndex.try_emplace(keyOf(mesh, world.scale, moving), shapes.size());
        if (isNew) shapes.push_back({mesh, world.scale, moving, nullptr});
        if (moving && mover != e) parts[mover].push_back(items.size());
        items.push_back({e, mover, world, it->second});
    }
    jobs::parallelFor(shapes.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) shapes[i].shape = makeShape(shapes[i].mesh, shapes[i].scale, shapes[i].moving);
    });

    std::vector<JPH::BodyID> added[2];  // static, moving
    for (const Item& item : items) {
        const entt::entity e = item.entity;
        if (item.mover != entt::null && item.mover != e) continue;  // part of another body
        const RigidBody* component = scene.find<RigidBody>(e);
        const bool       player    = scene.has<PlayerController>(e);
        const RigidBody  body      = component ? *component : RigidBody{};
        const bool       moving    = item.mover == e;
        const Pose       pose{item.world.position, item.world.rotation};

        JPH::Ref<JPH::Shape> shape = shapes[item.shape].shape;
        float                mass  = body.mass;
        if (const auto attached = parts.find(e); attached != parts.end()) {
            const WorldTransform          frame(pose.position, pose.rotation, glm::vec3(1.0f));
            JPH::StaticCompoundShapeSettings compound;
            compound.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), shape);
            for (const size_t i : attached->second) {
                const WorldTransform at = frame.toLocal(items[i].world);
                compound.AddShape(toJolt(at.position), JPH::Quat(at.rotation.x, at.rotation.y, at.rotation.z, at.rotation.w), shapes[items[i].shape].shape);
                const RigidBody* part = scene.find<RigidBody>(items[i].entity);
                if (part->type == RigidBody::Type::Dynamic) mass += part->mass;
            }
            if (auto result = compound.Create(); result.IsValid()) shape = result.Get();
        }

        JPH::BodyCreationSettings s(shape, JPH::RVec3(pose.position.x, pose.position.y, pose.position.z),
                                    JPH::Quat(pose.rotation.x, pose.rotation.y, pose.rotation.z, pose.rotation.w),
                                    moving ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static,
                                    moving ? kMovingLayer : kStaticLayer);
        s.mFriction    = player ? 0.0f : body.friction;  // a player must not stick to walls
        s.mRestitution = player ? 0.0f : body.bounciness;
        if (moving) {
            s.mOverrideMassProperties       = JPH::EOverrideMassProperties::CalculateInertia;
            s.mMassPropertiesOverride.mMass = std::max(mass, 0.01f);
            s.mMotionQuality                = JPH::EMotionQuality::LinearCast;  // no tunnelling at high speed
        }
        if (player) {
            s.mAllowedDOFs   = JPH::EAllowedDOFs::TranslationX | JPH::EAllowedDOFs::TranslationY | JPH::EAllowedDOFs::TranslationZ;
            s.mAllowSleeping = false;
        }
        const JPH::Body* created = bodies.CreateBody(s);
        if (!created) continue;
        added[moving].push_back(created->GetID());
        if (!moving) continue;
        if (player) w.players.push_back({e, w.moving.size()});
        Impl::Body& b = w.moving.emplace_back(Impl::Body{e, created->GetID(), pose, pose});
        if (const entt::entity parent = scene.parent(e); parent != entt::null) {
            b.child   = true;
            b.carried = moverOf(scene, parent) != entt::null;
            b.parent  = scene.world(parent);
        }
    }
    for (const bool moving : {false, true}) {  // together, which is much faster than one by one
        std::vector<JPH::BodyID> ids = added[moving];  // gets reordered
        if (ids.empty()) continue;
        const auto prepared = bodies.AddBodiesPrepare(ids.data(), static_cast<int>(ids.size()));
        bodies.AddBodiesFinalize(ids.data(), static_cast<int>(ids.size()), prepared, moving ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
    }
    w.system.OptimizeBroadPhase();
}

PhysicsWorld::~PhysicsWorld() = default;

void PhysicsWorld::update(Scene& scene, float deltaSeconds, const PlayerInput& input) {
    Impl& w = *impl_;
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
        for (const Impl::Player& p : w.players) {
            if (const auto* player = scene.find<PlayerController>(p.entity)) w.drivePlayer(*player, w.moving[p.body], input.move);
        }
        w.jumpQueued = false;
        w.system.Update(kStep, 1, w.tempAllocator.get(), &w.jobs);
        jobs::parallelFor(w.moving.size(), 512, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                Impl::Body& b = w.moving[i];
                b.previous    = b.current;
                b.current     = w.poseOf(b.id);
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
        if (b.child) {
            const WorldTransform parent = b.carried ? scene.world(scene.parent(b.entity)) : b.parent;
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
    for (Impl::Body& b : w.moving) if (b.carried) write(b);
}
