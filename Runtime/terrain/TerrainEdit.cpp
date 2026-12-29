#include "terrain/TerrainEdit.h"

#include "assets/Files.h"
#include "assets/Image.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

using json = nlohmann::ordered_json;

namespace {

float number(const json& j, const char* key, float otherwise, float min, float max) {
    const auto it = j.find(key);
    if (it == j.end() || it->is_null()) return otherwise;
    if (!it->is_number()) throw std::runtime_error(std::string("\"") + key + "\" must be a number");
    const float v = it->get<float>();
    if (!std::isfinite(v)) throw std::runtime_error(std::string("\"") + key + "\" is out of range");
    return std::clamp(v, min, max);
}

void range(const json& j, const char* key, float& low, float& high) {
    const auto it = j.find(key);
    if (it == j.end() || it->is_null()) return;
    if (!it->is_array() || it->size() != 2) throw std::runtime_error(std::string("\"") + key + "\" must be [from, to]");
    if (!(*it)[0].is_null()) low = (*it)[0].get<float>();
    if (!(*it)[1].is_null()) high = (*it)[1].get<float>();
}

}  // namespace

int terrain::layerNamed(const Terrain& land, const json& layer) {
    std::string known;
    for (size_t i = 0; i < land.layers.size(); ++i) {
        if (layer.is_number_integer() ? layer.get<int64_t>() == static_cast<int64_t>(i) : layer.is_string() && layer.get<std::string>() == land.layers[i].name) return static_cast<int>(i);
        known += (i ? ", " : "") + land.layers[i].name;
    }
    throw std::runtime_error("the terrain has no layer " + layer.dump() + "; it has " + known);
}

void terrain::edit(Terrain& land, const WorldTransform& at, const json& j, const std::filesystem::path& baseDir) {
    if (!j.is_object() || !j.contains("op") || !j["op"].is_string()) throw std::runtime_error("each change needs an \"op\"");
    const std::string op = j["op"].get<std::string>();
    if (op == "landscape") {
        Landscape l;
        l.seed      = static_cast<uint32_t>(number(j, "seed", 1.0f, 0.0f, 1e9f));
        l.height    = number(j, "height", l.height, 0.0f, 5000.0f) / at.scale.y;
        l.hills     = number(j, "hills", l.hills, 1.0f, 20000.0f) / at.scale.x;
        l.roughness = number(j, "roughness", l.roughness, 0.0f, 1.0f);
        l.ridges    = number(j, "ridges", l.ridges, 0.0f, 1.0f);
        l.erosion   = number(j, "erosion", l.erosion, 0.0f, 1.0f);
        l.flat      = number(j, "flat", l.flat, 0.0f, 10000.0f) / at.scale.x;
        land.ground = landscape(land.ground, l);
        return;
    }
    if (op == "cover") {
        Rule r;
        if (!j.contains("layer")) throw std::runtime_error("cover needs a \"layer\"");
        r.layer = layerNamed(land, j["layer"]);
        range(j, "slope", r.minSlope, r.maxSlope);
        range(j, "heights", r.minHeight, r.maxHeight);
        r.minHeight = (r.minHeight - at.position.y) / at.scale.y, r.maxHeight = (r.maxHeight - at.position.y) / at.scale.y;
        r.patches   = number(j, "patches", r.patches, 0.0f, 1.0f);
        r.strength  = number(j, "strength", r.strength, 0.0f, 1.0f);
        r.seed      = static_cast<uint32_t>(number(j, "seed", 1.0f, 0.0f, 1e9f));
        land.ground = paint(land.ground, r);
        return;
    }
    if (op == "heightMap") {
        if (!j.contains("file")) throw std::runtime_error("heightMap needs a \"file\"");
        const std::string path = files::normalized(files::toUtf8(baseDir / files::toPath(j["file"].get<std::string>())));
        const Greyscale   g    = loadGreyscale(path);
        const float       low = number(j, "low", 0.0f, -10000.0f, 10000.0f), high = number(j, "high", 100.0f, -10000.0f, 10000.0f);
        land.ground = fromPicture(land.ground, g.values, g.width, g.height, (low - at.position.y) / at.scale.y, (high - at.position.y) / at.scale.y);
        return;
    }

    Brush b;
    int   kind = 0;
    while (kind < static_cast<int>(Op::Count) && op != name(static_cast<Op>(kind))) ++kind;
    if (kind == static_cast<int>(Op::Count)) throw std::runtime_error("unknown op \"" + op + "\" (expected raise, smooth, flatten, roughen, paint, landscape, cover or heightMap)");
    b.op = static_cast<Op>(kind);
    if (std::abs((at.rotation * glm::vec3(0, 1, 0)).y) < 0.99f) throw std::runtime_error("a terrain that is tilted cannot be shaped like this");
    const bool metres = b.op == Op::Raise || b.op == Op::Roughen;
    b.radius   = number(j, "radius", b.radius, 0.1f, 10000.0f) / at.scale.x;
    b.falloff  = number(j, "falloff", b.falloff, 0.0f, 1.0f);
    b.strength = metres ? number(j, "strength", 1.0f, -5000.0f, 5000.0f) / at.scale.y : number(j, "strength", 1.0f, 0.0f, 1.0f);
    b.grain    = number(j, "grain", b.grain, 0.1f, 1000.0f) / at.scale.x;
    if (b.op == Op::Paint) {
        if (!j.contains("layer")) throw std::runtime_error("paint needs a \"layer\"");
        b.layer = layerNamed(land, j["layer"]);
    }
    if (j.contains("at") == j.contains("path")) throw std::runtime_error(op + " needs either \"at\": [x, z] or \"path\": a list of such places");
    const json places = j.contains("at") ? json::array({j["at"]}) : j["path"];
    if (!places.is_array() || places.empty() || places.size() > 1000) throw std::runtime_error("\"path\" must be a list of 1 to 1000 places");
    for (const json& p : places) {
        if (!p.is_array() || p.size() < 2 || p.size() > 3) throw std::runtime_error("a place is [x, z], or [x, y, z] with the height that flatten makes there");
        glm::vec3 w(p[0].get<float>(), at.position.y, p[p.size() - 1].get<float>());
        if (!std::isfinite(w.x) || !std::isfinite(w.z)) throw std::runtime_error("a place is out of range");
        glm::vec3 l = glm::conjugate(at.rotation) * (w - at.position) / at.scale;
        const bool  own    = p.size() == 3;
        const float height = own ? p[1].get<float>() : number(j, "height", 0.0f, -10000.0f, 10000.0f);
        l.y = own || j.contains("height") ? (height - at.position.y) / at.scale.y : land.ground->heightAt({l.x, l.z});  // as high as it is there
        b.line.push_back(l);
    }
    land.ground = terrain::apply(land.ground, b);
}
