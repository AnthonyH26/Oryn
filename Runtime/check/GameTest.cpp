#include "check/GameTest.h"

#include "assets/JsonText.h"
#include "assets/Files.h"
#include "project/Project.h"
#include "runtime/Runtime.h"
#include "runtime/TestPlayers.h"
#include "scene/SceneIO.h"
#include "scene/SceneJson.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <deque>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <stdexcept>

namespace gametest {
namespace {

namespace fs = std::filesystem;

constexpr size_t kLines = 40;  // of the log that are kept

[[noreturn]] void wrong(const std::string& text) { throw std::runtime_error(text); }

std::string names(const std::vector<const char*>& list) {
    std::string s;
    for (const char* n : list) s += (s.empty() ? "" : ", ") + std::string(n);
    return s;
}

void onlyKeys(const json& j, const std::vector<const char*>& allowed, const std::string& what) {
    if (!j.is_object()) wrong(what + " must be an object");
    for (const auto& [key, value] : j.items()) {
        if (std::ranges::none_of(allowed, [&](const char* a) { return key == a; })) wrong(what + " has no \"" + key + "\"; it can have " + names(allowed));
    }
}

const std::vector<const char*> kCompare = {"is", "isNot", "atLeast", "atMost", "contains"};

// Finds mistakes before the game starts.
void checkExpectation(const json& e) {
    std::vector<const char*> keys = {"entity", "exists", "near", "within", "property", "script", "value", "event", "text", "count", "scene", "quit"};
    keys.insert(keys.end(), kCompare.begin(), kCompare.end());
    onlyKeys(e, keys, "an expectation");
    const bool compared = std::ranges::any_of(kCompare, [&](const char* k) { return e.contains(k); });
    int        kinds    = 0;
    for (const char* k : {"event", "scene", "quit", "value"}) kinds += e.contains(k);
    if (e.contains("entity") && !e.contains("event")) ++kinds;
    if (kinds != 1) wrong("an expectation is about one of entity, value, event, scene or quit");
    if (e.contains("entity") && !e["entity"].is_string()) wrong("\"entity\" must be a name");
    if (e.contains("event")) return;
    if ((e.contains("property") || e.contains("script") || e.contains("value")) && !compared) wrong("say what the value should be: is, isNot, atLeast, atMost or contains");
    if (e.contains("entity") && !compared && !e.contains("exists") && !e.contains("near")) wrong("say what to expect of the entity: exists, near, or a property or script value with is, isNot, atLeast, atMost or contains");
    if (compared && !e.contains("property") && !e.contains("script") && !e.contains("value")) wrong("say which value to compare: property, script or value");
}

void checkStep(const json& s, const json& players) {
    onlyKeys(s, {"player", "hold", "move", "seconds", "click", "type", "until", "expect", "picture", "note"}, "a step");
    if (s.contains("player") && std::ranges::find(players, s["player"]) == players.end()) wrong("\"player\" must be one of the \"players\" of the test");
    const bool play = s.contains("hold") || s.contains("move") || s.contains("seconds") || s.contains("until");
    if (static_cast<int>(play) + static_cast<int>(s.contains("click")) + static_cast<int>(s.contains("type")) + static_cast<int>(s.contains("expect")) + static_cast<int>(s.contains("picture")) != 1) wrong("a step is one of hold/move/until with seconds, click, type, expect or picture");
    if (s.contains("picture") && (!s["picture"].is_string() || s["picture"].get<std::string>().empty() || s["picture"].get<std::string>().find_first_of("/\\:*?\"<>|") != std::string::npos)) wrong("\"picture\" must be a name that a file can have");
    const bool keeps = s.contains("player") && !s.contains("seconds") && !s.contains("until");
    if (play && !keeps && !s.contains("seconds")) wrong("say for how many \"seconds\"");
    if (play && !keeps && !(s["seconds"].is_number() && s["seconds"].get<float>() > 0.0f && s["seconds"].get<float>() <= kMaxSeconds)) wrong("\"seconds\" must be more than 0 and at most 600");
    for (const char* key : {"click", "type"}) if (s.contains(key) && !s[key].is_string()) wrong(std::string("\"") + key + "\" must be a text");
    for (const char* key : {"until", "expect"}) if (s.contains(key)) checkExpectation(s[key]);
}

void check(const json& t) {
    onlyKeys(t, {"about", "scene", "players", "delay", "loss", "steps", "allowErrors"}, "a test");
    const json players = t.value("players", json::array());
    if (!players.is_array() || players.size() > TestPlayers::kMost || std::ranges::any_of(players, [](const json& p) { return !p.is_string() || p == ""; })) wrong("\"players\" must be up to " + std::to_string(TestPlayers::kMost) + " names of players who join");
    for (const char* key : {"delay", "loss"}) {
        if (!t.contains(key)) continue;
        if (players.empty()) wrong(std::string("\"") + key + "\" is for tests with \"players\"");
        if (!t[key].is_number() || t[key].get<float>() < 0.0f || t[key].get<float>() > (key[0] == 'd' ? 1000.0f : 50.0f)) wrong(key[0] == 'd' ? "\"delay\" must be from 0 to 1000 milliseconds" : "\"loss\" must be from 0 to 50 percent");
    }
    if (!t.contains("scene") || !t["scene"].is_string()) wrong("a test needs a \"scene\"");
    if (!t.contains("steps") || !t["steps"].is_array() || t["steps"].empty()) wrong("a test needs \"steps\"");
    for (size_t i = 0; i < t["steps"].size(); ++i) {
        try {
            checkStep(t["steps"][i], players);
        } catch (const std::exception& e) {
            wrong("step " + std::to_string(i + 1) + ": " + e.what());
        }
    }
}

// "" if the value is as expected. Numbers may be off by a thousandth; lists are compared one by one.
std::string compare(const json& value, const json& e, const std::string& what) {
    const std::string now = what + " is " + value.dump();
    const std::function<bool(const json&, const json&)> same = [&](const json& a, const json& b) {
        if (a.is_number() && b.is_number()) return std::abs(a.get<double>() - b.get<double>()) <= 1e-3 * std::max(1.0, std::abs(b.get<double>()));
        if (a.is_array() && b.is_array()) return a.size() == b.size() && std::equal(a.begin(), a.end(), b.begin(), same);
        return a == b;
    };
    const auto each = [&](const json& limit, const char* key, auto holds) {
        if (value.is_number() && limit.is_number()) return holds(value.get<double>(), limit.get<double>());
        if (!value.is_array() || !limit.is_array() || value.size() != limit.size()) wrong(now + ", which \"" + key + "\" cannot compare with " + limit.dump());
        for (size_t i = 0; i < value.size(); ++i) if (!value[i].is_number() || !limit[i].is_number() || !holds(value[i].get<double>(), limit[i].get<double>())) return false;
        return true;
    };
    if (e.contains("is") && !same(value, e["is"])) return now + ", not " + e["is"].dump();
    if (e.contains("isNot") && same(value, e["isNot"])) return now;
    if (e.contains("atLeast") && !each(e["atLeast"], "atLeast", [](double a, double b) { return a >= b - 1e-6; })) return now + ", less than " + e["atLeast"].dump();
    if (e.contains("atMost") && !each(e["atMost"], "atMost", [](double a, double b) { return a <= b + 1e-6; })) return now + ", more than " + e["atMost"].dump();
    if (e.contains("contains")) {
        const json& part = e["contains"];
        if (value.is_string() && part.is_string()) {
            if (value.get<std::string>().find(part.get<std::string>()) == std::string::npos) return now + ", without " + part.dump();
        } else if (!value.is_array() || std::ranges::none_of(value, [&](const json& v) { return same(v, part); })) return now + ", without " + part.dump();
    }
    return "";
}

class Play {
public:
    // `pictures`: or null; `folder`: for those of this test.
    Play(const Project& project, const json& test, Result& result, Pictures* pictures, std::string folder) : project_(project), test_(test), result_(result), pictures_(pictures), folder_(std::move(folder)) {
        const std::string path = project.path(test["scene"].get<std::string>());
        std::error_code   ec;
        if (!fs::is_regular_file(files::toPath(path), ec)) wrong("there is no scene " + test["scene"].get<std::string>());
        SceneState  state;
        std::string message;
        if (!loadScene(path, state, camera_, message)) wrong("the scene cannot be opened: " + message);
        if (!message.empty()) result_.log.push_back("Warning: " + message);
        scene_.load(std::move(state));
        game_.emplace(scene_, camera_, nullptr, path);
        game_->setScreen({1920.0f, 1080.0f});
        sides_.push_back({"", &scene_, &*game_});
        if (!test.contains("players") || test["players"].empty()) return;
        network::Session::pretend(static_cast<int>(test.value("delay", 0.0f)), test.value("loss", 0.0f));
        players_.emplace(*game_, [path](Scene& scene, Camera& camera, std::string& problem) {
            SceneState state;
            if (!loadScene(path, state, camera, problem)) return false;
            scene.load(std::move(state));
            return problem.clear(), true;
        }, path);
    }
    ~Play() {
        if (players_) network::Session::pretend(0, 0.0f);
    }

    void run() {
        if (players_) for (const json& name : test_["players"]) {  // one after another, so that their numbers are the same each time
            std::string                problem;
            TestPlayers::Player* const p = players_->add(name.get<std::string>(), problem);
            if (!p) wrong(name.get<std::string>() + " cannot join: " + problem);
            sides_.push_back({p->name, &p->scene, p->game.get()});
            Side* const side = &sides_.back();
            for (int i = 0; i < 600 && p->game->session().state() == network::Session::State::Joining; ++i) if (!(problem = advance(0.0f, {}, {}, nullptr)).empty()) break;
            if (problem.empty() && (!players_->find(side->name) || p->game->session().state() != network::Session::State::Joined)) problem = "it could not join the game";
            if (!problem.empty()) {
                result_.problem = side->name + ": " + problem;
                return takeEvents();
            }
        }
        const json& steps = test_["steps"];
        for (size_t i = 0; i < steps.size(); ++i) {
            result_.step = static_cast<int>(i + 1);
            if (std::string problem = step(steps[i]); !problem.empty()) {
                result_.problem = "step " + std::to_string(i + 1) + ": " + problem;
                break;
            }
        }
        if (result_.problem.empty()) result_.step = 0;
        takeEvents();
        result_.gameSeconds = played_;
    }

private:
    // The game as one of the players has it.
    struct Side {
        std::string              name;  // "" = the one that the test begins with
        Scene*                   scene = nullptr;
        Runtime*                 game  = nullptr;
        uint64_t                 told  = 0;
        std::vector<oryn::Event> seen;
    };

    std::string step(const json& s) {
        now_ = 0;
        if (s.contains("player")) {
            const std::string name = s["player"].get<std::string>();
            while (now_ < sides_.size() && sides_[now_].name != name) ++now_;
            if (now_ == sides_.size() || !players_->find(name)) return name + " has left the game";
        }
        const std::string problem = stepOf(s);
        return problem.empty() || now_ == 0 ? problem : "for " + sides_[now_].name + ", " + problem;
    }

    std::string stepOf(const json& s) {
        Runtime* const game  = sides_[now_].game;  // of whom the step is about
        const Scene&   scene = *sides_[now_].scene;
        if (s.contains("click")) {
            const oryn::Entity e = game->game().find(s["click"].get<std::string>());
            if (!e.exists()) return "there is no \"" + s["click"].get<std::string>() + "\" to click";
            std::string problem;
            game->layoutUi();
            if (!game->click(e.id(), problem)) return "\"" + s["click"].get<std::string>() + "\" cannot be clicked: " + problem;
            return advance(0.0f, {}, {}, nullptr);
        }
        if (s.contains("type")) {
            game->type(s["type"].get<std::string>());
            return advance(0.0f, {}, {}, nullptr);
        }
        if (s.contains("expect")) return problemOf(s["expect"]);
        if (s.contains("picture")) {
            if (!pictures_) return "";
            const std::string file = files::normalized(folder_ + "/" + s["picture"].get<std::string>() + ".png");
            pictures_->keep(*game, *sides_[now_].scene, now_ == 0 ? camera_ : players_->find(sides_[now_].name)->camera, file);
            result_.pictures.push_back(file);
            return "";
        }

        std::map<std::string, glm::vec2> actions;
        std::optional<glm::vec2>         move;
        const json                       hold = s.value("hold", json::object());
        if (!hold.is_object()) return "\"hold\" must be an object of actions";
        for (const auto& [name, value] : hold.items()) {
            if (!scene.environment.input.find(name)) {
                std::string known;
                for (const InputAction& a : scene.environment.input.actions) known += (known.empty() ? "" : ", ") + a.name;
                return "there is no action \"" + name + "\"; there are " + known;
            }
            if (value.is_boolean()) actions[name] = {value.get<bool>() ? 1.0f : 0.0f, 0.0f};
            else if (value.is_number()) actions[name] = {value.get<float>(), 0.0f};
            else if (value.is_array() && value.size() == 2 && value[0].is_number() && value[1].is_number()) actions[name] = {value[0].get<float>(), value[1].get<float>()};
            else return "the action \"" + name + "\" needs true, a number or 2 numbers";
        }
        if (s.contains("move")) {
            const json& m = s["move"];
            if (!m.is_array() || m.size() != 2 || !m[0].is_number() || !m[1].is_number()) return "\"move\" must be [x, z]";
            move = glm::vec2(m[0].get<float>(), m[1].get<float>());
        }
        const json* const until = s.contains("until") ? &s["until"] : nullptr;
        if (now_ == 0) return advance(s["seconds"].get<float>(), actions, move, until);
        TestPlayers::Player& p = *players_->find(sides_[now_].name);
        p.held                 = actions;
        p.move                 = move;
        if (!s.contains("seconds")) return "";  // until the next step of this player
        const std::string name = p.name, problem = advance(s["seconds"].get<float>(), {}, {}, until);
        if (TestPlayers::Player* still = players_->find(name)) still->held.clear(), still->move.reset();
        return problem;
    }

    // At least one frame.
    std::string advance(float seconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& move, const json* until) {
        if (played_ + seconds > kMaxSeconds) return "the test takes longer than 600 seconds";
        std::string last, error;
        bool        met = false;
        game_->step(std::max(seconds, 1.0f / 60.0f), actions, move, [&] {
            played_ += 1.0f / 60.0f;
            if (players_) players_->update(1.0f / 60.0f);
            if (pictures_) pictures_->show(*game_, scene_, camera_);  // each frame, as smoke and shadows need those before
            takeEvents();
            if (!error_.empty() && !test_.value("allowErrors", false)) return true;
            if (now_ > 0 && !players_->find(sides_[now_].name)) return true;
            if (until) met = (last = problemOf(*until)).empty();
            return met || game_->quitRequested();
        });
        if (!error_.empty() && !test_.value("allowErrors", false)) return "a script has failed: " + error_;
        if (until && !met) return "after " + shortly(seconds) + " seconds, " + last;
        return "";
    }

    static std::string shortly(float v) {
        char text[32];
        std::snprintf(text, sizeof(text), "%g", static_cast<double>(v));
        return text;
    }

    void takeEvents() {
        for (Side& s : sides_) {
            if (!s.name.empty() && !players_->find(s.name)) continue;  // gone, with the game
            const auto&       events = s.game->events();
            const uint64_t    first  = s.game->eventCount() - events.size();
            const std::string who    = s.name.empty() ? "" : s.name + ": ";
            for (size_t i = static_cast<size_t>(std::max(s.told, first) - first); i < events.size(); ++i) {
                const oryn::Event& e = events[i];
                s.seen.push_back(e);
                if (e.type == oryn::Event::Type::Error && error_.empty()) error_ = who + e.text;
                if (e.type != oryn::Event::Type::Error && e.type != oryn::Event::Type::Log) continue;
                result_.log.push_back((e.type == oryn::Event::Type::Error ? "Error: " : "") + who + e.text);
                if (result_.log.size() > kLines) result_.log.erase(result_.log.begin());
            }
            s.told = s.game->eventCount();
            if (s.seen.size() > 100'000) s.seen.erase(s.seen.begin(), s.seen.begin() + 50'000);
        }
    }

    // What is not as expected; "" if all is.
    //   {"entity": "Door", "exists": false}
    //   {"entity": "Player", "near": "Goal" or [x, y, z], "within": 1.5}
    //   {"entity": "Score", "property": "ui.text", ...}: position (in the world), rotation, velocity, or component.name as in scene files
    //   {"entity": "Player", "script": "gems", ...}: self.gems of a script of the entity
    //   {"value": "level", ...}: of game.set_value() or of game.data
    //   {"event": "triggerEnter", "entity": "Goal", "text": "part of its text", "count": 2}: at least so often since the start
    //   {"scene": "Level 2"}, {"quit": true}
    // ... is one or more of is, isNot, atLeast, atMost and contains.
    std::string problemOf(const json& e) {
        Runtime* const game  = sides_[now_].game;
        const Scene&   scene = *sides_[now_].scene;
        if (e.contains("event")) return eventProblem(e);
        oryn::Game& api = game->game();
        if (e.contains("scene")) return api.scene() == e["scene"].get<std::string>() ? "" : "the scene is \"" + api.scene() + "\", not " + e["scene"].dump();
        if (e.contains("quit")) return game->quitRequested() == e["quit"].get<bool>() ? "" : game->quitRequested() ? "the game has ended" : "the game has not ended";
        if (e.contains("value")) {
            const std::string name  = e["value"].get<std::string>();
            const auto        value = api.value(name);
            json              j     = value ? SceneJson::toJson(*value) : json();
            if (!value) if (ScriptRunner* scripts = game->scripts()) j = scripts->value(0, name);
            return compare(j, e, "\"" + name + "\"");
        }
        const std::string  name = e["entity"].get<std::string>(), quoted = "\"" + name + "\"";
        const oryn::Entity x    = api.find(name);
        if (e.contains("exists")) {
            if (x.exists() != e["exists"].get<bool>()) return quoted + (x.exists() ? " exists" : " does not exist");
            if (!x.exists()) return "";
        }
        if (!x.exists()) return quoted + " does not exist";
        const entt::entity handle = scene.findById(x.id());
        if (e.contains("near")) {
            const glm::vec3 at = scene.world(handle).position;
            glm::vec3       to(0.0f);
            if (e["near"].is_string()) {
                const oryn::Entity other = api.find(e["near"].get<std::string>());
                if (!other.exists()) return e["near"].dump() + " does not exist";
                to = scene.world(scene.findById(other.id())).position;
            } else SceneJson::read(e, "near", to);
            const float distance = glm::distance(at, to), within = e.value("within", 1.0f);
            if (distance > within) return quoted + " is at " + SceneJson::toJson(at).dump() + ", " + shortly(distance) + " m from " + e["near"].dump() + " instead of at most " + shortly(within);
        }
        if (e.contains("script")) {
            const std::string of    = e["script"].get<std::string>();
            json              value;
            if (ScriptRunner* scripts = game->scripts()) value = scripts->value(x.id(), of);
            return compare(value, e, "self." + of + " of " + quoted);
        }
        if (e.contains("property")) {
            const std::string of = e["property"].get<std::string>();
            return compare(property(handle, x, of), e, "\"" + of + "\" of " + quoted);
        }
        return "";
    }

    json property(entt::entity e, const oryn::Entity& x, const std::string& name) {
        const Scene& scene = *sides_[now_].scene;
        if (name == "position") return SceneJson::toJson(scene.world(e).position);
        if (name == "rotation") return SceneJson::toJson(scene.world(e).asTransform().rotation);
        if (name == "velocity") return SceneJson::toJson(x.velocity());
        if (name == "speed") return glm::length(x.velocity());
        if (name == "animation") return x.animation();
        const size_t      dot  = name.find('.');
        const std::string key  = name.substr(0, dot);
        const auto        keys = SceneJson::keys();
        if (std::ranges::find(keys, key) == keys.end()) wrong("there is no property \"" + name + "\"; there are position, rotation, velocity, speed, animation, and those of components, such as ui.text");
        json value = SceneJson::component(scene, e, key, files::toPath(project_.folder));
        for (size_t at = dot; at != std::string::npos && !value.is_null();) {
            const size_t      next = name.find('.', at + 1);
            const std::string part = name.substr(at + 1, next == std::string::npos ? next : next - at - 1);
            json              v    = value.is_object() && value.contains(part) ? value[part] : json();
            value                  = std::move(v);
            at                     = next;
        }
        return value;
    }

    std::string eventProblem(const json& e) {
        takeEvents();
        const std::string type = e["event"].get<std::string>(), entity = e.value("entity", ""), text = e.value("text", "");
        bool              known = false;
        for (int t = 0; t < static_cast<int>(oryn::Event::Type::Count); ++t) known |= type == oryn::eventTypeName(static_cast<oryn::Event::Type>(t));
        if (!known) {
            std::string all;
            for (int t = 0; t < static_cast<int>(oryn::Event::Type::Count); ++t) all += (all.empty() ? "" : ", ") + std::string(oryn::eventTypeName(static_cast<oryn::Event::Type>(t)));
            wrong("there is no event \"" + type + "\"; there are " + all);
        }
        const auto count = std::ranges::count_if(sides_[now_].seen, [&](const oryn::Event& v) {
            return type == oryn::eventTypeName(v.type) && (entity.empty() || v.name == entity || v.otherName == entity) && (text.empty() || v.text.find(text) != std::string::npos);
        });
        const int wanted = e.value("count", 1);
        if (wanted == 0 ? count == 0 : count >= wanted) return "";
        const std::string what = "the event " + type + (entity.empty() ? "" : " of \"" + entity + "\"") + (text.empty() ? "" : " with \"" + text + "\"");
        if (wanted == 0) return what + " has happened";
        return count == 0 ? what + " has not happened" : what + " has happened only " + std::to_string(count) + " times";
    }

    const Project&           project_;
    const json&              test_;
    Result&                  result_;
    Scene                    scene_;
    Camera                   camera_;
    std::optional<Runtime>   game_;
    std::optional<TestPlayers> players_;  // if there are any; they go before the game
    std::deque<Side>         sides_;
    size_t                   now_    = 0;  // whose step it is
    float                    played_ = 0.0f;
    std::string              error_;
    Pictures*                pictures_ = nullptr;
    std::string              folder_;
};

}  // namespace

json toJson(const Result& r) {
    return {{"file", r.file}, {"about", r.about}, {"passed", r.problem.empty()}, {"problem", r.problem}, {"step", r.step}, {"gameSeconds", r.gameSeconds}, {"seconds", r.seconds}, {"pictures", r.pictures}, {"log", r.log}};
}

Result fromJson(const json& j) {
    return {j.at("file").get<std::string>(), j.at("about").get<std::string>(), j.at("problem").get<std::string>(), j.at("step").get<int>(), j.at("gameSeconds").get<float>(), j.at("seconds").get<float>(), j.value("pictures", std::vector<std::string>()), j.at("log").get<std::vector<std::string>>()};
}

std::vector<std::string> find(const Project& project) {
    std::vector<std::string> list;
    std::error_code          ec;
    for (fs::recursive_directory_iterator it(files::toPath(project.path(kFolder)), fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        const std::string path = files::normalized(files::toUtf8(it->path()));
        if (it->is_regular_file(ec) && files::extension(path) == kExtension) list.push_back(project.relative(path));
    }
    std::ranges::sort(list);
    return list;
}

std::string problem(const json& test) {
    try {
        check(test);
        return "";
    } catch (const std::exception& e) {
        return e.what();
    }
}

std::vector<Result> run(const Project& project, const std::vector<std::string>& list, const std::function<void(const Result&)>& done, const Photographer& photographer) {
    std::unique_ptr<Pictures> pictures;
    // Saved games and settings of the player stay out of it.
    const fs::path  own = fs::temp_directory_path() / ("oryn_tests_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    std::error_code ec;
    fs::create_directories(own, ec);
    std::vector<Result> results;
    for (const std::string& file : list) {
        Runtime::keepSaves(files::toUtf8(own / std::to_string(results.size())), project.folder);
        Runtime::keepSettings(project.allSettings(), "");
        Runtime::keepTexts(project.texts.empty() ? "" : project.path(project.texts));
        Result& r        = results.emplace_back();
        r.file           = file;
        const auto start = std::chrono::steady_clock::now();
        try {
            std::ifstream in(files::toPath(project.path(file)), std::ios::binary);
            if (!in) wrong("the file cannot be read");
            const std::string text(std::istreambuf_iterator<char>(in), {});
            const json        test = SceneJson::harmless(text) ? jsontext::parse<json>(text) : json();
            if (test.is_null()) wrong("the file is not valid JSON");
            check(test);
            r.about = test.value("about", "");
            Runtime::keepMultiplayer(test.contains("players") ? project.multiplayer : Project::Multiplayer{}, project.name);
            const bool wanted = !photographer.folder.empty() && photographer.make && std::ranges::any_of(test["steps"], [](const json& s) { return s.contains("picture"); });
            if (wanted && !pictures) pictures = photographer.make();
            const std::string name = file.starts_with(std::string(kFolder) + "/") ? file.substr(std::strlen(kFolder) + 1) : file;
            Play(project, test, r, wanted ? pictures.get() : nullptr, photographer.folder + "/" + name.substr(0, name.size() - std::strlen(kExtension))).run();
        } catch (const std::exception& e) {
            r.problem = (r.step ? "step " + std::to_string(r.step) + ": " : "") + e.what();
        }
        r.seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
        if (done) done(r);
    }
    fs::remove_all(own, ec);
    return results;
}

}  // namespace gametest
