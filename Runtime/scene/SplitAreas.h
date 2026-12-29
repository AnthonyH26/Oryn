#pragma once

#include "scene/Scene.h"

namespace areas {

struct Split {
    int areas = 0, objects = 0;  // new areas, and what was put into them, without what is beneath that
};
// Puts what stands around by itself into new entities with an Area, by squares of this size in metres. What has to be there everywhere stays: players,
// cameras, suns, terrains, menus, listeners, shared entities, what is larger than a square, what others refer to, and what is locked or in an area already.
// `large`: things that are at least so long, in metres, get areas of their own that are there up to `farDistance`, so that one sees a town from afar and not
// what stands in its rooms. 0: all alike.
Split split(Scene& scene, float size, float distance, float large = 0.0f, float farDistance = 0.0f);

}  // namespace areas
