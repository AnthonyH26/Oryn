#include "assets/Preview.h"

#include "assets/Files.h"
#include "assets/FontFile.h"
#include "assets/Look.h"
#include "assets/ModelImporter.h"
#include "assets/TextureCache.h"
#include "assets/Prepared.h"
#include "assets/Sound.h"
#include "render/Mesh.h"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <limits>

namespace {

constexpr int kCacheVersion = 8;  // increase when thumbnails should look different

// The image centred in a transparent square.
Image squareThumbnail(const Image& source) {
    const Image small = shrinkImage(source, kThumbnailSize);
    Image       out{kThumbnailSize, kThumbnailSize, std::vector<uint8_t>(size_t(kThumbnailSize) * kThumbnailSize * 4, 0)};
    // Tiny textures are enlarged by whole factors, so that they stay sharp.
    const int scale = std::max(1, kThumbnailSize / std::max(small.width, small.height));
    const int w = small.width * scale, h = small.height * scale;
    const int x0 = (kThumbnailSize - w) / 2, y0 = (kThumbnailSize - h) / 2;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const uint8_t* p = &small.rgba[(size_t(y / scale) * size_t(small.width) + size_t(x / scale)) * 4];
            std::copy(p, p + 4, &out.rgba[(size_t(y0 + y) * kThumbnailSize + size_t(x0 + x)) * 4]);
        }
    }
    return out;
}

glm::vec4 unpack(uint32_t c) { return glm::vec4(float(c & 255), float(c >> 8 & 255), float(c >> 16 & 255), float(c >> 24)) / 255.0f; }

float toLinear(uint8_t v) { return std::pow(float(v) / 255.0f, 2.2f); }

}  // namespace

// A small software renderer: no GPU needed, so it can run in the background and in tests.
Image renderThumbnail(const ImportedModel& model, bool shiny) {
    constexpr int kSize = kThumbnailSize * 2;  // averaged down for smooth edges

    // Small copies of the colour textures, so that sampling doesn't flicker.
    std::vector<Image> textures(model.textures.size());
    for (const Material& m : model.materials) {
        if (m.baseColorMap >= 0 && textures[size_t(m.baseColorMap)].rgba.empty()) {
            textures[size_t(m.baseColorMap)] = shrinkImage(model.textures[size_t(m.baseColorMap)].image, 256);
        }
    }

    // View from the front right, slightly above.
    const float     yaw = glm::radians(35.0f), pitch = glm::radians(22.0f);
    const glm::vec3 toEye(std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw));
    const glm::vec3 right = glm::normalize(glm::cross(glm::vec3(0, 1, 0), toEye)), up = glm::cross(toEye, right);
    const glm::vec3 light = glm::normalize(toEye + up * 0.9f - right * 0.5f);

    std::vector<glm::vec3> screen(model.data.vertices.size());  // x, y in pixels, z towards the eye
    glm::vec2              lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
    for (size_t i = 0; i < screen.size(); ++i) {
        const glm::vec3& p = model.data.vertices[i].position;
        screen[i]          = {glm::dot(p, right), -glm::dot(p, up), glm::dot(p, toEye)};
        lo                 = glm::min(lo, glm::vec2(screen[i]));
        hi                 = glm::max(hi, glm::vec2(screen[i]));
    }
    const float     zoom = 0.88f * kSize / std::max({hi.x - lo.x, hi.y - lo.y, 1e-6f});
    const glm::vec2 mid  = (lo + hi) * 0.5f;
    for (glm::vec3& s : screen) s = {(s.x - mid.x) * zoom + kSize * 0.5f, (s.y - mid.y) * zoom + kSize * 0.5f, s.z};

    Image              big{kSize, kSize, std::vector<uint8_t>(size_t(kSize) * kSize * 4, 0)};
    std::vector<float> depth(size_t(kSize) * kSize, -std::numeric_limits<float>::max());

    static const Material kPlain = [] { Material m; m.baseColor = glm::vec4(0.55f, 0.57f, 0.6f, 1.0f); m.metallic = 0.0f; return m; }();
    auto drawPart = [&](const MeshPart& part) {
        const Material& m   = part.material < static_cast<int>(model.materials.size()) ? model.materials[size_t(part.material)] : kPlain;
        const Image*    tex = m.baseColorMap >= 0 ? &textures[size_t(m.baseColorMap)] : nullptr;
        for (size_t t = part.firstIndex; t + 2 < size_t(part.firstIndex) + part.indexCount; t += 3) {
            const uint32_t   ia = model.data.indices[t], ib = model.data.indices[t + 1], ic = model.data.indices[t + 2];
            const glm::vec3 &a = screen[ia], &b = screen[ib], &c = screen[ic];
            const float      area = (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
            if (std::abs(area) < 1e-9f) continue;
            const int x0 = std::max(0, int(std::floor(std::min({a.x, b.x, c.x})))), x1 = std::min(kSize - 1, int(std::ceil(std::max({a.x, b.x, c.x}))));
            const int y0 = std::max(0, int(std::floor(std::min({a.y, b.y, c.y})))), y1 = std::min(kSize - 1, int(std::ceil(std::max({a.y, b.y, c.y}))));
            const Vertex &va = model.data.vertices[ia], &vb = model.data.vertices[ib], &vc = model.data.vertices[ic];
            for (int y = y0; y <= y1; ++y) {
                for (int x = x0; x <= x1; ++x) {
                    const float px = float(x) + 0.5f, py = float(y) + 0.5f;
                    const float wb = ((px - a.x) * (c.y - a.y) - (py - a.y) * (c.x - a.x)) / area;
                    const float wc = ((b.x - a.x) * (py - a.y) - (b.y - a.y) * (px - a.x)) / area;
                    const float wa = 1.0f - wb - wc;
                    if (wa < 0.0f || wb < 0.0f || wc < 0.0f) continue;
                    const float  z  = wa * a.z + wb * b.z + wc * c.z;
                    const size_t at = size_t(y) * kSize + size_t(x);
                    if (z <= depth[at]) continue;

                    glm::vec4 color = m.baseColor;
                    if (tex && !tex->rgba.empty()) {
                        const glm::vec2 uv = va.uv * wa + vb.uv * wb + vc.uv * wc;
                        const int       tx = std::min(int((uv.x - std::floor(uv.x)) * float(tex->width)), tex->width - 1);
                        const int       ty = std::min(int((uv.y - std::floor(uv.y)) * float(tex->height)), tex->height - 1);
                        const uint8_t*  p  = &tex->rgba[(size_t(std::max(ty, 0)) * size_t(tex->width) + size_t(std::max(tx, 0))) * 4];
                        color *= glm::vec4(toLinear(p[0]), toLinear(p[1]), toLinear(p[2]), float(p[3]) / 255.0f);
                    }
                    color *= unpack(va.color) * wa + unpack(vb.color) * wb + unpack(vc.color) * wc;
                    if (m.alphaMode == AlphaMode::Mask && color.a < m.alphaCutoff) continue;
                    if (m.alphaMode == AlphaMode::Blend && color.a < 0.1f) continue;

                    glm::vec3 n = va.normal * wa + vb.normal * wb + vc.normal * wc;
                    n           = glm::dot(n, n) > 0.0f ? glm::normalize(n) : toEye;
                    if (glm::dot(n, toEye) < 0.0f) n = -n;
                    const float     shade = m.unlit ? 1.0f : 0.35f + 0.85f * std::max(glm::dot(n, light), 0.0f);
                    glm::vec3       lit   = glm::vec3(color) * shade + m.emissive * (m.emissiveMap >= 0 ? 0.0f : 1.0f);
                    if (shiny) {  // how rough it is and whether it is metal can only be seen in highlights
                        const float     smooth = 1.0f - m.roughness, d = std::max(glm::dot(n, glm::normalize(light + toEye)), 0.0f);
                        const glm::vec3 tint = glm::mix(glm::vec3(1.0f), glm::vec3(color), m.metallic);
                        lit = lit * (1.0f - 0.45f * m.metallic) + tint * (smooth * smooth * std::pow(d, 4.0f + 200.0f * smooth * smooth) + 0.5f * m.metallic * smooth * std::max(n.y, 0.0f));
                    }
                    const glm::vec3 out   = glm::pow(glm::clamp(lit, 0.0f, 1.0f), glm::vec3(1.0f / 2.2f)) * 255.0f;
                    big.rgba[at * 4]      = static_cast<uint8_t>(out.r);
                    big.rgba[at * 4 + 1]  = static_cast<uint8_t>(out.g);
                    big.rgba[at * 4 + 2]  = static_cast<uint8_t>(out.b);
                    big.rgba[at * 4 + 3]  = 255;
                    depth[at]             = z;
                }
            }
        }
    };
    if (model.data.parts.empty()) drawPart({0, static_cast<uint32_t>(model.data.indices.size()), 0});
    for (const MeshPart& part : model.data.parts) drawPart(part);
    return shrinkImage(big, kThumbnailSize);
}

namespace {

// A ball that is made of it.
AssetPreview materialPreview(const std::string& path) {
    AssetPreview p;
    const std::vector<uint8_t> data = files::read(path);
    const nlohmann::json       j    = nlohmann::json::parse(data.begin(), data.end());
    if (!j.is_object() || !j.contains("material")) throw std::runtime_error("it is not a material");
    p.sources = {files::stamp(path)};
    previews::Look look;
    look.read(j, path);
    p.textures = static_cast<int>(look.maps.size());
    ImportedModel ball;
    ball.data      = primitiveMesh(PrimitiveType::Sphere);
    ball.materials = {look.material()};
    look.apply(ball.data);
    if (const auto map = look.maps.find("colorMap"); map != look.maps.end()) {
        ball.textures.push_back({});
        ball.textures.back().image     = loadImage(map->second);
        ball.materials[0].baseColorMap = 0;
        p.sources.push_back(files::stamp(map->second));
    }
    p.thumbnail = renderThumbnail(ball, true);
    return p;
}

}  // namespace

AssetPreview (*prefabPreview)(const std::string& path) = nullptr;

// The loudness over time, from left to right.
static Image waveform(const std::vector<float>& peaks) {
    Image     out{kThumbnailSize, kThumbnailSize, std::vector<uint8_t>(size_t(kThumbnailSize) * kThumbnailSize * 4, 0)};
    const int middle = kThumbnailSize / 2;
    for (size_t i = 0; i < peaks.size(); ++i) {
        const int half = std::max(1, static_cast<int>(peaks[i] * float(middle - 8)));
        for (int x = static_cast<int>(i) * 4 + 1; x < static_cast<int>(i) * 4 + 4; ++x) {
            for (int y = middle - half; y < middle + half; ++y) {
                static constexpr uint8_t kColor[] = {120, 200, 190, 255};
                std::copy(kColor, kColor + 4, &out.rgba[(size_t(y) * kThumbnailSize + size_t(x)) * 4]);
            }
        }
    }
    return out;
}

// Two letters of a font.
Image letters(const FontFile& font) {
    Image           out{kThumbnailSize, kThumbnailSize, std::vector<uint8_t>(size_t(kThumbnailSize) * kThumbnailSize * 4, 0)};
    constexpr float kHigh = 0.62f * static_cast<float>(kThumbnailSize);
    float           pen   = 0.5f * (static_cast<float>(kThumbnailSize) - font.advance(U'A', kHigh) - font.advance(U'g', kHigh));
    for (const char32_t c : {U'A', U'g'}) {
        const FontFile::Picture p = font.coverage(c, kHigh);
        for (int j = 0; j < p.height; ++j) for (int i = 0; i < p.width; ++i) {
            const int x = static_cast<int>(pen) + p.left + i, y = static_cast<int>(0.66f * static_cast<float>(kThumbnailSize)) + p.top + j;
            if (x < 0 || y < 0 || x >= kThumbnailSize || y >= kThumbnailSize) continue;
            uint8_t* const to = &out.rgba[(size_t(y) * kThumbnailSize + size_t(x)) * 4];
            to[0] = to[1] = to[2] = 230;
            to[3] = std::max(to[3], p.values[size_t(j) * size_t(p.width) + size_t(i)]);
        }
        pen += font.advance(c, kHigh);
    }
    return out;
}

AssetPreview makePreview(const std::string& path) {
    AssetPreview p;
    if (prepared::isFile(path)) throw std::runtime_error("this file belongs to a finished game; use the original");
    if (isSoundFile(path)) {
        p.sources          = {files::stamp(path)};
        const auto   sound = std::make_shared<const SoundData>(loadSound(path));
        SoundSummary s     = summarize(sound, kThumbnailSize / 4);
        p.seconds          = sound->seconds();
        p.peakDb           = s.peakDb;
        p.averageDb        = s.averageDb;
        p.channels         = sound->fileChannels;
        p.sampleRate       = sound->fileRate;
        p.thumbnail        = waveform(s.peaks);
        return p;
    }
    if (isFontFile(path)) {
        p.sources = {files::stamp(path)};
        const FontFile font(files::read(path));
        p.thumbnail = letters(font);
        return p;
    }
    if (files::extension(path) == ".material") return materialPreview(path);
    if (files::extension(path) == ".prefab") {
        if (!prefabPreview) throw std::runtime_error("prefabs cannot be read here");
        return prefabPreview(path);
    }
    if (isTextureFile(path)) {
        p.sources         = {files::stamp(path)};
        const Image image = loadImage(path);
        p.width           = image.width;
        p.height          = image.height;
        p.thumbnail       = squareThumbnail(image);
        return p;
    }
    const texturecache::Pixels original;
    ImportedModel              model;
    try {
        model = importModel(path);
    } catch (const std::exception&) {
        // It may only have animations, for other models.
        try {
            model = importClips(path);
        } catch (const std::exception&) {
        }
        if (model.rig.clips.empty()) throw;
        for (const AnimationClip& c : model.rig.clips) p.clips.push_back(c.name);
        p.notes     = model.notes;
        p.sources   = model.sources;
        p.thumbnail = {kThumbnailSize, kThumbnailSize, std::vector<uint8_t>(size_t(kThumbnailSize) * kThumbnailSize * 4, 0)};
        return p;
    }
    p.triangles               = static_cast<uint32_t>(model.data.indices.size() / 3);
    p.materials               = static_cast<int>(model.materials.size());
    p.textures                = static_cast<int>(model.textures.size());
    p.size                    = model.halfExtents * 2.0f * model.originalSize;
    p.notes                   = model.notes;
    for (const AnimationClip& c : model.rig.clips) p.clips.push_back(c.name);
    p.sources                 = model.sources;
    p.thumbnail               = renderThumbnail(model);
    return p;
}

std::string PreviewCache::entry(const std::string& path, const char* extension) const {
    uint64_t hash = 14695981039346656037ull;  // FNV-1a
    for (const char c : path) hash = (hash ^ static_cast<uint8_t>(c)) * 1099511628211ull;
    char name[32];
    std::snprintf(name, sizeof(name), "%016llx%s", static_cast<unsigned long long>(hash), extension);
    return files::toUtf8(files::toPath(folder_) / name);
}

bool PreviewCache::load(const std::string& path, AssetPreview& preview) const {
    try {
        const std::string metaPath = entry(path, ".json");
        std::error_code   ec;
        if (!std::filesystem::exists(files::toPath(metaPath), ec)) return false;
        const auto           bytes = files::read(metaPath);
        const nlohmann::json j     = nlohmann::json::parse(bytes.begin(), bytes.end());
        if (j.at("version") != kCacheVersion || j.at("path") != path) return false;
        AssetPreview p;
        for (const auto& s : j.at("sources")) {
            const files::Stamp stored{s.at(0).get<std::string>(), s.at(1).get<uint64_t>(), s.at(2).get<int64_t>()};
            if (!(files::stamp(stored.path) == stored)) return false;
            p.sources.push_back(stored);
        }
        p.seconds    = j.at("seconds");
        p.peakDb     = j.at("peakDb");
        p.averageDb  = j.at("averageDb");
        p.channels   = j.at("channels");
        p.sampleRate = j.at("sampleRate");
        p.width     = j.at("width");
        p.height    = j.at("height");
        p.triangles = j.at("triangles");
        p.materials = j.at("materials");
        p.textures  = j.at("textures");
        p.entities  = j.at("entities");
        for (int i = 0; i < 3; ++i) p.size[i] = j.at("size").at(size_t(i));
        p.notes     = j.at("notes").get<std::vector<std::string>>();
        p.clips     = j.at("clips").get<std::vector<std::string>>();
        p.thumbnail = loadImage(entry(path, ".png"));
        if (p.thumbnail.width != kThumbnailSize || p.thumbnail.height != kThumbnailSize) return false;
        preview = std::move(p);
        return true;
    } catch (const std::exception&) {
        return false;  // damaged entries are simply made again
    }
}

void PreviewCache::save(const std::string& path, const AssetPreview& p) const {
    try {
        std::filesystem::create_directories(files::toPath(folder_));
        auto write = [](const std::string& file, const char* data, size_t size) {
            // Complete files only, even if the program is closed half way.
            const std::filesystem::path target = files::toPath(file);
            std::filesystem::path       temp   = target;
            temp += ".tmp";
            {
                std::ofstream out(temp, std::ios::binary);
                out.write(data, static_cast<std::streamsize>(size));
                if (!out.flush()) return;
            }
            std::filesystem::rename(temp, target);
        };
        nlohmann::json j = {{"version", kCacheVersion}, {"path", path},           {"width", p.width},       {"height", p.height},
                            {"triangles", p.triangles}, {"materials", p.materials}, {"textures", p.textures}, {"notes", p.notes}, {"clips", p.clips}};
        j["seconds"]    = p.seconds;
        j["peakDb"]     = p.peakDb;
        j["averageDb"]  = p.averageDb;
        j["channels"]   = p.channels;
        j["sampleRate"] = p.sampleRate;
        j["entities"]   = p.entities;
        j["size"]    = {p.size.x, p.size.y, p.size.z};
        j["sources"] = nlohmann::json::array();
        for (const files::Stamp& s : p.sources) j["sources"].push_back({s.path, s.size, s.modified});
        const auto        png  = encodePng(p.thumbnail);
        const std::string meta = j.dump(1, ' ', false, nlohmann::json::error_handler_t::replace);
        write(entry(path, ".png"), reinterpret_cast<const char*>(png.data()), png.size());
        write(entry(path, ".json"), meta.data(), meta.size());
    } catch (const std::exception&) {
    }
}
