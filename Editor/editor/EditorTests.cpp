// Tests of the game: running them in a program of their own, and the window to write them and to see what came of it. See GameTest.h.
#include "editor/Editor.h"

#include "CommandLine.h"
#include "core/FileDialog.h"
#include "core/Process.h"
#include "core/Window.h"
#include "editor/Theme.h"
#include "scene/SceneJson.h"

#include <imgui.h>
#include <imgui_stdlib.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <fstream>

using json = gametest::json;

struct Editor::TestJob {
    std::filesystem::path    report;
    std::unique_ptr<Process> process;  // ends before the file is deleted
    std::streamoff           read = 0;
    bool                     done = false;  // it has said that all have run

    ~TestJob() {
        process.reset();
        std::error_code ec;
        std::filesystem::remove(report, ec);
    }
};

bool Editor::runTests(const std::vector<std::string>& wanted, std::string& message) {
    if (!project_) message = "tests belong to a project; open or create one first";
    else if (testJob_) message = "tests are running already";
    else if (wanted.empty() && gametest::find(project_).empty()) message = "the project has no tests; they are .test files in the folder tests/";
    if (!message.empty()) return false;
    for (const std::string& file : wanted) {
        std::error_code ec;
        if (std::filesystem::is_regular_file(files::toPath(project_.path(file)), ec)) continue;
        message = "there is no test " + file;
        return false;
    }
    auto job    = std::make_shared<TestJob>();
    job->report = std::filesystem::temp_directory_path() / ("oryn_test_report_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".txt");
    std::vector<std::string> arguments = {"--test", project_.filePath(), commandLine::kReport, files::toUtf8(job->report), commandLine::kTrusted, commandLine::kPictures, project_.path("build/test pictures")};
    arguments.insert(arguments.end(), wanted.begin(), wanted.end());
    try {
        job->process = std::make_unique<Process>(ownProgram(), arguments);
    } catch (const std::exception& e) {
        message = e.what();
        return false;
    }
    testJob_ = std::move(job);
    tested_  = {.running = true, .number = tested_.number + 1, .total = static_cast<int>(wanted.size()), .results = {}, .error = ""};
    return true;
}

void Editor::updateTests() {
    if (!testJob_) return;
    const std::optional<int> code = testJob_->process->exitCode();  // before reading, so that nothing is missed
    if (std::ifstream in(testJob_->report, std::ios::binary); in) {
        in.seekg(testJob_->read);
        for (std::string line; std::getline(in, line) && !in.eof();) {  // only whole lines
            testJob_->read = in.tellg();
            const json j   = json::parse(line, nullptr, false);
            if (!j.is_object()) continue;
            if (j.contains("total")) tested_.total = j["total"].get<int>();
            else if (j.contains("done")) testJob_->done = true;
            else tested_.results.push_back(gametest::fromJson(j));
        }
    }
    if (!code) return;
    const bool done = testJob_->done;
    testJob_.reset();
    tested_.running = false;
    const auto failed = std::ranges::count_if(tested_.results, [](const gametest::Result& r) { return !r.problem.empty(); });
    if (!done) {
        tested_.error = "the tests ended early, with code " + std::to_string(*code) + (static_cast<int>(tested_.results.size()) < tested_.total ? ", during number " + std::to_string(tested_.results.size() + 1) : "");
        notify("Something went wrong: " + tested_.error, true);
    } else if (failed) notify(std::to_string(failed) + " of " + std::to_string(tested_.total) + " tests failed; see View > Game Tests", true);
    else notify(tested_.total == 1 ? "The test has passed" : "All " + std::to_string(tested_.total) + " tests have passed");
}

namespace {

const char* const kSteps[] = {"Hold", "Walk", "Wait", "Click", "Type", "Expect", "Picture"};
const char* const kCompares[] = {"is", "isNot", "atLeast", "atMost", "contains"};
const char* const kCompareNames[] = {"is", "is not", "is at least", "is at most", "contains"};
enum What { Exists, Gone, Near, Property, Script, Value, Event, Scene, Quit };
const char* const kWhat[] = {"An object exists", "An object is gone", "An object is near", "A property of an object", "A value of its script", "A value of the game", "An event has happened", "The scene is", "The game has ended"};

int stepKind(const json& s) {
    return s.contains("picture") ? 6 : s.contains("expect") ? 5 : s.contains("type") ? 4 : s.contains("click") ? 3 : s.contains("hold") ? 0 : s.contains("move") ? 1 : 2;
}
json newStep(int kind) {
    switch (kind) {
        case 0: return {{"hold", {{"Move", {0, 1}}}}, {"seconds", 1.0}};
        case 1: return {{"move", {0, -1}}, {"seconds", 1.0}};
        case 3: return {{"click", ""}};
        case 4: return {{"type", ""}};
        case 5: return {{"expect", {{"entity", ""}, {"exists", true}}}};
        case 6: return {{"picture", "Picture"}};
        default: return {{"seconds", 1.0}};
    }
}
int whatOf(const json& e) {
    if (e.contains("event")) return Event;
    if (e.contains("scene")) return Scene;
    if (e.contains("quit")) return Quit;
    if (e.contains("value")) return Value;
    if (e.contains("property")) return Property;
    if (e.contains("script")) return Script;
    if (e.contains("near")) return Near;
    return e.value("exists", true) ? Exists : Gone;
}
json newExpectation(int what, const std::string& entity) {
    switch (what) {
        case Exists: return {{"entity", entity}, {"exists", true}};
        case Gone: return {{"entity", entity}, {"exists", false}};
        case Near: return {{"entity", entity}, {"near", ""}, {"within", 1.0}};
        case Property: return {{"entity", entity}, {"property", "position"}, {"atLeast", {0, 0, 0}}};
        case Script: return {{"entity", entity}, {"script", ""}, {"is", 1}};
        case Value: return {{"value", ""}, {"is", 1}};
        case Event: return {{"event", "triggerEnter"}, {"count", 1}};
        case Scene: return {{"scene", ""}};
        default: return {{"quit", true}};
    }
}

// The rest of the line, unless a width is given.
void textField(json& j, const char* key, const char* hint, float width = 0.0f) {
    std::string text = j.contains(key) && j[key].is_string() ? j[key].get<std::string>() : j.contains(key) ? j[key].dump() : "";
    ImGui::PushID(key);
    ImGui::SetNextItemWidth(width > 0.0f ? width : -FLT_MIN);
    if (ImGui::InputTextWithHint("##text", hint, &text)) j[key] = text;
    ImGui::PopID();
}
// Numbers, lists and true are taken as such, everything else as text.
void valueField(json& j, const char* key, const char* hint) {
    std::string text = j[key].is_string() ? j[key].get<std::string>() : j[key].dump();
    ImGui::PushID(key);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::InputTextWithHint("##value", hint, &text)) {
        const json v = json::parse(text, nullptr, false);
        j[key]       = v.is_discarded() || v.is_object() ? json(text) : v;
    }
    ImGui::SetItemTooltip("A text, a number, true or false, or several numbers like [0, 1.5, 0]");
    ImGui::PopID();
}
bool numberField(json& j, const char* key, float least, float most, const char* format, float width) {
    float v = j[key].is_number() ? j[key].get<float>() : least;
    ImGui::PushID(key);
    ImGui::SetNextItemWidth(width);
    const bool changed = ImGui::DragFloat("##number", &v, 0.05f, least, most, format, ImGuiSliderFlags_AlwaysClamp);
    if (changed) j[key] = std::round(v * 1000.0f) / 1000.0;
    ImGui::PopID();
    return changed;
}

// From a list with commas. Names stay as they are typed, with an empty one at the end while the next is about to come.
void setPlayers(json& test, const std::string& names) {
    json list = json::array();
    for (size_t at = 0; at <= names.size() && list.size() < TestPlayers::kMost;) {
        const size_t end  = std::min(names.find(',', at), names.size());
        std::string  name = names.substr(at, end - at);
        name.erase(0, name.find_first_not_of(' ') == std::string::npos ? name.size() : name.find_first_not_of(' '));
        list.push_back(name);
        at = end + 1;
    }
    if (names.empty()) test.erase("players"), test.erase("delay"), test.erase("loss");
    else test["players"] = std::move(list);
}

void drawExpectation(json& e) {
    if (!e.is_object()) e = newExpectation(Exists, "");
    const float gap = ui::px(6), half = (ImGui::GetContentRegionAvail().x - gap) * 0.5f;
    int         what = whatOf(e);
    ImGui::SetNextItemWidth(half);
    if (ImGui::Combo("##what", &what, kWhat, IM_ARRAYSIZE(kWhat))) e = newExpectation(what, e.contains("entity") && e["entity"].is_string() ? e["entity"].get<std::string>() : "");
    ImGui::SameLine(0.0f, gap);
    if (what <= Script) textField(e, "entity", "Name of the object");
    else if (what == Value) textField(e, "value", "Name in game.data");
    else if (what == Scene) textField(e, "scene", "Name of the scene");
    else if (what == Event) {
        std::string type = e.value("event", "");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::BeginCombo("##event", type.c_str())) {
            for (int t = 0; t < static_cast<int>(oryn::Event::Type::Count); ++t) {
                const char* name = oryn::eventTypeName(static_cast<oryn::Event::Type>(t));
                if (ImGui::Selectable(name, type == name)) e["event"] = name;
            }
            ImGui::EndCombo();
        }
    } else ImGui::NewLine();
    if (what == Near) {
        valueField(e, "near", "Name of another object, or a place like [0, 1, 0]");
        numberField(e, "within", 0.01f, 1000.0f, "at most %.2f m away", ImGui::GetContentRegionAvail().x);
    }
    if (what == Event) {
        textField(e, "entity", "Of this object, or any", half);
        ImGui::SameLine(0.0f, gap);
        textField(e, "text", "With this in its text");
        for (const char* key : {"entity", "text"}) if (e.contains(key) && e[key] == "") e.erase(key);
        int count = e.value("count", 1);
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::DragInt("##count", &count, 0.1f, 0, 1000, count ? "at least %d times" : "never", ImGuiSliderFlags_AlwaysClamp)) e["count"] = count;
    }
    if (what == Property) textField(e, "property", "position, velocity, ui.text, light.intensity...", half);
    if (what == Script) textField(e, "script", "Name, such as gems for self.gems", half);
    if (what == Property || what == Script || what == Value) {
        if (what != Value) ImGui::SameLine(0.0f, gap);
        int compare = 0;
        for (int i = 0; i < IM_ARRAYSIZE(kCompares); ++i) if (e.contains(kCompares[i])) compare = i;
        const int before = compare;
        ImGui::SetNextItemWidth(what == Value ? half : -FLT_MIN);
        if (ImGui::Combo("##compare", &compare, kCompareNames, IM_ARRAYSIZE(kCompareNames)) && compare != before) {
            e[kCompares[compare]] = e[kCompares[before]];
            e.erase(kCompares[before]);
        }
        if (what == Value) ImGui::SameLine(0.0f, gap);
        valueField(e, kCompares[compare], "Value");
    }
}

}  // namespace

void Editor::drawStep(nlohmann::ordered_json& s) {
    const float gap = ui::px(6), left = ImGui::GetContentRegionAvail().x;
    const int   kind = stepKind(s);
    if (kind == 0) {
        json&       hold = s["hold"];
        std::string gone;
        int         row = 0;
        if (!hold.is_object()) hold = json::object();
        const auto& actions = scene_.environment.input.actions;
        for (auto& [name, value] : hold.items()) {
            ImGui::PushID(row++);
            ImGui::SetNextItemWidth(left * 0.4f);
            std::string chosen;
            if (ImGui::BeginCombo("##action", name.c_str())) {
                for (const InputAction& a : actions) if (ImGui::Selectable(a.name.c_str(), a.name == name)) chosen = a.name;
                ImGui::EndCombo();
            }
            ImGui::SameLine(0.0f, gap);
            const float square = ImGui::GetFrameHeight();
            ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - square - gap);
            const InputAction* action = scene_.environment.input.find(name);
            if (value.is_array() && value.size() == 2 && value[0].is_number() && value[1].is_number()) {
                float v[2] = {value[0].get<float>(), value[1].get<float>()};
                if (ImGui::DragFloat2("##value", v, 0.05f, -1.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) value = {v[0], v[1]};
                ImGui::SetItemTooltip("To the right, and forwards");
            } else if (value.is_number()) {
                float v = value.get<float>();
                if (ImGui::DragFloat("##value", &v, 0.05f, -1.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) value = v;
            } else {
                ImGui::AlignTextToFramePadding();
                ImGui::TextDisabled("%s", action && action->kind != InputAction::Kind::Button ? "all the way" : "pressed");
            }
            ImGui::SameLine(left - square);
            if (ui::iconButton("##remove", ui::Icon::Trash, nullptr, ImVec2(square, 0), false, ui::color::kTextDim)) gone = name;
            ImGui::PopID();
            if (chosen.empty() || hold.contains(chosen)) continue;
            const InputAction* now = scene_.environment.input.find(chosen);
            hold[chosen] = now->kind == InputAction::Kind::Button ? json(true) : now->kind == InputAction::Kind::Axis ? json(1) : json({0, 1});
            gone         = name;
            break;  // the list has changed
        }
        if (!gone.empty()) hold.erase(gone);
        if (ImGui::BeginCombo("##add", "Add an action", ImGuiComboFlags_NoArrowButton)) {
            for (const InputAction& a : actions) {
                if (hold.contains(a.name)) continue;
                if (ImGui::Selectable(a.name.c_str())) hold[a.name] = a.kind == InputAction::Kind::Button ? json(true) : a.kind == InputAction::Kind::Axis ? json(1) : json({0, 1});
            }
            ImGui::EndCombo();
        }
    }
    if (kind == 1) {
        json& m    = s["move"];
        float v[2] = {0, 0};
        if (m.is_array() && m.size() == 2 && m[0].is_number() && m[1].is_number()) v[0] = m[0].get<float>(), v[1] = m[1].get<float>();
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::DragFloat2("##move", v, 0.05f, -1.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp)) m = {v[0], v[1]};
        ImGui::SetItemTooltip("Along the X and Z axes of the world, wherever the camera looks");
    }
    if (kind == 3) textField(s, "click", "Name of the button or toggle");
    if (kind == 4) textField(s, "type", "What the player types");
    if (kind == 5) drawExpectation(s["expect"]);
    if (kind == 6) {
        textField(s, "picture", "Name of the picture");
        ImGui::SetItemTooltip("Keeps what the player sees now, in the folder build/test pictures of the project");
    }
    if (kind > 2) return;
    if (s.contains("player")) {
        bool keeps = !s.contains("seconds");
        if (ImGui::Checkbox("during the next steps, too", &keeps)) {
            if (keeps) s.erase("seconds"), s.erase("until");
            else s["seconds"] = 1.0;
        }
        ImGui::SetItemTooltip("Goes on until the next step of this player, while others do something");
        if (keeps) return;
    }
    bool until = s.contains("until");
    numberField(s, "seconds", 0.02f, gametest::kMaxSeconds, until ? "at most %.2f s" : "%.2f s", (left - gap) * 0.5f);
    ImGui::SameLine(0.0f, gap);
    if (ImGui::Checkbox("until", &until)) {
        if (until) s["until"] = newExpectation(Exists, "");
        else s.erase("until");
    }
    ImGui::SetItemTooltip("Goes on as soon as something is as expected, and fails if that takes longer");
    if (until) drawExpectation(s["until"]);
}

void Editor::openTest(const std::string& file) {
    saveTest();
    openTest_ = file;
    test_     = nullptr;
    if (file.empty()) return;
    std::ifstream     in(files::toPath(project_.path(file)), std::ios::binary);
    const std::string text(std::istreambuf_iterator<char>(in), {});
    if (SceneJson::harmless(text)) test_ = json::parse(text);
    if (!test_.is_object() || (test_.contains("steps") && !test_["steps"].is_array())) test_ = nullptr;
    savedTest_ = test_;
}

void Editor::saveTest() {
    if (openTest_.empty() || !test_.is_object() || test_ == savedTest_ || !project_) return;
    std::ofstream out(files::toPath(project_.path(openTest_)), std::ios::binary);
    out << test_.dump(2) << '\n';
    if (!out.flush()) notify("The test could not be saved", true);
    savedTest_ = test_;
}

void Editor::drawTests() {
    if (!project_ || !showTests_) {
        if (!openTest_.empty()) openTest("");
        return;
    }
    ImGui::SetNextWindowPos(ImVec2(viewportPos_.x + ui::px(40), viewportPos_.y + ui::px(70)), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(ui::px(820), ui::px(500)), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Game Tests", &showTests_, ImGuiWindowFlags_NoDocking)) return ImGui::End();
    if (ImGui::IsWindowAppearing() || ImGui::GetTime() > testsRead_ + 1.0) {  // agents write some, too
        tests_     = gametest::find(project_);
        testsRead_ = ImGui::GetTime();
        if (!openTest_.empty() && std::ranges::find(tests_, openTest_) == tests_.end()) openTest_.clear(), test_ = nullptr;
    }
    const float gap = ui::px(6), wide = ui::px(110);
    const auto  start = [&](const std::vector<std::string>& files) {
        saveTest();
        std::string message;
        if (!isDirty() || save(false)) if (!runTests(files, message)) notify("The tests cannot run: " + message, true);
    };
    ImGui::BeginDisabled(tested_.running || playing() || tests_.empty());
    if (ImGui::Button(isDirty() ? "Save, run all" : "Run all", ImVec2(wide, 0))) start({});
    ImGui::SameLine(0.0f, gap);
    ImGui::BeginDisabled(openTest_.empty());
    if (ImGui::Button("Run this", ImVec2(wide, 0))) start({openTest_});
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    ImGui::SameLine(0.0f, gap);
    if (tested_.running) {
        if (ImGui::Button("Stop", ImVec2(wide, 0))) {
            testJob_.reset();
            tested_.running = false;
            tested_.error   = "stopped by the user";
        }
        ImGui::SameLine(0.0f, gap);
        ImGui::ProgressBar(static_cast<float>(tested_.results.size()) / static_cast<float>(std::max(tested_.total, 1)), ImVec2(-FLT_MIN, 0),
                           (std::to_string(tested_.results.size()) + " of " + std::to_string(tested_.total)).c_str());
    } else {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("They play scenes on their own, without the window and faster than the game.");
    }

    // The list, with what came of each.
    if (ImGui::BeginChild("##list", ImVec2(ui::px(250), 0), ImGuiChildFlags_ResizeX)) {
        std::string chosen;
        for (const std::string& file : tests_) {
            const auto result = std::ranges::find(tested_.results, file, &gametest::Result::file);
            const bool known  = result != tested_.results.end();
            ImGui::PushID(file.c_str());
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float  h = ui::px(26);
            if (ImGui::Selectable("##test", file == openTest_, 0, ImVec2(0, h))) chosen = file;
            ImDrawList* dl = ImGui::GetWindowDrawList();
            dl->AddCircleFilled(ImVec2(p.x + ui::px(9), p.y + h * 0.5f), ui::px(4), !known ? ui::color::kFrameActive : result->problem.empty() ? ui::color::kAxis[1] : ui::color::kDanger);
            const std::string name = file.substr(std::string(gametest::kFolder).size() + 1, file.size() - std::string(gametest::kFolder).size() - 1 - std::string(gametest::kExtension).size());
            dl->AddText(ImVec2(p.x + ui::px(20), p.y + (h - ImGui::GetFontSize()) * 0.5f), ui::color::kText, name.c_str());
            ImGui::PopID();
        }
        if (!chosen.empty() && chosen != openTest_) openTest(chosen);
        ImGui::Dummy(ImVec2(0, gap));
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ui::px(60) - gap);
        const bool        enter  = ImGui::InputTextWithHint("##new", "New test", &newTest_, ImGuiInputTextFlags_EnterReturnsTrue);
        const std::string file   = std::string(gametest::kFolder) + "/" + newTest_ + gametest::kExtension;
        const bool        usable = !newTest_.empty() && projectNameProblem(newTest_).empty() && std::ranges::find(tests_, file) == tests_.end();
        ImGui::SameLine(0.0f, gap);
        ImGui::BeginDisabled(!usable);
        if ((ImGui::Button("Add", ImVec2(ui::px(60), 0)) || enter) && usable) {
            const std::string own = project_.relative(scenePath_);
            const json        j   = {{"about", ""}, {"scene", own.empty() ? project_.startScene : own}, {"steps", json::array({newStep(2)})}};
            std::error_code   ec;
            std::filesystem::create_directories(files::toPath(project_.path(gametest::kFolder)), ec);
            std::ofstream out(files::toPath(project_.path(file)), std::ios::binary);
            out << j.dump(2) << '\n';
            out.close();
            openTest(file);
            newTest_.clear();
            testsRead_ = 0.0;
        }
        ImGui::EndDisabled();
    }
    ImGui::EndChild();
    ImGui::SameLine(0.0f, ui::px(12));
    if (ImGui::BeginChild("##test", ImVec2(0, 0))) drawTest();
    ImGui::EndChild();
    ImGui::End();
    if (!ImGui::IsAnyItemActive()) saveTest();
}

void Editor::drawTest() {
    if (openTest_.empty()) {
        ui::emptyState(ui::Icon::Play, "Tests of the game", tests_.empty() ? "Add one on the left. It plays a scene by itself, and says whether everything happened as it should." : "Choose one on the left.");
        return;
    }
    const auto result = std::ranges::find(tested_.results, openTest_, &gametest::Result::file);
    if (result != tested_.results.end()) {
        ImGui::PushTextWrapPos(0.0f);
        if (result->problem.empty()) ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color::kAxis[1]), "Passed: %.1f s of the game in %.2f s", static_cast<double>(result->gameSeconds), static_cast<double>(result->seconds));
        else ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color::kDanger), "Failed: %s", result->problem.c_str());
        for (const std::string& line : result->log) ImGui::TextDisabled("%s", line.c_str());
        ImGui::PopTextWrapPos();
        ImGui::Dummy(ImVec2(0, ui::px(4)));
    }
    if (ImGui::SmallButton("Open the file")) {
        saveTest();
        if (!FileDialog::openTextEditor(window_.handle(), project_.path(openTest_))) notify("It could not be opened", true);
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Read it again")) savedTest_ = test_, openTest(std::string(openTest_));
    if (!test_.is_object()) {
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color::kDanger), "The file cannot be read as a test.");
        return;
    }
    const float gap = ui::px(6), square = ImGui::GetFrameHeight();
    ui::propertyLabel("About");
    textField(test_, "about", "What it proves");
    ui::propertyLabel("Scene");
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##scene", test_.contains("scene") && test_["scene"].is_string() ? test_["scene"].get<std::string>().c_str() : "")) {
        for (const std::string& s : project_.scenes()) if (ImGui::Selectable(s.c_str())) test_["scene"] = s;
        ImGui::EndCombo();
    }
    if (project_.multiplayer.kind != Project::Multiplayer::Kind::Off || test_.contains("players")) {
        std::string names;
        if (test_.contains("players") && test_["players"].is_array()) for (const json& p : test_["players"]) if (p.is_string()) names += (names.empty() ? "" : ", ") + p.get<std::string>();
        ui::propertyLabel("Who joins");
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputTextWithHint("##players", "Nobody. Names, such as Ben, Cleo", &names)) setPlayers(test_, names);
        ImGui::SetItemTooltip("Other players, who are there before the first step");
        if (test_.contains("players")) {
            float delay = test_.value("delay", 0.0f), loss = test_.value("loss", 0.0f);
            ui::propertyLabel("Connection");
            ImGui::SetNextItemWidth((ImGui::GetContentRegionAvail().x - gap) * 0.5f);
            if (ImGui::DragFloat("##delay", &delay, 1.0f, 0.0f, 1000.0f, "%.0f ms slower", ImGuiSliderFlags_AlwaysClamp)) test_["delay"] = std::round(delay);
            ImGui::SameLine(0.0f, gap);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::DragFloat("##loss", &loss, 0.1f, 0.0f, 50.0f, "%.0f %% lost", ImGuiSliderFlags_AlwaysClamp)) test_["loss"] = std::round(loss);
        }
    }
    json& steps = test_["steps"];
    if (!steps.is_array()) steps = json::array();
    int remove = -1, up = -1;
    for (size_t i = 0; i < steps.size(); ++i) {
        ImGui::PushID(static_cast<int>(i));
        ImGui::Dummy(ImVec2(0, ui::px(2)));
        const bool here = result != tested_.results.end() && !result->problem.empty() && result->step == static_cast<int>(i) + 1;
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(here ? ui::color::kDanger : ui::color::kTextDim), "%d", static_cast<int>(i) + 1);
        ImGui::SameLine(ui::px(30));
        int kind = stepKind(steps[i]);
        ImGui::SetNextItemWidth(ui::px(100));
        if (ImGui::Combo("##kind", &kind, kSteps, IM_ARRAYSIZE(kSteps))) {
            json s = newStep(kind);
            if (steps[i].contains("player")) s["player"] = steps[i]["player"];
            steps[i] = std::move(s);
        }
        ImGui::SetItemTooltip("Hold: actions of the input mapping. Walk: the player, in the world. Wait: nothing.\nClick: a button or toggle. Type: into the text field that is chosen. Expect: has to be so now");
        ImGui::SameLine(0.0f, gap);
        ImGui::BeginGroup();
        const float width = ImGui::GetContentRegionAvail().x - (square + gap) * 2.0f;
        if (ImGui::BeginChild("##step", ImVec2(width, 0), ImGuiChildFlags_AutoResizeY)) {
            if (test_.contains("players") && test_["players"].is_array()) {
                const std::string who = steps[i].contains("player") && steps[i]["player"].is_string() ? steps[i]["player"].get<std::string>() : "";
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::BeginCombo("##player", who.empty() ? "The first player, or the server" : who.c_str())) {
                    if (ImGui::Selectable("The first player, or the server", who.empty())) {
                        steps[i].erase("player");
                        if (stepKind(steps[i]) <= 2 && !steps[i].contains("seconds")) steps[i]["seconds"] = 1.0;
                    }
                    for (const json& p : test_["players"]) if (p.is_string() && ImGui::Selectable(p.get<std::string>().c_str(), p == who)) steps[i]["player"] = p;
                    ImGui::EndCombo();
                }
            }
            drawStep(steps[i]);
        }
        ImGui::EndChild();
        ImGui::EndGroup();
        ImGui::SameLine(0.0f, gap);
        ImGui::BeginDisabled(i == 0);
        if (ImGui::ArrowButton("##up", ImGuiDir_Up)) up = static_cast<int>(i);
        ImGui::EndDisabled();
        ImGui::SameLine(0.0f, gap);
        if (ui::iconButton("##removeStep", ui::Icon::Trash, nullptr, ImVec2(square, 0), false, ui::color::kTextDim)) remove = static_cast<int>(i);
        ImGui::PopID();
    }
    if (up > 0) std::swap(steps[static_cast<size_t>(up)], steps[static_cast<size_t>(up) - 1]);
    if (remove >= 0) steps.erase(static_cast<size_t>(remove));
    ImGui::Dummy(ImVec2(0, gap));
    for (int kind = 0; kind < IM_ARRAYSIZE(kSteps); ++kind) {
        if (kind) ImGui::SameLine(0.0f, gap);
        if (ImGui::Button((std::string("+ ") + kSteps[kind]).c_str())) steps.push_back(newStep(kind));
    }
    if (const std::string problem = gametest::problem(test_); !problem.empty()) {
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(ui::color::kAccent), "%s", problem.c_str());
        ImGui::PopTextWrapPos();
    }
}
