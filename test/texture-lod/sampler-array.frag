// Copyright (C) 2026 Lubos Dolezel

#version 450
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;
layout(set = 1, binding = 0) uniform texture2D image;
layout(set = 1, binding = 1) uniform sampler filters[2];

void main() {
	color = vec4(textureQueryLod(sampler2D(image, filters[1]), uv), 0.0, 1.0);
}
