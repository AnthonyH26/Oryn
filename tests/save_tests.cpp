// Tests of saved games: a game that is loaded has to go on as if nothing had happened.
#include "script/Scripting.h"

#include "animation/Animation.h"
#include "assets/Files.h"
#include "assets/Image.h"
#include "assets/JsonText.h"
#include "check.h"
#include "render/MeshLibrary.h"
#include "runtime/Runtime.h"
#include "runtime/SavedGames.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>

using oryn::Event;

std::string writeTone(const char* name, float seconds, float amplitude);  // audio_tests.cpp

namespace {

namespace fs = std::filesystem;

fs::path folder() { return fs::temp_directory_path() / "vulkan_engine_tests" / "saves"; }
std::string write(const std::string& name, const std::string& text) {
    fs::create_directories(folder());
    std::ofstream(folder() / name, std::ios::binary) << text;
    const std::string path = files::normalized(files::toUtf8(folder() / name));
    scripting::forget(path);
    return path;
}

struct Running {
    Scene                    scene;
    Camera                   camera;
    std::unique_ptr<Runtime> game;

    void start(const std::string& file = "") { game = std::make_unique<Runtime>(scene, camera, nullptr, file); }
    size_t count(Event::Type type, uint64_t since = 0) const {
        const auto&    events = game->events();
        const uint64_t first  = game->eventCount() - events.size();
        size_t         n      = 0;
        for (size_t i = 0; i < events.size(); ++i) n += first + i >= since && events[i].type == type;
        return n;
    }
    std::vector<std::string> texts(Event::Type type) const {
        std::vector<std::string> list;
        for (const Event& e : game->events()) if (e.type == type) list.push_back(e.text);
        return list;
    }
};

// Bodies that fall, rest and hang, somebody who jumps and somebody who walks.
void testWorld() {
    Running a;
    Scene&  s   = a.scene;
    auto    box = [&](const char* name, const glm::vec3& at, const glm::vec3& size, RigidBody::Type type = RigidBody::Type::Dynamic) {
        const entt::entity e           = s.add(PrimitiveType::Cube, at);
        s.name(e)                      = name;
        s.transform(e).scale           = size;
        s.find<RigidBody>(e)->type     = type;
        return s.id(e);
    };
    s.addSun();
    const EntityId resting = box("Resting", {10, 0.5f, 0}, glm::vec3(1)), falling = box("Falling", {0, 30, 0}, glm::vec3(1));
    const EntityId area = box("Area", {10, 0.5f, 0}, glm::vec3(3), RigidBody::Type::Trigger);
    const EntityId door = box("Door", {20, 1.2f, 0}, {1, 2, 0.1f}), lamp = box("Lamp", {30, 5, 0}, glm::vec3(0.5f));
    Joint hinge;
    hinge.type = Joint::Type::Hinge, hinge.anchor = {-0.5f, 0, 0}, hinge.motor = Joint::Motor::Position, hinge.goal = 80.0f, hinge.damping = 1.0f;
    s.registry().emplace<Joint>(s.findById(door), hinge);
    Joint ball;
    ball.type = Joint::Type::Ball, ball.anchor = {0, 3, 0};
    s.registry().emplace<Joint>(s.findById(lamp), ball);
    const EntityId player = s.id(s.addPlayer({-10, 1, 0}));
    const EntityId wall = box("Wall", {-20, 1, 0}, {8, 2, 0.5f}, RigidBody::Type::Static);
    const entt::entity guard = s.add(PrimitiveType::Cylinder, {-20, 0.9f, -4});
    s.transform(guard).scale = {0.8f, 1.8f, 0.8f};
    s.registry().remove<RigidBody>(guard);
    s.registry().emplace<Navigator>(guard);
    const EntityId guardId = s.id(guard);
    const entt::entity child = s.add(PrimitiveType::Sphere, {10, 1.5f, 0});  // rests on what carries it
    s.registry().remove<RigidBody>(child);
    s.setParent(child, s.findById(resting));

    a.start();
    a.game->game().entity(lamp).applyImpulse({3, 0, 0});
    CHECK(a.game->game().entity(guardId).goTo({-20, 0, 4}));
    a.game->step(1.6f);
    a.game->game().setValue("coins", ScriptValue(7.0));
    a.game->game().setTimeScale(0.5f);
    a.game->step(0.5f, {{"Jump", {1, 0}}, {"Move", {0, 1}}});
    a.game->game().setTimeScale(1.0f);
    a.camera.yaw = 0.7f;
    a.game->step(0.02f);
    a.game->game().setTimeScale(0.9f);
    const EntityId gone = s.id(s.addEmpty({}));  // its id must not be used again
    s.remove(s.findById(gone));

    std::string problem;
    CHECK(a.game->saveGame("Slot 1", problem) && problem.empty());
    if (!problem.empty()) std::cerr << problem << "\n";
    const auto list = a.game->game().savedGames();
    CHECK(list.size() == 1 && list[0].name == "Slot 1" && std::abs(list[0].time - a.game->game().time()) < 1e-3f && list[0].date > 1700000000);

    // Games that were saved by version 1 had names for everything about a body. They must still load, to the same.
    {
        std::ifstream in(folder() / "games" / "Slot 1.save", std::ios::binary);
        std::string   header;
        std::getline(in, header);
        const std::string rest = files::rest(in);
        const auto        text = unpack(reinterpret_cast<const uint8_t*>(rest.data()), rest.size());
        auto              old  = SavedGames::json::parse(text.begin(), text.end());
        auto   head = SavedGames::json::parse(header);
        size_t many = 0;
        for (auto& n : old["game"]["physics"]["bodies"]) {
            if (!n.is_array()) continue;
            const auto pose = [&](int i) { return SavedGames::json{{"position", {n[i], n[i + 1], n[i + 2]}}, {"rotation", {n[i + 3], n[i + 4], n[i + 5], n[i + 6]}}}; };
            SavedGames::json named = {{"id", n[0]}, {"now", pose(1)}, {"before", pose(8)}, {"velocity", {n[15], n[16], n[17]}}, {"angular", {n[18], n[19], n[20]}}};
            if (n[21] == true) named["asleep"] = true;
            n = std::move(named);
            ++many;
        }
        CHECK(head["savedGame"] == 3 && many >= 4);
        head["savedGame"] = 1;
        std::ofstream(folder() / "games" / "Old.save", std::ios::binary) << head.dump() << '\n' << old.dump() << '\n';
        Running now, then;
        now.start(), then.start();
        CHECK(now.game->loadGame("Slot 1", problem) && problem.empty() && then.game->loadGame("Old", problem) && problem.empty());
        for (int i = 0; i < 3; ++i) {
            for (const EntityId id : {resting, falling, door, lamp, player}) {
                const WorldTransform x = now.scene.world(now.scene.findById(id)), y = then.scene.world(then.scene.findById(id));
                CHECK(glm::distance(x.position, y.position) < 1e-4f && std::abs(glm::dot(x.rotation, y.rotation)) > 0.99999f);
            }
            now.game->step(0.3f), then.game->step(0.3f);
        }
        fs::remove(folder() / "games" / "Old.save");
    }

    Running b;
    b.scene.addPlayer({0, 1, 0});
    b.start();
    b.game->step(0.1f);
    const uint64_t before = b.game->eventCount();
    CHECK(!b.game->game().restored() && b.game->loadGame("Slot 1", problem) && problem.empty() && b.game->game().restored());
    if (!problem.empty()) std::cerr << problem << "\n";
    CHECK(b.game->sceneChanges() == 1 && a.scene.state() == b.scene.state() && b.scene.nextId() > gone);
    CHECK(b.game->game().time() == a.game->game().time() && b.game->game().timeScale() == 0.9f && b.game->game().value("coins") == ScriptValue(7.0));
    CHECK(b.camera.yaw == a.camera.yaw && glm::distance(a.camera.position(), b.camera.position()) < 0.05f);
    for (const EntityId id : {falling, lamp, door, player, guardId}) {
        CHECK(glm::distance(a.game->game().entity(id).velocity(), b.game->game().entity(id).velocity()) < 1e-3f);
        CHECK(a.game->game().entity(id).grounded() == b.game->game().entity(id).grounded());
    }
    CHECK(b.game->game().entity(guardId).navigating() && std::abs(a.game->game().entity(door).jointPosition() - b.game->game().entity(door).jointPosition()) < 0.1f);

    // The same course from here on, and nothing that touches already begins to do so again.
    a.game->step(0.3f);
    b.game->step(0.3f);
    for (const entt::entity e : a.scene.entities()) {
        const float apart = glm::distance(a.scene.world(e).position, b.scene.world(b.scene.findById(a.scene.id(e))).position);
        if (apart > 0.03f) std::cerr << "  " << a.scene.name(e) << " is " << apart << " m away\n";
        CHECK(apart <= 0.03f);
    }
    CHECK(b.count(Event::Type::TriggerEnter, before) == 0 && b.count(Event::Type::CollisionBegin, before) == b.count(Event::Type::CollisionEnd, before));
    a.game->step(4.0f);
    b.game->step(4.0f);
    CHECK(b.count(Event::Type::Arrive) == 1 && std::abs(b.game->game().entity(guardId).position().z - 4.0f) < 0.4f);
    CHECK(std::abs(b.game->game().entity(door).jointPosition() - 80.0f) < 2.0f && glm::distance(b.game->game().entity(lamp).position(), glm::vec3(30, 8, 0)) < 3.1f);
    CHECK(std::abs(b.game->game().entity(falling).position().y - 0.5f) < 0.05f && b.game->game().entity(wall).exists());
    // It still knows that the box is in the area.
    b.game->game().entity(resting).setPosition({10, 0.5f, 20});
    b.game->step(0.2f);
    CHECK(b.count(Event::Type::TriggerExit, before) == 1);

    // Saved again, now that it sleeps, it still sleeps.
    b.game->step(2.0f);
    CHECK(b.game->saveGame("Slot 2", problem) && b.game->loadGame("Slot 2", problem));
    const uint64_t later = b.game->eventCount();
    b.game->step(1.0f);
    CHECK(b.game->game().entity(falling).velocity() == glm::vec3(0.0f) && b.count(Event::Type::CollisionBegin, later) == 0 && b.count(Event::Type::CollisionEnd, later) == 0);
    (void)area;
}

void testMoving() {
    Running            a;
    const std::string  model = std::string(TEST_DATA_DIR) + "/../../assets/characters/mannequin.glb", song = writeTone("saved_song.wav", 12.0f, 0.25f), beep = writeTone("saved_beep.wav", 2.0f, 0.25f);
    std::string        error;
    const entt::entity hero = a.scene.addModel(MeshLibrary::load(model, error), {0, 1, 0});
    a.scene.transform(hero).scale = glm::vec3(1.8f);
    CHECK(animation::setUpPlayer(a.scene, hero));
    const entt::entity view = a.scene.addCamera(GameCamera::Mode::ThirdPerson, {});
    a.scene.find<GameCamera>(view)->target = a.scene.id(hero);
    const entt::entity cut = a.scene.addCamera(GameCamera::Mode::Fixed, Transform{{0, 5, 10}});
    a.scene.find<GameCamera>(cut)->automatic = false;
    AudioSource music;
    music.path = song, music.soundId = -1, music.loop = true;
    const entt::entity radio = a.scene.addEmpty({3, 1, 0});
    a.start();
    a.game->game().entity(a.scene.id(radio)).set(music);
    a.game->game().entity(a.scene.id(radio)).playSound();
    a.game->step(0.8f, {{"Move", {0, 1}}});
    const oryn::SoundId playing = a.game->game().playSound(beep, {.loop = true});
    a.game->game().setVolume("Music", 0.2f, 2.0f);
    a.game->game().viewCamera(a.game->game().entity(a.scene.id(cut)), 0.0f);
    a.game->step(0.5f, {{"Move", {0, 1}}});
    std::string problem;
    CHECK(a.game->saveGame("Hero", problem));

    Running b;
    b.start();
    CHECK(b.game->loadGame("Hero", problem) && problem.empty());
    const entt::entity other = b.scene.findById(a.scene.id(hero));
    const auto         same  = [&] {
        const AnimationPose &p = *a.scene.find<AnimationPose>(hero), &q = *b.scene.find<AnimationPose>(other);
        float                most = 0.0f;
        for (size_t i = 0; i < p.nodes.size() && i < q.nodes.size(); ++i) most = std::max(most, glm::distance(p.nodes[i][3], q.nodes[i][3]));
        return p.nodes.size() == q.nodes.size() && most < 0.02f;
    };
    CHECK(same() && animation::current(a.scene, hero) == animation::current(b.scene, other));
    CHECK(b.game->cameras().active() == a.scene.id(cut));
    const uint64_t before = b.game->eventCount();
    a.game->step(0.3f, {{"Move", {0, 1}}});
    b.game->step(0.3f, {{"Move", {0, 1}}});
    CHECK(same());
    CHECK(b.count(Event::Type::SoundStart, before) == 0 && b.game->audio().count() == 2 && a.game->audio().count() == 2);
    for (const auto& x : a.game->audio().heard()) {
        const auto all = b.game->audio().heard();
        const auto y   = std::find_if(all.begin(), all.end(), [&](const auto& h) { return h.sound == x.sound; });
        CHECK(y != all.end() && std::abs(y->time - x.time) < 0.05f && y->entity == x.entity && std::abs(y->volume - x.volume) < 0.02f);
    }
    CHECK(std::abs(a.game->game().volume("Music") - b.game->game().volume("Music")) < 1e-4f);
    b.game->game().stopSound(playing);
    b.game->step(0.2f);
    CHECK(b.game->audio().count() == 1);
}

void testFiles() {
    Running a;
    a.scene.addSun();
    a.start();
    oryn::Game& game = a.game->game();
    std::string problem;
    CHECK(!game.saveGame("") && !game.saveGame("a/b") && !game.saveGame("NUL") && !game.loadGame("nothing") && !game.deleteSavedGame("nothing"));
    CHECK(!a.game->saveGame("..", problem) && !problem.empty() && !a.game->loadGame("nothing", problem) && problem.find("nothing") != std::string::npos);
    const std::string umlaut = "Gr\xC3\xB6\xC3\x9F" "e 1";
    CHECK(game.saveGame(umlaut) && game.loadGame(umlaut));  // in the same frame
    a.game->step(0.02f);
    CHECK(game.restored() && a.count(Event::Type::Error) == 0);
    // Those that are damaged do no harm.
    const fs::path      file = folder() / "games" / files::toPath(umlaut + ".save");
    std::string         text;
    {
        std::ifstream in(file, std::ios::binary);
        text.assign(std::istreambuf_iterator<char>(in), {});
    }
    const auto damage = [&](const char* name, const std::string& content) { std::ofstream(folder() / "games" / (std::string(name) + ".save"), std::ios::binary) << content; };
    damage("empty", "");
    damage("half", text.substr(0, text.size() / 2));
    const size_t line  = text.find('\n') + 1;
    const auto   plain = unpack(reinterpret_cast<const uint8_t*>(text.data()) + line, text.size() - line);
    std::string  rest(plain.begin(), plain.end());
    rest.replace(rest.find("\"bodies\""), 8, "\"bodie5\"");
    const auto packed = pack(rest.data(), rest.size());
    damage("rest", text.substr(0, line) + std::string(packed.begin(), packed.end()));
    CHECK(a.game->game().savedGames().size() >= 3);
    const int changes = a.game->sceneChanges();
    CHECK(!a.game->loadGame("empty", problem) && !a.game->loadGame("half", problem) && a.game->sceneChanges() == changes);
    CHECK(a.game->loadGame("rest", problem) && !problem.empty() && a.scene.entities().size() == 1);  // the scene at least
    a.game->step(0.1f);
    CHECK(game.deleteSavedGame(umlaut) && !fs::exists(file) && !game.loadGame(umlaut));

    // No script from elsewhere gets into the game by a saved one.
    Running            b;
    const entt::entity e = b.scene.addEmpty({});
    b.scene.registry().emplace<Scripts>(e, Scripts{{{write("inside.py", "from oryn import Script\nclass A(Script): pass\n"), {}}}});
    b.start();
    CHECK(b.game->saveGame("scripts", problem) && b.game->loadGame("scripts", problem));
    Runtime::keepSaves(files::toUtf8(folder() / "games"), files::toUtf8(folder() / "games"));
    CHECK(b.game->saveGame("scripts", problem) && !b.game->loadGame("scripts", problem) && problem.find("does not belong") != std::string::npos);
    Runtime::keepSaves("", "");
    CHECK(!b.game->saveGame("x", problem) && !b.game->game().saveGame("x"));
}

void testScripts() {
    write("helper.py", R"PY(import enum
class Mood(enum.Enum):
    CALM = 1
    ANGRY = 2
class Item:
    def __init__(self, name, owner):
        self.name = name
        self.owner = owner
    def label(self): return "item " + self.name
def shout(text): print("shout", text)
)PY");
    const std::string path = write("keeper.py", R"PY(from oryn import Script, Vec3, game
from helper import Mood, Item, shout
import functools, collections
class Keeper(Script):
    speed = 2.5
    def start(self):
        print("start")
        self.count = 0
        self.friend = game.find("Friend")
        self.gone = game.spawn("Cube", (50, 0, 0)); self.gone.destroy()
        self.light = self.friend.light
        self.items = [Item("sword", self), Item("bow", None)]
        self.first = self.items[0]
        self.shared = {"list": self.items, 5: (1, "zwei", 2.5), (1, 2): {3, 4}, "big": 2**80, "nan": float("inf"), "pos": Vec3(1, 2, 3)}
        self.shared["self"] = self.shared
        self.mood = Mood.ANGRY
        self.last = collections.deque([1, 2, 3], maxlen=3)
        self.state = self.patrol
        self.lazy = lambda: 1
        self._cache = lambda: 2
        game.data["coins"] = 12
        game.data["items"] = self.items
        self.timer = game.every(0.5, self.tick)
        game.after(1.2, functools.partial(self.say, "later", x=3))
        game.after(1.2, functools.partial(shout, "hello"))
        game.after(1.2, lambda: print("never"))
        game.on("created", self.made)
        self.speed = 4.5
    def tick(self): self.count += 1; print("tick", self.count)
    def say(self, text, x): print(text, x)
    def patrol(self): return "patrol " + str(self.speed)
    def made(self, event): print("made", event.name)
    def on_load(self):
        s = self.shared
        assert self.count == 2 and self.friend == game.find("Friend") and self.friend.exists and not self.gone.exists
        assert self.light.intensity == 7 and self.first is self.items[0] is s["list"][0] and self.first.owner is self
        assert self.first.label() == "item sword" and s["self"] is s and s[5] == (1, "zwei", 2.5) and s[(1, 2)] == {3, 4}
        assert s["big"] == 2**80 and s["nan"] == float("inf") and s["pos"] == Vec3(1, 2, 3) and self.mood is Mood.ANGRY
        assert self.last.maxlen == 3 and list(self.last) == [1, 2, 3] and self.state() == "patrol 4.5"
        assert not hasattr(self, "lazy") and not hasattr(self, "_cache")
        assert game.data["coins"] == 12 and game.data["items"] is self.items
        assert self.friend.get_script().keeper is self
        assert [g.name for g in game.saved_games][:1] == ["Scripts"] and game.saved_games[0].time > 1
        print("loaded")
        game.spawn("Cube", (0, 50, 0), name="New")
        game.after(1.5, self.stop)
    def stop(self): game.cancel(self.timer); print("stopped")
)PY");
    const std::string friendly = write("friend.py", "from oryn import Script, game\nclass Friend(Script):\n    def start(self): self.keeper = game.find('Keeper').get_script()\n    def update(self, dt): self.t = game.time\n");
    Running            a;
    const entt::entity f = a.scene.addLight({0, 3, 0}), k = a.scene.addEmpty({});
    a.scene.name(f) = "Friend", a.scene.name(k) = "Keeper";
    a.scene.find<Light>(f)->intensity = 7.0f;
    a.scene.registry().emplace<Scripts>(f, Scripts{{{friendly, {}}}});
    a.scene.registry().emplace<Scripts>(k, Scripts{{{path, {{"speed", ScriptValue(3.0)}}}}});
    a.start();
    a.game->step(1.1f);
    CHECK(a.texts(Event::Type::Error).empty() && a.texts(Event::Type::Log) == std::vector<std::string>({"start", "made Cube", "tick 1", "tick 2"}));
    for (const std::string& t : a.texts(Event::Type::Error)) std::cerr << t << "\n";
    std::string problem;
    CHECK(a.game->saveGame("Scripts", problem));
    // Exactly what is left out is told: the lambda in self.lazy and the one of the timer.
    CHECK(problem.find("keeper.py: self.lazy") != std::string::npos && problem.find("this timer") != std::string::npos && std::count(problem.begin(), problem.end(), '\n') == 1);

    Running b;
    b.start();
    CHECK(b.game->loadGame("Scripts", problem) && problem.empty());
    b.game->step(2.0f);
    CHECK(b.texts(Event::Type::Error).empty());
    for (const std::string& t : b.texts(Event::Type::Error)) std::cerr << t << "\n";
    for (const auto& s : b.game->scripts()->status()) if (!s.error.empty()) std::cerr << s.details << "\n";
    const std::vector<std::string> expected{"loaded", "made New", "later 3", "shout hello", "tick 3", "tick 4", "tick 5", "stopped"};
    CHECK(b.texts(Event::Type::Log) == expected);
    if (b.texts(Event::Type::Log) != expected) for (const std::string& t : b.texts(Event::Type::Log)) std::cerr << "  " << t << "\n";

    // game.data goes along into another scene, without entities.
    std::string        message;
    Running            c;
    const std::string  one = write("one.py", R"PY(from oryn import Script, game
class One(Script):
    def start(self):
        game.data = {"score": 5, "who": self.entity, "deep": [1, {"a": 2}]}
        game.load_scene("two")
)PY"), two = write("two.py", R"PY(from oryn import Script, game
class Two(Script):
    def start(self):
        print(game.data)
        game.data["score"] += 1
        game.save_game("Quick")
        game.after(0.1, self.again)
    def again(self):
        if game.data["score"] < 8:
            game.data["score"] += 5
            assert game.load_game("Quick") and not game.load_game("Slow")
        print("again", game.data["score"])
    def on_load(self): print("on_load", game.data["score"]); game.data["score"] = 9
)PY");
    const entt::entity e = c.scene.addEmpty({});
    c.scene.registry().emplace<Scripts>(e, Scripts{{{two, {}}}});
    CHECK(saveScene(files::toUtf8(folder() / "two.scene"), c.scene.state(), c.camera, message));
    c.scene.find<Scripts>(e)->files[0].path = one;
    CHECK(saveScene(files::toUtf8(folder() / "one.scene"), c.scene.state(), c.camera, message));
    c.start(files::toUtf8(folder() / "one.scene"));
    c.game->step(1.0f);
    const std::vector<std::string> said{"{'score': 5, 'who': None, 'deep': [1, {'a': 2}]}", "again 11", "on_load 6", "again 9"};
    CHECK(c.texts(Event::Type::Error).empty() && c.texts(Event::Type::Log) == said && c.game->game().scene() == "two");
    if (c.texts(Event::Type::Log) != said) for (const Event& x : c.game->events()) std::cerr << "  " << x.text << "\n";
}

}  // namespace

void testJsonText();

void testSaves() {
    scripting::install();
    std::error_code ec;
    fs::remove_all(folder(), ec);
    const auto use = [] { Runtime::keepSaves(files::toUtf8(folder() / "games"), files::toUtf8(fs::temp_directory_path() / "vulkan_engine_tests")); };
    use();
    fs::create_directories(folder());
    testJsonText();
    testWorld();
    testMoving();
    testScripts();
    testFiles();
    Runtime::keepSaves("", "");
}

// How long it takes to save and load a large game: engine_tests benchSaves.
// The fast way to read JSON gives the same as nlohmann's own, and complains about the same.
void testJsonText() {
    const auto same = [](const std::string& text) {
        const auto read = [&](const auto& f) {
            try {
                return f().dump(-1, ' ', false, nlohmann::ordered_json::error_handler_t::replace);
            } catch (const std::exception& e) {
                return std::string("!") + e.what();
            }
        };
        const std::string a = read([&] { return nlohmann::ordered_json::parse(text); }), b = read([&] { return jsontext::parse<nlohmann::ordered_json>(text); });
        const std::string c = read([&] { return nlohmann::json::parse(text); }), d = read([&] { return jsontext::parse<nlohmann::json>(text); });
        if (a != b || c != d) std::cout << "differs: " << text.substr(0, 80) << "\n  " << a.substr(0, 200) << "\n  " << b.substr(0, 200) << "\n";
        return a == b && c == d && jsontext::valid(text) == nlohmann::json::accept(text);
    };
    std::string many = "{";
    for (int i = 0; i < 60; ++i) many += "\"k" + std::to_string(i % 40) + "\": " + std::to_string(i) + ", ";
    many += "\"end\": null}";
    for (const std::string& text : {std::string(R"({"b": 1, "a": [1, -2, 3.5, 1e3, -0.0, 0.1, 1e-7, 18446744073709551615, -9223372036854775808, 123456789012345678901234567890, true, false, null, ""]})"), std::string(R"({"a": 1, "b": {"a": 2}, "a": [3]})"),
                                    many, std::string("\"\\u00e9\\ud83d\\ude00\\n\\/ \xc3\xa9\""), std::string("  [ ]  "), std::string("{}"), std::string("7"), std::string(), std::string("{\"a\": }"), std::string("[1, 2,]"), std::string("{\"a\": 1} x"),
                                    std::string("\"\xff\""), std::string("[1e999]"), std::string("NaN"), std::string("\xef\xbb\xbf{\"bom\": 1}"), std::string("[\"a\0b\"]", 7), std::string(300, '[') + std::string(300, ']'), std::string(150, '[') + std::string(150, ']'), std::string("[") + std::string(1000, '[')}) {
        CHECK(same(text));
    }
    // What was packed is the same again, and damage is noticed.
    const auto packed = pack(many.data(), many.size());
    const auto again  = unpack(packed.data(), packed.size());
    CHECK(isPacked(packed.data(), packed.size()) && packed.size() < many.size() && std::string(again.begin(), again.end()) == many);
    for (const size_t cut : {size_t(5), packed.size() / 2, packed.size() - 1}) {
        bool told = false;
        try {
            unpack(packed.data(), cut);
        } catch (const std::exception&) {
            told = true;
        }
        CHECK(told);
    }
    Image picture{37, 21, {}, {}};
    for (int i = 0; i < 37 * 21 * 4; ++i) picture.rgba.push_back(static_cast<uint8_t>(i * 7 + i / 90));
    const auto png  = encodePng(picture);
    std::ofstream(folder() / "round.png", std::ios::binary).write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
    const Image back = loadImage(files::toUtf8(folder() / "round.png"));
    CHECK(back.width == 37 && back.height == 21 && back.rgba == picture.rgba);
}

void benchSaves() {
    Runtime::keepSaves(files::toUtf8(folder() / "games"), "");
    Running a;
    a.scene.addSun();
    for (int i = 0; i < 5000; ++i) {
        const entt::entity e = a.scene.add(PrimitiveType::Cube, {static_cast<float>(i % 70) * 2.0f, 0.5f + static_cast<float>(i % 3), static_cast<float>(i / 70) * 2.0f});
        a.scene.find<RigidBody>(e)->type = RigidBody::Type::Dynamic;
    }
    a.start();
    a.game->step(0.5f);
    std::string problem;
    const auto  time = [](const char* what, const auto& f) {
        const auto begin = std::chrono::steady_clock::now();
        f();
        std::cout << what << ": " << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begin).count() << " ms\n";
    };
    time("save 5000 bodies", [&] { a.game->saveGame("Bench", problem); });
    time("load 5000 bodies", [&] { a.game->loadGame("Bench", problem); });
    time("list", [&] { a.game->game().savedGames(); });
    float worst = 0.0f;
    for (int i = 0; i < 60; ++i) {
        const auto begin = std::chrono::steady_clock::now();
        a.game->game().spawn(PrimitiveType::Sphere, {0, 20.0f + static_cast<float>(i), 0});
        worst = std::max(worst, std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - begin).count());
    }
    std::cout << "create 60 more, the slowest: " << worst << " ms\n";
    std::cout << problem << fs::file_size(folder() / "games" / "Bench.save") / 1024 << " KB\n";
}
