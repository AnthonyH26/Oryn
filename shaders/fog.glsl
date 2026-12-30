// Fog between the camera and a place. Needs frame.glsl.
layout(set = 0, binding = 30) uniform sampler3D fogVolume;  // light and what is left of what is behind, along the view; see fog.comp

// How much of the way is within fog, which is thinner higher up.
float fogDensity(float y) { return frame.fog.w * (frame.fogShape.y > 0.0 ? exp(-max(y - frame.fogShape.x, 0.0) * frame.fogShape.y) : 1.0); }
float fogUpTo(float y) {
    float h = (y - frame.fogShape.x) * frame.fogShape.y;
    return h < 0.0 ? h : 1.0 - exp(-h);
}
float fogBetween(vec3 a, vec3 b) {
    float high = (b.y - a.y) * frame.fogShape.y;
    return frame.fog.w * distance(a, b) * (frame.fogShape.y <= 0.0 ? 1.0 : abs(high) < 1e-3 ? fogDensity(a.y) / max(frame.fog.w, 1e-6) : (fogUpTo(b.y) - fogUpTo(a.y)) / high);
}
const float FOG_FORWARD = 0.5, FOG_LIGHT = 0.3;

// a = how much of the light from there gets here, rgb = what the fog adds. `clip` is the place in the picture.
vec4 fogAt(vec3 at, vec4 clip) {
    if (frame.fog.w <= 0.0) return vec4(0.0, 0.0, 0.0, 1.0);
    vec3  eye   = at + toEye(at), way = at - eye;
    vec3  light = frame.fog.rgb;
    float far   = dot(way, frame.cameraForward.xyz), reach = frame.fogShape.w;
    vec4  near  = vec4(0.0, 0.0, 0.0, 1.0);
    if (frame.fogShape.z > 0.0) {  // beyond the volume without shadows, and without lamps
        float c = dot(-frame.toSun.xyz, -normalize(way)), g = FOG_FORWARD;
        light  += frame.sunColor.rgb * frame.fogShape.z * FOG_LIGHT * (1.0 - g * g) / pow(max(1.0 + g * g - 2.0 * g * c, 1e-3), 1.5);
        if (reach > 0.0) {
            near = textureLod(fogVolume, vec3(clip.xy / max(clip.w, 1e-4) * 0.5 + 0.5, sqrt(clamp(far / reach, 0.0, 1.0))), 0.0);
            if (far <= reach) return near;
            eye += way * reach / far;
        }
    }
    float seen = exp(-fogBetween(eye, at));
    return vec4(near.rgb + near.a * light * (1.0 - seen), near.a * seen);
}
