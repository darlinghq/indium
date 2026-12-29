// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
#define KARGS device float4* o [[buffer(0)]], const device float4* av [[buffer(1)]], const device int4* iv [[buffer(2)]], const device float* b [[buffer(3)]], device float* g [[buffer(4)]], uint id [[thread_position_in_grid]]
#define a (av[id])
#define i (iv[id])
#define u (uint4(iv[id]))
struct I { float4 p [[position]]; float2 uv; };
kernel void k_simd_shuffle_rotate_down(KARGS) {  o[id] = float4(float(simd_shuffle_rotate_down(a.x,1))); }
