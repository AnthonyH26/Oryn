#include "particles/Particles.h"
#include "core/Profile.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace {

constexpr size_t kMostBirths = 32;  // of an emitter in a frame; beyond that, they are put together

uint32_t placesFor(const ParticleEmitter& p, uint32_t more) {
    const double most = static_cast<double>(p.rate) * p.lifetime * 1.2 + p.burst + more + 8.0;
    return std::bit_ceil(static_cast<uint32_t>(std::clamp(most, 64.0, static_cast<double>(Particles::kMostOfOne))));
}

float scaleOf(const WorldTransform& t) { return std::max({std::abs(t.scale.x), std::abs(t.scale.y), std::abs(t.scale.z), 1e-4f}); }

glm::vec4 packed(const glm::quat& q) { return {q.x, q.y, q.z, q.w}; }
glm::vec3 linear(const glm::vec3& srgb) { return glm::pow(glm::max(srgb, glm::vec3(0.0f)), glm::vec3(2.2f)); }

}  // namespace

void Particles::restart(EntityId id) {
    if (const auto it = clocks_.find(id); it != clocks_.end()) it->second.active = false;
}

void Particles::clear() {
    states_.clear();
    clocks_.clear();
}

// Finds room for a ring among the others.
bool Particles::place(State& s, uint32_t places) {
    std::vector<std::pair<uint32_t, uint32_t>> used;
    used.reserve(states_.size());
    for (const State& o : states_) if (&o != &s && o.places) used.emplace_back(o.first, o.places);
    std::sort(used.begin(), used.end());
    for (; places >= 64; places /= 2) {
        uint32_t at = 0;
        for (const auto& [first, count] : used) {
            if (at + places <= first) break;
            at = first + count;
        }
        if (at + places > kMostPlaces) continue;
        s.first  = at;
        s.places = places;
        return true;
    }
    s.places = 0;
    return false;
}

// The ring for so many new particles, of which some are more than what the emitter usually sends out.
Particles::State& Particles::stateFor(Clock& clock, const ParticleEmitter& p, EntityId id, uint32_t fresh, uint32_t atOnce) {
    const uint32_t wanted = placesFor(p, atOnce);
    if (State* s = clock.state) {
        const bool small = s->alive + fresh > s->places && s->places < kMostOfOne && !s->starved;
        const bool large = s->places / 16 >= wanted || (s->alive == 0 && s->places / 4 >= wanted);
        if (s->places && !small && !large) return *s;
        // Its particles stay where they are until they are gone; new ones get a new ring.
        s->gone = true;
        if (s->alive == 0) s->places = 0;
    }
    State& s    = states_.emplace_back();
    s.id        = id;
    clock.state = &s;
    s.starved = !place(s, wanted) || s.places < wanted;
    return s;
}

void Particles::emit(State& s, const WorldTransform& from, const WorldTransform& to, float fromAge, float toAge, uint32_t count) {
    if (count == 0 || s.places == 0 || toAge >= s.emitter.lifetime) return;
    if (count > s.places) {  // the first ones would be overwritten at once
        fromAge = toAge + (fromAge - toAge) * static_cast<float>(s.places) / static_cast<float>(count);
        count   = s.places;
    }
    s.births.push_back({from, to, s.since - fromAge, s.since - toAge, count});
    if (s.births.size() > kMostBirths) {
        // Put the oldest ones together in pairs.
        std::vector<Pending> fewer;
        for (size_t i = 0; i < s.births.size(); i += 2) {
            fewer.push_back(s.births[i]);
            if (i + 1 == s.births.size()) break;
            fewer.back().to     = s.births[i + 1].to;
            fewer.back().toTime = s.births[i + 1].toTime;
            fewer.back().count += s.births[i + 1].count;
        }
        s.births = std::move(fewer);
    }
    s.next += count;
    s.alive += count;

    const double    until = time_ - toAge + s.emitter.lifetime;
    const glm::vec3 low = glm::min(from.position, to.position), high = glm::max(from.position, to.position);
    if (!s.groups.empty() && until - s.groups.back().until < s.emitter.lifetime / 16.0 && s.groups.back().count < s.places / 8 + 1) {
        Group& g = s.groups.back();
        g.until  = std::max(until, g.until);
        g.count += count;
        g.low    = glm::min(g.low, low);
        g.high   = glm::max(g.high, high);
    } else {
        s.groups.push_back({until, count, low, high});
    }
    while (s.alive > s.places) {  // the oldest ones have been overwritten
        Group&         g    = s.groups.front();
        const uint32_t less = std::min(g.count, s.alive - s.places);
        g.count -= less;
        s.alive -= less;
        if (g.count == 0) s.groups.pop_front();
    }
}

void Particles::expire(State& s) {
    while (!s.groups.empty() && s.groups.front().until <= time_) {
        s.alive -= s.groups.front().count;
        s.groups.pop_front();
    }
}

void Particles::burst(const Scene& scene, entt::entity e, int count) {
    const ParticleEmitter* p = scene.find<ParticleEmitter>(e);
    if (!p || count <= 0) return;
    const auto some = static_cast<uint32_t>(std::min(count, static_cast<int>(kMostOfOne)));
    State&     s    = stateFor(clocks_[scene.id(e)], *p, scene.id(e), some, some);
    s.emitter       = *p;
    s.at            = scene.world(e);
    emit(s, s.at, s.at, 0.0f, 0.0f, some);
}

void Particles::update(const Scene& scene, float deltaSeconds, bool linger) {
    PROFILE("Particles");
    const float dt = std::max(deltaSeconds, 0.0f);
    time_ += dt;
    gravity_ = scene.environment.gravity;
    for (State& s : states_) {
        s.since += dt;
        expire(s);
    }

    for (const auto [e, p] : scene.registry().view<const ParticleEmitter>().each()) {
        const EntityId       id    = scene.id(e);
        const WorldTransform now   = scene.world(e);
        Clock&               clock = clocks_[id];

        double   burst = 0.0, steady = 0.0;  // how many
        float    ran = 0.0f, ended = 0.0f;   // for how long it was on in this time, and how long ago it stopped
        if (p.active) {
            const double end = p.duration > 0.0f ? static_cast<double>(p.duration) : 1e30;
            double       before = clock.time;
            if (!clock.active) {
                clock.part = 0.0f;
                clock.time = std::max(clock.restored, 0.0);
                before     = p.warm ? -static_cast<double>(p.lifetime) : 0.0;  // as if it had been running already
                if (clock.restored < 0.0) burst += p.burst;
            }
            clock.time += dt;
            // Nobody sees those from longer ago.
            const double from = std::max(before, clock.time - p.lifetime), to = std::min(clock.time, end);
            ran               = static_cast<float>(std::max(to - from, 0.0));
            ended             = static_cast<float>(clock.time - to);
            const double wanted = static_cast<double>(p.rate) * ran + clock.part;
            steady              = std::floor(wanted);
            clock.part          = static_cast<float>(wanted - steady);
        } else {
            clock.time = 0.0;
        }
        clock.active   = p.active;
        clock.restored = -1.0;

        const auto     most   = static_cast<double>(kMostOfOne);
        const uint32_t some   = static_cast<uint32_t>(std::min(steady, most)), atOnce = static_cast<uint32_t>(std::min(burst, most));
        if (!clock.state && some + atOnce == 0) continue;
        State&               s      = stateFor(clock, p, id, some + atOnce, atOnce);
        const WorldTransform before = s.next ? s.at : now;
        s.emitter                   = p;
        s.at                        = now;
        emit(s, before, now, ended + ran, ended, some);
        emit(s, now, now, 0.0f, 0.0f, atOnce);
    }

    // What has become of the others?
    std::erase_if(clocks_, [&](const auto& c) {
        const entt::entity e = scene.findById(c.first);
        return e == entt::null || !scene.has<ParticleEmitter>(e);
    });
    std::erase_if(states_, [&](State& s) {
        const entt::entity     e = scene.findById(s.id);
        const ParticleEmitter* p = e == entt::null ? nullptr : scene.find<ParticleEmitter>(e);
        if (!p) {
            if (!linger) return true;
            s.gone = true;
        } else if (s.gone) {
            const float life   = s.emitter.lifetime;
            s.emitter          = *p;
            s.emitter.lifetime = life;
            s.at               = scene.world(e);
        }
        return s.gone && s.alive == 0;
    });
}

uint32_t Particles::alive() const {
    uint32_t n = 0;
    for (const State& s : states_) n += s.alive;
    return n;
}
uint32_t Particles::alive(EntityId id) const {
    uint32_t n = 0;
    for (const State& s : states_) if (s.id == id) n += s.alive;
    return n;
}

Particles::Frame Particles::take() {
    Frame f;
    for (State& s : states_) {
        f.places = std::max(f.places, s.first + s.places);
        if (s.alive == 0) {
            s.since = 0.0f;
            s.births.clear();
            continue;
        }
        const ParticleEmitter& p     = s.emitter;
        const float            scale = scaleOf(s.at);
        const glm::vec3        gravity = glm::vec3(0.0f, -gravity_ * p.gravity, 0.0f);
        Emitter                out{};
        out.rotation = packed(s.at.rotation);
        out.position = glm::vec4(s.at.position, scale);
        out.area     = glm::vec4(p.area * 0.5f * glm::abs(s.at.scale), s.since);
        out.gravity  = glm::vec4(p.attached ? glm::conjugate(s.at.rotation) * gravity : gravity, p.drag);
        out.motion   = {p.speed * scale, std::cos(glm::radians(std::clamp(p.spread, 0.0f, 360.0f) * 0.5f)), p.turbulence * scale, p.variation};
        out.look     = {p.size * scale, p.endSize * scale, p.stretch, glm::radians(p.spin)};
        out.color    = glm::vec4(linear(p.color) * p.brightness, p.opacity);
        out.endColor = glm::vec4(linear(p.endColor) * p.brightness, p.fadeIn);
        out.misc     = {p.lifetime, p.additive ? 1.0f : 0.0f, p.detail, p.lit ? 1.0f : 0.0f};
        out.ring     = {s.first, s.places, s.next - s.alive, s.alive};
        const auto index = static_cast<uint32_t>(f.emitters.size());

        // Those that have been overwritten or are gone before anyone saw them are left out.
        const auto birthsFrom = static_cast<uint32_t>(f.births.size());
        int64_t    at         = s.alive;
        for (const Pending& b : s.births) at -= static_cast<int64_t>(b.count);
        for (const Pending& b : s.births) {
            Birth o{};
            o.from         = glm::vec4(b.from.position, s.since - b.fromTime);
            o.fromRotation = packed(b.from.rotation);
            o.to           = glm::vec4(b.to.position, s.since - b.toTime);
            o.toRotation   = packed(b.to.rotation);
            const int64_t end = at + static_cast<int64_t>(b.count);
            if (end > 0) {
                if (at < 0) {
                    const float t = static_cast<float>(-at) / static_cast<float>(b.count);
                    o.from        = glm::mix(o.from, o.to, t);
                    at            = 0;
                }
                o.which = {static_cast<uint32_t>(at), static_cast<uint32_t>(end - at), 0u, 0u};
                f.births.push_back(o);
            }
            at = end;
        }
        out.extra = {birthsFrom, static_cast<uint32_t>(f.births.size()) - birthsFrom, static_cast<uint32_t>(p.textureId), p.attached ? 1u : 0u};
        out.hit   = {static_cast<float>(p.hit), p.bounce, 0.0f, 0.0f};
        f.moves   = f.moves || s.since > 0.0f || out.extra.y > 0;
        s.since   = 0.0f;
        s.births.clear();
        for (uint32_t first = 0; first < s.alive; first += kGroup) f.groups.push_back({index, first});
        f.alive += s.alive;

        // As far as they can get.
        glm::vec3 low = s.at.position, high = low;
        if (!p.attached) for (const Group& g : s.groups) low = glm::min(low, g.low), high = glm::max(high, g.high);
        const float time  = p.drag > 1e-3f ? (1.0f - std::exp(-p.drag * p.lifetime)) / p.drag : p.lifetime;  // as if it was that long at full speed
        const float pull  = (std::abs(p.gravity) * gravity_ + p.turbulence * scale * 3.5f);
        const float fall  = p.drag > 1e-3f ? std::min(0.5f * p.lifetime * p.lifetime, p.lifetime / p.drag) : 0.5f * p.lifetime * p.lifetime;
        const float speed = p.speed * scale;
        Draw        d;
        d.emitter  = index;
        d.entity   = s.id;
        d.position = s.at.position;
        d.center   = (low + high) * 0.5f;
        d.radius   = glm::length(high - low) * 0.5f + glm::length(glm::vec3(out.area)) + speed * time + pull * fall + (std::max(p.size, p.endSize) * scale + speed * p.stretch);
        f.draws.push_back(d);
        f.emitters.push_back(out);
    }
    return f;
}

nlohmann::ordered_json Particles::save() const {
    nlohmann::ordered_json j = nlohmann::ordered_json::array();
    for (const auto& [id, c] : clocks_) if (c.active) j.push_back({{"entity", id}, {"time", c.time}});
    std::sort(j.begin(), j.end(), [](const auto& a, const auto& b) { return a["entity"].template get<EntityId>() < b["entity"].template get<EntityId>(); });
    return j;
}

void Particles::restore(const nlohmann::ordered_json& j) {
    for (const auto& item : j) {
        const double time = item.at("time").get<double>();
        if (std::isfinite(time) && time >= 0.0) clocks_[item.at("entity").get<EntityId>()].restored = time;
    }
}
