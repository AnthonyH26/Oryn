#pragma once

#include "assets/Moved.h"
#include "assets/Sound.h"

#include <functional>
#include <set>
#include <string>
#include <vector>

// All sounds in use, loaded once each. Ids stay valid for the lifetime of the program; the contents are kept until
// releaseUnused(), or for as long as they play. Main thread only.
namespace SoundLibrary {

struct Sound {
    std::string                      path;
    std::shared_ptr<const SoundData> data;  // null after releaseUnused()
};

int          load(const std::string& path, std::string& error);  // returns the id, or -1 with `error` set
void         preload(const std::vector<std::string>& paths);     // on all cores, so that load() then finds them
const Sound& get(int id);
bool         loaded(const std::string& path);
std::function<size_t()> read(const std::string& path);  // for loading while a game runs; see MeshLibrary::read()
void         releaseUnused(const std::set<int>& used);
// Reloads a changed file if it is in use, and returns whether it was. What already plays goes on as it was.
bool         reload(const std::string& path, std::string& error);
// It has another place or name now; see Moves.h.
void moved(const Moved& m);

}  // namespace SoundLibrary
