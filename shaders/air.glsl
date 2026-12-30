// Light at places without a surface, such as in smoke and fog. Needs frame.glsl.
layout(set = 0, binding = 1) uniform sampler2DArrayShadow shadowMap;
layout(set = 0, binding = 2) uniform sampler2DArrayShadow lightShadowMaps;
layout(std430, set = 0, binding = 6) readonly buffer Cells { Cell cells[]; };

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

// How much of the light goes on in a direction, by the angle to where it came from: g = 0 is the same to all sides, more = mostly straight on.
float towards(float cosine, float g) { return (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * cosine, 1e-3), 1.5); }

// Of the sun and of lamps, that goes on in the direction V. `clip` is the place in the picture.
vec3 lampsAt(vec3 at, vec4 clip, vec3 V, float g) {
    vec3 sum = vec3(0.0);
    if (frame.sunColor.r + frame.sunColor.g + frame.sunColor.b > 0.0) sum += frame.sunColor.rgb * sunAt(at) * towards(dot(-frame.toSun.xyz, V), g);
    for (int i = 0; i < int(frame.counts.x); ++i) {
        int layer = int(floor(lights[i].params.y + 0.5));
        sum += lights[i].color.rgb * (layer < 0 ? 1.0 : shadowAt(layer, at)) * towards(dot(lights[i].direction.xyz, V), g);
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
        sum += lights[i].color.rgb * falloff * towards(dot(-dir, V), g);
    }
    return sum;
}
