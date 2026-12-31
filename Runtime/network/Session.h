#pragma once

#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

namespace network {

constexpr int    kDefaultPort = 7777, kMaxPlayers = 16;
constexpr size_t kMessageBytes = 60000;   // of one message of a game, at most
constexpr size_t kStateBytes   = 500000;  // of one with the state of shared entities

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
        enum class Kind { Connected, Disconnected, PlayerJoined, PlayerLeft, Message, State } kind;
        uint32_t    player = 0;  // Message, State: who sent it; 0 = the server
        std::string name;        // of the player, or of the message
        std::string text;        // Disconnected: why, or "" if this game wanted it. Message, State: what is in it, which may be anything
    };

    Session();
    ~Session();  // leaves
    Session(const Session&)            = delete;
    Session& operator=(const Session&) = delete;

    // `player` is the name of the one who hosts; `dedicated`: nobody plays here. `local`: only for games on this computer.
    bool host(const Rules& rules, const std::string& player, bool dedicated, int port, bool local, std::string& problem);
    // "192.168.1.20", "example.com" or "[::1]", all with or without ":7777". Whether it worked is told by update().
    bool join(const Rules& rules, const std::string& player, const std::string& address, int port, std::string& problem);
    void leave(const std::string& why = "");  // `why` is told by update()

    // A message of the game itself. The others can only send to the server, which sends to one player, or to all with 0. `fast`: may get
    // lost or be overtaken, for what is soon out of date; otherwise everything arrives in order. Does nothing without a connection.
    bool send(uint32_t to, bool fast, const std::string& name, const std::string& text, std::string& problem);

    // From the server to one player, or to all with 0: how things are, see SharedWorld. From a player to the server: what they do. Large ones
    // only if not `fast`. False if it is too large.
    bool sendState(uint32_t to, bool fast, std::span<const uint8_t> state);
    // On the server: ends the connection of a player, because of the game or because they send nonsense.
    void remove(uint32_t player, bool nonsense = false);

    std::vector<Happened> update();  // once per frame

    State state() const;
    bool  server() const { return state() == State::Hosting; }
    bool  dedicated() const;
    int   port() const;  // while hosting
    // Whether others can still join, which only the server can change. When and why is up to the game.
    bool  open() const;
    void  setOpen(bool open);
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
