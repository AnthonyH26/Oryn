// For fragment shaders: what the ground is made of at a place.
#include "terrain.glsl"

float terrainHash(vec2 p) {
    uvec2 q = uvec2(ivec2(p)) * uvec2(1597334673u, 3812015801u);
    return float((q.x ^ q.y) * 1597334673u >> 8) / 16777216.0;
}
float terrainNoise(vec2 p) {
    vec2 i = floor(p), f = p - i;
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(terrainHash(i), terrainHash(i + vec2(1, 0)), f.x), mix(terrainHash(i + vec2(0, 1)), terrainHash(i + vec2(1, 1)), f.x), f.y);
}

struct Ground {
    vec3  color, normal;
    float roughness, metallic, occlusion;
};

// `at` counts samples, `local` is in metres.
Ground groundAt(uint t, vec2 at, vec3 local) {
    Ground g = Ground(vec3(0), vec3(0, 1, 0), 0.0, 0.0, 1.0);
    vec2 uv    = (at + 0.5) / terrains[t].scale.w;
    vec2 slope = texture(textures[nonuniformEXT(terrains[t].maps.y)], uv).rg;
    vec3 n     = normalize(vec3(-slope.x, 1.0, -slope.y) / terrains[t].scale.xyz);
    float weights[TERRAIN_LAYERS] = float[](1.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0);
    if (terrains[t].painted > 0u) {
        vec4 w = texture(textures[nonuniformEXT(terrains[t].maps.z)], uv);
        for (int k = 0; k < 4; ++k) weights[k] = w[k];
    }
    if (terrains[t].painted > 1u) {
        vec4 w = texture(textures[nonuniformEXT(terrains[t].maps.w)], uv);
        for (int k = 0; k < 4; ++k) weights[4 + k] = w[k];
    }

    vec3  px = dFdx(local) * exp2(frame.steady.y), py = dFdy(local) * exp2(frame.steady.y);  // finer if several pictures are mixed
    float pixel = max(length(px), length(py));  // metres
    // Seen from above, and on steep slopes from the side, too, as the texture would be stretched there.
    vec3 sides = pow(abs(n), vec3(6.0));
    sides /= sides.x + sides.y + sides.z;
    sides = max(sides - 0.08, 0.0);
    sides /= sides.x + sides.y + sides.z;

    // Irregular edges between materials, and lighter and darker places.
    float coarse = terrainNoise(local.xz * 0.11 + local.y * 0.07) * 0.6 + terrainNoise(local.xz * 0.43 + 17.0) * 0.4;
    float fine   = 0.5;
    if (pixel < 0.5) fine = mix(terrainNoise(local.xz * 2.9 + local.y * 2.3) * 0.5 + terrainNoise(local.xz * 11.0 + local.y * 9.0) * 0.5, 0.5, clamp(pixel * 4.0 - 1.0, 0.0, 1.0));
    float sum = 0.0;
    int   count = min(int(terrains[t].layers), TERRAIN_LAYERS);
    for (int k = 0; k < TERRAIN_LAYERS; ++k) {
        // What belongs to a layer that no longer exists counts as the last one.
        if (k >= count) { weights[count - 1] += weights[k]; weights[k] = 0.0; }
    }
    for (int k = 0; k < count; ++k) {
        float w = weights[k];
        if (w <= 0.0) { weights[k] = 0.0; continue; }
        if (w < 1.0) w = max(w + w * (1.0 - w) * 2.4 * (terrainNoise(local.xz * 1.3 + float(k) * 31.7) * 0.5 + fine * 0.5 - 0.5), 0.0);
        weights[k] = w * w;
        sum += weights[k];
    }
    vec3 bent = vec3(0.0);
    for (int k = 0; k < count; ++k) {
        float w = weights[k] / sum;
        if (w < 0.004) continue;
        TerrainLayer l = terrains[t].layer[k];
        vec3 color = vec3(0.0), mr = vec3(0.0), normal = vec3(0.0);
        for (int s = 0; s < 3; ++s) {
            if (sides[s] <= 0.0) continue;
            vec2 p = (s == 0 ? local.zy * vec2(1, -1) : s == 1 ? local.xz : local.xy * vec2(1, -1)) * l.color.w;
            vec2 dx = (s == 0 ? px.zy * vec2(1, -1) : s == 1 ? px.xz : px.xy * vec2(1, -1)) * l.color.w;
            vec2 dy = (s == 0 ? py.zy * vec2(1, -1) : s == 1 ? py.xz : py.xy * vec2(1, -1)) * l.color.w;
            vec3 c = vec3(1.0);
            if (l.maps.x != 0u) {
                c = textureGrad(textures[nonuniformEXT(l.maps.x)], p, dx, dy).rgb;
                // Far away, one can see that it repeats: there, it is mixed with itself in another size.
                float far = clamp(pixel * l.color.w * 60.0 - 0.3, 0.0, 0.6);
                if (far > 0.0) c = mix(c, textureGrad(textures[nonuniformEXT(l.maps.x)], p * 0.173 + 0.37, dx * 0.173, dy * 0.173).rgb, far);
            }
            color += c * sides[s];
            mr += (l.maps.z != 0u ? textureGrad(textures[nonuniformEXT(l.maps.z)], p, dx, dy).rgb : vec3(1.0)) * sides[s];
            if (l.params.z > 0.5) {
                vec2 m = textureGrad(textures[nonuniformEXT(l.maps.y)], p, dx, dy).xy * 2.0 - 1.0;  // +Y is up in the picture, along -v
                normal += (s == 0 ? vec3(0.0, m.y, m.x) : s == 1 ? vec3(m.x, 0.0, -m.y) : vec3(m.x, m.y, 0.0)) * sides[s];
            }
        }
        float light = 1.0 + l.params.w * ((coarse - 0.5) * 0.9 + (fine - 0.5) * 0.8);
        g.color += color * l.color.rgb * light * w;
        g.roughness += clamp(l.params.x * mr.g, 0.05, 1.0) * w;
        g.metallic += clamp(l.params.y * mr.b, 0.0, 1.0) * w;
        bent += normal * w;
    }
    g.normal = normalize(rotate(terrains[t].rotation, normalize(n + bent)));
    return g;
}
