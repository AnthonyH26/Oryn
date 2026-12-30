#version 450
#extension GL_GOOGLE_include_directive : require
#include "frame.glsl"
#include "particles.glsl"
#include "sky.glsl"

// Two triangles for each particle, facing the camera. pc.view is the emitter.
layout(location = 0) out vec2 vUv;               // -1 to 1
layout(location = 1) out vec4 vColor;            // linear; a = opacity
layout(location = 2) flat out vec4 vLook;        // age from 0 to 1, additive, detail, random number
layout(location = 3) flat out uint vTexture;
layout(location = 4) flat out float vSize;

layout(set = 0, binding = 1) uniform sampler2DArrayShadow shadowMap;
layout(set = 0, binding = 2) uniform sampler2DArrayShadow lightShadowMaps;
layout(std430, set = 0, binding = 6) readonly buffer Cells { Cell cells[]; };
layout(std430, set = 0, binding = 16) readonly buffer Everyone { Particle particles[]; };

float shadowAt(int layer, vec3 at) {
    vec4 clip = frame.shadowViewProj[layer] * vec4(at, 1.0);
    if (clip.w <= 0.0) return 1.0;
    vec3 p  = clip.xyz / clip.w;
    vec2 uv = p.xy * 0.5 + 0.5;
    if (p.z > 1.0 || any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) return 1.0;
    return textureGrad(lightShadowMaps, vec4(uv, float(layer), p.z), vec2(0.0), vec2(0.0));
}
float sunAt(vec3 at) {
    if (frame.toSun.w < 0.5) return 1.0;
    for (int i = 0; i < int(frame.params.z); ++i) {
        vec3 p = (frame.sunViewProj[i] * vec4(at, 1.0)).xyz;
        if (max(abs(p.x), abs(p.y)) < 0.98) return p.z > 1.0 ? 1.0 : textureGrad(shadowMap, vec4(p.xy * 0.5 + 0.5, float(i), p.z), vec2(0.0), vec2(0.0));
    }
    return 1.0;
}

// The light that arrives at a place, from all sides: smoke has no surface.
vec3 lightAt(vec3 at, vec4 clip) {
    const float SCATTERED = 0.5;
    vec3 sum = (frame.screen.w > 0.5 ? (skyDiffuse(vec3(0, 1, 0)) + skyDiffuse(vec3(0, -1, 0))) * 0.5 : vec3(0.35, 0.38, 0.44) * 0.45) * frame.params.x;
    sum += frame.sunColor.rgb * SCATTERED * sunAt(at);
    for (int i = 0; i < int(frame.counts.x); ++i) {
        int layer = int(floor(lights[i].params.y + 0.5));
        sum += lights[i].color.rgb * SCATTERED * (layer < 0 ? 1.0 : shadowAt(layer, at));
    }
    vec2  screen = clamp(clip.xy / max(clip.w, 1e-4) * 0.5 + 0.5, 0.0, 0.9999);
    float depth  = dot(at - frame.cameraPos.xyz, frame.cameraForward.xyz);
    float slice  = log(max(depth, 1e-4) / frame.clusters.z) / log(frame.clusters.w / frame.clusters.z) * float(GRID.z);
    uvec3 where  = min(uvec3(screen * vec2(GRID.xy), max(slice, 0.0)), GRID - 1u);
    uint  cell   = where.x + GRID.x * (where.y + GRID.y * where.z);
    for (uint k = 0u; k < cells[cell].count; ++k) {
        int   i       = int(cells[cell].lights[k]);
        int   type    = int(lights[i].color.w + 0.5), layer = int(floor(lights[i].params.y + 0.5));
        vec3  toLight = lights[i].positionRange.xyz - at;
        float dist    = length(toLight), x = dist / lights[i].positionRange.w;
        float window  = clamp(1.0 - x * x * x * x, 0.0, 1.0);
        float falloff = window * window / (dist * dist + 1.0);
        vec3  dir     = toLight / max(dist, 1e-4);
        if (type == LIGHT_SPOT) falloff *= smoothstep(lights[i].direction.w, lights[i].params.x, dot(-dir, lights[i].direction.xyz));
        if (falloff <= 0.0) continue;
        if (layer >= 0) {
            if (type == LIGHT_POINT) {
                vec3 d = -toLight, a = abs(d);
                if (a.x >= a.y && a.x >= a.z) layer += d.x > 0.0 ? 0 : 1;
                else if (a.y >= a.z) layer += d.y > 0.0 ? 2 : 3;
                else layer += d.z > 0.0 ? 4 : 5;
            }
            falloff *= shadowAt(layer, at);
        }
        sum += lights[i].color.rgb * falloff * SCATTERED;
    }
    return sum;
}

void main() {
    const vec2 CORNERS[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));
    Emitter  e      = emitters[pc.view];
    uint     number = e.ring.z + uint(gl_VertexIndex) / 6u, seed = seedOf(e, number);
    Particle p      = particles[placeOf(e, number)];
    float    life   = lifeOf(e, seed), t = p.position.w / life;
    vUv = CORNERS[gl_VertexIndex % 6];
    vColor = vec4(0.0), vLook = vec4(0.0), vTexture = 0u, vSize = 0.0;
    gl_Position = vec4(0.0, 0.0, 2.0, 1.0);  // nothing
    gl_ClipDistance[0] = 1.0;
    if (t >= 1.0) return;

    float size  = mix(e.look.x, e.look.y, t) * (1.0 - 0.5 * e.motion.w * random(seed)) * 0.5;
    float chance = random(seed), turned = random(seed) * 2.0 - 1.0;
    vec3  at    = p.position.xyz, velocity = p.velocity.xyz;
    if (e.extra.w != 0u) at = e.position.xyz + rotate(e.rotation, at), velocity = rotate(e.rotation, velocity);

    vec3  right = frame.cameraRight.xyz, up = frame.cameraUp.xyz;
    float along = size;
    if (e.look.z > 0.0) {
        vec3 back = normalize(toEye(at)), side = cross(back, velocity);
        if (dot(side, side) > 1e-8) {
            right = normalize(side);
            up    = cross(right, back);
            along += 0.5 * e.look.z * abs(dot(velocity, up));
        }
    } else {
        float angle = chance * 6.28318530718 + turned * e.look.w * p.position.w, c = cos(angle), s = sin(angle);
        vec3  r     = right * c + up * s;
        up          = up * c - right * s;
        right       = r;
    }
    float depth = dot(at - frame.cameraPos.xyz, frame.cameraForward.xyz);
    float seen  = clamp((depth - size * 0.25) / (size + 0.05), 0.0, 1.0);  // not into the camera's face
    float alpha = e.color.w * seen * smoothstep(0.0, 1.0, (1.0 - t) * 2.5) * (e.endColor.w > 0.0 ? clamp(t / e.endColor.w, 0.0, 1.0) : 1.0);
    if (alpha <= 0.0) return;

    vec4 centre = frame.viewProj * vec4(at, 1.0);
    vec3 color  = mix(e.color.rgb, e.endColor.rgb, t);
    if (e.misc.w > 0.5) color *= lightAt(at, centre);
    float clear = exp(-frame.fog.w * length(toEye(at)));
    color       = e.misc.y > 0.5 ? color * clear : mix(frame.fog.rgb, color, clear);
    vColor      = vec4(color * frame.params.w, alpha);
    vLook       = vec4(t, e.misc.y, e.misc.z, chance);
    vTexture    = e.extra.z;
    vSize       = size;
    gl_Position = frame.viewProj * vec4(at + right * vUv.x * size + up * vUv.y * along, 1.0);
    gl_ClipDistance[0] = dot(frame.clipPlane, vec4(at + right * vUv.x * size + up * vUv.y * along, 1.0));
}
