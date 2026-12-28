#pragma once

#include "animation/Animation.h"
#include "audio/GameAudio.h"
#include "game/Game.h"
#include "physics/PhysicsWorld.h"
#include "scene/CameraDirector.h"

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// Frees the models, textures and sounds that the scene does not use. Only when nothing can bring back another one.
void releaseUnusedAssets(const Scene& scene);

// Runs the Scripts components of a game. Implemented by Runtime/script, so that the runtime itself does not need Python.
class ScriptRunner {
public:
    virtual ~ScriptRunner() = default;

    virtual void start()                      = 0;
    virtual void update(float deltaSeconds)   = 0;
    virtual void event(const oryn::Event& e)  = 0;
    virtual void changed(EntityId entity)     = 0;  // it was created, or its component has changed
    virtual void reload()                     = 0;  // after files have changed; running scripts keep their values

    struct Status {
        EntityId    entity = 0;
        std::string path;
        std::string error, details;  // why it has stopped; "" while it runs
    };
    virtual std::vector<Status> status() const = 0;
};

// A running game: brings input, game code, physics and cameras together. It works on a scene and needs neither an editor
// nor a window. Restoring the scene afterwards is up to the caller.
class Runtime {
public:
    // Without an output, nothing is heard, but the sounds take the same course.
    // `sceneFile` is where the scene came from, so that game code can load others beside it.
    Runtime(Scene& scene, Camera& camera, AudioOutput* output = nullptr, const std::string& sceneFile = "");
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    void update(float deltaSeconds, const RawInput& input);
    // Advances by an exact time in steps of 1/60 s, as if these actions were held all the time.
    void step(float seconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& worldMove = {});

    // How scripts are run from now on, in every game. Without this, they are ignored.
    static void   useScripts(std::function<std::unique_ptr<ScriptRunner>(Runtime&)> make);
    ScriptRunner* scripts() { return scripts_.get(); }  // may be null

    Scene&                scene() { return scene_; }
    void                  emit(oryn::Event event);  // delivered at the end of the frame
    void                  flush() { deliver(); }    // or now, between frames

    const std::string& sceneFile() const { return sceneFile_; }  // changes when game code loads another scene
    int                sceneChanges() const { return sceneChanges_; }  // how often the game has loaded another one
    // Whether to free the models, textures and sounds that a new scene does not use. Not if the old one is to come back.
    bool               freeUnused = false;
    bool               quitRequested() const { return quit_; }  // game code wants to end the program
    oryn::Game&           game() { return game_; }
    GameAudio&            audio() { return *audio_; }
    const GameAudio&      audio() const { return *audio_; }
    CameraDirector&       cameras() { return director_; }
    const CameraDirector& cameras() const { return director_; }
    // Moves the view without advancing the game, after the user turned it.
    void                  updateView(float deltaSeconds = 0.0f);
    // Whether the mouse turns the view.
    bool                  mouseLook() const { return CameraDirector::mouseLook(scene_, director_.active()); }

    // The latest ones, oldest first, and how many there have been.
    const std::deque<oryn::Event>& events() const { return events_; }
    uint64_t                       eventCount() const { return eventCount_; }
    static constexpr size_t        kMaxEvents = 1000;

    // After an entity was added to the scene, or its components or transform were changed, from outside the game API.
    void added(entt::entity e);
    void changed(entt::entity e);
    void destroy(entt::entity e);

private:
    friend class oryn::Game;
    friend class oryn::Entity;

    struct Timer {
        oryn::TimerId         id;
        double                due;
        float                 interval;  // 0: only once
        std::function<void()> f;
    };
    struct Listener {
        oryn::Event::Type                        type;
        EntityId                                 entity;  // 0: any
        std::function<void(const oryn::Event&)>  f;
    };

    void advance(float deltaSeconds, const std::optional<glm::vec2>& worldMove);
    void runTimers();
    void deliver();
    void animate(float deltaSeconds);
    void updateAudio(float deltaSeconds);
    void begin();
    void changeScene();

    Scene&                             scene_;
    Camera&                            camera_;
    AudioOutput*                       output_;
    std::optional<PhysicsWorld>        physics_;   // these start afresh with another scene
    CameraDirector                     director_;
    Input                              input_;
    std::optional<GameAudio>           audio_;
    oryn::Game                         game_;
    double                             time_  = 0.0;
    float                              delta_ = 0.0f;
    std::vector<Timer>                 timers_;
    oryn::TimerId                      nextTimer_ = 1;
    std::deque<std::function<void()>>  updates_;    // deques, because callbacks may add more
    std::deque<Listener>               listeners_;
    std::vector<oryn::Event>           pending_;
    std::deque<oryn::Event>            events_;
    uint64_t                           eventCount_ = 0;
    std::string                        sceneFile_, nextScene_;
    int                                sceneChanges_ = 0;
    bool                               simulated_ = false, quit_ = false;
    std::unique_ptr<ScriptRunner>      scripts_;  // the first to go
};
