#pragma once

#include "assets/Moved.h"
#include "scene/Scene.h"

#include <memory>
#include <set>
#include <string>

// Materials as files, which many entities share. A Surface with a file has the same values as the file, so that everything that draws or reads
// surfaces works as usual. In the editor, changing one of them changes the file and all others: see follow(). In a running game, scripts only
// change their own entity.
namespace materials {

constexpr const char* kExtension = ".material";
bool isMaterialFile(const std::string& path);

using ContentPtr = std::shared_ptr<const Surface>;  // without ids of textures and without the name of the file

// Read at the first use, and then kept. Null with `problem` set if it cannot be used. Any thread.
ContentPtr load(const std::string& path, std::string& problem);
ContentPtr find(const std::string& path);           // only if it was read already
bool       same(const Surface& a, const Surface& b);  // but for the ids of the textures and the file

// Gives the surface the file with its values, and loads the textures unless assets::Later. False if the file cannot be used; `warning` is also
// set if a texture is missing.
bool use(Surface& s, const std::string& path, std::string& warning);
// The current values of its file, for surfaces that were kept somewhere else. True if there was something to do.
bool refresh(Surface& s);
void loadTextures(Surface& s, std::string& warning);

// Writes a new file, or another content into one, which all in the scene follow.
bool save(Scene& scene, const std::string& path, const Surface& values, std::string& problem);
// If an entity in the scene no longer looks like its file, the file is changed, in memory, and with it all others that use it. `first`: that one
// decides if several differ. Undo works like that, too. `onlyFirst`: the others are known to be as before.
void follow(Scene& scene, EntityId first = 0, bool onlyFirst = false);
bool write(std::string& problem);  // the files that follow() has changed; false if one could not be written

// The file may have been changed by something else: reads it again and updates the scene. True if anything has changed.
bool reload(Scene& scene, const std::string& path, std::string& problem);

int      users(const Scene& scene, const std::string& path);
uint64_t revision();  // changes with any content
// It has another place or name now; see Moves.h.
void moved(const Moved& m);

}  // namespace materials
