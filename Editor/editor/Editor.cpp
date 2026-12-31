#include "editor/Editor.h"

#include "build/TextureCompressor.h"

#include "animation/Animation.h"
#include "core/FileDialog.h"
#include "core/Window.h"
#include "editor/EditorLog.h"
#include "editor/Explain.h"
#include "editor/Theme.h"
#include "editor/ThumbnailAtlas.h"
#include "plugins/PluginManager.h"
#include "render/Mesh.h"
#include "core/Jobs.h"
#include "core/ProcessMemory.h"
#include "physics/Placement.h"
#include "render/MeshLibrary.h"
#include "render/Renderer.h"
#include "render/VulkanContext.h"
#include "scene/Camera.h"
#include "scene/Materials.h"
#include "scene/Scene.h"

#include <imgui.h>
#include <imgui_internal.h>  // DockBuilder API
#include <imgui_impl_glfw.h>
#include <imgui_impl_vulkan.h>
#include <imgui_stdlib.h>
#include <ImGuizmo.h>

#include <glm/gtc/type_ptr.hpp>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <iostream>
#include <limits>
#include <string>

namespace {

void checkVk(VkResult r) {
    if (r == VK_ERROR_DEVICE_LOST) vkFail(r, "Drawing the user interface");
    if (r != VK_SUCCESS) std::cerr << "[ImGui Vulkan] VkResult " << r << "\n";
}

// Möller–Trumbore ray/triangle intersection. Returns distance along the ray or -1.
constexpr float kLightIconRadius = 13.0f;
constexpr float kDecalIcons = 40.0f;  // metres up to which they are shown

constexpr float kMinFlySpeed = 0.1f, kMaxFlySpeed = 500.0f, kFlyShift = 4.0f;  // m/s, and how much faster Shift is

float intersectTriangle(const glm::vec3& o, const glm::vec3& d, const glm::vec3& v0, const glm::vec3& v1,
                        const glm::vec3& v2) {
    const glm::vec3 e1 = v1 - v0, e2 = v2 - v0;
    const glm::vec3 p   = glm::cross(d, e2);
    const float     det = glm::dot(e1, p);
    if (std::abs(det) < 1e-9f) return -1.0f;
    const float     inv = 1.0f / det;
    const glm::vec3 s   = o - v0;
    const float     u   = glm::dot(s, p) * inv;
    if (u < 0.0f || u > 1.0f) return -1.0f;
    const glm::vec3 q = glm::cross(s, e1);
    const float     v = glm::dot(d, q) * inv;
    if (v < 0.0f || u + v > 1.0f) return -1.0f;
    const float t = glm::dot(e2, q) * inv;
    return t > 0.0f ? t : -1.0f;
}

}  // namespace

Editor::Editor(VulkanContext& ctx, Window& window, Renderer& renderer, Scene& scene, Camera& camera)
    : ctx_(ctx), window_(window), renderer_(renderer), scene_(scene), camera_(camera), recovery_(files::toUtf8(files::settingsFile("recovery"))), devices_(window) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    static const std::string layout = files::toUtf8(files::settingsFile("editor_layout_v2.ini"));  // v2: DPI-aware panel sizes
    io.IniFilename = layout.c_str();
    ui::applyTheme(window_.contentScale());

    ImGui_ImplGlfw_InitForVulkan(window_.handle(), true);

    VkDescriptorPoolSize poolSize{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 32};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
    pi.flags         = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
    pi.maxSets       = 32;
    pi.poolSizeCount = 1;
    pi.pPoolSizes    = &poolSize;
    VK_CHECK(vkCreateDescriptorPool(ctx_.device, &pi, nullptr, &imguiPool_));

    colorFormat_ = renderer_.colorFormat();

    ImGui_ImplVulkan_InitInfo info{};
    info.Instance            = ctx_.instance;
    info.PhysicalDevice      = ctx_.physicalDevice;
    info.Device              = ctx_.device;
    info.QueueFamily         = ctx_.queueFamily;
    info.Queue               = ctx_.queue;
    info.DescriptorPool      = imguiPool_;
    info.MinImageCount       = 2;
    info.ImageCount          = std::max(renderer_.imageCount(), 2u);
    info.MSAASamples         = VK_SAMPLE_COUNT_1_BIT;
    info.UseDynamicRendering = true;
    info.PipelineRenderingCreateInfo.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    info.PipelineRenderingCreateInfo.colorAttachmentCount    = 1;
    info.PipelineRenderingCreateInfo.pColorAttachmentFormats = &colorFormat_;
    info.CheckVkResultFn     = checkVk;
    if (!ImGui_ImplVulkan_Init(&info)) throw std::runtime_error("Failed to initialize ImGui Vulkan backend");

    output_.attach(preview_);
    sceneReplaced("");
    initAssets();
    initScripts();
    initProjects();
    recovered_ = recovery_.found();
    EngineHost& host = *this;  // a private base, so it has to be converted here
    plugins_         = std::make_unique<PluginManager>(host);
}

Editor::~Editor() {
    plugins_.reset();  // stops background threads first
    buildJob_.reset();
    saveTest();
    testJob_.reset();
    output_.detach(preview_);
    assets_.reset();
    compressor_.reset();
    vkDeviceWaitIdle(ctx_.device);
    thumbnails_.reset();
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    vkDestroyDescriptorPool(ctx_.device, imguiPool_, nullptr);
}

// ---------------------------------------------------------------------------
// Frame
// ---------------------------------------------------------------------------

ImDrawData* Editor::frame(float deltaSeconds) {
    for (const ImWchar c : ImGui::GetIO().InputQueueCharacters) {  // what is typed now is seen in the next frame
        char text[5] = {};
        ImTextCharToUtf8(text, c);
        ui::willShow(text);
    }
    if (const UiElement* u = scene_.selected == entt::null ? nullptr : scene_.find<UiElement>(scene_.selected)) ui::willShow(u->text);
    if (ui::renewFonts()) ImGui_ImplVulkan_CreateFontsTexture();
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    ImGuizmo::BeginFrame();  // creates the gizmo's background window first, so panels draw over it

    updatePerformance(deltaSeconds);
    updateAssets();
    updateBuild();
    updateTests();
    updateTexts(deltaSeconds);
    plugins_->update();  // before anything holds on to scene objects
    updatePlay(deltaSeconds);
    updateSound();
    updateAnimation(deltaSeconds);
    updateView();
    drawMenuBar();
    plugins_->drawRibbon();
    drawStatusBar(deltaSeconds);  // before the dockspace, which fills the remaining area
    setupDockspace();
    drawHierarchy();
    drawEnvironment();
    drawInspector();
    drawAssets();
    drawToolbar();
    drawUnsavedPrompt();
    drawTrustPrompt();
    drawRecoveryPrompt();
    drawNewProject();
    drawProject();
    drawGameSettings();
    drawTexts();
    drawPerformance();
    drawInput();
    drawEvents();
    drawAnimationWindow();
    graph_.draw();
    drawMixer();
    drawLayers();
    drawSavedGames();
    drawCheck();
    drawTests();
    drawRepeat();
    drawSplit();
    drawUndoList();
    drawMoving();
    drawMultiplayer();
    if (showDemo_) ImGui::ShowDemoWindow(&showDemo_);

    handleShortcuts();
    updateGameUi();
    if (!playing()) particles_.update(scene_, deltaSeconds, false);
    drawViewportOverlay();
    drawGizmo();            // before picking so ImGuizmo::IsOver() is current
    handleViewportInput();
    drawCollisionShapes();  // with the final camera
    handleDrops();
    thumbnails_->endFrame(*assets_);

    // Anything that changed becomes an undo step as soon as the edit is finished.
    const bool finished = !ImGui::IsAnyItemActive() && !ImGuizmo::IsUsing() && !stroke_;
    // To find out, the whole scene is compared. While nobody does anything, now and then is enough; agents do it themselves.
    for (const ImGuiInputEvent& e : ImGui::GetCurrentContext()->InputEventsTrail) if (e.Type != ImGuiInputEventType_MousePos) quiet_ = 0;
    if (!finished) quiet_ = 0;
    ++quiet_;
    if (finished) {
        if (quiet_ < 30 || quiet_ % 15 == 0) commitChanges();
    } else if (!playing()) materials::follow(scene_, scene_.selectedId(), true);
    updateRecovery();
    updateTitle();

    ImGui::Render();
    return ImGui::GetDrawData();
}

void Editor::setupDockspace() {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGuiID dockId = ImGui::DockSpaceOverViewport(0, vp, ImGuiDockNodeFlags_PassthruCentralNode);

    // Default layout the first time (skipped if editor_layout.ini already has one).
    if (!layoutInit_) {
        layoutInit_ = true;
        ImGuiDockNode* node = ImGui::DockBuilderGetNode(dockId);
        if (node && !node->IsSplitNode()) {
            ImGui::DockBuilderRemoveNode(dockId);
            ImGui::DockBuilderAddNode(dockId, static_cast<ImGuiDockNodeFlags>(ImGuiDockNodeFlags_DockSpace) |
                                                  ImGuiDockNodeFlags_PassthruCentralNode);
            ImGui::DockBuilderSetNodeSize(dockId, vp->WorkSize);
            ImGuiID center = dockId;
            const float leftW  = std::min(ui::px(270), vp->WorkSize.x * 0.28f);
            const float rightW = std::min(ui::px(340), vp->WorkSize.x * 0.34f);
            ImGuiID left   = ImGui::DockBuilderSplitNode(center, ImGuiDir_Left, leftW / vp->WorkSize.x, nullptr, &center);
            ImGuiID right  = ImGui::DockBuilderSplitNode(center, ImGuiDir_Right, rightW / (vp->WorkSize.x - leftW), nullptr, &center);
            ImGui::DockBuilderDockWindow("Hierarchy", left);
            ImGui::DockBuilderDockWindow("Inspector", right);
            ImGui::DockBuilderDockWindow("Environment", right);
            ImGui::DockBuilderFinish(dockId);
        }
    }

    // Put the asset browser below the viewport, also in layouts saved before it existed.
    static bool assetsDocked = ImGui::FindWindowSettingsByID(ImHashStr("Assets")) != nullptr;
    if (!assetsDocked) {
        if (ImGuiDockNode* node = ImGui::DockBuilderGetCentralNode(dockId); node && node->Size.y > 0.0f) {
            assetsDocked       = true;
            const float height = std::min(ui::px(210), node->Size.y * 0.35f);
            ImGui::DockBuilderDockWindow("Assets", ImGui::DockBuilderSplitNode(node->ID, ImGuiDir_Down, height / node->Size.y, nullptr, nullptr));
            ImGui::DockBuilderFinish(dockId);
        }
    }

    if (ImGuiDockNode* central = ImGui::DockBuilderGetCentralNode(dockId)) {
        viewportPos_  = {central->Pos.x, central->Pos.y};
        viewportSize_ = {central->Size.x, central->Size.y};
    } else {
        viewportPos_  = {vp->WorkPos.x, vp->WorkPos.y};
        viewportSize_ = {vp->WorkSize.x, vp->WorkSize.y};
    }
}

// ---------------------------------------------------------------------------
// Panels
// ---------------------------------------------------------------------------

void Editor::drawMenuBar() {
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ui::px(9), ui::px(7)));  // taller bar
    const bool open = ImGui::BeginMainMenuBar();
    ImGui::PopStyleVar();
    if (!open) return;

    if (ImGui::BeginMenu("File")) {
        drawProjectMenu();
        ImGui::Separator();
        if (ImGui::MenuItem("New Scene", "Ctrl+N")) request(FileAction::New);
        if (ImGui::MenuItem("Open Scene...", "Ctrl+O")) request(FileAction::Open);
        drawRecentScenes();
        ImGui::Separator();
        if (ImGui::MenuItem("Save", "Ctrl+S", false, !playing())) save(false);
        if (ImGui::MenuItem("Save As...", "Ctrl+Shift+S", false, !playing())) save(true);
        if (ImGui::MenuItem("Rename Scene...", nullptr, false, !playing() && project_ && !project_.relative(scenePath_).empty())) askWhereTo(scenePath_);
        ImGui::SetItemTooltip("With everything in the project that names it");
        ImGui::Separator();
        if (ImGui::MenuItem("Import Model...", nullptr, false, !playing())) importModel();
        ImGui::Separator();
        if (ImGui::MenuItem("Exit", "Alt+F4")) glfwSetWindowShouldClose(window_.handle(), GLFW_TRUE);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        if (ImGui::MenuItem("Undo", "Ctrl+Z", false, !playing() && history_.canUndo())) history_.undo(scene_);
        if (history_.canUndo()) ImGui::SetItemTooltip("%s", history_.at(history_.place()).what.c_str());
        if (ImGui::MenuItem("Redo", "Ctrl+Y", false, !playing() && history_.canRedo())) history_.redo(scene_);
        if (history_.canRedo()) ImGui::SetItemTooltip("%s", history_.at(history_.place() + 1).what.c_str());
        ImGui::MenuItem("Undo List", nullptr, &showUndo_);
        ImGui::SetItemTooltip("What each step has done, and whether you or an agent did it");
        ImGui::Separator();
        const bool hasSel = !playing() && scene_.selected != entt::null;
        if (ImGui::MenuItem("Cut", "Ctrl+X", false, hasSel)) copySelected(true);
        if (ImGui::MenuItem("Copy", "Ctrl+C", false, hasSel)) copySelected(false);
        ImGui::SetItemTooltip("With everything beneath it; also for another scene");
        if (ImGui::MenuItem("Paste", "Ctrl+V", false, !playing())) paste();
        if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, hasSel)) duplicateSelected();
        if (ImGui::MenuItem("Duplicate Many...", nullptr, false, hasSel)) showRepeat_ = true;
        ImGui::SetItemTooltip("In a row or grid");
        if (ImGui::MenuItem("Split into Areas...", nullptr, false, !playing())) showSplit_ = true;
        ImGui::SetItemTooltip("For large worlds: games then only load what is near");
        if (ImGui::MenuItem("Drop", "End", false, hasSel)) dropSelected();
        ImGui::SetItemTooltip("Lets it down onto what is below it");
        if (ImGui::MenuItem("Delete", "Del", false, hasSel)) removeSelected();
        ImGui::Separator();
        if (ImGui::MenuItem("Group", "Ctrl+G", false, hasSel)) groupSelected();
        ImGui::SetItemTooltip("Puts them beneath a new entity, to move them together");
        const std::vector<entt::entity> tops = scene_.selectedTops();
        if (ImGui::MenuItem(hasSel && std::ranges::all_of(tops, [&](entt::entity e) { return scene_.has<Hidden>(e); }) ? "Show" : "Hide", "H", false, hasSel)) hideSelected();
        ImGui::SetItemTooltip("Only in the editor, so that it is not in the way. Games show it");
        const bool hidden = !scene_.registry().view<const Hidden>().empty();
        if (ImGui::MenuItem("Show Everything", nullptr, false, !playing() && hidden)) scene_.registry().clear<Hidden>();
        ImGui::Separator();
        if (ImGui::MenuItem("Select All", "Ctrl+A", false, !playing())) selectAll();
        if (ImGui::MenuItem("Deselect", "Esc", false, hasSel)) scene_.selected = entt::null;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Add", !playing())) {
        for (int i = 0; i < kPrimitiveCount; ++i) {
            auto type = static_cast<PrimitiveType>(i);
            if (ImGui::MenuItem(primitiveName(type))) addPrimitive(type);
        }
        ImGui::Separator();
        if (ImGui::BeginMenu("Building Block")) {
            drawAddBlockMenu();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Light")) {
            drawAddLightMenu();
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Terrain")) addTerrain();
        ImGui::SetItemTooltip("Ground with hills and several materials, to be shaped and painted with brushes");
        if (ImGui::MenuItem("Decal")) addDecal("", nullptr);
        ImGui::SetItemTooltip("Dirt, signs, cracks and other pictures on what is there already");
        if (ImGui::MenuItem("Water")) addWater();
        ImGui::SetItemTooltip("A flat surface with waves, that one sees into and that reflects. It is a material: change it, or use it for other shapes");
        if (ImGui::MenuItem("Mirror")) addMirror();
        ImGui::SetItemTooltip("A pane that shows what is in front of it");
        if (ImGui::BeginMenu("Particles")) {
            drawAddParticlesMenu();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("User Interface")) {
            drawAddUiMenu();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Camera")) {
            drawAddCameraMenu();
            ImGui::EndMenu();
        }
        if (ImGui::MenuItem("Player")) addPlayer();
        if (ImGui::MenuItem("Sound")) addSoundFile("", nullptr);
        if (ImGui::MenuItem("Empty")) scene_.addEmpty({camera_.target.x, 0.5f, camera_.target.z});
        ImGui::SetItemTooltip("An entity without components; add them in the Inspector");
        if (ImGui::MenuItem("Import Model...")) importModel();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        ImGui::MenuItem("Assets", nullptr, &showAssets_);
        ImGui::MenuItem("Project", nullptr, &showProject_, static_cast<bool>(project_));
        ImGui::MenuItem("Game Settings", nullptr, &showGameSettings_, static_cast<bool>(project_));
        ImGui::SetItemTooltip("What the players can change, such as volumes and keys, and what it is at first");
        ImGui::MenuItem("Languages", nullptr, &showTexts_, static_cast<bool>(project_));
        ImGui::SetItemTooltip("The texts of the game, and what they are called in other languages");
        if (ImGui::MenuItem("Check Scene", nullptr, &showCheck_)) checkedStructure_ = 0;
        ImGui::SetItemTooltip("Finds missing files, things inside of each other, places that nobody can walk to, and other mistakes");
        ImGui::MenuItem("Game Tests", nullptr, &showTests_, static_cast<bool>(project_));
        ImGui::SetItemTooltip("Play scenes by themselves, and say whether everything happened as it should");
        ImGui::MenuItem("Performance", nullptr, &showPerformance_);
        ImGui::MenuItem("Animation", nullptr, &showAnimation_);
        ImGui::SetItemTooltip("States, transitions, layers and more of the selected object");
        ImGui::MenuItem("Graph", nullptr, &graph_.shown);
        ImGui::SetItemTooltip("Scripts that are drawn instead of written");
        ImGui::MenuItem("Game Events", nullptr, &showEvents_);
        ImGui::SetItemTooltip("Collisions, triggers and messages of the running game");
        ImGui::MenuItem("Input Mapping", nullptr, &showInput_);
        ImGui::SetItemTooltip("Which keys and buttons do what in the game");
        ImGui::MenuItem("Sound Mixer", nullptr, &showMixer_);
        ImGui::SetItemTooltip("Volumes of music, effects and more, and what is playing");
        ImGui::MenuItem("Saved Games", nullptr, &showSaves_);
        ImGui::SetItemTooltip("Save the running game, and go on from there at any time");
        ImGui::MenuItem("Multiplayer", nullptr, &showMultiplayer_, static_cast<bool>(project_));
        ImGui::SetItemTooltip("Host the running game or join another one, and see who is there");
        ImGui::MenuItem("Collision Layers", nullptr, &showLayers_);
        ImGui::SetItemTooltip("Which objects pass through each other");
        ImGui::MenuItem("Game UI", nullptr, &showGameUi_);
        ImGui::SetItemTooltip("Whether the menus and displays of the game are shown while editing");
        ImGui::MenuItem("Walkable Ground", nullptr, &showWalkable_);
        ImGui::SetItemTooltip("Shows where characters with a Navigator can walk. The settings are in Environment");
        ImGui::MenuItem("Collision Shapes", nullptr, &showCollision_);
        ImGui::SetItemTooltip("Draws what objects really collide as, also while playing.\nGreen: static. Orange: dynamic. Yellow: triggers. Blue: players");
        ImGui::MenuItem("Drawings of Scripts", nullptr, &showDrawings_);
        ImGui::SetItemTooltip("Lines and texts that scripts draw into the world to find errors, such as with game.draw_line().\nFinished games never show them");
        if (ImGui::BeginMenu("Picture Quality")) {
            const std::string suits = std::string("Automatic (") + Quality::name(renderer_.suggestedQuality()) + ")";
            for (const std::string& name : {"Automatic", "Low", "Medium", "High", "Very high"}) {
                std::string ignored;
                if (ImGui::MenuItem(name == "Automatic" ? suits.c_str() : name.c_str(), nullptr, quality_ == name)) setPictureQuality(name, ignored), saveRecents();
            }
            ImGui::EndMenu();
        }
        ImGui::SetItemTooltip("Only of this editor. What players can choose is in Game Settings");
        if (ImGui::MenuItem("Steady Picture", nullptr, renderer_.settings.steady)) steadyPicture(!renderer_.settings.steady), saveRecents();
        ImGui::SetItemTooltip("Mixes each picture with those before it, so that edges are smooth and fine things don't shimmer.\nPlayers have a setting of their own for it");
        if (ImGui::BeginMenu("Resolution")) {
            for (const int percent : {100, 85, 75, 67, 50, 40}) {
                if (ImGui::MenuItem((std::to_string(percent) + " %").c_str(), nullptr, std::lround(pictureScale_ * 100.0f) == percent)) scalePicture(static_cast<float>(percent) / 100.0f, fsrPicture_), saveRecents();
            }
            ImGui::Separator();
            if (ImGui::MenuItem("AMD FSR 2", nullptr, fsrPicture_, renderer_.settings.steady)) scalePicture(pictureScale_, !fsrPicture_), saveRecents();
            ImGui::SetItemTooltip("Makes the picture large again by FSR 2, if it is steady. At about 50 %% it is sharper than the engine's own way,\nbut takes the graphics card about half a millisecond more in Full HD");
            ImGui::EndMenu();
        }
        ImGui::SetItemTooltip("Of the scene, compared with the window, on top of what the quality asks for. Less is faster");
        ImGui::MenuItem("Grid", nullptr, &renderer_.settings.showGrid);
        ImGui::MenuItem("Selection Outline", nullptr, &renderer_.settings.showSelectionOutline);
        ImGui::Separator();
        if (ImGui::MenuItem("Focus Selected", "F", false, scene_.selected != entt::null)) focusSelected();
        if (ImGui::MenuItem("Reset Camera")) camera_.reset();
        ImGui::Separator();
        if (ImGui::MenuItem("Error Log") && !FileDialog::openTextEditor(window_.handle(), editorLog::file())) notify("The log is " + editorLog::file(), true);
        ImGui::SetItemTooltip("What went wrong since the editor was started. The one of the time before is beside it:\n%s", editorLog::file().c_str());
        ImGui::MenuItem("ImGui Demo", nullptr, &showDemo_);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Plugins")) {
        plugins_->drawMenu();
        ImGui::EndMenu();
    }
    drawPlayControls();
    ImGui::EndMainMenuBar();
}

void Editor::drawHierarchy() {
    ImGui::Begin("Hierarchy");

    ui::sectionHeader("Add");
    ImGui::BeginDisabled(playing());
    const float gap   = ui::px(6);
    const float tileW = std::floor((ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(gap, gap));
    for (int i = 0; i < kPrimitiveCount; ++i) {
        auto type = static_cast<PrimitiveType>(i);
        if (i % 3 != 0) ImGui::SameLine();
        if (ui::iconTile(ui::primitiveIcon(type), primitiveName(type), ImVec2(tileW, ui::px(56)))) addPrimitive(type);
    }
    if (ui::iconTile(ui::Icon::Light, "Light", ImVec2(tileW, ui::px(56)))) ImGui::OpenPopup("##addLight");
    ImGui::SameLine();
    if (ui::iconTile(ui::Icon::Camera, "Camera", ImVec2(tileW, ui::px(56)))) ImGui::OpenPopup("##addCamera");
    ImGui::SameLine();
    if (ui::iconTile(ui::Icon::Player, "Player", ImVec2(tileW, ui::px(56)))) addPlayer();
    if (ui::iconTile(ui::Icon::Sound, "Sound", ImVec2(tileW, ui::px(56)))) addSoundFile("", nullptr);
    ImGui::SameLine();
    if (ui::iconTile(ui::Icon::Import, "Model...", ImVec2(tileW, ui::px(56)))) importModel();
    ImGui::SameLine();
    if (ui::iconTile(ui::Icon::Interface, "UI", ImVec2(tileW, ui::px(56)))) ImGui::OpenPopup("##addUi");
    ImGui::SetItemTooltip("Menus and displays of the game: texts, buttons and more, over the picture");
    if (ui::iconTile(ui::Icon::Fire, "Particles", ImVec2(tileW, ui::px(56)))) ImGui::OpenPopup("##addParticles");
    ImGui::SetItemTooltip("Fire, smoke, sparks and the like");
    ImGui::SameLine();
    if (ui::iconTile(ui::Icon::Terrain, "Terrain", ImVec2(tileW, ui::px(56)))) addTerrain();
    ImGui::SetItemTooltip("Ground with hills and several materials, to be shaped and painted with brushes");
    ImGui::SameLine();
    if (ui::iconTile(ui::Icon::Decal, "Decal", ImVec2(tileW, ui::px(56)))) addDecal("", nullptr);
    ImGui::SetItemTooltip("Dirt, signs, cracks and other pictures on what is there already. Or drag a texture into the view with Ctrl held");
    ImGui::PopStyleVar();
    if (ImGui::BeginPopup("##addLight")) {
        drawAddLightMenu();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##addParticles")) {
        drawAddParticlesMenu();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##addUi")) {
        drawAddUiMenu();
        ImGui::EndPopup();
    }
    if (ImGui::BeginPopup("##addCamera")) {
        drawAddCameraMenu();
        ImGui::EndPopup();
    }
    ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Scene", std::to_string(scene_.entities().size()).c_str());

    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##search", "Search", &search_, ImGuiInputTextFlags_EscapeClearsAll | ImGuiInputTextFlags_EnterReturnsTrue)) selectAll();
    ImGui::SetItemTooltip("By name, by what it is, such as light, sound or camera, or by its script.\nEnter selects all that were found");
    std::function<void()> pending;  // after the list, because it may change the rows
    if (!ImGui::GetDragDropPayload()) dragged_ = 0;
    const float rowHeight = ui::px(28) + ui::px(2);
    // Something that was selected elsewhere is brought into view.
    bool reveal = false;
    if (scene_.selectedId() != revealed_) {
        revealed_ = scene_.selectedId();
        reveal    = revealed_ != 0;
        if (reveal) {
            for (entt::entity p = scene_.parent(scene_.selected); p != entt::null; p = scene_.parent(p)) {
                if (collapsed_.erase(scene_.id(p))) rowsStructure_ = 0;
            }
        }
    }
    updateRows();
    if (ImGui::BeginChild("##entities")) {
        if (reveal && std::ranges::find(rows_, scene_.selected, &Row::entity) != rows_.end()) {
            const float y    = static_cast<float>(std::find_if(rows_.begin(), rows_.end(), [&](const Row& r) { return r.entity == scene_.selected; }) - rows_.begin()) * rowHeight;
            const float view = ImGui::GetWindowHeight();
            if (y < ImGui::GetScrollY() || y + rowHeight > ImGui::GetScrollY() + view) ImGui::SetScrollY(std::max(y - view * 0.4f, 0.0f));
        }
        if (dragged_ && ImGui::IsWindowHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {  // scroll at the edges
            const float y = ImGui::GetMousePos().y - ImGui::GetWindowPos().y, edge = ui::px(24), speed = ui::px(600) * ImGui::GetIO().DeltaTime;
            if (y < edge) ImGui::SetScrollY(ImGui::GetScrollY() - speed);
            else if (y > ImGui::GetWindowHeight() - edge) ImGui::SetScrollY(ImGui::GetScrollY() + speed);
        }
        if (scene_.entities().empty()) {
            ui::emptyState(ui::Icon::Cube, "Empty scene", "Add something above to get started.");
        } else if (rows_.empty()) {
            ui::emptyState(ui::Icon::Focus, "Nothing found", "No name, component or script contains that.");
        }
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, 0));
        // Only the rows that can be seen, and the one with an open menu.
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows_.size()));
        if (rowWithMenu_ >= 0 && rowWithMenu_ < clipper.ItemsCount) clipper.IncludeItemByIndex(rowWithMenu_);
        rowWithMenu_ = -1;
        while (clipper.Step()) for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
            const auto [e, hasChildren] = rows_[static_cast<size_t>(row)];
            ImGui::PushID(static_cast<int>(scene_.id(e)));
            drawEntityRow(e, hasChildren);
            // Style vars would otherwise leak into the context menu.
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ui::px(8), ui::px(7)));
            if (ImGui::BeginPopupContextItem("##context")) {
                if (!scene_.isSelected(e)) scene_.selected = e;
                rowWithMenu_   = row;
                const bool one = scene_.selectedIds().size() == 1;
                if (ImGui::MenuItem("Focus", "F")) focusSelected();
                if (ImGui::MenuItem("Add empty child", nullptr, false, !playing() && one)) pending = [this, e] {
                    const entt::entity child = scene_.addEmpty(glm::vec3(0.0f));
                    scene_.setParent(child, e, entt::null, false);
                };
                if (ImGui::MenuItem("Detach from parent", nullptr, false, !playing() && scene_.parent(e) != entt::null)) pending = [this] {
                    for (const entt::entity x : scene_.selectedTops()) if (!scene_.locked(x)) scene_.setParent(x, entt::null);
                };
                if (ImGui::MenuItem("Group", "Ctrl+G", false, !playing())) pending = [this] { groupSelected(); };
                ImGui::SetItemTooltip("Puts them beneath a new entity, to move them together");
                if (ImGui::MenuItem("Cut", "Ctrl+X", false, !playing())) pending = [this] { copySelected(true); };
                if (ImGui::MenuItem("Copy", "Ctrl+C", false, !playing())) pending = [this] { copySelected(false); };
                if (ImGui::MenuItem("Paste", "Ctrl+V", false, !playing())) pending = [this] { paste(); };
                if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, !playing())) pending = [this] { duplicateSelected(); };
                if (ImGui::MenuItem("Make prefab", nullptr, false, !playing() && one)) pending = [this, e] { makePrefab(e); };
                ImGui::SetItemTooltip("Saves it with everything beneath it as a file among the assets, which can be placed many times.\nWhen the file changes, all copies follow");
                if (ImGui::MenuItem(scene_.has<Hidden>(e) ? "Show" : "Hide", "H", false, !playing())) pending = [this] { hideSelected(); };
                ImGui::SetItemTooltip("Only in the editor, with everything beneath it, so that it is not in the way. Games show it");
                if (ImGui::MenuItem(scene_.has<Locked>(e) ? "Unlock" : "Lock", nullptr, false, !playing())) pending = [this] { lockSelected(); };
                ImGui::SetItemTooltip("Locked things, with everything beneath them, cannot be clicked in the viewport, changed or deleted, by agents either");
                if (ImGui::MenuItem("Delete", "Del", false, !playing())) pending = [this] { removeSelected(); };
                ImGui::EndPopup();
            }
            ImGui::PopStyleVar();
            ImGui::PopID();
        }
        ImGui::PopStyleVar();
        if (dragged_) dropBelowRows();
    }
    ImGui::EndChild();
    if (pending) pending();
    ImGui::End();
}

// The upper and lower quarter of a row put the dragged entity before or after it, the rest makes it a child.
void Editor::dropOnRow(entt::entity e) {
    if (playing() || searching() || !ImGui::BeginDragDropTarget()) return;
    const entt::entity dragged = dragged_ ? scene_.findById(dragged_) : entt::entity{entt::null};
    if (dragged != entt::null && !scene_.isWithin(e, dragged) && !scene_.locked(dragged)) {
        const ImVec2 low = ImGui::GetItemRectMin(), high = ImGui::GetItemRectMax();
        const float  at     = (ImGui::GetMousePos().y - low.y) / std::max(high.y - low.y, 1.0f);
        const float  indent = ui::px(14) * static_cast<float>(scene_.depth(e));
        entt::entity parent = e, before = entt::null;
        float        left = low.x + indent;
        const auto   all  = scene_.subtree(e);
        if (at < 0.25f) {
            parent = scene_.parent(e);
            before = e;
        } else if (at > 0.75f) {
            if (all.size() > 1 && !collapsed_.contains(scene_.id(e))) {  // below it is its first child
                before = all[1];
                left += ui::px(14);
            } else {
                parent             = scene_.parent(e);
                const auto&  order = scene_.entities();
                const size_t next  = static_cast<size_t>(all.data() - order.data()) + all.size();
                if (next < order.size() && scene_.parent(order[next]) == parent) before = order[next];
            }
        }
        // Its own place: nothing to do, but it would otherwise look as if this wasn't allowed.
        const bool here = before == dragged;
        if (ImGui::AcceptDragDropPayload("ENTITY", ImGuiDragDropFlags_AcceptNoDrawDefaultRect | ImGuiDragDropFlags_AcceptBeforeDelivery)) {
            ImDrawList* dl = ImGui::GetWindowDrawList();
            if (at < 0.25f || at > 0.75f) {
                const float y = at < 0.25f ? low.y : high.y;
                dl->AddLine(ImVec2(left + ui::px(4), y), ImVec2(high.x, y), ui::color::kAccent, ui::px(2));
            } else {
                dl->AddRect(ImVec2(left, low.y), high, ui::color::kAccent, ImGui::GetStyle().FrameRounding, 0, ui::px(1.5f));
            }
            if (ImGui::GetDragDropPayload()->IsDelivery() && !(here && scene_.selectedIds().size() < 2)) moveDragged(parent, before);
        }
    }
    ImGui::EndDragDropTarget();
}

void Editor::dropBelowRows() {
    const ImVec2 space = ImGui::GetContentRegionAvail();
    ImGui::InvisibleButton("##end", ImVec2(std::max(space.x, 1.0f), std::max(space.y, ui::px(28))));
    if (playing() || !ImGui::BeginDragDropTarget()) return;
    if (ImGui::AcceptDragDropPayload("ENTITY", ImGuiDragDropFlags_AcceptNoDrawDefaultRect | ImGuiDragDropFlags_AcceptBeforeDelivery)) {
        const ImVec2 low = ImGui::GetItemRectMin();
        ImGui::GetWindowDrawList()->AddLine(ImVec2(low.x + ui::px(4), low.y), ImVec2(ImGui::GetItemRectMax().x, low.y), ui::color::kAccent, ui::px(2));
        if (ImGui::GetDragDropPayload()->IsDelivery()) moveDragged(entt::null, entt::null);
    }
    ImGui::EndDragDropTarget();
}

// One hierarchy entry, indented by its depth: an arrow if it has children, an icon for its main component in the
// object's colour, then its name.
void Editor::drawEntityRow(entt::entity e, bool hasChildren) {
    ImVec2        p = ImGui::GetCursorScreenPos();
    const ImVec2  size(std::max(ImGui::GetContentRegionAvail().x, 1.0f), ui::px(28));
    const ImVec2  q(p.x + size.x, p.y + size.y);
    const float   rowLeft = p.x;
    // Deep ones are indented less than they should be, rather than out of sight.
    if (!searching()) p.x += std::min(ui::px(14) * static_cast<float>(scene_.depth(e)), size.x * 0.5f);
    const EntityId id      = scene_.id(e);
    const bool     onArrow = hasChildren && ImGui::GetMousePos().x >= p.x && ImGui::GetMousePos().x < p.x + ui::px(18);

    // With the gap below it, so that something can be dropped anywhere.
    if (ImGui::InvisibleButton("##row", ImVec2(size.x, size.y + ui::px(2)))) {
        if (onArrow) {
            if (!collapsed_.erase(id)) collapsed_.insert(id);
            rowsStructure_ = 0;
        } else {
            clickRow(e);
        }
    }
    const bool hovered = ImGui::IsItemHovered();
    if (!playing() && ImGui::BeginDragDropSource(ImGuiDragDropFlags_SourceNoDisableHover)) {
        dragged_ = id;
        ImGui::SetDragDropPayload("ENTITY", &id, sizeof(id));
        const size_t together = scene_.isSelected(e) ? scene_.selectedTops().size() : 1;
        ImGui::TextUnformatted(together > 1 ? (std::to_string(together) + " objects").c_str() : scene_.name(e).c_str());
        ImGui::EndDragDropSource();
    }
    dropOnRow(e);
    if (hovered && !onArrow && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !ImGui::GetIO().KeyCtrl && !ImGui::GetIO().KeyShift) {
        scene_.selected = e;
        focusSelected();
    }

    const bool   selected = scene_.isSelected(e), hidden = scene_.hidden(e);
    ImDrawList*  dl = ImGui::GetWindowDrawList();
    if (selected || hovered) {
        const ImU32 bg = selected ? ImGui::GetColorU32(ImGuiCol_Header) : ui::color::kFrame;
        dl->AddRectFilled(ImVec2(rowLeft, p.y), q, bg, ImGui::GetStyle().FrameRounding);
    }
    if (hasChildren) {
        const ImVec2 c(p.x + ui::px(9), p.y + size.y * 0.5f);
        const float  a   = ui::px(3.5f);
        const ImU32  col = hovered && onArrow ? ui::color::kText : ui::color::kTextDim;
        if (collapsed_.contains(id)) dl->AddTriangleFilled(ImVec2(c.x - a * 0.6f, c.y - a), ImVec2(c.x + a * 0.8f, c.y), ImVec2(c.x - a * 0.6f, c.y + a), col);
        else dl->AddTriangleFilled(ImVec2(c.x - a, c.y - a * 0.6f), ImVec2(c.x + a, c.y - a * 0.6f), ImVec2(c.x, c.y + a * 0.8f), col);
    }

    const MeshRenderer* mesh    = scene_.find<MeshRenderer>(e);
    const Light*   light   = scene_.find<Light>(e);
    const Surface*      surface = mesh || scene_.has<Decal>(e) ? scene_.find<Surface>(e) : nullptr;
    const ui::Icon      icon    = scene_.has<PlayerController>(e) ? ui::Icon::Player
                                : mesh                            ? ui::primitiveIcon(mesh->shape)
                                : scene_.has<Terrain>(e)          ? ui::Icon::Terrain
                                : scene_.has<Decal>(e)            ? ui::Icon::Decal
                                : scene_.has<ParticleEmitter>(e)  ? ui::Icon::Fire
                                : light                           ? ui::Icon::Light
                                : scene_.has<GameCamera>(e)       ? ui::Icon::Camera
                                : scene_.has<UiElement>(e)        ? ui::Icon::Interface
                                : scene_.has<AudioSource>(e) || scene_.has<AudioListener>(e) ? ui::Icon::Sound
                                                                  : ui::Icon::Move;  // only a place
    const glm::vec3     color   = surface ? surface->color : light && !mesh ? light->color : glm::vec3(0.6f);
    const ImVec2   iconCenter(p.x + ui::px(28), p.y + size.y * 0.5f);
    if (surface && surface->gradient) ui::drawIconRainbow(dl, icon, iconCenter, ui::px(16));
    else ui::drawIcon(dl, icon, iconCenter, ui::px(16), ImGui::GetColorU32(ImVec4(color.x, color.y, color.z, 1.0f)));

    const char*  name  = scene_.name(e).empty() ? "(unnamed)" : scene_.name(e).c_str();
    const bool   locked = scene_.locked(e);
    const float  right  = q.x - ui::px((locked ? 24.0f : 6.0f) + (hidden ? 18.0f : 0.0f));
    if (hidden) ui::drawIcon(dl, ui::Icon::Hidden, ImVec2(right + ui::px(9), iconCenter.y), ui::px(12), scene_.has<Hidden>(e) ? ui::color::kText : ui::color::kTextDim);
    if (locked) ui::drawIcon(dl, ui::Icon::Lock, ImVec2(q.x - ui::px(13), iconCenter.y), ui::px(12), scene_.has<Locked>(e) ? ui::color::kText : ui::color::kTextDim);
    if (const float glow = agentGlow(id); glow > 0.0f) dl->AddRectFilled(ImVec2(rowLeft, p.y + ui::px(3)), ImVec2(rowLeft + ui::px(3), q.y - ui::px(3)), ImGui::GetColorU32(ImVec4(0.25f, 0.85f, 1.0f, glow)), ui::px(1.5f));
    const ImVec2 textPos(p.x + ui::px(44), std::round(p.y + (size.y - ImGui::GetFontSize()) * 0.5f));
    if (right > textPos.x) {
        const bool part = scene_.has<PrefabPart>(e);  // of a copy of a prefab
        if (part || hidden) ImGui::PushStyleColor(ImGuiCol_Text, hidden ? ui::color::kTextDim : ui::color::kAccent);
        ImGui::RenderTextEllipsis(dl, textPos, ImVec2(right, q.y), right, right, name, nullptr, nullptr);
        if (part || hidden) ImGui::PopStyleColor();
    }
}

template <typename C>
bool Editor::componentSection(entt::entity e, const char* title) {
    if (!scene_.has<C>(e)) return false;
    ImGui::PushID(title);
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    const float width = ImGui::GetContentRegionAvail().x, size = ui::px(24);
    const float left  = ImGui::GetCursorPosX();
    ui::sectionHeader(title);
    ImGui::SameLine(left + width - size);
    ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ui::px(2));
    const bool remove = ui::iconButton("##remove", ui::Icon::Trash, nullptr, ImVec2(size, size), false, ui::color::kTextDim);
    ImGui::SetItemTooltip("Remove component");
    ImGui::PopID();
    if (remove) scene_.registry().remove<C>(e);
    return !remove;
}

// What is changed about the first of several entities is changed about all of them.
void Editor::drawInspector() {
    changeSelected([this] { inspect(); });
}

void Editor::inspect() {
    ImGui::Begin("Inspector");
    const entt::entity e = scene_.selected;
    if (e == entt::null) {
        ui::emptyState(ui::Icon::Focus, "Nothing selected", "Click an object in the viewport or the hierarchy to edit it.");
        ImGui::End();
        return;
    }
    const bool locked = scene_.locked(e);
    if (locked && !playing()) {
        entt::entity by = e;
        while (!scene_.has<Locked>(by)) by = scene_.parent(by);
        if (ui::iconButton("##unlock", ui::Icon::Lock, by == e ? "Unlock" : ("Unlock " + scene_.name(by)).c_str(), ImVec2(-FLT_MIN, 0))) scene_.registry().remove<Locked>(by);
        ImGui::SetItemTooltip("It is locked: neither you nor agents can change it by accident");
        ImGui::Dummy(ImVec2(0, ui::px(4)));
    }
    ImGui::BeginDisabled(playing() || locked);  // changes would be lost when play mode stops

    if (const size_t many = scene_.selectedIds().size(); many > 1) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("%zu objects are selected. What you change here changes for all of them, except the name.", many);
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, ui::px(4)));
    }
    ui::sectionHeader("Object");
    ui::propertyLabel("Name");
    ImGui::InputText("##name", &scene_.name(e));

    if (const entt::entity parent = scene_.parent(e); parent != entt::null) {
        ui::propertyLabel("Parent");
        const float  button = ui::px(28), gap = ui::px(6);
        const ImVec2 size(std::max(ImGui::GetContentRegionAvail().x - button - gap, 1.0f), 0);
        const bool   select = ImGui::Button((scene_.name(parent) + "###parent").c_str(), size);
        ImGui::SetItemTooltip("Select the parent");
        ImGui::SameLine(0.0f, gap);
        const bool detach = ui::iconButton("##detach", ui::Icon::Trash, nullptr, ImVec2(button, 0));
        ImGui::SetItemTooltip("Detach from the parent; stays where it is");
        if (detach) scene_.setParent(e, entt::null);
        if (select) scene_.selected = parent;
    }
    drawPrefab(e);
    if (scene_.selected != e) {  // it was updated, which gives it another handle
        ImGui::EndDisabled();
        ImGui::End();
        return;
    }
    if (!scene_.has<UiElement>(e) || scene_.has<MeshRenderer>(e)) drawTransform(e);
    if (componentSection<Tags>(e, "Tags")) drawTags(e);
    if (componentSection<UiElement>(e, "User Interface")) drawUi(e);

    if (componentSection<Area>(e, "Area")) drawArea(e);
    if (componentSection<Terrain>(e, "Terrain")) drawTerrain(e);
    if (componentSection<MeshRenderer>(e, "Mesh")) drawMesh(e);
    if (componentSection<Decal>(e, "Decal")) drawDecal(e);
    if (componentSection<Surface>(e, "Material")) {
        drawMaterialFile(e, *scene_.find<Surface>(e));
        drawMaterial(*scene_.find<Surface>(e), scene_.find<MeshRenderer>(e));
    }
    if (componentSection<Animator>(e, "Animation")) drawAnimation(e);
    if (componentSection<BoneAttachment>(e, "Bone")) drawAttachment(e);
    if (componentSection<Light>(e, "Light")) drawLight(*scene_.find<Light>(e));
    if (componentSection<ParticleEmitter>(e, "Particles")) drawParticles(e);
    if (componentSection<RigidBody>(e, "Physics")) drawPhysics(*scene_.find<RigidBody>(e), scene_.has<PlayerController>(e));
    if (componentSection<Joint>(e, "Joint")) drawJoint(e);
    if (componentSection<PlayerController>(e, "Player")) drawPlayer(*scene_.find<PlayerController>(e));
    if (componentSection<Navigator>(e, "Navigator")) drawNavigator(e);
    if (componentSection<GameCamera>(e, "Camera")) drawCamera(e);
    if (componentSection<AudioSource>(e, "Sound")) drawSound(e);
    if (componentSection<Scripts>(e, "Scripts")) drawScripts(e);
    if (componentSection<NetworkObject>(e, "Network")) drawNetworkObject(e);
    if (componentSection<AudioListener>(e, "Listener")) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("The game is heard from here instead of from the camera.");
        ImGui::PopTextWrapPos();
    }
    ImGui::Dummy(ImVec2(0, ui::px(6)));
    drawAddComponent(e);

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Actions");
    const float  gap = ui::px(6);
    const ImVec2 size(std::floor((ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f), 0);
    if (ui::iconButton("##focus", ui::Icon::Focus, "Focus", size)) focusSelected();
    ImGui::SetItemTooltip("Focus (F)");
    ImGui::SameLine(0.0f, gap);
    if (ui::iconButton("##duplicate", ui::Icon::Duplicate, "Duplicate", size)) duplicateSelected();
    ImGui::SetItemTooltip("Duplicate (Ctrl+D)");
    ImGui::SameLine(0.0f, gap);
    if (ui::iconButton("##delete", ui::Icon::Trash, "Delete", size, false, ui::color::kDanger)) removeSelected();
    ImGui::SetItemTooltip("Delete (Del)");

    ImGui::EndDisabled();
    ImGui::End();
}

void Editor::drawTransform(entt::entity e) {
    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Transform");
    const bool child = scene_.parent(e) != entt::null;
    if (child) {
        ui::propertyLabel("Relative to");
        const float  gap = ui::px(6);
        const ImVec2 size(std::floor((ImGui::GetContentRegionAvail().x - gap) * 0.5f), 0);
        if (ui::iconButton("##local", ui::Icon::Local, "Parent", size, !showWorld_)) showWorld_ = false;
        ImGui::SameLine(0.0f, gap);
        if (ui::iconButton("##world", ui::Icon::World, "World", size, showWorld_)) showWorld_ = true;
    }
    const bool world = child && showWorld_;
    if (world) {
        // Keep the angles that were entered for as long as they still describe where the entity is.
        const WorldTransform now   = scene_.world(e);
        const bool           known = worldEditId_ == scene_.id(e) && std::abs(glm::dot(worldEdit_.orientation(), now.rotation)) > 0.999999f;
        const glm::vec3      angles = worldEdit_.rotation;
        worldEditId_ = scene_.id(e);
        worldEdit_   = now.asTransform();
        if (known) worldEdit_.rotation = angles;
    }
    Transform& transform = world ? worldEdit_ : scene_.transform(e);
    bool       changed   = false;
    ui::propertyLabel("Position");
    changed |= ui::dragVec3("position", &transform.position.x, 0.02f, 0.0f, 0.0f, "%.2f");
    if (hasDirection(e)) {
        ui::propertyLabel("Rotation");
        changed |= ui::dragVec3("rotation", &transform.rotation.x, 0.5f, 0.0f, 0.0f, "%.1f°");
    }
    if (hasExtent(e)) {
        ui::propertyLabel("Scale");
        const float lowest = child && !world ? kMinChildScale : kMinScale;
        changed |= ui::dragVec3("scale", &transform.scale.x, 0.01f, lowest, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }
    if (world && changed) scene_.setWorld(e, transform);
    ui::propertyLabel("");
    if (ui::iconButton("##reset", ui::Icon::Reset, "Reset transform", ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
        scene_.transform(e) = {glm::vec3(0.0f, child ? 0.0f : 0.5f, 0.0f), glm::vec3(0.0f), glm::vec3(1.0f)};
    }
}

void Editor::drawAddComponent(entt::entity e) {
    entt::registry& registry = scene_.registry();
    if (ImGui::Button("Add component", ImVec2(-FLT_MIN, 0))) ImGui::OpenPopup("##components");
    if (!ImGui::BeginPopup("##components")) return;
    auto item = [&]<typename C>(const char* name, const char* tip) {
        if (ImGui::MenuItem(name, nullptr, false, !scene_.has<C>(e))) {
            if constexpr (std::is_same_v<C, Surface>) registry.emplace<C>(e, defaultSurface(scene_.find<MeshRenderer>(e)));
            else registry.emplace<C>(e);
            if constexpr (std::is_same_v<C, Decal>) if (!scene_.has<Surface>(e)) registry.emplace<Surface>(e).color = glm::vec3(1.0f);
            // A character walks at once, unless its animations have been set up already.
            if constexpr (std::is_same_v<C, PlayerController>) if (const Animator* a = scene_.find<Animator>(e); a && a->simple()) animation::setUpPlayer(scene_, e);
            if constexpr (std::is_same_v<C, Navigator>) if (const Animator* a = scene_.find<Animator>(e); a && a->simple()) animation::setUpNavigator(scene_, e);
        }
        ImGui::SetItemTooltip("%s", tip);
    };
    item.operator()<MeshRenderer>("Mesh", "A shape or model that can be seen");
    item.operator()<Surface>("Material", "Colour, roughness, metal and textures of the mesh");
    item.operator()<Terrain>("Terrain", "Hills and plains with several materials. Solid together with static physics");
    item.operator()<Decal>("Decal", "Puts the material of this object onto the surfaces within its box, instead of a mesh");
    item.operator()<Area>("Area", "What is beneath this object is only loaded while somebody is near");
    item.operator()<Light>("Light", "Point, spot or directional");
    item.operator()<ParticleEmitter>("Particles", "Fire, smoke, sparks and the like");
    item.operator()<RigidBody>("Physics", "Collides, and falls if dynamic. Without a mesh it is an invisible box");
    item.operator()<Joint>("Joint", "Connects its physics with another object: hinge, slider, ball, spring or fixed");
    item.operator()<PlayerController>("Player", "Controlled with WASD and Space in play mode");
    item.operator()<Navigator>("Navigator", "Walks by itself to where scripts send it, or follows another object");
    item.operator()<GameCamera>("Camera", "Shows the game in play mode: fixed, following, or in first or third person");
    item.operator()<AudioSource>("Sound", "Plays a sound file");
    item.operator()<Scripts>("Scripts", "Game code in Python");
    item.operator()<Tags>("Tags", "What the object is, such as enemy, for scripts to find all of a kind");
    item.operator()<UiElement>("User Interface", "A part of the game's menus and displays, drawn over the picture");
    item.operator()<AudioListener>("Listener", "Where the game is heard from; otherwise that is the camera");
    if (project_.multiplayer.kind != Project::Multiplayer::Kind::Off) item.operator()<NetworkObject>("Network", "The same for everybody in a multiplayer game: the server decides, the others see it");
    if (animation::rigOf(scene_.find<MeshRenderer>(e))) item.operator()<Animator>("Animation", "Plays the clips of the model");
    const entt::entity parent = scene_.parent(e);
    if (parent != entt::null && animation::rigOf(scene_.find<MeshRenderer>(parent))) item.operator()<BoneAttachment>("Bone", "Follows a bone of the parent, such as a sword a hand");
    ImGui::EndPopup();
}

void Editor::drawMesh(entt::entity e) {
    MeshRenderer& mesh = *scene_.find<MeshRenderer>(e);
    ui::propertyLabel("Shape");
    const std::string model = mesh.modelPath.empty() ? std::string() : files::fileName(mesh.modelPath);
    if (ImGui::BeginCombo("##shape", mesh.block ? "Building block" : model.empty() ? primitiveName(mesh.shape) : model.c_str())) {
        for (int i = 0; i < kPrimitiveCount; ++i) {
            const auto type = static_cast<PrimitiveType>(i);
            if (ImGui::Selectable(primitiveName(type), model.empty() && !mesh.block && mesh.shape == type)) mesh.setShape(type);
        }
        if (ImGui::Selectable("Building block", mesh.block.has_value()) && !mesh.block) mesh.setBlock(BuildingBlock::standard(BuildingBlock::Kind::Stairs));
        ImGui::EndCombo();
    }
    if (mesh.block) drawBlock(e);
    ui::propertyLabel("Casts shadows");
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::Checkbox("##castsShadows", &mesh.shadows);
    ImGui::PopStyleVar();
    ImGui::SetItemTooltip("Off for what light should pass through, such as a lampshade around its lamp");
}

void Editor::drawLight(Light& light) {
    auto checkbox = [](const char* id, bool* value) {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::Checkbox(id, value);
        ImGui::PopStyleVar();
    };
    ui::propertyLabel("Type");
    int type = static_cast<int>(light.type);
    if (ImGui::Combo("##type", &type, "Point\0Spot\0Directional\0")) light.type = static_cast<Light::Type>(type);
    ImGui::SetItemTooltip("Point lights shine in all directions, spot lights in a cone, directional lights evenly from far away.\nThe last two follow the rotation of the entity.");
    ui::propertyLabel("Color");
    ImGui::ColorEdit3("##lightColor", &light.color.x);
    ui::propertyLabel("Intensity");
    ImGui::DragFloat("##intensity", &light.intensity, 0.05f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    if (light.type != Light::Type::Directional) {
        ui::propertyLabel("Range");
        ImGui::DragFloat("##range", &light.range, 0.05f, 0.1f, 1000.0f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
    }
    if (light.type == Light::Type::Spot) {
        ui::propertyLabel("Angle");
        ImGui::SliderFloat("##angle", &light.angle, 1.0f, 170.0f, "%.0f°", ImGuiSliderFlags_AlwaysClamp);
        ui::propertyLabel("Softness");
        ImGui::SliderFloat("##softness", &light.softness, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }
    ui::propertyLabel("Shadows");
    checkbox("##shadows", &light.shadows);
    ImGui::SetItemTooltip("Shadows of 48 views at a time: a point light takes 6, the others 1");
    if (light.shadows) {
        const bool sun = light.type == Light::Type::Directional;
        ui::propertyLabel("Size");
        ImGui::DragFloat("##size", &light.size, 0.01f, 0.0f, 20.0f, light.size <= 0.0f ? "None" : sun ? "%.2f°" : "%.2f m", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip(sun ? "How large it looks in the sky. The real sun has 0.5°, a hazy one more.\nShadows are sharp where things touch, and get softer farther away. Not in low quality"
                                  : "Of the lamp. Shadows are sharp where things touch, and get softer farther away.\nNot in low quality");
    }
}

void Editor::drawCamera(entt::entity e) {
    using Mode    = GameCamera::Mode;
    GameCamera& c = *scene_.find<GameCamera>(e);
    ui::propertyLabel("View");
    int mode = static_cast<int>(c.mode);
    if (ImGui::Combo("##mode", &mode, "Fixed\0Follow\0First person\0Third person\0")) c.setMode(static_cast<Mode>(mode));
    ImGui::SetItemTooltip("Fixed: stays where it is placed, for cutscenes\nFollow: keeps its distance and direction, such as from above\n"
                          "First person: through the eyes of the target\nThird person: orbits the target");

    const auto choose = [&](const char* id, const char* nothing, uint32_t& value) {
        const entt::entity now = value ? scene_.findById(value) : entt::entity{entt::null};
        if (!ImGui::BeginCombo(id, now == entt::null ? nothing : scene_.name(now).c_str())) return;
        if (ImGui::Selectable(nothing, now == entt::null)) value = 0;
        for (const entt::entity other : scene_.entities()) {
            if (other == e) continue;
            ImGui::PushID(static_cast<int>(scene_.id(other)));
            if (ImGui::Selectable(scene_.name(other).c_str(), other == now)) value = scene_.id(other);
            ImGui::PopID();
        }
        ImGui::EndCombo();
    };
    ui::propertyLabel(c.mode == Mode::Fixed ? "Look at" : "Target");
    choose("##target", c.mode == Mode::Fixed ? "Nothing" : "The player", c.target);
    if (c.mode != Mode::Fixed) {
        ui::propertyLabel("Offset");
        ui::dragVec3("offset", &c.offset.x, 0.02f, 0.0f, 0.0f, "%.2f");
    }
    const auto checkbox = [](const char* id, bool* value) {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::Checkbox(id, value);
        ImGui::PopStyleVar();
    };
    if (c.mode == Mode::ThirdPerson) {
        ui::propertyLabel("Distance");
        ImGui::DragFloat("##distance", &c.distance, 0.05f, 0.1f, 1000.0f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
        ui::propertyLabel("Avoid walls");
        checkbox("##avoidWalls", &c.avoidWalls);
        ImGui::SetItemTooltip("Comes closer while a static object is in between");
        ui::propertyLabel("Focus");
        choose("##focus", "Nothing", c.focus);
        ImGui::SetItemTooltip("The view turns by itself to keep this in sight, such as an enemy that is locked on. Scripts can change it: camera.focus");
    }
    if (c.mode == Mode::ThirdPerson || c.mode == Mode::FirstPerson) {
        ui::propertyLabel("Sensitivity");
        ImGui::DragFloat("##sensitivity", &c.sensitivity, 0.01f, 0.01f, 100.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("How far the mouse or stick turns the view");
        ui::propertyLabel("Invert");
        checkbox("Left/right##invertX", &c.invertX);
        ImGui::SameLine();
        checkbox("Up/down##invertY", &c.invertY);
    }
    ui::propertyLabel("Perspective");
    bool perspective = c.orthographic <= 0.0f;
    checkbox("##perspective", &perspective);
    if (perspective != (c.orthographic <= 0.0f)) c.orthographic = perspective ? 0.0f : 10.0f;
    ImGui::SetItemTooltip("Without it, things are the same size at any distance, as on a map or in a 2D game");
    ui::propertyLabel(perspective ? "Zoom" : "Height");
    if (perspective) {
        ImGui::SliderFloat("##fov", &c.fov, 10.0f, 120.0f, "%.0f° view", ImGuiSliderFlags_AlwaysClamp);
    } else {
        ImGui::DragFloat("##orthographic", &c.orthographic, 0.1f, 0.01f, 100000.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("How much is seen from the top to the bottom of the picture");
    }

    ui::propertyLabel("Picture");
    ImGui::InputTextWithHint("##picture", "None", &c.picture);
    ImGui::SetItemTooltip("With a name, the camera draws what it sees into a picture instead of showing the game,\nfor screens and maps. Choose it like a texture, in a material or a menu picture.");
    if (!c.picture.empty()) {
        ui::propertyLabel("Size");
        int size[2] = {c.pictureWidth, c.pictureHeight};
        ImGui::DragInt2("##pictureSize", size, 4.0f, 16, 4096, "%d", ImGuiSliderFlags_AlwaysClamp);
        c.pictureWidth = std::clamp(size[0], 16, 4096), c.pictureHeight = std::clamp(size[1], 16, 4096);
        ImGui::SetItemTooltip("Width and height in pixels. Small pictures are faster");
        ui::propertyLabel("Drawn");
        ImGui::DragFloat("##pictureRate", &c.pictureRate, 0.1f, 0.0f, 1000.0f, c.pictureRate > 0.0f ? "%.0f times a second" : "In each frame", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Less often is faster. Nothing is drawn while the picture is not in view");
    }

    if (c.picture.empty()) {  // otherwise, it is no view of the game
        ui::propertyLabel("On its own");
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::Checkbox("##automatic", &c.automatic);
        ImGui::PopStyleVar();
        ImGui::SetItemTooltip("Takes over by itself at the given time. Otherwise it is only used when chosen while playing.");
        if (c.automatic) {
            ui::propertyLabel("Starts at");
            ImGui::DragFloat("##start", &c.startTime, 0.05f, 0.0f, 100000.0f, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
            ui::propertyLabel("Lasts");
            ImGui::DragFloat("##duration", &c.duration, 0.05f, 0.0f, 100000.0f, c.duration > 0.0f ? "%.2f s" : "Until the next", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip("Afterwards the camera before it takes over again");
        }
        ui::propertyLabel("Glide");
        ImGui::DragFloat("##blend", &c.blend, 0.02f, 0.0f, 1000.0f, c.blend > 0.0f ? "%.2f s" : "Cut", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Time to move here from the previous camera");
    }

    const bool looking = lookThrough_ != 0 && lookThrough_ == scene_.id(e);
    ui::propertyLabel("");
    if (ui::iconButton("##look", ui::Icon::Camera, looking ? "Stop looking through" : "Look through", ImVec2(ImGui::GetContentRegionAvail().x, 0), looking)) {
        viewCamera(looking ? entt::entity{entt::null} : e, 0.0f);
    }
    if (c.mode == Mode::Fixed && !lookThrough_) {
        ui::propertyLabel("");
        if (ui::iconButton("##fromView", ui::Icon::Focus, "Place at my view", ImVec2(ImGui::GetContentRegionAvail().x, 0))) scene_.setWorld(e, viewTransform());
    }
}

void Editor::drawAddLightMenu() {
    if (ImGui::MenuItem("Point light")) addLight(Light::Type::Point);
    ImGui::SetItemTooltip("Shines in all directions, like a bulb");
    if (ImGui::MenuItem("Spot light")) addLight(Light::Type::Spot);
    ImGui::SetItemTooltip("Shines in a cone, like a torch");
    if (ImGui::MenuItem("Directional light")) addLight(Light::Type::Directional);
    ImGui::SetItemTooltip("Shines evenly from far away, like a second sun");
}

void Editor::drawAddCameraMenu() {
    if (ImGui::MenuItem("Fixed")) addCamera(GameCamera::Mode::Fixed);
    ImGui::SetItemTooltip("Placed at your current view; several of them make a cutscene");
    if (ImGui::MenuItem("Follow the player")) addCamera(GameCamera::Mode::Follow);
    if (ImGui::MenuItem("First person")) addCamera(GameCamera::Mode::FirstPerson);
    if (ImGui::MenuItem("Third person")) addCamera(GameCamera::Mode::ThirdPerson);
}

// Shows through which camera the scene is seen, and lets the user choose while playing.
void Editor::drawCameraBar() {
    const entt::entity viewed = viewedCamera();
    if (scene_.registry().view<const GameCamera>().empty() || devices_.mouseCaptured() || viewportSize_.x < ui::px(240)) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + viewportSize_.x * 0.5f, viewportPos_.y + ui::px(10)), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui::px(8), ui::px(5)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    const bool visible = ImGui::Begin("##cameraBar", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings |
                                      ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove);
    ImGui::PopStyleVar(2);
    if (visible) {
        const std::string name = viewed == entt::null ? "Orbit" : scene_.name(viewed);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Camera");
        ImGui::SameLine();
        if (playing()) {
            ImGui::SetNextItemWidth(ui::px(210));
            if (ImGui::BeginCombo("##camera", (runtime_->cameras().chosen() ? name : "Automatic: " + name).c_str())) {
                if (ImGui::Selectable("Automatic", !runtime_->cameras().chosen())) viewCamera(entt::null, -1.0f);
                for (const entt::entity e : scene_.entities()) {
                    if (!scene_.has<GameCamera>(e)) continue;
                    ImGui::PushID(static_cast<int>(scene_.id(e)));
                    if (ImGui::Selectable(scene_.name(e).c_str(), runtime_->cameras().chosen() == scene_.id(e))) viewCamera(e, -1.0f);
                    ImGui::PopID();
                }
                ImGui::EndCombo();
            }
            ImGui::SameLine();
            ImGui::TextDisabled("%.1f s", static_cast<double>(runtime_->cameras().time()));
        } else {
            ImGui::TextUnformatted(name.c_str());
            ImGui::SameLine();
            if (ImGui::Button("Back to my view")) viewCamera(entt::null, 0.0f);
            ImGui::SetItemTooltip("Esc");
        }
    }
    ImGui::End();
}

void Editor::drawMaterial(Surface& s, const MeshRenderer* mesh) {
    if (mesh && mesh->hasMaterials()) {
        ui::propertyLabel("Source");
        int source = s.imported ? 0 : 1;
        if (ImGui::Combo("##source", &source, "From the model file\0Custom\0")) {
            s.imported = source == 0;
            if (s.imported) s.file.clear();
        }
        ImGui::SetItemTooltip("The model file comes with its own materials. Custom replaces them with the settings here.");
        if (s.imported) {
            for (const Material& m : MeshLibrary::get(mesh->modelId).materials) {
                ImGui::PushID(&m);
                ui::propertyLabel("");
                const int maps = (m.baseColorMap >= 0) + (m.metallicRoughnessMap >= 0) + (m.normalMap >= 0) + (m.occlusionMap >= 0) + (m.emissiveMap >= 0);
                ImGui::TextUnformatted(m.name.c_str());
                ImGui::SameLine();
                ImGui::TextDisabled(maps == 1 ? "%d texture" : "%d textures", maps);
                ImGui::PopID();
            }
            ui::propertyLabel("Tint");
            ImGui::ColorEdit3("##color", &s.color.x);
            ui::propertyLabel("Glow");
            ImGui::SliderFloat("##emissive", &s.emissive, 0.0f, 3.0f, "%.2f");
            drawPattern(s);
            return;
        }
    }
    ui::propertyLabel("Rainbow");
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);  // keeps the empty box visible
    ImGui::Checkbox("##gradient", &s.gradient);
    ImGui::PopStyleVar();
    ImGui::SetItemTooltip("Wrap-around rainbow gradient (overrides the colour)");
    ImGui::BeginDisabled(s.gradient);
    ui::propertyLabel("Color");
    ImGui::ColorEdit3("##color", &s.color.x);
    ImGui::EndDisabled();
    ui::propertyLabel("Roughness");
    ImGui::SliderFloat("##roughness", &s.roughness, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ui::propertyLabel("Metallic");
    ImGui::SliderFloat("##metallic", &s.metallic, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ui::propertyLabel("Glow");
    ImGui::SliderFloat("##emissive", &s.emissive, 0.0f, 3.0f, "%.2f");
    const auto toggle = [](const char* id, bool* value) {
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ImGui::Checkbox(id, value);
        ImGui::PopStyleVar();
    };
    ui::propertyLabel("Mirror");
    toggle("##mirror", &s.mirror);
    ImGui::SetItemTooltip("Reflects what is in front of it, for flat things: walls, floors, water. Best with little roughness.\nEach plane draws the scene once more, so only the largest ones in view do it");
    ui::propertyLabel("Opacity");
    ImGui::SliderFloat("##opacity", &s.opacity, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("Less than 1: one sees through, as with glass. The color tints what is behind");
    if (s.clear()) {
        ui::propertyLabel("Refraction");
        ImGui::SliderFloat("##refraction", &s.refraction, 1.0f, 2.5f, s.refraction > 1.0f ? "%.2f" : "None", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("How much what is behind it is bent: water 1.33, glass 1.5, diamond 2.4");
        ui::propertyLabel("Clarity");
        ImGui::DragFloat("##clarity", &s.clarity, 0.05f, 0.0f, 10000.0f, s.clarity > 0.0f ? "%.2f m" : "Any depth", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("How far one can see into it, as with water: what is deeper takes on its color");
    }
    ui::propertyLabel("Waves");
    ImGui::SliderFloat("##waves", &s.waves, 0.0f, 1.0f, s.waves > 0.0f ? "%.2f" : "None", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SetItemTooltip("Small waves on the upper side, that run with the wind of the Environment");
    drawTextureSlot(s, TextureSlot::Color, "Color map");
    drawTextureSlot(s, TextureSlot::Normal, "Normal map");
    drawTextureSlot(s, TextureSlot::MetallicRoughness, "Metal/rough");
    drawTextureSlot(s, TextureSlot::Occlusion, "Occlusion");
    drawTextureSlot(s, TextureSlot::Emissive, "Glow map");
    if (std::ranges::any_of(s.maps(), [](const auto* m) { return !m->path.empty(); })) {
        ui::propertyLabel("Tiling");
        ImGui::DragFloat("##tiling", &s.tiling, 0.02f, 0.01f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }
    drawPattern(s);
}

// What needs no texture, and also goes onto the materials of a model.
void Editor::drawPattern(Surface& s) {
    using Pattern = Surface::Pattern;
    const auto slider = [](const char* label, const char* id, float& value, float from, float to, const char* format, const char* tip) {
        ui::propertyLabel(label);
        ImGui::SliderFloat(id, &value, from, to, format, ImGuiSliderFlags_AlwaysClamp);
        if (tip) ImGui::SetItemTooltip("%s", tip);
    };
    ImGui::SeparatorText("Pattern");
    ui::propertyLabel("Pattern");
    int kind = static_cast<int>(s.pattern);
    if (ImGui::Combo("##pattern", &kind, "None\0Patches\0Veins\0Specks\0")) s.pattern = static_cast<Pattern>(kind);
    ImGui::SetItemTooltip("Dirt, rust, moss or marble without a texture. It is a little different on each object");
    ui::propertyLabel("Start with");
    if (ImGui::BeginCombo("##patternFrom", "Choose...")) {
        struct Example { const char* name; Pattern pattern; glm::vec3 color; float amount, size, sharpness, roughness, metallic, height, upward; };
        static const Example kExamples[] = {
            {"Dirt", Pattern::Patches, {0.30f, 0.21f, 0.13f}, 0.35f, 0.8f, 0.2f, 0.95f, 0.0f, 0.0f, 0.0f},
            {"Rust", Pattern::Patches, {0.42f, 0.20f, 0.10f}, 0.45f, 0.5f, 0.7f, 0.9f, 0.0f, 0.002f, 0.0f},
            {"Worn paint", Pattern::Patches, {0.55f, 0.55f, 0.56f}, 0.2f, 0.35f, 0.95f, 0.4f, 1.0f, -0.002f, 0.0f},
            {"Snow", Pattern::Patches, {0.93f, 0.95f, 1.0f}, 1.0f, 0.8f, 0.7f, 0.8f, 0.0f, 0.02f, 1.0f},
            {"Moss", Pattern::Patches, {0.24f, 0.34f, 0.10f}, 0.7f, 0.4f, 0.6f, 1.0f, 0.0f, 0.01f, 0.8f},
            {"Marble", Pattern::Veins, {0.35f, 0.36f, 0.40f}, 0.3f, 0.6f, 0.3f, 0.15f, 0.0f, 0.0f, 0.0f},
            {"Terrazzo", Pattern::Specks, {0.55f, 0.38f, 0.30f}, 0.6f, 0.15f, 0.95f, 0.3f, 0.0f, 0.0f, 0.0f},
            {"Large and soft", Pattern::Patches, s.color * 0.8f, 0.5f, 6.0f, 0.0f, s.roughness, s.metallic, 0.0f, 0.0f}};
        for (const Example& x : kExamples) {
            if (!ImGui::Selectable(x.name)) continue;
            s.pattern = x.pattern, s.patternColor = x.color, s.patternAmount = x.amount, s.patternSize = x.size, s.patternSharpness = x.sharpness;
            s.patternRoughness = x.roughness, s.patternMetallic = x.metallic, s.patternHeight = x.height, s.patternUpward = x.upward;
        }
        ImGui::EndCombo();
    }
    if (s.pattern != Pattern::None) {
        ui::propertyLabel("Its color");
        ImGui::ColorEdit3("##patternColor", &s.patternColor.x);
        slider("Amount", "##patternAmount", s.patternAmount, 0.0f, 1.0f, "%.2f", "How much of the surface it covers. Scripts can change it: entity.material.pattern_amount");
        ui::propertyLabel("Size");
        ImGui::DragFloat("##patternSize", &s.patternSize, 0.005f * std::max(s.patternSize, 0.02f), 0.001f, 1000.0f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
        slider("Sharpness", "##patternSharpness", s.patternSharpness, 0.0f, 1.0f, "%.2f", "Of its edges. 0: like clouds");
        slider("Roughness ", "##patternRoughness", s.patternRoughness, 0.0f, 1.0f, "%.2f", nullptr);
        slider("Metallic ", "##patternMetallic", s.patternMetallic, 0.0f, 1.0f, "%.2f", nullptr);
        ui::propertyLabel("Height");
        ImGui::DragFloat("##patternHeight", &s.patternHeight, 0.0002f, -1.0f, 1.0f, "%.4f m", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("How far it seems to stand out. Negative: it is deeper, like paint that is gone");
        slider("Upward", "##patternUpward", s.patternUpward, 0.0f, 1.0f, "%.2f", "1: only where the surface faces up, like snow and moss");
    }
    ImGui::SeparatorText("Light passes through");
    slider("Strength", "##scatter", s.scatter, 0.0f, 1.0f, s.scatter > 0.0f ? "%.2f" : "None", "For skin, wax, jade and leaves. Best seen with a light behind it that has shadows");
    if (s.scatter > 0.0f) {
        ui::propertyLabel("Its color");
        ImGui::ColorEdit3("##scatterColor", &s.scatterColor.x);
        ui::propertyLabel("Depth");
        ImGui::DragFloat("##scatterDepth", &s.scatterDepth, 0.0005f, 0.0001f, 100.0f, "%.3f m", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("How far the light gets into it: 0.02 m for skin, 0.05 to 0.2 m for wax");
    }
}

// The renderer draws them, so that they are hidden by what is in front of them.
void Editor::drawCollisionShapes() {
    std::vector<DebugLine>& lines = renderer_.lines;
    lines.clear();
    const ImVec2       size     = ImGui::GetIO().DisplaySize;
    const glm::mat4    viewProj = camera_.projection(size.x / std::max(size.y, 1.0f)) * camera_.view();
    const PhysicsWorld* physics = playing() ? &runtime_->physics() : nullptr;
    if (showCollision_ || std::exchange(collisionOnce_, false)) outlines_.collect(scene_, physics, viewProj, lines);
    else if (!playing() && !lookThrough_) {
        // What cannot be seen otherwise: trigger areas, and the selected one if it isn't just like its mesh.
        const entt::entity selected = scene_.selected;
        for (const auto [e, body] : scene_.registry().view<const RigidBody>().each()) {
            const bool mesh = scene_.has<MeshRenderer>(e), own = body.shape != RigidBody::Shape::Mesh;
            if (scene_.has<Terrain>(e) && !own) continue;  // they would cover all of it
            if (e == selected ? !mesh || own : !mesh && body.type == RigidBody::Type::Trigger) outlines_.collect(scene_, nullptr, viewProj, lines, e);
        }
    }
    drawAgentChanges(lines);
    drawBrush(lines);
    if (playing() && showDrawings_) {
        const oryn::Drawings& d = runtime_->drawings();
        lines.insert(lines.end(), d.lines.begin(), d.lines.end());
        const float dots = std::max(ImGui::GetIO().DisplayFramebufferScale.x, 1e-3f);
        explain::texts(uiQuads_, d, viewProj, glm::vec2(0.0f), glm::vec2(size.x, size.y) * dots, std::round(ui::px(14) * dots));
    }
    for (DebugLine& l : lines) l.width = ui::px(1.5f);
}

void Editor::drawPhysics(RigidBody& body, bool player) {
    static const char* const kTypes[] = {"Static", "Dynamic", "Trigger"};
    ImGui::BeginDisabled(player);
    ui::propertyLabel("Body");
    int type = static_cast<int>(player ? RigidBody::Type::Dynamic : body.type);
    if (ImGui::Combo("##body", &type, kTypes, IM_ARRAYSIZE(kTypes))) body.type = static_cast<RigidBody::Type>(type);
    ImGui::SetItemTooltip("Static objects never move; dynamic ones fall and collide in play mode.\nThings pass through a trigger, which reports what enters and leaves (View > Game Events).");
    ImGui::EndDisabled();

    chooseLayer(body.layer);

    using Shape = RigidBody::Shape;
    static const char* const kShapes[] = {"Like the mesh", "Box", "Sphere", "Capsule", "Cylinder", "Hull"};
    static const char* const kTips[]   = {"Like the mesh, within a centimetre if that has many triangles. Of something that moves, its convex hull; of a figure, an upright capsule", nullptr, nullptr,
                                          "A cylinder with round ends", nullptr, "As if the mesh was wrapped in paper. Faster than the exact mesh of a static object"};
    ui::propertyLabel("Shape");
    if (ImGui::BeginCombo("##shape", kShapes[static_cast<int>(body.shape)])) {
        for (int i = 0; i < static_cast<int>(Shape::Count); ++i) {
            if (ImGui::Selectable(kShapes[i], i == static_cast<int>(body.shape))) body.shape = static_cast<Shape>(i);
            if (kTips[i]) ImGui::SetItemTooltip("%s", kTips[i]);
        }
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("What it collides as. View > Collision Shapes draws those of all objects");
    if (body.shape != Shape::Mesh) {
        const auto percent = [](const char* label, glm::vec3& value, float least, const char* tip) {
            glm::vec3 shown = value * 100.0f;
            ui::propertyLabel(label);
            ImGui::PushID(label);
            if (ImGui::DragFloat3("##value", &shown.x, 0.5f, least, 100000.0f, "%.0f %%", ImGuiSliderFlags_AlwaysClamp)) value = shown / 100.0f;
            ImGui::PopID();
            ImGui::SetItemTooltip("%s", tip);
        };
        percent("Size", body.shapeSize, 0.1f, "Of the size of the object: 100 % is just as large.\nA sphere is as large as the longest of the three");
        percent("Place", body.shapeOffset, -100000.0f, "From the middle of the object, in parts of its size");
        if (body.shape == Shape::Capsule || body.shape == Shape::Cylinder) {
            ui::propertyLabel("Along");
            ImGui::Combo("##axis", &body.shapeAxis, "X\0Y\0Z\0");
        }
    }
    if (player || body.type == RigidBody::Type::Dynamic) {
        ui::propertyLabel("Mass");
        ImGui::DragFloat("##mass", &body.mass, 0.05f, 0.01f, 100000.0f, "%.2f kg", ImGuiSliderFlags_AlwaysClamp);
    }
    if (!player && body.type == RigidBody::Type::Dynamic) {
        const auto locks = [](const char* label, glm::bvec3& value, const char* tip) {
            ui::propertyLabel(label);
            ImGui::PushID(label);
            for (int i = 0; i < 3; ++i) {
                static const char* const kAxes[] = {"X", "Y", "Z"};
                if (i) ImGui::SameLine(0.0f, ui::px(14));
                ImGui::Checkbox(kAxes[i], &value[i]);
                ImGui::SetItemTooltip("%s", tip);
            }
            ImGui::PopID();
        };
        locks("Can't move", body.lockMove, "Directions of the world in which it stays where it is.\nWith Z, a game that is seen from the side stays flat");
        locks("Can't turn", body.lockTurn, "Axes of the world around which it doesn't turn. With X and Z, it stays upright");
    }
    if (player || body.type == RigidBody::Type::Trigger) return;  // slides along walls and doesn't bounce
    ui::propertyLabel("Friction");
    ImGui::SliderFloat("##friction", &body.friction, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ui::propertyLabel("Bounce");
    ImGui::SliderFloat("##bounce", &body.bounciness, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
}

void Editor::drawPlayer(PlayerController& player) {
    const auto drag = [](const char* label, float* value, float step, float min, float max, const char* format, const char* tip) {
        ui::propertyLabel(label);
        ImGui::PushID(label);
        ImGui::DragFloat("##value", value, step, min, max, format, ImGuiSliderFlags_AlwaysClamp);
        ImGui::PopID();
        if (tip) ImGui::SetItemTooltip("%s", tip);
    };
    const auto percent = [](const char* label, float* value, float min, const char* tip) {
        float shown = *value * 100.0f;
        ui::propertyLabel(label);
        ImGui::PushID(label);
        if (ImGui::SliderFloat("##value", &shown, min * 100.0f, 100.0f, "%.0f %%", ImGuiSliderFlags_AlwaysClamp)) *value = shown / 100.0f;
        ImGui::PopID();
        ImGui::SetItemTooltip("%s", tip);
    };
    drag("Speed", &player.moveSpeed, 0.05f, 0.0f, 100.0f, "%.1f m/s", nullptr);
    drag("Sprint", &player.sprintSpeed, 0.05f, 0.0f, 100.0f, "%.1f m/s", "While the action Sprint is held: Shift, or a press on the left stick");
    drag("Walk", &player.walkSpeed, 0.05f, 0.0f, 100.0f, "%.1f m/s", "While the action Walk is held: Alt");
    drag("Crouch", &player.crouchSpeed, 0.05f, 0.0f, 100.0f, "%.1f m/s", "While the action Crouch is held: C, or B on a gamepad");
    percent("Crouched", &player.crouchHeight, 0.2f, "Part of its height that is left while it crouches, to fit under things");
    drag("Acceleration", &player.acceleration, 0.5f, 0.1f, 10000.0f, "%.0f m/s²", "To start, to stop and to change direction. Low values feel like ice");
    percent("In the air", &player.airControl, 0.0f, "Part of the acceleration with which it can steer while it jumps or falls");
    drag("Turns", &player.turnSpeed, 2.0f, 0.0f, 100000.0f, player.turnSpeed > 0.0f ? "%.0f deg/s" : "No", "How fast it turns to look where it walks. 0: it keeps its direction");
    drag("Jump", &player.jumpHeight, 0.02f, 0.0f, 100.0f, "%.2f m", nullptr);
    drag("Early jump", &player.jumpBuffer, 0.005f, 0.0f, 1.0f, "%.2f s", "Pressed this long before it lands, it still jumps");
    drag("Late jump", &player.coyoteTime, 0.005f, 0.0f, 1.0f, "%.2f s", "It can still jump this long after it walked over an edge");
    drag("Steps", &player.stepHeight, 0.01f, 0.0f, 10.0f, "%.2f m", "Walks up stairs with steps of up to this height");
    drag("Slopes", &player.maxSlope, 0.2f, 0.0f, 89.0f, "%.0f°", "The steepest one that it can stand on. It slides down others");
    drag("Pushes", &player.pushForce, 2.0f, 0.0f, 1000000.0f, "%.0f N", "Force against dynamic objects in its way");
}

void Editor::drawEnvironment() {
    // Joins the Inspector as a tab when an older saved layout doesn't know this panel yet.
    if (const ImGuiWindow* inspector = ImGui::FindWindowByName("Inspector"); inspector && inspector->DockId) {
        ImGui::SetNextWindowDockID(inspector->DockId, ImGuiCond_FirstUseEver);
    }
    const bool visible = ImGui::Begin("Environment");
    if (visible) {
        Environment& env = scene_.environment;
        ImGui::BeginDisabled(playing());
        auto checkbox = [](const char* id, bool* value) {
            ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
            ImGui::Checkbox(id, value);
            ImGui::PopStyleVar();
        };

        ui::sectionHeader("Sun");
        const entt::entity sun = scene_.sun();
        if (sun == entt::null) {
            if (ImGui::Button("Add sun", ImVec2(-FLT_MIN, 0))) scene_.addSun();
            ImGui::SetItemTooltip("Without one, only other lights and glowing materials are bright");
        } else {
            Light&     light    = *scene_.find<Light>(sun);
            glm::vec3& rotation = scene_.transform(sun).rotation;
            // Other rotations, such as from the gizmo, are converted to compass direction and height.
            float azimuth = rotation.y, height = -rotation.x;
            if (rotation.z != 0.0f || height < 0.0f || height > 90.0f) {
                const glm::vec3 to = -scene_.transform(sun).forward();
                azimuth            = glm::degrees(std::atan2(to.x, to.z));
                height             = glm::degrees(std::asin(std::clamp(to.y, -1.0f, 1.0f)));
            }
            if (azimuth < 0.0f) azimuth += 360.0f;
            ImGui::BeginDisabled(env.dayNight);  // the time of day says where it is
            ui::propertyLabel("Direction");
            bool turned = ImGui::SliderFloat("##azimuth", &azimuth, 0.0f, 360.0f, "%.0f°", ImGuiSliderFlags_AlwaysClamp);
            ui::propertyLabel("Height");
            turned |= ImGui::SliderFloat("##elevation", &height, 1.0f, 90.0f, "%.0f°", ImGuiSliderFlags_AlwaysClamp);
            if (turned) rotation = Light::sunRotation(azimuth, height);
            ImGui::EndDisabled();
            ui::propertyLabel("Color");
            ImGui::ColorEdit3("##sunColor", &light.color.x);
            ui::propertyLabel("Intensity");
            ImGui::SliderFloat("##sunIntensity", &light.intensity, 0.0f, 3.0f, "%.2f");
            ui::propertyLabel("Shadows");
            checkbox("##shadows", &light.shadows);
        }

        ImGui::Dummy(ImVec2(0, ui::px(4)));
        ui::sectionHeader("Sky");
        drawSkySlot();
        ui::propertyLabel("Ambient");
        ImGui::SliderFloat("##ambient", &env.ambient, 0.0f, 3.0f, "%.2f");
        ImGui::SetItemTooltip("Light from all sides. Without a sky picture, it only shines while the scene has a sun;\nfor a dim night, set the intensity of the sun to 0 instead of deleting it");
        ui::propertyLabel("Backdrop");
        ImGui::ColorEdit3("##background", &env.background.x);
        ui::propertyLabel("Fog");
        ImGui::SliderFloat("##fog", &env.fog, 0.0f, 0.3f, env.fog > 0.0f ? "%.3f" : "None");
        if (env.fog > 0.0f) {
            ui::propertyLabel("Fog color");
            ImGui::ColorEdit3("##fogColor", &env.fogColor.x);
            ImGui::SetItemTooltip("Choose the same as the backdrop to let objects fade into it");
            ui::propertyLabel("Light in fog");
            ImGui::SliderFloat("##fogLight", &env.fogLight, 0.0f, 4.0f, env.fogLight > 0.0f ? "%.2f" : "None");
            ImGui::SetItemTooltip("Beams of the sun and a glow around lamps, with shadows in them.\nNot in low quality");
            ui::propertyLabel("Fog height");
            ImGui::DragFloat("##fogHeight", &env.fogHeight, 0.05f, 0.0f, 10000.0f, env.fogHeight > 0.0f ? "%.1f m" : "Everywhere", ImGuiSliderFlags_AlwaysClamp);
            ImGui::SetItemTooltip("Over how many metres it gets thinner towards the top, for mist that lies on the ground");
            if (env.fogHeight > 0.0f) {
                ui::propertyLabel("Fog from");
                ImGui::DragFloat("##fogBase", &env.fogBase, 0.05f, -100000.0f, 100000.0f, "%.1f m");
                ImGui::SetItemTooltip("Up to this height it is equally dense");
            }
        }
        ui::propertyLabel("Exposure");
        ImGui::SliderFloat("##exposure", &env.exposure, 0.0f, 4.0f, "%.2f");
        ImGui::SetItemTooltip("Brightness of the whole picture");

        ImGui::Dummy(ImVec2(0, ui::px(4)));
        ui::sectionHeader("Picture");
        ui::propertyLabel("Bright light");
        static constexpr const char* kTones[] = {"Neutral", "Filmic", "Cut off"};
        int                          tone     = static_cast<int>(env.toneMapping);
        if (ImGui::Combo("##tones", &tone, kTones, 3)) env.toneMapping = static_cast<ToneMapping>(tone);
        ImGui::SetItemTooltip("How light that is brighter than the screen is shown.\nNeutral keeps colors as they are, Filmic has more contrast and softer highlights");
        ui::propertyLabel("Contrast");
        ImGui::SliderFloat("##contrast", &env.contrast, 0.5f, 1.5f, "%.2f");
        ui::propertyLabel("Colors");
        ImGui::SliderFloat("##saturation", &env.saturation, 0.0f, 2.0f, "%.2f");
        ImGui::SetItemTooltip("0 is black and white");
        ui::propertyLabel("Glow");
        ImGui::SliderFloat("##bloom", &env.bloom, 0.0f, 2.0f, env.bloom > 0.0f ? "%.2f" : "None");
        ImGui::SetItemTooltip("Around what is very bright, such as flames and strongly glowing materials");
        ui::propertyLabel("Dark corners");
        ImGui::SliderFloat("##occlusion", &env.occlusion, 0.0f, 2.0f, env.occlusion > 0.0f ? "%.2f" : "None");
        ImGui::SetItemTooltip("Less light from the sky where little of it can be seen: in corners, and where things touch.\nNot in low quality");
        ui::propertyLabel("Reflections");
        ImGui::SliderFloat("##reflections", &env.reflections, 0.0f, 1.0f, env.reflections > 0.0f ? "%.2f" : "Only the sky", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Smooth surfaces show what is around them, as far as it is in the picture, too.\nFor mirrors and shiny floors, turn on Mirror in their material. Not in low quality");
        ui::propertyLabel("Shadow range");
        ImGui::DragFloat("##shadowDistance", &env.shadowDistance, 1.0f, 5.0f, 5000.0f, "%.0f m", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Up to where the sun casts shadows. The farther, the less sharp they are");

        ImGui::Dummy(ImVec2(0, ui::px(4)));
        ui::sectionHeader("World");
        ui::propertyLabel("Wind");
        ImGui::DragFloat("##wind", &env.wind, 0.05f, 0.0f, 100.0f, env.wind > 0.0f ? "%.1f m/s" : "None", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Moves the plants of terrains");
        ui::propertyLabel("Wind to");
        ImGui::DragFloat("##windTo", &env.windDirection, 1.0f, -360.0f, 360.0f, "%.0f°");
        ImGui::SetItemTooltip("0 = along -Z, 90 = along +X");
        ui::propertyLabel("Gravity");
        ImGui::DragFloat("##gravity", &env.gravity, 0.05f, -100.0f, 100.0f, "%.2f m/s²");
        ui::propertyLabel("Floor");
        checkbox("##floor", &env.groundCollision);
        ImGui::SetItemTooltip("Objects land on the grid even where there is no ground object");
        if (ImGui::Button("Collision layers...", ImVec2(-FLT_MIN, 0))) showLayers_ = true;

        ImGui::Dummy(ImVec2(0, ui::px(4)));
        ui::sectionHeader("Walkable Ground");
        NavigationSettings& nav = env.navigation;
        ui::propertyLabel("Show");
        checkbox("##walkable", &showWalkable_);
        ImGui::SetItemTooltip("Where characters with a Navigator can walk");
        ui::propertyLabel("Radius");
        ImGui::DragFloat("##navRadius", &nav.radius, 0.01f, 0.1f, 10.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("How far they keep from walls: half of their width");
        ui::propertyLabel("Height");
        ImGui::DragFloat("##navHeight", &nav.height, 0.01f, 0.2f, 50.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
        ui::propertyLabel("Steps");
        ImGui::DragFloat("##navClimb", &nav.climb, 0.01f, 0.05f, 10.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
        ui::propertyLabel("Slopes");
        ImGui::DragFloat("##navSlope", &nav.slope, 0.2f, 0.0f, 85.0f, "%.0f°", ImGuiSliderFlags_AlwaysClamp);
        ImGui::EndDisabled();
    }
    ImGui::End();
}

void Editor::drawToolbar() {
    // Floating toolbar at the top-centre of the 3D viewport. Drops its labels, then hides, when the
    // viewport is too narrow for it.
    if (playing() || lookThrough_) return drawCameraBar();
    if (viewportSize_.x < ui::px(240)) return;
    const bool compact = viewportSize_.x < ui::px(400);
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + viewportSize_.x * 0.5f, viewportPos_.y + ui::px(10)), ImGuiCond_Always,
                            ImVec2(0.5f, 0.0f));
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoDocking |
                                   ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_NoMove;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(ui::px(5), ui::px(5)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    const bool visible = ImGui::Begin("##toolbar", nullptr, flags);
    ImGui::PopStyleVar(2);  // tooltips keep the normal padding
    if (visible) {
        const float gap = ui::px(4);
        const float h   = ui::px(30);

        auto opButton = [&](const char* id, ui::Icon icon, GizmoOp op, const char* tip) {
            if (ui::iconButton(id, icon, nullptr, ImVec2(ui::px(36), h), gizmoOp_ == op)) gizmoOp_ = op;
            ImGui::SetItemTooltip("%s", tip);
            ImGui::SameLine(0.0f, gap);
        };
        auto divider = [&] {
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float  x = p.x + ui::px(4);
            ImGui::GetWindowDrawList()->AddLine(ImVec2(x, p.y + ui::px(5)), ImVec2(x, p.y + h - ui::px(5)), ui::color::kBorder);
            ImGui::Dummy(ImVec2(ui::px(8), h));
            ImGui::SameLine(0.0f, gap);
        };

        opButton("##move", ui::Icon::Move, GizmoOp::Translate, "Move (W)");
        opButton("##rotate", ui::Icon::Rotate, GizmoOp::Rotate, "Rotate (E)");
        opButton("##scale", ui::Icon::Scale, GizmoOp::Scale, "Scale (R)");
        divider();

        if (ui::iconButton("##space", gizmoLocal_ ? ui::Icon::Local : ui::Icon::World, compact ? nullptr : gizmoLocal_ ? "Local" : "World",
                           ImVec2(ui::px(compact ? 36.0f : 84.0f), h))) {
            gizmoLocal_ = !gizmoLocal_;
        }
        ImGui::SetItemTooltip("Gizmo space (L)");
        ImGui::SameLine(0.0f, gap);

        if (ui::iconButton("##snapToggle", ui::Icon::Snap, compact ? nullptr : "Snap", ImVec2(compact ? ui::px(36) : 0.0f, h),
                           snapEnabled_)) {
            snapEnabled_ = !snapEnabled_;
        }
        ImGui::SetItemTooltip("Hold Ctrl while dragging to snap temporarily");
        ImGui::SameLine(0.0f, gap);
        if (ui::iconButton("##lineUp", ui::Icon::LineUp, nullptr, ImVec2(ui::px(36), h), lineUp_)) lineUp_ = !lineUp_;
        ImGui::SetItemTooltip("Line up: what is dragged stops where its sides or its middle are level with those of others.\nNot while snapping, and only along the axes of the world");
        if (snapEnabled_ && !compact) {
            ImGui::SameLine(0.0f, gap);
            ImGui::SetNextItemWidth(ui::px(64));
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(ui::px(8), (h - ImGui::GetFontSize()) * 0.5f));
            float* value = gizmoOp_ == GizmoOp::Translate ? &snapMove_ : gizmoOp_ == GizmoOp::Rotate ? &snapAngle_ : &snapScale_;
            ImGui::DragFloat("##snap", value, 0.05f, 0.01f, 90.0f, gizmoOp_ == GizmoOp::Rotate ? "%.2f°" : "%.2f");
            ImGui::PopStyleVar();
            ImGui::SetItemTooltip("Snap increment");
        }
    }
    ImGui::End();
}

void Editor::updatePerformance(float deltaSeconds) {
    statsSeconds_ += deltaSeconds;
    ++statsFrames_;
    if (statsSeconds_ < 0.5f && perf_.threads) return;
    perf_.frameMs       = statsSeconds_ * 1000.0f / static_cast<float>(statsFrames_);
    perf_.fps           = 1000.0f / std::max(perf_.frameMs, 0.001f);
    perf_.render        = renderer_.stats();
    perf_.quality       = quality_;
    perf_.samples       = static_cast<int>(renderer_.sampleCount());
    perf_.width         = static_cast<int>(renderer_.sceneExtent().width);
    perf_.height        = static_cast<int>(renderer_.sceneExtent().height);
    perf_.processMemory = processMemory();
    perf_.threads       = jobs::threads();
    statsSeconds_       = 0.0f;
    statsFrames_        = 0;
}

void Editor::drawPerformance() {
    if (!showPerformance_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(12), viewportPos_.y + ui::px(56)), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Performance", &showPerformance_, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoFocusOnAppearing)) {
        const RenderStats& r = perf_.render;
        auto grouped = [](uint64_t n) {
            std::string s = std::to_string(n);
            for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<size_t>(i), ",");
            return s;
        };
        auto row = [](const char* label, const std::string& value, const char* tip) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", label);
            ImGui::SetItemTooltip("%s", tip);
            ImGui::TableNextColumn();
            ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(value.c_str()).x, 0.0f));
            ImGui::TextUnformatted(value.c_str());
        };
        auto number = [](const char* format, double v) {
            char text[48];
            std::snprintf(text, sizeof(text), format, v);
            return std::string(text);
        };
        if (ImGui::BeginTable("##stats", 2, ImGuiTableFlags_SizingFixedFit)) {
            ImGui::TableSetupColumn("", 0, ui::px(130));
            ImGui::TableSetupColumn("", 0, ui::px(130));
            row("Frame", number("%.2f ms", static_cast<double>(perf_.frameMs)), "Time between two pictures; never shorter than the screen needs");
            row("CPU drawing", number("%.2f ms", static_cast<double>(r.cpuMs)), "Preparing the picture on the processor");
            row("GPU", number("%.2f ms", static_cast<double>(r.gpuMs)), "Everything that the graphics card does");
            if (r.pictures || r.mirrors) row("GPU pictures", number("%.2f ms", static_cast<double>(r.gpuPicturesMs)), "What cameras draw for screens and maps, and what is seen in mirrors");
            row("GPU culling", number("%.2f ms", static_cast<double>(r.gpuCullMs)), "Finding out what is visible, and which lights matter where");
            row("GPU shadows", number("%.2f ms", static_cast<double>(r.gpuShadowMs)), "Only shadow maps in which something has changed");
            row("GPU scene", number("%.2f ms", static_cast<double>(r.gpuSceneMs)), "Objects, light and particles");
            row("GPU effects", number("%.2f ms", static_cast<double>(r.gpuEffectsMs)), "Dark corners, glow and the final picture");
            row("Resolution", std::to_string(perf_.width) + " x " + std::to_string(perf_.height), "Of the scene. It depends on View > Picture Quality");
            row("Objects drawn", grouped(r.drawn) + " / " + grouped(r.objects), "In the picture / in the scene. Each material of a model counts");
            row("Triangles", grouped(r.triangles), "In the picture, without shadows");
            row("Draw calls", grouped(r.drawCalls), "Objects with the same mesh are drawn together");
            row("Lights", grouped(r.lights), "That reach into the picture");
            if (r.decals) row("Decals", grouped(r.decals), "In the picture");
            if (r.mirrors) row("Mirrors", grouped(r.mirrors), "Planes in which the scene is seen once more. How many there can be depends on the picture quality");
            if (r.pictures) row("Camera pictures", grouped(r.pictures), "Drawn in this frame, for screens and maps");
            if (r.particles) row("Particles", grouped(r.particles), "Moved and drawn by the graphics card");
            row("Shadow maps", grouped(r.shadowMaps), "Drawn again in this frame");
            row("GPU memory", number("%.0f MB", static_cast<double>(r.gpuMemoryUsed) / 1048576.0), "Used by meshes, textures and buffers");
            row("Textures", number("%.0f MB", static_cast<double>(r.textureMemory) / 1048576.0) + number(" of %.0f MB", static_cast<double>(r.textureMemoryWhole) / 1048576.0),
                "Of the GPU memory. Textures that are only seen from afar are there in a smaller size");
            row("RAM", number("%.0f MB", static_cast<double>(perf_.processMemory) / 1048576.0), "Used by the engine alone, without the memory of the graphics card");
            row("CPU threads", std::to_string(perf_.threads), "That share large tasks");
            ImGui::EndTable();
        }
    }
    ImGui::End();
}

void Editor::drawStatusBar(float deltaSeconds) {
    smoothedMs_ = smoothedMs_ * 0.95f + deltaSeconds * 1000.0f * 0.05f;

    const float height = ui::px(28);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                                   ImGuiWindowFlags_NoDocking | ImGuiWindowFlags_NoNav |
                                   ImGuiWindowFlags_NoFocusOnAppearing;
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui::color::kChrome);
    if (ImGui::BeginViewportSideBar("##status", ImGui::GetMainViewport(), ImGuiDir_Down, height, flags)) {
        ImDrawList*  dl   = ImGui::GetWindowDrawList();
        const ImVec2 pos  = ImGui::GetWindowPos();
        const float  pad  = ui::px(12), gap = ui::px(18);
        float        left = pos.x + pad;
        float        right = pos.x + ImGui::GetWindowWidth() - pad;
        noticeSeconds_ -= deltaSeconds;

        ImGui::PushFont(ui::smallFont());
        const float textY = std::round(pos.y + (height - ImGui::GetFontSize()) * 0.5f);

        // Right side: statistics, skipping whatever doesn't fit. The frame time gets a fixed
        // slot so that the text beside it doesn't jitter.
        auto stat = [&](const char* text, float slot, ImU32 col) {
            const float w = ImGui::CalcTextSize(text).x;
            if (right - std::max(w, slot) < left) return;
            dl->AddText(ImVec2(std::round(right - w), textY), col, text);
            right -= std::max(w, slot) + gap;
        };
        char buf[64];
        std::snprintf(buf, sizeof(buf), "%.0f FPS  %.2f ms", 1000.0f / std::max(smoothedMs_, 0.001f), smoothedMs_);
        stat(buf, ImGui::CalcTextSize("0000 FPS  00.00 ms").x, ui::color::kText);
        std::snprintf(buf, sizeof(buf), "MSAA %dx", static_cast<int>(renderer_.sampleCount()));
        stat(buf, 0.0f, ui::color::kTextDim);
        const bool showNotice = noticeSeconds_ > 0.0f;
        if (!showNotice) stat(ctx_.deviceName.c_str(), 0.0f, ui::color::kTextDim);
        if (showNotice) {  // takes the place of the hints for a few seconds
            dl->PushClipRect(ImVec2(left, pos.y), ImVec2(right, pos.y + height), true);
            dl->AddText(ImVec2(left, textY), noticeIsError_ ? ui::color::kDanger : ui::color::kText, notice_.c_str());
            dl->PopClipRect();
            left = right;
        }
        ImGui::PopFont();

        // Left side: viewport controls, in order of importance.
        static constexpr const char* kHints[][2] = {{"LMB", "Select"}, {"RMB + W A S D", "Fly"}, {"Alt + LMB", "Orbit"}, {"MMB", "Pan"},
                                                    {"Wheel", "Zoom"}, {"W E R", "Gizmo"}, {"F", "Focus"}};
        static constexpr const char* kFlyHints[][2] = {{"W A S D", "Move"}, {"E", "Up"}, {"Q", "Down"}, {"Shift", "Faster"}, {"Wheel", "Speed"}};
        static constexpr const char* kPlayHints[][2] = {{"W A S D", "Move player"}, {"Space", "Jump"}, {"Shift", "Sprint"}, {"C", "Crouch"}, {"RMB", "Orbit"},
                                                        {"Wheel", "Zoom"}, {"Ctrl+P", "Stop"}};
        static constexpr const char* kLookHints[][2] = {{"W A S D", "Move player"}, {"Space", "Jump"}, {"Shift", "Sprint"}, {"C", "Crouch"}, {"Click", "Look with the mouse"},
                                                        {"Esc", "Free the mouse"}, {"Ctrl+P", "Stop"}};
        const bool play  = playing(), look = mouseLook(), fly = navigation_ == Navigation::Fly;
        const int  count = fly ? IM_ARRAYSIZE(kFlyHints) : look ? IM_ARRAYSIZE(kLookHints) : play ? IM_ARRAYSIZE(kPlayHints) : IM_ARRAYSIZE(kHints);
        // The first four of a game are only right with the default keys.
        const int  first = (play || look) && !(scene_.environment.input == InputMap{}) ? 4 : 0;
        for (int i = first; i < count; ++i) {
            const auto& hint = fly ? kFlyHints[i] : look ? kLookHints[i] : play ? kPlayHints[i] : kHints[i];
            const float w = ui::keyHint(nullptr, {}, height, hint[0], hint[1]);
            if (left + w > right) break;
            ui::keyHint(dl, ImVec2(left, pos.y), height, hint[0], hint[1]);
            left += w + gap;
        }
    }
    ImGui::End();
    ImGui::PopStyleColor();
}

// ---------------------------------------------------------------------------
// Interaction
// ---------------------------------------------------------------------------

bool Editor::projectToScreen(const glm::vec3& world, glm::vec2& screen) const {
    const ImVec2    size = ImGui::GetIO().DisplaySize;
    const glm::vec4 clip = camera_.projection(size.x / std::max(size.y, 1.0f)) * camera_.view() * glm::vec4(world, 1.0f);
    if (camera_.orthographic > 0.0f ? clip.z < 0.0f : clip.w <= camera_.nearPlane) return false;
    screen = {(clip.x / clip.w * 0.5f + 0.5f) * size.x, (0.5f - clip.y / clip.w * 0.5f) * size.y};
    return true;
}

// Drawn over the 3D scene but under all panels: icons of lights and cameras, where the selected one points, and the
// frame of play mode.
void Editor::drawViewportOverlay() {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    if (showWalkable_) drawWalkable();
    drawUiFrame();
    if (playing()) {
        dl->AddRect(ImVec2(viewportPos_.x, viewportPos_.y),
                    ImVec2(viewportPos_.x + viewportSize_.x, viewportPos_.y + viewportSize_.y),
                    paused_ ? ui::color::kTextDim : ui::color::kAccent, 0.0f, 0, ui::px(3));
        return;
    }
    if (lookThrough_) return;
    if (flySpeedShown_ > 0.0f) {
        flySpeedShown_ -= ImGui::GetIO().DeltaTime;
        char text[48];
        std::snprintf(text, sizeof(text), flySpeed_ < 10.0f ? "Speed %.1f m/s" : "Speed %.0f m/s", flySpeed_);
        const ImVec2 size = ImGui::CalcTextSize(text);
        const ImVec2 at(viewportPos_.x + (viewportSize_.x - size.x) * 0.5f, viewportPos_.y + viewportSize_.y * 0.8f);
        dl->AddRectFilled(ImVec2(at.x - ui::px(10), at.y - ui::px(6)), ImVec2(at.x + size.x + ui::px(10), at.y + size.y + ui::px(6)), IM_COL32(20, 21, 25, 200), ui::px(6));
        dl->AddText(at, ui::color::kText, text);
    }

    const entt::entity selected = scene_.selected;
    auto line = [&](const glm::vec3& a, const glm::vec3& b) {
        glm::vec2 p, q;
        if (projectToScreen(a, p) && projectToScreen(b, q)) dl->AddLine(ImVec2(p.x, p.y), ImVec2(q.x, q.y), ui::color::kAccent, ui::px(1.5f));
    };
    if (selected != entt::null && scene_.has<GameCamera>(selected)) {
        const CameraPose pose   = CameraDirector::preview(scene_, selected);
        const GameCamera& own   = *scene_.find<GameCamera>(selected);
        const float      aspect = own.picture.empty() ? viewportSize_.x / std::max(viewportSize_.y, 1.0f) : float(own.pictureWidth) / float(std::max(own.pictureHeight, 1)), depth = 1.5f;
        const float      h      = pose.orthographic > 0.0f ? pose.orthographic * 0.5f : depth * std::tan(glm::radians(pose.fov) * 0.5f), w = h * aspect;
        glm::vec3        corners[4];
        for (int i = 0; i < 4; ++i) corners[i] = pose.position + pose.rotation * glm::vec3(i == 0 || i == 3 ? -w : w, i < 2 ? -h : h, -depth);
        for (int i = 0; i < 4; ++i) {
            line(pose.orthographic > 0.0f ? corners[i] + pose.rotation * glm::vec3(0.0f, 0.0f, depth) : pose.position, corners[i]);
            line(corners[i], corners[(i + 1) % 4]);
        }
    }
    if (const Light* light = selected != entt::null ? scene_.find<Light>(selected) : nullptr; light && light->type != Light::Type::Point) {
        const WorldTransform t   = scene_.world(selected);
        const glm::quat  q       = t.rotation;
        const bool       spot    = light->type == Light::Type::Spot;
        const float      length  = spot ? std::min(light->range, 4.0f) : 2.0f, half = glm::radians(light->angle * 0.5f);
        const float      radius  = spot ? length * std::sin(half) : 0.3f, depth = spot ? length * std::cos(half) : length;
        constexpr int    kPoints = 24;
        auto             at      = [&](int i, float z) { const float a = glm::radians(360.0f * i / kPoints); return t.position + q * glm::vec3(radius * std::cos(a), radius * std::sin(a), -z); };
        for (int i = 0; i < kPoints; ++i) line(at(i, spot ? depth : 0.0f), at(i + 1, spot ? depth : 0.0f));
        for (int i = 0; i < kPoints; i += kPoints / 4) line(spot ? t.position : at(i, 0.0f), at(i, depth));
    }
    if (scene_.registry().view<const Light>().empty() && !scene_.entities().empty()) {
        const char* const text = "No light in this scene. Add one with \"Light\" in the Hierarchy.";
        const ImVec2      size = ImGui::CalcTextSize(text);
        const ImVec2      at(viewportPos_.x + (viewportSize_.x - size.x) * 0.5f, viewportPos_.y + viewportSize_.y - size.y - ui::px(16));
        dl->AddRectFilled(ImVec2(at.x - ui::px(10), at.y - ui::px(6)), ImVec2(at.x + size.x + ui::px(10), at.y + size.y + ui::px(6)), IM_COL32(20, 21, 25, 200), ui::px(6));
        dl->AddText(at, ui::color::kText, text);
    }
    if (const AudioSource* sound = selected != entt::null ? scene_.find<AudioSource>(selected) : nullptr) drawSoundRange(*sound, scene_.world(selected).position);
    for (const auto [e, sound] : scene_.registry().view<const AudioSource>().each()) {
        glm::vec2 p;
        if (scene_.has<MeshRenderer>(e) || scene_.has<Light>(e) || scene_.has<GameCamera>(e) || scene_.hidden(e) || !projectToScreen(scene_.world(e).position, p)) continue;
        const ImVec2 center(p.x, p.y);
        dl->AddCircleFilled(center, ui::px(kLightIconRadius), IM_COL32(20, 21, 25, 200));
        dl->AddCircle(center, ui::px(kLightIconRadius), scene_.isSelected(e) ? ui::color::kAccent : ui::color::kBorder, 0, ui::px(2));
        ui::drawIcon(dl, ui::Icon::Sound, center, ui::px(15), ui::color::kText);
    }
    if (selected != entt::null && scene_.has<Decal>(selected)) {  // its box, and from where it looks at the surface
        const WorldTransform t  = scene_.world(selected);
        const auto           at = [&](float x, float y, float z) { return t.position + t.rotation * (t.scale * glm::vec3(x, y, z)); };
        for (const float a : {-0.5f, 0.5f}) for (const float b : {-0.5f, 0.5f}) line(at(-0.5f, a, b), at(0.5f, a, b)), line(at(a, -0.5f, b), at(a, 0.5f, b)), line(at(a, b, -0.5f), at(a, b, 0.5f));
        line(t.position, at(0.0f, 0.0f, 1.0f));
    }
    for (const auto [e, decal] : scene_.registry().view<const Decal>().each()) {
        glm::vec2       p;
        const glm::vec3 where = decalIcon(e);
        if (scene_.has<MeshRenderer>(e) || scene_.hidden(e) || glm::distance(where, camera_.position()) > kDecalIcons || !projectToScreen(where, p)) continue;
        const ImVec2 center(p.x, p.y);
        dl->AddCircleFilled(center, ui::px(kLightIconRadius), IM_COL32(20, 21, 25, 200));
        dl->AddCircle(center, ui::px(kLightIconRadius), scene_.isSelected(e) ? ui::color::kAccent : ui::color::kBorder, 0, ui::px(2));
        ui::drawIcon(dl, ui::Icon::Decal, center, ui::px(13), ui::color::kText);
    }
    if (selected != entt::null && scene_.has<Joint>(selected)) drawJointLines(selected);
    for (const auto [e, camera] : scene_.registry().view<const GameCamera>().each()) {
        glm::vec2 p;
        if (scene_.hidden(e) || !projectToScreen(scene_.world(e).position, p)) continue;
        const ImVec2 center(p.x, p.y);
        dl->AddCircleFilled(center, ui::px(kLightIconRadius), IM_COL32(20, 21, 25, 200));
        dl->AddCircle(center, ui::px(kLightIconRadius), scene_.isSelected(e) ? ui::color::kAccent : ui::color::kBorder, 0, ui::px(2));
        ui::drawIcon(dl, ui::Icon::Camera, center, ui::px(15), ui::color::kText);
    }
    for (const auto [e, light] : scene_.registry().view<const Light>().each()) {
        glm::vec2 p;
        if (scene_.hidden(e) || !projectToScreen(scene_.world(e).position, p)) continue;
        const ImVec2 center(p.x, p.y);
        dl->AddCircleFilled(center, ui::px(kLightIconRadius), IM_COL32(20, 21, 25, 200));
        dl->AddCircle(center, ui::px(kLightIconRadius), scene_.isSelected(e) ? ui::color::kAccent : ui::color::kBorder, 0, ui::px(2));
        ui::drawIcon(dl, ui::Icon::Light, center, ui::px(15), ImGui::GetColorU32(ImVec4(light.color.x, light.color.y, light.color.z, 1.0f)));
    }
}

glm::vec3 Editor::decalIcon(entt::entity e) const {
    const WorldTransform t = scene_.world(e);
    return t.position + t.rotation * (t.scale * glm::vec3(0.5f, 0.5f, 0.0f));
}

bool Editor::hasExtent(entt::entity e) const { return scene_.has<MeshRenderer>(e) || scene_.has<RigidBody>(e) || scene_.has<ParticleEmitter>(e) || scene_.has<Terrain>(e) || scene_.has<Decal>(e) || scene_.hasChildren(e); }

bool Editor::hasDirection(entt::entity e) const {
    const Light* light = scene_.find<Light>(e);
    return hasExtent(e) || scene_.has<GameCamera>(e) || (light && light->type != Light::Type::Point);
}

void Editor::handleShortcuts() {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || ImGuizmo::IsUsing() || listening_ >= 0) return;
    if (navigation_ != Navigation::None || ImGui::IsMouseDown(ImGuiMouseButton_Right)) return;  // don't fight with camera drags
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return;

    if (io.KeyCtrl) {
        // Each of these returns: request() and save() may show a dialog or replace the scene.
        if (ImGui::IsKeyPressed(ImGuiKey_P, false)) return playing() ? stopPlaying() : playOrAsk();
        if (ImGui::IsKeyPressed(ImGuiKey_N, false)) return request(FileAction::New);
        if (ImGui::IsKeyPressed(ImGuiKey_O, false)) return request(FileAction::Open);
        if (playing()) return;
        if (ImGui::IsKeyPressed(ImGuiKey_S, false)) save(io.KeyShift);
        else if (graph_.focused()) return;  // the rest is for what is drawn there
        else if (ImGui::IsKeyPressed(ImGuiKey_Z)) io.KeyShift ? history_.redo(scene_) : history_.undo(scene_);
        else if (ImGui::IsKeyPressed(ImGuiKey_Y)) history_.redo(scene_);
        else if (ImGui::IsKeyPressed(ImGuiKey_D, false)) duplicateSelected();
        else if (ImGui::IsKeyPressed(ImGuiKey_C, false)) copySelected(false);
        else if (ImGui::IsKeyPressed(ImGuiKey_X, false)) copySelected(true);
        else if (ImGui::IsKeyPressed(ImGuiKey_V, false)) paste();
        else if (ImGui::IsKeyPressed(ImGuiKey_G, false)) groupSelected();
        else if (ImGui::IsKeyPressed(ImGuiKey_A, false)) selectAll();
        return;
    }
    if (graph_.focused() && !playing()) return;
    if (!playing() && ImGui::IsKeyPressed(ImGuiKey_F, false)) focusSelected();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
        if (playing() && scene_.environment.input.uses(InputSource::Escape)) {}  // it is the game's; Ctrl+P also frees the mouse
        else if (devices_.mouseCaptured()) captureMouse(false);
        else if (lookThrough_) viewCamera(entt::null, 0.0f);
        else if (terrainBrush()) terrainTool_ = TerrainTool::None;
        else scene_.selected = entt::null;
    }
    if (playing()) return;  // the other keys belong to the game

    if (ImGui::IsKeyPressed(ImGuiKey_W, false)) gizmoOp_ = GizmoOp::Translate;
    if (ImGui::IsKeyPressed(ImGuiKey_E, false)) gizmoOp_ = GizmoOp::Rotate;
    if (ImGui::IsKeyPressed(ImGuiKey_R, false)) gizmoOp_ = GizmoOp::Scale;
    if (ImGui::IsKeyPressed(ImGuiKey_L, false)) gizmoLocal_ = !gizmoLocal_;
    if (ImGui::IsKeyPressed(ImGuiKey_End, false)) dropSelected();
    if (ImGui::IsKeyPressed(ImGuiKey_H, false)) hideSelected();
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) removeSelected();
}

void Editor::stopNavigating() {
    if (navigation_ == Navigation::Fly) {
        captureMouse(false);
        saveFlySpeed();
    }
    navigation_  = Navigation::None;
    flyVelocity_ = glm::vec3(0.0f);
}

bool Editor::navigate() {
    if (navigation_ == Navigation::None) return false;
    ImGuiIO&   io     = ImGui::GetIO();
    const bool flying = navigation_ == Navigation::Fly;
    // From the device, because the UI doesn't see the mouse while it is captured.
    const bool held = glfwGetMouseButton(window_.handle(), flying ? GLFW_MOUSE_BUTTON_RIGHT : GLFW_MOUSE_BUTTON_LEFT) == GLFW_PRESS;
    if (!held || !devices_.focused() || playing() || lookThrough_ || ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) {
        stopNavigating();
        return true;  // the click has been used
    }
    if (!flying) {
        camera_.orbit(io.MouseDelta.x, io.MouseDelta.y);
        return true;
    }
    using S              = InputSource;
    const RawInput input = devices_.read();
    const auto     value = [&](S s) { return input[static_cast<size_t>(s)]; };
    camera_.look(value(S::MouseX), value(S::MouseY));
    if (const float wheel = value(S::MouseWheel); wheel != 0.0f) {
        flySpeed_      = std::clamp(flySpeed_ * std::pow(1.2f, wheel), kMinFlySpeed, kMaxFlySpeed);
        flySpeedShown_ = 1.5f;
    }
    glm::vec3 goal(value(S::D) - value(S::A), value(S::E) - value(S::Q), value(S::W) - value(S::S));
    if (io.KeyCtrl) goal = glm::vec3(0.0f);  // a shortcut
    if (glm::length(goal) > 1.0f) goal = glm::normalize(goal);
    goal *= flySpeed_ * (value(S::LeftShift) + value(S::RightShift) > 0.0f ? kFlyShift : 1.0f);
    const float dt = std::min(io.DeltaTime, 0.1f);  // not a leap after a long frame
    flyVelocity_ += (goal - flyVelocity_) * (1.0f - std::exp(-dt * 15.0f));  // starts and stops softly
    camera_.fly(flyVelocity_ * dt);
    return true;
}

void Editor::handleViewportInput() {
    if (navigate()) return shapeTerrain(false);
    if (selectInBox()) return;
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantCaptureMouse || stroke_) return shapeTerrain(!io.WantCaptureMouse);  // mouse is over (or captured by) a UI panel
    // Also ignore events without a valid position, such as a click arriving as the pointer leaves the window.
    const bool dragging = ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f);
    const bool inside   = io.MousePos.x >= viewportPos_.x && io.MousePos.x < viewportPos_.x + viewportSize_.x &&
                        io.MousePos.y >= viewportPos_.y && io.MousePos.y < viewportPos_.y + viewportSize_.y;
    if (!inside && !dragging) return shapeTerrain(false);

    // Cameras of the scene are moved by their settings. In first and third person, the user can look around.
    const bool own = viewedCamera() == entt::null;
    if (mouseLook()) {
        if (editGameUi()) return;
        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !paused_) captureMouse(true);
        else if (ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f)) camera_.orbit(io.MouseDelta.x, io.MouseDelta.y);
        return;
    }

    const bool brush = own && inside && terrainBrush();
    if (brush && io.KeyCtrl && io.MouseWheel != 0.0f) brush_.radius = std::clamp(brush_.radius * std::pow(1.15f, io.MouseWheel), 0.5f, 500.0f);
    else if (own && io.MouseWheel != 0.0f) camera_.zoom(io.MouseWheel);

    if (own && !playing() && inside && !ImGuizmo::IsUsing()) {
        const bool fly = ImGui::IsMouseClicked(ImGuiMouseButton_Right);
        if (fly || (io.KeyAlt && ImGui::IsMouseClicked(ImGuiMouseButton_Left))) {
            navigation_ = fly ? Navigation::Fly : Navigation::Orbit;
            ImGui::ClearActiveID();  // the keys are not for a text field any more
            if (fly) {
                devices_.read();  // forget what the wheel has done before
                captureMouse(true);
            }
            return;
        }
    }
    const bool rightDrag = playing() && ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f);  // around the player
    const bool panning   = ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f) || (rightDrag && io.KeyShift);
    if (!own) {
        // stays where it is
    } else if (panning) {
        camera_.pan(io.MouseDelta.x, io.MouseDelta.y, io.DisplaySize.y);
    } else if (rightDrag) {
        camera_.orbit(io.MouseDelta.x, io.MouseDelta.y);
    }

    shapeTerrain(brush);
    if (brush) return;
    if (editGameUi()) return;
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver() && !ImGuizmo::IsUsing()) {
        if (playing()) scene_.selected = pick({io.MousePos.x, io.MousePos.y});
        else clickInViewport();
    }
}

entt::entity Editor::pick(const glm::vec2& mousePos) const {
    // Icons are drawn on top of everything, so they come first.
    if (!playing() && !lookThrough_) {
        entt::entity found = entt::null;  // the last one drawn is on top
        auto check = [&](entt::entity e) {
            glm::vec2 p;
            if (!scene_.locked(e) && !scene_.hidden(e) && projectToScreen(scene_.world(e).position, p) && glm::distance(p, mousePos) <= ui::px(kLightIconRadius)) found = e;
        };
        for (const entt::entity e : scene_.registry().view<const AudioSource>()) if (!scene_.has<MeshRenderer>(e)) check(e);
        for (const entt::entity e : scene_.registry().view<const Decal>()) {
            const glm::vec3 where = decalIcon(e);
            glm::vec2       p;
            if (!scene_.has<MeshRenderer>(e) && !scene_.locked(e) && !scene_.hidden(e) && glm::distance(where, camera_.position()) <= kDecalIcons && projectToScreen(where, p) && glm::distance(p, mousePos) <= ui::px(kLightIconRadius)) found = e;
        }
        for (const entt::entity e : scene_.registry().view<const GameCamera>()) check(e);
        for (const entt::entity e : scene_.registry().view<const Light>()) check(e);
        if (found != entt::null) return found;
    }

    return pickMesh(mousePos, nullptr);
}

entt::entity Editor::pickMesh(const glm::vec2& mousePos, float* distance) const {
    const ImGuiIO& io    = ImGui::GetIO();
    const Ray      ray   = camera_.screenRay(mousePos, {io.DisplaySize.x, io.DisplaySize.y});
    entt::entity   best  = entt::null;
    float          bestT = std::numeric_limits<float>::max();
    // Which objects the ray may hit at all, nearest first.
    struct Candidate {
        entt::entity entity;
        float        from;  // the ray enters its bounding sphere here
    };
    std::vector<Candidate> candidates;
    const float            length2 = glm::dot(ray.direction, ray.direction);
    for (const auto [e, renderer] : scene_.registry().view<const MeshRenderer>().each()) {
        const WorldTransform transform = scene_.world(e);
        const glm::vec3 half    = renderer.modelId >= 0 ? MeshLibrary::get(renderer.modelId).halfExtents : glm::vec3(0.5f);
        const AnimationPose* pose = scene_.find<AnimationPose>(e);
        const glm::vec3 size    = glm::abs(transform.scale);
        const float     radius  = pose && pose->fits(renderer) ? pose->radius * std::max({size.x, size.y, size.z}) : glm::length(half * transform.scale) * 1.001f;
        const glm::vec3 to      = transform.position - ray.origin;
        const float     nearest = glm::dot(to, ray.direction) / length2;
        const glm::vec3 miss    = to - ray.direction * nearest;
        const float     inside  = radius * radius - glm::dot(miss, miss);
        if (inside < 0.0f || (!playing() && (scene_.locked(e) || scene_.hidden(e)))) continue;
        const float reach = std::sqrt(inside / length2);
        if (nearest + reach > 0.0f) candidates.push_back({e, nearest - reach});
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& x, const Candidate& y) { return x.from < y.from; });

    for (const Candidate& c : candidates) {
        if (c.from > bestT) break;
        // Test in object space: the ray parameter t is preserved by the (affine) inverse transform.
        const glm::mat4 inv = glm::inverse(scene_.world(c.entity).matrix());
        const glm::vec3 o   = glm::vec3(inv * glm::vec4(ray.origin, 1.0f));
        const glm::vec3 d   = glm::vec3(inv * glm::vec4(ray.direction, 0.0f));

        const MeshData&  mesh = scene_.find<MeshRenderer>(c.entity)->mesh();
        // In the pose in which it is shown.
        const AnimationPose* pose = scene_.find<AnimationPose>(c.entity);
        const auto           posed = pose && pose->fits(*scene_.find<MeshRenderer>(c.entity)) ? animation::positions(*scene_.find<MeshRenderer>(c.entity), *pose) : std::vector<glm::vec3>();
        auto                 at    = [&](size_t k) { return posed.empty() ? mesh.vertices[mesh.indices[k]].position : posed[mesh.indices[k]]; };
        constexpr size_t kTrianglesPerJob = 16384;
        const size_t     triangles        = mesh.indices.size() / 3;
        std::vector<float> hits((triangles + kTrianglesPerJob - 1) / kTrianglesPerJob, bestT);
        jobs::parallelFor(triangles, kTrianglesPerJob, [&](size_t begin, size_t end) {
            float& nearestHit = hits[begin / kTrianglesPerJob];
            for (size_t k = begin * 3; k < end * 3; k += 3) {
                const float t = intersectTriangle(o, d, at(k), at(k + 1), at(k + 2));
                if (t > 0.0f && t < nearestHit) nearestHit = t;
            }
        });
        for (const float t : hits) {
            if (t >= bestT) continue;
            bestT = t;
            best  = c.entity;
        }
    }
    for (const auto [e, land] : scene_.registry().view<const Terrain>().each()) {
        if (!playing() && scene_.locked(e)) continue;
        if (const auto t = land.raycast(scene_.world(e), ray.origin, ray.direction, std::min(bestT, 1e9f))) bestT = *t, best = e;
    }
    if (distance) *distance = bestT;
    return best;
}

// A spot on the ground near the camera's focus point: the first free one in a spiral of grid cells,
// so new objects don't overlap existing ones. `radius` is the new object's footprint.
glm::vec3 Editor::freeSpot(float radius) const {
    const glm::vec2 c = glm::round(glm::vec2(camera_.target.x, camera_.target.z));
    const auto onGround = [&](const glm::vec2& p) {
        std::optional<float> y;
        for (const auto [e, land] : scene_.registry().view<const Terrain>().each()) {
            if (const auto h = land.heightAt(scene_.world(e), {p.x, 0.0f, p.y})) y = std::max(*h, y.value_or(*h));
        }
        return glm::vec3(p.x, y.value_or(0.0f), p.y);
    };
    std::vector<glm::vec3> taken;  // circles: x, z, radius
    for (const auto [e, mesh] : scene_.registry().view<const MeshRenderer>().each()) {
        // Lights take no room, and things are meant to be placed on top of static planes.
        const RigidBody* body = scene_.find<RigidBody>(e);
        if (mesh.modelId < 0 && mesh.shape == PrimitiveType::Plane && body && body->type == RigidBody::Type::Static) continue;
        const WorldTransform t = scene_.world(e);
        taken.push_back({t.position.x, t.position.z, 0.72f * std::max(t.scale.x, t.scale.z)});
    }
    auto isFree = [&](const glm::vec2& p) {
        return std::none_of(taken.begin(), taken.end(), [&](const glm::vec3& o) { return glm::distance(glm::vec2(o), p) < radius + o.z + 0.2f; });
    };
    for (int ring = 0; ring < 12; ++ring) {
        for (int dx = -ring; dx <= ring; ++dx) {
            for (int dz = -ring; dz <= ring; ++dz) {
                if (std::max(std::abs(dx), std::abs(dz)) != ring) continue;  // only the ring's border
                const glm::vec2 p = c + glm::vec2(dx, dz) * 1.5f;
                if (isFree(p)) return onGround(p);
            }
        }
    }
    return onGround(c);
}

void Editor::addPrimitive(PrimitiveType type) {
    const bool plane = type == PrimitiveType::Plane;
    scene_.add(type, freeSpot(plane ? 2.9f : 0.92f) + glm::vec3(0.0f, plane ? 0.001f : 0.5f, 0.0f));
}

// Clear water, some metres above the ground if there is any below, as it needs something to be seen in it.
void Editor::addWater() {
    const entt::entity e = scene_.add(PrimitiveType::Plane, freeSpot(5.0f) + glm::vec3(0.0f, 0.3f, 0.0f));
    scene_.name(e)            = scene_.uniqueName("Water");
    scene_.transform(e).scale = glm::vec3(10.0f, 1.0f, 10.0f);
    scene_.registry().remove<RigidBody>(e);
    Surface& s   = scene_.registry().get_or_emplace<Surface>(e);
    s.color      = {0.10f, 0.38f, 0.42f};
    s.roughness  = 0.05f;
    s.opacity    = 0.0f;
    s.refraction = 1.33f;
    s.clarity    = 3.0f;
    s.waves      = 0.3f;
    s.mirror     = true;
}

void Editor::addMirror() {
    const entt::entity e = scene_.add(PrimitiveType::Cube, freeSpot(1.0f) + glm::vec3(0.0f, 1.0f, 0.0f));
    scene_.name(e)            = scene_.uniqueName("Mirror");
    scene_.transform(e).scale = {1.5f, 2.0f, 0.05f};
    if (RigidBody* body = scene_.find<RigidBody>(e)) body->type = RigidBody::Type::Static;
    Surface& s  = scene_.registry().get_or_emplace<Surface>(e);
    s.color     = glm::vec3(0.95f);
    s.roughness = 0.0f;
    s.metallic  = 1.0f;
    s.mirror    = true;
}

void Editor::addLight(Light::Type type) {
    const Camera& view = editorCamera();
    scene_.addLight({view.target.x, type == Light::Type::Point ? 2.5f : 4.0f, view.target.z}, type);
}

Transform Editor::viewTransform() const {
    Transform t;
    t.setFromMatrix(glm::inverse(editorCamera().view()));
    t.scale = glm::vec3(1.0f);
    return t;
}

void Editor::addCamera(GameCamera::Mode mode) {
    if (mode == GameCamera::Mode::Fixed) {
        scene_.addCamera(mode, viewTransform());
        return;
    }
    Transform t;
    t.position = {editorCamera().target.x, 2.0f, editorCamera().target.z};
    if (mode == GameCamera::Mode::ThirdPerson) t.rotation.x = -20.0f;
    scene_.addCamera(mode, t);
}

void Editor::addPlayer() {
    const glm::vec3   spot  = freeSpot(0.6f);
    const std::string model = playerModel();
    std::string       error;
    const int         id = model.empty() ? -1 : MeshLibrary::load(model, error);
    if (id < 0) {
        if (!error.empty()) notify("The character could not be loaded, so the player is a cylinder: " + error, true);
        scene_.addPlayer(spot + glm::vec3(0.0f, 0.5f, 0.0f));
        return;
    }
    animation::setUpPlayer(scene_, scene_.addModel(id, spot, "Player"));
}
