// Shared by all shaders. Must match FrameUBO and PushData in Renderer.cpp.

const int MAX_LIGHTS = 32, SHADOW_LAYERS = 16;
const int LIGHT_POINT = 0, LIGHT_SPOT = 1, LIGHT_DIRECTIONAL = 2;

struct Light {
    vec4 positionRange;  // xyz = world position, w = range
    vec4 color;          // linear rgb * intensity, w = type
    vec4 direction;      // xyz = where it shines, w = cosine of the outer edge of the cone
    vec4 params;         // x = cosine of the inner edge, y = first shadow layer or -1,
                         // z = world size of a shadow texel (at a distance of 1 for point and spot lights)
};

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    mat4 lightViewProj;  // sun shadow map
    vec4 cameraPos;
    vec4 toSun;          // xyz = direction to the sun, w = 1 if shadows are on
    vec4 sunColor;       // linear rgb * intensity
    vec4 params;         // x = ambient strength, y = light count, z = world size of a shadow texel, w = exposure
    vec4 fog;            // linear rgb, w = density
    Light lights[MAX_LIGHTS];
    mat4 shadowViewProj[SHADOW_LAYERS];
} frame;

layout(push_constant) uniform Push {
    mat4 model;
    vec4 color;     // rgba, linear; plain modes: sRGB
    vec4 params;    // x = shading mode (shadow pass: shadow layer, or -1 for the sun), y = roughness, z = metallic, w = normal map strength (0 = no normal map)
    vec4 emissive;  // rgb = linear, w = alpha cutoff (0 = off)
    vec4 extra;     // x = texture repetitions, y = occlusion strength, z = glow (of the base colour), w = 1 if transparent
} pc;

const int MODE_LIT = 0, MODE_RAINBOW = 1, MODE_PLAIN = 2, MODE_UNLIT = 3;
