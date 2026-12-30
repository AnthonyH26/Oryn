#include "runtime/LoadingScreen.h"

#include "scene/Prefabs.h"
#include "scene/SceneIO.h"

#include <algorithm>
#include <cmath>
#include <thread>

namespace {

void simple(Scene& scene) {
    using Kind               = UiElement::Kind;
    const entt::entity panel = scene.addUi(Kind::Panel);
    UiElement&         p     = *scene.find<UiElement>(panel);
    p.layout = UiElement::Layout::Free, p.size = glm::vec2(0.0f), p.stretch = glm::vec2(1.0f), p.padding = 0.0f, p.radius = 0.0f, p.opacity = 1.0f, p.color = {0.03f, 0.035f, 0.05f};
    UiElement& text = *scene.find<UiElement>(scene.addUi(Kind::Text, panel));
    text.text = "Loading", text.offset = {0.0f, -34.0f}, text.fontSize = 34.0f;
    UiElement& bar = *scene.find<UiElement>(scene.addUi(Kind::Bar, panel));
    bar.setting = LoadingScreen::kLink, bar.size = {460.0f, 10.0f}, bar.offset = {0.0f, 22.0f}, bar.padding = 0.0f, bar.radius = 5.0f, bar.text.clear();
    bar.color = glm::vec3(0.2f, 0.22f, 0.27f), bar.fillColor = glm::vec3(0.9f), bar.opacity = 1.0f;
}

}  // namespace

// Nothing else goes on now, so more threads than usual may read.
LoadingScreen::LoadingScreen(const std::string& scene, const std::string& design, bool areasLater) : loader_(std::clamp(static_cast<int>(std::thread::hardware_concurrency()) * 3 / 4, 2, 12)) {
    pending_ = loader_.request(sceneFiles(scene, areasLater));
    total_   = pending_.size();
    if (design == kNone) return;
    shown_ = true;
    std::string problem;
    if (design.empty() || prefabs::place(scene_, design, glm::vec3(0.0f), problem) == entt::null) simple(scene_);
}

bool LoadingScreen::update(float seconds) {
    age_ += std::min(seconds, 0.1f);
    for (const AssetLoader::Key& key : loader_.collect(size_t(64) << 20)) pending_.erase(key);
    return pending_.empty();
}

const std::vector<UiQuad>& LoadingScreen::draw(const glm::vec2& pixels, const glm::vec2& origin, const texts::Language& language) {
    for (const auto [e, u] : scene_.registry().view<UiElement>().each()) {
        if (u.setting != kLink) continue;
        if (u.kind == UiElement::Kind::Bar || u.kind == UiElement::Kind::Slider) u.value = u.min + (u.max - u.min) * progress();
        else u.text = std::to_string(static_cast<int>(std::lround(progress() * 100.0f))) + " %";
    }
    ui_.language = &language;
    ui_.layout(scene_, pixels);
    return ui_.draw(scene_, origin);
}
