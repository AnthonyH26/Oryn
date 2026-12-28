// The parts of the editor that deal with sound: the components, listening to files, and the mixer.
#include "editor/Editor.h"

#include "audio/SoundLibrary.h"
#include "core/FileDialog.h"
#include "core/Window.h"
#include "editor/Theme.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace {

void checkbox(const char* id, bool* value) {
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::Checkbox(id, value);
    ImGui::PopStyleVar();
}

// From -60 dB to 0.
void levelBar(float peak, float average) {
    const ImVec2 p = ImGui::GetCursorScreenPos(), size(ImGui::GetContentRegionAvail().x, ui::px(10));
    auto         x = [&](float v) { return p.x + size.x * std::clamp(toDecibels(v) / 60.0f + 1.0f, 0.0f, 1.0f); };
    ImDrawList*  dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + size.x, p.y + size.y), ui::color::kFrame, ui::px(3));
    if (x(average) > p.x + 1.0f) dl->AddRectFilled(p, ImVec2(x(average), p.y + size.y), ui::color::kAxis[1], ui::px(3));
    if (peak > 0.001f) dl->AddRectFilled(ImVec2(x(peak) - ui::px(2), p.y), ImVec2(x(peak), p.y + size.y), peak > 0.95f ? ui::color::kDanger : ui::color::kText);
    ImGui::Dummy(size);
}

}  // namespace

// Plays a file for the user, or stops it if it is playing already.
void Editor::listen(const std::string& path, float volume, float pitch) {
    const bool same = listenVoice_ && listenPath_ == path;
    if (listenVoice_) preview_.stop(listenVoice_, 0.05f);
    listenVoice_ = 0;
    if (same || path.empty()) return;
    std::string error;
    const int   id = SoundLibrary::load(path, error);
    if (id < 0) return notify("Could not play " + files::fileName(path) + ": " + error, true);
    AudioMixer::Control& control = listenControl_;
    control = {};
    control.left = control.right = volume;
    control.pitch = pitch;
    listenVoice_  = preview_.play(SoundLibrary::get(id).data, control);
    listenPath_   = path;
}

std::string Editor::soundOutput() const {
    if (output_.state() == AudioOutput::State::Failed) return "none was found";
    if (output_.state() != AudioOutput::State::On) return "closed, as there is nothing to hear";
    return output_.device() + (output_.muted() ? " (muted by the user)" : "");
}

void Editor::updateSound() {
    if (runtime_) runtime_->audio().setRunning(!paused_ && !window_.isMinimized());
    if (listenVoice_) {
        std::vector<AudioMixer::Playing> voices{{listenVoice_, listenControl_}};
        preview_.update(voices);
        if (voices[0].ended || output_.state() == AudioOutput::State::Failed) {
            if (!voices[0].ended) notify("There is no sound output", true);
            listenVoice_ = 0;
        }
    }
    output_.update();
}

bool Editor::addSoundFile(const std::string& path, const glm::vec3* position) {
    std::string error;
    const int   id = path.empty() ? -1 : SoundLibrary::load(path, error);
    if (!error.empty()) {
        notify("Could not use " + files::fileName(path) + ": " + error, true);
        return false;
    }
    const Camera& view = editorCamera();
    scene_.addSound(id < 0 ? "" : SoundLibrary::get(id).path, id, position ? *position + glm::vec3(0.0f, 0.5f, 0.0f) : glm::vec3(view.target.x, 1.0f, view.target.z));
    if (id >= 0) {
        // Long ones are usually music.
        AudioSource& s = *scene_.find<AudioSource>(scene_.selected);
        if (SoundLibrary::get(id).data->streamed()) {
            s.loop    = true;
            s.spatial = position != nullptr;
            if (!position) s.group = "Music";
        }
        notify("Added " + files::fileName(path));
    }
    return true;
}

bool Editor::useSound(entt::entity e, const std::string& path) {
    std::string error;
    const int   id = SoundLibrary::load(path, error);
    if (id < 0) {
        notify("Could not use " + files::fileName(path) + ": " + error, true);
        return false;
    }
    AudioSource& s = scene_.registry().get_or_emplace<AudioSource>(e);
    s.path         = SoundLibrary::get(id).path;
    s.soundId      = id;
    notify(scene_.name(e) + " now plays " + files::fileName(path));
    return true;
}

void Editor::drawSound(entt::entity e) {
    AudioSource& s      = *scene_.find<AudioSource>(e);
    const float  height = ImGui::GetFrameHeight(), gap = ui::px(4);
    const bool   used   = !s.path.empty();

    ui::propertyLabel("File");
    const std::string file = (used ? files::fileName(s.path) : std::string("Choose...")) + "###soundFile";
    if (used && s.soundId < 0) ImGui::PushStyleColor(ImGuiCol_Text, ui::color::kDanger);
    if (ImGui::Button(file.c_str(), ImVec2(ImGui::GetContentRegionAvail().x - (used ? height + gap : 0.0f), 0))) ImGui::OpenPopup("sounds");
    if (used && s.soundId < 0) ImGui::PopStyleColor();
    ImGui::SetItemTooltip(used ? "%s%s" : "Click to choose a sound, or drop one here", used && s.soundId < 0 ? "Missing: " : "", s.path.c_str());
    std::string chosen;
    if (ImGui::BeginDragDropTarget()) {
        if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload("ASSET_PATH")) {
            chosen = static_cast<const char*>(payload->Data);
            if (!isSoundFile(chosen)) {
                notify("This is not a sound", true);
                chosen.clear();
            }
        }
        ImGui::EndDragDropTarget();
    }
    if (ImGui::BeginPopup("sounds")) {
        if (ImGui::Selectable("Browse...")) chosen = FileDialog::open(window_.handle(), FileDialog::Type::Sound);
        ImGui::Separator();
        if (ImGui::BeginChild("##list", ImVec2(ui::px(280), ui::px(200)))) {
            for (const AssetInfo& a : assets_->assets()) {
                if (a.type != AssetType::Sound) continue;
                if (ImGui::Selectable(a.name.c_str(), a.path == s.path)) {
                    chosen = a.path;
                    ImGui::CloseCurrentPopup();
                }
            }
        }
        ImGui::EndChild();
        ImGui::EndPopup();
    }
    if (used) {
        ImGui::SameLine(0.0f, gap);
        const bool playing = listenVoice_ && listenPath_ == s.path;
        if (ui::iconButton("##listen", playing ? ui::Icon::Stop : ui::Icon::Play, nullptr, ImVec2(height, height), playing)) listen(s.path, std::min(s.volume, 1.0f), s.pitch);
        ImGui::SetItemTooltip(playing ? "Stop" : "Listen");
    }
    if (!chosen.empty()) useSound(e, chosen);

    ui::propertyLabel("Plays");
    int start = static_cast<int>(s.start);
    if (ImGui::Combo("##start", &start, "From the start\0On collision\0When entered\0With an animation event\0From game code\0")) s.start = static_cast<AudioSource::Start>(start);
    ImGui::SetItemTooltip("On collision: when something hits this object, louder if harder.\nWhen entered: when something enters its trigger area.\nThe object may also be the parent of this one.");
    if (s.start == AudioSource::Start::Animation) {
        ui::propertyLabel("Event");
        ImGui::InputTextWithHint("##event", "Any", &s.event);
        ImGui::SetItemTooltip("Name of an event in View > Animation, such as step");
    }
    ui::propertyLabel("Loop");
    checkbox("##loop", &s.loop);
    ui::propertyLabel("Volume");
    ImGui::SliderFloat("##volume", &s.volume, 0.0f, 2.0f, "%.2f");
    ui::propertyLabel("Pitch");
    ImGui::SliderFloat("##pitch", &s.pitch, 0.25f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
    ImGui::SetItemTooltip("Also the speed: 2 is an octave higher and twice as fast");
    ui::propertyLabel("Group");
    if (ImGui::BeginCombo("##group", s.group.c_str())) {
        for (const AudioGroup& g : scene_.environment.audio.groups) if (ImGui::Selectable(g.name.c_str(), g.name == s.group)) s.group = g.name;
        ImGui::Separator();
        if (ImGui::Selectable("Edit groups...")) showMixer_ = true;
        ImGui::EndCombo();
    }
    ui::propertyLabel("In the world");
    checkbox("##spatial", &s.spatial);
    ImGui::SetItemTooltip("Comes from here and fades with the distance. Otherwise it is heard everywhere, such as music");
    if (s.spatial) {
        ui::propertyLabel("Full until");
        ImGui::DragFloat("##full", &s.fullDistance, 0.05f, 0.01f, 10000.0f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("Up to this distance it has its full volume");
        ui::propertyLabel("Range");
        ImGui::DragFloat("##range", &s.range, 0.1f, 0.1f, 100000.0f, "%.1f m", ImGuiSliderFlags_AlwaysClamp);
        ImGui::SetItemTooltip("From this distance on it cannot be heard");
    }
}

// The ranges of the selected sound, as circles.
void Editor::drawSoundRange(const AudioSource& source, const glm::vec3& at) {
    if (!source.spatial) return;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();
    for (const float radius : {source.fullDistance, source.range}) {
        constexpr int kPoints = 64;
        for (int axis = 0; axis < (radius == source.range ? 3 : 1); ++axis) {
            glm::vec2 last(0.0f);
            bool      known = false;
            for (int i = 0; i <= kPoints; ++i) {
                const float a = 6.2831853f * static_cast<float>(i) / kPoints, c = std::cos(a) * radius, d = std::sin(a) * radius;
                glm::vec2   p;
                const bool  seen = projectToScreen(at + (axis == 0 ? glm::vec3(c, 0, d) : axis == 1 ? glm::vec3(c, d, 0) : glm::vec3(0, c, d)), p);
                if (seen && known) dl->AddLine(ImVec2(last.x, last.y), ImVec2(p.x, p.y), axis == 0 ? ui::color::kAccent : IM_COL32(245, 158, 56, 90), ui::px(1.5f));
                last  = p;
                known = seen;
            }
        }
    }
}

// Volumes, and what is playing.
void Editor::drawMixer() {
    if (!showMixer_) return;
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(40), viewportPos_.y + ui::px(70)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(400), ui::px(600)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Sound Mixer", &showMixer_, ImGuiWindowFlags_NoDocking)) return ImGui::End();

    AudioSettings& audio = scene_.environment.audio;
    ui::sectionHeader("Volume");
    ImGui::BeginDisabled(playing());
    const float square = ImGui::GetFrameHeight(), gap = ui::px(6);
    ui::propertyLabel("Everything");
    ImGui::SliderFloat("##master", &audio.volume, 0.0f, 2.0f, "%.2f");
    int remove = -1;
    for (size_t i = 0; i < audio.groups.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ui::propertyLabel(audio.groups[i].name.c_str());
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - square - gap);
        ImGui::SliderFloat("##volume", &audio.groups[i].volume, 0.0f, 2.0f, "%.2f");
        ImGui::SameLine(0.0f, gap);
        if (ui::iconButton("##remove", ui::Icon::Trash, nullptr, ImVec2(square, square), false, ui::color::kTextDim)) remove = static_cast<int>(i);
        ImGui::SetItemTooltip("Remove the group. Its sounds then play at their own volume");
        ImGui::PopID();
    }
    if (remove >= 0) audio.groups.erase(audio.groups.begin() + remove);
    ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ui::px(90) - gap);
    const bool enter  = ImGui::InputTextWithHint("##newGroup", "New group, such as Ambience", &newGroup_, ImGuiInputTextFlags_EnterReturnsTrue);
    const bool usable = !newGroup_.empty() && newGroup_ != "Master" && std::none_of(audio.groups.begin(), audio.groups.end(), [&](const AudioGroup& g) { return g.name == newGroup_; });
    ImGui::SameLine(0.0f, gap);
    ImGui::BeginDisabled(!usable);
    if ((ImGui::Button("Add", ImVec2(ui::px(90), 0)) || enter) && usable) {
        audio.groups.push_back({newGroup_});
        newGroup_.clear();
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("These volumes belong to the scene.");
    ImGui::PopTextWrapPos();

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    ui::sectionHeader("Output");
    bool muted = output_.muted();
    ui::propertyLabel("Mute");
    checkbox("##mute", &muted);
    ImGui::SetItemTooltip("Only for you and until the editor is closed");
    output_.setMuted(muted);
    const AudioMixer::Level level = playing() ? runtime_->audio().mixer().recent() : preview_.recent();
    ui::propertyLabel("Level");
    levelBar(level.peak, level.average);
    const AudioOutput::State state = output_.state();
    ImGui::TextDisabled("%s", state == AudioOutput::State::On ? output_.device().c_str() : state == AudioOutput::State::Failed ? "No sound output was found" : "Opens when there is something to hear");

    ImGui::Dummy(ImVec2(0, ui::px(4)));
    const std::vector<GameAudio::Heard> heard = playing() ? runtime_->audio().heard() : std::vector<GameAudio::Heard>{};
    ui::sectionHeader("Playing", heard.empty() ? nullptr : std::to_string(heard.size()).c_str());
    if (heard.empty()) ImGui::TextDisabled("%s", playing() ? "Nothing at the moment." : "Play the game to see what can be heard.");
    else if (ImGui::BeginTable("##playing", 4, ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp, ImVec2(0, std::max(ImGui::GetContentRegionAvail().y, ui::px(130))))) {
        ImGui::TableSetupColumn("Sound", 0, 3.0f);
        ImGui::TableSetupColumn("Volume", 0, 1.2f);
        ImGui::TableSetupColumn("Distance", 0, 1.3f);
        ImGui::TableSetupColumn("Time", 0, 1.6f);
        ImGui::TableHeadersRow();
        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(heard.size()));
        while (clipper.Step()) for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i) {
            const GameAudio::Heard& h = heard[static_cast<size_t>(i)];
            const entt::entity      e = h.entity ? scene_.findById(h.entity) : entt::entity{entt::null};
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(h.file.c_str());
            if (e != entt::null) ImGui::SetItemTooltip("Of %s, group %s", scene_.name(e).c_str(), h.group.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%.2f", static_cast<double>(h.volume));
            ImGui::TableNextColumn();
            if (h.distance >= 0.0f) ImGui::Text("%.1f m", static_cast<double>(h.distance));
            else ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            ImGui::Text(h.loop ? "%.1f s, loop" : "%.1f / %.1f s", static_cast<double>(h.time), static_cast<double>(h.length));
        }
        ImGui::EndTable();
    }
    ImGui::End();
}
