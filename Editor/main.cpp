#include "CommandLine.h"
#include "assets/Files.h"
#include "core/Window.h"
#include "editor/Editor.h"
#include "editor/EditorLog.h"
#include "render/Renderer.h"
#include "render/VulkanContext.h"
#include "scene/Camera.h"
#include "scene/Scene.h"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <exception>
#include <iostream>
#include <string>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#endif

namespace {

void showError(const std::string& text) {
#ifdef _WIN32
    MessageBoxW(nullptr, files::toPath(text).c_str(), L"Oryn", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
#else
    (void)text;
#endif
}

// Another editor with the same arguments, which goes on where this one has to end.
bool startAgain(std::vector<std::string> arguments) {
#ifdef _WIN32
    if (std::find(arguments.begin(), arguments.end(), "--recover") == arguments.end()) arguments.push_back("--recover");
    std::wstring program(32768, L'\0');
    program.resize(GetModuleFileNameW(nullptr, program.data(), static_cast<DWORD>(program.size())));
    std::wstring line = L"\"" + program + L"\"";
    for (const std::string& a : arguments) line += L" \"" + files::toPath(a).wstring() + L"\"";
    STARTUPINFOW        start{sizeof(start)};
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &start, &process)) return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
#else
    (void)arguments;
    return false;
#endif
}

void run(Window& window, Renderer& renderer, Editor& editor, Scene& scene, Camera& camera, bool hidden) {
    auto last = std::chrono::steady_clock::now();
    while (true) {
        window.pollEvents();
        if (hidden && window.shouldClose()) {  // nobody could answer a question
            editor.rescue();
            break;
        }
        if (window.shouldClose() && editor.allowClose()) break;
        if (window.isMinimized()) {
            window.waitEvents(editor.connected() ? 0.01 : 5.0);  // don't spin while minimized, but others may play along
            const auto now = std::chrono::steady_clock::now();
            editor.updateInBackground(std::chrono::duration<float>(now - last).count());
            last = std::chrono::steady_clock::now();
            continue;
        }
        const auto  now = std::chrono::steady_clock::now();
        const float dt  = std::chrono::duration<float>(now - last).count();
        last            = now;

        ImDrawData* ui = editor.frame(dt);
        renderer.drawFrame(scene, camera, editor.particles(), editor.gameUi(), ui);
    }
}

}  // namespace

int main(int argc, char** argv) {
    const std::vector<std::string> arguments = files::arguments(argc, argv);
    if (const std::optional<int> code = commandLine::run(arguments)) return *code;
    // For agents alone: everything works as with a window, also pictures.
    const bool hidden = std::find(arguments.begin(), arguments.end(), "--hidden") != arguments.end();
    editorLog::start();
    try {
        Window        window(1600, 900, "Oryn", false, hidden);
        VulkanContext context(window);
        Renderer      renderer(context, window);
        editorLog::write("Started, with " + context.deviceName);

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

        // VulkanEngine.exe [MyGame.oryn or my.scene] [--mcp [port]] [--hidden]; see CommandLine.h for more
        bool given = false, recover = false;
        for (size_t i = 0; i < arguments.size(); ++i) {
            if (arguments[i] == "--mcp") {
                const int port = i + 1 < arguments.size() ? std::atoi(arguments[i + 1].c_str()) : 0;
                if (port > 0) ++i;
                editor.enableMcp(port);
            } else if (arguments[i] == "--recover") {
                recover = true;  // see startAgain()
            } else if (arguments[i] == "--hidden") {
                continue;
            } else {
                const std::string& path = arguments[i];
                editor.openProjectOf(path);
                if (files::extension(path) == ".scene") editor.openScene(path);
                given = true;
            }
        }

        if (!given) editor.openLastProject();
        if (recover) editor.recoverLatest();
        if (hidden) {
            if (!editor.mcpRuns()) editor.enableMcp(0);
            if (!editor.mcpRuns()) throw std::runtime_error("The server for agents could not start; is its port in use? Choose another one with --mcp 8766");
            std::cout << "Agents can connect to " << editor.mcpAddress() << ". Ctrl+C ends it." << std::endl;
        }

        const auto began = std::chrono::steady_clock::now();
        try {
            run(window, renderer, editor, scene, camera, hidden);
        } catch (const std::exception& e) {
            const bool kept = editor.rescue();
            editorLog::write(std::string("Fatal error: ") + e.what());
            std::cerr << "Fatal error: " << e.what() << std::endl;
            // A new device needs everything on the graphics card anew, which is what a new start does. Not again and again, though.
            const bool lost = dynamic_cast<const DeviceLost*>(&e) != nullptr;
            const bool soon = recover && std::chrono::steady_clock::now() - began < std::chrono::minutes(1);
            if (!(lost && !soon && startAgain(arguments))) {
                if (!hidden) showError(std::string("The editor has to close because of an error:\n\n") + e.what() +
                          (kept ? "\n\nYour unsaved changes were kept. The editor offers them at the next start." : "") + "\n\nThere may be more in " + editorLog::file());
            }
            std::_Exit(1);  // without the usual clean-up, which could wait for the graphics card forever
        }
        vkDeviceWaitIdle(context.device);
    } catch (const std::exception& e) {
        std::cerr << "Fatal error: " << e.what() << "\n";
        editorLog::write(std::string("Fatal error: ") + e.what());
        if (!hidden) showError(std::string("The editor could not start:\n\n") + e.what());
        return 1;
    }
    return 0;
}
