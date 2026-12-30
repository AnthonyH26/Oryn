#pragma once

#include "scene/Scene.h"

#include <nlohmann/json.hpp>

#include <deque>
#include <list>
#include <unordered_map>
#include <vector>

// Decides how many particles the ParticleEmitters of a scene send out and when. Where they are is only known to the GPU:
// the Renderer moves them (particles.comp) and draws them. Each emitter has a ring of places in one large buffer. Particles
// are born in order, so the ones that may still live are always the latest ones, and nobody has to look for free places.
class Particles {
public:
    // ---- Must match shaders/particles.glsl ----
    struct Emitter {
        glm::vec4  rotation;   // quaternion of the entity
        glm::vec4  position;   // w = its scale
        glm::vec4  area;       // half of the box in which particles start; w = seconds since the last frame
        glm::vec4  gravity;    // m/s²; w = drag
        glm::vec4  motion;     // speed, cosine of half the spread, turbulence, variation
        glm::vec4  look;       // size at first and at last, stretch, spin in radians per second
        glm::vec4  color;      // linear; w = opacity
        glm::vec4  endColor;   // w = part of the life in which it appears
        glm::vec4  misc;       // life in seconds, additive, detail, lit
        glm::uvec4 ring;       // first place, number of places (a power of two), number of the oldest particle, how many
        glm::uvec4 extra;      // first birth, births, texture, 1 = the particles move with the entity
        glm::vec4  hit;        // what happens when they hit something (ParticleEmitter::Hit), how high they bounce
    };
    // Particles that were born since the last frame, one after the other.
    struct Birth {
        glm::vec4  from, fromRotation;  // where the emitter was at the first one; w = how long ago that was
        glm::vec4  to, toRotation;      // and at the last one
        glm::uvec4 which;               // the first one, counted from the oldest particle of the ring; how many
    };
    // --------------------------------------------
    struct Draw {
        uint32_t  emitter = 0;  // index in Frame::emitters
        glm::vec3 center{0.0f}, position{0.0f};
        float     radius = 0.0f;  // of a sphere around all of them
        EntityId  entity = 0;
    };
    struct Frame {
        std::vector<Emitter>    emitters;  // textures are ids of the TextureLibrary, not yet places in the shader's table
        std::vector<Birth>      births;
        std::vector<glm::uvec2> groups;    // for each group of kGroup particles: emitter, first one counted from the oldest
        std::vector<Draw>       draws;
        uint32_t                places = 0;  // that the buffer needs
        uint32_t                alive  = 0;  // at most
        bool                    moves  = false;  // false: nothing has happened since the last frame
    };
    static constexpr uint32_t kGroup = 64, kMostPlaces = 1u << 20, kMostOfOne = 1u << 18;

    // After time has passed. Emitters that are gone leave their particles behind if `linger`, and otherwise take them along.
    void update(const Scene& scene, float deltaSeconds, bool linger);
    // So many at once, in addition to the others. The entity must have a ParticleEmitter, but may be destroyed right afterwards.
    void burst(const Scene& scene, entt::entity e, int count);
    void restart(EntityId id);  // as if it became active only now
    void clear();

    // Everything since the last call, for the GPU.
    Frame    take();
    uint32_t alive() const;              // at most
    uint32_t alive(EntityId id) const;

    // How long each one has been running. After restore(), as many particles are there again as if it had never stopped.
    nlohmann::ordered_json save() const;
    void                   restore(const nlohmann::ordered_json& j);

private:
    struct Pending {
        WorldTransform from, to;
        float          fromTime = 0.0f, toTime = 0.0f;  // since the last take(); negative: before it
        uint64_t       count = 0;
    };
    // Particles of about the same age.
    struct Group {
        double    until = 0.0;  // when the last one is gone
        uint32_t  count = 0;
        glm::vec3 low, high;    // where the emitter was
    };
    struct State {
        EntityId             id     = 0;
        uint32_t             first  = 0, places = 0;
        uint32_t             next   = 0;  // number of the next particle
        uint32_t             alive  = 0;
        float                since  = 0.0f;  // seconds since the last take()
        std::vector<Pending> births;
        std::deque<Group>    groups;
        ParticleEmitter      emitter;
        WorldTransform       at;
        bool                 gone    = false;  // sends out nothing any more
        bool                 starved = false;  // there was not enough room for a larger ring
    };
    struct Clock {
        bool   active = false;
        double time = 0.0;   // since it was switched on
        float  part = 0.0f;  // of the next particle
        double restored = -1.0;  // the time from a saved game
        State* state = nullptr;  // where new particles go
    };

    void     emit(State& s, const WorldTransform& from, const WorldTransform& to, float fromAge, float toAge, uint32_t count);
    void     expire(State& s);
    bool     place(State& s, uint32_t places);
    State&   stateFor(Clock& clock, const ParticleEmitter& p, EntityId id, uint32_t fresh, uint32_t atOnce);

    double                              time_ = 0.0;
    float                               gravity_ = 9.81f;  // of the scene
    std::list<State>                    states_;
    std::unordered_map<EntityId, Clock> clocks_;
};
