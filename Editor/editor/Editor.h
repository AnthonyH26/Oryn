#pragma once

#include "agent/EngineHost.h"
#include "audio/AudioOutput.h"
#include "project/Project.h"
#include "assets/AssetDatabase.h"
#include "editor/Canvas.h"
#include "editor/GraphWindow.h"
#include "editor/Recovery.h"
#include "check/SceneCheck.h"
#include "core/InputDevices.h"
#include "physics/BodyOutlines.h"
#include "physics/Placement.h"
#include "render/Renderer.h"
#include "render/VkCommon.h"
#include "ui/GameUi.h"
#include "scene/Camera.h"
#include "scene/CameraDirector.h"
#include "scene/Editing.h"
#include "scene/History.h"
#include "scene/Scene.h"
#include "core/Process.h"
#include "runtime/Runtime.h"
#include "runtime/TestPlayers.h"
#include "scene/SceneIO.h"

#include <glm/glm.hpp>

#include <functional>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <unordered_set>
#include <vector>

struct ImDrawData;
struct ImVec2;
class PluginManager;
class TextureCompressor;
class ThumbnailAtlas;
class VulkanContext;
class Window;

// Real-time scene editor UI: menus, hierarchy, inspector, gizmos, picking, camera controls,
// scene files, undo and play mode (the last three are in EditorSession.cpp), input mapping and events of games (EditorGame.cpp), sound (EditorSound.cpp),
// assets (EditorAssets.cpp), scripts (EditorScripts.cpp), and projects and finished games (EditorProject.cpp).
// It is also the EngineHost through which plugins, and so AI agents, work with the engine (EditorHost.cpp).
class Editor final : private EngineHost {
public:
    Editor(VulkanContext& ctx, Window& window, Renderer& renderer, Scene& scene, Camera& camera);
    ~Editor() override;

    Editor(const Editor&) = delete;
    Editor& operator=(const Editor&) = delete;

    // Builds the UI for this frame and applies user input; returns the draw data to render.
    ImDrawData* frame(float deltaSeconds);
    Renderer::Overlay gameUi() const;  // to be drawn beneath it
    Particles&        particles() { return runtime_ ? runtime_->particles() : particles_; }

    void openScene(const std::string& path);
    void openProjectOf(const std::string& path);  // a project, or the one that a scene belongs to, if any
    void openLastProject();
    void enableMcp(int port);  // for this run only; port 0 keeps the configured one
    bool        mcpRuns() const;
    std::string mcpAddress() const;
    void updateInBackground(float deltaSeconds);
    bool connected() const;  // the running game, with those of others  // instead of frame() while minimized, so that agents can keep working
    // Call when the window is asked to close. False if unsaved changes need an answer first.
    bool allowClose();
    // After an error that ends the program: keeps the unsaved changes for the next start. Returns whether there are any.
    bool rescue() noexcept;
    void recoverLatest();  // what the last editor has kept, without asking

private:
    enum class GizmoOp { Translate, Rotate, Scale };
    enum class FileAction { None, New, Open, Exit, CreateProject, OpenProject, CloseProject, Recover };

    void setupDockspace();
    void drawMenuBar();
    void drawHierarchy();
    void drawEntityRow(entt::entity e, bool hasChildren);
    void updateRows();                    // which entities the hierarchy shows
    void dropOnRow(entt::entity e);       // to give the dragged entity another parent or place
    void dropBelowRows();                 // no parent
    void drawTransform(entt::entity e);
    void drawInspector();
    // Title with a remove button; false if the entity lacks the component or it was just removed.
    template <typename C> bool componentSection(entt::entity e, const char* title);
    void drawMesh(entt::entity e);
    void drawMaterial(Surface& surface, const MeshRenderer* mesh);
    void drawPattern(Surface& s);
    void drawLight(Light& light);
    void drawPhysics(RigidBody& body, bool player);
    void drawJoint(entt::entity e);
    void drawJointLines(entt::entity e);
    void chooseEntity(const char* label, EntityId& id, entt::entity self, const char* none, const std::function<bool(entt::entity)>& suits = {});
    void chooseLayer(std::string& layer);
    void drawLayers();  // what collides with what
    void drawSavedGames();
    void drawCheck();  // mistakes in the scene
    void drawTests();  // of the game; these are in EditorTests.cpp
    void drawTest();   // the one that is open
    void drawStep(nlohmann::ordered_json& step);
    void openTest(const std::string& file);
    void saveTest();
    void updateTests();  // what the program that runs them has to tell
    void removeSelected();  // unless it is locked
    // Several entities at once: EditorSelection.cpp.
    void changeSelected(const std::function<void()>& change);  // what this does to the first one is done to the others, too
    void selectAll();
    void duplicateSelected();
    void copySelected(bool cut);
    void paste();
    void groupSelected();
    void hideSelected();
    void lockSelected();
    void clickInViewport();
    bool selectInBox();  // true while the mouse is used for it
    void startLining(const std::vector<entt::entity>& tops);
    void drawGuides();
    glm::vec3 lined(const glm::vec3& to, const glm::mat4& proj);
    bool searching() const { return search_.find_first_not_of(' ') != std::string::npos; }
    bool found(entt::entity e, const std::vector<std::string>& words) const;
    void clickRow(entt::entity e);
    void moveDragged(entt::entity parent, entt::entity before);
    void drawUndoList();
    void askWhereTo(const std::string& path);
    void drawMoving();
    void inspect();
    void drawAgentChanges(std::vector<DebugLine>& lines);  // what agents have just changed
    float agentGlow(EntityId id) const;  // 1 at once, 0 after a few seconds and for everything else
    void drawRepeat();  // copies in a row or grid
    void drawSplit();
    void drawArea(entt::entity e);
    void drawTags(entt::entity e);
    void dropSelected();  // onto what is below it
    void drawMultiplayer();
    void drawNavigator(entt::entity e);
    void drawNetworkObject(entt::entity e);
    void drawUi(entt::entity e);
    void drawAddUiMenu();
    void addUi(UiElement::Kind kind);
    void drawParticles(entt::entity e);
    void drawAddParticlesMenu();
    void drawTerrain(entt::entity e);
    void drawPlants(Terrain& land);  // these are in EditorTerrain.cpp
    void addTerrain();
    void chooseGroundLayer(const char* label, const Terrain& land, int& layer);
    bool terrainBrush() const;         // whether the left mouse button shapes the ground
    void shapeTerrain(bool over);      // `over`: the pointer is over the view
    void drawBrush(std::vector<DebugLine>& lines) const;
    void addEffect(ParticleEmitter::Effect effect);
    void updateGameUi();  // what is drawn over the picture, while playing or editing
    bool editGameUi();    // selects and moves elements with the mouse; true if it was for them
    void drawUiFrame();   // around the selected one
    void drawWalkable();  // the ground that characters can walk on, and where they go
    void drawPlayer(PlayerController& player);
    void drawAnimation(entt::entity e);
    void drawAttachment(entt::entity e);
    void drawAnimationWindow();  // everything about the animation of the selected entity
    void drawAnimationSide(entt::entity e, const Rig& rig);
    void drawAnimationParameters(entt::entity e);
    void drawStateGraph(entt::entity e, const Rig& rig, ImVec2 size);
    void drawBlendSpace(entt::entity e, const Rig& rig, AnimationState& state, ImVec2 size);
    void drawAnimationTimeline(entt::entity e, const Rig& rig, float height);
    void drawAnimationState(entt::entity e, const Rig& rig, size_t state);
    void drawAnimationTransition(entt::entity e, size_t transition);
    void removeAnimationState(AnimationLayer& layer, const Rig& rig, size_t state);
    void showState(size_t state);
    void showTransition(size_t transition);
    void lookAtAnimation(const std::string& name);
    void updateAnimation(float deltaSeconds);  // while not playing
    void drawCamera(entt::entity e);
    void drawSound(entt::entity e);
    void drawScripts(entt::entity e);
    void drawSoundRange(const AudioSource& source, const glm::vec3& at);
    void drawMixer();  // volumes, and what is playing
    void updateSound();
    void listen(const std::string& path, float volume = 1.0f, float pitch = 1.0f);  // or stop, if it is playing already
    void drawAddLightMenu();
    void drawAddCameraMenu();
    void drawCameraBar();
    void drawAddComponent(entt::entity e);
    void drawEnvironment();
    void drawToolbar();
    void drawViewportOverlay();
    void drawStatusBar(float deltaSeconds);
    void updatePerformance(float deltaSeconds);
    void drawPerformance();
    void drawInput();   // which keys do what
    void drawEvents();  // of the running game
    void drawCollisionShapes();
    void drawGameSettings();
    void updateTexts(float deltaSeconds);
    void drawTexts();
    bool writeTexts(const TextTable& table);
    void chooseSetting(std::string& setting, UiElement::Kind kind);
    void drawGizmo();
    void handleShortcuts();
    void handleViewportInput();
    bool navigate();       // moves the user's own view while a mouse button is held for it; true if so
    void stopNavigating();
    void loadFlySpeed();   // of the project
    void saveFlySpeed();

    // Assets.
    void      initAssets();
    void      updateAssets();
    bool      addModelFile(const std::string& path, const glm::vec3* position);
    bool      addSoundFile(const std::string& path, const glm::vec3* position);  // "" for one without a file yet
    bool      useSound(entt::entity entity, const std::string& path);
    bool      addModelParts(const std::string& path, const glm::vec3* position);  // as several objects
    bool      addClipFile(entt::entity entity, const std::string& path);  // its animations, for the model of the entity
    bool      applyTexture(entt::entity entity, TextureSlot slot, const std::string& path);
    void      importModel();
    glm::vec3 dropPoint(const glm::vec2& mouse) const;
    void      dropAsset(const std::string& path, const glm::vec2& mouse);
    void      handleDrops();
    void      drawAssets();
    void      drawAssetTile(const AssetInfo& asset, ImVec2 size);
    void      drawAssetThumbnail(const AssetInfo& asset, ImVec2 position, float size);
    void      setSky(const std::string& path);  // "" = none
    void      drawSkySlot();
    void      drawTextureSlot(Surface& surface, TextureSlot slot, const char* label);

    // Scripts.
    void initScripts();
    void updateScripts(const std::vector<std::string>& changed);  // takes over changed files, and shows errors
    bool addScript(entt::entity entity, const std::string& path);
    std::string createScript(std::string name);  // .py or .graph; returns its path, or "" if there is a problem
    void openScript(const std::string& path);    // in another program, or as a graph
    GraphWindow::Host graphHost();
    void writeScriptHints(const std::string& folder) const;
    void trustFolders(const std::vector<std::string>& folders);
    std::vector<std::string> untrustedFolders() const;  // of scripts in the scene that the user has not allowed to run
    void playOrAsk();
    void drawTrustPrompt();

    // Projects.
    void        initProjects();
    void        saveRecents();
    void        rememberScene(const std::string& path);
    std::vector<std::string> recentScenes() const;  // of the project
    void        useProject(Project project);
    void        closeProject();
    std::string defaultAssetFolder();
    void        updateBuild();
    void        drawProjectMenu();
    void        drawRecentScenes();
    void        drawNewProject();
    void        drawProject();
    void        drawBuild();
    void        drawPaths(const char* id, std::vector<std::string>& paths);

    // EngineHost.
    const Project* project() const override { return project_ ? &project_ : nullptr; }
    bool           openProject(const std::string& path, std::string& message) override;
    bool           createProject(const std::string& parentFolder, const std::string& name, std::string& message) override;
    bool           changeProject(const Project& project, std::string& message) override;
    bool           buildGame(const std::string& output, bool server, std::string& message) override;
    GameBuild      gameBuild() const override;
    AssetDatabase& assets() override { return *assets_; }
    bool           setAssetFolder(const std::string& path, std::string& message) override;
    bool           moveAsset(const std::string& from, const std::string& to, bool onlyLook, moves::Plan& plan, std::string& message) override;
    Scene&      scene() override { return scene_; }
    Camera&     camera() override { return camera_; }
    void        commitEdit() override;
    void        agentActs(bool now) override;
    int         agentSteps() const override { return playing() ? 0 : history_.agentSteps(); }
    bool        runTests(const std::vector<std::string>& files, std::string& message) override;
    TestRun     testRun() const override { return tested_; }
    bool        scriptsWait() override;
    void        askAboutScripts() override;
    bool        undoEdit() override;
    bool        redoEdit() override;
    History*    undoHistory() override { return playing() ? nullptr : &history_; }
    std::string sceneFile() const override { return scenePath_; }
    bool        hasUnsavedChanges() const override { return isDirty(); }
    void        newScene() override;
    bool        openSceneFile(const std::string& path, std::string& message) override;
    bool        saveSceneFile(const std::string& path, std::string& message) override;
    bool        isPlaying() const override { return playing(); }
    bool        isPaused() const override { return paused_; }
    void        play() override;
    void        pause() override { paused_ = playing(); }
    void        stop() override { stopPlaying(); }
    void        step(float seconds, const std::map<std::string, glm::vec2>& actions, const std::optional<glm::vec2>& worldMove) override;
    Runtime*    runtime() override { return runtime_.get(); }
    TestPlayers* testPlayers() override { return testPlayers_.get(); }
    void        badConnection(int delay, float loss) override;
    bool        addPlayerWindow(std::string& message);  // another player for the user, who plays in a window of their own
    glm::vec3   freeSpot(float radius) const override;
    std::string playerModel() const override;
    GameSettings playerSettings() const override { return GameSettings(project_.allSettings(), playerSettingsFile(project_, scenePath_, false)); }
    entt::entity addSettingsMenu(std::string& message) override;
    std::string savesFolder() const override { return savedGamesFolder(project_, scenePath_, false); }
    std::string soundOutput() const override;
    entt::entity viewedCamera() const override;
    void         viewCamera(entt::entity camera, float blendSeconds) override;
    void        capture(const PictureRequest& picture, CaptureCallback done) override;
    PerformanceStats performance() const override { return perf_; }
    std::string pictureQuality() const override { return quality_; }
    bool        steadyPicture() const override { return renderer_.settings.steady; }
    void        steadyPicture(bool on) override;
    float       pictureScale() const override { return pictureScale_; }
    bool        fsrPicture() const override { return fsrPicture_; }
    void        scalePicture(float scale, bool fsr) override;
    bool        setPictureQuality(const std::string& name, std::string& message) override;
    void        notify(const std::string& message, bool isError) override;

    // Scene files and history.
    bool isDirty() const;
    void request(FileAction action, const std::string& path = "");  // "" asks for it, where one is needed
    void perform(FileAction action, const std::string& path);
    void sceneReplaced(const std::string& path);
    bool save(bool chooseFile);
    void notify(const std::string& message) { notify(message, false); }
    void updateTitle();
    void drawUnsavedPrompt();
    void updateRecovery();  // keeps unsaved changes in case of a crash
    void drawRecoveryPrompt();
    std::optional<std::string> recoverable() const override;
    bool                       recoverScene(std::string& message) override;

    // Play mode.
    bool playing() const { return runtime_ != nullptr; }
    void startPlaying();
    void stopPlaying();
    void updatePlay(float deltaSeconds);
    void updateView();                   // applies the camera that is looked through
    void captureMouse(bool captured);    // hides the pointer and turns the view with the mouse
    bool mouseLook() const { return playing() && runtime_->mouseLook(); }
    // The user's own view, also while the scene is seen through one of its cameras.
    const Camera& editorCamera() const { return playing() ? playCamera_ : lookThrough_ ? ownCamera_ : camera_; }
    void drawPlayControls();

    bool projectToScreen(const glm::vec3& world, glm::vec2& screen) const;
    void addPrimitive(PrimitiveType type);
    void addBlock(BuildingBlock::Kind kind);
    void drawAddBlockMenu();
    void drawBlock(entt::entity e);
    void placePrefab(const std::string& path, const glm::vec3* position);  // without one, on a free spot
    void makePrefab(entt::entity e);
    void makeMaterial(entt::entity e);  // a file with the values of its material, which it uses from then on
    bool applyMaterial(entt::entity e, const std::string& path);
    void useFont(entt::entity e, const std::string& path);
    void chooseFont(UiElement& u);
    // Onto the surface under the mouse, or in the middle of the view. With a picture if a path is given.
    void addDecal(const std::string& path, const glm::vec2* mouse);
    void addWater();
    void addMirror();
    void drawDecal(entt::entity e);
    glm::vec3 decalIcon(entt::entity e) const;  // at a corner, so that it does not hide the picture
    void drawMaterialFile(entt::entity e, Surface& surface);
    int  quiet_ = 0;  // frames since the user has done anything but move the mouse
    void commitChanges(bool agent = false);  // as an undo step. What was changed about a material reaches its file and all others that use it
    uint64_t materialSteps_ = 0;             // of the history, when the materials were last compared
    void drawPrefab(entt::entity e);
    std::set<std::string> changedPrefabs_;  // and materials: files that changed during a game
    void addLight(Light::Type type);
    void addCamera(GameCamera::Mode mode);
    Transform viewTransform() const;  // of a camera that sees what the user sees
    void addPlayer();
    void focusSelected();
    bool hasExtent(entt::entity e) const;  // whether its scale makes a difference
    bool hasDirection(entt::entity e) const;  // whether its rotation does
    entt::entity pick(const glm::vec2& mousePos) const;
    entt::entity pickMesh(const glm::vec2& mousePos, float* distance) const;  // ignores lights; `distance` is along the ray

    VulkanContext& ctx_;
    Window&        window_;
    Renderer&      renderer_;
    Scene&         scene_;
    Camera&        camera_;

    VkDescriptorPool imguiPool_   = VK_NULL_HANDLE;
    VkFormat         colorFormat_ = VK_FORMAT_UNDEFINED;  // must outlive ImGui init info

    enum class TerrainTool { None, Raise, Smooth, Flatten, Roughen, Paint };
    TerrainTool terrainTool_ = TerrainTool::None;
    EntityId    terrainOf_   = 0;  // the entity that the tool is for
    terrain::Brush brush_{.layer = 1};
    float       brushStrength_ = 0.4f;
    bool        flattenGiven_  = false;
    float       flattenHeight_ = 0.0f;
    std::optional<glm::vec3> brushAt_;  // in the world, while the pointer is over the ground
    bool        stroke_ = false;
    float       strokeSeconds_ = 0.0f, strokeHeight_ = 0.0f;
    glm::vec3   strokeFrom_{0.0f};
    terrain::Rule cover_{.minSlope = 30.0f};
    bool        coverByHeight_ = false;
    glm::vec2   coverHeights_{0.0f, 100.0f};
    terrain::Landscape landscape_;
    EntityId    sizeOf_ = 0;
    uint64_t    sizeForm_ = 0;
    int         sizeTiles_ = 4;
    float       sizeSpacing_ = 1.0f;

    GizmoOp gizmoOp_     = GizmoOp::Translate;
    bool    gizmoLocal_  = false;
    bool    snapEnabled_ = false;
    bool    lineUp_      = true;
    struct Lining {  // while something is dragged
        glm::vec3             from{0.0f};  // where the first one was
        WorldBox              box;         // around all of it, there
        std::vector<WorldBox> others;
        std::vector<editing::Guide> guides;  // that it is level with now
    };
    std::optional<Lining>    lining_;
    std::optional<glm::vec2> boxFrom_;  // while the left button is held after a click into the view
    bool                     boxDrawn_ = false;
    std::vector<EntityId>    boxBase_;  // what stays selected
    editing::Copied          copied_;
    std::string              copiedText_;  // what the clipboard has if copied_ is what was copied last
    std::string              search_, rowsSearch_;
    double                   rowsTime_  = 0.0;
    bool                     showUndo_  = false;
    size_t                   undoShown_ = 0;
    float   snapMove_    = 0.5f;
    float   snapAngle_   = 15.0f;
    float   snapScale_   = 0.25f;

    float         smoothedMs_ = 16.0f;
    float         statsSeconds_ = 0.0f;  // time and frames since perf_ was updated
    int           statsFrames_  = 0;
    PerformanceStats perf_;
    bool          showPerformance_ = false;

    History     history_;
    SceneSnapshot savedState_;
    std::string scenePath_;  // empty until first saved
    std::string title_;
    FileAction  pendingAction_  = FileAction::None;
    std::string pendingPath_;
    bool        closeConfirmed_ = false;
    Recovery                    recovery_;
    std::vector<RecoveredScene> recovered_;  // that the user has not decided about yet, the latest first
    SceneSnapshot               keptState_;  // what recovery_ has
    double                      nextKeep_ = 0.0;

    Project     project_;
    struct RecentProject {
        std::string              file;    // "" for scenes without a project
        std::vector<std::string> scenes;  // absolute, the latest first
        float                    flySpeed = 0.0f;  // 0 = never changed
    };
    std::string                quality_ = "Automatic";  // of the viewport
    std::vector<RecentProject> recents_;  // the latest first
    struct BuildJob;
    std::shared_ptr<BuildJob>  buildJob_;
    GameBuild                  build_;      // the last one that has ended
    bool                       showProject_ = false, askNewProject_ = false;
    std::string                newProjectName_, newProjectFolder_, newProjectProblem_;

    std::string notice_;
    bool        noticeIsError_ = false;
    float       noticeSeconds_ = 0.0f;

    AudioOutput                   output_;   // outlives what it plays
    AudioMixer                    preview_;  // for listening to files
    AudioMixer::Voice             listenVoice_ = 0;
    AudioMixer::Control           listenControl_;
    std::string                   listenPath_;
    bool                          showMixer_ = false;
    std::string                   newGroup_;
    bool                          showLayers_ = false;
    std::string                   newLayer_;
    bool                          showSaves_ = false;
    bool                          showMultiplayer_ = false, hostLocal_ = true;
    std::string                   playerName_, joinAddress_ = "127.0.0.1";
    int                           netDelay_ = 0;     // what was chosen to try out bad connections: milliseconds for each message
    float                         netLoss_  = 0.0f;  // percent
    std::vector<std::unique_ptr<Process>> playerWindows_;  // more players for the user, while playing
    std::string                   saveName_;
    bool                          showCheck_ = false;
    std::vector<check::Finding>   findings_;
    uint64_t                      checkedStructure_ = 0;
    bool                          showRepeat_ = false;
    bool                          showSplit_  = false;
    float                         splitSize_ = 100.0f, splitDistance_ = 150.0f, splitLarge_ = 5.0f, splitFar_ = 600.0f;
    std::string                   splitDone_;
    glm::ivec3                    repeatCount_{5, 1, 1};
    glm::vec3                     repeatDistance_{0.0f};
    std::vector<oryn::SavedGame>  saves_;       // as read at that time
    double                        savesRead_ = 0.0;
    NavMesh                       ground_;  // shown while editing
    std::vector<glm::vec3>        groundTriangles_;
    double                        groundTime_ = 0.0;
    bool                          showWalkable_ = false;
    bool                          showGameSettings_ = false;
    struct Texts {
        std::shared_ptr<const TextTable> file;  // as it was read; null without one
        TextTable                        table;
        std::vector<TextTable>           undo, redo;
        std::string                      problem;
        uint64_t                         revision = 0;
    };
    Texts                         texts_;
    bool                          showTexts_ = false;
    float                         textsAge_  = 0.0f;  // seconds since the file was looked at
    std::string                   textsOf_, textsLanguage_;  // the project, and what the viewport shows; "" = as written
    std::string                   newSetting_;
    BodyOutlines                  outlines_;
    bool                          showDrawings_ = true;  // what scripts draw to find errors
    bool                          showCollision_ = false, collisionOnce_ = false;  // once: for a picture
    GameUi                        gameUi_;  // while editing
    bool                          showGameUi_ = true, recapture_ = false;  // recapture_: once the menu is closed
    EntityId                      uiDragged_ = 0;
    bool                          uiResized_ = false;
    glm::vec2                     uiStart_{0.0f}, uiMoved_{0.0f};
    std::string                   newTag_;
    std::vector<UiQuad>           uiQuads_;
    Particles                     particles_;  // while not playing
    std::unique_ptr<Runtime>      runtime_;  // exists only while playing
    std::unique_ptr<TestPlayers>  testPlayers_;  // likewise
    bool                          paused_ = false;
    SceneSnapshot                 playBackup_;
    EntityId                      playSelected_ = 0;
    Camera                        playCamera_;
    InputDevices                  devices_;
    bool                          showInput_ = false, showEvents_ = false, showCollisions_ = true;
    int                           listening_ = -1;  // action that gets the next key that is pressed
    std::string                   newAction_;
    bool                          showAnimation_ = false;
    // What is selected and dragged in the window for animations.
    struct AnimationView {
        enum class Drag { None, Plane, Node, Connect };
        EntityId    of    = 0;
        size_t      layer = 0;
        ui::Canvas  states;
        int         state = -1, transition = -1, mark = -1;  // selected
        int         held = -1, point = -1;                   // dragged: a state, and a clip of a blend
        int         menuState = -1, menuTransition = -1;     // whose menu is open
        Drag        drag     = Drag::None;
        bool        trying = false, markHeld = false;
        glm::vec2   grab{0.0f}, place{0.0f}, low{0.0f}, high{1.0f};  // low, high: the part of the blend that can be seen
        std::string search;
    };
    AnimationView                 animationView_;
    EntityId                      previewed_ = 0;  // whose animation is shown without playing
    std::string                   previewName_;
    std::map<std::string, float>  previewValues_;           // of parameters, which are tried out
    int                           previewTransition_ = -1;  // instead of previewName_
    size_t                        previewLayer_      = 0;   // of it
    float                         previewPhase_ = 0.0f;
    bool                          previewRuns_  = true;
    size_t                        animationLayer_ = 0;  // shown in the window
    EntityId                      lookThrough_ = 0;  // while not playing
    Camera                        ownCamera_;        // to return to from lookThrough_
    enum class Navigation { None, Fly, Orbit };
    Navigation                    navigation_ = Navigation::None;  // what the mouse does until its button is released
    float                         flySpeed_ = 0.0f, savedFlySpeed_ = 0.0f;  // m/s
    glm::vec3                     flyVelocity_{0.0f};
    float                         flySpeedShown_ = 0.0f;  // seconds

    std::unique_ptr<PluginManager>  plugins_;
    std::unique_ptr<AssetDatabase>  assets_;
    std::unique_ptr<ThumbnailAtlas> thumbnails_;
    std::unique_ptr<TextureCompressor> compressor_;  // null if the graphics card cannot show compressed textures
    std::string                     assetSearch_;
    std::string                     moving_, movingTo_, movingProblem_;  // names of an asset, while asking where to; "" = not asking
    int                             assetFilter_ = 0;  // all, models, textures, sounds, scripts
    bool                            showAssets_  = true;

    std::vector<std::string>            trustedFolders_, askTrust_;
    bool                                trustOnly_ = false, trustWaits_ = false;  // only: the question isn't part of Play
    std::chrono::steady_clock::time_point trustSeen_{};
    float       pictureScale_ = 1.0f;
    bool        fsrPicture_   = false;

    struct TestJob;
    std::shared_ptr<TestJob>            testJob_;
    TestRun                             tested_;
    bool                                showTests_ = false;
    std::vector<std::string>            tests_;  // files
    double                              testsRead_ = 0.0;
    std::string                         openTest_, newTest_;
    nlohmann::ordered_json              test_, savedTest_;  // the open one

    bool                                agentActs_ = false;
    SceneSnapshot                       beforeAgent_;
    std::unordered_set<EntityId>        agentChanged_;
    std::chrono::steady_clock::time_point agentChangedAt_{};
    std::map<std::string, files::Stamp> scriptStamps_;  // of those outside of the asset folder
    double                              nextScriptCheck_ = 0.0;
    uint64_t                            errorsSeen_ = 0;
    std::string                         newScript_;
    bool                                newGraph_ = false;  // instead of Python
    GraphWindow                         graph_{graphHost()};

    // The hierarchy.
    int                          rowWithMenu_ = -1;
    struct Row {
        entt::entity entity;
        bool         hasChildren;
    };
    std::vector<Row>             rows_;              // those that are not beneath a collapsed one
    std::unordered_set<EntityId> collapsed_;
    uint64_t                     rowsStructure_ = 0;  // Scene::structure() that rows_ are for; 0 = to be updated
    EntityId                     revealed_      = 0;  // the selection that was last scrolled to
    EntityId                     dragged_       = 0;  // while an entity is dragged
    // The Inspector can show world transforms. The angles are kept, because there are several for one orientation.
    bool      showWorld_ = false;
    EntityId  worldEditId_ = 0;
    Transform worldEdit_;
    bool showDemo_   = false;
    bool layoutInit_ = false;

    // Central (empty) dock area where the 3D viewport shows through.
    glm::vec2 viewportPos_{0.0f};
    glm::vec2 viewportSize_{0.0f};
};
