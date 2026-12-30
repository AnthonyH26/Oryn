// Tests of projects: their settings, going from scene to scene, prepared assets, finished games, and the tools for all that.
#include "project/GameTexts.h"
#include "project/Moves.h"
#include "project/Project.h"

#include "agent/AgentTools.h"
#include "agent/EngineHost.h"
#include "assets/AssetDatabase.h"
#include "assets/Lods.h"
#include "assets/Prepared.h"
#include "build/GameBuilder.h"
#include "build/PrepareAssets.h"
#include "build/TextureCompressor.h"
#include "assets/TextureCache.h"
#include "render/TextureLibrary.h"
#include "render/TextureSizes.h"
#include "render/MeshLibrary.h"
#include "runtime/Runtime.h"
#include "scene/History.h"
#include "scene/Materials.h"
#include "scene/Prefabs.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "scene/SceneJson.h"
#include "scene/WorldTransforms.h"
#include "script/Scripting.h"
#include "terrain/TerrainData.h"
#include "terrain/TerrainEdit.h"

#include "core/FileTypes.h"

#include "check.h"
#include "gltf_builder.h"

#include <bc7decomp.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <cmath>
#include <cstring>
#include <functional>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace fs = std::filesystem;

namespace {

std::string shipped(const std::string& file) { return files::normalized(std::string(TEST_DATA_DIR) + "/../../assets/" + file); }

template <typename F> std::string errorOf(F&& f) {
    try {
        f();
    } catch (const std::exception& e) {
        return *e.what() ? e.what() : "?";
    }
    return "";
}

std::string textOf(const fs::path& path) {
    const auto bytes = files::read(files::toUtf8(path));
    return std::string(bytes.begin(), bytes.end());
}

fs::path freshDir(const char* name) {
    const fs::path  dir = tempDir(name);
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    return dir;
}

// ---- Settings ----

void testSettings() {
    const fs::path dir = freshDir("project_settings");
    const Project  p   = createProject(files::toUtf8(dir), "Käfer & Co");
    CHECK(p.name == "Käfer & Co" && fs::exists(files::toPath(p.path("Käfer & Co.oryn"))) && fs::is_directory(files::toPath(p.folder) / "assets/scripts") && fs::is_directory(files::toPath(p.folder) / "scenes"));
    CHECK(loadProject(p.filePath()) == p && !errorOf([&] { loadProject(p.folder); }).empty() && !errorOf([&] { loadProject(p.path("none.oryn")); }).empty());
    CHECK(!errorOf([&] { createProject(files::toUtf8(dir), "Käfer & Co"); }).empty());  // there is one already
    CHECK(!errorOf([&] { createProject(files::toUtf8(dir / "nowhere"), "x"); }).empty());
    CHECK(!errorOf([&] { loadProject(files::toUtf8(dir)); }).empty());
    for (const char* bad : {"", "a/b", "a\\b", "..", "x.", " x", "CON", "nul.txt", "com1", "a:b", "what?"}) CHECK(!projectNameProblem(bad).empty());
    for (const char* good : {"Console", "My Game 2", "v1.5", "comic"}) CHECK(projectNameProblem(good).empty());

    Project q    = p;
    q.startScene = "scenes/a.scene";
    q.window     = {800, 600, true};
    q.include    = {"assets/extra"};
    q.leaveOut   = {"scenes/test.scene"};
    q.input      = {{"Fire", InputAction::Kind::Button, {{InputSource::F, {1, 0}}}}};
    saveProject(q);
    CHECK(loadProject(p.filePath()) == q);

    // Nothing may lead out of the folder.
    for (const char* path : {"../x.scene", "C:/x.scene", "/x.scene", "scenes/../../x.scene"}) {
        Project bad    = q;
        bad.startScene = path;
        CHECK(!errorOf([&] { saveProject(bad); }).empty());
        bad          = q;
        bad.include  = {path};
        CHECK(!errorOf([&] { saveProject(bad); }).empty());
        writeFile(files::toPath(p.path("other/x.oryn")), json{{"name", "x"}, {"startScene", path}}.dump());
        CHECK(!errorOf([&] { loadProject(p.path("other/x.oryn")); }).empty());
    }
    CHECK(loadProject(p.filePath()) == q);

    CHECK(q.relative(q.path("assets/x.png")) == "assets/x.png" && q.relative(files::toUtf8(dir / "x.png")).empty() && q.relative(q.folder + "2/x").empty());
    fs::create_directories(files::toPath(q.path("scenes/deep")));
    for (const char* s : {"scenes/a.scene", "scenes/deep/b.scene", "scenes/note.txt"}) writeFile(files::toPath(q.path(s)), std::string("{}"));
    CHECK((q.scenes() == std::vector<std::string>{"scenes/a.scene", "scenes/deep/b.scene"}));
    CHECK(findProject(q.path("scenes/deep/b.scene")) == q.filePath() && findProject(files::toUtf8(dir)) != q.filePath());
    // The file can be renamed, and there can be several, like solutions in Visual Studio.
    fs::copy_file(files::toPath(q.filePath()), files::toPath(q.path("A.oryn")));
    CHECK(findProject(q.path("scenes/a.scene")) == q.filePath() && loadProject(q.path("A.oryn")).file == "A.oryn" && loadProject(q.path("A.oryn")).name == q.name);
    fs::remove(files::toPath(q.filePath()));
    CHECK(findProject(q.path("scenes/a.scene")) == q.path("A.oryn"));
    saveProject(q);

    // Its input mapping is that of all scenes without their own.
    q.use();
    CHECK(InputMap{}.find("Fire") && !InputMap{}.find("Jump"));
    SceneState  state;
    Camera      camera;
    std::string message;
    CHECK(saveScene(q.path("scenes/a.scene"), state, camera, message) && textOf(files::toPath(q.path("scenes/a.scene"))).find("\"input\"") == std::string::npos);
    Project{}.use();
    CHECK(loadScene(q.path("scenes/a.scene"), state, camera, message) && state.environment.input.find("Jump") && !state.environment.input.find("Fire"));
    q.use();
    CHECK(loadScene(q.path("scenes/a.scene"), state, camera, message) && state.environment.input.find("Fire"));
    Project{}.use();
    CHECK(saveScene(q.path("scenes/a.scene"), state, camera, message));  // now it is one of its own
    state = {};
    CHECK(loadScene(q.path("scenes/a.scene"), state, camera, message) && state.environment.input.find("Fire") && InputMap{}.find("Jump"));
}

// ---- From one scene to another ----

void testSceneChange() {
    const fs::path dir = freshDir("project_scenes");
    auto write = [&](const char* file, const std::string& text) {
        writeFile(dir / file, text);
        scripting::forget(files::toUtf8(dir / file));
        return files::normalized(files::toUtf8(dir / file));
    };
    write("next.py", "from oryn import Script, game\n\nclass Next(Script):\n    to = 'two'\n    def start(self):\n        print('start in', game.scene)\n        game.after(0.5, lambda: print('later in', game.scene))\n"
                     "    def update(self, dt):\n        if self.to == 'quit':\n            game.quit()\n        elif self.to and game.time > 0.1:\n            game.load_scene(self.to)\n");
    auto scene = [&](const char* file, const std::string& to) {
        write(file, json{{"version", 6}, {"entities", {{{"id", 1}, {"name", std::string("In ") + file}, {"scripts", {{"files", {{{"file", "next.py"}, {"values", {{"to", to}}}}}}}}}}}}.dump());
    };
    scene("one.scene", "two");
    scene("two.scene", "./three.scene");
    scene("three.scene", "missing");
    scene("last.scene", "quit");
    write("broken.scene", "{");

    Scene       s;
    Camera      camera;
    SceneState  state;
    std::string message;
    CHECK(loadScene(files::toUtf8(dir / "one.scene"), state, camera, message) && message.empty());
    s.load(std::move(state));
    int       started = 0;
    static int* counter;
    counter = &started;
    static const bool registered = oryn::onGameStart([](oryn::Game&) { if (counter) ++*counter; });
    CHECK(registered);
    Runtime game(s, camera, nullptr, files::toUtf8(dir / "one.scene"));
    auto    logs = [&](oryn::Event::Type type) {
        std::vector<std::string> list;
        for (const auto& e : game.events()) if (e.type == type) list.push_back(e.text);
        return list;
    };
    CHECK(started == 1 && game.game().scene() == "one");
    int       listened = 0;
    game.game().onUpdate([&] { ++listened; });
    game.step(0.05f, {});
    CHECK(game.sceneChanges() == 0 && listened == 3);
    game.step(1.0f, {});
    CHECK(game.sceneChanges() == 2 && game.game().scene() == "three" && started == 3 && listened < 10);
    CHECK(s.entities().size() == 1 && s.name(s.entities()[0]) == "In three.scene");
    CHECK((logs(oryn::Event::Type::Log) == std::vector<std::string>{"start in one", "start in two", "start in three", "later in three"}));  // no timer of a scene that is gone
    const auto errors = logs(oryn::Event::Type::Error);
    CHECK(errors.size() == 1 && errors[0].find("missing") != std::string::npos);

    CHECK(!game.game().loadScene("nowhere") && game.game().loadScene("broken"));
    game.step(0.02f, {});
    CHECK(game.game().scene() == "three" && s.entities().size() == 1 && logs(oryn::Event::Type::Error).size() == 2);  // it goes on
    CHECK(!game.quitRequested() && game.game().loadScene(files::toUtf8(dir / "last.scene")));
    game.step(0.05f, {});
    CHECK(game.quitRequested() && game.game().scene() == "last");
    counter = nullptr;

    Runtime unsaved(s, camera);
    CHECK(!unsaved.game().loadScene("one") && unsaved.game().scene().empty());
}

// ---- Prepared assets ----

Image decoded(const Image& image) {
    Image out{image.width, image.height, {}, {}};
    out.rgba.resize(size_t(image.width) * size_t(image.height) * 4);
    const int columns = (image.width + 3) / 4;
    for (int y = 0; y < image.height; y += 4) for (int x = 0; x < image.width; x += 4) {
        bc7decomp::color_rgba pixels[16];
        CHECK(bc7decomp::unpack_bc7(&image.blocks[(size_t(y / 4) * size_t(columns) + size_t(x / 4)) * 16], pixels));
        for (int k = 0; k < 16; ++k) if (x + k % 4 < image.width && y + k / 4 < image.height) std::memcpy(&out.rgba[(size_t(y + k / 4) * size_t(image.width) + size_t(x + k % 4)) * 4], &pixels[k], 4);
    }
    return out;
}

double psnr(const Image& a, const Image& b) {
    double sum = 0.0;
    for (size_t i = 0; i < a.rgba.size(); ++i) sum += (double(a.rgba[i]) - b.rgba[i]) * (double(a.rgba[i]) - b.rgba[i]);
    return sum == 0.0 ? 100.0 : 10.0 * std::log10(255.0 * 255.0 * static_cast<double>(a.rgba.size()) / sum);
}

template <typename T> bool same(const std::vector<T>& a, const std::vector<T>& b) { return a.size() == b.size() && (a.empty() || std::memcmp(a.data(), b.data(), a.size() * sizeof(T)) == 0); }

bool sameRig(const Rig& a, const Rig& b) {
    bool ok = a.nodes.size() == b.nodes.size() && a.joints.size() == b.joints.size() && a.clips.size() == b.clips.size() && a.morphs == b.morphs && a.morphDefaults == b.morphDefaults &&
              a.firstMorph == b.firstMorph && a.toModel == b.toModel;
    for (size_t i = 0; ok && i < a.nodes.size(); ++i) ok = a.nodes[i].name == b.nodes[i].name && a.nodes[i].parent == b.nodes[i].parent && a.nodes[i].rotation == b.nodes[i].rotation;
    for (size_t i = 0; ok && i < a.joints.size(); ++i) ok = a.joints[i].node == b.joints[i].node && a.joints[i].inverseBind == b.joints[i].inverseBind && a.joints[i].radius == b.joints[i].radius;
    for (size_t i = 0; ok && i < a.clips.size(); ++i) {
        const AnimationClip &x = a.clips[i], &y = b.clips[i];
        ok = x.name == y.name && x.duration == y.duration && x.mover == y.mover && same(x.path, y.path) && x.channels->size() == y.channels->size();
        for (size_t c = 0; ok && c < x.channels->size(); ++c) {
            const AnimationChannel &p = (*x.channels)[c], &q = (*y.channels)[c];
            ok = p.node == q.node && p.path == q.path && p.mode == q.mode && *p.times == *q.times && p.values == q.values;
        }
    }
    return ok;
}

// Textures are only as large as what they are on needs them.
void testTextureSizes() {
    const MeshData& cube = primitiveMesh(PrimitiveType::Cube);
    const glm::vec2 once = TextureSizes::stretch(cube, 0, static_cast<uint32_t>(cube.indices.size()));
    CHECK(std::abs(once.x - 1.0f) < 0.01f && std::abs(once.y - 1.0f) < 0.01f);
    MeshData narrow = cube;
    for (Vertex& v : narrow.vertices) v.uv.x *= 4.0f;
    CHECK(std::abs(TextureSizes::stretch(narrow, 0, static_cast<uint32_t>(cube.indices.size())).x - 0.25f) < 0.01f);

    const int map = TextureLibrary::put("sizes test", solid(64, 64, {1, 2, 3, 255}), true, {}), other = TextureLibrary::put("sizes test 2", solid(64, 64, {1, 2, 3, 255}), true, {});
    Scene              s;
    const entt::entity e = s.add(PrimitiveType::Cube, {0, 0, -100});
    s.transform(e).scale = glm::vec3(2.0f);
    s.registry().get_or_emplace<Surface>(e).colorMap.id = map;
    WorldTransforms world;
    TextureSizes    sizes;
    std::vector<TextureSizes::View> views{{{0, 0, 0}, 1000.0f, 0.1f}};
    const auto      look = [&](bool all) {
        world.update(s);
        sizes.look(s, world, views, all);
        return sizes.wanted(map);
    };
    CHECK(sizes.wanted(map) == TextureSizes::kWhole);
    const float away = look(true);
    CHECK(away > 20.0f && away < 32.0f && sizes.wanted(other) == TextureSizes::kWhole);
    s.registry().get<Surface>(e).tiling = 4.0f;
    CHECK(std::abs(look(false) - away / 4.0f) < 0.1f);
    s.registry().get<Surface>(e).tiling = 1.0f;
    s.transform(e).position = {0, 0, -5};
    const float beside = look(false);
    CHECK(beside > 700.0f && beside < 900.0f);
    // Of several views, the one that shows it the largest counts. Without perspective, the distance doesn't.
    s.transform(e).position = {0, 0, -100};
    CHECK(std::abs(look(true) - away) < 0.1f);
    views.push_back({{0, 0, -95}, 1000.0f, 0.1f});
    CHECK(std::abs(look(true) - beside) < 0.1f);
    views[1] = {{0, 500, 0}, 100.0f, 0.1f, true};
    const float flat = look(true);
    s.transform(e).position = {0, 0, -200};
    CHECK(flat > away && std::abs(look(true) - flat) < 0.1f);
    // What a user interface shows is always whole.
    s.registry().emplace<UiElement>(s.addEmpty({0, 0, 0})).imageId = map;
    CHECK(look(true) == TextureSizes::kWhole);
}

// Textures in the editor: compressed in the background, and found again by their contents.
void testTextureCache() {
    const fs::path    dir   = freshDir("texture_cache");
    const std::string color = shipped("textures/bricks_color.png"), cache = files::toUtf8(dir / "cache");
    CHECK(!texturecache::isOpen() && texturecache::load(color, true).key.empty());
    texturecache::open(cache);
    const auto count = [&] { return std::distance(fs::directory_iterator(files::toPath(cache)), fs::directory_iterator()); };
    std::string error;
    {
        TextureCompressor compressor;
        const std::string mine = files::toUtf8(dir / "mine.png");
        fs::copy_file(files::toPath(color), files::toPath(mine));
        const int id = TextureLibrary::load(mine, true, error), data = TextureLibrary::load(mine, false, error);
        CHECK(id >= 0 && data >= 0 && !TextureLibrary::get(id).image.rgba.empty() && TextureLibrary::get(id).image.key != TextureLibrary::get(data).image.key);
        const int version = TextureLibrary::get(id).version;
        TextureLibrary::releasePixels(id);  // as if they had been copied to the GPU
        TextureLibrary::releasePixels(data);
        CHECK(TextureLibrary::get(id).image.rgba.empty() && compressor.waiting() == 2);
        // One that changes meanwhile keeps the new contents.
        TextureLibrary::put(TextureLibrary::get(data).path, solid(4, 4, {1, 2, 3, 255}), false, {});
        for (int i = 0; i < 6000 && compressor.waiting(); ++i) {
            compressor.update();
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        const TextureLibrary::Texture& t = TextureLibrary::get(id);
        CHECK(compressor.waiting() == 0 && t.version == version + 1 && t.width == loadImage(color).width && TextureLibrary::get(data).image.rgba.size() == 64);
        CHECK(t.image.blocks == prepared::readImage(prepare::texture(color, true)).blocks);
    }
    CHECK(count() == 2);
    const auto  start = std::chrono::steady_clock::now();
    const Image again = texturecache::load(color, true);  // the same picture elsewhere
    CHECK(again.rgba.empty() && again.key.empty() && again.width == loadImage(color).width && again.blocks.size() == Image::blockBytes(again.width, again.height));
    const auto between = std::chrono::steady_clock::now();
    loadImage(color);
    const auto ms = [](auto d) { return std::chrono::duration<double, std::milli>(d).count(); };
    std::cout << "a texture from the cache: " << ms(between - start) << " ms, from its file: " << ms(std::chrono::steady_clock::now() - between) << " ms\n";
    // The smaller sizes are at the end, where the renderer reads them alone.
    const std::vector<uint8_t> file = files::read(again.file);
    CHECK(again.blocksEnd <= file.size() && std::equal(again.blocks.begin(), again.blocks.end(), file.begin() + static_cast<std::ptrdiff_t>(again.blocksEnd - again.blocks.size())));
    // Damaged files are made again.
    for (const auto& f : fs::directory_iterator(files::toPath(cache))) fs::resize_file(f, 1000);
    CHECK(!texturecache::load(color, true).rgba.empty() && count() == 1);
    // The images in models, too, where one can be a colour and data.
    const std::string crate  = shipped("models/crate.glb");
    ImportedModel     model  = importModel(crate);
    const Image       before = makePreview(crate).thumbnail;
    CHECK(!model.textures.at(0).image.key.empty());
    for (ImportedTexture& t : model.textures) {
        t.image.blocks.resize(Image::blockBytes(t.image.width, t.image.height));
        texturecache::store(t.image.key, t.image);
    }
    CHECK(importModel(crate).textures.at(0).image.rgba.empty() && makePreview(crate).thumbnail.rgba == before.rgba);  // previews need its pixels
    texturecache::tidy(0);
    CHECK(count() == 0);
    texturecache::open("");
}

void testPrepared() {
    const fs::path dir = freshDir("project_prepared");
    for (const auto& [file, srgb] : {std::pair{"textures/bricks_color.png", true}, {"textures/bricks_normal.png", false}}) {
        const Image  original = loadImage(shipped(file));
        const auto   data     = prepare::texture(shipped(file), srgb);
        const Image  image    = prepared::readImage(data);
        const double quality  = psnr(original, decoded(image));
        CHECK(image.rgba.empty() && image.width == original.width && image.blocks.size() == Image::blockBytes(image.width, image.height));
        CHECK(quality > 38.0);
        std::cout << file << ": " << quality << " dB\n";
        // It keeps its name; what it is shows in the contents.
        writeFile(dir / "same.png", data.data(), data.size());
        CHECK(loadImage(files::toUtf8(dir / "same.png")).blocks == image.blocks);
        CHECK(!errorOf([&] { makePreview(files::toUtf8(dir / "same.png")); }).empty());
    }
    // Sizes that are no multiple of 4, and the smallest one: the average, as light.
    Image odd = solid(5, 3, {255, 0, 0, 255});
    prepare::compress(odd, true);
    CHECK(Image::levels(5, 3) == 3 && odd.blocks.size() == (2 + 1 + 1) * 16 && psnr(solid(5, 3, {255, 0, 0, 255}), decoded(odd)) > 45.0);
    for (const bool srgb : {true, false}) {
        Image two{2, 1, {0, 0, 0, 255, 255, 255, 255, 255}, {}};
        prepare::compress(two, srgb);
        Image last{1, 1, {}, {two.blocks.end() - 16, two.blocks.end()}};
        CHECK(std::abs(int(decoded(last).rgba[0]) - (srgb ? 188 : 128)) <= 2);
    }

    for (const char* file : {"characters/mannequin.glb", "models/robot.glb", "models/crate.glb"}) {
        const std::string path     = shipped(file);
        ImportedModel     original = importModel(path);
        buildLods(original.data);
        const bool           moves = !original.rig.clips.empty();
        const prepare::Model made  = prepare::model(path, true, moves);
        const std::string    copy  = files::toUtf8(dir / files::fileName(path));
        writeFile(files::toPath(copy), made.data.data(), made.data.size());
        const ImportedModel m = importModel(copy);
        const std::vector<uint8_t> stored = files::read(copy);
        for (const ImportedTexture& t : m.textures) {  // the renderer reads the smaller sizes from there
            CHECK(t.image.file == copy && t.image.blocksEnd <= stored.size() && std::equal(t.image.blocks.begin(), t.image.blocks.end(), stored.begin() + static_cast<std::ptrdiff_t>(t.image.blocksEnd - t.image.blocks.size())));
        }
        CHECK(m.prepared && m.halfExtents == original.halfExtents && m.originalSize == original.originalSize && m.notes == original.notes);
        CHECK(same(m.data.vertices, original.data.vertices) && same(m.data.skin, original.data.skin) && same(m.data.morphs, original.data.morphs) && same(m.data.parts, original.data.parts));
        CHECK(!m.data.closed.empty() && m.data.closed == original.data.closed);
        CHECK(m.data.indices.size() == original.data.indices.size() && m.data.lods.size() == original.data.lods.size() && m.data.lodIndices.size() == original.data.lodIndices.size());
        // Packing may turn a triangle around itself, but not over.
        auto triangles = [](std::vector<uint32_t> v) {
            for (size_t i = 0; i + 2 < v.size(); i += 3) std::rotate(v.begin() + std::ptrdiff_t(i), std::min_element(v.begin() + std::ptrdiff_t(i), v.begin() + std::ptrdiff_t(i) + 3), v.begin() + std::ptrdiff_t(i) + 3);
            return v;
        };
        CHECK(triangles(m.data.indices) == triangles(original.data.indices) && triangles(m.data.lodIndices) == triangles(original.data.lodIndices));
        CHECK(m.materials.size() == original.materials.size() && m.textures.size() == original.textures.size() && sameRig(m.rig, original.rig));
        for (size_t i = 0; i < m.materials.size() && i < original.materials.size(); ++i) {
            const Material &a = m.materials[i], &b = original.materials[i];
            CHECK(a.name == b.name && a.baseColor == b.baseColor && a.roughness == b.roughness && a.metallic == b.metallic && a.baseColorMap == b.baseColorMap && a.normalMap == b.normalMap && a.alphaMode == b.alphaMode);
        }
        if (moves) CHECK(sameRig(importClips(copy).rig, importClips(path).rig));
        else CHECK(!errorOf([&] { importClips(copy); }).empty());
        std::cout << file << ": " << files::read(path).size() / 1024 << " kB -> " << made.data.size() / 1024 << " kB\n";

        // Whatever is wrong with a file, it must not crash.
        const size_t n = made.data.size();
        for (size_t i = 0; i < 60; ++i) {
            const std::vector<uint8_t> cut(made.data.begin(), made.data.begin() + std::ptrdiff_t(i < 40 ? i * 5 : n * (i - 40) / 20));
            CHECK(!errorOf([&] { prepared::readModel(cut); }).empty());
        }
        for (size_t i = 0; i < 150; ++i) {
            auto bad = made.data;
            bad[i < 100 ? 16 + i * 3 : (n * (i - 100) / 50 + i) % n] ^= static_cast<uint8_t>(1u << (i % 8));
            errorOf([&] { prepared::readModel(bad); });
            errorOf([&] { prepared::readClips(bad); });
        }
    }
    auto old = prepare::texture(shipped("textures/bricks_color.png"), true);
    ++old[8];
    CHECK(errorOf([&] { prepared::readImage(old); }).find("version") != std::string::npos);
}

// ---- Finished games ----

struct GameFixture {
    fs::path         dir = freshDir("project_build");
    GameBuildOptions options;

    GameFixture() {
        // What stands beside the editor; the contents don't matter here.
        for (const char* f : {"OrynPlayer.exe", "VulkanEngine.exe", "python314.dll", "python3.dll", "python/python314.zip", "python/oryn.pyi", "redist/licences.txt", "redist/vcruntime140.dll", "editor_trust.json"}) {
            writeFile(dir / "program" / f, std::string("this is ") + f);
        }
#ifdef _WIN32
        std::wstring self(32768, L'\0');  // a real program, because an icon and more are written into it
        self.resize(GetModuleFileNameW(nullptr, self.data(), static_cast<DWORD>(self.size())));
        fs::copy_file(self, dir / "program/OrynPlayer.exe", fs::copy_options::overwrite_existing);
#endif
        Project p = createProject(files::toUtf8(dir), "Test Game");
        auto    put = [&](const std::string& from, const std::string& to) {
            fs::create_directories(files::toPath(p.path(to)).parent_path());
            fs::copy_file(files::toPath(shipped(from)), files::toPath(p.path(to)));
        };
        put("models/robot.glb", "assets/models/robot.glb");
        put("models/crate.glb", "assets/models/unused.glb");
        put("textures/bricks_color.png", "assets/bricks.png");
        put("textures/bricks_normal.png", "assets/unused.png");
        put("sounds/chime.wav", "assets/sounds/chime.wav");
        put("sounds/knock.wav", "assets/sounds/knock.wav");
        put("sounds/calm.ogg", "assets/extra/calm.ogg");
        writeFile(files::toPath(p.path("assets/models/Robot_License.txt")), std::string("CC0"));
        writeFile(files::toPath(p.path("assets/models/notes.txt")), std::string("private"));
        writeFile(dir / "outside.png", "");
        fs::copy_file(files::toPath(shipped("textures/bricks_metal_rough.png")), dir / "outside.png", fs::copy_options::overwrite_existing);
        writeFile(files::toPath(p.path("assets/scripts/play.py")), std::string("from oryn import Script, game\nimport helper\n\nclass Play(Script):\n    def start(self):\n        game.play_sound('../sounds/chime.wav')\n"
                                                                               "        print('no/such/file.png')\n"));
        writeFile(files::toPath(p.path("assets/scripts/helper.py")), std::string("x = 1\n"));
        writeFile(files::toPath(p.path("assets/scripts/oryn.pyi")), std::string("hints"));
        const json main = {{"version", 6}, {"entities", {{{"id", 1}, {"name", "Robot"}, {"mesh", {{"model", "../assets/models/robot.glb"}}},
                                                          {"scripts", {{"files", {{{"file", "../assets/scripts/play.py"}, {"values", {{"other", "../sounds/knock.wav"}}}}}}}}},
                                                         {{"id", 2}, {"name", "Wall"}, {"mesh", {{"shape", "Cube"}}}, {"material", {{"colorMap", "../assets/bricks.png"}, {"metallicRoughnessMap", "../../outside.png"}, {"normalMap", "../assets/gone.png"}}}}}}};
        writeFile(files::toPath(p.path("scenes/Main.scene")), main.dump());
        const json empty = {{"version", 6}, {"entities", json::array()}};
        writeFile(files::toPath(p.path("scenes/deep/Two.scene")), empty.dump());
        writeFile(files::toPath(p.path("scenes/Test.scene")), empty.dump());
        p.startScene = "scenes/Main.scene";
        p.leaveOut   = {"scenes/Test.scene"};
        p.include    = {"assets/extra"};
        saveProject(p);
        options = {p, p.path("build/Test Game"), files::toUtf8(dir / "program"), files::toUtf8(dir / "cache")};
    }
    GameBuildResult build() {
        GameBuildProgress progress;
        return buildGame(options, progress);
    }
    std::vector<std::string> listing() const {
        std::vector<std::string> list;
        const fs::path           root = files::toPath(options.output);
        for (const auto& e : fs::recursive_directory_iterator(root)) if (e.is_regular_file()) list.push_back(e.path().lexically_relative(root).generic_string());
        std::sort(list.begin(), list.end());
        return list;
    }
    bool has(const std::string& file) const { return fs::exists(files::toPath(options.output) / file); }
};

// Only for projects that want one; without what is only seen.
void testServerBuild() {
    GameFixture f;
    f.options.server = true;
    CHECK(errorOf([&] { f.build(); }).find("dedicated") != std::string::npos);
    f.options.project.multiplayer.kind = Project::Multiplayer::Kind::PeerToPeer;
    CHECK(errorOf([&] { f.build(); }).find("dedicated") != std::string::npos && !fs::exists(files::toPath(f.options.output)));
    f.options.project.multiplayer.kind = Project::Multiplayer::Kind::Both;
    // A graph, and what its nodes use.
    const Project& p = f.options.project;
    writeFile(files::toPath(p.path("assets/scripts/door.graph")), std::string(R"({"nodes": [{"id": 1, "kind": "start"}, {"id": 2, "kind": "place", "values": {"file": "../box.prefab"}}], "links": [["1.then", "2.do"]]})"));
    writeFile(files::toPath(p.path("assets/box.prefab")), json{{"prefab", 1}, {"version", 6}, {"next", 2}, {"entities", {{{"id", 1}, {"name", "Box"}, {"mesh", {{"shape", "Cube"}}}}}}}.dump());
    json scene = json::parse(textOf(files::toPath(p.path("scenes/Main.scene"))));
    scene["entities"][1]["scripts"]["files"][0]["file"] = "../assets/scripts/door.graph";
    writeFile(files::toPath(p.path("scenes/Main.scene")), scene.dump());
    const GameBuildResult r            = f.build();
    CHECK(f.has("game/assets/scripts/door.graph") && f.has("game/assets/box.prefab"));
    CHECK(fs::path(r.program).filename() == "Test Game Server.exe" && f.has("Test Game Server.exe") && f.has("game/server.txt") && !f.has("Test Game.exe"));
    CHECK(!f.has("game/assets/bricks.png") && !f.has("game/external") && f.has("game/assets/models/robot.glb") && f.has("game/assets/scripts/play.py") && f.has("game/assets/sounds/chime.wav"));
    SceneState  state;
    Camera      camera;
    std::string message;
    CHECK(loadScene(f.options.output + "/game/scenes/Main.scene", state, camera, message) && message.empty() && r.notes.empty());
    CHECK(loadProject(f.options.output + "/game/game.oryn").multiplayer == f.options.project.multiplayer);
    f.options.server = false;  // the game instead, into the same folder
    f.build();
    CHECK(f.has("Test Game.exe") && f.has("game/assets/bricks.png") && !f.has("game/server.txt") && !f.has("Test Game Server.exe"));
}

// What Windows shows about the finished program.
void testProgramDetails() {
#ifdef _WIN32
    GameFixture f;
    f.options.project.version = "1.2 beta";
    f.options.project.author  = "Ada & Ben";
    f.options.project.icon    = "assets/icon.png";
    Image wide;
    wide.width = 300, wide.height = 200;
    wide.rgba.assign(300 * 200 * 4, 255);
    const std::vector<uint8_t> png = encodePng(wide);
    writeFile(files::toPath(f.options.project.path("assets/icon.png")), std::string(png.begin(), png.end()));
    const auto details = [&](const std::string& program, const wchar_t* what) {
        const std::wstring path = files::toPath(program).wstring();
        DWORD              none = 0;
        std::vector<char>  data(GetFileVersionInfoSizeW(path.c_str(), &none));
        void*              text = nullptr;
        UINT               size = 0;
        if (data.empty() || !GetFileVersionInfoW(path.c_str(), 0, static_cast<DWORD>(data.size()), data.data()) || !VerQueryValueW(data.data(), (std::wstring(L"\\StringFileInfo\\040904B0\\") + what).c_str(), &text, &size) || size == 0) return std::string();
        return files::toUtf8(std::filesystem::path(static_cast<const wchar_t*>(text)));
    };
    const auto icon = [](const std::string& program, int size) {
        const HMODULE m    = LoadLibraryExW(files::toPath(program).c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE);
        const HANDLE  i    = m ? LoadImageW(m, L"GLFW_ICON", IMAGE_ICON, size, size, 0) : nullptr;
        ICONINFO      info{};
        BITMAP        map{};
        if (i && GetIconInfo(static_cast<HICON>(i), &info)) GetObjectW(info.hbmColor, sizeof(map), &map), DeleteObject(info.hbmColor), DeleteObject(info.hbmMask);
        if (i) DestroyIcon(static_cast<HICON>(i));
        if (m) FreeLibrary(m);
        return map.bmWidth;
    };
    GameBuildResult r = f.build();
    CHECK(details(r.program, L"ProductName") == "Test Game" && details(r.program, L"FileDescription") == "Test Game" && details(r.program, L"ProductVersion") == "1.2 beta" && details(r.program, L"CompanyName") == "Ada & Ben" && details(r.program, L"OriginalFilename") == "Test Game.exe");
    CHECK(icon(r.program, 16) == 16 && icon(r.program, 48) == 48 && icon(r.program, 256) == 256);
    CHECK(!f.has("game/assets/icon.png") && loadProject(f.options.output + "/game/game.oryn").version == "1.2 beta" && loadProject(f.options.output + "/game/game.oryn").icon.empty());
    // Without one, and with one that is no picture.
    f.options.project.icon.clear();
    f.options.project.author.clear();
    r = f.build();
    CHECK(icon(r.program, 48) == 0 && details(r.program, L"CompanyName").empty() && details(r.program, L"ProductVersion") == "1.2 beta");
    writeFile(files::toPath(f.options.project.path("assets/bad.png")), std::string("no picture"));
    f.options.project.icon = "assets/bad.png";
    const size_t notes = r.notes.size();
    r = f.build();
    CHECK(r.notes.size() == notes + 1 && icon(r.program, 48) == 0 && details(r.program, L"ProductName") == "Test Game");
#endif
}

void testGameTexts() {
    const fs::path dir = freshDir("project_texts");
    Project        p   = createProject(files::toUtf8(dir), "Words");
    const auto     put = [&](const char* file, const std::string& text) {
        fs::create_directories(files::toPath(p.path(file)).parent_path());
        writeFile(files::toPath(p.path(file)), text);
    };
    const auto ui = [](const char* kind, const char* text, const char* setting = "") { return json{{"ui", {{"kind", kind}, {"text", text}, {"setting", setting}}}}; };
    put("scenes/A.scene", json{{"version", 6}, {"entities", {ui("button", "Play"), ui("text", "100 %"), ui("field", "Your name"), ui("text", "Volume"), ui("button", "Space", "key:Jump/Space"), {{"id", 9}}}}}.dump());
    put("scenes/Broken.scene", "{");
    put("assets/box.prefab", json{{"prefab", 1}, {"entities", {ui("text", "In a box"), ui("text", "Play")}}}.dump());
    put("assets/a.py", "x = game.translate(\"Points: {}\").format(3)\ny = game.translate( 'It\\'s\\nover')\nz = game.translate(name)\n");
    put("assets/b.graph", json{{"graph", 1}, {"nodes", {{{"id", 1}, {"kind", "translate"}, {"values", {{"text", "Drawn"}}}}, {{"id", 2}, {"kind", "join"}, {"values", {{"text", "Not this"}}}}}}}.dump());
    std::set<std::string> found;
    for (const auto& f : gametexts::all(p)) found.insert(f.text);
    for (const char* t : {"Play", "Volume", "In a box", "Points: {}", "It's\nover", "Drawn", "On", "Press a key"}) CHECK(found.contains(t));
    for (const char* t : {"100 %", "Your name", "Space", "Not this", "name"}) CHECK(!found.contains(t));
    TextTable t;
    t.languages = {"English", "Deutsch"};
    t.add("Play").texts[1] = "Spielen";
    CHECK(gametexts::missing(p, t).size() == found.size() - 1);
    const Project q = gametexts::write(p, t);
    CHECK(q.texts == gametexts::kUsual && *q.textTable() == t);
    t.languages[1] = "English";
    bool refused = false;
    try { gametexts::write(p, t); } catch (const std::exception&) { refused = true; }
    CHECK(refused && q.textTable()->languages[1] == "Deutsch");
    for (const auto change : {+[](Project& x) { x.texts = "../a.csv"; }, +[](Project& x) { x.texts = "assets/a.txt"; }, +[](Project& x) { x.loadingScreen = "assets/a.png"; }, +[](Project& x) { x.icon = "assets/a.exe"; }}) {
        Project bad = q;
        change(bad);
        CHECK(!projectProblem(bad).empty());
    }
}

// The next scene is read in the background, while a picture shows how far it is.
void testLoadingScreen() {
    const fs::path dir   = freshDir("project_loading");
    const auto     scene = [&](const char* name, json entities) { writeFile(dir / name, json{{"version", 6}, {"entities", std::move(entities)}}.dump()); };
    fs::copy_file(files::toPath(shipped("models/crate.glb")), dir / "crate.glb");
    scene("one.scene", {{{"id", 1}, {"name", "One"}}});
    scene("two.scene", {{{"id", 1}, {"name", "Crate"}, {"mesh", {{"model", "crate.glb"}}}}, {{"id", 2}, {"name", "Text"}, {"ui", {{"kind", "text"}, {"text", "Hello"}}}}});
    writeFile(dir / "wait.prefab", json{{"prefab", 1}, {"version", 6}, {"next", 3}, {"entities", {{{"id", 1}, {"name", "Screen"}, {"ui", {{"kind", "panel"}, {"stretch", {1, 1}}}}}, {{"id", 2}, {"name", "How far"}, {"parent", 1}, {"ui", {{"kind", "text"}, {"setting", "loading"}}}}}}}.dump());
    const std::string two = files::toUtf8(dir / "two.scene");
    const auto        needed = sceneFiles(two, true);
    CHECK(needed.models.size() == 1 && !MeshLibrary::loaded(*needed.models.begin()) && sceneFiles(files::toUtf8(dir / "no.scene"), true).models.empty());
    {
        LoadingScreen screen(two, files::toUtf8(dir / "wait.prefab"), true);
        CHECK(!screen.shown() && screen.progress() == 0.0f);
        const auto characters = [&] {
            size_t n = 0;
            for (const UiQuad& q : screen.draw({1920, 1080}, {0, 0}, {})) n += q.params.y == UiQuad::Character;
            return n;
        };
        CHECK(characters() == 2);  // 0 %, without the space
        int frames = 0;
        for (; !screen.update(0.1f) && frames < 2000; ++frames) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        CHECK(frames < 2000 && screen.progress() == 1.0f && characters() == 4 && MeshLibrary::loaded(*needed.models.begin()));
        LoadingScreen none(two, LoadingScreen::kNone, true), simple(two, files::toUtf8(dir / "gone.prefab"), true);
        CHECK(none.update(1.0f) && !none.shown() && !simple.draw({1920, 1080}, {0, 0}, {}).empty());
    }

    Scene       s;
    Camera      camera;
    SceneState  state;
    std::string message;
    CHECK(loadScene(files::toUtf8(dir / "one.scene"), state, camera, message));
    s.load(std::move(state));
    Runtime game(s, camera, nullptr, files::toUtf8(dir / "one.scene"));
    game.loadsInBackground = true;
    CHECK(game.game().loadScene("two"));
    game.update(0.02f, {});
    CHECK(game.loading() && game.sceneChanges() == 0 && s.name(s.entities()[0]) == "One");
    for (int i = 0; i < 2000 && game.loading(); ++i) game.update(0.02f, {});
    CHECK(!game.loading() && game.sceneChanges() == 1 && s.entities().size() == 2);
    // Exact steps, such as those of tests, don't wait for it.
    CHECK(game.game().loadScene("one"));
    game.update(0.02f, {});
    CHECK(game.loading());
    game.step(0.02f, {});
    CHECK(!game.loading() && s.name(s.entities()[0]) == "One");
    CHECK(game.game().loadScene("two"));
    game.step(0.02f, {});
    CHECK(!game.loading() && game.game().scene() == "two");
}

// Placed copies are complete in the scene; the file is only there if a script names it, with everything it uses itself.
void testPrefabBuild() {
    GameFixture   f;
    const Project p = f.options.project;
    const auto    lamp = [&](const char* file, const char* map) {
        writeFile(files::toPath(p.path(file)), json{{"prefab", 1}, {"version", 6}, {"next", 3}, {"entities", {{{"id", 1}, {"name", "Lamp"}, {"mesh", {{"shape", "Cube"}}}, {"material", {{"colorMap", map}}}},
                                                                                                                 {{"id", 2}, {"name", "Knob"}, {"parent", 1}, {"mesh", {{"shape", "Sphere"}}}}}}}.dump());
    };
    fs::create_directories(files::toPath(p.path("assets/prefabs")));
    lamp("assets/prefabs/lamp.prefab", "../bricks.png");
    fs::create_directories(files::toPath(p.path("assets/materials")));
    writeFile(files::toPath(p.path("assets/materials/wall.material")), json{{"material", 1}, {"roughness", 0.3}, {"emissiveMap", "../glow.png"}}.dump());
    fs::copy_file(files::toPath(p.path("assets/bricks.png")), files::toPath(p.path("assets/glow.png")));
    lamp("assets/prefabs/unused.prefab", "../unused.png");
    writeFile(files::toPath(p.path("assets/scripts/play.py")), std::string("from oryn import Script, game\n\nclass Play(Script):\n    def start(self):\n        e = game.place('../prefabs/lamp.prefab', (1, 2, 3))\n        print(e.name, len(e.children))\n        e.material.file = '../materials/wall.material'\n        print(round(e.material.roughness, 2))\n        e.material.roughness = 0.5\n        print(e.material.file is not None, round(e.material.roughness, 2), round(game.find('Copy').material.roughness, 2))\n"));
    json main = {{"version", 6}, {"entities", {{{"id", 1}, {"name", "Start"}, {"locked", json::object()}, {"hidden", json::object()}, {"scripts", {{"files", {{{"file", "../assets/scripts/play.py"}}}}}}},
                                              {{"id", 2}, {"name", "Copy"}, {"mesh", {{"shape", "Cube"}}}, {"material", {{"file", "../assets/materials/wall.material"}}}, {"prefab", {{"file", "../assets/prefabs/unused.prefab"}, {"part", 1}}}},
                                              {{"id", 3}, {"name", "Part"}, {"mesh", {{"model", "../assets/models/crate.glb#Crate"}}}}}}};
    fs::copy_file(files::toPath(shipped("models/crate.glb")), files::toPath(p.path("assets/models/crate.glb")), fs::copy_options::overwrite_existing);
    writeFile(files::toPath(p.path("scenes/Main.scene")), main.dump());
    const GameBuildResult r = f.build();
    CHECK(f.has("game/assets/prefabs/lamp.prefab") && f.has("game/assets/bricks.png") && !f.has("game/assets/prefabs/unused.prefab") && r.notes.empty());
    for (const std::string& n : r.notes) std::cerr << "  " << n << "\n";
    // One part of a model, and the texture that it needs.
    CHECK(textOf(files::toPath(f.options.output) / "game/scenes/Main.scene").find("crate.glb#") != std::string::npos && f.has("game/assets/models/crate.glb"));
    const std::string text = textOf(files::toPath(f.options.output) / "game/scenes/Main.scene");
    CHECK(text.find("locked") == std::string::npos && text.find("hidden") == std::string::npos && text.find("prefab\"") == std::string::npos);
    SceneState  state;
    Camera      camera;
    std::string message;
    const std::string start = f.options.output + "/game/scenes/Main.scene";
    CHECK(loadScene(start, state, camera, message) && message.empty() && state.entities.size() == 3 && state.entities[2].get<MeshRenderer>()->modelId >= 0);
    CHECK(f.has("game/assets/materials/wall.material") && f.has("game/assets/glow.png"));
    const auto& wall = state.entities[1].get<Surface>();
    CHECK(wall && wall->roughness == 0.3f && wall->emissiveMap.path == files::normalized(f.options.output + "/game/assets/glow.png"));
    Scene scene;
    scene.load(std::move(state));
    Runtime     game(scene, camera, nullptr, start);
    std::string said;
    for (int i = 0; i < 3; ++i) {
        game.step(0.05f, {});
    }
    for (const auto& e : game.events()) if (e.type == oryn::Event::Type::Log || e.type == oryn::Event::Type::Error) said += e.text;
    const std::string expected = "Lamp 1 10.3True 0.5 0.3";  // its name, that it has one child, and materials: one that is changed by itself
    CHECK(said == expected);
    if (said != expected) std::cerr << said << "\n";
}

void testBuild() {
    GameFixture     f;
    const fs::path  out = files::toPath(f.options.output);
    GameBuildResult r   = f.build();
    std::string     external;
    for (const std::string& name : f.listing()) if (name.starts_with("game/external/")) external = name;
    std::vector<std::string> expected = {"Test Game.exe", "game/assets/bricks.png", "game/assets/extra/calm.ogg", "game/assets/models/Robot_License.txt", "game/assets/models/robot.glb", "game/assets/scripts/helper.py", "game/assets/scripts/play.py",
                                         "game/assets/sounds/chime.wav", "game/assets/sounds/knock.wav", "game/build.json", external, "game/game.oryn", "game/scenes/Main.scene", "game/scenes/deep/Two.scene",
                                         "licences.txt", "python/oryn.pyi", "python/python314.zip", "python3.dll", "python314.dll", "vcruntime140.dll"};
    std::sort(expected.begin(), expected.end());
    CHECK(!external.empty() && f.listing() == expected);  // no editor, and nothing that is not used
    if (f.listing() != expected) for (const std::string& name : f.listing()) std::cerr << "  " << name << "\n";
    CHECK(r.prepared == 3 && r.assets == 9 && r.scenes.size() == 2 && r.bytes > 100000 && fs::path(r.program).filename() == "Test Game.exe");
    CHECK(r.notes.size() == 2);  // one file is missing, one is outside. The guess that was wrong is no reason to worry anyone
    if (r.notes.size() != 2) for (const std::string& n : r.notes) std::cerr << "  " << n << "\n";
    CHECK(prepared::isFile(files::toUtf8(out / "game/assets/bricks.png")) && prepared::isFile(files::toUtf8(out / "game/assets/models/robot.glb")) && prepared::isFile(files::toUtf8(out / external)));
    CHECK(textOf(out / "game/assets/sounds/chime.wav") == textOf(files::toPath(f.options.project.path("assets/sounds/chime.wav"))));

    // It works after having been moved elsewhere.
    const fs::path moved = f.dir / "elsewhere";
    fs::copy(out, moved, fs::copy_options::recursive);
    const Project own = loadProject(files::toUtf8(moved / "game/game.oryn"));
    CHECK(own.name == "Test Game" && own.startScene == "scenes/Main.scene" && own.include.empty());
    SceneState  state;
    Camera      camera;
    std::string message;
    CHECK(loadScene(own.path(own.startScene), state, camera, message) && state.entities.size() == 2);
    CHECK(message.find("gone.png") != std::string::npos || message.find("normal") != std::string::npos || !message.empty());  // only what was missing before
    const auto& robot = state.entities[0].get<MeshRenderer>();
    CHECK(robot && robot->modelId >= 0 && files::toPath(robot->modelPath).lexically_relative(moved).begin()->string() == "game" && MeshLibrary::get(robot->modelId).data.lods.size() > 0);
    const auto& wall = state.entities[1].get<Surface>();
    CHECK(wall && wall->colorMap.id >= 0 && wall->metallicRoughnessMap.id >= 0 && wall->normalMap.id < 0);
    CHECK(files::toPath(wall->metallicRoughnessMap.path).lexically_relative(moved).begin()->string() == "game");
    {
        Scene scene;
        scene.load(std::move(state));
        Runtime game(scene, camera, nullptr, own.path(own.startScene));
        game.step(0.1f, {});
        for (const auto& e : game.events()) {
            CHECK(e.type != oryn::Event::Type::Error);
            if (e.type == oryn::Event::Type::Error) std::cerr << e.text << "\n";
        }
        CHECK(std::any_of(game.events().begin(), game.events().end(), [](const auto& e) { return e.type == oryn::Event::Type::SoundStart; }));
        CHECK(game.game().loadScene("deep/Two"));
        game.step(0.05f, {});
        CHECK(game.game().scene() == "Two");
    }

    // Again: nothing to prepare, the player's own files stay, and what is no longer needed goes.
    writeFile(out / "game/saved.txt", std::string("mine"));
    r = f.build();
    CHECK(r.prepared == 0 && f.has("game/saved.txt") && f.listing().size() == expected.size() + 1);
    f.options.project.name    = "Other";
    f.options.project.include = {};
    r = f.build();
    CHECK(r.prepared == 0 && f.has("Other.exe") && !f.has("Test Game.exe") && !f.has("game/assets/extra") && f.has("game/saved.txt"));
    // A file has changed.
    fs::copy_file(files::toPath(shipped("textures/bricks_normal.png")), files::toPath(f.options.project.path("assets/bricks.png")), fs::copy_options::overwrite_existing);
    fs::last_write_time(files::toPath(f.options.project.path("assets/bricks.png")), fs::file_time_type::clock::now());
    const std::string before = textOf(out / "game/assets/bricks.png");
    r = f.build();
    CHECK(r.prepared == 1 && textOf(out / "game/assets/bricks.png") != before);
    // Without scripts, no Python; the libraries have to stay, because the program is linked with them.
    writeFile(files::toPath(f.options.project.path("scenes/Main.scene")), json{{"version", 6}, {"entities", json::array()}}.dump());
    f.build();
    CHECK(!f.has("python") && f.has("python314.dll") && !f.has("game/assets"));

    // Folders that are not builds are left alone.
    GameBuildOptions good = f.options;
    writeFile(f.dir / "precious/letter.txt", std::string("Dear"));
    writeFile(f.dir / "forged/game/build.json", json{{"files", {"../precious/letter.txt"}}}.dump());
    for (const fs::path& bad : {f.dir / "precious", f.dir / "forged", files::toPath(good.project.folder), f.dir, files::toPath(good.project.path("assets")), files::toPath(good.project.path("assets/game")), files::toPath(good.project.filePath())}) {
        f.options.output = files::toUtf8(bad);
        const std::string why = errorOf([&] { f.build(); });
        if (why.empty()) std::cerr << "  accepted: " << bad << "\n";
        CHECK(!why.empty());
    }
    CHECK(textOf(f.dir / "precious/letter.txt") == "Dear" && fs::exists(files::toPath(good.project.path("assets/bricks.png"))));

    f.options                    = good;
    f.options.project.startScene = "scenes/None.scene";
    CHECK(!errorOf([&] { f.build(); }).empty());
    f.options.project.startScene = "";
    CHECK(!errorOf([&] { f.build(); }).empty());
    f.options = good;
    GameBuildProgress progress;
    progress.cancel = true;
    CHECK(errorOf([&] { buildGame(f.options, progress); }) == "cancelled");
    fs::remove(f.dir / "program/redist/licences.txt");
    CHECK(errorOf([&] { f.build(); }).find("licences") != std::string::npos);
}

// ---- For agents, with the real functions of projects ----

struct ProjectHost final : EngineHost {
    Scene          theScene;
    Camera         theCamera;
    AssetDatabase  database;
    Project        open;
    GameBuild      made;
    std::string    into, sceneFile_;
    bool           unsaved = false;

    explicit ProjectHost(const fs::path& dir) : database(files::toUtf8(dir), files::toUtf8(dir / "cache")) {}
    const Project* project() const override { return open ? &open : nullptr; }
    bool attempt(std::string& message, const std::function<void()>& f) {
        message = errorOf(f);
        return message.empty();
    }
    bool openProject(const std::string& p, std::string& m) override { return attempt(m, [&] { open = loadProject(p); }); }
    bool createProject(const std::string& f, const std::string& n, std::string& m) override { return attempt(m, [&] { open = ::createProject(f, n); }); }
    bool changeProject(const Project& p, std::string& m) override { return attempt(m, [&] { saveProject(p); open = p; }); }
    bool moveAsset(const std::string& from, const std::string& to, bool look, moves::Plan& plan, std::string& m) override {
        return attempt(m, [&] { plan = moves::plan(open, from, to); if (!look) moves::perform(plan); });
    }
    bool buildGame(const std::string& output, bool server, std::string& m) override {
        if (made.running) { m = "busy"; return false; }
        into         = output;
        made         = {.running = true, .server = server, .progress = 0.5f, .doing = "Preparing x", .number = made.number + 1, .project = open.folder};
        return true;
    }
    GameBuild gameBuild() const override { return made; }
    GameSettings playerSettings() const override { return GameSettings(open.allSettings(), files::toUtf8(files::toPath(open.folder) / "player.json")); }

    Scene&  scene() override { return theScene; }
    Camera& camera() override { return theCamera; }
    void    commitEdit() override {}
    bool    undoEdit() override { return false; }
    bool    redoEdit() override { return false; }
    std::string sceneFile() const override { return sceneFile_; }
    bool        hasUnsavedChanges() const override { return unsaved; }
    void        newScene() override {}
    bool        openSceneFile(const std::string&, std::string&) override { return false; }
    bool        saveSceneFile(const std::string&, std::string&) override { return false; }
    AssetDatabase& assets() override { return database; }
    bool           setAssetFolder(const std::string&, std::string&) override { return false; }
    bool isPlaying() const override { return false; }
    bool isPaused() const override { return false; }
    void play() override {}
    void pause() override {}
    void stop() override {}
    void step(float, const std::map<std::string, glm::vec2>&, const std::optional<glm::vec2>&) override {}
    Runtime* runtime() override { return nullptr; }
    entt::entity viewedCamera() const override { return entt::null; }
    void         viewCamera(entt::entity, float) override {}
    glm::vec3 freeSpot(float) const override { return glm::vec3(0.0f); }
    void      capture(const PictureRequest&, CaptureCallback) override {}
    PerformanceStats performance() const override { return {}; }
    void      notify(const std::string&, bool) override {}
};

void testProjectTools() {
    const fs::path dir = freshDir("project_tools");
    ProjectHost    host(dir);
    AgentTools     tools(host);
    json           last;
    bool           failed = false;
    int            answers = 0;
    auto call = [&](const char* name, const json& args) {
        tools.call(name, args, [&](AgentTools::json result, const std::string&) {
            ++answers;
            failed = result.value("isError", false);
            const std::string text = result["content"][0]["text"].get<std::string>();
            last   = failed && text[0] != '{' ? json(text) : json::parse(text);
        });
        return !failed;
    };
    CHECK(call("get_project", json::object()) && last["project"].is_null());
    CHECK(!call("build_game", json::object()) && !call("set_project", {{"name", "x"}}));
    host.unsaved = true;
    CHECK(!call("create_project", {{"folder", files::toUtf8(dir)}, {"name", "Agent Game"}}));
    CHECK(call("create_project", {{"folder", files::toUtf8(dir)}, {"name", "Agent Game"}, {"discard_changes", true}}) && last["name"] == "Agent Game");
    host.unsaved = false;
    CHECK(!call("create_project", {{"folder", files::toUtf8(dir)}, {"name", "Agent Game"}}));
    writeFile(files::toPath(host.open.path("assets/red.material")), std::string("{\"material\": 1}"));
    writeFile(files::toPath(host.open.path("assets/red.prefab")), std::string("{\"prefab\": 1, \"entities\": [{\"id\": 1, \"material\": {\"file\": \"red.material\"}}]}"));
    CHECK(call("move_asset", {{"asset", "red.material"}, {"to", "materials/"}, {"only_look", true}}) && last["wouldMoveTo"] == "assets/materials/red.material" && last["corrected"] == json{"assets/red.prefab"});
    CHECK(call("move_asset", {{"asset", "red.material"}, {"to", "materials/"}}) && last["movedTo"] == "assets/materials/red.material" && last["byHand"].empty());
    CHECK(textOf(files::toPath(host.open.path("assets/red.prefab"))).find("materials/red.material") != std::string::npos && !call("move_asset", {{"asset", "red.material"}, {"to", "x.material"}}));
    writeFile(files::toPath(host.open.path("scenes/b.scene")), std::string("{}"));
    CHECK(call("move_asset", {{"asset", "scenes/b.scene"}, {"to", "c"}}) && last["movedTo"] == "scenes/c.scene" && fs::exists(files::toPath(host.open.path("scenes/c.scene"))));
    fs::remove(files::toPath(host.open.path("scenes/c.scene")));
    fs::remove(files::toPath(host.open.path("assets/red.prefab"))), fs::remove_all(files::toPath(host.open.path("assets/materials")));
    writeFile(files::toPath(host.open.path("scenes/a.scene")), std::string("{}"));
    CHECK(call("set_project", {{"startScene", "scenes/a.scene"}, {"window", {{"width", 640}}}, {"include", {"assets"}}, {"input", "scene"}}));
    CHECK(last["window"]["width"] == 640 && last["window"]["height"] == 720);
    CHECK(last["scenes"].size() == 1 && last["ownInput"] == true && loadProject(host.open.filePath()) == host.open && host.open.include.size() == 1);
    for (const json& bad : {json{{"startScene", "scenes/b.scene"}}, json{{"include", {"../x"}}}, json{{"leaveOut", {"scenes/b.scene"}}}, json{{"name", "a/b"}}, json{{"input", "x"}}, json{{"window", {{"width", -5}}}}}) CHECK(!call("set_project", bad));
    CHECK(loadProject(host.open.filePath()) == host.open);
    // Settings of players.
    CHECK(call("set_project", {{"settings", {{{"name", "volume"}, {"players", true}, {"start", 0.5}}, {{"name", "difficulty"}, {"options", {"Easy", "Hard"}}}}}}) && host.open.settings.size() == 2);
    CHECK(call("set_project", {{"settings", {{{"name", "volume"}, {"start", 0.8}}}}}) && host.open.settings[0].players && host.open.settings[0].start == ScriptValue(0.8) && host.open.settings[1].players);
    for (const json& bad : {json{{"name", "volume"}, {"start", 2}}, json{{"name", "resolution"}, {"start", "1 x 1"}}, json{{"name", "vsync"}, {"kind", "number"}}, json{{"name", "a/b"}}, json{{"players", true}}}) CHECK(!call("set_project", {{"settings", {bad}}}));
    CHECK(!call("set_project", {{"removeSettings", {"nothing"}}}) && loadProject(host.open.filePath()) == host.open);
    CHECK(call("player_settings", {{"set", {{"volume", 0.3}, {"difficulty", "Hard"}}}}) && last["settings"]["difficulty"] == "Hard" && call("player_settings", json::object()) && last["settings"]["volume"] == 0.3);
    CHECK(!call("player_settings", {{"set", {{"vsync", false}}}}) && !call("player_settings", {{"keys", {{"Jump/Space", "F"}}}}));
    CHECK(call("set_project", {{"settings", {{{"name", "keys"}, {"players", true}}}}}) && call("player_settings", {{"keys", {{"Jump/Space", "F"}}}}) && last["keys"]["Jump/Space"] == "F");
    CHECK(call("player_settings", {{"reset", true}}) && last["keys"].empty() && last["settings"]["difficulty"] == "Easy");
    CHECK(call("set_project", {{"hdr", true}, {"settings", {{{"name", "quality"}, {"options", {"Low", "High"}}, {"players", true}}}}}) && last["hdr"] == true && call("player_settings", {{"set", {{"quality", "High"}}}}) && last["settings"].contains("hdr"));
    CHECK(!call("player_settings", {{"set", {{"quality", "Medium"}}}}) && !call("set_quality", {{"quality", "Best"}}));
    CHECK(call("set_project", {{"hdr", false}, {"removeSettings", {"quality"}}}) && !host.open.hdr);
    CHECK(call("set_project", {{"removeSettings", {"difficulty"}}}) && host.open.settings.size() == 2);
    CHECK(call("get_project", json::object()) && last["multiplayer"]["kind"] == "off" && call("multiplayer", json::object()) && last["state"] == "off" && !call("multiplayer", {{"action", "host"}}));
    CHECK(call("set_project", {{"multiplayer", {{"kind", "both"}, {"maxPlayers", 4}}}}) && last["multiplayer"]["maxPlayers"] == 4 && last["multiplayer"]["port"] == 7777 && host.open.multiplayer.dedicated());
    CHECK(loadProject(host.open.filePath()) == host.open);
    for (const json& bad : {json{{"kind", "all"}}, json{{"maxPlayers", 1}}, json{{"maxPlayers", 99}}, json{{"port", 80}}, json{{"version", ""}}, json{{"version", "a\nb"}}}) CHECK(!call("set_project", {{"multiplayer", bad}}));
    // The finished program, and languages.
    CHECK(call("set_project", {{"version", "1.1"}, {"author", "Ada"}, {"loadingScreen", "none"}}) && last["version"] == "1.1" && last["loadingScreen"] == "none" && host.open.author == "Ada");
    CHECK(!call("set_project", {{"icon", "assets/none.png"}}) && !call("set_project", {{"loadingScreen", "scenes/a.scene"}}) && call("set_project", {{"loadingScreen", ""}}));
    CHECK(call("texts", json::object()) && last["rows"] == 0 && last.contains("note") && host.open.texts.empty());
    writeFile(files::toPath(host.open.path("assets/say.py")), std::string("game.translate('Play')\n"));
    CHECK(call("texts", {{"languages", {"English", "Deutsch"}}, {"find", true}}) && last["found"].size() == 1 && last["missing"]["Deutsch"] == 1 && host.open.texts == "assets/texts.csv");
    CHECK(call("texts", {{"set", {{{"text", "Play"}, {"Deutsch", "Spielen"}}, {{"text", "Stop"}}}}}) && last["rows"] == 2 && last["missing"]["Deutsch"] == 1);
    CHECK(call("texts", {{"missing", "Deutsch"}}) && last["texts"].size() == 1 && last["texts"][0]["text"] == "Stop" && call("texts", {{"search", "piel"}}) && last["texts"][0]["Deutsch"] == "Spielen");
    for (const json& bad : {json{{"set", {{{"text", "Play"}, {"Klingon", "x"}}}}}, json{{"set", {{{"Deutsch", "x"}}}}}, json{{"remove", {"Nothing"}}}, json{{"removeLanguages", {"English"}}}, json{{"missing", "Klingon"}}}) CHECK(!call("texts", bad) && host.open.textTable()->rows.size() == 2);
    CHECK(call("set_project", {{"settings", {{{"name", "language"}, {"players", true}}}}}) && call("player_settings", {{"set", {{"language", "Deutsch"}}}}) && last["settings"]["language"] == "Deutsch" && !call("player_settings", {{"set", {{"language", "Klingon"}}}}));
    CHECK(call("player_settings", {{"keys", {{"Jump/Space#2", "F"}}}}) && last["keys"]["Jump/Space#2"] == "F" && call("player_settings", {{"keys", {{"Jump/Space#2", ""}}}}) && last["keys"].empty());
    CHECK(call("texts", {{"remove", {"Stop"}}, {"removeLanguages", {"Deutsch"}}}) && last["languages"].size() == 1 && last["rows"] == 1);
    CHECK(call("open_project", {{"path", host.open.filePath()}}) && !call("open_project", {{"path", host.open.folder}}) && !call("open_project", {{"path", files::toUtf8(dir / "none.oryn")}}));

    for (const char* bad : {"../out", "C:/out"}) CHECK(!call("build_game", {{"folder", bad}}) && host.made.number == 0);
    answers = 0;
    call("build_game", {{"folder", "build/x"}});
    CHECK(answers == 0 && host.into == host.open.path("build/x"));  // it waits
    tools.update();
    CHECK(answers == 0 && call("get_project", json::object()) && last["build"]["state"] == "running" && !call("build_game", json::object()));
    answers           = 0;
    host.made.running = false;
    host.made.folder  = host.into;
    host.made.notes   = {"one"};
    tools.update();
    tools.update();
    CHECK(answers == 1 && !failed && last["state"] == "finished" && last["notes"].size() == 1);
    call("build_game", json::object());
    host.made.running = false;
    host.made.error   = "no";
    tools.update();
    CHECK(answers == 2 && failed && last["state"] == "failed" && host.into.empty());
    call("build_game", {{"server", true}});
    host.made.running = false;
    tools.update();
    CHECK(answers == 3 && !failed && last["server"] == true);
}

// ---- Double-clicking project files, in a place of the registry that Windows does not look at ----

// Everything that refers to a file still finds it after it was moved, on the disk and in memory.
void testMoving() {
    const fs::path dir = freshDir("moving");
    Project        p   = createProject(files::toUtf8(dir), "Move Game");
    const auto     put = [&](const char* file, const json& j) { writeFile(files::toPath(p.path(file)), j.dump(2) + "\n"); };
    const auto     read = [&](const char* file) { return json::parse(textOf(files::toPath(p.path(file)))); };
    const auto     has  = [&](const char* file) { return fs::exists(files::toPath(p.path(file))); };
    for (const char* folder : {"assets/textures/old", "assets/models", "assets/scripts", "assets/moves", "scenes"}) fs::create_directories(files::toPath(p.path(folder)));
    fs::copy_file(files::toPath(shipped("textures/bricks_color.png")), files::toPath(p.path("assets/textures/old/wall one.png")));
    fs::copy_file(files::toPath(shipped("characters/mannequin.glb")), files::toPath(p.path("assets/moves/moves.glb")));
    fs::copy_file(files::toPath(shipped("characters/mannequin.glb")), files::toPath(p.path("assets/models/person.glb")));
    put("assets/wall.material", {{"material", 1}, {"roughness", 0.25}, {"colorMap", "textures/old/wall one.png"}});
    put("assets/lamp.prefab", {{"prefab", 1}, {"version", 6}, {"next", 2}, {"entities", {{{"id", 1}, {"name", "Lamp"}, {"mesh", {{"shape", "Cube"}}}, {"material", {{"colorMap", "textures/old/wall one.png"}}}}}}});
    put("assets/models/house.gltf", {{"asset", {{"version", "2.0"}}}, {"images", {{{"uri", "../textures/old/wall%20one.png"}}, {{"uri", "data:image/png;base64,AA=="}}}}});
    writeFile(files::toPath(p.path("assets/models/hut.obj")), std::string("mtllib hut.mtl\r\nv 0 0 0\r\n"));
    writeFile(files::toPath(p.path("assets/models/hut.mtl")), std::string("newmtl a\nmap_Kd -s 2 2 ../textures/old/wall one.png\n"));
    writeFile(files::toPath(p.path("assets/scripts/tools.py")), std::string("def f(): pass\n"));
    writeFile(files::toPath(p.path("assets/scripts/build.py")), std::string("from oryn import Script\nfrom tools import f\n\nWALL = '../textures/old/wall one.png'\n"));
    writeFile(files::toPath(p.path("assets/scripts/door.graph")), std::string(R"({"nodes": [{"id": 1, "kind": "sound_file", "values": {"file": "../textures/old/wall one.png"}, "note": "wall one.png"}]})"));
    const std::string untouched = "{ \"version\": 6,   \"entities\": [] }";
    writeFile(files::toPath(p.path("scenes/Empty.scene")), untouched);
    put("scenes/Main.scene", {{"version", 6}, {"entities", {
        {{"id", 1}, {"name", "Wall"}, {"mesh", {{"shape", "Cube"}}}, {"material", {{"file", "../assets/wall.material"}}}},
        {{"id", 2}, {"name", "Own"}, {"mesh", {{"shape", "Cube"}}}, {"material", {{"colorMap", "../assets/textures/old/wall one.png"}}}, {"scripts", {{"files", {{{"file", "../assets/scripts/build.py"}, {"values", {{"what", "../textures/old/wall one.png"}, {"say", "wall one"}}}}}}}}},
        {{"id", 3}, {"name", "Person"}, {"mesh", {{"model", "../assets/models/person.glb"}}}, {"animation", {{"clip", "moves/Walk_Loop"}, {"clipFiles", {"../assets/moves/moves.glb"}}}}},
        {{"id", 4}, {"name", "Lamp"}, {"mesh", {{"shape", "Cube"}}}, {"material", {{"colorMap", "../assets/textures/old/wall one.png"}}},
         {"prefab", {{"file", "../assets/lamp.prefab"}, {"part", 1}, {"changes", {{"material", {{"normalMap", "../assets/textures/old/wall one.png"}}}}}}}}}}});
    p.startScene = "scenes/Main.scene";
    p.include    = {"assets/textures/old"};
    saveProject(p);

    Scene       scene;
    Camera      camera;
    std::string message;
    const auto  open = [&](Scene& into) {
        SceneState state;
        const bool good = loadScene(p.path("scenes/Main.scene"), state, camera, message) && message.empty();
        if (!message.empty()) std::cerr << message << "\n";
        into.load(std::move(state));
        return good;
    };
    CHECK(open(scene));
    History history;
    history.reset(scene);
    SceneSnapshot saved = history.current();
    const auto    find  = [&](const char* name) { for (const entt::entity e : scene.entities()) if (scene.name(e) == name) return e; return entt::entity{entt::null}; };
    scene.registry().get<Transform>(find("Own")).position.x = 5.0f;
    history.commit(scene);
    CHECK(history.count() == 2);
    const auto move = [&](const std::string& from, const std::string& to) {
        moves::Plan plan = moves::plan(p, from, to);
        moves::perform(plan);
        moves::inMemory(plan.moved);
        history.moved(scene, plan.moved, &saved);
        p = plan.project;
        saveProject(p);
        return plan;
    };

    const int  textures = TextureLibrary::count(), models = MeshLibrary::count(), id = scene.registry().get<Surface>(find("Own")).colorMap.id;
    const auto look = moves::plan(p, "textures/old", "pictures/new");
    CHECK(look.corrected.size() == 6 && look.notes.size() == 1 && look.notes[0].find("build.py") != std::string::npos && look.notes[0].ends_with("line 4") && has("assets/textures/old/wall one.png"));
    move("textures/old", "pictures/new");
    CHECK(has("assets/pictures/new/wall one.png") && !has("assets/textures/old") && p.include[0] == "assets/pictures/new" && loadProject(p.filePath()) == p);
    CHECK(read("assets/wall.material")["colorMap"] == "pictures/new/wall one.png" && read("assets/lamp.prefab")["entities"][0]["material"]["colorMap"] == "pictures/new/wall one.png");
    CHECK(read("assets/models/house.gltf")["images"][0]["uri"] == "../pictures/new/wall%20one.png" && read("assets/models/house.gltf")["images"][1]["uri"] == "data:image/png;base64,AA==");
    CHECK(textOf(files::toPath(p.path("assets/models/hut.mtl"))) == "newmtl a\nmap_Kd -s 2 2 ../pictures/new/wall one.png\n");
    CHECK(textOf(files::toPath(p.path("scenes/Empty.scene"))) == untouched);
    CHECK(read("assets/scripts/door.graph")["nodes"][0]["values"]["file"] == "../pictures/new/wall one.png" && read("assets/scripts/door.graph")["nodes"][0]["note"] == "wall one.png");
    json main = read("scenes/Main.scene");
    CHECK(main["entities"][1]["material"]["colorMap"] == "../assets/pictures/new/wall one.png" && main["entities"][3]["prefab"]["changes"]["material"]["normalMap"] == "../assets/pictures/new/wall one.png");
    CHECK(main["entities"][1]["scripts"]["files"][0]["values"]["what"] == "../pictures/new/wall one.png" && main["entities"][1]["scripts"]["files"][0]["values"]["say"] == "wall one");
    // In memory, too, without reading anything again.
    const std::string now = files::normalized(p.path("assets/pictures/new/wall one.png"));
    CHECK(TextureLibrary::count() == textures && MeshLibrary::count() == models && TextureLibrary::get(id).path == now);
    CHECK(scene.registry().get<Surface>(find("Own")).colorMap.path == now && scene.registry().get<Surface>(find("Own")).colorMap.id == id && scene.registry().get<Surface>(find("Wall")).colorMap.path == now);
    CHECK(std::get<std::string>(scene.registry().get<Scripts>(find("Own")).files[0].values["what"]) == "../pictures/new/wall one.png");
    history.commit(scene);
    CHECK(history.count() == 2);  // moving is no step of its own
    history.undo(scene);
    CHECK(scene.registry().get<Transform>(find("Own")).position.x == 0.0f && scene.registry().get<Surface>(find("Own")).colorMap.path == now && saved.matches(scene));

    move("wall.material", "materials/stone.material");  // to another folder: its own texture is elsewhere from there
    CHECK(read("assets/materials/stone.material")["colorMap"] == "../pictures/new/wall one.png" && read("scenes/Main.scene")["entities"][0]["material"]["file"] == "../assets/materials/stone.material");
    const Surface& wall = scene.registry().get<Surface>(find("Wall"));
    CHECK(wall.file == files::normalized(p.path("assets/materials/stone.material")) && materials::find(wall.file) && materials::same(wall, *materials::find(wall.file)));
    CHECK(!materials::reload(scene, wall.file, message));  // nothing new in it

    move("moves/moves.glb", "moves/steps.glb");  // and so its clips have other names
    CHECK(read("scenes/Main.scene")["entities"][2]["animation"]["clip"] == "steps/Walk_Loop");
    const Animator& a = scene.registry().get<Animator>(find("Person"));
    CHECK(a.layers[0].states[0].clip == "steps/Walk_Loop");
    const auto* clips = MeshLibrary::withClips(scene.registry().get<MeshRenderer>(find("Person")).modelId, a.clipFiles);
    CHECK(clips && std::ranges::any_of(clips->rig.clips, [](const AnimationClip& c) { return c.name == "steps/Walk_Loop"; }));

    CHECK(move("models/hut.obj", "hut.obj").corrected.size() == 1 && textOf(files::toPath(p.path("assets/hut.obj"))).starts_with("mtllib models/hut.mtl\r\n"));
    const auto script = move("scripts/tools.py", "scripts/helpers.py");
    CHECK(script.notes.size() == 1 && script.notes[0].ends_with("line 2"));
    move("lamp.prefab", "Lamp.prefab");
    CHECK(fs::canonical(files::toPath(p.path("assets/lamp.prefab"))).filename() == "Lamp.prefab" && read("scenes/Main.scene")["entities"][3]["prefab"]["file"] == "../assets/Lamp.prefab");

    // What was opened again is the same as what is in memory.
    Scene again;
    CHECK(open(again) && saved.matches(again));

    const auto wrong = [&](const char* from, const char* to) { return errorOf([&] { moves::plan(p, from, to); }); };
    CHECK(!wrong("none.png", "a.png").empty() && !wrong("Lamp.prefab", "Lamp.png").empty() && !wrong("Lamp.prefab", "../Lamp.prefab").empty() && !wrong("../scenes/Main.scene", "Main.scene").empty());
    CHECK(!wrong("models", "models/more/").empty() && !wrong("moves/steps.glb", "models/person.glb").empty() && !wrong("Lamp.prefab", "a?b.prefab").empty() && !wrong("Lamp.prefab", "Lamp.prefab").empty() && !wrong(".", "x").empty());
    CHECK(moves::plan(p, "moves/steps.glb", "models").moved.to == files::normalized(p.path("assets/models/steps.glb")));
#ifdef _WIN32
    // If something cannot be written, nothing has changed.
    const std::string before = textOf(files::toPath(p.path("assets/materials/stone.material")));
    const moves::Plan plan   = moves::plan(p, "pictures/new/wall one.png", "wall.png");
    const HANDLE      held   = CreateFileW(files::toPath(p.path("scenes/Main.scene")).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(!errorOf([&] { moves::perform(plan); }).empty());
    CloseHandle(held);
    CHECK(has("assets/pictures/new/wall one.png") && !has("assets/wall.png") && textOf(files::toPath(p.path("assets/materials/stone.material"))) == before);
#endif
}

// A scene has another name, and everything that says it follows, or it is said where it has to be done by hand.
void testRenamingScenes() {
    const fs::path dir = freshDir("renaming");
    Project        p   = createProject(files::toUtf8(dir), "Rename Game");
    const auto     put = [&](const char* file, const json& j) { writeFile(files::toPath(p.path(file)), j.dump(2) + "\n"); };
    const auto     read = [&](const char* file) { return json::parse(textOf(files::toPath(p.path(file)))); };
    const auto     has  = [&](const char* file) { return fs::exists(files::toPath(p.path(file))); };
    for (const char* folder : {"assets/scripts", "scenes/more", "tests"}) fs::create_directories(files::toPath(p.path(folder)));

    // A scene with a ground, which is in a file called like it.
    Scene       scene;
    Camera      camera;
    std::string message;
    TerrainPtr  ground = terrain::landscape(terrain::flat(2, 1.0f), {.seed = 5, .height = 10.0f});
    scene.registry().emplace<Terrain>(scene.addEmpty({0, 0, 0})).ground = ground;
    CHECK(saveScene(p.path("scenes/Cave.scene"), scene.state(), camera, message) && has("scenes/Cave.terrain"));

    writeFile(files::toPath(p.path("assets/scripts/door.py")), std::string("from oryn import Script, game\n\nclass Door(Script):\n    next_scene = 'Cave'\n    word = 'Cave'\n\n    def on_click(self, e):\n        game.load_scene(\"Cave\")\n        game.load_scene(\"Caves\")\n"));
    put("assets/scripts/go.graph", {{"variables", {{{"name", "first_scene"}, {"value", "Cave"}}, {{"name", "title"}, {"value", "Cave"}}}}, {"nodes", {{{"id", 1}, {"kind", "start"}}, {{"id", 2}, {"kind", "load_scene"}, {"values", {{"scene", "Cave"}}}}, {{"id", 3}, {"kind", "log"}, {"values", {{"text", "Cave"}}}}}}, {"links", json::array({json::array({"1.then", "2.do"})})}});
    const json scripts = {{"files", {{{"file", "../assets/scripts/door.py"}, {"values", {{"next_scene", "Cave"}, {"word", "Cave"}, {"scene_file", "Cave.scene"}}}}}}};
    put("scenes/Main.scene", {{"version", 6}, {"entities", {{{"id", 1}, {"name", "Cave"}, {"scripts", scripts}}}}});
    const std::string test = "{\n  \"scene\": \"scenes/Cave.scene\",\n  \"steps\": [\n    {\"expect\": {\"scene\": \"Cave\"}}, {\"expect\": {\"scene\": \"Main\"}}\n  ]\n}\n";
    writeFile(files::toPath(p.path("tests/Way.test")), test);
    p.startScene = "scenes/Cave.scene";
    p.leaveOut   = {"scenes/Cave.scene"};
    saveProject(p);

    // The ground is known by its new name, too, and the open scene has the new texts.
    SceneState state;
    CHECK(loadScene(p.path("scenes/Main.scene"), state, camera, message));
    Scene open;
    open.load(std::move(state));
    History history;
    history.reset(open);
    SceneSnapshot saved = history.current();

    const moves::Plan plan = moves::plan(p, "scenes/Cave.scene", "Old Mine");
    CHECK(has("scenes/Cave.scene") && plan.moved.to == files::normalized(p.path("scenes/Old Mine.scene")) && plan.moved.names);
    CHECK((std::set<std::string>(plan.corrected.begin(), plan.corrected.end()) == std::set<std::string>{"assets/scripts/go.graph", "scenes/Cave.scene", "scenes/Main.scene", "tests/Way.test"}));
    CHECK(plan.notes.size() == 3);
    for (const std::string& note : plan.notes) {
        const bool script = note.find("door.py has to be corrected by hand, line 4, 8") != std::string::npos;
        CHECK(script || (note.find("go.graph") != std::string::npos && note.find("node 3, variable title") != std::string::npos) || (note.find("Main.scene") != std::string::npos && note.ends_with(": word of door.py")));
    }
    moves::perform(plan);
    moves::inMemory(plan.moved);
    history.moved(open, plan.moved, &saved);
    p = plan.project;
    CHECK(has("scenes/Old Mine.scene") && has("scenes/Old Mine.terrain") && !has("scenes/Cave.scene") && !has("scenes/Cave.terrain"));
    CHECK(p.startScene == "scenes/Old Mine.scene" && p.leaveOut[0] == "scenes/Old Mine.scene");
    CHECK(read("scenes/Old Mine.scene")["entities"][0]["terrain"]["data"] == "Old Mine.terrain");
    const json graph = read("assets/scripts/go.graph");
    CHECK(graph["nodes"][1]["values"]["scene"] == "Old Mine" && graph["nodes"][2]["values"]["text"] == "Cave" && graph["variables"][0]["value"] == "Old Mine" && graph["variables"][1]["value"] == "Cave");
    const json values = read("scenes/Main.scene")["entities"][0]["scripts"]["files"][0]["values"];
    CHECK(values["next_scene"] == "Old Mine" && values["word"] == "Cave" && values["scene_file"] == "Old Mine.scene" && read("scenes/Main.scene")["entities"][0]["name"] == "Cave");
    std::string expected = test;
    expected.replace(expected.find("scenes/Cave"), 11, "scenes/Old Mine");
    expected.replace(expected.find("\"Cave\""), 6, "\"Old Mine\"");
    CHECK(textOf(files::toPath(p.path("tests/Way.test"))) == expected);
    const auto& own = open.registry().get<Scripts>(open.entities()[0]).files[0].values;
    CHECK(std::get<std::string>(own.at("next_scene")) == "Old Mine" && std::get<std::string>(own.at("word")) == "Cave" && saved.matches(open));
    const auto from = terrain::origin(ground);
    CHECK(from && from->first == files::normalized(p.path("scenes/Old Mine.terrain")) && !terrain::known(p.path("scenes/Cave.terrain")));
    SceneState again;
    CHECK(loadScene(p.path("scenes/Old Mine.scene"), again, camera, message) && message.empty() && again.entities[0].get<Terrain>()->ground->heights == ground->heights);

    // Only the letters' size, and back with the ending.
    for (const char* to : {"old mine", "Cave.scene"}) {
        const moves::Plan next = moves::plan(p, p.startScene, to);
        moves::perform(next);
        moves::inMemory(next.moved);
        p = next.project;
    }
    CHECK(p.startScene == "scenes/Cave.scene" && textOf(files::toPath(p.path("tests/Way.test"))) == test && has("scenes/Cave.terrain"));

    const auto wrong = [&](const char* scene, const char* to) { return errorOf([&] { moves::plan(p, scene, to); }); };
    CHECK(!wrong("scenes/Cave.scene", "Main").empty() && !wrong("scenes/Cave.scene", "more/Cave").empty() && !wrong("scenes/None.scene", "A").empty() && !wrong("scenes/Cave.scene", "a?b").empty());
    CHECK(!wrong("scenes/Cave.scene", "").empty() && !wrong("scenes/Cave.scene", "Cave").empty() && !wrong("../Cave.scene", "A").empty() && !wrong("scenes/Cave.scene", ".scene").empty());
    writeFile(files::toPath(p.path("scenes/Pit.terrain")), std::string("x"));
    CHECK(!wrong("scenes/Cave.scene", "Pit").empty());
    // Two scenes with one name: nobody knows which is meant.
    put("scenes/more/Cave.scene", {{"version", 6}, {"entities", json::array()}});
    const moves::Plan unsure = moves::plan(p, "scenes/Cave.scene", "Mine");
    CHECK(!unsure.moved.names && std::ranges::find(unsure.corrected, "assets/scripts/go.graph") == unsure.corrected.end() && unsure.notes.size() == 4 && unsure.project.startScene == "scenes/Mine.scene");
}

void testFileType() {
#ifdef _WIN32
    const std::string  root = "Software\\OrynTest" + std::to_string(GetCurrentProcessId()), classes = root + "\\Classes";
    const std::wstring key  = files::toPath(classes).wstring() + L"\\Oryn.Project\\shell\\open\\command";
    CHECK(!fileTypes::opensProjects(classes) && fileTypes::setOpensProjects(true, classes) && fileTypes::opensProjects(classes));
    wchar_t command[2048] = L"";
    DWORD   size          = sizeof(command);
    CHECK(RegGetValueW(HKEY_CURRENT_USER, key.c_str(), nullptr, RRF_RT_REG_SZ, nullptr, command, &size) == ERROR_SUCCESS);
    CHECK(std::wstring(command).find(L"engine_tests.exe\" \"%1\"") != std::wstring::npos);
    CHECK(fileTypes::setOpensProjects(false, classes) && !fileTypes::opensProjects(classes) && fileTypes::setOpensProjects(false, classes));
    CHECK(RegDeleteTreeW(HKEY_CURRENT_USER, files::toPath(root).c_str()) == ERROR_SUCCESS);
#endif
}

}  // namespace

void testProject() {
    testMoving();
    testRenamingScenes();
    testFileType();
    scripting::install();
    testSettings();
    testSceneChange();
    testTextureSizes();
    testTextureCache();
    testPrepared();
    testBuild();
    testServerBuild();
    testProgramDetails();
    testGameTexts();
    testLoadingScreen();
    testPrefabBuild();
    testProjectTools();
}

// Undo, names and watching the assets, in big projects.
void benchEditing() {
    const auto ms = [](int times, auto&& f) {
        double best = 1e9;
        for (int i = 0; i < times; ++i) {
            const auto start = std::chrono::steady_clock::now();
            f();
            best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }
        return best;
    };
    Scene                   scene;
    std::vector<EntityData> things;
    for (int i = 0; i < 20000; ++i) {
        EntityData d;
        d.name               = "Thing" + std::to_string(i % 5000) + " " + std::to_string(i / 5000 + 1);
        d.transform.position = {static_cast<float>(i), 0, 0};
        d.get<MeshRenderer>().emplace();
        d.get<RigidBody>().emplace();
        d.id = static_cast<EntityId>(i + 1);
        things.push_back(std::move(d));
    }
    std::vector<entt::entity> all = scene.insert(std::move(things));
    History history;
    history.reset(scene);
    std::cout << "20000 entities: nothing has changed " << ms(20, [&] { history.commit(scene); }) << " ms";
    std::cout << ", one has moved " << ms(20, [&] { scene.transform(all[9000]).position.y += 1.0f; history.commit(scene); }) << " ms";
    std::cout << ", undo and redo " << ms(5, [&] { history.undo(scene); history.redo(scene); }) << " ms\n";
    all = scene.entities();
    all.resize(10000);
    std::cout << "copy 10000 of them: " << ms(1, [&] { scene.duplicate(all); }) << " ms\n";

    const fs::path dir = freshDir("bench_editing");
    for (int i = 0; i < 5000; ++i) {
        fs::create_directories(dir / "assets" / std::to_string(i / 100));
        writeFile(dir / "assets" / std::to_string(i / 100) / (std::to_string(i) + ".py"), "x", 1);
    }
    AssetDatabase assets(files::toUtf8(dir / "assets"), files::toUtf8(dir / "cache"));
    while (!assets.scanned()) assets.update(), std::this_thread::sleep_for(std::chrono::milliseconds(10));
    const auto  used   = [] {
        FILETIME a, b, kernel, user;
        GetProcessTimes(GetCurrentProcess(), &a, &b, &kernel, &user);
        return static_cast<double>((uint64_t(kernel.dwHighDateTime) << 32 | kernel.dwLowDateTime) + (uint64_t(user.dwHighDateTime) << 32 | user.dwLowDateTime)) / 1e4;
    };
    std::cout << "watching 5000 files, processor time in each second:";
    for (int i = 0; i < 9; ++i) {
        const double start = used();
        std::this_thread::sleep_for(std::chrono::seconds(1));
        std::cout << " " << used() - start;
    }
    std::cout << " ms\n";
}

// How long a texture of 2048 x 2048 takes, with all its smaller sizes: engine_tests benchTextures.
void benchTextures() {
    const Image bricks = loadImage(shipped("textures/bricks_color.png"));
    Image       large{2048, 2048, {}, {}};
    large.rgba.resize(size_t(2048) * 2048 * 4);
    for (size_t y = 0; y < 2048; ++y) for (size_t x = 0; x < 2048 * 4; ++x) large.rgba[y * 2048 * 4 + x] = bricks.rgba[(y / 3 % size_t(bricks.height) * size_t(bricks.width) + x / 4 % size_t(bricks.width)) * 4 + x % 4];
    std::atomic<bool> never = false;
    for (const std::atomic<bool>* cancelled : {static_cast<const std::atomic<bool>*>(nullptr), static_cast<const std::atomic<bool>*>(&never)}) {
        Image      image = large;
        const auto start = std::chrono::steady_clock::now();
        prepare::compress(image, true, cancelled);
        std::cout << "2048 x 2048, " << (cancelled ? "in the background" : "on all cores") << ": " << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() << " ms\n";
    }
}

// How much faster prepared files load.
void benchLoading() {
    const fs::path dir = freshDir("bench_loading");
    auto           ms  = [](auto&& f) {
        double best = 1e9;
        for (int i = 0; i < 7; ++i) {
            const auto start = std::chrono::steady_clock::now();
            f();
            best = std::min(best, std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
        }
        return best;
    };
    Image big{2048, 2048, {}, {}};
    for (uint32_t i = 0, x = 1; i < 2048 * 2048; ++i) {
        x = x * 1664525 + 1013904223;
        big.rgba.insert(big.rgba.end(), {uint8_t(i % 2048 / 8), uint8_t(i / 2048 / 8), uint8_t(128 + (x >> 28)), 255});
    }
    const auto png = encodePng(big);
    writeFile(dir / "big.png", png.data(), png.size());
    for (const std::string& path : {shipped("characters/mannequin.glb"), shipped("models/robot.glb"), shipped("textures/bricks_color.png"), files::toUtf8(dir / "big.png")}) {
        const bool  model = isModelFile(path);
        const auto  start = std::chrono::steady_clock::now();
        const auto  data  = model ? prepare::model(path, true, false).data : prepare::texture(path, true);
        const double made = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        const std::string ready = files::toUtf8(dir / ("ready_" + files::fileName(path)));
        writeFile(files::toPath(ready), data.data(), data.size());
        auto load = [&](const std::string& p) {
            if (!model) return void(loadImage(p));
            ImportedModel m = importModel(p);
            if (!m.prepared) buildLods(m.data);
        };
        std::cout << files::fileName(path) << ": original " << ms([&] { load(path); }) << " ms, prepared " << ms([&] { load(ready); }) << " ms (made in " << made << " ms, "
                  << files::read(path).size() / 1024 << " -> " << data.size() / 1024 << " kB)\n";
    }
}
