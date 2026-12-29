#include "plugins/PluginManager.h"

#include "agent/EngineHost.h"
#include "plugins/McpPlugin.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <cmath>
#include "assets/Files.h"

#include <fstream>

namespace {
std::filesystem::path settingsFile() { return files::settingsFile("editor_plugins.json"); }
}

PluginManager::PluginManager(EngineHost& host) : host_(host) {
    plugins_.push_back(std::make_unique<McpPlugin>(host));

    std::ifstream      file(settingsFile(), std::ios::binary);
    const Plugin::json j = file ? Plugin::json::parse(file, nullptr, false) : Plugin::json();
    if (j.is_object()) {
        try {
            showRibbon_ = j.value("showRibbon", true);
            for (auto& p : plugins_) {
                const Plugin::json own = j.value(p->id(), Plugin::json::object());
                p->load(own);
                if (own.value("enabled", false)) toggle(*p);
            }
        } catch (const std::exception&) {
            host_.notify("Some plugin settings could not be read", true);
        }
    }
    saved_ = settings();
}

PluginManager::~PluginManager() = default;

Plugin::json PluginManager::settings() const {
    Plugin::json j = {{"showRibbon", showRibbon_}};
    for (const auto& p : plugins_) {
        Plugin::json own = {{"enabled", p->enabled()}};
        p->save(own);
        j[p->id()] = own;
    }
    return j;
}

void PluginManager::saveIfChanged() {
    Plugin::json now = settings();
    if (now == saved_) return;
    saved_ = std::move(now);
    std::ofstream(settingsFile(), std::ios::binary) << saved_.dump(2) << '\n';
}

void PluginManager::toggle(Plugin& plugin) {
    std::string error;
    if (!plugin.setEnabled(!plugin.enabled(), error)) host_.notify(std::string(plugin.name()) + " could not be turned on: " + error, true);
}

void PluginManager::enableMcp(int port) {
    for (auto& p : plugins_) {
        auto* mcp = dynamic_cast<McpPlugin*>(p.get());
        if (!mcp) continue;
        if (port > 0 && mcp->enabled() && mcp->port() != port) toggle(*mcp);
        if (port > 0) mcp->setPort(port);
        if (!mcp->enabled()) toggle(*mcp);
    }
    saved_ = settings();  // not a choice to remember
}

std::string PluginManager::mcpAddress() const {
    for (const auto& p : plugins_) if (const auto* mcp = dynamic_cast<const McpPlugin*>(p.get()); mcp && mcp->enabled()) return mcp->url();
    return "";
}

void PluginManager::update() {
    for (auto& p : plugins_) p->update();
}

void PluginManager::drawMenu() {
    ImGui::MenuItem("Show Ribbon", nullptr, &showRibbon_);
    ImGui::Separator();
    for (auto& p : plugins_) {
        if (ImGui::MenuItem(p->name(), nullptr, p->enabled())) toggle(*p);
        ImGui::SetItemTooltip("%s", p->description());
    }
}

void PluginManager::drawRibbon() {
    if (showRibbon_) {
        const float            height = ui::px(42);
        const ImGuiWindowFlags flags  = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                                       ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing;
        ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::color::kPanel);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui::px(12), ui::px(6)));
        const bool visible = ImGui::BeginViewportSideBar("##plugins", ImGui::GetMainViewport(), ImGuiDir_Up, height, flags);
        ImGui::PopStyleVar();  // popups keep the normal padding
        ImGui::PopStyleColor();
        if (visible) {
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Plugins");
            for (auto& p : plugins_) {
                ImGui::PushID(p->id());
                ImGui::SameLine(0.0f, ui::px(20));
                const ImVec2 at = ImGui::GetCursorScreenPos();
                const float  h  = ImGui::GetFrameHeight();
                ImGui::Dummy(ImVec2(ui::px(18), h));
                ui::drawIcon(ImGui::GetWindowDrawList(), p->icon(), ImVec2(at.x + ui::px(9), at.y + h * 0.5f), ui::px(18),
                             p->enabled() ? ui::color::kAccent : ui::color::kTextDim);
                ImGui::SameLine();
                ImGui::PushFont(ui::headingFont());
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(p->name());
                ImGui::PopFont();
                ImGui::SetItemTooltip("%s", p->description());
                ImGui::SameLine();
                if (ui::toggle("##enabled", p->enabled())) toggle(*p);
                ImGui::SetItemTooltip(p->enabled() ? "Turn off" : "Turn on");
                ImGui::SameLine(0.0f, ui::px(16));
                p->drawRibbon();
                ImGui::PopID();
            }
        }
        ImGui::End();
    }
    saveIfChanged();
}
