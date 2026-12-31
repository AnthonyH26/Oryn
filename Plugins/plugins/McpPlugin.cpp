#include "plugins/McpPlugin.h"

#include "agent/EngineHost.h"

#include <GLFW/glfw3.h>
#include <imgui.h>

#include <algorithm>
#include <cfloat>
#include <ctime>

McpPlugin::McpPlugin(EngineHost& host)
    : host_(host), tools_(host), server_(AgentTools::definitions(), AgentTools::instructions(), [] { glfwPostEmptyEvent(); }) {
    tools_.wake = [] { glfwPostEmptyEvent(); };
}

bool McpPlugin::setEnabled(bool enabled, std::string& error) {
    if (enabled) return server_.start(port_, error);
    server_.stop();
    return true;
}

void McpPlugin::setPort(int port) {
    if (!enabled()) port_ = std::clamp(port, 1024, 65535);
}

void McpPlugin::load(const json& j) {
    setPort(j.value("port", kDefaultPort));
    tools_.readOnly     = j.value("readOnly", false);
    tools_.writeScripts = j.value("writeScripts", false);
}

void McpPlugin::save(json& j) const {
    j["port"]     = port_;
    j["readOnly"] = tools_.readOnly;
    j["writeScripts"] = tools_.writeScripts;
}

void McpPlugin::update() {
    tools_.update();
    if (!enabled()) return;
    server_.pump([this](const std::string& tool, const json& args, const McpServer::Respond& respond, const McpServer::Progress& progress) {
        tools_.call(tool, args, [this, respond](const json& result, const std::string& summary) {
            log(summary);
            respond(result);
        }, progress);
    });
}

void McpPlugin::log(const std::string& summary) {
    char              time[16] = "";
    const std::time_t now      = std::time(nullptr);
    std::tm           local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    std::strftime(time, sizeof(time), "%H:%M:%S", &local);
    activity_.push_front({time, summary, summary.rfind("failed", 0) == 0});
    if (activity_.size() > 100) activity_.pop_back();
}

std::string McpPlugin::url() const { return "http://127.0.0.1:" + std::to_string(port_) + "/mcp"; }

void McpPlugin::drawRibbon() {
    // Status: a dot and one line of text.
    const std::string client = server_.clientName();
    const std::string status = !enabled()        ? "Off"
                               : client.empty() ? "Waiting for an agent on port " + std::to_string(port_)
                                                : client + " connected";
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float  h = ImGui::GetFrameHeight();
    ImGui::Dummy(ImVec2(ui::px(8), h));
    ImGui::GetWindowDrawList()->AddCircleFilled(ImVec2(p.x + ui::px(4), p.y + h * 0.5f), ui::px(4),
                                                !enabled() ? ui::color::kFrameActive : client.empty() ? ui::color::kAccent : ui::color::kAxis[1]);
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", status.c_str());

    ImGui::SameLine(0.0f, ui::px(16));
    ImGui::SetNextItemWidth(ui::px(210));
    int access = tools_.readOnly ? 0 : tools_.writeScripts ? 2 : 1;
    if (ImGui::Combo("##access", &access, "Read-only\0Can edit\0Can edit and write scripts\0")) {
        tools_.readOnly     = access == 0;
        tools_.writeScripts = access == 2;
    }
    ImGui::SetItemTooltip("Read-only: the agent can look at the scene and take screenshots, but not change anything.\n"
                          "Scripts can do anything on this computer that you can, so only allow agents that you trust to write them.");

    ImGui::SameLine();
    if (ImGui::Button("Connect...")) ImGui::OpenPopup("connect");
    drawConnectPopup();

    ImGui::SameLine();
    if (ImGui::Button("Activity")) ImGui::OpenPopup("activity");
    drawActivityPopup();
    if (host_.scriptsWait()) {
        ImGui::SameLine();
        if (ImGui::Button("Allow scripts...")) host_.askAboutScripts();
        ImGui::SetItemTooltip("The scripts of this project don't run yet, and agents can't write any for it, because you have not been asked about them.");
    }
    if (const int steps = host_.agentSteps(); steps > 0) {
        ImGui::SameLine();
        if (ImGui::Button(steps == 1 ? "Undo its last step" : ("Undo its last " + std::to_string(steps) + " steps###undo").c_str())) for (int i = 0; i < steps; ++i) host_.undoEdit();
        ImGui::SetItemTooltip("Everything that agents have changed in the scene since you last changed something.\nRedo (Ctrl+Y) brings it back step by step");
    }
    if (enabled() && !activity_.empty()) {
        const Activity& last = activity_.front();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
        ImGui::PushStyleColor(ImGuiCol_Text, last.failed ? ui::color::kDanger : ui::color::kTextDim);
        ImGui::TextUnformatted(("Agent " + last.text).c_str());
        ImGui::PopStyleColor();
    }
}

void McpPlugin::drawConnectPopup() {
    if (!ImGui::BeginPopup("connect")) return;
    ui::sectionHeader("Connect an agent");
    ImGui::TextDisabled("Claude Code: run this once in a terminal, and turn the switch on.");
    std::string command = "claude mcp add --transport http vulkan-engine " + url();
    ImGui::SetNextItemWidth(ui::px(520));
    ImGui::InputText("##command", command.data(), command.size() + 1, ImGuiInputTextFlags_ReadOnly);
    ImGui::SameLine();
    if (ImGui::Button("Copy##command")) ImGui::SetClipboardText(command.c_str());

    ImGui::Dummy(ImVec2(0, ui::px(2)));
    ImGui::TextDisabled("Other MCP clients: add this address as a Streamable HTTP server.");
    std::string address = url();
    ImGui::SetNextItemWidth(ui::px(520));
    ImGui::InputText("##url", address.data(), address.size() + 1, ImGuiInputTextFlags_ReadOnly);
    ImGui::SameLine();
    if (ImGui::Button("Copy##url")) ImGui::SetClipboardText(address.c_str());

    ImGui::Dummy(ImVec2(0, ui::px(2)));
    ImGui::BeginDisabled(enabled());
    ui::propertyLabel("Port");
    ImGui::SetNextItemWidth(ui::px(100));
    ImGui::InputInt("##port", &portInput_, 0, 0);
    if (ImGui::IsItemDeactivatedAfterEdit()) setPort(portInput_);
    if (!ImGui::IsItemActive()) portInput_ = port_;  // shows what was accepted
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::TextDisabled(enabled() ? "Turn the switch off to change it." : "Press Enter to apply.");
    ImGui::TextDisabled("Only programs on this computer can connect.");
    ImGui::EndPopup();
}

void McpPlugin::drawActivityPopup() {
    if (!ImGui::BeginPopup("activity")) return;
    ui::sectionHeader("Agent activity");
    if (activity_.empty()) ImGui::TextDisabled("Nothing yet.");
    else if (ImGui::BeginChild("##list", ImVec2(ui::px(460), ui::px(260)))) {
        for (const Activity& a : activity_) {
            ImGui::TextDisabled("%s", a.time.c_str());
            ImGui::SameLine();
            ImGui::PushStyleColor(ImGuiCol_Text, a.failed ? ui::color::kDanger : ui::color::kText);
            ImGui::TextWrapped("%s", a.text.c_str());
            ImGui::PopStyleColor();
        }
    }
    if (!activity_.empty()) ImGui::EndChild();
    ImGui::EndPopup();
}
