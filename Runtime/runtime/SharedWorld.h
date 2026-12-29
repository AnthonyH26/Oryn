#pragma once

#include "animation/Animation.h"
#include "network/Packet.h"
#include "scene/Scene.h"

#include <nlohmann/json.hpp>

#include <deque>
#include <functional>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

class Runtime;

// Keeps the entities with a NetworkObject the same on all computers of a multiplayer game. The server looks 20 times per second for
// what has changed, so nothing has to be told to it. The others show things 0.1 s late, which makes movements smooth even if some
// messages are lost. Only exists if the project has multiplayer, and does next to nothing without a connection.
class SharedWorld {
public:
    explicit SharedWorld(Runtime& runtime) : runtime_(runtime) {}

    // The scene is there, but nothing runs yet. `fromFile`: as in its file, which the others have as well; otherwise from a saved game.
    void sceneStarted(bool fromFile);
    void sceneMissing();  // the server's could not be loaded

    void connected();
    void disconnected();
    void joined(uint32_t player);         // on the server
    void received(std::string state);     // from the server
    void welcome();                       // on the server, also while paused: tells those who are new how things are
    void send(float deltaSeconds);        // on the server, at the end of a frame
    void receive(float deltaSeconds);     // on the others, at its start

    bool following() const;  // the server decides, not this computer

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
    struct Theirs {  // on the others
        EntityId           id   = 0;
        bool               made = false;  // by the server's word, so it goes when the connection ends
        std::deque<Sample> samples;
        bool               moving = false;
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
    void   writePlayed(uint32_t number, size_t layer, const animation::Played& p);
    static void writeMotion(network::Writer& w, uint32_t number, const Motion& m);
    void   remember(Ours& o, entt::entity e);
    void   flush();

    // The others.
    void handle(const std::string& state);
    void readWorld(network::Reader& r);
    void readCreated(network::Reader& r);
    void readMotion(network::Reader& r, double time);
    void change(entt::entity e, const json& j);
    entt::entity make(std::vector<EntityData> branch, EntityId parent);  // parents in it are places in the list, from 1
    entt::entity makeAgain(size_t original);
    void follow(entt::entity e, bool remote);
    void place(entt::entity e, const Sample& at, bool smooth);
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
    network::Writer                        batch_;
    uint32_t                               to_ = 0;        // whom it is for; 0 = everybody

    // The others.
    std::unordered_map<uint32_t, Theirs> theirs_;
    std::vector<std::string>             later_;      // while the scene is loading
    bool                                 waiting_ = false, known_ = false, synced_ = false;
    uint64_t                             serverHash_ = 0;
};
