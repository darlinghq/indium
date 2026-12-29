// Copyright (C) 2026 Lubos Dolezel
#include <metal_stdlib>
using namespace metal;
struct Material { float4 tint; texture2d<float> tex; sampler smp; };
struct Node { constant float4 *colors; device uint *out; constant Material *material; };
struct Scene { constant Node *nodes; array<texture2d<float>, 4> textures; uint count; };
struct Inline { Material inner; float scale; };
kernel void nested(constant Scene &scene [[buffer(0)]], uint id [[thread_position_in_grid]]) {
    constant Node &n = scene.nodes[id % scene.count];
    float4 c = n.colors[id] * n.material->tint + n.material->tex.sample(n.material->smp, float2(0.5), level(0));
    n.out[id] = pack_float_to_unorm4x8(c + scene.textures[id & 3].read(uint2(0)));
}
kernel void inlined(constant Inline &i [[buffer(0)]], device float4 *out [[buffer(1)]], uint id [[thread_position_in_grid]]) {
    out[id] = i.inner.tint * i.scale + i.inner.tex.sample(i.inner.smp, float2(0.25), level(0));
}
kernel void writes(device Material *m [[buffer(0)]], constant Material &src [[buffer(1)]], uint id [[thread_position_in_grid]]) {
    m[id].tint = src.tint;
}
struct V { float4 pos [[position]]; float2 uv; };
vertex V quadVertex(uint v [[vertex_id]]) { float2 p = float2(v & 1, v >> 1); return { float4(p * 2 - 1, 0, 1), p }; }
fragment float4 shade(V in [[stage_in]], constant Scene &scene [[buffer(0)]]) {
    return scene.nodes[0].material->tex.sample(scene.nodes[0].material->smp, in.uv);
}
