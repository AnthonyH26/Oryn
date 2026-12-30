// For the passes after the scene. Must match PostProcess.cpp.
layout(set = 0, binding = 0) uniform sampler2D   source;
layout(set = 0, binding = 1) uniform sampler2D   other;
layout(set = 0, binding = 2) uniform sampler2D   overlay;
layout(set = 0, binding = 3) uniform sampler2DMS samples;

layout(push_constant) uniform Push {
    vec4 a, b, c, d;
    mat4 m;
} pc;
