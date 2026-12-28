// Plays a scene without the editor: OrynPlayer.exe my.scene
#include "audio/AudioOutput.h"
#include "core/InputDevices.h"
#include "core/Window.h"
#include "render/MeshLibrary.h"
#include "render/Renderer.h"
#include "render/VulkanContext.h"
#include "runtime/Runtime.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "script/Scripting.h"

#include <chrono>
#include <exception>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc != 2) {
        std::cerr << "Usage: OrynPlayer <file.scene>\n";
        return 2;
    }
    try {
        const std::string path = MeshLibrary::toUtf8(argv[1]);  // argv is in the encoding of the system
        scripting::install();  // whoever starts a game with this wants its scripts to run
        SceneState        state;
        Scene             scene;
        Camera            camera;
        std::string       message;
        if (!loadScene(path, state, camera, message)) throw std::runtime_error("could not open " + path + ": " + message);
        if (!message.empty()) std::cerr << message << "\n";
        scene.load(std::move(state));

        Window        window(1280, 720, MeshLibrary::toUtf8(MeshLibrary::toPath(path).stem()).c_str());
        VulkanContext context(window);
        Renderer      renderer(context, window);
        InputDevices  devices(window);
        AudioOutput   output;
        Runtime       runtime(scene, camera, &output);
        renderer.settings.gameView = true;

        bool escape = false, clicked = true;
        devices.captureMouse(devices.focused());
        auto last = std::chrono::steady_clock::now();
        while (!window.shouldClose()) {
            window.pollEvents();
            if (window.isMinimized()) {
                devices.captureMouse(false);
                runtime.audio().setRunning(false);
                window.waitEvents();
                last = std::chrono::steady_clock::now();  // nothing happens in the meantime
                continue;
            }
            // Esc frees the mouse, a click catches it again.
            const bool escapeNow  = glfwGetKey(window.handle(), GLFW_KEY_ESCAPE) == GLFW_PRESS;
            const bool clickedNow = glfwGetMouseButton(window.handle(), GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
            if ((escapeNow && !escape) || !devices.focused()) devices.captureMouse(false);
            else if (clickedNow && !clicked) devices.captureMouse(true);
            escape  = escapeNow;
            clicked = clickedNow;

            const auto  now = std::chrono::steady_clock::now();
            const float dt  = std::chrono::duration<float>(now - last).count();
            last            = now;
            runtime.audio().setRunning(true);
            runtime.update(dt, devices.read());

            renderer.settings.hidden = runtime.cameras().hiddenNow(scene);
            renderer.drawFrame(scene, camera, nullptr);
        }
        vkDeviceWaitIdle(context.device);
    } catch (const std::exception& e) {
        std::cerr << "Fatal error: " << e.what() << "\n";
        return 1;
    }
    return 0;
}
