// Tests of the tests of games: what they can do and expect, how they fail, and that they leave everything as it was.
#include "check/GameTest.h"

#include "assets/Files.h"
#include "check.h"
#include "project/Project.h"
#include "runtime/Runtime.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "script/Scripting.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;
using json   = gametest::json;

namespace {

fs::path tempDir(const char* name) { return fs::temp_directory_path() / "vulkan_engine_tests" / name; }

void write(const std::string& path, const std::string& text) {
    fs::create_directories(files::toPath(path).parent_path());
    std::ofstream(files::toPath(path), std::ios::binary) << text;
}

bool has(const std::string& text, const char* part) { return text.find(part) != std::string::npos; }

}  // namespace

namespace {
struct Noted : gametest::Pictures {
    std::vector<std::string>& files;
    int&                      shown;
    Noted(std::vector<std::string>& f, int& s) : files(f), shown(s) {}
    void show(Runtime&, Scene&, Camera&) override { ++shown; }
    void keep(Runtime&, Scene&, Camera&, const std::string& file) override { files.push_back(file); }
};

// Steps that take pictures: only if somebody wants them, and nothing is drawn for other tests.
void testPictures(const Project& project) {
    using gametest::json;
    CHECK(!gametest::problem({{"scene", "s"}, {"steps", {{{"picture", "a/b"}}}}}).empty() && !gametest::problem({{"scene", "s"}, {"steps", {{{"picture", ""}}}}}).empty());
    CHECK(gametest::problem({{"scene", "s"}, {"steps", {{{"picture", "The fight"}}}}}).empty());
    write(project.path("tests/more/Seen.test"), R"({"scene": "scenes/Yard.scene", "steps": [{"seconds": 0.5}, {"picture": "one"}, {"seconds": 0.5}, {"picture": "two"}]})");
    write(project.path("tests/Unseen.test"), R"({"scene": "scenes/Yard.scene", "steps": [{"seconds": 0.5}]})");
    const std::vector<std::string> list = {"tests/Unseen.test", "tests/more/Seen.test"};
    std::vector<std::string>       kept;
    int                            shown = 0, made = 0;
    for (const auto& r : gametest::run(project, list)) CHECK(r.problem.empty() && r.pictures.empty());
    const auto results = gametest::run(project, list, {}, {"C:/shots", [&] { return ++made, std::make_unique<Noted>(kept, shown); }});
    CHECK(results.size() == 2 && results[0].pictures.empty() && results[1].problem.empty() && made == 1 && shown == 60);
    CHECK(kept == (std::vector<std::string>{files::normalized("C:/shots/more/Seen/one.png"), files::normalized("C:/shots/more/Seen/two.png")}) && results[1].pictures == kept);
    CHECK(gametest::fromJson(gametest::toJson(results[1])).pictures == kept);
    fs::remove(project.path("tests/more/Seen.test")), fs::remove(project.path("tests/more")), fs::remove(project.path("tests/Unseen.test"));
}
}  // namespace

void testGameTests() {
    scripting::install();
    const fs::path  dir = tempDir("game_tests");
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    Project project    = createProject(files::toUtf8(dir), "Tested");
    project.startScene = "scenes/Yard.scene";
    saveProject(project);

    // A yard with a player, a gem to walk to, a button, and a script that keeps the score.
    write(project.path("assets/scripts/hero.py"), R"PY(from oryn import Script, game
class Hero(Script):
    def start(self):
        self.gems = 0
        self.friend = game.find("Gem")
        game.data["level"] = {"name": "Yard", "number": 3}
        print("ready")
    def on_trigger_enter(self, event):
        self.gems += 1
        game.find("Score").ui.text = f"Gems: {self.gems}"
        event.other.destroy()
)PY");
    write(project.path("assets/scripts/menu.py"), R"PY(from oryn import Script, game
class Menu(Script):
    def on_click(self, event):
        print("clicked", event.name)
        if event.name == "Break": raise ValueError("broken on purpose")
        if event.name == "Next": game.load_scene("Cave")
        if event.name == "End": game.quit()
)PY");
    {
        Scene scene;
        scene.startNew();
        const entt::entity ground = scene.add(PrimitiveType::Plane, {0, 0, 0});
        scene.name(ground) = "Ground", scene.transform(ground).scale = {40, 1, 40};
        const entt::entity hero = scene.addPlayer({0, 0.9f, 0});
        scene.name(hero) = "Hero";
        scene.registry().emplace<Scripts>(hero).files = {{project.path("assets/scripts/hero.py"), {}}};
        const entt::entity gem = scene.add(PrimitiveType::Cube, {0, 0.6f, -4});
        scene.name(gem) = "Gem";
        scene.registry().emplace_or_replace<RigidBody>(gem).type = RigidBody::Type::Trigger;
        float y = 0.0f;
        for (const char* name : {"Score", "Break", "Next", "End"}) {
            const entt::entity e = scene.addEmpty({0, 0, 0});
            scene.name(e)        = name;
            UiElement& ui        = scene.registry().emplace<UiElement>(e);
            ui.kind              = y == 0.0f ? UiElement::Kind::Text : UiElement::Kind::Button;
            ui.anchor            = {0.0f, 0.0f};
            ui.offset            = {0.0f, y};
            ui.text              = name;
            scene.registry().emplace<Scripts>(e).files = {{project.path("assets/scripts/menu.py"), {}}};
            y += 100.0f;
        }
        std::string message;
        CHECK(saveScene(project.path("scenes/Yard.scene"), scene.state(), Camera(), message));
        Scene cave;
        cave.startNew();
        CHECK(saveScene(project.path("scenes/Cave.scene"), cave.state(), Camera(), message));
    }
    testPictures(project);

    const auto test = [&](const char* name, const json& steps, bool allowErrors = false) {
        json j = {{"about", name}, {"scene", "scenes/Yard.scene"}, {"steps", steps}};
        if (allowErrors) j["allowErrors"] = true;
        const std::string file = std::string("tests/") + name + ".test";
        write(project.path(file), j.dump(2));
        const auto r = gametest::run(project, {file});
        CHECK(r.size() == 1 && r[0].file == file);
        return r.at(0);
    };
    const auto passes = [&](const char* name, const json& steps, bool allowErrors = false) {
        const gametest::Result r = test(name, steps, allowErrors);
        if (!r.problem.empty()) std::cerr << name << ": " << r.problem << "\n";
        CHECK(r.problem.empty() && r.step == 0);
        return r;
    };
    const auto fails = [&](const char* name, const json& steps, int step, const char* why) {
        const gametest::Result r = test(name, steps);
        if (!has(r.problem, why)) std::cerr << name << ": " << r.problem << "\n";
        CHECK(has(r.problem, why) && r.step == step);
    };

    // Playing, and everything that can be expected.
    const json walk = {{"move", {0, -1}}, {"seconds", 10}, {"until", {{"entity", "Hero"}, {"script", "gems"}, {"is", 1}}}};
    const auto r    = passes("Collect", json::array({
        {{"seconds", 0.1}},
        {{"expect", {{"entity", "Hero"}, {"script", "gems"}, {"is", 0}}}},
        {{"expect", {{"entity", "Hero"}, {"script", "friend"}, {"is", "Gem"}}}},
        {{"expect", {{"value", "level"}, {"is", {{"name", "Yard"}, {"number", 3}}}}}},
        {{"expect", {{"event", "log"}, {"text", "read"}}}},
        walk,
        {{"seconds", 0.1}},
        {{"expect", {{"entity", "Gem"}, {"exists", false}}}},
        {{"expect", {{"entity", "Score"}, {"property", "ui.text"}, {"is", "Gems: 1"}, {"contains", "Gems"}, {"isNot", "Gems: 2"}}}},
        {{"expect", {{"entity", "Hero"}, {"near", {0, 0.9, -4}}, {"within", 1.5}}}},
        {{"expect", {{"entity", "Hero"}, {"property", "position"}, {"atLeast", {-1, 0, -5}}, {"atMost", {1, 2, -2}}}}},
        {{"expect", {{"event", "triggerEnter"}, {"entity", "Hero"}, {"count", 1}}}},
        {{"expect", {{"event", "error"}, {"count", 0}}}},
        {{"expect", {{"scene", "Yard"}}}},
        {{"expect", {{"quit", false}}}},
        {{"hold", {{"Move", {0, 1}}, {"Jump", true}}}, {"seconds", 0.2}},
        {{"expect", {{"entity", "Hero"}, {"property", "position"}, {"atLeast", {-9, 1, -9}}}}},
    }));
    CHECK(r.gameSeconds > 0.5f && r.gameSeconds < 8.0f && r.about == "Collect" && r.log.size() == 1 && r.log[0] == "ready");
    CHECK(gametest::toJson(gametest::fromJson(gametest::toJson(r))) == gametest::toJson(r));
    // Always the same course.
    CHECK(gametest::run(project, {"tests/Collect.test"})[0].gameSeconds == r.gameSeconds);

    passes("Menu", json::array({{{"click", "Next"}}, {{"seconds", 0.1}}, {{"expect", {{"scene", "Cave"}}}}, {{"expect", {{"entity", "Hero"}, {"exists", false}}}}}));
    passes("Ending", json::array({{{"click", "End"}}, {{"expect", {{"quit", true}}}}}));
    passes("Allowed", json::array({{{"click", "Break"}}, {{"expect", {{"event", "error"}, {"text", "on purpose"}}}}}), true);

    // Failing, with the step and the reason.
    fails("Broken", json::array({{{"seconds", 0.1}}, {{"click", "Break"}}}), 2, "broken on purpose");
    fails("TooLong", json::array({{{"seconds", 0.5}, {"until", {{"entity", "Hero"}, {"script", "gems"}, {"is", 1}}}}}), 1, "after 0.5 seconds, self.gems of \"Hero\" is 0, not 1");
    fails("Nobody", json::array({{{"expect", {{"entity", "Villain"}, {"property", "position"}, {"is", {0, 0, 0}}}}}}), 1, "\"Villain\" does not exist");
    fails("NoButton", json::array({{{"click", "Gem"}}}), 1, "cannot be clicked");
    fails("NoAction", json::array({{{"hold", {{"Fly", true}}}, {"seconds", 1}}}), 1, "there is no action \"Fly\"; there are ");
    fails("NoProperty", json::array({{{"expect", {{"entity", "Hero"}, {"property", "colour"}, {"is", 1}}}}}), 1, "there is no property");
    fails("NoEvent", json::array({{{"expect", {{"event", "Explosion"}}}}}), 1, "there is no event");
    fails("Compare", json::array({{{"expect", {{"entity", "Hero"}, {"property", "position"}, {"atLeast", 3}}}}}), 1, "cannot compare");

    // Mistakes in the file, before anything runs.
    fails("Typo", json::array({{{"clik", "Next"}}}), 0, "step 1: a step has no \"clik\"");
    fails("Both", json::array({{{"click", "Next"}, {"seconds", 1}}}), 0, "a step is one of");
    fails("Vague", json::array({{{"expect", {{"entity", "Hero"}, {"property", "position"}}}}}), 0, "what the value should be");
    CHECK(has(gametest::problem({{"scene", "x"}}), "steps") && has(gametest::problem(json()), "object"));
    write(project.path("tests/deeper/Damaged.test"), "{");
    write(project.path("tests/note.txt"), "no test");
    CHECK(has(gametest::run(project, {"tests/deeper/Damaged.test"})[0].problem, "JSON") && has(gametest::run(project, {"tests/none.test"})[0].problem, "read"));
    write(project.path("tests/Lost.test"), R"({"scene": "scenes/None.scene", "steps": [{"seconds": 1}]})");
    CHECK(has(gametest::run(project, {"tests/Lost.test"})[0].problem, "no scene"));

    const auto all = gametest::find(project);
    CHECK(all.size() == 17 && std::ranges::is_sorted(all) && std::ranges::count(all, "tests/deeper/Damaged.test") == 1);
    int told = 0;
    const auto begin = std::chrono::steady_clock::now();
    CHECK(gametest::run(project, all, [&](const gametest::Result&) { ++told; }).size() == all.size() && told == static_cast<int>(all.size()));
    if (std::getenv("TIMES")) std::cerr << all.size() << " game tests: " << std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count() << " s\n";

    Runtime::keepSaves("", "");
    Runtime::keepSettings(Project{}.allSettings(), "");
    Runtime::keepMultiplayer({}, "");
}
