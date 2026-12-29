// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;

struct HeapArgs {
	texture2d<float, access::read> readable [[id(0)]];
	texture2d<float, access::write> writable [[id(1)]];
	texture2d<float> sampled [[id(2)]];
	sampler sampling [[id(3)]];
};

kernel void readTarget(constant HeapArgs& args [[buffer(0)]], device float4* out [[buffer(1)]]) {
	out[0] = args.readable.read(uint2(0));
}

kernel void writeTexture(constant HeapArgs& args [[buffer(0)]]) {
	args.writable.write(float4(0.25, 0.5, 0.75, 1.0), uint2(0));
}

vertex float4 cover(uint vertexID [[vertex_id]]) {
	float2 p = float2((vertexID << 1) & 2, vertexID & 2);
	return float4(p * 2.0 - 1.0, 0.0, 1.0);
}

fragment float4 sampleTexture(constant HeapArgs& args [[buffer(0)]]) {
	return args.sampled.sample(args.sampling, float2(0.5), level(0));
}
