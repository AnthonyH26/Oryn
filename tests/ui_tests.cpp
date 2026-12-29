// Menus and displays of games: layout, text, pointer, keyboard, events and files.
#include "Check.h"

#include "render/TextureLibrary.h"
#include "runtime/Runtime.h"
#include "scene/SceneIO.h"
#include "ui/Font.h"
#include "ui/GameUi.h"

#include <algorithm>
#include <chrono>
#include <iostream>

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
    const int  version = TextureLibrary::get(font::texture()).version;
    const auto quads   = ui.draw(m.scene, {100, 0});
    CHECK(quads.size() == 3 && quads[0].params.y == UiQuad::Character && quads[0].rect.x > 960 && quads[0].params.z == float(font::texture()) && quads[0].uv.x < quads[0].uv.z);
    CHECK(TextureLibrary::get(font::texture()).version == version);
    m.el(t).text = "\xD0\x96";  // a new character
    ui.layout(m.scene, {1920, 1080});
    ui.draw(m.scene, {});
    CHECK(TextureLibrary::get(font::texture()).version == version + 1);
    TextureLibrary::releaseUnused({});
    CHECK(TextureLibrary::get(font::texture()).loaded);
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
