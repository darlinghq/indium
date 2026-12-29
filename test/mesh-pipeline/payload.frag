// Copyright (C) 2026 Lubos Dolezel
#version 460
#extension GL_EXT_mesh_shader : require

layout(location = 0) in vec2 uv;
layout(location = 1) perprimitiveEXT in vec4 color;
layout(location = 0) out vec4 result;

void main() {
	result = color + vec4(uv * 0.1, 0.0, 0.0);
}
