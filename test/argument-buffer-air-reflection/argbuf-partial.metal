// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;

struct Mixed {
	texture2d<float> color [[id(0)]];
	texture2d<float, access::write> target [[id(1)]];
	sampler smp [[id(2)]];
	const device uint* values [[id(3)]];
	uint scale [[id(4)]];
};

// Takes textures and a sampler it does not read.
kernel void readsOnlyData(constant Mixed& mixed [[buffer(0)]], device uint* out [[buffer(1)]]) {
	out[0] = mixed.values[1] * mixed.scale;
}

struct Commands {
	command_buffer commands [[id(0)]];
	visible_function_table<uint(uint)> functions [[id(1)]];
	uint value [[id(2)]];
};

// Takes members no argument encoder of ours describes.
kernel void ignoresCommands(constant Commands& arguments [[buffer(0)]], device uint* out [[buffer(1)]]) {
	out[0] = arguments.value + 1;
}
