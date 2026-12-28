// What players can set for themselves: rules, files, keys, menus, sound and camera.
#include "Check.h"

#include "assets/Files.h"
#include "project/Project.h"
#include "runtime/Runtime.h"
#include "scene/SceneIO.h"
#include "ui/SettingsMenu.h"

#include <filesystem>
#include <fstream>
#include <iterator>

namespace {

namespace fs = std::filesystem;
using Kind   = GameSetting::Kind;
using S      = InputSource;
using G      = GameSettings;

std::string file(const char* name) {
    const fs::path p = fs::temp_directory_path() / "oryn_settings_tests" / name;
    fs::create_directories(p.parent_path());
    fs::remove(p);
    return files::toUtf8(p);
}
std::string textOf(const std::string& path) {
    std::ifstream in(files::toPath(path), std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}
std::vector<GameSetting> everything() { return Project{}.allSettings(); }
RawInput held(std::initializer_list<S> keys) {
    RawInput raw{};
    for (const S s : keys) raw[static_cast<size_t>(s)] = 1.0f;
    return raw;
}

void testRules() {
    std::string why;
    for (const GameSetting& s : G::builtIn()) CHECK(G::problem(s).empty() && !s.players);
    G none(G::builtIn(), "");
    CHECK(!none.set("volume", 0.5, why) && why.find("cannot change") != std::string::npos && !none.set("nothing", 1.0, why));
    G s(everything(), "");
    CHECK(s.set("volume", 0.5, why) && s.number("volume", 0) == 0.5 && s.set("volume", 7.0, why) && s.number("volume", 0) == 1.0 && !s.set("volume", std::string("loud"), why) && !s.set("volume", std::nan(""), why));
    CHECK(s.set("vsync", false, why) && !s.on("vsync") && s.text("vsync") == "Off" && s.next("vsync", why) && s.on("vsync"));
    CHECK(s.set("fps_limit", 60.0, why) && s.text("fps_limit") == "60" && s.next("fps_limit", why) && s.text("fps_limit") == "75" && !s.set("fps_limit", std::string("61"), why) && why.find("120") != std::string::npos);
    CHECK(s.set("resolution", std::string("1000 x 700"), why) && !s.set("resolution", std::string("10 x 7"), why) && !s.set("keys", true, why) && !s.next("volume", why));
    CHECK(s.set("sensitivity", 1.25, why) && s.text("sensitivity") == "1.25" && s.set("volume:Music", 0.8, why) && s.text("volume:Music") == "80 %");
    CHECK(!s.takeChanges().empty() && s.takeChanges().empty());
    const uint64_t before = s.revision();
    CHECK(s.set("sensitivity", 1.25, why) && s.revision() == before);
    s.reset();
    CHECK(s.number("sensitivity", 0) == 1.0 && s.text("resolution") == G::kAutomatic && s.revision() > before);

    int w = 0, h = 0;
    CHECK(readResolution("1920 x 1080", w, h) && w == 1920 && h == 1080 && readResolution("800x600", w, h) && w == 800);
    for (const char* bad : {"", "x", "Automatic", "1920", "1920 x", "1920 x 1080 y", "-5 x 800", "99999 x 800"}) CHECK(!readResolution(bad, w, h) && w == 800);
    CHECK(inputSourceLabel(S::LeftShift) == "Left Shift" && inputSourceLabel(S::PadA) == "Gamepad A" && inputSourceLabel(S::Space) == "Space");
}

void testKept() {
    const std::string path = file("player.json");
    std::string       why;
    const InputMap    map;
    {
        G s(everything(), path);
        CHECK(s.save(why) && !fs::exists(files::toPath(path)));  // nothing to say
        s.set("volume", 0.25, why), s.set("invert_y", true, why), s.set("fps_limit", std::string("120"), why);
        CHECK(s.setKey("Jump/Space", S::F, map, why) && s.unsaved() && s.save(why) && !s.unsaved());
    }
    G again(everything(), path);
    CHECK(again.number("volume", 0) == 0.25 && again.on("invert_y") && again.text("fps_limit") == "120" && again.key("Jump/Space", map) == S::F && !again.unsaved() && again.takeChanges().empty());
    CHECK(textOf(path).find("vsync") == std::string::npos);  // so that a new start of the project counts for them
    // What the project no longer lets them change is as the project says.
    const G fixed(G::builtIn(), path);
    CHECK(fixed.number("volume", 0) == 1.0 && !fixed.keysChanged());
    for (const char* bad : {"", "{", "[1]", R"({"settings": 5, "keys": [1]})", R"({"settings": {"volume": "x", "vsync": null, "nothing": 1}, "keys": {"Jump/Space": 5, "x": "NoKey"}})"}) {
        std::ofstream(files::toPath(path), std::ios::binary | std::ios::trunc) << bad;
        const G s(everything(), path);
        CHECK(s.number("volume", 0) == 1.0 && s.on("vsync") && !s.keysChanged());
    }
}

void testSettingKeys() {
    const InputMap map;
    G              s(everything(), "");
    std::string    why;
    CHECK(s.key("Jump/Space", map) == S::Space && !s.key("Jump/F", map) && !s.setKey("Nothing/Space", S::F, map, why));
    CHECK(s.setKey("Jump/Space", S::F, map, why) && s.applied(map).find("Jump")->bindings[0].source == S::F && map.find("Jump")->bindings[0].source == S::Space);
    CHECK(!s.setKey("Jump/Space", S::PadB, map, why) && !G::sameDevice(S::MouseX, S::MouseX));
    // The other way round: W gets what Jump had.
    std::string forward;
    for (const InputBinding& b : map.find("Move")->bindings) if (b.source == S::W) forward = "Move/W";
    CHECK(!forward.empty() && s.setKey("Jump/Space", S::W, map, why) && s.key(forward, map) == S::F);
    CHECK(s.setKey("Jump/Space", S::Space, map, why) && s.setKey(forward, S::W, map, why) && !s.keysChanged());
}

void testInProject() {
    Project p;
    p.name   = "x";
    p.folder = files::toUtf8(fs::temp_directory_path() / "oryn_settings_tests" / "project");
    fs::remove_all(files::toPath(p.folder));
    fs::create_directories(files::toPath(p.folder));
    p.file              = "x.oryn";
    p.window.fullscreen = true;
    GameSetting volume  = *G::builtIn("volume");
    volume.players = true, volume.start = 0.5;
    p.settings = {volume, *G::builtIn("volume:Birds"), {"difficulty", "Difficulty", Kind::Choice, std::string("Normal"), 0, 1, {"Easy", "Normal"}, true}, {"speed", "Speed", Kind::Number, 2.0, 1, 5, {}, true}, {"blood", "Blood", Kind::Toggle, true}};
    saveProject(p);
    CHECK(loadProject(p.filePath()) == p);
    std::string why;
    G           s(p.allSettings(), "");
    CHECK(s.number("volume", 0) == 0.5 && s.on("fullscreen") && !s.set("fullscreen", false, why) && s.set("difficulty", std::string("Easy"), why) && !s.set("blood", false, why) && s.find("volume:Birds") && s.all().size() == G::builtIn().size() + 4 - 2);  // without those for HDR
    CHECK(!p.letPlayersChooseAll());
    const auto refused = [&](const GameSetting& bad) {
        Project q = p;
        q.settings.push_back(bad);
        try { saveProject(q); } catch (const std::exception&) { return true; }
        return false;
    };
    CHECK(refused(volume) && refused({"", "x"}) && refused({"a/b", "x"}) && refused({"close", "x"}) && refused({"n", "n", Kind::Number, 9.0, 0, 1}) && refused({"c", "c", Kind::Choice, std::string("x")}) && refused({"vsync", "x", Kind::Number, 0.0}));
    p.settings = {*G::builtIn("volume")};
    CHECK(p.letPlayersChooseAll() && p.settings.size() == G::builtIn().size() - 2 && p.settings[0].players);
    CHECK(playerSettingsFile(p, "", false) != savedGamesFolder(p, "", false) && playerSettingsFile(p, "", true).ends_with("settings.json"));
}

// A whole menu, used with the mouse and the keyboard.
void testSettingsMenu() {
    const std::string path = file("menu.json");
    Runtime::keepSettings(everything(), path);
    Scene              scene;
    Camera             camera;
    const entt::entity menu = addSettingsMenu(scene, everything(), scene.environment.input);
    const auto bound = [&](const std::string& setting, UiElement::Kind kind) {
        for (const auto [e, ui] : scene.registry().view<UiElement>().each()) if (ui.setting == setting && ui.kind == kind) return e;
        return entt::entity(entt::null);
    };
    using U = UiElement::Kind;
    const entt::entity volume = bound("volume", U::Slider), shown = bound("volume", U::Text), vsync = bound("vsync", U::Toggle), limit = bound("fps_limit", U::Button), jump = bound("key:Jump/Space", U::Button), reset = bound("defaults", U::Button), back = bound("close", U::Button);
    for (const entt::entity e : {volume, shown, vsync, limit, jump, reset, back}) CHECK(e != entt::null);
    // All of it is on the screen.
    GameUi layout;
    layout.layout(scene, {1920, 1080});
    for (const GameUi::Item& i : layout.items()) CHECK(i.position.x >= 0 && i.position.y >= 0 && i.position.x + i.size.x <= 1920.5f && i.position.y + i.size.y <= 1080.5f);

    // The link is part of the scene file.
    SceneState        state = scene.state(), loaded;
    std::string       why;
    const std::string scenePath = file("menu.scene");
    CHECK(saveScene(scenePath, state, camera, why) && loadScene(scenePath, loaded, camera, why) && loaded == state);

    const auto ui = [&](entt::entity e) -> UiElement& { return *scene.find<UiElement>(e); };
    {
        Runtime                  runtime(scene, camera);
        std::vector<std::string> heard;
        runtime.game().on(oryn::Event::Type::Setting, [&](const oryn::Event& e) { heard.push_back(e.name + "=" + e.text); });
        runtime.setScreen({1920, 1080});
        const auto click = [&](entt::entity e) { CHECK(runtime.click(scene.id(e), why)); runtime.update(0.02f, {}, std::nullopt); };
        CHECK(ui(volume).value == 1.0f && ui(vsync).value == 1.0f && ui(limit).text == "None" && ui(jump).text == "Space" && ui(shown).text == "100 %");
        click(vsync);
        click(limit);
        CHECK(!runtime.settings().on("vsync") && ui(vsync).value == 0.0f && ui(limit).text == "30" && heard == std::vector<std::string>({"vsync=Off", "fps_limit=30"}));

        runtime.update(0.02f, {}, std::nullopt);
        const GameUi::Item item = *runtime.layoutUi().find(scene.id(volume));
        const glm::vec2    middle = item.position + item.size * 0.5f;
        runtime.update(0.02f, held({S::MouseLeft}), middle);
        runtime.update(0.02f, {}, middle);
        CHECK(std::abs(runtime.settings().number("volume", 0) - 0.5) < 0.02 && ui(shown).text.starts_with("5"));
        CHECK(!fs::exists(files::toPath(path)));
        for (int i = 0; i < 40; ++i) runtime.update(0.02f, {}, std::nullopt);
        CHECK(fs::exists(files::toPath(path)));  // by itself

        // Another key. Escape leaves it as it is, and the new key does nothing else while it is still held down.
        click(jump);
        CHECK(ui(jump).text == "Press a key");
        runtime.update(0.02f, held({S::Escape}), std::nullopt);
        CHECK(ui(jump).text == "Space");
        runtime.update(0.02f, {}, std::nullopt);
        click(jump);
        runtime.update(0.02f, held({S::PadB}), std::nullopt);
        CHECK(ui(jump).text == "Press a key");
        runtime.update(0.02f, held({S::F}), std::nullopt);
        CHECK(ui(jump).text == "F" && !runtime.game().input().held("Jump"));
        runtime.update(0.02f, {}, std::nullopt);
        click(back);
        CHECK(!ui(menu).visible);
        runtime.update(0.02f, {}, std::nullopt);
        runtime.update(0.02f, held({S::Space}), std::nullopt);
        CHECK(!runtime.game().input().held("Jump"));
        runtime.update(0.02f, held({S::F}), std::nullopt);
        CHECK(runtime.game().input().held("Jump"));
    }
    ui(menu).visible = true;
    {
        Runtime runtime(scene, camera);  // the next time that the player plays
        CHECK(ui(jump).text == "F" && ui(limit).text == "30" && runtime.settings().unsaved() == false);
        CHECK(runtime.click(scene.id(reset), why) && ui(jump).text == "Space" && ui(vsync).value == 1.0f && ui(limit).text == "None");
    }
    CHECK(textOf(path).find("30") == std::string::npos);  // saved at the end

    // What players cannot change is shown, but cannot be used.
    Runtime::keepSettings(G::builtIn(), "");
    {
        Runtime runtime(scene, camera);
        CHECK(!ui(vsync).enabled && !ui(jump).enabled && ui(back).enabled && !runtime.click(scene.id(vsync), why));
    }
    Runtime::keepSettings(everything(), "");
    Scene empty;
    addSettingsMenu(empty, G::builtIn(), empty.environment.input);
    CHECK(empty.entities().size() < 8);
}

void testCameraSettings() {
    const auto turned = [](double speed, bool invert) {
        Scene  scene;
        Camera camera;
        scene.addPlayer({0, 0, 0});
        Runtime     runtime(scene, camera);
        std::string why;
        runtime.setSetting("sensitivity", speed, why);
        runtime.setSetting("invert_x", invert, why);
        runtime.update(0.02f, {}, std::nullopt);
        const float before = camera.yaw;
        RawInput    raw{};
        raw[static_cast<size_t>(S::MouseX)] = 20.0f;
        runtime.update(0.02f, raw, std::nullopt);
        return camera.yaw - before;
    };
    const float normal = turned(1.0, false);
    CHECK(std::abs(normal) > 0.01f && std::abs(turned(2.0, false) - 2.0f * normal) < 0.01f * std::abs(normal) && std::abs(turned(1.0, true) + normal) < 0.01f * std::abs(normal));
}

}  // namespace

void testGameSettings() {
    testRules();
    testKept();
    testSettingKeys();
    testInProject();
    testSettingsMenu();
    testCameraSettings();
}
