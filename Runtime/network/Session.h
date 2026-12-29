#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace network {

constexpr int kDefaultPort = 7777, kMaxPlayers = 16;

// Who can play with whom. Only the same game in the same version.
struct Rules {
    std::string game, version;
    int         maxPlayers = 8;  // with the one who hosts
};

struct Player {
    uint32_t    id = 0;  // from 1, and not used again while the server runs
    std::string name;
    int         ping = -1;  // milliseconds there and back, for those that this computer is connected to; otherwise -1
};

// The connection of a running game with others. One computer is the server: that of a player, or one on which nobody plays.
// Encrypted, but nothing proves who the server is. Only from one thread. Costs nothing until it is used.
class Session {
public:
    enum class State { Off, Hosting, Joining, Joined };
    struct Happened {
        enum class Kind { Connected, Disconnected, PlayerJoined, PlayerLeft } kind;
        uint32_t    player = 0;
        std::string name;
        std::string reason;  // Disconnected: "" if this game wanted it
    };

    Session();
    ~Session();  // leaves
    Session(const Session&)            = delete;
    Session& operator=(const Session&) = delete;

    // `player` is the name of the one who hosts; `dedicated`: nobody plays here. `local`: only for games on this computer.
    bool host(const Rules& rules, const std::string& player, bool dedicated, int port, bool local, std::string& problem);
    // "192.168.1.20", "example.com" or "[::1]", all with or without ":7777". Whether it worked is told by update().
    bool join(const Rules& rules, const std::string& player, const std::string& address, int port, std::string& problem);
    void leave();

    std::vector<Happened> update();  // once per frame

    State state() const;
    bool  server() const { return state() == State::Hosting; }
    bool  dedicated() const;
    int   port() const;  // while hosting
    // Of this computer; 0 on a dedicated server, or while there is no connection.
    uint32_t                   me() const;
    const std::vector<Player>& players() const;  // everybody, with this one

    // Pretends a bad connection for everything that this program sends: milliseconds, and lost messages in percent.
    static void pretend(int delay, float loss);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

const char* stateName(Session::State state);

}  // namespace network
