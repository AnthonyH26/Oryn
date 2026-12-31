#include "measure/TestPictures.h"

#include "assets/Files.h"
#include "assets/Image.h"
#include "core/Window.h"
#include "render/Renderer.h"
#include "render/VulkanContext.h"
#include "runtime/Runtime.h"
#include "scene/Camera.h"
#include "scene/Scene.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <thread>

namespace {

constexpr int kWidth = 1920, kHeight = 1080;

class TestPictures : public gametest::Pictures {
public:
    TestPictures() : window_(kWidth, kHeight, "Oryn", false, true), context_(window_), renderer_(context_, window_) {
        window_.setMode(false, kWidth, kHeight, true);
        window_.pollEvents();
        renderer_.setQuality(Quality::of(*Quality::find("High")));
        renderer_.setVsync(false);
        renderer_.settings.gameView = true;
    }
    ~TestPictures() override { vkDeviceWaitIdle(context_.device); }

    void show(Runtime& game, Scene& scene, Camera& camera) override {
        window_.pollEvents();
        const VkExtent2D size     = window_.framebufferExtent();
        const auto       quads    = game.layoutUi().draw(scene, {0.0f, 0.0f});
        renderer_.settings.hidden = game.cameras().hiddenNow(scene);
        renderer_.drawFrame(scene, camera, game.particles(), {quads, {{0, 0}, size}}, nullptr);
    }

    void keep(Runtime& game, Scene& scene, Camera& camera, const std::string& file) override {
        // The time of the game stands still meanwhile. First what is still being loaded gets the time it needs.
        const int settle = shown_ ? 4 : 90;
        shown_           = true;
        for (int i = 0; i < settle; ++i) {
            show(game, scene, camera);
            if (settle > 4) std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        bool          done = false;
        std::string   problem;
        CapturedImage taken;
        renderer_.captureNextFrame({{0, 0}, window_.framebufferExtent()}, [&](const CapturedImage& image, const std::string& error) { taken = image, problem = error, done = true; });
        for (int i = 0; i < 100 && !done; ++i) show(game, scene, camera);
        if (!done) problem = "the graphics card did not answer";
        if (!problem.empty()) throw std::runtime_error("no picture: " + problem);
        Image image;
        image.width = taken.width, image.height = taken.height;
        image.rgba.reserve(taken.rgb.size() / 3 * 4);
        for (size_t i = 0; i + 2 < taken.rgb.size(); i += 3) image.rgba.insert(image.rgba.end(), {taken.rgb[i], taken.rgb[i + 1], taken.rgb[i + 2], 255});
        const std::vector<uint8_t> png  = encodePng(image);
        const auto                 path = files::toPath(file);
        std::error_code            ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(png.data()), static_cast<std::streamsize>(png.size()));
        if (!out.flush()) throw std::runtime_error("could not write " + file);
    }

private:
    Window        window_;
    VulkanContext context_;
    Renderer      renderer_;
    bool          shown_ = false;
};

}  // namespace

std::unique_ptr<gametest::Pictures> makeTestPictures() { return std::make_unique<TestPictures>(); }
