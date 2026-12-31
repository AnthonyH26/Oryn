// Tests of the agent tools (against a fake editor) and of the MCP server (over real HTTP).
#include <httplib.h>  // before windows.h

#include "agent/AgentTools.h"
#include "agent/EngineHost.h"
#include "animation/Animation.h"
#include "assets/AssetDatabase.h"
#include "assets/Files.h"
#include "project/Project.h"
#include "agent/McpServer.h"
#include "scene/Camera.h"
#include "runtime/Runtime.h"
#include "runtime/TestPlayers.h"
#include "scene/History.h"
#include "scene/Materials.h"
#include "scene/SceneIO.h"
#include "script/Scripting.h"

#include "check.h"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <thread>

using json = nlohmann::ordered_json;

namespace {

class FakeHost : public EngineHost {
public:
    Scene                         theScene;
    Camera                        theCamera;
    History                       history;
    SceneState                    saved, backup;
    std::string                   path;
    std::unique_ptr<Runtime>      game;
    std::unique_ptr<TestPlayers>  others;  // go before it
    bool                          paused = false;

    FakeHost() { history.reset(theScene); }

    Scene&      scene() override { return theScene; }
    Camera&     camera() override { return theCamera; }
    bool        acts = false;
    void        agentActs(bool now) override { acts = now; }
    int         agentSteps() const override { return history.agentSteps(); }
    void        commitEdit() override { history.commit(theScene, acts); }
    bool        undoEdit() override { const bool can = history.canUndo(); history.undo(theScene); materials::follow(theScene); return can; }
    bool        redoEdit() override { const bool can = history.canRedo(); history.redo(theScene); return can; }
    History*    undoHistory() override { return &history; }
    std::string sceneFile() const override { return path; }
    bool        hasUnsavedChanges() const override { return !theScene.matches(saved); }
    void        newScene() override { theScene.startNew(); saved = theScene.state(); path.clear(); history.reset(theScene); }
    bool        openSceneFile(const std::string& p, std::string& message) override {
        SceneState s;
        if (!loadScene(p, s, theCamera, message)) return false;
        theScene.load(s);
        saved = theScene.state();
        path  = p;
        return true;
    }
    bool saveSceneFile(const std::string& p, std::string& message) override {
        if (!saveScene(p, theScene.state(), theCamera, message)) return false;
        saved = theScene.state();
        path  = p;
        return true;
    }
    // Watches a folder only once a test asks for it.
    std::unique_ptr<AssetDatabase> database;
    std::string                    assetFolder = "no-such-folder", cacheFolder = "no-such-cache";
    AssetDatabase&                 assets() override {
        if (!database) database = std::make_unique<AssetDatabase>(assetFolder, cacheFolder);
        return *database;
    }
    bool setAssetFolder(const std::string& p, std::string& message) override {
        if (!std::filesystem::is_directory(files::toPath(p))) { message = "the folder does not exist"; return false; }
        assets().setFolder(p);
        return true;
    }

    Project        theProject;
    GameBuild      made;
    std::string    madeIn;
    const Project* project() const override { return theProject ? &theProject : nullptr; }
    bool           openProject(const std::string& p, std::string& message) override {
        try { theProject = loadProject(p); } catch (const std::exception& e) { message = e.what(); return false; }
        return theProject.startScene.empty() || openSceneFile(theProject.path(theProject.startScene), message);
    }
    bool createProject(const std::string& folder, const std::string& name, std::string& message) override {
        try { theProject = ::createProject(folder, name); } catch (const std::exception& e) { message = e.what(); return false; }
        return true;
    }
    bool changeProject(const Project& p, std::string& message) override {
        try { saveProject(p); } catch (const std::exception& e) { message = e.what(); return false; }
        theProject = p;
        return true;
    }
    bool buildGame(const std::string& output, bool server, std::string& message) override {
        if (made.running) { message = "busy"; return false; }
        ++made.number;
        made.running = true;
        made.server  = server;
        madeIn       = output;
        return true;
    }
    GameBuild gameBuild() const override { return made; }
    TestRun                  tested;
    std::vector<std::string> testedFiles;
    bool runTests(const std::vector<std::string>& files, std::string& message) override {
        if (tested.running) { message = "busy"; return false; }
        tested      = {.running = true, .number = tested.number + 1, .total = 2, .results = {}, .error = ""};
        testedFiles = files;
        return true;
    }
    TestRun testRun() const override { return tested; }

    bool isPlaying() const override { return game != nullptr; }
    bool isPaused() const override { return paused; }
    void play() override {
        if (!game) { backup = theScene.state(); looked = entt::null; before = theCamera; game = std::make_unique<Runtime>(theScene, theCamera, nullptr, path);
            others = std::make_unique<TestPlayers>(*game, [this](Scene& s, Camera& c, std::string&) { s.setState(backup, 0); c = before; return true; }, path); }
        paused = false;
    }
    std::string saves;
    std::string savesFolder() const override { return saves; }
    void pause() override { paused = true; }
    TestPlayers* testPlayers() override { return others.get(); }
    void badConnection(int delay, float loss) override { network::Session::pretend(delay, loss); }
    void stop() override { others.reset(); if (game) { theScene.setState(backup, 0); theCamera = before; } game.reset(); }
    Camera         before;
    entt::entity   looked = entt::null;
    entt::entity   viewedCamera() const override { return !game ? looked : game->cameras().active() ? theScene.findById(game->cameras().active()) : entt::entity{entt::null}; }
    void           viewCamera(entt::entity e, float blend) override { if (game) game->cameras().use(e == entt::null ? 0 : theScene.id(e), blend); else looked = e; }
    void step(float seconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& worldMove) override {
        play();
        paused = true;
        game->step(seconds, actions, worldMove, [this] { return others->update(1.0f / 60.0f), false; });
    }
    Runtime* runtime() override { return game.get(); }
    std::string character;
    std::string playerModel() const override { return character; }
    glm::vec3 freeSpot(float) const override { return {float(theScene.entities().size()) * 3.0f, 0, 0}; }
    PictureRequest asked;
    void           capture(const PictureRequest& p, CaptureCallback done) override {
        asked = p;
        CapturedImage image{200, 100, std::vector<uint8_t>(200 * 100 * 3, 128)};
        done(image, "");
    }
    PerformanceStats performance() const override {
        PerformanceStats p;
        p.fps          = 60.0f;
        p.render.drawn = 7;
        return p;
    }
    void notify(const std::string&, bool) override {}
};

// Components of the n-th entity.
struct Nth {
    Scene& scene;
    template <typename C> C* get(size_t n) { return n < scene.entities().size() ? scene.find<C>(scene.entities()[n]) : nullptr; }
    size_t   size() { return scene.entities().size(); }
    EntityId id(size_t n) { return scene.id(scene.entities()[n]); }
};

struct Caller {
    AgentTools& tools;
    bool        failed = false;
    std::string text;

    json operator()(const std::string& name, const json& args = json::object()) {
        int answers = 0;
        text.clear();
        tools.call(name, args, [&](const json& result, const std::string& summary) {
            ++answers;
            failed = result.value("isError", false);
            CHECK(!summary.empty());
            if (result["content"][0]["type"] == "text") text = result["content"][0]["text"];
            else CHECK(!result["content"][0]["data"].get<std::string>().empty());
        });
        if (name == "screenshot") for (int i = 0; i < 5000 && answers == 0; ++i, std::this_thread::sleep_for(std::chrono::milliseconds(1))) tools.update();  // made on another thread
        CHECK(answers == 1);
        const json parsed = json::parse(text, nullptr, false);
        return parsed.is_discarded() ? json() : parsed;
    }
};

}  // namespace

// Parents over the agent interface.
static void testHierarchyTools() {
    FakeHost   host;
    AgentTools tools(host);
    Caller     call{tools};
    Scene&     scene = host.theScene;
    auto       named = [&](const char* n) { for (const entt::entity e : scene.entities()) if (scene.name(e) == n) return e; return entt::entity{entt::null}; };
    auto       at    = [&](const char* n, const glm::vec3& p) { return glm::distance(scene.world(named(n)).position, p) < 1e-3f; };
    const json cube  = {{"shape", "Cube"}};

    json r = call("create_entities", {{"entities", {{{"name", "Car"}, {"position", {10, 1, 0}}, {"rotation", {0, 90, 0}}, {"scale", {2, 2, 2}}},
                                                    {{"name", "Wheel"}, {"mesh", cube}, {"parent", "Car"}, {"position", {1, 0, 0}}},
                                                    {{"name", "Hub"}, {"mesh", cube}, {"parent", "Wheel"}},
                                                    {{"name", "Roof"}, {"mesh", cube}, {"parent", "Car"}, {"space", "world"}, {"position", {10, 5, 0}}, {"scale", {1, 1, 1}}},
                                                    {{"name", "Alone"}, {"mesh", cube}, {"position", {0, 0.5, 0}}}}}});
    CHECK(!call.failed && at("Wheel", {10, 1, -2}) && at("Hub", {10, 1, -2}) && at("Roof", {10, 5, 0}));
    call("update_entities", {{"updates", {{{"entity", "Hub"}, {"mesh", {{"shadows", false}}}}}}});
    CHECK(!call.failed && !scene.find<MeshRenderer>(named("Hub"))->shadows);
    CHECK(r["created"][1]["parent"] == r["created"][0]["id"] && r["created"][1]["world"]["position"][2] == -2.0 && !r["created"][0].contains("world"));
    CHECK(scene.world(named("Roof")).scale.x == 1.0f && scene.transform(named("Roof")).scale.x == 0.5f);

    // Attaching keeps the place; circles and nonsense are refused, and nothing changes.
    call("update_entities", {{"updates", {{{"entity", "Alone"}, {"parent", "Car"}, {"before", "Wheel"}}}}});
    CHECK(!call.failed && at("Alone", {0, 0.5f, 0}) && scene.entities()[1] == named("Alone"));
    const SceneState before = scene.state();
    for (const json& bad : {json{{"entity", "Car"}, {"parent", "Hub"}}, json{{"entity", "Car"}, {"parent", "Car"}}, json{{"entity", "Hub"}, {"parent", "Nobody"}},
                            json{{"entity", "Hub"}, {"parent", nullptr}, {"before", "Wheel"}}, json{{"entity", "Hub"}, {"space", "sideways"}}}) {
        call("update_entities", {{"updates", {bad}}});
        CHECK(call.failed && scene.state() == before);
    }
    call("update_entities", {{"updates", {{{"entity", "Hub"}, {"space", "world"}, {"position", {1, 2, 3}}}, {{"entity", "Wheel"}, {"parent", nullptr}}}}});
    CHECK(!call.failed && at("Wheel", {10, 1, -2}) && at("Hub", {1, 2, 3}) && scene.parent(named("Wheel")) == entt::null && scene.parent(named("Hub")) == named("Wheel"));
    call("undo");
    CHECK(scene.state() == before);

    // Only what moves by itself is listed, in world coordinates.
    call("update_entities", {{"updates", {{{"entity", "Car"}, {"rigidBody", {{"type", "dynamic"}}}, {"position", {10, 9, 0}}}}}});
    r = call("step_simulation", {{"seconds", 0.5}});
    CHECK(!call.failed && r["moved"].size() == 1 && r["moved"][0]["name"] == "Car");
    call("control_play", {{"action", "stop"}});

    r = call("delete_entities", {{"entities", {"Car", "Hub"}}});
    CHECK(!call.failed && r["deleted"].size() == 5 && scene.entities().empty());
    call("undo");
    CHECK(scene.entities().size() == 5 && scene.parent(named("Hub")) == named("Wheel"));
}

// Finding, placing and checking things.
static void testSeeing() {
    FakeHost   host;
    AgentTools tools(host);
    Caller     call{tools};
    Scene&     scene = host.theScene;
    const auto named = [&](const char* n) { for (const entt::entity e : scene.entities()) if (scene.name(e) == n) return e; return entt::entity{entt::null}; };
    const auto at    = [&](const char* n) { return scene.world(named(n)).position; };
    const auto is    = [&](const char* n, const glm::vec3& p) { return glm::distance(at(n), p) < 0.003f; };
    const json fixed = {{"type", "static"}};
    const auto shape = [&](const char* name, const char* kind, const json& more) {
        json j = {{"name", name}, {"mesh", {{"shape", kind}}}, {"rigidBody", fixed}};
        j.update(more);
        return j;
    };

    // Boxes in the world, also of turned things and of whole branches.
    json r = call("create_entities", {{"entities", {shape("Table", "Cube", {{"position", {4, 0.5, 0}}, {"scale", {2, 1, 2}}, {"rotation", {0, 45, 0}}}), shape("Ball", "Sphere", {{"position", {9, 3, 0}}, {"rotation", {30, 40, 50}}}),
                                                    shape("Knob", "Cube", {{"parent", "Table"}, {"space", "world"}, {"position", {4, 2, 0}}, {"scale", {0.5, 0.5, 0.5}}}), {{"name", "Lamp"}, {"position", {0, 3, 0}}, {"light", json::object()}}}}});
    CHECK(!call.failed && std::abs(r["created"][0]["box"]["max"][0].get<float>() - 5.4142f) < 0.001f && r["created"][1]["box"]["min"] == json({8.5, 2.5, -0.5}) && !r["created"][3].contains("box"));
    CHECK(std::abs(r["created"][0]["boxWithChildren"]["max"][1].get<float>() - 2.25f) < 0.001f && !r["created"][1].contains("boxWithChildren"));

    // On, onto and beside each other; each one sees those before it.
    r = call("create_entities", {{"entities", {shape("Cup", "Cylinder", {{"scale", {0.2, 0.4, 0.2}}, {"position", {4.5, 9, 0.5}}, {"rest", true}}), shape("Book", "Cube", {{"scale", {0.3, 0.1, 0.2}}, {"position", {4.5, 9, 0.5}}, {"rest", true}}),
                                               shape("Hat", "Cone", {{"rest", "Ball"}}), shape("Left", "Cube", {{"beside", "Table"}, {"side", "-x"}, {"gap", 0.5}}), shape("Top", "Cube", {{"beside", "Left"}, {"side", "+y"}}),
                                               shape("Sunk", "Cube", {{"position", {20, -0.3, 0}}, {"rest", true}})}}});
    CHECK(!call.failed && is("Cup", {4.5f, 1.2f, 0.5f}) && is("Book", {4.5f, 1.45f, 0.5f}) && is("Hat", {9, 4, 0}) && is("Sunk", {20, 0.5f, 0}));
    CHECK(is("Left", {4.0f - 1.4142f - 1.0f, 0.5f, 0.0f}) && is("Top", {4.0f - 1.4142f - 1.0f, 1.5f, 0.0f}));
    SceneState before = scene.state();
    call("update_entities", {{"updates", {{{"entity", "Table"}, {"position", {4, 5, 0}}, {"rest", true}}}}});  // its own knob doesn't carry it
    CHECK(!call.failed && is("Table", {4, 0.5f, 0}) && is("Knob", {4, 2, 0}));
    CHECK(call("undo").is_object());
    for (const json& bad : {json{{"entity", "Lamp"}, {"rest", true}}, json{{"entity", "Table"}, {"rest", "Knob"}}, json{{"entity", "Cup"}, {"side", "+x"}}, json{{"entity", "Cup"}, {"beside", "Table"}, {"side", "x"}}, json{{"entity", "Cup"}, {"rest", "Ball"}, {"beside", "Table"}}}) {
        call("update_entities", {{"updates", {bad}}});
        CHECK(call.failed);
    }
    CHECK(is("Table", {4, 0.5f, 0}) && scene.entities().size() == before.entities.size());

    // Overviews.
    r = call("get_scene", {{"outline", true}});
    CHECK(!call.failed && r["entities"].size() == 10 && !r.contains("environment") && r["entities"][1] == json({{"id", scene.id(named("Knob"))}, {"name", "Knob"}, {"parent", scene.id(named("Table"))}, {"position", {4.0, 2.0, 0.0}}, {"has", {"mesh", "material", "rigidBody"}}}));
    CHECK(call("get_scene", {{"has", {"light"}}})["entities"].size() == 1 && call("get_scene", {{"beneath", "Table"}})["entities"].size() == 2);
    r = call("get_scene", {{"outline", true}, {"near", {9, 3, 0}}, {"radius", 0.6}, {"has", {"mesh"}}});
    CHECK(r["entities"].size() == 2 && r["entities"][0]["name"] == "Ball" && r["entities"][1]["name"] == "Hat");
    call("get_scene", {{"has", {"wings"}}});
    CHECK(call.failed);

    // Pictures from elsewhere leave the view of the user alone.
    const glm::vec3 eye = host.theCamera.position();
    call("screenshot", {{"focus", "Table"}, {"yaw", 90}, {"pitch", 30}, {"explain", {"names", "boxes"}}});
    CHECK(!call.failed && host.asked.from && host.asked.names && host.asked.boxes && !host.asked.lights && glm::distance(host.asked.from->target, {4, 1.2f, 0}) < 1.0f && std::abs(host.asked.from->yaw - glm::radians(90.0f)) < 1e-4f);
    call("screenshot", {{"target", {0, 0, 0}}, {"position", {0, 10, 10}}});
    CHECK(!call.failed && glm::distance(host.asked.from->position(), {0, 10, 10}) < 0.01f && !host.asked.names && glm::distance(host.theCamera.position(), eye) < 1e-5f);
    call("screenshot");
    CHECK(!call.failed && !host.asked.apart());
    for (const json& bad : {json{{"camera", "Table"}}, json{{"full_window", true}, {"focus", "Table"}}, json{{"explain", {"everything"}}}, json{{"focus", "Nobody"}}}) {
        call("screenshot", bad);
        CHECK(call.failed);
    }

    // Several rays.
    r = call("raycast", {{"rays", {{{"from", {9, 9, 0}}, {"direction", {0, -1, 0}}}, {{"from", {50, 9, 0}}, {"to", {50, 5, 0}}}}}});
    CHECK(!call.failed && r["hits"].size() == 2 && r["hits"][0]["entity"]["name"] == "Hat" && r["hits"][1]["hit"] == false);
    call("raycast", {{"direction", {0, -1, 0}}});
    CHECK(call.failed);

    // Copies, with what is beneath them.
    before = scene.state();
    r      = call("duplicate_entities", {{"entity", "Table"}, {"count", {3, 1, 2}}, {"distance", {5, 0, 0}}});
    CHECK(!call.failed && r["created"].size() == 5 && r["created"][1]["position"] == json({14.0, 0.5, 0.0}) && std::abs(r["created"][2]["position"][2].get<float>() - 2.8284f) < 0.001f && scene.entities().size() == 20);
    call("undo");
    CHECK(scene.state() == before);
    r = call("duplicate_entities", {{"entity", "Ball"}, {"positions", {{4, 8, 0}, {30, 8, 0}}}, {"rest", true}});
    CHECK(!call.failed && std::abs(r["created"][0]["position"][1].get<float>() - 2.75f) < 0.003f && std::abs(r["created"][1]["position"][1].get<float>() - 0.5f) < 0.003f);
    call("undo");
    for (const json& bad : {json{{"count", {100, 100, 1}}}, json{{"count", {0, 1, 1}}}, json{{"count", {2, 1}}}, json{{"count", {4000000000, 4000000000, 4000000000}}}, json{{"positions", json::array()}}}) {
        json args = {{"entity", "Ball"}};
        args.update(bad);
        call("duplicate_entities", args);
        CHECK(call.failed && scene.state() == before);
    }

    // A level with mistakes, and one without.
    scene.clear();
    call("create_entities", {{"entities", {{{"name", "Sun"}, {"light", {{"type", "directional"}}}}, shape("Ground", "Plane", {{"position", {0, 0.001, 0}}, {"scale", {30, 1, 30}}}), {{"name", "Hero"}, {"player", json::object()}, {"mesh", nullptr}, {"position", {0, 1, 0}}, {"rest", true}},
                                           {{"name", "Eye"}, {"camera", {{"mode", "thirdPerson"}}}}, {{"name", "Crate"}, {"mesh", {{"shape", "Cube"}}}, {"position", {3, 9, 3}}, {"rest", true}}, {{"name", "Goal"}, {"position", {-6, 1, 0}}, {"rigidBody", {{"type", "trigger"}}}}}}});
    CHECK(!call.failed);
    r = call("check_scene");
    CHECK(!call.failed && r["findings"].empty());
    if (!r["findings"].empty()) std::cerr << r["findings"].dump(1) << "\n";
    const auto folder = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "check";
    std::filesystem::create_directories(folder);
    std::ofstream(folder / "bad.py", std::ios::binary) << "from oryn import Script\nclass Bad(Script):\n    def update(self dt): pass\n";
    std::ofstream(folder / "good.py", std::ios::binary) << "from oryn import Entity, Script\nclass Good(Script):\n    speed = 1.0\n    door: Entity | None = None\n";
    for (const char* f : {"bad.py", "good.py"}) scripting::forget(files::normalized((folder / f).string()));
    call("create_entities", {{"entities", {{{"name", "Stuck"}, {"mesh", {{"shape", "Cube"}}}, {"position", {3, 0.5, 3.6}}}, shape("Shelf", "Cube", {{"position", {8, 0.7, 8}}}), {{"name", "Deep"}, {"mesh", {{"shape", "Cube"}}}, {"rigidBody", nullptr}, {"position", {0, -5, 0}}},
                                           shape("Rock", "Sphere", {{"position", {8, 1, -8}}, {"scale", {2, 2, 2}}}), {{"name", "Spy"}, {"camera", {{"mode", "fixed"}}}, {"position", {8, 1, -8}}},
                                           {{"name", "Far"}, {"position", {-6, 6, 6}}, {"rigidBody", {{"type", "trigger"}}}}, {{"name", "Rope"}, {"joint", json::object()}},
                                           {{"name", "Under"}, {"ui", {{"kind", "button"}}}}, {{"name", "Over"}, {"ui", {{"kind", "panel"}, {"size", {600, 400}}}}}, {{"name", "Off"}, {"ui", {{"kind", "text"}, {"text", "Hi"}, {"anchor", {0, 0}}, {"offset", {-90, 0}}}}}}}});
    CHECK(!call.failed);
    if (call.failed) std::cerr << call.text << "\n";
    Scripts& s = scene.registry().emplace<Scripts>(named("Shelf"));
    s.files    = {{files::normalized((folder / "bad.py").string()), {}}, {files::normalized((folder / "good.py").string()), {{"speed", std::string("fast")}, {"size", 2.0}}}};
    scene.find<Surface>(named("Rock"))->colorMap.path = files::normalized((folder / "gone.png").string());
    scene.registry().emplace<Navigator>(named("Crate")).target = 9999;
    r = call("check_scene");
    const auto finds = [&](const char* level, const char* kind, const char* who, const char* other, const char* part) {
        const bool found = std::ranges::any_of(r["findings"], [&](const json& f) {
            return f["level"] == level && f["kind"] == kind && f["entity"] == scene.id(named(who)) && (!*other || f["other"] == scene.id(named(other))) && f["text"].get<std::string>().find(part) != std::string::npos;
        });
        if (!found) std::cerr << "not found: " << kind << " " << who << "\n";
        return found;
    };
    CHECK(finds("error", "missing file", "Rock", "", "gone.png") && finds("error", "entity is gone", "Crate", "", "no longer") && finds("error", "script", "Shelf", "", "bad.py"));
    CHECK(finds("error", "script", "Shelf", "", "\"speed\"") && finds("warning", "script", "Shelf", "", "\"size\"") && finds("hint", "script", "Shelf", "", "\"door\""));
    CHECK(finds("warning", "below the floor", "Deep", "", "") && finds("hint", "floats", "Shelf", "Ground", "20 cm") && finds("warning", "camera", "Spy", "Rock", "inside"));
    CHECK(finds("hint", "cannot be reached", "Far", "Hero", "") && finds("warning", "joint without effect", "Rope", "", "") && finds("warning", "menu", "Under", "Over", "covers") && finds("warning", "menu", "Off", "", "out of the screen"));
    CHECK(std::ranges::count(r["findings"], "inside of each other", [](const json& f) { return f["kind"].get<std::string>(); }) == 1 && r["findings"][0]["level"] == "error" && r["findings"].back()["level"] == "hint");
    scene.remove(named("Sun"));
    CHECK(call("check_scene")["findings"].dump().find("dark") != std::string::npos);

    // How long it takes in a large scene.
    scene.clear();
    for (int i = 0; i < 3000; ++i) scene.add(PrimitiveType::Cube, {float(i % 60) * 2.0f, 0.5f + float(i % 3) * 1.0f, float(i / 60) * 2.0f});
    const auto start = std::chrono::steady_clock::now();
    call("check_scene");
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    CHECK(!call.failed && seconds < 5.0);
    if (std::getenv("TIMES")) std::cerr << "check of 3000 bodies: " << seconds << " s\n";
}

// Building blocks and prefabs over the agent interface.
// Steps of agents that are undone together, what the user has locked, tests of the game, and progress.
static std::filesystem::path tempDir(const char* name) { return std::filesystem::temp_directory_path() / "vulkan_engine_tests" / name; }

static void testWorkingTogether() {
    FakeHost   host;
    AgentTools tools(host);
    Scene&     scene = host.theScene;
    std::string text;
    bool        failed = false;
    std::vector<std::pair<float, std::string>> heard;
    const auto call = [&](const char* name, const json& args = json::object()) {
        text.clear();
        tools.call(name, args, [&](const json& result, const std::string&) {
            failed = result.value("isError", false);
            text   = result["content"][0]["text"].get<std::string>();
        }, [&](float done, const std::string& what) { heard.push_back({done, what}); });
        return json::parse(text, nullptr, false);
    };
    const auto named = [&](const char* name) { for (const entt::entity e : scene.entities()) if (scene.name(e) == name) return e; return entt::entity{entt::null}; };
    const auto create = [&](const char* name) { call("create_entities", {{"entities", {{{"name", name}, {"mesh", {{"shape", "Cube"}}}, {"position", {0, 3, 0}}}}}}); CHECK(!failed); };

    create("A");
    create("B");
    CHECK(host.agentSteps() == 2);
    scene.name(named("A")) = "Mine";  // by the user, not committed yet: that is their step, and what came before stays
    create("C");
    CHECK(host.agentSteps() == 1);
    create("D");
    call("get_scene");
    call("undo", {{"mine", true}});
    CHECK(!failed && named("C") == entt::null && named("D") == entt::null && named("B") != entt::null && named("Mine") != entt::null && host.agentSteps() == 0);
    call("undo", {{"mine", true}});
    CHECK(failed && text.find("not one of an agent") != std::string::npos);
    call("redo");
    CHECK(!failed && named("C") != entt::null && host.agentSteps() == 1);

    // Copies for another scene, several selected, and the undo list.
    {
        FakeHost   one;
        AgentTools its(one);
        Caller     ask{its};
        const json cube = {{"shape", "Cube"}};
        ask("paste_entities", json::object());
        CHECK(ask.failed);
        ask("create_entities", {{"entities", {{{"name", "House"}, {"mesh", cube}, {"position", {0, 0.5, 0}}}, {{"name", "Door"}, {"mesh", cube}, {"parent", "House"}, {"position", {1, 0, 0}}}, {{"name", "Tree"}, {"mesh", cube}, {"position", {5, 0.5, 0}}}}}});
        json got = ask("select_entity", {{"entities", {"Tree", "House"}}});
        CHECK(!ask.failed && got["selected"].size() == 2 && one.theScene.selection().size() == 2);
        got = ask("copy_entities", {{"entities", {"Door", "House", "Tree"}}});
        CHECK(!ask.failed && got["copied"] == 2 && got["withThoseBeneath"] == 3 && one.theScene.selection().size() == 2);
        ask("update_entities", {{"updates", {{{"entity", "Tree"}, {"hidden", json::object()}}}}});
        CHECK(!ask.failed && one.theScene.registry().view<const Hidden>().size() == 1);
        got = ask("undo_list", json::object());
        CHECK(got["now"] == 2 && got["steps"][0]["what"] == "Added 2 objects" && got["steps"][1]["what"] == "Hid Tree" && got["steps"][1]["by"] == "agent");
        ask("undo", {{"to", 0}});
        CHECK(!ask.failed && one.theScene.registry().view<const MeshRenderer>().empty() && ask("undo_list", json::object())["steps"].size() == 2);
        ask("undo", {{"to", 3}});
        CHECK(ask.failed);
        ask("undo", {{"to", 1}});
        CHECK(!ask.failed && one.theScene.registry().view<const MeshRenderer>().size() == 3 && one.theScene.registry().view<const Hidden>().empty());
        ask("new_scene", {{"discard_changes", true}});
        got = ask("paste_entities", {{"position", {20, 1, 0}}});
        CHECK(!ask.failed && got["created"].size() == 2 && got["created"][0]["name"] == "House" && got["created"][1]["position"][0] == 25.0 && one.theScene.registry().view<const MeshRenderer>().size() == 3);
    }

    // Locked: the entity and what is beneath it.
    call("create_entities", {{"entities", {{{"name", "Child"}, {"parent", "B"}, {"mesh", {{"shape", "Cube"}}}}}}});
    call("create_entities", {{"entities", {{{"name", "Group"}}}}});
    call("update_entities", {{"updates", {{{"entity", "B"}, {"parent", "Group"}}}}});
    CHECK(!failed);
    scene.registry().emplace<Locked>(named("B"));
    host.commitEdit();
    const SceneState before = scene.state();
    const std::vector<std::pair<const char*, json>> refused = {
        {"update_entities", {{"updates", {{{"entity", "B"}, {"position", {1, 1, 1}}}}}}}, {"update_entities", {{"updates", {{{"entity", "Child"}, {"name", "Other"}}}}}},
        {"update_entities", {{"updates", {{{"entity", "Group"}, {"position", {5, 0, 0}}}}}}},  // would take it along
        {"update_entities", {{"updates", {{{"entity", "C"}, {"position", {1, 1, 1}}}, {{"entity", "B"}, {"material", {{"color", {1, 0, 0}}}}}}}}},
        {"delete_entities", {{"entities", {"B"}}}}, {"delete_entities", {{"entities", {"Group"}}}}, {"prefab", {{"action", "make"}, {"entity", "Group"}}}, {"undo", json::object()}};
    for (const auto& [tool, args] : refused) {
        call(tool, args);
        if (!failed || text.find("locked by the user") == std::string::npos) std::cerr << tool << " " << args.dump() << ": " << text << "\n";
        CHECK(failed && text.find("locked by the user") != std::string::npos && scene.matches(before));
    }
    call("update_entities", {{"updates", {{{"entity", "B"}, {"locked", nullptr}}}}});
    CHECK(failed && scene.matches(before));
    call("update_entities", {{"updates", {{{"entity", "C"}, {"position", {1, 1, 1}}}}}});
    CHECK(!failed);
    call("duplicate_entities", {{"entity", "B"}});
    CHECK(!failed && scene.registry().view<const Locked>().size() == 1);  // the copy is free
    // Kept in scene files.
    const std::string file = (tempDir("locked") / "locked.scene").string();
    std::string       message;
    std::filesystem::create_directories(tempDir("locked"));
    CHECK(saveScene(file, scene.state(), host.theCamera, message));
    SceneState read;
    Camera     camera;
    CHECK(loadScene(file, read, camera, message));
    Scene other;
    other.load(std::move(read));
    CHECK(other.registry().view<const Locked>().size() == 1);

    // Tests of the game.
    call("game_tests", {{"action", "list"}});
    CHECK(failed && text.find("no project") != std::string::npos);
    std::error_code ec;
    std::filesystem::remove_all(tempDir("agent_tests_project"), ec);
    std::filesystem::create_directories(tempDir("agent_tests_project"));
    CHECK(host.createProject(files::toUtf8(tempDir("agent_tests_project")), "Game", message));
    const json test = {{"about", "Waits"}, {"scene", "scenes/A.scene"}, {"steps", {{{"seconds", 1}}}}};
    json       r    = call("game_tests", {{"action", "write"}, {"file", "tests/Wait.test"}, {"test", test}});
    CHECK(!failed && r["file"] == "tests/Wait.test" && r.contains("warning"));
    CHECK(call("game_tests", {{"action", "read"}, {"file", "tests/Wait.test"}}) == test);
    r = call("game_tests", {{"action", "list"}});
    CHECK(r["tests"].size() == 1 && r["tests"][0]["about"] == "Waits" && !r["tests"][0].contains("problem"));
    for (const char* bad : {"Wait.test", "tests/Wait.txt", "../tests/Wait.test", "tests/../../Wait.test"}) {
        call("game_tests", {{"action", "write"}, {"file", bad}, {"test", test}});
        CHECK(failed && text.find("in the folder tests/") != std::string::npos);
    }
    call("game_tests", {{"action", "write"}, {"file", "tests/Bad.test"}, {"test", {{"scene", "x"}, {"steps", {{{"wait", 1}}}}}}});
    CHECK(failed && text.find("a step has no \"wait\"") != std::string::npos);
    heard.clear();
    call("game_tests", {{"action", "run"}, {"files", {"tests/Wait.test"}}});
    CHECK(text.empty() && host.testedFiles == std::vector<std::string>{"tests/Wait.test"} && heard.size() == 1 && heard[0].first == 0.0f);
    host.tested.results.push_back({"tests/Wait.test", "Waits", "", 0, 1.0f, 0.1f, {}});
    tools.update();
    CHECK(text.empty() && heard.size() == 1);  // not all the time
    std::this_thread::sleep_for(std::chrono::milliseconds(550));
    tools.update();
    CHECK(heard.size() == 2 && heard[1].first == 0.5f && heard[1].second == "1 of 2 tests are done");
    host.tested.results.push_back({"tests/B.test", "B", "step 1: no", 1, 1.0f, 0.1f, {"hello"}});
    host.tested.running = false;
    tools.update();
    r = json::parse(text);
    CHECK(!failed && r["passed"] == 1 && r["failed"] == 1 && r["tests"][1]["problem"] == "step 1: no" && !r["tests"][0].contains("problem") && r["state"] == "finished");
}

static void testBuildingTools() {
    FakeHost   host;
    AgentTools tools(host);
    Caller     call{tools};
    Scene&     scene = host.theScene;
    const auto folder = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "agent_prefabs";
    std::filesystem::remove_all(folder);
    std::filesystem::create_directories(folder / "assets");
    host.assetFolder = (folder / "assets").string();
    host.cacheFolder = (folder / "cache").string();
    const auto named = [&](const char* n) { for (const entt::entity e : scene.entities()) if (scene.name(e) == n) return e; return entt::entity{entt::null}; };

    json r = call("create_entities", {{"entities", {{{"name", "Hall"}, {"mesh", {{"block", {{"kind", "wall"}, {"size", {8, 3, 0.3}}, {"openings", {{{"at", 1}, {"width", 1.2}, {"height", 2.2}}}}}}}}, {"rest", true}, {"position", {0, 9, 0}}},
                                                    {{"name", "Steps"}, {"mesh", {{"block", {{"kind", "stairs"}, {"size", {2, 1, 2}}, {"steps", 5}}}}}, {"parent", "Hall"}, {"space", "world"}, {"position", {0, 0.5, 3}}}}}});
    CHECK(!call.failed && glm::distance(scene.transform(named("Hall")).position, {0, 1.5f, 0}) < 1e-4f && scene.find<RigidBody>(named("Hall"))->type == RigidBody::Type::Static);
    if (call.failed) std::cerr << call.text << "\n";
    call("update_entities", {{"updates", {{{"entity", "Steps"}, {"mesh", {{"block", {{"steps", 4}}}}}}}}});
    CHECK(!call.failed && scene.find<MeshRenderer>(named("Steps"))->block->steps == 4 && scene.find<MeshRenderer>(named("Steps"))->block->size == glm::vec3(2, 1, 2));
    call("update_entities", {{"updates", {{{"entity", "Steps"}, {"mesh", {{"block", {{"steps", 4000}}}}}}}}});
    CHECK(call.failed && scene.find<MeshRenderer>(named("Steps"))->block->steps == 4);

    r = call("prefab", {{"action", "make"}, {"entity", "Hall"}});
    CHECK(!call.failed && std::filesystem::exists(folder / "assets" / "prefabs" / "Hall.prefab"));
    for (const json& bad : {json{{"action", "make"}, {"entity", "Hall"}, {"file", "../out.prefab"}}, json{{"action", "make"}, {"entity", "Hall"}, {"file", "x.txt"}}, json{{"action", "place"}, {"file", "nothing.prefab"}}, json{{"action", "place"}},
                            json{{"action", "apply"}}, json{{"action", "eat"}, {"entity", "Hall"}}, json{{"action", "place"}, {"file", "prefabs/Hall.prefab"}, {"positions", {{1, 2}}}}}) {
        const SceneState before = scene.state();
        call("prefab", bad);
        CHECK(call.failed && scene.state() == before);
    }
    CHECK(!std::filesystem::exists(folder / "out.prefab"));
    r = call("prefab", {{"action", "place"}, {"file", "prefabs/Hall.prefab"}, {"position", {60, 7, 0}}});
    CHECK(!call.failed && glm::distance(scene.transform(scene.selected).position, {60, 7, 0}) < 1e-4f);
    call("undo", json::object());
    r = call("prefab", {{"action", "place"}, {"file", "prefabs/Hall.prefab"}, {"positions", {{20, 7, 0}, {40, 7, 0}}}, {"rest", true}});
    CHECK(!call.failed && r["created"].size() == 2 && r["created"][1]["position"] == json({40.0, 1.5, 0.0}) && scene.entities().size() == 6);
    const json id = r["created"][0]["id"];
    call("update_entities", {{"updates", {{{"entity", id}, {"material", {{"color", {1, 0, 0}}}}}}}});
    r = call("prefab", {{"action", "changes"}, {"entity", id}});
    CHECK(!call.failed && r["changes"].size() == 1 && r["changes"][0]["changed"] == json({"material"}));
    r = call("prefab", {{"action", "apply"}, {"entity", id}});
    CHECK(!call.failed && r["copiesInScene"] == 3 && scene.find<Surface>(named("Hall"))->color == glm::vec3(1, 0, 0));
    call("undo");
    CHECK(scene.find<Surface>(named("Hall"))->color != glm::vec3(1, 0, 0));
    call("prefab", {{"action", "revert"}, {"entity", "Hall"}});
    CHECK(!call.failed && scene.find<Surface>(named("Hall"))->color == glm::vec3(1, 0, 0));
    call("prefab", {{"action", "unlink"}, {"entity", "Hall"}});
    CHECK(!call.failed && !scene.has<PrefabPart>(named("Hall")) && !scene.has<PrefabPart>(named("Steps")));
    call("prefab", {{"action", "revert"}, {"entity", "Hall"}});
    CHECK(call.failed);

    // A script places one while the game runs.
    call("control_play", {{"action", "play"}});
    // Decals, turned by the normal of the surface.
    call("control_play", {{"action", "stop"}});
    r = call("create_entities", {{"entities", {{{"name", "Sign"}, {"decal", {{"opacity", 0.5}}}, {"material", {{"color", {1, 0, 0}}}}, {"position", {0, 1, 0.15}}, {"facing", {0, 0, 2}}}, {{"name", "Spot"}, {"decal", json::object()}, {"facing", {1, 0, 0}}}}}});
    if (call.failed) std::cerr << call.text << "\n";
    CHECK(!call.failed && scene.find<Decal>(named("Sign"))->opacity == 0.5f && glm::length(scene.transform(named("Sign")).rotation) < 1e-3f && scene.transform(named("Sign")).scale.z == 0.5f);
    CHECK(glm::distance(scene.transform(named("Spot")).orientation() * glm::vec3(0, 0, 1), glm::vec3(1, 0, 0)) < 1e-4f);
    call("create_entities", {{"entities", {{{"decal", json::object()}, {"facing", {0, 0, 0}}}}}});
    CHECK(call.failed);
    call("delete_entities", {{"entities", {"Sign", "Spot"}}});

    // Materials.
    call("control_play", {{"action", "stop"}});
    r = call("material", {{"action", "make"}, {"file", "materials/brick.material"}, {"values", {{"color", {0.6, 0.2, 0.1}}, {"roughness", 0.8}}}});
    CHECK(!call.failed && r["usersInScene"] == 0 && std::filesystem::exists(folder / "assets" / "materials" / "brick.material"));
    const std::string brick = r["file"];
    const EntityId steps = scene.id(named("Steps"));
    call("update_entities", {{"updates", {{{"entity", "Hall"}, {"material", {{"file", brick}}}}, {{"entity", steps}, {"material", {{"file", brick}}}}}}});
    if (call.failed) std::cerr << call.text << "\n";
    CHECK(!call.failed && scene.find<Surface>(named("Steps"))->roughness == 0.8f && scene.find<Surface>(named("Steps"))->file == brick);
    r = call("material", {{"action", "change"}, {"file", brick}, {"values", {{"roughness", 0.3}}}});
    CHECK(!call.failed && r["usersInScene"] == 2 && scene.find<Surface>(named("Hall"))->roughness == 0.3f && scene.find<Surface>(named("Hall"))->color == glm::vec3(0.6f, 0.2f, 0.1f));
    call("update_entities", {{"updates", {{{"entity", "Hall"}, {"material", {{"roughness", 0.5}}}}}}});
    CHECK(!call.failed && scene.find<Surface>(named("Steps"))->roughness == 0.5f);
    call("undo", json::object());
    CHECK(!call.failed && scene.find<Surface>(named("Steps"))->roughness == 0.3f);
    const auto dot = encodePng({2, 2, std::vector<uint8_t>(16, 255)});
    std::ofstream(folder / "assets" / "dot.png", std::ios::binary).write(reinterpret_cast<const char*>(dot.data()), static_cast<std::streamsize>(dot.size()));
    call("material", {{"action", "change"}, {"file", brick}, {"values", {{"emissiveMap", (folder / "assets" / "dot.png").string()}}}});
    CHECK(!call.failed && scene.find<Surface>(named("Hall"))->emissiveMap.id >= 0 && scene.find<Surface>(named("Steps"))->emissiveMap.id >= 0);
    r = call("material", {{"action", "show"}, {"file", "materials/brick.material"}});
    CHECK(!call.failed && std::abs(r["values"]["roughness"].get<float>() - 0.3f) < 1e-5f);
    for (const json& bad : {json{{"action", "make"}, {"file", "materials/brick.material"}, {"values", json::object()}}, json{{"action", "make"}, {"file", "../out.material"}, {"values", json::object()}}, json{{"action", "make"}, {"file", "x.material"}},
                            json{{"action", "change"}, {"file", "no.material"}, {"values", json::object()}}, json{{"action", "change"}, {"file", brick}, {"values", {{"shine", 1}}}}, json{{"action", "change"}, {"file", brick}}}) {
        call("material", bad);
        CHECK(call.failed);
    }
    call("update_entities", {{"updates", {{{"entity", "Hall"}, {"material", {{"file", brick}, {"roughness", 1}}}}}}});
    CHECK(call.failed);
    // One that is locked would change, too: nothing happens.
    scene.registry().emplace_or_replace<Locked>(named("Steps"));
    host.commitEdit();
    call("material", {{"action", "change"}, {"file", brick}, {"values", {{"roughness", 0.9}}}});
    CHECK(call.failed && scene.find<Surface>(named("Hall"))->roughness == 0.3f && scene.find<Surface>(named("Steps"))->roughness == 0.3f);
    scene.registry().remove<Locked>(named("Steps"));
    host.commitEdit();
    call("control_play", {{"action", "play"}});

    const oryn::Entity made = host.game->game().place((folder / "assets" / "prefabs" / "Hall.prefab").string(), {0, 50, 0});
    CHECK(made.exists() && scene.entities().size() == 8 && !host.game->game().place("no.prefab", {}).exists());
    call("control_play", {{"action", "stop"}});
    CHECK(scene.entities().size() == 6);
}

// Animations over the agent interface.
static void testAnimationTools() {
    FakeHost          host;
    AgentTools        tools(host);
    Caller            call{tools};
    Scene&            scene = host.theScene;
    const std::string robot = files::toUtf8(files::toPath(TEST_DATA_DIR) / "../../assets/models/robot.glb");
    const json machine = {{"parameters", {{{"name", "speed"}, {"source", "speed"}}, {{"name", "hop"}, {"kind", "trigger"}}}},
                          {"layers", {{{"states", {{{"name", "Idle"}, {"clip", "Idle"}}, {{"name", "Hop"}, {"clip", "Jump"}, {"loop", false}}}},
                                       {"transitions", {{{"from", "Idle"}, {"to", "Hop"}, {"when", {{{"parameter", "hop"}, {"is", true}}}}}, {{"from", "Hop"}, {"to", "Idle"}, {"exit", 1}}}}}}},
                          {"events", {{{"clip", "Jump"}, {"time", 0.3}, {"name", "off"}}}}};
    json r = call("create_entities", {{"entities", {{{"name", "Lamp"}, {"position", {0, 2, 3}}, {"light", json::object()}},
                                                    {{"name", "Robo"}, {"mesh", {{"model", robot}}}, {"rigidBody", nullptr}, {"animation", {{"clip", "Walk"}, {"ik", {{{"kind", "look"}, {"bone", "Head"}, {"target", "Lamp"}}}}}}},
                                                    {{"name", "Sword"}, {"mesh", {{"shape", "Cube"}}}, {"scale", {0.05, 0.05, 0.5}}, {"rigidBody", nullptr}, {"parent", "Robo"}, {"attachment", {{"bone", "HandR"}}}}}}});
    CHECK(!call.failed && r["created"][1]["clips"].size() == 5 && r["created"][1]["animation"]["clip"] == "Walk" && r["created"][2]["attachment"]["bone"] == "HandR");
    CHECK(scene.find<Animator>(scene.entities()[1])->ik[0].target == scene.id(scene.entities()[0]));
    r = call("get_model", {{"entity", "Robo"}});
    CHECK(!call.failed && r["clips"][1]["name"] == "Walk" && r["bones"].size() == 17 && r["bones"][0]["name"] == "Hips" && r["morphs"][0] == "BigHead");
    call("get_model", {{"entity", "Sword"}});
    CHECK(call.failed);

    const SceneState before = scene.state();
    for (const json& bad : {json{{"clip", "Fly"}}, json{{"layers", {{{"states", {{{"name", "A"}, {"clip", "Idle"}}}}, {"transitions", {{{"from", "A"}, {"to", "B"}}}}}}}}, json{{"ik", {{{"kind", "look"}, {"bone", "Tail"}}}}},
                            json{{"morphs", {{"Smile", 1}}}}, json{{"layers", {json::object()}}}, json{{"layers", 5}}, json{{"clips", "Walk"}}, json{{"ik", {{{"kind", "look"}, {"bone", "Head"}, {"target", "Nobody"}}}}}}) {
        call("update_entities", {{"updates", {{{"entity", "Robo"}, {"animation", bad}}}}});
        CHECK(call.failed && scene.state() == before);
    }
    // Misspelt within lists, with the place.
    call("update_entities", {{"updates", {{{"entity", "Robo"}, {"animation", {{"layers", {{{"states", {{{"name", "A"}, {"clip", "Idle"}}, {{"name", "B"}, {"clp", "Jump"}}}}}}}}}}}}});
    CHECK(call.failed && scene.state() == before && call.text.find("layers[0].states[1].clp") != std::string::npos);
    call("update_entities", {{"updates", {{{"entity", "Robo"}, {"animation", {{"events", {{{"clip", "Idle"}, {"when", 1}}}}}}}}}});
    CHECK(call.failed && call.text.find("events[0].when") != std::string::npos);
    call("update_entities", {{"updates", {{{"entity", "Sword"}, {"attachment", {{"bone", "Tail"}}}}}}});
    CHECK(call.failed && scene.state() == before);
    call("preview_animation", {{"entity", "Robo"}, {"name", "Jump"}, {"time", 0.5}});
    CHECK(!call.failed && scene.state() == before && animation::previewing(scene, scene.entities()[1]));
    call("preview_animation", {{"entity", "Robo"}, {"name", "Jump"}, {"next", "Nowhere"}});
    CHECK(call.failed);
    call("preview_animation", {{"entity", "Robo"}, {"name", "Jump"}, {"parameters", {{"nothing", 1}}}});
    CHECK(call.failed);
    call("preview_animation", {{"entity", "Robo"}});
    CHECK(!call.failed && !animation::previewing(scene, scene.entities()[1]));
    call("preview_animation", {{"entity", "Robo"}, {"name", "Fly"}});
    CHECK(call.failed);

    call("update_entities", {{"updates", {{{"entity", "Robo"}, {"animation", machine}}}}});
    CHECK(!call.failed && scene.find<Animator>(scene.entities()[1])->layers[0].states.size() == 2);
    call("step_simulation", {{"seconds", 0.2}});
    call("change_game", {{"change", {{{"entity", "Robo"}, {"parameters", {{"hop", true}}}}}}});
    CHECK(!call.failed);
    r = call("step_simulation", {{"seconds", 0.5}});
    CHECK(std::any_of(r["events"]["list"].begin(), r["events"]["list"].end(), [](const json& e) { return e["type"] == "animation" && e["text"] == "off" && e["entity"]["name"] == "Robo"; }));
    r = call("get_scene", {{"search", "Robo"}});
    CHECK(r["entities"][0]["animationState"] == "Hop");
    call("change_game", {{"change", {{{"entity", "Robo"}, {"play", "Run"}, {"fade", 0}}}}});
    CHECK(!call.failed && animation::current(scene, scene.entities()[1]) == "Run");
    call("change_game", {{"change", {{{"entity", "Robo"}, {"play", "Fly"}}}}});
    CHECK(call.failed);
    call("control_play", {{"action", "stop"}});

    // Characters: as the default player, from a model with such clips, by the preset, and with the clips of another file.
    host.character = files::toUtf8(files::toPath(TEST_DATA_DIR) / "../../assets/characters/mannequin.glb");
    r = call("create_entities", {{"entities", {{{"name", "Hero"}, {"player", {{"jumpHeight", 2}}}, {"position", {20, 0.92, 0}}}, {{"name", "Bot"}, {"mesh", {{"model", robot}}}, {"player", {{"moveSpeed", 1}}}},
                                               {{"name", "Extra"}, {"mesh", {{"model", host.character}}}, {"position", {40, 0.92, 0}}, {"animation", {{"preset", "locomotion"}, {"rootMotion", true}, {"clipFiles", {host.character}}}}}}}});
    CHECK(!call.failed && r["created"][0]["player"]["turnSpeed"] == 720 && r["created"][0]["player"]["jumpHeight"] == 2 && r["created"][0]["player"]["moveSpeed"] > 2.5 && r["created"][0]["animation"]["layers"][0]["states"].size() == 4);
    CHECK(r["created"][1]["player"]["moveSpeed"] == 1 && r["created"][1]["animation"]["layers"][0]["states"].size() == 2);
    CHECK(r["created"][2]["animation"]["rootMotion"] == true && r["created"][2]["clips"].size() == 2 * r["created"][0]["clips"].size() && !r["created"][2].contains("clipNotes"));
    r = call("get_model", {{"entity", "Extra"}});
    const auto clip = [&](const char* n) { return *std::find_if(r["clips"].begin(), r["clips"].end(), [&](const json& c) { return c["name"] == n; }); };
    CHECK(!call.failed && clip("mannequin/Roll_RM")["travels"] == true && !clip("Walk_Loop").contains("travels") && clip("Walk_Loop")["groundSpeed"] > 0.7);
    const SceneState made = scene.state();
    for (const json& bad : {json{{"preset", "dance"}}, json{{"clipFiles", {"none.glb"}}}, json{{"clipFiles", 3}}}) {
        call("update_entities", {{"updates", {{{"entity", "Extra"}, {"animation", bad}}}}});
        CHECK(call.failed && scene.state() == made);
    }
    call("change_game", {{"change", {{{"entity", "Extra"}, {"play", "Roll_RM"}}}}});
    CHECK(call.failed);  // not playing
    call("step_simulation", {{"seconds", 0.1}});
    call("change_game", {{"change", {{{"entity", "Extra"}, {"play", "mannequin/Roll_RM"}, {"fade", 0}}}}});
    r = call("step_simulation", {{"seconds", 1}, {"move", {1, 0}}});
    const auto moved = [&](const char* n) { return std::any_of(r["moved"].begin(), r["moved"].end(), [&](const json& m) { return m["name"] == n || (m.contains("entity") && m["entity"]["name"] == n); }); };
    CHECK(!call.failed && moved("Hero") && moved("Extra"));
    call("control_play", {{"action", "stop"}});
    CHECK(scene.state() == made);
}

// Input mapping, rays, events and changes of the running game.
static void testGameTools() {
    FakeHost   host;
    AgentTools tools(host);
    Caller     call{tools};
    Scene&     scene = host.theScene;
    const json cube  = {{"shape", "Cube"}};
    call("create_entities", {{"entities", {{{"name", "Hero"}, {"player", json::object()}, {"position", {0, 0.5, 0}}},
                                           {{"name", "Gate"}, {"position", {0, 1, -4}}, {"scale", {4, 2, 1}}, {"rigidBody", {{"type", "trigger"}}}},
                                           {{"name", "Wall"}, {"mesh", cube}, {"position", {0, 1, -9}}, {"scale", {6, 2, 1}}, {"rigidBody", {{"type", "static"}}}}}}});
    CHECK(!call.failed);

    json r = call("get_input");
    CHECK(!call.failed && r["actions"].size() == 6 && r["sources"].size() == kInputSources);
    r = call("set_input", {{"actions", {{{"name", "Fire"}, {"bindings", {"MouseLeft", "PadRightTrigger"}}},
                                        {{"name", "Jump"}, {"bindings", {"J"}}},
                                        {{"name", "Lean"}, {"kind", "axis"}, {"bindings", {{{"source", "Q"}, {"direction", {-1}}}, "E"}}}}}});
    CHECK(!call.failed && scene.environment.input.actions.size() == 8 && scene.environment.input.find("Lean")->bindings[0].direction.x == -1.0f);
    CHECK(scene.environment.input.find("Jump")->bindings.size() == 1);
    for (const json& bad : {json{{"name", "X"}, {"bindings", {"Nope"}}}, json{{"name", ""}}, json{{"name", "X"}, {"kind", "wheel"}}, json{{"name", "X"}, {"keys", {"A"}}}, json(3)}) {
        const InputMap before = scene.environment.input;
        call("set_input", {{"actions", {bad}}});
        CHECK(call.failed && scene.environment.input == before);
    }
    call("undo");
    CHECK(!call.failed && scene.environment.input == InputMap{});
    call("redo");
    call("set_input", {{"remove", {"Lean", "Unknown"}}});
    CHECK(call.failed && scene.environment.input.find("Lean"));

    // Rays work with and without a running game.
    for (int i = 0; i < 2; ++i) {
        r = call("raycast", {{"from", {0, 1, 0}}, {"to", {0, 1, -20}}, {"ignore", "Hero"}});
        CHECK(!call.failed && r["hit"] == true && r["entity"]["name"] == "Wall" && std::abs(r["distance"].get<double>() - 8.5) < 0.01 && r["normal"][2] == 1.0);
        r = call("raycast", {{"from", {0, 1, 0}}, {"to", {0, 1, -20}}, {"ignore", "Hero"}, {"radius", 0.5}});
        CHECK(!call.failed && r["entity"]["name"] == "Wall" && std::abs(r["distance"].get<float>() - 8.0f) < 0.05f);
        r = call("raycast", {{"from", {0, 1, -9}}, {"box", {1, 1, 1}}});
        CHECK(!call.failed && r["entities"].size() == 1 && r["entities"][0]["name"] == "Wall");
        call("raycast", {{"from", {0, 1, -9}}, {"box", {1, 0, 1}}});
        CHECK(call.failed);
        r = call("raycast", {{"from", {30, 5, 0}}, {"direction", {0, -1, 0}}});
        CHECK(r["entity"] == "floor" && std::abs(r["distance"].get<double>() - 5.0) < 0.01);
        r = call("raycast", {{"from", {30, 5, 0}}, {"direction", {0, 1, 0}}});
        CHECK(!call.failed && r["hit"] == false);
        call("raycast", {{"from", {0, 0, 0}}});
        CHECK(call.failed);
        if (i == 0) {
            call("change_game", {{"destroy", {"Wall"}}});
            CHECK(call.failed && scene.entities().size() == 3);
            call("get_events");
            CHECK(call.failed);
            host.play();
        }
    }
    // Walking through the gate, by action and by direction.
    const SceneState edited = host.backup;
    host.theCamera.yaw      = 0.0f;
    r = call("step_simulation", {{"seconds", 1}, {"actions", {{"Move", {0, 1}}, {"Fire", true}, {"Sprint", true}}}});
    CHECK(!call.failed && r["players"].size() == 1 && r["players"][0]["name"] == "Hero" && r["players"][0]["grounded"] == true && r["players"][0]["crouching"] == false && std::abs(r["players"][0]["velocity"][2].get<float>() + 8.0f) < 0.01f);
    CHECK(!call.failed && std::any_of(r["events"]["list"].begin(), r["events"]["list"].end(), [](const json& e) { return e["type"] == "triggerEnter" && e["entity"]["name"] == "Gate" && e["other"]["name"] == "Hero"; }));
    const auto last = r["events"]["last"];
    r = call("step_simulation", {{"seconds", 0.2}, {"actions", {{"Crouch", true}}}});
    CHECK(!call.failed && r["players"][0]["crouching"] == true);
    call("step_simulation", {{"seconds", 1}, {"actions", {{"Dance", true}}}});
    CHECK(call.failed);

    r = call("change_game", {{"create", {{{"name", "Shot"}, {"mesh", {{"shape", "Sphere"}}}, {"position", {0, 5, -6}}, {"velocity", {0, 0, -10}}}}},
                             {"change", {{{"entity", "Hero"}, {"position", {0, 0.5, 5}}}}}});
    CHECK(!call.failed && r["created"][0]["velocity"][2] == -10.0 && r["changed"][0]["position"][2] == 5.0);
    r = call("step_simulation", {{"seconds", 1}});
    CHECK(std::any_of(r["events"]["list"].begin(), r["events"]["list"].end(), [](const json& e) { return e["type"] == "created"; }));
    r = call("get_events", {{"since", last}, {"limit", 1}});
    CHECK(!call.failed && r["list"].size() == 1 && r["list"][0]["type"] == "created" && r.contains("omitted"));
    const size_t count = scene.entities().size();
    call("change_game", {{"create", {{{"name", "Shot"}, {"mesh", cube}}}}});  // the name is used
    CHECK(call.failed && scene.entities().size() == count);
    call("change_game", {{"change", {{{"entity", "Shot"}, {"velocity", {1, 2}}}}}});
    CHECK(call.failed);
    r = call("change_game", {{"change", {{{"entity", "Shot"}, {"parent", "Hero"}, {"material", {{"metallic", 1}}}, {"impulse", {0, 1, 0}}}}}, {"destroy", {"Wall"}}});
    CHECK(!call.failed && r["destroyed"] == 1 && scene.entities().size() == count - 1);
    r = call("step_simulation", {{"seconds", 0.5}});
    CHECK(!call.failed);
    call("control_play", {{"action", "stop"}});
    CHECK(!call.failed && scene.state() == edited);
}

// Models, textures and the asset folder over the agent interface.
static void testAssetTools() {
    const auto dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "asset_tools";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir / "in");
    const auto png = encodePng({2, 2, std::vector<uint8_t>(16, 255)});
    for (const char* n : {"in/brick.png", "in/brick_normal.png"}) std::ofstream(dir / n, std::ios::binary).write(reinterpret_cast<const char*>(png.data()), std::streamsize(png.size()));
    std::ofstream(dir / "in/tri.obj") << "mtllib tri.mtl\nusemtl Red\nv 0 0 0\nv 2 0 0\nv 0 2 0\nf 1 2 3\n";
    std::ofstream(dir / "in/tri.mtl") << "newmtl Red\nKd 1 0 0\n";

    FakeHost host;
    host.assetFolder = files::toUtf8(dir / "in");
    host.cacheFolder = files::toUtf8(dir / "cache");
    AgentTools tools(host);
    Caller     call{tools};
    Nth        nth{host.theScene};

    for (int i = 0; i < 1000 && (host.assets().update(), !host.assets().scanned() || host.assets().pending()); ++i) std::this_thread::sleep_for(std::chrono::milliseconds(10));
    json r = call("list_assets");
    CHECK(!call.failed && r["assets"].size() == 3 && !r.contains("note"));
    {  // named as in the list, wherever the scene is
        json made = call("create_entities", {{"entities", {{{"name", "ByName"}, {"mesh", {{"model", "tri.obj"}}}}}}});
        CHECK(!call.failed && made["created"].size() == 1);
        call("delete_entities", {{"entities", {"ByName"}}});
        host.commitEdit();
    }
    r = call("list_assets", {{"type", "model"}, {"search", "TRI"}});
    CHECK(r["assets"].size() == 1 && r["assets"][0]["triangles"] == 1 && r["assets"][0]["size"][0] == 2.0);
    const std::string model = r["assets"][0].value("path", "");
    const std::string brick = files::toUtf8(dir / "in/brick.png"), normal = files::toUtf8(dir / "in/brick_normal.png");
    r = call("list_assets", {{"limit", 1}});
    CHECK(r["assets"].size() == 1 && r["omitted"] == 2);
    call("preview_asset", {{"asset", "tri.obj"}});
    CHECK(!call.failed);
    call("preview_asset", {{"asset", "nope"}});
    CHECK(call.failed);

    call("create_entities", {{"entities", {{{"mesh", {{"model", model}}}},
                                                    {{"mesh", {{"shape", "Cube"}}}, {"material", {{"colorMap", brick}, {"normalMap", normal}, {"tiling", 2}}}},
                                                    {{"mesh", {{"shape", "Cube"}}}, {"material", {{"colorMap", brick}, {"color", {1, 0, 0}}}}}}}});
    CHECK(!call.failed && nth.size() == 3 && nth.get<Surface>(0)->imported && nth.get<Surface>(0)->color == glm::vec3(1.0f));
    const Surface bricks = *nth.get<Surface>(1);
    CHECK(bricks.colorMap.id >= 0 && bricks.normalMap.id >= 0 && bricks.tiling == 2.0f && bricks.color == glm::vec3(1.0f));
    CHECK(nth.get<Surface>(2)->color == glm::vec3(1, 0, 0));
    call("update_entities", {{"updates", {{{"entity", nth.id(2)}, {"material", {{"opacity", 0.1}, {"refraction", 1.5}, {"mirror", true}}}}}}});
    CHECK(!call.failed && nth.get<Surface>(2)->clear() && nth.get<Surface>(2)->mirror && nth.get<Surface>(2)->refraction == 1.5f);
    call("update_entities", {{"updates", {{{"entity", nth.id(2)}, {"material", {{"opacity", 1}, {"refraction", 1}, {"mirror", false}}}}}}});
    CHECK(!call.failed && !nth.get<Surface>(2)->clear() && !nth.get<Surface>(2)->mirror);
    r = call("get_scene");
    CHECK(r["entities"][0]["modelMaterials"][0] == "Red" && r["entities"][1]["material"]["colorMap"].is_string());

    const SceneState before = host.theScene.state();
    call("update_entities", {{"updates", {{{"entity", nth.id(1)}, {"material", {{"colorMap", "missing.png"}}}}}}});
    CHECK(call.failed && host.theScene.state() == before);
    call("update_entities", {{"updates", {{{"entity", nth.id(1)}, {"material", {{"colorMap", ""}}}}, {{"entity", nth.id(0)}, {"material", {{"imported", false}}}}}}});
    CHECK(!call.failed && nth.get<Surface>(1)->colorMap.path.empty() && !nth.get<Surface>(0)->imported);
    // Removing the material and adding it again gives back the one of the model.
    call("update_entities", {{"updates", {{{"entity", nth.id(0)}, {"material", nullptr}}, {{"entity", nth.id(0)}, {"material", json::object()}}}}});
    CHECK(!call.failed && nth.get<Surface>(0)->imported);
    call("set_asset_folder", {{"path", "no/such/folder"}});
    CHECK(call.failed);
    host.play();
    call("list_assets");
    CHECK(!call.failed);
}

std::string writeTone(const char* name, float seconds, float amplitude);  // audio_tests.cpp

static void testSoundTools() {
    const std::string file = files::normalized(writeTone("agent.wav", 1.0f, 0.5f));
    FakeHost          host;
    AgentTools        tools(host);
    Caller            call{tools};
    call("get_audio");
    CHECK(call.failed);
    json made = call("create_entities", {{"entities", json::array({
        {{"name", "Bell"}, {"position", {0, 1, 0}}, {"sound", {{"file", file}, {"start", "code"}, {"range", 50}}}},
        {{"name", "Radio"}, {"position", {0, 1, 5}}, {"sound", {{"file", file}, {"loop", true}, {"spatial", false}, {"group", "Music"}}}},
        {{"name", "Ears"}, {"position", {0, 1, 1}}, {"listener", json::object()}}})}});
    CHECK(!call.failed && host.theScene.entities().size() == 3);
    call("update_entities", {{"updates", {{{"entity", "Bell"}, {"sound", {{"volume", 0.5}}}}}}});
    CHECK(!call.failed && host.theScene.find<AudioSource>(host.theScene.entities()[0])->volume == 0.5f && host.theScene.find<AudioSource>(host.theScene.entities()[0])->range == 50.0f);
    call("update_entities", {{"updates", {{{"entity", "Bell"}, {"sound", {{"loudness", 1}}}}}}});
    CHECK(call.failed);

    const json env = call("set_environment", {{"audio", {{"groups", {{"Music", 0.5}, {"Speech", nullptr}, {"Rain", 0.1}}}}}});
    CHECK(!call.failed && host.theScene.environment.audio.groups.size() == 3 && host.theScene.environment.audio.groups[0].volume == 0.5f);

    json stepped = call("step_simulation", {{"seconds", 0.3}});
    CHECK(!call.failed && stepped["sounds"]["count"] == 1 && stepped["sounds"]["playing"][0]["entity"]["name"] == "Radio" && stepped["sounds"]["loudness"]["peakDb"] > -14.0);
    CHECK(std::any_of(stepped["events"]["list"].begin(), stepped["events"]["list"].end(), [](const json& e) { return e["type"] == "soundStart" && e["file"] == "agent.wav"; }));
    call("change_game", {{"change", {{{"entity", "Bell"}, {"playSound", true}}, {{"entity", "Radio"}, {"playSound", false}}}}, {"volumes", {{"Master", 0.5}}}});
    CHECK(!call.failed);
    call("step_simulation", {{"seconds", 0.2}});
    const json heard = call("get_audio");
    CHECK(heard["count"] == 1 && heard["playing"][0]["entity"]["name"] == "Bell" && std::abs(heard["playing"][0]["volume"].get<float>() - 0.25f) < 0.01f);
    CHECK(heard["playing"][0]["distance"] == 1.0 && heard["listener"]["entity"] == "Ears" && heard["volumes"]["volume"] == 0.5);
    call("change_game", {{"change", {{{"entity", "Ears"}, {"playSound", true}}}}});
    CHECK(call.failed);
    call("change_game", {{"volumes", {{"Nothing", 1}}}});
    CHECK(call.failed);
    host.stop();
    CHECK(host.theScene.environment.audio.volume == 1.0f);
}

void testScriptTools() {
    const auto dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "script_tools";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    scripting::install();
    FakeHost host;
    host.assetFolder = files::normalized(dir.string());
    AgentTools  tools(host);
    Caller      call{tools};
    const char* code = "from oryn import Script, Entity\nclass Lift(Script):\n    \"\"\"Goes up.\"\"\"\n    speed = 1.0  # m/s\n    count = 2\n    goal: Entity | None = None\n"
                       "    def update(self, dt):\n        self.entity.position += (0, self.speed * dt, 0)\n";
    call("get_script_api");
    CHECK(!call.failed && call.text.find("class Script") != std::string::npos);

    // Only with permission, only in the asset folder, only where scripts may run, and nothing is replaced by accident.
    call("write_script", {{"file", "scripts/lift.py"}, {"source", code}});
    CHECK(call.failed && !std::filesystem::exists(dir / "scripts"));
    tools.writeScripts = true;
    for (const char* bad : {"../lift.py", "scripts/../../lift.py", "lift.txt", "C:/lift.py"}) {
        call("write_script", {{"file", bad}, {"source", code}});
        CHECK(call.failed && !std::filesystem::exists(dir.parent_path() / "lift.py"));
    }
    scripting::setTrust([](const std::string&) { return false; });
    call("write_script", {{"file", "scripts/lift.py"}, {"source", code}});
    CHECK(call.failed);
    scripting::setTrust({});
    json r = call("write_script", {{"file", "scripts/lift.py"}, {"source", code}});
    CHECK(!call.failed && r["class"] == "Lift" && r["properties"].size() == 3 && r["properties"][0]["hint"] == "m/s" && r["properties"][1]["wholeNumber"] == true && !r.contains("source"));
    call("write_script", {{"file", "scripts/lift.py"}, {"source", code}});
    CHECK(call.failed && call.text.find("overwrite") != std::string::npos);
    tools.readOnly = true;
    call("write_script", {{"file", "scripts/other.py"}, {"source", code}});
    CHECK(call.failed);
    CHECK(call("read_script", {{"file", "scripts/lift.py"}})["source"] == code && !call.failed);
    tools.readOnly = false;

    for (int i = 0; i < 200 && call("list_assets", {{"type", "script"}})["assets"].empty(); ++i) {
        host.assets().update();
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    r = call("list_assets", {{"type", "script"}});
    CHECK(!call.failed && r["assets"].size() == 1 && r["assets"][0]["class"] == "Lift" && r["assets"][0]["description"] == "Goes up.");

    // Graphs: the nodes explain themselves, and mistakes are named.
    r = call("get_graph_nodes");
    CHECK(!call.failed && r["nodes"].size() > 8 && r["nodes"]["Flow"].contains("if") && r["example"]["nodes"].size() == 4);
    CHECK(call("get_graph_nodes", {{"search", "sound"}})["nodes"]["Effects"].contains("play_sound") && !call.text.empty() && call.text.find("raycast") == std::string::npos);
    r["example"]["nodes"][0].erase("at");
    r = call("write_script", {{"file", "scripts/turn.graph"}, {"source", r["example"].dump()}});
    CHECK(!call.failed && r["class"] == "Turn" && r["properties"].size() == 1 && r["properties"][0]["name"] == "speed" && !r.contains("problems") && !r.contains("error"));
    r = call("read_script", {{"file", "scripts/turn.graph"}});
    CHECK(!call.failed && r["python"].get<std::string>().find("self.entity.rotate(") != std::string::npos && json::parse(r["source"].get<std::string>())["nodes"][0].contains("at"));
    call("write_script", {{"file", "scripts/turn.graph"}, {"source", "{\"nodes\": 1"}, {"overwrite", true}});
    CHECK(call.failed);
    r = call("write_script", {{"file", "scripts/turn.graph"}, {"source", R"({"nodes": [{"id": 1, "kind": "start"}, {"id": 2, "kind": "fly"}], "links": [["1.then", "2.do"]]})"}, {"overwrite", true}});
    CHECK(!call.failed && r["problems"].size() == 1 && r["problems"][0]["node"] == 2);
    std::filesystem::remove(dir / "scripts" / "turn.graph");

    // On entities: values are checked, entities are given by name.
    const std::string path  = files::normalized((dir / "scripts" / "lift.py").string());
    auto              files = [&](const json& values) { return json{{"files", {{{"file", path}, {"values", values}}}}}; };
    call("create_entities", {{"entities", {{{"name", "Goal"}}, {{"name", "Lift"}, {"position", {0, 0, 0}}, {"scripts", files({{"speed", 2}, {"goal", {{"entity", "Goal"}}}})}}}}});
    Scene& scene = host.theScene;
    CHECK(!call.failed && scene.entities().size() == 2);
    auto lift = [&] { return scene.entities()[1]; };  // a refused change restores the scene, with new handles
    CHECK(std::get<EntityRef>(scene.find<Scripts>(lift())->files[0].values.at("goal")).id == scene.id(scene.entities()[0]));
    for (const json& bad : {json{{"sped", 1}}, json{{"speed", "fast"}}, json{{"goal", {{"entity", "Nobody"}}}}}) {
        call("update_entities", {{"updates", {{{"entity", "Lift"}, {"scripts", files(bad)}}}}});
        CHECK(call.failed && scene.find<Scripts>(lift())->files[0].values.size() == 2);
    }

    // Lists and choices.
    r = call("write_script", {{"file", "scripts/patrol.py"}, {"source", "from typing import Literal\nfrom oryn import Script, Entity\nclass Patrol(Script):\n    mode: Literal['walk', 'run'] = 'walk'\n    way: list[Entity] = []\n    waits = [1.5]\n"}});
    CHECK(!call.failed && r["properties"][0]["options"] == json({"walk", "run"}) && r["properties"][1]["itemsLike"].contains("entity") && r["properties"][2]["itemsLike"] == 0.0);
    const std::string patrol = files::normalized((dir / "scripts" / "patrol.py").string());
    const auto        given  = [&](const json& values) { return json{{"files", {{{"file", patrol}, {"values", values}}}}}; };
    call("create_entities", {{"entities", {{{"name", "Guard"}, {"tags", {"enemy", "guard"}}, {"scripts", given({{"mode", "run"}, {"way", {{"list", {{{"entity", "Goal"}}, {{"entity", "Lift"}}}}}}, {"waits", {1, 2, 3}}})}}}}});
    CHECK(!call.failed && scene.entities().size() == 3);
    const auto guard = [&] { return scene.entities()[2]; };
    const auto& values = scene.find<Scripts>(guard())->files[0].values;
    CHECK(std::get<EntityRef>(std::get<ScriptList>(values.at("way")).items[1]).id == scene.id(lift()) && values.at("waits") == ScriptValue(ScriptList{{1.0, 2.0, 3.0}}));
    for (const json& bad : {json{{"mode", "fly"}}, json{{"waits", {"a"}}}, json{{"way", {{"list", {{{"entity", "Nobody"}}}}}}}, json{{"waits", {1, "a"}}}}) {
        call("update_entities", {{"updates", {{{"entity", "Guard"}, {"scripts", given(bad)}}}}});
        CHECK(call.failed);
    }
    r = call("get_scene", {{"tag", "enemy"}});
    CHECK(r["entities"].size() == 1 && r["entities"][0]["tags"] == json({"enemy", "guard"}));
    call("update_entities", {{"updates", {{{"entity", "Guard"}, {"tags", nullptr}}}}});
    CHECK(!call.failed && !scene.has<Tags>(guard()));
    call("update_entities", {{"updates", {{{"entity", "Guard"}, {"tags", "enemy"}}}}});
    CHECK(call.failed);
    call("delete_entities", {{"entities", {"Guard"}}});
    CHECK(!call.failed && scene.entities().size() == 2);

    // What a graph does, node by node.
    r = call("write_script", {{"file", "scripts/count.graph"}, {"source", R"({"variables": [{"name": "count", "value": 0}], "nodes": [{"id": 1, "kind": "update"}, {"id": 2, "kind": "add_to", "values": {"variable": "count", "by": 2}},
        {"id": 3, "kind": "get", "values": {"variable": "count"}}, {"id": 4, "kind": "compare", "values": {"b": 0}}, {"id": 5, "kind": "if"}, {"id": 6, "kind": "log"}],
        "links": [["1.then", "2.do"], ["2.then", "5.do"], ["3.value", "4.a"], ["4.yes", "5.condition"], ["5.no", "6.do"]]})"}});
    CHECK(!call.failed && !r.contains("problems"));
    call("create_entities", {{"entities", {{{"name", "Counter"}, {"scripts", {{"files", {{{"file", files::normalized((dir / "scripts" / "count.graph").string())}}}}}}}}}});
    r = call("step_simulation", {{"seconds", 0.2}, {"graph", "scripts/count.graph"}, {"graph_entity", "Counter"}});
    CHECK(!call.failed && r["graph"]["name"] == "Counter" && r["graph"]["done"].size() == 3 && r["graph"]["done"][0]["times"].get<int>() > 5 && r["graph"]["notDone"] == json::array({{{"node", 6}, {"kind", "log"}}}));
    CHECK(r["graph"]["values"].size() >= 2 && r["graph"]["values"].dump().find(R"("output":"4.yes","kind":"compare","value":"yes")") != std::string::npos);
    CHECK(!call("step_simulation", {{"seconds", 0.02}}).contains("graph"));
    call("step_simulation", {{"seconds", 0.1}, {"graph", "scripts/none.graph"}});
    CHECK(call.failed);
    host.stop();
    call("delete_entities", {{"entities", {"Counter"}}});
    CHECK(!call.failed && scene.entities().size() == 2);

    // Changes and errors in the running game.
    call("step_simulation", {{"seconds", 0.5}});
    CHECK(!call.failed && std::abs(scene.world(lift()).position.y - 1.0f) < 0.05f && call.text.find("stoppedScripts") == std::string::npos);
    r = call("write_script", {{"file", "scripts/lift.py"}, {"source", "from oryn import Script\nclass Lift(Script):\n    def update(self, dt):\n        self.fly()\n"}, {"overwrite", true}});
    CHECK(!call.failed && r["reloaded"] == true);
    r = call("step_simulation", {{"seconds", 0.5}});
    CHECK(r["stoppedScripts"].size() == 1 && r["stoppedScripts"][0]["entity"] == "Lift" && r["events"]["list"].dump().find("lift.py, line 4, in update: AttributeError") != std::string::npos);
    r = call("write_script", {{"file", "scripts/lift.py"}, {"source", "class Lift(\n"}, {"overwrite", true}});
    CHECK(!call.failed && r["error"].get<std::string>().find("line") == 0 && r["events"]["list"].dump().find("SyntaxError") != std::string::npos);
    call("control_play", {{"action", "stop"}});
}

// Joints, path finding and collision layers for agents.
void testBlockTools() {
    FakeHost   host;
    AgentTools tools(host);
    json       last;
    const auto call = [&](const std::string& name, const json& args) {
        tools.call(name, args, [&](const json& result, const std::string&) { last = result; });
        const std::string text = last["content"][0]["text"];
        return last.value("isError", false) ? json(text) : json::parse(text);
    };
    const json cube = {{"shape", "Cube"}};
    json r = call("set_environment", {{"collisionLayers", {{"Ghosts", {"Default"}}}}, {"navigation", {{"radius", 0.5}}}});
    CHECK(r["environment"]["collisionLayers"]["Default"] == json::array({"Ghosts"}) && r["environment"]["navigation"]["radius"] == 0.5);
    r = call("create_entities", {{"entities", {{{"name", "Wall"}, {"mesh", cube}, {"position", {0, 1, 0}}, {"scale", {10, 2, 0.5}}, {"rigidBody", {{"type", "static"}}}},
                                               {{"name", "Frame"}, {"mesh", cube}, {"position", {20, 1, 0}}, {"scale", {0.2, 2, 0.2}}, {"rigidBody", {{"type", "static"}}}},
                                               {{"name", "Door"}, {"mesh", cube}, {"position", {20.7, 1.2, 0}}, {"scale", {1, 2, 0.1}}, {"rigidBody", {{"mass", 10}}},
                                                {"joint", {{"type", "hinge"}, {"target", "Frame"}, {"anchor", {-0.6, 0, 0}}, {"max", 90}, {"motor", "position"}, {"goal", 90}, {"damping", 1}}}},
                                               {{"name", "Ghost"}, {"mesh", cube}, {"position", {30, 5, 0}}, {"rigidBody", {{"layer", "Ghosts"}}}},
                                               {{"name", "Table"}, {"mesh", cube}, {"position", {30, 1, 0}}, {"rigidBody", {{"type", "static"}}}},
                                               {{"name", "Guard"}, {"mesh", {{"shape", "Cylinder"}}}, {"position", {0, 0.9, -3}}, {"scale", {0.8, 1.8, 0.8}}, {"navigator", {{"speed", 4}}}},
                                               {{"name", "Dog"}, {"mesh", cube}, {"position", {3, 0.5, 6}}, {"navigator", {{"target", "Guard"}, {"stopDistance", 1.5}}}}}}});
    CHECK(r.is_object());
    if (!r.is_object()) std::cerr << r << "\n";
    const Joint* joint = host.theScene.find<Joint>(host.theScene.entities()[2]);
    CHECK(joint && joint->target == host.theScene.id(host.theScene.entities()[1]) && joint->limited);
    r = call("find_path", {{"from", "Guard"}, {"to", {0, 0, 3}}});
    CHECK(r["reachable"] == true && r["length"] > 10 && r["points"].size() >= 4);
    CHECK(call("find_path", {{"from", "Guard"}, {"to", {400, 0, 0}}})["reachable"] == false);
    r = call("step_simulation", {{"seconds", 0.1}});
    r = call("change_game", {{"change", {{{"entity", "Guard"}, {"goTo", {0, 0, 3}}}}}});
    CHECK(r.is_object() && !r.contains("unreachable"));
    r = call("step_simulation", {{"seconds", 10}});  // they meet at the corner of the wall, and the dog may have to turn back
    bool arrived = false;
    for (const json& e : r["events"]["list"]) arrived |= e["type"] == "arrive" && e["entity"]["name"] == "Guard";
    CHECK(arrived && r["players"].size() == 2);
    const auto at = [&](const char* name) {
        for (const entt::entity e : host.theScene.entities()) if (host.theScene.name(e) == name) return host.theScene.world(e);
        return WorldTransform{};
    };
    CHECK(glm::distance(at("Guard").position, glm::vec3(0, 0.9f, 3)) < 0.5f && glm::distance(at("Dog").position, at("Guard").position) < 2.2f);
    CHECK(std::abs(at("Ghost").position.y - 0.5f) < 0.05f && std::abs(at("Door").position.x - 20.1f) < 0.1f && std::abs(at("Door").position.z) > 0.5f);
    CHECK(call("change_game", {{"change", {{{"entity", "Guard"}, {"goTo", {400, 0, 0}}}}}})["unreachable"] == json::array({"Guard"}));
    CHECK(call("change_game", {{"change", {{{"entity", "Wall"}, {"goTo", {0, 0, 0}}}}}}).is_string());
    // Particles, also in a running game.
    r = call("change_game", {{"create", {{{"particles", {{"effect", "sparks"}, {"rate", 0}}}, {"position", {0, 1, 0}}, {"burst", 50}}}}});
    CHECK(r["created"][0]["name"] == "Sparks 1" && r["created"][0]["particles"]["stretch"].get<float>() > 0.0f && r["created"][0]["particles"]["hit"] == "bounce" && host.runtime()->particles().alive() == 50);
    CHECK(call("change_game", {{"change", {{{"entity", "Sparks 1"}, {"burst", 5}}}}}).is_object() && host.runtime()->particles().alive() == 55);
    CHECK(call("change_game", {{"change", {{{"entity", "Wall"}, {"burst", 5}}}}}).is_string());
    r = call("raycast", {{"from", {0, 1, 9}}, {"direction", {0, 0, -1}}, {"layers", {"Ghosts"}}});
    CHECK(r["hit"] == false);
    call("control_play", {{"action", "stop"}});

    // Rays into the scene that is edited: always as it is now, although the bodies are kept for the next ray.
    const json   ray  = {{"from", {200, 5, 0}}, {"to", {200, -5, 0}}};
    const auto   hits = [&] { const json h = call("raycast", ray); return h["hit"] == true && h.contains("entity") ? h["entity"].dump() : std::string(); };
    CHECK(hits().find("Shelf") == std::string::npos);
    call("create_entities", {{"entities", {{{"name", "Shelf"}, {"mesh", {{"shape", "Cube"}}}, {"rigidBody", {{"type", "static"}}}, {"position", {200, 1, 0}}}}}});
    CHECK(hits().find("Shelf") != std::string::npos && hits() == hits());
    call("update_entities", {{"updates", {{{"entity", "Shelf"}, {"position", {210, 1, 0}}}}}});
    CHECK(hits().find("Shelf") == std::string::npos);
    call("undo", json::object());
    CHECK(hits().find("Shelf") != std::string::npos);
    r = call("raycast", {{"from", {200, 5, 0}}, {"to", {200, -5, 0}}, {"ignore", "Shelf"}});
    CHECK(r.is_object() && r.dump().find("Shelf") == std::string::npos);
    call("delete_entities", {{"entities", {"Shelf"}}});
    CHECK(hits().find("Shelf") == std::string::npos);

    // A menu.
    r = call("create_entities", {{"entities", {{{"name", "Menu"}, {"ui", {{"kind", "panel"}, {"anchor", {0, 0.5}}}}},
                                               {{"name", "Title"}, {"parent", "Menu"}, {"ui", {{"kind", "text"}, {"text", "My Game"}, {"fontSize", 80}}}},
                                               {{"name", "Play"}, {"parent", "Menu"}, {"ui", {{"kind", "button"}, {"text", "Play"}}}},
                                               {{"name", "Lost"}, {"ui", {{"kind", "toggle"}, {"offset", {2000, 0}}, {"value", true}}}}}}});
    CHECK(r.is_object());
    if (!r.is_object()) std::cerr << r << "\n";
    r = call("get_ui", json::object());
    CHECK(r["elements"].size() == 4 && r["screen"] == json::array({1920.0, 1080.0}) && r["elements"][2]["clickable"] == true && r["elements"][2]["parent"] == "Menu" && !r["elements"][2].contains("problem"));
    CHECK(r["elements"][3]["problem"].get<std::string>().find("screen") != std::string::npos && r["elements"][3]["value"] == 1 && r["elements"][1]["size"][0] > 200);
    CHECK(call("create_entities", {{"entities", {{{"ui", {{"kind", "window"}}}}}}}).is_string());
    r = call("create_entities", {{"entities", {{{"name", "Same"}, {"network", {{"animation", false}}}}}}});
    CHECK(host.theScene.find<NetworkObject>(host.theScene.entities().back())->movement && !host.theScene.find<NetworkObject>(host.theScene.entities().back())->animation);
    call("delete_entities", {{"entities", {"Same"}}});
    call("step_simulation", {{"seconds", 0.1}});
    call("player_settings", {{"set", {{"volume", 0.25}}}});
    call("step_simulation", {{"seconds", 0.02}});  // events come with the next frame
    r = call("get_events", json::object());
    CHECK(std::any_of(r["list"].begin(), r["list"].end(), [](const json& e) { return e["type"] == "setting" && e["setting"] == "volume" && e["text"] == "25 %" && !e.contains("entity"); }));
    r = call("change_game", {{"click", {"Play"}}});
    CHECK(r["clicked"] == json::array({"Play"}) && host.game->events().back().type == oryn::Event::Type::Click);
    CHECK(call("change_game", {{"type", "x"}}).get<std::string>().find("click a field") != std::string::npos);
    call("change_game", {{"create", {{{"name", "Who"}, {"ui", {{"kind", "field"}, {"anchor", {0, 1}}}}}}}});
    r = call("change_game", {{"click", {"Who"}}, {"type", "Adam\b"}});
    CHECK(r["typed"] == true);
    r = call("get_ui", json::object());
    CHECK(std::any_of(r["elements"].begin(), r["elements"].end(), [](const json& e) { return e["name"] == "Who" && e.value("text", "") == "Ada"; }));
    CHECK(call("change_game", {{"click", {"Title"}}}).get<std::string>().find("only buttons") != std::string::npos);
    CHECK(call("change_game", {{"click", {"Lost"}}}).get<std::string>().find("outside") != std::string::npos);
    r = call("change_game", {{"change", {{{"entity", "Title"}, {"ui", {{"text", "Well done"}}}}}}});
    CHECK(r["changed"][0]["ui"]["text"] == "Well done");

    // Back to a moment that was saved.
    host.saves = files::toUtf8(std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "agent_saves");
    Runtime::keepSaves(host.saves, "");
    std::error_code ec;
    std::filesystem::remove_all(files::toPath(host.saves), ec);
    const auto title = [&] { return host.theScene.find<UiElement>(host.game->scene().findById(host.game->game().find("Title").id()))->text; };
    r = call("saved_games", {{"action", "save"}, {"name", "Done"}});
    CHECK(r["savedGames"].size() == 1 && r["savedGames"][0]["name"] == "Done" && r["play"] == "paused" && !r.contains("warning"));
    call("change_game", {{"change", {{{"entity", "Title"}, {"ui", {{"text", "Later"}}}}}}});
    CHECK(title() == "Later" && call("saved_games", {{"action", "load"}, {"name", "Done"}})["play"] == "paused" && title() == "Well done");
    host.stop();
    CHECK(call("saved_games", {{"action", "save"}, {"name", "x"}}).get<std::string>().find("not running") != std::string::npos);
    CHECK(call("saved_games", {{"action", "load"}, {"name", "x"}}).is_string() && !host.isPlaying());
    CHECK(call("saved_games", {{"action", "load"}, {"name", "Done"}})["play"] == "paused" && host.isPlaying() && title() == "Well done");
    CHECK(call("saved_games", {{"action", "delete"}, {"name", "Done"}})["savedGames"].empty() && call("saved_games", {{"action", "delete"}, {"name", "../x"}}).is_string());
    Runtime::keepSaves("", "");
}

void testTools() {
    testSeeing();
    testBuildingTools();
    testWorkingTogether();
    testBlockTools();
    testScriptTools();
    testSoundTools();
    testAssetTools();
    testHierarchyTools();
    testGameTools();
    testAnimationTools();
    FakeHost   host;
    AgentTools tools(host);
    Caller     call{tools};
    Nth        nth{host.theScene};

    // Create several things in one undoable step.
    const json things = {{"entities", {{{"mesh", {{"shape", "Sphere"}}}, {"name", "Ball"}, {"position", {0, 4, 0}}, {"rigidBody", {{"mass", 3}}}},
                                       {{"light", {{"intensity", 9}}}},
                                       {{"player", json::object()}, {"position", {5, 0.5, 0}}},
                                       {{"mesh", {{"shape", "Plane"}}}}}}};
    json r = call("create_entities", things);
    CHECK(!call.failed && r["created"].size() == 4 && nth.size() == 4);
    CHECK(nth.get<MeshRenderer>(0)->shape == PrimitiveType::Sphere && nth.get<RigidBody>(0)->mass == 3.0f && nth.get<RigidBody>(0)->type == RigidBody::Type::Dynamic);
    CHECK(nth.get<Light>(1)->intensity == 9.0f && !nth.get<MeshRenderer>(1) && !nth.get<RigidBody>(1));
    CHECK(nth.get<PlayerController>(2) && nth.get<Transform>(2)->scale.x == 0.6f && nth.get<RigidBody>(3)->type == RigidBody::Type::Static);
    call("undo");
    CHECK(!call.failed && nth.size() == 0);

    // Any combination of components.
    call("create_entities", {{"entities", {{{"mesh", {{"shape", "Sphere"}}}, {"player", json::object()}},
                                           {{"mesh", {{"shape", "Sphere"}}}, {"light", {{"range", 5}}}, {"rigidBody", nullptr}},
                                           {{"rigidBody", {{"type", "static"}}}, {"scale", {4, 1, 4}}},
                                           {{"player", json::object()}, {"mesh", nullptr}},
                                           {{"name", "Marker"}}}}});
    CHECK(!call.failed && nth.size() == 5);
    CHECK(nth.get<PlayerController>(0) && nth.get<Transform>(0)->scale == glm::vec3(1.0f));  // a given shape keeps its proportions
    CHECK(nth.get<MeshRenderer>(1) && nth.get<Light>(1)->range == 5.0f && !nth.get<RigidBody>(1));
    CHECK(nth.get<RigidBody>(2) && !nth.get<MeshRenderer>(2) && nth.get<PlayerController>(3) && !nth.get<MeshRenderer>(3));
    CHECK(!nth.get<MeshRenderer>(4) && !nth.get<RigidBody>(4));
    call("update_entities", {{"updates", {{{"entity", "Marker"}, {"light", json::object()}}, {{"entity", nth.id(1)}, {"light", nullptr}, {"mesh", nullptr}}}}});
    CHECK(!call.failed && nth.get<Light>(4) && !nth.get<Light>(1) && !nth.get<MeshRenderer>(1));
    call("undo");
    CHECK(!nth.get<Light>(4) && nth.get<Light>(1) && nth.get<MeshRenderer>(1));
    call("undo");
    r = call("create_entities", things);
    const json ids = {r["created"][0]["id"], r["created"][3]["id"]};
    call("undo");
    call("redo");
    CHECK(nth.size() == 4 && ids[0] == nth.id(0) && ids[1] == nth.id(3));

    // A mistake anywhere in a batch changes nothing, and is explained.
    const SceneState before = host.theScene.state();
    for (const json& bad : {json{{"mesh", json::object()}, {"colour", {1, 0, 0}}}, json{{"mesh", json::object()}, {"material", {{"colour", {1, 0, 0}}}}},
                            json{{"mesh", {{"shape", "Blob"}}}}, json{{"name", "Ball"}}, json{{"name", ""}}, json{{"position", {1, 2}}},
                            json{{"mesh", {{"model", "missing.obj"}}}}, json{{"material", {{"metallic", 1}}}}, json{{"light", true}},
                            json{{"rigidBody", {{"type", "none"}}}}, json{{"scale", "big"}}, json(5)}) {
        call("create_entities", {{"entities", {{{"mesh", {{"shape", "Cube"}}}}, bad}}});
        CHECK(call.failed && call.text.find("entities[1]") != std::string::npos);
        CHECK(host.theScene.state() == before);
    }
    call("update_entities", {{"updates", {{{"entity", "Ball"}, {"rigidBody", {{"mass", 7}}}}, {{"entity", "Nobody"}, {"name", "x"}}}}});
    CHECK(call.failed && host.theScene.state() == before);
    call("create_entities");
    CHECK(call.failed);
    call("create_entities", {{"entities", json::array()}});
    CHECK(call.failed);
    call("nonsense");
    CHECK(call.failed);
    call("get_scene", {{"extra", 1}});
    CHECK(call.failed);

    // Updates touch only what they mention.
    call("update_entities", {{"updates", {{{"entity", "Ball"}, {"material", {{"color", {0, 0.3, 1}}}}}, {{"entity", ids[1]}, {"name", "Floor"}}}}});
    CHECK(!call.failed && nth.get<Surface>(0)->color.z == 1.0f && nth.get<RigidBody>(0)->mass == 3.0f && host.theScene.name(host.theScene.entities()[3]) == "Floor");
    call("set_environment", {{"gravity", 1.6}});
    CHECK(!call.failed && host.theScene.environment.gravity == 1.6f && host.theScene.environment.ambient == 1.0f);
    {
        const json day = call("set_environment", {{"dayNight", true}, {"time", 18.25}, {"clouds", 0.75}, {"dayLength", 10}});
        const Environment& e = host.theScene.environment;
        CHECK(!call.failed && e.dayNight && e.time == 18.25f && e.clouds == 0.75f && e.dayLength == 10.0f && day.dump().find("18.25") != std::string::npos);
        call("undo");
        CHECK(!host.theScene.environment.dayNight);
    }
    call("set_environment", {{"toneMapping", "filmic"}, {"bloom", 0.5}, {"occlusion", 1}});
    CHECK(!call.failed && host.theScene.environment.toneMapping == ToneMapping::Filmic && host.theScene.environment.bloom == 0.5f);
    call("undo");
    for (const json& bad : {json{{"toneMapping", "loud"}}, json{{"sky", "C:/none.hdr"}}}) {
        call("set_environment", bad);
        CHECK(call.failed && host.theScene.environment.sky.empty() && host.theScene.environment.bloom == 0.0f);
    }
    call("set_environment", {{"sunIntensity", 2}});  // the sun is an entity
    CHECK(call.failed);
    call("undo");
    CHECK(host.theScene.environment.gravity == 9.81f);

    r = call("get_scene");
    CHECK(r["entities"].size() == 4 && r["entities"][0]["name"] == "Ball" && r["entities"][0]["material"]["color"][1] == 0.3 && r["entities"][0]["id"] == ids[0] && r["unsaved"] == true);
    r = call("get_scene", {{"offset", 1}, {"limit", 2}});
    CHECK(!call.failed && r["entities"].size() == 2 && r["entities"][0]["name"] != "Ball" && r["omitted"] == 1);
    r = call("get_scene", {{"search", "bALL"}});
    CHECK(r["entities"].size() == 1 && r["entities"][0]["name"] == "Ball" && !r.contains("omitted"));
    r = call("get_performance");
    CHECK(!call.failed && r["fps"] == 60.0 && r["objectsDrawn"] == 7);
    call("set_camera", {{"focus", "Ball"}, {"yaw", 90}, {"pitch", 200}});
    CHECK(!call.failed && host.theCamera.target.y == 4.0f && host.theCamera.pitch < 1.56f);
    r = call("set_camera", {{"position", {0, 2, 10}}, {"yaw", 0}, {"pitch", 0}});
    CHECK(!call.failed && r["position"][2] == 10.0 && glm::distance(host.theCamera.position(), glm::vec3(0, 2, 10)) < 1e-3f && host.theCamera.target.y == 2.0f);
    call("set_camera", {{"position", {3, 4, 0}}, {"target", {0, 4, 0}}});
    CHECK(!call.failed && std::abs(glm::degrees(host.theCamera.yaw) - 90.0f) < 1e-3f && std::abs(host.theCamera.distance - 3.0f) < 1e-3f);
    call("set_camera", {{"position", {3, 4, 0}}, {"distance", 2}});
    CHECK(call.failed);
    call("set_camera", {{"position", {3, 4, 0}}, {"focus", "Ball"}, {"yaw", 2}});
    CHECK(call.failed);
    call("recover_scene", {{"discard_changes", true}});
    CHECK(call.failed && call.text.find("nothing to recover") != std::string::npos);
    call("select_entity", {{"entity", "Ball"}});
    CHECK(host.theScene.selectedId() == ids[0]);
    call("screenshot");
    CHECK(!call.failed);

    // Play: the ball falls, the player walks, edits are refused, stopping restores.
    const SceneState edited = host.theScene.state();
    r = call("step_simulation", {{"seconds", 2}, {"move", {0, 1}}});
    CHECK(!call.failed && r["moved"].size() == 2);
    CHECK(nth.get<Transform>(0)->position.y < 0.7f && std::abs(nth.get<Transform>(2)->position.z - 10.0f) < 0.5f);
    call("create_entities", {{"entities", {{{"mesh", {{"shape", "Cube"}}}}}}});
    CHECK(call.failed && nth.size() == 4);
    call("control_play", {{"action", "stop"}});
    CHECK(!call.failed && host.theScene.state() == edited);
    for (const json& bad : {json{{"seconds", 100}}, json{{"seconds", 0}}, json{{"seconds", 1}, {"move", {1}}}, json::object()}) {
        call("step_simulation", bad);
        CHECK(call.failed && !host.isPlaying());
    }

    // Files: nothing is lost or replaced without saying so.
    const auto dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "tools";
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);
    const std::string file = (dir / "a.scene").string();
    call("new_scene");
    CHECK(call.failed && nth.size() == 4);
    call("save_scene");
    CHECK(call.failed);
    call("save_scene", {{"path", (dir / "a.txt").string()}});
    CHECK(call.failed && !std::filesystem::exists(dir / "a.txt"));
    call("save_scene", {{"path", file}});
    CHECK(!call.failed && std::filesystem::exists(file));
    call("delete_entities", {{"entities", {"Ball", nth.id(1), ids[0]}}});
    CHECK(!call.failed && nth.size() == 2 && nth.id(1) == ids[1]);
    call("save_scene");
    CHECK(!call.failed);
    call("new_scene");
    CHECK(!call.failed && nth.size() == 1 && host.theScene.sun() == host.theScene.entities()[0] && host.theScene.selected == entt::null);
    call("undo");  // not a step of its own
    CHECK(call.failed && nth.size() == 1);
    call("save_scene", {{"path", file}});
    CHECK(call.failed);
    call("open_scene", {{"path", file}});
    CHECK(!call.failed && nth.size() == 2);

    // Cameras and lights: targets by name, switching, and views that can't be moved by set_camera.
    call("create_entities", {{"entities", {{{"name", "Hero"}, {"player", json::object()}},
                                           {{"name", "Eyes"}, {"camera", {{"mode", "firstPerson"}, {"target", "Hero"}}}},
                                           {{"name", "Shot"}, {"camera", {{"duration", 1}}}, {"position", {0, 3, 8}}},
                                           {{"name", "Torch"}, {"light", {{"type", "spot"}, {"angle", 30}, {"shadows", false}}}}}}});
    CHECK(!call.failed && nth.get<GameCamera>(3)->target == nth.id(2) && nth.get<GameCamera>(3)->offset.y == 0.4f);
    CHECK(nth.get<Light>(5)->type == Light::Type::Spot && nth.get<Transform>(5)->rotation.x == -90.0f && !nth.get<Light>(5)->shadows);
    call("view_camera", {{"camera", "Hero"}});
    CHECK(call.failed);
    call("view_camera", {{"camera", "Shot"}});
    CHECK(!call.failed);
    call("set_camera", {{"yaw", 10}});
    CHECK(call.failed);
    call("view_camera");
    r = call("step_simulation", {{"seconds", 0.5}});
    CHECK(r["viewedCamera"] == "Shot" && host.theCamera.position() == glm::vec3(0, 3, 8));
    r = call("step_simulation", {{"seconds", 1}});
    CHECK(r["viewedCamera"] == "Eyes");
    call("set_camera", {{"yaw", 90}, {"pitch", 0}});
    CHECK(!call.failed);
    call("step_simulation", {{"seconds", 0.1}});
    CHECK(host.theCamera.flatForward().x < -0.99f);
    call("view_camera", {{"camera", "Shot"}});
    r = call("step_simulation", {{"seconds", 0.1}});
    CHECK(r["viewedCamera"] == "Shot");
    call("control_play", {{"action", "stop"}});
    CHECK(!host.theCamera.rotation);
    call("update_entities", {{"updates", {{{"entity", "Eyes"}, {"camera", {{"target", "Nobody"}}}}}}});
    CHECK(call.failed);
    call("undo");

    tools.readOnly = true;
    call("delete_entities", {{"entities", {nth.id(0)}}});
    CHECK(call.failed && nth.size() == 2);
    call("get_scene");
    CHECK(!call.failed);
}

// An agent plays with itself. `scene` is that of players_tests.cpp.
void testMultiplayerTools(const std::string& scene) {
    FakeHost    host;
    AgentTools  tools(host);
    Caller      call{tools};
    std::string message;
    CHECK(host.openSceneFile(scene, message));
    call("multiplayer", {{"action", "add_player"}});
    CHECK(call.failed && call.text.find("not running") != std::string::npos);
    host.play();
    json r = call("multiplayer", {{"action", "add_player"}, {"name", "Ben"}});
    CHECK(!call.failed && r["state"] == "hosting" && r["testPlayers"].size() == 1 && r["testPlayers"][0]["name"] == "Ben");
    call("multiplayer", {{"action", "add_player"}, {"name", "Ben"}});
    CHECK(call.failed);
    call("multiplayer", {{"action", "connection"}, {"delay", 30}, {"loss", 1}});
    call("step_simulation", {{"seconds", 1.5}});
    r = call("multiplayer", {{"action", "look"}, {"name", "Ben"}});
    CHECK(r["state"] == "joined" && r["id"] == 2 && r["camera"] == "Eye 2");
    const auto hero = [](const json& look) {
        for (const json& e : look["shared"]) if (e["name"] == "Hero 2") return e;
        return json();
    };
    CHECK(hero(r)["mine"] == true && hero(r)["owner"] == 2 && std::abs(hero(r)["position"][2].get<float>()) < 0.01f);
    r = call("multiplayer", {{"action", "control"}, {"name", "Ben"}, {"actions", {{"Move", {0, 1}}, {"Fire", true}}}});
    CHECK(r["testPlayers"][0]["holds"]["Move"][1] == 1.0f);
    call("step_simulation", {{"seconds", 1}});
    call("multiplayer", {{"action", "control"}, {"name", "Ben"}, {"actions", json::object()}});
    call("step_simulation", {{"seconds", 0.5}});
    r = call("multiplayer", {{"action", "look"}, {"name", "Ben"}});
    CHECK(hero(r)["position"][2].get<float>() < -4.0f && r["log"].dump().find("party 1 True") != std::string::npos);
    CHECK(host.theScene.world(host.theScene.findById(host.game->game().find("Hero 2").id())).position.z < -4.0f);
    call("multiplayer", {{"action", "control"}, {"name", "Ben"}, {"click", "Vote"}});
    CHECK(!call.failed);
    r = call("step_simulation", {{"seconds", 0.4}});
    CHECK(r["events"].dump().find("vote yes of 2") != std::string::npos);
    for (const json& bad : {json{{"action", "control"}, {"name", "Cleo"}}, json{{"action", "control"}, {"name", "Ben"}, {"actions", {{"Fly", true}}}}, json{{"action", "control"}, {"name", "Ben"}, {"click", "Nothing"}}, json{{"action", "dance"}}}) {
        call("multiplayer", bad);
        CHECK(call.failed);
    }
    call("screenshot", {{"player", "Ben"}});
    CHECK(host.asked.player == "Ben" && host.asked.apart());
    call("multiplayer", {{"action", "remove_player"}, {"name", "Ben"}});
    r = call("step_simulation", {{"seconds", 0.5}});
    CHECK(r["events"].dump().find("playerLeave") != std::string::npos && !host.game->game().find("Hero 2").exists());
    call("multiplayer", {{"action", "connection"}});
    host.stop();
}

void testMcp() {
    json        tools = json::array({{{"name", "echo"}}, {{"name", "never"}}, {{"name", "slow"}}});
    McpServer   server(tools, "Hello");
    std::string error;
    CHECK(server.start(0, error));

    // Stands in for the editor's main loop.
    std::atomic<bool> quit{false};
    std::thread       editor([&] {
        while (!quit) {
            server.pump([](const std::string& tool, const json& args, const McpServer::Respond& respond, const McpServer::Progress& progress) {
                if (tool == "slow") {
                    for (const float done : {0.25f, 0.25f, 0.5f}) progress(done, "Working"), std::this_thread::sleep_for(std::chrono::milliseconds(150));
                    respond({{"content", json::array({{{"type", "text"}, {"text", "done"}}})}});
                }
                if (tool == "echo") respond({{"content", json::array({{{"type", "text"}, {"text", args.dump()}}})}});
            });
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
    });

    const std::string address = "http://127.0.0.1:" + std::to_string(server.port());
    auto post = [&](const std::string& body, httplib::Headers headers = {}, const char* type = "application/json") {
        httplib::Client client(address);
        client.set_read_timeout(20);
        const auto r = client.Post("/mcp", headers, body, type);
        return r ? std::pair(r->status, r->body) : std::pair(-1, std::string());
    };
    auto rpc = [&](const json& method, const json& params) {
        return json::parse(post(json{{"jsonrpc", "2.0"}, {"id", 7}, {"method", method}, {"params", params}}.dump()).second, nullptr, false);
    };

    json r = rpc("initialize", {{"protocolVersion", "2025-03-26"}, {"clientInfo", {{"name", "tester"}}}});
    CHECK(r["id"] == 7 && r["result"]["protocolVersion"] == "2025-03-26" && r["result"]["instructions"] == "Hello");
    CHECK(server.clientName() == "tester");
    CHECK(rpc("initialize", {{"protocolVersion", "1999-01-01"}})["result"]["protocolVersion"] == "2025-06-18");
    CHECK(post(R"({"jsonrpc":"2.0","method":"notifications/initialized"})") == std::pair(202, std::string()));
    CHECK(rpc("ping", json::object())["result"] == json::object());
    CHECK(rpc("tools/list", json::object())["result"]["tools"] == tools);
    CHECK(rpc("tools/call", {{"name", "echo"}, {"arguments", {{"x", 1}}}})["result"]["content"][0]["text"] == R"({"x":1})");
    CHECK(rpc("tools/call", {{"name", "nope"}})["error"]["code"] == -32602);

    // Clients that ask for it hear about the progress of what takes long; the others only get the answer, and quick calls have none.
    {
        const auto ask = [&](const char* tool, const json& meta, const char* accept) {
            return post(json{{"jsonrpc", "2.0"}, {"id", 9}, {"method", "tools/call"}, {"params", {{"name", tool}, {"_meta", meta}}}}.dump(), {{"Accept", accept}});
        };
        const std::string both = "application/json, text/event-stream";
        const auto [status, text] = ask("slow", {{"progressToken", "p1"}}, both.c_str());
        std::vector<json> messages;
        for (size_t at = text.find("data: "); at != std::string::npos; at = text.find("data: ", at + 1)) messages.push_back(json::parse(text.substr(at + 6, text.find('\n', at) - at - 6)));
        CHECK(status == 200 && messages.size() == 3);
        if (messages.size() == 3) {
            CHECK(messages[0]["method"] == "notifications/progress" && messages[0]["params"]["progressToken"] == "p1" && messages[0]["params"]["progress"] == 0.25 && messages[0]["params"]["message"] == "Working");
            CHECK(messages[1]["params"]["progress"] == 0.5 && messages[2]["id"] == 9 && messages[2]["result"]["content"][0]["text"] == "done");
        }
        for (const auto& [meta, accept] : {std::pair{json{{"progressToken", 5}}, "application/json"}, std::pair{json::object(), both.c_str()}}) {
            const json plain = json::parse(ask("slow", meta, accept).second, nullptr, false);
            CHECK(!plain.is_discarded() && plain["result"]["content"][0]["text"] == "done");
        }
        CHECK(!json::parse(ask("echo", {{"progressToken", 5}}, both.c_str()).second, nullptr, false).is_discarded());
    }
    CHECK(rpc("resources/list", json::object())["error"]["code"] == -32601);

    // Malformed input is answered, not fatal.
    CHECK(post("{oops").first == 400);
    CHECK(post("[]").first == 400);
    CHECK(post("5").first == 400);
    CHECK(post(R"({"jsonrpc":"2.0","id":1,"method":5})").second.find("-32600") != std::string::npos);
    CHECK(post(R"({"jsonrpc":"2.0","id":1,"method":"tools/call","params":[]})").second.find("-32602") != std::string::npos);

    // Web pages are kept out.
    const std::string ping = R"({"jsonrpc":"2.0","id":1,"method":"ping"})";
    CHECK(post(ping, {{"Origin", "https://evil.example"}}).first == 403);
    CHECK(post(ping, {{"Origin", "null"}}).first == 403);
    CHECK(post(ping, {{"Host", "evil.example"}}).first == 403);
    CHECK(post(ping, {}, "text/plain").first == 415);
    CHECK(post(ping, {{"Origin", address}}).first == 200);
    {
        httplib::Client client(address);
        CHECK(client.Get("/mcp")->status == 405);
    }

    // The port cannot be shared.
    McpServer second(tools, "");
    CHECK(!second.start(server.port(), error) && !error.empty() && !second.running());

    // Turning the server off answers waiting calls and is quick, and it can be turned on again.
    std::string waiting;
    std::thread caller([&] { waiting = rpc("tools/call", {{"name", "never"}}).dump(); });
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const auto begin = std::chrono::steady_clock::now();
    server.stop();
    CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(3));
    caller.join();
    CHECK(waiting.find("turned the MCP server off") != std::string::npos);
    CHECK(post(ping).first == -1);
    CHECK(server.start(0, error) && server.port() > 0);

    quit = true;
    editor.join();
}
