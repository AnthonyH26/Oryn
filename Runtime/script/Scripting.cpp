#include "script/Scripting.h"

#include "assets/Files.h"
#include "script/Graph.h"
#include "script/ScriptHost.h"

#include <nanobind/stl/string.h>
#include <nanobind/stl/pair.h>
#include <nanobind/stl/tuple.h>
#include <nanobind/stl/vector.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <set>
#include <thread>
#include <tuple>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <Windows.h>
#endif

extern "C" PyObject* PyInit_oryn();  // Bindings.cpp

namespace scripting {
namespace {

using json = SceneJson::json;

enum class State { Off, On, Failed };
State       state = State::Off;
std::string startError;

std::function<bool(const std::string&)>& trust() {
    static std::function<bool(const std::string&)> f;
    return f;
}
std::unordered_map<std::string, ScriptInfo>& infos() {
    static std::unordered_map<std::string, ScriptInfo> map;
    return map;
}

std::filesystem::path home() { return files::toPath(files::programFolder()) / "python"; }

// ---- Stops code that takes too long: a thread asks Python to raise an error in the main thread ----

using Clock = std::chrono::steady_clock;
std::atomic<int64_t>  limitMs{3000};
std::atomic<int64_t>  callStart{0};  // 0: nothing is running
std::atomic<uint32_t> callNumber{0};

int64_t nowMs() { return std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now().time_since_epoch()).count(); }

int interrupt(void* number) {
    if (callStart == 0 || callNumber != static_cast<uint32_t>(reinterpret_cast<uintptr_t>(number))) return 0;  // it has ended by itself
    PyErr_Format(PyExc_TimeoutError, "the script kept the game waiting for more than %d ms", static_cast<int>(limitMs));
    return -1;
}

void watch() {
    int64_t next = 0;
    for (uint32_t last = 0;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const int64_t  start  = callStart;
        const uint32_t number = callNumber;
        if (start == 0 || nowMs() - start < limitMs) continue;
        if (number == last && nowMs() < next) continue;
        last = number;
        next = nowMs() + 500;  // again if the script ignores it
        Py_AddPendingCall(interrupt, reinterpret_cast<void*>(static_cast<uintptr_t>(number)));
    }
}

ScriptHost*           host = nullptr;
std::filesystem::path folder;
int                   calls = 0;

}  // namespace

Call::Call(ScriptHost* h, const std::filesystem::path& f) : host_(host), folder_(std::move(folder)) {
    host   = h;
    folder = f;
    if (calls++ == 0) {
        ++callNumber;
        callStart = nowMs();
    }
}
Call::~Call() {
    if (--calls == 0) callStart = 0;
    host   = host_;
    folder = std::move(folder_);
}
ScriptHost*                  currentHost() { return host; }
const std::filesystem::path& currentFolder() { return folder; }

bool start(std::string& error) {
    if (state == State::On) return true;
    if (state == State::Failed) {
        error = startError;
        return false;
    }
    state      = State::Failed;
    startError = "Python is missing: the folder \"python\" beside the program is not complete";
    auto fail  = [&](const std::string& why) {
        error = startError = why;
        return false;
    };
    const std::filesystem::path dir = home();
    std::error_code             ec;
    if (!std::filesystem::exists(dir / PYTHON_ZIP, ec) || !std::filesystem::exists(dir / "oryn.pyi", ec)) return fail(startError);

    // Independent of any Python that the user may have installed, and of its settings.
    if (PyImport_AppendInittab("oryn", PyInit_oryn) != 0) return fail("Python could not be started");
    PyPreConfig before;
    PyPreConfig_InitIsolatedConfig(&before);
    before.utf8_mode = 1;
    PyConfig config;
    PyConfig_InitIsolatedConfig(&config);
    config.site_import             = 0;
    config.write_bytecode          = 0;
    config.install_signal_handlers = 0;
    config.module_search_paths_set = 1;
    PyStatus status = Py_PreInitialize(&before);
    auto     check  = [&](PyStatus s) { if (!PyStatus_Exception(status)) status = s; };
    check(PyConfig_SetString(&config, &config.home, dir.wstring().c_str()));
    check(PyConfig_SetString(&config, &config.program_name, L"oryn"));
    check(PyWideStringList_Append(&config.module_search_paths, (dir / PYTHON_ZIP).wstring().c_str()));
    check(PyWideStringList_Append(&config.module_search_paths, dir.wstring().c_str()));
    if (!PyStatus_Exception(status)) check(Py_InitializeFromConfig(&config));
    PyConfig_Clear(&config);
    if (PyStatus_Exception(status)) return fail(std::string("Python could not be started: ") + (status.err_msg ? status.err_msg : ""));

    PyObject* module = PyImport_ImportModule("oryn");
    if (!module) return fail("Python could not be started: " + std::string(nb::python_error().what()));
    std::thread(watch).detach();
    state = State::On;
    return true;
}

bool available(std::string& error) { return start(error); }

nb::handle helper(const char* name) {
    static PyObject* const module = PyImport_ImportModule("oryn");
    // The functions live as long as the module.
    nb::object f = nb::steal(PyObject_GetAttrString(module, name));
    if (!f.is_valid()) nb::raise_python_error();
    return f;
}

Problem takeProblem() {
    nb::object error = nb::steal(PyErr_GetRaisedException());
    if (!error.is_valid()) return {"unknown error", "unknown error"};
    try {
        const auto [summary, details] = nb::cast<std::pair<std::string, std::string>>(helper("_problem")(error));
        return {summary, details};
    } catch (const std::exception& e) {
        return {"error without a readable message", e.what()};
    }
}

void print(const std::string& text) {
    if (host) host->runtime().game().log(text);
    else std::cout << text << "\n";
}

namespace {
std::string followedGraph;
}

void follow(const std::string& requested) {
    const std::string path = requested.empty() ? "" : files::normalized(requested);
    std::string       error;
    if (path == followedGraph || !start(error)) return;
    followedGraph = path;
    try {
        helper("_follow")(path);
    } catch (nb::python_error&) {  // it cannot be watched, but runs as always
    }
}

Followed followed(EntityId entity) {
    Followed f;
    if (followedGraph.empty()) return f;
    using Nodes  = std::vector<std::tuple<int, int, float>>;
    using Values = std::vector<std::tuple<int, int, std::string>>;
    try {
        const auto [id, all, nodes, values] = nb::cast<std::tuple<EntityId, int, Nodes, Values>>(helper("_followed")(entity));
        f.entity = id, f.all = all;
        for (const auto& [node, times, last] : nodes) f.nodes.push_back({node, times, last});
        for (const auto& [node, output, text] : values) f.values.push_back({node, output, text});
    } catch (const std::exception&) {
    }
    return f;
}

void setTimeLimit(float seconds) { limitMs = static_cast<int64_t>(seconds * 1000.0f); }

void setTrust(std::function<bool(const std::string&)> trusted) { trust() = std::move(trusted); }
bool trusted(const std::string& path) { return !trust() || trust()(files::normalized(path)); }

void install() {
    Runtime::useScripts([](Runtime& runtime) -> std::unique_ptr<ScriptRunner> { return std::make_unique<ScriptHost>(runtime); });
}

// ---- What a file contains ----

const Property* ScriptInfo::find(const std::string& name) const {
    const auto it = std::find_if(properties.begin(), properties.end(), [&](const Property& p) { return p.name == name; });
    return it == properties.end() ? nullptr : &*it;
}

GraphSource ofGraph(const std::string& path, bool watched) {
    const std::vector<uint8_t> data = files::read(path);
    const graph::Graph         g    = graph::read({data.begin(), data.end()});
    graph::Python              p    = graph::translate(g, files::fileName(path), watched);
    GraphSource                source{std::move(p.text)};
    source.lines = std::move(p.lines);
    for (const int node : p.nodes) source.places.push_back(graph::titleOf(g, node));
    if (!p.problems.empty()) {
        const graph::Problem& first = p.problems.front();
        source.problem              = (first.node ? graph::titleOf(g, first.node) + ": " : "") + first.text;
    }
    return source;
}

bool Property::fits(const ScriptValue& v) const {
    if (v.index() != value.index()) return false;
    if (const auto* text = std::get_if<std::string>(&v); text && !options.empty()) return std::find(options.begin(), options.end(), *text) != options.end();
    const auto* list = std::get_if<ScriptList>(&v);
    return !list || std::all_of(list->items.begin(), list->items.end(), [&](const ScriptItem& i) { return i.index() == item.index(); });
}

void forget(const std::string& path) { infos().erase(files::normalized(path)); }

const ScriptInfo& describe(const std::string& requested) {
    const std::string path = files::normalized(requested);
    const auto [it, added] = infos().try_emplace(path);
    ScriptInfo& info       = it->second;
    if (!added) return info;
    if (!start(info.error)) return info;
    try {
        const bool  drawn = files::extension(path) == ".graph";
        GraphSource made;
        if (drawn) made = ofGraph(path);
        const std::vector<uint8_t> data = drawn ? std::vector<uint8_t>() : files::read(path);
        std::string                source(data.begin(), data.end());
        if (drawn) source = std::move(made.text);
        if (source.starts_with("\xEF\xBB\xBF")) source.erase(0, 3);
        nb::object text = nb::steal(PyUnicode_DecodeUTF8(source.data(), static_cast<Py_ssize_t>(source.size()), "strict"));
        if (!text.is_valid()) {
            PyErr_Clear();
            throw std::runtime_error("the file is not UTF-8 text");
        }
        const Call call(nullptr, {});
        const json j = json::parse(nb::cast<std::string>(helper("_describe")(text, path)));
        info.className   = j.at("class");
        info.description = j.at("description");
        info.error       = j.at("error");
        // Only code that somebody has written into a node can still be wrong.
        if (const int line = drawn && info.error.starts_with("line ") ? std::atoi(info.error.c_str() + 5) : 0; line > 0 && line <= static_cast<int>(made.places.size()) && !made.places[static_cast<size_t>(line) - 1].empty())
            info.error.replace(0, info.error.find(':'), made.places[static_cast<size_t>(line) - 1]);
        if (!made.problem.empty()) info.error = made.problem;
        info.callbacks   = j.at("callbacks").get<std::vector<std::string>>();
        for (const json& p : j.at("properties")) {
            Property          out{.name = p.at("name")};
            const std::string kind = p.at("kind");
            const json&       v    = p.at("value");
            out.hint               = p.at("hint");
            out.integer            = kind == "int";
            const auto        read = [](const std::string& of, const json& x) -> ScriptItem {
                if (of == "bool") return x.is_null() ? false : x.get<bool>();
                if (of == "int" || of == "float") return x.is_null() ? 0.0 : x.get<double>();
                if (of == "text") return x.is_null() ? std::string() : x.get<std::string>();
                if (of == "vector") return x.is_null() ? glm::vec3(0.0f) : glm::vec3(x[0], x[1], x[2]);
                return EntityRef{};
            };
            if (kind == "list") {
                const std::string of = p.at("item");
                ScriptList        list;
                for (const json& x : v) list.items.push_back(read(of, x));
                out.item    = read(of, nullptr);
                out.integer = of == "int";
                out.value   = std::move(list);
            } else out.value = toValue(read(kind, v));
            if (const auto options = p.find("options"); options != p.end()) out.options = options->get<std::vector<std::string>>();
            info.properties.push_back(std::move(out));
        }
    } catch (nb::python_error& e) {
        e.restore();
        info.error = takeProblem().summary;
    } catch (const std::exception& e) {
        info.error = e.what();
    }
    return info;
}

std::string api() {
    try {
        const std::vector<uint8_t> data = files::read(files::toUtf8(home() / "oryn.pyi"));
        std::string                text(data.begin(), data.end());
        std::erase(text, '\r');
        return text;
    } catch (const std::exception& e) {
        return std::string("# ") + e.what();
    }
}

std::string starter(const std::string& fileName) {
    if (files::extension(fileName) == ".graph") return graph::starter();
    return "from oryn import Script, Vec3, game, input\n\n\nclass " + graph::className(fileName) +
           "(Script):\n    speed = 90.0  # degrees per second\n\n    def start(self):\n        pass\n\n"
           "    def update(self, dt):\n        self.entity.rotate((0, 1, 0), self.speed * dt)\n";
}

}  // namespace scripting
