// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
struct Pair { float4 a; uint b; };
[[visibility("default")]] float4 libScale(float4 v, float s) { return v * s; }
[[visibility("default")]] Pair libPair(device float4 *p, uint i) { return { p[i], i + 7 }; }
[[visibility("default")]] float4 libSample(texture2d<float> t, sampler s, float2 uv) { return t.sample(s, uv, level(0)); }
