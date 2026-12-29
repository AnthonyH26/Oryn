#pragma once

// How a player moves: walks, climbs stairs and slopes, jumps and crouches. It is not a rigid body, but moves by looking at
// what is in its way. A kinematic body goes along with it, so that rays, trigger areas and other bodies meet it.
// Only for PhysicsWorld, as it shows Jolt.

#include "physics/PlayerMotion.h"
#include "scene/Scene.h"

#include <Jolt/Jolt.h>  // must come before other Jolt headers

#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <optional>
#include <vector>

class Character {
public:
    struct Part {  // the shape of another entity that goes along
        JPH::Vec3            position;
        JPH::Quat            rotation;
        JPH::Ref<JPH::Shape> shape;
    };
    // Only its own shape, which has to be convex, decides where it can go. The parts are there for others to meet: a sword
    // gets hit, but does not keep its owner from walking through a door.
    struct Shape {
        JPH::Ref<JPH::Shape> own;
        std::vector<Part>    parts;
    };
    using State = CharacterState;
    struct Touch {
        JPH::BodyID body;
        glm::vec3   point, normal;  // towards the body
        float       speed;
    };

    // `triggers` is the first of the layers of trigger areas, one for each CollisionLayer.
    Character(JPH::PhysicsSystem& system, JPH::ObjectLayer layer, JPH::ObjectLayer triggers, Shape shape, float mass, const glm::vec3& position, const glm::quat& rotation,
              const State& state);
    ~Character();
    Character(const Character&)            = delete;
    Character& operator=(const Character&) = delete;

    // Finds out whether it stands on something, once everything around it exists.
    void settle(JPH::TempAllocator& memory);
    // `by` and `turn` replace what the input says: metres and radians for this step.
    void step(const PlayerController& p, const PlayerInput& input, const std::optional<glm::vec3>& by, float turn, float gravity, float dt, JPH::TempAllocator& memory);
    void place(const glm::vec3& shownAt, const glm::quat& rotation);  // somewhere else
    void restore(const glm::vec3& position, const glm::quat& rotation, const State& state, JPH::TempAllocator& memory);  // as it was once, to go on from there

    State&                    state() { return state_; }
    const State&              state() const { return state_; }
    glm::vec3                 position() const;
    glm::vec3                 shownPosition() const { return position() + glm::vec3(0.0f, state_.step, 0.0f); }
    glm::quat                 rotation() const;
    JPH::BodyID               id() const { return body_->GetInnerBodyID(); }
    float                     standing() const { return height_; }  // height of its own shape when it doesn't crouch
    const JPH::Shape*         crouched() const { return state_.crouching ? crouched_.GetPtr() : nullptr; }  // its shape while it does
    float                     mass() const { return body_->GetMass(); }
    JPH::BodyID               ground() const { return state_.grounded ? body_->GetGroundBodyID() : JPH::BodyID(); }
    // Of the last step. What it touches at its end begins and ends once per body.
    const std::vector<Touch>&       began() const { return began_; }
    const std::vector<JPH::BodyID>& ended() const { return ended_; }
    std::vector<JPH::BodyID>        touching() const;

private:
    struct Touched {
        JPH::BodyID body;
        int         missed = 0;  // steps
    };
    void crouch(const PlayerController& p, bool wanted, JPH::TempAllocator& memory);
    void makeCrouched(float part);
    bool floorBelow(float reach) const;
    float loadAbove() const;
    void findTouches(const glm::vec3& velocity);
    void turnBy(float angle);

    JPH::PhysicsSystem&                system_;
    JPH::ObjectLayer                   layer_, triggers_;
    Shape                              shape_;
    JPH::RefConst<JPH::Shape>          crouched_, standingAll_, crouchedAll_;  // alone, and with the parts
    float                              height_ = 1.0f;       // when standing
    JPH::Ref<JPH::CharacterVirtual>    body_;
    State                              state_;
    glm::vec3                          woke_{1e30f};  // where it was when it last woke what lies on it
    std::vector<Touched>               touched_;
    std::vector<Touch>                 began_;
    std::vector<JPH::BodyID>           ended_;
};
