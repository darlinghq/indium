// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
struct Px { r8unorm<half> a; rg8unorm<half2> b; rgba8unorm<half4> c; srgba8unorm<half4> d; rgb10a2<half4> e; rg11b10f<half3> f; rgb9e5<half3> g; r16unorm<float> h; rg16snorm<float2> i; rgba16unorm<float4> j; rgba8snorm<half4> k; };
kernel void pixelTypes(imageblock<Px> block, device float4* o [[buffer(0)]], uint id [[thread_index_in_threadgroup]], ushort2 local [[thread_position_in_threadgroup]]) {
    threadgroup_imageblock Px* p = block.data(local);
    p->a = 0.3h; p->b = half2(0.2h, 0.7h); p->c = half4(0.1h, 0.4h, 0.6h, 1); p->d = p->c; p->e = half4(0.2h); p->f = half3(1.5h); p->g = half3(2.5h);
    p->h = 0.25f; p->i = float2(-0.5f, 0.5f); p->j = float4(0.75f); p->k = half4(-0.25h);
    threadgroup_barrier(mem_flags::mem_threadgroup_imageblock);
    o[id * 4] = float4(float(half(p->a)), float2(half2(p->b)), float(p->h)); o[id * 4 + 1] = float4(half4(p->c)) + float4(half4(p->d)); o[id * 4 + 2] = float4(half4(p->e)) + float4(float3(half3(p->f)) + float3(half3(p->g)), 0); o[id * 4 + 3] = float4(p->j) + float4(float2(p->i), 0, 0) + float4(half4(p->k));
}
