#pragma once

#include <imgui.h>

#include <string>

enum class PrimitiveType : int;

// Look and feel of the editor: palette, fonts, vector icons and the custom widgets built on them.
namespace ui {

namespace color {
constexpr ImU32 kChrome      = IM_COL32(20, 21, 25, 255);   // menu bar, tab strips, status bar
constexpr ImU32 kPanel       = IM_COL32(30, 31, 36, 255);
constexpr ImU32 kPopup       = IM_COL32(36, 38, 44, 255);
constexpr ImU32 kFrame       = IM_COL32(43, 45, 53, 255);   // inputs and buttons
constexpr ImU32 kFrameHover  = IM_COL32(54, 57, 67, 255);
constexpr ImU32 kFrameActive = IM_COL32(64, 68, 80, 255);
constexpr ImU32 kBorder      = IM_COL32(56, 59, 69, 255);
constexpr ImU32 kText        = IM_COL32(228, 229, 234, 255);
constexpr ImU32 kTextDim     = IM_COL32(155, 159, 171, 255);
constexpr ImU32 kAccent      = IM_COL32(245, 158, 56, 255);  // same orange as the selection outline
constexpr ImU32 kOnAccent    = IM_COL32(33, 20, 5, 255);
constexpr ImU32 kDanger      = IM_COL32(240, 112, 104, 255);
constexpr ImU32 kAxis[3]     = {IM_COL32(240, 104, 100, 255), IM_COL32(134, 204, 96, 255), IM_COL32(104, 158, 250, 255)};
}  // namespace color

enum class Icon {
    Cube, Sphere, Cylinder, Cone, Plane, Torus,
    Move, Rotate, Scale, Local, World, Snap,
    Focus, Duplicate, Trash, Reset,
    Play, Pause, Stop, Light, Player, Import, Agent, Camera, Sound, Script, Interface, Fire, Lock, Terrain, Decal, Hidden, LineUp,
};

// Loads fonts and sets the ImGui/ImGuizmo styles. Call once, after ImGui::CreateContext().
void applyTheme(float dpiScale);
// The font has Latin letters at first. Others come when they are needed, which this says about a text; from the next frame on, they are there.
void willShow(const std::string& text);
bool renewFonts();  // between two frames; true if the picture of the fonts has to go to the graphics card again

// Converts a size in 96-DPI pixels to physical pixels.
float px(float v);

ImFont* headingFont();
ImFont* smallFont();

Icon primitiveIcon(PrimitiveType type);
void drawIcon(ImDrawList* dl, Icon icon, ImVec2 center, float size, ImU32 col);
void drawIconRainbow(ImDrawList* dl, Icon icon, ImVec2 center, float size);

// Button with an icon and optional label. A zero width fits the content; a zero height uses the default.
bool iconButton(const char* id, Icon icon, const char* label = nullptr, ImVec2 size = ImVec2(0, 0),
                bool active = false, ImU32 tint = color::kText);
// On/off switch. Returns true when clicked.
bool toggle(const char* id, bool on);
// Icon above a small caption.
bool iconTile(Icon icon, const char* label, ImVec2 size);

// Section title, optionally with dim text at the right edge.
void sectionHeader(const char* title, const char* detail = nullptr);
// Starts a "label | widget" row: the next item fills the rest of the line.
void propertyLabel(const char* label);
// Three drag fields tagged X/Y/Z in the axis colours.
bool dragVec3(const char* id, float* v, float speed, float min, float max, const char* format, ImGuiSliderFlags flags = 0);
// Dim, wrapped, centred text for empty panels.
void emptyState(Icon icon, const char* title, const char* hint);

// "[key] action" hint, laid out by hand. Returns its width; draws only if dl is non-null.
float keyHint(ImDrawList* dl, ImVec2 pos, float height, const char* key, const char* action);

}  // namespace ui
