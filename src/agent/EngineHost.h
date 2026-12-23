#pragma once

#include "physics/PhysicsWorld.h"

#include <entt/entity/fwd.hpp>
#include <glm/glm.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

class AssetDatabase;
class Camera;
class Scene;

struct CapturedImage {
    int                  width = 0, height = 0;
    std::vector<uint8_t> rgb;
};

// What plugins can do with the engine, implemented by the editor. Everything here must be called on the
// main thread. None of it opens a dialog, so an agent can never block on a question meant for a person.
class EngineHost {
public:
    using CaptureCallback = std::function<void(const CapturedImage& image, const std::string& error)>;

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
    virtual void step(float seconds, const PlayerInput& input) = 0;  // plays if needed, advances, stays paused

    // The camera of the scene that the user sees through, or null. Setting it while stopped only shows its view; while
    // playing, it overrules the start times of the cameras until set to null. A negative blend uses the camera's own.
    virtual entt::entity viewedCamera() const = 0;
    virtual void         viewCamera(entt::entity camera, float blendSeconds) = 0;

    virtual glm::vec3 freeSpot(float radius) const = 0;  // unoccupied ground near the camera's focus
    virtual void      capture(bool fullWindow, CaptureCallback done) = 0;  // calls back within a few frames
    virtual void      notify(const std::string& message, bool isError) = 0;
};
