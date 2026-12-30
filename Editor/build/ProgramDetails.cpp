#include "build/ProgramDetails.h"

#include "assets/Files.h"
#include "assets/Image.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace {

using Bytes = std::vector<uint8_t>;

template <typename T>
void put(Bytes& b, T value) {
    const size_t at = b.size();
    b.resize(at + sizeof(T));
    std::memcpy(b.data() + at, &value, sizeof(T));
}
void align(Bytes& b) { while (b.size() % 4) b.push_back(0); }
void putText(Bytes& b, const std::wstring& s) {
    for (const wchar_t c : s) put<uint16_t>(b, static_cast<uint16_t>(c));
    put<uint16_t>(b, 0);
}

// One block of VS_VERSIONINFO: its size, that of its value, whether that is text, a name, the value, and more blocks.
Bytes block(const std::wstring& name, const Bytes& value, uint16_t valueLength, bool text, const std::vector<Bytes>& children) {
    Bytes b;
    put<uint16_t>(b, 0);
    put<uint16_t>(b, valueLength);
    put<uint16_t>(b, text);
    putText(b, name);
    align(b);
    b.insert(b.end(), value.begin(), value.end());
    for (const Bytes& c : children) {
        align(b);
        b.insert(b.end(), c.begin(), c.end());
    }
    if (b.size() > 0xFFFF) throw std::runtime_error("the details of the program are too long");
    const uint16_t size = static_cast<uint16_t>(b.size());
    std::memcpy(b.data(), &size, sizeof(size));
    return b;
}

Bytes versionInfo(const ProgramDetails& d) {
    std::array<uint16_t, 4> n{};  // "1.2 beta" is 1.2.0.0 for those that want numbers
    size_t                  part = 0;
    for (size_t i = 0; i < d.version.size() && part < 4; ++i) {
        const char c = d.version[i];
        if (c >= '0' && c <= '9') n[part] = static_cast<uint16_t>(std::min(n[part] * 10 + (c - '0'), 65535));
        else if (c == '.') ++part;
        else break;
    }
    VS_FIXEDFILEINFO f{};
    f.dwSignature        = 0xFEEF04BD;
    f.dwStrucVersion     = 0x00010000;
    f.dwFileVersionMS    = f.dwProductVersionMS = MAKELONG(n[1], n[0]);
    f.dwFileVersionLS    = f.dwProductVersionLS = MAKELONG(n[3], n[2]);
    f.dwFileFlagsMask    = 0x3F;
    f.dwFileOS           = VOS_NT_WINDOWS32;
    f.dwFileType         = VFT_APP;
    Bytes fixed;
    put(fixed, f);

    std::vector<Bytes> strings;
    const auto         say = [&](const wchar_t* key, const std::string& text) {
        if (text.empty()) return;
        const std::wstring wide = files::toPath(text).wstring();
        Bytes              value;
        putText(value, wide);
        strings.push_back(block(key, value, static_cast<uint16_t>(wide.size() + 1), true, {}));
    };
    say(L"CompanyName", d.author);
    say(L"FileDescription", d.name);
    say(L"FileVersion", d.version);
    say(L"InternalName", d.name);
    say(L"LegalCopyright", d.author.empty() ? "" : "\xC2\xA9 " + d.author);
    say(L"OriginalFilename", d.file);
    say(L"ProductName", d.name);
    say(L"ProductVersion", d.version);
    Bytes language;
    put<uint16_t>(language, 0x0409);
    put<uint16_t>(language, 1200);
    return block(L"VS_VERSION_INFO", fixed, static_cast<uint16_t>(fixed.size()), false,
                 {block(L"StringFileInfo", {}, 0, true, {block(L"040904B0", {}, 0, true, strings)}),
                  block(L"VarFileInfo", {}, 0, true, {block(L"Translation", language, static_cast<uint16_t>(language.size()), false, {})})});
}

// The picture in the middle of a square, with nothing around it.
Image square(const Image& i) {
    const int size = std::max(i.width, i.height);
    Image     s;
    s.width = s.height = size;
    s.rgba.assign(static_cast<size_t>(size) * size * 4, 0);
    const size_t left = static_cast<size_t>(size - i.width) / 2, top = static_cast<size_t>(size - i.height) / 2;
    for (size_t y = 0; y < static_cast<size_t>(i.height); ++y) std::memcpy(&s.rgba[((y + top) * size + left) * 4], &i.rgba[y * i.width * 4], static_cast<size_t>(i.width) * 4);
    return s;
}

// As in .ico files: a bitmap from the bottom up with a mask, or for the largest a PNG.
Bytes iconImage(const Image& i) {
    if (i.width >= 256) return encodePng(i);
    Bytes            b;
    BITMAPINFOHEADER h{};
    h.biSize     = sizeof(h);
    h.biWidth    = i.width;
    h.biHeight   = i.height * 2;
    h.biPlanes   = 1;
    h.biBitCount = 32;
    put(b, h);
    for (int y = i.height - 1; y >= 0; --y) for (int x = 0; x < i.width; ++x) {
        const uint8_t* p = &i.rgba[(static_cast<size_t>(y) * i.width + x) * 4];
        for (const int c : {2, 1, 0, 3}) b.push_back(p[c]);
    }
    const size_t row = static_cast<size_t>((i.width + 31) / 32) * 4;
    for (int y = i.height - 1; y >= 0; --y) {
        const size_t at = b.size();
        b.resize(at + row, 0);
        for (int x = 0; x < i.width; ++x) if (i.rgba[(static_cast<size_t>(y) * i.width + x) * 4 + 3] == 0) b[at + x / 8] |= static_cast<uint8_t>(0x80 >> (x % 8));
    }
    return b;
}

}  // namespace

void writeDetails(const std::string& program, const ProgramDetails& d) {
    std::vector<Bytes> images;
    Bytes              group;
    if (!d.icon.empty()) {
        const Image whole = loadImage(d.icon);
        if (whole.rgba.empty() || whole.width < 16 || whole.height < 16) throw std::runtime_error("the icon has to be a picture with at least 16 x 16 pixels, better 256 x 256");
        const Image      picture = square(whole);
        std::vector<int> sizes;
        for (const int s : {256, 128, 64, 48, 32, 24, 16}) if (s <= picture.width) sizes.push_back(s);
        put<uint16_t>(group, 0);
        put<uint16_t>(group, 1);
        put<uint16_t>(group, static_cast<uint16_t>(sizes.size()));
        for (const int s : sizes) {
            const Image small = shrinkImage(picture, s);
            images.push_back(iconImage(small));
            for (const int side : {small.width, small.height}) group.push_back(static_cast<uint8_t>(side & 0xFF));  // 256 is 0
            put<uint16_t>(group, 0);
            put<uint16_t>(group, 1);
            put<uint16_t>(group, 32);
            put<uint32_t>(group, static_cast<uint32_t>(images.back().size()));
            put<uint16_t>(group, static_cast<uint16_t>(images.size()));
        }
    }
    Bytes      info    = versionInfo(d);
    const auto numbers = [](int n) { return MAKEINTRESOURCEW(n); };
    const WORD neutral = MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL);
    // Virus scanners look at new programs, and nobody else may open them meanwhile.
    for (int tries = 0;; ++tries) {
        const HANDLE h  = BeginUpdateResourceW(files::toPath(program).c_str(), FALSE);
        bool         ok = h && UpdateResourceW(h, numbers(16), numbers(1), neutral, info.data(), static_cast<DWORD>(info.size()));
        // GLFW uses the icon with this name for windows, too.
        if (ok && !images.empty()) ok = UpdateResourceW(h, numbers(14), L"GLFW_ICON", neutral, group.data(), static_cast<DWORD>(group.size()));
        for (size_t i = 0; ok && i < images.size(); ++i) ok = UpdateResourceW(h, numbers(3), numbers(static_cast<int>(i) + 1), neutral, images[i].data(), static_cast<DWORD>(images[i].size()));
        if (h) ok = EndUpdateResourceW(h, !ok) && ok;
        if (ok) return;
        if (tries == 20) throw std::runtime_error("the icon and details could not be written into the program (error " + std::to_string(GetLastError()) + ")");
        Sleep(100);
    }
}
#else
void writeDetails(const std::string&, const ProgramDetails&) {}
#endif
