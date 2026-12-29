#pragma once

#include "plugins/Plugin.h"

#include <memory>
#include <string>
#include <vector>

class EngineHost;

// Owns the plugins, remembers their settings in editor_plugins.json and draws the ribbon.
class PluginManager {
public:
    explicit PluginManager(EngineHost& host);
    ~PluginManager();

    void update();
    void drawRibbon();  // below the menu bar; call before the dockspace
    void drawMenu();    // contents of the Plugins menu

    // Turns on the MCP server for this run only (command line). Port 0 keeps the configured one.
    std::string mcpAddress() const;  // "" while it is off
    void enableMcp(int port);

private:
    void toggle(Plugin& plugin);
    void saveIfChanged();
    Plugin::json settings() const;

    EngineHost&                          host_;
    std::vector<std::unique_ptr<Plugin>> plugins_;
    bool                                 showRibbon_ = true;
    Plugin::json                         saved_;
};
