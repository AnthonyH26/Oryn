// Several players in one game: characters that belong to them, what they do with their keys, functions that run elsewhere, and those who cheat.
#include "assets/Files.h"
#include "check.h"
#include "check/GameTest.h"
#include "network/Packet.h"
#include "network/Session.h"
#include "physics/PhysicsWorld.h"
#include "project/Project.h"
#include "runtime/Runtime.h"
#include "runtime/SharedWorld.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "script/Scripting.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <ranges>
#include <thread>

using network::Session;
using State = Session::State;
using namespace std::string_literals;

namespace {

constexpr float kFrame = 1.0f / 60.0f;

struct Game {
    Scene                    scene;
    Camera                   camera;
    RawInput                 keys{};
    std::unique_ptr<Runtime> runtime;

    explicit Game(const std::string& file) {
        SceneState  state;
        std::string message;
        CHECK(loadScene(file, state, camera, message));
        scene.load(std::move(state));
        runtime = std::make_unique<Runtime>(scene, camera, nullptr, file);
    }
    void         hold(InputSource key, bool down = true) { keys[static_cast<size_t>(key)] = down ? 1.0f : 0.0f; }
    oryn::Entity find(const std::string& name) const { return runtime->game().find(name); }
    int          said(const std::string& text) const {
        return static_cast<int>(std::ranges::count_if(runtime->events(), [&](const oryn::Event& e) { return e.text.find(text) != std::string::npos && (e.type == oryn::Event::Type::Log || e.type == oryn::Event::Type::Error); }));
    }
    void press(const std::string& button) const { CHECK(runtime->game().click(find(button))); }
};

// A server on which Ada plays, and Ben and Cleo. All in this program, over a real connection.
struct Party {
    std::vector<std::unique_ptr<Game>> games;
    int                                port = 0;

    Party(const std::string& scene, int players, bool dedicated = false) {
        for (int i = 0; i < players; ++i) games.push_back(std::make_unique<Game>(scene));
        std::string why;
        bool        hosts = false;
        for (port = 47310; port < 47410 && !hosts; ++port) hosts = a().runtime->host("Ada", dedicated, port, true, why);
        --port;
        CHECK(hosts);
        static const char* const kNames[] = {"Ada", "Ben", "Cleo"};
        for (int i = 1; i < players; ++i) {  // one after the other, so that the numbers are known
            CHECK(games[static_cast<size_t>(i)]->runtime->join("127.0.0.1:" + std::to_string(port), kNames[i], why));
            CHECK(play([&] { return games[static_cast<size_t>(i)]->runtime->session().state() == State::Joined; }));
        }
    }
    Game& a() const { return *games[0]; }
    Game& b() const { return *games[1]; }
    Game& c() const { return *games[2]; }
    // As fast as time passes: the network does not wait.
    bool play(const std::function<bool()>& done, float seconds = 12.0f) const {
        auto next = std::chrono::steady_clock::now();
        for (int i = 0; i < static_cast<int>(seconds / kFrame); ++i) {
            for (const auto& g : games) g->runtime->update(kFrame, g->keys);
            if (done()) return true;
            next = std::max(next + std::chrono::microseconds(16667), std::chrono::steady_clock::now() - std::chrono::milliseconds(50));  // messages take real time: no catching up at once
            std::this_thread::sleep_until(next);
        }
        return false;
    }
    void run(float seconds) const { play([] { return false; }, seconds); }
};

std::filesystem::path folder;
std::string           path(const char* name) { return files::normalized((folder / name).string()); }

float away(const oryn::Entity& a, const oryn::Entity& b) { return glm::distance(a.position(), b.position()); }

void writeGame(const char* suite) {
    folder = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / suite;  // the suites run at the same time
    std::filesystem::create_directories(folder);
    std::ofstream(folder / "rules.py", std::ios::binary) << R"(from oryn import Script, game, on_server
class Rules(Script):
    def hero(self, player):
        h = game.spawn("Cylinder", (player * 3, 1, 0), scale=(0.6, 1.8, 0.6), name=f"Hero {player}", rigid_body={"layer": "Player"}, player={}, network={"owner": player, "stays": player == 3},
                       scripts={"files": ["hero.py"]})
        game.spawn("Cube", (0, 0.8, 0), scale=0.2, name=f"Hat {player}", parent=h, particles={"active": False})
        game.spawn(None, (0, 3, 6), name=f"Eye {player}", parent=h, camera={"mode": "thirdPerson", "target": h})
    def on_connected(self, event):
        if game.network.is_server and event.player: self.hero(event.player)
    def on_player_join(self, event):
        if game.network.is_server: self.hero(event.player)
    @on_server(anybody=True)
    def vote(self, what): print("vote", what, "of", game.network.caller)
    def on_click(self, event):
        if event.name == "Vote": self.vote("yes")
        if event.name == "Hello": game.find("Hero 2").get_script().hello("from outside", at=game.find("Hero 2"))
        if event.name == "Private": game.find("Hero 2").get_script().private()
        if event.name == "Secret": game.find("Hero 2").get_script().whisper([1, (2, 3)])
        if event.name == "Break": game.find("Hero 2").get_script().broken()
        if event.name == "Chime": game.play_sound("chime.wav", loop=True, everybody=True)
        if event.name == "Remove": game.network.remove(3)
        if event.name == "Party": game.find("Hero 2").get_script().party(3)
)";
    std::ofstream(folder / "hero.py", std::ios::binary) << R"(from oryn import Script, game, on_server, on_everybody, on_owner
class Hero(Script):
    shared = ("shots",)
    shots = 0
    def update(self, dt):
        if self.entity.input.pressed("Fire"):
            self.shots += 1
            aim = self.entity.input.aim
            print(f"{self.entity.name} fires {aim.x:.2f} {aim.z:.2f}")
            self.party(self.shots)
            self.entity.children[0].burst(25)
            self.entity.children[0].material.color = (1, 0, 0)
    @on_server
    def hello(self, text, at=None): print("hello", text, at.name, "to", self.entity.name, "by", game.network.caller)
    def private(self): print("private")
    @on_server
    def broken(self): return 1 / 0
    @on_everybody
    def party(self, n):
        print("party", n, self.entity.mine)
        game.after(0.05, lambda: print("later", n))
    @on_owner
    def whisper(self, what): print("psst", what, self.entity.owner)
)";
    // A tenth of a second of silence.
    std::string wav = "RIFF\x34\x11\0\0WAVEfmt \x10\0\0\0\1\0\1\0\x22\x56\0\0\x44\xAC\0\0\2\0\x10\0data\x10\x11\0\0"s;
    std::ofstream(folder / "chime.wav", std::ios::binary) << wav + std::string(0x1110, '\0');
    for (const char* f : {"rules.py", "hero.py"}) scripting::forget(path(f));
    Scene      scene;
    const auto rules = scene.addEmpty(glm::vec3(0.0f));
    scene.name(rules) = "Rules";
    int shown = 0;
    scene.registry().emplace<Scripts>(rules).files = {{path("rules.py"), {}}};
    scene.environment.input.actions.push_back({"Fire", InputAction::Kind::Button, {{InputSource::F, {1, 0}}}});
    for (InputAction& i : scene.environment.input.actions) if (i.name == "Jump") i.bindings.push_back({InputSource::J, {1, 0}});  // Space works the buttons
    for (const char* button : {"Vote", "Hello", "Private", "Secret", "Break", "Party", "Chime", "Remove"}) {
        const entt::entity e = scene.addEmpty(glm::vec3(0.0f));
        scene.name(e)        = button;
        UiElement& ui        = scene.registry().emplace<UiElement>(e);
        ui.kind              = UiElement::Kind::Button;
        ui.text              = button;
        ui.offset            = {0.0f, (shown++ - 3) * 90.0f};
        scene.setParent(e, rules);
    }
    Camera      camera;
    std::string message;
    CHECK(saveScene(path("players.scene"), scene.state(), camera, message));
    Runtime::keepSaves("", files::normalized(folder.string()));
    Project::Multiplayer m;
    m.kind = Project::Multiplayer::Kind::Both;
    Runtime::keepMultiplayer(m, "Players");
}

// Everybody moves at once, and the server agrees.
void testOwn() {
    const Party p(path("players.scene"), 3);
    Game &      a = p.a(), &b = p.b(), &c = p.c();
    Session::pretend(50, 2.0f);  // 0.1 s there and back
    const bool ready = p.play([&] { return b.find("Eye 3").exists() && c.find("Eye 3").exists(); });
    if (!ready) for (const auto& g : p.games) for (const oryn::Event& e : g->runtime->events()) std::printf("%s\n", e.text.c_str());
    CHECK(ready);
    p.run(0.8f);
    CHECK(b.find("Hero 2").mine() && !b.find("Hero 1").mine() && !b.find("Hero 3").mine() && a.find("Hero 1").mine() && !a.find("Hero 2").mine() && b.find("Hat 2").owner() == 2);
    // Each one sees the game through their own camera.
    for (const auto& [g, n] : {std::pair(&a, "1"), std::pair(&b, "2"), std::pair(&c, "3")}) CHECK(g->scene.name(g->scene.findById(g->runtime->cameras().active())) == std::string("Eye ") + n);

    const auto x = [](const Game& g, const char* name) { return g.find(name).position(); };
    const glm::vec3 from = x(b, "Hero 2");
    b.hold(InputSource::W);
    p.run(0.1f);
    CHECK(from.z - x(b, "Hero 2").z > 0.15f && from.z - x(a, "Hero 2").z < 0.2f);  // the server doesn't even know yet
    float      last = x(b, "Hero 2").z, least = 1.0f, most = 0.0f;
    const auto watch = [&] {
        const float now = x(b, "Hero 2").z;
        least = std::min(least, last - now), most = std::max(most, last - now);
        last = now;
        return false;
    };
    p.play(watch, 1.5f);
    CHECK(least > 0.06f && most < 0.11f);  // 0.083 in each frame, as if alone
    CHECK(x(a, "Hero 2").z < -5.0f && x(c, "Hero 2").z < -4.5f && x(a, "Hero 1").z > -0.1f && x(a, "Hero 3").z > -0.1f);
    b.hold(InputSource::W, false);
    p.run(0.6f);
    CHECK(away(a.find("Hero 2"), b.find("Hero 2")) < 0.02f && away(c.find("Hero 2"), b.find("Hero 2")) < 0.03f);
    CHECK(b.runtime->sharedWorld()->corrections() < 8);

    // A short press is a whole jump.
    float height = 0.0f, there = 0.0f;
    b.hold(InputSource::J);
    p.run(0.03f);
    b.hold(InputSource::J, false);
    p.play([&] { height = std::max(height, x(b, "Hero 2").y), there = std::max(there, x(a, "Hero 2").y); return false; }, 1.2f);
    CHECK(height > 1.9f && std::abs(height - there) < 0.05f && away(a.find("Hero 2"), b.find("Hero 2")) < 0.02f);

    // What the server does to a character counts, and what its player only claims does not.
    a.find("Hero 2").setPosition({20, 1, 5});
    CHECK(p.play([&] { return away(a.find("Hero 2"), b.find("Hero 2")) < 0.05f && x(b, "Hero 2").x > 19.0f; }, 1.0f));
    b.find("Hero 2").setPosition({-50, 1, 5});
    p.run(0.5f);
    CHECK(x(a, "Hero 2").x > 19.0f && x(b, "Hero 2").x > 19.0f);
    a.find("Hero 2").setVelocity({0, 6, 0});
    height = 0.0f;
    p.play([&] { height = std::max(height, x(b, "Hero 2").y); return false; }, 1.0f);
    CHECK(height > 2.3f);

    // Keys reach the scripts on the server, which tell everybody.
    b.hold(InputSource::F);
    CHECK(p.play([&] { return b.said("party 1 True") == 1 && c.said("party 1 False") == 1 && a.said("Hero 2 fires 0.00 -1.00") == 1 && a.said("party 1 False") == 1; }, 2.0f));
    CHECK(p.play([&] { return b.said("later 1") == 1 && c.runtime->particles().alive() > 0; }, 1.0f));  // although the script sleeps there
    p.run(0.3f);
    CHECK(a.said("Hero 2 fires") == 1 && a.said("Hero 1 fires") == 0 && b.said("Hero 2 fires") == 0);
    b.hold(InputSource::F, false);
    CHECK(p.play([&] { const auto s = c.find("Hat 2").get<Surface>(); return s && s->color.r == 1.0f && s->color.g == 0.0f; }, 1.0f));  // beneath what is shared
    a.find("Hat 2").setLocalTransform({{0, 2, 0}, {0, 45, 0}, glm::vec3(0.2f)});
    CHECK(p.play([&] { return std::abs(c.find("Hat 2").localTransform().position.y - 2.0f) < 0.01f && std::abs(b.find("Hat 2").localTransform().position.y - 2.0f) < 0.01f; }, 1.0f));
    a.find("Hat 2").destroy();
    CHECK(p.play([&] { return !b.find("Hat 2").exists() && !c.find("Hat 2").exists(); }, 1.0f) && b.find("Hero 2").exists());

    // Who goes takes along what belongs to them, unless it is to stay.
    c.runtime->leave();
    CHECK(p.play([&] { return b.find("Hero 3").exists() && b.find("Hero 3").owner() == 0 && a.find("Hero 3").owner() == 0; }, 1.0f));
    CHECK(!c.find("Hero 1").exists() && !c.find("Hero 3").exists());
    b.runtime->leave();
    CHECK(p.play([&] { return !a.find("Hero 2").exists() && !a.find("Eye 2").exists(); }, 1.0f) && a.find("Hero 1").exists());
    Session::pretend(0, 0.0f);
}

// Functions of scripts on other computers.
void testCalls() {
    const Party p(path("players.scene"), 3);
    Game &      a = p.a(), &b = p.b(), &c = p.c();
    CHECK(p.play([&] { return b.find("Eye 3").exists() && c.find("Eye 3").exists(); }));
    b.press("Vote"), a.press("Vote");
    CHECK(p.play([&] { return a.said("vote yes of 2") == 1 && a.said("vote yes of 0") == 1; }, 2.0f) && b.said("vote") == 0);
    b.press("Hello"), c.press("Hello");
    CHECK(p.play([&] { return a.said("hello from outside Hero 2 to Hero 2 by 2") == 1 && c.said("Only the server can call hello()") == 1; }, 2.0f));
    a.press("Secret"), b.press("Secret");
    CHECK(p.play([&] { return b.said("psst [1, (2, 3)] 2") == 2; }, 2.0f) && a.said("psst") == 0 && c.said("psst") == 0);
    c.press("Party");
    CHECK(p.play([&] { return c.said("Only the server can call party()") == 1; }, 1.0f) && a.said("party") == 0);
    // A mistake that a player can cause does not stop the script.
    b.press("Break");
    CHECK(p.play([&] { return a.said("ZeroDivisionError") == 1; }, 2.0f));
    b.press("Hello");
    CHECK(p.play([&] { return a.said("hello from outside") == 2; }, 2.0f));
    a.press("Chime");
    CHECK(p.play([&] { return a.runtime->audio().count() == 1 && b.runtime->audio().count() == 1 && c.runtime->audio().count() == 1; }, 1.0f));
    a.press("Remove");
    CHECK(p.play([&] { return c.runtime->session().state() == State::Off && a.runtime->session().players().size() == 2; }, 1.0f));
    CHECK(b.runtime->session().state() == State::Joined);
}

// Only the server changes the ground, and the others see it, also those who join afterwards.
void testGround() {
    std::ofstream(folder / "digger.py", std::ios::binary) << R"(from oryn import Script, game
class Digger(Script):
    def start(self):
        game.after(0.2, self.dig)
    def dig(self):
        self.entity.shape_ground("raise", at=(10, 10), radius=6, strength=-3)
        self.entity.shape_ground("paint", at=(10, 10), radius=6, layer="Earth", falloff=0)
        game.log(f"dug {self.entity.ground_height((10, 0, 10)):.1f} {self.entity.ground_layer((10, 0, 10))}")
)";
    Scene              scene;
    Camera             camera;
    std::string        message;
    const entt::entity land = scene.addTerrain({});
    scene.name(land)        = "Land";
    scene.registry().emplace<NetworkObject>(land);  // so that its script only runs on the server
    scene.registry().emplace<Scripts>(land).files.push_back({path("digger.py")});
    CHECK(saveScene(path("ground.scene"), scene.state(), camera, message));
    const Party p(path("ground.scene"), 2);
    const auto  height = [](const Game& g) { return g.find("Land").get<Terrain>()->ground->heightAt({10.0f, 10.0f}); };
    CHECK(p.play([&] { return std::abs(height(p.b()) + 3.0f) < 0.01f; }, 3.0f) && height(p.a()) == height(p.b()));
    CHECK(p.a().said("dug -3.0 Earth") == 1 && p.b().said("dug") == 0);
    p.a().find("Land").shapeGround(R"({"op": "raise", "at": [10, 10], "radius": 4, "strength": 1})", "", true);
    Game        late(path("ground.scene"));
    std::string why;
    CHECK(late.runtime->join("127.0.0.1:" + std::to_string(p.port), "Dora", why));
    CHECK(p.play([&] { late.runtime->update(kFrame, late.keys); return std::abs(height(late) + 2.0f) < 0.01f && height(p.b()) == height(late); }, 3.0f));
    p.run(0.3f);
    CHECK(height(p.a()) == height(late) && late.find("Land").get<Terrain>()->ground->weightsAt({10.0f, 10.0f})[2] == 255);
}

// A platform that carries somebody, who sees it later than the server does. And something to bump into.
// What is far away comes less often, but still moves evenly, and ends at the right place.
void testDistance() {
    Party p(path("players.scene"), 2);
    Game &a = p.a(), &b = p.b();
    CHECK(p.play([&] { return b.find("Hero 2").exists(); }));
    const float far[] = {20.0f, 100.0f, 400.0f};
    for (int i = 0; i < 3; ++i) {
        EntityData d;
        d.name               = "Thing " + std::to_string(i);
        d.transform.position = {0, 5, -far[i]};
        d.get<MeshRenderer>().emplace();
        d.get<NetworkObject>().emplace();
        a.runtime->game().spawn(d);
    }
    CHECK(p.play([&] { return b.find("Thing 2").exists(); }));
    float at = 0.0f, last[3] = {}, least[3] = {1e9f, 1e9f, 1e9f}, most[3] = {}, late[3] = {};
    int   frame = 0;
    p.play([&] {
        at += 6.0f * kFrame;
        for (int i = 0; i < 3; ++i) {
            const float x = b.find("Thing " + std::to_string(i)).position().x;
            if (++frame > 3 * 90) least[i] = std::min(least[i], x - last[i]), most[i] = std::max(most[i], x - last[i]), late[i] = std::max(late[i], at - x);
            last[i] = x;
            a.find("Thing " + std::to_string(i)).setPosition({at, 5, -far[i]});
        }
        return false;
    }, 4.0f);
    for (int i = 0; i < 3; ++i) std::cout << "  " << far[i] << " m away: " << least[i] << " to " << most[i] << " m in each frame, at most " << late[i] / 6.0f << " s late\n";
    for (int i = 0; i < 3; ++i) CHECK(least[i] > 0.02f && most[i] < 0.25f && late[i] < 6.0f * (i == 2 ? 0.6f : 0.45f));
    CHECK(late[2] > late[0] + 0.3f);  // it does come less often
    p.run(1.2f);
    for (int i = 0; i < 3; ++i) CHECK(std::abs(b.find("Thing " + std::to_string(i)).position().x - at) < 0.01f);
}

void testPlatform() {
    Party p(path("players.scene"), 2);
    Game &a = p.a(), &b = p.b();
    CHECK(p.play([&] { return b.find("Hero 2").exists(); }));
    EntityData d;
    d.name                      = "Platform";
    d.transform.position        = {6, 0.5f, 0};
    d.transform.scale           = {4, 0.4f, 4};
    d.get<MeshRenderer>().emplace();
    d.get<RigidBody>().emplace(RigidBody{.type = RigidBody::Type::Dynamic, .mass = 2000.0f});
    d.get<Joint>().emplace(Joint{.type = Joint::Type::Slider, .axis = {1, 0, 0}, .motor = Joint::Motor::Speed, .speed = 2.0f, .force = 1e6f});
    d.get<NetworkObject>().emplace();
    a.find("Hero 2").setPosition({6, 1.8f, 0});
    a.runtime->game().spawn(d);
    Session::pretend(40, 0.0f);
    p.run(1.0f);
    const auto on = [](const Game& g) { return g.find("Hero 2").position() - g.find("Platform").position(); };
    int agree = 0;  // frames in a row
    CHECK(p.play([&] { return (agree = a.find("Platform").position().x > 7.0f && glm::distance(on(a), on(b)) < 0.1f ? agree + 1 : 0) == 15; }, 2.0f));
    const uint32_t before = b.runtime->sharedWorld()->corrections();
    b.hold(InputSource::W);
    p.run(0.25f);
    b.hold(InputSource::W, false);
    p.run(0.8f);
    CHECK(on(a).z < -0.8f && glm::distance(on(a), on(b)) < 0.12f && b.find("Hero 2").grounded());
    CHECK(b.runtime->sharedWorld()->corrections() - before < 3);
    Session::pretend(0, 0.0f);
}

// Whoever knows the messages, but not the rules.
void testCheats() {
    Party       p(path("players.scene"), 2, true);
    Game &      a = p.a(), &b = p.b();
    std::string why;
    CHECK(p.play([&] { return b.find("Hero 1").exists(); }));
    Session              mallory;
    std::vector<uint8_t> epoch;
    const network::Rules rules{"Players", Project::Multiplayer{}.version, 8};
    const auto           enter = [&] {
        CHECK(mallory.join(rules, "Mallory", "127.0.0.1", p.port, why));
        CHECK(p.play([&] {
            for (const auto& h : mallory.update()) if (h.kind == Session::Happened::Kind::State && h.text.size() > 5) epoch.assign(h.text.begin() + 1, h.text.begin() + 5);
            return mallory.state() == State::Joined && !epoch.empty();
        }));
    };
    enter();
    const std::string hero = "Hero " + std::to_string(mallory.me());
    CHECK(p.play([&] { return a.find(hero).exists() && a.find(hero).grounded(); }, 2.0f));
    // Ten times as many steps as time has passed.
    const glm::vec3 from   = a.find(hero).position();
    uint32_t        number = 1;
    const auto      steps  = [&](int count) {
        network::Writer w;
        w << uint8_t(0);
        w.append(epoch);
        w << number << static_cast<uint8_t>(count);
        for (int i = 0; i < count; ++i, ++number) w << uint8_t(0) << int16_t(32767) << int16_t(32767) << int16_t(0) << int16_t(0) << int16_t(32767) << uint8_t(0);
        mallory.sendState(0, true, w.bytes());
    };
    p.play([&] { steps(5), steps(5), mallory.update(); return false; }, 1.0f);
    const float far = glm::distance(a.find(hero).position(), from);
    CHECK(far > 3.5f && far < 8.0f && mallory.state() == State::Joined);  // 5 m/s, also diagonally, and at most half a second in advance

    // Calls of what is not theirs to call, or not even there; then only noise. The game goes on for the others.
    const auto call = [&](uint32_t entity, uint8_t script, const std::string& function, const std::string& arguments) {
        network::Writer w;
        w << uint8_t(1);
        w.append(epoch);
        w << entity << script << function << arguments;
        mallory.sendState(0, false, w.bytes());
    };
    const std::string none = R"({"$tuple":[{"$tuple":[]},{"$dict":[]}]})";
    for (uint32_t e : {0u, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 0x80000001u, 0x80000002u, 0x800000FFu, 0xFFFFFFFFu}) {
        for (const char* f : {"private", "update", "__init__", "__class__", "party", "whisper", "broken", "hello", "", "a.b", "entity", "vote"}) for (const std::string& j : {none, std::string("{}"), std::string("[1"), std::string("5")}) call(e, uint8_t(e % 3), f, j);
    }
    p.play([&] { mallory.update(); return false; }, 0.5f);
    CHECK(a.said("private") == 0 && a.said("party") == 0 && a.said("psst") == 0 && mallory.state() == State::Joined);
    CHECK(a.said("ZeroDivisionError") <= 1);  // only of what belongs to them
    std::mt19937 random(3);
    int          thrown = 0;
    for (int i = 0; i < 60; ++i) {
        network::Writer w;
        w << static_cast<uint8_t>(random() % 3);
        if (random() % 2) w.append(epoch);
        for (uint32_t n = random() % 40; n > 0; --n) w << static_cast<uint8_t>(random() % 4 ? random() % 8 : random());
        if (mallory.state() == State::Off) ++thrown, enter();
        mallory.sendState(0, i % 2 == 0, w.bytes());
        p.play([&] { mallory.update(); return false; }, 0.034f);
    }
    CHECK(thrown > 5 && b.runtime->session().state() == State::Joined);
    mallory.leave();
    b.hold(InputSource::W);
    const float z = a.find("Hero 1").position().z;
    p.run(0.5f);
    CHECK(z - a.find("Hero 1").position().z > 1.0f);
    CHECK(p.play([&] { 
        for (const auto& [e, n] : a.scene.registry().view<NetworkObject>().each()) if (n.owner > 1) return false;
        return a.scene.registry().view<PlayerController>().size() == 2;  // that of the third player is to stay
    }, 2.0f));
}

// Tests of games with several players, as people and agents write them.
void testParty() {
    Project project;
    project.folder           = files::normalized(folder.string());
    project.name             = "Players";
    project.multiplayer.kind = Project::Multiplayer::Kind::PeerToPeer;
    std::filesystem::create_directories(folder / "tests");
    const auto test = [&](const std::string& extra, const std::string& steps) {
        std::ofstream(folder / "tests" / "Party.test", std::ios::binary) << R"({"scene": "players.scene", )" << extra << R"("steps": [)" << steps << "]}";
        return gametest::run(project, {"tests/Party.test"})[0];
    };
    const std::string both = R"("players": ["Ben", "Cleo"], "delay": 40, "loss": 1, )";
    auto              r    = test(both, R"(
        {"player": "Cleo", "until": {"entity": "Eye 2", "exists": true}, "seconds": 3},
        {"player": "Ben", "hold": {"Move": [0, 1]}},
        {"player": "Cleo", "hold": {"Fire": true}, "seconds": 1},
        {"player": "Ben", "hold": {}},
        {"until": {"event": "log", "text": "Hero 3 fires"}, "seconds": 1},
        {"expect": {"entity": "Hero 2", "property": "position", "atMost": [7, 2, -3]}},
        {"expect": {"entity": "Hero 1", "property": "network.owner", "is": 1}},
        {"player": "Cleo", "expect": {"entity": "Hero 2", "property": "position", "atMost": [7, 2, -3]}},
        {"player": "Ben", "expect": {"event": "log", "text": "party 1 False"}},
        {"player": "Ben", "click": "Vote"},
        {"until": {"event": "log", "text": "vote yes of 2"}, "seconds": 1})");
    if (!r.problem.empty() || r.gameSeconds <= 1.5f || r.seconds >= 15.0f || r.log.size() <= 3) std::printf("problem \"%s\", %.2f s in the game, %.2f s, %zu lines\n", r.problem.c_str(), r.gameSeconds, r.seconds, r.log.size());
    CHECK(r.problem.empty() && r.gameSeconds > 1.5f && r.seconds < 15.0f && r.log.size() > 3);
    r = test(both, R"({"player": "Ben", "expect": {"entity": "Nobody", "exists": true}})");
    CHECK(r.step == 1 && r.problem.find("for Ben, ") != std::string::npos);
    r = test(both, R"({"player": "Dora", "seconds": 1})");
    CHECK(r.problem.find("\"player\"") != std::string::npos);
    r = test("", R"({"hold": {"Move": [0, 1]}})");
    CHECK(r.problem.find("seconds") != std::string::npos);
    project.multiplayer.kind = Project::Multiplayer::Kind::Off;
    r = test(both, R"({"seconds": 1})");
    CHECK(r.problem.find("Multiplayer is off") != std::string::npos);
}

// Everybody has the areas around themselves, and the server those around all players.
void testAreasTogether() {
    {
        SceneState  state;
        Camera      camera;
        std::string message;
        CHECK(loadScene(path("players.scene"), state, camera, message));
        Scene s;
        s.load(std::move(state));
        const auto place = [&](const char* name, float x, bool shared) {
            const entt::entity e = s.addEmpty({x, 0, 0}), post = s.add(PrimitiveType::Cube, {x, 0.5f, -6});
            s.name(e) = name;
            s.name(post) = std::string(name) + " Post";
            s.registry().get<RigidBody>(post).type = RigidBody::Type::Static;
            s.registry().emplace<Area>(e, Area{80.0f});
            s.setParent(post, e);
            if (shared) s.registry().emplace<NetworkObject>(post);
        };
        place("Here", 0, false), place("There", 400, false), place("Shared", -400, true);
        CHECK(saveScene(path("areas.scene"), s.state(), camera, message));
    }
    const Party p(path("areas.scene"), 2);
    Game &      a = p.a(), &b = p.b();
    CHECK(p.play([&] { return b.find("Eye 2").exists() && a.find("Eye 2").exists(); }));
    p.run(0.3f);
    for (const Game* g : {&a, &b}) CHECK(g->find("Here Post").exists() && !g->find("There Post").exists() && g->find("Shared Post").exists());
    // Ben goes there. The server needs to have it as well, as Ben collides with what is in it.
    a.find("Hero 2").setPosition({400, 1, 0});
    CHECK(p.play([&] { return a.find("There Post").exists() && b.find("There Post").exists(); }));
    p.run(0.3f);
    CHECK(a.find("Here Post").exists() && glm::distance(b.find("Hero 2").position(), glm::vec3(400, 1, 0)) < 1.0f);
    b.hold(InputSource::W);  // against the post
    p.run(2.0f);
    CHECK(b.find("Hero 2").position().z > -5.5f && b.find("Hero 2").position().z < -4.0f && away(a.find("Hero 2"), b.find("Hero 2")) < 0.1f);
    b.hold(InputSource::W, false);
    // Ben leaves, and nobody needs it any more.
    b.runtime->leave();
    CHECK(p.play([&] { return !a.find("There Post").exists(); }) && a.find("Here Post").exists() && a.find("Shared Post").exists());
}

}  // namespace

void testMultiplayerTools(const std::string& scene);  // agent_tests.cpp

// How long a server takes for many shared things, and what shaping the ground costs while playing.
void benchPlayers() {
    scripting::install();
    writeGame("bench");
    std::ofstream(folder / "thing.py", std::ios::binary) << "from oryn import Script\nclass Thing(Script):\n    shared = ('health', 'name')\n    health = 100\n    name = 'x'\n";
    const auto spent = [](const Game& g, int frames, const std::function<void(int)>& before) {
        double sum = 0.0, worst = 0.0;
        for (int i = 0; i < frames; ++i) {
            before(i);
            const auto start = std::chrono::steady_clock::now();
            g.runtime->update(kFrame, g.keys);
            const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
            sum += ms, worst = std::max(worst, ms);
        }
        std::cout << sum / frames << " ms per frame, at worst " << worst << " ms";
    };
    Camera      camera;
    std::string message;
    for (const bool scripts : {false, true}) {
        Scene scene;
        for (int i = 0; i < 1000; ++i) {
            const entt::entity e = scene.add(PrimitiveType::Cube, {static_cast<float>(i % 40) * 3.0f, 0.5f, static_cast<float>(i / 40) * 3.0f});
            scene.name(e) = "Thing " + std::to_string(i);
            scene.registry().emplace<NetworkObject>(e);
            if (scripts) scene.registry().emplace<Scripts>(e).files = {{path("thing.py"), {}}};
        }
        CHECK(saveScene(path("many.scene"), scene.state(), camera, message));
        const Party p(path("many.scene"), 2);
        p.run(1.0f);
        std::vector<oryn::Entity> things;
        for (int i = 0; i < 1000; ++i) things.push_back(p.a().find("Thing " + std::to_string(i)));
        const auto measure = [&](const char* what, const std::function<void(int)>& before) {
            std::cout << "1000 shared things" << (scripts ? " with scripts, " : ", ") << what << ": the server takes ";
            spent(p.a(), 120, [&](int i) { p.b().runtime->update(kFrame, p.b().keys); before(i); });
            std::cout << "\n";
        };
        measure("nothing happens", [](int) {});
        measure("all move", [&](int i) { for (size_t k = 0; k < things.size(); ++k) things[k].setPosition({static_cast<float>(k % 40) * 3.0f, 0.5f + 0.01f * static_cast<float>(i), static_cast<float>(k / 40) * 3.0f}); });
        measure("a tenth change colour", [&](int i) { for (size_t k = static_cast<size_t>(i % 10); k < things.size(); k += 10) things[k].set(Surface{.roughness = 0.001f * static_cast<float>(i)}); });
    }
    for (const bool walks : {false, true}) {
        Scene              scene;
        const entt::entity land = scene.addTerrain({});
        scene.name(land)        = "Land";
        Terrain& t              = *scene.registry().try_get<Terrain>(land);
        t.ground                = terrain::flat(12, 1.0f);
        TerrainPlant tree;
        tree.setKind(TerrainPlant::Kind::Conifer);
        t.plants = {tree};
        if (walks) {
            const entt::entity e = scene.addPlayer({0, 1, 0});
            scene.registry().emplace<Navigator>(e);
        }
        CHECK(saveScene(path("land.scene"), scene.state(), camera, message));
        const Game g(path("land.scene"));
        for (int i = 0; i < 30; ++i) g.runtime->update(kFrame, g.keys);
        double shaping = 0.0;
        std::cout << "768 m of ground with trees" << (walks ? " and somebody who finds the way" : "") << ", shaped in every tenth frame: ";
        spent(g, 100, [&](int i) {
            if (i % 10) return;
            const auto start = std::chrono::steady_clock::now();
            g.find("Land").shapeGround(R"({"op": "raise", "at": [10, 10], "radius": 4, "strength": 0.2})", "", false);
            shaping = std::max(shaping, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        });
        std::cout << "; the change itself at worst " << shaping << " ms\n";
    }
    Runtime::keepSaves("", "");
    Runtime::keepMultiplayer({}, "");
}

void testPlayers(const char* suite) {
    scripting::install();
    writeGame(suite);
    const std::string s = suite;
    if (s == "players") testOwn();
    if (s == "calls") testCalls(), testDistance(), testPlatform(), testGround();
    if (s == "cheats") testCheats(), testAreasTogether();
    if (s == "party") testMultiplayerTools(path("players.scene")), testParty();
    Runtime::keepSaves("", "");
    Runtime::keepMultiplayer({}, "");
}
