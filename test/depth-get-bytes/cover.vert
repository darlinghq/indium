#version 450
// depth 0.25 over: vertices 0..2 the whole target, 3..8 its left half (an edge on a pixel boundary), 9..11 the lower
// left half cut by a diagonal (an edge through pixels)
void main() {
    const vec2 vertices[12] = vec2[](
        vec2(-1, -1), vec2(3, -1), vec2(-1, 3),
        vec2(-1, -1), vec2(0, -1), vec2(-1, 1), vec2(0, -1), vec2(0, 1), vec2(-1, 1),
        vec2(-1, -1), vec2(1, -1), vec2(-1, 1));
    gl_Position = vec4(vertices[gl_VertexIndex], 0.25, 1);
}
