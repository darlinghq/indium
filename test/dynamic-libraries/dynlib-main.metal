// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
struct Pair { float4 a; uint b; };
extern float4 libScale(float4 v, float s);
extern Pair libPair(device float4 *p, uint i);
extern float4 libSample(texture2d<float> t, sampler s, float2 uv);
kernel void useLib(device float4 *p [[buffer(0)]], device uint *n [[buffer(1)]], texture2d<float> t [[texture(0)]], sampler s [[sampler(0)]], uint id [[thread_position_in_grid]]) {
    Pair q = libPair(p, id); n[id] = q.b; p[id] = libScale(q.a, 2) + libSample(t, s, float2(0.5));
}
struct V { float4 pos [[position]]; };
vertex V full(uint v [[vertex_id]]) { return { float4(float2((v << 1) & 2, v & 2) * 2 - 1, 0, 1) }; }
fragment float4 shadeLib(V in [[stage_in]]) { return libScale(float4(0.25), 2); }
