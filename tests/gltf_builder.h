#pragma once

// Helpers for tests that make glTF files.
#include "assets/Files.h"
#include "assets/Image.h"
#include "assets/ModelImporter.h"

#include <nlohmann/json.hpp>

#include <array>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

std::filesystem::path tempDir(const char* name);

using json = nlohmann::ordered_json;

inline void writeFile(const std::filesystem::path& path, const void* data, size_t size) {
    std::filesystem::create_directories(path.parent_path());
    std::ofstream(path, std::ios::binary).write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
}
inline void writeFile(const std::filesystem::path& path, const std::string& text) { writeFile(path, text.data(), text.size()); }

inline Image solid(int w, int h, std::array<uint8_t, 4> c) {
    Image i{w, h, {}};
    for (int n = 0; n < w * h; ++n) i.rgba.insert(i.rgba.end(), c.begin(), c.end());
    return i;
}

inline bool near(float a, float b, float tolerance = 1e-3f) { return std::abs(a - b) < tolerance; }
inline bool near(const glm::vec3& a, const glm::vec3& b, float tolerance = 1e-3f) { return glm::distance(a, b) < tolerance; }

// Builds a glTF file around one quad in the xy plane that faces +z, with uv (0, 0) at its top left.
struct Builder {
    std::vector<uint8_t> bin;
    json                 doc = {{"asset", {{"version", "2.0"}}}, {"scene", 0}, {"scenes", {{{"nodes", {0}}}}}, {"nodes", {{{"mesh", 0}}}}};

    int view(const void* data, size_t size) {
        while (bin.size() % 4) bin.push_back(0);
        doc["bufferViews"].push_back({{"buffer", 0}, {"byteOffset", bin.size()}, {"byteLength", size}});
        const auto* p = static_cast<const uint8_t*>(data);
        bin.insert(bin.end(), p, p + size);
        return static_cast<int>(doc["bufferViews"].size()) - 1;
    }
    int accessor(const void* data, size_t size, int count, int componentType, const char* type) {
        doc["accessors"].push_back({{"bufferView", view(data, size)}, {"componentType", componentType}, {"count", count}, {"type", type}});
        return static_cast<int>(doc["accessors"].size()) - 1;
    }
    int texture(const Image& image) {
        const auto png = encodePng(image);
        doc["images"].push_back({{"bufferView", view(png.data(), png.size())}, {"mimeType", "image/png"}});
        doc["textures"].push_back({{"source", doc["images"].size() - 1}});
        return static_cast<int>(doc["textures"].size()) - 1;
    }

    Builder() {
        const float    p[] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
        const float    n[] = {0, 0, 1, 0, 0, 1, 0, 0, 1, 0, 0, 1};
        const float    t[] = {0, 1, 1, 1, 1, 0, 0, 0};
        const uint16_t i[] = {0, 1, 2, 0, 2, 3};
        const int      pa = accessor(p, sizeof(p), 4, 5126, "VEC3"), na = accessor(n, sizeof(n), 4, 5126, "VEC3");
        const int      ta = accessor(t, sizeof(t), 4, 5126, "VEC2"), ia = accessor(i, sizeof(i), 6, 5123, "SCALAR");
        doc["accessors"][0]["min"] = {-1, -1, 0};
        doc["accessors"][0]["max"] = {1, 1, 0};
        json primitive;
        primitive["attributes"] = {{"POSITION", pa}, {"NORMAL", na}, {"TEXCOORD_0", ta}};
        primitive["indices"]    = ia;
        doc["meshes"].push_back({{"primitives", json::array({primitive})}});
    }
    json& primitive() { return doc["meshes"][0]["primitives"][0]; }

    std::vector<uint8_t> glb(const json& buffers = {}) {
        while (bin.size() % 4) bin.push_back(0);
        doc["buffers"]    = buffers.is_array() ? buffers : json::array({{{"byteLength", bin.size()}}});
        std::string text  = doc.dump();
        while (text.size() % 4) text += ' ';
        std::vector<uint8_t> out;
        auto                 u32 = [&](size_t v) { for (int k = 0; k < 4; ++k) out.push_back(static_cast<uint8_t>(v >> (8 * k))); };
        u32(0x46546C67); u32(2); u32(12 + 8 + text.size() + 8 + bin.size());
        u32(text.size()); u32(0x4E4F534A); out.insert(out.end(), text.begin(), text.end());
        u32(bin.size()); u32(0x004E4942); out.insert(out.end(), bin.begin(), bin.end());
        return out;
    }
    std::string save(const std::filesystem::path& path) {
        const auto bytes = glb();
        writeFile(path, bytes.data(), bytes.size());
        return files::toUtf8(path);
    }
};

inline std::string failure(const std::string& path) {
    try {
        importModel(path);
    } catch (const std::exception& e) {
        return e.what();
    }
    return "";
}
