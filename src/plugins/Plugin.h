#pragma once

#include "editor/Theme.h"

#include <nlohmann/json.hpp>

#include <string>

// An optional part of the editor with an on/off switch in the plugin ribbon. All calls are on the main thread.
// To add one: derive from this and register it in PluginManager's constructor.
class Plugin {
public:
    using json = nlohmann::ordered_json;

    virtual ~Plugin() = default;

    virtual const char* id() const          = 0;  // key in the settings file
    virtual const char* name() const        = 0;
    virtual const char* description() const = 0;  // tooltip
    virtual ui::Icon    icon() const        = 0;

    virtual bool enabled() const                            = 0;
    virtual bool setEnabled(bool enabled, std::string& error) = 0;  // false with `error` set if it can't be enabled

    virtual void update() {}      // once per frame, and on events while the window is minimized
    virtual void drawRibbon() {}  // controls to the right of the switch

    virtual void load(const json&) {}  // own settings, apart from the on/off state
    virtual void save(json&) const {}
};
