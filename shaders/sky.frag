#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require
#include "frame.glsl"
#include "sky.glsl"
#include "fog.glsl"

// The sky map behind everything.
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 result;
layout(set = 0, binding = 20) uniform sampler2D skyPicture;

void main() {
    vec2 p   = uv * 2.0 - 1.0;
    vec3 dir = frame.cameraPos.w < 0.5 ? frame.cameraForward.xyz : normalize(frame.cameraForward.xyz + frame.cameraRight.xyz * (p.x + frame.lens.z) / frame.lens.x + frame.cameraUp.xyz * (p.y + frame.lens.w) / frame.lens.y);
    vec3 c   = textureLod(skyPicture, skyPlace(toSky(dir)), 0.0).rgb * frame.skyMap.z;
    // Far away, but not infinitely thick fog.
    vec4 fog = fogAt(frame.cameraPos.xyz + dir * (frame.fogShape.y > 0.0 ? 2000.0 : 60.0), vec4(p, 0.0, 1.0));
    result = vec4(min((c * fog.a + fog.rgb) * frame.params.w, vec3(60000.0)), 1.0);
}
