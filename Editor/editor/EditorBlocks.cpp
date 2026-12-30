// The building blocks of games in the editor: joints, collision layers, navigation, and menus and displays.
#include "editor/Editor.h"
#include "ui/SettingsMenu.h"

#include "editor/Theme.h"
#include "physics/PhysicsWorld.h"
#include "physics/Placement.h"
#include "scene/SplitAreas.h"
#include "scene/Decals.h"
#include "scene/Prefabs.h"
#include "runtime/SavedGames.h"
#include "script/Scripting.h"

#include <imgui.h>
#include <ImGuizmo.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <ctime>
#include <set>
#include <string_view>

namespace {

bool dragVec2(const char* label, glm::vec2& value, float step, float min, float max, const char* format, const char* tip) {
    ui::propertyLabel(label);
    ImGui::PushID(label);
    const bool changed = ImGui::DragFloat2("##value", &value.x, step, min, max, format, ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    ImGui::SetItemTooltip("%s", tip);
    return changed;
}

void color(const char* label, glm::vec3& value) {
    ui::propertyLabel(label);
    ImGui::PushID(label);
    ImGui::ColorEdit3("##value", &value.x);
    ImGui::PopID();
}

void checkbox(const char* id, bool* value) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::Checkbox(id, value);
    ImGui::PopStyleVar();
}

void drag(const char* label, float* value, float step, float min, float max, const char* format, const char* tip = nullptr) {
    ui::propertyLabel(label);
    ImGui::PushID(label);
    ImGui::DragFloat("##value", value, step, min, max, format, ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    if (tip) ImGui::SetItemTooltip("%s", tip);
}

template <typename Enum>
void combo(const char* label, Enum& value, const char* items, const char* tip) {
    ui::propertyLabel(label);
    ImGui::PushID(label);
    int i = static_cast<int>(value);
    if (ImGui::Combo("##value", &i, items)) value = static_cast<Enum>(i);
    ImGui::PopID();
    ImGui::SetItemTooltip("%s", tip);
}

}  // namespace

void Editor::chooseEntity(const char* label, EntityId& id, entt::entity self, const char* none, const std::function<bool(entt::entity)>& suits) {
    const entt::entity chosen = id ? scene_.findById(id) : entt::entity{entt::null};
    ui::propertyLabel(label);
    ImGui::PushID(label);
    if (ImGui::BeginCombo("##entity", chosen == entt::null ? none : scene_.name(chosen).c_str(), ImGuiComboFlags_HeightLarge)) {
        if (ImGui::Selectable(none, chosen == entt::null)) id = 0;
        for (const entt::entity other : scene_.entities()) {
            if (other == self || (suits && !suits(other))) continue;
            ImGui::PushID(static_cast<int>(scene_.id(other)));
            if (ImGui::Selectable(scene_.name(other).c_str(), other == chosen)) id = scene_.id(other);
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
}

void Editor::drawJoint(entt::entity e) {
    using Type  = Joint::Type;
    using Motor = Joint::Motor;
    Joint& j    = *scene_.find<Joint>(e);
    combo("Type", j.type, "Fixed\0Hinge\0Slider\0Ball\0Spring\0",
          "Fixed: glued together\nHinge: turns around the axis, like a door or a wheel\nSlider: moves along the axis, like a drawer or a lift\n"
          "Ball: turns freely around the anchor, like a chain\nSpring: keeps a distance between two points");
    chooseEntity("Connects to", j.target, e, "The world", [this](entt::entity x) {
        for (; x != entt::null; x = scene_.parent(x)) if (scene_.has<RigidBody>(x) || scene_.has<PlayerController>(x)) return true;
        return false;
    });
    ImGui::SetItemTooltip("Another object with physics, or a fixed place in the world");
    bool solid = false;
    for (entt::entity x = e; x != entt::null; x = scene_.parent(x)) solid |= scene_.has<RigidBody>(x);
    if (!solid) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color::kDanger), "This object needs the component Physics for the joint to work.");
        ImGui::PopTextWrapPos();
    }
    ui::propertyLabel("Anchor");
    ui::dragVec3("anchor", &j.anchor.x, 0.01f, 0.0f, 0.0f, "%.2f");
    ImGui::SetItemTooltip("Where the joint is, in metres from the centre of the object");
    const bool axis = j.type == Type::Hinge || j.type == Type::Slider;
    if (axis) {
        ui::propertyLabel("Axis");
        glm::vec3 edited = j.axis;
        if (ui::dragVec3("axis", &edited.x, 0.01f, -1.0f, 1.0f, "%.2f") && glm::length(edited) > 1e-4f) j.axis = edited;
        const bool  hinge = j.type == Type::Hinge;
        const float far   = hinge ? 180.0f : 1000.0f;
        ui::propertyLabel("Limits");
        checkbox("##limited", &j.limited);
        ImGui::SetItemTooltip("How far it can go from where it starts");
        if (j.limited) {
            drag("From", &j.min, hinge ? 0.5f : 0.01f, -far, 0.0f, hinge ? "%.0f°" : "%.2f m");
            drag("To", &j.max, hinge ? 0.5f : 0.01f, 0.0f, far, hinge ? "%.0f°" : "%.2f m");
        }
        combo("Motor", j.motor, "None\0Keeps a speed\0Goes to a position\0", "Drives the joint. Scripts can change it at any time: a door opens when its goal changes");
        if (j.motor == Motor::Speed) drag("Speed", &j.speed, hinge ? 1.0f : 0.01f, -100000.0f, 100000.0f, hinge ? "%.0f°/s" : "%.2f m/s");
        if (j.motor == Motor::Position) drag("Goal", &j.goal, hinge ? 0.5f : 0.01f, -far, far, hinge ? "%.0f°" : "%.2f m");
        if (j.motor != Motor::Off) drag("Strength", &j.force, 1.0f, 0.0f, 1e9f, j.force > 0.0f ? hinge ? "%.0f Nm" : "%.0f N" : "Unlimited", "The most that the motor can do. 0: whatever is needed");
        drag("Friction", &j.friction, 0.1f, 0.0f, 1e9f, hinge ? "%.1f Nm" : "%.1f N", "Slows it down when nothing drives it");
    }
    if (j.type == Type::Spring) {
        ui::propertyLabel("Other end");
        ui::dragVec3("targetAnchor", &j.targetAnchor.x, 0.01f, 0.0f, 0.0f, "%.2f");
        ImGui::SetItemTooltip("In metres from the centre of the other object, or a place in the world");
        drag("Length", &j.length, 0.01f, 0.0f, 100000.0f, j.length > 0.0f ? "%.2f m" : "As at the start");
    }
    if (j.type == Type::Spring || (axis && j.motor == Motor::Position)) {
        drag("Stiffness", &j.stiffness, 0.05f, 0.0f, 30.0f, j.stiffness > 0.0f ? "%.1f Hz" : "Rigid", "How often it would swing in a second");
        drag("Damping", &j.damping, 0.01f, 0.0f, 10.0f, "%.2f", "0: swings on and on. 1: doesn't swing");
    }
    drag("Breaks at", &j.breakForce, 5.0f, 0.0f, 1e9f, j.breakForce > 0.0f ? "%.0f N" : "Never", "A body of 1 kg pulls with about 10 N when it hangs");
    ui::propertyLabel("Can touch");
    checkbox("##collide", &j.collide);
    ImGui::SetItemTooltip("Whether the two objects collide with each other");
}

void Editor::drawJointLines(entt::entity e) {
    const Joint&         j  = *scene_.find<Joint>(e);
    const WorldTransform w  = scene_.world(e);
    ImDrawList*          dl = ImGui::GetBackgroundDrawList();
    const ImU32          color = ui::color::kAccent;
    const glm::vec3      at = w.position + w.rotation * j.anchor;
    glm::vec2            p, q;
    if (!projectToScreen(at, p)) return;
    dl->AddCircleFilled(ImVec2(p.x, p.y), ui::px(4), color);
    if (j.type == Joint::Type::Hinge || j.type == Joint::Type::Slider) {
        const glm::vec3 axis = w.rotation * glm::normalize(j.axis) * 0.6f;
        if (projectToScreen(at + axis, q)) dl->AddLine(ImVec2(p.x, p.y), ImVec2(q.x, q.y), color, ui::px(2));
        if (projectToScreen(at - axis, q)) dl->AddLine(ImVec2(p.x, p.y), ImVec2(q.x, q.y), color, ui::px(2));
    }
    const entt::entity target = j.target ? scene_.findById(j.target) : entt::entity{entt::null};
    if (target == entt::null && j.type != Joint::Type::Spring) return;
    const WorldTransform t = target == entt::null ? WorldTransform{} : scene_.world(target);
    if (projectToScreen(t.position + (j.type == Joint::Type::Spring ? t.rotation * j.targetAnchor : glm::vec3(0.0f)), q)) {
        dl->AddLine(ImVec2(p.x, p.y), ImVec2(q.x, q.y), (color & 0x00ffffff) | 0x80000000, ui::px(1.5f));
        dl->AddCircle(ImVec2(q.x, q.y), ui::px(4), color, 0, ui::px(1.5f));
    }
}

void Editor::drawNavigator(entt::entity e) {
    Navigator& n = *scene_.find<Navigator>(e);
    chooseEntity("Follows", n.target, e, "Nobody");
    ImGui::SetItemTooltip("Nobody: it only goes where scripts send it, with entity.go_to()");
    drag("Speed", &n.speed, 0.05f, 0.0f, 100.0f, "%.1f m/s");
    drag("Acceleration", &n.acceleration, 0.2f, 0.1f, 10000.0f, "%.0f m/s²");
    drag("Turns", &n.turnSpeed, 2.0f, 0.0f, 100000.0f, n.turnSpeed > 0.0f ? "%.0f deg/s" : "No", "How fast it turns to look where it walks. 0: it keeps its direction");
    drag("Stops at", &n.stopDistance, 0.01f, 0.0f, 1000.0f, "%.2f m", "So far away from the goal");
    ui::propertyLabel("Avoid others");
    checkbox("##avoid", &n.avoid);
    ImGui::SetItemTooltip("Walks around players and others with a Navigator");
    ui::propertyLabel("");
    if (ImGui::Button(showWalkable_ ? "Hide walkable ground" : "Show walkable ground", ImVec2(-FLT_MIN, 0))) showWalkable_ = !showWalkable_;
}

void Editor::drawNetworkObject(entt::entity e) {
    NetworkObject& n = *scene_.find<NetworkObject>(e);
    ImGui::PushTextWrapPos(0.0f);
    if (project_.multiplayer.kind == Project::Multiplayer::Kind::Off) ImGui::TextDisabled("Has no effect: multiplayer is off in View > Project.");
    else ImGui::TextDisabled("The server decides about it, and runs its scripts. The others see the same.");
    ImGui::PopTextWrapPos();
    ui::propertyLabel("Movement");
    checkbox("##netMovement", &n.movement);
    ImGui::SetItemTooltip("Everybody sees where it moves. Off for what never does, or moves by itself everywhere");
    if (scene_.has<Animator>(e)) {
        ui::propertyLabel("Animation");
        checkbox("##netAnimation", &n.animation);
        ImGui::SetItemTooltip("Everybody sees the same states and parameters");
    }
    ui::propertyLabel("Stays");
    checkbox("##netStays", &n.stays);
    ImGui::SetItemTooltip("When the player leaves to whom a script has given it. Otherwise it is removed then");
    if (!playing()) return;
    ui::propertyLabel("Belongs to");
    std::string owner = n.owner ? "player " + std::to_string(n.owner) : "the server";
    for (const network::Player& p : runtime_->session().players()) if (p.id == n.owner) owner = p.name;
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", owner.c_str());
}

// ---- Particles ----

void Editor::drawAddParticlesMenu() {
    if (ImGui::MenuItem("Fire")) addEffect(ParticleEmitter::Effect::Fire);
    ImGui::SetItemTooltip("With a light");
    if (ImGui::MenuItem("Smoke")) addEffect(ParticleEmitter::Effect::Smoke);
    if (ImGui::MenuItem("Sparks")) addEffect(ParticleEmitter::Effect::Sparks);
}

void Editor::addEffect(ParticleEmitter::Effect effect) {
    scene_.addEffect(effect, freeSpot(0.6f) + glm::vec3(0.0f, effect == ParticleEmitter::Effect::Sparks ? 0.5f : 0.1f, 0.0f));
}

void Editor::drawParticles(entt::entity e) {
    ParticleEmitter&        p      = *scene_.find<ParticleEmitter>(e);
    ParticleEmitter::Effect effect = p.effect;
    combo("Effect", effect, "Fire\0Smoke\0Sparks\0", "Sets everything below to what suits it");
    if (effect != p.effect) p.setEffect(effect);
    ui::propertyLabel("Active");
    checkbox("##active", &p.active);
    ImGui::SetItemTooltip("Sends out particles along the green arrow of the object. Scripts can switch it: entity.particles.active = True");
    ImGui::SameLine();
    if (ImGui::Button("Restart")) particles().restart(scene_.id(e));
    drag("Per second", &p.rate, std::max(p.rate * 0.01f, 0.05f), 0.0f, 100000.0f, "%.1f");
    ui::propertyLabel("Burst");
    ImGui::DragInt("##burst", &p.burst, 0.5f, 0, 100000, "%d", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("So many at once when it becomes active");
    drag("Duration", &p.duration, 0.05f, 0.0f, 1e6f, p.duration > 0.0f ? "%.1f s" : "Forever");
    ui::propertyLabel("Warm");
    checkbox("##warm", &p.warm);
    ImGui::SetItemTooltip("Starts as if it had been running for a while");

    ImGui::SeparatorText("Movement");
    drag("Lifetime", &p.lifetime, 0.02f, 0.02f, 120.0f, "%.2f s");
    drag("Variation", &p.variation, 0.005f, 0.0f, 1.0f, "%.2f", "How much lifetimes, speeds and sizes differ");
    ui::propertyLabel("Area");
    ui::dragVec3("area", &p.area.x, 0.01f, 0.0f, 10000.0f, "%.2f");
    ImGui::SetItemTooltip("The box in which they start, in metres. For rain: a wide one, high above");
    drag("Speed", &p.speed, 0.02f, 0.0f, 1000.0f, "%.2f m/s");
    drag("Spread", &p.spread, 0.5f, 0.0f, 360.0f, "%.0f°", "The angle of the cone. 360: in all directions");
    drag("Gravity", &p.gravity, 0.005f, -100.0f, 100.0f, "%.2f", "1: they fall like everything else. Negative: they rise");
    drag("Air drag", &p.drag, 0.01f, 0.0f, 100.0f, "%.2f");
    drag("Turbulence", &p.turbulence, 0.02f, 0.0f, 1000.0f, "%.2f", "Swirls them around");
    combo("When they hit", p.hit, "Nothing\0Bounce\0Stay\0Disappear\0", "What happens to them at a floor, wall or character. They only hit what is in the picture");
    if (p.hit == ParticleEmitter::Hit::Bounce) drag("Bounciness", &p.bounce, 0.005f, 0.0f, 1.0f, "%.2f", "How much of their speed they keep");
    drag("Spin", &p.spin, 1.0f, 0.0f, 10000.0f, "%.0f°/s");
    ui::propertyLabel("Move along");
    checkbox("##attached", &p.attached);
    ImGui::SetItemTooltip("The particles move and turn with the object, instead of staying behind");

    ImGui::SeparatorText("Looks");
    drag("Size", &p.size, 0.005f, 0.0f, 1000.0f, "%.3f m", "At first");
    drag("Size at end", &p.endSize, 0.005f, 0.0f, 1000.0f, "%.3f m");
    drag("Stretch", &p.stretch, 0.001f, 0.0f, 10.0f, "%.3f s", "Draws them as long as the way they go in this time: sparks and rain");
    color("Color", p.color);
    color("Color at end", p.endColor);
    drag("Brightness", &p.brightness, 0.01f, 0.0f, 1000.0f, "%.2f");
    drag("Opacity", &p.opacity, 0.005f, 0.0f, 1.0f, "%.2f");
    drag("Fade in", &p.fadeIn, 0.005f, 0.0f, 1.0f, "%.2f", "The part of their life in which they appear");
    drag("Ragged", &p.detail, 0.005f, 0.0f, 1.0f, "%.2f", "0: smooth and round. Without a texture");
    ui::propertyLabel("Shines");
    checkbox("##additive", &p.additive);
    ImGui::SetItemTooltip("Adds its light to what is behind it, like fire. Otherwise it covers it, like smoke");
    ui::propertyLabel("Lit");
    checkbox("##lit", &p.lit);
    ImGui::SetItemTooltip("By the lights of the scene. Otherwise it always has its own color");
    Surface chosen;  // the texture chooser is made for materials
    chosen.colorMap = {p.texture, p.textureId};
    drawTextureSlot(chosen, TextureSlot::Color, "Texture");
    p.texture = chosen.colorMap.path, p.textureId = chosen.colorMap.id;
}

// ---- User interface of the game ----

void Editor::drawAddUiMenu() {
    using Kind = UiElement::Kind;
    const auto item = [&](const char* name, Kind kind, const char* tip) {
        if (ImGui::MenuItem(name)) addUi(kind);
        ImGui::SetItemTooltip("%s", tip);
    };
    item("Panel", Kind::Panel, "Holds others, one below the other, beside each other or anywhere");
    item("Text", Kind::Text, "Such as a score or a title");
    item("Button", Kind::Button, "Can be clicked: on_click() in a script");
    item("Picture", Kind::Picture, "An image file");
    item("Slider", Kind::Slider, "Such as the volume: on_change() in a script");
    item("Toggle", Kind::Toggle, "On or off");
    item("Text field", Kind::Field, "The player can write in it, such as a name: on_change() in a script, and on_click() after Enter");
    item("Bar", Kind::Bar, "Such as health or progress; scripts set its value");
    ImGui::Separator();
    if (ImGui::MenuItem("Settings menu")) {
        std::string message;
        addSettingsMenu(message);
        notify(message);
    }
    ImGui::SetItemTooltip("With everything that players can change (View > Game Settings). It works without a script,\nand can be changed like any other menu");
}

// Into the selected panel, or beside the selected element.
void Editor::addUi(UiElement::Kind kind) {
    entt::entity parent = scene_.selected;
    if (parent != entt::null && !scene_.has<UiElement>(parent)) parent = entt::null;
    if (parent != entt::null && scene_.find<UiElement>(parent)->kind != UiElement::Kind::Panel) parent = scene_.parent(parent);
    if (parent != entt::null && !scene_.has<UiElement>(parent)) parent = entt::null;
    scene_.addUi(kind, parent);
    showGameUi_ = true;
}

void Editor::drawUi(entt::entity e) {
    using Kind   = UiElement::Kind;
    UiElement& u = *scene_.find<UiElement>(e);
    Kind       kind = u.kind;
    combo("Kind", kind, "Panel\0Text\0Picture\0Button\0Slider\0Toggle\0Bar\0Text field\0", "What it is");
    if (kind != u.kind) u.setKind(kind);
    ui::propertyLabel("Visible");
    checkbox("##visible", &u.visible);
    ImGui::SetItemTooltip("With everything in it. Scripts show a menu with entity.ui.visible = True");
    ui::propertyLabel("Enabled");
    checkbox("##enabled", &u.enabled);

    if (u.kind != Kind::Panel && u.kind != Kind::Picture && u.kind != Kind::Field) chooseSetting(u.setting, u.kind);
    const char* const texts = "Text";
    ui::propertyLabel(texts);
    ImGui::InputTextMultiline("##text", &u.text, ImVec2(ImGui::GetContentRegionAvail().x, ImGui::GetTextLineHeight() * 2.0f + ImGui::GetStyle().FramePadding.y * 2.0f));
    if (!u.text.empty()) {
        drag("Font size", &u.fontSize, 0.5f, 1.0f, 1000.0f, "%.0f");
        combo("Align", u.align, "Left\0Centre\0Right\0", "Of the text");
        chooseFont(u);
    }
    if (!u.text.empty() || GameUi::reacts(u)) color("Text color", u.textColor);
    if (u.kind == Kind::Picture) {
        Surface chosen;  // the texture chooser is made for materials
        chosen.colorMap = {u.image, u.imageId};
        drawTextureSlot(chosen, TextureSlot::Color, "Picture");
        u.image = chosen.colorMap.path, u.imageId = chosen.colorMap.id;
    }
    if (u.kind == Kind::Slider || u.kind == Kind::Bar) {
        drag("Value", &u.value, (u.max - u.min) * 0.005f, u.min, u.max, "%.3g");
        ui::propertyLabel("Range");
        ImGui::DragFloatRange2("##range", &u.min, &u.max, 0.1f, 0.0f, 0.0f, "%.3g", "%.3g");
        if (u.kind == Kind::Slider) drag("Steps", &u.step, 0.01f, 0.0f, 1e6f, u.step > 0.0f ? "%.3g" : "None", "The value is always a multiple of it");
    }
    if (u.kind == Kind::Toggle) {
        bool on = u.value > 0.5f;
        ui::propertyLabel("On");
        checkbox("##on", &on);
        u.value = on ? 1.0f : 0.0f;
    }

    // Nine places, as they are on the screen.
    ui::propertyLabel("Place");
    const float  gap = ui::px(3), side = ui::px(22);
    const ImVec2 from = ImGui::GetCursorPos();
    for (int i = 0; i < 9; ++i) {
        const glm::vec2 anchor(static_cast<float>(i % 3) * 0.5f, static_cast<float>(i / 3) * 0.5f);
        ImGui::PushID(i);
        ImGui::SetCursorPos(ImVec2(from.x + static_cast<float>(i % 3) * (side + gap), from.y + static_cast<float>(i / 3) * (side + gap)));
        const bool chosen = glm::distance(u.anchor, anchor) < 0.01f;
        if (chosen) ImGui::PushStyleColor(ImGuiCol_Button, ui::color::kAccent);
        if (ImGui::Button("##anchor", ImVec2(side, side))) u.anchor = anchor, u.offset = glm::vec2(0.0f);
        if (chosen) ImGui::PopStyleColor();
        ImGui::SetItemTooltip("Which edge, corner or middle of the parent or of the screen it keeps to");
        ImGui::PopID();
    }
    dragVec2("Offset", u.offset, 1.0f, -100000.0f, 100000.0f, "%.0f", "To the right and down from there. The screen is 1080 units high whatever its size. It can also be dragged with the mouse");
    dragVec2("Size", u.size, 1.0f, 0.0f, 100000.0f, "%.0f", "Width and height in units. 0: as large as its contents");
    dragVec2("Stretch", u.stretch, 0.005f, 0.0f, 100.0f, "%.2f", "Added to the size: this part of the parent's width and height. 1: fills it. Along a column or row: its share of the room that is left");
    int order = u.order;
    ui::propertyLabel("Order");
    if (ImGui::DragInt("##order", &order, 0.1f, -10000, 10000)) u.order = order;
    ImGui::SetItemTooltip("Higher ones are in front, or come later in a column or row");
    if (u.kind == Kind::Panel || scene_.hasChildren(e)) {
        combo("Contents", u.layout, "Anywhere\0In a column\0In a row\0", "How those within it are placed");
        if (u.layout != UiElement::Layout::Free) drag("Gap", &u.gap, 0.5f, -10000.0f, 10000.0f, "%.0f", "Between them");
    }
    drag("Padding", &u.padding, 0.5f, 0.0f, 10000.0f, "%.0f", "Free room around the contents or the text");
    if (u.kind == Kind::Panel) {
        ui::propertyLabel("Scroll");
        checkbox("##scroll", &u.scroll);
        ImGui::SetItemTooltip("If there is more in it than fits, players can scroll. Give it a height for this, or a width if its contents are in a row");
        if (u.scroll) drag("Scrolled", &u.scrolled, 1.0f, 0.0f, 100000.0f, "%.0f", "How far, to see and edit what is further down");
    }
    color(u.kind == Kind::Picture ? "Tint" : "Color", u.color);
    if (u.kind == Kind::Slider || u.kind == Kind::Bar || u.kind == Kind::Toggle) color("Filled", u.fillColor);
    drag("Opacity", &u.opacity, 0.005f, 0.0f, 1.0f, "%.2f", "Of the background or the picture");
    drag("Corners", &u.radius, 0.2f, 0.0f, 10000.0f, "%.0f", "How round they are");
}

// What an element shows and changes by itself.
void Editor::chooseSetting(std::string& setting, UiElement::Kind kind) {
    using Kind                          = UiElement::Kind;
    using S                             = GameSetting::Kind;
    const std::vector<GameSetting> all  = project_.allSettings();
    const auto                     name = [&](const std::string& s) -> std::string {
        if (s.empty()) return "None";
        if (s == "defaults") return "Sets everything back";
        if (s == "close") return "Closes the menu";
        if (s == LoadingScreen::kLink) return "How far a scene has loaded";
        if (s.starts_with("key:")) return s.ends_with(GameSettings::kSecond) ? "Second key: " + s.substr(4, s.size() - 6) : "Key: " + s.substr(4);
        for (const GameSetting& x : all) if (x.name == s) return x.label.empty() ? x.name : x.label;
        return s + " (missing)";
    };
    ui::propertyLabel("Setting");
    if (ImGui::BeginCombo("##setting", name(setting).c_str(), ImGuiComboFlags_HeightLarge)) {
        const auto item = [&](const std::string& s) { if (ImGui::Selectable((name(s) + "##" + s).c_str(), s == setting)) setting = s; };
        item("");
        for (const GameSetting& s : all) {
            const bool fits = kind == Kind::Text || (kind == Kind::Button && (s.kind == S::Choice || s.kind == S::Toggle)) || (kind == Kind::Toggle && s.kind == S::Toggle) ||
                              ((kind == Kind::Slider || kind == Kind::Bar) && s.kind == S::Number);
            if (fits && s.kind != S::Keys) item(s.name);
        }
        if (kind == Kind::Bar || kind == Kind::Text) item(LoadingScreen::kLink);
        if (kind == Kind::Button) {
            ImGui::Separator();
            for (const InputAction& a : scene_.environment.input.actions) for (const InputBinding& b : a.bindings) {
                if (GameSettings::sameDevice(b.source, b.source)) item("key:" + a.name + "/" + inputSourceName(b.source)), item("key:" + a.name + "/" + inputSourceName(b.source) + GameSettings::kSecond);
            }
            ImGui::Separator();
            item("defaults");
            item("close");
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Shows and changes this setting of the player, without a script. See View > Game Settings");
}

entt::entity Editor::addSettingsMenu(std::string& message) {
    message = "Added a settings menu. Turn off Visible until your game opens it";
    if (Project p = project_; p && p.letPlayersChooseAll()) {
        std::string error;
        if (changeProject(p, error)) message = "Added a settings menu. Players can change everything in it now, see View > Game Settings";
    }
    showGameUi_ = true;
    return ::addSettingsMenu(scene_, project_.allSettings(), scene_.environment.input);
}

// What players can change, and how it is at first.
void Editor::drawGameSettings() {
    if (!showGameSettings_ || !project_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(60), viewportPos_.y + ui::px(50)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(560), ui::px(680)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Game Settings", &showGameSettings_, ImGuiWindowFlags_NoDocking)) return ImGui::End();
    // Taken over when an edit is finished, like in the Project window.
    static std::vector<GameSetting> edited, shown;
    static std::string              folder;
    if (shown != project_.settings || folder != project_.folder) edited = shown = project_.settings, folder = project_.folder;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Players can change what is ticked. The rest stays as it is here. What a player has changed is kept on their computer, apart from saved games.");
    ImGui::PopTextWrapPos();

    std::vector<GameSetting> all    = GameSettings::complete(edited);
    if (!project_.hdr) std::erase_if(all, [](const GameSetting& s) { return GameSettings::forHdr(s.name); });
    std::string              remove;
    const float              square = ImGui::GetFrameHeight(), gap = ui::px(6);
    if (ImGui::BeginTable("##settings", 4, ImGuiTableFlags_BordersInnerH | ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Players", ImGuiTableColumnFlags_WidthFixed, ui::px(60));
        ImGui::TableSetupColumn("Setting", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("At first", ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableSetupColumn("##remove", ImGuiTableColumnFlags_WidthFixed, square);
        ImGui::TableHeadersRow();
        for (GameSetting& s : all) {
            const GameSetting before = s;
            const bool        known  = GameSettings::builtIn(s.name).has_value();
            ImGui::PushID(s.name.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            checkbox("##players", &s.players);
            ImGui::TableNextColumn();
            if (known) {
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(s.name.starts_with("volume:") ? ("Volume: " + s.label).c_str() : s.label.c_str());
            } else {
                ImGui::SetNextItemWidth(-FLT_MIN);
                ImGui::InputText("##label", &s.label);
            }
            ImGui::SetItemTooltip("In scripts: game.settings[\"%s\"]", s.name.c_str());
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (s.name == GameSettings::kFullscreen || s.name == GameSettings::kResolution) {
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%s", s.name == GameSettings::kFullscreen ? (project_.window.fullscreen ? "On, see View > Project" : "Off, see View > Project") : "See View > Project");
            } else if (s.kind == GameSetting::Kind::Toggle) {
                bool on = std::get<bool>(s.start);
                checkbox("##start", &on);
                s.start = on;
            } else if (s.kind == GameSetting::Kind::Number) {
                float value = static_cast<float>(std::get<double>(s.start));
                if (ImGui::SliderFloat("##start", &value, static_cast<float>(s.min), static_cast<float>(s.max), "%.2f", ImGuiSliderFlags_AlwaysClamp)) s.start = std::clamp(static_cast<double>(value), s.min, s.max);
                if (!known) {
                    float range[2] = {static_cast<float>(s.min), static_cast<float>(s.max)};
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    if (ImGui::DragFloat2("##range", range, 0.05f, 0.0f, 0.0f, "%.2f") && range[0] < range[1]) {
                        s.min   = range[0], s.max = range[1];
                        s.start = std::clamp(std::get<double>(s.start), s.min, s.max);
                    }
                    ImGui::SetItemTooltip("The least and the most");
                }
            } else if (s.kind == GameSetting::Kind::Choice) {
                const std::string start = std::get<std::string>(s.start);
                if (ImGui::BeginCombo("##start", start.c_str())) {
                    for (const std::string& o : s.options) if (ImGui::Selectable(o.c_str(), o == start)) s.start = o;
                    ImGui::EndCombo();
                }
                if (s.name == GameSettings::kQuality) {
                    ImGui::PushID("offered");
                    const std::vector<std::string> every = GameSettings::builtIn(s.name)->options;
                    std::vector<std::string>       kept;
                    for (size_t i = 0; i < every.size(); ++i) {
                        bool on = std::find(s.options.begin(), s.options.end(), every[i]) != s.options.end();
                        if (i > 0) {  // Automatic is always there
                            if (i % 2 == 0) ImGui::SameLine(ui::px(110));
                            checkbox(every[i].c_str(), &on);
                            ImGui::SetItemTooltip("Whether players can choose it");
                        }
                        if (on) kept.push_back(every[i]);
                    }
                    if (kept.size() > 1) s.options = kept;
                    if (std::find(s.options.begin(), s.options.end(), std::get<std::string>(s.start)) == s.options.end()) s.start = s.options.front();
                    ImGui::PopID();
                }
                if (!known) {
                    std::string list;
                    for (const std::string& o : s.options) list += (list.empty() ? "" : ", ") + o;
                    ImGui::SetNextItemWidth(-FLT_MIN);
                    if (ImGui::InputText("##options", &list)) {
                        std::vector<std::string> options;
                        for (size_t from = 0; from <= list.size();) {
                            const size_t to = std::min(list.find(',', from), list.size());
                            std::string  o  = list.substr(from, to - from);
                            // The last one is still being typed.
                            if (!o.empty() && o.front() == ' ') o.erase(0, 1);
                            if (!o.empty() || to < list.size()) options.push_back(o);
                            from = to + 1;
                        }
                        if (options.empty()) options.push_back("");
                        s.options = options;
                        if (std::find(options.begin(), options.end(), start) == options.end()) s.start = options.front();
                    }
                    ImGui::SetItemTooltip("What there is to choose from, with commas between");
                }
            } else {
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("See View > Input Mapping");
            }
            ImGui::TableNextColumn();
            if (!known && ui::iconButton("##remove", ui::Icon::Trash, nullptr, ImVec2(square, square), false, ui::color::kTextDim)) remove = s.name;
            ImGui::PopID();
            if (s == before) continue;
            const auto it = std::find_if(edited.begin(), edited.end(), [&](const GameSetting& x) { return x.name == s.name; });
            if (it != edited.end()) *it = s;
            else edited.push_back(s);
        }
        ImGui::EndTable();
    }
    if (!remove.empty()) std::erase_if(edited, [&](const GameSetting& s) { return s.name == remove; });

    ui::sectionHeader("A setting of your own");
    ImGui::SetNextItemWidth(ui::px(200));
    ImGui::InputTextWithHint("##new", "Name, such as difficulty", &newSetting_);
    const bool usable = !newSetting_.empty() && std::none_of(all.begin(), all.end(), [&](const GameSetting& s) { return s.name == newSetting_; }) &&
                        GameSettings::problem({newSetting_, newSetting_}).empty();
    ImGui::BeginDisabled(!usable);
    const auto add = [&](const char* label, const GameSetting& s) {
        ImGui::SameLine(0.0f, gap);
        if (ImGui::Button(label)) edited.push_back(s), newSetting_.clear();
    };
    const std::string own = newSetting_;
    std::string       label = own;  // "Friendly fire" for friendly_fire
    std::replace(label.begin(), label.end(), '_', ' ');
    if (!label.empty() && label[0] >= 'a' && label[0] <= 'z') label[0] -= 'a' - 'A';
    using K               = GameSetting::Kind;
    add("On or off", {own, label, K::Toggle, false, 0.0, 1.0, {}, true});
    add("Number", {own, label, K::Number, 0.5, 0.0, 1.0, {}, true});
    add("Choice", {own, label, K::Choice, std::string("Normal"), 0.0, 1.0, {"Easy", "Normal", "Hard"}, true});
    ImGui::EndDisabled();
    for (const AudioGroup& g : scene_.environment.audio.groups) {
        const std::string name = "volume:" + g.name;
        if (std::any_of(all.begin(), all.end(), [&](const GameSetting& s) { return s.name == name; })) continue;
        if (ImGui::Button(("Add the volume of " + g.name).c_str())) {
            GameSetting s = *GameSettings::builtIn(name);
            s.players     = true;
            edited.push_back(s);
        }
    }

    ui::sectionHeader("While testing");
    if (ImGui::Button("Forget what I have set")) {
        if (playing()) runtime_->resetSettings();
        else {
            GameSettings mine = playerSettings();
            std::string  problem;
            mine.reset();
            if (!mine.save(problem)) notify(problem, true);
        }
        notify("The settings are as for a new player");
    }
    ImGui::SetItemTooltip("While you play in the editor, your changes are kept as for any player.\nThis puts them back to how the game starts");

    if (edited != project_.settings && !ImGui::IsAnyItemActive()) {
        Project     p = project_;
        std::string error;
        p.settings = edited;
        if (!changeProject(p, error)) notify("The settings could not be changed: " + error, true);
        edited = shown = project_.settings;
    }
    ImGui::End();
}

void Editor::updateGameUi() {
    const float dots = std::max(ImGui::GetIO().DisplayFramebufferScale.x, 1e-3f);
    uiQuads_.clear();
    if (viewportSize_.x < 1.0f || viewportSize_.y < 1.0f || (!playing() && !showGameUi_)) return;
    if (playing()) runtime_->setScreen(viewportSize_ * dots);
    else gameUi_.veil = true, gameUi_.layout(scene_, viewportSize_ * dots);
    uiQuads_ = playing() ? runtime_->drawUi(viewportPos_ * dots) : gameUi_.draw(scene_, viewportPos_ * dots);
}

Renderer::Overlay Editor::gameUi() const {
    const glm::vec2 dots = glm::vec2(ImGui::GetIO().DisplayFramebufferScale.x);
    const glm::vec2 from = glm::max(viewportPos_ * dots, glm::vec2(0.0f)), size = glm::max(viewportSize_ * dots, glm::vec2(0.0f));
    return {uiQuads_, {{static_cast<int32_t>(from.x), static_cast<int32_t>(from.y)}, {static_cast<uint32_t>(size.x), static_cast<uint32_t>(size.y)}}};
}

bool Editor::editGameUi() {
    if (playing()) return runtime_->ui().interactive();
    if (!showGameUi_) return false;
    const ImGuiIO&  io    = ImGui::GetIO();
    const float     unit  = gameUi_.scale() / std::max(io.DisplayFramebufferScale.x, 1e-3f);  // in the coordinates of the mouse
    const glm::vec2 mouse = (glm::vec2(io.MousePos.x, io.MousePos.y) - viewportPos_) / unit;
    if (uiDragged_) {
        const entt::entity e = scene_.findById(uiDragged_);
        UiElement*         u = e == entt::null ? nullptr : scene_.find<UiElement>(e);
        if (!u || !ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
            uiDragged_ = 0;
            if (e != entt::null && uiMoved_ == glm::vec2(0.0f)) scene_.selected = e;  // a click on one of several
            return true;
        }
        uiMoved_ += glm::vec2(io.MouseDelta.x, io.MouseDelta.y) / unit;
        if (glm::length(uiMoved_) * unit < ui::px(3) && (uiResized_ ? u->size : u->offset) == uiStart_) return true;  // only a click
        glm::vec2 to = uiStart_ + uiMoved_;
        to = snapEnabled_ || io.KeyCtrl ? glm::round(to / 10.0f) * 10.0f : glm::round(to);
        if (uiResized_) u->size = glm::max(to, glm::vec2(8.0f));
        else {
            const glm::vec2 by = to - u->offset;
            for (const entt::entity x : scene_.selectedTops()) {
                if (UiElement* other = scene_.find<UiElement>(x); other && x != e && !scene_.locked(x)) other->offset += by;
            }
            u->offset = to;
        }
        return true;
    }
    if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left) || ImGuizmo::IsUsing()) return false;
    const auto begin = [&](const GameUi::Item& i, bool resize) {
        if (io.KeyCtrl || io.KeyShift) return scene_.toggleSelected(i.entity), true;
        const UiElement& u = *scene_.find<UiElement>(i.entity);
        if (resize || !scene_.isSelected(i.entity)) scene_.selected = i.entity;
        uiDragged_         = i.id;
        uiResized_         = resize;
        uiStart_           = resize ? i.size : u.offset;
        uiMoved_           = glm::vec2(0.0f);
        return true;
    };
    const auto within = [&](const GameUi::Item& i) { return mouse.x >= i.position.x && mouse.y >= i.position.y && mouse.x < i.position.x + i.size.x && mouse.y < i.position.y + i.size.y; };
    if (const GameUi::Item* s = scene_.selected == entt::null ? nullptr : gameUi_.find(scene_.selectedId())) {
        if (glm::distance(mouse, s->position + s->size) * unit < ui::px(8)) return begin(*s, true);
    }
    // Here texts count as well, unlike in the game.
    const auto& items = gameUi_.items();
    for (size_t n = items.size(); n-- > 0;) {
        const UiElement* u = scene_.find<UiElement>(items[n].entity);
        if (u && within(items[n]) && (u->kind != UiElement::Kind::Panel || u->opacity > 0.01f)) return begin(items[n], false);
    }
    return false;
}

void Editor::drawUiFrame() {
    if (playing() || !showGameUi_ || scene_.selected == entt::null) return;
    const GameUi::Item* i = gameUi_.find(scene_.selectedId());
    if (!i) return;
    const float     unit = gameUi_.scale() / std::max(ImGui::GetIO().DisplayFramebufferScale.x, 1e-3f);
    const glm::vec2 a = viewportPos_ + i->position * unit, b = a + i->size * unit;
    ImDrawList*     dl = ImGui::GetBackgroundDrawList();
    dl->AddRect(ImVec2(a.x, a.y), ImVec2(b.x, b.y), ui::color::kAccent, 0.0f, 0, ui::px(1.5f));
    dl->AddCircleFilled(ImVec2(b.x, b.y), ui::px(5), ui::color::kAccent);
}

void Editor::drawWalkable() {
    // Not in each frame; the ground of a large scene takes some milliseconds.
    if (const double now = ImGui::GetTime(); now >= groundTime_) {
        groundTime_ = now + 0.5;
        if (!playing()) ground_.update(scene_);
        const NavMesh& mesh = playing() ? runtime_->navigators().ground(scene_) : ground_;
        groundTriangles_    = mesh.triangles(camera_.position(), 60.0f);
        if (groundTriangles_.size() > 3 * 20000) groundTriangles_.resize(3 * 20000);
    }
    ImDrawList*           dl    = ImGui::GetBackgroundDrawList();
    const ImDrawListFlags flags = dl->Flags;
    dl->Flags &= ~ImDrawListFlags_AntiAliasedFill;  // no seams
    const ImVec2    size   = ImGui::GetIO().DisplaySize;
    const glm::mat4 toClip = camera_.projection(size.x / std::max(size.y, 1.0f)) * camera_.view();
    const float     front  = std::max(camera_.nearPlane, 0.1f);
    for (size_t i = 0; i + 2 < groundTriangles_.size(); i += 3) {
        glm::vec4 corner[3];
        for (size_t k = 0; k < 3; ++k) corner[k] = toClip * glm::vec4(groundTriangles_[i + k], 1.0f);
        // Without the part that is behind the camera, up to four corners are left.
        ImVec2 p[4];
        int    n = 0;
        ImVec2 low(FLT_MAX, FLT_MAX), high(-FLT_MAX, -FLT_MAX);
        auto   add = [&](const glm::vec4& c) {
            p[n]   = ImVec2((c.x / c.w * 0.5f + 0.5f) * size.x, (0.5f - c.y / c.w * 0.5f) * size.y);
            low    = ImVec2(std::min(low.x, p[n].x), std::min(low.y, p[n].y));
            high   = ImVec2(std::max(high.x, p[n].x), std::max(high.y, p[n].y));
            ++n;
        };
        for (int k = 0; k < 3; ++k) {
            const glm::vec4 &a = corner[k], &b = corner[(k + 1) % 3];
            if (a.w >= front) add(a);
            if ((a.w >= front) != (b.w >= front)) add(glm::mix(a, b, (front - a.w) / (b.w - a.w)));
        }
        if (n < 3 || low.x > viewportPos_.x + viewportSize_.x || low.y > viewportPos_.y + viewportSize_.y || high.x < viewportPos_.x || high.y < viewportPos_.y) continue;
        dl->AddConvexPolyFilled(p, n, IM_COL32(60, 170, 230, 70));
    }
    dl->Flags = flags;
    if (!playing()) return;
    for (const entt::entity e : scene_.registry().view<const Navigator>()) {
        glm::vec3 from = scene_.world(e).position;
        for (const glm::vec3& to : runtime_->navigators().way(scene_.id(e))) {
            glm::vec2 p, q;
            if (projectToScreen(from, p) && projectToScreen(to, q)) dl->AddLine(ImVec2(p.x, p.y), ImVec2(q.x, q.y), ui::color::kAccent, ui::px(2));
            from = to;
        }
    }
}

void Editor::chooseLayer(std::string& layer) {
    const CollisionLayers& layers = scene_.environment.collision;
    const bool known = std::find(layers.names.begin(), layers.names.end(), layer) != layers.names.end();
    ui::propertyLabel("Layer");
    if (ImGui::BeginCombo("##layer", known ? layer.c_str() : (layer + " (missing)").c_str())) {
        for (const std::string& name : layers.names) if (ImGui::Selectable(name.c_str(), name == layer)) layer = name;
        ImGui::Separator();
        if (ImGui::Selectable("Edit layers...")) showLayers_ = true;
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("Decides what it collides with, see View > Collision Layers");
}

// Also useful to try out something in the middle of a level again and again.
void Editor::drawMultiplayer() {
    if (!showMultiplayer_ || !project_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(80), viewportPos_.y + ui::px(110)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(420), ui::px(350)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Multiplayer", &showMultiplayer_, ImGuiWindowFlags_NoDocking)) return ImGui::End();
    using State = network::Session::State;
    ImGui::PushTextWrapPos(0.0f);
    if (project_.multiplayer.kind == Project::Multiplayer::Kind::Off) {
        ImGui::TextDisabled("It is off in this project.");
        if (ImGui::Button("Open the project settings")) showProject_ = true;
        ImGui::PopTextWrapPos();
        return ImGui::End();
    }
    const State state = runtime_ ? runtime_->session().state() : State::Off;
    std::string problem;
    if (!runtime_) ImGui::TextDisabled("Play the game to host it, or to join one. Menus of the game can do the same with game.network.");
    else if (state == State::Off) {
        ui::propertyLabel("Your name");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##name", "Player", &playerName_);
        ImGui::Checkbox("Only for this computer", &hostLocal_);
        ImGui::SetItemTooltip("Nobody else can join. Windows may ask about its firewall otherwise");
        const float half = (ImGui::GetContentRegionAvail().x - ui::px(6)) * 0.5f;
        ImGui::BeginDisabled(!project_.multiplayer.peerToPeer());
        if (ImGui::Button("Host", ImVec2(half, 0)) && !runtime_->host(playerName_, false, 0, hostLocal_, problem)) notify(problem, true);
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, ui::px(6));
        ImGui::BeginDisabled(!project_.multiplayer.dedicated());
        if (ImGui::Button("Be a server", ImVec2(half, 0)) && !runtime_->host("", true, 0, hostLocal_, problem)) notify(problem, true);
        ImGui::SetItemTooltip("As if started with --server: nobody plays here");
        ImGui::EndDisabled();
        ImGui::Dummy(ImVec2(0, ui::px(4)));
        ui::propertyLabel("Address");
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputText("##address", &joinAddress_);
        ImGui::BeginDisabled(joinAddress_.empty());
        if (ImGui::Button("Join", ImVec2(-FLT_MIN, 0)) && !runtime_->join(joinAddress_, playerName_, problem)) notify(problem, true);
        ImGui::EndDisabled();
    } else {
        const network::Session& s = runtime_->session();
        if (state == State::Hosting) ImGui::Text("%s on port %d", s.dedicated() ? "Server" : "Hosting", s.port());
        else ImGui::TextUnformatted(state == State::Joining ? "Joining..." : "Joined");
        for (const network::Player& p : s.players()) {
            ImGui::BulletText("%s%s", p.name.c_str(), p.id == s.me() ? " (you)" : "");
            if (p.ping >= 0 && !(p.id == s.me() && s.server())) ImGui::SameLine(), ImGui::TextDisabled("%d ms", p.ping);
        }
        if (s.players().empty() && state == State::Hosting) ImGui::TextDisabled("Nobody is here yet.");
        if (ImGui::Button("Leave", ImVec2(-FLT_MIN, 0))) runtime_->leave();
    }
    if (runtime_ && (state == State::Off || state == State::Hosting)) {
        ImGui::SeparatorText("Try it out");
        if (ImGui::Button("Add a player in a window", ImVec2(-FLT_MIN, 0)) && !addPlayerWindow(problem)) notify("There is no other player: " + problem, true);
        ImGui::SetItemTooltip("Opens the game once more, which joins this one. Click into a window to play as its player.\nThe windows close when you stop the game");
        std::string gone;
        for (const auto& p : testPlayers_->all()) {
            ImGui::PushID(p.get());
            ImGui::BulletText("%s", p->name.c_str());
            ImGui::SetItemTooltip("Controlled by an agent, in this program");
            ImGui::SameLine(ImGui::GetContentRegionAvail().x - ui::px(20));
            if (ui::iconButton("##removePlayer", ui::Icon::Trash, "Leaves the game", ImVec2(ImGui::GetFrameHeight(), 0), false, ui::color::kTextDim)) gone = p->name;
            ImGui::PopID();
        }
        if (!gone.empty()) testPlayers_->remove(gone);
    }
    // Whoever tries out a bad connection wants to change it in the middle of the game.
    int   delay = netDelay_;
    float loss  = netLoss_;
    ui::propertyLabel("Slower by");
    ImGui::SetNextItemWidth(-FLT_MIN);
    bool worse = ImGui::SliderInt("##delay", &delay, 0, 500, delay ? "%d ms each way" : "nothing", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("Messages take longer on purpose, as over the internet: there and back, 60 to 100 ms are usual.\nWindows of other players take it over when they open");
    ui::propertyLabel("Lost");
    ImGui::SetNextItemWidth(-FLT_MIN);
    worse |= ImGui::SliderFloat("##loss", &loss, 0.0f, 30.0f, "%.0f %% of messages", ImGuiSliderFlags_AlwaysClamp);
    if (worse) badConnection(delay, loss);
    if (runtime_ && state == State::Off) {  // why it ended
        const auto& events = runtime_->events();
        const auto  last   = std::find_if(events.rbegin(), events.rend(), [](const oryn::Event& e) { return e.type == oryn::Event::Type::Disconnected || e.type == oryn::Event::Type::Connected; });
        if (last != events.rend() && !last->text.empty()) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color::kDanger), "%s", last->text.c_str());
    }
    ImGui::PopTextWrapPos();
    ImGui::End();
}

void Editor::drawRepeat() {
    if (!showRepeat_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(60), viewportPos_.y + ui::px(90)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(360), 0), ImGuiCond_Always);
    if (!ImGui::Begin("Duplicate Many", &showRepeat_, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoResize)) return ImGui::End();
    const entt::entity e = scene_.selected;
    const bool         can = !playing() && e != entt::null;
    ImGui::TextDisabled("%s", can ? scene_.name(e).c_str() : "Select an object first.");
    ImGui::BeginDisabled(!can);
    ui::propertyLabel("Along X, Y, Z");
    ImGui::DragInt3("##count", &repeatCount_.x, 0.05f, 1, 100, "%d", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("How many there are then, with the one that is there already");
    ui::propertyLabel("Distance");
    ImGui::DragFloat3("##distance", &repeatDistance_.x, 0.05f, -1000.0f, 1000.0f, "%.2f m");
    ImGui::SetItemTooltip("From one to the next. 0: side by side");
    const int64_t copies = int64_t(repeatCount_.x) * repeatCount_.y * repeatCount_.z - 1;
    const bool    many   = copies > static_cast<int64_t>(placement::kMostCopies);
    ImGui::BeginDisabled(copies < 1 || many);
    if (ImGui::Button(many ? "Too many" : copies == 1 ? "Add 1 copy" : ("Add " + std::to_string(copies) + " copies").c_str(), ImVec2(-FLT_MIN, 0))) {
        placement::repeat(scene_, e, repeatCount_, repeatDistance_);
        scene_.selected = e;
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::End();
}

void Editor::drawSplit() {
    if (!showSplit_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(60), viewportPos_.y + ui::px(90)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(400), 0), ImGuiCond_Always);
    if (!ImGui::Begin("Split into Areas", &showSplit_, ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoResize)) return ImGui::End();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Puts what stands around by itself into areas, by squares. Games then only load the areas that are near. Players, cameras, suns, terrains, menus and shared objects stay as they are.");
    ImGui::PopTextWrapPos();
    ImGui::BeginDisabled(playing());
    ui::propertyLabel("Square");
    ImGui::DragFloat("##size", &splitSize_, 1.0f, 5.0f, 10000.0f, "%.0f m", ImGuiSliderFlags_AlwaysClamp);
    ui::propertyLabel("Loaded within");
    ImGui::DragFloat("##distance", &splitDistance_, 1.0f, 1.0f, 100000.0f, "%.0f m", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("So far from the outermost objects of an area");
    ui::propertyLabel("Large things");
    ImGui::DragFloat("##large", &splitLarge_, 0.1f, 0.0f, 10000.0f, splitLarge_ > 0.0f ? "from %.1f m" : "Like the others", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("Things that are at least so long, such as houses, get areas of their own and are seen from farther away.\n0: all alike");
    if (splitLarge_ > 0.0f) {
        ui::propertyLabel("  seen up to");
        ImGui::DragFloat("##far", &splitFar_, 5.0f, 1.0f, 100000.0f, "%.0f m", ImGuiSliderFlags_AlwaysClamp);
    }
    if (ImGui::Button("Split", ImVec2(-FLT_MIN, 0))) {
        const areas::Split s = areas::split(scene_, splitSize_, splitDistance_, splitLarge_, splitFar_);
        splitDone_ = s.areas ? std::to_string(s.objects) + " objects are in " + std::to_string(s.areas) + (s.areas == 1 ? " new area." : " new areas.") : "There is nothing to put into areas.";
    }
    ImGui::EndDisabled();
    if (!splitDone_.empty()) ImGui::TextDisabled("%s", splitDone_.c_str());
    ImGui::End();
}

void Editor::drawDecal(entt::entity e) {
    Decal& d = *scene_.find<Decal>(e);
    drag("Opacity", &d.opacity, 0.005f, 0.0f, 1.0f, "%.2f");
    drag("Angle", &d.angle, 0.25f, 1.0f, 90.0f, "%.0f°", "Surfaces that are turned away further are not covered, such as the sides of a box on whose top it is");
    drag("Seen up to", &d.distance, 0.5f, 0.0f, 100000.0f, d.distance > 0.0f ? "%.0f m" : "Any distance", "Small ones that are not seen from far away save work");
    ui::propertyLabel("Order");
    ImGui::DragInt("##order", &d.order, 0.1f, -1000, 1000, "%d", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("Higher ones cover lower ones");
    ui::propertyLabel("Moving things");
    checkbox("##moving", &d.moving);
    ImGui::SetItemTooltip("Also covers players and other things that move through its box");
    if (scene_.has<MeshRenderer>(e)) return;
    const entt::entity on = decals::carrier(scene_, e);
    ui::propertyLabel("");
    if (on != entt::null && !d.moving) ImGui::TextDisabled("Only on %s, which moves", scene_.name(on).c_str());
    else ImGui::TextDisabled("The scale is the size of its box");
}

void Editor::drawArea(entt::entity e) {
    Area& a = *scene_.find<Area>(e);
    drag("Loaded within", &a.distance, 1.0f, 1.0f, 100000.0f, "%.0f m", "So far from the outermost objects in it, a game loads what is beneath this object. The editor always shows everything");
    size_t count = scene_.subtree(e).size() - 1;
    bool   there = true;
    if (runtime_) for (const Areas::Info& i : runtime_->areas().list()) if (i.id == scene_.id(e)) count = i.entities, there = i.loaded;
    ImGui::TextDisabled("%s", (count ? std::to_string(count) + (count == 1 ? " object" : " objects") + (there ? "" : ", not loaded now") : "Drag objects onto this one to put them into it.").c_str());
}

void Editor::drawTags(entt::entity e) {
    Tags& tags = *scene_.find<Tags>(e);
    ImGui::PushID("tags");
    // As many beside each other as fit; a click takes one away.
    const float right = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x, gap = ui::px(4);
    int         removed = -1;
    for (size_t i = 0; i < tags.names.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        const std::string text = tags.names[i] + "  x";
        if (i && ImGui::GetItemRectMax().x + gap + ImGui::CalcTextSize(text.c_str()).x + ImGui::GetStyle().FramePadding.x * 2.0f < right) ImGui::SameLine(0.0f, gap);
        if (ImGui::Button((text + "###tag").c_str())) removed = static_cast<int>(i);
        ImGui::SetItemTooltip("Take this tag away");
        ImGui::PopID();
    }
    if (removed >= 0) tags.names.erase(tags.names.begin() + removed);

    const float add = ui::px(28);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - add * 2.0f - gap * 2.0f);
    const auto take = [&](const std::string& name) {
        const size_t first = name.find_first_not_of(' '), last = name.find_last_not_of(' ');
        if (first != std::string::npos) tags.add(name.substr(first, last - first + 1));
    };
    bool done = ImGui::InputTextWithHint("##new", "New tag, such as enemy", &newTag_, ImGuiInputTextFlags_EnterReturnsTrue);
    ImGui::SameLine(0.0f, gap);
    done |= ImGui::Button("+", ImVec2(add, 0));
    ImGui::SetItemTooltip("Add this tag");
    if (done) take(newTag_), newTag_.clear();
    ImGui::SameLine(0.0f, gap);
    if (ImGui::ArrowButton("##known", ImGuiDir_Down)) ImGui::OpenPopup("##known tags");
    ImGui::SetItemTooltip("Tags of other objects");
    if (ImGui::BeginPopup("##known tags")) {
        std::set<std::string> known;
        for (const auto [other, t] : scene_.registry().view<const Tags>().each()) for (const std::string& n : t.names) if (!tags.has(n)) known.insert(n);
        if (known.empty()) ImGui::TextDisabled("There are no others in this scene");
        for (const std::string& n : known) if (ImGui::MenuItem(n.c_str())) take(n);
        ImGui::EndPopup();
    }
    ImGui::PopID();
}

void Editor::drawCheck() {
    if (!showCheck_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(60), viewportPos_.y + ui::px(90)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(560), ui::px(320)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Check Scene", &showCheck_, ImGuiWindowFlags_NoDocking)) return ImGui::End();
    if (ImGui::Button("Check again") || (!checkedStructure_ && !playing())) {
        findings_         = check::scene(scene_, scripting::describe);
        checkedStructure_ = scene_.structure();
    }
    const auto count = [&](check::Level level, const std::string& what) {
        const auto n = std::ranges::count(findings_, level, &check::Finding::level);
        return std::to_string(n) + " " + what + (n == 1 ? "" : "s");
    };
    ImGui::SameLine();
    if (findings_.empty()) ImGui::TextDisabled("Nothing found.");
    else ImGui::TextDisabled("%s. Click one to go there.", (count(check::Level::Error, "error") + ", " + count(check::Level::Warning, "warning") + ", " + count(check::Level::Hint, "hint")).c_str());
    ImGui::Dummy(ImVec2(0, ui::px(2)));
    if (ImGui::BeginChild("##findings")) {
        for (size_t i = 0; i < findings_.size(); ++i) {
            const check::Finding& f = findings_[i];
            ImGui::PushID(static_cast<int>(i));
            const ImVec2 start = ImGui::GetCursorPos();
            const float  left  = ui::px(74), wide = ImGui::GetContentRegionAvail().x - left;
            const float  high  = ImGui::CalcTextSize(f.text.c_str(), nullptr, false, wide).y;
            const entt::entity e = f.entity ? scene_.findById(f.entity) : entt::entity{entt::null};
            if (ImGui::Selectable("##finding", e != entt::null && scene_.selected == e, 0, ImVec2(0, high)) && e != entt::null) {
                scene_.selected = e;
                if (!playing() && !scene_.has<UiElement>(e)) focusSelected();
            }
            const ImVec2 next = ImGui::GetCursorPos();
            ImGui::SetCursorPos(start);
            const ImVec4 color = ImGui::ColorConvertU32ToFloat4(f.level == check::Level::Error ? ui::color::kDanger : f.level == check::Level::Warning ? ui::color::kAccent : ui::color::kTextDim);
            ImGui::TextColored(color, "%s", f.level == check::Level::Error ? "Error" : f.level == check::Level::Warning ? "Warning" : "Hint");
            ImGui::SetCursorPos(ImVec2(start.x + left, start.y));
            ImGui::PushTextWrapPos(start.x + left + wide);
            ImGui::TextUnformatted(f.text.c_str());
            ImGui::PopTextWrapPos();
            ImGui::SetCursorPos(next);
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::End();
}

void Editor::drawSavedGames() {
    if (!showSaves_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(60), viewportPos_.y + ui::px(90)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(460), ui::px(300)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Saved Games", &showSaves_, ImGuiWindowFlags_NoDocking)) return ImGui::End();
    const SavedGames files(savesFolder());
    if (ImGui::IsWindowAppearing() || ImGui::GetTime() > savesRead_ + 1.0) {  // scripts and agents save some, too
        saves_     = files.list();
        savesRead_ = ImGui::GetTime();
    }
    const float gap = ui::px(6), wide = ui::px(90);
    ImGui::BeginDisabled(!playing());
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - wide - gap);
    const bool        enter   = ImGui::InputTextWithHint("##name", playing() ? "Name, such as Before the bridge" : "Play the game to save it", &saveName_, ImGuiInputTextFlags_EnterReturnsTrue);
    const std::string problem = SavedGames::nameProblem(saveName_);
    ImGui::SameLine(0.0f, gap);
    ImGui::BeginDisabled(!problem.empty());
    const bool save = ImGui::Button(files.exists(saveName_) ? "Replace" : "Save", ImVec2(wide, 0));
    ImGui::EndDisabled();
    if (!saveName_.empty() && !problem.empty()) ImGui::SetItemTooltip("%s", problem.c_str());
    ImGui::EndDisabled();
    if ((save || enter) && playing() && problem.empty()) {
        std::string message;
        if (!runtime_->saveGame(saveName_, message)) notify("The game could not be saved: " + message, true);
        else if (!message.empty()) notify(message, true);
        else notify("Saved the game as " + saveName_);
        savesRead_ = 0.0;
    }
    ImGui::Dummy(ImVec2(0, ui::px(2)));
    std::string load, remove;
    if (saves_.empty()) ImGui::TextDisabled("There are none yet.");
    else if (ImGui::BeginTable("##saves", 4, ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingFixedFit)) {
        ImGui::TableSetupColumn("##name", ImGuiTableColumnFlags_WidthStretch);
        for (const oryn::SavedGame& s : saves_) {
            ImGui::PushID(s.name.c_str());
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            if (ImGui::Selectable(s.name.c_str(), s.name == saveName_, ImGuiSelectableFlags_AllowOverlap)) saveName_ = s.name;
            ImGui::TableNextColumn();
            const auto        when = static_cast<std::time_t>(s.date);
            std::tm           local{};
            char              date[32] = "";
#ifdef _WIN32
            localtime_s(&local, &when);
#else
            localtime_r(&when, &local);
#endif
            std::strftime(date, sizeof(date), "%Y-%m-%d %H:%M", &local);
            ImGui::TextDisabled("%s  %d:%02d  %s", s.scene.c_str(), static_cast<int>(s.time) / 60, static_cast<int>(s.time) % 60, date);
            ImGui::TableNextColumn();
            if (ImGui::Button("Load")) load = s.name;
            ImGui::SetItemTooltip(playing() ? "Go on from there" : "Play the game from there");
            ImGui::TableNextColumn();
            const float size = ImGui::GetFrameHeight();
            if (ui::iconButton("##remove", ui::Icon::Trash, nullptr, ImVec2(size, size), false, ui::color::kTextDim)) remove = s.name;
            ImGui::SetItemTooltip("Delete");
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::End();
    if (!remove.empty()) {
        files.remove(remove);
        savesRead_ = 0.0;
    }
    if (!load.empty()) {
        const bool started = !playing();
        startPlaying();
        std::string message;
        if (!runtime_->loadGame(load, message)) {
            if (started) stopPlaying();
            notify(message, true);
        } else if (!message.empty()) notify(message, true);
    }
}

void Editor::drawLayers() {
    if (!showLayers_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(40), viewportPos_.y + ui::px(70)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(460), ui::px(380)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Collision Layers", &showLayers_, ImGuiWindowFlags_NoDocking)) return ImGui::End();
    CollisionLayers& layers = scene_.environment.collision;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Every object with physics is in one layer. Those without a tick pass through each other.");
    ImGui::PopTextWrapPos();
    ImGui::BeginDisabled(playing());
    const int   count = static_cast<int>(layers.names.size());
    std::string remove;
    if (ImGui::BeginTable("##layers", count + 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollX | ImGuiTableFlags_ScrollY | ImGuiTableFlags_HighlightHoveredColumn,
                          ImVec2(0, ImGui::GetContentRegionAvail().y - ImGui::GetFrameHeightWithSpacing()))) {
        ImGui::TableSetupScrollFreeze(1, 1);
        ImGui::TableSetupColumn("##name");
        for (const std::string& name : layers.names) ImGui::TableSetupColumn(name.c_str(), ImGuiTableColumnFlags_AngledHeader);
        ImGui::TableSetupColumn("##remove");
        ImGui::TableAngledHeadersRow();
        for (int row = 0; row < count; ++row) {
            const std::string& a = layers.names[static_cast<size_t>(row)];
            ImGui::PushID(row);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(a.c_str());
            for (int column = 0; column < count; ++column) {
                ImGui::TableNextColumn();
                if (column > row) continue;  // the same pairs again
                const std::string& b       = layers.names[static_cast<size_t>(column)];
                bool               collide = layers.collide(a, b);
                ImGui::PushID(column);
                ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
                if (ImGui::Checkbox("##collide", &collide)) layers.setCollide(a, b, collide);
                ImGui::PopStyleVar();
                ImGui::SetItemTooltip(collide ? "%s and %s collide" : "%s and %s pass through each other", a.c_str(), b.c_str());
                ImGui::PopID();
            }
            ImGui::TableNextColumn();
            const float size = ImGui::GetFrameHeight();
            if (row > 0 && ui::iconButton("##remove", ui::Icon::Trash, nullptr, ImVec2(size, size), false, ui::color::kTextDim)) remove = a;
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (!remove.empty()) {
        layers.remove(remove);
        for (const auto [e, body] : scene_.registry().view<RigidBody>().each()) if (body.layer == remove) body.layer = layers.names.front();
    }
    const float gap = ui::px(6);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ui::px(90) - gap);
    const bool enter  = ImGui::InputTextWithHint("##newLayer", "New layer, such as Debris", &newLayer_, ImGuiInputTextFlags_EnterReturnsTrue);
    const bool usable = !newLayer_.empty() && layers.names.size() < CollisionLayers::kMax && std::find(layers.names.begin(), layers.names.end(), newLayer_) == layers.names.end();
    ImGui::SameLine(0.0f, gap);
    ImGui::BeginDisabled(!usable);
    if ((ImGui::Button("Add", ImVec2(ui::px(90), 0)) || enter) && usable) {
        layers.names.push_back(newLayer_);
        newLayer_.clear();
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::End();
}

// ---------------------------------------------------------------------------
// Building blocks and prefabs
// ---------------------------------------------------------------------------

namespace {
constexpr std::array<std::pair<BuildingBlock::Kind, const char*>, 5> kBlocks{{{BuildingBlock::Kind::Stairs, "Stairs"}, {BuildingBlock::Kind::Ramp, "Ramp"}, {BuildingBlock::Kind::Arch, "Arch"},
                                                                              {BuildingBlock::Kind::Wall, "Wall with openings"}, {BuildingBlock::Kind::Outline, "Outline"}}};
}

void Editor::addBlock(BuildingBlock::Kind kind) { scene_.addBlock(BuildingBlock::standard(kind), freeSpot(2.0f)); }

void Editor::drawAddBlockMenu() {
    for (const auto& [kind, name] : kBlocks) if (ImGui::MenuItem(name)) addBlock(kind);
}

void Editor::drawBlock(entt::entity e) {
    using Kind          = BuildingBlock::Kind;
    MeshRenderer& mesh  = *scene_.find<MeshRenderer>(e);
    BuildingBlock block = *mesh.block;
    const float   trash = ImGui::GetFrameHeight(), gap = ui::px(4);
    ui::propertyLabel("Kind");
    if (ImGui::BeginCombo("##kind", kBlocks[static_cast<size_t>(block.kind)].second)) {
        for (const auto& [kind, name] : kBlocks) if (ImGui::Selectable(name, kind == block.kind) && kind != block.kind) block = BuildingBlock::standard(kind);
        ImGui::EndCombo();
    }
    if (block.kind == Kind::Outline) {
        ui::propertyLabel("Height");
        ImGui::DragFloat("##height", &block.size.y, 0.02f, 0.01f, 1000.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
    } else {
        ui::propertyLabel("Size");
        ui::dragVec3("size", &block.size.x, 0.02f, 0.01f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }
    if (block.kind == Kind::Stairs) {
        ui::propertyLabel("Steps");
        ImGui::DragInt("##steps", &block.steps, 0.1f, 1, BuildingBlock::kMaxSteps, "%d", ImGuiSliderFlags_AlwaysClamp);
        const float high = block.size.y / static_cast<float>(block.steps), climb = scene_.environment.navigation.climb;
        ui::propertyLabel("");
        ImGui::TextDisabled("%.0f cm high, %.0f cm deep%s", static_cast<double>(high * 100.0f), static_cast<double>(block.size.z / static_cast<float>(block.steps) * 100.0f), high > climb ? " - too high to walk" : "");
    }
    if (block.kind == Kind::Arch) {
        ui::propertyLabel("Thickness");
        ImGui::DragFloat("##thickness", &block.thickness, 0.01f, 0.01f, 100.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
    }
    if (block.kind == Kind::Wall) {
        int remove = -1;
        for (size_t i = 0; i < block.openings.size(); ++i) {
            BuildingBlock::Opening& o = block.openings[i];
            ImGui::PushID(static_cast<int>(i));
            ui::propertyLabel(o.bottom <= 0.0f ? "Door" : "Window");
            const float width = ImGui::GetContentRegionAvail().x;
            ImGui::SetNextItemWidth(width - trash - gap);
            ImGui::DragFloat2("##place", &o.at, 0.02f, -500.0f, 1000.0f, "%.2f");
            ImGui::SetItemTooltip("Its middle from the middle of the wall, and how high above the ground it begins");
            ImGui::SameLine(0.0f, gap);
            if (ui::iconButton("##remove", ui::Icon::Trash, nullptr, ImVec2(trash, trash))) remove = static_cast<int>(i);
            ui::propertyLabel("");
            ImGui::SetNextItemWidth(width - trash - gap);
            ImGui::DragFloat2("##opening", &o.width, 0.02f, 0.05f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip("Width and height of the opening");
            ImGui::PopID();
        }
        if (remove >= 0) block.openings.erase(block.openings.begin() + remove);
        ui::propertyLabel("");
        const ImVec2 half(std::floor((ImGui::GetContentRegionAvail().x - gap) * 0.5f), 0);
        ImGui::BeginDisabled(block.openings.size() >= BuildingBlock::kMaxOpenings);
        if (ImGui::Button("Add door", half)) block.openings.push_back({0.0f, 0.0f, 1.0f, 2.1f});
        ImGui::SameLine(0.0f, gap);
        if (ImGui::Button("Add window", half)) block.openings.push_back({0.0f, 0.9f, 1.2f, 1.2f});
        ImGui::EndDisabled();
    }
    if (block.kind == Kind::Outline) {
        int remove = -1, add = -1;
        for (size_t i = 0; i < block.outline.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            ui::propertyLabel(i ? "" : "Corners");
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - (trash + gap) * 2.0f);
            ImGui::DragFloat2("##corner", &block.outline[i].x, 0.02f, -1000.0f, 1000.0f, "%.2f");
            ImGui::SetItemTooltip("X and Z, from the position of the entity");
            ImGui::SameLine(0.0f, gap);
            if (ImGui::Button("+", ImVec2(trash, trash))) add = static_cast<int>(i);
            ImGui::SetItemTooltip("Another corner behind this one");
            ImGui::SameLine(0.0f, gap);
            ImGui::BeginDisabled(block.outline.size() <= 3);
            if (ui::iconButton("##remove", ui::Icon::Trash, nullptr, ImVec2(trash, trash))) remove = static_cast<int>(i);
            ImGui::EndDisabled();
            ImGui::PopID();
        }
        if (add >= 0) {
            const size_t i = static_cast<size_t>(add);
            block.outline.insert(block.outline.begin() + add + 1, (block.outline[i] + block.outline[(i + 1) % block.outline.size()]) * 0.5f);
        }
        if (remove >= 0) block.outline.erase(block.outline.begin() + remove);
    }
    if (block == *mesh.block) return;
    // In whole centimetres while dragging, so that not every movement makes another mesh.
    if (ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const auto round = [](float v) { return std::round(v * 100.0f) / 100.0f; };
        for (int i = 0; i < 3; ++i) block.size[i] = std::max(round(block.size[i]), 0.01f);
    }
    if (!block.problem().empty()) return;
    // What stands on the ground stays there.
    const float higher = (block.size.y - mesh.block->size.y) * 0.5f;
    Transform&  t      = scene_.transform(e);
    if (block.kind == mesh.block->kind) t.position += t.orientation() * glm::vec3(0.0f, higher * t.scale.y, 0.0f);
    mesh.setBlock(block);
}

void Editor::placePrefab(const std::string& path, const glm::vec3* position) {
    std::string        problem;
    const entt::entity e = prefabs::place(scene_, path, glm::vec3(0.0f), problem);
    if (e == entt::null) return notify(problem, true);
    scene_.transform(e).position = position ? *position : freeSpot(1.0f);
    // The place was that of the ground; its middle may be higher.
    if (const auto box = placement::box(scene_, e)) placement::move(scene_, e, {0.0f, scene_.world(e).position.y - box->low.y, 0.0f});
    if (!position) focusSelected();
    notify("Added " + files::fileName(path));
}

void Editor::makePrefab(entt::entity e) {
    std::string name = scene_.name(e);
    for (char& c : name) if (std::string_view("<>:\"/\\|?*").find(c) != std::string_view::npos || static_cast<unsigned char>(c) < 32) c = '_';
    if (name.empty()) name = "Prefab";
    const std::string folder = assets_->folder() + "/prefabs/";
    std::string       path   = folder + name + prefabs::kExtension;
    std::error_code   ec;
    for (int i = 2; std::filesystem::exists(files::toPath(path), ec); ++i) path = folder + name + " " + std::to_string(i) + prefabs::kExtension;
    std::string problem;
    if (prefabs::save(scene_, e, path, problem)) notify("Saved as prefabs/" + files::fileName(path) + " among the assets");
    else notify("The prefab could not be saved: " + problem, true);
}

// Which prefab the selected entity belongs to, and what is different about it.
void Editor::drawPrefab(entt::entity e) {
    const entt::entity top = prefabs::root(scene_, e);
    if (top == entt::null) return;
    const std::string path = scene_.find<PrefabPart>(top)->file;
    ui::propertyLabel("Prefab");
    ImGui::TextUnformatted(files::fileName(path).c_str());
    ImGui::SetItemTooltip("%s", path.c_str());
    const std::vector<std::string> own = prefabs::changes(scene_, e);
    if (!own.empty()) {
        std::string list;
        for (const std::string& key : own) list += (list.empty() ? "" : ", ") + key;
        ui::propertyLabel("Changed here");
        ImGui::TextWrapped("%s", list.c_str());
    }
    if (top != e) {
        ui::propertyLabel("");
        if (ImGui::Button("Select the whole copy", ImVec2(-FLT_MIN, 0))) scene_.selected = top;
        return;
    }
    ui::propertyLabel("");
    const float  gap = ui::px(4);
    const ImVec2 third(std::floor((ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f), 0);
    const bool   apply = ImGui::Button("Apply", third);
    ImGui::SetItemTooltip("Saves this copy, with what was changed and added, as the prefab. All other copies follow,\nexcept in what was changed about them. Undo brings back the scene, but not the file");
    ImGui::SameLine(0.0f, gap);
    const bool revert = ImGui::Button("Revert", third);
    ImGui::SetItemTooltip("Makes this copy like the prefab again. What was added beneath it stays");
    ImGui::SameLine(0.0f, gap);
    const bool unlink = ImGui::Button("Unlink", third);
    ImGui::SetItemTooltip("Makes it an ordinary entity, which doesn't follow the prefab any more");
    std::string problem;
    if (apply) {
        if (prefabs::save(scene_, e, path, problem)) notify("Saved " + files::fileName(path));
        else notify("The prefab could not be saved: " + problem, true);
    }
    if (revert) prefabs::revert(scene_, e);
    if (unlink) prefabs::unlink(scene_, e);
}
