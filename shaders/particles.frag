#version 450
#extension GL_EXT_nonuniform_qualifier : require

layout(location = 0) in vec2 vUv;
layout(location = 1) in vec4 vColor;
layout(location = 2) flat in vec4 vLook;
layout(location = 3) flat in uint vTexture;

layout(location = 0) out vec4 outColor;  // multiplied with its opacity

layout(set = 1, binding = 0) uniform sampler2D textures[];

float hash(vec2 p) {
    vec3 q = fract(p.xyx * 0.1031);
    q += dot(q, q.yzx + 33.33);
    return fract((q.x + q.y) * q.z);
}
float noise(vec2 p) {
    vec2 i = floor(p), f = fract(p);
    f = f * f * (3.0 - 2.0 * f);
    return mix(mix(hash(i), hash(i + vec2(1, 0)), f.x), mix(hash(i + vec2(0, 1)), hash(i + vec2(1, 1)), f.x), f.y);
}

void main() {
    vec3  color = vColor.rgb;
    float alpha = vColor.a;
    if (vTexture != 0u) {
        vec4 map = texture(textures[nonuniformEXT(vTexture)], vec2(vUv.x, -vUv.y) * 0.5 + 0.5);
        color *= map.rgb;
        alpha *= map.a;
    } else {
        float inside = 1.0 - dot(vUv, vUv);
        if (inside <= 0.0) discard;
        if (vLook.z > 0.0) {  // eaten away from the edges, more and more
            vec2  at    = vUv * 1.6 + vLook.w * 71.0;
            float rough = noise(at) * 0.6 + noise(at * 2.7 + vLook.x * 1.5) * 0.4;
            inside      = clamp(inside - vLook.z * rough * (0.75 + 0.5 * vLook.x), 0.0, 1.0);
        }
        alpha *= inside * inside * (3.0 - 2.0 * inside);
    }
    outColor = vec4(pow(max(color, vec3(0.0)), vec3(1.0 / 2.2)) * alpha, alpha * (1.0 - vLook.y));
}
