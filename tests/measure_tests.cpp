// Comparing how fast scenes are, and the scenes in tests/speed. Measuring itself needs a graphics card.
#include "check.h"
#include "measure/Measure.h"
#include "scene/Camera.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"

#include <string>

namespace {

void testResults() {
    measure::Numbers best{{"game", 2.0}, {"graphics", 5.0}};
    measure::keepBest(best, {{"game", 1.5}, {"graphics", 6.0}, {"gpuMemory", 200.0}});
    CHECK(best["game"] == 1.5 && best["graphics"] == 5.0 && best["gpuMemory"] == 200.0);

    measure::Results before;
    before.computer = "One, driver 1", before.width = 1920, before.height = 1080, before.quality = "High";
    before.scenes   = {{"scenes/A.scene", {{"game", 1.0}, {"drawing", 0.1}, {"graphics", 5.0}, {"graphicsShadows", 0.5}, {"loading", 20.0}, {"gpuMemory", 200.0}}}, {"scenes/Gone.scene", {{"game", 1.0}}}};
    const measure::Results again = measure::fromJson(measure::toJson(before));
    CHECK(again.computer == before.computer && again.width == 1920 && again.height == 1080 && again.quality == "High" && again.scenes == before.scenes);
    bool refused = false;
    try {
        measure::fromJson({{"version", 6}, {"entities", nlohmann::json::array()}});
    } catch (const std::exception&) {
        refused = true;
    }
    CHECK(refused);

    measure::Results now = before;
    CHECK(measure::worse(before, now).empty());
    measure::Numbers& a = now.scenes["scenes/A.scene"];
    a = {{"game", 1.1}, {"drawing", 0.2}, {"graphics", 5.5}, {"graphicsShadows", 3.0}, {"loading", 90.0}, {"gpuMemory", 215.0}};
    CHECK(measure::worse(before, now).empty());  // by chance, too little to matter, only told, or not much
    a["graphics"] = 6.0, a["gpuMemory"] = 300.0;
    now.scenes["scenes/New.scene"] = {{"game", 50.0}};
    const auto worse = measure::worse(before, now);
    CHECK(worse.size() == 2 && worse[0] == "scenes/A.scene: graphics 6.00 ms instead of 5.00" && worse[1] == "scenes/A.scene: gpuMemory 300 MB instead of 200");
}

void testSpeedScenes() {
    const Project project = loadProject(std::string(TEST_DATA_DIR) + "/../speed/Speed.oryn");
    const auto    scenes  = project.scenes();
    CHECK(scenes.size() == 5);
    for (const std::string& name : scenes) {
        SceneState  state;
        Camera      camera;
        std::string message;
        const bool  opened = loadScene(project.path(name), state, camera, message);
        if (!opened || !message.empty()) std::cout << name << ": " << message << std::endl;
        CHECK(opened && message.empty());
        Scene scene;
        scene.load(std::move(state));
        CHECK(scene.registry().view<GameCamera>().size() == 1 && scene.registry().view<Scripts>().size() >= 1);
    }
}

}  // namespace

void testMeasuring() {
    testResults();
    testSpeedScenes();
}
