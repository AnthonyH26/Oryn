#pragma once

#include "project/Project.h"

#include <nlohmann/json.hpp>

#include <map>
#include <string>
#include <vector>

// How fast the scenes of a project run on this computer: each is played for some seconds in exact steps, always with the same
// size and quality, as fast as it can and without being seen. Other programs only ever make it slower, so each scene
// runs several times, and the best one counts. A file with the results shows later whether something has become slower.
namespace measure {

struct Options {
    Project                  project;
    std::vector<std::string> scenes;   // relative to the project; empty = all of them
    std::string              quality;  // "" = High
    std::string              output;   // file for the results; "" = none
    std::string              compare;  // file with earlier ones; "" = none
};

// Milliseconds and megabytes. What a frame takes is the average without the highest and the lowest tenth.
using Numbers = std::map<std::string, double>;
struct Results {
    std::string                    computer;  // graphics card with its driver, and processor
    int                            width = 0, height = 0;
    std::string                    quality;
    std::map<std::string, Numbers> scenes;
};

nlohmann::json toJson(const Results& r);
Results        fromJson(const nlohmann::json& j);  // throws std::exception

// What is slower or larger than before, by more than chance does: one line for each, such as "scenes/A.scene: game 2.1 ms instead of 1.4".
std::vector<std::string> worse(const Results& before, const Results& now);
void                     keepBest(Numbers& best, const Numbers& other);

// Tells what it finds on the console. Returns whether nothing has become slower. Throws std::exception.
bool run(const Options& options);

}  // namespace measure
