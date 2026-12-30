#include "editor/Explain.h"

#include "physics/BodyOutlines.h"
#include "physics/Placement.h"
#include "render/Renderer.h"
#include "runtime/Runtime.h"
#include "scene/CameraDirector.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/quaternion.hpp>

#include <algorithm>
#include <cmath>
#include <optional>

namespace explain {
namespace {

constexpr float  kWidth    = 2.5f;   // pixels of a line: the picture is made smaller afterwards
constexpr size_t kMostRows = 150;    // names

}  // namespace

uint32_t packed(const glm::vec3& c, float alpha) {
    const auto part = [](float v) { return static_cast<uint32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)); };
    return part(c.r) | part(c.g) << 8 | part(c.b) << 16 | part(alpha) << 24;
}

void outline(std::vector<DebugLine>& lines, const WorldBox& b, uint32_t color) {
    const auto corner = [&](int i) { return glm::vec3(i & 1 ? b.high.x : b.low.x, i & 2 ? b.high.y : b.low.y, i & 4 ? b.high.z : b.low.z); };
    for (int i = 0; i < 8; ++i) for (const int bit : {1, 2, 4}) if (!(i & bit)) lines.push_back({corner(i), color, corner(i | bit), kWidth});
}

namespace {

void ring(std::vector<DebugLine>& lines, const glm::vec3& at, const glm::vec3& x, const glm::vec3& y, uint32_t color) {
    constexpr int kParts = 48;
    glm::vec3     last   = at + x;
    for (int i = 1; i <= kParts; ++i) {
        const float     a    = glm::two_pi<float>() * float(i) / float(kParts);
        const glm::vec3 next = at + x * std::cos(a) + y * std::sin(a);
        lines.push_back({last, color, next, kWidth});
        last = next;
    }
}

void reach(std::vector<DebugLine>& lines, const Scene& scene, entt::entity e, const Light& light) {
    const WorldTransform w     = scene.world(e);
    const uint32_t       color = packed(glm::max(light.color, glm::vec3(0.35f)), 1.0f);
    const glm::vec3      x = w.rotation * glm::vec3(1, 0, 0), y = w.rotation * glm::vec3(0, 1, 0), to = w.forward();
    if (light.type == Light::Type::Point) {
        for (const auto& [a, b] : {std::pair{glm::vec3(1, 0, 0), glm::vec3(0, 1, 0)}, std::pair{glm::vec3(1, 0, 0), glm::vec3(0, 0, 1)}, std::pair{glm::vec3(0, 1, 0), glm::vec3(0, 0, 1)}}) ring(lines, w.position, a * light.range, b * light.range, color);
    } else if (light.type == Light::Type::Spot) {
        const float     half = glm::radians(std::clamp(light.angle, 1.0f, 170.0f) * 0.5f), wide = std::sin(half) * light.range;
        const glm::vec3 end  = w.position + to * std::cos(half) * light.range;
        ring(lines, end, x * wide, y * wide, color);
        for (const glm::vec3& side : {x, -x, y, -y}) lines.push_back({w.position, color, end + side * wide, kWidth});
    } else {
        for (const glm::vec3& side : {glm::vec3(0.0f), x, -x, y, -y}) lines.push_back({w.position + side * 0.5f, color, w.position + side * 0.5f + to * 3.0f, kWidth});
    }
}

}  // namespace

void texts(std::vector<UiQuad>& quads, const oryn::Drawings& drawings, const glm::mat4& toClip, const glm::vec2& from, const glm::vec2& size, float high) {
    if (drawings.texts.empty()) return;
    for (const oryn::Drawings::Text& t : drawings.texts) {
        const glm::vec4 c = toClip * glm::vec4(t.at, 1.0f);
        if (c.w <= 0.05f || std::abs(c.x) > c.w * 1.2f || std::abs(c.y) > c.w * 1.2f) continue;
        std::vector<UiQuad> none;
        const float         wide = GameUi::write(none, t.text, {}, high, glm::vec4(0.0f));
        const glm::vec2     at   = glm::round(from + glm::vec2((c.x / c.w * 0.5f + 0.5f) * size.x - wide * 0.5f, (0.5f - c.y / c.w * 0.5f) * size.y - high * 0.6f));
        const glm::vec4     color(glm::vec3(t.color & 255u, t.color >> 8 & 255u, t.color >> 16 & 255u) / 255.0f, 1.0f);
        quads.push_back({glm::vec4(at.x - high * 0.3f, at.y - high * 0.1f, wide + high * 0.6f, high * 1.4f), {0, 0, 1, 1}, glm::vec4(0.04f, 0.05f, 0.07f, 0.6f), {high * 0.25f, UiQuad::Box, 0.0f, 0.0f}});
        GameUi::write(quads, t.text, at, high, color);
    }
    GameUi::finish(quads);
}

void draw(Renderer& renderer, const Scene& scene, Runtime* game, Particles& particles, NavMesh& ground, const PictureRequest& picture, const Camera& usual, CaptureCallback done) {
    const VkExtent2D   window = renderer.windowExtent();
    const glm::vec2    size(std::max(window.width, 1u), std::max(window.height, 1u));
    Renderer::Settings settings = renderer.settings;
    Camera             camera   = picture.from.value_or(usual);
    if (picture.through != entt::null) {
        CameraDirector::preview(scene, picture.through).applyTo(camera);
        settings.hidden   = CameraDirector::hidden(scene, scene.id(picture.through));
        settings.veil     = false;
        settings.gameView = true;
    } else if (picture.from) {
        settings.gameView = game != nullptr;
        settings.hidden   = entt::null;
    } else if (!picture.player.empty()) {
        settings.gameView = true;
        settings.hidden   = game->cameras().hiddenNow(scene);
    }
    camera.frame = glm::vec4(0.0f, 0.0f, 1.0f, 1.0f);
    const glm::mat4 toClip = camera.projection(size.x / size.y) * camera.view();
    const glm::vec3 eye    = camera.position();

    std::vector<DebugLine> lines;
    if (picture.collisionShapes) {
        BodyOutlines().collect(scene, game ? &game->physics() : nullptr, toClip, lines);
        for (DebugLine& l : lines) l.width = kWidth;
    }
    const auto place = [&](const glm::vec3& p) -> std::optional<glm::vec2> {
        const glm::vec4 c = toClip * glm::vec4(p, 1.0f);
        if (c.w <= 0.05f || c.z < 0.0f) return std::nullopt;
        const glm::vec2 at((c.x / c.w * 0.5f + 0.5f) * size.x, (0.5f - c.y / c.w * 0.5f) * size.y);
        if (at.x < 0.0f || at.y < 0.0f || at.x > size.x || at.y > size.y) return std::nullopt;
        return at;
    };
    if (picture.walkable) {
        if (!game) ground.update(scene);
        const auto     triangles = (game ? game->navigators().ground(scene) : ground).triangles(eye, 60.0f);
        const uint32_t color     = packed({0.24f, 0.67f, 0.90f}, 1.0f);
        const auto     raised    = [](const glm::vec3& p) { return p + glm::vec3(0.0f, 0.03f, 0.0f); };
        for (size_t i = 0; i + 2 < triangles.size() && i < 3 * 20'000; i += 3) for (size_t k = 0; k < 3; ++k) lines.push_back({raised(triangles[i + k]), color, raised(triangles[i + (k + 1) % 3]), kWidth});
    }
    if (picture.lights) for (const auto [e, light] : scene.registry().view<const Light>().each()) reach(lines, scene, e, light);

    struct Name {
        entt::entity entity;
        glm::vec2    at;
        float        distance;
    };
    std::vector<Name> names;
    for (const entt::entity e : scene.entities()) {
        if (scene.has<UiElement>(e) || (!picture.boxes && !picture.names)) continue;
        const auto      box = placement::box(scene, e, false);
        const glm::vec3 at  = box ? glm::vec3(box->centre().x, box->high.y, box->centre().z) : scene.world(e).position;
        if (picture.boxes && box) outline(lines, *box, packed({1.0f, 0.62f, 0.22f}, 1.0f));
        if (const auto p = place(at)) names.push_back({e, *p, glm::distance(eye, at)});
    }
    std::vector<UiQuad> quads;
    if (!picture.player.empty() && !picture.from) {
        game->setScreen(size);
        quads = game->layoutUi().draw(scene, {0.0f, 0.0f});
    }
    if (game && !game->drawings().lines.empty()) {
        const size_t first = lines.size();
        lines.insert(lines.end(), game->drawings().lines.begin(), game->drawings().lines.end());
        for (size_t i = first; i < lines.size(); ++i) lines[i].width = kWidth;
    }
    if (game) texts(quads, game->drawings(), toClip, {0.0f, 0.0f}, size, std::clamp(size.y * 0.017f, 14.0f, 40.0f));
    if (picture.names) {
        // The nearest first; others go a little higher where there is no room, or are left out.
        std::ranges::sort(names, {}, &Name::distance);
        std::vector<glm::vec4> taken;
        const float            text = std::clamp(size.y * 0.017f, 14.0f, 40.0f), high = text * 1.4f;
        size_t                 rows = 0;
        for (const Name& n : names) {
            if (rows >= kMostRows) break;
            const std::string label = scene.name(n.entity) + " #" + std::to_string(scene.id(n.entity));
            std::vector<UiQuad> none;
            const float         wide = GameUi::write(none, label, {}, text, glm::vec4(0.0f)) + text * 0.6f;
            glm::vec4           r(std::clamp(n.at.x - wide * 0.5f, 0.0f, std::max(size.x - wide, 0.0f)), n.at.y - high, wide, high);
            const auto          free = [&] { return r.y >= 0.0f && std::ranges::none_of(taken, [&](const glm::vec4& t) { return r.x < t.x + t.z && t.x < r.x + r.z && r.y < t.y + t.w && t.y < r.y + r.w; }); };
            for (int tries = 0; tries < 6 && !free(); ++tries) r.y -= high;
            if (!free()) continue;
            taken.push_back(r);
            ++rows;
            quads.push_back({r, {0, 0, 1, 1}, glm::vec4(0.06f, 0.07f, 0.09f, 0.78f), {text * 0.25f, UiQuad::Box, 0.0f, 0.0f}});
            GameUi::write(quads, label, {r.x + text * 0.3f, r.y + text * 0.12f}, text, glm::vec4(1.0f));
        }
        GameUi::finish(quads);
    }
    renderer.drawPicture(scene, camera, particles, {quads, {{0, 0}, window}}, settings, std::move(lines), std::move(done));
}

}  // namespace explain
