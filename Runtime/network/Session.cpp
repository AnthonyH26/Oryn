#include "network/Session.h"

#include "network/Packet.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#else
#include <netdb.h>
#endif

#include <steam/isteamnetworkingutils.h>
#include <steam/steamnetworkingsockets.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <charconv>
#include <chrono>
#include <map>
#include <thread>
#include <utility>

namespace network {

namespace {

using Clock = std::chrono::steady_clock;

constexpr uint32_t kProtocol  = 6;  // goes up when messages change
constexpr size_t   kNameBytes = 64, kTextBytes = 200;
constexpr auto     kHelloTime = std::chrono::seconds(10);  // for which somebody can be connected without saying who they are

enum class Message : uint8_t { Hello, Welcome, Joined, Left, Game, State };

// How many messages a player can send: so many per second, after so many at once.
constexpr float kMessageRate = 500.0f, kMessageStore = 5000.0f;

// Why a connection ends. Only these numbers count: texts from elsewhere are not shown to anybody.
enum Reason : int {
    kLeft = k_ESteamNetConnectionEnd_App_Min + 1,
    kServerEnded,
    kFull,
    kOtherGame,
    kOtherVersion,
    kOtherEngine,
    kNonsense,
    kClosed,
    kRemoved,
};
std::string reasonText(int reason, bool wasJoined) {
    switch (reason) {
        case kServerEnded: return "The server has ended the game";
        case kFull: return "The game is full";
        case kClosed: return "The server lets nobody in at the moment";
        case kRemoved: return "The server has ended the connection";
        case kOtherGame: return "This is another game";
        case kOtherVersion: return "The server has another version of the game";
        case kOtherEngine: return "The server was made with another version of the engine";
        case kNonsense: return "The connection was ended, because of a message that makes no sense";
        default: return wasJoined ? "The connection was lost" : "There is no answer";
    }
}

// The library starts with the first connection of the program, and stays until its end.
class Library {
public:
    static bool start(std::string& problem) {
        static Library library;
        problem = library.problem_;
        return problem.empty();
    }

private:
    Library() {
        SteamNetworkingErrMsg message;
        if (!GameNetworkingSockets_Init(nullptr, message)) problem_ = std::string("The network cannot be used: ") + message;
    }
    ~Library() {
        if (!problem_.empty()) return;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));  // for the last goodbyes
        GameNetworkingSockets_Kill();
    }
    std::string problem_;
};

struct Change {
    HSteamNetConnection             connection;
    HSteamListenSocket              listener;
    ESteamNetworkingConnectionState state;
    int                             reason;
};
// Changes are told for the whole program, so each session has a number, which its connections carry.
std::map<int64, std::vector<Change>>& changes() {
    static std::map<int64, std::vector<Change>> c;
    return c;
}
void changed(SteamNetConnectionStatusChangedCallback_t* c) {
    if (const auto it = changes().find(c->m_info.m_nUserData); it != changes().end()) {
        it->second.push_back({c->m_hConn, c->m_info.m_hListenSocket, c->m_info.m_eState, c->m_info.m_eEndReason});
    }
}

// Looks up a name, which can take many seconds.
struct Lookup {
    std::atomic<bool>    done = false;
    bool                 found = false;
    SteamNetworkingIPAddr address;
};

bool splitAddress(const std::string& text, std::string& host, int& port) {
    host                = text;
    const size_t colon  = text.rfind(':');
    const bool   v6     = text.starts_with('['), several = std::count(text.begin(), text.end(), ':') > 1;
    const size_t end    = v6 ? text.find(']') : std::string::npos;
    if (v6 && end == std::string::npos) return false;
    if (v6) host = text.substr(1, end - 1);
    if (colon != std::string::npos && (v6 ? colon == end + 1 : !several)) {
        if (!v6) host = text.substr(0, colon);
        const char* last = text.data() + text.size();
        const auto [p, error] = std::from_chars(text.data() + colon + 1, last, port);
        if (error != std::errc() || p != last) return false;
    } else if (v6 && end + 1 != text.size()) return false;
    return !host.empty() && host.size() < 256 && port > 0 && port < 65536;
}

}  // namespace

std::string cleanName(const std::string& name) {
    std::string out;
    for (size_t i = 0; i < name.size();) {
        const auto   c = static_cast<unsigned char>(name[i]);
        const size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        bool         good = n && i + n <= name.size() && c >= 0x20 && c != 0x7F;
        for (size_t k = 1; good && k < n; ++k) good = (static_cast<unsigned char>(name[i + k]) & 0xC0) == 0x80;
        if (good && n > 2) {  // too long forms, surrogates, and beyond the last character
            const auto second = static_cast<unsigned char>(name[i + 1]);
            good = !((c == 0xE0 && second < 0xA0) || (c == 0xED && second > 0x9F) || (c == 0xF0 && second < 0x90) || (c == 0xF4 && second > 0x8F));
        }
        if (good) {
            if (out.size() + n > kNameBytes) break;
            out.append(name, i, n);
            i += n;
        } else ++i;
    }
    const size_t first = out.find_first_not_of(' ');
    return first == std::string::npos ? "" : out.substr(first, out.find_last_not_of(' ') - first + 1);
}

const char* stateName(Session::State state) {
    static const char* const kNames[] = {"off", "hosting", "joining", "joined"};
    return kNames[static_cast<int>(state)];
}

struct Session::Impl {
    struct Guest {  // on the server: somebody who is connected
        uint32_t          player = 0;  // 0: has not said who they are yet
        Clock::time_point since;
        float             messages = kMessageStore;  // that are left
    };
    int64                                number = 0;
    State                                state  = State::Off;
    Rules                                rules;
    bool                                 dedicated = false, open = true;
    int                                  port = 0;
    std::string                          name;
    uint32_t                             me = 0, nextPlayer = 1;
    std::vector<Player>                  players;
    std::map<HSteamNetConnection, Guest> guests;
    HSteamListenSocket                   listener = k_HSteamListenSocket_Invalid;
    HSteamNetPollGroup                   group    = k_HSteamNetPollGroup_Invalid;
    HSteamNetConnection                  server   = k_HSteamNetConnection_Invalid;
    std::shared_ptr<Lookup>              lookup;
    std::vector<Happened>                happened;
    Clock::time_point                    updated = Clock::now();

    static ISteamNetworkingSockets& sockets() { return *SteamNetworkingSockets(); }

    std::array<SteamNetworkingConfigValue_t, 4> options() const {
        std::array<SteamNetworkingConfigValue_t, 4> o;
        o[0].SetInt64(k_ESteamNetworkingConfig_ConnectionUserData, number);
        o[1].SetInt32(k_ESteamNetworkingConfig_IP_AllowWithoutAuth, 2);
        // Whoever joins gets everything at once.
        o[2].SetInt32(k_ESteamNetworkingConfig_SendBufferSize, 32 << 20);
        o[3].SetInt32(k_ESteamNetworkingConfig_RecvBufferSize, 32 << 20);
        return o;
    }

    void send(HSteamNetConnection to, const Writer& w, int how = k_nSteamNetworkingSend_Reliable) const {
        sockets().SendMessageToConnection(to, w.bytes().data(), static_cast<uint32>(w.bytes().size()), how, nullptr);
    }
    void sendAll(const Writer& w, HSteamNetConnection except = k_HSteamNetConnection_Invalid) const {
        for (const auto& [connection, guest] : guests) if (guest.player && connection != except) send(connection, w);
    }

    // Two players can want the same name.
    std::string freeName(const std::string& wanted, uint32_t id) const {
        const std::string base = cleanName(wanted).empty() ? "Player " + std::to_string(id) : cleanName(wanted);
        std::string       n    = base;
        for (int i = 2; std::any_of(players.begin(), players.end(), [&](const Player& p) { return p.name == n; }); ++i) n = base + " " + std::to_string(i);
        return n;
    }

    void end(int reason) {
        if (listener != k_HSteamListenSocket_Invalid) {
            for (const auto& [connection, guest] : guests) sockets().CloseConnection(connection, reason, nullptr, false);
            sockets().CloseListenSocket(listener);
        }
        if (group != k_HSteamNetPollGroup_Invalid) sockets().DestroyPollGroup(group);
        if (server != k_HSteamNetConnection_Invalid) sockets().CloseConnection(server, reason, nullptr, false);
        changes().erase(number);
        number   = 0;
        listener = k_HSteamListenSocket_Invalid;
        group    = k_HSteamNetPollGroup_Invalid;
        server   = k_HSteamNetConnection_Invalid;
        lookup.reset();
        guests.clear();
        players.clear();
        me        = 0;
        port      = 0;
        dedicated = false;
        open      = true;
        state     = State::Off;
    }
    void disconnected(int reason) {
        const bool was = state == State::Joined;
        end(kLeft);
        happened.push_back({Happened::Kind::Disconnected, 0, "", reasonText(reason, was)});
    }

    bool begin(const Rules& r, const std::string& player, std::string& problem) {
        if (state != State::Off) return problem = "There is a connection already", false;
        if (!Library::start(problem)) return false;
        SteamNetworkingUtils()->SetGlobalCallback_SteamNetConnectionStatusChanged(changed);
        static int64 last = 0;
        number            = ++last;
        changes()[number];
        rules            = r;
        rules.maxPlayers = std::clamp(r.maxPlayers, 1, kMaxPlayers);
        name             = player;
        nextPlayer       = 1;
        return true;
    }

    void connect(const SteamNetworkingIPAddr& address) {
        const auto o = options();
        server       = sockets().ConnectByIPAddress(address, static_cast<int>(o.size()), o.data());
        if (server == k_HSteamNetConnection_Invalid) disconnected(0);
    }

    // ---- The server ----

    void drop(HSteamNetConnection connection, int reason) {
        const auto it = guests.find(connection);
        sockets().CloseConnection(connection, reason, nullptr, false);
        if (it == guests.end()) return;
        const uint32_t player = it->second.player;
        guests.erase(it);
        if (!player) return;
        const auto        p    = std::find_if(players.begin(), players.end(), [&](const Player& x) { return x.id == player; });
        const std::string gone = p->name;
        players.erase(p);
        sendAll(Writer() << Message::Left << player);
        happened.push_back({Happened::Kind::PlayerLeft, player, gone, ""});
    }

    void guestChanged(const Change& c) {
        if (c.state == k_ESteamNetworkingConnectionState_Connecting && c.listener == listener) {
            // Some more than there is room for, so that they can be told why not.
            if (guests.size() >= static_cast<size_t>(kMaxPlayers) * 2 || sockets().AcceptConnection(c.connection) != k_EResultOK) {
                sockets().CloseConnection(c.connection, kFull, nullptr, false);
                return;
            }
            sockets().SetConnectionPollGroup(c.connection, group);
            guests[c.connection] = {0, Clock::now()};
        } else if (c.state == k_ESteamNetworkingConnectionState_ClosedByPeer || c.state == k_ESteamNetworkingConnectionState_ProblemDetectedLocally) drop(c.connection, 0);
    }

    bool fromGame(Reader& r, uint32_t player) {
        Happened h{Happened::Kind::Message, player, r.text(kNameBytes), r.text(kMessageBytes)};
        if (!r.finished() || h.name.empty() || cleanName(h.name) != h.name) return false;
        happened.push_back(std::move(h));
        return true;
    }

    void fromGuest(HSteamNetConnection connection, Reader r) {
        const auto it = guests.find(connection);
        if (it == guests.end()) return;
        const auto type = r.read<uint8_t>();
        if (type == static_cast<uint8_t>(Message::Game) && it->second.player) {
            Guest& g = it->second;
            if (!fromGame(r, g.player) || (g.messages -= 1.0f) < 0.0f) drop(connection, kNonsense);
            return;
        }
        if (type == static_cast<uint8_t>(Message::State) && it->second.player) {
            if ((it->second.messages -= 1.0f) < 0.0f) return drop(connection, kNonsense);
            std::string what = r.rest();
            if (what.size() > kMessageBytes + 1000) return drop(connection, kNonsense);
            happened.push_back({Happened::Kind::State, it->second.player, "", std::move(what)});
            return;
        }
        if (type != static_cast<uint8_t>(Message::Hello) || it->second.player) return drop(connection, kNonsense);
        const auto protocol = r.read<uint32_t>();
        if (r.ok() && protocol != kProtocol) return drop(connection, kOtherEngine);  // the rest may look different
        const std::string game = r.text(kTextBytes), version = r.text(kTextBytes), wanted = r.text(kNameBytes);
        if (!r.finished()) return drop(connection, kNonsense);
        if (game != rules.game) return drop(connection, kOtherGame);
        if (version != rules.version) return drop(connection, kOtherVersion);
        if (!open) return drop(connection, kClosed);
        if (players.size() >= static_cast<size_t>(rules.maxPlayers)) return drop(connection, kFull);
        const uint32_t id     = nextPlayer++;
        const Player   player = {id, freeName(wanted, id), -1};
        sendAll(Writer() << Message::Joined << id << player.name);
        players.push_back(player);
        it->second.player = id;
        Writer w;
        w << Message::Welcome << id << static_cast<uint32_t>(players.size());
        for (const Player& p : players) w << p.id << p.name;
        send(connection, w);
        happened.push_back({Happened::Kind::PlayerJoined, id, player.name, ""});
    }

    // ---- The others ----

    void serverChanged(const Change& c) {
        if (c.connection != server) return;
        if (c.state == k_ESteamNetworkingConnectionState_Connected) send(server, Writer() << Message::Hello << kProtocol << rules.game << rules.version << cleanName(name));
        else if (c.state == k_ESteamNetworkingConnectionState_ClosedByPeer || c.state == k_ESteamNetworkingConnectionState_ProblemDetectedLocally) disconnected(c.reason);
    }

    bool readPlayer(Reader& r) {
        Player p;
        p.id   = r.read<uint32_t>();
        p.name = r.text(kNameBytes + 8);
        if (!r.ok() || !p.id || players.size() >= kMaxPlayers || cleanName(p.name).empty()) return false;
        for (const Player& other : players) if (other.id == p.id) return false;
        players.push_back(std::move(p));
        return true;
    }

    void fromServer(Reader r) {
        const auto type = static_cast<Message>(r.read<uint8_t>());
        bool       ok   = false;
        if (type == Message::Game) ok = state == State::Joining || fromGame(r, 0);  // a fast one can overtake the welcome
        else if (type == Message::State) {
            ok = true;
            if (state == State::Joined) happened.push_back({Happened::Kind::State, 0, "", r.rest()});
        }
        else if (state == State::Joining && type == Message::Welcome) {
            me               = r.read<uint32_t>();
            const auto count = r.read<uint32_t>();
            ok               = count >= 1 && count <= kMaxPlayers;
            for (uint32_t i = 0; ok && i < count; ++i) ok = readPlayer(r);
            ok = ok && r.finished() && std::any_of(players.begin(), players.end(), [&](const Player& p) { return p.id == me; });
            if (ok) {
                state = State::Joined;
                happened.push_back({Happened::Kind::Connected, me, nameOf(me), ""});
            }
        } else if (state == State::Joined && type == Message::Joined) {
            ok = readPlayer(r) && r.finished();
            if (ok) happened.push_back({Happened::Kind::PlayerJoined, players.back().id, players.back().name, ""});
        } else if (state == State::Joined && type == Message::Left) {
            const auto id = r.read<uint32_t>();
            const auto p  = std::find_if(players.begin(), players.end(), [&](const Player& x) { return x.id == id; });
            ok            = r.finished() && id != me && p != players.end();
            if (ok) {
                happened.push_back({Happened::Kind::PlayerLeft, id, p->name, ""});
                players.erase(p);
            }
        }
        if (!ok) disconnected(kNonsense);
    }

    std::string nameOf(uint32_t id) const {
        for (const Player& p : players) if (p.id == id) return p.name;
        return "";
    }

    void receive() {
        SteamNetworkingMessage_t* messages[64];
        for (int round = 0; round < 16; ++round) {  // never forever, however much somebody sends
            const int n = listener != k_HSteamListenSocket_Invalid ? sockets().ReceiveMessagesOnPollGroup(group, messages, 64)
                          : server != k_HSteamNetConnection_Invalid ? sockets().ReceiveMessagesOnConnection(server, messages, 64) : 0;
            for (int i = 0; i < n; ++i) {
                SteamNetworkingMessage_t* m = messages[i];
                const Reader              r(m->m_pData, m->m_cbSize > 0 ? static_cast<size_t>(m->m_cbSize) : 0);
                if (listener != k_HSteamListenSocket_Invalid) fromGuest(m->m_conn, r);
                else if (server != k_HSteamNetConnection_Invalid) fromServer(r);
                m->Release();
            }
            if (n < 64) return;
        }
    }

    void measure() {
        const auto ping = [&](HSteamNetConnection connection, uint32_t player) {
            SteamNetConnectionRealTimeStatus_t status;
            if (sockets().GetConnectionRealTimeStatus(connection, &status, 0, nullptr) != k_EResultOK) return;
            for (Player& p : players) if (p.id == player) p.ping = status.m_nPing;
        };
        if (state == State::Joined) ping(server, me);
        for (const auto& [connection, guest] : guests) if (guest.player) ping(connection, guest.player);
    }
};

Session::Session() : impl_(std::make_unique<Impl>()) {}
Session::~Session() { leave(); }

bool Session::host(const Rules& rules, const std::string& player, bool dedicated, int port, bool local, std::string& problem) {
    Impl& s = *impl_;
    if (port < 1 || port > 65535) return problem = "The port must be from 1 to 65535", false;
    if (!s.begin(rules, player, problem)) return false;
    SteamNetworkingIPAddr address;
    address.Clear();
    if (local) address.SetIPv4(0x7f000001, static_cast<uint16>(port));
    else address.m_port = static_cast<uint16>(port);
    const auto o = s.options();
    s.listener   = Impl::sockets().CreateListenSocketIP(address, static_cast<int>(o.size()), o.data());
    if (s.listener == k_HSteamListenSocket_Invalid) {
        s.end(0);
        return problem = "Port " + std::to_string(port) + " cannot be used. Another program may be using it", false;
    }
    s.group     = Impl::sockets().CreatePollGroup();
    s.dedicated = dedicated;
    s.port      = port;
    s.state     = State::Hosting;
    if (!dedicated) {
        s.me = s.nextPlayer++;
        s.players.push_back({s.me, s.freeName(player, s.me), 0});
    }
    s.happened.push_back({Happened::Kind::Connected, s.me, s.nameOf(s.me), ""});
    return true;
}

bool Session::join(const Rules& rules, const std::string& player, const std::string& address, int port, std::string& problem) {
    Impl&       s = *impl_;
    std::string host;
    if (!splitAddress(address, host, port)) return problem = "\"" + address + "\" is not an address, such as 192.168.1.20 or example.com:7777", false;
    if (!s.begin(rules, player, problem)) return false;
    s.state = State::Joining;
    SteamNetworkingIPAddr known;
    if (known.ParseString(host.c_str())) {
        known.m_port = static_cast<uint16>(port);
        s.connect(known);
        return true;
    }
    s.lookup = std::make_shared<Lookup>();
    std::thread([lookup = s.lookup, host, port] {
        addrinfo  wanted{};
        addrinfo* found    = nullptr;
        wanted.ai_socktype = SOCK_DGRAM;
        if (getaddrinfo(host.c_str(), nullptr, &wanted, &found) == 0) {
            for (const addrinfo* a = found; a && !lookup->found; a = a->ai_next) {
                if (a->ai_family == AF_INET) {
                    lookup->address.SetIPv4(ntohl(reinterpret_cast<const sockaddr_in*>(a->ai_addr)->sin_addr.s_addr), static_cast<uint16>(port));
                    lookup->found = true;
                }
            }
            for (const addrinfo* a = found; a && !lookup->found; a = a->ai_next) {
                if (a->ai_family == AF_INET6) {
                    lookup->address.SetIPv6(reinterpret_cast<const uint8*>(&reinterpret_cast<const sockaddr_in6*>(a->ai_addr)->sin6_addr), static_cast<uint16>(port));
                    lookup->found = true;
                }
            }
            freeaddrinfo(found);
        }
        lookup->done = true;
    }).detach();
    return true;
}

void Session::leave(const std::string& why) {
    if (impl_->state == State::Off) return;
    impl_->end(impl_->state == State::Hosting ? kServerEnded : kLeft);
    impl_->happened.push_back({Happened::Kind::Disconnected, 0, "", why});
}

bool Session::sendState(uint32_t to, bool fast, const std::vector<uint8_t>& state) {
    const Impl& s = *impl_;
    if (state.size() > kStateBytes) return false;
    if (s.state != State::Hosting && s.state != State::Joined) return true;
    if (s.state == State::Joined && state.size() > kMessageBytes + 1000) return false;
    Writer w;
    w << Message::State;
    w.append(state);
    const int how = fast ? k_nSteamNetworkingSend_UnreliableNoDelay : k_nSteamNetworkingSend_Reliable;
    if (s.state == State::Joined) s.send(s.server, w, how);
    else for (const auto& [connection, guest] : s.guests) if (guest.player && (!to || guest.player == to)) s.send(connection, w, how);
    return true;
}

void Session::remove(uint32_t player, bool nonsense) {
    if (!player) return;
    for (const auto& [connection, guest] : impl_->guests) if (guest.player == player) return impl_->drop(connection, nonsense ? kNonsense : kRemoved);
}

bool Session::send(uint32_t to, bool fast, const std::string& name, const std::string& text, std::string& problem) {
    const Impl& s = *impl_;
    if (name.empty() || name.size() > kNameBytes || cleanName(name) != name) return problem = "the name of a message is a text of up to 64 characters", false;
    if (text.size() > kMessageBytes) return problem = "a message can have up to 60000 characters", false;
    if (s.state != State::Hosting && to) return problem = "only the server can send to a certain player", false;
    if (s.state != State::Hosting && s.state != State::Joined) return true;
    Writer w;
    w << Message::Game << name << text;
    const int how = fast ? k_nSteamNetworkingSend_UnreliableNoDelay : k_nSteamNetworkingSend_Reliable;
    if (s.state == State::Joined) s.send(s.server, w, how);
    else for (const auto& [connection, guest] : s.guests) if (guest.player && (!to || guest.player == to)) s.send(connection, w, how);
    return true;
}

std::vector<Session::Happened> Session::update() {
    Impl& s = *impl_;
    if (s.state != State::Off) {
        if (s.lookup && s.lookup->done) {
            const auto found = std::exchange(s.lookup, nullptr);
            if (found->found) s.connect(found->address);
            else {
                s.end(0);
                s.happened.push_back({Happened::Kind::Disconnected, 0, "", "There is no computer with this name"});
            }
        }
        SteamNetworkingSockets()->RunCallbacks();
        if (const auto it = changes().find(s.number); it != changes().end()) {
            for (const Change& c : std::exchange(it->second, {})) {
                if (s.state == State::Hosting) s.guestChanged(c);
                else if (s.state != State::Off) s.serverChanged(c);
            }
        }
        if (s.state != State::Off) s.receive();
        std::vector<HSteamNetConnection> silent;
        for (const auto& [connection, guest] : s.guests) if (!guest.player && Clock::now() - guest.since > kHelloTime) silent.push_back(connection);
        for (const HSteamNetConnection connection : silent) s.drop(connection, kNonsense);
        const auto now = Clock::now();
        const float passed = std::chrono::duration<float>(now - s.updated).count();
        s.updated          = now;
        for (auto& [connection, guest] : s.guests) guest.messages = std::min(guest.messages + passed * kMessageRate, kMessageStore);
        s.measure();
    }
    return std::exchange(s.happened, {});
}

Session::State             Session::state() const { return impl_->state; }
bool                       Session::dedicated() const { return impl_->dedicated; }
bool                       Session::open() const { return impl_->open; }
void                       Session::setOpen(bool open) { if (impl_->state == State::Hosting) impl_->open = open; }
int                        Session::port() const { return impl_->port; }
uint32_t                   Session::me() const { return impl_->me; }
const std::vector<Player>& Session::players() const { return impl_->players; }

void Session::pretend(int delay, float loss) {
    std::string problem;
    if (!Library::start(problem)) return;
    SteamNetworkingUtils()->SetGlobalConfigValueInt32(k_ESteamNetworkingConfig_FakePacketLag_Send, std::clamp(delay, 0, 5000));
    SteamNetworkingUtils()->SetGlobalConfigValueFloat(k_ESteamNetworkingConfig_FakePacketLoss_Send, std::clamp(loss, 0.0f, 100.0f));
}

}  // namespace network
