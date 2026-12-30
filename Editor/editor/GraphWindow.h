#pragma once

#include "assets/Files.h"
#include "assets/Moved.h"
#include "editor/Canvas.h"
#include "script/Graph.h"
#include "script/Scripting.h"

#include <functional>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

// The window in which scripts are drawn (see Graph.h). Every finished change is saved at once, so that a running game goes on
// with it; the window has its own steps to undo. Files that somebody else changes meanwhile, such as an agent, are taken over.
class GraphWindow {
public:
    enum class Names { Graphs, Entities, Actions, Prefabs, Sounds };  // full paths of the files

    struct Run {
        bool                game = false;  // whether it is running or paused
        scripting::Followed done;
        std::string         object;  // whose script it is
        float               now = 0.0f;  // game time
    };
    struct Host {
        std::function<void(const std::string& text, bool problem)> notify;
        std::function<std::vector<std::string>(Names)>             names;    // what could be meant
        std::function<void(const std::string& path)>               changed;  // after it has been saved
        std::function<std::string(const std::string& name)>        create;   // returns the path; "" if it cannot be made
        std::function<std::string()>                               user;     // the object that could use the graph; "" = none
        std::function<void(const std::string& path)>               use;
        std::function<Run(const std::string& path)>                run;      // what it does in the game; called in each frame, with "" while nothing is shown
    };
    explicit GraphWindow(Host host) : host_(std::move(host)) {}

    bool shown = false;

    void               open(const std::string& path);
    const std::string& path() const { return path_; }
    void               moved(const Moved& moved);
    void               close();  // when another project is opened
    bool               focused() const { return focused_; }  // keys are for this window
    void               draw();

private:
    enum class Drag { None, Plane, Nodes, Link, Box };
    struct End {  // of a link
        int         node = 0;
        std::string pin;
        bool        output = false;
    };

    Host                     host_;
    std::string              path_, text_, problem_;
    files::Stamp             stamp_{};
    double                   nextLook_ = 0.0;
    graph::Graph             graph_, saved_;
    graph::Python            python_;
    std::vector<graph::Graph> undo_, redo_;
    ui::Canvas               canvas_;
    std::set<int>            selected_;
    Drag                     drag_ = Drag::None;
    End                      held_;
    glm::vec2                grab_{0.0f}, place_{0.0f};
    std::map<int, glm::vec2> from_;  // where the dragged nodes were
    int                      menuNode_ = 0, menuLink_ = -1;
    std::string              search_, newName_, renamed_;
    int                      renaming_ = -1;
    bool                     focused_ = false, showPython_ = false, opened_ = false;
    graph::Graph             copied_;
    Run                      run_;

    float glow(int node) const;  // from 0 to 1: how recently it was done

    bool look(bool first);  // reads the file, if it is not as it was
    void commit();
    void step(std::vector<graph::Graph>& from, std::vector<graph::Graph>& to);
    void translate();
    void keys();
    void removeSelected();
    void copySelected();
    void paste(const graph::Graph& what, std::optional<glm::vec2> at);
    void add(const std::string& kind, const std::string& variable);
    bool offers(const std::string& kind, const std::string& variable) const;  // whether the held link fits
    void drawHead();
    void drawSide();
    void drawVariables();
    void drawCanvas(ImVec2 size);
    void drawAddMenu();
    void drawNode(graph::Node& node);
    bool editValue(const graph::Pin& pin, graph::json& value, const std::string& kind);
    bool newGraph();
};
