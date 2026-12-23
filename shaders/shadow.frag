#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require
#include "frame.glsl"

// Only for materials with cut-outs: leaves holes in the shadow.
layout(location = 0) in vec2  vUv;
layout(location = 1) in float vAlpha;
layout(location = 2) flat in uint vInstance;

layout(set = 1, binding = 0) uniform sampler2D textures[];

void main() {
    float alpha = texture(textures[nonuniformEXT(instances[vInstance].maps.x)], vUv).a;
    if (alpha * instances[vInstance].color.a * vAlpha < instances[vInstance].emissive.w) discard;
}
