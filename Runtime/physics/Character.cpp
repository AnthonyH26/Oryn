#include "physics/Character.h"

#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Body/BodyLock.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/CylinderShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/Collision/Shape/SphereShape.h>
#include <Jolt/Physics/Collision/Shape/StaticCompoundShape.h>

#include <glm/gtc/constants.hpp>

#include <algorithm>
#include <cmath>

namespace {

constexpr float kLongAgo = 1e9f;

JPH::Vec3 toJolt(const glm::vec3& v) { return {v.x, v.y, v.z}; }
glm::vec3 fromJolt(JPH::Vec3Arg v) { return {v.GetX(), v.GetY(), v.GetZ()}; }

// What it can stand on and bump into: everything that a moving body can, except for trigger areas.
class SolidLayers final : public JPH::ObjectLayerFilter {
public:
    SolidLayers(const JPH::PhysicsSystem& system, JPH::ObjectLayer layer, JPH::ObjectLayer triggers) : filter_(system.GetDefaultLayerFilter(layer)), triggers_(triggers) {}
    bool ShouldCollide(JPH::ObjectLayer other) const override { return (other < triggers_ || other >= triggers_ + CollisionLayers::kMax) && filter_.ShouldCollide(other); }

private:
    JPH::DefaultObjectLayerFilter filter_;
    JPH::ObjectLayer              triggers_;
};

// What lies on a character is held up by its body like by any other. It must not keep it from walking, and would never come
// to rest if it was pushed, too. Only on the way up it is in the way.
class LoadIsNoObstacle final : public JPH::CharacterContactListener {
public:
    bool OnContactValidate(const JPH::CharacterVirtual* c, const JPH::BodyID& id, const JPH::SubShapeID&) override {
        if (c->GetLinearVelocity().GetY() > 0.1f) return true;
        const JPH::PhysicsSystem&  system = *static_cast<const JPH::PhysicsSystem*>(reinterpret_cast<const void*>(c->GetUserData()));
        const JPH::BodyLockRead    lock(system.GetBodyLockInterfaceNoLock(), id);  // called in between steps, by one thread
        if (!lock.Succeeded() || !lock.GetBody().IsDynamic()) return true;
        const JPH::AABox own = c->GetTransformedShape().GetWorldSpaceBounds();
        return lock.GetBody().GetWorldSpaceBounds().mMin.GetY() < own.GetCenter().GetY() + 0.7f * own.GetExtent().GetY();
    }
} loadIsNoObstacle;

JPH::RefConst<JPH::Shape> together(const JPH::Shape* own, const std::vector<Character::Part>& parts, float top = 1e30f, float lowered = 0.0f) {
    if (parts.empty()) return own;
    JPH::StaticCompoundShapeSettings all;
    all.AddShape(JPH::Vec3::sZero(), JPH::Quat::sIdentity(), own);
    // What is worn on the head goes down with it.
    for (const Character::Part& p : parts) all.AddShape(p.position - JPH::Vec3(0, p.position.GetY() > top ? lowered : 0.0f, 0), p.rotation, p.shape);
    const auto result = all.Create();
    return result.IsValid() ? result.Get() : JPH::RefConst<JPH::Shape>(own);
}

// As wide as the shape, but only this part of its height, from the bottom.
JPH::Ref<JPH::Shape> lower(const JPH::Shape& shape, float part) {
    const JPH::AABox box    = shape.GetLocalBounds();
    const JPH::Vec3  half   = box.GetExtent(), center = shape.GetCenterOfMass() + box.GetCenter();
    const float      h      = std::max(half.GetY() * part, 0.02f);
    const float      radius = std::max(std::min(half.GetX(), half.GetZ()), 0.01f);
    JPH::Ref<JPH::Shape> made;
    if (shape.GetSubType() != JPH::EShapeSubType::Capsule) made = new JPH::CylinderShape(h, radius, 0.1f * std::min(h, radius));
    else if (h > radius * 1.01f) made = new JPH::CapsuleShape(h - radius, radius);
    else made = new JPH::SphereShape(h);
    return new JPH::RotatedTranslatedShape(center - JPH::Vec3(0, half.GetY() - h, 0), JPH::Quat::sIdentity(), made);
}

}  // namespace

Character::Character(JPH::PhysicsSystem& system, JPH::ObjectLayer layer, JPH::ObjectLayer triggers, Shape shape, float mass, const glm::vec3& position,
                     const glm::quat& rotation, const State& state)
    : system_(system), layer_(layer), triggers_(triggers), shape_(std::move(shape)), state_(state) {
    standingAll_ = together(shape_.own, shape_.parts);
    height_      = shape_.own->GetLocalBounds().GetSize().GetY();

    JPH::CharacterVirtualSettings s;
    s.mShape          = shape_.own;
    s.mInnerBodyShape = standingAll_;
    s.mInnerBodyLayer = layer;
    s.mMass           = std::max(mass, 0.01f);
    // Triangle meshes have edges within flat ground, on which it would trip.
    s.mEnhancedInternalEdgeRemoval = true;
    body_ = new JPH::CharacterVirtual(&s, JPH::RVec3(position.x, position.y, position.z), JPH::Quat(rotation.x, rotation.y, rotation.z, rotation.w), &system);
    body_->SetUserData(reinterpret_cast<uint64_t>(&system));
    body_->SetListener(&loadIsNoObstacle);
    system.GetBodyInterface().SetFriction(id(), 0.6f);
    if (state_.crouching) {  // there may be no room to stand
        makeCrouched(state_.crouchHeight);
        JPH::TempAllocatorMalloc memory;
        body_->SetShape(crouched_, FLT_MAX, {}, {}, {}, {}, memory);
        body_->SetInnerBodyShape(crouchedAll_);
    }
}

Character::~Character() = default;

glm::vec3 Character::position() const {
    const JPH::RVec3 p = body_->GetPosition();
    return {static_cast<float>(p.GetX()), static_cast<float>(p.GetY()), static_cast<float>(p.GetZ())};
}

glm::quat Character::rotation() const {
    const JPH::Quat q = body_->GetRotation();
    return {q.GetW(), q.GetX(), q.GetY(), q.GetZ()};
}

std::vector<JPH::BodyID> Character::touching() const {
    std::vector<JPH::BodyID> all;
    for (const Touched& t : touched_) all.push_back(t.body);
    return all;
}

void Character::place(const glm::vec3& shownAt, const glm::quat& rotation) {
    const glm::vec3 p = shownAt - glm::vec3(0.0f, state_.step, 0.0f);
    if (glm::distance(p, position()) > 1e-4f) {
        state_.grounded = false;  // to be found out
        state_.step     = 0.0f;
        body_->SetPosition(JPH::RVec3(shownAt.x, shownAt.y, shownAt.z));
    }
    body_->SetRotation(JPH::Quat(rotation.x, rotation.y, rotation.z, rotation.w));
}

void Character::restore(const glm::vec3& position, const glm::quat& rotation, const State& state, JPH::TempAllocator& memory) {
    const SolidLayers layers(system_, layer_, triggers_);
    const auto        broad = system_.GetDefaultBroadPhaseLayerFilter(layer_);
    body_->SetPosition(JPH::RVec3(position.x, position.y, position.z));
    body_->SetRotation(JPH::Quat(rotation.x, rotation.y, rotation.z, rotation.w).Normalized());
    if (state.crouching != state_.crouching || (state.crouching && state.crouchHeight != state_.crouchHeight)) {
        if (state.crouching) makeCrouched(state.crouchHeight);
        body_->SetShape(state.crouching ? crouched_ : JPH::RefConst<JPH::Shape>(shape_.own), FLT_MAX, broad, layers, {}, {}, memory);
        body_->SetInnerBodyShape(state.crouching ? crouchedAll_ : standingAll_);
    }
    state_ = state;
    body_->RefreshContacts(broad, layers, {}, {}, memory);
}

void Character::settle(JPH::TempAllocator& memory) {
    if (state_.grounded || state_.velocity.y > 0.0f) return;
    const SolidLayers layers(system_, layer_, triggers_);
    const auto        broad = system_.GetDefaultBroadPhaseLayerFilter(layer_);
    const JPH::RVec3  at    = body_->GetPosition();
    body_->RefreshContacts(broad, layers, {}, {}, memory);
    state_.grounded = body_->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround ||
                      (body_->StickToFloor(JPH::Vec3(0, -0.1f, 0), broad, layers, {}, {}, memory) && body_->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround);
    body_->SetPosition(at);
}

void Character::turnBy(float angle) {
    if (std::abs(angle) > 1e-6f) body_->SetRotation((JPH::Quat::sRotation(JPH::Vec3::sAxisY(), angle) * body_->GetRotation()).Normalized());
}

// Whether there is something to stand on right below its middle.
bool Character::floorBelow(float reach) const {
    const JPH::RVec3    from = body_->GetPosition();
    const float         feet = shape_.own->GetCenterOfMass().GetY() + shape_.own->GetLocalBounds().mMin.GetY();
    const JPH::RRayCast ray(from, JPH::Vec3(0, feet - reach, 0));
    JPH::RayCastResult  hit;
    if (!system_.GetNarrowPhaseQuery().CastRay(ray, hit, system_.GetDefaultBroadPhaseLayerFilter(layer_), SolidLayers(system_, layer_, triggers_), JPH::IgnoreSingleBodyFilter(id()))) return false;
    const JPH::BodyLockRead lock(system_.GetBodyLockInterface(), hit.mBodyID);
    return lock.Succeeded() && !body_->IsSlopeTooSteep(lock.GetBody().GetWorldSpaceSurfaceNormal(hit.mSubShapeID2, ray.GetPointOnRay(hit.mFraction)));
}

// Mass of the heaviest thing that its head pushes against; 0 if there is nothing that could be moved.
float Character::loadAbove() const {
    float most = 0.0f;
    for (const JPH::CharacterVirtual::Contact& c : body_->GetActiveContacts()) {
        if (!c.mHadCollision || std::abs(c.mContactNormal.GetY()) < 0.5f || c.mPosition.GetY() < body_->GetCenterOfMassPosition().GetY()) continue;
        if (c.mMotionTypeB != JPH::EMotionType::Dynamic) return 0.0f;
        const JPH::BodyLockRead lock(system_.GetBodyLockInterface(), c.mBodyB);
        if (lock.Succeeded()) most = std::max(most, 1.0f / std::max(lock.GetBody().GetMotionProperties()->GetInverseMass(), 1e-6f));
    }
    return most;
}

void Character::makeCrouched(float part) {
    const float lost    = height_ * (1.0f - part);
    const float top     = shape_.own->GetCenterOfMass().GetY() + shape_.own->GetLocalBounds().mMax.GetY() - lost;
    crouched_           = lower(*shape_.own, part);
    crouchedAll_        = together(crouched_, shape_.parts, top, lost);
    state_.crouchHeight = part;
}

void Character::crouch(const PlayerController& p, bool wanted, JPH::TempAllocator& memory) {
    if (wanted == state_.crouching && (!wanted || p.crouchHeight == state_.crouchHeight)) return;
    const SolidLayers layers(system_, layer_, triggers_);
    const auto        broad = system_.GetDefaultBroadPhaseLayerFilter(layer_);
    if (wanted) {
        if (!crouched_ || p.crouchHeight != state_.crouchHeight) makeCrouched(p.crouchHeight);
        body_->SetShape(crouched_, FLT_MAX, broad, layers, {}, {}, memory);
    } else if (!body_->SetShape(shape_.own, 0.03f, broad, layers, {}, {}, memory)) return;  // no room to stand up
    body_->SetInnerBodyShape(wanted ? crouchedAll_ : standingAll_);
    state_.crouching = wanted;
    woke_            = glm::vec3(1e30f);  // what lies on its head has to notice
}

void Character::step(const PlayerController& p, const PlayerInput& input, const std::optional<glm::vec3>& by, float turn, float gravity, float dt, JPH::TempAllocator& memory) {
    using Ground = JPH::CharacterBase::EGroundState;
    State&            s = state_;
    const SolidLayers layers(system_, layer_, triggers_);
    const auto        broad = system_.GetDefaultBroadPhaseLayerFilter(layer_);
    body_->SetMaxSlopeAngle(glm::radians(p.maxSlope));
    body_->SetMaxStrength(p.pushForce);
    crouch(p, input.crouch, memory);

    glm::vec3 ground(0.0f);  // its velocity
    if (s.grounded) {
        body_->UpdateGroundVelocity();
        ground = fromJolt(body_->GetGroundVelocity());
        if (s.velocity.y - ground.y > 0.1f) s.grounded = false, s.airTime = kLongAgo;  // thrown into the air by the game
    }
    s.airTime = s.grounded ? 0.0f : s.airTime + dt;
    if (input.jump) s.jumpLeft = std::max(p.jumpBuffer, dt);

    // Horizontally, relative to the ground.
    glm::vec2 along(s.velocity.x - ground.x, s.velocity.z - ground.z);
    if (by) along = {by->x / dt, by->z / dt};
    else {
        const float     speed  = s.crouching ? p.crouchSpeed : input.sprint ? p.sprintSpeed : input.walk ? p.walkSpeed : p.moveSpeed;
        const glm::vec2 move(input.move.x, input.move.z), change = move * speed - along;
        // In the air it goes on as it was unless told otherwise.
        const float most   = s.grounded ? p.acceleration * dt : glm::length(move) > 0.01f ? p.acceleration * p.airControl * dt : 0.0f;
        const float length = glm::length(change);
        along += length > most ? change * (most / length) : change;
        if (p.turnSpeed > 0.0f && glm::length(move) >= 0.05f) {
            const JPH::Vec3 now   = body_->GetRotation() * JPH::Vec3(0, 0, 1);
            const float     angle = std::remainder(std::atan2(move.x, move.y) - std::atan2(now.GetX(), now.GetZ()), glm::two_pi<float>()), limit = glm::radians(p.turnSpeed) * dt;
            turn                  = std::clamp(angle, -limit, limit);
        }
    }
    turnBy(turn);

    glm::vec3 v(ground.x + along.x, 0.0f, ground.z + along.y);
    glm::vec3 normal(0.0f, 1.0f, 0.0f);
    if (s.jumpLeft > 0.0f && gravity > 0.0f && s.airTime <= p.coyoteTime + 1e-4f) {
        v.y        = ground.y + std::sqrt(2.0f * gravity * p.jumpHeight) + 0.5f * gravity * dt;  // the rest makes up for the size of the steps
        s.grounded = false;
        s.airTime  = kLongAgo;
        s.jumpLeft = 0.0f;
    } else if (s.grounded) {  // along the slope, and a little into it to stay in touch
        // Between a floor and the edge of a step, it is the average of both, which is no slope to follow.
        if (const JPH::Vec3 n = body_->GetGroundNormal(); body_->GetGroundState() == Ground::OnGround && n.GetY() > 0.05f && !body_->IsSlopeTooSteep(n)) normal = fromJolt(n);
        v.y = ground.y - (normal.x * along.x + normal.z * along.y) / normal.y;
        v -= normal * 0.15f;
    } else {
        v.y = s.velocity.y;
    }
    s.jumpLeft = std::max(s.jumpLeft - dt, 0.0f);
    if (!s.grounded) v.y -= gravity * dt;

    JPH::CharacterVirtual::ExtendedUpdateSettings how;
    const JPH::Vec3 down(0, -std::max(p.stepHeight, 0.15f), 0);
    how.mStickToFloorStepDown = s.grounded ? down : JPH::Vec3::sZero();
    how.mWalkStairsStepUp     = JPH::Vec3(0, s.grounded ? p.stepHeight : 0.0f, 0);
    const glm::vec3 before    = position();
    body_->SetLinearVelocity(toJolt(v));
    body_->ExtendedUpdate(dt, JPH::Vec3(0, -gravity, 0), how, broad, layers, {}, {}, memory);

    const auto stands  = [&] { return body_->GetGroundState() == Ground::OnGround; };
    bool       support = stands();
    if (s.grounded && !support) support = body_->StickToFloor(down, broad, layers, {}, {}, memory) && stands();  // over the top of a slope
    // The round end of a capsule can rest on the edge of a step, which is too steep to stand on. The step below it is not.
    if (!support && v.y <= ground.y + 0.1f + std::max(-(normal.x * along.x + normal.z * along.y) / normal.y, 0.0f) && body_->GetGroundState() != Ground::InAir) support = floorBelow(s.grounded ? -down.GetY() : 0.05f);
    if (!s.grounded && support && v.y - body_->GetGroundVelocity().GetY() > 0.1f) support = false;               // on the way up

    // What came of it. Being pushed out of something is no speed of its own.
    const glm::vec3 done = position() - before;
    glm::vec3       real = done / dt;
    if (support) {
        const glm::vec3 floor = fromJolt(body_->GetGroundVelocity());
        glm::vec2       flat(real.x, real.z);
        const float     most = glm::length(glm::vec2(v.x, v.z)), length = glm::length(flat);
        if (length > most) flat *= most / length;
        s.velocity = {flat.x, floor.y, flat.y};
        if (s.grounded) {
            const float slope = -(normal.x * (real.x - ground.x) + normal.z * (real.z - ground.z)) / normal.y;
            const float jolt  = done.y - (ground.y + slope) * dt;
            if (jolt > 0.01f) s.velocity.x = v.x, s.velocity.z = v.z;  // a step costs a moment, but no speed
            if (std::abs(jolt) > 0.01f) s.step = std::clamp(s.step - jolt, -p.stepHeight, p.stepHeight);
        }
    } else {
        real.y            = std::min(real.y, std::max(v.y, 0.0f));
        // What is on its head was only pushed in this step, and will be out of the way in the next.
        if (v.y > 0.0f && real.y < 0.9f * v.y) if (const float load = loadAbove(); load > 0.0f) real.y = std::max(real.y, v.y * mass() / (mass() + load));
        const float most  = glm::length(v), length = glm::length(real);
        s.velocity        = length > most ? real * (most / length) : real;
    }
    s.grounded = support;
    s.step *= std::exp(-20.0f * dt);
    if (std::abs(s.step) < 1e-4f) s.step = 0.0f;
    s.lowered = glm::mix(s.lowered, s.crouching ? height_ * (1.0f - s.crouchHeight) : 0.0f, 1.0f - std::exp(-12.0f * dt));
    if (s.lowered < 1e-4f) s.lowered = 0.0f;

    // Bodies that fell asleep on it have to notice that it goes away.
    if (const glm::vec3 now = position(); glm::distance(now, woke_) > 0.02f) {
        JPH::AABox around = body_->GetTransformedShape().GetWorldSpaceBounds();
        around.mMin.SetY(around.GetCenter().GetY());
        around.ExpandBy(JPH::Vec3(0.05f, 0.05f, 0.05f));
        system_.GetBodyInterface().ActivateBodiesInAABox(around, broad, layers);
        woke_ = now;
    }
    findTouches(v);
}

void Character::findTouches(const glm::vec3& velocity) {
    began_.clear();
    ended_.clear();
    for (Touched& t : touched_) ++t.missed;
    for (const JPH::CharacterVirtual::Contact& c : body_->GetActiveContacts()) {
        if (!c.mHadCollision || c.mWasDiscarded || c.mIsSensorB || c.mBodyB.IsInvalid()) continue;
        const auto it = std::find_if(touched_.begin(), touched_.end(), [&](const Touched& t) { return t.body == c.mBodyB; });
        if (it != touched_.end()) {
            it->missed = 0;
            continue;
        }
        touched_.push_back({c.mBodyB});
        const glm::vec3 normal = -fromJolt(c.mContactNormal);
        began_.push_back({c.mBodyB, {static_cast<float>(c.mPosition.GetX()), static_cast<float>(c.mPosition.GetY()), static_cast<float>(c.mPosition.GetZ())}, normal,
                          std::max(glm::dot(velocity - fromJolt(c.mLinearVelocity), normal), 0.0f)});
    }
    // For a moment, a step or a bump may be in between.
    const JPH::BodyInterface& bodies = system_.GetBodyInterface();
    std::erase_if(touched_, [&](const Touched& t) {
        if (t.missed <= 3 && (t.missed == 0 || bodies.IsAdded(t.body))) return false;
        ended_.push_back(t.body);
        return true;
    });
}
