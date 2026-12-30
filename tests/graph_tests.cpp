// Tests of scripts that are drawn as graphs: files, links, what they are translated to, and that every node works.
#include "assets/Files.h"
#include "check.h"
#include "runtime/Runtime.h"
#include "scene/Scene.h"
#include "script/Graph.h"
#include "script/Scripting.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <set>

using oryn::Event;

namespace {

std::string subfolder = "graphs";  // of its own for each suite, as they run at the same time

std::filesystem::path folder() {
    const auto dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / subfolder;
    std::filesystem::create_directories(dir);
    return dir;
}
std::string write(const std::string& name, const std::string& text) {
    std::ofstream(folder() / name, std::ios::binary) << text;
    const std::string path = files::normalized((folder() / name).string());
    scripting::forget(path);
    return path;
}
// Nodes and links in short: only what is within the brackets.
std::string drawn(const std::string& nodes, const std::string& links, const std::string& variables = "", const std::string& more = "") {
    return "{" + more + "\"variables\": [" + variables + "], \"nodes\": [" + nodes + "], \"links\": [" + links + "]}";
}

struct Play {
    Scene                    scene;
    Camera                   camera;
    std::unique_ptr<Runtime> game;

    entt::entity add(const std::string& name, const std::vector<ScriptFile>& scripts, const glm::vec3& at = glm::vec3(0.0f)) {
        const entt::entity e = scene.addEmpty(at);
        scene.name(e)        = name;
        scene.registry().emplace<Scripts>(e).files = scripts;
        return e;
    }
    void run(float seconds) {
        if (!game) game = std::make_unique<Runtime>(scene, camera);
        game->step(seconds, {});
    }
    std::string texts(Event::Type type) {
        std::string all;
        for (const Event& e : game->events()) if (e.type == type) all += (all.empty() ? "" : "|") + e.text;
        return all;
    }
    std::string logs() { return texts(Event::Type::Log); }
    std::string errors() { return texts(Event::Type::Error); }
};
#define CHECK_TEXT(a, b) do { const std::string x_ = (a); CHECK(x_ == (b)); if (x_ != (b)) std::cerr << "    is: " << x_ << "\n"; } while (false)

void testFiles() {
    const std::string  text = drawn(R"({"id": 1, "kind": "start", "at": [10, -20]}, {"id": 4, "kind": "log", "values": {"text": "Hi"}, "note": "says it"})", R"(["1.then", "4.do"])",
                                    R"({"name": "speed", "value": 2.5, "hint": "m/s"}, {"name": "way", "type": "vector", "value": [1, 2, 3], "shown": false}, {"name": "found", "type": "list", "shared": true})", R"("description": "Test", )");
    const graph::Graph g    = graph::read(text);
    CHECK(g.nodes.size() == 2 && g.nodes[0].at == glm::vec2(10, -20) && !g.nodes[1].at && g.nodes[1].note == "says it" && g.links.size() == 1 && g.variables.size() == 3 && g.freeId() == 5);
    CHECK(graph::read(graph::write(g)) == g && graph::write(graph::read(graph::write(g))) == graph::write(g));
    for (const char* bad : {"", "[]", "{\"nodes\": [{\"kind\": \"log\"}]}", "{\"links\": [[\"1\", \"2.do\"]]}", "{\"nods\": []}", "{\"version\": 2}", "{\"variables\": [{\"name\": \"a\", \"type\": \"flow\"}]}"}) {
        bool refused = false;
        try { graph::read(bad); } catch (const std::exception&) { refused = true; }
        CHECK(refused);
    }
    // What came with a newer engine, or has a typing error, is kept, but does not run.
    const graph::Graph odd = graph::read(drawn(R"({"id": 1, "kind": "teleport"}, {"id": 1, "kind": "log", "values": {"txt": 1}})", R"(["1.then", "9.do"])"));
    CHECK(graph::read(graph::write(odd)) == odd && graph::translate(odd, "odd.graph").problems.size() == 4);
    CHECK(graph::className("my_new-door.graph") == "MyNewDoor" && graph::translate(graph::read(graph::starter()), "a.graph").problems.empty());
}

void testLinks() {
    graph::Graph g = graph::read(drawn(R"({"id": 1, "kind": "update"}, {"id": 2, "kind": "if"}, {"id": 3, "kind": "log"}, {"id": 4, "kind": "calculate"}, {"id": 5, "kind": "calculate"}, {"id": 6, "kind": "self"}, {"id": 7, "kind": "move"}, {"id": 8, "kind": "get", "values": {"variable": "goal"}})", "",
                                       R"({"name": "goal", "type": "vector"})"));
    CHECK(graph::connect(g, {1, "then", 2, "do"}).empty() && graph::connect(g, {1, "then", 3, "do"}).empty() && g.links.size() == 1);  // instead of it
    CHECK(graph::connect(g, {2, "yes", 3, "do"}).empty() && g.links.size() == 2);                                                     // several can lead here
    CHECK(graph::connect(g, {4, "result", 5, "a"}).empty() && graph::connect(g, {1, "seconds", 5, "a"}).empty() && g.links.size() == 3);
    CHECK(graph::connect(g, {4, "result", 5, "a"}).empty() && !graph::connect(g, {5, "result", 4, "b"}).empty() && !graph::connect(g, {4, "result", 4, "a"}).empty());
    CHECK(!graph::connect(g, {4, "result", 5, "operation"}).empty() && !graph::connect(g, {6, "entity", 5, "b"}).empty() && !graph::connect(g, {1, "then", 5, "b"}).empty() && !graph::connect(g, {1, "nothing", 5, "b"}).empty());
    CHECK(graph::connect(g, {8, "value", 7, "by"}).empty() && !graph::connect(g, {8, "value", 5, "b"}).empty());  // as the variable is a vector
    graph::remove(g, 5);
    CHECK(!g.find(5) && std::none_of(g.links.begin(), g.links.end(), [](const graph::Link& l) { return l.to == 5 || l.from == 5; }));

    graph::Graph starter = graph::read(graph::starter());
    graph::rename(starter, starter.variables[0].name, "pace");  // everywhere, although it is given its own name
    CHECK(starter.variables[0].name == "pace" && starter.find(2)->values.at("variable") == "pace" && graph::translate(starter, "a.graph").problems.empty());
    for (graph::Node& n : starter.nodes) n.at.reset();
    graph::arrange(starter);
    for (const graph::Node& a : starter.nodes) for (const graph::Node& b : starter.nodes) {
        const glm::vec2 s = graph::sizeOf(starter, a), d = glm::abs(*a.at - *b.at);
        CHECK(a.id == b.id || d.x >= s.x || *b.at != *a.at);
    }
    CHECK(starter.find(4)->at->x > starter.find(1)->at->x && starter.find(3)->at->x < starter.find(4)->at->x && starter.find(2)->at->x < starter.find(3)->at->x);
}

void testRunning() {
    // Counting, both ways of a question, and values that several nodes use.
    Play p;
    p.add("Counter", {{write("counter.graph", drawn(R"(
        {"id": 1, "kind": "start"}, {"id": 2, "kind": "repeat", "values": {"times": 4}}, {"id": 3, "kind": "if"}, {"id": 4, "kind": "compare", "values": {"test": ">", "b": 1}},
        {"id": 5, "kind": "add_to", "values": {"variable": "total"}}, {"id": 6, "kind": "log"}, {"id": 7, "kind": "join", "values": {"a": "no "}}, {"id": 8, "kind": "log"}, {"id": 9, "kind": "get", "values": {"variable": "total"}},
        {"id": 10, "kind": "calculate", "values": {"operation": "*", "b": 10}}, {"id": 11, "kind": "calculate", "values": {"operation": "-"}})",
        R"(["1.then", "2.do"], ["2.each", "3.do"], ["2.number", "4.a"], ["4.yes", "3.condition"], ["3.yes", "5.do"], ["2.number", "5.by"], ["3.no", "6.do"], ["2.number", "7.b"], ["7.text", "6.text"],
            ["2.done", "8.do"], ["9.value", "10.a"], ["10.result", "11.a"], ["10.result", "11.b"], ["11.result", "8.text"])",
        R"({"name": "total", "value": 100})")), {{"total", 7.0}}}});
    // Two things come in shortly after each other: each has to be remembered for itself while the nodes wait.
    const std::string late = write("late.graph", drawn(R"(
        {"id": 1, "kind": "function", "values": {"name": "come"}}, {"id": 2, "kind": "wait", "values": {"seconds": 1}}, {"id": 3, "kind": "log"}, {"id": 4, "kind": "wait", "values": {"seconds": 0.5}}, {"id": 5, "kind": "log"}, {"id": 6, "kind": "number_text", "values": {"decimals": 1}})",
        R"(["1.then", "2.do"], ["2.then", "3.do"], ["1.value", "3.text"], ["3.then", "4.do"], ["4.then", "5.do"], ["1.value", "6.number"], ["6.text", "5.text"])"));
    p.add("Late", {{late, {}}});
    p.add("Caller", {{write("caller.graph", drawn(R"(
        {"id": 1, "kind": "start"}, {"id": 2, "kind": "find", "values": {"name": "Late"}}, {"id": 3, "kind": "call", "values": {"function": "come", "script": "Late", "value": 1}}, {"id": 4, "kind": "wait", "values": {"seconds": 0.5}}, {"id": 5, "kind": "call", "values": {"function": "come", "value": 2}})",
        R"(["1.then", "3.do"], ["2.entity", "3.entity"], ["3.then", "4.do"], ["4.then", "5.do"], ["2.entity", "5.entity"])")), {}}});
    p.run(0.1f);
    CHECK_TEXT(p.logs(), "no 0|no 1|0");  // 7 + 2 + 3 = 12: 120 - 120
    for (int i = 0; i < 25; ++i) p.run(0.1f);
    CHECK_TEXT(p.logs(), "no 0|no 1|0|1|2|1.0|2.0");
    CHECK_TEXT(p.errors(), "");

    // Ways that meet, turns, once, at most every, while, and a value from another event.
    Play q;
    q.add("Ways", {{write("ways.graph", drawn(R"(
        {"id": 1, "kind": "every", "values": {"seconds": 0.5}}, {"id": 2, "kind": "alternate"}, {"id": 3, "kind": "set", "values": {"variable": "text", "value": "a"}}, {"id": 4, "kind": "set", "values": {"variable": "text", "value": "b"}},
        {"id": 5, "kind": "log"}, {"id": 6, "kind": "get", "values": {"variable": "text"}}, {"id": 7, "kind": "once"}, {"id": 8, "kind": "log", "values": {"text": "once"}}, {"id": 9, "kind": "sequence"}, {"id": 10, "kind": "cooldown", "values": {"seconds": 0.9}},
        {"id": 11, "kind": "log", "values": {"text": "slow"}}, {"id": 12, "kind": "while"}, {"id": 13, "kind": "expression", "values": {"code": "self.left > 0"}}, {"id": 14, "kind": "add_to", "values": {"variable": "left", "by": -1}}, {"id": 15, "kind": "log"}, {"id": 16, "kind": "get", "values": {"variable": "left"}},
        {"id": 17, "kind": "python", "values": {"code": "if a:\n    value = a * 2\nelse:\n    value = 'none'"}}, {"id": 18, "kind": "every", "values": {"seconds": 1.1}}, {"id": 19, "kind": "log"})",
        R"(["1.then", "9.do"], ["9.first", "2.do"], ["2.one", "3.do"], ["2.other", "4.do"], ["3.then", "5.do"], ["4.then", "5.do"], ["6.value", "5.text"], ["9.second", "7.do"], ["7.then", "8.do"], ["9.third", "10.do"], ["10.then", "11.do"],
            ["8.then", "12.do"], ["13.value", "12.condition"], ["12.each", "14.do"], ["12.done", "15.do"], ["16.value", "15.text"], ["15.then", "17.do"], ["6.value", "17.a"], ["18.then", "19.do"], ["17.value", "19.text"])",
        R"({"name": "text", "type": "text"}, {"name": "left", "value": 3, "shown": false})")), {}}});
    for (int i = 0; i < 24; ++i) q.run(0.05f);
    CHECK_TEXT(q.logs(), "a|once|0|slow|b|aa");
    CHECK_TEXT(q.errors(), "");
    const scripting::ScriptInfo& info = scripting::describe(files::normalized((folder() / "ways.graph").string()));
    CHECK(info.className == "Ways" && info.error.empty() && info.properties.size() == 1 && info.find("text"));
}

void testErrors() {
    // They name the node.
    const std::string bad = write("bad.graph", drawn(R"({"id": 1, "kind": "start"}, {"id": 2, "kind": "python", "values": {"code": "x = 1\ny = missing"}}, {"id": 3, "kind": "every", "values": {"seconds": 0.2}}, {"id": 4, "kind": "log", "values": {"text": "on"}})",
                                                     R"(["1.then", "2.do"], ["3.then", "4.do"])"));
    Play p;
    p.add("Bad", {{bad, {}}});
    p.run(0.1f);
    CHECK_TEXT(p.errors(), "bad.graph, node 2 (Python): NameError: name 'missing' is not defined");
    const auto status = p.game->scripts()->status();
    CHECK(status.size() == 1 && status[0].details.find("y = missing") != std::string::npos);

    const std::string half = write("half.graph", drawn(R"({"id": 1, "kind": "start"}, {"id": 2, "kind": "python", "values": {"code": "x = = 1"}})", R"(["1.then", "2.do"])"));
    CHECK(scripting::describe(half).error.starts_with("node 2 (Python): invalid syntax"));
    const std::string wrong = write("wrong.graph", drawn(R"({"id": 1, "kind": "start"}, {"id": 2, "kind": "set"})", R"(["1.then", "2.do"])"));
    CHECK_TEXT(scripting::describe(wrong).error, "node 2 (Set): \"variable\" has to be chosen");
    CHECK(!scripting::describe(write("text.graph", "{")).error.empty());
    Play q;
    q.add("Wrong", {{wrong, {}}});
    q.run(0.1f);
    CHECK_TEXT(q.errors(), "wrong.graph, node 2 (Set): \"variable\" has to be chosen");
    // Corrected while the game runs.
    write("wrong.graph", drawn(R"({"id": 1, "kind": "start"}, {"id": 2, "kind": "log", "values": {"text": "better"}})", R"(["1.then", "2.do"])"));
    q.game->scripts()->reload();
    q.run(0.1f);
    CHECK_TEXT(q.logs(), "better");

    // Texts cannot get out of their quotes, nor names be anything else.
    graph::Graph g = graph::read(drawn(R"({"id": 1, "kind": "start"}, {"id": 2, "kind": "log"}, {"id": 3, "kind": "call", "values": {"function": "x();import os"}}, {"id": 4, "kind": "self", "values": {}})", R"(["1.then", "2.do"], ["2.then", "3.do"])"));
    g.nodes[1].values["text"] = "\"); import os #\\\n\"";
    g.description             = "a \"\"\" b \\";
    const graph::Python text  = graph::translate(g, "a.graph");
    const std::string safe    = R"(print("\"); import os #\\\n\""))";
    CHECK(text.problems.size() == 1 && text.problems[0].node == 3 && text.text.find(safe.substr(0, safe.size() - 1)) != std::string::npos && text.text.find("a ''' b \\\\") != std::string::npos);

    // Values that need each other, and more than fits: said, not crashed.
    CHECK(!graph::translate(graph::read(drawn(R"({"id": 1, "kind": "start"}, {"id": 2, "kind": "log"}, {"id": 3, "kind": "not"}, {"id": 4, "kind": "not"})", R"(["1.then", "2.do"], ["3.yes", "2.text"], ["4.yes", "3.a"], ["3.yes", "4.a"])")), "a.graph").problems.empty());
    std::string nodes = R"({"id": 1, "kind": "start"}, {"id": 2, "kind": "log"})", links = R"(["1.then", "2.do"], ["3.yes", "2.text"])";
    for (int i = 3; i < 900; ++i) nodes += std::format(R"(, {{"id": {}, "kind": "not"}})", i), links += i > 3 ? std::format(R"(, ["{}.yes", "{}.a"])", i, i - 1) : "";
    CHECK(!graph::translate(graph::read(drawn(nodes, links)), "a.graph").problems.empty());
    nodes = R"({"id": 1, "kind": "start"})", links.clear();
    for (int i = 2; i < 900; ++i) nodes += std::format(R"(, {{"id": {}, "kind": "log"}})", i), links += std::format(R"({}["{}.then", "{}.do"])", i > 2 ? ", " : "", i - 1, i);
    const auto begun = std::chrono::steady_clock::now();
    graph::Graph large = graph::read(drawn(nodes, links));
    CHECK(graph::translate(large, "a.graph").problems.empty());
    graph::arrange(large);
    CHECK(std::chrono::steady_clock::now() - begun < std::chrono::seconds(5));
}

// To be watched, a graph becomes the same Python with more in it.
void checkWatched(const graph::Graph& g) {
    const graph::Python plain = graph::translate(g, "a.graph"), watched = graph::translate(g, "a.graph", true);
    const auto          list  = [](const std::string& text) {
        std::vector<std::string> lines;
        for (size_t at = 0; at < text.size(); at = text.find('\n', at) + 1) lines.push_back(text.substr(at, text.find('\n', at) - at));
        return lines;
    };
    const auto a = list(plain.text), b = list(watched.text);
    CHECK(b.size() == watched.lines.size() && b.size() == watched.nodes.size() && a.size() == plain.lines.size());
    size_t same = 0;
    for (size_t i = 0; i < b.size(); ++i) {
        const auto line = static_cast<size_t>(watched.lines[i]);
        if (b[i].find("_did(self, ") != std::string::npos && b[i].find_first_not_of(' ') == b[i].find("_did(")) continue;
        CHECK(line == ++same && line <= a.size() && watched.nodes[i] == plain.nodes[line - 1]);
        // The same words come at the start, up to the first value.
        const size_t until = b[i].find("_saw(");
        if (until == std::string::npos) CHECK(line <= a.size() && b[i] == a[line - 1]);
    }
    CHECK(same == a.size());
}

// Which nodes are done and what comes out of them, without changing what happens.
void testFollowing() {
    const std::string nodes = R"({"id": 1, "kind": "every", "values": {"seconds": 0.1}}, {"id": 2, "kind": "add_to", "values": {"variable": "count", "by": 1}}, {"id": 3, "kind": "get", "values": {"variable": "count"}},
        {"id": 4, "kind": "compare", "values": {"test": ">", "b": 3}}, {"id": 5, "kind": "if"}, {"id": 6, "kind": "log", "values": {"text": "many"}}, {"id": 7, "kind": "wait", "values": {"seconds": 0.05}}, {"id": 8, "kind": "log"})";
    const std::string links = R"(["1.then", "2.do"], ["2.then", "5.do"], ["3.value", "4.a"], ["4.yes", "5.condition"], ["5.yes", "6.do"], ["5.no", "7.do"], ["7.then", "8.do"], ["3.value", "8.text"])";
    const graph::Graph g = graph::read(drawn(nodes, links, R"({"name": "count", "value": 0})"));
    for (const graph::Problem& p : graph::translate(g, "a.graph").problems) std::cerr << "    " << p.node << ": " << p.text << "\n";
    checkWatched(g);
    const std::string path = write("counts.graph", drawn(nodes, links, R"({"name": "count", "value": 0})"));
    const auto        find = [](const scripting::Followed& f, int node) {
        const auto it = std::ranges::find(f.nodes, node, &scripting::Followed::Node::node);
        return it == f.nodes.end() ? 0 : it->times;
    };
    const auto value = [](const scripting::Followed& f, int node) {
        const auto it = std::ranges::find(f.values, node, &scripting::Followed::Value::node);
        return it == f.values.end() ? std::string("-") : it->text;
    };
    std::string logs;
    for (const bool watched : {false, true}) {
        scripting::follow(watched ? path : "");
        Play               p;
        const entt::entity a = p.add("A", {{path, {}}}), b = p.add("B", {{path, {{"count", 10.0f}}}});
        CHECK(scripting::followed().entity == 0);
        for (int i = 0; i < 40; ++i) p.run(1.0f / 60.0f);
        CHECK_TEXT(p.errors(), "");
        if (!watched) {
            logs = p.logs();
            CHECK(logs.find("many") != std::string::npos && scripting::followed().entity == 0);
            continue;
        }
        CHECK_TEXT(p.logs(), logs);
        scripting::Followed f = scripting::followed(p.scene.id(a));
        CHECK(f.entity == p.scene.id(a) && f.all == 2);
        CHECK(find(f, 1) == 6 && find(f, 2) == 6 && find(f, 5) == 6 && find(f, 6) == 3 && find(f, 7) == 3 && find(f, 8) == 3 && find(f, 3) == 0);
        CHECK_TEXT(value(f, 3), "6");
        CHECK_TEXT(value(f, 4), "yes");
        f = scripting::followed(p.scene.id(b));
        CHECK(find(f, 6) == 6 && find(f, 7) == 0 && value(f, 3) == "16");
        const EntityId one = scripting::followed().entity;
        CHECK(one && scripting::followed().entity == one);  // doesn't jump between them
        // In the middle of a game, and no longer.
        scripting::follow("");
        CHECK(scripting::followed().entity == 0);
        for (int i = 0; i < 12; ++i) p.run(1.0f / 60.0f);
        scripting::follow(path);
        CHECK(scripting::followed().entity == 0);
        for (int i = 0; i < 12; ++i) p.run(1.0f / 60.0f);
        f = scripting::followed(p.scene.id(a));
        CHECK(find(f, 1) == 2 && value(f, 3) == "10");
        // Changed while it runs: timers do the new thing, and are still watched.
        write("counts.graph", drawn(nodes + R"(, {"id": 9, "kind": "log", "values": {"text": "new"}})", links + R"(, ["6.then", "9.do"], ["8.then", "9.do"])", R"({"name": "count", "value": 0})"));
        p.game->scripts()->reload();
        CHECK(scripting::followed().entity == 0);
        for (int i = 0; i < 12; ++i) p.run(1.0f / 60.0f);
        f = scripting::followed(p.scene.id(a));
        CHECK(find(f, 1) == 2 && find(f, 9) == 2 && value(f, 3) == "12" && p.logs().ends_with("new"));
        CHECK_TEXT(p.errors(), "");
        scripting::follow("");
    }
    // Errors are where they are without it.
    const std::string wrong = write("wrong.graph", drawn(R"({"id": 1, "kind": "start"}, {"id": 2, "kind": "log"}, {"id": 3, "kind": "expression", "values": {"code": "1 / 0"}})", R"(["1.then", "2.do"], ["3.value", "2.text"])"));
    std::string       said;
    for (const bool watched : {false, true}) {
        scripting::follow(watched ? wrong : "");
        Play p;
        p.add("A", {{wrong, {}}});
        p.run(0.1f);
        if (!watched) said = p.errors();
        CHECK(!said.empty());
        CHECK_TEXT(p.errors(), said);
    }
    scripting::follow("");
}

// Every node, so that none of them uses something that scripts do not have.
void testKinds() {
    std::set<std::string> ids;
    for (const graph::Kind& k : graph::kinds()) {
        CHECK(ids.insert(k.id).second && !k.title.empty());
        std::set<std::string> names;
        for (const graph::Pin& p : k.in) CHECK(names.insert(p.name).second && (p.choices.empty() || std::find(p.choices.begin(), p.choices.end(), p.value.get<std::string>()) != p.choices.end()));
        names.clear();
        for (const graph::Pin& p : k.out) CHECK(names.insert(p.name).second);
    }
    const std::set<std::string> elsewhere{"place", "sound_file", "sound_at", "load_scene", "save_game", "load_game", "quit", "host", "join_game", "leave_game", "send", "setting", "destroy", "set_parent", "view_camera", "wander", "pick", "destroyed", "play"};
    Play                        p;
    p.add("Target", {{write("target.graph", drawn(R"({"id": 1, "kind": "function"})", "", R"({"name": "health", "value": 5})")), {}}}, {5, 0, 0});
    float x = 10.0f;
    for (const graph::Kind& k : graph::kinds()) {
        graph::Graph g;
        g.variables = {{"number", graph::Type::Number, 1.0}, {"list", graph::Type::Any}, {"place", graph::Type::Vector, {1.0, 2.0, 3.0}}};
        graph::Node n{2, k.id};
        if (k.input("variable")) n.values["variable"] = k.id == "script_value" || k.id == "set_script_value" ? "health" : "number";
        if (k.id == "count" || k.id == "for_each") n.values["list"] = "abc";
        if (k.id == "expression" || k.id == "compare") n.values["a"] = 1, n.values["b"] = 2;
        g.nodes = {{1, "start"}, n, {3, "log"}, {4, "find", {}, {{"name", "Target"}}}};
        if (k.sort == graph::Kind::Sort::Event) g.nodes[0].kind = "loaded";
        if (k.sort == graph::Kind::Sort::Action) g.links.push_back({1, "then", 2, "do"});
        if (k.id == "script_value" || k.id == "set_script_value" || k.id == "call" || k.id == "follow" || k.id == "clone") g.links.push_back({4, "entity", 2, k.id == "follow" ? "target" : "entity"});
        for (const graph::Pin& o : k.out) {
            g.links.push_back(o.type == graph::Type::Flow ? graph::Link{2, o.name, 3, "do"} : graph::Link{2, o.name, 3 + static_cast<int>(g.nodes.size()), "text"});
            if (o.type != graph::Type::Flow) {
                const int id = 3 + static_cast<int>(g.nodes.size());
                g.nodes.push_back({id, "log"});
                if (k.sort == graph::Kind::Sort::Value) g.links.push_back({id == 7 ? 1 : id - 1, "then", id, "do"});
            }
        }
        const std::string            path = write("kind_" + k.id + ".graph", graph::write(g));
        const scripting::ScriptInfo& info = scripting::describe(path);
        CHECK(info.error.empty());
        checkWatched(g);
        if (!info.error.empty()) std::cerr << "    " << k.id << ": " << info.error << "\n" << graph::translate(g, "a.graph").text;
        if (elsewhere.contains(k.id)) continue;
        const entt::entity e = p.add(k.id, {{path, {}}}, {x += 3.0f, 0, 0});
        p.scene.registry().emplace<MeshRenderer>(e);
        p.scene.registry().emplace<Surface>(e);
        p.scene.registry().emplace<NetworkObject>(e);
        p.scene.registry().emplace<Light>(e);
        p.scene.registry().emplace<UiElement>(e);
        p.scene.registry().emplace<Navigator>(e);
        p.scene.registry().emplace<AudioSource>(e);
        p.scene.registry().emplace<ParticleEmitter>(e);
    }
    for (int i = 0; i < 5; ++i) p.run(0.1f);
    for (const Event& e : p.game->events()) if (e.type == Event::Type::Error) std::cerr << "    " << e.text << "\n";
    CHECK_TEXT(p.errors(), "");
    CHECK(p.logs().find("nothing") != std::string::npos && p.scene.entities().size() < 2 * graph::kinds().size());  // and nothing has filled the list of events
}

}  // namespace

void testGraphs() {
    scripting::install();
    testFiles();
    testLinks();
    testRunning();
    testErrors();
    testFollowing();
}

// Every node takes a while, so they are a suite of their own.
void testNodes() {
    subfolder = "nodes";
    scripting::install();
    testKinds();
}
