#pragma once

#include <entt/entity/fwd.hpp>
#include <nlohmann/json.hpp>

#include "navigation/NavMesh.h"
#include "scene/Editing.h"
#include "scene/Snapshot.h"

#include <glm/glm.hpp>

#include <chrono>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

class EngineHost;
class PhysicsWorld;
class Camera;
struct PictureRequest;

// The engine's functions as MCP tools. Main thread only.
class AgentTools {
public:
    using json = nlohmann::ordered_json;
    // Receives an MCP tool result ({"content": [...], "isError": bool}) and a one-line summary for the activity log.
    using Respond = std::function<void(const json& result, const std::string& summary)>;

    explicit AgentTools(EngineHost& host);
    ~AgentTools();

    static const json& definitions();   // for tools/list
    static const char* instructions();  // for initialize

    // Responds exactly once, possibly after this returns (screenshots need a rendered frame, finished games take a while).
    // `progress` hears about those that take a while: how much is done, from 0 to 1, and what is being done.
    using Progress = std::function<void(float done, const std::string& text)>;
    void call(const std::string& name, const json& args, const Respond& respond, const Progress& progress = {});
    void update();  // regularly, for the answers that come later
    std::function<void()> wake;  // called from other threads once there is something for update()

    bool readOnly     = false;  // only looking is allowed
    bool writeScripts = false;  // the user allows agents to write code, which can do whatever the user can

private:
    json run(const std::string& name, const json& args, std::string& summary);
    json getScene(const json& args = json::object()) const;
    json createEntities(const json& args, std::string& summary);
    json updateEntities(const json& args, std::string& summary);
    json deleteEntities(const json& args, std::string& summary);
    json setCamera(const json& args, std::string& summary);
    json stepSimulation(const json& args, std::string& summary);
    json graphRun(const std::string& path, uint32_t wanted) const;  // what a watched graph has done
    json raycast(const json& args, std::string& summary) const;
    json duplicateEntities(const json& args, std::string& summary);
    json copyEntities(const json& args, std::string& summary);
    json pasteEntities(const json& args, std::string& summary);
    json undoList(std::string& summary);
    json splitIntoAreas(const json& args, std::string& summary);
    json prefab(const json& args, std::string& summary);
    json material(const json& args, std::string& summary);
    json checkScene(const json& args, std::string& summary) const;
    json terrain(const json& args, std::string& summary);
    json findPath(const json& args, std::string& summary) const;
    json getUi(std::string& summary) const;
    json setInput(const json& args, std::string& summary);
    json savedGames(const json& args, std::string& summary);
    json multiplayer(const json& args, std::string& summary);
    json changeGame(const json& args, std::string& summary);
    json audio(size_t limit) const;  // what the running game sounds like
    json gameEvents(uint64_t since, size_t limit) const;
    json lookAt(const std::string& testPlayer) const;
    std::map<std::string, glm::vec2> heldActions(const json& args) const;
    std::optional<glm::vec2>         heldMove(const json& args) const;
    json saveScene(const json& args, std::string& summary);
    std::filesystem::path scenePath(const std::string& path) const;  // relative to the project, if there is one
    json listAssets(const json& args, std::string& summary) const;
    json readScript(const std::string& path) const;
    json writeScript(const json& args, std::string& summary);
    std::string scriptPath(const std::string& name) const;  // a name in the asset folder, or a path
    void previewAsset(const json& args, const Respond& respond);
    void screenshot(const json& args, const Respond& respond);
    PictureRequest pictureRequest(const json& args) const;
    Camera viewFrom(const json& args, Camera cam) const;  // moved as told by focus, target, position, yaw, pitch and distance
    json project() const;
    json setProject(const json& args, std::string& summary);
    json playerSettings(const json& args, std::string& summary);
    json gameTexts(const json& args, std::string& summary);
    void buildGame(const json& args, const Respond& respond, const Progress& progress);
    void gameTests(const json& args, const Respond& respond, const Progress& progress);

    json state() const;
    // Adds an entity made as described; throws if something is wrong with it.
    entt::entity makeEntity(const json& description, const std::filesystem::path& dir);
    // Handles "parent", "before" and "space" of an entity's properties, and removes what is then done.
    void place(entt::entity e, json& item, bool created) const;
    // Handles "rest", "beside", "side" and "gap": take() removes them, settle() moves the entity once it has its size.
    struct Spot {
        bool         drop = false;
        entt::entity on = entt::null, beside = entt::null;
        int          axis = 0;
        bool         higher = true, centre = true;
        float        gap = 0.0f;
    };
    Spot takeSpot(json& item) const;
    void settle(entt::entity e, const Spot& spot);
    std::unique_ptr<PhysicsWorld> placing_;  // while a call puts things on others; with those that it has moved
    json resolveTarget(json item) const;  // the target of a camera from name to id
    entt::entity findEntity(const json& ref) const;
    void requireEditable() const;
    void requireNoUnsavedChanges(const json& args) const;

    EngineHost& host_;
    editing::Copied copied_;  // by copy_entities
    const PhysicsWorld& bodies() const;  // for ray casts into the scene that is edited

    mutable NavMesh ground_;  // of the scene that is edited
    struct Bodies {  // kept for a while, because rays tend to come in numbers
        std::unique_ptr<PhysicsWorld>         world;
        SceneSnapshot                         scene;  // that it was made for
        uint64_t                              structure = 0, reloads = 0;
        std::chrono::steady_clock::time_point used;
    };
    mutable Bodies bodies_;
    struct Waiting {
        bool                                  tests;  // or a finished game
        uint64_t                              number;
        std::chrono::steady_clock::time_point until;
        Respond                               respond;
        Progress                              progress;
        std::chrono::steady_clock::time_point told{};
    };
    std::vector<Waiting> waiting_;
    struct Picture {
        std::future<json> made;  // on another thread
        Respond           respond;
    };
    std::vector<Picture> pictures_;
};
