#pragma once

#include "script/Python.h"

#include <memory>
#include <unordered_map>

namespace scripting {

// In multiplayer games, most scripts of shared entities only run on the server.
struct Sleep {
    bool     now        = false;  // it runs there, not here
    bool     everywhere = false;  // it says that it runs on all computers
    bool     away       = false;  // its area is not in the scene; see Areas
    bool     gone       = false;  // the script has been removed
    EntityId entity     = 0;
};

// A function that a script wants to be called later.
struct Later {
    PyObject*             f;
    std::filesystem::path folder;
    ScriptHost*           host;
    std::shared_ptr<Sleep> asleep;  // of the script that wanted it, if any: then it is not called

    explicit Later(nb::handle function);
    Later(nb::handle function, std::filesystem::path inFolder, ScriptHost* host);
    ~Later() { Py_DECREF(f); }
    Later(const Later&)            = delete;
    Later& operator=(const Later&) = delete;

    bool        idle() const { return asleep && (asleep->now || asleep->away); }
    bool operator()(nb::handle argument = {}) const;  // false after an error, which has been reported
};

// Runs the scripts of one game.
class ScriptHost final : public ScriptRunner {
public:
    explicit ScriptHost(Runtime& runtime);
    ~ScriptHost() override;

    void                start(const json& data, const json* saved) override;
    json                data(std::vector<std::string>& problems) override;
    json                save(std::vector<std::string>& problems) override;
    void                update(float deltaSeconds) override;
    bool                steps() const override;
    void                step(float seconds) override;
    void                event(const oryn::Event& e) override;
    void                changed(EntityId entity) override;
    void                away(EntityId entity, bool away) override;
    void                remoteChanged(EntityId entity) override;
    json                shared(EntityId entity) override;
    void                share(EntityId entity, const json& values) override;
    void                called(EntityId entity, size_t script, const std::string& function, const json& arguments, uint32_t from) override;
    json                value(EntityId entity, const std::string& name) override;
    void                reload() override;
    std::vector<Status> status() const override;

    Runtime&   runtime() { return runtime_; }
    uint32_t   serial() const { return serial_; }
    nb::object find(EntityId entity, const std::string& className);  // the running script, or None
    void       report(EntityId entity, const Problem& problem);

    // A function with @on_server and the like is called: whether to do it here. If not only here, it has told the others.
    bool     route(nb::handle self, const std::string& function, const std::string& where, bool anybody, nb::handle arguments);
    uint32_t caller() const { return caller_; }  // the player who has called what runs now; 0 = nobody elsewhere
    bool     forEverybody() const;               // the script that runs now is one that only the server runs

    // Timers and listeners of scripts, which go on in saved games.
    oryn::TimerId after(float seconds, nb::handle f);
    oryn::TimerId every(float seconds, nb::handle f);
    oryn::ListenerId on(oryn::Event::Type type, EntityId only, nb::handle f);
    void          keepTask(nb::handle task);  // a Task of Helpers.py that has begun: goes on in each frame until it is done
    nb::object    sharedData();  // game.data: a dict that is kept when the scene changes
    void          setSharedData(nb::handle dict);

private:
    enum Callback { Start, Update, FixedUpdate, CollisionBegin, CollisionEnd, TriggerEnter, TriggerExit, Animation, SoundEnd, JointBreak, Arrive, Click, Change, Setting, Connected, Disconnected, PlayerJoin, PlayerLeave, Message, Load, Destroy, kCallbacks };
    static const char* const kNames[kCallbacks];

    struct Module {
        std::filesystem::path folder;
        nb::object            type;  // the class
        Problem               problem;
    };
    struct Instance {
        EntityId    entity = 0;
        ScriptFile  file;
        Module*     module = nullptr;
        nb::object  self;
        nb::object  callbacks[kCallbacks];
        bool        started = false, gone = false, loadMissed = false;  // on_load() has to wait
        Problem     problem;  // it has stopped, if there is one
        std::shared_ptr<Sleep>    asleep = std::make_shared<Sleep>();  // runs on the server instead
        std::vector<std::string> shares;  // attributes that everybody has
    };

    struct Registered {
        std::weak_ptr<Later> f;  // gone when the timer is
        oryn::TimerId        timer = 0;  // 0: a listener
        oryn::ListenerId     listener = 0;
        oryn::Event::Type    type  = oryn::Event::Type::Log;
        EntityId             only  = 0;
    };
    const Scripts*        scriptsOf(EntityId entity) const;  // also of one whose area is away
    std::function<void()> once(std::shared_ptr<Later> f, oryn::TimerId id);
    std::function<void()> again(std::shared_ptr<Later> f, oryn::TimerId id);
    oryn::ListenerId      listen(std::shared_ptr<Later> f, oryn::Event::Type type, EntityId only, oryn::ListenerId id = 0);  // 0 = a new one
    struct RunningTask {
        nb::object             task;
        std::shared_ptr<Later> next;  // does what is due now
    };
    void                  updateTasks();
    void                  stopTasks(bool all);  // or only those of scripts that are gone
    void                  callEach(Callback callback, float seconds);
    void                  keep(Registered r);
    void                  restore(const json& saved, std::vector<Instance*>& made);
    json                  encode(const std::vector<Instance*>& instances, const std::vector<std::shared_ptr<Later>>& functions, nb::handle tasks, bool carry, std::vector<std::string>& problems);

    Module& load(const std::string& path);
    void    create(Instance& i);
    void    bind(Instance& i);
    void    assign(Instance& i, const std::map<std::string, ScriptValue>& before);
    void    call(Instance& i, Callback callback, nb::handle argument = {});
    void    fail(Instance& i, Problem problem);
    void    begin(Instance& i);  // unless it is asleep or has begun already
    void    sleep(Instance& i);  // if the server decides about its entity
    void    sweep();

    Runtime&                                              runtime_;
    uint32_t                                              serial_;
    std::unordered_map<std::string, Module>               modules_;    // by path
    std::vector<std::unique_ptr<Instance>>                instances_;  // in the order in which they run
    std::unordered_map<EntityId, std::vector<Instance*>>  byEntity_;
    std::vector<RunningTask>                              tasks_;
    std::vector<Registered>                               registered_;
    size_t                                                registeredLimit_ = 64;  // to clear away what is gone
    nb::object                                            data_;     // game.data, once somebody has asked for it
    json                                                  kept_;     // until then
    bool                                                  swept_ = true;
    std::shared_ptr<Sleep>                                 running_;  // `asleep` of the script that runs now
    uint32_t                                              caller_ = 0;
    friend struct Later;
    int                                                   depth_ = 0;  // of loops over the instances
};

}  // namespace scripting
