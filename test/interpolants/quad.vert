// Copyright (C) 2026 Lubos Dolezel

#version 450

#if WIDTH == 1
layout(location = 0) out float v;
#elif WIDTH == 2
layout(location = 0) out vec2 v;
#elif WIDTH == 3
layout(location = 0) out vec3 v;
#else
layout(location = 0) out vec4 v;
#endif

void main() {
	int i = gl_VertexIndex;
	vec2 q = vec2(i & 1, i >> 1);
	gl_Position = vec4(q * 2.0 - 1.0, 0.0, 1.0) * (1.0 + i);
#if WIDTH == 1
	v = q.x;
#elif WIDTH == 2
	v = q;
#elif WIDTH == 3
	v = vec3(q, q.x + q.y);
#else
	v = vec4(q, q.x + q.y, 1.0);
#endif
}
