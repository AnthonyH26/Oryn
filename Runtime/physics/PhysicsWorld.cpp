#include "physics/PhysicsWorld.h"

#include "core/Jobs.h"
#include "core/Profile.h"
#include "physics/Character.h"
#include "physics/Shapes.h"
#include "scene/Scene.h"
#include "scene/SceneJson.h"

#include <Jolt/Jolt.h>  // must come before other Jolt headers

#include <Jolt/Core/JobSystemThreadPool.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/CollideShape.h>
#include <Jolt/Physics/Collision/ContactListener.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CollisionCollectorImpl.h>
#include <Jolt/Physics/Collision/ShapeCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>
#include <Jolt/Physics/Constraints/DistanceConstraint.h>
#include <Jolt/Physics/Constraints/FixedConstraint.h>
#include <Jolt/Physics/Constraints/HingeConstraint.h>
#include <Jolt/Physics/Constraints/PointConstraint.h>
#include <Jolt/Physics/Constraints/SliderConstraint.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <glm/gtc/quaternion.hpp>
#define GLM_ENABLE_EXPERIMENTAL
#include <glm/gtx/quaternion.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cfloat>
#include <cmath>
#include <map>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using SceneJson::json;
using shapes::isTrigger;
using shapes::walks;

namespace {

constexpr float kStep     = 1.0f / 60.0f;
constexpr int   kMaxSteps = 5;  // per frame; slower than real time beyond this
constexpr uint32_t kVeryMany = 3000;  // moving bodies; from there on, the last digits may depend on the threads, which saves a fifth of the time
constexpr auto  kMaxCatchUp = std::chrono::milliseconds(8);  // no further step in this frame after this time

// Jolt's layers: each kind of body in each CollisionLayer, and the floor, which holds everything.
constexpr JPH::uint            kLayers      = CollisionLayers::kMax;
constexpr JPH::ObjectLayer     kStaticLayer = 0, kMovingLayer = kLayers, kTriggerLayer = 2 * kLayers, kFloorLayer = 3 * kLayers;
constexpr JPH::uint            kAllLayers   = kFloorLayer + 1;
constexpr JPH::BroadPhaseLayer kStaticBroad(0), kMovingBroad(1);

JPH::Vec3 toJolt(const glm::vec3& v) { return {v.x, v.y, v.z}; }

struct Pose {
    glm::vec3 position{0.0f};
    glm::quat rotation{1.0f, 0.0f, 0.0f, 0.0f};
};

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

    // Pairs of bodies that a joint keeps from touching. Not to be changed during a step.
    std::unordered_set<uint64_t> apart;
    static uint64_t pairOf(JPH::BodyID a, JPH::BodyID b) {
        const uint32_t x = a.GetIndexAndSequenceNumber(), y = b.GetIndexAndSequenceNumber();
        return uint64_t(std::min(x, y)) << 32 | std::max(x, y);
    }
    JPH::ValidateResult OnContactValidate(const JPH::Body& a, const JPH::Body& b, JPH::RVec3Arg, const JPH::CollideShapeResult&) override {
        return !apart.empty() && apart.count(pairOf(a.GetID(), b.GetID())) ? JPH::ValidateResult::RejectAllContactsForThisBodyPair : JPH::ValidateResult::AcceptAllContactsForThisBodyPair;
    }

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

// Of the bodies in some layers of the scene.
class LayerMask final : public JPH::ObjectLayerFilter {
public:
    explicit LayerMask(uint32_t mask) : mask_(mask) {}
    bool ShouldCollide(JPH::ObjectLayer layer) const override { return mask_ >> (layer % kLayers) & 1; }

private:
    uint32_t mask_;
};

glm::vec3 fromJolt(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }
JPH::RVec3 toJoltPosition(const glm::vec3& v) { return JPH::RVec3(v.x, v.y, v.z); }
JPH::Quat toJolt(const glm::quat& q) { return {q.x, q.y, q.z, q.w}; }

// Whether the entity moves with a bone.
bool onBone(const Scene& scene, entt::entity e) {
    for (; e != entt::null; e = scene.parent(e)) if (scene.has<BoneAttachment>(e)) return true;
    return false;
}

// The directions in the world in which it can move and turn.
JPH::EAllowedDOFs freeOf(const RigidBody& b) {
    uint8_t free = 0;
    for (int i = 0; i < 3; ++i) free |= static_cast<uint8_t>((b.lockMove[i] ? 0 : 1 << i) | (b.lockTurn[i] ? 0 : 8 << i));
    return static_cast<JPH::EAllowedDOFs>(free);
}

WorldTransform unscaled(const WorldTransform& t) { return {t.position, t.rotation, glm::vec3(1.0f)}; }

glm::vec3 direction(const glm::vec3& v) {
    const float length = glm::length(v);
    return length > 1e-6f ? v / length : glm::vec3(0.0f, 1.0f, 0.0f);
}

// Whether only the values differ that can be changed while the joint holds.
bool sameJoint(Joint a, const Joint& b) {
    a.limited = b.limited, a.min = b.min, a.max = b.max, a.motor = b.motor, a.speed = b.speed, a.goal = b.goal, a.force = b.force, a.friction = b.friction;
    a.stiffness = b.stiffness, a.damping = b.damping, a.length = b.length, a.breakForce = b.breakForce;
    return a == b;
}

}  // namespace

struct PhysicsWorld::Impl {
    explicit Impl(const CollisionLayers& layers) : collision(layers) {}

    // A Joint. The constraint is gone while one of its bodies is, such as while it is made again.
    struct Link {
        Joint                            joint;
        entt::entity                     a = entt::null, b = entt::null;  // whose bodies they are; b may be the world
        bool                             framed = false;
        WorldTransform                   inA, inB;  // the place of the joint in both
        float                            length = 0.0f;
        JPH::Ref<JPH::TwoBodyConstraint> constraint;
        uint64_t                         apart = 0;
    };
    struct Body {
        entt::entity entity = entt::null;  // null: removed, to be cleared away before the next step
        JPH::BodyID  id;
        Pose         previous, current;
        bool         moved = false;  // since the transform was last written
        glm::vec3    written{0.0f};  // position in the world, then
        glm::vec3    glide{0.0f};    // by which it is still shown beside where it is, after a correction

        std::unique_ptr<Character> character;  // of players; the body only follows it

        // Root motion that is still to be done.
        glm::vec3 by{0.0f};
        float     turn   = 0.0f;
        bool      pushed = false, wasPushed = false;

        bool remote = false;  // a RemoteEntity: goes where it is told, and never changes the transform
        int  drive  = 0;      // steps in which it still has to move, or to stop
        Pose goal;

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

    CollisionLayers                         collision;
    JPH::BroadPhaseLayerInterfaceTable      broadPhaseLayers{kAllLayers, 2};
    JPH::ObjectLayerPairFilterTable         layerPairs{kAllLayers};
    JPH::ObjectVsBroadPhaseLayerFilterTable layerVsBroad{broadPhaseLayers, 2, (setupLayers(), layerPairs), kAllLayers};
    JPH::JobSystemThreadPool                jobs{JPH::cMaxPhysicsJobs, JPH::cMaxPhysicsBarriers,
                                  std::clamp(static_cast<int>(std::thread::hardware_concurrency()) - 1, 1, 64)};
    ContactRecorder                         recorder;
    std::unique_ptr<System>                 system;
    size_t                                  capacity = 0;  // bodies

    std::vector<Body>                       moving;
    std::unordered_map<entt::entity, Entry> bodies;
    std::vector<entt::entity>               triggers;  // that are beneath a moving body
    std::map<shapes::Key, JPH::Ref<JPH::Shape>> made;
    std::unordered_map<entt::entity, shapes::Ground> grounds;  // of terrains
    bool                                    gaps = false;  // in `moving`
    std::vector<size_t>                     carried;       // in `moving`, parents first
    bool                                    carriedChanged = true;

    std::unordered_map<uint32_t, EntityId>  owners;   // of bodies
    uint32_t                                floorBody = JPH::BodyID::cInvalidBodyID;
    std::vector<uint32_t>                   expired;  // removed bodies, whose contacts still have to be reported as ended
    std::unordered_map<uint64_t, Pair>      pairs;
    std::vector<uint64_t>                   resting;
    std::unordered_map<uint64_t, int>       outdated;  // parts of contacts of a replaced system
    std::vector<ContactRecorder::Added>     added;
    std::vector<ContactRecorder::Removed>   removed;
    std::vector<Contact>                    contacts;

    std::map<entt::entity, Link>            links;         // by the entity with the Joint; in a fixed order
    bool                                    loose = false;  // some have no constraint, but could have one
    std::vector<EntityId>                   broken;

    float gravity     = 9.81f;
    bool  floor       = true;
    float accumulator = 0.0f;
    bool  jumpQueued  = false;

    void setupLayers() {
        const auto count = static_cast<JPH::ObjectLayer>(std::min<size_t>(collision.names.size(), kLayers));
        for (JPH::ObjectLayer i = 0; i < kLayers; ++i) {
            broadPhaseLayers.MapObjectToBroadPhaseLayer(kStaticLayer + i, kStaticBroad);
            broadPhaseLayers.MapObjectToBroadPhaseLayer(kMovingLayer + i, kMovingBroad);
            broadPhaseLayers.MapObjectToBroadPhaseLayer(kTriggerLayer + i, kMovingBroad);
            layerPairs.EnableCollision(kFloorLayer, kMovingLayer + i);
        }
        broadPhaseLayers.MapObjectToBroadPhaseLayer(kFloorLayer, kStaticBroad);
        for (JPH::ObjectLayer i = 0; i < count; ++i) for (JPH::ObjectLayer k = 0; k < count; ++k) {
            if (!collision.collide(collision.names[i], collision.names[k])) continue;
            for (const JPH::ObjectLayer kind : {kStaticLayer, kMovingLayer, kTriggerLayer}) layerPairs.EnableCollision(kind + i, kMovingLayer + k);
        }
    }

    JPH::ObjectLayer layerOf(const std::string& name) const {
        const auto it = std::find(collision.names.begin(), collision.names.end(), name);
        const auto i  = static_cast<size_t>(it - collision.names.begin());
        return i < std::min<size_t>(collision.names.size(), kLayers) ? static_cast<JPH::ObjectLayer>(i) : JPH::ObjectLayer{0};
    }

    uint32_t maskOf(std::span<const std::string> layers) const {  // for LayerMask; none = all
        uint32_t mask = layers.empty() ? ~0u : 0u;
        for (const std::string& name : layers) if (name == collision.names[layerOf(name)]) mask |= 1u << layerOf(name);
        return mask;
    }
    JPH::BodyID ignoredBody(const Scene& scene, entt::entity ignored) const {
        if (ignored == entt::null) return {};
        const JPH::BodyID moving_ = bodyOf(scene, ignored);
        const auto        it      = bodies.find(ignored);
        return moving_.IsInvalid() && it != bodies.end() ? it->second.id : moving_;
    }

    JPH::BodyInterface&       interface() { return system->physics.GetBodyInterface(); }
    const JPH::BodyInterface& interface() const { return system->physics.GetBodyInterface(); }

    void createSystem(size_t count) {
        capacity                = count + 1024;  // for what the game adds: once there is no room, all bodies have to be made again
        const auto maxBodies    = static_cast<JPH::uint>(capacity);
        system                  = std::make_unique<System>();
        // Running out of it is allowed, but slow.
        system->tempAllocator = std::make_unique<JPH::TempAllocatorImplWithMallocFallback>(static_cast<JPH::uint>(std::min<size_t>(8 + maxBodies / 128, 256)) << 20);
        system->physics.Init(maxBodies, 0, std::max(maxBodies * 8, 16384u), std::max(maxBodies * 4, 8192u), broadPhaseLayers, layerVsBroad, layerPairs);
        system->physics.SetGravity(JPH::Vec3(0, -gravity, 0));
        system->physics.SetContactListener(&recorder);
        if (!floor) return;
        JPH::BodyCreationSettings ground(new JPH::BoxShape(JPH::Vec3(1000, 1, 1000)), JPH::RVec3(0, -1, 0), JPH::Quat::sIdentity(), JPH::EMotionType::Static, kFloorLayer);
        ground.mFriction = 0.6f;
        floorBody         = interface().CreateAndAddBody(ground, JPH::EActivation::DontActivate).GetIndexAndSequenceNumber();
        owners[floorBody] = 0;
    }

    // One after the other, as they get in each other's way; the result must not depend on which one is faster.
    CharacterStep drivePlayer(const PlayerController& p, Body& b, const PlayerInput& input, int steps) {
        CharacterStep s{input};
        if (b.pushed) std::tie(s.by, s.turn) = share(b, steps);
        doStep(p, b, s);
        return s;
    }
    void doStep(const PlayerController& p, Body& b, const CharacterStep& s) {
        Character& c = *b.character;
        c.step(p, s.input, s.by, s.turn, gravity, kStep, *system->tempAllocator);
        const uint32_t id = b.id.GetIndexAndSequenceNumber();
        for (const Character::Touch& t : c.began()) recorder.add({id, t.body.GetIndexAndSequenceNumber(), t.point, t.normal, t.speed});
        for (const JPH::BodyID other : c.ended()) recorder.remove({id, other.GetIndexAndSequenceNumber()});
    }

    CharacterPlace placeOf(const Scene& scene, const Character& c) {
        CharacterPlace p{c.position(), c.rotation(), c.state()};
        const JPH::BodyID ground = c.ground();
        const auto        owner_ = ground.IsInvalid() ? owners.end() : owners.find(ground.GetIndexAndSequenceNumber());
        if (owner_ != owners.end() && owner_->second) if (const entt::entity e = scene.findById(owner_->second); e != entt::null && moverOf(scene, e) == e) {
            const Pose at    = poseOf(ground);
            p.ground         = e;
            p.groundPosition = at.position;
            p.groundRotation = at.rotation;
        }
        return p;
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
        if (b.pushed && !isFree(b.id)) b.pushed = false;
        if (!b.pushed) {
            // Clips end at their own speed; without this, the body would slide on.
            if (b.wasPushed) interface().SetLinearVelocity(b.id, JPH::Vec3(0, interface().GetLinearVelocity(b.id).GetY(), 0));
            b.wasPushed = false;
            return false;
        }
        const auto [by, turn] = share(b, steps);
        interface().SetLinearAndAngularVelocity(b.id, toJolt(allowed(b.id, {by.x / kStep, interface().GetLinearVelocity(b.id).GetY(), by.z / kStep}, 0)), JPH::Vec3::sZero());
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
    void restore(const Scene& scene, const json& saved);
    void removeBody(entt::entity e, std::unordered_map<entt::entity, Kept>* kept);
    void clearGaps();
    void follow(const Scene& scene);
    void sortContacts(const Scene& scene);

    void link(const Scene& scene, entt::entity e);  // knows its Joint afterwards, if it has one
    void unlink(Link& l);
    void connect(const Scene& scene);  // makes the constraints that are missing
    void tune(Link& l);
    float loadOf(const Link& l) const;
    void breakJoints(const Scene& scene);
    entt::entity owner(const Scene& scene, entt::entity e) const {  // of the body, moving or not; null if there is none
        const entt::entity mover = moverOf(scene, e);
        return bodies.count(mover != entt::null ? mover : e) ? (mover != entt::null ? mover : e) : entt::entity{entt::null};
    }

    // Whether it can move at all; see RigidBody::lockMove.
    bool isFree(JPH::BodyID id) const { return !id.IsInvalid() && interface().GetMotionType(id) == JPH::EMotionType::Dynamic; }
    // Without the directions that are locked: those from bit `first` on.
    glm::vec3 allowed(JPH::BodyID id, glm::vec3 v, int first) const {
        const JPH::BodyLockRead lock(system->physics.GetBodyLockInterface(), id);
        if (!lock.Succeeded()) return v;
        const auto free = static_cast<uint32_t>(lock.GetBody().GetMotionProperties()->GetAllowedDOFs());
        for (int i = 0; i < 3; ++i) if (!(free >> (first + i) & 1)) v[i] = 0.0f;
        return v;
    }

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
        const RigidBody*      body;
        const Terrain*        land;
        glm::vec3             scale;
        shapes::Use           use;
        JPH::Ref<JPH::Shape>* out;
        shapes::Ground*       ground;
    };
    // No longer used. Those of terrains are large, and there is a new one after each change.
    std::erase_if(made, [](const auto& s) { return std::get<uint64_t>(s.first) && s.second->GetRefCount() == 1; });
    if (made.size() > 8192) std::erase_if(made, [](const auto& s) { return s.second->GetRefCount() == 1; });  // no longer used
    std::erase_if(grounds, [&](const auto& g) { return !scene.registry().valid(g.first) || !scene.has<Terrain>(g.first); });
    std::vector<Item>                                     items;
    std::unordered_map<entt::entity, std::vector<size_t>> parts;  // items that belong to the body of another entity
    std::vector<ShapeJob>                                 missing;
    for (const entt::entity e : entities) {
        if (!scene.has<RigidBody>(e) && !walks(scene, e)) continue;
        const MeshRenderer*  mesh    = scene.find<MeshRenderer>(e);
        const bool           trigger = isTrigger(scene, e);
        const entt::entity   mover   = trigger ? entt::entity{entt::null} : moverOf(scene, e);
        const RigidBody*     body    = scene.find<RigidBody>(e);
        const WorldTransform world   = scene.world(e);
        const shapes::Use    use     = shapes::useOf(scene, e, world.scale);
        const auto [it, isNew]       = made.try_emplace(shapes::keyOf(mesh, body, world.scale, use, scene.find<Terrain>(e)));
        if (isNew) missing.push_back({mesh, body, scene.find<Terrain>(e), world.scale, use, &it->second, scene.has<Terrain>(e) ? &grounds[e] : nullptr});
        if (mover != entt::null && mover != e) parts[mover].push_back(items.size());
        items.push_back({e, mover, trigger, world, &it->second});
    }
    // Collision shapes take a while to make, so each different one is made once, on all cores.
    ::jobs::parallelFor(missing.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            const ShapeJob& job = missing[i];
            *job.out            = shapes::make(job.mesh, job.body, job.scale, job.use, job.land, job.ground);
        }
    });

    JPH::BodyInterface&      interface = this->interface();
    std::vector<JPH::BodyID> fresh[2];  // static, moving
    std::vector<size_t>      characters;
    for (const Item& item : items) {
        const entt::entity e = item.entity;
        if (item.mover != entt::null && item.mover != e) continue;  // part of another body
        const RigidBody* component = scene.find<RigidBody>(e);
        const bool       player    = walks(scene, e);
        const RigidBody  body      = component ? *component : RigidBody{};
        const bool       remote    = scene.remote(e);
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
            if (player && !remote) {}  // puts them together itself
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
            b.remote     = remote;
            b.goal       = pose;
            if (b.child) b.parent = scene.frame(e);
            carriedChanged |= follows;
            return b;
        };
        if (player && !remote) {
            const Character::State state = before != kept.end() && before->second.character ? *before->second.character : Character::State{};
            auto character = std::make_unique<Character>(system->physics, static_cast<JPH::ObjectLayer>(kMovingLayer + layerOf(body.layer)), kTriggerLayer, Character::Shape{shape, std::move(worn)}, mass,
                                                         pose.position - glm::vec3(0.0f, state.step, 0.0f), pose.rotation, state);
            const JPH::BodyID id = character->id();
            if (id.IsInvalid()) continue;
            owners[id.GetIndexAndSequenceNumber()] = scene.id(e);
            characters.push_back(moving.size());
            add(id).character = std::move(character);
            continue;
        }

        // Held in every way, it doesn't move at all; Jolt wants something that is free in at least one.
        const JPH::EAllowedDOFs free  = freeOf(body);
        const bool              fixed = free == JPH::EAllowedDOFs::None;
        JPH::BodyCreationSettings s(shape, toJoltPosition(pose.position), toJolt(pose.rotation),
                                    dynamic && !fixed && !remote ? JPH::EMotionType::Dynamic : item.trigger || dynamic ? JPH::EMotionType::Kinematic : JPH::EMotionType::Static,
                                    static_cast<JPH::ObjectLayer>((dynamic ? kMovingLayer : item.trigger ? kTriggerLayer : kStaticLayer) + layerOf(body.layer)));
        s.mFriction    = body.friction;
        s.mRestitution = body.bounciness;
        s.mIsSensor    = item.trigger;
        if (dynamic && !fixed) {
            s.mAllowedDOFs                  = free;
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
        fresh[dynamic || item.trigger].push_back(id);
        owners[id.GetIndexAndSequenceNumber()] = scene.id(e);
        bodies[e] = {id, SIZE_MAX};
        if (item.trigger && (follows || onBone(scene, e))) triggers.push_back(e);
        if (dynamic) add(id);
    }
    for (const bool active : {false, true}) {  // together, which is much faster than one by one
        std::vector<JPH::BodyID> ids = fresh[active];  // gets reordered
        if (ids.empty()) continue;
        const auto prepared = interface.AddBodiesPrepare(ids.data(), static_cast<int>(ids.size()));
        interface.AddBodiesFinalize(ids.data(), static_cast<int>(ids.size()), prepared, active ? JPH::EActivation::Activate : JPH::EActivation::DontActivate);
    }
    for (const size_t i : characters) moving[i].character->settle(*system->tempAllocator);
    for (const entt::entity e : entities) link(scene, e);
    connect(scene);
}

void PhysicsWorld::Impl::link(const Scene& scene, entt::entity e) {
    const Joint* joint = scene.find<Joint>(e);
    const auto   it    = links.find(e);
    if (!joint) {
        if (it == links.end()) return;
        unlink(it->second);
        links.erase(it);
        return;
    }
    Link& l = it == links.end() ? links[e] : it->second;
    if (!sameJoint(l.joint, *joint)) {
        unlink(l);
        l.framed = false;
    } else if (l.joint.limited != joint->limited && l.constraint) unlink(l);
    const bool changed = !(l.joint == *joint);
    l.joint            = *joint;
    if (!l.constraint) loose = true;
    else if (changed) {
        tune(l);
        interface().ActivateConstraint(l.constraint);
    }
}

void PhysicsWorld::Impl::unlink(Link& l) {
    if (!l.constraint) return;
    interface().ActivateConstraint(l.constraint);
    system->physics.RemoveConstraint(l.constraint);
    l.constraint = nullptr;
    if (l.apart) recorder.apart.erase(l.apart);
    l.apart = 0;
}

void PhysicsWorld::Impl::connect(const Scene& scene) {
    if (!std::exchange(loose, false)) return;
    for (auto it = links.begin(); it != links.end();) {
        const entt::entity e = it->first;
        Link&              l = it->second;
        if (!scene.registry().valid(e) || !scene.has<Joint>(e)) {
            unlink(l);
            it = links.erase(it);
            continue;
        }
        ++it;
        if (l.constraint) continue;
        const entt::entity target = l.joint.target ? scene.findById(l.joint.target) : entt::entity{entt::null};
        const entt::entity a = owner(scene, e), b = target == entt::null ? target : owner(scene, target);
        if (a == entt::null || a == b || (l.joint.target && b == entt::null)) continue;
        const JPH::BodyID idA = bodies.at(a).id, idB = b == entt::null ? JPH::BodyID() : bodies.at(b).id;
        if (interface().GetMotionType(idA) != JPH::EMotionType::Dynamic && (idB.IsInvalid() || interface().GetMotionType(idB) != JPH::EMotionType::Dynamic)) continue;

        const WorldTransform world;
        if (!l.framed || l.a != a || l.b != b) {
            const WorldTransform at = unscaled(scene.world(e)), inA = unscaled(scene.world(a)), inB = b == entt::null ? world : unscaled(scene.world(b));
            // Around the axis, any direction will do, as long as it is the same in both.
            const glm::quat      turned = glm::rotation(glm::vec3(0.0f, 1.0f, 0.0f), direction(l.joint.axis));
            const WorldTransform place{at.position + at.rotation * l.joint.anchor, at.rotation * turned, glm::vec3(1.0f)};
            l.inA = inA.toLocal(place);
            l.inB = inB.toLocal(place);
            if (l.joint.type == Joint::Type::Spring) {
                const WorldTransform other = target == entt::null ? world : unscaled(scene.world(target));
                const glm::vec3      point = other.position + other.rotation * l.joint.targetAnchor;
                l.inB.position             = inB.toLocal({point, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), glm::vec3(1.0f)}).position;
                l.length                   = glm::distance(point, place.position);
            }
            l.a      = a;
            l.b      = b;
            l.framed = true;
        }

        const auto centre = [&](JPH::BodyID id) { return id.IsInvalid() ? glm::vec3(0.0f) : fromJolt(interface().GetShape(id)->GetCenterOfMass()); };
        const JPH::RVec3 p1 = toJoltPosition(l.inB.position - centre(idB)), p2 = toJoltPosition(l.inA.position - centre(idA));
        const JPH::Vec3  axis1 = toJolt(l.inB.rotation * glm::vec3(0, 1, 0)), axis2 = toJolt(l.inA.rotation * glm::vec3(0, 1, 0));
        const JPH::Vec3  side1 = toJolt(l.inB.rotation * glm::vec3(1, 0, 0)), side2 = toJolt(l.inA.rotation * glm::vec3(1, 0, 0));
        const bool       limits = l.joint.limited && l.joint.min <= l.joint.max;
        const float      low = std::min(l.joint.min, 0.0f), high = std::max(l.joint.max, 0.0f);
        const auto       create = [&](auto& s) {
            s.mSpace     = JPH::EConstraintSpace::LocalToBodyCOM;
            l.constraint = interface().CreateConstraint(&s, idB, idA);
        };
        const auto place = [&](auto& s) { s.mPoint1 = p1, s.mPoint2 = p2; };
        switch (l.joint.type) {
            case Joint::Type::Hinge: {
                JPH::HingeConstraintSettings s;
                s.SetEmbedded();
                place(s);
                s.mHingeAxis1 = axis1, s.mHingeAxis2 = axis2, s.mNormalAxis1 = side1, s.mNormalAxis2 = side2;
                if (limits) s.mLimitsMin = glm::radians(std::max(low, -180.0f)), s.mLimitsMax = glm::radians(std::min(high, 180.0f));
                create(s);
                break;
            }
            case Joint::Type::Slider: {
                JPH::SliderConstraintSettings s;
                s.SetEmbedded();
                place(s);
                s.mSliderAxis1 = axis1, s.mSliderAxis2 = axis2, s.mNormalAxis1 = side1, s.mNormalAxis2 = side2;
                if (limits) s.mLimitsMin = low, s.mLimitsMax = std::max(high, low + 1e-4f);
                create(s);
                break;
            }
            case Joint::Type::Ball: {
                JPH::PointConstraintSettings s;
                s.SetEmbedded();
                place(s);
                create(s);
                break;
            }
            case Joint::Type::Spring: {
                JPH::DistanceConstraintSettings s;
                s.SetEmbedded();
                place(s);
                create(s);
                break;
            }
            default: {
                JPH::FixedConstraintSettings s;
                s.SetEmbedded();
                place(s);
                s.mAxisX1 = side1, s.mAxisX2 = side2, s.mAxisY1 = axis1, s.mAxisY2 = axis2;
                create(s);
            }
        }
        if (!l.constraint) continue;
        tune(l);
        if (!l.joint.collide && !idB.IsInvalid()) recorder.apart.insert(l.apart = ContactRecorder::pairOf(idA, idB));
        system->physics.AddConstraint(l.constraint);
        interface().ActivateConstraint(l.constraint);
    }
}

// The mass that a slider moves, or the moment of inertia around the axis of a hinge, of both bodies together. 0 for other joints.
float PhysicsWorld::Impl::loadOf(const Link& l) const {
    const bool hinge = l.joint.type == Joint::Type::Hinge;
    if (!hinge && l.joint.type != Joint::Type::Slider) return 0.0f;
    float inverse = 0.0f;
    for (const auto& [body, in] : {std::pair{l.constraint->GetBody2(), &l.inA}, std::pair{l.constraint->GetBody1(), &l.inB}}) {
        if (!body->IsDynamic()) continue;
        const JPH::MotionProperties& motion      = *body->GetMotionProperties();
        const float                  inverseMass = motion.GetInverseMassUnchecked();
        if (!hinge) {
            inverse += inverseMass;
            continue;
        }
        const JPH::Vec3 axis = toJolt(in->rotation * glm::vec3(0, 1, 0)), arm = toJolt(in->position) - body->GetShape()->GetCenterOfMass();
        const float     spin = axis.Dot(motion.GetLocalSpaceInverseInertia() * axis);  // around the middle of the body
        if (spin <= 0.0f) continue;                                                      // cannot turn
        const float away = std::max(arm.LengthSq() - arm.Dot(axis) * arm.Dot(axis), 0.0f);
        inverse += 1.0f / (1.0f / spin + (inverseMass > 0.0f ? away / inverseMass : 0.0f));
    }
    return inverse > 0.0f ? 1.0f / inverse : 0.0f;
}

// What can change while it holds.
void PhysicsWorld::Impl::tune(Link& l) {
    const Joint&              j = l.joint;
    JPH::SpringSettings       spring(JPH::ESpringMode::FrequencyAndDamping, j.stiffness, j.damping);
    // For motors, Jolt works out the strength of the spring as if a body turned around its middle. A door that is held at its edge would be
    // much heavier than that, and swing past its goal. So here it follows from what has to be moved.
    if (const float load = loadOf(l); load > 0.0f && j.stiffness > 0.0f) {
        const float swing = glm::two_pi<float>() * j.stiffness;
        spring            = {JPH::ESpringMode::StiffnessAndDamping, load * swing * swing, 2.0f * load * j.damping * swing};
    }
    const JPH::EMotorState    state = j.motor == Joint::Motor::Speed ? JPH::EMotorState::Velocity : j.motor == Joint::Motor::Position ? JPH::EMotorState::Position : JPH::EMotorState::Off;
    const float               force = j.force > 0.0f ? j.force : FLT_MAX;
    const bool                limits = j.limited && j.min <= j.max;
    if (j.type == Joint::Type::Hinge) {
        auto& c                              = static_cast<JPH::HingeConstraint&>(*l.constraint);
        c.GetMotorSettings().mSpringSettings = spring;
        c.GetMotorSettings().SetTorqueLimit(force);
        c.SetMaxFrictionTorque(j.friction);
        if (limits) c.SetLimits(glm::radians(std::clamp(j.min, -180.0f, 0.0f)), glm::radians(std::clamp(j.max, 0.0f, 180.0f)));
        c.SetTargetAngularVelocity(glm::radians(j.speed));
        c.SetTargetAngle(glm::radians(j.goal));
        c.SetMotorState(state);
    } else if (j.type == Joint::Type::Slider) {
        auto& c                              = static_cast<JPH::SliderConstraint&>(*l.constraint);
        c.GetMotorSettings().mSpringSettings = spring;
        c.GetMotorSettings().SetForceLimit(force);
        c.SetMaxFrictionForce(j.friction);
        if (limits) c.SetLimits(std::min(j.min, 0.0f), std::max({j.max, 0.0f, std::min(j.min, 0.0f) + 1e-4f}));
        c.SetTargetVelocity(j.speed);
        c.SetTargetPosition(j.goal);
        c.SetMotorState(state);
    } else if (j.type == Joint::Type::Spring) {
        auto&       c      = static_cast<JPH::DistanceConstraint&>(*l.constraint);
        const float length = j.length > 0.0f ? j.length : l.length;
        c.SetDistance(length, length);
        c.SetLimitsSpringSettings(spring);
    }
}

void PhysicsWorld::Impl::breakJoints(const Scene& scene) {
    for (auto& [e, l] : links) {
        if (!l.constraint || l.joint.breakForce <= 0.0f) continue;
        float impulse = 0.0f;
        switch (l.joint.type) {
            case Joint::Type::Hinge: impulse = static_cast<JPH::HingeConstraint&>(*l.constraint).GetTotalLambdaPosition().Length(); break;
            case Joint::Type::Slider: {
                const auto&     c = static_cast<JPH::SliderConstraint&>(*l.constraint);
                const auto      p = c.GetTotalLambdaPosition();
                impulse = glm::length(glm::vec3(p[0], p[1], c.GetTotalLambdaPositionLimits() + c.GetTotalLambdaMotor()));
                break;
            }
            case Joint::Type::Ball: impulse = static_cast<JPH::PointConstraint&>(*l.constraint).GetTotalLambdaPosition().Length(); break;
            case Joint::Type::Spring: impulse = std::abs(static_cast<JPH::DistanceConstraint&>(*l.constraint).GetTotalLambdaPosition()); break;
            default: impulse = static_cast<JPH::FixedConstraint&>(*l.constraint).GetTotalLambdaPosition().Length(); break;
        }
        if (impulse / kStep <= l.joint.breakForce) continue;
        unlink(l);
        broken.push_back(scene.id(e));
    }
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
    for (auto& [other, l] : links) {
        if (l.a != e && l.b != e) continue;
        unlink(l);
        loose = true;
    }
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

entt::entity moverOf(const Scene& scene, entt::entity e) {
    entt::entity mover = entt::null;
    for (; e != entt::null; e = scene.parent(e)) {
        if (walks(scene, e)) return e;
        const RigidBody* body = scene.find<RigidBody>(e);
        if (body && body->type == RigidBody::Type::Dynamic) mover = e;
    }
    return mover;
}

PhysicsWorld::PhysicsWorld(const Scene& scene, const json* saved) {
    shapes::startJolt();
    impl_     = std::make_unique<Impl>(scene.environment.collision);
    Impl& w   = *impl_;
    w.gravity = scene.environment.gravity;
    w.floor   = scene.floor();
    w.createSystem(scene.entities().size() + 1);
    if (saved) w.restore(scene, *saved);
    else w.build(scene, scene.entities(), {});
    w.system->physics.OptimizeBroadPhase();
}

namespace {

// Of a body in a saved game: its id, where it is and was (3 numbers and 4 of the rotation each), how fast it moves and turns, and whether it sleeps.
constexpr size_t kBodyNumbers = 22;
// The same with names, as those of characters are, and as all were in older saved games.
json named(const json& n) {
    if (n.size() != kBodyNumbers) throw std::runtime_error("a body in the saved game is damaged");
    const auto some = [&](size_t first, size_t count) { return json(json::array_t(n.begin() + static_cast<std::ptrdiff_t>(first), n.begin() + static_cast<std::ptrdiff_t>(first + count))); };
    const auto pose = [&](size_t first) { return json{{"position", some(first, 3)}, {"rotation", some(first + 3, 4)}}; };
    return {{"id", n[0]}, {"now", pose(1)}, {"before", pose(8)}, {"velocity", some(15, 3)}, {"angular", some(18, 3)}, {"asleep", n[21]}};
}

}  // namespace

json PhysicsWorld::save(const Scene& scene) const {
    const Impl& w     = *impl_;
    const auto& state = w.system->physics.GetBodyInterface();
    json        bodies = json::array(), joints = json::array(), touching = json::array();
    const auto  pose = [](const Pose& p) { return json{{"position", SceneJson::toJson(p.position)}, {"rotation", SceneJson::toJson(p.rotation)}}; };
    std::vector<json> made(w.moving.size());
    const auto        describe = [&](const Impl::Body& b) {
        // There can be very many of these: their numbers one after the other, see named().
        if (!b.character) {
            JPH::Vec3 velocity, angular;
            state.GetLinearAndAngularVelocity(b.id, velocity, angular);
            json j = json::array();
            j.get_ref<json::array_t&>().reserve(kBodyNumbers);
            j.push_back(scene.id(b.entity));
            for (const Pose* p : {&b.current, &b.previous}) {
                for (int i = 0; i < 3; ++i) j.push_back(p->position[i]);
                for (const float x : {p->rotation.w, p->rotation.x, p->rotation.y, p->rotation.z}) j.push_back(x);
            }
            for (const JPH::Vec3 v : {velocity, angular}) for (int i = 0; i < 3; ++i) j.push_back(v[i]);
            j.push_back(!state.IsActive(b.id));
            return j;
        }
        json j = {{"id", scene.id(b.entity)}, {"now", pose(b.current)}, {"before", pose(b.previous)}};
        const Character::State& s = b.character->state();
        j["character"] = {{"velocity", SceneJson::toJson(s.velocity)}, {"grounded", s.grounded}, {"crouching", s.crouching}, {"airTime", std::min(s.airTime, 1e6f)},
                              {"jumpLeft", s.jumpLeft}, {"step", s.step}, {"lowered", s.lowered}, {"crouchHeight", s.crouchHeight}};
        return j;
    };
    ::jobs::parallelFor(made.size(), 64, [&](size_t begin, size_t end) { for (size_t i = begin; i < end; ++i) if (w.moving[i].entity != entt::null) made[i] = describe(w.moving[i]); });
    for (json& j : made) if (!j.is_null()) bodies.push_back(std::move(j));
    for (const auto& [e, l] : w.links) {
        if (!l.framed || !scene.registry().valid(e) || !scene.registry().valid(l.a) || (l.b != entt::null && !scene.registry().valid(l.b))) continue;
        joints.push_back({{"id", scene.id(e)}, {"a", scene.id(l.a)}, {"b", l.b == entt::null ? 0 : scene.id(l.b)}, {"inA", pose({l.inA.position, l.inA.rotation})},
                          {"inB", pose({l.inB.position, l.inB.rotation})}, {"length", l.length}});
    }
    std::vector<std::tuple<EntityId, EntityId, bool>> pairs;
    for (const auto& [k, p] : w.pairs) pairs.emplace_back(p.a, p.b, p.trigger);
    std::sort(pairs.begin(), pairs.end());
    for (const auto& [a, b, trigger] : pairs) touching.push_back({a, b, trigger});
    return {{"rest", w.accumulator}, {"bodies", std::move(bodies)}, {"joints", std::move(joints)}, {"touching", std::move(touching)}};
}

void PhysicsWorld::Impl::restore(const Scene& scene, const json& saved) {
    const auto pose = [](const json& j) {
        Pose p{};
        SceneJson::read(j, "position", p.position);
        SceneJson::read(j, "rotation", p.rotation);
        return p;
    };
    const auto find = [&](const json& id) { return scene.findById(id.get<EntityId>()); };
    std::unordered_map<entt::entity, Kept> kept;
    std::vector<entt::entity>              asleep;
    for (const json& body : saved.at("bodies")) {
        const json  own = body.is_array() ? named(body) : json();
        const json& j   = body.is_array() ? own : body;
        const entt::entity e = find(j.at("id"));
        if (e == entt::null) continue;
        glm::vec3 velocity(0.0f), angular(0.0f);
        SceneJson::read(j, "velocity", velocity);
        SceneJson::read(j, "angular", angular);
        Kept& k = kept[e];
        k       = {pose(j.at("before")), pose(j.at("now")), toJolt(velocity), toJolt(angular), true};
        if (const auto c = j.find("character"); c != j.end()) {
            Character::State& s = k.character.emplace();
            SceneJson::read(*c, "velocity", s.velocity);
            s.grounded  = c->value("grounded", false);
            s.crouching = c->value("crouching", false);
            for (const auto& [name, value] : std::initializer_list<std::pair<const char*, float*>>{{"airTime", &s.airTime}, {"jumpLeft", &s.jumpLeft}, {"step", &s.step}, {"lowered", &s.lowered}, {"crouchHeight", &s.crouchHeight}})
                SceneJson::read(*c, name, *value, -1e6f, 1e6f);
        }
        if (j.value("asleep", false)) asleep.push_back(e);
    }
    // Where joints hold is decided when they are made, not by where things are now.
    for (const json& j : saved.at("joints")) {
        const entt::entity e = find(j.at("id")), a = find(j.at("a"));
        const EntityId     to = j.at("b").get<EntityId>();
        const entt::entity b  = to ? scene.findById(to) : entt::entity{entt::null};
        if (e == entt::null || a == entt::null || (to && b == entt::null) || !scene.has<Joint>(e)) continue;
        const Pose inA = pose(j.at("inA")), inB = pose(j.at("inB"));
        Link&      l = links[e];
        l.joint      = *scene.find<Joint>(e);
        l.a          = a;
        l.b          = b;
        l.framed     = true;
        l.inA        = {inA.position, inA.rotation, glm::vec3(1.0f)};
        l.inB        = {inB.position, inB.rotation, glm::vec3(1.0f)};
        SceneJson::read(j, "length", l.length, 0.0f, 1e6f);
    }
    build(scene, scene.entities(), kept);
    for (const entt::entity e : asleep) if (const auto it = bodies.find(e); it != bodies.end()) interface().DeactivateBody(it->second.id);
    // What touched already does not begin to do so again. If it no longer does, that is noticed in the first steps.
    const auto body = [&](EntityId id) {
        if (id == 0) return floorBody;
        const auto it = bodies.find(scene.findById(id));
        return it == bodies.end() ? JPH::BodyID::cInvalidBodyID : it->second.id.GetIndexAndSequenceNumber();
    };
    for (const json& j : saved.at("touching")) {
        const auto     a = j.at(0).get<EntityId>(), b = j.at(1).get<EntityId>();
        const uint64_t k = uint64_t(std::min(a, b)) << 32 | std::max(a, b);
        pairs[k] = {0, a, b, body(a), body(b), j.at(2).get<bool>(), true, 0};
        resting.push_back(k);
    }
    SceneJson::read(saved, "rest", accumulator, 0.0f, kStep);
}

PhysicsWorld::~PhysicsWorld() = default;

const std::vector<Contact>& PhysicsWorld::contacts() const { return impl_->contacts; }

const std::vector<EntityId>& PhysicsWorld::brokenJoints() const { return impl_->broken; }

void PhysicsWorld::jointChanged(const Scene& scene, entt::entity e) {
    impl_->link(scene, e);
    impl_->connect(scene);
}

float PhysicsWorld::jointPosition(const Scene& scene, entt::entity e) const {
    const auto it = impl_->links.find(e);
    if (it == impl_->links.end() || !it->second.constraint) return 0.0f;
    const Impl::Link& l = it->second;
    if (l.joint.type == Joint::Type::Hinge) return glm::degrees(static_cast<const JPH::HingeConstraint&>(*l.constraint).GetCurrentAngle());
    if (l.joint.type == Joint::Type::Slider) return static_cast<const JPH::SliderConstraint&>(*l.constraint).GetCurrentPosition();
    if (l.joint.type != Joint::Type::Spring) return 0.0f;
    const auto at = [&](entt::entity body, const glm::vec3& p) {
        const WorldTransform t = body == entt::null ? WorldTransform{} : scene.world(body);
        return t.position + t.rotation * p;
    };
    return glm::distance(at(l.a, l.inA.position), at(l.b, l.inB.position));
}

std::function<PhysicsWorld::Ready()> PhysicsWorld::prepare(const MeshRenderer& mesh, const RigidBody& body, const glm::vec3& scale, bool moving) const {
    if (mesh.modelPath.empty() || mesh.modelId < 0 || body.shape != RigidBody::Shape::Mesh) return {};
    const shapes::Key key = shapes::keyOf(&mesh, &body, scale, moving ? shapes::Use::Solid : shapes::Use::Surface);
    if (impl_->made.count(key)) return {};
    return [key, scale, moving, model = std::make_shared<const shapes::Geometry>(shapes::geometryOf(mesh.modelId))]() -> Ready {
        const JPH::Ref<JPH::Shape> shape = shapes::make(*model, scale, moving);
        return [key, shape](PhysicsWorld& world) { world.impl_->made.try_emplace(key, shape); };
    };
}

void PhysicsWorld::forgetShapes() {
    std::erase_if(impl_->made, [](const auto& s) { return s.second->GetRefCount() == 1; });
}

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

void PhysicsWorld::moved(const Scene& scene, entt::entity e, bool smooth) {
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
            if (!stays) b.previous.position = b.current.position = b.written = now.position, b.glide = glm::vec3(0.0f);
            if (b.child) b.parent = scene.frame(x);
            continue;
        }
        if (it->second.moving != SIZE_MAX && w.moving[it->second.moving].remote) {
            Impl::Body& b = w.moving[it->second.moving];
            b.goal        = {now.position, now.rotation};
            b.drive       = smooth ? 2 : 0;
            if (smooth) continue;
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
    if (const JPH::BodyID id = impl_->bodyOf(scene, e); impl_->isFree(id)) impl_->interface().SetLinearVelocity(id, toJolt(impl_->allowed(id, v, 0)));
}

void PhysicsWorld::setAngularVelocity(const Scene& scene, entt::entity e, const glm::vec3& v) {
    if (impl_->characterOf(scene, e)) return;
    if (const JPH::BodyID id = impl_->bodyOf(scene, e); impl_->isFree(id)) impl_->interface().SetAngularVelocity(id, toJolt(impl_->allowed(id, v, 3)));
}

void PhysicsWorld::applyImpulse(const Scene& scene, entt::entity e, const glm::vec3& impulse, const std::optional<glm::vec3>& point) {
    if (Character* c = impl_->characterOf(scene, e)) {
        c->state().velocity += impulse / c->mass();
        return;
    }
    const JPH::BodyID id = impl_->bodyOf(scene, e);
    if (!impl_->isFree(id)) return;
    if (point) impl_->interface().AddImpulse(id, toJolt(impulse), toJoltPosition(*point));
    else impl_->interface().AddImpulse(id, toJolt(impulse));
}

bool PhysicsWorld::grounded(const Scene& scene, entt::entity e) const {
    const auto it = impl_->bodies.find(moverOf(scene, e));
    return it == impl_->bodies.end() || it->second.moving == SIZE_MAX || impl_->onGround(impl_->moving[it->second.moving]);
}

glm::vec3 PhysicsWorld::feet(const Scene& scene, entt::entity e) const {
    const glm::vec3 at = scene.world(e).position;
    const auto      it = impl_->bodies.find(e);
    if (it == impl_->bodies.end() || it->second.moving == SIZE_MAX) return at;
    if (const Character* c = impl_->moving[it->second.moving].character.get()) return at - glm::vec3(0.0f, c->standing() * 0.5f, 0.0f);
    JPH::BodyLockRead lock(impl_->system->physics.GetBodyLockInterface(), it->second.id);
    return lock.Succeeded() ? glm::vec3(at.x, lock.GetBody().GetWorldSpaceBounds().mMin.GetY(), at.z) : at;
}

bool PhysicsWorld::crouching(const Scene& scene, entt::entity e) const {
    const Character* c = impl_->characterOf(scene, e);
    return c && c->state().crouching;
}

const JPH::Shape* PhysicsWorld::crouchedShape(const Scene& scene, entt::entity e) const {
    const Character* c = impl_->characterOf(scene, e);
    return c ? c->crouched() : nullptr;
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

std::optional<RayHit> PhysicsWorld::raycast(const Scene& scene, const glm::vec3& origin, const glm::vec3& direction, float distance, entt::entity ignored,
                                            std::span<const std::string> layers) const {
    const Impl& w      = *impl_;
    const float length = glm::length(direction);
    if (!(length > 1e-6f) || !(distance > 0.0f)) return std::nullopt;
    const JPH::BodyID   skip  = w.ignoredBody(scene, ignored);
    const glm::vec3     along = direction / length * distance;
    const JPH::RRayCast ray(toJoltPosition(origin), toJolt(along));
    JPH::RayCastResult  hit;
    if (!w.system->physics.GetNarrowPhaseQuery().CastRay(ray, hit, {}, LayerMask(w.maskOf(layers)), SolidFilter(skip))) return std::nullopt;
    RayHit result{entt::null, origin + along * hit.mFraction, {}, distance * hit.mFraction};
    if (const auto it = w.owners.find(hit.mBodyID.GetIndexAndSequenceNumber()); it != w.owners.end() && it->second) result.entity = scene.findById(it->second);
    JPH::BodyLockRead lock(w.system->physics.GetBodyLockInterface(), hit.mBodyID);
    if (lock.Succeeded()) result.normal = fromJolt(lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, ray.GetPointOnRay(hit.mFraction)));
    return result;
}

namespace {
JPH::Ref<JPH::Shape> shapeOf(const Probe& p) {
    if (!p.isBox()) return new JPH::SphereShape(std::max(p.radius, 1e-3f));
    const glm::vec3 half = glm::max(glm::abs(p.box) * 0.5f, glm::vec3(1e-3f));
    return new JPH::BoxShape(toJolt(half), std::min({half.x, half.y, half.z, 0.05f}) * 0.5f);
}
}  // namespace

std::optional<RayHit> PhysicsWorld::sweep(const Scene& scene, const Probe& probe, const glm::vec3& origin, const glm::vec3& direction, float distance, entt::entity ignored,
                                          std::span<const std::string> layers) const {
    const Impl& w      = *impl_;
    const float length = glm::length(direction);
    if (!(length > 1e-6f) || !(distance > 0.0f)) return std::nullopt;
    const JPH::Ref<JPH::Shape> shape = shapeOf(probe);
    const glm::vec3            along = direction / length * distance;
    const JPH::RVec3           start = toJoltPosition(origin);
    const JPH::RShapeCast      cast(shape, JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sRotationTranslation(toJolt(glm::normalize(probe.rotation)), start), toJolt(along));
    JPH::ShapeCastSettings     settings;
    settings.mReturnDeepestPoint = true;
    settings.mBackFaceModeConvex = JPH::EBackFaceMode::CollideWithBackFaces;  // or it would not find what it starts in
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> hit;
    w.system->physics.GetNarrowPhaseQuery().CastShape(cast, settings, start, hit, {}, LayerMask(w.maskOf(layers)), SolidFilter(w.ignoredBody(scene, ignored)));
    if (!hit.HadHit()) return std::nullopt;
    const float     part = std::clamp(hit.mHit.mFraction, 0.0f, 1.0f);
    const glm::vec3 axis = fromJolt(hit.mHit.mPenetrationAxis);
    RayHit          result{entt::null, origin + fromJolt(hit.mHit.mContactPointOn2), glm::length(axis) > 1e-9f ? -glm::normalize(axis) : -direction / length, distance * part};
    if (const auto it = w.owners.find(hit.mHit.mBodyID2.GetIndexAndSequenceNumber()); it != w.owners.end() && it->second) result.entity = scene.findById(it->second);
    return result;
}

std::vector<entt::entity> PhysicsWorld::overlap(const Scene& scene, const Probe& probe, const glm::vec3& at, entt::entity ignored, std::span<const std::string> layers) const {
    class Bodies final : public JPH::CollideShapeCollector {
    public:
        void AddHit(const JPH::CollideShapeResult& r) override { if (ids.empty() || ids.back() != r.mBodyID2) ids.push_back(r.mBodyID2); }
        std::vector<JPH::BodyID> ids;
    };
    const Impl&                w     = *impl_;
    const JPH::Ref<JPH::Shape> shape = shapeOf(probe);
    const JPH::RVec3           place = toJoltPosition(at);
    Bodies                     hits;
    w.system->physics.GetNarrowPhaseQuery().CollideShape(shape, JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sRotationTranslation(toJolt(glm::normalize(probe.rotation)), place), {}, place, hits, {},
                                                         LayerMask(w.maskOf(layers)), SolidFilter(w.ignoredBody(scene, ignored)));
    std::vector<EntityId> found;
    for (const JPH::BodyID& id : hits.ids) if (const auto it = w.owners.find(id.GetIndexAndSequenceNumber()); it != w.owners.end() && it->second) found.push_back(it->second);
    std::sort(found.begin(), found.end());
    found.erase(std::unique(found.begin(), found.end()), found.end());
    std::vector<entt::entity> list;
    for (const EntityId id : found) if (const entt::entity e = scene.findById(id); e != entt::null) list.push_back(e);
    return list;
}

float PhysicsWorld::clearance(const glm::vec3& from, const glm::vec3& to, float radius) const {
    class StaticOnly final : public JPH::ObjectLayerFilter {
        bool ShouldCollide(JPH::ObjectLayer layer) const override { return layer < kMovingLayer || layer == kFloorLayer; }
    };
    const JPH::SphereShape shape(radius);
    shape.SetEmbedded();
    const JPH::RShapeCast cast(&shape, JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sTranslation(toJoltPosition(from)), toJolt(to - from));
    JPH::ClosestHitCollisionCollector<JPH::CastShapeCollector> hit;
    impl_->system->physics.GetNarrowPhaseQuery().CastShape(cast, {}, cast.mCenterOfMassStart.GetTranslation(), hit, JPH::SpecifiedBroadPhaseLayerFilter(kStaticBroad), StaticOnly());
    return hit.HadHit() ? std::clamp(hit.mHit.mFraction, 0.0f, 1.0f) : 1.0f;
}

std::vector<PhysicsWorld::Overlap> PhysicsWorld::overlaps(const Scene& scene, float depth) const {
    const Impl& w       = *impl_;
    const auto& bodies  = w.system->physics.GetBodyInterface();
    std::set<std::pair<EntityId, EntityId>> joined;  // those of joints can be inside of each other
    for (const auto& [e, l] : w.links) {
        if (l.a == entt::null || l.b == entt::null || l.joint.collide) continue;
        joined.insert(std::minmax(scene.id(l.a), scene.id(l.b)));
    }
    std::map<std::pair<EntityId, EntityId>, Overlap> found;
    for (const Impl::Body& b : w.moving) {
        if (b.entity == entt::null) continue;
        JPH::CollideShapeSettings settings;
        settings.mActiveEdgeMode = JPH::EActiveEdgeMode::CollideWithAll;
        JPH::AllHitCollisionCollector<JPH::CollideShapeCollector> hits;
        const JPH::ObjectLayer layer = bodies.GetObjectLayer(b.id);
        w.system->physics.GetNarrowPhaseQuery().CollideShape(bodies.GetShape(b.id), JPH::Vec3::sReplicate(1.0f), bodies.GetCenterOfMassTransform(b.id), settings, JPH::RVec3::sZero(), hits,
                                                             w.system->physics.GetDefaultBroadPhaseLayerFilter(layer), w.system->physics.GetDefaultLayerFilter(layer), SolidFilter(b.id));
        for (const JPH::CollideShapeResult& h : hits.mHits) {
            if (h.mPenetrationDepth < depth) continue;
            const auto owner = w.owners.find(h.mBodyID2.GetIndexAndSequenceNumber());
            if (owner == w.owners.end()) continue;
            const EntityId     mine = scene.id(b.entity), its = owner->second;
            const entt::entity other = its ? scene.findById(its) : entt::entity{entt::null};
            if ((its && other == entt::null) || mine == its) continue;
            const entt::entity mover = other == entt::null ? other : moverOf(scene, other);
            if (joined.contains(std::minmax(mine, mover == entt::null ? its : scene.id(mover)))) continue;
            Overlap& o = found[std::minmax(mine, its)];
            if (o.a == entt::null || h.mPenetrationDepth > o.depth) o = {b.entity, other, h.mPenetrationDepth};
        }
    }
    std::vector<Overlap> list;
    for (const auto& [ids, o] : found) list.push_back(o);
    return list;
}

std::optional<entt::entity> PhysicsWorld::touching(const Scene& scene, const glm::vec3& point, float radius) const {
    const Impl&            w = *impl_;
    const JPH::SphereShape shape(radius);
    shape.SetEmbedded();
    JPH::ClosestHitCollisionCollector<JPH::CollideShapeCollector> hit;
    w.system->physics.GetNarrowPhaseQuery().CollideShape(&shape, JPH::Vec3::sReplicate(1.0f), JPH::RMat44::sTranslation(toJoltPosition(point)), {}, JPH::RVec3::sZero(), hit, {}, {}, SolidFilter({}));
    if (!hit.HadHit()) return std::nullopt;
    const auto owner = w.owners.find(hit.mHit.mBodyID2.GetIndexAndSequenceNumber());
    return owner != w.owners.end() && owner->second ? scene.findById(owner->second) : entt::entity{entt::null};
}

bool PhysicsWorld::touched(const Scene& scene, entt::entity e, float distance) const {
    const Impl& w  = *impl_;
    JPH::BodyID id = w.bodyOf(scene, e);
    if (const auto it = w.bodies.find(e); id.IsInvalid() && it != w.bodies.end()) id = it->second.id;
    if (id.IsInvalid()) return false;
    const auto&               bodies = w.system->physics.GetBodyInterface();
    JPH::CollideShapeSettings settings;
    settings.mMaxSeparationDistance = distance;
    JPH::AnyHitCollisionCollector<JPH::CollideShapeCollector> hit;
    w.system->physics.GetNarrowPhaseQuery().CollideShape(bodies.GetShape(id), JPH::Vec3::sReplicate(1.0f), bodies.GetCenterOfMassTransform(id), settings, JPH::RVec3::sZero(), hit, {}, {}, SolidFilter(id));
    return hit.HadHit();
}

std::optional<CharacterPlace> PhysicsWorld::character(const Scene& scene, entt::entity e) const {
    const auto it = impl_->bodies.find(e);
    if (it == impl_->bodies.end() || it->second.moving == SIZE_MAX || !impl_->moving[it->second.moving].character) return std::nullopt;
    return impl_->placeOf(scene, *impl_->moving[it->second.moving].character);
}

std::vector<CharacterPlace> PhysicsWorld::correct(const Scene& scene, entt::entity e, const CharacterPlace& at, std::span<const CharacterStep> again) {
    constexpr float             kFar = 2.0f;  // metres: that is another place, not a small mistake
    Impl&                       w    = *impl_;
    std::vector<CharacterPlace> places;
    const auto                  it     = w.bodies.find(e);
    const PlayerController*     player = scene.find<PlayerController>(e);
    if (!player || it == w.bodies.end() || it->second.moving == SIZE_MAX || !w.moving[it->second.moving].character) return places;
    Impl::Body& b = w.moving[it->second.moving];
    b.character->restore(at.position, at.rotation, at.state, *w.system->tempAllocator);
    for (const CharacterStep& s : again) {
        w.doStep(*player, b, s);
        places.push_back(w.placeOf(scene, *b.character));
    }
    b.previous = b.current = w.poseOf(b);
    b.glide    = b.written - b.current.position;
    b.moved    = true;
    if (glm::length(b.glide) > kFar) b.glide = glm::vec3(0.0f);
    return places;
}

void PhysicsWorld::update(Scene& scene, float deltaSeconds, const PlayerInput& input, const CharacterMoves& moves, const CharacterDrivers* drivers,
                          const std::function<void(float)>& beforeStep) {
    PROFILE("Physics");
    Impl&                    w = *impl_;
    std::vector<PlayerInput> own;
    if (w.gravity != scene.environment.gravity) {  // a script has changed it
        w.gravity = scene.environment.gravity;
        w.system->physics.SetGravity(JPH::Vec3(0, -w.gravity, 0));
        JPH::BodyIDVector all;
        w.system->physics.GetBodies(all);
        if (!all.empty()) w.interface().ActivateBodies(all.data(), static_cast<int>(all.size()));
    }
    w.contacts.clear();
    w.broken.clear();
    w.clearGaps();
    w.jumpQueued |= input.jump;  // remembered until a step runs
    w.accumulator = std::min(w.accumulator + deltaSeconds, kStep * kMaxSteps);

    // Writes where the bodies are to the scene: at this part of the way from the step before to the last one.
    const auto write = [&](Impl::Body& b, float t, float seconds) {
        b.moved = b.previous.position != b.current.position || b.previous.rotation != b.current.rotation || b.glide != glm::vec3(0.0f);
        Transform&      transform = scene.transform(b.entity);
        const glm::vec3 scale     = transform.scale;
        glm::vec3       position  = glm::mix(b.previous.position, b.current.position, t);
        glm::quat       rotation  = glm::slerp(b.previous.rotation, b.current.rotation, t);
        if (b.glide != glm::vec3(0.0f)) {
            b.glide *= std::exp(-12.0f * seconds);
            if (glm::length(b.glide) < 1e-3f) b.glide = glm::vec3(0.0f);
            position += b.glide;
        }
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
    const auto writeAll = [&](float t, float seconds) {
        jobs::parallelFor(w.moving.size(), 256, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                Impl::Body& b = w.moving[i];
                if (b.moved && !b.carried && !b.remote) write(b, t, seconds);  // else asleep
            }
        });
        // Those beneath other moving bodies come after them, and change even when they stand still.
        if (w.carriedChanged) {
            w.carriedChanged = false;
            w.carried.clear();
            for (size_t i = 0; i < w.moving.size(); ++i) if (w.moving[i].carried) w.carried.push_back(i);
            std::stable_sort(w.carried.begin(), w.carried.end(), [&](size_t x, size_t y) { return scene.depth(w.moving[x].entity) < scene.depth(w.moving[y].entity); });
        }
        for (const size_t i : w.carried) if (!w.moving[i].remote) write(w.moving[i], t, seconds);
    };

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
        if (beforeStep) {
            writeAll(1.0f, 0.0f);
            beforeStep(kStep);
            w.clearGaps();
        }
        const PlayerInput wanted{input.move, w.jumpQueued, input.sprint, input.crouch, input.walk};
        if (drivers) drivers->begin();
        for (Impl::Body& b : w.moving) {
            if (b.remote) {
                if (b.drive <= 0) continue;
                w.interface().MoveKinematic(b.id, toJoltPosition(b.goal.position), toJolt(b.goal.rotation), kStep * static_cast<float>(left));
                if (left == 1) --b.drive;
            } else if (b.character) {
                const PlayerController* player = scene.find<PlayerController>(b.entity);
                const auto              guided = moves.find(b.entity);
                if (scene.has<Navigator>(b.entity)) {
                    PlayerController p = player ? *player : PlayerController{};
                    PlayerInput      in;
                    if (guided != moves.end()) {
                        p.moveSpeed = guided->second.speed, p.acceleration = guided->second.acceleration, p.turnSpeed = guided->second.turnSpeed;
                        in.move     = guided->second.move;
                    }
                    w.drivePlayer(p, b, in, left);
                } else if (own.clear(); player && drivers && drivers->inputs(b.entity, own)) {
                    for (const PlayerInput& i : own) {
                        const CharacterStep s = w.drivePlayer(*player, b, i, left);
                        drivers->done(b.entity, s);
                    }
                } else if (player) w.drivePlayer(*player, b, wanted, left);
            } else w.drivePushed(b, left);
        }
        w.follow(scene);
        w.jumpQueued = false;
        const bool exact = w.system->physics.GetNumActiveBodies(JPH::EBodyType::RigidBody) < kVeryMany;
        if (JPH::PhysicsSettings s = w.system->physics.GetPhysicsSettings(); s.mDeterministicSimulation != exact) {
            s.mDeterministicSimulation = exact;
            w.system->physics.SetPhysicsSettings(s);
        }
        w.system->physics.Update(kStep, 1, w.system->tempAllocator.get(), &w.jobs);
        w.sortContacts(scene);
        w.breakJoints(scene);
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
    writeAll(w.accumulator / kStep, deltaSeconds);
}
