#include "measure/Measure.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <stdexcept>

namespace measure {
namespace {

// Parts of others, such as the shadows, are only told, as is what depends on the disk.
struct Judged {
    const char* name;
    const char* unit;
    double      share, least;  // by how much it has to be worse: both
};
constexpr Judged kJudged[] = {{"game", "ms", 0.2, 0.15}, {"drawing", "ms", 0.2, 0.15}, {"graphics", "ms", 0.15, 0.2}, {"gpuMemory", "MB", 0.15, 10.0}};

std::string shown(double v) {
    char text[32];
    std::snprintf(text, sizeof(text), v < 10.0 ? "%.2f" : v < 100.0 ? "%.1f" : "%.0f", v);
    return text;
}

}  // namespace

nlohmann::json toJson(const Results& r) {
    nlohmann::json scenes = nlohmann::json::object();
    for (const auto& [name, numbers] : r.scenes) for (const auto& [what, v] : numbers) scenes[name][what] = std::round(v * 1000.0) / 1000.0;
    return {{"version", 1}, {"computer", r.computer}, {"width", r.width}, {"height", r.height}, {"quality", r.quality}, {"scenes", scenes}};
}

Results fromJson(const nlohmann::json& j) {
    if (!j.is_object() || j.value("version", 0) != 1) throw std::runtime_error("These are not results of --measure");
    Results r;
    r.computer = j.at("computer").get<std::string>();
    r.width    = j.at("width").get<int>();
    r.height   = j.at("height").get<int>();
    r.quality  = j.at("quality").get<std::string>();
    r.scenes   = j.at("scenes").get<std::map<std::string, Numbers>>();
    return r;
}

void keepBest(Numbers& best, const Numbers& other) {
    for (const auto& [what, v] : other) {
        const auto [at, added] = best.emplace(what, v);
        if (!added) at->second = std::min(at->second, v);
    }
}

std::vector<std::string> worse(const Results& before, const Results& now) {
    std::vector<std::string> out;
    for (const auto& [name, numbers] : now.scenes) {
        const auto old = before.scenes.find(name);
        if (old == before.scenes.end()) continue;
        for (const Judged& j : kJudged) {
            const auto a = old->second.find(j.name), b = numbers.find(j.name);
            if (a == old->second.end() || b == numbers.end() || b->second <= a->second * (1.0 + j.share) || b->second <= a->second + j.least) continue;
            out.push_back(name + ": " + j.name + " " + shown(b->second) + " " + j.unit + " instead of " + shown(a->second));
        }
    }
    return out;
}

}  // namespace measure
