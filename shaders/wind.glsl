// How far the wind moves something at this place in the world, in metres for each m/s of wind. Gusts travel along with it.
vec3 windAt(vec3 place, float stiffness) {
    vec2  to   = frame.wind.xy;
    float t    = frame.wind.w, along = dot(place.xz, to), across = dot(place.xz, vec2(-to.y, to.x));
    float gust = 0.55 + 0.3 * sin(along * 0.11 - t * 0.9 + sin(across * 0.07) * 2.0) + 0.15 * sin(along * 0.31 - t * 1.9 + across * 0.17);
    float sway = sin(t * (2.3 + stiffness) + along * 0.9 + across * 0.6) * 0.35;
    return vec3(to.x, 0.0, to.y) * frame.wind.z * (gust + sway * gust) + vec3(-to.y, 0.0, to.x) * frame.wind.z * 0.25 * sin(t * (1.7 + stiffness) + along * 0.5) * gust;
}
