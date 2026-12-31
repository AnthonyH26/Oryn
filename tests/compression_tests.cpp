// Compressed glTF files: Draco, meshopt and Basis Universal (KTX2).
#include "check.h"
#include "gltf_builder.h"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include <draco/compression/encode.h>
#include <draco/mesh/triangle_soup_mesh_builder.h>
#include <meshoptimizer.h>
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

#include "assets/Compression.h"
#include "assets/TextureCache.h"

#include <bc7decomp.h>
#include <cstring>
#include <functional>
#include <webp/encode.h>

namespace {

constexpr float    kPositions[] = {-1, -1, 0, 1, -1, 0, 1, 1, 0, -1, 1, 0};
constexpr float    kUvs[]       = {0, 1, 1, 1, 1, 0, 0, 0};
constexpr uint32_t kTriangles[] = {0, 1, 2, 0, 2, 3};

// The same quad, whatever the order of its vertices.
bool isQuad(const ImportedModel& m) {
    if (m.data.indices.size() != 6 || !near(m.originalSize, 2.0f)) return false;
    float area = 0.0f;
    for (size_t t = 0; t < 6; t += 3) {
        const Vertex &a = m.data.vertices[m.data.indices[t]], &b = m.data.vertices[m.data.indices[t + 1]], &c = m.data.vertices[m.data.indices[t + 2]];
        area += glm::cross(b.position - a.position, c.position - a.position).z * 0.5f;
    }
    for (const Vertex& v : m.data.vertices) {
        if (!near(v.normal, {0, 0, 1}, 0.02f) || !near(v.uv.x, v.position.x + 0.5f, 0.01f) || !near(v.uv.y, 0.5f - v.position.y, 0.01f)) return false;
    }
    return near(area, 1.0f);
}

void addMeshopt(Builder& b, int accessor, const char* extension, const char* mode, const char* filter, const std::vector<uint8_t>& packed, size_t count, size_t stride) {
    const int source = b.view(packed.data(), packed.size());
    json      info   = b.doc["bufferViews"][size_t(source)];
    json      view   = {{"buffer", 1}, {"byteOffset", 0}, {"byteLength", count * stride}};
    view["extensions"][extension] = {{"buffer", 0}, {"byteOffset", info["byteOffset"]}, {"byteLength", info["byteLength"]}, {"byteStride", stride}, {"count", count}, {"mode", mode}, {"filter", filter}};
    if (std::string(mode) == "ATTRIBUTES") view["byteStride"] = stride;
    b.doc["bufferViews"][size_t(source)] = info;
    b.doc["bufferViews"].push_back(view);
    b.doc["accessors"][size_t(accessor)]["bufferView"] = b.doc["bufferViews"].size() - 1;
}

// glb() describes only the first buffer; this adds the empty one that stands in for the decompressed data.
std::vector<uint8_t> withFallback(Builder& b) {
    b.glb();
    const json buffers = {{{"byteLength", b.bin.size()}}, {{"byteLength", 1024}}};
    return b.glb(buffers);
}

Builder meshoptQuad(const char* extension, int version) {
    Builder b;
    meshopt_encodeVertexVersion(version);
    std::vector<uint8_t> packed(meshopt_encodeVertexBufferBound(4, 12));
    packed.resize(meshopt_encodeVertexBuffer(packed.data(), packed.size(), kPositions, 4, 12));
    addMeshopt(b, 0, extension, "ATTRIBUTES", "NONE", packed, 4, 12);

    // Normals as octahedral bytes.
    const float normals[] = {0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1, 0};
    int8_t      oct[16];
    meshopt_encodeFilterOct(oct, 4, 4, 8, normals);
    packed.resize(meshopt_encodeVertexBufferBound(4, 4));
    packed.resize(meshopt_encodeVertexBuffer(packed.data(), packed.size(), oct, 4, 4));
    addMeshopt(b, 1, extension, "ATTRIBUTES", "OCTAHEDRAL", packed, 4, 4);
    b.doc["accessors"][1]["componentType"] = 5120;
    b.doc["accessors"][1]["normalized"]    = true;

    packed.resize(meshopt_encodeIndexBufferBound(6, 4));
    packed.resize(meshopt_encodeIndexBuffer(packed.data(), packed.size(), kTriangles, 6));
    addMeshopt(b, 3, extension, "TRIANGLES", "NONE", packed, 6, 2);
    b.doc["extensionsUsed"] = b.doc["extensionsRequired"] = {extension, "KHR_mesh_quantization"};
    return b;
}

Builder dracoQuad() {
    draco::TriangleSoupMeshBuilder soup;
    soup.Start(2);
    const int   position = soup.AddAttribute(draco::GeometryAttribute::POSITION, 3, draco::DT_FLOAT32);
    const int   normal   = soup.AddAttribute(draco::GeometryAttribute::NORMAL, 3, draco::DT_FLOAT32);
    const int   uv       = soup.AddAttribute(draco::GeometryAttribute::TEX_COORD, 2, draco::DT_FLOAT32);
    const float up[]     = {0, 0, 1};
    for (uint32_t f = 0; f < 2; ++f) {
        const uint32_t *t = &kTriangles[f * 3];
        const draco::FaceIndex face(f);
        soup.SetAttributeValuesForFace(position, face, &kPositions[t[0] * 3], &kPositions[t[1] * 3], &kPositions[t[2] * 3]);
        soup.SetAttributeValuesForFace(normal, face, up, up, up);
        soup.SetAttributeValuesForFace(uv, face, &kUvs[t[0] * 2], &kUvs[t[1] * 2], &kUvs[t[2] * 2]);
    }
    const auto     mesh = soup.Finalize();
    draco::Encoder encoder;
    encoder.SetAttributeQuantization(draco::GeometryAttribute::POSITION, 14);
    encoder.SetAttributeQuantization(draco::GeometryAttribute::NORMAL, 10);
    encoder.SetAttributeQuantization(draco::GeometryAttribute::TEX_COORD, 12);
    draco::EncoderBuffer packed;
    CHECK(encoder.EncodeMeshToBuffer(*mesh, &packed).ok());

    Builder b;
    json    info;
    info["bufferView"] = b.view(packed.data(), packed.size());
    info["attributes"] = {{"POSITION", mesh->attribute(position)->unique_id()}, {"NORMAL", mesh->attribute(normal)->unique_id()}, {"TEXCOORD_0", mesh->attribute(uv)->unique_id()}};
    b.primitive()["extensions"]["KHR_draco_mesh_compression"] = info;
    for (auto& a : b.doc["accessors"]) a.erase("bufferView");
    b.doc["extensionsUsed"] = b.doc["extensionsRequired"] = {"KHR_draco_mesh_compression"};
    return b;
}

// Cuts and damages the file in many places: that must never crash, and a cut file never loads.
void damage(const std::vector<uint8_t>& good, const std::filesystem::path& file) {
    for (size_t size = 0; size < good.size(); size += 41) {
        writeFile(file, good.data(), size);
        CHECK(!failure(files::toUtf8(file)).empty());
    }
    size_t start = 20;
    for (int k = 0; k < 4; ++k) start += size_t(good[12 + size_t(k)]) << (8 * k);  // the binary part: past the JSON
    for (size_t i = start; i < good.size(); ++i) {
        auto bad = good;
        bad[i]   = static_cast<uint8_t>(bad[i] ^ (1u << (i % 8)));
        writeFile(file, bad.data(), bad.size());
        failure(files::toUtf8(file));
    }
}

bool quarters(const Image& i) {
    if (i.width != 32 || i.height != 32) return false;
    auto is = [&](int x, int y, int r, int g, int b) {
        const uint8_t* p = &i.rgba[size_t(y * 32 + x) * 4];
        return std::abs(p[0] - r) < 24 && std::abs(p[1] - g) < 24 && std::abs(p[2] - b) < 24 && p[3] == 255;
    };
    return is(4, 4, 255, 0, 0) && is(27, 4, 0, 255, 0) && is(4, 27, 0, 0, 255) && is(27, 27, 255, 255, 255);
}

}  // namespace

void testCompression() {
    const auto dir = tempDir("compression");
    std::filesystem::remove_all(dir);
    std::filesystem::create_directories(dir);

    for (const auto& [extension, version] : {std::pair{"EXT_meshopt_compression", 0}, std::pair{"KHR_meshopt_compression", 1}}) {
        Builder    b    = meshoptQuad(extension, version);
        const auto good = withFallback(b);
        writeFile(dir / "meshopt.glb", good.data(), good.size());
        CHECK(isQuad(importModel(files::toUtf8(dir / "meshopt.glb"))));
        damage(good, dir / "bad.glb");

        // Descriptions that would read or write out of bounds.
        const std::vector<std::pair<const char*, json>> wrong = {{"count", 4000000000u}, {"byteStride", 6}, {"byteStride", 0}, {"byteLength", 100000}, {"byteOffset", 100000}, {"buffer", 7}, {"mode", "NONSENSE"}, {"filter", "QUATERNION"}};
        for (const auto& [key, value] : wrong) {
            Builder c = b;
            for (auto& v : c.doc["bufferViews"]) if (v.contains("extensions")) { v["extensions"][extension][key] = value; break; }
            const auto bytes = withFallback(c);
            writeFile(dir / "wrong.glb", bytes.data(), bytes.size());
            CHECK(!failure(files::toUtf8(dir / "wrong.glb")).empty());
        }
    }

    {
        Builder    b    = dracoQuad();
        const auto good = b.glb();
        CHECK(isQuad(importModel(b.save(dir / "draco.glb"))));
        damage(good, dir / "bad.glb");
        Builder missing = b;
        missing.primitive()["extensions"]["KHR_draco_mesh_compression"]["attributes"]["NORMAL"] = 3;
        CHECK(!failure(missing.save(dir / "missing.glb")).empty());
    }

    for (const bool lossless : {true, false}) {
        Image picture{40, 24, std::vector<uint8_t>(40 * 24 * 4)};
        for (int y = 0; y < 24; ++y) for (int x = 0; x < 40; ++x) {
            uint8_t* p = picture.rgba.data() + (y * 40 + x) * 4;
            p[0] = static_cast<uint8_t>(x * 6), p[1] = static_cast<uint8_t>(y * 10), p[2] = 60, p[3] = x < 20 ? 255 : 128;
        }
        uint8_t*     out  = nullptr;
        const size_t size = lossless ? WebPEncodeLosslessRGBA(picture.rgba.data(), 40, 24, 160, &out) : WebPEncodeRGBA(picture.rgba.data(), 40, 24, 160, 90.0f, &out);
        const std::vector<uint8_t> bytes(out, out + size);
        WebPFree(out);
        const auto same = [&](const Image& image) {
            if (image.width != 40 || image.height != 24 || image.rgba.size() != picture.rgba.size()) return false;
            for (size_t i = 0; i < image.rgba.size(); ++i) if (std::abs(image.rgba[i] - picture.rgba[i]) > (lossless ? 0 : 24)) return false;
            return true;
        };
        const std::string path = files::toUtf8(dir / "picture.webp");
        writeFile(files::toPath(path), bytes.data(), bytes.size());
        CHECK(isTextureFile(path) && same(loadImage(path)) && loadGreyscale(path).width == 40);
        // Cut off or damaged: an error, or a wrong picture, but never a read beyond the end.
        for (size_t length = 0; length < bytes.size(); length += 7) {
            const std::vector<uint8_t> part(bytes.begin(), bytes.begin() + static_cast<std::ptrdiff_t>(length));
            bool threw = false;
            try { decodeImage(part.data(), part.size()); } catch (const std::exception&) { threw = true; }
            CHECK(threw);
        }
        for (size_t i = 0; i < bytes.size(); ++i) {
            auto bad = bytes;
            bad[i]   = static_cast<uint8_t>(bad[i] ^ (1u << (i % 8)));
            try { decodeImage(bad.data(), bad.size()); } catch (const std::exception&) {}
        }
        Builder b;
        b.doc["images"]    = {{{"bufferView", b.view(bytes.data(), bytes.size())}, {"mimeType", "image/webp"}}};
        b.doc["textures"]  = {{{"extensions", {{"EXT_texture_webp", {{"source", 0}}}}}}};
        b.doc["materials"] = {{{"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 0}}}}}}};
        b.primitive()["material"] = 0;
        b.doc["extensionsUsed"] = b.doc["extensionsRequired"] = {"EXT_texture_webp"};
        const ImportedModel m = importModel(b.save(dir / "webp.glb"));
        CHECK(m.notes.empty() && m.materials[0].baseColorMap == 0 && same(m.textures[0].image));
    }

    for (const char* name : {"etc1s.ktx2", "uastc.ktx2"}) {
        const std::string path  = std::string(TEST_DATA_DIR) + "/" + name;
        const auto        bytes = files::read(path);
        CHECK(isTextureFile(path) && quarters(loadImage(path)));
        for (size_t size = 0; size < bytes.size(); size += 13) {
            bool threw = false;
            try { decodeImage(bytes.data(), size); } catch (const std::exception&) { threw = true; }
            CHECK(threw);
        }
        for (size_t i = 0; i < bytes.size(); ++i) {
            auto bad = bytes;
            bad[i]   = static_cast<uint8_t>(bad[i] ^ (1u << (i % 8)));
            try { decodeImage(bad.data(), bad.size()); } catch (const std::exception&) {}
            try { compression::ktx2Blocks(bad.data(), bad.size()); } catch (const std::exception&) {}
        }

        // Straight to what the graphics card reads, if the file has all sizes. In the cache of textures the second time.
        const Image blocks = compression::ktx2Blocks(bytes.data(), bytes.size());
        const bool  all    = std::string(name) == "etc1s.ktx2";
        CHECK(blocks.rgba.empty() && blocks.blocks.size() == (all ? Image::blockBytes(32, 32) : 0));
        texturecache::open((dir / "cache").string());
        const Image first = texturecache::decode(bytes.data(), bytes.size(), true), second = texturecache::decode(bytes.data(), bytes.size(), true);
        texturecache::open("");
        CHECK(first.blocks == blocks.blocks && second.blocks == blocks.blocks && first.rgba.empty() == all && first.key.empty() == all && first.file.empty() == !all);
        if (all) {
            CHECK(blocks.width == 32 && blocks.height == 32 && second.file == first.file);
            Image pixels{32, 32, {}};
            pixels.rgba.resize(32 * 32 * 4);
            for (size_t y = 0; y < 32; ++y) for (size_t x = 0; x < 32; ++x) {
                bc7decomp::color_rgba block[16];
                CHECK(bc7decomp::unpack_bc7(&blocks.blocks[(y / 4 * 8 + x / 4) * 16], block));
                std::memcpy(&pixels.rgba[(y * 32 + x) * 4], &block[y % 4 * 4 + x % 4], 4);
            }
            CHECK(quarters(pixels));
        }

        Builder b;
        b.doc["images"]   = {{{"bufferView", b.view(bytes.data(), bytes.size())}, {"mimeType", "image/ktx2"}}};
        b.doc["textures"] = {{{"extensions", {{"KHR_texture_basisu", {{"source", 0}}}}}}};
        b.doc["materials"] = {{{"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 0}}}}}}};
        b.primitive()["material"] = 0;
        b.doc["extensionsUsed"] = b.doc["extensionsRequired"] = {"KHR_texture_basisu"};
        const ImportedModel m = importModel(b.save(dir / "ktx.glb"));
        CHECK(m.notes.empty() && m.materials[0].baseColorMap == 0 && quarters(m.textures[0].image));
    }
}
