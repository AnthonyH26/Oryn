#pragma once

#include "scene/AssetUse.h"

#include <string>

class Camera;
struct SceneState;

// Scenes are JSON files. Model paths are stored relative to the scene file.
// Both functions return false and set `message` on failure, leaving the outputs untouched.
bool saveScene(const std::string& path, const SceneState& state, const Camera& camera, std::string& message);
// On success, `message` may hold a warning (such as a missing model). `areasLater`: for a Runtime, which loads the files of what is in areas when somebody is near.
bool loadScene(const std::string& path, SceneState& state, Camera& camera, std::string& message, bool areasLater = false);
// The files that loadScene() needs, except its sky, without reading them. Nothing if the scene cannot be read.
assets::Files sceneFiles(const std::string& path, bool areasLater);
