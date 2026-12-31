#pragma once

#include "animation/Animation.h"
#include "game/Input.h"
#include "network/Packet.h"
#include "physics/PlayerMotion.h"
#include "scene/Scene.h"

#include <nlohmann/json.hpp>

#include <deque>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

class Runtime;

struct AudioSource;

// Keeps the entities with a NetworkObject, and everything beneath them, the same on all computers of a multiplayer game. The server looks 20 times per second for
// what has changed, so nothing has to be told to it. The others show things 0.1 s late, which makes movements smooth even if some
// messages are lost. Only exists if the project has multiplayer, and does next to nothing without a connection.
// Entities can belong to a player. What that player does with keys and mouse is sent in numbered steps of 1/60 s, which the server uses for
// their characters and scripts. The player's own character does the same steps here at once; the server's answer says where it was after one
// of them, and if that is somewhere else, the character goes back there and does the later steps again.
class SharedWorld {
public:
    explicit SharedWorld(Runtime& runtime) : runtime_(runtime) {}

    // The scene is there, but nothing runs yet. `fromFile`: as in its file, which the others have as well; otherwise from a saved game.
    void sceneStarted(bool fromFile);
    void sceneMissing();  // the server's could not be loaded

    void connected();
    void disconnected();
    void joined(uint32_t player);         // on the server
    void left(uint32_t player);
    void received(uint32_t from, std::string state);  // 0: from the server
    void welcome();                       // on the server, also while paused: tells those who are new how things are
    void send(float deltaSeconds);        // on the server, at the end of a frame
    void receive(float deltaSeconds);     // on the others, at its start

    bool following() const;  // the server decides, not this computer
    uint32_t corrections() const { return corrections_; }  // how often the server has put this player's character somewhere else

    // Before physics: what the player here does in this frame. Then who moves the characters; null if it is as usual. And afterwards.
    void                    drive(const PlayerInput& player, const Input& input);
    const CharacterDrivers* drivers();
    void                    driven();

    // Whom the entity belongs to, with what is above it; 0 = the server. And whether that is the one who plays here.
    uint32_t     owner(entt::entity e) const;
    bool         mine(entt::entity e) const;
    const Input* input(entt::entity e) const;  // of a player elsewhere, as far as it is known here; null if it is the one of this computer
    bool         shared(entt::entity e) const;

    // On the server: the others hear or see it, too. `except` is a player who knows already.
    void sounds(EntityId e, float volume, uint32_t except = 0);
    void silent(EntityId e, float fadeSeconds);
    void burst(EntityId e, int count);
    void ground(EntityId e, nlohmann::ordered_json change, const std::string& folder);  // of a terrain; also for those who join later
    void sound(uint32_t id, const AudioSource& settings, const std::optional<glm::vec3>& position);
    void soundStops(uint32_t id, float fadeSeconds);
    // Calls a function of a script on the server, or from there at one player or everybody (0). False if it is too large, or there is no such entity there.
    bool call(uint32_t to, EntityId e, size_t script, const std::string& function, nlohmann::ordered_json arguments);

private:
    using json = nlohmann::ordered_json;

    struct Motion {
        glm::vec3          position{0.0f};
        glm::quat          rotation{1.0f, 0.0f, 0.0f, 0.0f};
        glm::vec3          scale{1.0f};
        std::vector<float> parameters;  // of the Animator
    };
    struct Ours {  // on the server
        EntityId              id = 0;
        EntityData            data;      // as the others know it
        Motion                motion;
        int                   settle = 0;  // so often it is sent again after it has come to rest
        std::vector<uint32_t> played;
        json                  values;
        bool                  there = true;
    };
    struct Sample {
        double    time;
        glm::vec3 position;
        glm::quat rotation;
    };
    struct Past {  // a step that the player's character has done here
        uint32_t       number;
        CharacterStep  step;
        CharacterPlace after;
    };
    struct Theirs {  // on the others
        EntityId           id   = 0;
        bool               made = false;  // by the server's word, so it goes when the connection ends
        std::deque<Sample> samples;
        bool               moving = false;
        int                pace   = 1;     // ticks of the server from one sample to the next
        float              delay  = 0.0f;  // by which it is shown later, more than usual
        std::deque<Past>   past;    // of the character of this player
    };
    // What a player does in one step.
    struct Action {
        glm::vec2 value{0.0f}, motion{0.0f};
        bool      held = false;
    };
    struct Command {
        uint32_t            number = 0;
        PlayerInput         move;
        glm::vec3           aim{0.0f, 0.0f, -1.0f};
        std::vector<Action> actions;  // in the order of the input mapping
    };
    struct Pilot {  // on the server: a player who sends these
        std::deque<Command>      waiting;
        std::vector<PlayerInput> now;        // of this step
        uint32_t                 done = 0;   // the last one that was used
        bool                     filling = true;   // until there are some in reserve
        int                      missing = 1000;   // steps without any
        float                    allowed = 0.0f;   // steps that can be done: nobody gets more time than has passed
        Command                  sum;        // of the frame
        bool                     fresh = true;
        Input                    input;
    };

    // Entities have other ids on each computer. References are sent as the number of a shared one, or as the place in the scene's file.
    uint32_t reference(EntityId id) const;
    EntityId resolve(uint32_t reference) const;
    json     describe(EntityData data) const;
    json     difference(const EntityData& before, const EntityData& now) const;

    // The server.
    size_t guests() const;
    Motion motionOf(entt::entity e, const NetworkObject& n) const;
    json   valuesOf(EntityId id) const;
    void   add(entt::entity e);
    void   writeWorld();
    void   writeCreated(uint32_t number);
    void   writeAnswers();
    void   writeShaped(uint32_t index);
    void   writeTold();
    const NetworkObject* rules(entt::entity e) const;  // its own, or of what is above it
    void   beginStep();
    void   commit();  // what the players have done since the last frame becomes their Input
    void   abandon(const std::function<bool(uint32_t)>& gone);
    void   readCommands(uint32_t player, network::Reader& r);
    void   writePlayed(uint32_t number, size_t layer, const animation::Played& p);
    static void writeMotion(network::Writer& w, uint32_t number, const Motion& m, int pace = 1);
    void   remember(Ours& o, entt::entity e);
    void   flush();

    // The others.
    void handle(const std::string& state);
    void readWorld(network::Reader& r);
    void readCreated(network::Reader& r);
    void readMotion(network::Reader& r, double time, bool more = false);  // more: others follow while it moves
    void change(entt::entity e, const json& j);
    entt::entity make(EntityData data, EntityId parent);
    entt::entity makeAgain(size_t original);
    void follow(entt::entity e, bool remote);
    void readAnswer(network::Reader& r);
    void readSound(network::Reader& r);
    uint32_t corrections_ = 0;
    void sleepAll();     // before anything runs: what is shared is up to the server
    void markOwners();
    bool safeFile(const std::string& relative) const;
    void place(entt::entity e, const Sample& at, bool smooth);
    void call(EntityId e, network::Reader& r, uint32_t from);
    void checkFiles(json entity) const;  // throws if one is not of this game
    void giveUp(const std::string& why);
    void trouble(const std::string& what);

    Runtime& runtime_;

    // The scene as it was loaded.
    std::vector<EntityData>                originals_;
    std::vector<EntityId>                  originalIds_;  // now
    std::unordered_map<EntityId, uint32_t> originalOf_;   // places, from 1
    uint64_t                               hash_ = 0;     // 0: not from a file

    uint32_t epoch_ = 0;  // another scene, another count
    double   clock_ = 0.0;

    // The server.
    bool                                   fresh_ = true;  // nobody knows the scene yet
    std::vector<uint32_t>                  joiners_;
    std::map<uint32_t, Ours>               ours_;
    std::unordered_map<EntityId, uint32_t> numbers_;       // also on the others
    uint32_t                               next_  = 1;
    float                                  until_ = 0.0f;
    uint32_t                               ticks_ = 0;
    network::Writer                        batch_;
    uint32_t                               to_ = 0;        // whom it is for; 0 = everybody
    struct Told {
        uint32_t              to;
        std::function<void()> write;
    };
    nlohmann::ordered_json                 look_;          // of the environment, that the others have
    double                                 lookAt_ = 0.0;  // when they got it, on clock_
    std::vector<Told>                      told_;          // since the last look
    struct Shaped {
        EntityId    entity;
        std::string change;
    };
    std::vector<Shaped>                    shaped_;        // since the scene began
    uint32_t                               shapedHere_ = 0;  // on the others: how many of them have been done
    std::unordered_set<uint32_t>           everywhere_;    // sounds without an entity that the others hear, too
    std::map<uint32_t, Pilot>              pilots_;        // by player

    // The others.
    std::unordered_map<uint32_t, Theirs> theirs_;
    std::vector<std::string>             later_;      // while the scene is loading
    bool                                 waiting_ = false, known_ = false, synced_ = false;
    uint64_t                             serverHash_ = 0;
    std::unordered_map<uint32_t, uint32_t> sounds_;   // those of the server, and what they are here
    Command                              coming_, command_;  // that is being put together, and that of this step
    std::vector<bool>                    heldNow_;
    std::deque<Command>                  sent_;
    uint32_t                             number_ = 0;  // of the last step
    size_t                               unsent_ = 0;
    bool                                 stepped_ = true;  // since the last frame

    CharacterDrivers drivers_;
    uint32_t         me_ = 0;
    uint64_t         ownersMarked_ = 0;
    bool             owns_ = false;  // whether something belongs to this player
};
