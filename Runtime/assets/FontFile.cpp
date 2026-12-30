#include "assets/FontFile.h"

#include "assets/Files.h"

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

bool isFontFile(const std::string& path) {
    const std::string e = files::extension(path);
    return e == ".ttf" || e == ".otf" || e == ".ttc";
}

struct FontFile::Data {
    std::vector<uint8_t> own;
    stbtt_fontinfo       info{};

    void open(const unsigned char* bytes, size_t size) {
        // The library trusts what the file says about itself.
        const auto number = [&](size_t at, int n) {
            size_t v = 0;
            for (int i = 0; i < n; ++i) v = v << 8 | bytes[at + static_cast<size_t>(i)];
            return v;
        };
        const char* const kWrong = "this is not a font that can be read (.ttf, .otf or .ttc)";
        if (size < 16) throw std::runtime_error(kWrong);
        const size_t start = number(0, 4) == 0x74746366 ? number(12, 4) : 0;  // the first of a collection
        if (start + 12 > size) throw std::runtime_error(kWrong);
        const size_t tables = number(start + 4, 2);
        if (tables == 0 || start + 12 + tables * 16 > size) throw std::runtime_error(kWrong);
        for (size_t i = 0; i < tables; ++i) {
            const size_t at = start + 12 + i * 16, from = number(at + 8, 4), length = number(at + 12, 4);
            if (from > size || length > size - from) throw std::runtime_error("the font is damaged");
        }
        if (!stbtt_InitFont(&info, bytes, static_cast<int>(start))) throw std::runtime_error(kWrong);
    }
    float scale(float pixels) const { return stbtt_ScaleForMappingEmToPixels(&info, pixels); }
};

FontFile::FontFile(std::vector<uint8_t> bytes) : data_(std::make_unique<Data>()) {
    data_->own = std::move(bytes);
    data_->open(data_->own.data(), data_->own.size());
}
FontFile::FontFile(const unsigned char* bytes, size_t size) : data_(std::make_unique<Data>()) { data_->open(bytes, size); }
FontFile::~FontFile() = default;

bool  FontFile::has(char32_t c) const { return stbtt_FindGlyphIndex(&data_->info, static_cast<int>(c)) != 0; }
float FontFile::advance(char32_t c, float pixels) const {
    int advance = 0, bearing = 0;
    stbtt_GetCodepointHMetrics(&data_->info, static_cast<int>(c), &advance, &bearing);
    return static_cast<float>(advance) * data_->scale(pixels);
}
float FontFile::kerning(char32_t a, char32_t b, float pixels) const {
    return static_cast<float>(stbtt_GetCodepointKernAdvance(&data_->info, static_cast<int>(a), static_cast<int>(b))) * data_->scale(pixels);
}
float FontFile::ascent(float pixels) const {
    int up = 0, down = 0, gap = 0;
    stbtt_GetFontVMetrics(&data_->info, &up, &down, &gap);
    return static_cast<float>(up) * data_->scale(pixels);
}
float FontFile::lineHeight(float pixels) const {
    int up = 0, down = 0, gap = 0;
    stbtt_GetFontVMetrics(&data_->info, &up, &down, &gap);
    return static_cast<float>(up - down + gap) * data_->scale(pixels);
}

namespace {
FontFile::Picture taken(unsigned char* from, int width, int height, int left, int top) {
    FontFile::Picture p;
    if (!from) return p;
    p = {width, height, left, top, std::vector<uint8_t>(from, from + static_cast<size_t>(width) * static_cast<size_t>(height))};
    stbtt_FreeBitmap(from, nullptr);  // the same as for distances
    return p;
}
}  // namespace

FontFile::Picture FontFile::coverage(char32_t c, float pixels) const {
    int                  w = 0, h = 0, left = 0, top = 0;
    const float          s    = data_->scale(pixels);
    unsigned char* const from = stbtt_GetCodepointBitmap(&data_->info, s, s, static_cast<int>(c), &w, &h, &left, &top);
    return taken(from, w, h, left, top);
}
FontFile::Picture FontFile::distances(char32_t c, float pixels, int padding) const {
    int                  w = 0, h = 0, left = 0, top = 0;
    unsigned char* const from = stbtt_GetCodepointSDF(&data_->info, data_->scale(pixels), static_cast<int>(c), padding, 128, 128.0f / static_cast<float>(padding), &w, &h, &left, &top);
    return taken(from, w, h, left, top);
}

std::string FontFile::family() const {
    int         length = 0;
    const char* text   = stbtt_GetFontNameString(&data_->info, &length, STBTT_PLATFORM_ID_MICROSOFT, STBTT_MS_EID_UNICODE_BMP, STBTT_MS_LANG_ENGLISH, 1);
    std::string name;
    for (int i = 0; text && i + 1 < length; i += 2) if (text[i] == 0 && text[i + 1] >= 32) name += text[i + 1];
    return name;
}
