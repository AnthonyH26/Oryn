#pragma once

#include "runtime/Areas.h"
#include "scene/Scene.h"
#include "ui/GameUi.h"

#include <set>
#include <string>

// Reads the files of the next scene on other threads, while a picture shows how far it is.
class LoadingScreen {
public:
    static constexpr const char* kNone = "none";     // as a design: what was there before stays in the picture
    static constexpr const char* kLink = "loading";  // the setting of bars and texts that show how far it is

    // `design`: a prefab with parts of menus, or "" for a simple one. `areasLater`: see loadScene().
    LoadingScreen(const std::string& scene, const std::string& design, bool areasLater);

    bool  update(float seconds);  // once per frame; true when everything is there
    float progress() const { return total_ ? 1.0f - static_cast<float>(pending_.size()) / static_cast<float>(total_) : 1.0f; }
    bool  shown() const { return shown_ && age_ > 0.25f; }  // what takes less time isn't worth a flash
    const std::vector<UiQuad>& draw(const glm::vec2& pixels, const glm::vec2& origin, const texts::Language& language);

private:
    AssetLoader                loader_;
    std::set<AssetLoader::Key> pending_;
    size_t                     total_ = 0;
    float                      age_   = 0.0f;
    bool                       shown_ = false;
    Scene                      scene_;
    GameUi                     ui_;
};
