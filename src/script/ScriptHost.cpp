#include "script/ScriptHost.h"

#include "assets/Files.h"
#include "scene/Scene.h"
#include "script/Scripting.h"

#include <nanobind/stl/string.h>

#include <algorithm>

namespace scripting {

const char* const ScriptHost::kNames[kCallbacks] = {"start", "update", "on_collision", "on_collision_end", "on_trigger_enter",
                                                    "on_trigger_exit", "on_animation", "on_sound_end", "on_destroy"};

namespace {
uint32_t nextSerial = 1;

struct Depth {
    int& depth;
    explicit Depth(int& d) : depth(d) { ++depth; }
    ~Depth() { --depth; }
};
}  // namespace

ScriptHost::ScriptHost(Runtime& runtime) : runtime_(runtime), serial_(nextSerial++) {}

ScriptHost::~ScriptHost() {
    if (modules_.empty()) return;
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
        if (!p || p->value.index() != value.index()) continue;  // the script no longer has it
        if (const auto old = before.find(name); old != before.end() && old->second == value) continue;
        nb::object v = toPython(value, p->integer);
        if (PyObject_SetAttrString(i.self.ptr(), name.c_str(), v.ptr()) != 0) nb::raise_python_error();
    }
}

void ScriptHost::bind(Instance& i) {
    const nb::object found = helper("_callbacks")(i.self);
    for (int c = 0; c < kCallbacks; ++c) {
        nb::object f   = found[c];
        i.callbacks[c] = f.is_none() ? nb::object() : f;
    }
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
    if (!f || !i.problem.summary.empty()) return;
    const Depth depth(depth_);
    const Call  call(this, i.module->folder);
    PyObject*   result = argument.is_valid() ? PyObject_CallOneArg(f, argument.ptr()) : PyObject_CallNoArgs(f);
    if (result) Py_DECREF(result);
    else fail(i, takeProblem());
}

void ScriptHost::start() {
    std::vector<EntityId> ids;
    const Scene&          scene = runtime_.scene();
    for (const entt::entity e : scene.entities()) if (scene.has<Scripts>(e)) ids.push_back(scene.id(e));
    if (ids.empty()) return;
    std::string error;
    if (scripting::start(error)) {
        const Call call(this, {});
        try {
            helper("_forget_modules")();
        } catch (const nb::python_error&) {
        }
    }
    // All exist before the first one starts, so that they can find each other.
    std::vector<Instance*> made;
    for (const EntityId id : ids) {
        for (const ScriptFile& file : scene.find<Scripts>(scene.findById(id))->files) {
            if (file.path.empty()) continue;
            instances_.push_back(std::make_unique<Instance>());
            Instance& i = *instances_.back();
            i.entity    = id;
            i.file      = file;
            byEntity_[id].push_back(&i);
            made.push_back(&i);
        }
    }
    const Depth depth(depth_);
    for (Instance* i : made) create(*i);
    for (Instance* i : made) {
        if (i->started || i->gone) continue;
        i->started = true;
        call(*i, Start);
    }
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
        i->gone = true;
        swept_  = false;
    }
    byEntity_[entity] = now;
    for (Instance* i : made) create(*i);
    for (Instance* i : made) {
        i->started = true;
        call(*i, Start);
    }
    if (now.empty()) byEntity_.erase(entity);
    sweep();
}

void ScriptHost::sweep() {
    if (swept_ || depth_ > 0) return;
    std::erase_if(instances_, [](const std::unique_ptr<Instance>& i) { return i->gone; });
    swept_ = true;
}

void ScriptHost::update(float deltaSeconds) {
    if (instances_.empty()) return;
    std::string error;
    if (!scripting::start(error)) return;
    {
        const Depth      depth(depth_);
        const nb::float_ dt(static_cast<double>(deltaSeconds));
        for (size_t n = 0; n < instances_.size(); ++n) {  // scripts may add some
            Instance& i = *instances_[n];
            if (!i.gone && i.callbacks[Update].is_valid()) call(i, Update, dt);
        }
    }
    sweep();
}

void ScriptHost::event(const oryn::Event& e) {
    using T = oryn::Event::Type;
    if (e.type == T::Created) return changed(e.entity);
    if (byEntity_.empty()) return;
    Callback callback;
    switch (e.type) {
        case T::CollisionBegin: callback = CollisionBegin; break;
        case T::CollisionEnd: callback = CollisionEnd; break;
        case T::TriggerEnter: callback = TriggerEnter; break;
        case T::TriggerExit: callback = TriggerExit; break;
        case T::Animation: callback = Animation; break;
        case T::SoundEnd: callback = SoundEnd; break;
        case T::Destroyed: callback = Destroy; break;
        default: return;
    }
    for (const EntityId side : {e.entity, e.other}) {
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
            for (Instance* i : list) i->gone = true;
            byEntity_.erase(side);
            swept_ = false;
        }
        if (e.entity == e.other) break;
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
            i.started = true;
            call(i, Start);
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
