#pragma once

// What a game can do. This is the interface for game code in C++; scripts in Python use it through Runtime/script/. It shows nothing of the renderer,
// of the entity registry or of the physics engine, so that these can change. All of it is for the main thread.
//
//     // game/my_game.cpp
//     #include "game/Game.h"
//     static const bool registered = oryn::onGameStart([](oryn::Game& game) {
//         game.onUpdate([&game] {
//             if (!game.input().pressed("Fire")) return;  // an action from View > Input Mapping
//             oryn::Entity ball = game.spawn(PrimitiveType::Sphere, game.find("Player").position() + glm::vec3(0, 1.5f, 0));
//             ball.setVelocity({0, 2, -15});
//             game.after(5.0f, [ball]() mutable { ball.destroy(); });
//         });
//         game.on(oryn::Event::Type::TriggerEnter, [&game](const oryn::Event& e) {
//             if (game.entity(e.entity).name() == "Goal") game.log("Scored!");
//         });
//     });

#include "game/Input.h"
#include "scene/Components.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

class Runtime;

namespace oryn {

// Refers to an entity of the running game. Cheap to copy. Once the entity is gone, it returns defaults and does nothing.
class Entity {
public:
    Entity() = default;

    EntityId id() const { return id_; }
    bool     exists() const;
    explicit operator bool() const { return exists(); }
    bool     operator==(const Entity&) const = default;

    std::string name() const;
    void        setName(const std::string& name);

    // In the world. Moving something with a body puts it there at once; use velocities to let it collide on the way.
    glm::vec3 position() const;
    glm::quat rotation() const;
    glm::vec3 scale() const;
    glm::vec3 forward() const;  // -Z: where lights shine and cameras look
    void      setPosition(const glm::vec3& p);
    void      setRotation(const glm::quat& r);
    void      setScale(const glm::vec3& s);
    // Relative to the parent.
    Transform localTransform() const;
    void      setLocalTransform(const Transform& t);

    Entity              parent() const;
    std::vector<Entity> children() const;
    // Stays where it is in the world. False if it would end up beneath itself.
    bool setParent(const Entity& parent);  // Entity() for none

    // MeshRenderer, Surface, Light, RigidBody, PlayerController, GameCamera, Animator, BoneAttachment, AudioSource,
    // AudioListener or Scripts. set() adds or replaces it.
    template <typename C> std::optional<C> get() const;
    template <typename C> void             set(const C& component);
    template <typename C> void             remove();

    // Of the moving body it belongs to, in the world.
    glm::vec3 velocity() const;
    glm::vec3 angularVelocity() const;  // radians per second
    void      setVelocity(const glm::vec3& v);
    void      setAngularVelocity(const glm::vec3& v);
    bool      grounded() const;   // whether the body stands on something; true without a moving one
    bool      crouching() const;  // of a player, also while there is no room to stand up
    void      applyForce(const glm::vec3& newtons);          // for the current frame; call it in each one
    void      applyImpulse(const glm::vec3& newtonSeconds);  // at once
    void      applyImpulse(const glm::vec3& newtonSeconds, const glm::vec3& point);

    // Of a model with an Animator. A state, or a clip that belongs to no state; false if there is neither.
    bool        play(const std::string& state, float fadeSeconds = 0.2f, int layer = 0);
    std::string animation(int layer = 0) const;  // what is playing
    bool        setParameter(const std::string& name, float value);  // triggers and bools: 0 or 1
    float       parameter(const std::string& name) const;
    glm::vec3   bonePosition(const std::string& bone) const;  // in the world; that of the entity if there is no such bone

    // Of its AudioSource: from the beginning, instead of what it is playing.
    bool playSound();
    void stopSound(float fadeSeconds = 0.05f);
    bool soundPlaying() const;

    void destroy();  // with everything beneath it

private:
    friend class ::Runtime;
    friend class Game;
    Entity(::Runtime* runtime, EntityId id) : runtime_(runtime), id_(id) {}

    ::Runtime* runtime_ = nullptr;
    EntityId   id_      = 0;
};

struct Event {
    enum class Type : int { CollisionBegin, CollisionEnd, TriggerEnter, TriggerExit, Created, Destroyed, Animation, SoundStart, SoundEnd, Log, Error, Count };

    Type        type = Type::Log;
    float       time = 0.0f;  // seconds since the start of the game
    EntityId    entity = 0;   // for triggers, the area. 0 is the floor
    EntityId    other  = 0;   // what it touches, or what entered
    std::string name, otherName;  // of both, which may be gone by now
    glm::vec3   point{0.0f}, normal{0.0f};  // of a collision: where, and the direction from `entity` to `other`
    float       speed = 0.0f;               // of a collision, in m/s
    std::string text;                       // of a log message or an error in a script; name of an animation event; file name of a sound
};
const char* eventTypeName(Event::Type type);

struct Hit {
    Entity    entity;  // does not exist for the floor
    glm::vec3 point{0.0f}, normal{0.0f};
    float     distance = 0.0f;
};

using TimerId = uint32_t;
using SoundId = uint32_t;  // 0 = none

struct SoundOptions {
    float                    volume = 1.0f, pitch = 1.0f;
    bool                     loop  = false;
    std::string              group = "Effects";
    std::optional<glm::vec3> position;  // in the world; without one, it is heard everywhere
    float                    fullDistance = 2.0f, range = 30.0f;  // see AudioSource
};

class Game {
public:
    // Entities.
    Entity              find(const std::string& name) const;  // the first one, or one that does not exist
    Entity              entity(EntityId id) const;
    std::vector<Entity> entities() const;
    Entity              spawn(EntityData data);  // the id is chosen; the parent has to exist
    Entity              spawn(PrimitiveType shape, const glm::vec3& position);  // with a material and a dynamic body
    Entity              clone(const Entity& original);  // with everything beneath it, at the same place

    // Time, in seconds since the start of the game. Nothing passes while it is paused.
    float   time() const;
    float   deltaTime() const;
    TimerId after(float seconds, std::function<void()> f);
    TimerId every(float seconds, std::function<void()> f);
    void    cancel(TimerId timer);

    const Input& input() const;

    // The first body on the way. Trigger areas are ignored, as is the body of `ignored`.
    std::optional<Hit> raycast(const glm::vec3& origin, const glm::vec3& direction, float distance = 1000.0f, const Entity& ignored = {}) const;

    // Sounds without an entity. The file is absolute, or relative to the working directory of the program.
    SoundId playSound(const std::string& file, const SoundOptions& options = {});
    void    stopSound(SoundId sound, float fadeSeconds = 0.05f);
    // Of a group of the scene, such as "Music", or of everything with "Master". Fades for so many seconds.
    bool    setVolume(const std::string& group, float volume, float fadeSeconds = 0.0f);
    float   volume(const std::string& group) const;

    void viewCamera(const Entity& camera, float blendSeconds = -1.0f);  // Entity() to follow the cameras' start times again

    // Goes on in another scene after this frame: "Level2", in the folder of the current scene, or a path. Nothing of the current
    // one stays, neither timers nor listeners; onGameStart() is called again. False if there is no such file.
    bool        loadScene(const std::string& file);
    std::string scene() const;  // the name of the current one, without folder and ending; "" if it was never saved
    void        quit();         // ends the program, or play mode in the editor

    // Called for as long as the game runs. Updates come before the physics of the frame, events after it.
    void onUpdate(std::function<void()> f);
    void on(Event::Type type, std::function<void(const Event&)> f);
    void on(Event::Type type, const Entity& entity, std::function<void(const Event&)> f);  // only if it takes part, on either side

    void log(const std::string& text);  // shown to the user and to agents as an event

private:
    friend class ::Runtime;
    explicit Game(::Runtime& runtime) : runtime_(runtime) {}
    ::Runtime& runtime_;
};

// Called at the start of every game, in the editor and in the player, and for each scene that game code loads.
// Returns true, so that it can be called before main().
bool onGameStart(std::function<void(Game&)> f);

}  // namespace oryn
