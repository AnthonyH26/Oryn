#pragma once

#include "audio/AudioMixer.h"
#include "scene/Components.h"

#include <entt/entity/fwd.hpp>
#include <nlohmann/json_fwd.hpp>

#include <filesystem>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

class AudioOutput;
class Camera;
class Scene;

// The sound of a running game: plays the AudioSources, and what game code starts, as heard by the AudioListener or else by
// the camera. Without an output, the sounds are mixed all the same, so that a game takes the same course everywhere.
class GameAudio {
public:
    explicit GameAudio(AudioOutput* output);
    ~GameAudio();
    GameAudio(const GameAudio&) = delete;
    GameAudio& operator=(const GameAudio&) = delete;

    // What is playing, from where it is now. File names are relative to the folder.
    nlohmann::ordered_json save(const Scene& scene, const std::filesystem::path& folder) const;
    void                   restore(const nlohmann::ordered_json& saved, const std::filesystem::path& folder);

    // At the end of each frame. Reports sounds that started or ended; the entity is 0 for those of game code.
    using Report = std::function<void(bool started, EntityId entity, const std::string& file)>;
    void update(Scene& scene, const Camera& camera, float deltaSeconds, const Report& report);

    // Something happened to the entity: plays its sounds, and those of its children, that wait for that.
    void happened(const Scene& scene, EntityId entity, AudioSource::Start what, const std::string& event, float volume);

    // The AudioSource of an entity, from its beginning.
    bool play(const Scene& scene, entt::entity e, float volume = 1.0f, bool restart = true);
    void stop(EntityId entity, float fadeSeconds);
    bool playing(EntityId entity) const;
    // A sound of its own. Without a position, it is not in the world but just heard. Returns 0 if the file cannot be read.
    uint32_t play(const AudioSource& settings, const std::optional<glm::vec3>& position);
    void     stopSound(uint32_t sound, float fadeSeconds);

    // What the player has set: multiplies the volumes of the scene. "" = everything.
    void setPlayerVolumes(std::map<std::string, float> volumes) { playerVolumes_ = std::move(volumes); }

    // "" or "Master" is the volume of everything. False if there is no such group.
    bool setVolume(Scene& scene, const std::string& group, float volume, float fadeSeconds);

    void setRunning(bool running) { mixer_.setRunning(running); }  // false while the game is paused
    // While on, time only passes for the sounds with that of the game, and nothing is heard: to simulate faster than real time.
    void setSimulated(bool simulated);

    // What is playing now, the loudest first.
    struct Heard {
        EntityId    entity = 0;
        uint32_t    sound  = 0;
        std::string file, group;
        float       volume = 0.0f;    // after distance, group and all other volumes
        float       distance = -1.0f; // to the listener; -1 if not in the world
        float       time = 0.0f, length = 0.0f;
        bool        loop = false;
    };
    std::vector<Heard> heard() const;
    size_t             count() const { return sounds_.size(); }
    EntityId           listener() const { return listener_; }  // 0 = the camera
    glm::vec3          listenerPosition() const { return ear_.position; }
    const AudioMixer&  mixer() const { return mixer_; }

    static constexpr size_t kMaxMixed = 64;  // the loudest ones; time goes on for the others

private:
    struct Sound {
        uint32_t                 id = 0;
        EntityId                 entity = 0;
        AudioMixer::Voice        voice = 0;
        AudioSource              settings;
        std::optional<glm::vec3> position;
        std::string              file;
        float                    scale = 1.0f;
        float                    volume = 0.0f, distance = -1.0f, time = 0.0f, length = 0.0f;
        bool                     reported = false, stopping = false;
    };
    struct Fade {
        float target, speed;  // per second
    };

    uint32_t            begin(Sound sound);
    AudioMixer::Control hear(const Scene& scene, Sound& sound) const;
    void                stop(Sound& sound, float fadeSeconds);

    AudioOutput*                 output_;
    AudioMixer                   mixer_;
    std::vector<Sound>           sounds_;
    std::unordered_set<EntityId> started_;  // sources that have started by themselves
    std::map<std::string, float> playerVolumes_;
    std::map<std::string, Fade>  fades_;    // of volumes, by group
    uint32_t                     nextId_    = 1;
    EntityId                     listener_  = 0;
    WorldTransform               ear_;
    bool                         simulated_ = false;
};
