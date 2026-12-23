// Shared by all shaders. Must match the structures in Renderer.cpp.

const int SHADOW_LAYERS = 32;
const int LIGHT_POINT = 0, LIGHT_SPOT = 1, LIGHT_DIRECTIONAL = 2;

struct Light {
    vec4 positionRange;  // xyz = world position, w = range
    vec4 color;          // linear rgb * intensity, w = type
    vec4 direction;      // xyz = where it shines, w = cosine of the outer edge of the cone
    vec4 params;         // x = cosine of the inner edge, y = first shadow layer or -1,
                         // z = world size of a shadow texel (at a distance of 1 for point and spot lights)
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
    uint  emissiveMap;
    float radius;    // of the bounding sphere
    uint  pose;      // of a model that moves: where its palette is; NO_POSE = it does not
    uint  skinOffset;  // from the vertex index to the index in the skin buffer
};
const uint NO_POSE = 0xffffffffu;

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    mat4 lightViewProj;  // sun shadow map
    vec4 cameraPos;
    vec4 cameraForward;
    vec4 cameraRight;
    vec4 cameraUp;
    vec4 toSun;          // xyz = direction to the sun, w = 1 if shadows are on
    vec4 sunColor;       // linear rgb * intensity
    vec4 params;         // x = ambient strength, y = light count, z = world size of a shadow texel, w = exposure
    vec4 fog;            // linear rgb, w = density
    vec4 lens;           // projection: x and y scale, x and y offset
    vec4 clusters;       // window size in pixels, distance of the first and of the last slice
    uvec4 counts;        // x = directional lights, which come first
    mat4 shadowViewProj[SHADOW_LAYERS];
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

layout(push_constant) uniform Push {
    int  view;    // shadow pass: shadow layer, -1 for the sun
    uint direct;  // 1 = the instance is given by the draw call instead of the list of visible ones
    uint instanceCount, viewCount, commandCount;  // culling
} pc;

const int MODE_LIT = 0, MODE_RAINBOW = 1, MODE_PLAIN = 2, MODE_UNLIT = 3;

vec3 rotate(vec4 q, vec3 v) { return v + 2.0 * cross(q.xyz, cross(q.xyz, v) + q.w * v); }
