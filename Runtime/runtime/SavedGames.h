#pragma once

#include "game/Game.h"
#include "terrain/TerrainData.h"

#include <nlohmann/json.hpp>

#include <string>
#include <vector>

// The files of saved games in a folder. Each one is a line that tells what it is, so that a list of them is made quickly, and
// a line with a whole scene as in a scene file, plus "game" with everything else that goes on; see Runtime::saveGame().
class SavedGames {
public:
    using json = nlohmann::ordered_json;

    explicit SavedGames(std::string folder) : folder_(std::move(folder)) {}

    static std::string nameProblem(const std::string& name);  // "" if a saved game can be called like that
    std::string        path(const std::string& name) const;

    std::vector<oryn::SavedGame> list() const;  // the latest first
    bool                         exists(const std::string& name) const;
    bool                         remove(const std::string& name) const;
    // These throw std::exception with a readable message. A failed write leaves the previous one as it was.
    void write(const oryn::SavedGame& about, const json& content) const;
    void        keepGrounds(const std::string& name, const std::vector<TerrainPtr>& grounds) const;  // those that belong to it; without any, removes the file
    std::string groundFile(const std::string& name) const;
    json read(const std::string& name, oryn::SavedGame& about) const;

private:
    std::string folder_;
};
