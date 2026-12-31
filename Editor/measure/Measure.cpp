#include "measure/Measure.h"

#include "assets/Files.h"
#include "core/Window.h"
#include "render/Renderer.h"
#include "render/VulkanContext.h"
#include "runtime/Runtime.h"
#include "scene/Camera.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <numeric>
#include <stdexcept>
#include <thread>

namespace measure {
namespace {

using Clock = std::chrono::steady_clock;
double since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

constexpr int   kWidth = 1920, kHeight = 1080;
constexpr int   kBefore = 120, kFrames = 300;  // the first ones fill caches
constexpr int   kRounds = 5, kMoreRounds = 10;  // more if something seems slower: laptops share their power between processor and graphics card, a bit differently each time
constexpr float kStep   = 1.0f / 60.0f;

// The average without the highest and the lowest tenth: neither single hitches count, nor on which side of a change the middle one is.
double usual(std::vector<double>& v) {
    std::sort(v.begin(), v.end());
    const auto cut = static_cast<ptrdiff_t>(v.size() / 10);
    return std::accumulate(v.begin() + cut, v.end() - cut, 0.0) / static_cast<double>(static_cast<ptrdiff_t>(v.size()) - 2 * cut);
}

// What one frame in a hundred takes longer than: this is what one feels as a hitch.
double worst(std::vector<double>& v) {
    std::sort(v.begin(), v.end());
    return v[v.size() - 1 - v.size() / 100];
}

std::string processor() {
#ifdef _WIN32
    if (const char* name = std::getenv("PROCESSOR_IDENTIFIER")) return std::string(name) + ", " + std::to_string(std::thread::hardware_concurrency()) + " threads";
#endif
    return std::to_string(std::thread::hardware_concurrency()) + " threads";
}

class Stage {
public:
    explicit Stage(const Options& options) : window_(kWidth, kHeight, "Oryn", false, true), context_(window_), renderer_(context_, window_) {
        window_.setMode(false, kWidth, kHeight, true);
        window_.pollEvents();
        const auto level = Quality::find(options.quality.empty() ? "High" : options.quality);
        if (!level) throw std::invalid_argument("There is no quality " + options.quality);
        renderer_.setQuality(Quality::of(*level));
        renderer_.setVsync(false);
        renderer_.settings.gameView = true;
        const VkExtent2D            size = window_.framebufferExtent();
        VkPhysicalDeviceProperties  properties;
        vkGetPhysicalDeviceProperties(context_.physicalDevice, &properties);
        results.computer = context_.deviceName + ", driver " + std::to_string(properties.driverVersion) + "; " + processor();
        results.width    = static_cast<int>(size.width);
        results.height   = static_cast<int>(size.height);
        results.quality  = Quality::name(*level);
    }
    ~Stage() { vkDeviceWaitIdle(context_.device); }

    Numbers play(const std::string& path) {
        const auto  start = Clock::now();
        SceneState  state;
        Scene       scene;
        Camera      camera;
        std::string message;
        if (!loadScene(path, state, camera, message, true)) throw std::runtime_error("Could not open " + path + ": " + message);
        scene.load(std::move(state));
        Runtime runtime(scene, camera, nullptr, path);
        runtime.freeUnused   = true;
        runtime.keepsNothing = true;
        const VkExtent2D size = window_.framebufferExtent();
        runtime.setScreen({size.width, size.height});

        std::map<std::string, std::vector<double>> all;
        Numbers                                    numbers;
        for (int i = 0; i < kBefore + kFrames; ++i) {
            window_.pollEvents();
            const auto before = Clock::now();
            runtime.update(kStep, {});
            if (runtime.quitRequested()) throw std::runtime_error(path + " ends the game by itself, " + std::to_string(i / 60) + " seconds after its start");
            const auto   quads = runtime.layoutUi().draw(scene, {0.0f, 0.0f});
            const double game  = since(before);
            renderer_.settings.hidden = runtime.cameras().hiddenNow(scene);
            renderer_.drawFrame(scene, camera, runtime.particles(), {quads, {{0, 0}, size}}, nullptr);
            if (i == 0) numbers["loading"] = since(start);
            if (i < kBefore) continue;
            const RenderStats& r = renderer_.stats();
            all["game"].push_back(game);
            all["drawing"].push_back(r.cpuMs);
            all["graphics"].push_back(r.gpuMs);
            all["graphicsShadows"].push_back(r.gpuShadowMs);
            all["graphicsScene"].push_back(r.gpuSceneMs);
            all["graphicsEffects"].push_back(r.gpuEffectsMs);
            all["graphicsPictures"].push_back(r.gpuPicturesMs);
        }
        for (auto& [name, values] : all) numbers[name] = usual(values);
        numbers["gameWorst"]     = worst(all["game"]);
        numbers["graphicsWorst"] = worst(all["graphics"]);
        numbers["gpuMemory"] = static_cast<double>(renderer_.stats().gpuMemoryUsed) / 1048576.0;
        for (const oryn::Event& e : runtime.events()) if (e.type == oryn::Event::Type::Error) throw std::runtime_error(path + ": " + e.text);
        return numbers;
    }

    Results results;

private:
    Window        window_;
    VulkanContext context_;
    Renderer      renderer_;
};

void tell(const std::string& name, const Numbers& n) {
    char line[256];
    std::snprintf(line, sizeof(line), "%-28s game %6.2f ms   drawing %6.2f ms   graphics %6.2f ms (shadows %.2f, scene %.2f, effects %.2f)   worst %.1f + %.1f ms   %.0f MB   loaded in %.0f ms", name.c_str(), n.at("game"), n.at("drawing"),
                  n.at("graphics"), n.at("graphicsShadows"), n.at("graphicsScene"), n.at("graphicsEffects"), n.at("gameWorst"), n.at("graphicsWorst"), n.at("gpuMemory"), n.at("loading"));
    std::cout << line << std::endl;
}

Results read(const std::string& path) {
    std::ifstream file(files::toPath(path), std::ios::binary);
    if (!file) throw std::runtime_error("Could not open " + path);
    return fromJson(nlohmann::json::parse(file));
}

}  // namespace

bool run(const Options& options) {
    Results before;
    if (!options.compare.empty()) before = read(options.compare);

    const Project& project = options.project;
    project.use();
    Runtime::keepSettings(project.allSettings(), "");
    Runtime::keepTexts(project.texts.empty() ? "" : project.path(project.texts));
    std::vector<std::string> scenes = options.scenes;
    if (scenes.empty()) scenes = project.scenes();
    if (scenes.empty()) throw std::runtime_error("The project has no scenes");

    Stage    stage(options);
    Results& now = stage.results;
    if (!options.compare.empty() && (now.computer != before.computer || now.width != before.width || now.height != before.height || now.quality != before.quality)) {
        throw std::runtime_error("The earlier results can't be compared. They are from " + before.computer + ", " + std::to_string(before.width) + " x " + std::to_string(before.height) + ", " + before.quality + ";\nnow it is " + now.computer +
                                 ", " + std::to_string(now.width) + " x " + std::to_string(now.height) + ", " + now.quality);
    }
    std::cout << now.computer << "\n" << now.width << " x " << now.height << ", " << now.quality << std::endl;
    const auto rounds = [&](const std::string& scene, int count) {
        for (int i = 0; i < count; ++i) keepBest(now.scenes[scene], stage.play(project.path(scene)));
    };
    std::vector<std::string> slower;
    for (const std::string& scene : scenes) {
        rounds(scene, kRounds);
        const auto check = [&] {
            Results one;
            one.scenes[scene] = now.scenes[scene];
            return worse(before, one);
        };
        std::vector<std::string> found = check();
        for (int i = 0; i < kMoreRounds && !found.empty(); ++i) rounds(scene, 1), found = check();
        tell(scene, now.scenes[scene]);
        slower.insert(slower.end(), found.begin(), found.end());
    }
    if (!options.output.empty()) {
        std::ofstream file(files::toPath(options.output), std::ios::binary | std::ios::trunc);
        file << toJson(now).dump(2) << "\n";
        if (!file.flush()) throw std::runtime_error("Could not write " + options.output);
        std::cout << "Written to " << options.output << std::endl;
    }
    if (options.compare.empty()) return true;
    for (const std::string& line : slower) std::cout << "SLOWER  " << line << std::endl;
    for (const std::string& scene : scenes) if (!before.scenes.contains(scene)) std::cout << "New, so there is nothing to compare: " << scene << std::endl;
    if (slower.empty()) std::cout << "Nothing is slower than before" << std::endl;
    return slower.empty();
}

}  // namespace measure
