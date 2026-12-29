// Playing together: hosting, joining, leaving, who may not join, bad connections, and messages that nobody should trust.
#include "network/Session.h"

#include "assets/Files.h"
#include "check.h"
#include "network/Packet.h"
#include "runtime/Runtime.h"
#include "scene/Scene.h"
#include "script/Scripting.h"

#include <steam/isteamnetworkingutils.h>
#include <steam/steamnetworkingsockets.h>

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <random>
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
    std::string reason() const { return happened.empty() || happened.back().kind != Kind::Disconnected ? "still there" : happened.back().reason; }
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
    CHECK(d.join("") && wait({&a, &c, &d}, [&] { return d.session.state() == State::Joined; }) && d.session.me() == 4 && d.names() == "Ada;Ben 2;Player 4;");
    a.session.leave();
    CHECK(wait({&a, &c, &d}, [&] { return c.session.state() == State::Off && d.session.state() == State::Off; }) && c.reason() == "The server has ended the game" && a.reason().empty());
    CHECK(host(a) && a.session.players().size() == 1);  // and again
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

// Somebody who knows the library, but not the rules.
void testNonsense() {
    Computer server, friendly;
    CHECK(host(server) && friendly.join("Ben") && wait({&server, &friendly}, [&] { return friendly.session.state() == State::Joined; }));
    ISteamNetworkingSockets& s = *SteamNetworkingSockets();
    SteamNetworkingIPAddr    address;
    address.SetIPv4(0x7f000001, static_cast<uint16>(port));
    network::Writer good;
    good << uint8_t(0) << uint32_t(1) << kRules.game << kRules.version << std::string("Mallory");
    std::mt19937                      random(5);
    std::vector<std::vector<uint8_t>> messages{{}, {9}, {0}, {1, 1, 0, 0, 0}, std::vector<uint8_t>(100000, 0xFF)};
    for (int i = 0; i < 40; ++i) {
        std::vector<uint8_t> m = good.bytes();
        if (i % 2) m.resize(random() % m.size());
        else for (int k = 0; k < 4; ++k) m[5 + random() % (m.size() - 5)] = static_cast<uint8_t>(random());
        messages.push_back(m);
    }
    std::vector<uint8_t> twice = good.bytes();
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
    testNonsense();
    testGames();
}
