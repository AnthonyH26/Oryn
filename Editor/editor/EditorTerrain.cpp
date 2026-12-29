// Terrains in the editor: their size and materials, whole landscapes, and brushes that shape and paint the ground.
#include "editor/Editor.h"

#include "assets/Files.h"
#include "assets/Image.h"
#include "core/FileDialog.h"
#include "core/Window.h"
#include "editor/Theme.h"
#include "render/MeshLibrary.h"

#include <imgui.h>
#include <ImGuizmo.h>
#include <misc/cpp/imgui_stdlib.h>

#include <algorithm>
#include <chrono>
#include <cmath>

namespace {

constexpr float kStrokeSeconds = 1.0f / 40.0f;  // while the button is held, the brush works this often

bool drag(const char* label, float* value, float step, float min, float max, const char* format, const char* tip = nullptr) {
    ui::propertyLabel(label);
    ImGui::PushID(label);
    const bool changed = ImGui::DragFloat("##value", value, step, min, max, format, ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    if (tip) ImGui::SetItemTooltip("%s", tip);
    return changed;
}

void range(const char* label, float* from, float* to, float step, float min, float max, const char* format, const char* tip) {
    ui::propertyLabel(label);
    ImGui::PushID(label);
    ImGui::DragFloatRange2("##value", from, to, step, min, max, format, nullptr, ImGuiSliderFlags_AlwaysClamp);
    ImGui::PopID();
    ImGui::SetItemTooltip("%s", tip);
}

}  // namespace

void Editor::addTerrain() {
    // Existing things stay on the ground.
    scene_.addTerrain({0.0f, 0.0f, 0.0f});
}

void Editor::chooseGroundLayer(const char* label, const Terrain& land, int& layer) {
    layer = std::clamp(layer, 0, static_cast<int>(land.layers.size()) - 1);
    ui::propertyLabel(label);
    ImGui::PushID(label);
    if (ImGui::BeginCombo("##layer", land.layers[static_cast<size_t>(layer)].name.c_str())) {
        for (int i = 0; i < static_cast<int>(land.layers.size()); ++i) {
            ImGui::PushID(i);
            const glm::vec3& c = land.layers[static_cast<size_t>(i)].color;
            ImGui::ColorButton("##color", ImVec4(c.r, c.g, c.b, 1.0f), ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder, ImVec2(ImGui::GetTextLineHeight(), ImGui::GetTextLineHeight()));
            ImGui::SameLine();
            if (ImGui::Selectable(land.layers[static_cast<size_t>(i)].name.c_str(), i == layer)) layer = i;
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
    ImGui::PopID();
}

void Editor::drawTerrain(entt::entity e) {
    Terrain& land = *scene_.find<Terrain>(e);
    if (terrainOf_ != scene_.id(e)) terrainOf_ = scene_.id(e), terrainTool_ = TerrainTool::None;

    // ---- Brushes ----
    struct Item {
        TerrainTool tool;
        const char *name, *tip;
    };
    static const Item kTools[] = {{TerrainTool::Raise, "Raise", "Hold the left button in the view to raise the ground, with Shift to lower it"},
                                  {TerrainTool::Smooth, "Smooth", "Evens out what is rough"},
                                  {TerrainTool::Flatten, "Flatten", "Makes it as high as where the stroke begins, or as high as given below"},
                                  {TerrainTool::Roughen, "Roughen", "Adds bumps, with Shift hollows"},
                                  {TerrainTool::Paint, "Paint", "Covers it with a material; with Shift, with the first one"}};
    const float gap = ui::px(6), width = std::floor((ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f);
    int         n   = 0;
    for (const Item& t : kTools) {
        if (n++ % 3) ImGui::SameLine(0.0f, gap);
        const bool on = terrainTool_ == t.tool;
        if (on) ImGui::PushStyleColor(ImGuiCol_Button, ui::color::kAccent), ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui::color::kAccent), ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kOnAccent);
        if (ImGui::Button(t.name, ImVec2(width, 0))) terrainTool_ = on ? TerrainTool::None : t.tool;
        if (on) ImGui::PopStyleColor(3);
        ImGui::SetItemTooltip("%s", t.tip);
    }
    if (terrainTool_ != TerrainTool::None) {
        drag("Radius", &brush_.radius, std::max(brush_.radius * 0.01f, 0.02f), 0.5f, 500.0f, "%.1f m", "Ctrl and the mouse wheel change it, too");
        drag("Soft edge", &brush_.falloff, 0.005f, 0.0f, 1.0f, "%.2f", "The part of the radius over which it fades out");
        drag("Strength", &brushStrength_, 0.005f, 0.01f, 1.0f, "%.2f");
        if (terrainTool_ == TerrainTool::Paint) chooseGroundLayer("Material", land, brush_.layer);
        if (terrainTool_ == TerrainTool::Roughen) drag("Bump size", &brush_.grain, 0.05f, 0.5f, 200.0f, "%.1f m");
        if (terrainTool_ == TerrainTool::Flatten) {
            ui::propertyLabel("Own height");
            ImGui::Checkbox("##own", &flattenGiven_);
            if (flattenGiven_) drag("Height", &flattenHeight_, 0.02f, -10000.0f, 10000.0f, "%.2f m", "In the world");
        }
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("Hold the left mouse button in the view. Esc puts the brush away.");
        ImGui::PopTextWrapPos();
    }

    // ---- Materials ----
    ImGui::SeparatorText("Materials");
    int removed = -1;
    for (size_t i = 0; i < land.layers.size(); ++i) {
        TerrainLayer& l = land.layers[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::ColorEdit3("##color", &l.color.x, ImGuiColorEditFlags_NoInputs);
        ImGui::SetItemTooltip("Is multiplied with the texture");
        ImGui::SameLine();
        if (ImGui::TreeNodeEx("##layer", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", l.name.empty() ? "(unnamed)" : l.name.c_str())) {
            ImGui::Unindent();
            ui::propertyLabel("Name");
            const std::string before = l.name;
            if (ImGui::InputText("##name", &l.name)) for (TerrainPlant& p : land.plants) if (!before.empty() && p.layer == before) p.layer = l.name;
            Surface s;  // the texture chooser is made for materials
            s.color = l.color, s.roughness = l.roughness, s.metallic = l.metallic;
            s.colorMap = l.colorMap, s.normalMap = l.normalMap, s.metallicRoughnessMap = l.metallicRoughnessMap;
            drawTextureSlot(s, TextureSlot::Color, "Texture");
            drawTextureSlot(s, TextureSlot::Normal, "Normal map");
            drawTextureSlot(s, TextureSlot::MetallicRoughness, "Metal/rough");
            l.color = s.color, l.roughness = s.roughness, l.metallic = s.metallic;
            l.colorMap = s.colorMap, l.normalMap = s.normalMap, l.metallicRoughnessMap = s.metallicRoughnessMap;
            drag("Size", &l.size, 0.02f, 0.05f, 1000.0f, "%.2f m", "After so many metres, the textures repeat");
            drag("Roughness", &l.roughness, 0.005f, 0.0f, 1.0f, "%.2f");
            drag("Metallic", &l.metallic, 0.005f, 0.0f, 1.0f, "%.2f");
            drag("Variation", &l.variation, 0.005f, 0.0f, 1.0f, "%.2f", "How much brighter and darker some places are, so that it doesn't look the same everywhere");
            if (land.layers.size() > 1 && ImGui::Button("Remove material", ImVec2(-FLT_MIN, 0))) removed = static_cast<int>(i);
            ImGui::Indent();
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (removed >= 0) {
        land.layers.erase(land.layers.begin() + removed);
        terrain::removeLayer(land.ground, removed);
    }
    if (land.layers.size() < TerrainData::kLayers && ImGui::Button("Add material", ImVec2(-FLT_MIN, 0))) {
        TerrainLayer l;
        l.name = "Material " + std::to_string(land.layers.size() + 1);
        land.layers.push_back(std::move(l));
    }

    const auto attempt = [&](const auto& f) {
        try {
            f();
        } catch (const std::exception& x) {
            notify(x.what(), true);
        }
    };

    drawPlants(land);

    // ---- All of it at once ----
    ImGui::SeparatorText("Whole terrain");
    if (ImGui::TreeNodeEx("Cover by slope and height", ImGuiTreeNodeFlags_SpanAvailWidth)) {
        ImGui::Unindent();
        chooseGroundLayer("Material", land, cover_.layer);
        range("Slope", &cover_.minSlope, &cover_.maxSlope, 0.2f, 0.0f, 90.0f, "%.0f°", "0: level, 90: a wall");
        ui::propertyLabel("By height");
        ImGui::Checkbox("##byHeight", &coverByHeight_);
        if (coverByHeight_) range("Height", &coverHeights_.x, &coverHeights_.y, 0.1f, -10000.0f, 10000.0f, "%.1f m", "In the world");
        drag("Patches", &cover_.patches, 0.005f, 0.0f, 1.0f, "%.2f", "Covers only this part of it, in irregular patches");
        if (ImGui::Button("Cover", ImVec2(-FLT_MIN, 0))) {
            const WorldTransform at   = scene_.world(e);
            terrain::Rule        rule = cover_;
            if (coverByHeight_) rule.minHeight = (coverHeights_.x - at.position.y) / at.scale.y, rule.maxHeight = (coverHeights_.y - at.position.y) / at.scale.y;
            attempt([&] { land.ground = terrain::paint(land.ground, rule); });
            ++cover_.seed;
        }
        ImGui::SetItemTooltip("For example rock on steep slopes, or snow above 100 m. Can be undone");
        ImGui::Indent();
        ImGui::TreePop();
    }
    if (ImGui::TreeNodeEx("Make a landscape", ImGuiTreeNodeFlags_SpanAvailWidth)) {
        ImGui::Unindent();
        drag("Height", &landscape_.height, 0.2f, 0.0f, 2000.0f, "%.0f m", "From the lowest to the highest places, about");
        drag("Hills", &landscape_.hills, 1.0f, 5.0f, 10000.0f, "%.0f m", "From one to the next");
        drag("Roughness", &landscape_.roughness, 0.005f, 0.0f, 1.0f, "%.2f");
        drag("Ridges", &landscape_.ridges, 0.005f, 0.0f, 1.0f, "%.2f", "0: round hills, 1: mountains with sharp crests");
        drag("Erosion", &landscape_.erosion, 0.005f, 0.0f, 1.0f, "%.2f", "How long rain has washed valleys into it");
        drag("Flat middle", &landscape_.flat, 0.2f, 0.0f, 5000.0f, "%.0f m", "So far from the middle, it stays flat to build on");
        ui::propertyLabel("Seed");
        int seed = static_cast<int>(landscape_.seed);
        if (ImGui::InputInt("##seed", &seed)) landscape_.seed = static_cast<uint32_t>(std::max(seed, 0));
        ImGui::SetItemTooltip("Another number gives another landscape");
        if (ImGui::Button("Make", ImVec2(-FLT_MIN, 0))) attempt([&] { land.ground = terrain::landscape(land.ground, landscape_); });
        ImGui::SetItemTooltip("Replaces all heights, but not the materials. Can be undone");
        if (ImGui::Button("Heights from a picture...", ImVec2(-FLT_MIN, 0))) {
            const std::string file = FileDialog::open(window_.handle(), FileDialog::Type::Heights);
            if (!file.empty()) attempt([&] {
                const Greyscale g = loadGreyscale(file);
                land.ground       = terrain::fromPicture(land.ground, g.values, g.width, g.height, 0.0f, landscape_.height);
            });
        }
        ImGui::SetItemTooltip("Black becomes 0 m, and white the height above. Best with 16 bits: PNG, or .r16 and .raw from other programs");
        ImGui::Indent();
        ImGui::TreePop();
    }
    if (ImGui::TreeNodeEx("Size", ImGuiTreeNodeFlags_SpanAvailWidth)) {
        ImGui::Unindent();
        if (sizeOf_ != terrainOf_ || sizeForm_ != land.ground->form) sizeOf_ = terrainOf_, sizeForm_ = land.ground->form, sizeTiles_ = land.ground->tiles, sizeSpacing_ = land.ground->spacing;
        ui::propertyLabel("Tiles");
        ImGui::DragInt("##tiles", &sizeTiles_, 0.05f, 1, TerrainData::kMostTiles, "%d", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Along each side; one has 64 heights along its side");
        drag("Spacing", &sizeSpacing_, 0.005f, 0.05f, 50.0f, "%.2f m", "From one height to the next: smaller is finer");
        const float side = static_cast<float>(sizeTiles_ * TerrainData::kTile - 1) * sizeSpacing_;
        ui::propertyLabel("Together");
        ImGui::AlignTextToFramePadding();
        ImGui::Text("%.0f x %.0f m", side, side);
        ImGui::BeginDisabled(sizeTiles_ == land.ground->tiles && sizeSpacing_ == land.ground->spacing);
        if (ImGui::Button("Change size", ImVec2(-FLT_MIN, 0))) attempt([&] { land.ground = terrain::resized(land.ground, sizeTiles_, sizeSpacing_); });
        ImGui::SetItemTooltip("The landscape around the middle stays as it is");
        ImGui::EndDisabled();
        ImGui::Indent();
        ImGui::TreePop();
    }
}

void Editor::drawPlants(Terrain& land) {
    static const char* const kKinds[] = {"Grass", "Tree", "Conifer", "Bush", "Rock", "Own model"};
    using Kind = TerrainPlant::Kind;
    ImGui::SeparatorText("Plants");
    int removed = -1;
    for (size_t i = 0; i < land.plants.size(); ++i) {
        TerrainPlant& p = land.plants[i];
        ImGui::PushID(static_cast<int>(i) + 1000);
        ImGui::ColorEdit3("##color", &p.color.x, ImGuiColorEditFlags_NoInputs);
        if (p.kind == Kind::Model) ImGui::SetItemTooltip("Is multiplied with the colours of the model");
        ImGui::SameLine();
        if (ImGui::TreeNodeEx("##plant", ImGuiTreeNodeFlags_SpanAvailWidth, "%s", p.name.empty() ? "(unnamed)" : p.name.c_str())) {
            ImGui::Unindent();
            ui::propertyLabel("Name");
            ImGui::InputText("##name", &p.name);
            ui::propertyLabel("Kind");
            int kind = static_cast<int>(p.kind);
            if (ImGui::Combo("##kind", &kind, kKinds, static_cast<int>(Kind::Count)) && kind != static_cast<int>(p.kind)) p.setKind(static_cast<Kind>(kind));
            if (p.kind == Kind::Model) {
                ui::propertyLabel("Model");
                if (ImGui::Button(p.modelPath.empty() ? "Choose..." : files::fileName(p.modelPath).c_str(), ImVec2(-FLT_MIN, 0))) {
                    const std::string file = FileDialog::open(window_.handle(), FileDialog::Type::Model);
                    if (!file.empty()) {
                        std::string error;
                        const int   id = MeshLibrary::load(file, error);
                        if (id >= 0) p.modelPath = file, p.modelId = id;
                        else notify(error, true);
                    }
                }
                if (!p.modelPath.empty()) ImGui::SetItemTooltip("%s", p.modelPath.c_str());
            }
            ui::propertyLabel("Grows on");
            if (ImGui::BeginCombo("##on", p.layer.empty() ? "All materials" : p.layer.c_str())) {
                if (ImGui::Selectable("All materials", p.layer.empty())) p.layer.clear();
                for (const TerrainLayer& l : land.layers) if (!l.name.empty() && ImGui::Selectable(l.name.c_str(), p.layer == l.name)) p.layer = l.name;
                ImGui::EndCombo();
            }
            ImGui::SetItemTooltip("Painting the ground with a material makes them grow or vanish there");
            drag("Amount", &p.amount, std::max(p.amount * 0.01f, 0.005f), 0.0f, p.kind == Kind::Grass ? 10000.0f : 100.0f, p.amount < 10.0f ? "%.2f" : "%.0f", "So many on 100 m²");
            drag("Height", &p.height, std::max(p.height * 0.01f, 0.005f), p.kind == Kind::Model ? 0.0f : 0.02f, 200.0f, p.kind == Kind::Model && p.height == 0.0f ? "As the model" : "%.2f m");
            drag("Variation", &p.variation, 0.005f, 0.0f, 0.95f, "%.2f", "How much their heights differ");
            if (p.kind == Kind::Grass) {
                ui::propertyLabel("Tips");
                ImGui::ColorEdit3("##tips", &p.tipColor.x, ImGuiColorEditFlags_NoInputs);
            }
            drag("Steepest", &p.maxSlope, 0.2f, 0.0f, 90.0f, "%.0f°", "On steeper ground there are none");
            drag("Patches", &p.patches, 0.005f, 0.0f, 1.0f, "%.2f", "They grow only on this part of the ground, in irregular patches");
            drag("Wind", &p.wind, 0.01f, 0.0f, 10.0f, "%.2f", "How much the wind moves them. How strong it is, is in the settings of the scene");
            drag("Seen up to", &p.distance, std::max(p.distance * 0.01f, 0.1f), 1.0f, 10000.0f, "%.0f m", "Less is faster. Low quality halves it");
            if (p.kind != Kind::Grass) drag("Solid", &p.trunk, 0.005f, 0.0f, 50.0f, p.trunk > 0.0f ? "%.2f m" : "No", "The radius that nobody can walk through; 0 = none");
            ui::propertyLabel("Seed");
            int seed = static_cast<int>(p.seed);
            if (ImGui::InputInt("##seed", &seed)) p.seed = static_cast<uint32_t>(std::max(seed, 0));
            ImGui::SetItemTooltip("Another number puts them at other places");
            if (ImGui::Button("Remove plant", ImVec2(-FLT_MIN, 0))) removed = static_cast<int>(i);
            ImGui::Indent();
            ImGui::TreePop();
        }
        ImGui::PopID();
    }
    if (removed >= 0) land.plants.erase(land.plants.begin() + removed);
    if (land.plants.size() < Terrain::kMostPlants) {
        if (ImGui::Button("Add plants...", ImVec2(-FLT_MIN, 0))) ImGui::OpenPopup("##addPlants");
        ImGui::SetItemTooltip("Grass, trees and the like, all over the ground or on one of its materials");
        if (ImGui::BeginPopup("##addPlants")) {
            for (int k = 0; k < static_cast<int>(Kind::Count); ++k) if (ImGui::Selectable(kKinds[k])) {
                TerrainPlant p;
                p.setKind(static_cast<Kind>(k));
                if (std::any_of(land.layers.begin(), land.layers.end(), [](const TerrainLayer& l) { return l.name == "Grass"; }) && k != static_cast<int>(Kind::Rock)) p.layer = "Grass";
                const std::string name = p.name;
                for (int n = 2; std::any_of(land.plants.begin(), land.plants.end(), [&](const TerrainPlant& o) { return o.name == p.name; }); ++n) p.name = name + " " + std::to_string(n);
                land.plants.push_back(std::move(p));
            }
            ImGui::EndPopup();
        }
    }
}

bool Editor::terrainBrush() const {
    return terrainTool_ != TerrainTool::None && !playing() && !lookThrough_ && scene_.selected != entt::null && terrainOf_ == scene_.id(scene_.selected) && scene_.has<Terrain>(scene_.selected) &&
           !scene_.locked(scene_.selected);
}

void Editor::shapeTerrain(bool over) {
    brushAt_.reset();
    const ImGuiIO& io = ImGui::GetIO();
    if (!terrainBrush() || !ImGui::IsMouseDown(ImGuiMouseButton_Left)) stroke_ = false;
    if (!terrainBrush() || (!over && !stroke_)) return;
    Terrain&             land = *scene_.find<Terrain>(scene_.selected);
    const WorldTransform at   = scene_.world(scene_.selected);
    const Ray            ray  = camera_.screenRay({io.MousePos.x, io.MousePos.y}, {io.DisplaySize.x, io.DisplaySize.y});
    const auto           hit  = land.raycast(at, ray.origin, ray.direction, 1e6f);
    if (hit) brushAt_ = ray.origin + ray.direction * *hit;
    if (over && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !io.KeyAlt && hit) {
        stroke_        = true;
        strokeSeconds_ = kStrokeSeconds;  // a click does something at once
        strokeFrom_    = *brushAt_;
        strokeHeight_  = flattenGiven_ ? flattenHeight_ : brushAt_->y;
    }
    if (!stroke_ || !hit) return;
    strokeSeconds_ += std::min(io.DeltaTime, 0.1f);
    if (strokeSeconds_ < kStrokeSeconds) return;

    const auto within = [&](const glm::vec3& p) { return glm::conjugate(at.rotation) * (p - at.position) / at.scale; };
    terrain::Brush b  = brush_;
    const float    s  = std::exchange(strokeSeconds_, 0.0f), sign = io.KeyShift ? -1.0f : 1.0f;
    const float    part = 1.0f - std::exp(-s * 12.0f * brushStrength_);  // of the way, for those that lead somewhere
    b.radius /= at.scale.x;
    switch (terrainTool_) {
        case TerrainTool::Raise: b.op = terrain::Op::Raise, b.strength = sign * s * brushStrength_ * std::max(brush_.radius, 2.0f) / at.scale.y; break;  // wide ones make high hills
        case TerrainTool::Smooth: b.op = terrain::Op::Smooth, b.strength = part; break;
        case TerrainTool::Flatten: b.op = terrain::Op::Flatten, b.strength = part; break;
        case TerrainTool::Roughen: b.op = terrain::Op::Roughen, b.strength = sign * s * brushStrength_ * brush_.grain * 0.5f / at.scale.y, b.grain /= at.scale.x; break;
        case TerrainTool::Paint: b.op = terrain::Op::Paint, b.strength = part, b.layer = io.KeyShift ? 0 : std::min(brush_.layer, static_cast<int>(land.layers.size()) - 1); break;
        case TerrainTool::None: return;
    }
    b.line = {within(strokeFrom_), within(*brushAt_)};
    if (glm::distance(glm::vec2(b.line[0].x, b.line[0].z), glm::vec2(b.line[1].x, b.line[1].z)) < b.radius * 0.05f) b.line.erase(b.line.begin());
    if (terrainTool_ == TerrainTool::Flatten) for (glm::vec3& p : b.line) p.y = (strokeHeight_ - at.position.y) / at.scale.y;
    strokeFrom_ = *brushAt_;
    land.ground = terrain::apply(land.ground, b);
}

void Editor::drawBrush(std::vector<DebugLine>& lines) const {
    if (!brushAt_ || !terrainBrush()) return;
    const Terrain&       land = *scene_.find<Terrain>(scene_.selected);
    const WorldTransform at   = scene_.world(scene_.selected);
    const auto ring = [&](float radius, uint32_t color) {
        constexpr int            kParts = 72;
        std::optional<glm::vec3> last;
        for (int i = 0; i <= kParts; ++i) {
            const float     a = static_cast<float>(i) / kParts * 6.2831853f;
            glm::vec3       p = *brushAt_ + glm::vec3(std::cos(a), 0.0f, std::sin(a)) * radius;
            const auto      h = land.heightAt(at, p);
            if (h) p.y = *h + 0.03f + radius * 0.002f;
            if (h && last) lines.push_back({*last, color, p, 1.5f});
            last = h ? std::optional(p) : std::nullopt;
        }
    };
    ring(brush_.radius, 0xffffffffu);
    if (brush_.falloff > 0.02f && brush_.falloff < 0.98f) ring(brush_.radius * (1.0f - brush_.falloff), 0x70ffffffu);
}
