#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require
#include "frame.glsl"
#include "sky.glsl"
#include "fog.glsl"
#include "daysky.glsl"

// The sky map behind everything.
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 result;
layout(set = 0, binding = 20) uniform sampler2D skyPicture;

// What clouds can hide: the sun, the moon and the stars, which turn like them.
vec3 beyond(vec3 d) {
    vec3  sun = frame.daySun.xyz, sum = vec3(0.0);
    float edge = length(fwidth(d)) * 0.7, radius = max(frame.sunColor.w, 0.008);
    float away = length(d - sun), low = smoothstep(-0.01, 0.01, d.y);
    sum += sunLeft(sun.y + 0.01) * 40.0 * (1.0 - smoothstep(radius - edge, radius + edge, away));
    float dark = smoothstep(0.02, -0.2, sun.y);
    if (dark <= 0.0) return sum * low;
    vec3 pole = vec3(0.0, -0.46947, 0.88295), side;  // of the way of the sun, see daysky::sunAt()
    pole = vec3(pole.z * frame.dayDrift.w, pole.y, pole.z * frame.dayDrift.z);
    side = cross(sun, pole);
    vec3  s = vec3(dot(d, sun), dot(d, pole), dot(d, side));
    float moon = length(d + sun);
    if (moon < 0.03) {
        float spots = cloudNoise(s.yz * 110.0 + 5.0, 4);
        return (sum + vec3(0.85, 0.9, 1.0) * (0.5 + 0.7 * spots) * dark * (1.0 - smoothstep(0.018 - edge, 0.018 + edge, moon))) * low;
    }
    vec3  q = s * 90.0, cell = floor(q);
    float which = skyHash(cell.xy + cell.z * 1013.0);
    if (which > 0.955) {
        vec3  at   = cell + 0.25 + 0.5 * vec3(skyHash(cell.yz + 311.0), skyHash(cell.zx + 77.0), skyHash(cell.xy + cell.z * 517.0));
        float size = max(0.07, edge * 120.0), bright = fract(which * 971.0);
        sum += mix(vec3(1.0, 0.8, 0.65), vec3(0.7, 0.82, 1.0), fract(which * 313.0)) * (0.06 + 1.6 * bright * bright * bright * bright) * exp(-dot(q - at, q - at) / (size * size)) * dark * smoothstep(0.0, 0.25, d.y);
    }
    return sum * low;
}

void main() {
    vec2 p   = uv * 2.0 - 1.0;
    vec3 dir = frame.cameraPos.w < 0.5 ? frame.cameraForward.xyz : normalize(frame.cameraForward.xyz + frame.cameraRight.xyz * (p.x + frame.lens.z) / frame.lens.x + frame.cameraUp.xyz * (p.y + frame.lens.w) / frame.lens.y);
    vec3 c   = frame.screen.w > 1.5 ? daySky(dir, frame.daySun.xyz, frame.daySun.w, frame.dayDrift.xy, beyond(dir)) : textureLod(skyPicture, skyPlace(toSky(dir)), 0.0).rgb * frame.skyMap.z;
    // Far away, but not infinitely thick fog.
    vec4 fog = fogAt(frame.cameraPos.xyz + dir * (frame.fogShape.y > 0.0 ? 2000.0 : 60.0), vec4(p, 0.0, 1.0));
    result = vec4(min((c * fog.a + fog.rgb) * frame.params.w, vec3(60000.0)), 1.0);
}
