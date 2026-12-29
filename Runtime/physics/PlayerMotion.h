#pragma once

// How characters are told what to do, and where they are, as plain values: for PhysicsWorld, and to send them to others.

#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include <functional>
#include <optional>
#include <vector>

struct PlayerInput {
    glm::vec3 move{0.0f};    // desired horizontal direction, length <= 1
    bool      jump = false;  // pressed this frame
    bool      sprint = false, crouch = false, walk = false;  // held
};

// What goes on when a character is made again.
struct CharacterState {
    glm::vec3 velocity{0.0f};
    bool      grounded = false, crouching = false;
    float     airTime  = 0.0f;  // since it last stood on something; endless after a jump
    float     jumpLeft = 0.0f;  // for so long, a press of the jump key still counts
    float     step     = 0.0f;  // height that it is shown at above where it is, to glide over stairs
    float     lowered  = 0.0f;  // by how much the eyes are lower than when it stands
    float     crouchHeight = 1.0f;  // the setting, when it last crouched
};
struct CharacterPlace {
    glm::vec3      position{0.0f};  // without CharacterState::step
    glm::quat      rotation{1.0f, 0.0f, 0.0f, 0.0f};
    CharacterState state;
    entt::entity   ground = entt::null;  // whose moving body it stands on, and where that was
    glm::vec3      groundPosition{0.0f};
    glm::quat      groundRotation{1.0f, 0.0f, 0.0f, 0.0f};
};

// What a character did in 1/60 s, so that it can be done again. The result only depends on this, its state and what is around it.
struct CharacterStep {
    PlayerInput              input;
    std::optional<glm::vec3> by;  // root motion instead of what the input says
    float                    turn = 0.0f;
};

// Decides about the characters of players one by one, in multiplayer games.
struct CharacterDrivers {
    std::function<void()> begin;  // of each step
    // Fills in what the character is to do in this step, which may be nothing at all, or several steps to catch up. False: it does what everybody does.
    std::function<bool(entt::entity, std::vector<PlayerInput>&)>  inputs;
    std::function<void(entt::entity, const CharacterStep&)>       done;  // after each step of one of these
};
