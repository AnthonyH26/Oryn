#pragma once

#include <glm/glm.hpp>
#include <imgui.h>

#include <string>

namespace ui {

// A plane that can be moved and enlarged, with things on it such as the states of an animation. Its units are pixels at 96 DPI.
// One item of ImGui covers it, so that an edit is finished when the mouse button is released; what is below the mouse is up to
// whoever draws on it.
class Canvas {
public:
    glm::vec2 centre{0.0f};
    float     zoom   = 1.0f;
    bool      fitted = false;  // false: shows everything the next time

    // Between these two, everything is drawn. Wheel: zooms. Middle or right button: moves.
    void begin(const char* id, ImVec2 size);
    void end();
    void fit(glm::vec2 low, glm::vec2 high);  // if it is not

    ImVec2    toScreen(glm::vec2 p) const;
    glm::vec2 toPlane(ImVec2 p) const;
    float     scale(float v) const;  // a length on the screen
    glm::vec2 mouse() const { return toPlane(ImGui::GetMousePos()); }

    ImDrawList* draw() const { return draw_; }
    bool        hovered() const { return hovered_; }
    bool        pressed() const { return pressed_; }    // the left button, in this frame
    bool        active() const { return active_; }      // the left button is still held
    bool        menu() const { return menu_; }          // the right button was clicked, without moving
    void        move();                                 // with the left button, too, in this frame

    // Text that grows with the plane, cut off at the width if there is one.
    void text(glm::vec2 at, const std::string& text, ImU32 colour, float size = 14.0f, float width = 0.0f) const;
    float textWidth(const std::string& text, float size = 14.0f) const;
    // An arrow with its tip in the middle, for things that lead from one to the other.
    void arrow(glm::vec2 from, glm::vec2 to, ImU32 colour, float thickness) const;

private:
    ImVec2      min_{}, size_{};
    ImDrawList* draw_ = nullptr;
    bool        hovered_ = false, pressed_ = false, active_ = false, menu_ = false;
};

float distanceToLine(glm::vec2 p, glm::vec2 a, glm::vec2 b);

}  // namespace ui
