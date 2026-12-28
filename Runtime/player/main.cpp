// Plays games without the editor. A finished game is a copy of this program with the folder game/ beside it. Otherwise:
//     OrynPlayer.exe my.scene
//     OrynPlayer.exe MyGame.oryn
#include "assets/Files.h"
#include "audio/AudioOutput.h"
#include "core/Display.h"
#include "core/InputDevices.h"
#include "core/Window.h"
#include "project/Project.h"
#include "render/Renderer.h"
#include "render/VulkanContext.h"
#include "runtime/Runtime.h"
#include "scene/Scene.h"
#include "scene/SceneIO.h"
#include "script/Scripting.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <string>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace {

// The program has no console window of its own, but writes to the one it was started from, if any.
bool useConsole() {
#ifdef _WIN32
    if (const HANDLE out = GetStdHandle(STD_ERROR_HANDLE); out && out != INVALID_HANDLE_VALUE) return true;  // redirected
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) return false;
    FILE* file = nullptr;
    freopen_s(&file, "CONOUT$", "w", stdout);
    freopen_s(&file, "CONOUT$", "w", stderr);
    std::cout.clear();
    std::cerr.clear();
#endif
    return true;
}

void showError(const std::string& title, const std::string& text) {
#ifdef _WIN32
    MessageBoxW(nullptr, files::toPath(text).c_str(), files::toPath(title).c_str(), MB_OK | MB_ICONERROR);
#else
    (void)title;
    (void)text;
#endif
}

// Problems of a finished game, for whoever made it: in %LOCALAPPDATA%, because the game itself may be where nobody can write.
class ErrorLog {
public:
    explicit ErrorLog(std::string game) : game_(std::move(game)) {}

    void add(const std::string& text) {
        std::cerr << text << std::endl;
        if (game_.empty()) return;
        if (!file_.is_open()) {
#ifdef _WIN32
            file_.open(files::toPath(files::userFolder(game_)) / "errors.txt", std::ios::trunc);
#endif
        }
        if (lines_++ < 1000) file_ << text << std::endl;
    }

private:
    std::string   game_;
    std::ofstream file_;
    int           lines_ = 0;
};

}  // namespace

int main(int argc, char** argv) {
    const bool        console = useConsole();
    const std::string own     = files::toUtf8(files::toPath(files::programFolder()) / "game" / Project::kFinished);
    const std::vector<std::string> arguments = files::arguments(argc, argv);
    std::error_code   ec;
    const bool        finished = arguments.empty() && std::filesystem::exists(files::toPath(own), ec);
    std::string       title    = "Oryn Player";
    ErrorLog          log("");
    try {
        if (arguments.size() != 1 && !finished) throw std::runtime_error("Usage: OrynPlayer <file.oryn or file.scene>");
        const std::string argument = finished ? own : arguments[0];
        scripting::install();  // whoever starts a game with this wants its scripts to run
        Project     project;
        std::string path = argument;
        if (files::extension(argument) == ".scene") {
            title = files::toUtf8(files::toPath(argument).stem());
            if (const std::string file = findProject(argument); !file.empty()) project = loadProject(file);
        } else {
            project = loadProject(argument);
            title   = project.name;
            if (project.startScene.empty()) throw std::runtime_error("The project has no start scene");
            path = project.path(project.startScene);
        }
        if (finished) log = ErrorLog(project.name);
        project.use();
        Runtime::keepSaves(savedGamesFolder(project, path, finished), project.folder);
        Runtime::keepSettings(project.allSettings(), playerSettingsFile(project, path, finished));
        const GameSettings wanted = Runtime::savedSettings();

        Window        window(project.window.width, project.window.height, title.c_str(), wanted.on(GameSettings::kFullscreen));
        VulkanContext context(window);
        Renderer      renderer(context, window);
        SceneState    state;
        Scene         scene;
        Camera        camera;
        std::string   message;
        if (!loadScene(path, state, camera, message)) throw std::runtime_error("Could not open " + path + ": " + message);
        if (!message.empty()) log.add(message);
        scene.load(std::move(state));

        std::vector<GameSetting> settings = project.allSettings();  // now with what this display can do
        for (GameSetting& s : settings) if (s.name == GameSettings::kResolution) s.options = displayResolutions(window);
        Runtime::keepSettings(std::move(settings), playerSettingsFile(project, path, finished));

        InputDevices devices(window);
        AudioOutput  output;
        Runtime      runtime(scene, camera, &output, path);
        Display      display(window, renderer, project.window.width, project.window.height);
        runtime.freeUnused         = true;
        renderer.settings.gameView = true;

        bool     escape = false, clicked = true, free = false;  // free: the user wants the pointer
        uint64_t told   = 0;
        auto last = std::chrono::steady_clock::now();
        while (!window.shouldClose() && !runtime.quitRequested()) {
            window.pollEvents();
            display.apply(runtime.settings());
            if (window.isMinimized()) {
                devices.captureMouse(false);
                runtime.audio().setRunning(false);
                window.waitEvents();
                last = std::chrono::steady_clock::now();  // nothing happens in the meantime
                continue;
            }
            // Esc frees the mouse, unless the game uses it, and a click catches it again. A menu needs the pointer, too.
            const bool escapeNow  = glfwGetKey(window.handle(), GLFW_KEY_ESCAPE) == GLFW_PRESS;
            const bool clickedNow = glfwGetMouseButton(window.handle(), GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
            if ((escapeNow && !escape && !scene.environment.input.uses(InputSource::Escape)) || !devices.focused()) free = true;
            else if (clickedNow && !clicked) free = false;
            devices.captureMouse(!free && !runtime.ui().interactive());
            escape  = escapeNow;
            clicked = clickedNow;

            const auto  now = std::chrono::steady_clock::now();
            const float dt  = std::chrono::duration<float>(now - last).count();
            last            = now;
            runtime.audio().setRunning(true);
            const int changes = runtime.sceneChanges();
            const VkExtent2D size = window.framebufferExtent();
            runtime.setScreen({size.width, size.height});
            runtime.update(dt, devices.read(), devices.mouseCaptured() ? std::nullopt : std::optional(devices.pointer()));
            if (runtime.sceneChanges() != changes) last = std::chrono::steady_clock::now();  // loading is not a part of the game's time

            // What scripts print, and what goes wrong.
            const auto&    events = runtime.events();
            const uint64_t first  = runtime.eventCount() - events.size();
            for (size_t i = static_cast<size_t>(std::max(told, first) - first); i < events.size(); ++i) {
                if (events[i].type == oryn::Event::Type::Log) std::cout << events[i].text << std::endl;
                else if (events[i].type == oryn::Event::Type::Error) log.add(events[i].text);
            }
            told = runtime.eventCount();

            renderer.settings.hidden = runtime.cameras().hiddenNow(scene);
            renderer.drawFrame(scene, camera, runtime.particles(), {runtime.layoutUi().draw(scene, {0.0f, 0.0f}), {{0, 0}, size}}, nullptr);
            display.wait();
        }
        vkDeviceWaitIdle(context.device);
    } catch (const std::exception& e) {
        log.add(std::string("Fatal error: ") + e.what());
        if (!console || finished) showError(title, e.what());
        return 1;
    }
    return 0;
}
