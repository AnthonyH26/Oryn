#include "terrain/TerrainData.h"

#include "assets/Files.h"
#include "assets/Image.h"
#include "core/Jobs.h"
#include "core/Noise.h"
#include "core/Profile.h"

#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <random>
#include <stdexcept>

namespace {

constexpr int kTile = TerrainData::kTile;

float exact(float h) { return std::round(std::clamp(h, -20000.0f, 20000.0f) * TerrainData::kPrecision) / TerrainData::kPrecision; }

void measure(TerrainData::Heights& t) {
    const auto [low, high] = std::minmax_element(t.at.begin(), t.at.end());
    t.low = *low, t.high = *high;
}

const TerrainData::Weights kFirst = {255, 0, 0, 0, 0, 0, 0, 0};

uint64_t nextForm() {
    static std::atomic<uint64_t> last{0};
    return ++last;
}

std::shared_ptr<TerrainData> copyOf(const TerrainPtr& ground) { return std::make_shared<TerrainData>(*ground); }

// Rounds so that they are 255 together.
TerrainData::Weights normalized(const std::array<float, TerrainData::kLayers>& w) {
    float sum = 0.0f;
    for (const float x : w) sum += x;
    if (sum <= 1e-6f) return kFirst;
    TerrainData::Weights out{};
    int                  left = 255;
    size_t               most = 0;
    for (size_t i = 0; i < w.size(); ++i) {
        out[i] = static_cast<uint8_t>(std::floor(w[i] / sum * 255.0f + 1e-3f));
        left -= out[i];
        if (w[i] > w[most]) most = i;
    }
    out[most] = static_cast<uint8_t>(out[most] + left);
    return out;
}

// All heights of a terrain in one piece, for what works on the whole of it.
std::vector<float> gather(const TerrainData& g) {
    const size_t       side = static_cast<size_t>(g.side());
    std::vector<float> all(side * side);
    jobs::parallelFor(side, 64, [&](size_t begin, size_t end) {
        for (size_t z = begin; z < end; ++z) for (size_t t = 0; t < static_cast<size_t>(g.tiles); ++t) {
            const auto& tile = *g.heights[z / kTile * static_cast<size_t>(g.tiles) + t];
            std::copy_n(&tile.at[(z % kTile) * kTile], kTile, &all[z * side + t * kTile]);
        }
    });
    return all;
}

void scatter(TerrainData& g, const std::vector<float>& all) {
    const size_t side = static_cast<size_t>(g.side()), tiles = static_cast<size_t>(g.tiles);
    g.heights.resize(tiles * tiles);
    g.painting = g.form = nextForm();
    jobs::parallelFor(tiles * tiles, 4, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            auto t = std::make_shared<TerrainData::Heights>();
            for (size_t z = 0; z < kTile; ++z) for (size_t x = 0; x < kTile; ++x) t->at[z * kTile + x] = exact(all[(i / tiles * kTile + z) * side + i % tiles * kTile + x]);
            measure(*t);
            if (g.heights[i] && g.heights[i]->at == t->at) continue;  // still shared
            g.heights[i] = std::move(t);
        }
    });
}

// Drops of water that run downhill, take earth with them where they are fast and leave it where they are slow.
void erode(std::vector<float>& h, int side, float spacing, float amount, uint32_t seed) {
    const auto at = [&](int x, int z) -> float& { return h[static_cast<size_t>(z) * static_cast<size_t>(side) + static_cast<size_t>(x)]; };
    // Slopes count, not heights, so that the size of the grid makes no difference.
    struct Here {
        float     height;
        glm::vec2 slope;
    };
    const auto look = [&](const glm::vec2& p) {
        const int   x = static_cast<int>(p.x), z = static_cast<int>(p.y);
        const float u = p.x - static_cast<float>(x), v = p.y - static_cast<float>(z);
        const float a = at(x, z), b = at(x + 1, z), c = at(x, z + 1), d = at(x + 1, z + 1);
        return Here{(a * (1 - u) + b * u) * (1 - v) + (c * (1 - u) + d * u) * v, {(b - a) * (1 - v) + (d - c) * v, (c - a) * (1 - u) + (d - b) * u}};
    };
    const auto put = [&](const glm::vec2& p, float earth) {
        const int   x = static_cast<int>(p.x), z = static_cast<int>(p.y);
        const float u = p.x - static_cast<float>(x), v = p.y - static_cast<float>(z);
        at(x, z) += earth * (1 - u) * (1 - v), at(x + 1, z) += earth * u * (1 - v), at(x, z + 1) += earth * (1 - u) * v, at(x + 1, z + 1) += earth * u * v;
    };
    const float edge = static_cast<float>(side) - 2.01f;
    constexpr int kSteps = 48;
    const auto    run = [&](glm::vec2 p) {
        glm::vec2 way(0.0f);
        float     speed = 1.0f, water = 1.0f, earth = 0.0f;
        for (int step = 0; step < kSteps; ++step) {
            const Here here = look(p);
            way             = way * 0.05f - here.slope * 0.95f;
            const float length = glm::length(way);
            if (length < 1e-6f) break;
            way /= length;
            const glm::vec2 next = p + way;
            if (next.x < 1.0f || next.y < 1.0f || next.x > edge || next.y > edge) break;
            const float fall     = look(next).height - here.height;  // negative: downhill
            const float capacity = std::max(-fall / spacing, 0.01f) * speed * water * 3.0f * spacing;
            if (fall > 0.0f || earth > capacity) {
                const float leave = fall > 0.0f ? std::min(fall, earth) : (earth - capacity) * 0.3f;
                put(p, leave), earth -= leave;
            } else {
                const float take = std::min((capacity - earth) * 0.25f, -fall);
                // Around it as well, or it would dig narrow holes.
                for (int dz = -1; dz <= 1; ++dz) for (int dx = -1; dx <= 1; ++dx) {
                    const glm::vec2 q = p + glm::vec2(dx, dz);
                    if (q.x < 0.0f || q.y < 0.0f || q.x > edge || q.y > edge) continue;
                    put(q, -take * (dx == 0 && dz == 0 ? 0.25f : dx == 0 || dz == 0 ? 0.125f : 0.0625f));
                }
                earth += take;
            }
            speed = std::sqrt(std::max(speed * speed - fall / spacing * 4.0f, 0.0f));
            water *= 0.97f;
            p = next;
        }
    };
    // On all cores, with the same result each time: blocks that rain at the same time are so far from each other that no drop of one gets to where one of another does.
    // Each block gets its rain a little at a time, so that none has all of it before its neighbours.
    constexpr int kBlock = 128, kRounds = 4;
    static_assert(kBlock > 2 * (kSteps + 3));
    const int                 blocks = (side + kBlock - 1) / kBlock;
    std::vector<std::mt19937> random;
    for (int i = 0; i < blocks * blocks; ++i) random.emplace_back(noise::hash(i, 0, seed));
    for (int turn = 0; turn < kRounds * 4; ++turn) {
        std::vector<int> now;
        for (int i = 0; i < blocks * blocks; ++i) if (i % blocks % 2 + i / blocks % 2 * 2 == turn % 4) now.push_back(i);
        jobs::parallelFor(now.size(), 1, [&](size_t begin, size_t end) {
            for (size_t k = begin; k < end; ++k) {
                std::mt19937&   own  = random[static_cast<size_t>(now[k])];
                const auto      part = [&] { return static_cast<float>(own()) / 4294967296.0f; };
                const glm::vec2 low  = glm::max(glm::vec2(now[k] % blocks, now[k] / blocks) * static_cast<float>(kBlock), glm::vec2(1.0f));
                const glm::vec2 high = glm::min(glm::vec2(now[k] % blocks + 1, now[k] / blocks + 1) * static_cast<float>(kBlock), glm::vec2(edge));
                if (high.x <= low.x || high.y <= low.y) continue;
                const auto drops = static_cast<size_t>((high.x - low.x) * (high.y - low.y) * 0.6f * amount / static_cast<float>(kRounds) + part());
                for (size_t n = 0; n < drops; ++n) {
                    const float x = part(), z = part();
                    run(glm::mix(low, high, glm::vec2(x, z)));
                }
            }
        });
    }
}

// How far a place is from a line, and the height that the line has there.
struct Near {
    float distance, height;
};
Near nearest(const std::vector<glm::vec3>& line, const glm::vec2& p) {
    Near best{glm::distance(p, glm::vec2(line[0].x, line[0].z)), line[0].y};
    for (size_t i = 0; i + 1 < line.size(); ++i) {
        const glm::vec2 a(line[i].x, line[i].z), b(line[i + 1].x, line[i + 1].z), ab = b - a;
        const float     length = glm::dot(ab, ab), t = length > 0.0f ? std::clamp(glm::dot(p - a, ab) / length, 0.0f, 1.0f) : 0.0f;
        const float     d = glm::distance(p, a + ab * t);
        if (d < best.distance) best = {d, glm::mix(line[i].y, line[i + 1].y, t)};
    }
    return best;
}

void checkSize(int tiles, float spacing) {
    if (tiles < 1 || tiles > TerrainData::kMostTiles) throw std::runtime_error("a terrain has 1 to " + std::to_string(TerrainData::kMostTiles) + " tiles of 64 samples along each side");
    if (!(spacing >= 0.1f && spacing <= 100.0f)) throw std::runtime_error("the samples of a terrain are 0.1 to 100 metres apart");
}

}  // namespace

// ---------------------------------------------------------------------------
// Reading
// ---------------------------------------------------------------------------

float TerrainData::height(int x, int z) const {
    x = std::clamp(x, 0, side() - 1), z = std::clamp(z, 0, side() - 1);
    return heights[static_cast<size_t>(tileAt(x, z))]->at[static_cast<size_t>(z % kTile * kTile + x % kTile)];
}

TerrainData::Weights TerrainData::weights(int x, int z) const {
    x = std::clamp(x, 0, side() - 1), z = std::clamp(z, 0, side() - 1);
    const auto& tile = paint[static_cast<size_t>(tileAt(x, z))];
    return tile ? tile->at[static_cast<size_t>(z % kTile * kTile + x % kTile)] : kFirst;
}

float TerrainData::heightAt(const glm::vec2& place) const {
    const float     last = static_cast<float>(side() - 1);
    const glm::vec2 s    = glm::clamp(toSamples(place), glm::vec2(0.0f), glm::vec2(last));
    const int       x = std::min(static_cast<int>(s.x), side() - 2), z = std::min(static_cast<int>(s.y), side() - 2);
    const float     u = s.x - static_cast<float>(x), v = s.y - static_cast<float>(z);
    const float     a = height(x, z), d = height(x + 1, z + 1);
    // Each square is split from (0, 0) to (1, 1).
    if (u >= v) return a + (height(x + 1, z) - a) * u + (d - height(x + 1, z)) * v;
    return a + (height(x, z + 1) - a) * v + (d - height(x, z + 1)) * u;
}

glm::vec3 TerrainData::normalAt(const glm::vec2& place) const {
    const glm::vec2 dx(spacing, 0.0f), dz(0.0f, spacing);
    return glm::normalize(glm::vec3(heightAt(place - dx) - heightAt(place + dx), 2.0f * spacing, heightAt(place - dz) - heightAt(place + dz)));
}

TerrainData::Weights TerrainData::weightsAt(const glm::vec2& place) const {
    const glm::ivec2 s = glm::ivec2(glm::round(glm::clamp(toSamples(place), glm::vec2(0.0f), glm::vec2(static_cast<float>(side())))));
    return weights(s.x, s.y);
}

bool TerrainData::contains(const glm::vec2& place) const {
    const float half = size() * 0.5f;
    return std::abs(place.x) <= half && std::abs(place.y) <= half;
}

float TerrainData::low() const {
    float v = heights[0]->low;
    for (const auto& t : heights) v = std::min(v, t->low);
    return v;
}
float TerrainData::high() const {
    float v = heights[0]->high;
    for (const auto& t : heights) v = std::max(v, t->high);
    return v;
}
bool TerrainData::painted() const {
    return std::any_of(paint.begin(), paint.end(), [](const auto& t) { return t != nullptr; });
}

std::optional<float> TerrainData::raycast(const glm::vec3& from, const glm::vec3& direction, float farthest) const {
    // In samples, so that the sides of the squares are whole numbers.
    const glm::vec2 start2 = toSamples({from.x, from.z});
    const glm::vec3 o(start2.x, from.y, start2.y), d(direction.x / spacing, direction.y, direction.z / spacing);
    float           t0 = 0.0f, t1 = farthest;
    const float     last = static_cast<float>(side() - 1), bottom = low() - 0.01f, top = high() + 0.01f;
    for (int axis = 0; axis < 3; ++axis) {
        const float a = axis == 1 ? bottom : 0.0f, b = axis == 1 ? top : last;
        if (std::abs(d[axis]) < 1e-12f) {
            if (o[axis] < a || o[axis] > b) return std::nullopt;
            continue;
        }
        const float x = (a - o[axis]) / d[axis], y = (b - o[axis]) / d[axis];
        t0 = std::max(t0, std::min(x, y)), t1 = std::min(t1, std::max(x, y));
    }
    if (t0 > t1) return std::nullopt;

    // Through the squares of a grid that the ray crosses. f(x, z, from, to) returns true to end.
    const auto walk = [&](float cell, float begin, float end, int most, const auto& f) {
        const glm::vec3 p = o + d * begin;
        int             x = std::clamp(static_cast<int>(std::floor(p.x / cell)), 0, most), z = std::clamp(static_cast<int>(std::floor(p.z / cell)), 0, most);
        const int       sx = d.x > 0.0f ? 1 : -1, sz = d.z > 0.0f ? 1 : -1;
        const auto      next = [&](int i, int s, int axis) {
            return std::abs(d[axis]) < 1e-12f ? 1e30f : (static_cast<float>(i + (s > 0 ? 1 : 0)) * cell - o[axis]) / d[axis];
        };
        float t = begin;
        while (t <= end) {
            const float nx = next(x, sx, 0), nz = next(z, sz, 2), out = std::min({nx, nz, end});
            if (f(x, z, t, std::max(out, t))) return true;
            if (out >= end) break;
            if (nx <= nz) x += sx;
            else z += sz;
            if (x < 0 || z < 0 || x > most || z > most) break;
            t = std::max(out, t);
        }
        return false;
    };
    std::optional<float> hit;
    const auto           triangle = [&](const glm::vec3& a, const glm::vec3& b, const glm::vec3& c) {
        const glm::vec3 e1 = b - a, e2 = c - a, p = glm::cross(d, e2);
        const float     det = glm::dot(e1, p);
        if (std::abs(det) < 1e-12f) return;
        const glm::vec3 s = o - a, q = glm::cross(s, e1);
        const float     u = glm::dot(s, p) / det, v = glm::dot(d, q) / det, t = glm::dot(e2, q) / det;
        if (u < -1e-5f || v < -1e-5f || u + v > 1.00001f || t < 0.0f || t > farthest) return;
        if (!hit || t < *hit) hit = t;
    };
    walk(static_cast<float>(kTile), t0, t1, tiles - 1, [&](int tx, int tz, float in, float out) {
        // A tile ends at the first samples of the next one.
        float below = 1e30f, above = -1e30f;
        for (int dz = 0; dz < 2; ++dz) for (int dx = 0; dx < 2; ++dx) {
            const auto& t = *heights[static_cast<size_t>(std::min(tz + dz, tiles - 1) * tiles + std::min(tx + dx, tiles - 1))];
            below = std::min(below, t.low), above = std::max(above, t.high);
        }
        const float ya = o.y + d.y * in, yb = o.y + d.y * out;
        if (std::max(ya, yb) < below - 0.01f || std::min(ya, yb) > above + 0.01f) return false;
        return walk(1.0f, in, out, side() - 2, [&](int x, int z, float, float) {
            const auto corner = [&](int cx, int cz) { return glm::vec3(cx, height(cx, cz), cz); };
            const glm::vec3 a = corner(x, z), b = corner(x + 1, z + 1);
            triangle(a, corner(x, z + 1), b);
            triangle(a, b, corner(x + 1, z));
            return hit.has_value();
        });
    });
    return hit;
}

// ---------------------------------------------------------------------------
// Shaping
// ---------------------------------------------------------------------------

const char* terrain::name(Op op) {
    static const char* const kNames[] = {"raise", "smooth", "flatten", "roughen", "paint"};
    return kNames[static_cast<int>(op)];
}

TerrainPtr terrain::flat(int tiles, float spacing, float height) {
    checkSize(tiles, spacing);
    auto g     = std::make_shared<TerrainData>();
    g->painting = g->form    = nextForm();
    g->tiles   = tiles;
    g->spacing = spacing;
    auto tile  = std::make_shared<TerrainData::Heights>();
    tile->at.fill(exact(height));
    measure(*tile);
    g->heights.assign(static_cast<size_t>(tiles) * static_cast<size_t>(tiles), tile);
    g->paint.resize(g->heights.size());
    return g;
}

TerrainPtr terrain::apply(const TerrainPtr& ground, const Brush& b) {
    if (b.line.empty() || !(b.radius > 0.0f)) return ground;
    const TerrainData& old = *ground;
    glm::vec2          low(1e30f), high(-1e30f);
    for (const glm::vec3& p : b.line) low = glm::min(low, glm::vec2(p.x, p.z)), high = glm::max(high, glm::vec2(p.x, p.z));
    const glm::vec2  last(static_cast<float>(old.side() - 1));
    const glm::ivec2 from = glm::ivec2(glm::clamp(glm::ceil(old.toSamples(low - b.radius)), glm::vec2(0.0f), last + 1.0f));
    const glm::ivec2 to   = glm::ivec2(glm::clamp(glm::floor(old.toSamples(high + b.radius)), glm::vec2(-1.0f), last));
    if (from.x > to.x || from.y > to.y) return ground;
    const int   layer = std::clamp(b.layer, 0, TerrainData::kLayers - 1);
    const float hard  = b.radius * (1.0f - std::clamp(b.falloff, 0.0f, 1.0f));
    const auto  reach = [&](const Near& n) {
        if (n.distance >= b.radius) return n.distance <= hard ? 1.0f : 0.0f;
        const float t = n.distance <= hard ? 0.0f : (n.distance - hard) / (b.radius - hard);
        return 1.0f - t * t * (3.0f - 2.0f * t);
    };

    auto                    made = copyOf(ground);
    std::vector<glm::ivec2> tiles;
    for (int z = from.y / kTile; z <= to.y / kTile; ++z) for (int x = from.x / kTile; x <= to.x / kTile; ++x) tiles.push_back({x, z});
    jobs::parallelFor(tiles.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            const glm::ivec2 corner = tiles[i] * kTile, first = glm::max(from, corner), stop = glm::min(to, corner + kTile - 1);
            const auto       index  = static_cast<size_t>(tiles[i].y * old.tiles + tiles[i].x);
            std::shared_ptr<TerrainData::Heights> heights;
            std::shared_ptr<TerrainData::Paint>   paint;
            for (int z = first.y; z <= stop.y; ++z) for (int x = first.x; x <= stop.x; ++x) {
                const glm::vec2 place = old.toPlace(glm::vec2(x, z));
                const Near      n     = nearest(b.line, place);
                const float     w     = reach(n);
                if (w <= 0.0f) continue;
                const auto at = static_cast<size_t>((z - corner.y) * kTile + x - corner.x);
                if (b.op == Op::Paint) {
                    const TerrainData::Weights       now = old.weights(x, z);
                    std::array<float, TerrainData::kLayers> next{};
                    const float                      k = std::clamp(b.strength, 0.0f, 1.0f) * w;
                    for (size_t l = 0; l < next.size(); ++l) next[l] = static_cast<float>(now[l]) * (1.0f - k) + (static_cast<int>(l) == layer ? 255.0f * k : 0.0f);
                    TerrainData::Weights result = normalized(next);
                    // Slow strokes must get there, too, although the numbers are whole.
                    const auto own = static_cast<size_t>(layer);
                    if (k * 255.0f > 0.25f && result[own] <= now[own] && now[own] < 255) {
                        result                       = now;
                        uint8_t* most                = nullptr;
                        for (size_t l = 0; l < result.size(); ++l) if (l != own && (!most || result[l] > *most)) most = &result[l];
                        --*most, ++result[own];
                    }
                    if (result == now) continue;
                    if (!paint) {
                        paint = std::make_shared<TerrainData::Paint>();
                        if (old.paint[index]) *paint = *old.paint[index];
                        else paint->at.fill(kFirst);
                    }
                    paint->at[at] = result;
                    continue;
                }
                const float h = old.height(x, z);
                float       next = h;
                switch (b.op) {
                    case Op::Raise: next = h + b.strength * w; break;
                    case Op::Roughen: next = h + b.strength * w * noise::layered(place / std::max(b.grain, 0.1f), 7, 4, 0.5f); break;
                    case Op::Flatten: next = glm::mix(h, n.height, std::clamp(b.strength, 0.0f, 1.0f) * w); break;
                    case Op::Smooth: {
                        float sum = 0.0f, all = 0.0f;
                        for (int dz = -3; dz <= 3; ++dz) for (int dx = -3; dx <= 3; ++dx) {
                            const float k = std::exp(-static_cast<float>(dx * dx + dz * dz) / 5.0f);
                            sum += old.height(x + dx, z + dz) * k, all += k;
                        }
                        next = glm::mix(h, sum / all, std::clamp(b.strength, 0.0f, 1.0f) * w);
                        break;
                    }
                    default: break;
                }
                next = exact(next);
                if (next == h) continue;
                if (!heights) heights = std::make_shared<TerrainData::Heights>(*old.heights[index]);
                heights->at[at] = next;
            }
            if (heights) {
                measure(*heights);
                made->heights[index] = std::move(heights);
            }
            if (paint) made->paint[index] = std::move(paint);
        }
    });
    if (made->heights != old.heights) made->form = nextForm();
    else if (made->paint == old.paint) return ground;
    if (made->paint != old.paint) made->painting = nextForm();
    return made;
}

TerrainPtr terrain::standard() {
    static const TerrainPtr ground = flat(4, 1.0f);
    return ground;
}

TerrainPtr terrain::paint(const TerrainPtr& ground, const Rule& r) {
    const TerrainData& old   = *ground;
    auto               made  = copyOf(ground);
    const int          layer = std::clamp(r.layer, 0, TerrainData::kLayers - 1);
    // 1 between the two, and fading out over `soft` beyond them.
    const auto within = [](float v, float low, float high, float soft) { return std::clamp(std::min(v - low, high - v) / soft + 1.0f, 0.0f, 1.0f); };
    const float softHeight = std::max((old.high() - old.low()) * 0.03f, 0.5f);
    jobs::parallelFor(made->paint.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            const int  tx = static_cast<int>(i) % old.tiles * kTile, tz = static_cast<int>(i) / old.tiles * kTile;
            auto       tile    = std::make_shared<TerrainData::Paint>();
            bool       changed = false;
            noise::Cells cells;
            for (int z = 0; z < kTile; ++z) for (int x = 0; x < kTile; ++x) {
                const TerrainData::Weights now = old.weights(tx + x, tz + z);
                const float dx = old.height(tx + x + 1, tz + z) - old.height(tx + x - 1, tz + z), dz = old.height(tx + x, tz + z + 1) - old.height(tx + x, tz + z - 1);
                const float slope = glm::degrees(std::atan(std::sqrt(dx * dx + dz * dz) / (2.0f * old.spacing)));
                float       k     = within(slope, r.minSlope, r.maxSlope, 5.0f) * within(old.height(tx + x, tz + z), r.minHeight, r.maxHeight, softHeight) * std::clamp(r.strength, 0.0f, 1.0f);
                if (r.patches < 1.0f && k > 0.0f) {
                    const float n = noise::layered(old.toPlace(glm::vec2(tx + x, tz + z)) / 18.0f, r.seed, 4, 0.55f, 0.0f, cells);
                    k *= glm::smoothstep(-0.08f, 0.08f, n - (0.5f - std::clamp(r.patches, 0.0f, 1.0f)) * 1.1f);
                }
                std::array<float, TerrainData::kLayers> next{};
                for (size_t l = 0; l < next.size(); ++l) next[l] = static_cast<float>(now[l]) * (1.0f - k) + (static_cast<int>(l) == layer ? 255.0f * k : 0.0f);
                auto& out = tile->at[static_cast<size_t>(z * kTile + x)];
                out       = k > 0.0f ? normalized(next) : now;
                changed |= out != now;
            }
            if (changed) made->paint[i] = std::move(tile);
        }
    });
    made->painting = nextForm();
    return made;
}

TerrainPtr terrain::landscape(const TerrainPtr& ground, const Landscape& what) {
    PROFILE("Landscape");
    auto               made = copyOf(ground);
    const int          side = made->side();
    std::vector<float> all(static_cast<size_t>(side) * static_cast<size_t>(side));
    const float        hills = std::max(what.hills, made->spacing * 4.0f);
    // No finer than the grid can show.
    const int          octaves = std::clamp(static_cast<int>(std::log2(hills / made->spacing)) - 1, 1, 9);
    const float        gain    = glm::mix(0.25f, 0.65f, std::clamp(what.roughness, 0.0f, 1.0f));
    jobs::parallelFor(static_cast<size_t>(side), 16, [&](size_t begin, size_t end) {
        noise::Cells cells;
        for (size_t z = begin; z < end; ++z) for (int x = 0; x < side; ++x) {
            const glm::vec2 p = made->toPlace(glm::vec2(x, static_cast<float>(z)));
            all[z * static_cast<size_t>(side) + static_cast<size_t>(x)] = noise::layered(p / hills + 17.3f, what.seed, octaves, gain, std::clamp(what.ridges, 0.0f, 1.0f), cells) * what.height * 0.7f;
        }
    });
    if (what.erosion > 0.0f && what.height != 0.0f) erode(all, side, made->spacing, std::min(what.erosion, 1.0f), what.seed);
    // The middle is at 0, where new things are placed.
    const auto  middle = static_cast<size_t>(side / 2);
    const float zero   = all[middle * static_cast<size_t>(side) + middle];
    jobs::parallelFor(static_cast<size_t>(side), 16, [&](size_t begin, size_t end) {
        for (size_t z = begin; z < end; ++z) for (int x = 0; x < side; ++x) {
            float& h = all[z * static_cast<size_t>(side) + static_cast<size_t>(x)];
            h -= zero;
            if (what.flat > 0.0f) h *= glm::smoothstep(what.flat, what.flat * 2.0f + hills * 0.3f, glm::length(made->toPlace(glm::vec2(x, static_cast<float>(z)))));
        }
    });
    scatter(*made, all);
    return made;
}

TerrainPtr terrain::resized(const TerrainPtr& ground, int tiles, float spacing) {
    checkSize(tiles, spacing);
    const TerrainData& old = *ground;
    if (tiles == old.tiles && spacing == old.spacing) return ground;
    auto made = std::make_shared<TerrainData>();
    made->painting = made->form = nextForm(), made->tiles = tiles, made->spacing = spacing;
    made->heights.resize(static_cast<size_t>(tiles) * static_cast<size_t>(tiles));
    made->paint.resize(made->heights.size());
    const bool painted = old.painted();
    jobs::parallelFor(made->heights.size(), 1, [&](size_t begin, size_t end) {
        for (size_t i = begin; i < end; ++i) {
            const glm::ivec2 corner(static_cast<int>(i) % tiles * kTile, static_cast<int>(i) / tiles * kTile);
            auto             h = std::make_shared<TerrainData::Heights>();
            auto             p = std::make_shared<TerrainData::Paint>();
            bool             any = false;
            for (int z = 0; z < kTile; ++z) for (int x = 0; x < kTile; ++x) {
                const glm::vec2 place = made->toPlace(glm::vec2(corner + glm::ivec2(x, z)));
                const auto      at    = static_cast<size_t>(z * kTile + x);
                h->at[at]             = exact(old.heightAt(place));
                if (painted) p->at[at] = old.weightsAt(place), any |= p->at[at] != kFirst;
            }
            measure(*h);
            made->heights[i] = std::move(h);
            if (any) made->paint[i] = std::move(p);
        }
    });
    return made;
}

TerrainPtr terrain::fromPicture(const TerrainPtr& ground, const std::vector<float>& values, int width, int height, float low, float high) {
    if (width < 2 || height < 2 || values.size() != static_cast<size_t>(width) * static_cast<size_t>(height)) throw std::runtime_error("the picture is too small");
    auto               made = copyOf(ground);
    const int          side = made->side();
    std::vector<float> all(static_cast<size_t>(side) * static_cast<size_t>(side));
    const auto         at = [&](int x, int y) { return values[static_cast<size_t>(std::clamp(y, 0, height - 1)) * static_cast<size_t>(width) + static_cast<size_t>(std::clamp(x, 0, width - 1))]; };
    // Smooth curves between the pixels: pictures are often coarser than the terrain, and have steps.
    const auto curve = [](float a, float b, float c, float d, float t) { return b + 0.5f * t * (c - a + t * (2.0f * a - 5.0f * b + 4.0f * c - d + t * (3.0f * (b - c) + d - a))); };
    jobs::parallelFor(static_cast<size_t>(side), 16, [&](size_t begin, size_t end) {
        for (size_t z = begin; z < end; ++z) for (int x = 0; x < side; ++x) {
            const float px = static_cast<float>(x) / static_cast<float>(side - 1) * static_cast<float>(width - 1), py = static_cast<float>(z) / static_cast<float>(side - 1) * static_cast<float>(height - 1);
            const int   ix = static_cast<int>(px), iy = static_cast<int>(py);
            float       rows[4];
            for (int r = 0; r < 4; ++r) rows[r] = curve(at(ix - 1, iy + r - 1), at(ix, iy + r - 1), at(ix + 1, iy + r - 1), at(ix + 2, iy + r - 1), px - static_cast<float>(ix));
            all[z * static_cast<size_t>(side) + static_cast<size_t>(x)] = glm::mix(low, high, std::clamp(curve(rows[0], rows[1], rows[2], rows[3], py - static_cast<float>(iy)), 0.0f, 1.0f));
        }
    });
    scatter(*made, all);
    return made;
}

void terrain::removeLayer(TerrainPtr& ground, int layer) {
    if (layer < 0 || layer >= TerrainData::kLayers) return;
    auto made = copyOf(ground);
    for (auto& tile : made->paint) {
        if (!tile) continue;
        auto next = std::make_shared<TerrainData::Paint>();
        for (size_t i = 0; i < next->at.size(); ++i) {
            const TerrainData::Weights              now = tile->at[i];
            std::array<float, TerrainData::kLayers> w{};
            for (int l = 0, to = 0; l < TerrainData::kLayers; ++l) if (l != layer) w[static_cast<size_t>(to++)] = now[static_cast<size_t>(l)];
            next->at[i] = normalized(w);
        }
        const bool plain = std::all_of(next->at.begin(), next->at.end(), [](const auto& w) { return w == kFirst; });
        tile             = plain ? nullptr : std::move(next);
    }
    made->painting = nextForm();
    ground = std::move(made);
}

// ---------------------------------------------------------------------------
// Files: "ORYNTER1", the number of terrains, and for each one its size and tiles. The heights of a tile are the differences between
// neighbours in whole steps, the low bytes before the high ones, which makes them small when they are compressed.
// ---------------------------------------------------------------------------

namespace {

constexpr char kMagic[8] = {'O', 'R', 'Y', 'N', 'T', 'E', 'R', '1'};

struct Writer {
    std::string out;
    void        number(uint32_t v) { for (int i = 0; i < 4; ++i) out += static_cast<char>(v >> (8 * i)); }
};
struct Reader {
    const std::vector<uint8_t>& in;
    size_t                      at = 0;
    void need(size_t n) const { if (in.size() - at < n) throw std::runtime_error("the file is damaged"); }
    uint32_t number() {
        need(4);
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(in[at++]) << (8 * i);
        return v;
    }
};

std::vector<uint8_t> packed(const TerrainData::Heights& h) {
    constexpr size_t     n = kTile * kTile;
    std::vector<uint8_t> raw(n * 4);
    int32_t              before = 0;
    for (size_t i = 0; i < n; ++i) {
        const auto     v    = static_cast<int32_t>(std::lround(h.at[i] * TerrainData::kPrecision));
        const int32_t  left = i % kTile ? before : i ? static_cast<int32_t>(std::lround(h.at[i - kTile] * TerrainData::kPrecision)) : 0;
        const int32_t  d    = v - left;
        const uint32_t z    = static_cast<uint32_t>(d) << 1 ^ static_cast<uint32_t>(d >> 31);
        for (size_t b = 0; b < 4; ++b) raw[b * n + i] = static_cast<uint8_t>(z >> (8 * b));
        before = v;
    }
    return pack(raw.data(), raw.size());
}

std::vector<uint8_t> packed(const TerrainData::Paint& p) {
    constexpr size_t     n = kTile * kTile;
    std::vector<uint8_t> raw(n * TerrainData::kLayers);
    for (size_t i = 0; i < n; ++i) for (size_t l = 0; l < TerrainData::kLayers; ++l) raw[l * n + i] = p.at[i][l];
    return pack(raw.data(), raw.size());
}

struct Known {
    files::Stamp            stamp;
    std::vector<TerrainPtr> grounds;
};
std::mutex                   gMutex;
std::map<std::string, Known> gKnown;  // what files have, so that saving a scene doesn't write the same again

bool same(const TerrainPtr& a, const TerrainPtr& b) { return a == b || (a->tiles == b->tiles && a->spacing == b->spacing && a->heights == b->heights && a->paint == b->paint); }

void remember(const std::string& path, const std::vector<TerrainPtr>& grounds) {
    const std::lock_guard lock(gMutex);
    if (gKnown.size() > 4) gKnown.clear();
    gKnown[path] = {files::stamp(path), grounds};
}

}  // namespace

bool terrain::known(const std::string& path) {
    const std::lock_guard lock(gMutex);
    return gKnown.count(files::normalized(path)) > 0;
}

void terrain::moved(const std::string& from, const std::string& to) {
    const std::lock_guard lock(gMutex);
    auto                  it = gKnown.extract(files::normalized(from));
    if (it.empty()) return;
    it.key()          = files::normalized(to);
    it.mapped().stamp = files::stamp(it.key());
    gKnown.erase(it.key());
    gKnown.insert(std::move(it));
}

std::optional<std::pair<std::string, size_t>> terrain::origin(const TerrainPtr& ground) {
    const std::lock_guard lock(gMutex);
    for (const auto& [path, k] : gKnown) {
        if (!k.stamp.size || !(k.stamp == files::stamp(path))) continue;
        for (size_t i = 0; i < k.grounds.size(); ++i) if (same(k.grounds[i], ground)) return std::pair{path, i};
    }
    return std::nullopt;
}

void terrain::save(const std::string& name, const std::vector<TerrainPtr>& grounds) {
    const std::string path = files::normalized(name);
    {
        const std::lock_guard lock(gMutex);
        const auto            it = gKnown.find(path);
        if (it != gKnown.end() && it->second.stamp == files::stamp(path) && it->second.stamp.size && std::equal(grounds.begin(), grounds.end(), it->second.grounds.begin(), it->second.grounds.end(), same)) return;
    }
    Writer w;
    w.out.assign(kMagic, sizeof(kMagic));
    w.number(static_cast<uint32_t>(grounds.size()));
    for (const TerrainPtr& g : grounds) {
        w.number(static_cast<uint32_t>(g->tiles));
        w.number(std::bit_cast<uint32_t>(g->spacing));
        std::vector<std::vector<uint8_t>> parts(g->heights.size() * 2);
        jobs::parallelFor(g->heights.size(), 2, [&](size_t begin, size_t end) {
            for (size_t i = begin; i < end; ++i) {
                parts[i * 2] = packed(*g->heights[i]);
                if (g->paint[i]) parts[i * 2 + 1] = packed(*g->paint[i]);
            }
        });
        for (const auto& p : parts) {
            w.number(static_cast<uint32_t>(p.size()));  // 0: not painted
            w.out.append(reinterpret_cast<const char*>(p.data()), p.size());
        }
    }
    files::write(path, w.out);
    remember(path, grounds);
}

std::vector<TerrainPtr> terrain::load(const std::string& name) {
    const std::string path = files::normalized(name);
    {
        const std::lock_guard lock(gMutex);
        const auto            it = gKnown.find(path);
        if (it != gKnown.end() && it->second.stamp.size && it->second.stamp == files::stamp(path)) return it->second.grounds;
    }
    const std::vector<uint8_t> data = files::read(path);
    if (data.size() < sizeof(kMagic) || std::memcmp(data.data(), kMagic, sizeof(kMagic)) != 0) throw std::runtime_error("this is not a terrain file");
    Reader r{data, sizeof(kMagic)};
    const uint32_t count = r.number();
    if (count > 1000) throw std::runtime_error("the file is damaged");
    std::vector<TerrainPtr> grounds;
    for (uint32_t n = 0; n < count; ++n) {
        auto           g     = std::make_shared<TerrainData>();
        const uint32_t tiles = r.number();
        g->spacing           = std::bit_cast<float>(r.number());
        checkSize(static_cast<int>(std::min(tiles, 10000u)), g->spacing);
        g->painting = g->form  = nextForm();
        g->tiles = static_cast<int>(tiles);
        g->heights.resize(size_t(tiles) * tiles);
        g->paint.resize(g->heights.size());
        std::vector<std::pair<size_t, size_t>> parts(g->heights.size() * 2);  // where they are, and how long
        for (auto& [at, size] : parts) {
            size = r.number();
            r.need(size);
            at = r.at;
            r.at += size;
        }
        jobs::parallelFor(g->heights.size(), 2, [&](size_t begin, size_t end) {
            constexpr size_t kSamples = kTile * kTile;
            for (size_t i = begin; i < end; ++i) {
                const auto raw = unpack(data.data() + parts[i * 2].first, parts[i * 2].second, kSamples * 4);
                auto       h   = std::make_shared<TerrainData::Heights>();
                int32_t    before = 0;
                std::array<int32_t, kTile> above{};
                for (size_t k = 0; k < kSamples; ++k) {
                    uint32_t z = 0;
                    for (size_t b = 0; b < 4; ++b) z |= static_cast<uint32_t>(raw[b * kSamples + k]) << (8 * b);
                    const uint32_t d = z >> 1 ^ (0u - (z & 1u));
                    before           = static_cast<int32_t>(static_cast<uint32_t>(k % kTile ? before : above[0]) + d);
                    if (k % kTile == 0) above[0] = before;
                    h->at[k] = std::clamp(static_cast<float>(before) / TerrainData::kPrecision, -20000.0f, 20000.0f);
                }
                measure(*h);
                g->heights[i] = std::move(h);
                if (!parts[i * 2 + 1].second) continue;
                const auto weights = unpack(data.data() + parts[i * 2 + 1].first, parts[i * 2 + 1].second, kSamples * TerrainData::kLayers);
                auto       p       = std::make_shared<TerrainData::Paint>();
                for (size_t k = 0; k < kSamples; ++k) for (size_t l = 0; l < TerrainData::kLayers; ++l) p->at[k][l] = weights[l * kSamples + k];
                g->paint[i] = std::move(p);
            }
        });
        grounds.push_back(std::move(g));
    }
    remember(path, grounds);
    return grounds;
}
