#pragma once

#include "assets/Moved.h"
#include "assets/Files.h"
#include "assets/Rig.h"
#include "render/Material.h"
#include "render/Blocks.h"
#include "render/Mesh.h"

#include <filesystem>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

struct ImportedParts;

// Imported models, loaded once per path. Ids stay valid for the lifetime of the program; the data is kept until
// releaseUnused(). Main thread only.
namespace MeshLibrary {

struct Asset {
    std::string               path;               // absolute and normalised
    MeshData                  data;               // centred and uniformly scaled so the longest side is 1
    std::vector<Material>     materials;          // of the parts; textures are TextureLibrary ids
    glm::vec3                 halfExtents{0.5f};  // of the normalised mesh
    float                     originalSize = 1.0f;
    std::vector<files::Stamp> sources;            // all files it was made from
    std::vector<std::string>  notes;              // what could not be imported
    int                       version = 1;        // increases when the file is imported again
    Rig                       rig;                // empty unless it can move
    bool                      loaded  = true;     // false after releaseUnused(): the id stays, the data is gone
};

// Imports a .glb, .gltf or .obj file, or one part of it, see ImportedParts. Returns its id, or -1 with `error` set.
int          load(const std::string& path, std::string& error);
// All parts of a file, for placing them. Afterwards, load() finds them. Throws std::exception.
std::shared_ptr<const ImportedParts> loadParts(const std::string& path);
int          load(const BuildingBlock& block);  // makes it, if there is none like it
// Imports several files at once on all cores, so that load() then finds them. Files that fail are left to load().
void         preload(const std::vector<std::string>& paths);
// Frees all models except those with these ids, all textures except theirs and `textures`, and all other clip files. Only when nothing, such
// as an undo step, can bring back others.
void         releaseUnused(const std::set<int>& models, std::set<int> textures, const std::set<std::string>& clipFiles = {});
void         release(const std::set<int>& keepModels, const std::set<int>& keepTextures);  // the rest of the models and textures; clips stay
const Asset& get(int id);
// For loading while a game runs: read() can be called on any thread, and throws. What it returns has to be called on the main thread, adds the model
// unless it is there by then, and says how many bytes it has.
bool                    loaded(const std::string& path);
std::function<size_t()> read(const std::string& path);
bool                    clipsLoaded(const std::string& path);
std::function<size_t()> readClipFile(const std::string& path);
int          count();
// Imports the models again that use one of these files. Returns the names of those that were updated. If a file
// cannot be read, the old model stays and `error` is set.
std::vector<std::string> reload(const std::vector<std::string>& changedFiles, std::string& error);
uint64_t                 reloads();  // how often models have changed in that way

// The rig of a model together with the clips of other files, adapted to its skeleton. A clip is called like its file, or if
// that has several, like the file and the clip: "moves/Walk".
struct ClipSet {
    Rig                      rig;
    int                      version = 0;  // increases when the clips have changed
    std::vector<std::string> notes;        // files that cannot be used, or only in part
};
// Files are read at the first use. The result stays where it is until releaseUnused(). Null if the model cannot move.
const ClipSet* withClips(int modelId, const std::vector<std::string>& clipFiles);
// Reads a file with animations if necessary. False with `error` set if it has none.
bool           loadClips(const std::string& path, std::string& error);
void           preloadClips(const std::vector<std::string>& paths);  // on all cores
uint64_t       generation();  // changes when any model or clip file is read again or freed

using files::toPath;
using files::toUtf8;
// It has another place or name now; see Moves.h.
void moved(const Moved& m);

}  // namespace MeshLibrary
