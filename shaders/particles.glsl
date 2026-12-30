// Must match the structures in Runtime/particles/Particles.h.

struct Emitter {
    vec4  rotation;   // quaternion of the entity
    vec4  position;   // w = its scale
    vec4  area;       // half of the box in which particles start; w = seconds since the last frame
    vec4  gravity;    // m/s^2; w = drag
    vec4  motion;     // speed, cosine of half the spread, turbulence, variation
    vec4  look;       // size at first and at last, stretch, spin in radians per second
    vec4  color;      // linear; w = opacity
    vec4  endColor;   // w = part of the life in which it appears
    vec4  misc;       // life in seconds, additive, detail, lit
    uvec4 ring;       // first place, number of places (a power of two), number of the oldest particle, how many
    uvec4 extra;      // first birth, births, texture, 1 = the particles move with the entity
    vec4  hit;        // what happens when they hit something: 0 = nothing, 1 = they bounce, 2 = they stay, 3 = they are gone; how high they bounce
};

// Everything else about a particle follows from its number.
struct Particle {
    vec4 position;  // w = age in seconds
    vec4 velocity;  // w = 1 if it stays where it is
};

layout(std430, set = 0, binding = 13) readonly buffer Emitters { Emitter emitters[]; };

uint hash(uint x) {  // pcg
    x = x * 747796405u + 2891336453u;
    x = ((x >> ((x >> 28u) + 4u)) ^ x) * 277803737u;
    return (x >> 22u) ^ x;
}
float random(inout uint seed) {
    seed = hash(seed);
    return float(seed >> 8u) / 16777216.0;
}

uint placeOf(Emitter e, uint number) { return e.ring.x + (number & (e.ring.y - 1u)); }
// The first random numbers of each particle: its life and size, which both shaders need.
uint  seedOf(Emitter e, uint number) { return hash(number ^ (e.ring.x * 2654435761u)); }
float lifeOf(Emitter e, inout uint seed) { return e.misc.x * (1.0 - e.motion.w * random(seed)); }
