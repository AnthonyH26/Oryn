#pragma once

// Game code in Python. A script is a .py file with a class that derives from oryn.Script, or a .graph file that is translated to
// one (see Graph.h); entities run it by their Scripts
// component. The language comes with the engine, in the folder python/ beside the program. Main thread only.
// What scripts can use is described in oryn.pyi.

#include "scene/Components.h"

#include <functional>
#include <string>
#include <vector>

namespace scripting {

// From now on, every Runtime runs the scripts of its scene. Without the folder python/, they report an error instead.
void install();
bool available(std::string& error);  // starts Python if it isn't running yet

// What a file contains. Found out without running it, so this is safe for files from anyone.
struct Property {  // a value in the class that can be set for each entity
    std::string name;
    ScriptValue value;            // as written in the file
    bool        integer = false;  // only whole numbers
    std::string hint;             // the comment behind it
    std::vector<std::string> options;  // of a text: the only ones that it can be, if there are any
    ScriptItem  item{};           // of a list: a new one of its kind

    bool fits(const ScriptValue& v) const;  // whether it can have this value
};
struct ScriptInfo {
    std::string              className, description;
    std::vector<Property>    properties;
    std::vector<std::string> callbacks;  // that it has, such as "update"
    std::string              error;      // why it cannot be used; "" if it can

    const Property* find(const std::string& name) const;
};
const ScriptInfo& describe(const std::string& path);  // remembered until forget()
void              forget(const std::string& path);    // after the file has changed

// Scripts can do whatever the user can, so not every file should run. By default, all may.
void setTrust(std::function<bool(const std::string& path)> trusted);
bool trusted(const std::string& path);

// Which nodes of a graph are done while the game runs, and what their outputs are worth. Only one graph at a time, for the editor and agents; it is
// watched from now on, also in games that begin later. "" = none, and then it costs nothing.
void follow(const std::string& path);
struct Followed {
    struct Node {
        int   node = 0, times = 0;
        float last = 0.0f;  // game time
    };
    struct Value {
        int         node = 0, output = 0;  // which one, as in graph::outputs()
        std::string text;                  // for people
    };
    EntityId           entity = 0;  // whose script it is; 0 = it hasn't run yet
    int                all    = 0;  // so many objects have run it
    std::vector<Node>  nodes;
    std::vector<Value> values;
};
Followed followed(EntityId entity = 0);  // 0 = one that ran lately

// How long a script can keep the game waiting before it is stopped with an error.
void setTimeLimit(float seconds);

std::string api();                                 // oryn.pyi: everything that scripts can use, with explanations
std::string starter(const std::string& fileName);  // contents of a new script

}  // namespace scripting
