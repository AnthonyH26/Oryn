#include "editor/Canvas.h"

#include "editor/Theme.h"

#include <algorithm>
#include <cmath>

namespace ui {
namespace {

float unit() { return px(100.0f) / 100.0f; }  // px() rounds to whole pixels

}  // namespace

void Canvas::begin(const char* id, ImVec2 size) {
    size.x = std::max(size.x, px(40)), size.y = std::max(size.y, px(40));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, color::kChrome);
    ImGui::BeginChild(id, size, ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar();
    min_  = ImGui::GetWindowPos();
    size_ = size;
    draw_ = ImGui::GetWindowDrawList();
    ImGui::SetCursorScreenPos(min_);
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##plane", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
    hovered_ = ImGui::IsItemHovered();
    pressed_ = ImGui::IsItemActivated() && ImGui::IsMouseClicked(ImGuiMouseButton_Left);
    active_  = ImGui::IsItemActive() && ImGui::IsMouseDown(ImGuiMouseButton_Left);
    menu_    = hovered_ && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && ImGui::GetIO().MouseDragMaxDistanceSqr[1] < px(4) * px(4);
    if (ImGui::IsItemActive() && (ImGui::IsMouseDragging(ImGuiMouseButton_Right, px(4)) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f))) move();
    if (hovered_ && ImGui::GetIO().MouseWheel != 0.0f) {
        const glm::vec2 before = mouse();
        zoom = std::clamp(zoom * std::pow(1.15f, ImGui::GetIO().MouseWheel), 0.25f, 2.5f);
        centre += before - mouse();  // what is below the mouse stays there
    }
    // A grid that gets coarser from afar.
    const float step = zoom < 0.5f ? 80.0f : 20.0f;
    const ImU32 dot  = IM_COL32(255, 255, 255, 22);
    const glm::vec2 low = toPlane(min_), high = toPlane(ImVec2(min_.x + size.x, min_.y + size.y));
    for (float x = std::ceil(low.x / step) * step; x < high.x; x += step) for (float y = std::ceil(low.y / step) * step; y < high.y; y += step) {
        const ImVec2 p = toScreen({x, y});
        draw_->AddRectFilled(p, ImVec2(p.x + px(1.5f), p.y + px(1.5f)), dot);
    }
}

void Canvas::end() { ImGui::EndChild(); }

void Canvas::move() {
    const ImVec2 by = ImGui::GetIO().MouseDelta;
    centre -= glm::vec2(by.x, by.y) / scale(1.0f);
}

void Canvas::fit(glm::vec2 low, glm::vec2 high) {
    if (fitted || size_.x <= px(40)) return;
    fitted = true;
    centre = (low + high) * 0.5f;
    const glm::vec2 room = high - low + 60.0f;
    zoom   = std::clamp(std::min(size_.x / room.x, size_.y / room.y) / unit(), 0.25f, 1.0f);
}

float Canvas::scale(float v) const { return v * unit() * zoom; }
ImVec2 Canvas::toScreen(glm::vec2 p) const {
    const glm::vec2 d = (p - centre) * scale(1.0f);
    return ImVec2(min_.x + size_.x * 0.5f + d.x, min_.y + size_.y * 0.5f + d.y);
}
glm::vec2 Canvas::toPlane(ImVec2 p) const { return centre + glm::vec2(p.x - min_.x - size_.x * 0.5f, p.y - min_.y - size_.y * 0.5f) / scale(1.0f); }

float Canvas::textWidth(const std::string& text, float size) const { return ImGui::GetFont()->CalcTextSizeA(size * unit(), FLT_MAX, 0.0f, text.c_str()).x / unit(); }

void Canvas::text(glm::vec2 at, const std::string& text, ImU32 colour, float size, float width) const {
    const float letters = scale(size);
    if (letters < px(5)) return;  // unreadable
    const ImVec2 p = toScreen(at);
    if (width <= 0.0f || textWidth(text, size) <= width) return draw_->AddText(ImGui::GetFont(), letters, p, colour, text.c_str());
    std::string cut = text;
    while (!cut.empty() && textWidth(cut + "...", size) > width) {
        while (!cut.empty() && (static_cast<unsigned char>(cut.back()) & 0xC0) == 0x80) cut.pop_back();  // whole characters
        if (!cut.empty()) cut.pop_back();
    }
    draw_->AddText(ImGui::GetFont(), letters, p, colour, (cut + "...").c_str());
}

void Canvas::arrow(glm::vec2 from, glm::vec2 to, ImU32 colour, float thickness) const {
    const glm::vec2 d = to - from;
    const float     l = glm::length(d);
    if (l < 1.0f) return;
    const glm::vec2 along = d / l, side(-along.y, along.x), middle = (from + to) * 0.5f;
    draw_->AddLine(toScreen(from), toScreen(to), colour, std::max(scale(thickness), 1.0f));
    const float s = 6.0f + thickness;
    draw_->AddTriangleFilled(toScreen(middle + along * s), toScreen(middle - along * s + side * s * 0.8f), toScreen(middle - along * s - side * s * 0.8f), colour);
}

float distanceToLine(glm::vec2 p, glm::vec2 a, glm::vec2 b) {
    const glm::vec2 d = b - a;
    const float     l = glm::dot(d, d);
    return glm::length(p - a - d * (l > 0.0f ? std::clamp(glm::dot(p - a, d) / l, 0.0f, 1.0f) : 0.0f));
}

}  // namespace ui
