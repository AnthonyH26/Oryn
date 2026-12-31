// Playing together: hosting, joining, leaving, who may not join, bad connections, and messages that nobody should trust.
#include "network/Session.h"

#include "animation/Animation.h"
#include "assets/Files.h"
#include "check.h"
#include "network/Packet.h"
#include "runtime/Runtime.h"
#include "physics/PhysicsWorld.h"
#include "render/MeshLibrary.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "script/Scripting.h"

#include <steam/isteamnetworkingutils.h>
#include <steam/steamnetworkingsockets.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
#include <ranges>
#include <thread>

using network::Session;
using Kind  = Session::Happened::Kind;
using State = Session::State;

namespace {

const network::Rules kRules{"Test game", "1.0", 3};
int                  port = 0;  // one that is free

struct Computer {
    Session                        session;
    std::vector<Session::Happened> happened;

    int count(Kind kind) const {
        return static_cast<int>(std::count_if(happened.begin(), happened.end(), [&](const auto& h) { return h.kind == kind; }));
    }
    std::string reason() const { return happened.empty() || happened.back().kind != Kind::Disconnected ? "still there" : happened.back().text; }
    bool        join(const char* name, const network::Rules& rules = kRules) {
        std::string why;
        return session.join(rules, name, "127.0.0.1", port, why);
    }
    std::string names() const {
        std::string all;
        for (const network::Player& p : session.players()) all += p.name + ";";
        return all;
    }
};

// Until it is true, or for some seconds. With a real connection, nothing happens at once.
bool wait(const std::vector<Computer*>& computers, const std::function<bool()>& done, double seconds = 8.0) {
    const auto start = std::chrono::steady_clock::now();
    for (;;) {
        for (Computer* c : computers) for (auto& h : c->session.update()) c->happened.push_back(std::move(h));
        if (done()) return true;
        if (std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() > seconds) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
}

bool host(Computer& c, bool dedicated = false, const network::Rules& rules = kRules) {
    std::string why;
    for (port = 47110; port < 47210; ++port) if (c.session.host(rules, "Ada", dedicated, port, true, why)) return true;
    return false;
}

void testNames() {
    using network::cleanName;
    CHECK(cleanName("  Ada \n") == "Ada" && cleanName("\x01\x7f") == "" && cleanName("Zo\xC3\xAB") == "Zo\xC3\xAB");
    CHECK(cleanName("a\xFF\xC3") == "a" && cleanName("\xED\xA0\x80x") == "x" && cleanName("\xC0\xAFx") == "x");
    CHECK(cleanName(std::string(500, 'a')).size() == 64 && cleanName(std::string(63, 'a') + "\xC3\xAB").size() == 63);
}

void testPackets() {
    network::Writer w;
    w << uint32_t(7) << std::string("abc") << 1.5f << true;
    network::Reader r(w.bytes().data(), w.bytes().size());
    CHECK(r.read<uint32_t>() == 7 && r.text(10) == "abc" && r.read<float>() == 1.5f && !r.finished() && r.read<bool>() && r.finished());
    CHECK(r.read<uint32_t>() == 0 && !r.ok() && !r.finished());
    network::Reader tooLong(w.bytes().data() + 4, w.bytes().size() - 4);
    CHECK(tooLong.text(2).empty() && !tooLong.ok());
    for (size_t n = 0; n < w.bytes().size(); ++n) {  // cut off anywhere
        network::Reader cut(w.bytes().data(), n);
        cut.read<uint32_t>(), cut.text(10), cut.read<float>(), cut.read<bool>();
        CHECK(!cut.ok());
    }
    network::Writer huge;
    huge << uint32_t(0xFFFFFFFF);
    network::Reader lie(huge.bytes().data(), huge.bytes().size());
    CHECK(lie.text(SIZE_MAX).empty() && !lie.ok());
}

void testTogether() {
    std::string why;
    Computer    a, b, c, d;
    CHECK(a.session.state() == State::Off && a.session.update().empty());
    CHECK(host(a) && a.session.server() && a.session.me() == 1 && a.session.port() == port);
    CHECK(!a.session.host(kRules, "x", false, port + 1, true, why) && !why.empty());
    Computer second;
    CHECK(!second.session.host(kRules, "x", false, port, true, why) && why.find(std::to_string(port)) != std::string::npos && second.session.state() == State::Off);

    CHECK(b.join("Ben") && b.session.state() == State::Joining && b.session.me() == 0);
    CHECK(wait({&a, &b}, [&] { return b.session.state() == State::Joined && a.count(Kind::PlayerJoined) == 1; }));
    CHECK(b.session.me() == 2 && b.names() == "Ada;Ben;" && a.names() == "Ada;Ben;" && b.count(Kind::Connected) == 1 && !b.session.server());
    CHECK(c.join("Ben"));  // the same name, and one who is there hears of it
    CHECK(wait({&a, &b, &c}, [&] { return c.session.state() == State::Joined && b.count(Kind::PlayerJoined) == 1; }));
    CHECK(c.names() == "Ada;Ben;Ben 2;" && b.names() == c.names() && a.names() == c.names());
    CHECK(wait({&a, &b, &c}, [&] { return a.session.players()[1].ping >= 0; }));

    CHECK(d.join("Dora") && wait({&a, &b, &c, &d}, [&] { return d.session.state() == State::Off; }) && d.reason() == "The game is full");
    b.session.leave();
    CHECK(b.session.state() == State::Off && b.session.players().empty());
    CHECK(wait({&a, &b, &c}, [&] { return c.count(Kind::PlayerLeft) == 1 && a.count(Kind::PlayerLeft) == 1; }) && b.reason().empty() && c.names() == "Ada;Ben 2;");
    b.session.setOpen(false);  // only the server can
    CHECK(b.session.open());
    a.session.setOpen(false);
    CHECK(d.join("") && wait({&a, &c, &d}, [&] { return d.session.state() == State::Off; }) && d.reason().find("nobody in") != std::string::npos && c.session.state() == State::Joined);
    a.session.setOpen(true);
    CHECK(d.join("") && wait({&a, &c, &d}, [&] { return d.session.state() == State::Joined; }) && d.session.me() == 4 && d.names() == "Ada;Ben 2;Player 4;");
    a.session.leave();
    CHECK(wait({&a, &c, &d}, [&] { return c.session.state() == State::Off && d.session.state() == State::Off; }) && c.reason() == "The server has ended the game" && a.reason().empty());
    CHECK(host(a) && a.session.players().size() == 1 && a.session.open());  // and again
}

void testRefused() {
    std::string why;
    Computer    server, x;
    CHECK(host(server, true) && server.session.dedicated() && server.session.me() == 0 && server.session.players().empty());
    network::Rules other = kRules;
    other.version        = "2.0";
    CHECK(x.join("x", other) && wait({&server, &x}, [&] { return x.session.state() == State::Off; }) && x.reason() == "The server has another version of the game");
    other = {"Another", "1.0", 3};
    CHECK(x.join("x", other) && wait({&server, &x}, [&] { return x.session.state() == State::Off; }) && x.reason() == "This is another game");
    CHECK(server.happened.size() == 1);  // only that it hosts
    for (const char* bad : {"", ":5", "a:b", "1.2.3.4:0", "1.2.3.4:99999", "[::1", "[::1]x", "x:80 "}) CHECK(!x.session.join(kRules, "x", bad, port, why) && !why.empty() && x.session.state() == State::Off);
    // By name, and leaving while it is looked up.
    CHECK(x.session.join(kRules, "x", "localhost:" + std::to_string(port), 1, why) && wait({&server, &x}, [&] { return x.session.state() == State::Joined; }));
    x.session.leave();
    CHECK(x.session.join(kRules, "x", "localhost", port, why));
    x.session.leave();
    CHECK(x.session.join(kRules, "x", "no-such-computer.invalid", port, why) && wait({&x}, [&] { return x.session.state() == State::Off; }, 15.0) && x.reason() == "There is no computer with this name");
}

void testBadConnection() {
    Computer a, b;
    CHECK(host(a));
    Session::pretend(80, 20.0f);
    CHECK(b.join("Ben") && wait({&a, &b}, [&] { return b.session.state() == State::Joined && !b.session.players().empty() && b.session.players().back().ping > 100; }, 20.0));
    Session::pretend(0, 0.0f);
}

void testMessages() {
    std::string why;
    Computer    a, b, c;
    CHECK(a.session.send(0, false, "x", "1", why));  // to nobody
    CHECK(host(a) && b.join("Ben") && c.join("Cleo") && wait({&a, &b, &c}, [&] { return b.session.state() == State::Joined && c.session.state() == State::Joined; }));
    const auto got = [](const Computer& x, const std::string& name, const std::string& text, uint32_t from) {
        return std::count_if(x.happened.begin(), x.happened.end(), [&](const auto& h) { return h.kind == Kind::Message && h.name == name && h.text == text && h.player == from; });
    };
    const std::string large(network::kMessageBytes, 'x');
    CHECK(b.session.send(0, false, "hello", "1", why) && b.session.send(0, false, "large", large, why) && a.session.send(0, false, "all", "2", why) && a.session.send(b.session.me(), true, "you", "3", why));
    CHECK(wait({&a, &b, &c}, [&] { return got(a, "large", large, b.session.me()) == 1 && got(b, "you", "3", 0) == 1 && got(c, "all", "2", 0) == 1 && got(b, "all", "2", 0) == 1; }));
    CHECK(got(a, "hello", "1", b.session.me()) == 1 && got(c, "you", "3", 0) == 0 && got(c, "hello", "1", 0) == 0);
    CHECK(!b.session.send(c.session.me(), false, "x", "1", why) && !a.session.send(0, false, "", "1", why) && !a.session.send(0, false, "a\n", "1", why) && !a.session.send(0, false, "x", large + "x", why));
    // In order, also over a bad connection. Then far too many.
    Session::pretend(20, 5.0f);
    for (int i = 0; i < 300; ++i) b.session.send(0, false, "n", std::to_string(i), why);
    const auto numbers = [&] { std::vector<int> n; for (const auto& h : a.happened) if (h.name == "n" && h.kind == Kind::Message) n.push_back(std::stoi(h.text)); return n; };
    CHECK(wait({&a, &b, &c}, [&] { return numbers().size() == 300; }, 20.0) && std::ranges::is_sorted(numbers()));
    Session::pretend(0, 0.0f);
    // In portions: all at once, so many get lost that a Debug build of the library can take minutes to line them up again.
    for (int i = 0; i < 12000 && c.session.state() == State::Joined; ++i) {
        c.session.send(0, false, "flood", "1", why);
        if (i % 500 == 499) wait({&a, &b, &c}, [] { return true; });
    }
    CHECK(wait({&a, &b, &c}, [&] { return c.session.state() == State::Off; }) && b.session.state() == State::Joined);
}

// Somebody who knows the library, but not the rules.
void testNonsense() {
    Computer server, friendly;
    CHECK(host(server) && friendly.join("Ben") && wait({&server, &friendly}, [&] { return friendly.session.state() == State::Joined; }));
    ISteamNetworkingSockets& s = *SteamNetworkingSockets();
    SteamNetworkingIPAddr    address;
    address.SetIPv4(0x7f000001, static_cast<uint16>(port));
    network::Writer good;
    good << uint8_t(0) << uint32_t(7) << kRules.game << kRules.version << std::string("Mallory");
    std::mt19937                      random(5);
    std::vector<std::vector<uint8_t>> messages{{}, {9}, {0}, {1, 1, 0, 0, 0}, {4, 1, 0, 0, 0, 'x', 1, 0, 0, 0, '1'}, std::vector<uint8_t>(100000, 0xFF)};
    for (int i = 0; i < 40; ++i) {
        std::vector<uint8_t> m(good.bytes().begin(), good.bytes().end());
        if (i % 2) m.resize(random() % m.size());
        else for (int k = 0; k < 4; ++k) m[5 + random() % (m.size() - 5)] = static_cast<uint8_t>(random());
        messages.push_back(m);
    }
    std::vector<uint8_t> twice(good.bytes().begin(), good.bytes().end());
    twice.insert(twice.end(), good.bytes().begin(), good.bytes().end());
    messages.push_back(twice);
    size_t next = 0;
    for (; next < messages.size(); next += 8) {
        std::vector<HSteamNetConnection> liars;
        for (size_t i = next; i < std::min(next + 8, messages.size()); ++i) {
            liars.push_back(s.ConnectByIPAddress(address, 0, nullptr));
            s.SendMessageToConnection(liars.back(), messages[i].data(), static_cast<uint32>(messages[i].size()), k_nSteamNetworkingSend_Reliable, nullptr);
        }
        wait({&server, &friendly}, [] { return false; }, 0.25);
        for (const HSteamNetConnection c : liars) s.CloseConnection(c, 0, nullptr, false);
        wait({&server, &friendly}, [] { return false; }, 0.05);
    }
    CHECK(server.session.players().size() == 2 && friendly.session.state() == State::Joined && friendly.names() == "Ada;Ben;");
    for (const auto& h : server.happened) CHECK(h.name == network::cleanName(h.name));
    // Says who they are, and then again.
    const HSteamNetConnection liar = s.ConnectByIPAddress(address, 0, nullptr);
    for (int i = 0; i < 2; ++i) s.SendMessageToConnection(liar, good.bytes().data(), static_cast<uint32>(good.bytes().size()), k_nSteamNetworkingSend_Reliable, nullptr);
    const int before = server.count(Kind::PlayerLeft);
    CHECK(wait({&server, &friendly}, [&] { return server.count(Kind::PlayerLeft) == before + 1; }) && server.session.players().size() == 2);
    s.CloseConnection(liar, 0, nullptr, false);
}

// Entities that are the same for everybody.
void testShared() {
    const auto folder = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "shared";
    std::filesystem::create_directories(folder);
    std::ofstream(folder / "door.py", std::ios::binary) << R"(from oryn import Script, Vec3, game
class Door(Script):
    shared = ("open", "who", "list")
    open = False
    secret = 1
    def start(self):
        print("door starts")
        self.who = None
        self.list = {}
        game.every(0.05, lambda: print("door ticks"))
    def update(self, dt):
        self.secret = 2
        if self.open: self.entity.local_position += Vec3(0, dt, 0)
    def swing(self):
        self.open = True
        self.who = game.find("Ball")
        self.list = {"a": [1, 2, 3], 2: (Vec3(1, 2, 3), None)}
)";
    std::ofstream(folder / "look.py", std::ios::binary) << R"(from oryn import Script, game
class Look(Script):
    def on_click(self, event): pass
    def update(self, dt):
        door = game.find("Door")
        s = door.get_script("Door") if door else None
        if s and s.open and not game.network.is_server and s.who and not hasattr(self, 'seen'):
            self.seen = True
            print("sees", s.who.name, s.list, s.secret)
)";
    const auto path = [&](const char* name) { return files::normalized((folder / name).string()); };
    for (const char* f : {"door.py", "look.py"}) scripting::forget(path(f));
    {
        Scene      scene;
        const auto add = [&](const char* name, const glm::vec3& at) {
            const entt::entity e = scene.addEmpty(at);
            scene.name(e)        = name;
            return e;
        };
        const entt::entity look = add("Look", {}), door = add("Door", {3, 1, 0}), ball = scene.add(PrimitiveType::Sphere, {0, 4, 0});
        scene.registry().emplace<Scripts>(look).files = {{path("look.py"), {}}};
        scene.registry().emplace<Scripts>(door).files = {{path("door.py"), {}}};
        scene.registry().emplace<NetworkObject>(door);
        scene.name(ball) = "Ball";
        scene.registry().emplace<NetworkObject>(ball);
        scene.find<RigidBody>(ball)->type = RigidBody::Type::Dynamic;
        Camera      camera;
        std::string message;
        CHECK(saveScene(path("one.scene"), scene.state(), camera, message));
        scene.name(look) = "Second";
        CHECK(saveScene(path("two.scene"), scene.state(), camera, message));
    }
    struct Game {
        Scene                    scene;
        Camera                   camera;
        std::unique_ptr<Runtime> runtime;
        explicit Game(const std::string& file) {
            SceneState  state;
            std::string message;
            CHECK(loadScene(file, state, camera, message));
            scene.load(std::move(state));
            runtime = std::make_unique<Runtime>(scene, camera, nullptr, file);
        }
        oryn::Entity find(const char* name) const { return runtime->game().find(name); }
        int          said(const std::string& text) const {
            return static_cast<int>(std::ranges::count_if(runtime->events(), [&](const oryn::Event& e) { return e.text == text && (e.type == oryn::Event::Type::Log || e.type == oryn::Event::Type::Error); }));
        }
    };
    Runtime::keepSaves("", files::normalized(folder.string()));
    Project::Multiplayer m;
    m.kind = Project::Multiplayer::Kind::Both;
    Runtime::keepMultiplayer(m, "Shared");
    std::string why;
    Game        a(path("one.scene")), b(path("one.scene")), c(path("two.scene"));
    std::vector<Game*> all{&a, &b, &c};
    const auto play = [&](const std::function<bool()>& done, int frames = 1500) {
        for (int i = 0; i < frames; ++i) {
            for (Game* g : all) g->runtime->update(1.0f / 60.0f, {});
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        }
        return false;
    };
    play([] { return false; }, 5);
    b.find("Door").destroy();  // it comes back
    oryn::Entity own = b.runtime->game().spawn(PrimitiveType::Cube, {9, 0, 9});
    own.set(NetworkObject{});
    CHECK(own.exists());
    a.runtime->game().find("Door").setName("Door");
    bool hosts = false;
    for (port = 47110; port < 47210 && !hosts; ++port) hosts = a.runtime->host("Ada", false, port, true, why);
    Session::pretend(15, 3.0f);
    const std::string address = "127.0.0.1:" + std::to_string(port - 1);
    CHECK(hosts && b.runtime->join(address, "Ben", why) && c.runtime->join(address, "Cleo", why));
    const auto same = [&](const char* name, float within = 0.02f) {
        const oryn::Entity x = a.find(name);
        return std::ranges::all_of(all, [&](const Game* g) { return g->find(name).exists() == x.exists() && glm::distance(g->find(name).position(), x.position()) < within; });
    };
    // The late one has another scene, and follows.
    CHECK(play([&] { return c.find("Look").exists() && b.find("Door").exists() && !own.exists() && c.runtime->sceneFile() == path("one.scene") && same("Ball") && a.find("Ball").position().y < 0.6f; }));
    CHECK(b.scene.registry().view<RemoteEntity>().size() == 2 && c.scene.registry().view<RemoteEntity>().size() == 2 && a.scene.registry().view<RemoteEntity>().empty());

    // Scripts run on the server, and share what they want to.
    const int ticks = c.said("door ticks"), started = b.said("door starts");
    CHECK(started == 1 && c.said("door starts") <= 1);
    std::ofstream(folder / "run.py", std::ios::binary) << "from oryn import Script, game\nclass Run(Script):\n    def start(self): game.find('Door').get_script('Door').swing()\n";
    scripting::forget(path("run.py"));
    {
        EntityData d;
        d.name = "Run";
        d.get<Scripts>().emplace().files = {{path("run.py"), {}}};
        a.runtime->game().spawn(d);
    }
    const std::string sees = "sees Ball {'a': [1, 2, 3], 2: (Vec3(1, 2, 3), None)} 1";
    CHECK(play([&] { return c.said(sees) > 0 && c.find("Door").position().y > 1.5f; }) && c.find("Door").position().y < a.find("Door").position().y);
    CHECK(play([&] { return b.said(sees) > 0; }) && c.said("door ticks") == ticks && a.said("door ticks") > 10);
    CHECK(!b.find("Run").exists());

    // What the server makes, changes and removes.
    EntityData ship;
    ship.name               = "Ship";
    ship.transform.position = {5, 2, 5};
    ship.transform.rotation = {0, 90, 0};
    ship.get<NetworkObject>().emplace();
    ship.get<Light>().emplace().intensity = 3.0f;
    const oryn::Entity made = a.runtime->game().spawn(ship);
    EntityData         mast;
    mast.name               = "Mast";
    mast.parent             = made.id();
    mast.transform.position = {1, 0, 0};
    a.runtime->game().spawn(mast);
    CHECK(play([&] { return b.find("Mast").exists() && c.find("Mast").exists(); }) && same("Ship") && same("Mast") && c.find("Mast").parent().name() == "Ship");
    a.find("Ship").set(Light{.type = Light::Type::Spot, .intensity = 7.0f});
    a.find("Ship").set(Surface{.roughness = 0.25f});
    a.find("Ball").setVelocity({3, 6, 0});
    a.find("Ship").setScale({2, 2, 2});
    CHECK(play([&] { const auto l = b.find("Ship").get<Light>(); return l && l->intensity == 7.0f && l->type == Light::Type::Spot && b.find("Ship").get<Surface>() && b.find("Ship").get<Surface>()->roughness == 0.25f && b.find("Ship").scale().x > 1.99f; }));
    // Sky, fog and so on are those of the server.
    {
        Environment env = a.runtime->game().environment();
        env.dayNight = true, env.time = 23.9f, env.dayLength = 2.0f, env.fog = 0.25f, env.gravity = 9.0f;
        a.runtime->game().setEnvironment(env);
        const auto agrees = [&](Game& p) {
            const Environment& o = p.runtime->game().environment();
            return o.dayNight && o.fog == 0.25f && o.gravity == 9.0f && std::abs(std::remainder(o.time - a.runtime->game().environment().time, 24.0f)) < 0.2f;
        };
        CHECK(play([&] { return agrees(b) && agrees(c); }));
        CHECK(play([&] { return a.runtime->game().environment().time < 1.0f && a.runtime->game().environment().time > 0.3f; }) && agrees(b) && agrees(c));  // over midnight
        env.dayNight = false, env.fog = 0.0f, env.gravity = 9.81f;
        a.runtime->game().setEnvironment(env);
        CHECK(play([&] { return !b.runtime->game().environment().dayNight && c.runtime->game().environment().fog == 0.0f; }));
    }
    a.find("Ship").remove<Light>();
    a.find("Ship").setName("Boat");
    CHECK(play([&] { return c.find("Boat").exists() && !c.find("Boat").get<Light>(); }));
    CHECK(play([&] { return a.find("Ball").position().x > 1.0f; }));
    a.find("Ball").setVelocity({});
    a.find("Ball").setAngularVelocity({});
    CHECK(play([&] { return a.find("Ball").position().y < 0.6f && glm::length(a.find("Ball").velocity()) < 0.3f && same("Ball", 0.05f); }));
    // Smooth: never far in one frame, although it is only told 20 times per second and some of it gets lost.
    a.find("Ball").setVelocity({6, 0, 0});
    float     largest = 0.0f, last = b.find("Ball").position().x;
    const int still   = [&] {
        int  n    = 0;
        auto next = std::chrono::steady_clock::now();
        play([&] {
            next = std::max(next + std::chrono::microseconds(16667), std::chrono::steady_clock::now());  // at the pace of a game
            std::this_thread::sleep_until(next);
            const float x = b.find("Ball").position().x;
            largest       = std::max(largest, std::abs(x - last));
            n += b.find("Ball").position().x > 3.0f && x == last && a.find("Ball").velocity().x > 2.0f;
            last = x;
            return false;
        }, 60);
        return n;
    }();
    if (largest <= 0.03f || largest >= 0.45f || still >= 12) std::cout << "the largest step was " << largest << " m, and it stood still in " << still << " frames\n";
    CHECK(largest > 0.03f && largest < 0.45f && still < 12);

    // Somebody who walks, with the same steps everywhere.
    std::error_code ec;
    std::filesystem::copy_file(files::toPath(TEST_DATA_DIR) / "../../assets/characters/mannequin.glb", folder / "walker.glb", std::filesystem::copy_options::overwrite_existing, ec);
    std::string error;
    {
        Scene              made_;
        const entt::entity e = made_.addModel(MeshLibrary::load(path("walker.glb"), error), {-3, 0.92f, -3});
        made_.registry().emplace<Navigator>(e);
        CHECK(animation::setUpNavigator(made_, e));
        made_.registry().emplace_or_replace<NetworkObject>(e);
        made_.name(e) = "Walker";
        a.runtime->game().spawn(made_.data(e));
    }
    CHECK(play([&] { return b.find("Walker").exists() && a.find("Walker").goTo({-3, 0, -30}); }));
    const auto part = [](const Game& g) { return g.find("Walker"); };
    CHECK(play([&] { return part(a).parameter("speed") > 1.0f && std::abs(part(b).parameter("speed") - part(a).parameter("speed")) < 0.2f && part(b).animation() == part(a).animation() && !part(b).animation().empty(); }));
    CHECK(play([&] { return part(b).position().z < -4.0f; }) && glm::distance(part(b).position(), part(a).position()) < 1.5f && !part(b).navigating());
    CHECK(part(a).play("Jump", 0.1f) == part(b).play("Jump", 0.1f));
    part(a).destroy();

    // The others cannot do what only the server can.
    b.find("Ball").destroy();
    CHECK(b.runtime->game().loadScene("two"));
    CHECK(play([&] { return b.said("Only the server can remove \"Ball\"") == 1 && b.said("Only the server can change the scene") == 1; }) && b.find("Ball").exists() && b.runtime->sceneFile() == path("one.scene"));
    a.find("Boat").destroy();
    CHECK(play([&] { return !b.find("Boat").exists() && !b.find("Mast").exists() && !c.find("Mast").exists(); }));
    a.find("Ball").remove<NetworkObject>();  // from now on, everybody has their own
    CHECK(play([&] { return b.find("Ball").exists() && !b.scene.has<RemoteEntity>(b.scene.findById(b.find("Ball").id())); }));

    // Everybody goes along to the next scene.
    CHECK(a.runtime->game().loadScene("two") && play([&] { return b.find("Second").exists() && c.find("Second").exists() && b.scene.registry().view<RemoteEntity>().size() == 2 && a.find("Ball").position().y < 0.6f && same("Ball"); }));
    CHECK(b.said("door starts") == started);  // it sleeps from the beginning
    a.runtime->game().spawn(ship);
    CHECK(play([&] { return b.find("Ship").exists(); }));
    // Alone again: what came from the server is gone, and the rest is its own.
    b.runtime->leave();
    CHECK(play([&] { return b.said("door starts") == started + 1; }) && !b.find("Ship").exists() && b.find("Ball").exists() && b.scene.registry().view<RemoteEntity>().empty());
    b.find("Ball").setVelocity({0, 5, 0});
    CHECK(play([&] { return b.find("Ball").position().y > 1.0f; }));

    // A server that isn't one.
    a.runtime->leave();
    all = {&c};
    play([] { return false; }, 5);
    Computer     liar;
    std::mt19937 random(7);
    liar.session.host({"Shared", m.version, 8}, "Mallory", true, port, true, why);
    for (int round = 0; round < 12; ++round) {
        c.runtime->join("127.0.0.1:" + std::to_string(port), "Cleo", why);
        CHECK(play([&] { wait({&liar}, [] { return true; }); return c.runtime->session().state() == State::Joined; }));
        for (int i = 0; i < 60; ++i) {
            network::Writer w;
            w << uint8_t(i % 2 ? 0 : random() % 3) << uint32_t(1) << double(random() % 5);
            const int things = static_cast<int>(random() % 4);
            for (int k = 0; k < things; ++k) {
                const auto kind = static_cast<uint8_t>(random() % 9);
                w << kind << uint32_t(random() % 5);
                static const char* const kTexts[] = {"{}", "[{\"name\":\"X\",\"mesh\":{\"model\":\"../../secret.glb\"}}]", "[{\"scripts\":{\"files\":[\"C:/evil.py\"]}}]", "[{\"parent\":4294967295}]", "{\"parent\":1,\"light\":5}", "[1,2]", "{\"0\":{\"open\":{\"$entity\":3},\"start\":1,\"list\":{\"$dict\":[1,[[1],2],[{},3]]}}}"};
                if (kind == 1) w << uint32_t(random() % 6) << std::string(kTexts[random() % 7]);
                if (kind == 3 || kind == 7) w << std::string(kTexts[random() % 7]);
                if (random() % 3 == 0) for (int n = 0; n < 12; ++n) w << static_cast<uint32_t>(random());
            }
            liar.session.sendState(0, false, w.bytes());
        }
        wait({&liar}, [] { return false; }, 0.02);
        play([&] { wait({&liar}, [] { return true; }); return false; }, 12);
        c.runtime->leave();
        play([] { return false; }, 3);
    }
    CHECK(c.find("Second").exists() && !c.find("X").get<MeshRenderer>());
    Session::pretend(0, 0.0f);
    Runtime::keepSaves("", "");
    Runtime::keepMultiplayer({}, "");
}

// Whole games with scripts.
void testGames() {
    const auto folder = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "network";
    std::filesystem::create_directories(folder);
    std::ofstream(folder / "talk.py", std::ios::binary) << R"(from oryn import Script, game
class Talk(Script):
    def start(self):
        n = game.network
        print("start", n.state, n.is_server, n.me, len(n.players))
    def on_connected(self, event): print("connected", event.name, event.player, game.network.is_server, [p.name for p in game.network.players])
    def on_disconnected(self, event): print("disconnected", event.text)
    def on_player_join(self, event): print("join", event.name, event.player)
    def on_player_leave(self, event): print("leave", event.name)
    def on_message(self, event):
        print("got", event.name, event.data, event.player)
        if event.name == "ping": game.network.send("pong", {"to": event.player, "list": [1, None, "x"]}, to=event.player)
)";
    const std::string script = files::normalized((folder / "talk.py").string());
    scripting::forget(script);
    struct Game {
        Scene    scene;
        Camera   camera;
        std::unique_ptr<Runtime> runtime;
        explicit Game(const std::string& file) {
            const entt::entity e = scene.addEmpty(glm::vec3(0.0f));
            scene.registry().emplace<Scripts>(e).files = {{file, {}}};
            runtime = std::make_unique<Runtime>(scene, camera);
        }
        bool said(const std::string& text) const {
            for (const oryn::Event& e : runtime->events()) if ((e.type == oryn::Event::Type::Log || e.type == oryn::Event::Type::Error) && e.text == text) return true;
            return false;
        }
    };
    std::string          why;
    Project::Multiplayer m;
    Runtime::keepMultiplayer(m, "Game");
    {
        Game off(script);
        CHECK(off.said("start off True 0 0") && !off.runtime->host("x", false, 0, true, why) && why.find("off") != std::string::npos && !off.runtime->join("127.0.0.1", "x", why) && off.runtime->game().server());
    }
    m.kind = Project::Multiplayer::Kind::Dedicated;
    Runtime::keepMultiplayer(m, "Game");
    {
        Game g(script);
        CHECK(!g.runtime->host("x", false, 0, true, why) && why.find("dedicated") != std::string::npos);
    }
    m.kind = Project::Multiplayer::Kind::PeerToPeer;
    Runtime::keepMultiplayer(m, "Game");
    Game a(script), b(script);
    CHECK(!a.runtime->host("x", true, 0, true, why));
    bool hosts = false;
    for (port = 47110; port < 47210 && !hosts; ++port) hosts = a.runtime->host("Ada", false, port, true, why);
    CHECK(hosts && b.runtime->join("127.0.0.1:" + std::to_string(port - 1), "Ben", why));
    const auto play = [&](const std::function<bool()>& done) {
        for (int i = 0; i < 2000; ++i) {
            a.runtime->update(1.0f / 60.0f, {});
            b.runtime->update(1.0f / 60.0f, {});
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(3));
        }
        return false;
    };
    CHECK(play([&] { return b.said("connected Ben 2 False ['Ada', 'Ben']") && a.said("join Ben 2"); }) && a.said("connected Ada 1 True ['Ada']"));
    CHECK(!b.runtime->game().server() && a.runtime->game().server());
    CHECK(b.runtime->game().send("ping", "[1, 2.5, 3]", 0, false, why) && play([&] { return b.said("got pong {'to': 2, 'list': [1, None, 'x']} 0"); }) && a.said("got ping Vec3(1, 2.5, 3) 2"));
    const size_t events = a.runtime->eventCount();
    for (const std::string bad : {std::string("{"), std::string("1e999"), std::string(5000, '[') + std::string(5000, ']'), std::string("\"\xFF\"")}) CHECK(b.runtime->game().send("bad", bad, 0, false, why));
    CHECK(b.runtime->game().send("last", "[1e300, 0, 0]", 0, false, why) && play([&] { return a.said("got last [1e+300, 0, 0] 2"); }) && a.runtime->eventCount() == events + 1);
    b.runtime.reset();  // ends the program
    for (int i = 0; i < 2000 && !a.said("leave Ben"); ++i) a.runtime->update(1.0f / 60.0f, {}), std::this_thread::sleep_for(std::chrono::milliseconds(3));
    CHECK(a.said("leave Ben"));
    a.runtime->leave();
    a.runtime->update(1.0f / 60.0f, {});
    CHECK(a.said("disconnected ") && a.runtime->game().server());
    Runtime::keepMultiplayer({}, "");
}

}  // namespace

void testNetwork() {
    scripting::install();
    testNames();
    testPackets();
    testTogether();
    testRefused();
    testBadConnection();
    testMessages();
    testNonsense();
    testGames();
    testShared();
}
