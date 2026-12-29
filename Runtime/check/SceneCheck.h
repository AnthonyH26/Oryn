#pragma once

// Looks for mistakes in a scene that a person or an agent would otherwise only notice while playing, or never.

#include "scene/Scene.h"
#include "script/Scripting.h"

#include <functional>
#include <string>
#include <vector>

namespace check {

enum class Level { Error, Warning, Hint };  // it cannot work; it is probably not meant; have a look

struct Finding {
    Level       level = Level::Warning;
    std::string kind;            // such as "missing file"; the same for all of a kind
    EntityId    entity = 0, other = 0;  // 0: none
    std::string text;            // what is wrong, with the names

    bool operator==(const Finding&) const = default;
};

const char* levelName(Level level);

// The worst first. `describe` is scripting::describe, or nothing to leave out what scripts are like. The scene isn't changed.
std::vector<Finding> scene(const Scene& scene, const std::function<const scripting::ScriptInfo&(const std::string& path)>& describe = {});

}  // namespace check
