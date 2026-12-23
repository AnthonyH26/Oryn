// Importing models and textures, previews, the disk cache, and the watched asset folder.
#include "assets/AssetDatabase.h"
#include "assets/ModelImporter.h"
#include "render/MeshLibrary.h"
#include "render/TextureLibrary.h"
#include "scene/Camera.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"

#include "check.h"
#include "gltf_builder.h"

#include <nlohmann/json.hpp>

#include <array>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <thread>

namespace {

// All triangles are wound the way their normals point.
bool windingMatches(const MeshData& m) {
    for (size_t t = 0; t + 2 < m.indices.size(); t += 3) {
        const Vertex &a = m.vertices[m.indices[t]], &b = m.vertices[m.indices[t + 1]], &c = m.vertices[m.indices[t + 2]];
        const glm::vec3 g = glm::cross(b.position - a.position, c.position - a.position);
        if (glm::length(g) > 1e-9f && glm::dot(g, a.normal + b.normal + c.normal) <= 0.0f) return false;
    }
    return true;
}

bool waitFor(const std::function<bool()>& done) {
    for (int i = 0; i < 1000; ++i) {
        if (done()) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    return false;
}

}  // namespace

void testGltf() {
    const auto dir = tempDir("gltf");
    std::filesystem::remove_all(dir);  // nothing left over from an earlier run
    std::filesystem::create_directories(dir);

    // Primitives: texture coordinates are within a texture and not mirrored.
    for (int type = 0; type < static_cast<int>(PrimitiveType::Count); ++type) {
        const MeshData& m = primitiveMesh(static_cast<PrimitiveType>(type));
        CHECK(windingMatches(m));
        int wrong = 0;
        for (size_t t = 0; t < m.indices.size(); t += 3) {
            const Vertex &a = m.vertices[m.indices[t]], &b = m.vertices[m.indices[t + 1]], &c = m.vertices[m.indices[t + 2]];
            if (glm::length(glm::cross(b.position - a.position, c.position - a.position)) < 1e-9f) continue;
            const glm::vec2 u = b.uv - a.uv, v = c.uv - a.uv;
            wrong += u.x * v.y - u.y * v.x >= 0.0f;  // v points down, so counter-clockwise is negative
        }
        CHECK(wrong == 0);
    }

    // Materials, textures, node transforms.
    {
        Builder b;
        const int color = b.texture(solid(4, 2, {255, 0, 0, 255})), data = b.texture(solid(2, 2, {0, 128, 255, 255})), normal = b.texture(solid(2, 2, {128, 128, 255, 255}));
        json      m;
        m["name"]                 = "Paint";
        m["pbrMetallicRoughness"] = {{"baseColorFactor", {0.5, 1, 1, 1}}, {"metallicFactor", 0.25}, {"roughnessFactor", 0.75},
                                     {"baseColorTexture", {{"index", color}}}, {"metallicRoughnessTexture", {{"index", data}}}};
        m["normalTexture"]   = {{"index", normal}, {"scale", 0.5}};
        m["emissiveFactor"]  = {0, 0, 1};
        m["alphaMode"]       = "MASK";
        m["alphaCutoff"]     = 0.3;
        b.doc["materials"].push_back(m);
        b.primitive()["material"] = 0;
        // 4 units wide, 2 high, moved, and mirrored along x.
        b.doc["nodes"] = {{{"children", {1}}, {"translation", {10, 0, 0}}}, {{"mesh", 0}, {"scale", {-2, 1, 1}}}};
        const ImportedModel model = importModel(b.save(dir / "full.glb"));
        CHECK(near(model.originalSize, 4.0f) && near(model.halfExtents, {0.5f, 0.25f, 0.0f}));
        CHECK(model.data.indices.size() == 6 && model.data.parts.size() == 1 && windingMatches(model.data));
        CHECK(near(model.data.vertices[0].position, {0.5f, -0.25f, 0.0f}) && near(model.data.vertices[0].normal, {0, 0, 1}));
        CHECK(model.materials.size() == 1 && model.textures.size() == 3 && model.notes.empty());
        const Material& r = model.materials[0];
        CHECK(r.name == "Paint" && near(r.baseColor.x, 0.5f) && near(r.metallic, 0.25f) && near(r.roughness, 0.75f) && near(r.normalScale, 0.5f));
        CHECK(near(r.emissive, {0, 0, 1}) && r.alphaMode == AlphaMode::Mask && near(r.alphaCutoff, 0.3f));
        if (r.baseColorMap >= 0 && r.metallicRoughnessMap >= 0 && r.normalMap >= 0) {
            const ImportedTexture& t = model.textures[size_t(r.baseColorMap)];
            CHECK(t.srgb && t.image.width == 4 && t.image.height == 2 && t.image.rgba[0] == 255 && t.image.rgba[1] == 0);
            CHECK(!model.textures[size_t(r.metallicRoughnessMap)].srgb && !model.textures[size_t(r.normalMap)].srgb);
        } else {
            CHECK(!"textures are missing");
        }
    }

    // Separate files, with a name that needs escaping, and notes instead of errors for what can be left out.
    {
        Builder b;
        b.doc["images"]    = {{{"uri", "my%20texture.png"}}, {{"uri", "gone.png"}}};
        b.doc["textures"]  = {{{"source", 0}}, {{"source", 1}}};
        b.doc["materials"] = {{{"pbrMetallicRoughness", {{"baseColorTexture", {{"index", 0}}}}}, {"normalTexture", {{"index", 1}}}}};
        b.primitive()["material"] = 0;
        b.glb();
        b.doc["buffers"][0]["uri"] = "quad.bin";
        const auto png = encodePng(solid(8, 8, {0, 255, 0, 255}));
        writeFile(dir / "split/quad.gltf", b.doc.dump());
        writeFile(dir / "split/quad.bin", b.bin.data(), b.bin.size());
        writeFile(dir / "split/my texture.png", png.data(), png.size());
        const ImportedModel model = importModel(files::toUtf8(dir / "split/quad.gltf"));
        CHECK(model.data.vertices.size() == 4 && model.materials[0].baseColorMap >= 0 && model.materials[0].normalMap == -1);
        CHECK(model.sources.size() == 4 && files::fileName(model.sources[0].path) == "quad.gltf" && !model.notes.empty());
        std::filesystem::remove(dir / "split/quad.bin");
        CHECK(failure(files::toUtf8(dir / "split/quad.gltf")).find("quad.bin") != std::string::npos);
    }

    // Vertex colours, and flat normals where the file has none.
    {
        Builder       b;
        const uint8_t colors[] = {255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255, 255, 0, 0, 255};
        b.primitive()["attributes"]["COLOR_0"] = b.accessor(colors, sizeof(colors), 4, 5121, "VEC4");
        b.doc["accessors"].back()["normalized"] = true;
        b.primitive()["attributes"].erase("NORMAL");
        const ImportedModel model = importModel(b.save(dir / "colors.glb"));
        CHECK(model.data.vertices[0].color == 0xff0000ffu && near(model.data.vertices[0].normal, {0, 0, 1}) && windingMatches(model.data));
    }

    // Damaged and unsupported files are refused without crashing.
    {
        Builder    b;
        const auto good = b.glb();
        for (size_t size = 0; size < good.size(); size += 7) {
            writeFile(dir / "cut.glb", good.data(), size);
            CHECK(!failure(files::toUtf8(dir / "cut.glb")).empty());
        }
        for (size_t i = 0; i < good.size(); i += 5) {  // must not crash; may or may not be an error
            auto bad = good;
            bad[i]   = static_cast<uint8_t>(bad[i] ^ 0x15);
            writeFile(dir / "bad.glb", bad.data(), bad.size());
            failure(files::toUtf8(dir / "bad.glb"));
        }
        const uint16_t wild[] = {0, 1, 900};
        b.primitive()["indices"] = b.accessor(wild, sizeof(wild), 3, 5123, "SCALAR");
        CHECK(!failure(b.save(dir / "wild.glb")).empty());
        Builder d;
        d.doc["extensionsUsed"] = d.doc["extensionsRequired"] = {"EXT_from_the_future"};
        CHECK(failure(d.save(dir / "future.glb")).find("EXT_from_the_future") != std::string::npos);
        Builder loop;
        loop.doc["nodes"] = {{{"children", {1}}}, {{"children", {0}}, {"mesh", 0}}};
        CHECK(!failure(loop.save(dir / "loop.glb")).empty());
    }

    // OBJ with materials.
    {
        const auto png = encodePng(solid(2, 2, {9, 9, 9, 255}));
        writeFile(dir / "obj/wood tex.png", png.data(), png.size());
        writeFile(dir / "obj/m.mtl", "newmtl Wood\r\nKd 0 0 0\r\nPr 0.4\r\nPm 1\r\nmap_Kd -s 2 2 wood tex.png\r\nnewmtl Glass\r\nd 0.5\r\nKd 1 1 1\r\n");
        writeFile(dir / "obj/m.obj", "mtllib m.mtl\nv 0 0 0\nv 1 0 0\nv 1 1 0\nv 0 1 0\nvt 0 0\nvt 1 0\nvt 1 1\nusemtl Glass\nf 1/1 2/2 3/3\nusemtl Wood\nf 1/1 3/3 4\n");
        const ImportedModel m = importModel(files::toUtf8(dir / "obj/m.obj"));
        CHECK(m.materials.size() == 2 && m.data.parts.size() == 2 && m.sources.size() == 3 && m.notes.empty());
        CHECK(near(m.materials[0].roughness, 0.4f) && m.materials[0].metallic == 1.0f && m.materials[0].baseColorMap == 0 && near(m.materials[0].baseColor.x, 1.0f));
        CHECK(m.materials[1].alphaMode == AlphaMode::Blend && m.data.vertices[m.data.indices[3]].uv == glm::vec2(0, 1));  // glass comes second
        CHECK(m.data.vertices[m.data.indices[m.data.parts[0].firstIndex]].uv == glm::vec2(0, 1));
    }
}

void testAssets() {
    const auto dir = tempDir("assets");
    std::filesystem::remove_all(dir);  // nothing left over from an earlier run
    std::filesystem::create_directories(dir);
    const auto red = encodePng(solid(16, 8, {255, 0, 0, 255}));

    // Images.
    {
        const Image back = decodeImage(red.data(), red.size());
        CHECK(back.width == 16 && back.height == 8 && back.rgba == solid(16, 8, {255, 0, 0, 255}).rgba);
        const Image small = shrinkImage(solid(300, 100, {10, 20, 30, 255}), 100);
        CHECK(small.width == 100 && small.height == 33 && small.rgba[0] == 10 && small.rgba[2] == 30);
        bool threw = false;
        try { decodeImage(red.data(), 20); } catch (const std::exception&) { threw = true; }
        CHECK(threw);
    }

    // Materials of entities: defaults, scene files, missing textures.
    {
        std::filesystem::create_directories(dir / "io/tex");
        for (const char* n : {"wall_color.png", "wall_normal.png", "wall_rough.png"}) writeFile(dir / "io/tex" / n, red.data(), red.size());
        const std::string color = files::toUtf8(dir / "io/tex/wall_color.png"), normal = files::toUtf8(dir / "io/tex/wall_normal.png"), rough = files::toUtf8(dir / "io/tex/wall_rough.png");
        CHECK(guessTextureSlot(color) == TextureSlot::Color && guessTextureSlot(normal) == TextureSlot::Normal && guessTextureSlot(rough) == TextureSlot::MetallicRoughness);

        Scene       scene;
        Camera      camera;
        std::string error;
        scene.add(PrimitiveType::Cube, {0, 0, 0});
        Surface& e = *scene.find<Surface>(scene.selected);
        CHECK(assignTexture(e, TextureSlot::Color, color, error) && e.color == glm::vec3(1.0f));
        CHECK(assignTexture(e, TextureSlot::Normal, normal, error) && assignTexture(e, TextureSlot::MetallicRoughness, rough, error) && e.metallic == 1.0f);
        CHECK(!TextureLibrary::get(e.normalMap.id).srgb && TextureLibrary::get(e.colorMap.id).srgb);
        const Surface before = e;
        CHECK(!assignTexture(e, TextureSlot::Color, "no/such.png", error) && !error.empty() && e == before);
        e.color = {0.5f, 0.6f, 0.7f};
        e.roughness = 0.3f;
        e.tiling = 3.0f;

        Builder b;
        b.doc["materials"]        = {{{"name", "M"}}};
        b.primitive()["material"] = 0;
        const int id = MeshLibrary::load(b.save(dir / "io/quad.glb"), error);
        CHECK(id >= 0);
        const Surface& imported = *scene.find<Surface>(scene.addModel(id, {1, 0, 0}));
        CHECK(imported.imported && imported.color == glm::vec3(1.0f));

        const std::string file = files::toUtf8(dir / "io/a.scene");
        CHECK(saveScene(file, scene.state(), camera, error));
        const auto bytes = files::read(file);
        CHECK(std::string(bytes.begin(), bytes.end()).find("\"tex/wall_color.png\"") != std::string::npos);
        SceneState loaded;
        CHECK(loadScene(file, loaded, camera, error) && loaded.entities.size() == 2);
        for (size_t i = 0; i < loaded.entities.size(); ++i) loaded.entities[i].id = scene.id(scene.entities()[i]);  // not in the file
        CHECK(scene.matches(loaded));

        std::filesystem::rename(dir / "io/a.scene", dir / "a.scene");  // now the relative paths lead nowhere
        CHECK(loadScene(files::toUtf8(dir / "a.scene"), loaded, camera, error) && !error.empty());
        const Surface& s = *loaded.entities[0].get<Surface>();
        CHECK(s.colorMap.id == -1 && !s.colorMap.path.empty() && s.roughness == 0.3f);
    }

    // Previews: the model is visible, in its colour, on a transparent background.
    Builder quad;
    quad.doc["materials"]        = {{{"pbrMetallicRoughness", {{"baseColorTexture", {{"index", quad.texture(solid(4, 4, {0, 255, 0, 255}))}}}}}}};
    quad.primitive()["material"] = 0;
    const std::string  model = quad.save(dir / "watch/sub/green.glb");
    const PreviewCache cache(files::toUtf8(dir / "cache"));
    {
        const AssetPreview p = makePreview(model);
        const uint8_t*     c = &p.thumbnail.rgba[size_t(kThumbnailSize / 2 * kThumbnailSize + kThumbnailSize / 2) * 4];
        CHECK(p.triangles == 2 && p.materials == 1 && p.textures == 1 && near(p.size, {2, 2, 0}));
        CHECK(c[1] > 150 && c[0] < 60 && c[3] == 255 && p.thumbnail.rgba[3] == 0);

        AssetPreview q;
        CHECK(!cache.load(model, q));
        cache.save(model, p);
        CHECK(cache.load(model, q) && q.thumbnail.rgba == p.thumbnail.rgba && q.triangles == 2 && q.size == p.size);
        writeFile(files::toPath(model), "changed", 7);
        CHECK(!cache.load(model, q));
        quad.save(dir / "watch/sub/green.glb");
    }

    // The watched folder.
    writeFile(dir / "watch/red.png", red.data(), red.size());
    writeFile(dir / "watch/broken.glb", "nonsense");
    writeFile(dir / "watch/readme.txt", "not an asset");
    writeFile(dir / "watch/.hidden/x.png", red.data(), red.size());
    {
        AssetDatabase            db(files::toUtf8(dir / "watch"), files::toUtf8(dir / "cache"));
        std::vector<std::string> changed;
        auto settled = [&] {
            for (auto& c : db.update()) changed.push_back(c);
            return db.scanned() && db.pending() == 0;
        };
        CHECK(waitFor(settled));
        CHECK(db.assets().size() == 3 && changed.empty());
        const AssetInfo *green = db.find("sub/green.glb"), *broken = db.find("broken.glb"), *image = db.find(files::toUtf8(dir / "watch/red.png"));
        CHECK(green && green->state == AssetInfo::State::Ready && green->type == AssetType::Model && green->preview.triangles == 2);
        CHECK(broken && broken->state == AssetInfo::State::Failed && !broken->error.empty());
        CHECK(image && image->type == AssetType::Texture && image->preview.width == 16);

        // Models and textures in use are updated in place.
        std::string error;
        const int   mesh = MeshLibrary::load(model, error), texture = TextureLibrary::load(files::toUtf8(dir / "watch/red.png"), true, error);
        CHECK(mesh >= 0 && texture >= 0);
        const int  meshVersion = MeshLibrary::get(mesh).version;
        const auto blue        = encodePng(solid(32, 32, {0, 0, 255, 255}));
        writeFile(dir / "watch/red.png", blue.data(), blue.size());
        writeFile(dir / "watch/new.png", blue.data(), blue.size());
        quad.doc["nodes"][0]["scale"] = {3, 1, 1};
        quad.save(dir / "watch/sub/green.glb");
        std::filesystem::remove(dir / "watch/broken.glb");
        CHECK(waitFor([&] { return settled() && db.find("new.png") && !db.find("broken.glb") && changed.size() >= 3; }));
        CHECK(waitFor([&] { settled(); return db.find("red.png")->preview.width == 32 && near(db.find("sub/green.glb")->preview.size.x, 6.0f); }));
        CHECK(MeshLibrary::reload(changed, error).size() == 1 && MeshLibrary::get(mesh).version == meshVersion + 1 && near(MeshLibrary::get(mesh).originalSize, 6.0f));
        CHECK(TextureLibrary::reload(files::normalized(files::toUtf8(dir / "watch/red.png")), error) && TextureLibrary::get(texture).width == 32);

        // A broken save keeps the old model.
        writeFile(files::toPath(model), "half written");
        CHECK(MeshLibrary::reload({files::normalized(model)}, error).empty() && !error.empty() && MeshLibrary::get(mesh).data.vertices.size() == 4);

        db.setFolder(files::toUtf8(dir / "io"));
        CHECK(db.assets().empty() && waitFor(settled) && db.assets().size() == 4);
        db.setFolder(files::toUtf8(dir / "does not exist"));
        CHECK(waitFor(settled) && db.assets().empty());
    }
}
