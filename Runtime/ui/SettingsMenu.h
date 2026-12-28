#pragma once

#include "game/GameSettings.h"

#include <entt/entity/entity.hpp>

class Scene;

// Adds a menu for everything that players can change: ordinary UiElements, which a project can then change as it likes. Its buttons
// close it and set everything back. What opens it is up to the game. Returns the panel that holds it all.
entt::entity addSettingsMenu(Scene& scene, const std::vector<GameSetting>& settings, const InputMap& keys);
