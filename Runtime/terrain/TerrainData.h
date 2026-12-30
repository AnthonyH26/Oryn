#pragma once

// The ground of a landscape: heights on a square grid, and how much there is of each material. It never changes; whoever shapes it makes a new
// one, which shares all tiles that are still the same. So undo, play mode and copies cost next to nothing, and the renderer, physics and the
// walkable ground see at once where something has changed.

#include <glm/glm.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class TerrainData;
using TerrainPtr = std::shared_ptr<const TerrainData>;

class TerrainData {
public:
    static constexpr int kTile      = 64;  // samples along the side of a tile
    static constexpr int kMostTiles = 64;  // along the side of a terrain
    static constexpr int kLayers    = 8;   // materials
    static constexpr float kPrecision = 1024.0f;  // heights are multiples of 1 m / this, so that files keep them exactly

    using Weights = std::array<uint8_t, kLayers>;  // of the materials; together 255
    struct Heights {
        std::array<float, kTile * kTile> at{};
        float                            low = 0.0f, high = 0.0f;
    };
    struct Paint {
        std::array<Weights, kTile * kTile> at;
    };

    uint64_t                                    form    = 0;     // another number for other heights
    uint64_t                                    painting = 0;    // another number for another paint
    int                                         tiles   = 0;     // along each side
    float                                       spacing = 1.0f;  // metres between two samples
    std::vector<std::shared_ptr<const Heights>> heights;         // by row; never null
    std::vector<std::shared_ptr<const Paint>>   paint;           // null: only the first material

    int   side() const { return tiles * kTile; }  // samples
    float size() const { return static_cast<float>(side() - 1) * spacing; }  // metres
    int   tileAt(int x, int z) const { return z / kTile * tiles + x / kTile; }

    // At a sample; beyond the edge, the nearest one.
    float   height(int x, int z) const;
    Weights weights(int x, int z) const;

    // At a place in metres from the middle, on the triangles that are drawn and collided with. Beyond the edge, the nearest one.
    float     heightAt(const glm::vec2& place) const;
    glm::vec3 normalAt(const glm::vec2& place) const;
    Weights   weightsAt(const glm::vec2& place) const;  // of the nearest sample
    bool      contains(const glm::vec2& place) const;
    glm::vec2 toSamples(const glm::vec2& place) const { return place / spacing + static_cast<float>(side() - 1) * 0.5f; }
    glm::vec2 toPlace(const glm::vec2& samples) const { return (samples - static_cast<float>(side() - 1) * 0.5f) * spacing; }

    float low() const;  // the lowest and the highest place
    float high() const;
    bool  painted() const;

    // How far along the ray, in lengths of `direction`, or nothing.
    std::optional<float> raycast(const glm::vec3& from, const glm::vec3& direction, float farthest) const;
};

namespace terrain {

enum class Op : int { Raise, Smooth, Flatten, Roughen, Paint, Count };
const char* name(Op op);

// Something round that moves over the ground, or lies along a line.
struct Brush {
    Op    op       = Op::Raise;
    float radius   = 8.0f;   // metres
    float falloff  = 0.7f;   // the part of the radius over which it fades out: 0 = hard edge
    float strength = 1.0f;   // Raise and Roughen: metres, also negative. The others: 0 to 1 = all the way
    int   layer    = 0;      // Paint
    float grain    = 6.0f;   // Roughen: metres of a bump
    // From the middle of the terrain: x and z where it works, y the height that Flatten makes there. Several ones are a line.
    std::vector<glm::vec3> line;
};
TerrainPtr apply(const TerrainPtr& ground, const Brush& brush);

// All between them, softly.
struct Rule {
    int       layer = 0;
    float     minSlope = 0.0f, maxSlope = 90.0f;      // degrees
    float     minHeight = -1e6f, maxHeight = 1e6f;    // metres
    float     patches = 1.0f;                         // the part of the area, in random patches
    float     strength = 1.0f;
    uint32_t  seed = 1;
};
TerrainPtr paint(const TerrainPtr& ground, const Rule& rule);

struct Landscape {
    uint32_t seed      = 1;
    float    height    = 30.0f;   // metres between the lowest and highest places, about
    float    hills     = 150.0f;  // metres from one hill to the next
    float    roughness = 0.45f;   // 0 = only gentle hills, 1 = rugged
    float    ridges    = 0.0f;    // 0 = round hills, 1 = mountains with sharp crests
    float    erosion   = 0.3f;    // 0 to 1: how long rain has washed it out
    float    flat      = 0.0f;    // metres around the middle that stay flat, to build on
};
TerrainPtr landscape(const TerrainPtr& ground, const Landscape& what);  // keeps the size and the paint

TerrainPtr flat(int tiles, float spacing, float height = 0.0f);
TerrainPtr standard();  // what a new one starts with: flat, 256 m long
TerrainPtr resized(const TerrainPtr& ground, int tiles, float spacing);  // the same landscape around the middle, with more or less at the edges
// Heights from 0 to 1 by row, stretched over the whole terrain.
TerrainPtr fromPicture(const TerrainPtr& ground, const std::vector<float>& values, int width, int height, float low, float high);
void       removeLayer(TerrainPtr& ground, int layer);  // those above it move down, and what is beneath it is seen

// Files hold any number of terrains. Both throw std::runtime_error. A file that has just these already is left alone.
void                    save(const std::string& path, const std::vector<TerrainPtr>& grounds);
std::vector<TerrainPtr> load(const std::string& path);
std::optional<std::pair<std::string, size_t>> origin(const TerrainPtr& ground);  // the file and part that has just this one, if known
bool                    known(const std::string& path);  // that this program has read or written it
void                    moved(const std::string& from, const std::string& to);  // the file has another name now

}  // namespace terrain
