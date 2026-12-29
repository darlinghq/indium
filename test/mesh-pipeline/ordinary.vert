// Copyright (C) 2026 Lubos Dolezel
#version 460

layout(location = 3) out vec2 uv;
layout(location = 4) flat out vec4 color;

void main() {
	vec2 positions[3] = vec2[3](vec2(-1, -1), vec2(3, -1), vec2(-1, 3));
	gl_Position = vec4(positions[gl_VertexIndex], 0, 1);
	uv = vec2(0);
	color = vec4(0, 1, 0, 1);
}
