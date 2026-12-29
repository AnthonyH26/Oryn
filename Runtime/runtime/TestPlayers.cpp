#include "runtime/TestPlayers.h"

#include <algorithm>

using State = network::Session::State;

bool TestPlayers::host(Runtime& game, const std::string& name, std::string& problem) {
    if (game.session().state() == State::Hosting) return true;
    if (game.session().state() != State::Off) return problem = "this game has joined another one, whose computer the others would have to join", false;
    const bool dedicated = !Runtime::multiplayer().peerToPeer();
    if (game.host(name, dedicated, 0, true, problem)) return true;
    if (Runtime::multiplayer().kind == Project::Multiplayer::Kind::Off) return false;
    std::string ignored;  // the port of the project may be in use
    for (int port = 47110; port < 47210; ++port) if (game.host(name, dedicated, port, true, ignored)) return problem.clear(), true;
    return false;
}

TestPlayers::Player* TestPlayers::add(const std::string& name, std::string& problem) {
    if (players_.size() >= kMost) return problem = "there are " + std::to_string(kMost) + " test players already", nullptr;
    if (find(name)) return problem = "there is a test player " + name + " already", nullptr;
    if (!host(game_, "Player 1", problem)) return nullptr;
    auto p  = std::make_unique<Player>();
    p->name = name;
    if (!begin_(p->scene, p->camera, problem)) return nullptr;
    p->game               = std::make_unique<Runtime>(p->scene, p->camera, nullptr, sceneFile_);
    p->game->keepsNothing = true;
    if (!p->game->join("127.0.0.1:" + std::to_string(game_.session().port()), name, problem)) return nullptr;
    return players_.emplace_back(std::move(p)).get();
}

bool TestPlayers::remove(const std::string& name) {
    return std::erase_if(players_, [&](const auto& p) { return p->name == name; }) > 0;
}

TestPlayers::Player* TestPlayers::find(const std::string& name) const {
    const auto p = std::ranges::find_if(players_, [&](const auto& x) { return x->name == name; });
    return p == players_.end() ? nullptr : p->get();
}

void TestPlayers::update(float seconds) {
    for (const auto& p : players_) p->game->play(seconds, p->held, p->move);
    std::erase_if(players_, [](const auto& p) { return p->game->quitRequested(); });
}

void TestPlayers::updateNetwork() {
    for (const auto& p : players_) p->game->updateNetwork(), p->game->flush();
}
