// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;

struct Settings { float scale; uint offset; };

[[stitchable]] float add2(float a, float b) { return a + b; }
[[stitchable]] float scale2(float a, float b) { return a * b; }
[[stitchable]] int twice(int a) { return a * 2; }
[[stitchable]] float4 mix4(float4 a, float4 b, float t) { return mix(a, b, t); }
[[stitchable]] half4 tint(half4 c, float2 p) { return half4(c.rgb * half(p.x), c.a); }
[[stitchable]] float load(device const float *values, uint at) { return values[at]; }
[[stitchable]] void store(device float *values, uint at, float value) { values[at] = value; }
[[stitchable]] float withSettings(float a, constant Settings &s) { return a * s.scale + float(s.offset); }
[[stitchable]] float4 fromTexture(texture2d<float> t, sampler s, float2 p) { return t.sample(s, p); }

// What a stitched function is called through: a visible function declared here and defined by the linked functions.
[[visible]] float combined(float a, float b);
[[visible]] void work(device float *values, uint at);

kernel void callCombined(device const float *in [[buffer(0)]], device float *out [[buffer(1)]], uint at [[thread_position_in_grid]])
{
	out[at] = combined(in[at], float(at));
}

kernel void callWork(device float *values [[buffer(0)]], uint at [[thread_position_in_grid]]) { work(values, at); }

using Table = visible_function_table<float(float, float)>;
kernel void callTable(device const float *in [[buffer(0)]], device float *out [[buffer(1)]], Table table [[buffer(2)]],
	uint at [[thread_position_in_grid]])
{
	out[at] = table[at & 1](in[at], float(at));
}

[[visible]] float subtract2(float a, float b) { return a - b; }
