// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
struct CP { float4 pos [[attribute(0)]]; float2 uv [[attribute(1)]]; };
struct Patch { patch_control_point<CP> cp; float4 tint [[attribute(2)]]; };
struct V { float4 pos [[position]]; float4 color; };
[[patch(triangle, 3)]] vertex V triPatch(Patch p [[stage_in]], float3 b [[position_in_patch]], uint id [[patch_id]], uint inst [[instance_id]]) {
    return { p.cp[0].pos * b.x + p.cp[1].pos * b.y + p.cp[2].pos * b.z, p.tint + float4(id, inst, 0, 0) };
}
[[patch(quad, 4)]] vertex V quadPatch(Patch p [[stage_in]], float2 uv [[position_in_patch]]) {
    float4 a = mix(p.cp[0].pos, p.cp[1].pos, uv.x), c = mix(p.cp[2].pos, p.cp[3].pos, uv.x);
    return { mix(a, c, uv.y), float4(uv, p.cp.size() / 4.0, 1) };
}
[[patch(quad)]] vertex V quadFree(float2 uv [[position_in_patch]], uint id [[patch_id]], constant float4 *off [[buffer(0)]]) {
    return { float4(uv * 2 - 1, 0, 1) + off[id], float4(uv, 0, 1) };
}
fragment float4 shade(V in [[stage_in]]) { return in.color; }
kernel void triFactors(device MTLTriangleTessellationFactorsHalf *f [[buffer(0)]], constant float &l [[buffer(1)]], uint id [[thread_position_in_grid]]) {
    f[id].edgeTessellationFactor[0] = l; f[id].edgeTessellationFactor[1] = l; f[id].edgeTessellationFactor[2] = l; f[id].insideTessellationFactor = l;
}
kernel void quadFactors(device MTLQuadTessellationFactorsHalf *f [[buffer(0)]], constant float &l [[buffer(1)]], uint id [[thread_position_in_grid]]) {
    for (int i = 0; i < 4; i++) f[id].edgeTessellationFactor[i] = l;
    f[id].insideTessellationFactor[0] = l; f[id].insideTessellationFactor[1] = l;
}
