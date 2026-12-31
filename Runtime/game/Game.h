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

#include "game/GameSettings.h"
#include "game/Input.h"
#include "network/Session.h"
#include "physics/Probe.h"
#include "render/DebugLine.h"
#include "scene/Components.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

class Runtime;
struct Environment;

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

    bool hasTag(const std::string& tag) const;  // such as "enemy"; see Tags
    void setTag(const std::string& tag, bool on = true);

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

    // MeshRenderer, Surface, Light, RigidBody, Joint, PlayerController, Navigator, GameCamera, Animator, BoneAttachment, AudioSource,
    // AudioListener, UiElement, ParticleEmitter, Terrain, Tags or Scripts. set() adds or replaces it.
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
    float     jointPosition() const;  // of its Joint: degrees or metres from where it started; of springs, the length

    // With a Navigator. False if there is no way there; then it goes as near as it can. The event Arrive tells when it is there.
    // `goal` is a place on the ground or above it.
    bool goTo(const glm::vec3& goal);
    void stop();              // stands still; also ends following
    bool navigating() const;  // whether it is on its way

    // So many particles at once from its ParticleEmitter, even if that is not active. They live on if the entity is destroyed.
    // `everybody`: on the server of a multiplayer game, the others see it as well. The same for sounds.
    void burst(int count, bool everybody = false);

    // Changes the ground of its Terrain, as described in TerrainEdit.h: {"op": "raise", "at": [x, z], "radius": 3, "strength": -1}. Files are looked for
    // in `folder`. Throws std::exception if something is wrong with it. `everybody`: also at the others, and at those who join later.
    void shapeGround(const std::string& change, const std::string& folder = "", bool everybody = false);

    // Of a model with an Animator. A state, or a clip that belongs to no state; false if there is neither.
    bool        play(const std::string& state, float fadeSeconds = 0.2f, int layer = 0);
    std::string animation(int layer = 0) const;  // what is playing
    bool        setParameter(const std::string& name, float value);  // triggers and bools: 0 or 1
    float       parameter(const std::string& name) const;
    glm::vec3   bonePosition(const std::string& bone) const;  // in the world; that of the entity if there is no such bone

    // Of its AudioSource: from the beginning, instead of what it is playing.
    bool playSound(bool everybody = false);
    void stopSound(float fadeSeconds = 0.05f, bool everybody = false);
    bool soundPlaying() const;

    // In multiplayer games: the number of the player that it or what is above it belongs to, 0 = the server; see NetworkObject. Whether that is
    // the one at this computer, as it is without a connection. And what its owner does with keys, mouse and gamepad: on the server that of
    // every player, elsewhere only that of the own one.
    uint32_t     owner() const;
    bool         areaLoaded() const;  // of one with an Area: whether what is in it is in the scene now
    bool         mine() const;
    const Input& input() const;

    void destroy();  // with everything beneath it

private:
    friend class ::Runtime;
    friend class Game;
    Entity(::Runtime* runtime, EntityId id) : runtime_(runtime), id_(id) {}

    ::Runtime* runtime_ = nullptr;
    EntityId   id_      = 0;
};

struct Event {
    enum class Type : int { CollisionBegin, CollisionEnd, TriggerEnter, TriggerExit, Created, Destroyed, Animation, SoundStart, SoundEnd, JointBreak, Arrive, Click, Change, Setting, Log, Error, Connected, Disconnected, PlayerJoin, PlayerLeave, Message, Count };

    Type        type = Type::Log;
    float       time = 0.0f;  // seconds since the start of the game
    EntityId    entity = 0;   // for triggers, the area. 0 is the floor
    EntityId    other  = 0;   // what it touches, what entered, or what the joint held
    std::string name, otherName;  // of both, which may be gone by now
    glm::vec3   point{0.0f}, normal{0.0f};  // of a collision: where, and the direction from `entity` to `other`
    float       speed = 0.0f;               // of a collision, in m/s
    std::string text;                       // of a log message or an error in a script; name of an animation event; file name of a sound; Arrive: "" or "unreachable"; Change: the new value; Setting: that of the setting `name`; Disconnected: why, or "" if this game wanted it
    uint32_t    player = 0;                 // PlayerJoin, PlayerLeave and Connected (this one); their `name` is that of the player. Message: who sent it, 0 = the server; `name` is that of the message, `text` its JSON
};
const char* eventTypeName(Event::Type type);

struct Hit {
    Entity    entity;  // does not exist for the floor
    glm::vec3 point{0.0f}, normal{0.0f};
    float     distance = 0.0f;
};

// What game code has drawn into the world, to find errors: see Game::drawLine().
struct Drawings {
    struct Text {
        glm::vec3   at{0.0f};
        std::string text;
        uint32_t    color = 0xffffffffu;  // like that of a DebugLine
    };
    std::vector<DebugLine> lines;
    std::vector<Text>      texts;
    std::vector<double>    linesUntil, textsUntil;  // the time of the game; -1 = only for this frame

    static constexpr size_t kMostLines = 50'000, kMostTexts = 1'000;
    void expire(double time);
};

using TimerId    = uint32_t;
using ListenerId = uint32_t;  // 0 = none
using SoundId = uint32_t;  // 0 = none

struct SoundOptions {
    float                    volume = 1.0f, pitch = 1.0f;
    bool                     loop  = false;
    std::string              group = "Effects";
    std::optional<glm::vec3> position;  // in the world; without one, it is heard everywhere
    float                    fullDistance = 2.0f, range = 30.0f;  // see AudioSource
    bool                     everybody = false;  // on the server of a multiplayer game: the others hear it, too
};

struct SavedGame {
    std::string name, scene;  // the scene without folder and ending
    double      date = 0.0;   // seconds since 1970
    float       time = 0.0f;  // of the game
};

class Game {
public:
    // Entities.
    Entity              find(const std::string& name) const;  // the first one, or one that does not exist
    Entity              entity(EntityId id) const;
    std::vector<Entity> entities() const;
    std::vector<Entity> tagged(const std::string& tag) const;  // all with this tag
    std::vector<Entity> tagged(const std::string& tag, const glm::vec3& near, float radius) const;  // at most so far away, the nearest first
    Entity              spawn(EntityData data);  // the id is chosen; the parent has to exist
    Entity              spawn(PrimitiveType shape, const glm::vec3& position);  // with a material and a dynamic body
    Entity              place(const std::string& prefab, const glm::vec3& position);  // a copy of a .prefab file; one that does not exist if it cannot be read
    Entity              clone(const Entity& original);  // with everything beneath it, at the same place

    // Time, in seconds since the start of the game. Nothing passes while it is paused.
    float   time() const;
    float   deltaTime() const;
    // How fast it passes: 1 = normal, 0.5 = slow motion, 0 = everything stands still, except for updates, the user interface and sounds.
    void    setTimeScale(float scale);
    float   timeScale() const;
    TimerId after(float seconds, std::function<void()> f);
    TimerId every(float seconds, std::function<void()> f);
    void    cancel(TimerId timer);

    const Input& input() const;

    // As if the user had clicked this button or toggle; causes the event Click or Change. False if it cannot be clicked at the moment.
    // While any UiElement can be, the pointer is free, and the game doesn't get the keys that work the menu.
    bool click(const Entity& element);

    // The first body on the way. Trigger areas are ignored, as is the body of `ignored`. Only in the given collision layers, if any.
    std::optional<Hit> raycast(const glm::vec3& origin, const glm::vec3& direction, float distance = 1000.0f, const Entity& ignored = {},
                               const std::vector<std::string>& layers = {}) const;

    // The same with a ball or box that moves along there, such as to see whether something fits through. The distance is how far it gets.
    std::optional<Hit> sweep(const Probe& probe, const glm::vec3& origin, const glm::vec3& direction, float distance, const Entity& ignored = {},
                             const std::vector<std::string>& layers = {}) const;
    // Whose bodies are in or at a ball or box at this place, such as all that an explosion reaches. Neither trigger areas nor the floor.
    std::vector<Entity> overlap(const Probe& probe, const glm::vec3& at, const Entity& ignored = {}, const std::vector<std::string>& layers = {}) const;

    // Drawn over the world for so many seconds, or only in this frame, to find errors. Shown in the editor, never in a finished game.
    void drawLine(const glm::vec3& from, const glm::vec3& to, const glm::vec3& color = {1.0f, 0.9f, 0.1f}, float seconds = 0.0f);
    void drawProbe(const Probe& probe, const glm::vec3& at, const glm::vec3& color = {1.0f, 0.9f, 0.1f}, float seconds = 0.0f);
    void drawText(const glm::vec3& at, const std::string& text, const glm::vec3& color = glm::vec3(1.0f), float seconds = 0.0f);

    // All gamepads shake, unless the player has turned that off: from 0 to 1, with the heavy and with the light motor.
    void vibrate(float strong, float weak, float seconds);

    // The ground that characters can walk on, see NavigationSettings. All places are on it or above it.
    std::vector<glm::vec3>   findPath(const glm::vec3& from, const glm::vec3& to) const;  // its corners; empty if there is no way
    std::optional<glm::vec3> nearestWalkable(const glm::vec3& point) const;               // within 4 m
    std::optional<glm::vec3> randomWalkable(const glm::vec3& around, float radius);       // one that can be reached from there

    // Sounds without an entity. The file is absolute, or relative to the working directory of the program.
    SoundId playSound(const std::string& file, const SoundOptions& options = {});
    void    stopSound(SoundId sound, float fadeSeconds = 0.05f);
    // Of a group of the scene, such as "Music", or of everything with "Master". Fades for so many seconds.
    bool    setVolume(const std::string& group, float volume, float fadeSeconds = 0.0f);
    float   volume(const std::string& group) const;

    void viewCamera(const Entity& camera, float blendSeconds = -1.0f);  // Entity() to follow the cameras' start times again
    // Where the player looks from now on, in first and third person and without a camera, as if the mouse had turned it: after a door to another place, for example.
    void turnView(const glm::vec3& direction);

    // Goes on in another scene after this frame: "Level2", in the folder of the current scene, or a path. Nothing of the current
    // one stays, neither timers nor listeners; onGameStart() is called again. False if there is no such file.
    bool        loadScene(const std::string& file);
    // Sky, time of day, fog, wind and so on, as under Environment in the editor. In a multiplayer game, the server's are those of all, but for the picture of the sky.
    const Environment& environment() const;
    void               setEnvironment(const Environment& env);
    std::string scene() const;  // the name of the current one, without folder and ending; "" if it was never saved
    void        quit();         // ends the program, or play mode in the editor

    // Saved games. Everything goes on as it was: entities with their ids, bodies, animations, sounds, cameras, scripts and their timers.
    // Not functions that are registered here; onGameStart() is called again, and can tell by restored(). Both happen after this frame, and
    // return false if the name cannot be used or if there is no such game. Names are those of files, such as "Slot 1".
    bool                   saveGame(const std::string& name);
    bool                   loadGame(const std::string& name);
    std::vector<SavedGame> savedGames() const;  // the latest first
    bool                   deleteSavedGame(const std::string& name);
    bool                   restored() const;    // whether the current scene comes from a saved game
    // Values that stay when another scene is loaded, and are a part of saved games. Python has a game.data of its own.
    void                       setValue(const std::string& name, const ScriptValue& value);
    std::optional<ScriptValue> value(const std::string& name) const;

    // What the player can set, such as "volume", "fullscreen", "sensitivity" or settings of the project's own; see GameSettings. The project
    // says which ones players can change. They are kept for each player, apart from saved games, and changes cause the event Setting.
    // The engine sees to its own at once. Window, resolution, vertical sync and frame rate only change in the finished game.
    const GameSettings&        settings() const;
    // What a text is called in the language of the player; the text itself if the project's table doesn't have it. Menus do this by themselves.
    const std::string&         translate(const std::string& text) const;
    const std::string&         language() const;  // as in the table; "" without one
    std::optional<ScriptValue> setting(const std::string& name) const;
    bool                       setSetting(const std::string& name, const ScriptValue& value);  // false if players cannot change it, or not to this
    void                       resetSettings();
    // Keys, named by the action and the key in the input mapping: setKey("Jump/Space", InputSource::F). Whoever uses that key already gets the old one.
    bool                       setKey(const std::string& binding, InputSource key);

    // Called for as long as the game runs. Updates come before the physics of the frame, events after it.
    void onUpdate(std::function<void()> f);
    // Before each step of the physics, 60 times per second whatever the frame rate is: in some frames never, in others several times. For all
    // that pushes bodies again and again. deltaTime() is the time of a step in there.
    void onStep(std::function<void()> f);
    ListenerId on(Event::Type type, std::function<void(const Event&)> f);
    // Only if the entity takes part, on either side. Ends by itself once the entity is gone; 0 if it already is.
    ListenerId on(Event::Type type, const Entity& entity, std::function<void(const Event&)> f);
    void       off(ListenerId listener);  // also from within its own function

    // Playing together, if the project allows it. All return whether it worked, and otherwise why not. A connection stays when the scene changes.
    // The events Connected or Disconnected tell what became of join().
    bool host(const std::string& playerName, std::string& problem);                               // others can join this game
    bool join(const std::string& address, const std::string& playerName, std::string& problem);  // such as "192.168.1.20" or "example.com:7777"
    void leave();
    // Tells the others something: the event Message. Players can only tell the server, which tells one player, or all with 0. `json`: any value in this
    // format. `fast`: may get lost or be overtaken, for what is soon out of date, such as positions. Does nothing without a connection.
    bool send(const std::string& name, const std::string& json, uint32_t to, bool fast, std::string& problem);
    void setOpen(bool open);  // while hosting: whether others can still join, until the connection ends
    const network::Session& session() const;
    // Whether this computer decides what happens: while hosting, on a dedicated server, and in a game that nobody else is in.
    bool                    server() const;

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
