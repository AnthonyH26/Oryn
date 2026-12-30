#include "ui/SettingsMenu.h"

#include "scene/Scene.h"

#include <algorithm>

namespace {

using Kind   = UiElement::Kind;
using Layout = UiElement::Layout;

struct Maker {
    Scene&              scene;
    const GameSettings& now;             // for what it looks like before the game runs
    float               height = 52.0f;  // of a row
    float               right  = 0.0f;   // that rows leave free for the bar of their list

    entt::entity add(const std::string& name, Kind kind, entt::entity parent, const auto& change) {
        const entt::entity e = scene.addUi(kind, parent);
        scene.name(e)        = name;
        UiElement& ui        = *scene.find<UiElement>(e);
        change(ui);
        return e;
    }
    // Something invisible that puts what is in it in a row or column.
    entt::entity group(const std::string& name, entt::entity parent, Layout layout, const glm::vec2& size, const glm::vec2& stretch, float gap) {
        return add(name, Kind::Panel, parent, [&](UiElement& ui) { ui.layout = layout, ui.size = size, ui.stretch = stretch, ui.gap = gap, ui.padding = 0.0f, ui.opacity = 0.0f, ui.radius = 0.0f; });
    }
    float font() const { return height * 0.5f; }

    void text(entt::entity parent, const std::string& name, const std::string& text, float width, const std::string& setting = "") {
        add(name, Kind::Text, parent, [&](UiElement& ui) {
            ui.text = setting.empty() ? text : now.text(setting), ui.setting = setting, ui.fontSize = font(), ui.padding = 0.0f;
            ui.size = {width, height}, ui.stretch = {width > 0.0f ? 0.0f : 1.0f, 0.0f};
            ui.align = width > 0.0f ? UiElement::Align::Right : UiElement::Align::Left;
        });
    }
    void button(entt::entity parent, const std::string& name, const std::string& text, const glm::vec2& size, const std::string& setting) {
        add(name, Kind::Button, parent, [&](UiElement& ui) { ui.text = text, ui.setting = setting, ui.fontSize = font(), ui.padding = 4.0f, ui.size = size, ui.stretch = glm::vec2(0.0f); });
    }
};

}  // namespace

entt::entity addSettingsMenu(Scene& scene, const std::vector<GameSetting>& settings, const InputMap& map) {
    std::vector<const GameSetting*> shown;
    bool                            keys = false;
    for (const GameSetting& s : settings) {
        if (!s.players) continue;
        if (s.kind == GameSetting::Kind::Keys) keys = true;
        else shown.push_back(&s);
    }
    std::vector<std::pair<std::string, std::string>> bindings;  // label and name
    if (keys) for (const InputAction& a : map.actions) for (const InputBinding& b : a.bindings) {
        if (b.source >= InputSource::PadA || !GameSettings::sameDevice(b.source, b.source)) continue;
        std::string label = a.name;
        if (a.kind != InputAction::Kind::Button) {
            const glm::vec2 d = b.direction;
            label += std::abs(d.x) >= std::abs(d.y) ? (d.x < 0.0f ? " left" : " right") : (d.y < 0.0f ? " back" : " forward");
        }
        bindings.emplace_back(label, "key:" + a.name + "/" + inputSourceName(b.source));
    }
    // Rows are as high as they should be to be read and hit. If there are more than fit on the screen, their list scrolls.
    const size_t       rows = std::max<size_t>({shown.size(), bindings.size(), 1});
    const GameSettings now(settings, "");
    Maker              m{scene, now};
    const float  gap = 8.0f, column = bindings.empty() || shown.empty() ? 760.0f : 640.0f;
    const float  whole = static_cast<float>(rows) * (m.height + gap) - gap, tall = std::min(whole, 1080.0f - 330.0f);
    const auto   listOf = [&](const std::string& name, entt::entity parent, size_t count) {
        const entt::entity list = m.group(name, parent, Layout::Column, {column, tall}, {0.0f, 0.0f}, gap);
        scene.find<UiElement>(list)->scroll = static_cast<float>(count) * (m.height + gap) - gap > tall;
        m.right = scene.find<UiElement>(list)->scroll ? 28.0f : 0.0f;
        return list;
    };
    const auto rowOf = [&](const std::string& label, entt::entity list) {
        const entt::entity row = m.group(label, list, Layout::Row, {column - m.right, m.height}, {0.0f, 0.0f}, 16.0f);
        scene.find<UiElement>(row)->anchor.x = 0.0f;
        return row;
    };
    const auto   keyLabel = [&](const std::string& setting) {
        const auto key = now.key(setting.substr(4), map);
        return key ? inputSourceLabel(*key) : std::string();
    };
    entt::entity first = entt::null, second = entt::null;
    // Without a number, as a script will look for it by its name.
    std::string name = "Settings Menu";
    for (const entt::entity e : scene.entities()) if (scene.name(e) == name) { name = scene.uniqueName(name); break; }

    const entt::entity menu = m.add(name, Kind::Panel, entt::null, [&](UiElement& ui) { ui.layout = Layout::Column, ui.gap = 28.0f, ui.padding = 40.0f, ui.opacity = 0.94f, ui.size = glm::vec2(0.0f), ui.order = 100; });
    m.add("Title", Kind::Text, menu, [](UiElement& ui) { ui.text = "Settings", ui.fontSize = 44.0f, ui.padding = 0.0f; });
    const entt::entity columns = m.group("Columns", menu, Layout::Row, {0.0f, 0.0f}, {0.0f, 0.0f}, 56.0f);
    if (!shown.empty()) {
        const entt::entity list = first = listOf("Options", columns, shown.size());
        for (const GameSetting* s : shown) {
            const std::string  label = s->label.empty() ? s->name : s->label;
            const entt::entity row   = rowOf(label, list);
            m.text(row, "Label", label, 0.0f);
            switch (s->kind) {
                case GameSetting::Kind::Number:
                    m.text(row, "Value", "", 90.0f, s->name);
                    m.add("Slider", Kind::Slider, row, [&](UiElement& ui) {
                        ui.setting = s->name, ui.size = {250.0f, m.height * 0.7f}, ui.stretch = glm::vec2(0.0f);
                        ui.min = static_cast<float>(s->min), ui.max = static_cast<float>(s->max), ui.value = static_cast<float>(now.number(s->name, s->min));
                    });
                    break;
                case GameSetting::Kind::Toggle:
                    m.add("Toggle", Kind::Toggle, row, [&](UiElement& ui) { ui.setting = s->name, ui.text = "", ui.fontSize = m.height * 0.65f, ui.padding = 0.0f, ui.size = {250.0f, m.height}, ui.stretch = glm::vec2(0.0f), ui.value = now.on(s->name) ? 1.0f : 0.0f; });
                    break;
                default: m.button(row, "Choice", now.text(s->name), {250.0f, m.height}, s->name);
            }
        }
    }
    if (!bindings.empty()) {
        const entt::entity list = second = listOf("Keys", columns, bindings.size());
        for (const auto& [label, setting] : bindings) {
            const entt::entity row = rowOf(label, list);
            m.text(row, "Label", label, 0.0f);
            m.button(row, "Key", keyLabel(setting), {180.0f, m.height}, setting);
            m.button(row, "Second Key", "-", {180.0f, m.height}, setting + GameSettings::kSecond);
        }
    }
    // The shorter one begins at the top, like the other.
    if (first != entt::null && second != entt::null && shown.size() != bindings.size()) m.group("Rest", shown.size() < bindings.size() ? first : second, Layout::Free, {0.0f, 0.0f}, {0.0f, 1.0f}, 0.0f);
    m.height                 = 60.0f;
    const entt::entity below = m.group("Buttons", menu, Layout::Row, {0.0f, 0.0f}, {0.0f, 0.0f}, 24.0f);
    m.button(below, "Defaults", "Reset", {240.0f, 60.0f}, "defaults");
    m.button(below, "Back", "Back", {240.0f, 60.0f}, "close");
    scene.selected = menu;
    return menu;
}
