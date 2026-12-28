#pragma once

#include "script/Python.h"

#include <memory>
#include <unordered_map>

namespace scripting {

// Runs the scripts of one game.
class ScriptHost final : public ScriptRunner {
public:
    explicit ScriptHost(Runtime& runtime);
    ~ScriptHost() override;

    void                start() override;
    void                update(float deltaSeconds) override;
    void                event(const oryn::Event& e) override;
    void                changed(EntityId entity) override;
    void                reload() override;
    std::vector<Status> status() const override;

    Runtime&   runtime() { return runtime_; }
    uint32_t   serial() const { return serial_; }
    nb::object find(EntityId entity, const std::string& className);  // the running script, or None
    void       report(EntityId entity, const Problem& problem);

private:
    enum Callback { Start, Update, CollisionBegin, CollisionEnd, TriggerEnter, TriggerExit, Animation, SoundEnd, Destroy, kCallbacks };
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
        bool        started = false, gone = false;
        Problem     problem;  // it has stopped, if there is one
    };

    Module& load(const std::string& path);
    void    create(Instance& i);
    void    bind(Instance& i);
    void    assign(Instance& i, const std::map<std::string, ScriptValue>& before);
    void    call(Instance& i, Callback callback, nb::handle argument = {});
    void    fail(Instance& i, Problem problem);
    void    sweep();

    Runtime&                                              runtime_;
    uint32_t                                              serial_;
    std::unordered_map<std::string, Module>               modules_;    // by path
    std::vector<std::unique_ptr<Instance>>                instances_;  // in the order in which they run
    std::unordered_map<EntityId, std::vector<Instance*>>  byEntity_;
    bool                                                  swept_ = true;
    int                                                   depth_ = 0;  // of loops over the instances
};

}  // namespace scripting
