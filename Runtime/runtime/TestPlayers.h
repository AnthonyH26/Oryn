#pragma once

#include "runtime/Runtime.h"
#include "scene/Camera.h"
#include "scene/Scene.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// More players of a running game in the same program, to try out what is played together. Each has a game and a scene of its own, and a real
// connection to the running game on this computer; they hold the actions that they were told. For agents and tests of games.
class TestPlayers {
public:
    static constexpr size_t kMost = 7;

    struct Player {
        std::string                      name;
        Scene                            scene;
        Camera                           camera;
        std::map<std::string, glm::vec2> held;  // of the input mapping, until they are changed
        std::optional<glm::vec2>         move;  // instead of the action Move: in the world, x and z
        std::unique_ptr<Runtime>         game;  // the first to go
    };
    // Fills a scene as the game had it at its start.
    using Begin = std::function<bool(Scene&, Camera&, std::string& problem)>;

    TestPlayers(Runtime& game, Begin begin, std::string sceneFile) : game_(game), begin_(std::move(begin)), sceneFile_(std::move(sceneFile)) {}

    // Hosts the game for this computer, if nobody does yet: with a free port, and as a server if the project has only those.
    static bool host(Runtime& game, const std::string& name, std::string& problem);

    Player* add(const std::string& name, std::string& problem);  // null if it cannot; joining takes a moment
    bool    remove(const std::string& name);
    Player* find(const std::string& name) const;
    void    update(float seconds);  // after the running game
    void    updateNetwork();        // while that is paused

    const std::vector<std::unique_ptr<Player>>& all() const { return players_; }

private:
    Runtime&                             game_;
    Begin                                begin_;
    std::string                          sceneFile_;
    std::vector<std::unique_ptr<Player>> players_;
};
