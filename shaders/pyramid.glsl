// The levels of the depth pyramid lie one after the other in a buffer. Both sides are powers of two.
ivec2 pyramidSize(int level) { return max(ivec2(frame.pyramid.xy) >> level, ivec2(1)); }
int pyramidStart(int level) {
    int start = 0;
    for (int l = 0; l < level; ++l) {
        ivec2 s = pyramidSize(l);
        start += s.x * s.y;
    }
    return start;
}
