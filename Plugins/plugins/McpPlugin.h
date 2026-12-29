#pragma once

#include "agent/AgentTools.h"
#include "agent/McpServer.h"
#include "plugins/Plugin.h"

#include <deque>
#include <string>

class EngineHost;

// Lets AI agents see and control the engine through the Model Context Protocol.
class McpPlugin : public Plugin {
public:
    explicit McpPlugin(EngineHost& host);

    const char* id() const override { return "mcp"; }
    const char* name() const override { return "AI Agent"; }
    const char* description() const override {
        return "Lets an AI agent on this computer, such as Claude, see and edit the scene (MCP server)";
    }
    ui::Icon icon() const override { return ui::Icon::Agent; }

    bool enabled() const override { return server_.running(); }
    bool setEnabled(bool enabled, std::string& error) override;
    void update() override;
    void drawRibbon() override;
    void load(const json& j) override;
    void save(json& j) const override;

    void setPort(int port);
    int  port() const { return port_; }
    std::string url() const;

private:
    struct Activity {
        std::string time, text;
        bool        failed = false;
    };

    void        log(const std::string& summary);
    void        drawConnectPopup();
    void        drawActivityPopup();

    static constexpr int kDefaultPort = 8765;

    EngineHost&          host_;
    AgentTools           tools_;
    McpServer            server_;
    int                  port_ = kDefaultPort;
    int                  portInput_ = 0;  // while it is being typed
    std::deque<Activity> activity_;  // newest first
};
