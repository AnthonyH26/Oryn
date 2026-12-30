#pragma once

#include "animation/Animation.h"
#include "audio/GameAudio.h"
#include "game/Game.h"
#include "navigation/Navigators.h"
#include "network/Session.h"
#include "particles/Particles.h"
#include "physics/PhysicsWorld.h"
#include "project/Project.h"
#include "runtime/Areas.h"
#include "runtime/LoadingScreen.h"
#include "runtime/SharedWorld.h"
#include "scene/CameraDirector.h"
#include "ui/GameUi.h"

#include <nlohmann/json.hpp>

#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

// Frees the models, textures and sounds that the scene does not use. Only when nothing can bring back another one.
void releaseUnusedAssets(const Scene& scene);
// Only of these, by their paths.
void releaseAssets(const Scene& scene, const std::set<std::string>& models, const std::set<std::pair<std::string, bool>>& textures);

// Runs the Scripts components of a game. Implemented by Runtime/script, so that the runtime itself does not need Python.
class ScriptRunner {
public:
    virtual ~ScriptRunner() = default;

    using json = nlohmann::ordered_json;

    // `data` is what data() returned in the last scene, or null. `saved` is what save() returned, and takes the place of the scripts' start().
    virtual void start(const json& data, const json* saved) = 0;
    // What a script has that cannot be saved is added to `problems`.
    virtual json data(std::vector<std::string>& problems) = 0;  // what is kept when the scene changes
    virtual json save(std::vector<std::string>& problems) = 0;  // everything, with its timers and listeners
    virtual void update(float deltaSeconds)   = 0;
    virtual bool steps() const                = 0;  // whether any script wants step()
    virtual void step(float seconds)          = 0;  // before each step of the physics
    virtual void event(const oryn::Event& e)  = 0;
    virtual void changed(EntityId entity)     = 0;  // it was created, or its component has changed
    // Its area is not in the scene from now on, or again. Its scripts pause meanwhile, and keep their values.
    virtual void away(EntityId entity, bool away)           = 0;
    // In multiplayer games: the server decides about the entity from now on, or no longer (see RemoteEntity). And what its scripts share:
    // by their place in the component and name, or null.
    virtual void remoteChanged(EntityId entity)             = 0;
    virtual json shared(EntityId entity)                    = 0;
    virtual void share(EntityId entity, const json& values) = 0;
    // A player, or the server (0), wants a function of the entity's scripts to be called. It may be anything that somebody has made up.
    virtual void called(EntityId entity, size_t script, const std::string& function, const json& arguments, uint32_t from) = 0;
    // self.name of the entity's scripts, or game.data[name] for entity 0; null if there is none. For tests and the like.
    virtual json value(EntityId entity, const std::string& name) = 0;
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

    // The pointer is in pixels from the upper left corner of the game's picture; none while it is hidden or somewhere else.
    void update(float deltaSeconds, const RawInput& input, const std::optional<glm::vec2>& pointer = {});
    void setScreen(const glm::vec2& pixels) { screen_ = glm::max(pixels, glm::vec2(1.0f)); }  // the size of the game's picture
    // One frame in which these actions are held, without a user. `worldMove` is x and z in the world instead of the action Move.
    void play(float deltaSeconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& worldMove);
    // Advances by an exact time in steps of 1/60 s, as if these actions were held all the time. `done` is asked after each one whether that is enough.
    // With a connection, this takes as long as it says, because messages do, too.
    void step(float seconds, const std::map<std::string, glm::vec2>& actions = {}, const std::optional<glm::vec2>& worldMove = {}, const std::function<bool()>& done = {});

    // How scripts are run from now on, in every game. Without this, they are ignored.
    static void   useScripts(std::function<std::unique_ptr<ScriptRunner>(Runtime&)> make);
    ScriptRunner* scripts() { return scripts_.get(); }  // may be null

    // Where games are saved from now on. The names of files in them are relative to `root`, which is the project's folder; without one,
    // the folder of the scene. Scripts of saved games only run if they are in `root`.
    static void                  keepSaves(const std::string& folder, const std::string& root);
    // Between frames, and at once. The problem is empty if all went well; after loading, it can also be a warning.
    bool                         saveGame(const std::string& name, std::string& problem);
    bool                         loadGame(const std::string& name, std::string& problem);
    // The settings that games have from now on, and the file in which those of the player are kept; "" = nowhere.
    static void                  keepSettings(std::vector<GameSetting> settings, const std::string& file);
    static GameSettings          savedSettings();  // what a game starts with now
    // The table with the texts of games from now on; "" = none. Changes of the file show at once.
    static void                  keepTexts(const std::string& file);
    // What is seen while another scene loads, from now on: a prefab, "" for a simple picture, or LoadingScreen::kNone.
    static void                  keepLoadingScreen(const std::string& design);
    bool                         loadsInBackground = false;  // in update(); the game stands still, but not the picture
    bool                         loading() const { return loading_ != nullptr; }
    const std::vector<UiQuad>&   drawUi(const glm::vec2& origin);  // or the loading screen
    const texts::Language&       language() const { return language_; }
    const GameSettings&          settings() const { return settings_; }
    void                         saveSettings() { std::string problem; if (settings_.unsaved()) settings_.save(problem); }  // happens by itself, too
    bool                         setSetting(const std::string& name, const ScriptValue& value, std::string& problem);
    bool                         setKey(const std::string& binding, InputSource key, std::string& problem);
    bool                         clearKey(const std::string& binding);  // a second one
    void                         resetSettings();

    // Whether and how games are played together from now on. `game` is the name of the project.
    static void             keepMultiplayer(const Project::Multiplayer& multiplayer, const std::string& game);
    static const Project::Multiplayer& multiplayer();
    // The next game starts as a server on which nobody plays; its constructor throws if that is impossible. Port 0 = that of the project.
    void                    type(const std::string& text);  // what the user has typed; see GameUi::type()
    static void             startServer(int port = 0, bool local = false);
    // `local`: only for players on this computer. Port 0 = that of the project.
    bool                    host(const std::string& player, bool dedicated, int port, bool local, std::string& problem);
    bool                    join(const std::string& address, const std::string& player, std::string& problem);
    void                    leave();
    void                    removePlayer(uint32_t player) { if (player != session_.me()) session_.remove(player); }  // on the server
    const network::Session& session() const { return session_; }
    void                    updateNetwork();  // part of update(); for a game that is paused
    SharedWorld*            sharedWorld() { return shared_.get(); }  // null if the project has no multiplayer
    void                    serversTurn(const std::string& what);  // tells that a player has tried what only the server can do

    // For the ScriptRunner, whose timers go on in a saved game.
    struct TimerState {
        double due;
        float  interval;
    };
    std::optional<TimerState> timer(oryn::TimerId id) const;
    void                      addTimer(oryn::TimerId id, const TimerState& t, std::function<void()> f) { timers_.push_back({id, t.due, t.interval, std::move(f)}); }

    void                      addListener(oryn::ListenerId id, oryn::Event::Type type, EntityId entity, std::function<void(const oryn::Event&)> f) { listeners_.push_back({id, type, entity, std::move(f)}); }
    size_t                    listeners() const { return listeners_.size(); }

    Scene&                scene() { return scene_; }
    void                  emit(oryn::Event event);  // delivered at the end of the frame
    void                  flush() { deliver(); }    // or now, between frames

    const std::string& sceneFile() const { return sceneFile_; }  // changes when game code loads another scene
    int                sceneChanges() const { return sceneChanges_; }  // how often the game has loaded another one
    // Whether to free the models, textures and sounds that a new scene does not use. Not if the old one is to come back.
    bool               freeUnused = false;
    bool               keepsNothing = false;  // for players that are only there to try something out: no saved games, and settings are not written
    bool               quitRequested() const { return quit_; }  // game code wants to end the program
    oryn::Game&           game() { return game_; }
    GameAudio&            audio() { return *audio_; }
    const GameAudio&      audio() const { return *audio_; }
    Navigators&           navigators() { return *navigators_; }
    const Areas&          areas() const { return areas_; }
    const PhysicsWorld&   physics() const { return *physics_; }
    Particles&            particles() { return particles_; }
    const GameUi&         ui() const { return ui_; }
    GameUi&               layoutUi();  // with everything at its current place
    bool                  click(EntityId element, std::string& problem);  // see Game::click()
    bool                  showsDrawings = true;  // false: what game code draws to find errors is left out
    const oryn::Drawings& drawings() const { return drawings_; }
    glm::vec2             vibration() const;  // of the heavy and the light motor of gamepads now, 0 to 1
    CameraDirector&       cameras() { return director_; }
    const CameraDirector& cameras() const { return director_; }
    // Moves the view without advancing the game, after the user turned it.
    void                  updateView(float deltaSeconds = 0.0f);
    // Whether the mouse turns the view.
    bool                  mouseLook() const { return !ui_.interactive() && CameraDirector::mouseLook(scene_, director_.active()); }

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
    friend class SharedWorld;
    friend class Areas;

    struct Timer {
        oryn::TimerId         id;
        double                due;
        float                 interval;  // 0: only once
        std::function<void()> f;
    };
    struct Listener {
        oryn::ListenerId                         id;
        oryn::Event::Type                        type;
        EntityId                                 entity;  // 0: any
        std::function<void(const oryn::Event&)>  f;
        bool                                     ended = false;  // removed after the events, because it may be running
    };

    void advance(float deltaSeconds, const std::optional<glm::vec2>& worldMove);
    void runTimers();
    void deliver();
    void removeListeners();  // those that have ended
    void animate(float deltaSeconds);
    void updateAudio(float deltaSeconds);
    void navigate(float deltaSeconds);
    void reportPhysics();
    void report(const std::vector<GameUi::Action>& actions);
    void begin(const nlohmann::ordered_json* saved = nullptr);
    void endScene();  // the scripts, and all that game code has registered
    void changeScene();
    void finishLoading();
    void useSettings();   // after they have changed
    void showSettings();  // by the elements that are bound to one
    void operate(const GameUi::Action& action);  // likewise, after the user used them
    bool listenForKey(const RawInput& raw);      // while an element waits for one; true if it does
    void changeGame();  // saves or loads one, if game code asked for it
    void tell(const std::vector<std::string>& problems);
    std::filesystem::path root() const;
    std::string           savesFolder() const;  // "" = none
    void soundsOf(const oryn::Event& e);  // that start by themselves when this happens

    Scene&                             scene_;
    Camera&                            camera_;
    AudioOutput*                       output_;
    std::optional<PhysicsWorld>        physics_;   // these start afresh with another scene
    std::optional<Navigators>          navigators_;
    CharacterMoves                     moves_;
    CameraDirector                     director_;
    GameUi                             ui_;
    glm::vec2                          screen_{1920.0f, 1080.0f};
    float                              timeScale_ = 1.0f;
    GameSettings                       settings_;
    uint64_t                           settingsUsed_ = 0;
    float                              settingsAge_  = 0.0f;  // seconds since the last change
    bool                               updating_ = false;
    std::unique_ptr<LoadingScreen>     loading_;
    std::shared_ptr<const TextTable>   texts_;
    texts::Language                    language_;
    std::string                        languageName_;          // that was asked for
    float                              textsAge_     = 0.0f;  // seconds since the file was looked at
    void                               readTexts();
    EntityId                           listening_    = 0;     // the element that waits for a key
    RawInput                           held_{};               // since before it did
    Input                              input_;
    std::optional<GameAudio>           audio_;
    Particles                          particles_;
    oryn::Game                         game_;
    double                             time_  = 0.0;
    float                              delta_ = 0.0f;
    std::vector<Timer>                 timers_;
    oryn::TimerId                      nextTimer_ = 1;  // also for listeners
    std::deque<std::function<void()>>  updates_, steps_;  // deques, because callbacks may add more
    std::deque<Listener>               listeners_;
    bool                               listenersEnded_ = false;
    int                                listenersCheck_ = 0;  // deliveries until those of destroyed entities are looked for; their last events may still come
    std::vector<oryn::Event>           pending_;
    std::deque<oryn::Event>            events_;
    uint64_t                           eventCount_ = 0;
    uint32_t                           random_     = 1;
    std::string                        sceneFile_, nextScene_, nextSave_, nextGame_;
    bool                               restored_ = false;
    nlohmann::ordered_json             scriptData_;  // while the scene changes
    std::map<std::string, ScriptValue> values_;
    oryn::Drawings                     drawings_;
    struct Vibration { glm::vec2 motors; float left; };  // seconds of real time
    std::vector<Vibration>             vibrations_;
    network::Session                   session_;
    std::unique_ptr<SharedWorld>       shared_;  // if the project has multiplayer
    Areas                              areas_{*this};
    int                                sceneChanges_ = 0;
    bool                               simulated_ = false, quit_ = false;
    std::unique_ptr<ScriptRunner>      scripts_;  // the first to go
};
