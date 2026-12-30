#pragma once

#include <glm/glm.hpp>

#include <string>
#include <vector>

// The fonts of games' user interfaces: Roboto, which is part of the program and has the number 0, and files of the project. Characters are
// kept as distances to their outlines, so that one picture of each is sharp at any size. Main thread only.
namespace font {

struct Glyph {
    glm::vec2 from{0.0f}, to{0.0f};  // of its picture, from the pen on the baseline; y down. For a font size of 1
    glm::vec4 uv{0.0f};
    float     advance = 0.0f;
    int       page    = 0;      // which texture has it
    bool      drawn   = false;
};

// The number of a font, each file only once. -1 if it cannot be read, which looks like 0.
int  load(const std::string& path, std::string& error);
bool reload(const std::string& path, std::string& error);  // false if it isn't used, or with an error

// Characters are added to the textures as they are needed. Those that the font doesn't have come from Roboto or from a font of
// Windows, or look like an empty box.
const Glyph& glyph(char32_t c, int font = 0);
float        kerning(char32_t a, char32_t b, int font = 0);
float        ascent(int font = 0);  // of a line of size 1, above the baseline
float        lineHeight(int font = 0);
constexpr float kRange = 12.0f / 48.0f;  // how far the distances reach, for a font size of 1

int      texture(int page);  // of the TextureLibrary; up to date with all glyphs so far
uint64_t revision();         // changes when a font was read again, so that texts have other sizes

std::u32string decode(const std::string& utf8);

}  // namespace font
