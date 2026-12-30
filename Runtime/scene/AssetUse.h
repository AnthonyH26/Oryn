#pragma once

#include "assets/Moved.h"
#include "scene/Components.h"

#include <set>
#include <span>
#include <string>
#include <utility>

// Which files entities need, so that they can be loaded later than the entities themselves.
namespace assets {

// While one exists, reading entities on this thread only notes the paths of their models, textures, sounds and clips. resolve() loads them.
class Later {
public:
    Later();
    ~Later();
    Later(const Later&)            = delete;
    Later& operator=(const Later&) = delete;
    static bool now();
};

struct Files {
    std::set<std::string>                  models, clips, sounds;
    std::set<std::pair<std::string, bool>> textures;  // with whether they are colours
};
Files wanted(std::span<const EntityData> entities);

// Loads what is missing, on all cores, and gives the entities its ids.
void resolve(std::span<EntityData> entities, std::string& warning);

// Corrects its paths, and the names of clips, which are called like their file. False if there was nothing to do.
bool moved(EntityData& e, const Moved& m);

}  // namespace assets
