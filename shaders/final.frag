#version 450
#extension GL_GOOGLE_include_directive : require
#include "post.glsl"
#include "tone.glsl"

// The last pass over the scene: glow, colours, and from light to what the screen shows.
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 result;

// a = tone mapping, contrast, saturation, glow; b = size of a pixel of the scene, 1 = it is smaller than the window, how much sharper;
// c = kind of screen, light of white paper in nits, the brightest that the screen can show, 1 = with overlay
const int NORMAL = 0, LINEAR = 1, PQ = 2;

// Smoother and sharper than what the GPU does by itself when a picture is made larger (Catmull-Rom in 5 places).
vec3 enlarged(vec2 at) {
    vec2 size = 1.0 / pc.b.xy, p = at * size, c = floor(p - 0.5) + 0.5, f = p - c;
    vec2 w0 = f * (-0.5 + f * (1.0 - 0.5 * f)), w1 = 1.0 + f * f * (-2.5 + 1.5 * f), w2 = f * (0.5 + f * (2.0 - 1.5 * f)), w3 = f * f * (-0.5 + 0.5 * f);
    vec2 w12 = w1 + w2, p0 = (c - 1.0) * pc.b.xy, p3 = (c + 2.0) * pc.b.xy, p12 = (c + w2 / w12) * pc.b.xy;
    vec4 sum = vec4(textureLod(source, vec2(p12.x, p0.y), 0.0).rgb, 1.0) * w12.x * w0.y + vec4(textureLod(source, vec2(p0.x, p12.y), 0.0).rgb, 1.0) * w0.x * w12.y +
               vec4(textureLod(source, p12, 0.0).rgb, 1.0) * w12.x * w12.y + vec4(textureLod(source, vec2(p3.x, p12.y), 0.0).rgb, 1.0) * w3.x * w12.y +
               vec4(textureLod(source, vec2(p12.x, p3.y), 0.0).rgb, 1.0) * w12.x * w3.y;
    return max(sum.rgb / sum.w, vec3(0.0));
}

vec3 toPq(vec3 nits) {
    vec3 y = pow(clamp(nits / 10000.0, 0.0, 1.0), vec3(0.1593017578125));
    return pow((0.8359375 + 18.8515625 * y) / (1.0 + 18.6875 * y), vec3(78.84375));
}
const mat3 TO_BT2020 = mat3(0.6274, 0.0691, 0.0164, 0.3293, 0.9195, 0.0880, 0.0433, 0.0114, 0.8956);

// Of pictures that are mixed out of several: what that has blurred. Never brighter or darker than what is around it.
vec3 sharper(ivec2 at) {
    vec3  c = texelFetch(source, at, 0).rgb, low = c, high = c, sum = vec3(0.0);
    ivec2 last = textureSize(source, 0) - 1;
    for (int i = 0; i < 4; ++i) {
        vec3 n = texelFetch(source, clamp(at + ivec2((i & 1) * (i - 2), (1 - (i & 1)) * (i - 1)), ivec2(0), last), 0).rgb;
        sum += n, low = min(low, n), high = max(high, n);
    }
    return clamp(c + (c * 4.0 - sum) * pc.b.w, low, high);
}

void main() {
    vec3 c = pc.b.z > 0.5 ? enlarged(uv) : pc.b.w > 0.0 ? sharper(ivec2(gl_FragCoord.xy)) : texelFetch(source, ivec2(gl_FragCoord.xy), 0).rgb;
    if (pc.a.w > 0.0) c += textureLod(other, uv, 0.0).rgb * pc.a.w;
    float grey = dot(c, vec3(0.2126, 0.7152, 0.0722));
    c          = max(mix(vec3(grey), c, pc.a.z), vec3(0.0));
    if (pc.a.y != 1.0) c = 0.18 * pow(c / 0.18, vec3(pc.a.y));  // around the middle grey, which stays
    int   screen = int(pc.c.x + 0.5);
    float peak   = screen == NORMAL ? 1.0 : max(pc.c.z / pc.c.y, 1.0);
    c            = toneMap(c, int(pc.a.x + 0.5), peak);
    if (pc.c.w > 0.5) {  // menus are mixed the way that they are on a normal screen, and are never brighter than paper
        vec4 o = texelFetch(overlay, ivec2(gl_FragCoord.xy), 0);
        if (o.a > 0.0) c = pow(max(o.rgb + pow(c, vec3(1.0 / 2.2)) * (1.0 - o.a), vec3(0.0)), vec3(2.2));
    }
    if (screen == LINEAR) result = vec4(c * pc.c.y / 80.0, 1.0);
    else if (screen == PQ) result = vec4(toPq(TO_BT2020 * c * pc.c.y), 1.0);
    else {
        // A little noise hides the steps between two shades in dark gradients.
        float noise = fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715)))) - 0.5;
        result      = vec4(pow(c, vec3(1.0 / 2.2)) + noise / 255.0, 1.0);
    }
}
