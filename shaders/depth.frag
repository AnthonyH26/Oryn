#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require
#include "frame.glsl"

// The pass that only finds out how far everything is. This is for materials with cut-outs, and must leave the same holes as mesh.frag.
layout(location = 3) in vec2 vUv;
layout(location = 5) in vec4 vColor;
layout(location = 6) flat in uint vInstance;
layout(set = 1, binding = 0) uniform sampler2D textures[];

void main() {
    if (texture(textures[nonuniformEXT(instances[vInstance].maps.x)], vUv, frame.steady.y).a * instances[vInstance].color.a * vColor.a < instances[vInstance].emissive.w) discard;
}
