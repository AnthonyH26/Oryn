#pragma once

#include "game/Input.h"
#include "game/Texts.h"
#include "scene/Components.h"

#include <entt/entity/entity.hpp>

#include <array>
#include <optional>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

class Scene;

// A rectangle, picture or character for the Renderer, which draws them in order over the scene. Must match shaders/ui.vert.
struct UiQuad {
    static constexpr float Box = 0.0f, Picture = 1.0f, Character = 2.0f;

    glm::vec4 rect{0.0f};   // x, y, width and height in pixels of the window
    glm::vec4 uv{0.0f, 0.0f, 1.0f, 1.0f};
    glm::vec4 color{1.0f};  // sRGB, alpha
    glm::vec4 params{0.0f};  // x = radius of the corners in pixels (Character: how sharp its edge is), y = kind, z = TextureLibrary id, w = width of the line if only the outline is drawn
    glm::vec4 clip{-1e6f, -1e6f, 1e6f, 1e6f};  // from and to in pixels: nothing outside of this is drawn
};

// Everything that UiElements do: where they are, what they look like and how they react. The screen is 1080 units high for
// all of them, whatever its size, and at least 1440 wide. Independent of the renderer and of windows.
class GameUi {
public:
    bool veil = false;  // leaves out what has the component Hidden
    const texts::Language* language = nullptr;  // what texts are called in it. Those that players write stay as they are

    struct Item {  // an element that is shown
        entt::entity entity;
        EntityId     id;
        glm::vec2    position, size;  // of its upper left corner, in units
        bool         enabled;         // it and all it is in
        glm::vec4    clip;            // from and to: what is outside of this cannot be seen, because something around it scrolls
        EntityId     scroller = 0;    // the nearest one around it that scrolls
        float        content = 0.0f, room = 0.0f, scrolled = 0.0f;  // if it scrolls: length of what is in it, how much of that is seen, and from where
        int          along = 1;       // 1 = down, 0 = to the right
        size_t       end = 0;         // of what is in it, among all
    };
    // What the user did: pressed a button, or changed a value.
    struct Action {
        EntityId entity;
        bool     changed;
    };

    // Finds the place of each element on a screen of this many pixels.
    void                     layout(const Scene& scene, const glm::vec2& pixels);
    const std::vector<Item>& items() const { return items_; }  // in the order in which they are drawn
    const Item*              find(EntityId id) const;
    float                    scale() const { return scale_; }  // pixels for each unit
    glm::vec2                units() const { return units_; }  // size of the screen
    // Whether there is something to click. Then the game needs the pointer, and doesn't get the keys that work the menu.
    bool                     interactive() const { return interactive_; }
    // The topmost element at a place in units that isn't seen through, if any.
    const Item*              at(const glm::vec2& place, const Scene& scene) const;

    // Lets the pointer (in pixels from the upper left corner), the keyboard and gamepads work the elements, after layout().
    // Removes from `raw` what the game should not react to.
    void input(Scene& scene, RawInput& raw, const std::optional<glm::vec2>& pointer, float deltaSeconds, std::vector<Action>& actions);
    // Instead of input(), while everything that is pressed is for something else. It does nothing here or in the game until it is let go.
    void ignoreInput();
    // As if the user had clicked it. False if that is not possible at the moment, with the reason in `problem`.
    bool press(Scene& scene, EntityId id, std::vector<Action>& actions, std::string& problem);
    bool reachable(const Scene& scene, const Item& item) const;  // not covered by another one, though one may have to scroll to it
    static bool seen(const Item& item);                          // whether its middle isn't scrolled away

    // What the user has typed goes into the field that was clicked, if any. UTF-8, with '\b' for backspace; '\n' and '\x1b' end it, '\n' also as a click on it.
    void     type(Scene& scene, const std::string& text, std::vector<Action>& actions);
    EntityId typing() const { return typing_; }

    // What to draw, after layout(). `origin` is the upper left corner of the screen in the window.
    const std::vector<UiQuad>& draw(const Scene& scene, const glm::vec2& origin);

    EntityId hovered() const { return hovered_; }
    EntityId focused() const { return focus_; }  // by keyboard or gamepad

    // One line of text over a picture that is no user interface, such as a name. In pixels; returns how wide it is. Call finish() at the end.
    static float write(std::vector<UiQuad>& quads, const std::string& text, const glm::vec2& place, float size, const glm::vec4& color);
    static void  finish(std::vector<UiQuad>& quads);

    static bool reacts(const UiElement& e) { return e.kind == UiElement::Kind::Button || e.kind == UiElement::Kind::Slider || e.kind == UiElement::Kind::Toggle || e.kind == UiElement::Kind::Field; }

private:
    struct Line {
        std::u32string text;
        float          width = 0.0f;
    };
    glm::vec2         contentSize(const Scene& scene, entt::entity e, const UiElement& el, const glm::vec2& inside, float width) const;
    glm::vec2         sizeOf(const Scene& scene, entt::entity e, const UiElement& el, const glm::vec2& parent) const;
    void              place(const Scene& scene, entt::entity e, const UiElement& el, const glm::vec2& position, const glm::vec2& size, bool enabled, const glm::vec4& clip, EntityId scroller);
    const std::string& said(const UiElement& el) const { return language && el.kind != UiElement::Kind::Field ? (*language)(el.text) : el.text; }
    std::span<const entt::entity> childrenOf(const Scene& scene, entt::entity e) const;  // those shown, in their order; only within layout()
    static const std::vector<Line>& wrap(const std::string& text, int font, float size, float width);  // width 0: only where the text has new lines. Valid until the next call
    static std::vector<Line>  split(const std::string& text, int font, float size, float width);
    void              activate(Scene& scene, const Item& item, std::vector<Action>& actions);
    static void       setValue(Scene& scene, const Item& item, float value, std::vector<Action>& actions);
    bool              moveFocus(Scene& scene, const glm::vec2& direction);
    void              reveal(Scene& scene, const Item& item);  // scrolls to it
    static void       scrollTo(Scene& scene, const Item& item, float place);
    const Item*       scrollerOf(const Item* item) const;      // it, or the nearest one around it
    static glm::vec2  bar(const Item& item);                   // where its bar begins and ends, along its direction

    std::vector<Item>                    items_;
    std::unordered_map<EntityId, size_t> index_;
    std::vector<UiQuad>                  quads_;
    std::vector<entt::entity>            roots_;
    // Each is asked for several times within a layout().
    mutable std::vector<entt::entity>                                   children_;
    mutable std::unordered_map<entt::entity, std::pair<size_t, size_t>> families_;  // first and count in children_
    glm::vec2                            units_{1920.0f, 1080.0f};
    float                                scale_       = 1.0f;
    bool                                 interactive_ = false;
    EntityId                             hovered_ = 0, pressed_ = 0, focus_ = 0, typing_ = 0, dragged_ = 0;  // dragged_: whose bar
    float                                grab_ = 0.0f;  // where on it
    bool                                 pointerWasDown_ = true, keyDown_ = true, pressedByKey_ = false, fresh_ = true;
    glm::vec2                            lastPointer_{-1.0f}, lastDirection_{0.0f};
    float                                repeat_ = 0.0f;
    std::array<bool, kInputSources>      mine_{};  // held down since the user interface used them
};
