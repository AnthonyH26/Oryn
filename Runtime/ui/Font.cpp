#include "ui/Font.h"

#include "assets/Files.h"
#include "assets/FontFile.h"
#include "render/TextureLibrary.h"

#include <cstdlib>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <unordered_map>

namespace font {
namespace {

constexpr unsigned char kFile[] = {
#include "fonts/Roboto-Medium.inc"
};
constexpr int   kSize = 1024, kPadding = 6;
constexpr float kPixels = 48.0f;  // for a font size of 1

// A texture that characters of all fonts share.
struct Page {
    Image image;
    int   x = 1, y = 1, row = 0;
    int   texture = -1;
    bool  changed = true;

    Page() {
        image.width = image.height = kSize;
        image.rgba.assign(size_t(kSize) * kSize * 4, 0);
    }
    // Where it is now, or {-1, -1} if there is no room left.
    glm::ivec2 add(const FontFile::Picture& p) {
        if (x + p.width + 1 > kSize) x = 1, y += row + 1, row = 0;
        if (y + p.height + 1 > kSize || x + p.width + 1 > kSize) return glm::ivec2(-1);
        for (int j = 0; j < p.height; ++j) for (int i = 0; i < p.width; ++i) {
            uint8_t* to = &image.rgba[(size_t(y + j) * kSize + size_t(x + i)) * 4];
            to[0] = to[1] = to[2] = to[3] = p.values[size_t(j) * size_t(p.width) + size_t(i)];
        }
        const glm::ivec2 at(x, y);
        x += p.width + 1;
        row     = std::max(row, p.height);
        changed = true;
        return at;
    }
};

struct Font {
    std::string                         path;
    std::unique_ptr<FontFile>           file;
    float                               ascent = 0.0f, line = 0.0f;
    std::unordered_map<char32_t, Glyph> glyphs;
    std::unordered_map<uint64_t, float> pairs;  // the space between two characters

    void use(std::unique_ptr<FontFile> f) {
        file   = std::move(f);
        ascent = file->ascent(kPixels) / kPixels;
        line   = file->lineHeight(kPixels) / kPixels;
        glyphs.clear();
        pairs.clear();
    }
};

struct Fonts {
    std::vector<std::unique_ptr<Font>>                    all;
    std::vector<std::unique_ptr<Page>>                    pages;
    std::unordered_map<std::string, std::string>          unreadable;  // with the reason
    std::vector<std::pair<std::string, std::unique_ptr<FontFile>>> windows;  // for characters that the others don't have; read when they are needed
    uint64_t                                              revision = 1;

    Fonts() {
        all.push_back(std::make_unique<Font>());
        all[0]->use(std::make_unique<FontFile>(kFile, sizeof(kFile)));
        // Latin, Greek and Cyrillic; symbols; Chinese, Japanese, Korean; Thai and others.
        for (const char* name : {"segoeui.ttf", "seguisym.ttf", "msyh.ttc", "YuGothM.ttc", "malgun.ttf", "LeelawUI.ttf"}) windows.emplace_back(name, nullptr);
        for (char32_t c = 32; c < 127; ++c) add(*all[0], c);
    }

    const FontFile& having(const Font& f, char32_t c) {
        if (f.file->has(c)) return *f.file;
        if (all[0]->file->has(c)) return *all[0]->file;
        if (c >= 0xA0) for (auto it = windows.begin(); it != windows.end();) {
            if (!it->second) {
                try {
                    char*  folder = nullptr;
                    size_t length = 0;
#ifdef _WIN32
                    _dupenv_s(&folder, &length, "SystemRoot");
#endif
                    const std::string root = folder ? folder : "C:/Windows";
                    std::free(folder);
                    it->second = std::make_unique<FontFile>(files::read(root + "/Fonts/" + it->first));
                } catch (const std::exception&) {  // not on this computer
                    it = windows.erase(it);
                    continue;
                }
            }
            if (it->second->has(c)) return *it->second;
            ++it;
        }
        return *f.file;
    }

    const Glyph& add(Font& f, char32_t c) {
        const FontFile&         file = having(f, c);
        const FontFile::Picture p    = file.distances(c, kPixels, kPadding);
        Glyph                   g;
        g.advance = file.advance(c, kPixels) / kPixels;
        if (p.width > 0 && p.width < kSize && p.height < kSize) {
            glm::ivec2 at = pages.empty() ? glm::ivec2(-1) : pages.back()->add(p);
            if (at.x < 0) pages.push_back(std::make_unique<Page>()), at = pages.back()->add(p);
            if (at.x >= 0) {
                g.from  = glm::vec2(p.left, p.top) / kPixels;
                g.to    = g.from + glm::vec2(p.width, p.height) / kPixels;
                g.uv    = glm::vec4(at.x, at.y, at.x + p.width, at.y + p.height) / static_cast<float>(kSize);
                g.page  = static_cast<int>(pages.size()) - 1;
                g.drawn = true;
            }
        }
        return f.glyphs[c] = g;
    }
};

Fonts& fonts() {
    static Fonts f;
    return f;
}
Font& get(int i) {
    Fonts& f = fonts();
    return *f.all[i > 0 && static_cast<size_t>(i) < f.all.size() ? static_cast<size_t>(i) : 0];
}

}  // namespace

int load(const std::string& path, std::string& error) {
    Fonts& f = fonts();
    if (path.empty()) return 0;
    for (size_t i = 1; i < f.all.size(); ++i) if (f.all[i]->path == path) return static_cast<int>(i);
    if (const auto it = f.unreadable.find(path); it != f.unreadable.end()) return error = it->second, -1;
    try {
        auto font  = std::make_unique<Font>();
        font->path = path;
        font->use(std::make_unique<FontFile>(files::read(path)));
        f.all.push_back(std::move(font));
        return static_cast<int>(f.all.size()) - 1;
    } catch (const std::exception& e) {
        error = f.unreadable[path] = e.what();
        return -1;
    }
}

bool reload(const std::string& path, std::string& error) {
    Fonts& f = fonts();
    if (f.unreadable.erase(path)) return load(path, error) >= 0;
    for (size_t i = 1; i < f.all.size(); ++i) {
        if (f.all[i]->path != path) continue;
        try {
            f.all[i]->use(std::make_unique<FontFile>(files::read(path)));
            ++f.revision;
            return true;
        } catch (const std::exception& e) {
            error = e.what();  // it stays as it was
            return false;
        }
    }
    return false;
}

const Glyph& glyph(char32_t c, int font) {
    Font& f = get(font);
    if (const auto it = f.glyphs.find(c); it != f.glyphs.end()) return it->second;
    return fonts().add(f, c);
}

float kerning(char32_t a, char32_t b, int font) {
    Font& f                = get(font);
    const auto [it, added] = f.pairs.try_emplace(uint64_t(a) << 32 | b, 0.0f);
    if (added) it->second = f.file->has(a) && f.file->has(b) ? f.file->kerning(a, b, kPixels) / kPixels : 0.0f;
    return it->second;
}
float    ascent(int font) { return get(font).ascent; }
float    lineHeight(int font) { return get(font).line; }
uint64_t revision() { return fonts().revision; }

int texture(int page) {
    Fonts& f = fonts();
    if (page < 0 || static_cast<size_t>(page) >= f.pages.size()) return -1;
    Page& p = *f.pages[static_cast<size_t>(page)];
    if (p.changed) {
        SamplerDesc sampler;
        sampler.wrapU = sampler.wrapV = SamplerDesc::Wrap::Clamp;
        p.texture = TextureLibrary::put(TextureLibrary::kOwn + std::string("font") + std::to_string(page), p.image, false, sampler);
        p.changed = false;
    }
    return p.texture;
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
