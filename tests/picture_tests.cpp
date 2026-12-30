// Quality levels, HDR settings, and pictures of the sky.
#include "check.h"

#include "assets/Files.h"
#include "assets/Image.h"
#include "assets/ModelImporter.h"
#include "game/GameSettings.h"
#include "project/Project.h"
#include "render/Quality.h"
#include "render/SkyLibrary.h"
#include "scene/Camera.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "scene/SceneJson.h"

#include <glm/gtc/packing.hpp>

#include <cmath>
#include <filesystem>
#include <fstream>
#include <functional>

using json = SceneJson::json;
namespace fs = std::filesystem;
using Level  = Quality::Level;

namespace {

fs::path folder() {
    const fs::path dir = fs::temp_directory_path() / "oryn_picture_tests";
    fs::create_directories(dir);
    return dir;
}

bool near(const glm::vec3& a, const glm::vec3& b, float tolerance = 0.02f) { return glm::all(glm::lessThan(glm::abs(a - b), glm::vec3(tolerance))); }

// Radiance's format, uncompressed.
std::string writeHdr(const std::string& name, int w, int h, const std::function<glm::vec3(int, int)>& at) {
    const fs::path path = folder() / name;
    std::ofstream  out(path, std::ios::binary);
    out << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y " << h << " +X " << w << "\n";
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        const glm::vec3 c = at(x, y);
        const float     m = std::max({c.x, c.y, c.z});
        int             e = 0;
        const float     s = m > 1e-32f ? std::frexp(m, &e) * 256.0f / m : 0.0f;
        const char      bytes[4] = {static_cast<char>(uint8_t(c.x * s)), static_cast<char>(uint8_t(c.y * s)), static_cast<char>(uint8_t(c.z * s)), static_cast<char>(uint8_t(m > 1e-32f ? e + 128 : 0))};
        out.write(bytes, 4);
    }
    return files::normalized(files::toUtf8(path));
}

void testLevels() {
    constexpr uint64_t GB = 1ull << 30;
    CHECK(Quality::suggested(true, 32 * GB) == Level::Low && Quality::suggested(false, 2 * GB) == Level::Low && Quality::suggested(false, 4 * GB) == Level::Medium);
    CHECK(Quality::suggested(false, 8 * GB - (200ull << 20)) == Level::High && Quality::suggested(false, 16 * GB) == Level::VeryHigh);
    for (int i = 0; i < static_cast<int>(Level::Count); ++i) {
        const auto level = static_cast<Level>(i);
        CHECK(Quality::find(Quality::name(level)) == level && Quality::of(level).sunRanges <= Quality::kMaxSunRanges);
        if (i) CHECK(Quality::of(level).sunShadows > Quality::of(static_cast<Level>(i - 1)).sunShadows && Quality::of(level).samples >= Quality::of(static_cast<Level>(i - 1)).samples);
    }
    CHECK(!Quality::find("Automatic") && !Quality::find(""));

    Project     p;
    std::string why;
    p.letPlayersChooseAll();
    GameSettings s(p.allSettings(), "");
    CHECK(Quality::chosen(s, Level::Medium) == Quality::of(Level::Medium));
    CHECK(s.set("quality", std::string("Very high"), why) && Quality::chosen(s, Level::Low) == Quality::of(Level::VeryHigh) && !s.set("quality", std::string("Best"), why));
    CHECK(s.set("render_scale", 0.5, why) && Quality::chosen(s, Level::Low).scale == 0.5f && s.set("quality", std::string("Low"), why) && Quality::chosen(s, Level::High).scale == 0.375f);

    // Only what the project offers; "Automatic" stays, and takes the nearest one, rather a lower one.
    const GameSetting some = SceneJson::readSetting({{"name", "quality"}, {"options", {"Low", "High"}}, {"players", true}});
    CHECK(some.options.size() == 3 && some.options[0] == "Automatic" && some.start == ScriptValue(std::string("Automatic")));
    CHECK(SceneJson::readSetting(SceneJson::toJson(some)) == some && !SceneJson::toJson(*GameSettings::builtIn("quality")).contains("options"));
    const GameSettings few(GameSettings::complete({some}), "");
    CHECK(Quality::chosen(few, Level::Medium) == Quality::of(Level::Low) && Quality::chosen(few, Level::VeryHigh) == Quality::of(Level::High) && Quality::chosen(few, Level::Low) == Quality::of(Level::Low));
    const GameSettings good(GameSettings::complete({SceneJson::readSetting({{"name", "quality"}, {"options", {"High", "Very high"}}})}), "");
    CHECK(Quality::chosen(good, Level::Low) == Quality::of(Level::High));
    bool refused = false;
    try { SceneJson::readSetting({{"name", "quality"}, {"options", {"Ultra"}}}); } catch (const std::exception&) { refused = true; }
    CHECK(refused);
}

void testHdrSettings() {
    Project p;
    p.name = "Hdr", p.folder = files::toUtf8(folder()), p.file = "hdr.oryn";
    const auto has = [&](const char* name) { return GameSettings(p.allSettings(), "").find(name) != nullptr; };
    CHECK(!has("hdr") && !has("hdr_brightness") && has("quality"));
    p.letPlayersChooseAll();
    CHECK(std::none_of(p.settings.begin(), p.settings.end(), [](const GameSetting& s) { return GameSettings::forHdr(s.name); }));
    p.settings.clear();
    p.hdr = true;
    p.letPlayersChooseAll();
    GameSettings s(p.allSettings(), "");
    std::string  why;
    CHECK(has("hdr") && s.on("hdr") && s.set("hdr", false, why) && s.set("hdr_brightness", 1.5, why) && s.text("hdr_brightness") == "150 %");
    saveProject(p);
    CHECK(loadProject(p.filePath()) == p);
    p.hdr = false, p.settings.clear();
    saveProject(p);
    CHECK(!loadProject(p.filePath()).hdr);
}

void testSky() {
    std::string error;
    const auto  sky = [&](const std::string& path) -> const SkyLibrary::Sky& {
        const int id = SkyLibrary::load(path, error);
        CHECK(id >= 0);
        if (id < 0) throw std::runtime_error(error);
        return SkyLibrary::get(id);
    };
    // The same from everywhere: every surface gets just that.
    const SkyLibrary::Sky& even = sky(writeHdr("even.hdr", 64, 32, [](int, int) { return glm::vec3(4.0f, 2.0f, 1.0f); }));
    CHECK(even.width == 64 && even.height == 32 && even.rgba.size() == 64 * 32 * 4 && std::abs(glm::unpackHalf1x16(even.rgba[0]) - 4.0f) < 0.05f);
    for (const glm::vec3 d : {glm::vec3(0, 1, 0), glm::vec3(1, 0, 0), glm::normalize(glm::vec3(1, -2, 3))}) CHECK(near(SkyLibrary::diffuse(even, d), {4, 2, 1}, 0.06f));
    // Light from above and from one side ends up on that side. In the middle of the picture is +X, a quarter to the right +Z.
    const SkyLibrary::Sky& above = sky(writeHdr("above.hdr", 64, 32, [](int, int y) { return glm::vec3(y < 16 ? 1.0f : 0.0f); }));
    CHECK(SkyLibrary::diffuse(above, {0, 1, 0}).x > 0.9f && SkyLibrary::diffuse(above, {0, -1, 0}).x < 0.1f && std::abs(SkyLibrary::diffuse(above, {1, 0, 0}).x - 0.5f) < 0.05f);
    const SkyLibrary::Sky& side = sky(writeHdr("side.hdr", 64, 32, [](int x, int) { return glm::vec3(x >= 32 && x < 64 ? 1.0f : 0.0f); }));
    CHECK(SkyLibrary::diffuse(side, {0, 0, 1}).x > 0.9f && SkyLibrary::diffuse(side, {0, 0, -1}).x < 0.1f);

    CHECK(SkyLibrary::load(writeHdr("square.hdr", 32, 32, [](int, int) { return glm::vec3(1.0f); }), error) < 0 && error.find("twice as wide") != std::string::npos);
    CHECK(SkyLibrary::load(files::toUtf8(folder() / "none.hdr"), error) < 0);
    std::ofstream(folder() / "broken.hdr", std::ios::binary) << "#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 32 +X 64\nshort";
    SkyLibrary::load(files::toUtf8(folder() / "broken.hdr"), error);  // must not crash
    CHECK(isTextureFile("a.hdr") && loadImage(even.path).width == 64);

    // Changed on disk, and unloaded.
    const std::string path = even.path;
    const int         id   = SkyLibrary::load(path, error), version = SkyLibrary::get(id).version;
    writeHdr("even.hdr", 32, 16, [](int, int) { return glm::vec3(1.0f); });
    CHECK(SkyLibrary::reload(path, error) && SkyLibrary::get(id).width == 32 && SkyLibrary::get(id).version > version && !SkyLibrary::reload("C:/nothing.hdr", error));
    SkyLibrary::releaseUnused(-1);
    CHECK(!SkyLibrary::get(id).loaded && SkyLibrary::get(id).rgba.empty() && SkyLibrary::load(path, error) == id && !SkyLibrary::get(id).rgba.empty());

    // In a scene file, relative to it.
    Scene scene;
    scene.startNew();
    CHECK(scene.environment.bloom > 0.0f && scene.environment.occlusion == 1.0f && scene.environment.reflections == 1.0f && scene.environment.fogLight == 1.0f && Environment{}.fogLight == 0.0f && Environment{}.reflections == 0.0f && Environment{}.bloom == 0.0f && Environment{}.occlusion == 0.0f);
    Environment& env = scene.environment;
    env.sky = path, env.skyId = id, env.skyBrightness = 2.0f, env.skyRotation = 90.0f;
    env.toneMapping = ToneMapping::Filmic, env.contrast = 1.2f, env.saturation = 0.5f, env.bloom = 0.7f, env.reflections = 0.5f, env.fog = 0.05f, env.fogHeight = 2.0f, env.fogBase = -1.0f, env.fogLight = 1.5f, env.shadowDistance = 60.0f;
    CHECK(scene.skyLight() == env.ambient * 2.0f);
    scene.remove(scene.sun());
    CHECK(scene.skyLight() == env.ambient * 2.0f);  // a picture is light enough
    const std::string file = files::toUtf8(folder() / "sky.scene");
    Camera            camera;
    std::string       message;
    CHECK(saveScene(file, scene.state(), camera, message));
    json saved = json::parse(std::ifstream(files::toPath(file)));
    CHECK(saved["environment"]["sky"] == "even.hdr" && saved["environment"]["toneMapping"] == "filmic");
    SceneState state;
    message.clear();
    CHECK(loadScene(file, state, camera, message) && message.empty() && state.environment == env);
    int found = 0;
    SceneJson::forEachFile(saved, [&](SceneJson::FileUse use, json& value, json&) { found += use == SceneJson::FileUse::Sky && value == "even.hdr"; });
    CHECK(found == 1);
    fs::remove(folder() / "square.hdr");
    saved["environment"]["sky"] = "gone.hdr";
    std::ofstream(files::toPath(file)) << saved.dump();
    CHECK(loadScene(file, state, camera, message) && message.find("gone.hdr") != std::string::npos && state.environment.skyId < 0 && state.environment.sky.ends_with("gone.hdr"));
}

}  // namespace

void testPicture() {
    testLevels();
    testHdrSettings();
    testSky();
}
