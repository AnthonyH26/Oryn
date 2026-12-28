#include "ui/Font.h"

#include "render/TextureLibrary.h"

#ifdef _MSC_VER
#pragma warning(push, 0)
#endif
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>
#ifdef _MSC_VER
#pragma warning(pop)
#endif

#include <stdexcept>
#include <unordered_map>

namespace font {
namespace {

constexpr unsigned char kFile[] = {
#include "fonts/Roboto-Medium.inc"
};
constexpr int   kSize = 1024, kPadding = 6;
constexpr float kPixels = 48.0f;  // for a font size of 1

struct Font {
    stbtt_fontinfo                      info{};
    float                               scale = 0.0f, ascent = 0.0f, line = 0.0f;
    std::unordered_map<char32_t, Glyph> glyphs;
    std::unordered_map<uint64_t, float> pairs;  // the space between two characters
    Image                               image;
    int                                 x = 1, y = 1, row = 0;
    int                                 texture = -1;
    bool                                changed = true;

    Font() {
        if (!stbtt_InitFont(&info, kFile, 0)) throw std::runtime_error("the font is damaged");
        scale = stbtt_ScaleForMappingEmToPixels(&info, kPixels);
        int up, down, gap;
        stbtt_GetFontVMetrics(&info, &up, &down, &gap);
        ascent = static_cast<float>(up) * scale / kPixels;
        line   = static_cast<float>(up - down + gap) * scale / kPixels;
        image.width = image.height = kSize;
        image.rgba.assign(size_t(kSize) * kSize * 4, 0);
        for (char32_t c = 32; c < 127; ++c) add(c);
    }

    const Glyph& add(char32_t c) {
        Glyph     g;
        const int index = stbtt_FindGlyphIndex(&info, static_cast<int>(c));
        int       advance, bearing, w = 0, h = 0, left = 0, top = 0;
        stbtt_GetGlyphHMetrics(&info, index, &advance, &bearing);
        g.advance = static_cast<float>(advance) * scale / kPixels;
        if (unsigned char* sdf = stbtt_GetGlyphSDF(&info, scale, index, kPadding, 128, 128.0f / kPadding, &w, &h, &left, &top)) {
            if (x + w + 1 > kSize) x = 1, y += row + 1, row = 0;
            if (y + h + 1 <= kSize && x + w + 1 <= kSize) {  // otherwise there is no room left for more characters
                for (int j = 0; j < h; ++j) for (int i = 0; i < w; ++i) {
                    uint8_t* p = &image.rgba[(size_t(y + j) * kSize + size_t(x + i)) * 4];
                    p[0] = p[1] = p[2] = p[3] = sdf[j * w + i];
                }
                g.from  = glm::vec2(left, top) / kPixels;
                g.to    = g.from + glm::vec2(w, h) / kPixels;
                g.uv    = glm::vec4(x, y, x + w, y + h) / static_cast<float>(kSize);
                g.drawn = true;
                x += w + 1;
                row     = std::max(row, h);
                changed = true;
            }
            stbtt_FreeSDF(sdf, nullptr);
        }
        return glyphs[c] = g;
    }
};

Font& font() {
    static Font f;
    return f;
}

}  // namespace

const Glyph& glyph(char32_t c) {
    Font& f = font();
    if (const auto it = f.glyphs.find(c); it != f.glyphs.end()) return it->second;
    return f.add(c);
}

float kerning(char32_t a, char32_t b) {
    Font& f                 = font();
    const auto [it, added] = f.pairs.try_emplace(uint64_t(a) << 32 | b, 0.0f);
    if (added) it->second = static_cast<float>(stbtt_GetCodepointKernAdvance(&f.info, static_cast<int>(a), static_cast<int>(b))) * f.scale / kPixels;
    return it->second;
}
float ascent() { return font().ascent; }
float lineHeight() { return font().line; }

int texture() {
    Font& f = font();
    if (f.changed) {
        SamplerDesc sampler;
        sampler.wrapU = sampler.wrapV = SamplerDesc::Wrap::Clamp;
        f.texture = TextureLibrary::put(TextureLibrary::kOwn + std::string("font"), f.image, false, sampler);
        f.changed = false;
    }
    return f.texture;
}

std::u32string decode(const std::string& s) {
    std::u32string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size();) {
        const auto c = static_cast<unsigned char>(s[i]);
        const int  n = c < 0x80 ? 1 : c >> 5 == 6 ? 2 : c >> 4 == 14 ? 3 : c >> 3 == 30 ? 4 : 0;
        if (n == 0 || i + static_cast<size_t>(n) > s.size()) {
            out += U'\xFFFD';
            ++i;
            continue;
        }
        char32_t v = n == 1 ? c : c & (0xFF >> (n + 1));
        for (int k = 1; k < n; ++k) v = v << 6 | (static_cast<unsigned char>(s[i + static_cast<size_t>(k)]) & 0x3F);
        out += v;
        i += static_cast<size_t>(n);
    }
    return out;
}

}  // namespace font
