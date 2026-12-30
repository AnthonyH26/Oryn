#pragma once

// Shared by the files of Runtime/script only: includes the headers of Python.

#include "game/Game.h"
#include "runtime/Runtime.h"
#include "scene/SceneJson.h"

#include <nanobind/nanobind.h>

#include <filesystem>

namespace scripting {

namespace nb = nanobind;

class ScriptHost;

// While one exists, Python code may run: it tells the functions of the module oryn which game they belong to, and stops code
// that takes too long.
class Call {
public:
    Call(ScriptHost* host, const std::filesystem::path& folder);
    ~Call();
    Call(const Call&) = delete;
    Call& operator=(const Call&) = delete;

private:
    ScriptHost*           host_;
    std::filesystem::path folder_;
};
ScriptHost*                  currentHost();    // null outside of games
const std::filesystem::path& currentFolder();  // of the script that is running: file names are relative to it

struct GraphSource {
    std::string              text;    // in Python
    std::vector<std::string> places;  // for each line, the node that it comes from, such as "node 3 (Push)"; "" = none
    std::string              problem;
    std::vector<int>         lines;  // see graph::Python
};
GraphSource ofGraph(const std::string& path, bool watched = false);  // throws std::exception if it cannot be read

struct Problem {
    std::string summary;  // one line: file, line, function and message
    std::string details;  // with all calls that led there
};
Problem     takeProblem();                      // the current Python error, which is cleared
nb::handle  helper(const char* name);           // a function of Helpers.py
bool        start(std::string& error);
void        print(const std::string& text);

nb::object        toPython(const SceneJson::json& j);  // lists of 3 numbers become a Vec3
SceneJson::json   toJson(nb::handle value);
// For attributes that scripts share in multiplayer games: everything arrives as what it was, also entities.
nb::object        fromShared(const SceneJson::json& j);
SceneJson::json   toShared(nb::handle value);

// An entity in Python. Only a number, as Python may keep it for longer than the game exists.
struct PyEntity {
    EntityId id   = 0;
    uint32_t game = 0;

    oryn::Entity get() const;
    bool         operator==(const PyEntity&) const = default;
};
nb::object wrap(const oryn::Entity& e);  // None if it doesn't exist
nb::object toPython(const ScriptValue& value, bool integer);
nb::object toPython(const oryn::Event& e, EntityId self);  // seen from one of the two entities

}  // namespace scripting
