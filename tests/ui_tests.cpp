// Menus and displays of games: layout, text, pointer, keyboard, events and files.
#include "Check.h"

#include "assets/Files.h"
#include "assets/FontFile.h"
#include "assets/Preview.h"
#include "render/TextureLibrary.h"
#include "runtime/Runtime.h"
#include "scene/SceneIO.h"
#include "ui/Font.h"
#include "ui/GameUi.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <set>

namespace {

using Kind = UiElement::Kind;
using S    = InputSource;

struct Menu {
    Scene  scene;
    Camera camera;

    entt::entity add(Kind kind, entt::entity parent = entt::null) {
        const entt::entity e = scene.addUi(kind, parent);
        scene.selected = entt::null;
        return e;
    }
    UiElement& el(entt::entity e) { return *scene.find<UiElement>(e); }
};
bool near2(const glm::vec2& a, const glm::vec2& b, float e = 0.6f) { return std::abs(a.x - b.x) < e && std::abs(a.y - b.y) < e; }
RawInput keys(std::initializer_list<S> held) {
    RawInput raw{};
    for (const S s : held) raw[static_cast<size_t>(s)] = 1.0f;
    return raw;
}

void testLayout() {
    Menu m;
    GameUi ui;
    ui.layout(m.scene, {1920, 1080});
    CHECK(ui.items().empty() && !ui.interactive() && ui.draw(m.scene, {}).empty());

    const entt::entity corner = m.add(Kind::Picture);
    m.el(corner).size = {100, 50}, m.el(corner).anchor = {1, 0}, m.el(corner).offset = {-20, 10};
    const auto at = [&](entt::entity e) { return *ui.find(m.scene.id(e)); };
    ui.layout(m.scene, {1920, 1080});
    CHECK(near2(at(corner).position, {1800, 10}) && near2(at(corner).size, {100, 50}) && ui.scale() == 1.0f);
    ui.layout(m.scene, {3840, 2160});
    CHECK(near2(at(corner).position, {1800, 10}) && ui.scale() == 2.0f);
    ui.layout(m.scene, {720, 1080});  // narrow: everything gets smaller, so that it fits
    CHECK(near2(ui.units(), {1440, 2160}) && ui.scale() == 0.5f);

    // A column with a margin, in which one stretches.
    const entt::entity panel = m.add(Kind::Panel), a = m.add(Kind::Button, panel), b = m.add(Kind::Button, panel), gap = m.add(Kind::Text, panel);
    m.el(panel).size = {500, 400}, m.el(panel).padding = 20, m.el(panel).gap = 10;
    m.el(a).size = {200, 50}, m.el(b).size = {0, 60}, m.el(b).stretch = {1, 0};
    m.el(gap).stretch = {0, 1}, m.el(gap).order = -1;
    ui.layout(m.scene, {1920, 1080});
    CHECK(near2(at(panel).position, {710, 340}) && near2(at(b).size, {460, 60}) && near2(at(b).position, {730, 660}));
    CHECK(near2(at(a).position, {860, 600}) && near2(at(gap).position, {960 - at(gap).size.x * 0.5f, 360}) && std::abs(at(gap).size.y - 230) < 0.6f);
    CHECK(ui.items().back().entity == b && ui.interactive());
    m.el(gap).visible = false;
    m.el(panel).size  = {0, 0};  // as large as what is in it
    ui.layout(m.scene, {1920, 1080});
    CHECK(near2(at(panel).size, {240, 160}) && !ui.find(m.scene.id(gap)));
    m.el(panel).layout = UiElement::Layout::Row, m.el(b).size.x = 100, m.el(b).stretch = {};
    ui.layout(m.scene, {1920, 1080});
    CHECK(near2(at(panel).size, {350, 100}) && near2(at(b).position - at(a).position, {210, -5}));
    m.el(panel).enabled = false;
    ui.layout(m.scene, {1920, 1080});
    CHECK(!ui.interactive() && !at(a).enabled);
    m.el(panel).visible = false;
    ui.layout(m.scene, {1920, 1080});
    CHECK(ui.items().size() == 1);

    // Two times a hundred thousand levels would be too deep, but a hundred work.
    entt::entity deep = m.add(Kind::Panel);
    for (int i = 0; i < 100; ++i) deep = m.add(Kind::Panel, deep);
    ui.layout(m.scene, {1920, 1080});
    CHECK(ui.items().size() == 102);
}

void testText() {
    CHECK(font::decode("a\xC3\xA4\xE2\x82\xAC\xF0\x9F\x98\x80\xFF") == U"a\u00E4\u20AC\U0001F600\uFFFD");
    CHECK(font::glyph(U'W').advance > font::glyph(U'i').advance * 2.0f && font::glyph(U'x').drawn && !font::glyph(U' ').drawn);
    Menu               m;
    GameUi             ui;
    const entt::entity t = m.add(Kind::Text);
    m.el(t).text         = "Hello world";
    const auto size      = [&] { ui.layout(m.scene, {1920, 1080}); return ui.find(m.scene.id(t))->size; };
    const glm::vec2 one = size();
    CHECK(one.x > 130 && one.x < 190 && std::abs(one.y - font::lineHeight() * 32) < 0.1f);
    m.el(t).fontSize = 64;
    CHECK(near2(size(), one * 2.0f, 1.0f));
    m.el(t).fontSize = 32, m.el(t).size.x = one.x * 0.7f;  // only one word fits
    CHECK(near2(size(), {one.x * 0.7f, one.y * 2.0f}, 0.1f));
    m.el(t).size.x = 0, m.el(t).text = "a\nb\n\nc";
    CHECK(std::abs(size().y - one.y * 4.0f) < 0.1f);
    m.el(t).text = "ab \xC3\xA9";
    ui.layout(m.scene, {1920, 1080});
    const int  version = TextureLibrary::get(font::texture(0)).version;
    const auto quads   = ui.draw(m.scene, {100, 0});
    CHECK(quads.size() == 3 && quads[0].params.y == UiQuad::Character && quads[0].rect.x > 960 && quads[0].params.z == float(font::texture(0)) && quads[0].uv.x < quads[0].uv.z);
    CHECK(TextureLibrary::get(font::texture(0)).version == version);
    m.el(t).text = "\xD0\x96";  // a new character
    ui.layout(m.scene, {1920, 1080});
    ui.draw(m.scene, {});
    CHECK(TextureLibrary::get(font::texture(0)).version == version + 1);
    TextureLibrary::releaseUnused({});
    CHECK(TextureLibrary::get(font::texture(0)).loaded);
}

void testField() {
    Menu   m;
    GameUi ui;
    const entt::entity field = m.add(Kind::Field), button = m.add(Kind::Button);
    m.el(button).offset = {0, 200};
    std::vector<GameUi::Action> actions;
    const auto frame = [&](std::initializer_list<S> held, std::optional<glm::vec2> pointer = {}) {
        RawInput raw = keys(held);
        ui.layout(m.scene, {1920, 1080});
        ui.input(m.scene, raw, pointer, 0.016f, actions);
        return raw;
    };
    const glm::vec2 middle(960, 540), below(960, 740);
    ui.type(m.scene, "x", actions);
    CHECK(actions.empty() && m.el(field).text.empty());
    frame({}, middle), frame({S::MouseLeft}, middle), frame({}, middle);
    CHECK(ui.typing() == m.scene.id(field) && actions.empty());
    ui.type(m.scene, "Zo\xC3\xAB\xC3\xAB\b", actions);
    CHECK(m.el(field).text == "Zo\xC3\xAB" && actions.size() == 1 && actions[0].changed);
    CHECK(frame({S::W, S::Space, S::Escape}, middle)[static_cast<size_t>(S::W)] == 0.0f && ui.typing() && actions.size() == 1);  // the game doesn't get them, and they press nothing
    CHECK(!ui.draw(m.scene, {}).empty());
    ui.type(m.scene, std::string(500, 'a'), actions);
    CHECK(m.el(field).text.size() == 200);
    const auto quads = ui.draw(m.scene, {});  // stays within
    CHECK(std::ranges::all_of(quads, [&](const UiQuad& q) { return q.params.y != UiQuad::Character || (q.rect.x > 960 - 215 && q.rect.x + q.rect.z < 960 + 215); }));
    ui.type(m.scene, std::string(300, '\b') + "ok\n", actions);
    CHECK(m.el(field).text == "ok" && !ui.typing() && actions.size() == 4 && !actions[3].changed && actions[3].entity == m.scene.id(field));
    frame({S::Enter}, middle), frame({}, middle);
    CHECK(!ui.typing() && actions.size() == 4);
    std::string why;
    CHECK(ui.press(m.scene, m.scene.id(field), actions, why) && ui.typing());
    frame({}, below), frame({S::MouseLeft}, below);
    CHECK(!ui.typing());
    m.el(field).visible = false;
    ui.type(m.scene, "x", actions);
    CHECK(m.el(field).text == "ok");
}

// A list with more in it than fits.
void testScrolling() {
    Menu               m;
    GameUi             ui;
    const entt::entity list = m.add(Kind::Panel), below = m.add(Kind::Button);
    m.el(list).size = {400, 300}, m.el(list).padding = 20, m.el(list).gap = 10, m.el(list).scroll = true;
    m.el(below).offset = {0, 300};
    std::vector<entt::entity> rows;
    for (int i = 0; i < 20; ++i) rows.push_back(m.add(Kind::Button, list)), m.el(rows.back()).size = {300, 50};  // 20 * 60 - 10 = 1190 of which 260 are seen
    std::vector<GameUi::Action> actions;
    const auto                  at    = [&](entt::entity e) { return *ui.find(m.scene.id(e)); };
    const auto                  frame = [&](std::initializer_list<S> held, std::optional<glm::vec2> pointer = {}, float wheel = 0.0f) {
        RawInput raw                                  = keys(held);
        raw[static_cast<size_t>(S::MouseWheel)] = wheel;
        ui.layout(m.scene, {1920, 1080});
        ui.input(m.scene, raw, pointer, 0.016f, actions);
        ui.layout(m.scene, {1920, 1080});
        return raw;
    };
    const auto tap = [&](S s) { frame({s}), frame({}); };
    frame({});
    CHECK(at(list).content == 1190.0f && at(list).room == 260.0f && at(rows[0]).position.y == 410.0f && GameUi::seen(at(rows[0])) && !GameUi::seen(at(rows[10])));
    CHECK(ui.at({960, 435}, m.scene)->entity == rows[0] && ui.at({960, 850}, m.scene)->entity == below && ui.at({960, 760}, m.scene) == nullptr);  // rows that are scrolled away aren't there

    // The wheel, up to the end, and only over the list or while nothing else is meant.
    CHECK(frame({}, glm::vec2(960, 540), -1.0f)[static_cast<size_t>(S::MouseWheel)] == 0.0f && m.el(list).scrolled == 90.0f && at(rows[0]).position.y == 320.0f);
    frame({}, glm::vec2(960, 540), -100.0f);
    CHECK(m.el(list).scrolled == 930.0f && GameUi::seen(at(rows[19])));
    frame({}, glm::vec2(960, 540), 100.0f);
    CHECK(m.el(list).scrolled == 0.0f);

    // The bar, which is above the rows.
    const glm::vec2 bar(960 + 200 - 12, 390 + 20);
    frame({}, bar), frame({S::MouseLeft}, bar), frame({S::MouseLeft}, bar + glm::vec2(-300, 100));
    CHECK(m.el(list).scrolled > 300.0f && m.el(list).scrolled < 700.0f && actions.empty());
    frame({S::MouseLeft}, bar + glm::vec2(0, 900));
    CHECK(m.el(list).scrolled == 930.0f);
    frame({}, bar + glm::vec2(0, 900)), frame({}, glm::vec2(5, 5));
    CHECK(actions.empty());

    // Keys go through all rows, and only then to what is below.
    m.el(list).scrolled = 0.0f;
    for (int i = 0; i < 20; ++i) tap(S::Down);
    CHECK(ui.focused() == m.scene.id(rows[19]) && GameUi::seen(at(rows[19])) && m.el(list).scrolled == 930.0f);
    tap(S::Down);
    CHECK(ui.focused() == m.scene.id(below));
    tap(S::Up);
    CHECK(ui.focused() != m.scene.id(below) && GameUi::seen(*ui.find(ui.focused())));

    // Pictures and characters are cut off where the list ends.
    const auto quads = ui.draw(m.scene, {});
    size_t     cut   = 0;
    for (const UiQuad& q : quads) cut += q.clip.y == 390.0f && q.clip.w == 690.0f;
    CHECK(cut > 20 && quads.size() < 200);  // what cannot be seen at all is left out

    // Agents and scripts reach what is scrolled away.
    std::string why;
    m.el(list).scrolled = 0.0f;
    frame({});
    CHECK(ui.reachable(m.scene, at(rows[15])) && ui.press(m.scene, m.scene.id(rows[15]), actions, why) && actions.size() == 1);
    frame({});
    CHECK(GameUi::seen(at(rows[15])));
    m.el(list).scrolled = 1e9f;  // the end
    frame({});
    CHECK(GameUi::seen(at(rows[19])));

    // Only a long text: it is read with the same keys.
    for (const entt::entity e : rows) m.el(e).visible = false;
    m.el(below).visible = false;
    const entt::entity text = m.add(Kind::Text, list);
    m.el(text).stretch = {1, 0};
    for (int i = 0; i < 200; ++i) m.el(text).text += "many words ";
    m.el(list).scrolled = 0.0f;
    frame({});
    CHECK(ui.interactive() && at(list).content > 1000.0f);
    frame({}), tap(S::Down);
    CHECK(m.el(list).scrolled == 90.0f);
    m.el(text).text = "short";
    frame({});
    CHECK(!ui.interactive() && at(list).content == 0.0f);

    // Without a height it is as high as what is in it, but not higher than the screen.
    for (const entt::entity e : rows) m.el(e).visible = true;
    m.el(list).size = {400, 0};
    frame({});
    CHECK(at(list).size.y == 1080.0f && at(list).content > 1080.0f);
    // To the right.
    m.el(list).layout = UiElement::Layout::Row, m.el(list).size = {500, 100}, m.el(text).visible = false;
    m.el(list).scrolled = 0.0f;
    frame({}, glm::vec2(960, 540), -1.0f);
    CHECK(at(list).along == 0 && at(list).content == 20 * 310.0f - 10.0f && m.el(list).scrolled == 90.0f);
}

void testFonts() {
    std::string error;
    CHECK(font::load("", error) == 0 && font::load("C:/no such font.ttf", error) == -1 && !error.empty());
    const auto folder = std::filesystem::temp_directory_path() / "vulkan_engine_tests" / "fonts";
    std::filesystem::create_directories(folder);
    std::ofstream(folder / "broken.ttf", std::ios::binary) << "This is not a font, but it is long enough to be taken for one.";
    error.clear();
    CHECK(font::load(files::toUtf8(folder / "broken.ttf"), error) == -1 && error.find("not a font") != std::string::npos);
    std::error_code ec;
    const std::filesystem::path georgia = "C:/Windows/Fonts/georgia.ttf";
    if (!std::filesystem::exists(georgia, ec)) return;  // some computers have none
    const std::string file = files::normalized(files::toUtf8(folder / "own.ttf"));
    std::filesystem::copy_file(georgia, folder / "own.ttf", std::filesystem::copy_options::overwrite_existing);
    error.clear();
    const int own = font::load(file, error);
    CHECK(own > 0 && error.empty() && font::load(file, error) == own && font::glyph(U'W', own).advance != font::glyph(U'W').advance);
    CHECK(FontFile(files::read(file)).family() == "Georgia" && makePreview(file).thumbnail.width > 0 && isFontFile("a.OTF") && !isFontFile("a.txt"));
    // What it lacks comes from elsewhere.
    const FontFile roboto(files::read(file));
    CHECK(!roboto.has(U'\u4E2D'));
    if (std::filesystem::exists("C:/Windows/Fonts/msyh.ttc", ec)) CHECK(font::glyph(U'\u4E2D', own).drawn && font::glyph(U'\u4E2D', own).advance > 0.9f);
    // More characters than fit into one texture.
    std::set<int> pages;
    for (char32_t c = 0x21; c < 0x500; ++c) if (const font::Glyph& g = font::glyph(c, own); g.drawn) pages.insert(g.page);
    CHECK(pages.size() > 1 && font::texture(0) != font::texture(1) && font::texture(99) == -1);

    // In scenes, and in what is looked for.
    Menu               m;
    const entt::entity t = m.add(Kind::Text);
    m.el(t).text = "Wide", m.el(t).font = file, m.el(t).fontId = own;
    GameUi ui;
    ui.layout(m.scene, {1920, 1080});
    const float wide = ui.find(m.scene.id(t))->size.x;
    m.el(t).fontId   = 0;
    ui.layout(m.scene, {1920, 1080});
    CHECK(std::abs(ui.find(m.scene.id(t))->size.x - wide) > 0.5f);
    m.el(t).fontId = own, m.el(t).setKind(Kind::Button);
    CHECK(m.el(t).fontId == own);
    const std::string scene = files::toUtf8(folder / "a.scene");
    std::string       message;
    SceneState        state;
    Camera            camera;
    CHECK(saveScene(scene, m.scene.state(), camera, message) && loadScene(scene, state, camera, message));
    const auto& ui2 = state.entities.at(0).get<UiElement>();
    CHECK(ui2 && ui2->font == file && ui2->fontId == own && message.empty());
    CHECK(font::reload(file, error) && !font::reload("C:/other.ttf", error));
}

void testPointer() {
    Menu m;
    const entt::entity panel = m.add(Kind::Panel), start = m.add(Kind::Button, panel), sound = m.add(Kind::Slider, panel), full = m.add(Kind::Toggle, panel);
    m.el(sound).value = 0.5f, m.el(sound).step = 0.25f;
    const EntityId startId = m.scene.id(start);
    Runtime runtime(m.scene, m.camera);
    runtime.setScreen({960, 540});
    int clicks = 0;
    runtime.game().on(oryn::Event::Type::Click, runtime.game().entity(startId), [&](const oryn::Event&) { ++clicks; });
    const auto middle = [&](entt::entity e) { const auto* i = runtime.layoutUi().find(m.scene.id(e)); return (i->position + i->size * 0.5f) * runtime.ui().scale(); };
    const auto frame  = [&](RawInput raw, std::optional<glm::vec2> pointer) { runtime.update(0.02f, raw, pointer); };
    const auto last   = [&] { return runtime.events().empty() ? oryn::Event{} : runtime.events().back(); };
    m.scene.environment.input.actions.push_back({"Fire", InputAction::Kind::Button, {{S::MouseLeft, {1, 0}}, {S::Space, {1, 0}}}});

    // What is held down when the menu appears doesn't click it, and the game doesn't get clicks on it.
    frame(keys({S::MouseLeft}), middle(start));
    frame({}, middle(start));
    CHECK(clicks == 0 && runtime.ui().interactive() && !runtime.mouseLook() && !runtime.game().input().held("Fire"));
    frame(keys({S::MouseLeft}), middle(start));
    CHECK(clicks == 0 && runtime.ui().hovered() == startId && !runtime.game().input().held("Fire"));
    frame({}, middle(start));
    CHECK(clicks == 1 && last().type == oryn::Event::Type::Click && last().entity == startId && last().name == "Button 1");
    frame(keys({S::MouseLeft}), middle(start));  // let go somewhere else
    frame(keys({S::MouseLeft}), glm::vec2(1, 1));
    frame({}, glm::vec2(1, 1));
    CHECK(clicks == 1);
    frame(keys({S::MouseLeft}), middle(full));
    frame({}, middle(full));
    CHECK(m.el(full).value == 1.0f && last().type == oryn::Event::Type::Change && last().text == "1");
    frame(keys({S::MouseLeft}), middle(sound));
    frame(keys({S::MouseLeft}), middle(sound) + glm::vec2(45, 0));
    CHECK(m.el(sound).value == 0.75f && last().text == "0.75");
    frame(keys({S::MouseLeft}), middle(sound) + glm::vec2(500, 300));  // it still has the slider
    frame({}, middle(sound) + glm::vec2(500, 300));
    CHECK(m.el(sound).value == 1.0f);

    // Covered, disabled and hidden ones don't react.
    const entt::entity cover = m.add(Kind::Panel);
    m.el(cover).size = {1900, 1000};
    frame(keys({S::MouseLeft}), middle(start));
    frame({}, middle(start));
    std::string problem;
    CHECK(clicks == 1 && !runtime.click(startId, problem) && problem.find("covered") != std::string::npos);
    m.el(cover).visible = false, m.el(start).enabled = false;
    CHECK(!runtime.click(startId, problem) && problem.find("enabled") != std::string::npos);
    m.el(start).enabled = true;
    CHECK(runtime.click(startId, problem) && !runtime.click(m.scene.id(sound), problem) && !runtime.game().click(runtime.game().entity(99999)));
    frame({}, {});
    CHECK(clicks == 2);

    // The key that closes the menu reaches the game only when it is pressed again.
    m.el(panel).visible = false;
    frame(keys({S::MouseLeft}), glm::vec2(1, 1));
    CHECK(!runtime.ui().interactive() && runtime.game().input().held("Fire"));
}

void testKeys() {
    Menu m;
    const entt::entity panel = m.add(Kind::Panel), a = m.add(Kind::Button, panel), b = m.add(Kind::Button, panel), c = m.add(Kind::Slider, panel), side = m.add(Kind::Button);
    m.el(side).anchor = {0.95f, 0.5f};
    m.scene.environment.input.actions.push_back({"Fire", InputAction::Kind::Button, {{S::Space, {1, 0}}}});
    Runtime    runtime(m.scene, m.camera);
    const auto tap = [&](S s) { runtime.update(0.02f, keys({s})); runtime.update(0.02f, {}); };
    const auto id  = [&](entt::entity e) { return m.scene.id(e); };
    runtime.update(0.02f, keys({S::Down}));  // still held from the game
    runtime.update(0.02f, keys({S::Down}));
    runtime.update(0.02f, {});
    CHECK(runtime.ui().focused() == 0);
    tap(S::Down);
    CHECK(runtime.ui().focused() == id(a));
    tap(S::Down);
    CHECK(runtime.ui().focused() == id(b));
    tap(S::PadRight);
    CHECK(runtime.ui().focused() == id(side));
    tap(S::Left);
    CHECK(runtime.ui().focused() == id(b));
    int clicks = 0;
    runtime.game().on(oryn::Event::Type::Click, [&](const oryn::Event& e) { clicks += e.entity == id(b); });
    tap(S::Space);
    CHECK(clicks == 1 && !runtime.game().input().pressed("Fire"));
    tap(S::PadA);
    CHECK(clicks == 2);
    tap(S::Down);
    tap(S::Right);
    CHECK(runtime.ui().focused() == id(c) && std::abs(m.el(c).value - 0.55f) < 1e-4f);
    for (int i = 0; i < 60; ++i) runtime.update(0.02f, keys({S::Right}));  // held: repeats
    CHECK(m.el(c).value > 0.85f);
    runtime.update(0.02f, {}, glm::vec2(5, 5));
    runtime.update(0.02f, {}, glm::vec2(9, 5));
    CHECK(runtime.ui().focused() == 0);
    // Jumping with the key that has just closed the menu would be a surprise.
    runtime.update(0.02f, keys({S::Space}));
    m.el(panel).visible = m.el(side).visible = false;
    runtime.update(0.02f, keys({S::Space}));
    CHECK(!runtime.game().input().held("Fire"));
    runtime.update(0.02f, {});
    runtime.update(0.02f, keys({S::Space}));
    CHECK(runtime.game().input().held("Fire"));
}

void testTime() {
    Menu               m;
    const entt::entity ball = m.scene.add(PrimitiveType::Sphere, {0, 50, 0});
    const entt::entity ok   = m.add(Kind::Button);
    Runtime            runtime(m.scene, m.camera);
    int                fired = 0, clicks = 0, updates = 0;
    runtime.game().after(0.5f, [&] { ++fired; });
    runtime.game().onUpdate([&] { ++updates; });
    runtime.game().on(oryn::Event::Type::Click, [&](const oryn::Event&) { ++clicks; runtime.game().setTimeScale(0.5f); });
    runtime.game().setTimeScale(0.0f);
    runtime.step(1.0f);
    CHECK(m.scene.world(ball).position.y == 50.0f && fired == 0 && runtime.game().time() == 0.0f && updates == 60 && runtime.game().deltaTime() == 0.0f);
    std::string problem;
    CHECK(runtime.click(m.scene.id(ok), problem));
    runtime.step(1.0f);
    CHECK(clicks == 1 && std::abs(runtime.game().time() - 0.5f) < 0.02f && std::abs(m.scene.world(ball).position.y - 48.8f) < 0.15f);
}

void testUiFiles() {
    Menu m;
    for (int k = 0; k < static_cast<int>(Kind::Count); ++k) {
        const entt::entity e = m.add(static_cast<Kind>(k), k > 2 ? m.scene.entities()[0] : entt::entity{entt::null});
        UiElement&         u = m.el(e);
        u.anchor = {0.25f, 1}, u.offset = {-3, 4}, u.stretch = {0.5f, 0}, u.order = k - 2, u.text = "Zeile 1\nZeile 2", u.enabled = k % 2 == 0, u.color = {0.5f, 0.25f, 0.125f};
        if (k == 4 || k == 6) u.min = -1, u.max = 3, u.value = 2;
    }
    std::string error;
    SceneState  loaded;
    const auto  file = std::filesystem::temp_directory_path() / "oryn_ui_test.scene";
    CHECK(saveScene(file.string(), m.scene.state(), m.camera, error) && loadScene(file.string(), loaded, m.camera, error) && error.empty());
    std::filesystem::remove(file);
    CHECK(m.scene.matches(loaded));
    CHECK(*m.scene.find<UiElement>(m.scene.entities()[0]) == *loaded.entities[0].get<UiElement>());
}

}  // namespace

void testGameUi() {
    testLayout();
    testText();
    testField();
    testScrolling();
    testFonts();
    testPointer();
    testKeys();
    testTime();
    testUiFiles();
}

void benchGameUi() {
    Menu m;
    const entt::entity all = m.add(Kind::Panel);
    m.el(all).layout = UiElement::Layout::Free;
    for (int i = 0; i < 50; ++i) {
        const entt::entity row = m.add(Kind::Panel, all);
        for (int k = 0; k < 10; ++k) m.el(m.add(k % 2 ? Kind::Button : Kind::Text, row)).text = "Item " + std::to_string(i * k);
    }
    GameUi     ui;
    const auto start = std::chrono::steady_clock::now();
    size_t     quads = 0;
    for (int i = 0; i < 200; ++i) ui.layout(m.scene, {1920, 1080}), quads = ui.draw(m.scene, {}).size();
    std::cout << ui.items().size() << " elements, " << quads << " quads: " << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count() / 200 << " ms for each frame\n";
}
