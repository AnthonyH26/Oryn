#pragma once

#include <glm/glm.hpp>

#include <string>
#include <vector>

// The font of games' user interfaces: Roboto, which is part of the program. Its characters are kept as distances to
// their outlines, so that one picture of each is sharp at any size. Main thread only.
namespace font {

struct Glyph {
    glm::vec2 from{0.0f}, to{0.0f};  // of its picture, from the pen on the baseline; y down. For a font size of 1
    glm::vec4 uv{0.0f};
    float     advance = 0.0f;
    bool      drawn   = false;
};

// Characters are added to the picture as they are needed. Those that the font doesn't have look like an empty box.
const Glyph& glyph(char32_t c);
float        kerning(char32_t a, char32_t b);
float        ascent();      // of a line of size 1, above the baseline
float        lineHeight();
constexpr float kRange = 12.0f / 48.0f;  // how far the distances reach, for a font size of 1

int texture();  // of the TextureLibrary; up to date with all glyphs so far

std::u32string decode(const std::string& utf8);

}  // namespace font
