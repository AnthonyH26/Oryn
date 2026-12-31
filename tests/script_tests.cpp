// Tests of scripts in Python: what files contain, running them, errors, reloading, and that oryn.pyi describes what there is.
#include "script/Scripting.h"

#include "agent/AgentTools.h"
#include "assets/Files.h"
#include "check.h"
#include "runtime/Runtime.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "scene/SceneJson.h"
#include "scene/Snapshot.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>

using oryn::Event;

namespace {

std::string write(const std::string& name, const std::string& text) {
    const auto dir = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "scripts";
    std::filesystem::create_directories(dir);
    std::ofstream(dir / name, std::ios::binary) << text;
    const std::string path = files::normalized((dir / name).string());
    scripting::forget(path);
    return path;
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
    std::vector<std::string> texts(Event::Type type) {
        std::vector<std::string> list;
        for (const Event& e : game->events()) if (e.type == type) list.push_back(e.text);
        return list;
    }
    std::vector<std::string> logs() { return texts(Event::Type::Log); }
    std::vector<std::string> errors() { return texts(Event::Type::Error); }
    // For tests that are written in Python: shows what went wrong.
    bool ok() {
        for (const auto& s : game->scripts()->status()) if (!s.error.empty()) std::cerr << s.details << "\n";
        return errors().empty();
    }
};
bool contains(const std::vector<std::string>& list, const std::string& text) {
    return std::any_of(list.begin(), list.end(), [&](const std::string& s) { return s.find(text) != std::string::npos; });
}

void testDescribe() {
    std::string error;
    CHECK(scripting::available(error));
    if (!error.empty()) std::cerr << error << "\n";
    const std::string path = write("described.py", R"PY(from oryn import Script, Vec3, Entity
raise SystemExit("reading a file must not run it")
class Base(Script):
    shared = 1
    speed = 1
class Door(Base):
    """Opens."""
    speed = -2.5      # m/s, "fast"
    count = 3
    exact: float = 4
    locked = False
    label = "Hällo"   # shown
    offset = Vec3(0, 1.5, 0)
    color = (1, 0, 0)
    key: Entity | None = None  # opens it
    _hidden = 5
    LIMIT = 6
    computed = 1 + len("abc")
    def start(self): pass
    def on_collision(self, event): pass
    def helper(self): pass
)PY");
    const scripting::ScriptInfo& info = scripting::describe(path);
    CHECK(info.error.empty() && info.className == "Door" && info.description == "Opens." && info.callbacks == std::vector<std::string>({"start", "on_collision"}));
    CHECK(info.properties.size() == 9 && info.find("shared") && !info.find("_hidden") && !info.find("LIMIT") && !info.find("computed"));
    CHECK(info.find("speed")->value == ScriptValue(-2.5) && !info.find("speed")->integer && info.find("speed")->hint == "m/s, \"fast\"");
    CHECK(info.find("count")->integer && !info.find("exact")->integer && info.find("locked")->value == ScriptValue(false));
    CHECK(info.find("label")->value == ScriptValue(std::string("H\xC3\xA4llo")) && info.find("label")->hint == "shown");
    CHECK(info.find("offset")->value == ScriptValue(glm::vec3(0, 1.5f, 0)) && info.find("color")->value == ScriptValue(glm::vec3(1, 0, 0)));
    CHECK(info.find("key")->value == ScriptValue(EntityRef{}) && info.find("key")->hint == "opens it");

    CHECK(scripting::describe(write("bad.py", "class A(\n")).error.find("line") == 0);
    CHECK(scripting::describe(write("none.py", "x = 1\n")).error.find("no class") != std::string::npos);
    CHECK(!scripting::describe("missing.py").error.empty());
    const std::string starter = write("my_new-thing.py", scripting::starter("my_new-thing.py"));
    CHECK(scripting::describe(starter).className == "MyNewThing" && scripting::describe(starter).error.empty());
}

void testRunning() {
    const std::string mover = write("mover.py", R"PY(from oryn import Script, game
class Mover(Script):
    speed = 1.0
    steps = 0
    friend = None
    def start(self):
        self.updates = 0
        print("start", self.entity.name, self.speed, type(self.steps).__name__)
        assert game.find("Second").get_script("Mover") is not None
    def update(self, dt):
        self.updates += 1
        self.entity.position += (self.speed * dt, 0, 0)
)PY");
    Play               p;
    const entt::entity a = p.add("First", {{mover, {{"speed", 2.0}, {"steps", 7.0}, {"gone", 1.0}}}}), b = p.add("Second", {{mover, {}}});
    p.run(1.0f);
    CHECK(p.ok() && p.logs() == std::vector<std::string>({"start First 2.0 int", "start Second 1.0 int"}));
    CHECK(std::abs(p.scene.world(a).position.x - 2.0f) < 0.01f && std::abs(p.scene.world(b).position.x - 1.0f) < 0.01f);

    // Changes of the component while it runs.
    p.scene.find<Scripts>(a)->files[0].values = {{"speed", -1.0}};
    p.game->changed(a);
    p.run(1.0f);
    CHECK(std::abs(p.scene.world(a).position.x - 1.0f) < 0.02f);
    p.scene.find<Scripts>(a)->files[0].values.clear();  // back to the default
    p.game->changed(a);
    p.game->game().entity(p.scene.id(b)).remove<Scripts>();
    p.run(1.0f);
    CHECK(std::abs(p.scene.world(a).position.x - 2.0f) < 0.03f && std::abs(p.scene.world(b).position.x - 2.0f) < 0.03f && p.game->scripts()->status().size() == 1);

    // New code for running scripts, which keep their values. With a mistake, the old code goes on.
    write("mover.py", "from oryn import Script\nclass Mover(Script):\n    def update(self, dt):\n        print('new', self.updates > 100)\n        self.entity.destroy()\n");
    p.game->scripts()->reload();
    p.run(0.1f);
    CHECK(p.ok() && contains(p.logs(), "new True") && p.game->scripts()->status().empty() && p.scene.entities().size() == 1);
}

// The whole interface, used from Python.
void testInterface() {
    write("helper_module.py", "VALUE = 42\n");
    const std::string path = write("interface.py", R"PY(import math, random, json, dataclasses
from oryn import Script, Vec3, Entity, game, input
import helper_module

def raises(kind, f):
    try:
        f()
    except kind as e:
        return str(e) or True
    raise AssertionError("no error")

class Interface(Script):
    target: Entity | None = None

    def start(self):
        assert helper_module.VALUE == 42 and __name__ == "interface"
        a = Vec3(1, 2, 3)
        assert a + (1, 1, 1) == Vec3(2, 3, 4) == [2, 3, 4] and 2 * a == a * 2 and -a == Vec3() - a and a / 2 == (0.5, 1, 1.5)
        assert (1, 1, 1) - a == (0, -1, -2) and a * (1, 0, 1) == (1, 0, 3) and list(a) == [1, 2, 3] and a[-1] == 3 and len(a) == 3
        assert Vec3(3, 4, 0).length == 5 and Vec3().normalized == Vec3() and a.dot(a) == 14 and Vec3(1).cross((0, 1, 0)) == (0, 0, 1)
        assert a.replace(y=0) == (1, 0, 3) and Vec3(0).lerp((2, 0, 0), 0.5) == Vec3(1) and Vec3().towards((5, 0, 0), 2) == Vec3(2) and Vec3().towards((1, 0, 0), 2) == Vec3(1)
        assert repr(a) == "Vec3(1, 2, 3)" and hash(a) == hash(Vec3(1, 2, 3)) and a != "text"
        raises(AttributeError, lambda: setattr(a, "x", 5))
        raises(ZeroDivisionError, lambda: a / 0)

        me = self.entity
        assert me and me.exists and me == game.find("Me") and me == game.entity(me.id) and me in {me} and game.find("nobody") is None and game.entity(9999) is None
        assert self.target.name == "Target" and self.target.position == (5, 0, 0)
        me.position = (0, 3, 0)
        raises(ValueError, lambda: setattr(me, "position", (math.nan, 0, 0)))
        raises(TypeError, lambda: setattr(me, "position", (0, 0)))
        raises(AttributeError, lambda: setattr(me, "positon", (0, 0, 0)))
        me.look_at((0, 3, 10))
        assert me.forward.distance((0, 0, 1)) < 1e-4
        me.look_at((0, 3, 10), model=True)
        me.rotate((0, 1, 0), 90)
        assert me.forward.distance((-1, 0, 0)) < 1e-4 and me.right.distance((0, 0, -1)) < 1e-4 and me.up.distance((0, 1, 0)) < 1e-4
        me.rotation = (0, 45, 0)
        assert me.rotation.distance((0, 45, 0)) < 1e-3

        # Components.
        assert me.light is None
        me.light = {"color": (1, 0.5, 0), "intensity": 20, "shadows": False}
        light = me.light
        light.intensity *= 2
        light.set(range=5, type="spot")
        assert light.intensity == 40 and light.color == (1, 0.5, 0) and light.angle == 50 and light.to_dict()["type"] == "spot"
        assert "intensity" in raises(AttributeError, lambda: setattr(light, "intensty", 5)) and raises(AttributeError, lambda: light.intensty)
        raises(AttributeError, lambda: setattr(me, "light", {"rnage": 1}))
        raises(RuntimeError, lambda: setattr(light, "type", "laser"))
        me.light = None
        assert me.light is None
        raises(RuntimeError, lambda: light.intensity)
        me.material = {"color": (1, 0, 0)}
        assert me.material.color_map is None and me.material.color == (1, 0, 0)
        assert me.material.opacity == 1 and me.material.clarity == 0 and me.material.mirror is False
        me.material.clarity += 2
        assert me.material.clarity == 2
        me.material.set(pattern="patches", pattern_amount=0.25, scatter=0.5, scatter_color=(1, 0, 0))
        assert me.material.pattern == "patches" and me.material.pattern_amount == 0.25 and me.material.pattern_size == 1 and me.material.scatter_color == (1, 0, 0)
        raises(RuntimeError, lambda: setattr(me.material, "pattern", "stripes"))
        some = [game.noise(i * 0.37, 2, seed=3, octaves=4) for i in range(200)]
        assert -1.2 < min(some) < -0.2 and 0.2 < max(some) < 1.2 and some[7] == game.noise(7 * 0.37, 2, 3, 4) != game.noise(7 * 0.37, 2, 4, 4)

        # Making things.
        ball = game.spawn("Sphere", (0, 10, 0), scale=0.5, name="Ball", material={"emissive": 2}, light={"intensity": 5})
        assert ball.rigid_body.type == "dynamic" and ball.material.emissive == 2 and ball.scale == (0.5, 0.5, 0.5) and ball.mesh.shape == "Sphere"
        still = game.spawn("Cube", (20, 0.5, 0), rigid_body=None, parent=me)
        assert still.rigid_body is None and still.parent == me and me.children == [still]
        still.parent = None
        assert still.parent is None and me.children == []
        raises(AttributeError, lambda: game.spawn("Cube", wings={}))
        ball.velocity = (0, -5, 0)
        ball.apply_impulse((0.5, 0, 0))
        assert ball.velocity.x > 0
        twin = game.clone(ball)
        assert twin != ball and twin.mesh.shape == "Sphere"
        twin.destroy()
        assert not twin and twin.position == (0, 0, 0) and repr(twin) == "<Entity that is gone>"
        self.ball, self.hits = ball, []

        game.after(0.25, lambda: self.hits.append("after"))
        timer = game.every(0.1, lambda: self.hits.append("every"))
        game.after(0.35, lambda: game.cancel(timer))
        game.on("collision_begin", lambda e: self.hits.append(e.speed), ball)
        raises(ValueError, lambda: game.on("explosion", print))
        raises(TypeError, lambda: game.after(1, 5))
        assert game.volume("Music") == 1 and game.set_volume("Music", 0.5) and not game.set_volume("Nothing", 1) and game.volume("Music") == 0.5
        assert input.value("Move") == (0, 0) and not input.held("Jump")
        hit = game.raycast((0, 5, 0), (0, -1, 0))
        assert hit and hit.entity is None and abs(hit.distance - 5) < 0.01 and game.raycast((0, 5, 0), (0, 1, 0), 2) is None
        hole = game.spawn(position=hit.point, scale=(0.2, 0.2, 0.1), decal={"distance": 30}, material={"color": (0, 0, 0)})
        hole.look_at(hit.point + hit.normal, model=True)
        hole.parent = hit.entity
        hole.decal.opacity = 0.5
        assert -hole.forward.y > 0.999 and hole.decal.opacity == 0.5 and hole.decal.distance == 30 and hole.mesh is None
        hole.destroy()

    def update(self, dt):
        assert abs(dt - 1 / 60) < 1e-6 and game.delta_time == dt
        if game.time > 1.9 and self.ball:
            assert self.hits.count("every") == 3 and "after" in self.hits and max(h for h in self.hits if isinstance(h, float)) > 5
            self.ball.destroy()
            print("done")
)PY");
    Play               p;
    const entt::entity target = p.scene.addEmpty({5, 0, 0});
    p.scene.name(target)      = "Target";
    p.add("Me", {{path, {{"target", EntityRef{p.scene.id(target)}}}}});
    p.run(2.0f);
    CHECK(p.ok() && contains(p.logs(), "done"));

    // What is kept from one game does not disturb the next.
    p.game.reset();
    CHECK(p.scene.has<Scripts>(p.scene.entities()[1]));
}

void testEvents() {
    const std::string path = write("events.py", R"PY(from oryn import Script
class Events(Script):
    def on_collision(self, e): print("hit", self.entity.name, e.entity == self.entity, e.other_name, e.normal.y > 0, e.speed > 1)
    def on_trigger_enter(self, e): print("enter", self.entity.name, e.other.name)
    def on_trigger_exit(self, e): print("exit", self.entity.name, e.other.name)
    def on_destroy(self): print("destroyed", self.entity.exists)
)PY");
    Play               p;
    const entt::entity area = p.add("Area", {{path, {}}}, {0, 3, 0}), ball = p.scene.add(PrimitiveType::Sphere, {0, 6, 0});
    p.scene.registry().emplace<RigidBody>(area).type = RigidBody::Type::Trigger;
    p.scene.name(ball)                               = "Ball";
    p.scene.registry().emplace<Scripts>(ball).files  = {{path, {}}};
    p.run(2.0f);
    const auto logs = p.logs();
    CHECK(p.ok() && contains(logs, "enter Area Ball") && contains(logs, "enter Ball Area") && contains(logs, "exit Area Ball") && contains(logs, "hit Ball True  False True"));
    p.game->destroy(ball);
    p.run(0.1f);
    CHECK(contains(p.logs(), "destroyed False") && p.game->scripts()->status().size() == 1);
}

void testErrors() {
    const std::string bad = write("fails.py", R"PY(from oryn import Script, game
class Fails(Script):
    count = 0
    def update(self, dt):
        self.count += 1
        if self.count == 3:
            self.missing()
)PY");
    const std::string syntax = write("syntax.py", "from oryn import Script\nclass A(Script):\n    def update(self, dt)\n        pass\n");
    const std::string fine   = write("fine.py", "from oryn import Script\nclass Fine(Script):\n    def update(self, dt):\n        self.entity.position += (dt, 0, 0)\n");
    const std::string leaves = write("leaves.py", "import sys\nfrom oryn import Script\nclass Leaves(Script):\n    def start(self):\n        sys.exit(1)\n");
    Play               p;
    const entt::entity ok = p.add("Good", {{bad, {}}, {fine, {}}});
    p.add("Bad", {{syntax, {}}, {leaves, {}}, {write("..missing.py", ""), {}}});
    p.run(1.0f);
    const auto errors = p.errors();
    CHECK(errors.size() == 4 && contains(errors, "fails.py, line 7, in update: AttributeError") && contains(errors, "syntax.py, line 3: SyntaxError") && contains(errors, "SystemExit"));
    CHECK(std::abs(p.scene.world(ok).position.x - 1.0f) < 0.01f);  // the others go on
    const auto status = p.game->scripts()->status();
    CHECK(status.size() == 5 && status[0].details.find("self.missing()") != std::string::npos && status[1].error.empty());

    // A mistake in the new version: reported, and the old one goes on. Once it is right, all run.
    write("fine.py", "from oryn import Script\nclass Fine(Script:\n");
    p.game->scripts()->reload();
    p.run(1.0f);
    CHECK(std::abs(p.scene.world(ok).position.x - 2.0f) < 0.02f && contains(p.errors(), "fine.py, line 2"));
    write("syntax.py", "from oryn import Script\nclass A(Script):\n    def start(self):\n        print('repaired')\n");
    p.game->scripts()->reload();
    p.run(0.1f);
    CHECK(contains(p.logs(), "repaired"));

    // Errors in functions that are called later, and endless loops, even those that catch everything.
    const std::string loops = write("loops.py", R"PY(from oryn import Script, game
class Loops(Script):
    def start(self):
        game.every(0.1, lambda: 1 / 0)
    def update(self, dt):
        while True:
            try:
                while True: pass
            except TimeoutError:
                if hasattr(self, "again"): raise
                self.again = True
)PY");
    Play stuck;
    stuck.add("Loops", {{loops, {}}});
    scripting::setTimeLimit(0.2f);
    const auto begin = std::chrono::steady_clock::now();
    stuck.run(1.0f);
    CHECK(std::chrono::steady_clock::now() - begin < std::chrono::seconds(5));
    scripting::setTimeLimit(3.0f);
    CHECK(stuck.errors().size() == 2 && contains(stuck.errors(), "TimeoutError") && contains(stuck.errors(), "ZeroDivisionError"));

    // Only what the user allows is run.
    scripting::setTrust([&](const std::string& path) { return path == fine; });
    Play guarded;
    guarded.add("Unknown", {{leaves, {}}});
    guarded.run(0.1f);
    CHECK(guarded.errors().size() == 1 && contains(guarded.errors(), "not allowed"));
    scripting::setTrust({});
}

void testSaving() {
    const std::string  path = write("described.py", "from oryn import Script\nclass A(Script): pass\n");
    Play               p;
    const entt::entity a = p.add("A", {}), b = p.scene.addEmpty({0, 0, 0});
    const SceneSnapshot before(p.scene, {});
    p.scene.find<Scripts>(a)->files = {{path, {{"speed", 1.5}, {"count", 3.0}, {"on", true}, {"text", std::string("x")}, {"at", glm::vec3(1, 2, 3)}, {"other", EntityRef{p.scene.id(b)}}, {"none", EntityRef{}}}}};
    CHECK(!before.matches(p.scene));
    const std::string file = files::toUtf8(files::toPath(path).parent_path() / "scripts.scene");
    std::string       message;
    SceneState        state;
    CHECK(saveScene(file, p.scene.state(), p.camera, message) && loadScene(file, state, p.camera, message) && message.empty());
    Scene again;
    again.load(state);
    const Scripts* s = again.find<Scripts>(again.entities()[0]);
    CHECK(s && s->files.size() == 1 && s->files[0].path == path && s->files[0].values.at("at") == ScriptValue(glm::vec3(1, 2, 3)));
    CHECK(std::get<EntityRef>(s->files[0].values.at("other")).id == again.id(again.entities()[1]) && s->files[0].values.size() == 7);
    // References within a copy lead to the copy.
    p.scene.setParent(b, a);
    const entt::entity copy = p.scene.duplicate(a);
    CHECK(std::get<EntityRef>(p.scene.find<Scripts>(copy)->files[0].values.at("other")).id != p.scene.id(b));
    before.restore(p.scene, 0);
}

// oryn.pyi has everything that exists, and nothing else; its components are those of the agent tools.
void testDescription() {
    const std::string path = write("parity.py", R"PY(import ast, oryn
from oryn import Script, game
class Parity(Script):
    source = ""
    known = ""
    def start(self):
        tree = ast.parse(self.source)
        classes = {c.name: c for c in tree.body if isinstance(c, ast.ClassDef)}
        def members(c):
            names = {n.name for n in c.body if isinstance(n, ast.FunctionDef)} | {n.target.id for n in c.body if isinstance(n, ast.AnnAssign)}
            return {n for n in names if not n.startswith("_")}
        for name in ("Vec3", "Entity", "Event", "Hit", "Game", "Input"):
            real = {n for n in dir(getattr(oryn, name)) if not n.startswith("_")}
            assert members(classes[name]) == real, (name, members(classes[name]) ^ real)
        assert members(classes["Script"]) - {"entity", "shared", "everywhere"} == set(oryn._CALLBACKS)
        public = {n for n in vars(oryn) if not n.startswith("_")}
        listed = {n for n in classes if hasattr(oryn, n)} | {"game", "input"} | {n.name for n in tree.body if isinstance(n, ast.FunctionDef)}
        assert public == listed, public ^ listed
        for line in self.known.splitlines():
            key, *names = line.split()
            name = "".join(p.capitalize() for p in key.split("_")) + ("Object" if key == "network" else "")
            assert members(classes[name]) == set(names), (name, members(classes[name]) ^ set(names))
            assert hasattr(oryn.Entity, key)
            setattr(self.entity, key, {})
            for n in names:
                part = getattr(self.entity, key)
                assert getattr(part, n) == part.to_dict().get(n), (key, n)
            if key != "scripts": setattr(self.entity, key, None)
        print("complete")
)PY");
    std::string known;
    for (const auto& t : AgentTools::definitions()) {
        if (t["name"] != "create_entities") continue;
        for (const auto& [key, schema] : t["inputSchema"]["properties"]["entities"]["items"]["properties"].items()) {
            if (key == "parent" || key == "hidden" || !schema.contains("properties")) continue;  // only the editor hides something
            auto snake = [](const std::string& s) { std::string out; for (const char c : s) { if (std::isupper(static_cast<unsigned char>(c))) out += '_'; out += static_cast<char>(std::tolower(static_cast<unsigned char>(c))); } return out; };
            known += snake(key);
            for (const auto& [name, unused] : schema["properties"].items()) known += " " + snake(name);
            known += "\n";
        }
    }
    Play p;
    p.add("Parity", {{path, {{"source", scripting::api()}, {"known", known}}}});
    p.run(0.05f);
    CHECK(p.ok() && contains(p.logs(), "complete") && std::count(known.begin(), known.end(), '\n') == 19);
}

// A menu with one script for all of its buttons.
void testMenuScript() {
    const std::string path = write("menu.py", R"PY(from oryn import Script, game
class Menu(Script):
    def start(self):
        self.play = game.spawn(name="Play", parent=self.entity, ui={"kind": "button", "text": "Play"})
        self.volume = game.spawn(name="Volume", parent=self.entity, ui={"kind": "slider", "value": 0.5})
        self.music = game.spawn(name="Music", parent=self.entity, ui={"kind": "toggle", "text": "Music"})
        game.time_scale = 0
        assert self.play.ui.size == [320, 72] and self.entity.ui.visible and self.play.ui.text_color.x == 1
        self.play.ui.anchor = (0, 0.5)
        assert self.play.ui.anchor == [0, 0.5]
        assert game.click(self.music) and self.music.ui.value == 1 and not game.click(self.volume)
        assert game.click(self.play)
    def update(self, dt): assert dt == 0 or not self.entity.ui.visible
    def on_change(self, event): print("change", event.name, event.text, event.entity.ui.value)
    def on_click(self, event):
        print("click", event.name, event.entity.ui.text)
        self.entity.ui.visible = False
        game.time_scale = 1
)PY");
    Play p;
    const entt::entity menu = p.scene.addUi(UiElement::Kind::Panel);
    p.scene.registry().emplace<Scripts>(menu, Scripts{{{path, {}}}});
    p.run(0.5f);
    CHECK(p.ok() && p.logs() == std::vector<std::string>({"change Music 1 1.0", "click Play Play"}));
    CHECK(!p.scene.find<UiElement>(menu)->visible && p.game->game().time() > 0.4f);
}

// Settings of the player from scripts.
void testSettingsInScripts() {
    const std::string path = write("settings.py", R"PY(from oryn import Script, game
class Settings(Script):
    def start(self):
        s = game.settings
        assert s["volume"] == 1 and s["vsync"] is True and s["fps_limit"] == "None" and "volume" in s and "nothing" not in s and "keys" not in s
        assert "volume:Music" in s.names() and s.can_change("volume") and s.can_change("keys") and "60" in s.options("fps_limit")
        s["volume"] = 0.5
        s["fps_limit"] = 60
        s["invert_y"] = True
        assert s.text("volume") == "50 %" and s["fps_limit"] == "60"
        for name, value, error in (("nothing", 1, KeyError), ("volume", "x", ValueError), ("fps_limit", "7", ValueError), ("volume", None, TypeError), ("volume", float("nan"), ValueError)):
            try: s[name] = value
            except error: pass
            else: assert False, name
        s.set_key("Jump/Space", "F")
        assert s.key("Jump/Space") == "F"
        try: s.set_key("Jump/Space", "PadA")
        except ValueError as e: print(e)
        self.button = game.spawn(name="Limit", ui={"kind": "button", "setting": "fps_limit"})
        game.after(0.2, lambda: game.click(self.button))
        game.after(0.4, s.reset)
    def on_setting(self, event): print(event.name, event.text, game.settings[event.name] if event.name != "keys" else "")
)PY");
    Play p;
    p.add("Settings", {{path, {}}});
    p.run(0.3f);
    CHECK(p.ok() && p.logs() == std::vector<std::string>({"PadA cannot take the place of F", "volume 50 % 0.5", "fps_limit 60 60", "invert_y On True", "keys  ", "fps_limit 75 75"}));
    p.run(0.3f);
    CHECK(p.ok() && p.game->settings().number("volume", 0) == 1.0 && p.game->settings().text("fps_limit") == "None");
}

// Sky, fog and time of day from scripts.
void testEnvironmentInScripts() {
    const std::string path = write("sky.py", R"PY(import ast
from oryn import Script, Vec3, game
class Sky(Script):
    source = ""
    def start(self):
        e = game.environment
        listed = next(c for c in ast.parse(self.source).body if isinstance(c, ast.ClassDef) and c.name == "Environment")
        for a in listed.body:
            if isinstance(a, ast.AnnAssign): assert getattr(e, a.target.id) is not None, a.target.id
        assert e.day_night is False and e.sky == "" and e.gravity > 9
        e.day_night = True
        e.time = 25
        assert e.time == 1
        e.time = 23.9
        e.day_length = 1
        e.fog, e.fog_color = 0.2, Vec3(1, 0.5, 0)
        e.tone_mapping = "filmic"
        assert abs(e.fog - 0.2) < 1e-6 and e.fog_color[1] == 0.5 and e.tone_mapping == "filmic"
        for name, value in (("fogg", 1), ("fog", "thick"), ("tone_mapping", "loud"), ("collision", {}), ("fog", None)):
            try: setattr(e, name, value)
            except Exception: pass
            else: assert False, name
        try: e.fogg
        except AttributeError as x: print("day_night" in str(x))
        e.gravity = 0
    def update(self, dt):
        if game.environment.day_length and game.environment.time < 0.2:
            print("midnight")
            game.environment.day_length = 0
)PY");
    Play p;
    p.add("Sky", {{path, {{"source", scripting::api()}}}});
    RigidBody body;
    body.type              = RigidBody::Type::Dynamic;
    const entt::entity rock = p.scene.addEmpty({0, 5, 0});
    p.scene.registry().emplace<RigidBody>(rock, body);
    p.run(1.0f);
    CHECK(p.ok() && p.logs() == std::vector<std::string>({"True", "midnight"}));
    CHECK(p.scene.environment.dayNight && p.scene.environment.time < 0.2f && p.scene.environment.toneMapping == ToneMapping::Filmic && p.scene.transform(rock).position.y > 4.9f);
}

// Joints, path finding and collision layers from scripts.
// Scripts turn the player's view as if the mouse had done it.
void testTurnView() {
    for (const auto mode : {GameCamera::Mode::ThirdPerson, GameCamera::Mode::FirstPerson}) {
        Play p;
        p.scene.addPlayer({0, 1, 0});
        p.scene.addCamera(mode, {});
        p.add("Turner", {{write("turner.py", R"PY(from oryn import Script, Vec3, game, input
class Turner(Script):
    def start(self):
        game.after(0.2, self.turn)
        game.after(0.4, self.look)
    def turn(self):
        game.turn_view((0, 0, 0))       # says nothing
        game.turn_view(Vec3(3, -3, 0))
    def look(self):
        a = input.aim
        print(f"{a.x:.2f} {a.y:.2f} {abs(a.z):.2f}")
)PY"), {}}});
        p.run(0.6f);
        CHECK(p.ok() && contains(p.logs(), "0.71 -0.71 0.00"));
        CHECK(std::abs(p.camera.yaw + glm::half_pi<float>()) < 1e-4f && std::abs(p.camera.pitch - glm::quarter_pi<float>()) < 1e-4f);
    }
}

void testBlocksInScripts() {
    const std::string path = write("blocks.py", R"PY(from oryn import Script, Vec3, game
class Blocks(Script):
    def start(self):
        self.guard = game.spawn("Cylinder", (0, 0.9, -3), scale=(0.8, 1.8, 0.8), rigid_body=None, navigator={"speed": 4})
        self.wall = game.spawn("Cube", (0, 1, 0), scale=(10, 2, 0.5), rigid_body={"type": "static", "layer": "Walls"})
        assert len(game.find_path((0, 0, -3), (0, 0, 3))) >= 4 and game.find_path((0, 0, -3), (900, 0, 0)) == []
        assert game.nearest_walkable((0, 0, 0.2)).z > 0.5 and game.nearest_walkable((900, 0, 0)) is None
        assert (game.random_walkable((0, 0, 5), 2) - Vec3(0, 0, 5)).length < 2.1
        assert self.guard.go_to((0, 0, 3)) and self.guard.navigating
        game.on("arrive", lambda e: print("arrive", e.name, e.text or "there", round(self.guard.position.z)))
        try: self.wall.go_to((1, 0, 0))
        except RuntimeError as e: print(e)
        assert game.raycast((0, 1, 5), (0, 0, -1), layers=["Walls"]).entity == self.wall
        assert game.raycast((0, 1, 5), (0, 0, -1), layers=["Other"]) is None
        self.door = game.spawn("Cube", (20, 1.2, 0), scale=(1, 2, 0.1), joint={"type": "hinge", "anchor": (-0.5, 0, 0), "motor": "position", "damping": 1})
        self.door.joint.goal = 45
        self.lamp = game.spawn("Sphere", (30, 5, 0), joint={"type": "ball", "anchor": (0, 1, 0), "break_force": 100})
        self.lamp.apply_impulse((0, -20, 0))
        game.on("jointBreak", lambda e: print("broke", e.entity == self.lamp, self.lamp.joint))
        self.hit = game.spawn(name="Hit", position=(0, 3, 0), particles={"effect": "sparks", "rate": 0, "end_color": (1, 0, 0)})
        self.hit.burst(100)
        self.hit.particles.lifetime = 2
        assert self.hit.particles.end_color == (1, 0, 0) and self.hit.particles.additive and self.hit.particles.texture == ""
        try: self.wall.burst(5)
        except RuntimeError as e: print(e)
        game.after(5, self.check)
    def check(self):
        print("angle", round(self.door.joint_position), self.door.joint.motor)
        self.guard.navigator.target = self.entity
        assert not self.guard.navigating
)PY");
    Play p;
    p.scene.environment.collision.names = {"Default", "Walls", "Other"};
    p.add("Boss", {{path, {}}});
    p.run(9.0f);
    const auto logs = p.logs();
    for (const char* expected : {"no navigator component", "no particles component", "arrive Cylinder there 3", "broke True None", "angle 45 position"}) CHECK(contains(logs, expected));
    CHECK(p.ok() && std::count_if(logs.begin(), logs.end(), [](const std::string& s) { return s.find("arrive") == 0; }) == 2 && logs.back().find("unreachable") != std::string::npos);
}

void testListeners() {
    const std::string boss = write("listening.py", R"PY(from oryn import Script, game
class Boss(Script):
    count = 0
    def start(self):
        self.first = game.on("log", self.once)
        box = game.spawn("Cube", (60, 1, 0))
        box.destroy()
        assert self.first > 0 and game.on("log", print, box) == 0
        game.log("a")
        game.log("b")
        game.after(1, self.check)
    def once(self, event):
        self.count += 1
        game.off(self.first)
        game.off(12345)
    def check(self):
        assert self.count == 1
        print("checked")
)PY");
    const std::string ghost = write("ghost.py", R"PY(from oryn import Script, game
class Ghost(Script):
    def start(self):
        self.last = 0
        for i in range(10): game.on("log", self.heard)
        game.on("log", self.broken)
        game.on("collisionBegin", lambda e: None, self.entity)
        game.after(2, self.entity.destroy)
    def update(self, dt):
        assert self.entity.exists  # also in the frame in which the timer destroys it
    def heard(self, event):
        assert self.entity.exists
    def broken(self, event):
        raise ValueError("only once")
)PY");
    Play p;
    p.add("Boss", {{boss, {}}});
    p.add("Ghost", {{ghost, {}}});
    p.run(0.5f);
    CHECK(p.game->listeners() == 11 && p.errors().size() == 1);  // without the two that have ended themselves
    p.run(1.0f);
    CHECK(contains(p.logs(), "checked") && p.game->listeners() == 11);
    p.run(1.0f);  // everything that belonged to the ghost is gone with it
    p.game->game().log("c");
    p.run(0.1f);
    CHECK(p.game->listeners() == 0 && p.errors().size() == 1);
}

}  // namespace

void testScripts() {
    scripting::install();
    testDescribe();
    testRunning();
    testBlocksInScripts();
    testTurnView();
    testListeners();
    testMenuScript();
    testSettingsInScripts();
    testEnvironmentInScripts();
    testInterface();
    testEvents();
    testErrors();
    testSaving();
    testDescription();
}

// How long scripts take: engine_tests benchScripts. Not one of the automatic tests, as it depends on the computer.
void benchScripts() {
    scripting::install();
    const char* const bodies[][2] = {{"an empty update", "pass"},
                                     {"rotate", "self.entity.rotate((0, 1, 0), 90 * dt)"},
                                     {"move and count", "self.t += dt; p = self.entity.position; self.entity.position = p + Vec3(0, 1, 0) * dt"},
                                     {"read a light", "self.t += self.entity.light.intensity"},
                                     {"change a light", "self.entity.light.intensity = 5 + game.time"}};
    for (const auto& [name, body] : bodies) {
        const std::string path = write("bench.py", std::string("from oryn import *\nfrom oryn import Script, Vec3, game\nclass Bench(Script):\n    t = 0.0\n    def update(self, dt):\n        ") + body + "\n");
        double            us[2];
        for (const bool with : {false, true}) {
            Play p;
            for (int i = 0; i < 1000; ++i) {
                const entt::entity e = p.add("E", with ? std::vector<ScriptFile>{{path, {}}} : std::vector<ScriptFile>{});
                p.scene.registry().emplace<Light>(e);
            }
            p.run(0.1f);
            const auto begin = std::chrono::steady_clock::now();
            p.run(200 / 60.0f);
            us[with] = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - begin).count() / 200;
            if (with && !p.ok()) return;
        }
        std::cout << "1000 scripts, " << name << ": " << us[1] - us[0] << " us per frame\n";
    }
    Play p;
    p.run(0.1f);
    int rung = 0;
    for (int i = 0; i < 5000; ++i) p.game->game().every(0.001f, [&] { ++rung; });
    const auto begin = std::chrono::steady_clock::now();
    p.run(1.0f);
    std::cout << "5000 timers that ring in each frame: " << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() / 60 << " ms per frame\n";
    CHECK(rung > 5000 * 50);
}
