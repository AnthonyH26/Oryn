#include "editor/Editor.h"

#include "core/Window.h"
#include "editor/Theme.h"
#include "physics/PhysicsWorld.h"
#include "plugins/PluginManager.h"
#include "render/Mesh.h"
#include "render/MeshLibrary.h"
#include "render/Renderer.h"
#include "render/VulkanContext.h"
#include "scene/Camera.h"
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
    if (r != VK_SUCCESS) std::cerr << "[ImGui Vulkan] VkResult " << r << "\n";
}

// Möller–Trumbore ray/triangle intersection. Returns distance along the ray or -1.
constexpr float kLightIconRadius = 13.0f;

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
    : ctx_(ctx), window_(window), renderer_(renderer), scene_(scene), camera_(camera) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.IniFilename = "editor_layout_v2.ini";  // v2: DPI-aware panel sizes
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
    info.MSAASamples         = renderer_.sampleCount();
    info.UseDynamicRendering = true;
    info.PipelineRenderingCreateInfo.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    info.PipelineRenderingCreateInfo.colorAttachmentCount    = 1;
    info.PipelineRenderingCreateInfo.pColorAttachmentFormats = &colorFormat_;
    info.PipelineRenderingCreateInfo.depthAttachmentFormat   = renderer_.depthFormat();
    info.CheckVkResultFn     = checkVk;
    if (!ImGui_ImplVulkan_Init(&info)) throw std::runtime_error("Failed to initialize ImGui Vulkan backend");

    sceneReplaced("");
    EngineHost& host = *this;  // a private base, so it has to be converted here
    plugins_         = std::make_unique<PluginManager>(host);
}

Editor::~Editor() {
    plugins_.reset();  // stops background threads first
    vkDeviceWaitIdle(ctx_.device);
    ImGui_ImplVulkan_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    vkDestroyDescriptorPool(ctx_.device, imguiPool_, nullptr);
}

// ---------------------------------------------------------------------------
// Frame
// ---------------------------------------------------------------------------

ImDrawData* Editor::frame(float deltaSeconds) {
    ImGui_ImplVulkan_NewFrame();
    ImGui_ImplGlfw_NewFrame();
    ImGui::NewFrame();
    ImGuizmo::BeginFrame();  // creates the gizmo's background window first, so panels draw over it

    plugins_->update();  // before anything holds on to scene objects
    updatePlay(deltaSeconds);
    drawMenuBar();
    plugins_->drawRibbon();
    drawStatusBar(deltaSeconds);  // before the dockspace, which fills the remaining area
    setupDockspace();
    drawHierarchy();
    drawEnvironment();
    drawInspector();
    drawToolbar();
    drawUnsavedPrompt();
    if (showDemo_) ImGui::ShowDemoWindow(&showDemo_);

    handleShortcuts();
    drawViewportOverlay();
    drawGizmo();            // before picking so ImGuizmo::IsOver() is current
    handleViewportInput();

    // Anything that changed becomes an undo step as soon as the edit is finished.
    if (!playing() && !ImGui::IsAnyItemActive() && !ImGuizmo::IsUsing()) history_.commit(scene_);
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
        if (ImGui::MenuItem("New Scene", "Ctrl+N")) request(FileAction::New);
        if (ImGui::MenuItem("Open Scene...", "Ctrl+O")) request(FileAction::Open);
        ImGui::Separator();
        if (ImGui::MenuItem("Save", "Ctrl+S", false, !playing())) save(false);
        if (ImGui::MenuItem("Save As...", "Ctrl+Shift+S", false, !playing())) save(true);
        ImGui::Separator();
        if (ImGui::MenuItem("Import Model...", nullptr, false, !playing())) importModel();
        ImGui::Separator();
        if (ImGui::MenuItem("Exit", "Alt+F4")) glfwSetWindowShouldClose(window_.handle(), GLFW_TRUE);
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Edit")) {
        if (ImGui::MenuItem("Undo", "Ctrl+Z", false, !playing() && history_.canUndo())) history_.undo(scene_);
        if (ImGui::MenuItem("Redo", "Ctrl+Y", false, !playing() && history_.canRedo())) history_.redo(scene_);
        ImGui::Separator();
        const bool hasSel = !playing() && scene_.selectedEntity() != nullptr;
        if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, hasSel)) scene_.duplicate(scene_.selected);
        if (ImGui::MenuItem("Delete", "Del", false, hasSel)) scene_.remove(scene_.selected);
        if (ImGui::MenuItem("Deselect", "Esc", false, hasSel)) scene_.selected = -1;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Add", !playing())) {
        for (int i = 0; i < kPrimitiveCount; ++i) {
            auto type = static_cast<PrimitiveType>(i);
            if (ImGui::MenuItem(primitiveName(type))) addPrimitive(type);
        }
        ImGui::Separator();
        if (ImGui::MenuItem("Point Light")) addLight();
        if (ImGui::MenuItem("Player")) addPlayer();
        if (ImGui::MenuItem("Import Model...")) importModel();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("View")) {
        ImGui::MenuItem("Grid", nullptr, &renderer_.settings.showGrid);
        ImGui::MenuItem("Selection Outline", nullptr, &renderer_.settings.showSelectionOutline);
        ImGui::Separator();
        if (ImGui::MenuItem("Focus Selected", "F", false, scene_.selectedEntity() != nullptr)) focusSelected();
        if (ImGui::MenuItem("Reset Camera")) camera_.reset();
        ImGui::Separator();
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
    if (ui::iconTile(ui::Icon::Light, "Light", ImVec2(tileW, ui::px(56)))) addLight();
    ImGui::SameLine();
    if (ui::iconTile(ui::Icon::Player, "Player", ImVec2(tileW, ui::px(56)))) addPlayer();
    ImGui::SameLine();
    if (ui::iconTile(ui::Icon::Import, "Model...", ImVec2(tileW, ui::px(56)))) importModel();
    ImGui::PopStyleVar();
    ImGui::EndDisabled();

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Scene", std::to_string(scene_.entities.size()).c_str());

    int pendingDelete = -1, pendingDuplicate = -1;
    if (ImGui::BeginChild("##entities")) {
        if (scene_.entities.empty()) {
            ui::emptyState(ui::Icon::Cube, "Empty scene", "Add something above to get started.");
        }
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0, ui::px(2)));
        for (int i = 0; i < static_cast<int>(scene_.entities.size()); ++i) {
            ImGui::PushID(i);
            drawEntityRow(i);
            // Style vars would otherwise leak into the context menu.
            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(ui::px(8), ui::px(7)));
            if (ImGui::BeginPopupContextItem("##context")) {
                scene_.selected = i;
                if (ImGui::MenuItem("Focus", "F")) focusSelected();
                if (ImGui::MenuItem("Duplicate", "Ctrl+D", false, !playing())) pendingDuplicate = i;
                if (ImGui::MenuItem("Delete", "Del", false, !playing())) pendingDelete = i;
                ImGui::EndPopup();
            }
            ImGui::PopStyleVar();
            ImGui::PopID();
        }
        ImGui::PopStyleVar();
    }
    ImGui::EndChild();

    if (pendingDuplicate >= 0) scene_.duplicate(pendingDuplicate);
    if (pendingDelete >= 0) scene_.remove(pendingDelete);

    ImGui::End();
}

// One hierarchy entry: the shape's icon in the object's colour, then its name.
void Editor::drawEntityRow(int index) {
    const Entity& e = scene_.entities[index];
    const ImVec2  p = ImGui::GetCursorScreenPos();
    const ImVec2  size(std::max(ImGui::GetContentRegionAvail().x, 1.0f), ui::px(28));

    if (ImGui::InvisibleButton("##row", size)) scene_.selected = index;
    const bool hovered = ImGui::IsItemHovered();
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left)) {
        scene_.selected = index;
        focusSelected();
    }

    const bool   selected = scene_.selected == index;
    const ImVec2 q(p.x + size.x, p.y + size.y);
    ImDrawList*  dl = ImGui::GetWindowDrawList();
    if (selected || hovered) {
        const ImU32 bg = selected ? ImGui::GetColorU32(ImGuiCol_Header) : ui::color::kFrame;
        dl->AddRectFilled(p, q, bg, ImGui::GetStyle().FrameRounding);
    }

    const ui::Icon icon = e.kind == EntityKind::PointLight ? ui::Icon::Light
                        : e.player                         ? ui::Icon::Player
                                                           : ui::primitiveIcon(e.type);
    const ImVec2   iconCenter(p.x + ui::px(17), p.y + size.y * 0.5f);
    if (e.gradient && e.kind == EntityKind::Mesh) ui::drawIconRainbow(dl, icon, iconCenter, ui::px(16));
    else ui::drawIcon(dl, icon, iconCenter, ui::px(16), ImGui::GetColorU32(ImVec4(e.color.x, e.color.y, e.color.z, 1.0f)));

    const char*  name  = e.name.empty() ? "(unnamed)" : e.name.c_str();
    const float  right = q.x - ui::px(6);
    const ImVec2 textPos(p.x + ui::px(34), std::round(p.y + (size.y - ImGui::GetFontSize()) * 0.5f));
    if (right > textPos.x) {
        ImGui::RenderTextEllipsis(dl, textPos, ImVec2(right, q.y), right, right, name, nullptr, nullptr);
    }
}

void Editor::drawInspector() {
    ImGui::Begin("Inspector");
    Entity* e = scene_.selectedEntity();
    if (!e) {
        ui::emptyState(ui::Icon::Focus, "Nothing selected", "Click an object in the viewport or the hierarchy to edit it.");
        ImGui::End();
        return;
    }

    const bool isLight = e->kind == EntityKind::PointLight;
    ImGui::BeginDisabled(playing());  // changes would be lost when play mode stops

    ui::sectionHeader("Object");
    ui::propertyLabel("Name");
    ImGui::InputText("##name", &e->name);

    if (!isLight) {
        ui::propertyLabel("Shape");
        const std::string model = e->meshPath.empty() ? std::string() : MeshLibrary::toUtf8(MeshLibrary::toPath(e->meshPath).filename());
        if (ImGui::BeginCombo("##shape", model.empty() ? primitiveName(e->type) : model.c_str())) {
            for (int i = 0; i < kPrimitiveCount; ++i) {
                const auto type = static_cast<PrimitiveType>(i);
                if (ImGui::Selectable(primitiveName(type), model.empty() && e->type == type)) {
                    e->type = type;
                    e->meshPath.clear();
                    e->meshId = -1;
                }
            }
            ImGui::EndCombo();
        }
    }

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Transform");
    ui::propertyLabel("Position");
    ui::dragVec3("position", &e->position.x, 0.02f, 0.0f, 0.0f, "%.2f");
    if (!isLight) {
        ui::propertyLabel("Rotation");
        ui::dragVec3("rotation", &e->rotation.x, 0.5f, 0.0f, 0.0f, "%.1f°");
        ui::propertyLabel("Scale");
        ui::dragVec3("scale", &e->scale.x, 0.01f, 0.01f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }
    ui::propertyLabel("");
    if (ui::iconButton("##reset", ui::Icon::Reset, "Reset transform", ImVec2(ImGui::GetContentRegionAvail().x, 0))) {
        e->position = glm::vec3(0.0f, 0.5f, 0.0f);
        e->rotation = glm::vec3(0.0f);
        e->scale    = glm::vec3(1.0f);
    }

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    if (isLight) {
        ui::sectionHeader("Light");
        ui::propertyLabel("Color");
        ImGui::ColorEdit3("##lightColor", &e->color.x);
        ui::propertyLabel("Intensity");
        ImGui::DragFloat("##intensity", &e->lightIntensity, 0.05f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ui::propertyLabel("Range");
        ImGui::DragFloat("##range", &e->lightRange, 0.05f, 0.1f, 1000.0f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
    } else {
        drawMaterial(*e);
        ImGui::Dummy(ImVec2(0, ui::px(4)));
        drawPhysics(*e);
    }

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Actions");
    // Last, because duplicating or deleting invalidates `e`.
    const float  gap = ui::px(6);
    const ImVec2 size(std::floor((ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f), 0);
    if (ui::iconButton("##focus", ui::Icon::Focus, "Focus", size)) focusSelected();
    ImGui::SetItemTooltip("Focus (F)");
    ImGui::SameLine(0.0f, gap);
    if (ui::iconButton("##duplicate", ui::Icon::Duplicate, "Duplicate", size)) scene_.duplicate(scene_.selected);
    ImGui::SetItemTooltip("Duplicate (Ctrl+D)");
    ImGui::SameLine(0.0f, gap);
    if (ui::iconButton("##delete", ui::Icon::Trash, "Delete", size, false, ui::color::kDanger)) scene_.remove(scene_.selected);
    ImGui::SetItemTooltip("Delete (Del)");

    ImGui::EndDisabled();
    ImGui::End();
}

void Editor::drawMaterial(Entity& e) {
    ui::sectionHeader("Material");
    ui::propertyLabel("Rainbow");
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);  // keeps the empty box visible
    ImGui::Checkbox("##gradient", &e.gradient);
    ImGui::PopStyleVar();
    ImGui::SetItemTooltip("Wrap-around rainbow gradient (overrides the colour)");
    ImGui::BeginDisabled(e.gradient);
    ui::propertyLabel("Color");
    ImGui::ColorEdit3("##color", &e.color.x);
    ImGui::EndDisabled();
    ui::propertyLabel("Roughness");
    ImGui::SliderFloat("##roughness", &e.roughness, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ui::propertyLabel("Metallic");
    ImGui::SliderFloat("##metallic", &e.metallic, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    ui::propertyLabel("Glow");
    ImGui::SliderFloat("##emissive", &e.emissive, 0.0f, 3.0f, "%.2f");
}

void Editor::drawPhysics(Entity& e) {
    ui::sectionHeader("Physics");
    static const char* const kBodies[] = {"None", "Static", "Dynamic"};
    ImGui::BeginDisabled(e.player);
    ui::propertyLabel("Body");
    int body = static_cast<int>(e.player ? BodyType::Dynamic : e.body);
    if (ImGui::Combo("##body", &body, kBodies, IM_ARRAYSIZE(kBodies))) e.body = static_cast<BodyType>(body);
    ImGui::SetItemTooltip("Static objects never move; dynamic ones fall and collide in play mode");
    ImGui::EndDisabled();

    if (e.player || e.body == BodyType::Dynamic) {
        ui::propertyLabel("Mass");
        ImGui::DragFloat("##mass", &e.mass, 0.05f, 0.01f, 100000.0f, "%.2f kg", ImGuiSliderFlags_AlwaysClamp);
    }
    if (!e.player && e.body != BodyType::None) {
        ui::propertyLabel("Friction");
        ImGui::SliderFloat("##friction", &e.friction, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
        ui::propertyLabel("Bounce");
        ImGui::SliderFloat("##bounce", &e.bounciness, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
    }
    ui::propertyLabel("Player");
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::Checkbox("##player", &e.player);
    ImGui::PopStyleVar();
    ImGui::SetItemTooltip("Controlled with WASD and Space in play mode; the camera follows it");
    if (e.player) {
        ui::propertyLabel("Speed");
        ImGui::DragFloat("##speed", &e.moveSpeed, 0.05f, 0.0f, 100.0f, "%.1f m/s", ImGuiSliderFlags_AlwaysClamp);
        ui::propertyLabel("Jump");
        ImGui::DragFloat("##jump", &e.jumpHeight, 0.02f, 0.0f, 100.0f, "%.2f m", ImGuiSliderFlags_AlwaysClamp);
    }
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
        ui::propertyLabel("Direction");
        ImGui::SliderFloat("##azimuth", &env.sunAzimuth, 0.0f, 360.0f, "%.0f°", ImGuiSliderFlags_AlwaysClamp);
        ui::propertyLabel("Height");
        ImGui::SliderFloat("##elevation", &env.sunElevation, 1.0f, 90.0f, "%.0f°", ImGuiSliderFlags_AlwaysClamp);
        ui::propertyLabel("Color");
        ImGui::ColorEdit3("##sunColor", &env.sunColor.x);
        ui::propertyLabel("Intensity");
        ImGui::SliderFloat("##sunIntensity", &env.sunIntensity, 0.0f, 3.0f, "%.2f");
        ui::propertyLabel("Shadows");
        checkbox("##shadows", &env.shadows);

        ImGui::Dummy(ImVec2(0, ui::px(4)));
        ui::sectionHeader("Sky");
        ui::propertyLabel("Ambient");
        ImGui::SliderFloat("##ambient", &env.ambient, 0.0f, 3.0f, "%.2f");
        ui::propertyLabel("Backdrop");
        ImGui::ColorEdit3("##background", &env.background.x);

        ImGui::Dummy(ImVec2(0, ui::px(4)));
        ui::sectionHeader("World");
        ui::propertyLabel("Gravity");
        ImGui::DragFloat("##gravity", &env.gravity, 0.05f, -100.0f, 100.0f, "%.2f m/s²");
        ui::propertyLabel("Floor");
        checkbox("##floor", &env.groundCollision);
        ImGui::SetItemTooltip("Objects land on the grid even where there is no ground object");
        ImGui::EndDisabled();
    }
    ImGui::End();
}

void Editor::drawToolbar() {
    // Floating toolbar at the top-centre of the 3D viewport. Drops its labels, then hides, when the
    // viewport is too narrow for it.
    if (viewportSize_.x < ui::px(240) || playing()) return;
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
        static constexpr const char* kHints[][2] = {{"LMB", "Select"}, {"RMB", "Orbit"}, {"MMB", "Pan"},
                                                    {"Wheel", "Zoom"}, {"W E R", "Gizmo"}, {"F", "Focus"}};
        static constexpr const char* kPlayHints[][2] = {{"W A S D", "Move player"}, {"Space", "Jump"}, {"RMB", "Orbit"},
                                                        {"Wheel", "Zoom"}, {"Ctrl+P", "Stop"}};
        const bool play  = playing();
        const int  count = play ? IM_ARRAYSIZE(kPlayHints) : IM_ARRAYSIZE(kHints);
        for (int i = 0; i < count; ++i) {
            const auto& hint = play ? kPlayHints[i] : kHints[i];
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
    if (clip.w <= camera_.nearPlane) return false;
    screen = {(clip.x / clip.w * 0.5f + 0.5f) * size.x, (0.5f - clip.y / clip.w * 0.5f) * size.y};
    return true;
}

// Drawn over the 3D scene but under all panels: light icons and the play-mode frame.
void Editor::drawViewportOverlay() {
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    if (playing()) {
        dl->AddRect(ImVec2(viewportPos_.x, viewportPos_.y),
                    ImVec2(viewportPos_.x + viewportSize_.x, viewportPos_.y + viewportSize_.y),
                    paused_ ? ui::color::kTextDim : ui::color::kAccent, 0.0f, 0, ui::px(3));
        return;
    }
    for (int i = 0; i < static_cast<int>(scene_.entities.size()); ++i) {
        const Entity& e = scene_.entities[i];
        glm::vec2     p;
        if (e.kind != EntityKind::PointLight || !projectToScreen(e.position, p)) continue;
        const ImVec2 center(p.x, p.y);
        dl->AddCircleFilled(center, ui::px(kLightIconRadius), IM_COL32(20, 21, 25, 200));
        dl->AddCircle(center, ui::px(kLightIconRadius), i == scene_.selected ? ui::color::kAccent : ui::color::kBorder, 0, ui::px(2));
        ui::drawIcon(dl, ui::Icon::Light, center, ui::px(15), ImGui::GetColorU32(ImVec4(e.color.x, e.color.y, e.color.z, 1.0f)));
    }
}

void Editor::drawGizmo() {
    Entity* e = scene_.selectedEntity();
    if (!e || playing()) return;

    const ImGuiIO& io = ImGui::GetIO();
    ImGuizmo::SetOrthographic(false);
    ImGuizmo::SetRect(0.0f, 0.0f, io.DisplaySize.x, io.DisplaySize.y);  // scene covers the whole window

    glm::mat4 view  = camera_.view();
    glm::mat4 proj  = camera_.projection(io.DisplaySize.x / std::max(io.DisplaySize.y, 1.0f));
    glm::mat4 model = e->modelMatrix();

    const bool          moveOnly = e->kind == EntityKind::PointLight;
    ImGuizmo::OPERATION op = gizmoOp_ == GizmoOp::Translate || moveOnly ? ImGuizmo::TRANSLATE
                           : gizmoOp_ == GizmoOp::Rotate    ? ImGuizmo::ROTATE
                                                            : ImGuizmo::SCALE;
    ImGuizmo::MODE mode = (gizmoLocal_ || op == ImGuizmo::SCALE) ? ImGuizmo::LOCAL : ImGuizmo::WORLD;

    const float  snapValue = gizmoOp_ == GizmoOp::Translate ? snapMove_ : gizmoOp_ == GizmoOp::Rotate ? snapAngle_ : snapScale_;
    const float  snap[3]   = {snapValue, snapValue, snapValue};
    const bool   doSnap    = snapEnabled_ || io.KeyCtrl;

    if (ImGuizmo::Manipulate(glm::value_ptr(view), glm::value_ptr(proj), op, mode, glm::value_ptr(model), nullptr,
                             doSnap ? snap : nullptr)) {
        e->setFromMatrix(model);
        e->scale = glm::max(e->scale, glm::vec3(0.01f));
    }
}

void Editor::handleShortcuts() {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput || ImGuizmo::IsUsing()) return;
    if (ImGui::IsMouseDown(ImGuiMouseButton_Right)) return;  // don't fight with camera drags
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel)) return;

    if (io.KeyCtrl) {
        // Each of these returns: request() and save() may show a dialog or replace the scene.
        if (ImGui::IsKeyPressed(ImGuiKey_P, false)) return playing() ? stopPlaying() : startPlaying();
        if (ImGui::IsKeyPressed(ImGuiKey_N, false)) return request(FileAction::New);
        if (ImGui::IsKeyPressed(ImGuiKey_O, false)) return request(FileAction::Open);
        if (playing()) return;
        if (ImGui::IsKeyPressed(ImGuiKey_S, false)) save(io.KeyShift);
        else if (ImGui::IsKeyPressed(ImGuiKey_Z)) io.KeyShift ? history_.redo(scene_) : history_.undo(scene_);
        else if (ImGui::IsKeyPressed(ImGuiKey_Y)) history_.redo(scene_);
        else if (ImGui::IsKeyPressed(ImGuiKey_D, false)) scene_.duplicate(scene_.selected);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F, false)) focusSelected();
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) scene_.selected = -1;
    if (playing()) return;  // the other keys belong to the game

    if (ImGui::IsKeyPressed(ImGuiKey_W, false)) gizmoOp_ = GizmoOp::Translate;
    if (ImGui::IsKeyPressed(ImGuiKey_E, false)) gizmoOp_ = GizmoOp::Rotate;
    if (ImGui::IsKeyPressed(ImGuiKey_R, false)) gizmoOp_ = GizmoOp::Scale;
    if (ImGui::IsKeyPressed(ImGuiKey_L, false)) gizmoLocal_ = !gizmoLocal_;
    if (ImGui::IsKeyPressed(ImGuiKey_Delete, false)) scene_.remove(scene_.selected);
}

void Editor::handleViewportInput() {
    const ImGuiIO& io = ImGui::GetIO();
    if (io.WantCaptureMouse) return;  // mouse is over (or captured by) a UI panel
    // Also ignore events without a valid position, such as a click arriving as the pointer leaves the window.
    const bool dragging = ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f) || ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f);
    const bool inside   = io.MousePos.x >= viewportPos_.x && io.MousePos.x < viewportPos_.x + viewportSize_.x &&
                        io.MousePos.y >= viewportPos_.y && io.MousePos.y < viewportPos_.y + viewportSize_.y;
    if (!inside && !dragging) return;

    if (io.MouseWheel != 0.0f) camera_.zoom(io.MouseWheel);

    const bool rightDrag = ImGui::IsMouseDragging(ImGuiMouseButton_Right, 0.0f);
    const bool panning   = ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f) || (rightDrag && io.KeyShift);
    if (panning) {
        camera_.pan(io.MouseDelta.x, io.MouseDelta.y, io.DisplaySize.y);
    } else if (rightDrag) {
        camera_.orbit(io.MouseDelta.x, io.MouseDelta.y);
    }

    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !ImGuizmo::IsOver() && !ImGuizmo::IsUsing()) {
        scene_.selected = pick({io.MousePos.x, io.MousePos.y});
    }
}

int Editor::pick(const glm::vec2& mousePos) const {
    const ImGuiIO& io  = ImGui::GetIO();
    const Ray      ray = camera_.screenRay(mousePos, {io.DisplaySize.x, io.DisplaySize.y});

    // Light icons are drawn on top of everything, so they come first.
    if (!playing()) {
        for (int i = static_cast<int>(scene_.entities.size()) - 1; i >= 0; --i) {
            glm::vec2 p;
            if (scene_.entities[i].kind == EntityKind::PointLight && projectToScreen(scene_.entities[i].position, p) &&
                glm::distance(p, mousePos) <= ui::px(kLightIconRadius)) {
                return i;
            }
        }
    }

    int   best  = -1;
    float bestT = std::numeric_limits<float>::max();
    for (int i = 0; i < static_cast<int>(scene_.entities.size()); ++i) {
        const Entity& e = scene_.entities[i];
        if (e.kind != EntityKind::Mesh) continue;
        // Test in object space: the ray parameter t is preserved by the (affine) inverse transform.
        const glm::mat4 inv = glm::inverse(e.modelMatrix());
        const glm::vec3 o   = glm::vec3(inv * glm::vec4(ray.origin, 1.0f));
        const glm::vec3 d   = glm::vec3(inv * glm::vec4(ray.direction, 0.0f));

        const MeshData& mesh = e.mesh();
        for (size_t k = 0; k + 2 < mesh.indices.size(); k += 3) {
            float t = intersectTriangle(o, d, mesh.vertices[mesh.indices[k]].position,
                                        mesh.vertices[mesh.indices[k + 1]].position,
                                        mesh.vertices[mesh.indices[k + 2]].position);
            if (t > 0.0f && t < bestT) {
                bestT = t;
                best  = i;
            }
        }
    }
    return best;
}

// A spot on the ground near the camera's focus point: the first free one in a spiral of grid cells,
// so new objects don't overlap existing ones. `radius` is the new object's footprint.
glm::vec3 Editor::freeSpot(float radius) const {
    const glm::vec2 c = glm::round(glm::vec2(camera_.target.x, camera_.target.z));
    auto isFree = [&](const glm::vec2& p) {
        for (const Entity& e : scene_.entities) {
            // Lights take no room, and things are meant to be placed on top of static planes.
            if (e.kind != EntityKind::Mesh) continue;
            if (e.meshId < 0 && e.type == PrimitiveType::Plane && e.body == BodyType::Static) continue;
            const float minDist = radius + 0.72f * std::max(e.scale.x, e.scale.z) + 0.2f;
            if (glm::distance(glm::vec2(e.position.x, e.position.z), p) < minDist) return false;
        }
        return true;
    };
    for (int ring = 0; ring < 12; ++ring) {
        for (int dx = -ring; dx <= ring; ++dx) {
            for (int dz = -ring; dz <= ring; ++dz) {
                if (std::max(std::abs(dx), std::abs(dz)) != ring) continue;  // only the ring's border
                const glm::vec2 p = c + glm::vec2(dx, dz) * 1.5f;
                if (isFree(p)) return {p.x, 0.0f, p.y};
            }
        }
    }
    return {c.x, 0.0f, c.y};
}

void Editor::addPrimitive(PrimitiveType type) {
    const bool plane = type == PrimitiveType::Plane;
    scene_.add(type, freeSpot(plane ? 2.9f : 0.92f) + glm::vec3(0.0f, plane ? 0.001f : 0.5f, 0.0f));
}

void Editor::addLight() { scene_.addLight({camera_.target.x, 2.5f, camera_.target.z}); }

void Editor::addPlayer() { scene_.addPlayer(freeSpot(0.6f) + glm::vec3(0.0f, 0.5f, 0.0f)); }

void Editor::focusSelected() {
    if (const Entity* e = scene_.selectedEntity()) {
        camera_.focus(e->position, std::max({e->scale.x, e->scale.y, e->scale.z}) * 0.75f);
    }
}
