#pragma once

#include <nlohmann/json.hpp>

#include <functional>
#include <memory>
#include <string>
#include <vector>

class  Runtime;
class  Scene;
class  Camera;
struct Project;

// Tests of games: files in the folder tests/ of a project that say what to do in a scene and what has to happen then. They run without a
// window, sound or graphics card, in exact steps of 1/60 s, so that the same test always takes the same course.
//
//     {"about": "The door opens with the key",
//      "scene": "scenes/Level 1.scene",
//      "steps": [{"hold": {"Move": [0, 1]}, "seconds": 2},
//                {"until": {"entity": "Door", "property": "position", "atLeast": [0, 2, 0]}, "seconds": 5},
//                {"click": "Continue"},
//                {"expect": {"entity": "Score", "property": "ui.text", "is": "1"}}]}
//
// A step: "hold" actions of the input mapping, or "move" [x, z] in the world for the player, for so many "seconds"; "click" a button or toggle;
// "type" a text; "until" something is as expected, for at most so many "seconds"; "expect" that it is so now. See problemOf() in the .cpp for
// what can be expected. "picture": a name keeps what the player sees now, if whoever runs the tests wants pictures: see Pictures. A script that stops with an error fails the test, unless "allowErrors" is true.
//
// With "players": ["Ben", "Cleo"], the game is hosted, or is a server if the project has only those, and they join before the first step. "player":
// "Ben" in a step makes it one of Ben, who sees another copy of the game; without "seconds", Ben holds the actions until the next step of theirs.
// "delay" in milliseconds for each message and "loss" in percent make the connection worse. Such tests take as long as they play.
namespace gametest {

using json = nlohmann::ordered_json;

constexpr const char* kExtension = ".test";
constexpr const char* kFolder    = "tests";
constexpr float       kMaxSeconds = 600.0f;  // of the game, for one test

struct Result {
    std::string              file, about;  // the file relative to the project
    std::string              problem;      // "" = passed
    int                      step = 0;     // that failed, from 1; 0 = none
    float                    gameSeconds = 0.0f, seconds = 0.0f;  // how long it was in the game, and for whoever waited
    std::vector<std::string> pictures;     // files that were written
    std::vector<std::string> log;          // the last lines that scripts printed, with errors
};
json   toJson(const Result& r);
Result fromJson(const json& j);

// Draws the game while it is tested. This needs a graphics card, so tests do without it unless they are asked for their pictures.
class Pictures {
public:
    virtual ~Pictures() = default;
    virtual void show(Runtime& game, Scene& scene, Camera& camera) = 0;                           // after each frame of a test that takes pictures
    virtual void keep(Runtime& game, Scene& scene, Camera& camera, const std::string& file) = 0;  // the present one, as a PNG. Throws std::exception
};
struct Photographer {
    std::string                                folder;  // gets tests/One.test's picture "fight" as One/fight.png; "" = no pictures
    std::function<std::unique_ptr<Pictures>()> make;    // called when the first test needs it
};

std::vector<std::string> find(const Project& project);  // all tests, relative to the project's folder
std::string              problem(const json& test);      // why this cannot be a test; "" if it can

// Runs them one after another, each in a game of its own. Nothing of the player, such as saved games and settings, is read or changed.
// The project has to be in use (Project::use()), and scripting installed if scripts should run. No other game may be running.
std::vector<Result> run(const Project& project, const std::vector<std::string>& files, const std::function<void(const Result&)>& done = {}, const Photographer& photographer = {});

}  // namespace gametest
