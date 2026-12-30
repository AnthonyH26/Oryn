#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

bool isFontFile(const std::string& path);  // .ttf, .otf, .ttc

// A font that has been read, for pictures of its characters.
class FontFile {
public:
    explicit FontFile(std::vector<uint8_t> data);       // throws std::exception if it isn't one
    FontFile(const unsigned char* data, size_t size);   // which has to stay
    ~FontFile();
    FontFile(const FontFile&)            = delete;
    FontFile& operator=(const FontFile&) = delete;

    struct Picture {
        int                  width = 0, height = 0, left = 0, top = 0;  // from the pen on the baseline; y down
        std::vector<uint8_t> values;
    };
    // All for characters whose em square is this many pixels high.
    bool        has(char32_t c) const;
    float       advance(char32_t c, float pixels) const;
    float       kerning(char32_t a, char32_t b, float pixels) const;
    float       ascent(float pixels) const;
    float       lineHeight(float pixels) const;
    Picture     coverage(char32_t c, float pixels) const;                   // 255 = inside
    Picture     distances(char32_t c, float pixels, int padding) const;     // to the outline, which is at 128 and reaches 0 after `padding` pixels
    std::string family() const;

private:
    struct Data;
    std::unique_ptr<Data> data_;
};
