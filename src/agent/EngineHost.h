#pragma once

#include "render/RenderStats.h"

#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>

#include <map>
#include <optional>
#include <string>

class AssetDatabase;
class Camera;
class Runtime;
class Scene;

struct PerformanceStats {
    float       fps = 0.0f, frameMs = 0.0f;  // average of the last half second
    RenderStats render;
    uint64_t    processMemory = 0;           // private bytes in RAM
    int         threads = 0;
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

    virtual std::string sceneFile() const         = 0;  // empty until first saved
    virtual bool        hasUnsavedChanges() const = 0;
    virtual void        newScene()                = 0;  // these two discard unsaved changes
    virtual bool        openSceneFile(const std::string& path, std::string& message) = 0;
    virtual bool        saveSceneFile(const std::string& path, std::string& message) = 0;

    virtual AssetDatabase& assets() = 0;
    virtual bool           setAssetFolder(const std::string& path, std::string& message) = 0;

    virtual bool isPlaying() const = 0;
    virtual bool isPaused() const  = 0;
    virtual void play()            = 0;  // starts or resumes
    virtual void pause()           = 0;
    virtual void stop()            = 0;  // restores the scene
    // Plays if needed, advances, stays paused. See Runtime::step().
    virtual void step(float seconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& worldMove) = 0;
    virtual Runtime* runtime() = 0;  // the running game, or null while stopped

    // The camera of the scene that the user sees through, or null. Setting it while stopped only shows its view; while
    // playing, it overrules the start times of the cameras until set to null. A negative blend uses the camera's own.
    virtual entt::entity viewedCamera() const = 0;
    virtual void         viewCamera(entt::entity camera, float blendSeconds) = 0;

    virtual std::string playerModel() const { return ""; }  // file of the character for new players; empty if there is none
    virtual std::string soundOutput() const { return "none"; }  // what the user hears the game with
    virtual glm::vec3 freeSpot(float radius) const = 0;  // unoccupied ground near the camera's focus
    virtual void      capture(bool fullWindow, CaptureCallback done) = 0;  // calls back within a few frames
    virtual PerformanceStats performance() const = 0;
    virtual void      notify(const std::string& message, bool isError) = 0;
};
