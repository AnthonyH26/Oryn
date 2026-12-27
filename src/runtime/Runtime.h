#pragma once

#include "animation/Animation.h"
#include "audio/GameAudio.h"
#include "game/Game.h"
#include "physics/PhysicsWorld.h"
#include "scene/CameraDirector.h"

#include <deque>
#include <map>

// A running game: brings input, game code, physics and cameras together. It works on a scene and needs neither an editor
// nor a window. Restoring the scene afterwards is up to the caller.
class Runtime {
public:
    // Without an output, nothing is heard, but the sounds take the same course.
    Runtime(Scene& scene, Camera& camera, AudioOutput* output = nullptr);
    ~Runtime();

    Runtime(const Runtime&) = delete;
    Runtime& operator=(const Runtime&) = delete;

    void update(float deltaSeconds, const RawInput& input);
    // Advances by an exact time in steps of 1/60 s, as if these actions were held all the time.
    void step(float seconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& worldMove = {});

    oryn::Game&           game() { return game_; }
    GameAudio&            audio() { return audio_; }
    const GameAudio&      audio() const { return audio_; }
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
    void emit(oryn::Event event);
    void deliver();
    void animate(float deltaSeconds);
    void updateAudio(float deltaSeconds);

    Scene&                             scene_;
    Camera&                            camera_;
    PhysicsWorld                       physics_;
    CameraDirector                     director_;
    Input                              input_;
    GameAudio                          audio_;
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
};
