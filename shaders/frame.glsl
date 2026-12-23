// Shared by all shaders. Must match FrameUBO and PushData in Renderer.cpp.

const int MAX_LIGHTS = 16;

struct PointLight {
    vec4 positionRange;  // xyz = world position, w = range
    vec4 color;          // linear rgb * intensity
};

layout(set = 0, binding = 0) uniform FrameUBO {
    mat4 viewProj;
    mat4 lightViewProj;  // sun shadow map
    vec4 cameraPos;
    vec4 toSun;          // xyz = direction to the sun, w = 1 if shadows are on
    vec4 sunColor;       // linear rgb * intensity
    vec4 params;         // x = ambient strength, y = light count, z = world size of a shadow texel
    PointLight lights[MAX_LIGHTS];
} frame;

layout(push_constant) uniform Push {
    mat4 model;
    vec4 color;   // rgb in sRGB
    vec4 params;  // x = shading mode (0 lit colour, 1 lit rainbow gradient, 2 unlit), y = roughness, z = metallic, w = emissive
} pc;
