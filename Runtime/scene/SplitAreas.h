#pragma once

#include "scene/Scene.h"

namespace areas {

struct Split {
    int areas = 0, objects = 0;  // new areas, and what was put into them, without what is beneath that
};
// Puts what stands around by itself into new entities with an Area, by squares of this size in metres. What has to be there everywhere stays: players,
// cameras, suns, terrains, menus, listeners, shared entities, what is larger than a square, what others refer to, and what is locked or in an area already.
Split split(Scene& scene, float size, float distance);

}  // namespace areas
