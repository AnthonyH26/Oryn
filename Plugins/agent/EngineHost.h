#pragma once

#include "check/GameTest.h"
#include "game/GameSettings.h"
#include "render/RenderStats.h"
#include "scene/Camera.h"

#include <entt/entity/entity.hpp>
#include <glm/glm.hpp>

#include <map>
#include <optional>
#include <string>
#include <vector>

namespace moves { struct Plan; }
struct Project;
class AssetDatabase;
class Runtime;
class Scene;
class History;
class TestPlayers;

struct PerformanceStats {
    float       fps = 0.0f, frameMs = 0.0f;  // average of the last half second
    RenderStats render;
    uint64_t    processMemory = 0;           // private bytes in RAM
    int         threads = 0;
    std::string quality;                     // of the viewport, as chosen
    int         samples = 0, width = 0, height = 0;  // of the scene
};

// The finished game that was made last, or is being made.
struct GameBuild {
    bool                     running  = false;
    bool                     server   = false; // a dedicated server instead of the game
    float                    progress = 0.0f;  // 0 to 1
    std::string              doing;
    uint64_t                 number = 0;       // how many there have been; 0 = none yet
    std::string              error;            // why there is no result
    std::string              project;          // folder of the project that it is made from, which need not be open any more
    std::string              folder, program;
    std::vector<std::string> scenes, notes;
    int                      assets = 0, prepared = 0;
    uint64_t                 bytes = 0;
    float                    seconds = 0.0f;
};

// The tests of the project that were run last, or are running; see GameTest.h.
struct TestRun {
    bool                         running = false;
    uint64_t                     number  = 0;  // how many runs there have been; 0 = none yet
    int                          total   = 0;  // tests in it
    std::vector<gametest::Result> results;     // so far
    std::string                  error;        // why it has ended early
};

// A picture of the scene. By default, the viewport as the user sees it.
struct PictureRequest {
    bool                  fullWindow = false;  // with the panels of the editor; nothing else is then possible
    bool                  collisionShapes = false;
    std::optional<Camera> from;                // another view, which the user doesn't see
    entt::entity          through = entt::null;  // or that of a camera of the scene
    bool                  names = false, boxes = false, walkable = false, lights = false;  // drawn into it
    std::string           player;  // what this test player sees, instead of the user; see TestPlayers

    bool apart() const { return !player.empty() || from || through != entt::null || names || boxes || walkable || lights; }  // needs a frame of its own
};

// What plugins can do with the engine, implemented by the editor. Everything here must be called on the
// main thread. None of it opens a dialog, so an agent can never block on a question meant for a person.
class EngineHost {
public:
    virtual ~EngineHost() = default;

    virtual Scene&  scene()  = 0;
    virtual Camera& camera() = 0;

    virtual void commitEdit() = 0;  // everything changed since the last call becomes one undo step
    virtual bool undoEdit()   = 0;  // false if there is nothing to undo
    virtual bool redoEdit()   = 0;
    virtual History* undoHistory() { return nullptr; }  // all steps; commitEdit() first
    virtual void agentActs(bool /*now*/) {}               // what is committed in the meantime was done by an agent
    virtual int  agentSteps() const { return 0; }         // the latest undo steps that agents have made, without one of the user in between

    virtual std::string sceneFile() const         = 0;  // empty until first saved
    virtual bool        hasUnsavedChanges() const = 0;
    virtual void        newScene()                = 0;  // these two discard unsaved changes
    virtual bool        openSceneFile(const std::string& path, std::string& message) = 0;
    virtual bool        saveSceneFile(const std::string& path, std::string& message) = 0;

    // Unsaved changes that an editor left behind when it crashed, if any; "" is an untitled scene.
    virtual std::optional<std::string> recoverable() const { return std::nullopt; }
    virtual bool                       recoverScene(std::string& message) { message = "there is nothing to recover"; return false; }

    virtual AssetDatabase& assets() = 0;
    virtual bool           setAssetFolder(const std::string& path, std::string& message) = 0;
    // Moves or renames a file or folder in it, with everything that refers to it; see Moves.h.
    virtual bool           moveAsset(const std::string& /*from*/, const std::string& /*to*/, bool /*onlyLook*/, moves::Plan& /*plan*/, std::string& message) { message = "not possible here"; return false; }

    // The project that is open, or null. The functions that open one discard unsaved changes of the scene.
    virtual const Project* project() const = 0;
    virtual bool           openProject(const std::string& path, std::string& message) = 0;
    virtual bool           createProject(const std::string& parentFolder, const std::string& name, std::string& message) = 0;
    virtual bool           changeProject(const Project& project, std::string& message) = 0;  // its settings
    virtual bool           buildGame(const std::string& output, bool server, std::string& message) = 0;  // starts it. "" = the usual folder
    virtual GameBuild      gameBuild() const = 0;
    // Runs tests of the project, or all, in a program of their own. Only scripts that the user has allowed run.
    virtual bool           runTests(const std::vector<std::string>& /*files*/, std::string& message) { message = "not possible here"; return false; }
    virtual TestRun        testRun() const { return {}; }
    // Whether scripts are waiting for the user to allow them, and the question about that, which the user answers at any time.
    virtual bool           scriptsWait() { return false; }
    virtual void           askAboutScripts() {}

    virtual bool isPlaying() const = 0;
    virtual bool isPaused() const  = 0;
    virtual void play()            = 0;  // starts or resumes
    virtual void pause()           = 0;
    virtual void stop()            = 0;  // restores the scene
    // Plays if needed, advances, stays paused. See Runtime::step().
    virtual void step(float seconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& worldMove) = 0;
    virtual Runtime* runtime() = 0;  // the running game, or null while stopped
    virtual TestPlayers* testPlayers() { return nullptr; }  // likewise
    virtual void badConnection(int /*delay*/, float /*loss*/) {}  // on purpose: milliseconds for each message, and percent that get lost
    virtual std::string savesFolder() const { return ""; }  // of the saved games of this project or scene

    // What the player of this project or scene has set, to be changed and saved while no game is running.
    virtual GameSettings playerSettings() const { return {}; }
    // A menu for all settings that players can change. If there are none yet in the project, they get those that the engine knows.
    virtual entt::entity addSettingsMenu(std::string& message) { message = "not possible here"; return entt::null; }

    // The camera of the scene that the user sees through, or null. Setting it while stopped only shows its view; while
    // playing, it overrules the start times of the cameras until set to null. A negative blend uses the camera's own.
    virtual entt::entity viewedCamera() const = 0;
    virtual void         viewCamera(entt::entity camera, float blendSeconds) = 0;

    virtual std::string playerModel() const { return ""; }  // file of the character for new players; empty if there is none
    virtual std::string soundOutput() const { return "none"; }  // what the user hears the game with
    virtual glm::vec3 freeSpot(float radius) const = 0;  // unoccupied ground near the camera's focus
    virtual void      capture(const PictureRequest& picture, CaptureCallback done) = 0;  // calls back within a few frames
    virtual PerformanceStats performance() const = 0;
    // Of the viewport only: "Automatic" or the name of a Quality. Players have a setting of their own.
    virtual std::string pictureQuality() const { return ""; }
    virtual bool        steadyPicture() const { return true; }
    virtual void        steadyPicture(bool) {}
    virtual float       pictureScale() const { return 1.0f; }
    virtual bool        fsrPicture() const { return false; }
    virtual void        scalePicture(float, bool) {}
    virtual bool        setPictureQuality(const std::string&, std::string& message) { message = "not possible here"; return false; }
    virtual void      notify(const std::string& message, bool isError) = 0;
};
