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
#include "scene/History.h"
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
    bool                          paused = false;

    FakeHost() { history.reset(theScene); }

    Scene&      scene() override { return theScene; }
    Camera&     camera() override { return theCamera; }
    void        commitEdit() override { history.commit(theScene); }
    bool        undoEdit() override { const bool can = history.canUndo(); history.undo(theScene); return can; }
    bool        redoEdit() override { const bool can = history.canRedo(); history.redo(theScene); return can; }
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

    bool isPlaying() const override { return game != nullptr; }
    bool isPaused() const override { return paused; }
    void play() override {
        if (!game) { backup = theScene.state(); looked = entt::null; before = theCamera; game = std::make_unique<Runtime>(theScene, theCamera, nullptr, path); }
        paused = false;
    }
    std::string saves;
    std::string savesFolder() const override { return saves; }
    void pause() override { paused = true; }
    void stop() override { if (game) { theScene.setState(backup, 0); theCamera = before; } game.reset(); }
    Camera         before;
    entt::entity   looked = entt::null;
    entt::entity   viewedCamera() const override { return !game ? looked : game->cameras().active() ? theScene.findById(game->cameras().active()) : entt::entity{entt::null}; }
    void           viewCamera(entt::entity e, float blend) override { if (game) game->cameras().use(e == entt::null ? 0 : theScene.id(e), blend); else looked = e; }
    void step(float seconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& worldMove) override {
        play();
        paused = true;
        game->step(seconds, actions, worldMove);
    }
    Runtime* runtime() override { return game.get(); }
    std::string character;
    std::string playerModel() const override { return character; }
    glm::vec3 freeSpot(float) const override { return {float(theScene.entities().size()) * 3.0f, 0, 0}; }
    void      capture(bool, bool, CaptureCallback done) override {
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
        });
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
    r = call("step_simulation", {{"seconds", 5}});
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
    CHECK(r["created"][0]["name"] == "Sparks 1" && r["created"][0]["particles"]["stretch"].get<float>() > 0.0f && host.runtime()->particles().alive() == 50);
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

void testMcp() {
    json        tools = json::array({{{"name", "echo"}}, {{"name", "never"}}});
    McpServer   server(tools, "Hello");
    std::string error;
    CHECK(server.start(0, error));

    // Stands in for the editor's main loop.
    std::atomic<bool> quit{false};
    std::thread       editor([&] {
        while (!quit) {
            server.pump([](const std::string& tool, const json& args, const McpServer::Respond& respond) {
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
