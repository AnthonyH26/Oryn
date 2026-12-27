// How long animating many characters takes: engine_tests bench. Not one of the automatic tests, as it depends on the computer.
#include "animation/Animation.h"
#include "check.h"
#include "render/MeshLibrary.h"
#include "scene/Scene.h"

#include <chrono>
#include <cstdio>

void benchAnimation() {
    using Clock = std::chrono::steady_clock;
    for (const char* file : {"models/robot.glb", "characters/mannequin.glb"}) {
        std::string error;
        const int   id = MeshLibrary::load(files::toUtf8(files::toPath(TEST_DATA_DIR) / "../../assets" / file), error);
        CHECK(id >= 0);
        if (id < 0) continue;
        const Rig& rig = MeshLibrary::get(id).rig;
        for (const bool blended : {false, true}) {
            Scene scene;
            for (int i = 0; i < 5000; ++i) {
                const entt::entity e = scene.addModel(id, {float(i % 100), 0, float(i / 100)});
                Animator&          a = *scene.find<Animator>(e);
                AnimationState&    s = a.layers[0].states[0];
                s.clip               = rig.clips[size_t(i) % rig.clips.size()].name;
                if (!blended) continue;
                a.parameters = {{"speed", AnimationParameter::Kind::Number, 0.3f, ""}};
                s.name       = "Move";
                s.blendX     = "speed";
                s.points     = {{s.clip, {0, 0}}, {rig.clips[size_t(i + 1) % rig.clips.size()].name, {1, 0}}};
            }
            animation::start(scene);
            std::vector<animation::Fired> fired;
            for (int i = 0; i < 20; ++i) animation::update(scene, 1.0f / 60.0f, {}, fired);
            const auto start = Clock::now();
            int        frames = 0;
            for (; frames < 200 && Clock::now() - start < std::chrono::seconds(4); ++frames) animation::update(scene, 1.0f / 60.0f, {}, fired);
            const double ms = std::chrono::duration<double, std::milli>(Clock::now() - start).count() / frames;
            std::printf("%s, 5000 characters, %s: %.2f ms per frame\n", file, blended ? "2 clips blended" : "1 clip", ms);
        }
    }
}
