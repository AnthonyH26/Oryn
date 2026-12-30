#include "editor/Theme.h"

#include "render/Mesh.h"

#include <imgui_internal.h>
#include <ImGuizmo.h>

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace ui {
namespace {

constexpr float kPi = 3.14159265f;

float   gScale   = 1.0f;
ImFont* gBody    = nullptr;
ImFont* gHeading = nullptr;
ImFont* gSmall   = nullptr;

ImVec4 vec(ImU32 c, float alpha = 1.0f) {
    ImVec4 v = ImGui::ColorConvertU32ToFloat4(c);
    v.w *= alpha;
    return v;
}

ImU32 withAlpha(ImU32 c, float alpha) { return ImGui::ColorConvertFloat4ToU32(vec(c, alpha)); }

// Loads a font installed with Windows, or ImGui's built-in one if it is missing.
std::set<ImWchar> gWanted;  // beyond those that are always there
bool              gRenew = false;

ImFont* loadSystemFont(const char* file, float size, const ImWchar* ranges = nullptr, bool merge = false) {
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;
    std::string  root  = "C:\\Windows";
#ifdef _WIN32
    char*  env = nullptr;
    size_t len = 0;
    if (_dupenv_s(&env, &len, "WINDIR") == 0 && env) root = env;
    std::free(env);
#endif
    const std::string path = root + "\\Fonts\\" + file;
    std::error_code   ec;
    if (std::filesystem::exists(path, ec)) {
        ImFontConfig c;
        c.MergeMode = merge;
        if (ImFont* f = atlas->AddFontFromFileTTF(path.c_str(), size, &c, ranges)) return f;
    }
    if (merge) return nullptr;
    ImFontConfig cfg;
    cfg.SizePixels = size;
    return atlas->AddFontDefault(&cfg);
}

ImU32 frameColor(bool hovered, bool held) {
    return held ? color::kFrameActive : hovered ? color::kFrameHover : color::kFrame;
}

}  // namespace

float   px(float v) { return std::round(v * gScale); }
ImFont* headingFont() { return gHeading; }
ImFont* smallFont() { return gSmall; }

namespace {
void loadFonts() {
    // Of all that are wanted, as pairs from - to; they have to stay until the picture is made.
    static std::vector<ImWchar> all, east, korean, thai, rest;
    all = {0x20, 0xFF}, east.clear(), korean.clear(), thai.clear(), rest.clear();
    for (const ImWchar c : gWanted) {
        std::vector<ImWchar>* own = (c >= 0xAC00 && c <= 0xD7AF) || (c >= 0x1100 && c <= 0x11FF) ? &korean : (c >= 0x2E80 && c <= 0x9FFF) || c >= 0xF900 ? &east : c >= 0x0E00 && c <= 0x0EFF ? &thai : c >= 0x2000 ? &rest : nullptr;
        for (std::vector<ImWchar>* list : {&all, own}) if (list) list->insert(list->end(), {c, c});
    }
    for (std::vector<ImWchar>* list : {&all, &east, &korean, &thai, &rest}) list->push_back(0);
    gBody = loadSystemFont("segoeui.ttf", px(16), all.data());  // first font loaded is the default
    for (const auto& [list, file] : {std::pair{&east, "msyh.ttc"}, {&east, "YuGothM.ttc"}, {&korean, "malgun.ttf"}, {&thai, "LeelawUI.ttf"}, {&rest, "seguisym.ttf"}}) {
        if (list->size() > 1) loadSystemFont(file, px(16), list->data(), true);
    }
    gHeading = loadSystemFont("seguisb.ttf", px(16));
    gSmall   = loadSystemFont("segoeui.ttf", px(14));
}
}  // namespace

void willShow(const std::string& text) {
    for (const char *p = text.data(), *end = p + text.size(); p < end;) {
        unsigned int c = 0;
        p += std::max(ImTextCharFromUtf8(&c, p, end), 1);
        if (c > 0xFF && c <= 0xFFFF && c != 0xFFFD && gWanted.size() < 8000 && gWanted.insert(static_cast<ImWchar>(c)).second) gRenew = true;
    }
}

bool renewFonts() {
    if (!std::exchange(gRenew, false)) return false;
    ImGui::GetIO().Fonts->Clear();
    loadFonts();
    return true;
}

void applyTheme(float dpiScale) {
    gScale   = std::clamp(dpiScale, 1.0f, 4.0f);
    loadFonts();

    ImGui::StyleColorsDark();
    ImGuiStyle& s              = ImGui::GetStyle();
    s.WindowPadding            = ImVec2(12, 10);
    s.FramePadding             = ImVec2(9, 5);
    s.ItemSpacing              = ImVec2(8, 7);
    s.ItemInnerSpacing         = ImVec2(6, 5);
    s.ScrollbarSize            = 11;
    s.GrabMinSize              = 10;
    s.WindowRounding           = 8;
    s.ChildRounding            = 6;
    s.PopupRounding            = 7;
    s.FrameRounding            = 5;
    s.GrabRounding             = 4;
    s.TabRounding              = 5;
    s.ScrollbarRounding        = 6;
    s.WindowBorderSize         = 0;
    s.PopupBorderSize          = 1;
    s.TabBarBorderSize         = 0;
    s.TabBarOverlineSize       = 2;
    s.DockingSeparatorSize     = 2;
    s.WindowMenuButtonPosition = ImGuiDir_None;
    s.ColorButtonPosition      = ImGuiDir_Left;
    s.ScaleAllSizes(gScale);

    using namespace color;
    ImVec4* c                             = s.Colors;
    c[ImGuiCol_Text]                      = vec(kText);
    c[ImGuiCol_TextDisabled]              = vec(kTextDim);
    c[ImGuiCol_WindowBg]                  = vec(kPanel);
    c[ImGuiCol_ChildBg]                   = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg]                   = vec(kPopup);
    c[ImGuiCol_Border]                    = vec(kBorder);
    c[ImGuiCol_FrameBg]                   = vec(kFrame);
    c[ImGuiCol_FrameBgHovered]            = vec(kFrameHover);
    c[ImGuiCol_FrameBgActive]             = vec(kFrameActive);
    c[ImGuiCol_TitleBg]                   = vec(kChrome);
    c[ImGuiCol_TitleBgActive]             = vec(kChrome);
    c[ImGuiCol_TitleBgCollapsed]          = vec(kChrome);
    c[ImGuiCol_MenuBarBg]                 = vec(kChrome);
    c[ImGuiCol_ScrollbarBg]               = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab]             = vec(kFrameHover);
    c[ImGuiCol_ScrollbarGrabHovered]      = vec(kFrameActive);
    c[ImGuiCol_ScrollbarGrabActive]       = vec(kTextDim);
    c[ImGuiCol_CheckMark]                 = vec(kAccent);
    c[ImGuiCol_SliderGrab]                = vec(kAccent, 0.55f);  // the value stays readable underneath
    c[ImGuiCol_SliderGrabActive]          = vec(kAccent, 0.75f);
    c[ImGuiCol_ModalWindowDimBg]          = ImVec4(0.0f, 0.0f, 0.0f, 0.55f);
    c[ImGuiCol_Button]                    = vec(kFrame);
    c[ImGuiCol_ButtonHovered]             = vec(kFrameHover);
    c[ImGuiCol_ButtonActive]              = vec(kFrameActive);
    c[ImGuiCol_Header]                    = vec(kAccent, 0.20f);
    c[ImGuiCol_HeaderHovered]             = vec(kAccent, 0.28f);
    c[ImGuiCol_HeaderActive]              = vec(kAccent, 0.38f);
    c[ImGuiCol_Separator]                 = vec(kChrome);  // also the gaps between docked panels
    c[ImGuiCol_SeparatorHovered]          = vec(kAccent, 0.70f);
    c[ImGuiCol_SeparatorActive]           = vec(kAccent);
    c[ImGuiCol_ResizeGrip]                = vec(kFrameHover);
    c[ImGuiCol_ResizeGripHovered]         = vec(kAccent, 0.70f);
    c[ImGuiCol_ResizeGripActive]          = vec(kAccent);
    c[ImGuiCol_Tab]                       = vec(kChrome);
    c[ImGuiCol_TabHovered]                = vec(kFrameHover);
    c[ImGuiCol_TabSelected]               = vec(kPanel);
    c[ImGuiCol_TabSelectedOverline]       = vec(kAccent);
    c[ImGuiCol_TabDimmed]                 = vec(kChrome);
    c[ImGuiCol_TabDimmedSelected]         = vec(kPanel);
    c[ImGuiCol_TabDimmedSelectedOverline] = vec(kBorder);
    c[ImGuiCol_DockingPreview]            = vec(kAccent, 0.45f);
    c[ImGuiCol_TextSelectedBg]            = vec(kAccent, 0.35f);
    c[ImGuiCol_DragDropTarget]            = vec(kAccent);
    c[ImGuiCol_NavCursor]                 = vec(kAccent);

    ImGuizmo::Style& g          = ImGuizmo::GetStyle();
    g.TranslationLineThickness  = 3.0f * gScale;
    g.TranslationLineArrowSize  = 7.0f * gScale;
    g.RotationLineThickness     = 2.5f * gScale;
    g.RotationOuterLineThickness = 2.5f * gScale;
    g.ScaleLineThickness        = 3.0f * gScale;
    g.ScaleLineCircleSize       = 6.0f * gScale;
    g.CenterCircleSize          = 5.0f * gScale;
    for (int i = 0; i < 3; ++i) {
        g.Colors[ImGuizmo::DIRECTION_X + i] = vec(kAxis[i]);
        g.Colors[ImGuizmo::PLANE_X + i]     = vec(kAxis[i], 0.40f);
    }
    g.Colors[ImGuizmo::SELECTION] = vec(kAccent, 0.90f);
}

// ---------------------------------------------------------------------------
// Icons: drawn as strokes in a [-1, 1] box, so they stay crisp at any DPI.
// ---------------------------------------------------------------------------

Icon primitiveIcon(PrimitiveType type) {
    switch (type) {
        case PrimitiveType::Sphere: return Icon::Sphere;
        case PrimitiveType::Cylinder: return Icon::Cylinder;
        case PrimitiveType::Cone: return Icon::Cone;
        case PrimitiveType::Plane: return Icon::Plane;
        case PrimitiveType::Torus: return Icon::Torus;
        default: return Icon::Cube;
    }
}

void drawIcon(ImDrawList* dl, Icon icon, ImVec2 center, float size, ImU32 col) {
    const float r = size * 0.5f;
    const float w = std::max(1.0f, size * 0.085f);

    auto P    = [&](float x, float y) { return ImVec2(center.x + x * r, center.y + y * r); };
    auto line = [&](float x0, float y0, float x1, float y1) { dl->AddLine(P(x0, y0), P(x1, y1), col, w); };
    auto rect = [&](float x0, float y0, float x1, float y1) {
        dl->AddRect(P(x0, y0), P(x1, y1), col, r * 0.18f, 0, w);
    };
    auto poly = [&](std::initializer_list<ImVec2> pts, bool closed) {
        for (const ImVec2& p : pts) dl->PathLineTo(P(p.x, p.y));
        dl->PathStroke(col, closed ? ImDrawFlags_Closed : ImDrawFlags_None, w);
    };
    auto ellipse = [&](float x, float y, float rx, float ry) {
        dl->AddEllipse(P(x, y), ImVec2(rx * r, ry * r), col, 0.0f, 0, w);
    };
    auto halfEllipse = [&](float x, float y, float rx, float ry) {  // lower half
        dl->PathEllipticalArcTo(P(x, y), ImVec2(rx * r, ry * r), 0.0f, 0.0f, kPi, 24);
        dl->PathStroke(col, ImDrawFlags_None, w);
    };
    // Open circle with an arrowhead at its end; dir = +1 clockwise, -1 counter-clockwise.
    auto turnArrow = [&](float dir) {
        const float radius = 0.72f, start = -kPi * 0.5f - dir * 1.0f + dir * 1.9f;
        const float end = start + dir * kPi * 1.55f;
        dl->PathArcTo(center, radius * r, start, end, 28);
        dl->PathStroke(col, ImDrawFlags_None, w);
        const float ex = std::cos(end) * radius, ey = std::sin(end) * radius;
        const float tx = -std::sin(end) * dir, ty = std::cos(end) * dir;  // direction of travel
        const float nx = std::cos(end), ny = std::sin(end), h = 0.36f;
        ImVec2 tri[3] = {P(ex + tx * h * 1.3f, ey + ty * h * 1.3f), P(ex + nx * h, ey + ny * h), P(ex - nx * h, ey - ny * h)};
        if (dir < 0.0f) std::swap(tri[1], tri[2]);  // ImGui expects clockwise fills
        dl->AddTriangleFilled(tri[0], tri[1], tri[2], col);
    };

    switch (icon) {
        case Icon::Cube:
            poly({{0, -0.92f}, {0.8f, -0.46f}, {0.8f, 0.46f}, {0, 0.92f}, {-0.8f, 0.46f}, {-0.8f, -0.46f}}, true);
            poly({{-0.8f, -0.46f}, {0, 0}, {0.8f, -0.46f}}, false);
            line(0, 0, 0, 0.92f);
            break;
        case Icon::Sphere:
            dl->AddCircle(center, 0.86f * r, col, 0, w);
            halfEllipse(0, 0, 0.86f, 0.32f);
            break;
        case Icon::Cylinder:
            ellipse(0, -0.62f, 0.66f, 0.26f);
            line(-0.66f, -0.62f, -0.66f, 0.62f);
            line(0.66f, -0.62f, 0.66f, 0.62f);
            halfEllipse(0, 0.62f, 0.66f, 0.26f);
            break;
        case Icon::Cone:
            poly({{-0.74f, 0.58f}, {0, -0.9f}, {0.74f, 0.58f}}, false);
            halfEllipse(0, 0.58f, 0.74f, 0.28f);
            break;
        case Icon::Plane:
            poly({{-0.4f, -0.5f}, {0.95f, -0.5f}, {0.4f, 0.5f}, {-0.95f, 0.5f}}, true);
            break;
        case Icon::Torus:
            ellipse(0, 0, 0.92f, 0.62f);
            ellipse(0, -0.04f, 0.38f, 0.18f);
            break;
        case Icon::Move:
            line(-0.85f, 0, 0.85f, 0);
            line(0, -0.85f, 0, 0.85f);
            poly({{-0.24f, -0.66f}, {0, -0.9f}, {0.24f, -0.66f}}, false);
            poly({{-0.24f, 0.66f}, {0, 0.9f}, {0.24f, 0.66f}}, false);
            poly({{-0.66f, -0.24f}, {-0.9f, 0}, {-0.66f, 0.24f}}, false);
            poly({{0.66f, -0.24f}, {0.9f, 0}, {0.66f, 0.24f}}, false);
            break;
        case Icon::Rotate: turnArrow(1.0f); break;
        case Icon::Reset: turnArrow(-1.0f); break;
        case Icon::Scale:
            rect(-0.85f, 0.1f, -0.1f, 0.85f);
            line(0.05f, -0.05f, 0.8f, -0.8f);
            poly({{0.25f, -0.82f}, {0.82f, -0.82f}, {0.82f, -0.25f}}, false);
            break;
        case Icon::Local:
            line(-0.15f, 0.2f, -0.15f, -0.85f);
            line(-0.15f, 0.2f, 0.85f, 0.5f);
            line(-0.15f, 0.2f, -0.8f, 0.8f);
            dl->AddCircleFilled(P(-0.15f, 0.2f), 0.2f * r, col);
            break;
        case Icon::World:
            dl->AddCircle(center, 0.86f * r, col, 0, w);
            ellipse(0, 0, 0.38f, 0.86f);
            line(-0.86f, 0, 0.86f, 0);
            break;
        case Icon::Snap:  // horseshoe magnet
            dl->PathLineTo(P(-0.62f, -0.85f));
            dl->PathArcTo(P(0, 0.2f), 0.62f * r, kPi, 0.0f, 24);
            dl->PathLineTo(P(0.62f, -0.85f));
            dl->PathStroke(col, ImDrawFlags_None, w * 2.4f);
            break;
        case Icon::Focus:
            poly({{-0.85f, -0.4f}, {-0.85f, -0.85f}, {-0.4f, -0.85f}}, false);
            poly({{0.4f, -0.85f}, {0.85f, -0.85f}, {0.85f, -0.4f}}, false);
            poly({{0.85f, 0.4f}, {0.85f, 0.85f}, {0.4f, 0.85f}}, false);
            poly({{-0.4f, 0.85f}, {-0.85f, 0.85f}, {-0.85f, 0.4f}}, false);
            dl->AddCircleFilled(center, 0.24f * r, col);
            break;
        case Icon::Duplicate:
            rect(-0.3f, -0.3f, 0.85f, 0.85f);
            poly({{-0.55f, 0.35f}, {-0.85f, 0.35f}, {-0.85f, -0.85f}, {0.35f, -0.85f}, {0.35f, -0.55f}}, false);
            break;
        case Icon::Play: {
            const ImVec2 tri[3] = {P(-0.55f, -0.8f), P(0.85f, 0.0f), P(-0.55f, 0.8f)};
            dl->AddConvexPolyFilled(tri, 3, col);
            break;
        }
        case Icon::Pause:
            dl->AddRectFilled(P(-0.62f, -0.75f), P(-0.15f, 0.75f), col, r * 0.1f);
            dl->AddRectFilled(P(0.15f, -0.75f), P(0.62f, 0.75f), col, r * 0.1f);
            break;
        case Icon::Stop: dl->AddRectFilled(P(-0.68f, -0.68f), P(0.68f, 0.68f), col, r * 0.18f); break;
        case Icon::Light:  // bulb
            dl->PathArcTo(P(0, -0.25f), 0.62f * r, kPi * 0.72f, kPi * 2.28f, 28);
            dl->PathLineTo(P(0.3f, 0.5f));
            dl->PathLineTo(P(-0.3f, 0.5f));
            dl->PathStroke(col, ImDrawFlags_Closed, w);
            line(-0.25f, 0.85f, 0.25f, 0.85f);
            break;
        case Icon::Player:
            dl->AddCircle(P(0, -0.5f), 0.36f * r, col, 0, w);
            dl->PathArcTo(P(0, 0.82f), 0.7f * r, kPi, kPi * 2.0f, 24);
            dl->PathStroke(col, ImDrawFlags_Closed, w);
            break;
        case Icon::Camera:  // film camera
            rect(-0.85f, -0.35f, 0.35f, 0.65f);
            poly({{0.35f, 0.05f}, {0.88f, -0.3f}, {0.88f, 0.6f}, {0.35f, 0.25f}}, false);
            dl->AddCircle(P(-0.5f, -0.62f), 0.24f * r, col, 0, w);
            dl->AddCircle(P(0.05f, -0.62f), 0.24f * r, col, 0, w);
            break;
        case Icon::Sound:  // loudspeaker
            poly({{-0.85f, -0.3f}, {-0.45f, -0.3f}, {0.0f, -0.72f}, {0.0f, 0.72f}, {-0.45f, 0.3f}, {-0.85f, 0.3f}}, true);
            dl->PathArcTo(P(0, 0), 0.45f * r, -0.8f, 0.8f, 12);
            dl->PathStroke(col, 0, w);
            dl->PathArcTo(P(0, 0), 0.85f * r, -0.8f, 0.8f, 16);
            dl->PathStroke(col, 0, w);
            break;
        case Icon::Script:  // </>
            line(-0.4f, -0.5f, -0.9f, 0.0f);
            line(-0.9f, 0.0f, -0.4f, 0.5f);
            line(0.4f, -0.5f, 0.9f, 0.0f);
            line(0.9f, 0.0f, 0.4f, 0.5f);
            line(0.15f, -0.7f, -0.15f, 0.7f);
            break;
        case Icon::Interface:  // a window with two buttons
            rect(-0.9f, -0.75f, 0.9f, 0.75f);
            line(-0.9f, -0.35f, 0.9f, -0.35f);
            line(-0.5f, 0.0f, 0.5f, 0.0f);
            line(-0.5f, 0.38f, 0.2f, 0.38f);
            break;
        case Icon::Fire:  // a flame
            poly({{0.0f, -0.95f}, {0.55f, -0.2f}, {0.68f, 0.35f}, {0.4f, 0.8f}, {0.0f, 0.95f}, {-0.4f, 0.8f}, {-0.68f, 0.35f}, {-0.5f, -0.1f}, {-0.22f, -0.3f}}, true);
            dl->AddCircleFilled(P(0.0f, 0.45f), 0.24f * r, col);
            break;
        case Icon::Terrain:  // two mountains
            poly({{-0.95f, 0.7f}, {-0.25f, -0.65f}, {0.2f, 0.2f}, {0.45f, -0.15f}, {0.95f, 0.7f}}, true);
            break;
        case Icon::Decal:  // a sheet with a corner that comes off
            poly({{-0.8f, -0.8f}, {0.8f, -0.8f}, {0.8f, 0.2f}, {0.2f, 0.8f}, {-0.8f, 0.8f}}, true);
            poly({{0.8f, 0.2f}, {0.2f, 0.2f}, {0.2f, 0.8f}}, false);
            break;
        case Icon::Agent:  // robot head
            rect(-0.78f, -0.4f, 0.78f, 0.8f);
            line(0, -0.4f, 0, -0.75f);
            dl->AddCircleFilled(P(0, -0.82f), 0.16f * r, col);
            dl->AddCircleFilled(P(-0.32f, 0.12f), 0.15f * r, col);
            dl->AddCircleFilled(P(0.32f, 0.12f), 0.15f * r, col);
            line(-0.26f, 0.48f, 0.26f, 0.48f);
            break;
        case Icon::Import:
            line(0, -0.9f, 0, 0.3f);
            poly({{-0.4f, -0.08f}, {0, 0.32f}, {0.4f, -0.08f}}, false);
            poly({{-0.82f, 0.25f}, {-0.82f, 0.82f}, {0.82f, 0.82f}, {0.82f, 0.25f}}, false);
            break;
        case Icon::Lock:
            poly({{-0.6f, -0.05f}, {0.6f, -0.05f}, {0.6f, 0.85f}, {-0.6f, 0.85f}}, true);
            poly({{-0.36f, -0.05f}, {-0.36f, -0.5f}, {-0.2f, -0.78f}, {0.0f, -0.86f}, {0.2f, -0.78f}, {0.36f, -0.5f}, {0.36f, -0.05f}}, false);
            break;
        case Icon::Hidden:  // an eye with a line through it
            poly({{-0.95f, 0.0f}, {-0.5f, -0.42f}, {0.0f, -0.56f}, {0.5f, -0.42f}, {0.95f, 0.0f}, {0.5f, 0.42f}, {0.0f, 0.56f}, {-0.5f, 0.42f}}, true);
            dl->AddCircleFilled(center, 0.2f * r, col);
            line(-0.75f, 0.8f, 0.75f, -0.8f);
            break;
        case Icon::LineUp:  // two bars on one line
            line(-0.8f, -0.85f, -0.8f, 0.85f);
            rect(-0.5f, -0.65f, 0.8f, -0.15f);
            rect(-0.5f, 0.2f, 0.3f, 0.7f);
            break;
        case Icon::Trash:
            line(-0.82f, -0.58f, 0.82f, -0.58f);
            poly({{-0.3f, -0.58f}, {-0.3f, -0.88f}, {0.3f, -0.88f}, {0.3f, -0.58f}}, false);
            poly({{-0.62f, -0.58f}, {-0.52f, 0.88f}, {0.52f, 0.88f}, {0.62f, -0.58f}}, false);
            line(-0.17f, -0.22f, -0.17f, 0.5f);
            line(0.17f, -0.22f, 0.17f, 0.5f);
            break;
    }
}

void drawIconRainbow(ImDrawList* dl, Icon icon, ImVec2 center, float size) {
    const int first = dl->VtxBuffer.Size;
    drawIcon(dl, icon, center, size, IM_COL32_WHITE);
    for (int i = first; i < dl->VtxBuffer.Size; ++i) {
        ImDrawVert& v   = dl->VtxBuffer[i];
        const float hue = std::clamp((v.pos.x - center.x) / size + 0.5f, 0.0f, 1.0f) * 0.85f;
        const ImU32 rgb = ImColor::HSV(hue, 0.60f, 1.0f);
        v.col           = (rgb & ~IM_COL32_A_MASK) | (v.col & IM_COL32_A_MASK);  // keep anti-aliased edges
    }
}

// ---------------------------------------------------------------------------
// Widgets
// ---------------------------------------------------------------------------

bool iconButton(const char* id, Icon icon, const char* label, ImVec2 size, bool active, ImU32 tint) {
    const float  iconSize = px(16), gap = px(7), pad = px(9);
    const ImVec2 text = label ? ImGui::CalcTextSize(label) : ImVec2(0, 0);
    const float  content = iconSize + (label ? gap + text.x : 0.0f);
    if (size.y <= 0.0f) size.y = px(30);
    if (size.x <= 0.0f) size.x = content + pad * 2.0f;

    const ImVec2 p       = ImGui::GetCursorScreenPos();
    const bool   pressed = ImGui::InvisibleButton(id, size);
    const bool   hovered = ImGui::IsItemHovered();
    ImDrawList*  dl      = ImGui::GetWindowDrawList();
    const ImVec2 q(p.x + size.x, p.y + size.y);

    dl->AddRectFilled(p, q, ImGui::GetColorU32(active ? color::kAccent : frameColor(hovered, ImGui::IsItemActive())),
                      ImGui::GetStyle().FrameRounding);
    const ImU32 fg = ImGui::GetColorU32(active ? color::kOnAccent : tint);  // applies the disabled alpha
    const float x  = std::round(p.x + std::max((size.x - content) * 0.5f, 0.0f));
    const float cy = p.y + size.y * 0.5f;
    dl->PushClipRect(p, q, true);
    drawIcon(dl, icon, ImVec2(x + iconSize * 0.5f, cy), iconSize, fg);
    if (label) dl->AddText(ImVec2(x + iconSize + gap, std::round(cy - text.y * 0.5f)), fg, label);
    dl->PopClipRect();
    return pressed;
}

bool toggle(const char* id, bool on) {
    const float  frame = ImGui::GetFrameHeight(), h = px(20), w = px(36);
    const ImVec2 p       = ImGui::GetCursorScreenPos();
    const bool   pressed = ImGui::InvisibleButton(id, ImVec2(w, frame));
    ImDrawList*  dl      = ImGui::GetWindowDrawList();
    const ImVec2 a(p.x, std::round(p.y + (frame - h) * 0.5f));
    const ImU32  track = on ? color::kAccent : ImGui::IsItemHovered() ? color::kFrameActive : color::kFrameHover;
    dl->AddRectFilled(a, ImVec2(a.x + w, a.y + h), ImGui::GetColorU32(track), h * 0.5f);
    dl->AddCircleFilled(ImVec2(on ? a.x + w - h * 0.5f : a.x + h * 0.5f, a.y + h * 0.5f), h * 0.5f - px(3),
                        ImGui::GetColorU32(on ? color::kOnAccent : color::kTextDim));
    return pressed;
}

bool iconTile(Icon icon, const char* label, ImVec2 size) {
    const ImVec2 p       = ImGui::GetCursorScreenPos();
    const bool   pressed = ImGui::InvisibleButton(label, size);
    const bool   hovered = ImGui::IsItemHovered();
    ImDrawList*  dl      = ImGui::GetWindowDrawList();
    const ImVec2 q(p.x + size.x, p.y + size.y);

    dl->AddRectFilled(p, q, ImGui::GetColorU32(frameColor(hovered, ImGui::IsItemActive())), ImGui::GetStyle().FrameRounding);
    drawIcon(dl, icon, ImVec2(p.x + size.x * 0.5f, p.y + size.y * 0.36f), px(20),
             ImGui::GetColorU32(hovered ? color::kAccent : color::kText));

    ImGui::PushFont(gSmall);
    const ImVec2 text = ImGui::CalcTextSize(label);
    dl->AddText(ImVec2(std::round(p.x + (size.x - text.x) * 0.5f), std::round(q.y - text.y - px(5))),
                ImGui::GetColorU32(hovered ? color::kText : color::kTextDim), label);
    ImGui::PopFont();
    return pressed;
}

void sectionHeader(const char* title, const char* detail) {
    ImGui::Dummy(ImVec2(0, px(2)));
    ImGui::PushFont(gHeading);
    ImGui::TextUnformatted(title);
    ImGui::PopFont();
    if (detail) {
        ImGui::SameLine();
        const float x = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(detail).x;
        ImGui::SetCursorPosX(std::max(x, ImGui::GetCursorPosX()));
        ImGui::TextDisabled("%s", detail);
    }
}

void propertyLabel(const char* label) {
    const float start = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", label);
    ImGui::SameLine(start + px(84));
    ImGui::SetNextItemWidth(-FLT_MIN);
}

bool dragVec3(const char* id, float* v, float speed, float min, float max, const char* format, ImGuiSliderFlags flags) {
    static const char* const kNames[3] = {"X", "Y", "Z"};

    bool        changed = false;
    const float gap     = px(4);
    const float width   = std::floor((ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
    ImGui::PushID(id);
    for (int i = 0; i < 3; ++i) {
        if (i) ImGui::SameLine(0.0f, gap);
        ImGui::PushID(i);
        ImGui::SetNextItemWidth(width);
        changed |= ImGui::DragFloat("##v", &v[i], speed, min, max, format, flags);
        if (!ImGui::TempInputIsActive(ImGui::GetItemID())) {  // hidden while typing a value
            const ImVec2 a = ImGui::GetItemRectMin(), b = ImGui::GetItemRectMax();
            ImDrawList*  dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(a, ImVec2(a.x + px(3), b.y), ImGui::GetColorU32(color::kAxis[i]), ImGui::GetStyle().FrameRounding,
                              ImDrawFlags_RoundCornersLeft);
            dl->AddText(gSmall, gSmall->FontSize, ImVec2(a.x + px(7), std::round((a.y + b.y - gSmall->FontSize) * 0.5f)),
                        ImGui::GetColorU32(color::kAxis[i]), kNames[i]);
        }
        ImGui::PopID();
    }
    ImGui::PopID();
    return changed;
}

void emptyState(Icon icon, const char* title, const char* hint) {
    const float width = ImGui::GetContentRegionAvail().x;
    const float left  = ImGui::GetCursorPosX();
    ImGui::Dummy(ImVec2(0, px(20)));
    const ImVec2 p = ImGui::GetCursorScreenPos();
    drawIcon(ImGui::GetWindowDrawList(), icon, ImVec2(p.x + width * 0.5f, p.y + px(16)), px(32),
             withAlpha(color::kTextDim, 0.7f));
    ImGui::Dummy(ImVec2(0, px(40)));

    ImGui::PushFont(gHeading);
    ImGui::SetCursorPosX(left + std::max((width - ImGui::CalcTextSize(title).x) * 0.5f, 0.0f));
    ImGui::TextUnformatted(title);
    ImGui::PopFont();

    // Centre each wrapped line of the hint.
    const char* end = hint + std::strlen(hint);
    ImFont*     f   = ImGui::GetFont();
    for (const char* s = hint; s < end;) {
        const char* e = f->CalcWordWrapPositionA(ImGui::GetFontSize() / f->FontSize, s, end, width);
        if (e == s) ++e;
        ImGui::SetCursorPosX(left + std::max((width - ImGui::CalcTextSize(s, e).x) * 0.5f, 0.0f));
        ImGui::PushStyleColor(ImGuiCol_Text, color::kTextDim);
        ImGui::TextUnformatted(s, e);
        ImGui::PopStyleColor();
        for (s = e; s < end && *s == ' ';) ++s;
    }
}

float keyHint(ImDrawList* dl, ImVec2 pos, float height, const char* key, const char* action) {
    const float  fs = gSmall->FontSize, pad = px(5), gap = px(6);
    const ImVec2 k = gSmall->CalcTextSizeA(fs, FLT_MAX, 0.0f, key);
    const ImVec2 a = gSmall->CalcTextSizeA(fs, FLT_MAX, 0.0f, action);
    if (dl) {
        const float y = std::round(pos.y + (height - fs) * 0.5f);
        dl->AddRectFilled(ImVec2(pos.x, y - px(1)), ImVec2(pos.x + k.x + pad * 2.0f, y + fs + px(2)), color::kFrame, px(4));
        dl->AddText(gSmall, fs, ImVec2(pos.x + pad, y), color::kText, key);
        dl->AddText(gSmall, fs, ImVec2(pos.x + k.x + pad * 2.0f + gap, y), color::kTextDim, action);
    }
    return k.x + pad * 2.0f + gap + a.x;
}

}  // namespace ui
