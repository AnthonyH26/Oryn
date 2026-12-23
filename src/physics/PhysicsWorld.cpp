#include "physics/PhysicsWorld.h"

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
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <thread>
#include <vector>

namespace {

constexpr float kStep     = 1.0f / 60.0f;
constexpr int   kMaxSteps = 5;  // per frame; slower than real time beyond this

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
    JPH::Ref<JPH::Shape> shape = moving ? convexHull(mesh->mesh(), s) : triangleMesh(mesh->mesh(), s);
    if (shape) return shape;
    return box(s * (mesh->modelId >= 0 ? MeshLibrary::get(mesh->modelId).halfExtents : glm::vec3(0.5f)));  // degenerate geometry
}

struct Pose {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

}  // namespace

struct PhysicsWorld::Impl {
    struct Body {
        entt::entity entity = entt::null;
        JPH::BodyID  id;
        Pose         previous, current;
    };

    JPH::BroadPhaseLayerInterfaceTable      broadPhaseLayers{2, 2};
    JPH::ObjectLayerPairFilterTable         layerPairs{2};
    JPH::ObjectVsBroadPhaseLayerFilterTable layerVsBroad{broadPhaseLayers, 2, (setupLayers(), layerPairs), 2};
    JPH::TempAllocatorImplWithMallocFallback tempAllocator{8 * 1024 * 1024};
    JPH::JobSystemThreadPool                jobs{JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers,
                                  std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 8)};
    JPH::PhysicsSystem                      system;
    std::vector<Body>                       moving;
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
        system.GetBodyInterface().GetPositionAndRotation(id, p, q);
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

    // In scene order rather than through a view, so that every run of the same scene gives the same result.
    for (const entt::entity e : scene.entities()) {
        const RigidBody* component = scene.find<RigidBody>(e);
        const bool       player    = scene.has<PlayerController>(e);
        if (!component && !player) continue;
        const RigidBody  body      = component ? *component : RigidBody{};
        const Transform& transform = scene.transform(e);
        const bool       moving    = player || body.type == RigidBody::Type::Dynamic;

        const glm::mat4 m = transform.matrix();
        const glm::mat3 r(glm::normalize(glm::vec3(m[0])), glm::normalize(glm::vec3(m[1])), glm::normalize(glm::vec3(m[2])));
        const Pose      pose{transform.position, glm::normalize(glm::quat_cast(r))};

        JPH::BodyCreationSettings s(makeShape(scene.find<MeshRenderer>(e), transform.scale, moving), JPH::RVec3(pose.position.x, pose.position.y, pose.position.z),
                                    JPH::Quat(pose.rotation.x, pose.rotation.y, pose.rotation.z, pose.rotation.w),
                                    moving ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static,
                                    moving ? kMovingLayer : kStaticLayer);
        s.mFriction    = player ? 0.0f : body.friction;  // a player must not stick to walls
        s.mRestitution = player ? 0.0f : body.bounciness;
        if (moving) {
            s.mOverrideMassProperties       = JPH::EOverrideMassProperties::CalculateInertia;
            s.mMassPropertiesOverride.mMass = std::max(body.mass, 0.01f);
            s.mMotionQuality                = JPH::EMotionQuality::LinearCast;  // no tunnelling at high speed
        }
        if (player) {
            s.mAllowedDOFs   = JPH::EAllowedDOFs::TranslationX | JPH::EAllowedDOFs::TranslationY | JPH::EAllowedDOFs::TranslationZ;
            s.mAllowSleeping = false;
        }
        const JPH::BodyID id = bodies.CreateAndAddBody(s, moving ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
        if (moving && !id.IsInvalid()) w.moving.push_back({e, id, pose, pose});
    }
    w.system.OptimizeBroadPhase();
}

PhysicsWorld::~PhysicsWorld() = default;

void PhysicsWorld::update(Scene& scene, float deltaSeconds, const PlayerInput& input) {
    Impl& w = *impl_;
    w.jumpQueued |= input.jump;  // remembered until a step runs
    w.accumulator = std::min(w.accumulator + deltaSeconds, kStep * kMaxSteps);

    while (w.accumulator >= kStep) {
        w.accumulator -= kStep;
        for (Impl::Body& b : w.moving) {
            if (const auto* player = scene.find<PlayerController>(b.entity)) w.drivePlayer(*player, b, input.move);
        }
        w.jumpQueued = false;
        w.system.Update(kStep, 1, &w.tempAllocator, &w.jobs);
        for (Impl::Body& b : w.moving) {
            b.previous = b.current;
            b.current  = w.poseOf(b.id);
        }
    }

    // Blend the last two steps so motion is smooth at any frame rate.
    const float t = w.accumulator / kStep;
    for (const Impl::Body& b : w.moving) {
        Transform&      transform = scene.transform(b.entity);
        const glm::vec3 scale     = transform.scale;
        const glm::mat4 m = glm::translate(glm::mat4(1.0f), glm::mix(b.previous.position, b.current.position, t)) *
                            glm::mat4_cast(glm::slerp(b.previous.rotation, b.current.rotation, t)) *
                            glm::scale(glm::mat4(1.0f), scale);
        transform.setFromMatrix(m);
        transform.scale = scale;  // avoid drift from the decomposition
    }
}
