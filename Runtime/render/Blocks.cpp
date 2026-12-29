#include "render/Blocks.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

using Profile = std::vector<glm::vec2>;

float cross(const glm::vec2& a, const glm::vec2& b) { return a.x * b.y - a.y * b.x; }

float area(const Profile& p) {
    float sum = 0.0f;
    for (size_t i = 0; i < p.size(); ++i) sum += cross(p[i], p[(i + 1) % p.size()]);
    return sum * 0.5f;
}

// Cuts a simple, counter-clockwise polygon into triangles by taking one corner after the other away.
std::vector<uint32_t> triangles(const Profile& p) {
    std::vector<uint32_t> left(p.size()), out;
    for (uint32_t i = 0; i < left.size(); ++i) left[i] = i;
    while (left.size() > 3) {
        const size_t n = left.size();
        size_t       best = n;
        for (size_t i = 0; i < n && best == n; ++i) {
            const uint32_t  ia = left[(i + n - 1) % n], ib = left[i], ic = left[(i + 1) % n];
            const glm::vec2 a = p[ia], b = p[ib], c = p[ic];
            if (cross(b - a, c - b) <= 1e-9f) continue;  // points inwards
            const bool free = std::ranges::none_of(left, [&](uint32_t k) {
                const glm::vec2 q = p[k];
                if (k == ia || k == ib || k == ic || q == a || q == b || q == c) return false;
                return cross(b - a, q - a) >= 0.0f && cross(c - b, q - b) >= 0.0f && cross(a - c, q - c) >= 0.0f;
            });
            if (free) best = i;
        }
        if (best == n) {  // only corners in a straight line are left
            for (size_t i = 0; i < n && best == n; ++i) {
                const glm::vec2 a = p[left[(i + n - 1) % n]], b = p[left[i]], c = p[left[(i + 1) % n]];
                if (std::abs(cross(b - a, c - b)) <= 1e-6f) best = i;
            }
            if (best == n) best = 0;
            left.erase(left.begin() + static_cast<std::ptrdiff_t>(best));
            continue;
        }
        out.insert(out.end(), {left[(best + n - 1) % n], left[best], left[(best + 1) % n]});
        left.erase(left.begin() + static_cast<std::ptrdiff_t>(best));
    }
    if (left.size() == 3) out.insert(out.end(), left.begin(), left.end());
    return out;
}

// Pulls a counter-clockwise profile in the plane of a and b along c = a x b, half to each side. Edges that are almost in line look round.
MeshData extrude(const Profile& p, const glm::vec3& a, const glm::vec3& b, float depth) {
    MeshData        m;
    const glm::vec3 c = glm::cross(a, b), half = c * depth * 0.5f;
    const auto      at = [&](const glm::vec2& q) { return a * q.x + b * q.y; };
    const auto      caps = triangles(p);
    for (const float side : {1.0f, -1.0f}) {
        const auto base = static_cast<uint32_t>(m.vertices.size());
        for (const glm::vec2& q : p) m.vertices.push_back({at(q) + half * side, c * side, {q.x * side, -q.y}});
        for (size_t i = 0; i < caps.size(); i += 3) {
            if (side > 0.0f) m.indices.insert(m.indices.end(), {base + caps[i], base + caps[i + 1], base + caps[i + 2]});
            else m.indices.insert(m.indices.end(), {base + caps[i], base + caps[i + 2], base + caps[i + 1]});
        }
    }
    const size_t n = p.size();
    const auto   out = [&](size_t i) {
        const glm::vec2 d = p[(i + 1) % n] - p[i % n];
        const float     l = glm::length(d);
        return l > 0.0f ? glm::vec2(d.y, -d.x) / l : glm::vec2(0.0f);
    };
    float around = 0.0f;
    for (size_t i = 0; i < n; ++i) {
        const glm::vec2 own = out(i), before = out(i + n - 1), after = out(i + 1);
        const float     length = glm::distance(p[i], p[(i + 1) % n]);
        if (length <= 0.0f) continue;
        const auto normal = [&](const glm::vec2& other) { return glm::normalize(at(glm::dot(own, other) > 0.9f ? own + other : own)); };
        const auto base   = static_cast<uint32_t>(m.vertices.size());
        const glm::vec3 from = at(p[i]), to = at(p[(i + 1) % n]), n0 = normal(before), n1 = normal(after);
        m.vertices.push_back({from - half, n0, {around, depth}});
        m.vertices.push_back({to - half, n1, {around + length, depth}});
        m.vertices.push_back({to + half, n1, {around + length, 0.0f}});
        m.vertices.push_back({from + half, n0, {around, 0.0f}});
        m.indices.insert(m.indices.end(), {base, base + 1, base + 2, base + 2, base + 3, base});
        around += length;
    }
    return m;
}

// Cut into boxes along all edges of the openings, of which only the outside is kept.
MeshData wall(const BuildingBlock& block) {
    const glm::vec3    half = block.size * 0.5f;
    std::vector<float> xs{-half.x, half.x}, ys{-half.y, half.y};
    for (const BuildingBlock::Opening& o : block.openings) {
        for (const float x : {o.at - o.width * 0.5f, o.at + o.width * 0.5f}) xs.push_back(std::clamp(x, -half.x, half.x));
        for (const float y : {o.bottom, o.bottom + o.height}) ys.push_back(std::clamp(y - half.y, -half.y, half.y));
    }
    for (std::vector<float>* v : {&xs, &ys}) {
        std::ranges::sort(*v);
        std::vector<float> kept;
        for (const float x : *v) if (kept.empty() || x - kept.back() > 1e-4f) kept.push_back(x);
        kept.back() = v->back();
        *v = std::move(kept);
    }
    const auto solid = [&](size_t i, size_t j) {
        if (i >= xs.size() - 1 || j >= ys.size() - 1) return false;  // also "below 0", which is a very large number
        const float x = (xs[i] + xs[i + 1]) * 0.5f, y = (ys[j] + ys[j + 1]) * 0.5f + half.y;
        return std::ranges::none_of(block.openings, [&](const BuildingBlock::Opening& o) { return std::abs(x - o.at) < o.width * 0.5f && y > o.bottom && y < o.bottom + o.height; });
    };
    MeshData   m;
    const auto face = [&](const glm::vec3& corner, const glm::vec3& u, const glm::vec3& v) {  // u x v points outwards
        const auto      base = static_cast<uint32_t>(m.vertices.size());
        const glm::vec3 n    = glm::normalize(glm::cross(u, v));
        const auto      uv   = [&](const glm::vec3& p) {
            if (std::abs(n.x) > 0.5f) return glm::vec2(-p.z * n.x, half.y - p.y);
            return std::abs(n.y) > 0.5f ? glm::vec2(p.x, p.z * n.y) : glm::vec2(p.x * n.z, half.y - p.y);
        };
        for (const glm::vec3& p : {corner, corner + u, corner + u + v, corner + v}) m.vertices.push_back({p, n, uv(p)});
        m.indices.insert(m.indices.end(), {base, base + 1, base + 2, base + 2, base + 3, base});
    };
    for (size_t i = 0; i + 1 < xs.size(); ++i) for (size_t j = 0; j + 1 < ys.size(); ++j) {
        if (!solid(i, j)) continue;
        const float     x0 = xs[i], x1 = xs[i + 1], y0 = ys[j], y1 = ys[j + 1], z = half.z;
        const glm::vec3 right(x1 - x0, 0, 0), up(0, y1 - y0, 0), out(0, 0, 2 * z);
        face({x0, y0, z}, right, up);
        face({x1, y0, -z}, -right, up);
        if (!solid(i - 1, j)) face({x0, y0, -z}, out, up);
        if (!solid(i + 1, j)) face({x1, y0, z}, -out, up);
        if (!solid(i, j + 1)) face({x0, y1, z}, right, -out);
        if (!solid(i, j - 1)) face({x0, y0, -z}, right, out);
    }
    return m;
}

bool crosses(const glm::vec2& a, const glm::vec2& b, const glm::vec2& c, const glm::vec2& d) {
    const float s = cross(b - a, c - a), t = cross(b - a, d - a), u = cross(d - c, a - c), v = cross(d - c, b - c);
    return ((s > 0.0f) != (t > 0.0f)) && ((u > 0.0f) != (v > 0.0f));
}

}  // namespace

BuildingBlock BuildingBlock::standard(Kind kind) {
    BuildingBlock b;
    b.kind = kind;
    if (kind == Kind::Ramp) b.size = {2.0f, 1.0f, 4.0f};
    if (kind == Kind::Arch) b.size = {3.0f, 3.0f, 0.6f};
    if (kind == Kind::Wall) b.size = {6.0f, 3.0f, 0.25f}, b.openings = {{-1.5f, 0.0f, 1.0f, 2.1f}, {1.3f, 0.9f, 1.4f, 1.2f}};
    if (kind == Kind::Outline) b.size = {1.0f, 1.0f, 1.0f}, b.outline = {{-2, -2}, {2, -2}, {2, 0}, {0, 0}, {0, 2}, {-2, 2}};
    return b;
}

const char* BuildingBlock::name(Kind kind) {
    static const char* const kNames[] = {"stairs", "ramp", "arch", "wall", "outline"};
    return kNames[static_cast<int>(kind)];
}

std::string BuildingBlock::key() const {
    std::string key = std::string("block:") + name(kind);
    const auto  add = [&](float v) {
        char text[32];
        std::snprintf(text, sizeof(text), ",%a", static_cast<double>(v));
        key += text;
    };
    if (kind == Kind::Outline) add(size.y);
    else for (int i = 0; i < 3; ++i) add(size[i]);
    if (kind == Kind::Stairs) add(static_cast<float>(steps));
    if (kind == Kind::Arch) add(thickness);
    if (kind == Kind::Wall) for (const Opening& o : openings) for (const float v : {o.at, o.bottom, o.width, o.height}) add(v);
    if (kind == Kind::Outline) for (const glm::vec2& p : outline) add(p.x), add(p.y);
    return key;
}

std::string BuildingBlock::problem() const {
    for (int i = 0; i < 3; ++i) if (!(size[i] >= 0.01f && size[i] <= 1000.0f)) return "the size has to be from 0.01 to 1000 metres";
    if (kind == Kind::Stairs && (steps < 1 || steps > kMaxSteps)) return "stairs have 1 to 200 steps";
    if (kind == Kind::Arch && !(thickness >= 0.01f && thickness * 2.0f < size.x && thickness < size.y)) return "the arch is too thick for its size, which leaves no opening";
    if (kind == Kind::Wall) {
        if (openings.size() > kMaxOpenings) return "a wall has at most 64 openings";
        for (const Opening& o : openings) {
            if (!std::isfinite(o.at) || !std::isfinite(o.bottom) || !(o.width > 0.0f) || !(o.height > 0.0f) || !std::isfinite(o.width) || !std::isfinite(o.height)) return "an opening needs a width and a height";
        }
        if (buildMesh(*this).vertices.empty()) return "the openings leave nothing of the wall";
    }
    if (kind == Kind::Outline) {
        const size_t n = outline.size();
        if (n < 3 || n > kMaxPoints) return "an outline has 3 to 200 corners";
        for (const glm::vec2& p : outline) if (!std::isfinite(p.x) || !std::isfinite(p.y) || std::max(std::abs(p.x), std::abs(p.y)) > 1000.0f) return "the corners of an outline are at most 1000 metres away";
        for (size_t i = 0; i < n; ++i) {
            if (glm::distance(outline[i], outline[(i + 1) % n]) < 1e-3f) return "two corners of the outline are at the same place";
            for (size_t k = i + 2; k < n; ++k) if ((k + 1) % n != i && crosses(outline[i], outline[(i + 1) % n], outline[k], outline[(k + 1) % n])) return "the outline crosses itself";
        }
        if (std::abs(area(outline)) < 1e-4f) return "the outline has no area";
    }
    return "";
}

MeshData buildMesh(const BuildingBlock& block) {
    const glm::vec3 forward(0, 0, -1), up(0, 1, 0), right(1, 0, 0), s = block.size, half = s * 0.5f;
    Profile         p;
    switch (block.kind) {
        case BuildingBlock::Kind::Stairs: {
            const int n = std::max(block.steps, 1);
            p = {{-half.z, -half.y}, {half.z, -half.y}, {half.z, half.y}};
            for (int i = n - 1; i >= 0; --i) {
                const float x = s.z * float(i) / float(n) - half.z;
                p.push_back({x, s.y * float(i + 1) / float(n) - half.y});
                if (i) p.push_back({x, s.y * float(i) / float(n) - half.y});
            }
            return extrude(p, forward, up, s.x);
        }
        case BuildingBlock::Kind::Ramp: return extrude({{-half.z, -half.y}, {half.z, -half.y}, {half.z, half.y}}, forward, up, s.x);
        case BuildingBlock::Kind::Arch: {
            constexpr int kParts = 24;
            const float   r = half.x - block.thickness, high = std::min(r, s.y - block.thickness), spring = half.y - block.thickness - high;
            p.push_back({-half.x, -half.y});
            p.push_back({-r, -half.y});
            for (int i = 0; i <= kParts; ++i) {
                const float a = 3.14159265f * float(i) / float(kParts);
                const glm::vec2 q(-r * std::cos(a), spring + high * std::sin(a));
                if (glm::distance(q, p.back()) > 1e-4f) p.push_back(q);
            }
            if (glm::distance(p.back(), {r, -half.y}) > 1e-4f) p.push_back({r, -half.y});
            p.insert(p.end(), {{half.x, -half.y}, {half.x, half.y}, {-half.x, half.y}});
            return extrude(p, right, up, s.z);
        }
        case BuildingBlock::Kind::Wall: return wall(block);
        default: break;
    }
    for (const glm::vec2& q : block.outline) p.push_back({q.y, q.x});  // z and x, so that their cross product points up
    if (area(p) < 0.0f) std::ranges::reverse(p);
    return extrude(p, {0, 0, 1}, right, s.y);
}
