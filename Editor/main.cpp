#include "assets/Files.h"
#include "core/Window.h"
#include "editor/Editor.h"
#include "render/Renderer.h"
#include "render/VulkanContext.h"
#include "scene/Camera.h"
#include "scene/Scene.h"

#include <chrono>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

int main(int argc, char** argv) {
    try {
        Window        window(1600, 900, "Vulkan Engine - Editor");
        VulkanContext context(window);
        Renderer      renderer(context, window);

        Scene scene;
        Camera camera;

        // Starter scene: a sun and the original wrap-around gradient cube, on a floor just below the grid lines.
        scene.startNew();
        const entt::entity cube = scene.add(PrimitiveType::Cube, {0.0f, 0.5f, 0.0f});
        scene.name(cube) = "Gradient Cube";
        scene.find<Surface>(cube)->gradient = true;
        const entt::entity ground = scene.add(PrimitiveType::Plane, {0.0f, -0.005f, 0.0f});
        scene.name(ground)            = "Ground";
        scene.transform(ground).scale = {20.0f, 1.0f, 20.0f};
        Surface& surface  = *scene.find<Surface>(ground);
        surface.color     = {0.42f, 0.44f, 0.48f};
        surface.roughness = 0.9f;
        scene.selected    = entt::null;

        Editor editor(context, window, renderer, scene, camera);

        // VulkanEngine.exe [MyGame.oryn or my.scene] [--mcp [port]]
        bool given = false;
        const std::vector<std::string> arguments = files::arguments(argc, argv);
        for (size_t i = 0; i < arguments.size(); ++i) {
            if (arguments[i] == "--mcp") {
                const int port = i + 1 < arguments.size() ? std::atoi(arguments[i + 1].c_str()) : 0;
                if (port > 0) ++i;
                editor.enableMcp(port);
            } else {
                const std::string& path = arguments[i];
                editor.openProjectOf(path);
                if (files::extension(path) == ".scene") editor.openScene(path);
                given = true;
            }
        }

        if (!given) editor.openLastProject();

        auto last = std::chrono::steady_clock::now();
        while (true) {
            window.pollEvents();
            if (window.shouldClose() && editor.allowClose()) break;
            if (window.isMinimized()) {
                window.waitEvents();  // don't spin while minimized
                editor.updateInBackground();
                continue;
            }
            const auto  now = std::chrono::steady_clock::now();
            const float dt  = std::chrono::duration<float>(now - last).count();
            last            = now;

            ImDrawData* ui = editor.frame(dt);
            renderer.drawFrame(scene, camera, editor.particles(), editor.gameUi(), ui);
        }
        vkDeviceWaitIdle(context.device);
    } catch (const std::exception& e) {
        std::cerr << "Fatal error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
