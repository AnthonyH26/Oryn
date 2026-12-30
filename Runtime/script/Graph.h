#pragma once

#include <glm/glm.hpp>
#include <nlohmann/json.hpp>

#include <map>
#include <optional>
#include <string>
#include <vector>

// Scripts that are drawn instead of written: nodes that do something, one after another, and others that work out values. A
// .graph file is translated to Python in memory, so that it can do the same, and is run, trusted, saved and shared in the same way.
namespace graph {

using json = nlohmann::ordered_json;

enum class Type { Flow, Number, Bool, Text, Vector, Entity, Any, Word, Code, Count };  // Word: a name in Python. Code: Python itself
const char*         typeName(Type type);
std::optional<Type> typeOf(const std::string& name);

struct Pin {
    std::string              name;
    Type                     type  = Type::Any;
    json                     value;            // without a link. Null: nothing; for entities, the one that the script belongs to
    bool                     fixed = false;    // has no links
    std::vector<std::string> choices;
    std::string              code;             // outputs: how to get it from the result, which is $

    std::string label() const;
};

struct Kind {
    enum class Sort { Event, Action, Value };

    std::string      id, category, title, help;
    Sort             sort = Sort::Action;
    std::vector<Pin> in, out;  // including those of the flow
    std::string      code;     // {input}, $: the result. Events: when it happens, see Graph.cpp

    const Pin* input(const std::string& name) const;
    const Pin* output(const std::string& name) const;
};
const std::vector<Kind>& kinds();
const Kind*              findKind(const std::string& id);

struct Variable {
    std::string name;
    Type        type = Type::Number;
    json        value;
    std::string hint;
    bool        shown  = true;   // in the Inspector, where each entity can have its own value
    bool        shared = false;  // the same for everybody in a multiplayer game

    bool operator==(const Variable&) const = default;
};
struct Node {
    int                         id = 0;
    std::string                 kind;
    std::optional<glm::vec2>    at;  // upper left corner; without one, wherever there is room
    std::map<std::string, json> values;
    std::string                 note;  // for people

    bool operator==(const Node&) const = default;
};
struct Link {
    int         from = 0;
    std::string output;
    int         to = 0;
    std::string input;

    bool operator==(const Link&) const = default;
};
struct Graph {
    std::string           description;
    bool                  everywhere = false;  // see Script.everywhere in oryn.pyi
    std::vector<Variable> variables;
    std::vector<Node>     nodes;
    std::vector<Link>     links;

    Node*       find(int id);
    const Node* find(int id) const;
    int         freeId() const;
    bool        operator==(const Graph&) const = default;
};

Graph       read(const std::string& text);  // throws std::exception. Unknown kinds are kept, and are a problem when it is translated
std::string write(const Graph& graph);

// Of a node, whose inputs and outputs can depend on what is chosen in it.
std::vector<Pin> inputs(const Graph& graph, const Node& node);
std::vector<Pin> outputs(const Graph& graph, const Node& node);
bool             fits(Type from, Type to);  // whether a link can lead from the one to the other
// Adds it, instead of what is in its way. Says why not, or "".
std::string connect(Graph& graph, const Link& link);
void        remove(Graph& graph, int node);
void        rename(Graph& graph, std::string variable, std::string name);  // also in the nodes
json        zero(Type type);  // the first value of a variable

constexpr float kWidth = 200.0f, kTitle = 28.0f, kRow = 22.0f;
glm::vec2       sizeOf(const Graph& graph, const Node& node);
void            arrange(Graph& graph);  // gives a place to those without one

struct Problem {
    int         node = 0;  // 0 = the whole
    std::string text;
};
struct Python {
    std::string          text;
    std::vector<int>     nodes;  // for each line, the node that it comes from; 0 = none
    std::vector<int>     lines;  // for each line, which one it is without those that are only there to be watched, from 1
    std::vector<Problem> problems;
};
// Watched, it does the same, and also calls _did(self, node) whenever a node is done, and _saw(self, node, output, value) for each value.
Python      translate(const Graph& graph, const std::string& fileName, bool watched = false);
std::string titleOf(const Graph& graph, int node);     // for messages
std::string className(const std::string& fileName);    // my_door.py -> MyDoor
std::string starter();                                 // contents of a new file

}  // namespace graph
