#version 460
#extension GL_EXT_nonuniform_qualifier : require
layout(set = 1, binding = 0) uniform sampler2D textures[];

layout(location = 0) in vec2 uv;
layout(location = 1) in vec2 place;
layout(location = 2) flat in vec2 halfSize;
layout(location = 3) flat in vec4 color;
layout(location = 4) flat in vec4 params;
layout(location = 0) out vec4 result;

void main() {
    const int kind = int(params.y);
    result         = color;
    if (kind == 2) {  // a character: the texture holds the distance to its outline
        const float d = texture(textures[nonuniformEXT(int(params.z))], uv).r - 0.5;
        result.a *= clamp(d * params.x + 0.5, 0.0, 1.0);
        return;
    }
    if (kind == 1) {
        const vec4 t = texture(textures[nonuniformEXT(int(params.z))], uv);
        result *= vec4(mix(1.055 * pow(max(t.rgb, 0.0), vec3(1.0 / 2.4)) - 0.055, 12.92 * t.rgb, lessThan(t.rgb, vec3(0.0031308))), t.a);
    }
    // The distance to a rectangle with round corners.
    const float r = params.x;
    const vec2  q = abs(place) - halfSize + r;
    const float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - r;
    float coverage = r > 0.0 ? clamp(0.5 - d, 0.0, 1.0) : 1.0;
    if (params.w > 0.0) coverage *= clamp(d + params.w + 0.5, 0.0, 1.0);
    result.a *= coverage;
}
