#include "script/ScriptHost.h"

#include "assets/JsonText.h"
#include "assets/Files.h"
#include "core/Profile.h"
#include "runtime/SharedWorld.h"
#include "scene/Scene.h"
#include "script/Scripting.h"

#include <nanobind/stl/pair.h>
#include <nanobind/stl/string.h>
#include <nanobind/stl/tuple.h>
#include <nanobind/stl/vector.h>

#include <algorithm>

namespace scripting {

const char* const ScriptHost::kNames[kCallbacks] = {"start", "update", "fixed_update", "on_collision", "on_collision_end", "on_trigger_enter",
                                                    "on_trigger_exit", "on_animation", "on_sound_end", "on_joint_break", "on_arrive", "on_click", "on_change", "on_setting",
                                                    "on_connected", "on_disconnected", "on_player_join", "on_player_leave", "on_message", "on_load", "on_destroy"};

namespace {
uint32_t nextSerial = 1;

struct Running {
    std::shared_ptr<Sleep>& now;
    std::shared_ptr<Sleep>  before;
    Running(std::shared_ptr<Sleep>& n, std::shared_ptr<Sleep> asleep) : now(n), before(std::exchange(n, std::move(asleep))) {}
    ~Running() { now = std::move(before); }
};
// What a function has returned: if it has yield in it, it begins now. False after an error.
bool finish(PyObject* result, bool everyFrame = false) {
    if (!result) return false;
    if (PyGen_CheckExact(result) || PyCoro_CheckExact(result)) {
        PyObject* const begun = PyObject_CallFunctionObjArgs(helper("_begin").ptr(), result, everyFrame ? Py_True : Py_False, nullptr);
        Py_DECREF(result);
        result = begun;
    }
    Py_XDECREF(result);
    return result != nullptr;
}
struct Depth {
    int& depth;
    explicit Depth(int& d) : depth(d) { ++depth; }
    ~Depth() { --depth; }
};
}  // namespace

ScriptHost::ScriptHost(Runtime& runtime) : runtime_(runtime), serial_(nextSerial++) {}

ScriptHost::~ScriptHost() {
    if (modules_.empty() && !data_.is_valid()) return;
    stopTasks(true);
    data_.reset();
    byEntity_.clear();
    instances_.clear();
    modules_.clear();
    const Call call(nullptr, {});
    PyGC_Collect();  // objects that refer to each other
}

void ScriptHost::report(EntityId entity, const Problem& problem) {
    oryn::Event e;
    e.type   = oryn::Event::Type::Error;
    e.entity = entity;
    e.text   = problem.summary;
    if (const entt::entity x = entity ? runtime_.scene().findById(entity) : entt::entity{entt::null}; x != entt::null) e.name = runtime_.scene().name(x);
    runtime_.emit(std::move(e));
}

void ScriptHost::fail(Instance& i, Problem problem) {
    i.problem = std::move(problem);
    if (i.problem.summary.empty()) i.problem.summary = "unknown error";
    report(i.entity, i.problem);
}

ScriptHost::Module& ScriptHost::load(const std::string& path) {
    const auto [it, added] = modules_.try_emplace(path);
    Module& m              = it->second;
    if (!added) return m;
    m.folder = files::toPath(path).parent_path();
    std::string error;
    if (!scripting::start(error)) {
        m.problem = {error, error};
        return m;
    }
    if (!trusted(path)) {
        error     = files::fileName(path) + " does not run, as the user has not allowed the scripts of its folder yet";
        m.problem = {error, error};
        return m;
    }
    const Call call(this, m.folder);
    try {
        m.type = nb::borrow(helper("_load")(path));
    } catch (nb::python_error& e) {
        e.restore();
        m.problem = takeProblem();
    }
    return m;
}

// Values of the component into the object. Those that are no longer given return to what the class says.
void ScriptHost::assign(Instance& i, const std::map<std::string, ScriptValue>& before) {
    const ScriptInfo& info = describe(i.file.path);
    for (const auto& [name, value] : before) {
        if (!i.file.values.count(name) && PyObject_HasAttrString(i.self.ptr(), name.c_str()) && PyObject_DelAttrString(i.self.ptr(), name.c_str()) != 0) PyErr_Clear();
    }
    for (const auto& [name, value] : i.file.values) {
        const Property* p = info.find(name);
        if (!p || !p->fits(value)) continue;  // the script no longer has it
        if (const auto old = before.find(name); old != before.end() && old->second == value) continue;
        nb::object v = toPython(value, p->integer);
        if (PyObject_SetAttrString(i.self.ptr(), name.c_str(), v.ptr()) != 0) nb::raise_python_error();
    }
    // A list in the class would be one and the same for all scripts of this kind.
    for (const Property& p : info.properties) {
        if (!std::holds_alternative<ScriptList>(p.value)) continue;
        const nb::object own = nb::getattr(i.self, "__dict__");
        if (PyMapping_HasKeyString(own.ptr(), p.name.c_str())) continue;
        const nb::object v = toPython(p.value, p.integer);
        if (PyObject_SetAttrString(i.self.ptr(), p.name.c_str(), v.ptr()) != 0) nb::raise_python_error();
    }
}

void ScriptHost::bind(Instance& i) {
    const nb::object found = helper("_callbacks")(i.self);
    for (int c = 0; c < kCallbacks; ++c) {
        nb::object f   = found[c];
        i.callbacks[c] = f.is_none() ? nb::object() : f;
    }
    i.shares = nb::cast<std::vector<std::string>>(helper("_shares")(i.self));
    sleep(i);
}

void ScriptHost::begin(Instance& i) {
    if (i.started || i.gone || i.asleep->now || i.asleep->away) return;
    i.started = true;
    call(i, Start);
}

void ScriptHost::sleep(Instance& i) {
    const entt::entity e = runtime_.scene().findById(i.entity);
    i.asleep->entity     = i.entity;
    i.asleep->everywhere = i.self.is_valid() && nb::cast<bool>(helper("_everywhere")(i.self));
    i.asleep->now        = e != entt::null && runtime_.scene().has<RemoteEntity>(e) && i.self.is_valid() && !i.asleep->everywhere;
}

// ---- Calls from one computer to another ----

bool ScriptHost::forEverybody() const {
    if (!running_ || running_->everywhere || !runtime_.sharedWorld()) return false;
    const entt::entity e = runtime_.scene().findById(running_->entity);
    return e != entt::null && runtime_.sharedWorld()->shared(e);
}

bool ScriptHost::route(nb::handle self, const std::string& function, const std::string& where, bool anybody, nb::handle arguments) {
    using State       = network::Session::State;
    const State state = runtime_.session().state();
    if (state != State::Hosting && state != State::Joined) return true;
    const auto found = std::find_if(instances_.begin(), instances_.end(), [&](const auto& i) { return i->self.ptr() == self.ptr() && !i->gone; });
    if (found == instances_.end()) return true;
    const EntityId     id   = (*found)->entity;
    const auto&        list = byEntity_.at(id);
    const auto         at   = static_cast<size_t>(std::find(list.begin(), list.end(), found->get()) - list.begin());
    const entt::entity e    = runtime_.scene().findById(id);
    if (e == entt::null) return false;
    SharedWorld&   world = *runtime_.sharedWorld();
    const auto     call  = [&](uint32_t to) {
        if (!world.call(to, id, at, function, toShared(arguments))) throw std::runtime_error(function + "() cannot be called there: the entity is not known there, or there is too much in the arguments");
    };
    if (state == State::Hosting) {
        if (where == "server") return true;
        const uint32_t owner = world.owner(e);
        if (where == "owner") {
            if (world.mine(e)) return !runtime_.session().dedicated();
            return call(owner), false;
        }
        call(0);
        return true;
    }
    if (where == "owner" && world.mine(e)) return true;
    if (where == "server" && (anybody || (world.owner(e) && world.mine(e)))) return call(0), false;
    runtime_.serversTurn("call " + function + "() of \"" + runtime_.scene().name(e) + "\"" + (where == "server" ? ", as it belongs to somebody else" : ""));
    return false;
}

void ScriptHost::called(EntityId entity, size_t script, const std::string& function, const json& arguments, uint32_t from) {
    if (!byEntity_.count(entity)) changed(entity);  // created just now
    const auto it = byEntity_.find(entity);
    if (it == byEntity_.end() || script >= it->second.size()) return;
    Instance&          i = *it->second[script];
    const entt::entity e = runtime_.scene().findById(entity);
    if (!i.self.is_valid() || i.gone || !i.problem.summary.empty() || e == entt::null) return;
    const bool server = runtime_.game().server();
    {
        const Running running(running_, nullptr);  // timers that it starts go on, even if the rest of the script sleeps
        const Depth   depth(depth_);
        const Call    call(this, i.module->folder);
        const auto    before = std::exchange(caller_, from);
        try {
            const nb::object f = helper("_callable")(i.self, function, server, server && runtime_.sharedWorld()->owner(e) == from);
            if (!f.is_none()) helper("_call")(f, i.self, fromShared(arguments));
        } catch (nb::python_error& error) {  // the script goes on: anybody could stop it otherwise
            error.restore();
            report(entity, takeProblem());
        } catch (const std::exception&) {
            PyErr_Clear();
        }
        caller_ = before;
    }
    sweep();
}

void ScriptHost::create(Instance& i) {
    i.module = &load(i.file.path);
    if (!i.module->type.is_valid()) return fail(i, i.module->problem);
    const Call call(this, i.module->folder);
    try {
        i.self = helper("_attach")(i.module->type, PyEntity{i.entity, serial_});
        assign(i, {});
        bind(i);
    } catch (nb::python_error& e) {
        e.restore();
        fail(i, takeProblem());
    }
}

void ScriptHost::call(Instance& i, Callback callback, nb::handle argument) {
    PyObject* const f = i.callbacks[callback].ptr();
    if (!f || !i.problem.summary.empty() || i.asleep->now || i.asleep->away) return;
    const Running running(running_, i.asleep);
    const Depth depth(depth_);
    const Call  call(this, i.module->folder);
    if (!finish(argument.is_valid() ? PyObject_CallOneArg(f, argument.ptr()) : PyObject_CallNoArgs(f), callback == Update || callback == FixedUpdate)) fail(i, takeProblem());
}

// ---- Timers and listeners ----

Later::Later(nb::handle function) : Later(function, currentFolder(), currentHost()) {}
Later::Later(nb::handle function, std::filesystem::path inFolder, ScriptHost* h) : f(function.inc_ref().ptr()), folder(std::move(inFolder)), host(h), asleep(h ? h->running_ : nullptr) {
    if (!PyCallable_Check(f)) {
        Py_DECREF(f);
        throw nb::type_error("a function is expected");
    }
}

bool Later::operator()(nb::handle argument) const {
    if (asleep && (asleep->now || asleep->away)) return true;
    const Running running(host->running_, asleep);
    if (finish(argument.is_valid() ? PyObject_CallOneArg(f, argument.ptr()) : PyObject_CallNoArgs(f))) return true;
    host->report(asleep ? asleep->entity : 0, takeProblem());
    return false;
}

// ---- Functions that take a while ----

void ScriptHost::keepTask(nb::handle task) { tasks_.push_back({nb::borrow(task), std::make_shared<Later>(nb::getattr(task, "_step"))}); }

void ScriptHost::updateTasks() {
    if (tasks_.empty()) return;
    stopTasks(false);
    for (size_t n = 0; n < tasks_.size(); ++n) {  // they may begin others
        const RunningTask t = tasks_[n];
        if (t.next->idle()) continue;
        const Call call(this, t.next->folder);
        (*t.next)();
    }
    std::erase_if(tasks_, [](const RunningTask& t) { return PyObject_IsTrue(nb::getattr(t.task, "done").ptr()) == 1; });
}

void ScriptHost::stopTasks(bool all) {
    std::vector<RunningTask> ended;
    std::erase_if(tasks_, [&](const RunningTask& t) {
        if (!all && !(t.next->asleep && t.next->asleep->gone)) return false;
        ended.push_back(t);
        return true;
    });
    for (const RunningTask& t : ended) {  // what stands behind finally in them is still done
        const Call call(this, t.next->folder);
        try {
            t.task.attr("stop")();
        } catch (nb::python_error& e) {
            e.restore();
            const Problem p = takeProblem();
            if (!all) report(0, p);
        }
    }
    if (all) tasks_.clear();
}

void ScriptHost::keep(Registered r) {
    if (registered_.size() >= registeredLimit_) {
        std::erase_if(registered_, [](const Registered& x) { return x.f.expired(); });
        registeredLimit_ = std::max<size_t>(64, registered_.size() * 2);
    }
    registered_.push_back(std::move(r));
}

std::function<void()> ScriptHost::once(std::shared_ptr<Later> f, oryn::TimerId id) {
    return [this, f, id] {
        if (f->asleep && f->asleep->away) return runtime_.addTimer(id, {runtime_.game().time() + 0.5, 0.0f}, once(f, id));  // when it is there again
        const Call call(f->host, f->folder);
        (*f)();
    };
}
std::function<void()> ScriptHost::again(std::shared_ptr<Later> f, oryn::TimerId id) {
    return [this, f, id] {
        const Call call(f->host, f->folder);
        if (!(*f)()) runtime_.game().cancel(id);  // once is enough
    };
}

oryn::TimerId ScriptHost::after(float seconds, nb::handle f) {
    auto                later = std::make_shared<Later>(f);
    auto                run   = std::make_shared<std::function<void()>>();
    const oryn::TimerId id    = runtime_.game().after(seconds, [run] { (*run)(); });
    *run = once(later, id);
    keep({later, id, 0});
    return id;
}

oryn::TimerId ScriptHost::every(float seconds, nb::handle f) {
    auto                later = std::make_shared<Later>(f);
    auto                run   = std::make_shared<std::function<void()>>();
    const oryn::TimerId id    = runtime_.game().every(seconds, [run] { (*run)(); });
    *run = again(later, id);
    keep({later, id, 0});
    return id;
}

oryn::ListenerId ScriptHost::listen(std::shared_ptr<Later> later, oryn::Event::Type type, EntityId only, oryn::ListenerId id) {
    auto       own  = std::make_shared<oryn::ListenerId>(id);
    const auto call = [this, later, own](const oryn::Event& e) {
        const Call call(later->host, later->folder);
        if (!(*later)(toPython(e, 0))) runtime_.game().off(*own);  // once is enough
    };
    if (id) runtime_.addListener(id, type, only, call);
    else *own = only ? runtime_.game().on(type, runtime_.game().entity(only), call) : runtime_.game().on(type, call);
    if (*own) keep({later, 0, *own, type, only});
    return *own;
}
oryn::ListenerId ScriptHost::on(oryn::Event::Type type, EntityId only, nb::handle f) { return listen(std::make_shared<Later>(f), type, only); }

// ---- Saved games ----

nb::object ScriptHost::sharedData() {
    if (data_.is_valid()) return data_;
    data_ = nb::dict();
    if (kept_.is_null()) return data_;
    auto [functions, data, problems] = nb::cast<std::tuple<nb::object, nb::object, std::vector<std::string>>>(helper("_restore")(std::exchange(kept_, nullptr).dump(), nb::list()));
    data_ = data;
    for (const std::string& p : problems) runtime_.game().log(p);
    return data_;
}
void ScriptHost::setSharedData(nb::handle dict) {
    if (!nb::isinstance<nb::dict>(dict)) throw nb::type_error("game.data must be a dict");
    kept_ = nullptr;
    data_ = nb::borrow(dict);
}

ScriptHost::json ScriptHost::encode(const std::vector<Instance*>& instances, const std::vector<std::shared_ptr<Later>>& functions, nb::handle tasks, bool carry, std::vector<std::string>& problems) {
    const Call call(this, {});
    try {
        nb::list scripts, callbacks;
        for (const Instance* i : instances) scripts.append(i->self);
        for (const auto& f : functions) callbacks.append(nb::borrow(f->f));
        const auto [text, found] = nb::cast<std::pair<std::string, std::vector<std::string>>>(helper("_save")(scripts, callbacks, sharedData(), carry, tasks));
        problems.insert(problems.end(), found.begin(), found.end());
        return jsontext::parse<json>(text);
    } catch (nb::python_error& e) {
        e.restore();
        throw std::runtime_error("the values of the scripts cannot be saved: " + takeProblem().summary);
    }
}

ScriptHost::json ScriptHost::data(std::vector<std::string>& problems) {
    if (!data_.is_valid()) return kept_;
    try {
        return encode({}, {}, nb::list(), true, problems);
    } catch (const std::exception& e) {
        problems.push_back(e.what());
        return nullptr;
    }
}

ScriptHost::json ScriptHost::save(std::vector<std::string>& problems) {
    std::vector<Instance*> running;
    json                   instances = json::array(), timers = json::array(), listeners = json::array();
    for (const auto& i : instances_) {
        const Scripts* scripts = i->gone || !i->self.is_valid() ? nullptr : scriptsOf(i->entity);
        if (!scripts) continue;
        const auto file = std::find_if(scripts->files.begin(), scripts->files.end(), [&](const ScriptFile& f) { return f.path == i->file.path; });
        if (file == scripts->files.end()) continue;
        running.push_back(i.get());
        instances.push_back({{"entity", i->entity}, {"file", file - scripts->files.begin()}});
    }
    std::vector<std::shared_ptr<Later>> functions;
    for (const Registered& r : registered_) {
        auto f = r.f.lock();
        if (!f) continue;
        // File names in it are relative to its script.
        const auto from = std::find_if(running.begin(), running.end(), [&](const Instance* i) { return i->module->folder == f->folder; });
        json       j    = {{"script", from == running.end() ? json() : json(from - running.begin())}};
        if (r.timer) {
            const auto t = runtime_.timer(r.timer);
            if (!t) continue;
            j["id"]       = r.timer;
            j["due"]      = t->due;
            j["interval"] = t->interval;
        } else {
            j["id"]    = r.listener;
            j["event"] = oryn::eventTypeName(r.type);
            j["only"]  = r.only;
        }
        j["function"] = functions.size();
        functions.push_back(std::move(f));
        (r.timer ? timers : listeners).push_back(std::move(j));
    }
    nb::object tasks;  // each with the number of the script that has begun it, or -1. Python may not even run
    if (!tasks_.empty()) stopTasks(false);
    if (!tasks_.empty()) {
        const Call call(this, {});
        nb::list   list;
        for (const RunningTask& t : tasks_) {
            const auto from = std::find_if(running.begin(), running.end(), [&](const Instance* i) { return i->asleep == t.next->asleep; });
            list.append(nb::make_tuple(from == running.end() ? -1 : static_cast<int>(from - running.begin()), t.task));
        }
        tasks = list;
    }
    const bool any = !running.empty() || !functions.empty() || !tasks_.empty() || data_.is_valid();
    json       state;
    if (any) state = encode(running, functions, tasks.is_valid() ? tasks : nb::object(nb::list()), false, problems);
    return {{"instances", std::move(instances)}, {"timers", std::move(timers)}, {"listeners", std::move(listeners)}, {"state", std::move(state)}, {"kept", any ? json() : kept_}};
}

// Gives the scripts their values back. `made` are those that were saved, by number; null if the entity or the file is gone.
void ScriptHost::restore(const json& saved, std::vector<Instance*>& made) {
    const json& state = saved.at("state");
    if (state.is_null()) return;
    const Call call(this, {});
    nb::list   scripts;
    for (const Instance* i : made) scripts.append(i && i->self.is_valid() ? i->self : nb::none());
    auto [functions, data, problems] = nb::cast<std::tuple<std::vector<nb::object>, nb::object, std::vector<std::string>>>(helper("_restore")(state.dump(), scripts));
    data_ = data;
    for (const std::string& p : problems) runtime_.game().log(p);
    for (const auto& [script, task] : nb::cast<std::vector<std::pair<int, nb::object>>>(helper("_restore_tasks")(state.dump()))) {
        const Instance* from = script < 0 ? nullptr : made.at(static_cast<size_t>(script));
        if (script >= 0 && !from) continue;
        keepTask(task);
        Later& next = *tasks_.back().next;
        if (from) next.asleep = from->asleep, next.folder = from->module ? from->module->folder : std::filesystem::path();
    }
    const auto later = [&](const json& j) -> std::shared_ptr<Later> {
        const nb::object f = functions.at(j.at("function").get<size_t>());
        if (f.is_none()) return nullptr;
        const Instance* from = j.at("script").is_null() ? nullptr : made.at(j.at("script").get<size_t>());
        auto made_ = std::make_shared<Later>(f, from && from->module ? from->module->folder : std::filesystem::path(), this);
        for (const Instance* i : made) if (i && PyMethod_Check(f.ptr()) && PyMethod_GET_SELF(f.ptr()) == i->self.ptr()) made_->asleep = i->asleep;
        return made_;
    };
    for (const json& j : saved.at("timers")) {
        const auto f = later(j);
        if (!f) continue;
        const auto  id = j.at("id").get<oryn::TimerId>();
        const float interval = j.at("interval").get<float>();
        runtime_.addTimer(id, {j.at("due").get<double>(), interval}, interval > 0.0f ? again(f, id) : once(f, id));
        keep({f, id, 0});
    }
    for (const json& j : saved.at("listeners")) {
        const auto f = later(j);
        for (int t = 0; f && t < static_cast<int>(oryn::Event::Type::Count); ++t) {
            const auto type = static_cast<oryn::Event::Type>(t);
            if (j.at("event") == oryn::eventTypeName(type)) listen(f, type, j.at("only").get<EntityId>(), j.value("id", oryn::ListenerId(0)));
        }
    }
}

void ScriptHost::start(const json& data, const json* saved) {
    if (saved && saved->is_null()) saved = nullptr;
    kept_ = saved ? saved->at("kept") : data;
    std::vector<EntityId> ids;
    const Scene&          scene = runtime_.scene();
    for (const entt::entity e : scene.entities()) if (scene.has<Scripts>(e)) ids.push_back(scene.id(e));
    if (ids.empty() && (!saved || saved->at("state").is_null())) return;
    std::string error;
    if (scripting::start(error)) {
        const Call call(this, {});
        try {
            helper("_forget_modules")();
        } catch (const nb::python_error&) {
        }
    }
    // All exist before the first one starts, so that they can find each other.
    std::vector<Instance*> made, before;
    const auto             make = [&](EntityId id, const ScriptFile& file) {
        instances_.push_back(std::make_unique<Instance>());
        Instance& i = *instances_.back();
        i.entity    = id;
        i.file      = file;
        byEntity_[id].push_back(&i);
        made.push_back(&i);
        return &i;
    };
    if (saved) {  // in the order in which they ran
        for (const json& j : saved->at("instances")) {
            const auto     id      = j.at("entity").get<EntityId>();
            const Scripts* scripts = scriptsOf(id);
            const auto     n       = j.at("file").get<size_t>();
            before.push_back(scripts && n < scripts->files.size() ? make(id, scripts->files[n]) : nullptr);
            if (before.back() && scene.findById(id) == entt::null) before.back()->asleep->away = true;
        }
    }
    for (const EntityId id : ids) {
        for (const ScriptFile& file : scene.find<Scripts>(scene.findById(id))->files) {
            if (file.path.empty()) continue;
            const auto& there = byEntity_[id];
            if (saved && std::any_of(there.begin(), there.end(), [&](const Instance* i) { return i->file.path == file.path; })) continue;
            make(id, file);
        }
    }
    const Depth depth(depth_);
    for (Instance* i : made) create(*i);
    if (saved) {
        try {
            restore(*saved, before);
        } catch (nb::python_error& e) {
            e.restore();
            report(0, takeProblem());
        }
        for (Instance* i : before) if (i) i->started = true;
        for (Instance* i : before) if (i && !i->gone) i->loadMissed = i->asleep->away, call(*i, Load);
    }
    for (Instance* i : made) {
        begin(*i);
    }
}

const Scripts* ScriptHost::scriptsOf(EntityId entity) const {
    const Scene&       scene = runtime_.scene();
    const entt::entity e     = scene.findById(entity);
    if (e != entt::null) return scene.find<Scripts>(e);
    const EntityData* away = runtime_.areas().find(entity);
    return away && away->get<Scripts>() ? &*away->get<Scripts>() : nullptr;
}

void ScriptHost::away(EntityId entity, bool away) {
    const auto it = byEntity_.find(entity);
    if (it == byEntity_.end()) return;
    const std::vector<Instance*> list = it->second;
    for (Instance* i : list) i->asleep->away = away;
    if (away) return;
    const Depth depth(depth_);
    for (Instance* i : list) if (std::exchange(i->loadMissed, false)) call(*i, Load);
}

// Follows the component of an entity, which is new or has changed.
void ScriptHost::changed(EntityId entity) {
    const Scene&       scene = runtime_.scene();
    const entt::entity e     = scene.findById(entity);
    const Scripts*     want  = e == entt::null ? nullptr : scene.find<Scripts>(e);
    const auto         known = byEntity_.find(entity);
    if (!want && known == byEntity_.end()) return;
    std::vector<Instance*>  before = known == byEntity_.end() ? std::vector<Instance*>{} : known->second, now, made;
    const std::vector<ScriptFile> files = want ? want->files : std::vector<ScriptFile>{};
    for (const ScriptFile& file : files) {
        if (file.path.empty()) continue;
        const auto it = std::find_if(before.begin(), before.end(), [&](const Instance* i) { return i->file.path == file.path; });
        if (it == before.end()) {
            instances_.push_back(std::make_unique<Instance>());
            Instance& i = *instances_.back();
            i.entity    = entity;
            i.file      = file;
            now.push_back(&i);
            made.push_back(&i);
            continue;
        }
        Instance& i = **it;
        before.erase(it);
        now.push_back(&i);
        if (i.file.values == file.values) continue;
        const auto old = std::exchange(i.file.values, file.values);
        if (!i.self.is_valid()) continue;
        const Call call(this, i.module->folder);
        try {
            assign(i, old);
        } catch (nb::python_error& error) {
            error.restore();
            fail(i, takeProblem());
        }
    }
    for (Instance* i : before) {
        i->gone = i->asleep->gone = true;
        swept_  = false;
    }
    byEntity_[entity] = now;
    for (Instance* i : made) create(*i);
    for (Instance* i : made) begin(*i);
    if (now.empty()) byEntity_.erase(entity);
    sweep();
}

void ScriptHost::remoteChanged(EntityId entity) {
    const auto it = byEntity_.find(entity);
    if (it == byEntity_.end()) return;
    const std::vector<Instance*> list = it->second;
    {
        const Depth depth(depth_);
        for (Instance* i : list) {
            if (!i->module) continue;
            const Call call(this, i->module->folder);
            sleep(*i);
        }
        for (Instance* i : list) begin(*i);
    }
    sweep();
}

ScriptHost::json ScriptHost::shared(EntityId entity) {
    const auto it = byEntity_.find(entity);
    if (it == byEntity_.end()) return nullptr;
    json all;
    for (size_t n = 0; n < it->second.size(); ++n) {
        Instance& i = *it->second[n];
        if (i.shares.empty() || !i.self.is_valid() || i.gone) continue;
        const Call call(this, i.module->folder);
        for (const std::string& name : i.shares) {
            try {
                if (PyObject_HasAttrString(i.self.ptr(), name.c_str())) all[std::to_string(n)][name] = toShared(nb::getattr(i.self, name.c_str()));
            } catch (const std::exception& e) {
                const std::string what = e.what();
                PyErr_Clear();
                Problem p{files::fileName(i.file.path) + ": self." + name + " cannot be shared with the other players: " + what, ""};
                report(entity, p);
                std::erase(i.shares, std::string(name));  // once is enough
                break;
            }
        }
    }
    return all;
}

ScriptHost::json ScriptHost::value(EntityId entity, const std::string& name) {
    // Entities by their name, everything else as JSON; what has no such form as Python prints it.
    const auto plain = [](nb::handle v) -> json {
        if (nb::isinstance<PyEntity>(v)) {
            const oryn::Entity e = nb::inst_ptr<PyEntity>(v)->get();
            return e.exists() ? json(e.name()) : json();
        }
        try {
            return toJson(v);
        } catch (const std::exception&) {
            PyErr_Clear();
            return nb::cast<std::string>(nb::str(v));
        }
    };
    if (!entity) {
        const Call       call(this, {});
        const nb::object data = sharedData();
        const nb::str    key(name.c_str());
        return PyDict_Contains(data.ptr(), key.ptr()) == 1 ? plain(data[key]) : json();
    }
    const auto it = byEntity_.find(entity);
    if (it == byEntity_.end()) return nullptr;
    for (Instance* i : it->second) {
        if (!i->self.is_valid() || i->gone || !PyObject_HasAttrString(i->self.ptr(), name.c_str())) continue;
        const Call call(this, i->module->folder);
        return plain(nb::getattr(i->self, name.c_str()));
    }
    return nullptr;
}

void ScriptHost::share(EntityId entity, const json& values) {
    if (!byEntity_.count(entity)) changed(entity);  // created just now
    const auto it = byEntity_.find(entity);
    if (it == byEntity_.end() || !values.is_object()) return;
    const std::vector<Instance*> list = it->second;
    for (size_t n = 0; n < list.size(); ++n) {
        Instance&  i     = *list[n];
        const auto given = values.find(std::to_string(n));
        if (given == values.end() || !given->is_object() || !i.self.is_valid()) continue;
        const Call call(this, i.module->folder);
        for (const auto& [name, value] : given->items()) {
            if (std::find(i.shares.begin(), i.shares.end(), name) == i.shares.end()) continue;  // only what the script has asked for
            try {
                nb::setattr(i.self, name.c_str(), fromShared(value));
            } catch (nb::python_error& e) {
                e.restore();
                fail(i, takeProblem());
            }
        }
    }
}

void ScriptHost::sweep() {
    if (swept_ || depth_ > 0) return;
    // The methods of a script that is gone are not called any more.
    for (const Registered& r : registered_) {
        const auto f = r.listener ? r.f.lock() : nullptr;
        if (!f || !PyMethod_Check(f->f)) continue;
        const PyObject* const self = PyMethod_GET_SELF(f->f);
        if (std::any_of(instances_.begin(), instances_.end(), [&](const auto& i) { return i->gone && i->self.ptr() == self; })) runtime_.game().off(r.listener);
    }
    std::erase_if(instances_, [](const std::unique_ptr<Instance>& i) { return i->gone; });
    swept_ = true;
}

bool ScriptHost::steps() const {
    return std::any_of(instances_.begin(), instances_.end(), [](const auto& i) { return i->callbacks[FixedUpdate].is_valid() && !i->gone; });
}
void ScriptHost::step(float seconds) {
    std::string error;
    if (scripting::start(error)) callEach(FixedUpdate, seconds);
}

void ScriptHost::update(float deltaSeconds) {
    PROFILE("Scripts");
    if (instances_.empty() && tasks_.empty()) return;
    std::string error;
    if (!scripting::start(error)) return;
    callEach(Update, deltaSeconds);
    updateTasks();
}

void ScriptHost::callEach(Callback callback, float deltaSeconds) {
    {
        const Depth      depth(depth_);
        const nb::float_ dt(static_cast<double>(deltaSeconds));
        for (size_t n = 0; n < instances_.size(); ++n) {  // scripts may add some
            Instance& i = *instances_[n];
            // Its entity may have been removed in this frame, by a timer or another script; on_destroy() comes later.
            if (!i.gone && i.callbacks[callback].is_valid() && runtime_.scene().findById(i.entity) != entt::null) call(i, callback, dt);
        }
    }
    sweep();
}

void ScriptHost::event(const oryn::Event& e) {
    using T = oryn::Event::Type;
    if (e.type == T::Created) return changed(e.entity);
    if (byEntity_.empty()) return;
    const Callback general = e.type == T::Setting ? Setting : e.type == T::Connected ? Connected : e.type == T::Disconnected ? Disconnected : e.type == T::PlayerJoin ? PlayerJoin
                             : e.type == T::PlayerLeave ? PlayerLeave : e.type == T::Message ? Message : kCallbacks;
    if (general != kCallbacks) {  // concerns everybody
        {
            const Depth depth(depth_);
            nb::object  argument;
            for (size_t n = 0; n < instances_.size(); ++n) {
                Instance& i = *instances_[n];
                if (i.gone || !i.callbacks[general].is_valid()) continue;
                if (!argument.is_valid()) {
                    const Call call(this, i.module->folder);
                    argument = toPython(e, 0);
                }
                call(i, general, argument);
            }
        }
        return sweep();
    }
    Callback callback;
    switch (e.type) {
        case T::CollisionBegin: callback = CollisionBegin; break;
        case T::CollisionEnd: callback = CollisionEnd; break;
        case T::TriggerEnter: callback = TriggerEnter; break;
        case T::TriggerExit: callback = TriggerExit; break;
        case T::Animation: callback = Animation; break;
        case T::SoundEnd: callback = SoundEnd; break;
        case T::JointBreak: callback = JointBreak; break;
        case T::Arrive: callback = Arrive; break;
        case T::Click: callback = Click; break;
        case T::Change: callback = Change; break;
        case T::Destroyed: callback = Destroy; break;
        default: return;
    }
    std::vector<EntityId> sides{e.entity};
    if (callback == Click || callback == Change) {  // a menu hears of its buttons
        const Scene& scene = runtime_.scene();
        for (entt::entity x = scene.findById(e.entity); x != entt::null && scene.parent(x) != entt::null; x = scene.parent(x)) sides.push_back(scene.id(scene.parent(x)));
    } else if (e.other != e.entity) sides.push_back(e.other);
    for (const EntityId side : sides) {
        const auto it = side ? byEntity_.find(side) : byEntity_.end();
        if (it == byEntity_.end()) continue;
        const std::vector<Instance*> list = it->second;
        const Depth                  depth(depth_);
        nb::object                   argument;
        for (Instance* i : list) {
            if (!i->callbacks[callback].is_valid()) continue;
            if (callback != Destroy && !argument.is_valid()) {
                const Call call(this, i->module->folder);
                argument = toPython(e, side);
            }
            call(*i, callback, argument);
        }
        if (callback == Destroy) {
            for (Instance* i : list) i->gone = i->asleep->gone = true;
            byEntity_.erase(side);
            swept_ = false;
        }
    }
    sweep();
}

void ScriptHost::reload() {
    std::string error;
    if (instances_.empty() || !scripting::start(error)) return;
    {
        const Call call(this, {});
        try {
            helper("_forget_modules")();
        } catch (const nb::python_error&) {
        }
    }
    std::unordered_map<std::string, Module> old;
    std::swap(old, modules_);
    const Depth depth(depth_);
    for (size_t n = 0; n < instances_.size(); ++n) {
        Instance& i = *instances_[n];
        if (i.gone) continue;
        const bool first = !modules_.count(i.file.path);
        Module&    m     = load(i.file.path);
        i.module         = &m;
        if (!m.type.is_valid()) {  // what ran before goes on, but the user has to know
            if (!i.self.is_valid()) i.problem = m.problem;
            if (first) report(i.entity, m.problem);
            continue;
        }
        i.problem = {};
        if (!i.self.is_valid()) {
            create(i);
            i.started = false;
            begin(i);
            continue;
        }
        const Call call(this, m.folder);
        try {
            helper("_rebase")(i.self, m.type);
            bind(i);
            assign(i, {});
        } catch (nb::python_error& e) {
            e.restore();
            fail(i, takeProblem());
        }
    }
    // Timers and listeners that are there already call the new functions as well.
    for (const Registered& r : registered_) {
        const auto f = r.f.lock();
        if (!f) continue;
        try {
            const nb::object now = helper("_renewed")(nb::handle(f->f));
            Py_INCREF(now.ptr());
            Py_DECREF(std::exchange(f->f, now.ptr()));
        } catch (const nb::python_error&) {  // it stays as it was
        }
    }
}

nb::object ScriptHost::find(EntityId entity, const std::string& className) {
    if (!byEntity_.count(entity)) changed(entity);  // created just now
    const auto it = byEntity_.find(entity);
    if (it == byEntity_.end()) return nb::none();
    for (const Instance* i : it->second) {
        if (!i->self.is_valid()) continue;
        if (className.empty() || className == nb::cast<std::string>(i->self.type().attr("__name__"))) return i->self;
    }
    return nb::none();
}

std::vector<ScriptRunner::Status> ScriptHost::status() const {
    std::vector<Status> list;
    for (const auto& i : instances_) if (!i->gone) list.push_back({i->entity, i->file.path, i->problem.summary, i->problem.details});
    return list;
}

}  // namespace scripting
