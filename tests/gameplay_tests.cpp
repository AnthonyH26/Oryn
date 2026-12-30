// Tests of what scripts use to build games with: tags, looking around, physics steps, functions that take a while, lists and choices,
// drawings and vibration.
#include "agent/AgentTools.h"
#include "assets/Files.h"
#include "check.h"
#include "check/SceneCheck.h"
#include "runtime/Runtime.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "scene/SceneJson.h"
#include "script/Graph.h"
#include "script/Scripting.h"

#include <algorithm>
#include <filesystem>
#include <fstream>

namespace {

using oryn::Event;
namespace fs = std::filesystem;

std::string write(const std::string& name, const std::string& text) {
    const auto dir = fs::temp_directory_path() / "vulkan_engine_tests" / "gameplay";
    fs::create_directories(dir);
    std::ofstream(dir / name, std::ios::binary) << text;
    const std::string path = files::normalized(files::toUtf8(dir / name));
    scripting::forget(path);
    return path;
}

struct Play {
    Scene                    scene;
    Camera                   camera;
    std::unique_ptr<Runtime> game;

    entt::entity add(const std::string& name, const std::vector<ScriptFile>& scripts = {}, const glm::vec3& at = glm::vec3(0.0f)) {
        const entt::entity e = scene.addEmpty(at);
        scene.name(e)        = name;
        if (!scripts.empty()) scene.registry().emplace<Scripts>(e).files = scripts;
        return e;
    }
    entt::entity box(const std::string& name, const glm::vec3& at, const glm::vec3& size, RigidBody::Type type = RigidBody::Type::Static, const std::string& tag = "") {
        const entt::entity e           = scene.add(PrimitiveType::Cube, at);
        scene.name(e)                  = name;
        scene.transform(e).scale       = size;
        scene.find<RigidBody>(e)->type = type;
        if (!tag.empty()) scene.registry().emplace<Tags>(e).add(tag);
        return e;
    }
    void run(float seconds) {
        if (!game) game = std::make_unique<Runtime>(scene, camera);
        game->step(seconds, {});
    }
    std::vector<std::string> texts(Event::Type type) {
        std::vector<std::string> list;
        for (const Event& e : game->events()) if (e.type == type) list.push_back(e.text);
        return list;
    }
    std::vector<std::string> logs() { return texts(Event::Type::Log); }
    bool ok() {
        for (const std::string& t : texts(Event::Type::Error)) std::cerr << t << "\n";
        for (const auto& s : game->scripts()->status()) if (!s.error.empty()) std::cerr << s.details << "\n";
        return texts(Event::Type::Error).empty();
    }
    bool logged(const std::vector<std::string>& wanted) {
        if (logs() == wanted) return true;
        for (const std::string& t : logs()) std::cerr << "  \"" << t << "\"\n";
        return false;
    }
};

void testTags() {
    Play p;
    p.box("Near", {2, 0.5f, 0}, glm::vec3(1), RigidBody::Type::Static, "enemy");
    p.box("Far", {9, 0.5f, 0}, glm::vec3(1), RigidBody::Type::Static, "enemy");
    p.box("Friend", {1, 0.5f, 0}, glm::vec3(1), RigidBody::Type::Static, "friend");
    // Saved as a plain list, and compared.
    const std::string file = write("tags.scene", "");
    std::string       message;
    SceneState        state;
    CHECK(saveScene(file, p.scene.state(), p.camera, message) && loadScene(file, state, p.camera, message) && message.empty());
    Scene again;
    again.load(state);
    CHECK(again.find<Tags>(again.entities()[0]) && again.find<Tags>(again.entities()[0])->names == std::vector<std::string>{"enemy"});
    EntityData  data;
    std::string warning;
    SceneJson::read({{"tags", {"a", "b", "a"}}}, data, {}, warning);
    CHECK(data.get<Tags>() && data.get<Tags>()->names == std::vector<std::string>({"a", "b"}));
    for (const nlohmann::ordered_json& bad : {nlohmann::ordered_json{{"tags", "a"}}, nlohmann::ordered_json{{"tags", {1}}}, nlohmann::ordered_json{{"tags", {""}}}, nlohmann::ordered_json{{"tags", {{"a", 1}}}}}) {
        EntityData d;
        bool       refused = false;
        try { SceneJson::read(bad, d, {}, warning); } catch (const std::exception&) { refused = true; }
        CHECK(refused);
    }

    p.add("Test", {{write("tags.py", R"PY(from oryn import Script, game
def names(l): return " ".join(e.name for e in l)
class T(Script):
    def start(self):
        assert names(game.tagged("enemy")) == "Near Far" and not game.tagged("nobody")
        assert names(game.tagged("enemy", near=(10, 0, 0))) == "Far Near" and names(game.tagged("enemy", (0, 0, 0), 5)) == "Near"
        far = game.find("Far")
        assert far.tags == ("enemy",) and far.has_tag("enemy") and not self.entity.has_tag("enemy") and self.entity.tags == ()
        far.add_tag("boss"); far.add_tag("boss"); far.remove_tag("enemy")
        assert far.tags == ("boss",) and names(game.tagged("enemy")) == "Near"
        far.tags = ["x", "y"]
        assert names(game.tagged("y")) == "Far"
        far.tags = []
        new = game.spawn("Cube", (0, 9, 0), name="New", tags=["enemy", "new"])
        assert new.tags == ("enemy", "new") and names(game.tagged("enemy")) == "Near New"
        for bad in ("enemy", [1]):
            try: far.tags = bad
            except TypeError: pass
            else: assert False
        try: game.tagged("enemy", radius=3)
        except ValueError: pass
        else: assert False
        print("done")
)PY"), {}}});
    p.run(0.02f);
    CHECK(p.ok() && p.logged({"done"}));
}

void testLooking() {
    Play p;
    p.box("Left", {-1.5f, 1, -5}, {2, 2, 1});   // a gap of 1 m between them
    p.box("Right", {1.5f, 1, -5}, {2, 2, 1});
    p.box("Area", {0, 1, -2}, {1, 1, 1}, RigidBody::Type::Trigger);
    p.box("Crate", {0, 0.5f, 6}, {1, 1, 1}, RigidBody::Type::Dynamic);
    p.add("Test", {{write("looking.py", R"PY(from oryn import Script, Vec3, game
def names(l): return " ".join(sorted(e.name for e in l))
class T(Script):
    def start(self):
        at, ahead = Vec3(0, 1, 0), Vec3(0, 0, -1)
        assert game.raycast(at, ahead, 20) is None and game.sweep(at, ahead, 20, radius=0.4) is None
        hit = game.sweep(at, ahead * 7, 20, radius=0.6)
        assert hit.entity.name in ("Left", "Right") and 3.9 < hit.distance < 4.3, hit.distance
        assert hit.normal.z > 0.5, hit.normal
        assert game.sweep(at, ahead, 20, box=(0.9, 0.9, 0.9)) is None
        hit = game.sweep(at, ahead, 20, box=(2, 0.2, 0.2))
        assert abs(hit.distance - 4.4) < 0.05, hit.distance
        assert game.sweep(at, ahead, 20, box=(2, 0.2, 0.2), rotation=(0, 0, 90)) is None
        assert game.sweep(at, (0, -1, 0), 20, radius=0.25).entity is None
        assert game.sweep(at, ahead, 3, radius=0.6) is None
        inside = game.sweep((1.5, 1, -5), ahead, 5, radius=0.2)
        assert inside.distance == 0 and inside.entity.name == "Right"
        assert names(game.overlap((0, 1, -5), 0.4)) == "" and names(game.overlap((0, 1, -5), 0.7)) == "Left Right"
        assert names(game.overlap((0, 1, -5), box=(1.2, 1, 1), ignored=game.find("Left"))) == "Right"
        assert names(game.overlap((0, 1, 0), 30)) == "Crate Left Right" and not game.overlap((0, 1, 0), 30, layers=["Nothing"])
        for bad in (dict(radius=0), dict(box=(1, 0, 1)), dict(radius=float("nan"))):
            try: game.overlap((0, 0, 0), **bad)
            except ValueError: pass
            else: assert False, bad
        print("done")
)PY"), {}}});
    p.run(0.02f);
    CHECK(p.ok() && p.logged({"done"}));
}

// The same number of steps, and the same result, however long the frames take.
void testSteps() {
    const std::string path = write("steps.py", R"PY(from oryn import Script, game
class T(Script):
    count = 0
    seen = 0.0
    def fixed_update(self, dt):
        assert abs(dt - 1 / 60) < 1e-6 and abs(game.delta_time - dt) < 1e-6
        self.count += 1
        self.seen = self.entity.position.y
        self.entity.apply_force((0, 9.81 * self.entity.rigid_body.mass + 10, 0))
)PY");
    std::vector<float> heights;
    // A computer that is too slow or busy leaves out steps of long frames, see PhysicsWorld::update(). Then it is tried again.
    int tries = 0;
    for (const float frame : {1.0f / 20.0f, 1.0f / 60.0f, 1.0f / 144.0f}) for (bool again = true; again;) {
        Play p;
        const entt::entity e = p.box("Ball", {0, 5, 0}, glm::vec3(1), RigidBody::Type::Dynamic);
        p.scene.registry().emplace<Scripts>(e).files = {{path, {}}};
        p.game = std::make_unique<Runtime>(p.scene, p.camera);
        int inCpp = 0;
        p.game->game().onStep([&] { ++inCpp; });
        p.game->update(frame, {}, std::nullopt);  // the first one takes longest, and is not counted
        inCpp = 0;
        const float first = p.game->game().entity(p.scene.id(e)).velocity().y;
        for (int i = 0; i < static_cast<int>(1.0f / frame + 0.5f); ++i) p.game->update(frame, {}, std::nullopt);
        again = inCpp < 59 && frame > 1.5f / 60.0f && ++tries < 20;
        if (again) continue;
        CHECK(p.ok() && inCpp >= 59 && inCpp <= 60);
        heights.push_back(p.game->game().entity(p.scene.id(e)).velocity().y - first);
        heights.back() /= static_cast<float>(inCpp);
        p.game->game().setTimeScale(0.0f);
        const int before = inCpp;
        for (int i = 0; i < 10; ++i) p.game->update(frame, {}, std::nullopt);
        CHECK(inCpp == before);
    }
    CHECK(std::abs(heights[0] - heights[1]) < 1e-3f && std::abs(heights[2] - heights[1]) < 1e-3f && heights[0] > 0.05f);
}

void testTakingTime() {
    Play p;
    const entt::entity lamp = p.scene.addLight({0, 3, 0});
    p.scene.name(lamp)      = "Lamp";
    p.scene.find<Light>(lamp)->intensity = 8.0f;
    p.add("Test", {{write("time.py", R"PY(from oryn import Script, Vec3, game
class T(Script):
    ready = False
    def start(self):
        print("begin")
        yield 0.5
        print(f"waited {game.time:.2f}")
        for i in range(10): yield 0.05
        print(f"ten times {game.time:.2f}")
        yield
        yield lambda: self.ready
        print(f"ready {game.time:.2f}")
        yield self.inner("a")
        t = game.run(self.inner("b"))
        assert not t.done
        yield t
        assert t.done
        lamp = game.find("Lamp")
        yield lamp.change("light.intensity", 0, seconds=0.5, ease="linear")
        assert lamp.light.intensity == 0
        way = lamp.move_to((4, 3, 0), 1)
        yield 0.5
        assert abs(lamp.position.x - 2) < 0.1, lamp.position
        other = lamp.move_to((0, 3, 0), 0.5)
        assert way.done and not other.done
        yield other
        assert lamp.position == Vec3(0, 3, 0)
        lamp.rotation = (0, 170, 0)
        turn = lamp.turn_to((0, -170, 0), 0.2, "linear")
        yield 0.1
        assert lamp.forward.distance((0, 0, 1)) < 0.03, lamp.forward  # through 180 degrees and not through 0
        yield turn
        assert lamp.forward.distance((0.17365, 0, 0.98481)) < 1e-3, lamp.forward
        yield lamp.change("light.color", (1, 0, 0), 0.1)
        assert Vec3(*lamp.light.color).distance((1, 0, 0)) < 1e-4
        for bad in (lambda: lamp.change("name", "x"), lambda: lamp.change("position", (1, 2, 3), 1, "wild"), lambda: lamp.change("wings.size", 1)):
            try: bad()
            except (TypeError, ValueError, AttributeError): pass
            else: assert False
        lamp.change("light.intensity", 5, 0)
        assert lamp.light.intensity == 5
        stopped = game.run(self.closing())
        stopped.stop()
        game.after(0.1, self.later)
        lamp.destroy()
        assert lamp.move_to((1, 1, 1)).done
        print("all")
    def inner(self, name):
        yield 0.1
        print("inner " + name)
    def closing(self):
        try: yield 100
        finally: print("closed")
    def later(self):
        yield 0.1
        print("later")
    def update(self, dt):
        if game.time > 1.21: self.ready = True
)PY"), {}}});
    p.run(6.0f);
    CHECK(p.ok() && p.logged({"begin", "waited 0.50", "ten times 1.00", "ready 1.22", "inner a", "inner b", "closed", "all", "later"}));

    // Mistakes only end that one function, and are told with their line; what is easily forgotten, too.
    Play q;
    q.add("Bad", {{write("bad.py", "from oryn import Script, game\nclass T(Script):\n    def start(self):\n        self.go()\n        game.run(self.wrong())\n    def go(self):\n        yield 1\n        print('never')\n"
                                   "    def wrong(self):\n        yield 0.1\n        yield 'x'\n    def update(self, dt): self.n = getattr(self, 'n', 0) + 1\n"), {}}});
    q.add("Update", {{write("update.py", "from oryn import Script\nclass T(Script):\n    def update(self, dt):\n        yield 1\n"), {}}});
    q.run(1.5f);
    CHECK(q.logs().size() == 1 && q.logs()[0].find("line 4") != std::string::npos && q.logs()[0].find("game.run(self.go())") != std::string::npos);
    const auto errors = q.texts(Event::Type::Error);
    CHECK(errors.size() == 2 && std::any_of(errors.begin(), errors.end(), [](const std::string& e) { return e.find("again and again") != std::string::npos; }) &&
          std::any_of(errors.begin(), errors.end(), [](const std::string& e) { return e.find("line 11") != std::string::npos && e.find("yield needs") != std::string::npos; }));

    // It ends with its object.
    Play r;
    r.add("Gone", {{write("gone.py", "from oryn import Script, game\nclass T(Script):\n    def start(self):\n        try:\n            while True:\n                yield 0.1\n                print('tick')\n        finally: print('end')\n"), {}}});
    r.run(0.25f);
    r.game->game().find("Gone").destroy();
    r.run(0.5f);
    CHECK(r.ok() && r.logged({"tick", "tick", "end"}));
}

void testTimeInSavedGames() {
    const std::string path = write("saved.py", R"PY(from oryn import Script, game
class T(Script):
    names = ["a"]
    def on_load(self): assert self.names == ["a", "b"]
    def start(self):
        self.names.append("b")
        self.way = self.entity.move_to((10, 0, 0), 2, "linear")
        yield 1.5
        print("lost")
)PY");
    const std::string folder = files::toUtf8(fs::temp_directory_path() / "vulkan_engine_tests" / "gameplay");
    Runtime::keepSaves(folder + "/games", folder);
    Play a;
    a.add("Lift", {{path, {}}});
    a.run(1.0f);
    std::string problem;
    CHECK(a.game->saveGame("Moving", problem) && problem.find("start() is still waiting") != std::string::npos);
    Play b;
    b.game = std::make_unique<Runtime>(b.scene, b.camera);
    CHECK(b.game->loadGame("Moving", problem) && problem.empty());
    const float x = b.game->game().find("Lift").position().x;
    b.run(0.5f);
    CHECK(b.ok() && std::abs(x - 5.0f) < 0.2f && std::abs(b.game->game().find("Lift").position().x - 7.5f) < 0.2f);
    b.run(1.0f);
    CHECK(b.game->game().find("Lift").position() == glm::vec3(10, 0, 0) && b.logs().empty());
    Runtime::keepSaves("", "");
}

void testLists() {
    const std::string path = write("lists.py", R"PY(from typing import Literal
from oryn import Entity, Script, Vec3, game
class T(Script):
    mode: Literal["easy", "hard"] = "easy"  # how hard
    way: list[Entity] = []
    drops = ["Coin", "Heart"]
    sizes: list[float] = [1, 2]
    counts: list[int] = [3]
    places: list[Vec3] = [Vec3(1, 2, 3)]
    mixed = [1, "a"]
    unknown = []
    def start(self):
        print(self.mode, [e.name for e in self.way], self.drops, self.sizes, self.counts, self.places[0].z)
        self.drops.append("x")
)PY");
    const scripting::ScriptInfo& info = scripting::describe(path);
    CHECK(info.error.empty() && info.properties.size() == 6 && info.find("mode")->options == std::vector<std::string>({"easy", "hard"}) && info.find("mode")->hint == "how hard");
    CHECK(info.find("way")->value == ScriptValue(ScriptList{}) && info.find("way")->item == ScriptItem(EntityRef{}) && !info.find("mixed") && !info.find("unknown"));
    CHECK(info.find("drops")->value == ScriptValue(ScriptList{{std::string("Coin"), std::string("Heart")}}) && !info.find("sizes")->integer && info.find("counts")->integer);
    CHECK(info.find("mode")->fits(std::string("hard")) && !info.find("mode")->fits(std::string("x")) && !info.find("drops")->fits(ScriptList{{1.0}}) && info.find("drops")->fits(ScriptList{}));

    Play               p;
    const entt::entity a = p.add("A"), b = p.add("B");
    const entt::entity t = p.add("Test", {{path, {{"mode", std::string("hard")}, {"way", ScriptList{{EntityRef{p.scene.id(b)}, EntityRef{p.scene.id(a)}}}}, {"sizes", ScriptList{{0.5, 1.0, 1.5}}}}}});
    const entt::entity u = p.add("Other", {{path, {{"mode", std::string("gone")}}}});
    p.scene.setParent(a, t);
    // Copies lead to copies, also within lists.
    const entt::entity copy = p.scene.duplicate(t);
    const auto         way  = std::get<ScriptList>(p.scene.find<Scripts>(copy)->files[0].values.at("way"));
    CHECK(std::get<EntityRef>(way.items[0]).id == p.scene.id(b) && std::get<EntityRef>(way.items[1]).id != p.scene.id(a));
    p.scene.remove(copy);
    const std::string file = write("lists.scene", "");
    std::string       message;
    SceneState        state;
    CHECK(saveScene(file, p.scene.state(), p.camera, message) && loadScene(file, state, p.camera, message) && message.empty());
    Scene again;
    again.load(state);
    for (const entt::entity e : again.entities()) if (again.name(e) == "Test") {
        const auto& values = again.find<Scripts>(e)->files[0].values;
        CHECK(values.at("sizes") == p.scene.find<Scripts>(t)->files[0].values.at("sizes") && values.at("mode") == ScriptValue(std::string("hard")));
        std::string names;
        for (const ScriptItem& i : std::get<ScriptList>(values.at("way")).items) names += again.name(again.findById(std::get<EntityRef>(i).id));
        CHECK(names == "BA");
    }
    const auto findings = check::scene(p.scene, scripting::describe);
    CHECK(std::any_of(findings.begin(), findings.end(), [&](const auto& f) { return f.text.find("no longer allows") != std::string::npos; }));
    p.run(0.02f);
    CHECK(p.ok() && p.logged({"hard ['B', 'A'] ['Coin', 'Heart'] [0.5, 1.0, 1.5] [3] 3.0", "easy [] ['Coin', 'Heart'] [1.0, 2.0] [3] 3.0"}));
    (void)u;
}

void testDrawings() {
    Play p;
    p.add("Test", {{write("draw.py", R"PY(from oryn import Script, game, input
class T(Script):
    n = 0
    def update(self, dt):
        self.n += 1
        game.draw_line((0, 0, 0), (0, 1, 0), (1, 0, 0))
        if self.n == 1:
            game.draw_box((0, 0, 0), (1, 2, 3), seconds=0.5)
            game.draw_sphere((0, 0, 0), 1, seconds=0.2)
            game.draw_text((0, 1, 0), 42, seconds=0.5)
            input.vibrate(0.2, 0.9, 0.3); self.entity.input.vibrate(0.6, 0.1, 0.1)
        if self.n == 40: game.settings["vibration"] = False; input.vibrate(1, 1, 1)
        if self.n == 41:
            for i in range(60000): game.draw_line((0, 0, 0), (0, 1, 0))
)PY"), {}}});
    p.run(0.01f);
    const oryn::Drawings& d = p.game->drawings();
    CHECK(d.lines.size() == 1 + 12 + 72 && d.texts.size() == 1 && d.texts[0].text == "42" && d.lines[0].color == 0xff0000ffu);
    CHECK(p.game->vibration() == glm::vec2(0.6f, 0.9f));
    p.run(0.25f);
    CHECK(d.lines.size() == 1 + 12 && d.texts.size() == 1 && p.game->vibration() == glm::vec2(0.2f, 0.9f));
    p.run(0.35f);
    CHECK(p.ok() && d.lines.size() == 1 && d.texts.empty() && p.game->vibration() == glm::vec2(0.0f));
    p.run(0.03f);
    CHECK(p.game->vibration() == glm::vec2(0.0f));
    p.run(0.02f);
    CHECK(d.lines.size() <= oryn::Drawings::kMostLines);

    Play q;  // as in a finished game
    q.scene.load(p.scene.state());
    q.game = std::make_unique<Runtime>(q.scene, q.camera);
    q.game->showsDrawings = false;
    q.run(0.01f);
    CHECK(q.ok() && q.game->drawings().lines.empty() && q.game->drawings().texts.empty());
}

void testNodes() {
    const std::string graph = write("nodes.graph", R"({"nodes": [
        {"id": 1, "kind": "start"}, {"id": 2, "kind": "self"}, {"id": 3, "kind": "set_tag", "values": {"tag": "enemy"}}, {"id": 4, "kind": "tagged_near", "values": {"tag": "enemy", "radius": 5}},
        {"id": 5, "kind": "move_over_time", "values": {"goal": [2, 0, 0], "seconds": 0.5}}, {"id": 6, "kind": "draw_ball", "values": {"seconds": 9}}, {"id": 7, "kind": "vibrate"},
        {"id": 8, "kind": "fixed_update"}, {"id": 9, "kind": "force"}, {"id": 10, "kind": "sweep", "values": {"radius": 0.3}}, {"id": 11, "kind": "overlap"}, {"id": 12, "kind": "count"}, {"id": 13, "kind": "log"}, {"id": 14, "kind": "change_over_time", "values": {"property": "local_scale", "to": [2, 2, 2]}},
        {"id": 15, "kind": "count"}, {"id": 16, "kind": "draw_text"}],
        "links": [["1.then", "3.do"], ["2.entity", "3.entity"], ["3.then", "5.do"], ["2.entity", "5.entity"], ["5.then", "6.do"], ["6.then", "7.do"], ["7.then", "13.do"], ["4.list", "12.list"], ["12.number", "13.text"],
                  ["8.then", "9.do"], ["2.entity", "9.entity"], ["13.then", "14.do"], ["2.entity", "14.entity"], ["14.then", "16.do"], ["11.list", "15.list"], ["15.number", "16.text"], ["10.point", "16.at"]]})");
    CHECK(scripting::describe(graph).error.empty());
    Play p;
    p.add("Test", {{graph, {}}});
    p.run(1.2f);
    CHECK(p.ok() && p.logs().size() == 1 && p.logs()[0].starts_with("1") && p.game->game().find("Test").position().x == 2.0f && p.game->game().find("Test").scale() == glm::vec3(2.0f));
    CHECK(p.game->drawings().lines.size() == 72);
}

}  // namespace

void testGameplay() {
    scripting::install();
    testTags();
    testLooking();
    testSteps();
    testTakingTime();
    testTimeInSavedGames();
    testLists();
    testDrawings();
    testNodes();
}
