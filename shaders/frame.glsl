// Shared by all shaders. Must match the structures in Renderer.cpp.

const int SHADOW_LAYERS = 48, SUN_RANGES = 4;
const int LIGHT_POINT = 0, LIGHT_SPOT = 1, LIGHT_DIRECTIONAL = 2;

struct Light {
    vec4 positionRange;  // xyz = world position, w = range
    vec4 color;          // linear rgb * intensity, w = type
    vec4 direction;      // xyz = where it shines, w = cosine of the outer edge of the cone
    vec4 params;         // x = cosine of the inner edge, y = first shadow layer or -1,
                         // z = world size of a shadow texel (at a distance of 1 for point and spot lights), w = its size, or for directional ones that in the sky, as a tangent
    vec4 bounds;         // sphere around everything it reaches
};

// One object, or one material of an imported model.
struct Instance {
    vec4  rotation;  // quaternion
    vec3  position;
    uint  command;   // the draw command of its mesh, for those that are culled
    vec3  scale;
    uint  entity;
    vec4  color;     // rgba, linear; plain modes: sRGB
    vec4  params;    // x = shading mode, y = roughness, z = metallic, w = normal map strength (0 = no normal map)
    vec4  emissive;  // rgb = linear, w = alpha cutoff (0 = off)
    vec4  extra;     // x = texture repetitions, y = occlusion strength, z = glow (of the base colour), w = 1 if transparent
    uvec4 maps;      // base colour, metallic/roughness, normal, occlusion
    uint  emissiveMap;   // and MOVING, RESTLESS, NO_SHADOW
    float radius;    // of the bounding sphere
    uint  pose;      // of a model that moves: where its palette is; NO_POSE = it does not
    uint  skinOffset;  // from the vertex index to the index in the skin buffer; of a plant, how the wind moves it: see mesh.vert
    vec4  clear;     // if extra.w is CLEAR: opacity, refraction, waves, metres one can see into it; emissive.w is then how thick it is, 0 = open
};
const uint NO_POSE = 0xffffffffu, MOVING = 0x80000000u, RESTLESS = 0x08000000u, NO_SHADOW = 0x04000000u, MAP_BITS = 0x03ffffffu;  // RESTLESS: has moved lately. The 3 below MOVING: 1 + the mirror that it shows.  // decals for what stands still do not cover it

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    mat4 sunViewProj[SUN_RANGES];  // the shadow maps of the sun, the one for what is near first
    vec4 sunTexels;      // their world size of a shadow texel
    vec4 cameraPos;      // w = 0 without perspective
    vec4 cameraForward;  // w = strength of reflections of what is in the picture
    vec4 cameraRight;
    vec4 cameraUp;
    vec4 toSun;          // xyz = direction to the sun, w = 1 if shadows are on
    vec4 sunColor;       // linear rgb * intensity, w = its size in the sky, as a tangent
    vec4 params;         // x = ambient strength, y = light count, z = shadow maps of the sun, w = exposure
    vec4 fog;            // linear rgb, w = density
    vec4 lens;           // projection: x and y scale, x and y offset. A place at (x, y) of the picture is (x + z) / x to the right, times its distance with perspective
    vec4 clusters;       // window size in pixels, distance of the first and of the last slice
    uvec4 counts;        // x = directional lights, which come first; y = decals; z = samples for soft shadows
    vec4 screen;         // x = strength of ambient occlusion, y = 1 if the depth of the scene is known, z = tone mapping, w = 1 if there is a sky map, 2 if it is that of the time of day
    vec4 depthLens;      // xy = z of the projection, see distanceOf()
    vec4 skyMap;         // cosine and sine of its rotation, brightness, roughest level
    vec4 skyShape[9];    // the light that arrives from it, by direction
    vec4 wind;           // where it blows to along X and Z, m/s, time in seconds
    mat4 lastViewProj;   // of the picture before
    uvec4 pyramid;       // of its depth: size of the finest level, number of levels, 1 if there is one
    mat4 shadowViewProj[SHADOW_LAYERS];
    vec4 clipPlane;       // only what is on this side of it is drawn
    vec4 mirrorPlanes[4];
    uvec4 mirrorSlots;    // their pictures
    vec4 fogShape;        // x = height up to which it is dense, y = 1 / metres over which it thins out or 0, z = light in it, w = how far the volume reaches, 0 = there is none
    vec4 daySun;          // where it is, also at night; w = clouds. If screen.w is 2, for a sky by the time of day
    vec4 dayDrift;        // xy = how far the clouds have moved, zw = cosine and sine of how the sky is turned
    vec4 steady;          // for pictures that are mixed out of several: x = shifts what is random from one to the next, y = level of textures, 0 if they are not
    mat4 stillViewProj;   // without the shift of the picture by less than a pixel
    mat4 lastStillViewProj;
    mat4 lastInverse;     // of lastViewProj
    uvec4 behind;         // x = texture with what has been drawn already, y = its levels, z = those of mirrors, w = steps for reflections; before anything is copied, it is the last picture
} frame;

layout(std430, set = 0, binding = 3) readonly buffer Instances { Instance instances[]; };
layout(std430, set = 0, binding = 5) readonly buffer Lights { Light lights[]; };

// The view is divided into cells, each with a list of the lights that reach it.
const uvec3 GRID = uvec3(16, 9, 24);
const uint  LIGHTS_PER_CELL = 127;
struct Cell {
    uint count;
    uint lights[LIGHTS_PER_CELL];
};

// A picture on the surfaces within its box, and for each cell those that reach it: the first covers all others.
struct Decal {
    vec4  rotation;   // quaternion
    vec4  position;   // w = opacity
    vec4  halfSize;   // w = cosine of the largest angle to the surface
    vec4  color;      // linear, w = texture repetitions
    vec4  params;     // roughness, metallic, 1 with a normal map, 1 with an occlusion map
    vec4  emissive;   // linear, w = glow of the colour
    uvec4 maps;       // base colour, metallic/roughness, normal, occlusion
    uint  emissiveMap;
    uint  target;     // the only entity that it covers, or one of these:
    uint  pad0, pad1;
};
const uint DECAL_STILL = 0xffffffffu, DECAL_ALL = 0xfffffffeu;
const uint DECALS_PER_CELL = 63;
struct DecalCell {
    uint count;
    uint decals[DECALS_PER_CELL];
};
layout(std430, set = 0, binding = 25) readonly buffer Decals { Decal decals[]; };

layout(push_constant) uniform Push {
    int  view;    // shadow pass: shadow layer, -1 for the sun
    uint direct;  // 1 = the instance is given by the draw call instead of the list of visible ones
    uint instanceCount, viewCount, commandCount;  // culling
} pc;

const float CLEAR = 2.0;
const int MODE_LIT = 0, MODE_RAINBOW = 1, MODE_PLAIN = 2, MODE_UNLIT = 3, MODE_TERRAIN = 4;

// How far away something with this depth is, along the view direction.
float distanceOf(float depth) { return frame.cameraPos.w > 0.5 ? frame.depthLens.y / (depth + frame.depthLens.x) : (frame.depthLens.y - depth) / frame.depthLens.x; }

// To where it is seen from. Without perspective, that is the same direction for all.
vec3 toEye(vec3 at) {
    vec3 d = frame.cameraPos.xyz - at;
    return frame.cameraPos.w > 0.5 ? d : frame.cameraForward.xyz * min(dot(d, frame.cameraForward.xyz), -1e-3);
}

vec3 rotate(vec4 q, vec3 v) { return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }
