// Tests of what is kept of unsaved changes for the case of a crash.
#include "assets/Files.h"
#include "editor/Recovery.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"

#include "check.h"

#include <filesystem>
#include <fstream>

void testRecovery() {
    namespace fs         = std::filesystem;
    const fs::path  root = fs::temp_directory_path() / fs::path(u8"oryn_recovery_tüst");
    std::error_code ec;
    fs::remove_all(root, ec);
    const std::string folder = files::toUtf8(root);

    Scene scene;
    scene.startNew();
    const entt::entity cube = scene.add(PrimitiveType::Cube, {1, 2, 3});
    scene.find<Surface>(cube)->colorMap.path = files::normalized(files::toUtf8(root / "textures/wood.png"));
    Camera camera;
    camera.target = {4, 5, 6};
    const SceneSnapshot first(scene, {});
    CHECK(first.state() == scene.state());

    const Recovery other(folder);
    CHECK(other.found().empty());
    {
        Recovery r(folder);
        CHECK(!r.kept() && r.save(first, camera, "C:/games/Level 1.scene", "C:/games/My Game.oryn") && r.kept());
        r.finish();
        CHECK(r.takeProblem().empty() && r.found().empty() && other.found().empty());  // it is still running
        scene.name(cube) = "Changed";
        CHECK(r.save(SceneSnapshot(scene, first), camera, "C:/games/Level 1.scene", "C:/games/My Game.oryn"));
    }  // ends without clear(), as in a crash
    {
        Recovery untitled(folder);
        untitled.save(first, camera, "", "");
        untitled.finish();
        untitled.clear();  // saved in the usual way
        CHECK(!untitled.kept() && untitled.save(first, camera, "", ""));  // and changed again
        untitled.clear();
    }
    const auto found = other.found();
    CHECK(found.size() == 1 && found[0].scene == "C:/games/Level 1.scene" && found[0].project == "C:/games/My Game.oryn" && found[0].time > 1700000000);
    if (found.size() != 1) return;
    SceneState  state;
    Camera      view;
    std::string message;
    CHECK(Recovery::load(found[0], state, view, message) && view.target == camera.target);
    CHECK(state.entities.size() == 2 && state.entities[1].name == "Changed");
    Scene back;
    back.load(state);
    CHECK(back.find<Surface>(back.entities()[1])->colorMap.path == scene.find<Surface>(cube)->colorMap.path);

    // Half-written ones are not offered, and nothing of others is deleted.
    fs::create_directories(root / "half");
    std::ofstream(root / "half/in_use") << "";
    std::ofstream(root / "half/about.json") << "{\"scene\": ";
    fs::create_directories(root / "mine");
    std::ofstream(root / "mine/about.json") << "{}";
    CHECK(other.found().size() == 1);
    std::ofstream(files::toPath(found[0].folder) / "notes.txt") << "mine";
    Recovery::discard(found[0]);
    CHECK(other.found().empty() && fs::exists(files::toPath(found[0].folder) / "notes.txt") && !fs::exists(files::toPath(found[0].folder) / "unsaved.scene"));

    // A folder that cannot be made is reported once.
    std::ofstream(root / "file") << "";
    Recovery blocked(files::toUtf8(root / "file"));
    blocked.save(first, camera, "", "");
    CHECK(!blocked.takeProblem().empty() && blocked.takeProblem().empty() && !blocked.kept());
    fs::remove_all(root, ec);
}
